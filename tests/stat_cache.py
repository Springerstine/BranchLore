"""Freshness, eligibility and storage checks for the scan stat cache.

Fast-path use is read from the counters printed with BRANCHLORE_PROFILE, never
from timing. ctime cannot be set from user space, so `settle` waits until the
fixture is older than the window. Everything else sets timestamps explicitly.
"""
import hashlib
import os
from pathlib import Path
import pty
import select
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest

EXE = sys.argv.pop(1)
FIXTURES = Path(__file__).resolve().parent / "fixtures"
SECOND = 1_000_000_000
WINDOW = SECOND
OLD = "stale = listed_names - present_names\n"
NEW = "stale = listed_names + present_names\n"
FIELDS = ("dev", "ino", "size", "mtime_sec", "mtime_nsec", "ctime_sec", "ctime_nsec",
          "indexed_sec", "indexed_nsec")


class StatCache(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.root = shutil.copytree(FIXTURES / "registry", self.base / "source")
        self.state = self.base / "state"
        self.target = self.root / "check.txt"
        self.target.write_text(OLD)
        self.count = sum(p.is_file() for p in self.root.rglob("*"))

    def command(self, op, *args, state=None):
        return [EXE, op, "--root", str(self.root), "--state-dir", str(state or self.state), *args]

    def raw(self, op, *args, cache=True, state=None, error=None):
        env = dict(os.environ, BRANCHLORE_PROFILE="1", BRANCHLORE_STAT_CACHE="on" if cache else "off")
        result = subprocess.run(self.command(op, *args, state=state), capture_output=True,
                                text=True, timeout=30, env=env)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)
            self.assertIn(f'"{error}"', result.stderr)
            return "", {}
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = [line for line in result.stderr.splitlines() if line.startswith("profile_cache ")]
        self.assertEqual(len(lines), 1, result.stderr)
        return result.stdout, {k: int(v) for k, v in (item.split("=") for item in lines[0].split()[1:])}

    def search(self, task="present_names", **kwargs):
        return self.raw("context", "--task", task, "--compact", "--grouped", "--json", **kwargs)

    def status(self, **kwargs):
        return self.raw("status", **kwargs)[0]

    def settle(self):
        """Wait until every file is older than the window, ignoring deliberately future mtimes."""
        newest = max(p.lstat().st_ctime_ns for p in self.root.rglob("*"))
        while time.time_ns() < newest + WINDOW + SECOND // 10:
            time.sleep(0.05)

    def warm(self):
        self.settle()
        self.search()
        _, seen = self.search()
        self.assertEqual((seen["scan_hits"], seen["scan_reads"]), (self.count, 0))
        self.assertEqual((seen["verify_hits"], seen["verify_reads"]), (self.count, 0))
        return seen

    def database(self, state=None):
        return next((state or self.state).glob("*/index.sqlite"))

    def sql(self, statement, *args, state=None):
        db = sqlite3.connect(self.database(state))
        try:
            with db:
                return db.execute(statement, args).fetchall()
        finally:
            db.close()

    def forge(self, indexed, path="check.txt", state=None):
        """Make a row match the file's current stat exactly, as a same-tick rewrite would."""
        st = (self.root / path).stat()
        values = (st.st_dev, st.st_ino, st.st_size, *divmod(st.st_mtime_ns, SECOND),
                  *divmod(st.st_ctime_ns, SECOND), *divmod(indexed, SECOND))
        self.sql(f"UPDATE stat_cache SET {','.join(f + '=?' for f in FIELDS)} WHERE path=?",
                 *values, path, state=state)

    def rewrite(self, text=NEW, path=None):
        """Same-size rewrite with the old mtime restored."""
        path = path or self.target
        before = path.stat()
        path.write_text(text)
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
        self.assertEqual((path.stat().st_size, path.stat().st_mtime_ns), (before.st_size, before.st_mtime_ns))

    def confirm(self, op, *args, before=lambda: None):
        """Answer an interactive prompt, optionally changing files while it waits."""
        master, slave = pty.openpty()
        try:
            with subprocess.Popen(self.command(op, *args), stdin=slave, stderr=slave,
                                  stdout=subprocess.PIPE) as child:
                data = b""
                while b"Confirm: " not in data:
                    self.assertTrue(select.select([master], [], [], 10)[0], data)
                    data += os.read(master, 8192)
                before()
                os.write(master, b"yes\n")
                out, _ = child.communicate(timeout=20)
                errors = os.read(master, 8192) if select.select([master], [], [], 0)[0] else b""
                return child.returncode, out, errors
        finally:
            os.close(master)
            os.close(slave)

    def git(self, *args):
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        subprocess.run(["git", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                        "-c", "core.hooksPath=/dev/null", *args],
                       cwd=self.root, env=env, check=True, capture_output=True, timeout=10)

    def repository(self):
        self.git("init", "-q", "--template=", "-b", "main")
        self.git("add", ".")
        self.git("commit", "-qm", "Original registry")

    # Window rule

    def test_old_files_take_the_fast_path(self):
        self.warm()

    def test_same_size_rewrite_inside_the_window_is_caught(self):
        self.warm()
        self.rewrite()
        self.settle()
        ctime = self.target.stat().st_ctime_ns
        for label, indexed, hit in (("inside", ctime + WINDOW - 1, False), ("same tick", ctime, False),
                                    ("before", ctime - 1, False), ("control", ctime + WINDOW, True)):
            with self.subTest(label):
                state = shutil.copytree(self.state, self.base / f"state-{label}")
                self.forge(indexed, state=state)
                out, seen = self.search(state=state)
                # The control has the same equal stat fields and stale text, so it shows that the
                # window alone is what rejects the other rows.
                self.assertEqual(seen["scan_hits"], self.count if hit else self.count - 1)
                self.assertEqual(seen["scan_racy"], 0 if hit else 1)
                self.assertEqual("listed_names + present_names" in out, not hit)

    def test_window_applies_to_mtime_and_ctime_separately(self):
        self.warm()
        self.target.write_text(NEW)
        now = time.time_ns()
        os.utime(self.target, ns=(now, now + 6 * SECOND // 10))
        ctime = self.target.stat().st_ctime_ns
        mtime = self.target.stat().st_mtime_ns
        self.assertGreater(mtime, ctime)
        self.settle()
        state = shutil.copytree(self.state, self.base / "mtime-only")
        self.forge(ctime + WINDOW, state=state)  # ctime is settled, mtime is 0.4 s old.
        out, seen = self.search(state=state)
        self.assertEqual((seen["scan_racy"], seen["scan_hits"]), (1, self.count - 1))
        self.assertIn("listed_names + present_names", out)

        os.utime(self.target, ns=(now, now - 3600 * SECOND))
        self.settle()
        ctime = self.target.stat().st_ctime_ns
        state = shutil.copytree(self.state, self.base / "ctime-only")
        self.forge(ctime + WINDOW - 1, state=state)  # mtime is an hour old, ctime is not.
        out, seen = self.search(state=state)
        self.assertEqual((seen["scan_racy"], seen["scan_hits"]), (1, self.count - 1))
        self.assertIn("listed_names + present_names", out)

    def test_restored_mtime_is_caught(self):
        self.warm()
        self.rewrite()
        out, seen = self.search()
        self.assertIn("listed_names + present_names", out)
        self.assertEqual(seen["scan_reads"], 1)

    def test_rapid_restored_mtime_rewrites_are_caught(self):
        self.warm()
        for i in range(12):
            text, other = (NEW, OLD) if i % 2 == 0 else (OLD, NEW)
            self.rewrite(text)
            self.assertIn(text.strip(), self.search()[0])
            self.assertNotIn(other.strip(), self.search()[0])

    def test_future_mtime_is_always_read(self):
        self.warm()
        self.target.write_text(NEW)
        ahead = time.time_ns() + 3600 * SECOND
        os.utime(self.target, ns=(ahead, ahead))
        self.settle()
        for _ in range(3):
            out, seen = self.search()
            self.assertIn("listed_names + present_names", out)
            self.assertEqual((seen["scan_hits"], seen["scan_reads"]), (self.count - 1, 1))
            self.assertEqual((seen["verify_hits"], seen["verify_reads"]), (self.count - 1, 1))
        self.assertEqual(self.sql("SELECT count(*) FROM stat_cache WHERE path='check.txt'"), [(0,)])
        # Even a row claiming it was indexed is not trusted while mtime is ahead of indexed_at.
        self.sql("INSERT INTO stat_cache(path,content_sha256) VALUES('check.txt','')")
        self.forge(time.time_ns())
        self.assertEqual(self.search()[1]["scan_racy"], 1)

    def test_clock_behind_indexed_at_is_not_trusted(self):
        self.warm()
        self.forge(time.time_ns() + 3600 * SECOND)
        _, seen = self.search()
        self.assertEqual((seen["scan_hits"], seen["scan_racy"]), (self.count - 1, 1))

    def test_racy_files_become_clean_and_then_nothing_is_written(self):
        # An mtime inside the window whenever the first query runs, without racing the clock.
        ahead = time.time_ns() + 3 * SECOND // 2
        for path in self.root.rglob("*"):
            if path.is_file():
                os.utime(path, ns=(ahead, ahead))
        _, fresh = self.search()
        self.assertEqual((fresh["scan_hits"], fresh["rows_written"]), (0, 0))
        while time.time_ns() < ahead + WINDOW + SECOND // 10:
            time.sleep(0.05)
        _, later = self.search()
        self.assertEqual((later["scan_hits"], later["rows_written"]), (0, self.count))
        before = self.database().read_bytes()
        _, clean = self.search()
        self.assertEqual((clean["scan_hits"], clean["scan_reads"], clean["rows_written"]), (self.count, 0, 0))
        self.assertEqual(before, self.database().read_bytes())

    def test_edit_between_scan_and_verify_is_caught(self):
        self.warm()
        for edit in (self.rewrite, lambda: (self.root / "added.txt").write_text("added\n"),
                     lambda: (self.root / "note.txt").unlink()):
            self.settle()
            self.search()
            # The scan is finished once the prompt appears, and verification follows the answer.
            code, out, errors = self.confirm("purge", before=edit)
            self.assertNotEqual(code, 0)
            self.assertFalse(out)
            self.assertIn(b"snapshot_changed", errors)

    # Working tree, index and HEAD

    def test_edit_add_delete_and_replacement(self):
        self.warm()
        self.target.write_text("stale = completely different length marker\n")
        self.assertIn("completely different length", self.search("completely")[0])
        extra = self.root / "fresh.txt"
        extra.write_text("untrackedMarker line\n")
        self.assertIn("fresh.txt", self.search("untrackedMarker")[0])
        self.settle()
        self.search()
        self.assertIn("fresh.txt", self.search("untrackedMarker")[0])
        extra.unlink()
        self.assertNotIn("fresh.txt", self.search("untrackedMarker")[0])
        self.assertEqual(self.sql("SELECT count(*) FROM stat_cache WHERE path='fresh.txt'"), [(0,)])

    def test_inode_replacement_by_rename(self):
        self.warm()
        old = self.target.stat()
        staged = self.base / "replacement"
        staged.write_text(NEW)
        os.utime(staged, ns=(old.st_atime_ns, old.st_mtime_ns))
        os.replace(staged, self.target)
        self.assertEqual((self.target.stat().st_size, self.target.stat().st_mtime_ns),
                         (old.st_size, old.st_mtime_ns))
        self.assertIn("listed_names + present_names", self.search()[0])

    def test_staged_edit_and_head_move(self):
        self.repository()
        self.warm()
        first = self.status()
        self.target.write_text(NEW)
        dirty = self.status()
        self.git("add", "check.txt")
        staged = self.status()
        self.git("commit", "-qm", "Second")
        moved = self.status()
        self.git("checkout", "-q", "-b", "other")
        branch = self.status()
        self.assertEqual(len({first, dirty, staged, moved, branch}), 5)
        self.git("checkout", "-q", "--detach", "HEAD~1")
        self.assertIn("listed_names - present_names", self.search()[0])

    def test_linked_git_index_is_refused_with_a_warm_cache(self):
        self.repository()
        self.warm()
        index, kept = self.root / ".git/index", self.base / "kept-index"
        index.rename(kept)
        index.symlink_to(kept)
        self.search(error="invalid_git_index")
        index.unlink()
        os.link(kept, index)
        self.search(error="invalid_git_index")
        index.unlink()
        kept.rename(index)
        self.assertEqual(self.search()[1]["scan_hits"], self.count)

    # Eligibility

    def test_eligibility_matches_a_full_read(self):
        token = "gh" + "p_" + "A" * 36
        (self.root / "secret.txt").write_text(f"value {token}\n")
        (self.root / "bom.txt").write_bytes(b"\xef\xbb\xbf" + f"value {token}\n".encode())
        (self.root / "binary.dat").write_bytes(b"a\0b")
        (self.root / "latin.txt").write_bytes(b"caf\xe9\n")
        (self.root / "large.txt").write_bytes(b"x" * (4 * 1024 * 1024 + 1))
        (self.root / "long.txt").write_text("y" * 5000 + "\n")
        (self.root / "empty.txt").write_text("")
        (self.root / "link.txt").symlink_to(self.target)
        self.repository()
        self.settle()
        self.search()
        cached, plain = self.status(), self.status(cache=False)
        self.assertEqual(cached, plain)
        self.assertIn('"partial_paths":2', cached)
        self.assertGreater(self.search()[1]["scan_hits"], self.count)
        self.assertNotIn("secret.txt", str(self.sql("SELECT path FROM stat_cache")))

        def compare(change, path="check.txt"):
            change()
            on, off = self.status(), self.status(cache=False)
            self.assertEqual(on, off)
            self.assertNotEqual(on, cached)
            self.assertNotIn(path, self.search()[0])

        os.link(self.target, self.base / "outside")
        compare(lambda: None)
        (self.base / "outside").unlink()
        self.assertEqual(self.status(), self.status(cache=False))
        self.settle()
        self.search()
        compare(lambda: (self.root / ".gitignore").write_text("check.txt\n"))
        (self.root / ".gitignore").unlink()
        self.settle()
        self.search()
        compare(lambda: self.target.write_text(f"stale {token}\n"))
        self.target.unlink()
        compare(lambda: self.target.symlink_to(self.root / "note.txt"))

    def test_unreadable_file_is_refused_with_a_warm_cache(self):
        if os.geteuid() == 0:
            self.skipTest("root ignores file modes")
        self.warm()
        self.target.chmod(0)
        self.search(error="blocked_path")
        self.search(error="blocked_path", cache=False)

    # Equality with the cache off

    def test_output_is_byte_identical_with_cache_on_and_off(self):
        self.repository()
        self.warm()
        calls = [("status",)]
        for flags in (("--compact",), ("--compact", "--grouped"), ("--compact", "--around", "2"),
                      ("--retrieval", "graph"), ("--retrieval", "bm25"), ("--architecture", "on"),
                      ("--view", "repo_map")):
            calls.append(("context", "--task", "stale names", "--budget-bytes", "4096", *flags))
        for call in calls:
            with self.subTest(call):
                on, seen = self.raw(*call)
                off, full = self.raw(*call, cache=False)
                self.assertEqual(on, off)
                self.assertEqual((seen["enabled"], seen["scan_hits"]), (1, self.count))
                self.assertEqual((full["enabled"], full["scan_hits"], full["verify_hits"]), (0, 0, 0))
                self.assertEqual((full["scan_reads"], full["verify_reads"]), (self.count, self.count))
        fresh = self.base / "never-cached"
        self.assertEqual(self.search()[0], self.search(state=fresh, cache=False)[0])
        self.assertEqual(self.sql("SELECT count(*) FROM stat_cache", state=fresh), [(0,)])

    # Storage

    def test_policy_change_invalidates_every_row(self):
        self.warm()
        self.sql("UPDATE meta SET stat_policy='older policy'")
        _, seen = self.search()
        self.assertEqual((seen["scan_hits"], seen["scan_reads"], seen["rows_written"]),
                         (0, self.count, self.count))
        self.assertEqual(self.search()[1]["scan_hits"], self.count)

    def test_missing_or_corrupt_rows_fall_back(self):
        expected = self.warm() and self.search()[0]
        damage = {
            "deleted rows": "DELETE FROM stat_cache",
            "wrong digest": "UPDATE stat_cache SET content_sha256='00'",
            "null digest": "UPDATE stat_cache SET content_sha256=NULL",
            "text in a number": "UPDATE stat_cache SET ino='junk', mtime_nsec=-5",
            "null time": "UPDATE stat_cache SET indexed_sec=NULL",
            "missing table": "DROP TABLE stat_cache",
            "wrong columns": "ALTER TABLE stat_cache RENAME COLUMN ino TO inode",
            "null policy": "UPDATE meta SET stat_policy=NULL",
        }
        for label, statement in damage.items():
            with self.subTest(label):
                self.sql(statement)
                out, seen = self.search()
                self.assertEqual(out, expected)
                self.assertEqual((seen["scan_hits"], seen["scan_reads"]), (0, self.count))
                self.assertEqual(self.search()[1]["scan_hits"], self.count)

    def test_stored_text_that_does_not_match_its_digest_is_not_used(self):
        self.warm()
        self.sql("UPDATE docs SET body=? WHERE path='check.txt'", NEW)
        out, seen = self.search()
        self.assertEqual((seen["scan_hits"], seen["scan_reads"]), (self.count - 1, 1))
        self.assertIn("listed_names - present_names", out)

    def test_schema_5_migrates_once_and_keeps_project_state(self):
        self.warm()
        before = self.status()
        self.sql("DROP TABLE stat_cache")
        self.sql("ALTER TABLE meta DROP COLUMN stat_policy")
        self.sql("CREATE TABLE stat_cache(path TEXT PRIMARY KEY, dev INTEGER, ino INTEGER, size INTEGER,"
                 "mtime_sec INTEGER, mtime_nsec INTEGER, ctime_sec INTEGER, ctime_nsec INTEGER, content_sha256 TEXT)")
        self.sql("INSERT INTO stat_cache VALUES('check.txt',1,2,3,4,5,6,7,'stale')")
        self.sql("INSERT INTO decisions(id,status,proposal) VALUES('kept','rejected','{}')")
        self.sql("PRAGMA user_version=5")
        _, seen = self.search()
        self.assertEqual((seen["scan_hits"], seen["rows_written"]), (0, self.count))
        self.assertEqual(self.sql("PRAGMA user_version"), [(6,)])
        self.assertEqual(self.search()[1]["scan_hits"], self.count)
        self.assertEqual(self.status(), before)
        self.assertEqual(self.sql("SELECT status FROM decisions WHERE id='kept'"), [("rejected",)])

    def test_purge_leaves_no_rows(self):
        self.settle()
        self.assertEqual(self.confirm("purge")[0], 0)
        self.assertEqual(self.sql("SELECT count(*) FROM stat_cache"), [(0,)])

    def test_rebuild_ignores_stored_rows(self):
        self.warm()
        # Text and digest that agree with each other are believed until a rebuild.
        digest = hashlib.sha256(NEW.encode()).hexdigest()
        self.sql("UPDATE docs SET body=? WHERE path='check.txt'", NEW)
        self.sql("UPDATE stat_cache SET content_sha256=? WHERE path='check.txt'", digest)
        self.assertEqual(self.search()[1]["scan_hits"], self.count)
        self.assertEqual(self.confirm("rebuild")[0], 0)
        out, seen = self.search()
        self.assertEqual(seen["scan_hits"], self.count)
        self.assertIn("listed_names - present_names", out)

    def test_concurrent_queries_agree(self):
        self.settle()
        self.search()
        self.sql("DELETE FROM stat_cache")
        command = self.command("context", "--task", "present_names", "--compact", "--grouped", "--json")
        children = [subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE) for _ in range(6)]
        results = [(child.communicate(timeout=30)[0], child.returncode) for child in children]
        self.assertEqual({code for _, code in results}, {0})
        self.assertEqual(len({out for out, _ in results}), 1)
        self.assertEqual(self.search()[1]["scan_hits"], self.count)


if __name__ == "__main__":
    unittest.main()
