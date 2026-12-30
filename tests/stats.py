#!/usr/bin/env python3
"""stats counts bytes only, says what it compares with, and can never affect an answer."""
import contextlib
import json
import os
try:
    import pty
except ImportError:
    pty = None
import sqlite3
import subprocess
import time
import unittest

from support import ProjectTest

BIG = "def needle_function():\n    return 1\n" + "# filler line that is not found\n" * 400


class Stats(ProjectTest):
    def setUp(self):
        super().setUp()
        self.write("a.py", BIG)
        self.write("b.py", "x = needle_function()\n")

    @property
    def file(self):
        return next(self.state.glob("*/index.sqlite")).with_name("stats.sqlite")

    def ask(self, **options):
        return self.run_cli("context", "--task", "needle_function", **options)

    def test_counts_and_baselines(self):
        self.assertEqual(self.cli("stats")["reason"], "no_statistics")
        self.assertEqual(list(self.state.glob("*/*")), [])
        first, second = self.ask(), self.ask()
        failed = self.run_cli("context", "--task", "x", "--anchor", "missing.py")
        self.assertEqual(failed.returncode, 1)
        report = self.cli("stats")
        total = report["total"]
        served = len(first.stdout) + len(second.stdout) + len(failed.stderr)
        both = sum((self.root / f).stat().st_size for f in ("a.py", "b.py"))
        self.assertEqual((total["queries"], total["errors"], total["sessions"]), (3, 1, 1))
        self.assertEqual((total["served_bytes"], total["served_tokens"]), (served, served // 4))
        self.assertEqual((total["baseline_bytes"], total["baseline_tokens"]), (2 * both, 2 * both // 4))
        self.assertLess(total["top_file_bytes"], total["baseline_bytes"])
        self.assertEqual(report["operations"]["context"]["queries"], 3)
        self.assertEqual(report["sessions"][0]["served_bytes"], served)

    def test_savings_can_be_negative(self):
        self.write("a.py", "needle_function = 1\n")
        self.ask()
        self.assertLess(self.cli("stats")["total"]["saved_tokens"], 0)

    def test_every_kind_of_answer_has_a_baseline(self):
        size = (self.root / "a.py").stat().st_size
        self.cli("slice", "--symbol", "needle_function")
        self.assertEqual(self.cli("stats")["operations"]["slice"]["baseline_bytes"], size)
        for flags in (["--compact"], ["--compact", "--grouped"]):
            before = self.cli("stats")["total"]["baseline_bytes"]
            self.cli("context", "--task", "needle_function", *flags)
            self.assertGreaterEqual(self.cli("stats")["total"]["baseline_bytes"] - before, size)

    def test_mcp_counts_every_line_it_sends(self):
        self.call("context", task="needle_function")
        self.call("context", task="needle_function", nothing=1, error="invalid_arguments")
        reply = self.call("stats")
        self.assertEqual((reply["total"]["queries"], reply["total"]["errors"], reply["total"]["sessions"]), (2, 1, 2))
        self.tools()
        report = self.cli("stats")
        self.assertGreater(report["operations"]["tools/list"]["served_bytes"], 1000)
        self.assertEqual(report["operations"]["tools/list"]["queries"], 0)
        self.assertEqual({s["source"] for s in report["sessions"]}, {"mcp"})

    def test_errors_in_the_arguments_are_counted(self):
        bad = (["--bad", "1"], ["--task"], ["--task", "x", "--budget-bytes", "0"], [])
        for flags in bad:
            self.assertEqual(self.run_cli("context", *flags).returncode, 1)
        self.assertFalse(self.state.exists())
        self.ask()
        sent = sum(len(self.run_cli("context", *flags).stderr) for flags in bad)
        self.cli("status", "--bad", "1", error="invalid_arguments")
        done = subprocess.run([self.exe, "slice", f"--root={self.root}", f"--state-dir={self.state}", "--nothing"], capture_output=True)
        self.assertEqual(done.returncode, 1)
        report = self.cli("stats")
        self.assertEqual((report["total"]["queries"], report["total"]["errors"]), (6, 5))
        self.assertEqual(report["operations"]["context"]["errors"], 4)
        self.assertGreater(report["operations"]["context"]["served_bytes"], sent)
        self.assertEqual(report["operations"]["slice"], {"queries": 1, "errors": 1, "served_bytes": len(done.stderr), "baseline_bytes": 0})
        home = {**os.environ, "HOME": str(self.base / "home")}
        (self.base / "home").mkdir()
        plain = [self.exe, "context", "--root", self.root]
        for flags, errors in (["--bad"], None), (["--task", "needle_function"], 0), (["--bad"], 1):
            subprocess.run([*plain, *flags], capture_output=True, env=home)
            out = json.loads(subprocess.run([self.exe, "stats", "--root", self.root], capture_output=True, env=home).stdout)
            self.assertEqual(out.get("total", {}).get("errors"), errors)

    def test_mcp_errors_before_a_query_are_counted(self):
        self.call("append_nothing", error="invalid_tool")
        report = self.cli("stats")
        self.assertEqual((report["total"]["queries"], report["total"]["errors"]), (0, 1))
        self.assertGreater(report["operations"]["tools/call"]["served_bytes"], 100)
        # More at once than the queue holds.
        for i in range(40):
            self.write(f"more{i}.py", BIG * 20)
        replies = self.session([("tools/call", {"name": "context", "arguments": {"task": "needle_function"}})] * 60,
                               timeout=180)
        busy = sum(reply.get("error", {}).get("data", {}).get("error") == "busy" for reply in replies)
        self.assertGreater(busy, 0)
        report = self.cli("stats")
        self.assertEqual((report["operations"]["context"]["queries"], report["operations"]["context"]["errors"]), (60, busy))

    def test_commands_that_end_together_are_all_counted(self):
        self.ask()
        db = sqlite3.connect(self.file, isolation_level=None)
        self.addCleanup(db.close)
        for _ in range(5):
            db.execute("BEGIN IMMEDIATE")
            child = subprocess.Popen(self.command("context", "--task", "needle_function"), stdout=subprocess.PIPE)
            child.stdout.readline()     # The answer comes first, so the count is waiting now.
            time.sleep(0.01)
            db.execute("COMMIT")
            child.communicate(timeout=20)
        self.assertGreaterEqual(self.cli("stats")["total"]["queries"], 5)

    @contextlib.contextmanager
    def server(self):
        with subprocess.Popen(self.command("mcp"), stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as server:
            server.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}}) + "\n")
            server.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
            server.stdin.flush()
            server.stdout.readline()
            yield server
            server.stdin.close()
            server.wait(20)

    def ask_server(self, server, number):
        server.stdin.write(json.dumps({"jsonrpc": "2.0", "id": number, "method": "tools/call",
                                       "params": {"name": "context", "arguments": {"task": "needle_function"}}}) + "\n")
        server.stdin.flush()
        self.assertIn("result", json.loads(server.stdout.readline()))
        time.sleep(0.2)      # The count is written after the answer.

    def test_a_session_that_could_not_be_stored_is_not_used_again(self):
        self.ask()
        db = sqlite3.connect(self.file, isolation_level=None)
        self.addCleanup(db.close)
        with self.server() as one, self.server() as two:
            db.execute("BEGIN")
            db.execute("SELECT * FROM total").fetchall()
            self.ask_server(one, 1)     # A reader lets it write, and not finish.
            db.execute("COMMIT")
            self.assertEqual(db.execute("SELECT queries,sessions FROM total").fetchall(), [(1, 1)])
            self.ask_server(two, 1)
            self.ask_server(one, 2)
            self.ask_server(one, 3)
        self.assertEqual(db.execute("SELECT queries FROM sessions WHERE mcp=1 ORDER BY id").fetchall(), [(1,), (2,)])
        self.assertEqual(db.execute("SELECT queries,sessions FROM total").fetchall(), [(4, 3)])

    def test_a_server_does_not_add_to_the_session_of_another(self):
        ask = self.ask_server
        with self.server() as server:
            ask(server, 1)
            self.file.unlink()      # What a purge does.
            self.ask()
            ask(server, 2)
            sessions = self.cli("stats")["sessions"]
            self.assertEqual(sorted((s["source"], s["queries"]) for s in sessions), [("cli", 1), ("mcp", 1)])
            with sqlite3.connect(self.file) as db:
                db.execute("DELETE FROM sessions WHERE mcp=1")
            ask(server, 3)
            sessions = self.cli("stats")["sessions"]
            self.assertEqual(sorted((s["source"], s["queries"]) for s in sessions), [("cli", 1), ("mcp", 1)])

    def test_sessions_end_after_a_pause_and_old_ones_stay_in_the_total(self):
        self.ask()
        for _ in range(24):
            with sqlite3.connect(self.file) as db:
                db.execute("UPDATE sessions SET last=last-1801")
            self.ask()
        report = self.cli("stats")
        self.assertEqual((report["total"]["sessions"], report["total"]["queries"], len(report["sessions"])), (25, 25, 5))
        with sqlite3.connect(self.file) as db:
            self.assertLessEqual(db.execute("SELECT count(*) FROM sessions").fetchone()[0], 20)
        self.assertLessEqual(len(self.run_cli("stats").stdout), 4096)

    def test_no_text_or_path_is_stored(self):
        self.run_cli("context", "--task", "needle_function secret_question", "--anchor", "a.py")
        self.run_cli("slice", "--path", "private_name.py")
        data = self.file.read_bytes()
        for text in (b"needle", b"secret_question", b"a.py", b"private_name", str(self.root).encode()):
            self.assertNotIn(text, data)

    def test_problems_with_the_file_never_change_an_answer(self):
        want = json.loads(self.ask().stdout)["evidence"][0]["path"]
        outside = self.base / "outside"
        outside.write_text("keep")

        def locked():
            db = sqlite3.connect(self.file, isolation_level=None)
            self.addCleanup(db.close)
            db.execute("BEGIN EXCLUSIVE")

        def newer():
            db = sqlite3.connect(self.file)
            try:
                db.execute("PRAGMA user_version=99")
                db.commit()
            finally:
                db.close()
        cases = {
            "corrupt": lambda: self.file.write_bytes(b"not a database" * 100),
            "empty": lambda: self.file.write_bytes(b""),
            "newer": newer,
            "read_only": lambda: self.file.chmod(0o400),
            "directory": lambda: self.file.mkdir(),
            **({"fifo": lambda: os.mkfifo(self.file)} if hasattr(os, "mkfifo") else {}),
            "symlink": lambda: self.file.symlink_to(outside),
            "locked": locked,
        }
        for name, damage in cases.items():
            with self.subTest(name):
                if self.file.is_dir():
                    self.file.rmdir()
                for _ in range(20):
                    try:
                        if os.name == "nt" and self.file.is_file():
                            self.file.chmod(0o600)
                        self.file.unlink(missing_ok=True)
                        break
                    except PermissionError:
                        time.sleep(0.05)
                else:
                    self.file.unlink(missing_ok=True)
                if name in ("newer", "read_only", "locked"):
                    self.ask()
                damage()
                begin = time.monotonic()
                result = self.ask()
                self.assertLess(time.monotonic() - begin, 2)
                self.assertEqual((result.returncode, result.stderr), (0, b""))
                self.assertEqual(json.loads(result.stdout)["evidence"][0]["path"], want)
                report = self.cli("stats")
                self.assertIn("available", report)
                if name in ("corrupt", "newer", "symlink", "fifo", "directory", "locked"):
                    self.assertFalse(report["available"])
        self.assertEqual(outside.read_text(), "keep")

    def test_numbers_that_cannot_be_right_are_refused(self):
        want = json.loads(self.ask().stdout)["evidence"][0]["path"]
        good = self.file.read_bytes()
        for value in ("-9223372036854775808", "9223372036854775807", "-1", "9007199254740993", "1e300", "'text'", "x'00'"):
            for table, column in (("total", "served"), ("total", "whole"), ("total", "since"), ("operations", "queries"), ("sessions", "top"), ("sessions", "last")):
                with self.subTest(value, column=f"{table}.{column}"):
                    self.file.write_bytes(good)
                    with contextlib.closing(sqlite3.connect(self.file, isolation_level=None)) as db:
                        db.execute(f"UPDATE {table} SET {column}={value}")
                    report = self.cli("stats")
                    self.assertEqual((report["available"], report.get("reason")), (False, "statistics_unreadable"))
        self.file.write_bytes(good)
        with contextlib.closing(sqlite3.connect(self.file, isolation_level=None)) as db:
            db.execute("UPDATE total SET top=whole+100")    # The first file is one of them all.
        self.assertEqual(self.cli("stats")["reason"], "statistics_unreadable")
        # Counting goes on, and an answer never depends on it.
        self.assertEqual(json.loads(self.ask().stdout)["evidence"][0]["path"], want)
        self.file.write_bytes(good)
        self.assertTrue(self.cli("stats")["available"])

    def test_it_can_be_turned_off_and_purge_forgets_it(self):
        self.ask(env={**os.environ, "BRANCHLORE_STATS": "0"})
        self.assertFalse(self.file.exists())
        self.assertFalse(self.cli("stats", env={**os.environ, "BRANCHLORE_STATS": "0"})["recording"])
        self.ask()
        self.assertTrue(self.file.exists())
        if pty is None:
            self.skipTest("interactive confirmation needs a POSIX pseudo-terminal")
        master, slave = pty.openpty()
        with subprocess.Popen(self.command("purge"), stdin=slave, stderr=slave, stdout=subprocess.DEVNULL) as child:
            text = b""
            while b"Confirm: " not in text:
                text += os.read(master, 8192)
            os.write(master, b"yes\n")
            self.assertEqual(child.wait(20), 0)
        os.close(master)
        os.close(slave)
        self.assertFalse(self.file.exists())

    def test_the_index_keeps_its_version(self):
        self.ask()
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            self.assertEqual(db.execute("PRAGMA user_version").fetchone()[0], 5)

    def test_a_locked_file_does_not_hold_back_an_answer(self):
        self.ask()
        db = sqlite3.connect(self.file, isolation_level=None)
        self.addCleanup(db.close)
        db.execute("BEGIN EXCLUSIVE")
        # Each of these waits for the file. The answer to the first request must not wait for all of them.
        for name, params, error in (("tools/list", {}, None), ("tools/call", {"name": "none"}, "invalid_tool")):
            with self.subTest(name):
                messages = [("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}),
                            ("tools/call", {"name": "context", "arguments": {"task": "needle_function"}})] + [(name, params)] * 60
                lines = [{"id": i, "method": method, "params": value} for i, (method, value) in enumerate(messages)]
                lines.insert(1, {"method": "notifications/initialized"})
                result = subprocess.run(self.command("mcp"), capture_output=True, timeout=60, text=True,
                                        input="".join(json.dumps({"jsonrpc": "2.0", **line}) + "\n" for line in lines))
                order = [json.loads(line)["id"] for line in result.stdout.splitlines()]
                self.assertEqual(sorted(order), list(range(62)))
                self.assertLess(order.index(1), 45, order)


if __name__ == "__main__":
    unittest.main()
