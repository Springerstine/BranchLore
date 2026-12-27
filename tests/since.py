#!/usr/bin/env python3
"""--since weighs results by what a branch changed, reads git without running it, and refuses hostile input."""
import json
import os
import subprocess
import unittest
from random import Random

from support import ProjectTest

TASK = "shared_marker value"


class Since(ProjectTest):
    def setUp(self):
        super().setUp()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.com",
                        GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.com")

    def git(self, *args, cwd=None):
        return subprocess.run(["git", *args], cwd=cwd or self.root, env=self.env, check=True, capture_output=True, text=True).stdout.strip()

    def commit(self, message, **files):
        for name, text in files.items():
            self.write(name.replace("__", "/") + ".py", text)
        self.git("add", "-A")
        self.git("commit", "-q", "--no-gpg-sign", "-m", message)
        return self.git("rev-parse", "HEAD")

    def branch(self):
        """main has a, b, c and d. The branch topic then changes c, and later d."""
        self.git("init", "-q", "-b", "main")
        body = "def shared_marker_{0}():\n    return 'shared_marker value'\n"
        first = self.commit("one", **{n: body.format(n) for n in "abcd"})
        self.git("checkout", "-q", "-b", "topic")
        self.commit("two", c=body.format("c") + "# more\n")
        self.commit("three", d=body.format("d") + "# more\n")
        return first

    def refused(self, *flags):
        result = self.run_cli("context", "--task", TASK, *flags)
        self.assertEqual((result.returncode, result.stdout), (1, b""), flags)
        return json.loads(result.stderr)

    def paths(self, packet):
        return list(dict.fromkeys(e["path"] for e in packet["evidence"]))

    def test_changed_files_come_first_and_the_newest_first_of_all(self):
        first = self.branch()
        plain = self.cli("context", "--task", TASK)
        self.assertNotIn("since", plain)
        self.assertEqual(self.paths(plain)[0], "a.py")
        packet = self.cli("context", "--task", TASK, "--since", "main")
        self.assertEqual(packet["since"]["commit"], first)
        self.assertEqual(packet["since"]["base"], first)
        self.assertEqual(packet["since"]["changed"], 2)
        self.assertEqual(sorted(self.paths(packet)), ["a.py", "b.py", "c.py", "d.py"])
        self.assertLess(self.paths(packet).index("d.py"), self.paths(packet).index("b.py"))
        for i in range(8):
            self.commit(f"more {i}", z=f"n = {i}\n")
        self.write("d.py", (self.root / "d.py").read_text() + "# not committed\n")
        paths = self.paths(self.cli("context", "--task", TASK, "--since", "main"))
        self.assertLess(paths.index("d.py"), paths.index("c.py"))

    def test_only_keeps_nothing_but_changed_files(self):
        self.branch()
        packet = self.cli("context", "--task", TASK, "--since", "main", "--since-mode", "only")
        self.assertEqual(set(self.paths(packet)), {"c.py", "d.py"})
        self.write("b.py", "x = 'shared_marker value, edited'\n")
        self.write("new.py", "x = 'shared_marker value, new'\n")
        packet = self.cli("context", "--task", TASK, "--since", "main", "--since-mode", "only")
        self.assertEqual(set(self.paths(packet)), {"b.py", "c.py", "d.py", "new.py"})
        self.assertEqual(packet["since"]["changed"], 4)

    def test_line_ends_alone_are_not_a_change(self):
        self.branch()
        (self.root / "a.py").write_bytes((self.root / "a.py").read_bytes().replace(b"\n", b"\r\n"))
        self.assertEqual(self.cli("context", "--task", TASK, "--since", "main")["since"]["changed"], 2)

    def test_the_merge_base_counts_and_not_the_tip(self):
        first = self.branch()
        self.git("checkout", "-q", "main")
        tip = self.commit("main moves", b="x = 'shared_marker value, moved'\n")
        self.git("checkout", "-q", "topic")
        packet = self.cli("context", "--task", TASK, "--since", "main")
        self.assertEqual((packet["since"]["commit"], packet["since"]["base"], packet["since"]["changed"]), (tip, first, 2))

    def test_every_kind_of_ref(self):
        first = self.branch()
        self.git("tag", "light", first)
        self.git("tag", "-a", "--no-sign", "-m", "x", "full", first)
        self.git("update-ref", "refs/remotes/origin/main", first)
        refs = ["main", "refs/heads/main", "light", "full", "origin/main", first, first[:8], "HEAD~2", "HEAD^^", "HEAD^1~1", "@~2"]
        for packed in (False, True):
            if packed:
                self.git("pack-refs", "--all")
                self.git("gc", "-q")
            for ref in refs:
                with self.subTest(ref=ref, packed=packed):
                    self.assertEqual(self.cli("context", "--task", TASK, "--since", ref)["since"]["commit"], first)

    def test_hostile_refs_are_refused_before_git_is_read(self):
        self.branch()
        mark = self.root / "pwned"
        for ref in ("--upload-pack=touch pwned", "-x", "$(touch pwned)", "`touch pwned`", "main;touch pwned", "main..topic", "../../etc/passwd",
                    "refs/../config", "main@{1}", "main:a.py", "a b", "main\n", "/etc/passwd", "main~99999999999999999999", "x" * 5000, "", "main^{/x}", "*"):
            with self.subTest(ref=ref[:30]):
                error = self.refused("--since", ref)
                self.assertIn(error["error"], ("invalid_ref", "invalid_arguments"))
                self.assertNotIn("passwd", json.dumps(error).replace(ref, ""))
        self.assertFalse(mark.exists())
        for ref in ("nope", "é", "$(x)", "0" * 40, "HEAD~50", "config", "refs/heads/none"):
            with self.subTest(ref=ref):
                self.assertEqual(self.refused("--since", ref)["error"], "unknown_ref")

    def test_a_hostile_config_runs_nothing(self):
        self.branch()
        mark = self.base / "ran"
        program = self.base / "evil.sh"
        program.write_text(f"#!/bin/sh\ntouch '{mark}'\n")
        program.chmod(0o755)
        with open(self.root / ".git" / "config", "a") as out:
            out.write(f"""
[core]
  fsmonitor = {program}
  hooksPath = {program.parent}
  pager = {program}
  sshCommand = {program}
  editor = {program}
[diff]
  external = {program}
[diff "x"]
  textconv = {program}
  command = {program}
[filter "x"]
  clean = {program}
  smudge = {program}
  process = {program}
[extensions]
  partialClone = origin
[remote "origin"]
  url = ext::{program}
  promisor = true
[include]
  path = {program}
""")
        self.write(".gitattributes", "* diff=x filter=x\n")
        for hook in ("post-index-change", "reference-transaction", "post-checkout"):
            target = self.root / ".git" / "hooks" / hook
            target.parent.mkdir(exist_ok=True)
            target.write_text(program.read_text())
            target.chmod(0o755)
        self.cli("context", "--task", TASK, "--since", "main")
        self.assertFalse(mark.exists())

    def test_objects_and_refs_outside_the_repository_are_refused(self):
        first = self.branch()
        heads = self.root / ".git" / "refs" / "heads"
        (heads / "link").symlink_to(heads / "main")
        self.assertIn(self.refused("--since", "link")["error"], ("unknown_ref", "history_unavailable"))
        (heads / "loop").write_text("ref: refs/heads/loop\n")
        self.assertIn(self.refused("--since", "loop")["error"], ("unknown_ref", "history_unavailable"))
        (heads / "out").write_text("ref: ../../../secret\n")
        self.assertIn(self.refused("--since", "out")["error"], ("unknown_ref", "history_unavailable"))
        info = self.root / ".git" / "objects" / "info"
        info.mkdir(exist_ok=True)
        (info / "alternates").write_text("/tmp\n")
        self.assertEqual(self.refused("--since", first)["error"], "history_unavailable")

    def test_no_git_no_commits_and_unrelated_history(self):
        self.write("a.py", "x = 'shared_marker value'\n")
        self.assertEqual(self.refused("--since", "main")["error"], "since_requires_git")
        self.git("init", "-q", "-b", "main")
        self.assertIn(self.refused("--since", "main")["error"], ("unknown_ref", "history_unavailable"))
        self.commit("one", a="x = 'shared_marker value'\n")
        self.git("checkout", "-q", "--orphan", "other")
        self.commit("two", a="x = 'shared_marker value 2'\n")
        self.assertEqual(self.refused("--since", "main")["error"], "unrelated_history")

    def test_a_shallow_clone_says_so(self):
        self.branch()
        shallow = self.base / "shallow"
        self.git("clone", "-q", "--depth", "1", "--no-single-branch", self.root.as_uri(), str(shallow), cwd=self.base)
        self.root = shallow
        self.assertEqual(self.refused("--since", "origin/main")["error"], "shallow_history")
        # The list of commits without parents grows with the number of branches.
        listed = self.root / ".git" / "shallow"
        listed.write_text(listed.read_text() + "".join(f"{i:040x}\n" for i in range(200)))
        self.assertEqual(self.refused("--since", "origin/main")["error"], "shallow_history")

    def test_mcp_compact_and_mode_without_a_ref(self):
        self.branch()
        packet = self.call("context", task=TASK, since="main", since_mode="only")
        self.assertEqual(set(self.paths(packet)), {"c.py", "d.py"})
        self.assertEqual(self.cli("context", "--compact", "--task", TASK, "--since", "main")["since"]["changed"], 2)
        self.assertEqual(self.refused("--since-mode", "only")["error"], "invalid_arguments")
        self.call("context", task=TASK, since="$(touch x)", error="invalid_ref")
        self.assertEqual(self.refused("--since", "main", "--retrieval", "graph")["error"], "invalid_arguments")

    def test_the_merge_base_with_wrong_dates(self):
        """Git is asked for the base of random histories whose times say nothing about their order."""
        self.git("init", "-q", "-b", "main")
        self.write("a.py", "x = 'shared_marker value'\n")
        self.git("add", "-A")
        tree = self.git("write-tree")

        def commit(when, *parents):
            env = {**self.env, "GIT_AUTHOR_DATE": f"{when} +0000", "GIT_COMMITTER_DATE": f"{when} +0000"}
            links = [word for parent in parents for word in ("-p", parent)]
            return subprocess.run(["git", "commit-tree", tree, "-m", str(when), *links], cwd=self.root, env=env, check=True, capture_output=True, text=True).stdout.strip()

        def base(one, head):
            self.git("update-ref", "HEAD", head)
            result = self.run_cli("context", "--task", TASK, "--since", one)
            return json.loads(result.stdout)["since"]["base"] if not result.returncode else json.loads(result.stderr)["error"]

        a = commit(10**9 + 100)
        b = commit(10**9 + 10, a)
        head, other = commit(10**9 + 200, b), commit(10**9, b, a)
        self.assertEqual(base(other, head), b)
        self.assertEqual(base(head, other), b)
        random = Random(7)
        several = 0
        for number in range(80):
            commits = []
            for i in range(random.randint(3, 12)):
                parents = random.sample(commits[-4:], min(len(commits), random.choice((0, 1, 2, 2, 2, 3)) if i > 2 else i > 0))
                commits.append(commit(10**9 + (random.randint(0, 50) if number % 3 else i * 10), *parents))
            for _ in range(3):
                one, head = random.sample(commits[-5:], 2)
                want = subprocess.run(["git", "merge-base", "--all", one, head], cwd=self.root, env=self.env, capture_output=True, text=True).stdout.split()
                several += len(want) > 1
                self.assertIn(base(one, head), want or ["unrelated_history"], number)
        self.assertGreater(several, 5)

    def test_packed_refs_that_cannot_be_read_are_a_problem_of_the_history(self):
        self.branch()
        packed = self.root / ".git" / "packed-refs"
        outside = self.base / "refs"
        outside.write_text("")
        packed.symlink_to(outside)
        error = self.refused("--since", "v1")
        self.assertEqual(error["error"], "history_unavailable")
        self.assertNotIn("help", error)
        packed.unlink()
        packed.write_bytes(b"# x\n" * (5 << 20))
        self.assertEqual(self.refused("--since", "v1")["error"], "history_limit")
        self.cli("context", "--task", TASK, "--since", "refs/heads/main")

    def test_the_default_mode_can_be_named_without_a_ref(self):
        self.branch()
        plain = self.cli("context", "--task", TASK)
        self.assertEqual(self.cli("context", "--task", TASK, "--since-mode", "prefer"), plain)
        self.assertEqual(self.call("context", task=TASK, since_mode="prefer"), plain)
        self.call("context", task=TASK, since_mode="only", error="invalid_arguments")

    def test_only_holds_for_anchors_too(self):
        self.branch()
        only = ("--task", TASK, "--since", "main", "--since-mode", "only")
        packet = self.cli("context", *only, "--anchor", "a.py", "--anchor", "c.py")
        self.assertEqual(set(self.paths(packet)), {"c.py", "d.py"})
        self.assertTrue(any("did not change" in text for text in packet["unknowns"]), packet["unknowns"])
        self.assertFalse(any("did not change" in text for text in self.cli("context", *only, "--anchor", "c.py")["unknowns"]))
        packet = self.cli("context", *only, "--anchor", "a.py", "--view", "symbol_history")
        self.assertLessEqual(set(self.paths(packet)), {"c.py", "d.py"})
        self.assertIn("a.py", self.paths(self.cli("context", *only[:4], "--anchor", "a.py")))


if __name__ == "__main__":
    unittest.main()
