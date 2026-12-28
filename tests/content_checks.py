"""Every query reads and hashes every eligible file. These tests cover the one thing that may be
skipped: repeating the secret and content checks on unchanged bytes that already passed them,
or that were excluded under the same rules.

Skips are read from the counters printed with BRANCHLORE_PROFILE, never from timing.
BRANCHLORE_FULL_CHECKS=1 repeats every check. Set BRANCHLORE_PREVIOUS_EXE to a build of 61e69f9b or
later, with other eligibility rules, to run the tests that share a database with it.
"""
import ctypes
import hashlib
import json
import mmap
import os
from pathlib import Path
try:
    import pty
except ImportError:
    pty = None
import re
import select
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import unittest

EXE = sys.argv.pop(1)
PREVIOUS = os.environ.get("BRANCHLORE_PREVIOUS_EXE")
HERE = Path(__file__).resolve().parent
OLD = "stale = listed_names - present_names\n"
NEW = "stale = listed_names + present_names\n"
TOKEN = "gh" + "p_" + "A" * 36
# Schema 5 exactly as 61e69f9b creates it. An older binary must keep opening these databases.
STORE = ["path", "dev", "ino", "size", "mtime_sec", "mtime_nsec", "ctime_sec", "ctime_nsec", "content_sha256"]
META = ["project", "snapshot", "model", "generation", "changed", "prior_snapshot", "indexed_at_sec",
        "indexed_at_nsec", "index_dev", "index_ino", "index_size", "index_mtime_sec", "index_mtime_nsec",
        "index_ctime_sec", "index_ctime_nsec", "staged_digest", "git_identity"]


def sha(data):
    return hashlib.sha256(data if isinstance(data, bytes) else data.encode()).hexdigest()


class ContentChecks(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.state = self.base / "state"
        self.use(self.base / "source")

    def use(self, root):
        self.root = shutil.copytree(HERE / "fixtures/registry", root)
        self.target = self.root / "check.txt"
        self.target.write_text(OLD)
        self.count = sum(p.is_file() for p in self.root.rglob("*"))

    def command(self, op, *args, state=None, exe=EXE):
        extra = ["--mcp-full"] if op == "mcp" and "--compact" not in args and "--grouped" not in args and "--mcp-full" not in args else []
        return [exe, op, "--root", str(self.root), "--state-dir", str(state or self.state), *extra, *args]

    def raw(self, op, *args, full=False, state=None, error=None):
        env = dict(os.environ, BRANCHLORE_PROFILE="1")
        env.pop("BRANCHLORE_FULL_CHECKS", None)
        if full:
            env["BRANCHLORE_FULL_CHECKS"] = "1"
        result = subprocess.run(self.command(op, *args, state=state), capture_output=True,
                                text=True, timeout=30, env=env)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)
            self.assertIn(f'"{error}"', result.stderr)
            return "", {}
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout, self.counters(result.stderr)

    def counters(self, errors):
        found = re.findall(r"^profile_checks phase=(\w+) hashed=(\d+) skipped=(\d+) checked=(\d+)$", errors, re.M)
        phases = [row[0] for row in found]
        # A newly excluded file is verified and committed before the answer, then verified again.
        self.assertEqual(phases[0], "scan", errors)
        self.assertTrue(phases[1:] and set(phases[1:]) == {"verify"}, errors)
        seen = {phase: tuple(map(int, rest)) for phase, *rest in found}
        for hashed, skipped, checked in seen.values():
            self.assertEqual(hashed, skipped + checked)
        return seen

    def search(self, task="present_names", **kwargs):
        return self.raw("context", "--task", task, "--compact", "--grouped", "--json", **kwargs)

    def status(self, **kwargs):
        return self.raw("status", **kwargs)[0]

    def warm(self):
        self.search()
        out, seen = self.search()
        self.assertEqual(seen, {"scan": (self.count, self.count, 0), "verify": (self.count, self.count, 0)})
        return out

    def missed(self, seen, files=1):
        """`files` were checked again by the scan; everything was still read and hashed."""
        self.assertEqual(seen["scan"], (self.count, self.count - files, files))

    def sql(self, statement, *args, state=None):
        db = sqlite3.connect(next((state or self.state).glob("*/index.sqlite")))
        try:
            with db:
                return db.execute(statement, args).fetchall()
        finally:
            db.close()

    def stored(self, state=None):
        return dict(self.sql("SELECT path,content_sha256 FROM stat_cache WHERE path<>''", state=state))

    def confirm(self, op, *args, before=lambda: None):
        """Answer an interactive prompt, optionally changing files while it waits."""
        if pty is None:
            self.skipTest("interactive confirmation needs a POSIX pseudo-terminal")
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

    # Unchanged bytes

    def test_unchanged_bytes_skip_only_the_content_checks(self):
        _, first = self.search()
        self.assertEqual(first["scan"], (self.count, 0, self.count))
        self.warm()
        self.assertEqual(self.stored(), {p.relative_to(self.root).as_posix(): sha(p.read_bytes())
                                         for p in self.root.rglob("*") if p.is_file()})

    def test_new_timestamps_and_inode_do_not_matter(self):
        self.warm()
        os.utime(self.target, ns=(1, 1))
        spare = self.base / "same-bytes"
        shutil.copyfile(self.root / "note.txt", spare)
        os.replace(spare, self.root / "note.txt")
        self.missed(self.search()[1], 0)

    def test_unchanged_tree_writes_nothing(self):
        self.warm()
        database = next(self.state.glob("*/index.sqlite"))
        before = database.read_bytes()
        self.search()
        self.assertEqual(before, database.read_bytes())

    def test_mcp_worker_skips_too(self):
        self.warm()
        lines = ['{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18",'
                 '"capabilities":{},"clientInfo":{}}}',
                 '{"jsonrpc":"2.0","method":"notifications/initialized"}']
        lines += ['{"jsonrpc":"2.0","id":%d,"method":"tools/call","params":{"name":"search",'
                  '"arguments":{"task":"present_names"}}}' % i for i in (2, 3)]
        result = subprocess.run(self.command("mcp", "--compact", "--grouped"), input="\n".join(lines) + "\n",
                                capture_output=True, text=True, timeout=20, env=dict(os.environ, BRANCHLORE_PROFILE="1"))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.count("listed_names - present_names"), 2)
        line = f"hashed={self.count} skipped={self.count} checked=0"
        self.assertEqual(result.stderr.count(line), 4, result.stderr)

    # Changed bytes

    def test_same_size_rewrite_with_restored_mtime(self):
        self.warm()
        for text, other in ((NEW, OLD), (OLD, NEW)) * 4:
            before = self.target.stat()
            self.target.write_text(text)
            os.utime(self.target, ns=(before.st_atime_ns, before.st_mtime_ns))
            after = self.target.stat()
            self.assertEqual((after.st_size, after.st_mtime_ns, after.st_ino),
                             (before.st_size, before.st_mtime_ns, before.st_ino))
            out, seen = self.search()
            self.assertIn(text.strip(), out)
            self.assertNotIn(other.strip(), out)
            self.missed(seen)

    def test_every_single_byte_change_is_checked_again(self):
        self.warm()
        for offset in (0, len(OLD) // 2, len(OLD) - 1):
            data = bytearray(OLD.encode())
            data[offset] ^= 1
            self.target.write_bytes(data)
            self.missed(self.search()[1])
            self.target.write_text(OLD)
            self.search()

    def mapped(self, directory, kinds):
        kind = subprocess.run(["stat", "-f", "-c", "%T", str(directory)], capture_output=True, text=True).stdout.strip()
        if kind not in kinds:
            self.skipTest(f"{directory} is {kind or 'unknown'}, not {kinds[0]}")
        tmp = tempfile.TemporaryDirectory(dir=directory)
        self.addCleanup(tmp.cleanup)
        self.use(Path(tmp.name) / "source")
        fd = os.open(self.target, os.O_RDWR)
        self.addCleanup(os.close, fd)
        with mmap.mmap(fd, 0) as view:
            view[:] = view[:]  # Dirty the page now, so later writes leave every timestamp alone.
            self.warm()
            before = os.stat(self.target)
            view[:] = NEW.encode()
            after = os.stat(self.target)
            fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns")
            self.assertEqual([getattr(before, f) for f in fields], [getattr(after, f) for f in fields])
            out, seen = self.search()
            self.assertIn("listed_names + present_names", out)
            self.missed(seen)
        os.ftruncate(fd, len(TOKEN) + 3)
        with mmap.mmap(fd, 0) as view:
            view[:] = f"x {TOKEN}\n".encode()
            self.assertNotIn("check.txt", self.search("x")[0])
            self.assertNotIn("check.txt", self.stored())

    def test_mapped_write_on_ext4(self):
        if os.name == "nt":
            self.skipTest("memory-mapped timestamp checks need a POSIX filesystem type")
        self.mapped(tempfile.gettempdir(), ("ext2/ext3", "ext4"))

    def test_mapped_write_on_tmpfs(self):
        if not os.access("/dev/shm", os.W_OK):
            self.skipTest("/dev/shm is not writable")
        self.mapped("/dev/shm", ("tmpfs",))

    def test_file_that_gains_a_secret_is_excluded(self):
        self.warm()
        before = self.target.stat()
        self.target.write_text(f"stale {TOKEN}\n")
        os.utime(self.target, ns=(before.st_atime_ns, before.st_mtime_ns))
        out, seen = self.search("stale")
        self.assertNotIn("check.txt", out)
        self.assertNotIn(TOKEN, out)
        self.assertEqual(seen["scan"], (self.count, self.count - 1, 1))
        # Verify re-reads and hashes the new bytes, then reuses the scan's exclusion.
        self.assertEqual(seen["verify"], (self.count, self.count, 0))
        out, seen = self.search("stale")
        self.assertNotIn("check.txt", out)
        self.assertNotIn(TOKEN, out)
        self.assertEqual(seen, {"scan": (self.count, self.count, 0), "verify": (self.count, self.count, 0)})
        self.assertNotIn("check.txt", self.stored())
        self.assertIn('"excluded":1', self.status())

    def test_the_hash_belongs_to_a_path(self):
        # The assignment check is stricter in configuration files than in source files.
        text = "password = requestPasswordValue\n"
        source = self.root / "login.cpp"
        source.write_text(text)
        self.count += 1
        self.warm()
        self.assertIn("login.cpp", self.stored())
        source.rename(self.root / "login.yaml")
        out, seen = self.search("password")
        self.assertNotIn("login.yaml", out)
        self.missed(seen)
        self.assertEqual({p for p in self.stored() if p.startswith("login")}, set())

    def test_scan_text_and_hash_come_from_one_read(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("inotify is Linux only")
        self.warm()
        libc = ctypes.CDLL(None, use_errno=True)
        opened, closed = 0x20, 0x10
        for full in (False, True):
            fd = libc.inotify_init1(os.O_NONBLOCK)
            self.assertGreaterEqual(fd, 0)
            try:
                self.assertGreaterEqual(libc.inotify_add_watch(fd, os.fsencode(self.target), opened | closed), 0)
                self.search(full=full)
                data, events = os.read(fd, 65536), []
                while data:
                    _, mask, _, length = struct.unpack_from("iIII", data)
                    events.append(mask & (opened | closed))
                    data = data[16 + length:]
                self.assertEqual(events, [opened, closed] * 2)  # One open for the scan, one to verify.
            finally:
                os.close(fd)

    # Rules

    def rules(self):
        return self.sql("SELECT content_sha256 FROM stat_cache WHERE path=''")[0][0]

    def test_stored_rules_are_the_built_sources(self):
        self.search()
        core = HERE.parent / "src/core"
        expected = sha("".join(sha((core / name).read_bytes()) for name in ("snapshot.cpp", "project.hpp")))
        self.assertTrue(self.rules().startswith(expected + ":"), self.rules())

    def test_missing_corrupt_or_other_rules_force_full_checks(self):
        expected = self.warm()
        rules = self.rules()
        damage = {
            "other rules": ("UPDATE stat_cache SET content_sha256=? WHERE path=''", "0" * 64),
            "one character": ("UPDATE stat_cache SET content_sha256=? WHERE path=''", "x" + rules[1:]),
            "empty": ("UPDATE stat_cache SET content_sha256='' WHERE path=''",),
            "null": ("UPDATE stat_cache SET content_sha256=NULL WHERE path=''",),
            "blob": ("UPDATE stat_cache SET content_sha256=x'00ff' WHERE path=''",),
            "missing": ("DELETE FROM stat_cache WHERE path=''",),
            "no rows": ("DELETE FROM stat_cache",),
            "no table": ("DROP TABLE stat_cache",),
            "other columns": ("ALTER TABLE stat_cache RENAME COLUMN content_sha256 TO other",),
        }
        for label, statement in damage.items():
            with self.subTest(label):
                self.sql(*statement)
                out, seen = self.search()
                self.assertEqual(out, expected)
                self.missed(seen, self.count)
                self.assertEqual(self.rules(), rules)
                self.assertEqual(self.warm(), expected)

    def test_content_that_passed_other_rules_is_never_trusted(self):
        # As if looser rules had accepted this file. The row must not survive under the new rules.
        self.warm()
        text = f"stale {TOKEN}\n"
        self.target.write_text(text)
        self.sql("UPDATE stat_cache SET content_sha256=? WHERE path='check.txt'", sha(text))
        self.sql("UPDATE stat_cache SET content_sha256='looser rules' WHERE path=''")
        for checked in (self.count, 0, 0):
            out, seen = self.search("stale")
            self.assertNotIn("check.txt", out)
            self.missed(seen, checked)
            self.assertNotIn("check.txt", self.stored())

    def test_damaged_file_hashes_are_checked_again(self):
        expected = self.warm()
        for value in ("''", "NULL", "'00'", "x'00'", "upper(content_sha256)"):
            with self.subTest(value):
                self.sql(f"UPDATE stat_cache SET content_sha256={value} WHERE path='check.txt'")
                out, seen = self.search()
                self.assertEqual(out, expected)
                self.missed(seen)
                self.warm()

    # Eligibility

    def test_excluded_files_are_never_stored(self):
        """Passed-file hashes stay out of stat_cache. Exclusion metadata may keep path and SHA-256."""
        hidden = {"secret.txt": f"value {TOKEN}\n".encode(), "bom.txt": b"\xef\xbb\xbf" + TOKEN.encode(),
                  "binary.dat": b"a\0b", "latin.txt": b"caf\xe9\n", "large.txt": b"x" * (4 * 1024 * 1024 + 1),
                  "server.key": b"plain\n"}
        for name, data in hidden.items():
            (self.root / name).write_bytes(data)
        (self.root / "link.txt").symlink_to(self.target)
        for _ in range(3):
            _, seen = self.search()
            self.assertEqual(set(self.stored()) & {*hidden, "link.txt"}, set())
            stored = set(self.stored().values())
            self.assertFalse(stored & {sha(data) for data in hidden.values()})
        # Unchanged excluded bytes are hashed again and the content checks are skipped.
        self.assertEqual(seen, {"scan": (self.count + 4, self.count + 4, 0),
                                "verify": (self.count + 4, self.count + 4, 0)})
        self.assertEqual(self.status(), self.status(full=True))

    def test_own_sources_are_all_eligible(self):
        # An assignment that looks like a secret would silently hide a source file from search.
        shutil.copytree(HERE.parent / "src", self.root / "src")
        self.assertIn('"excluded":0', self.status())
        self.assertIn("src/core/context.cpp", self.stored())

    def test_other_rules_still_run_on_every_walk(self):
        self.repository()
        (self.root / "long.txt").write_text("y" * 5000 + "\n")
        self.count += 1
        plain = self.warm()
        self.assertIn('"partial_paths":1', self.status())
        outside = self.base / "outside"

        def hardlink():
            os.link(self.target, outside)

        def symlink():
            self.target.rename(outside)
            self.target.symlink_to(outside)

        def grow():
            with self.target.open("a") as file:
                file.write("z\n" * (2 * 1024 * 1024))

        def ignore():
            (self.root / ".gitignore").write_text("check.txt\n")

        def blocked():
            self.target.rename(self.root / "check.key")

        def restore():
            for path in (outside, self.target, self.root / "check.key", self.root / ".gitignore"):
                path.unlink(missing_ok=True)
            self.target.write_text(OLD)

        for change in (hardlink, symlink, grow, ignore, blocked):
            with self.subTest(change.__name__):
                change()
                out, seen = self.search()
                self.assertNotIn("check.", out)
                self.assertEqual(seen["scan"], (self.count - 1, self.count - 1, 0))
                self.assertEqual(self.status(), self.status(full=True))
                self.assertNotIn("check.txt", self.stored())
                restore()
                self.search()
                self.assertEqual(self.warm(), plain)

    def test_unreadable_file_is_excluded(self):
        if hasattr(os, "geteuid") and os.geteuid() == 0:
            self.skipTest("root ignores file modes")
        self.warm()
        if os.name == "nt":
            # tempfile directories grant OWNER RIGHTS. Everyone:(R) then also denies
            # the access icacls needs to remove the deny. Everyone:(RD) still makes
            # the file unreadable, and the deny can be removed afterwards.
            subprocess.run(["icacls", str(self.target), "/deny", "Everyone:(RD)"], check=True, capture_output=True)
        else:
            self.target.chmod(0)
        try:
            status = json.loads(self.status())
            self.assertGreaterEqual(status["excluded"], 1)
            out, _ = self.search()
            self.assertNotIn("check.txt", out)
            self.assertNotIn("check.txt", self.stored())
            listed = json.loads(subprocess.check_output(
                self.command("status", "--excluded"), text=True, timeout=30))
            self.assertIn({"path": "check.txt", "reason": "unreadable"}, listed["excluded_entries"])
            if not (os.name == "nt" and pty is None):
                self.assertEqual(self.confirm("purge")[0], 0)
        finally:
            if os.name == "nt":
                subprocess.run(["icacls", str(self.target), "/remove:d", "Everyone"], check=True, capture_output=True)
            else:
                self.target.chmod(0o644)

    # Snapshot

    def test_edits_index_and_head_change_the_snapshot(self):
        self.repository()
        self.warm()
        seen = [self.status()]
        self.target.write_text(NEW)
        seen.append(self.status())
        self.git("add", "check.txt")
        seen.append(self.status())
        self.git("commit", "-qm", "Second")
        seen.append(self.status())
        self.git("checkout", "-q", "-b", "other")
        seen.append(self.status())
        (self.root / "fresh.txt").write_text("untrackedMarker\n")
        seen.append(self.status())
        self.assertIn("fresh.txt", self.search("untrackedMarker")[0])
        self.assertEqual(len(set(seen)), len(seen))
        (self.root / "fresh.txt").unlink()
        self.assertNotIn("fresh.txt", self.search("untrackedMarker")[0])
        self.assertNotIn("fresh.txt", self.stored())
        self.git("checkout", "-q", "--detach", "HEAD~1")
        self.assertIn("listed_names - present_names", self.search()[0])

    def test_linked_git_index_is_refused(self):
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
        self.missed(self.search()[1], 0)

    def test_failed_verification_stores_nothing(self):
        self.warm()

        def rewrite():
            before = self.target.stat()
            self.target.write_text(NEW if self.target.read_text() == OLD else OLD)
            os.utime(self.target, ns=(before.st_atime_ns, before.st_mtime_ns))

        for edit in (rewrite, lambda: (self.root / "added.txt").write_text("added\n"),
                     lambda: (self.root / "note.txt").unlink()):
            self.search()
            self.sql("DELETE FROM stat_cache")
            # Rebuild has scanned when it prompts. It then writes the index and verifies.
            code, out, errors = self.confirm("rebuild", before=edit)
            self.assertNotEqual(code, 0)
            self.assertFalse(out)
            self.assertIn(b"snapshot_changed", errors)
            self.assertEqual(self.sql("SELECT count(*) FROM stat_cache"), [(0,)])
        self.assertEqual(self.confirm("rebuild")[0], 0)
        self.assertEqual(len(self.stored()), self.count)

    def test_output_is_byte_identical_with_full_checks(self):
        self.repository()
        self.warm()
        calls = [("status",)]
        for flags in (("--compact",), ("--compact", "--grouped"), ("--compact", "--around", "2"),
                      ("--retrieval", "graph"), ("--retrieval", "bm25"), ("--architecture", "on"),
                      ("--view", "repo_map")):
            calls.append(("context", "--task", "stale names", "--budget-bytes", "4096", *flags))
        for call in calls:
            with self.subTest(call):
                quick, seen = self.raw(*call)
                full, every = self.raw(*call, full=True)
                self.assertEqual(quick, full)
                self.assertEqual(seen, {p: (self.count, self.count, 0) for p in ("scan", "verify")})
                self.assertEqual(every, {p: (self.count, 0, self.count) for p in ("scan", "verify")})

    # Storage

    def test_purge_removes_the_hashes(self):
        for damage in ("SELECT 1", "DROP TABLE stat_cache"):
            with self.subTest(damage):
                self.warm()
                self.sql(damage)
                self.assertEqual(self.confirm("purge")[0], 0)
                self.assertEqual(self.sql("SELECT count(*) FROM stat_cache"), [(0,)])

    def test_purge_leaves_no_text(self):
        self.target.write_text("zyxword\n")
        self.search()
        self.assertEqual(self.confirm("purge")[0], 0)
        for path in self.state.rglob("*"):
            self.assertFalse(path.is_file() and b"zyxword" in path.read_bytes().lower(), path)

    def test_schema_is_still_5(self):
        self.search()
        self.sql("DROP TABLE stat_cache")
        self.search()  # A repaired table must have the same shape.
        self.assertEqual(self.sql("PRAGMA user_version"), [(5,)])
        self.assertEqual([row[1] for row in self.sql("PRAGMA table_info(stat_cache)")], STORE)
        self.assertEqual([row[1] for row in self.sql("PRAGMA table_info(meta)")], META)
        for column in STORE[1:-1]:
            self.assertEqual(self.sql(f"SELECT count({column}) FROM stat_cache"), [(0,)], column)
        self.assertEqual([row[1] for row in self.sql("PRAGMA table_info(excluded_cache)")],
                         ["path", "content_sha256", "reason", "rule", "line", "rules_hash"])

    def previous(self, op, *args):
        result = subprocess.run(self.command(op, *args, exe=PREVIOUS), capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def contents(self, status):
        """What the database holds, without the features each binary was built with."""
        found = json.loads(status)
        return {key: found[key] for key in ("project", "snapshot", "indexed", "excluded", "coverage")}

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_database_from_the_previous_build_opens_here(self):
        old = self.previous("status")
        out, seen = self.raw("status")
        self.assertEqual(self.contents(out), self.contents(old))
        self.missed(seen, self.count)  # It stores nothing this build would trust.
        self.assertEqual(self.raw("status")[1]["scan"], (self.count, self.count, 0))

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_database_from_this_build_opens_in_the_previous_one(self):
        self.warm()
        self.assertEqual(self.contents(self.previous("status")), self.contents(self.status()))
        query = ("context", "--task", "present_names", "--compact", "--grouped", "--json")
        self.assertEqual(self.previous(*query), self.search()[0])

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_previous_build_cannot_vouch_for_a_file(self):
        self.warm()
        stored = self.sql("SELECT * FROM stat_cache ORDER BY path")
        self.target.write_text(NEW)
        (self.root / "added.txt").write_text("added\n")
        self.assertIn("listed_names + present_names", self.previous("context", "--task", "present_names", "--compact"))
        self.count += 1
        checked = 2
        if self.sql("SELECT * FROM stat_cache ORDER BY path") != stored:
            # From baed628 on, builds store hashes, but only under the rules they were built with.
            self.assertNotEqual(self.rules(), stored[0][-1])
            checked = self.count
        out, seen = self.search()
        self.assertIn("listed_names + present_names", out)
        self.missed(seen, checked)
        # Under other rules, nothing it indexed is trusted either.
        self.sql("UPDATE stat_cache SET content_sha256='other rules' WHERE path=''")
        self.target.write_text(OLD)
        self.previous("status")
        self.missed(self.search()[1], self.count)

    def excluded_rows(self):
        return {row[0]: row[1:] for row in self.sql(
            "SELECT path,content_sha256,reason,rule,line,rules_hash FROM excluded_cache")}

    def blob(self):
        return next(self.state.glob("*/index.sqlite")).read_bytes()

    def test_excluded_file_skips_secret_scan_when_hash_matches(self):
        marker = "ZXQEXCLUDEDCONTENTONLY"
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"{marker} {TOKEN}\n")
        self.count += 1
        _, first = self.search()
        self.assertEqual(first["scan"], (self.count, 0, self.count))
        self.assertEqual(first["verify"], (self.count, self.count, 0))
        rows = self.excluded_rows()
        self.assertEqual(rows["hidden.txt"][0], sha(hidden.read_bytes()))
        self.assertEqual(rows["hidden.txt"][1], "secret")
        self.assertEqual(rows["hidden.txt"][2], "github_token")
        self.assertEqual(rows["hidden.txt"][4], self.rules())
        self.assertNotIn("hidden.txt", self.stored())
        out, seen = self.search(marker)
        self.assertNotIn(marker, out)
        self.assertNotIn(TOKEN, out)
        self.assertEqual(seen, {"scan": (self.count, self.count, 0), "verify": (self.count, self.count, 0)})
        self.assertNotIn(marker.encode(), self.blob())
        self.assertNotIn(TOKEN.encode(), self.blob())
        listed = json.loads(subprocess.check_output(
            self.command("status", "--excluded"), text=True, timeout=30))
        self.assertIn({"path": "hidden.txt", "reason": "secret", "rule": "github_token", "line": 1},
                      listed["excluded_entries"])

    def test_excluded_byte_change_rescans_and_can_index(self):
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"stale {TOKEN}\n")
        self.count += 1
        self.search()
        hidden.write_text("stale listed_names\n")
        out, seen = self.search("listed_names")
        self.assertIn("hidden.txt", out)
        self.missed(seen)
        self.assertIn("hidden.txt", self.stored())
        self.assertNotIn("hidden.txt", self.excluded_rows())
        hidden.write_text(f"stale {TOKEN} changed\n")
        out, seen = self.search("stale")
        self.assertNotIn("hidden.txt", out)
        self.assertNotIn(TOKEN, out)
        self.missed(seen)
        self.assertEqual(self.excluded_rows()["hidden.txt"][0], sha(hidden.read_bytes()))
        _, warm = self.search("stale")
        self.assertEqual(warm["scan"][2], 0)

    def test_excluded_rules_hash_change_forces_rescan(self):
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"value {TOKEN}\n")
        self.count += 1
        self.search()
        self.sql("UPDATE excluded_cache SET rules_hash='other rules' WHERE path='hidden.txt'")
        _, seen = self.search()
        self.assertEqual(seen["scan"], (self.count, self.count - 1, 1))
        self.assertEqual(self.excluded_rows()["hidden.txt"][4], self.rules())
        self.sql("UPDATE stat_cache SET content_sha256='other rules' WHERE path=''")
        _, seen = self.search()
        self.missed(seen, self.count)
        self.assertEqual(self.excluded_rows()["hidden.txt"][4], self.rules())

    def test_deleted_or_ignored_excluded_file_is_pruned(self):
        marker = "ZXQPRUNEEXCLUDEDONLY"
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"{marker} {TOKEN}\n")
        self.count += 1
        self.search()
        self.assertIn("hidden.txt", self.excluded_rows())
        hidden.unlink()
        self.count -= 1
        out, seen = self.search()
        self.assertNotIn(marker, out)
        self.assertEqual(seen["scan"][0], self.count)
        self.assertNotIn("hidden.txt", self.excluded_rows())
        hidden.write_text(f"{marker} {TOKEN}\n")
        self.count += 1
        self.search()
        self.repository()
        (self.root / ".gitignore").write_text("hidden.txt\n")
        self.search()
        self.assertNotIn("hidden.txt", self.excluded_rows())
        self.assertNotIn(marker.encode(), self.blob())
        self.assertNotIn(TOKEN.encode(), self.blob())
        spans = self.sql("SELECT body FROM spans")
        self.assertFalse(any(marker in body or TOKEN in body for (body,) in spans))

    def test_full_checks_recheck_a_cached_excluded_file(self):
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"value {TOKEN}\n")
        self.count += 1
        self.search()
        _, warm = self.search()
        self.assertEqual(warm, {"scan": (self.count, self.count, 0), "verify": (self.count, self.count, 0)})
        _, full = self.search(full=True)
        self.assertEqual(full, {"scan": (self.count, 0, self.count), "verify": (self.count, 0, self.count)})
        self.assertIn("hidden.txt", self.excluded_rows())
        self.assertNotIn(TOKEN.encode(), self.blob())

    def test_schema_v5_without_excluded_cache_is_created(self):
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"value {TOKEN}\n")
        self.count += 1
        if PREVIOUS:
            subprocess.run(self.command("status", exe=PREVIOUS), check=True, capture_output=True, timeout=30)
        else:
            self.search()
            self.sql("DROP TABLE excluded_cache")
        names = {row[0] for row in self.sql("SELECT name FROM sqlite_master WHERE type='table'")}
        self.assertNotIn("excluded_cache", names)
        self.assertEqual(self.sql("PRAGMA user_version"), [(5,)])
        out, seen = self.search()
        self.assertNotIn("hidden.txt", out)
        self.assertNotIn(TOKEN, out)
        self.assertEqual(self.sql("PRAGMA user_version"), [(5,)])
        self.assertEqual([row[1] for row in self.sql("PRAGMA table_info(excluded_cache)")],
                         ["path", "content_sha256", "reason", "rule", "line", "rules_hash"])
        self.assertEqual(self.excluded_rows()["hidden.txt"][0], sha(hidden.read_bytes()))
        _, warm = self.search()
        self.assertEqual(warm["scan"][2], 0)
        self.assertNotIn(TOKEN.encode(), self.blob())

    def test_excluded_bytes_changed_between_scan_and_verify(self):
        hidden = self.root / "hidden.txt"
        hidden.write_text(f"value {TOKEN}\n")
        self.count += 1
        self.search()

        def now_passes():
            hidden.write_text("listed_names\n")

        code, out, errors = self.confirm("rebuild", before=now_passes)
        self.assertNotEqual(code, 0)
        self.assertFalse(out)
        self.assertIn(b"snapshot_changed", errors)
        self.assertNotIn("hidden.txt", self.stored())

        hidden.write_text(f"value {TOKEN}\n")
        self.search()
        other = "gh" + "p_" + "B" * 36

        def still_excluded():
            hidden.write_text(f"value {other}\n")

        code, out, errors = self.confirm("rebuild", before=still_excluded)
        self.assertEqual(code, 0, errors)
        self.assertNotIn(TOKEN.encode(), self.blob())
        self.assertNotIn(other.encode(), self.blob())
        listed = json.loads(subprocess.check_output(
            self.command("status", "--excluded"), text=True, timeout=30))
        self.assertIn({"path": "hidden.txt", "reason": "secret", "rule": "github_token", "line": 1},
                      listed["excluded_entries"])
        self.assertEqual(self.excluded_rows()["hidden.txt"][0], sha(hidden.read_bytes()))

    def test_renamed_excluded_file_prunes_the_old_path(self):
        hidden = self.root / "hidden.txt"
        renamed = self.root / "moved.txt"
        hidden.write_text(f"value {TOKEN}\n")
        self.count += 1
        self.search()
        self.assertIn("hidden.txt", self.excluded_rows())
        hidden.rename(renamed)
        out, seen = self.search()
        self.assertNotIn("hidden.txt", out)
        self.assertNotIn("moved.txt", out)
        self.assertNotIn(TOKEN, out)
        self.assertNotIn("hidden.txt", self.excluded_rows())
        self.assertEqual(self.excluded_rows()["moved.txt"][0], sha(renamed.read_bytes()))
        self.assertEqual(seen["scan"][0], self.count)
        self.assertNotIn(TOKEN.encode(), self.blob())

    def test_concurrent_queries_agree(self):
        self.search()
        self.sql("DELETE FROM stat_cache")
        command = self.command("context", "--task", "present_names", "--compact", "--grouped", "--json")
        children = [subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE) for _ in range(6)]
        results = [(child.communicate(timeout=30)[0], child.returncode) for child in children]
        self.assertEqual({code for _, code in results}, {0})
        self.assertEqual(len({out for out, _ in results}), 1)
        self.missed(self.search()[1], 0)


if __name__ == "__main__":
    unittest.main()
