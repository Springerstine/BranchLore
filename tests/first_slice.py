import json
import math
import os
from pathlib import Path
import select
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import unittest

EXE = sys.argv.pop(1)
MODEL = None
if len(sys.argv) > 2 and sys.argv[1] == "--model":
    del sys.argv[1]
    MODEL = sys.argv.pop(1)
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "eval"))
from exact_edit import replace_exact
from support import state_is_private

CASES = json.loads((HERE.parent / "eval/development.json").read_text())
VERSION = "2025-06-18"


class Slice(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.state = self.base / "state"
        self.root = shutil.copytree(HERE / "fixtures/registry", self.base / "sample")

    def command(self, op, *args):
        extra = []
        if op == "mcp" and "--compact" not in args and "--grouped" not in args and "--mcp-full" not in args:
            extra = ["--mcp-full"]
        return [EXE, op, "--root", str(self.root), "--state-dir", str(self.state), *extra, *args]

    def cli(self, op, *args, error=None):
        result = subprocess.run(self.command(op, "--json", *args), capture_output=True,
                                timeout=180 if MODEL and MODEL in args else 10)
        if error:
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)
            self.assertEqual(json.loads(result.stderr)["error"], error)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        data = json.loads(result.stdout)
        if "cost" in data:
            self.assertLessEqual(len(result.stdout), data["cost"]["limit"])
        return data

    def query(self, task, *args, **kwargs):
        return self.cli("context", "--task", task, "--budget-bytes",
                        str(CASES["budget"]["bytes"]), *args, **kwargs)

    def test_01_cross_file_lookup(self):
        for key in ("lookup", "rename"):
            case = CASES["registry"][key]
            packet = self.query(case["task"])
            self.assertTrue(set(case["paths"]) <= {e["path"] for e in packet["evidence"]})
            self.assertEqual(packet["checks"], [])
            self.assertEqual(packet["decisions"], [])

    def git(self, *args, root=None):
        env = {"PATH": os.environ["PATH"], "HOME": str(self.base),
               "GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull}
        return subprocess.check_output(
            ["git", "--no-pager", "-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
             "-c", "core.hooksPath=/dev/null", *args],
            env=env, cwd=root or self.root, timeout=5, text=True).strip()

    def revisions(self):
        self.git("init", "-q", "--template=", "-b", "main")
        self.git("add", ".")
        self.git("commit", "-qm", "Original registry")
        (self.root / "entries/alpha.txt").write_text("Updated entry\n")
        self.git("commit", "-qam", "Update body")
        self.assertEqual(self.git("rev-list", "--count", "HEAD"), "2")

    def check_span(self, packet, case, replacement=False):
        span = packet["evidence"][0]
        self.assertEqual(span["kind"], "source")
        self.assertEqual(span["path"], case["path"])
        self.assertEqual(span["start"], case["line"])
        self.assertEqual(span["end"], case["line"])
        text = case["replacement" if replacement else "text"]
        self.assertEqual(span["text"], text)
        self.assertEqual((self.root / span["path"]).read_bytes().splitlines()[span["start"] - 1],
                         text.encode())
        return span["handle"]

    def stale(self, *handles):
        args = [item for h in handles for item in ("--handle", h)]
        result = subprocess.run(self.command("expand", "--json", "--budget-bytes", "4096", *args),
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 1, result.stderr)
        packet = json.loads(result.stdout)
        self.assertEqual(packet["errors"], [{"error": "stale_handle", "handle": h} for h in handles])
        self.assertEqual(packet["evidence"], [])

    def registry_flow(self, source):
        case = CASES["registry"]["exact"]
        before = self.cli("index")
        self.assertEqual(before["source"], source)
        initial = self.query(case["task"])
        self.assertEqual(initial["mode"], "lexical_only")
        self.assertEqual(initial["reason"], "model_not_configured")
        handle = self.check_span(initial, case)
        self.check_span(self.cli("expand", "--handle", handle, "--budget-bytes", "4096"), case)
        self.assertEqual(before, self.cli("status"))
        target = self.root / case["path"]
        original = target.read_bytes()
        changed = original.replace(case["text"].encode(), CASES["registry"]["replacement"].encode())
        target.write_bytes(changed)
        updated = self.query(case["task"])
        self.check_span(updated, dict(case, replacement=CASES["registry"]["replacement"]), True)
        self.assertNotEqual(updated["snapshot"], initial["snapshot"])
        self.stale(handle)
        target.write_bytes(original)
        self.assertEqual(self.cli("status")["snapshot"], initial["snapshot"])
        self.stale(handle)
        self.mcp_flow(case, target, changed)

    def test_file_only(self):
        self.git("init", "-q", "--template=", root=self.base)
        (self.base / "outside").write_text("stale outside parent")
        self.registry_flow("files")

    def test_git(self):
        self.revisions()
        history = self.query("entry", "--view", "symbol_history", "--anchor", "entries/alpha.txt")
        self.assertTrue(history["git_history"]["complete"])
        self.assertEqual(history["git_history"]["revisions"][0]["commit"], self.git("rev-parse", "HEAD"))
        self.registry_flow("git")
        dirty = self.cli("status")
        self.git("add", "check.txt")
        self.assertNotEqual(dirty["snapshot"], self.cli("status")["snapshot"])
        staged = self.cli("status")
        self.git("switch", "-qc", "other")
        self.assertNotEqual(staged["snapshot"], self.cli("status")["snapshot"])

    def test_body_edit(self):
        self.root = shutil.copytree(HERE / "fixtures/body-edit", self.base / "body")
        case = CASES["body-edit"]
        path = self.root / case["path"]
        original = path.read_bytes()
        packet = self.query(case["task"])
        handle = self.check_span(packet, case)
        stamp = path.stat().st_mtime_ns
        edited = replace_exact(path.read_bytes(), expected=original,
                               old=packet["evidence"][0]["text"], new=case["replacement"])
        path.write_bytes(edited)
        os.utime(path, ns=(stamp, stamp))
        self.check_span(self.query(case["updated_task"]), case, True)
        self.assertEqual(self.query(case["task"])["evidence"], [])
        self.stale(handle)

    def test_isolation_and_eligibility(self):
        self.revisions()
        (self.root / ".gitignore").write_text("ignored.*\ncache/\n**/hidden.txt\n")
        (self.root / ".git/info").mkdir(exist_ok=True)
        (self.root / ".git/info/exclude").write_text("scratch.txt\n")
        for name in ("ignored.txt", "cache/file", "entries/hidden.txt", "hidden.txt", "scratch.txt",
                     ".env", "credentials.json", "secret.key", "build/out", "vendor/item", "a.log"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.write_text("forbiddenMarker")
        (self.root / "opaque").write_bytes(b"forbiddenMarker\0")
        (self.root / "unrelated.txt").write_text("-----" + "BEGIN " + "PRIVATE " + "KEY-----\nforbiddenMarker")
        sentinel = self.base / "sentinel"
        sentinel.write_text("forbiddenMarker")
        (self.root / "link").symlink_to(sentinel)
        (self.root / "loop").symlink_to(self.base)
        self.assertEqual(self.query("forbiddenMarker")["evidence"], [])
        path = self.root / "unicode.unknown"
        path.write_text('markerOne "caf\u00e9" \U0001f331\n')
        packet = self.query("markerOne")
        self.assertEqual(packet["evidence"][0]["text"], path.read_text().strip())
        first = self.cli("status")
        other = self.base / "another/sample"
        other.mkdir(parents=True)
        self.root = other
        (other / path.name).write_text("markerTwo\n")
        self.assertNotEqual(first["project"], self.cli("status")["project"])
        self.assertEqual(self.query("markerOne")["evidence"], [])
        self.assertEqual(self.query("markerTwo")["evidence"][0]["text"], "markerTwo")
        self.stale(packet["evidence"][0]["handle"], "missing")
        self.assertTrue(state_is_private(self.state))
        self.state = other / "state"
        self.cli("index", error="state_inside_root")
        self.assertFalse(self.state.exists())

    def test_secret_filter_indexes_marker_source_and_hides_credentials(self):
        marker = "PRIVATE" + " KEY-----"
        (self.root / "scanner.cpp").write_text('auto blocked = text.find("' + marker + '");\n')
        pem = "-----" + "BEGIN " + "PRIVATE " + "KEY-----\n" + ("A" * 32) + "\n-----" + "END " + "PRIVATE " + "KEY-----\n"
        (self.root / "real.pem.txt").write_text(pem)
        aws = "AKIA" + "IOSFODNN7EXAMPLE"
        gh = "ghp_" + ("A" * 36)
        openai = "sk-" + "proj-" + ("B" * 24)
        jwt = "eyJ" + "hbGciOiJIUzI1NiJ9" + "." + "eyJmYWtlIjoxfQ" + "." + "sigvalue"
        db = "postgres" + "://fakeuser:" + "FakePass12345" + "@localhost/db"
        password = "pass" + "word" + " = " + '"' + "FakePassword123!" + '"'
        files = {
            "aws_key.py": "KEY = '" + aws + "'\n",
            "gh_token.py": "TOK" + "EN = '" + gh + "'\n",
            "openai_key.py": "KEY = '" + openai + "'\n",
            "jwt_sample.py": "TOK" + "EN = '" + jwt + "'\n",
            "db_url.py": "URL = '" + db + "'\n",
            "password_cfg.py": password + "\n",
        }
        for name, text in files.items():
            (self.root / name).write_text(text)
        packet = self.query("blocked")
        self.assertEqual(packet["evidence"][0]["path"], "scanner.cpp")
        self.assertEqual(self.query("forbiddenMarker")["evidence"], [])
        self.assertEqual(self.query(aws)["evidence"], [])
        self.assertEqual(self.query(gh)["evidence"], [])
        self.assertEqual(self.query("FakePass12345")["evidence"], [])
        self.assertEqual(self.query("FakePassword123")["evidence"], [])
        status = self.cli("status")
        self.assertGreaterEqual(status["excluded"], 7)

    def test_private_key_markers_fail_closed(self):
        begin = "-----" + "BEGIN "
        key = "PRIVATE " + "KEY-----"
        body = begin + "RSA " + key + "\\n" + ("B" * 24)
        cases = {
            "json_key.txt": '{"' + "sec" + 'ret": "' + begin + "OPENSSH " + key + '"}',
            "quoted.env.txt": 'KEY="' + begin + key + '\\n' + ("C" * 16) + '"\n',
            "bom.txt": "\ufeff" + begin + key + "\n",
            "cr_only.txt": "header\r" + begin + "EC " + key + "\rtrailer",
            "comment.txt": "# " + begin + key + "\n",
            "diff.txt": "+" + begin + key + "\n",
            "pgp.txt": "-----" + "BEGIN " + "PGP PRIVATE " + "KEY BLOCK-----\n",
            "quoted_marker.txt": "see " + begin + key + " in the docs\n",
        }
        for name, text in cases.items():
            (self.root / name).write_text(text)
        (self.root / "safe_refs.py").write_text(
            "password = os.environ['DB_PASSWORD']\n"
            "token = lookup()\n"
            "secret = '<placeholder>'\n"
            "api_key = '${API_KEY}'\n"
        )
        status = self.cli("status")
        self.assertGreaterEqual(status["excluded"], len(cases))
        self.assertEqual(self.query("forbiddenMarker")["evidence"], [])
        self.assertEqual(self.query("safe_refs")["evidence"][0]["path"], "safe_refs.py")
        self.assertEqual(self.query("lookup")["evidence"][0]["path"], "safe_refs.py")

    def test_credential_formats_and_false_positives(self):
        hidden = {
            "json_password.json": '{"' + "pass" + 'word": "' + "FakePassword123!" + '"}\n',
            "compound.env": "DB_" + "PASSWORD" + "=" + "FakePassword123!" + "\n",
            "yaml_secret.yaml": "JWT_" + "SECRET" + ": " + "FakePassword123!" + "\n",
            "stripe.txt": "STRIPE_" + "API_KEY" + "=" + "FakePassword123!" + "\n",
            "asia.txt": "ASIA" + "IOSFODNN7EXAMPLE\n",
            "mongo.txt": "mongodb" + "+srv://user:" + "FakePass12345" + "@cluster/db\n",
            "rediss.txt": "REDISS" + "://user:" + "FakePass12345" + "@localhost/0\n",
            "amqps.txt": "amqps" + "://user:" + "FakePass12345" + "@localhost/vhost\n",
            "https.txt": "HTTPS" + "://user:" + "FakePass12345" + "@example.invalid/path\n",
        }
        visible = {
            "refs.py": "password = password\n" + "secret = config.secret\n",
            "lookup.py": "api_key = os.getenv('STRIPE_API_KEY')\n",
            "call.py": "token = load_token()\n",
            "place.py": "password = '<changeme>'\n",
        }
        for name, text in {**hidden, **visible}.items():
            (self.root / name).write_text(text)
        status = self.cli("status")
        self.assertGreaterEqual(status["excluded"], len(hidden))
        self.assertEqual(self.query("FakePassword123")["evidence"], [])
        self.assertEqual(self.query("FakePass12345")["evidence"], [])
        self.assertEqual(self.query("ASIA" + "IOSFODNN7EXAMPLE")["evidence"], [])
        self.assertEqual(self.query("config.secret")["evidence"][0]["path"], "refs.py")
        self.assertEqual(self.query("os.getenv")["evidence"][0]["path"], "lookup.py")
        self.assertEqual(self.query("load_token")["evidence"][0]["path"], "call.py")
        self.assertEqual(self.query("changeme")["evidence"][0]["path"], "place.py")

    def test_alphanumeric_assigned_secrets_are_excluded(self):
        hidden = {
            "quoted.py": "pass" + "word" + " = " + '"' + "CorrectHorseBattery" + '"\n',
            "json.json": '{"' + "pass" + 'word": "' + "FakePassword123" + '"}\n',
            "plain.env.txt": "DB_" + "PASSWORD" + "=" + "FakePassword123" + "\n",
            "yaml.yaml": "JWT_" + "SECRET" + ": " + "FakePassword123" + "\n",
        }
        visible = {
            "vars.py": "pass" + "word" + " = dbPassword\n" + "secret = config.secret\n",
            "env.py": "api_key = process.env.STRIPE_API_KEY\n",
            "lookup.py": "token = os.getenv('STRIPE_API_KEY')\n",
            "call.py": "token = load_token()\n",
            "place.py": "pass" + "word" + " = 'your_api_key'\n",
        }
        for name, text in {**hidden, **visible}.items():
            (self.root / name).write_text(text)
        status = self.cli("status")
        self.assertGreaterEqual(status["excluded"], len(hidden))
        self.assertEqual(self.query("CorrectHorseBattery")["evidence"], [])
        self.assertEqual(self.query("FakePassword123")["evidence"], [])
        self.assertEqual(self.query("dbPassword")["evidence"][0]["path"], "vars.py")
        self.assertEqual(self.query("config.secret")["evidence"][0]["path"], "vars.py")
        self.assertEqual(self.query("process.env")["evidence"][0]["path"], "env.py")
        self.assertEqual(self.query("os.getenv")["evidence"][0]["path"], "lookup.py")
        self.assertEqual(self.query("load_token")["evidence"][0]["path"], "call.py")
        self.assertEqual(self.query("your_api_key")["evidence"][0]["path"], "place.py")

    def test_quoted_and_unquoted_assigned_secret_boundaries(self):
        hidden = {
            "horse.py": "pass" + "word" + " = " + '"' + "correct" + "horse" + '"\n',
            "camel.py": "pass" + "word" + " = " + '"' + "correct" + "Horse" + '"\n',
            "snake.py": "pass" + "word" + " = " + '"' + "fake_" + "password_value" + '"\n',
            "dotted.py": "pass" + "word" + " = " + '"' + "fake." + "password.99" + '"\n',
            "dollar.py": "pass" + "word" + " = " + '"' + "$ecret" + "Value99" + '"\n',
            "broken.py": "pass" + "word" + " = " + '"' + "FakePass" + "(123" + '"\n',
            "environ.py": "pass" + "word" + " = " + '"' + "myenviron" + "secret" + '"\n',
            "plain.env.txt": "DB_" + "PASSWORD" + "=" + "Fake" + "Password123" + "\n",
        }
        visible = {
            "vars.py": "pass" + "word" + " = dbPassword\n" + "secret = config.secret\n",
            "env.py": "api_key = process.env.STRIPE_API_KEY\n",
            "lookup.py": "token = os.getenv('STRIPE_API_KEY')\n",
            "call.py": "token = load_token()\n",
            "place.py": "pass" + "word" + " = 'your_api_key'\n" + "secret = 'changeme'\n",
            "ident.py": "pass" + "word" + " = DefaultPassword\n",
        }
        for name, text in {**hidden, **visible}.items():
            (self.root / name).write_text(text)
        status = self.cli("status")
        self.assertGreaterEqual(status["excluded"], len(hidden))
        hidden_paths = set(hidden)
        for task in ("correcthorse", "correctHorse", "fake_password_value", "fake.password.99",
                     "$ecretValue99", "FakePass", "myenvironsecret", "FakePassword123"):
            found = {span["path"] for span in self.query(task)["evidence"]}
            self.assertFalse(found & hidden_paths, task)
        self.assertEqual(self.query("dbPassword")["evidence"][0]["path"], "vars.py")
        self.assertEqual(self.query("config.secret")["evidence"][0]["path"], "vars.py")
        self.assertEqual(self.query("process.env.STRIPE_API_KEY")["evidence"][0]["path"], "env.py")
        self.assertEqual(self.query("os.getenv")["evidence"][0]["path"], "lookup.py")
        self.assertEqual(self.query("load_token")["evidence"][0]["path"], "call.py")
        self.assertEqual(self.query("your_api_key")["evidence"][0]["path"], "place.py")
        self.assertEqual(self.query("changeme")["evidence"][0]["path"], "place.py")
        self.assertEqual(self.query("DefaultPassword")["evidence"][0]["path"], "ident.py")

    def test_unquoted_config_literals_and_mixed_case_templates(self):
        hidden = {
            "plain.yaml": "pass" + "word" + ": " + "correct" + "horse" + "\n",
            "snake.env.txt": "DB_" + "PASSWORD" + "=" + "fake_" + "password_value" + "\n",
            "call.yaml": "pass" + "word" + ": " + "FakePass" + "(" + "correct" + "horsebattery" + ")\n",
            "environ.yaml": "pass" + "word" + ": os.environ[" + "FakeSecret" + "99]\n",
            "source.py": "pass" + "word" + " = " + "correct" + "horse" + "\n",
            "quoted_dollar.py": "pass" + "word" + " = " + '"' + "$ecret" + "Value" + '"\n',
            "plain_dollar.py": "pass" + "word" + " = $" + "ecret" + "Value\n",
        }
        visible = {
            "vars.py": "pass" + "word" + " = dbPassword\n" + "secret = config.secret\n",
            "lookup.py": "token = os.getenv('STRIPE_API_KEY')\n"
                         "api_key = os.environ['STRIPE_KEY']\n",
            "call.py": "token = load_token()\n",
            "tmpl.yaml": "pass" + "word" + ": ${API_KEY}\n" + "secret: $STRIPE_API_KEY\n",
            "place.py": "pass" + "word" + " = DefaultPassword\n",
        }
        for name, text in {**hidden, **visible}.items():
            (self.root / name).write_text(text)
        status = self.cli("status")
        self.assertGreaterEqual(status["excluded"], len(hidden))
        hidden_paths = set(hidden)
        for task in ("correcthorse", "fake_password_value", "correcthorsebattery",
                     "FakeSecret99", "$ecretValue"):
            found = {span["path"] for span in self.query(task)["evidence"]}
            self.assertFalse(found & hidden_paths, task)
        self.assertEqual(self.query("dbPassword")["evidence"][0]["path"], "vars.py")
        self.assertEqual(self.query("os.getenv")["evidence"][0]["path"], "lookup.py")
        self.assertEqual(self.query("os.environ")["evidence"][0]["path"], "lookup.py")
        self.assertEqual(self.query("load_token")["evidence"][0]["path"], "call.py")
        self.assertEqual(self.query("API_KEY")["evidence"][0]["path"], "tmpl.yaml")
        self.assertEqual(self.query("STRIPE_API_KEY")["evidence"][0]["path"], "tmpl.yaml")
        self.assertEqual(self.query("DefaultPassword")["evidence"][0]["path"], "place.py")

    def test_hybrid_multiline_doc_does_not_crowd_out_later_files(self):
        readme = ["# Notes"] + [
            "Where does the code search the repository index for retrieval budget packing line "
            + str(i) for i in range(60)
        ]
        (self.root / "README.md").write_text("\n".join(readme) + "\n")
        (self.root / "later.cpp").write_text(
            "int search_repository_index() { return 1; } // retrieval budget packing\n")
        packet = self.cli("context", "--task",
                          "Where does the code search the repository index for retrieval budget packing",
                          "--budget-bytes", "8192")
        paths = [span["path"] for span in packet["evidence"]]
        self.assertIn("later.cpp", paths)
        self.assertIn("README.md", paths)
        self.assertLess(paths.index("later.cpp"), 8)

    def test_hybrid_pass_two_adds_extra_matches_when_budget_allows(self):
        (self.root / "first.txt").write_text(
            "budgetPacking token first\nbudgetPacking token extra-one\nbudgetPacking token extra-two\n")
        (self.root / "second.txt").write_text("budgetPacking token later\n")
        packet = self.cli("context", "--task", "budgetPacking token", "--budget-bytes", "8192",
                          "--retrieval", "hybrid")
        texts = [span["text"] for span in packet["evidence"]]
        paths = [span["path"] for span in packet["evidence"]]
        self.assertIn("first.txt", paths)
        self.assertIn("second.txt", paths)
        self.assertGreaterEqual(sum(1 for text in texts if "budgetPacking token" in text), 3)
        self.assertTrue(any("extra-one" in text or "extra-two" in text for text in texts))

    def test_definition_outranks_a_longer_related_field(self):
        (self.root / "sample.py").write_text(
            "validation_mode = 4\n"
            "def valid():\n"
            "    return validation_mode\n")
        raw = subprocess.check_output(self.command(
            "context", "--task", "Where is the validation budget stored?",
            "--compact", "--grouped", "--budget-bytes", "4096", "--json"))
        self.assertLessEqual(len(raw), 4096)
        packet = json.loads(raw)
        cited = []
        path = None
        for row in packet["rows"]:
            if len(row) == 3:
                path, line, text = row
            else:
                line, text = row
            if path == "sample.py":
                cited.append(text)
        self.assertTrue(cited)
        self.assertIn("def valid", cited[0])

    def test_statement_outranks_a_matching_field_declaration(self):
        (self.root / "sample.py").write_text(
            "writable_flag: bool\n"
            "def ready(writable_flag):\n"
            "    if writable_flag:\n"
            "        return writable_flag\n")
        raw = subprocess.check_output(self.command(
            "context", "--task", "Where is the writable flag checked?",
            "--compact", "--grouped", "--budget-bytes", "4096", "--json"))
        packet = json.loads(raw)
        cited = []
        path = None
        for row in packet["rows"]:
            if len(row) == 3:
                path, line, text = row
            else:
                line, text = row
            if path == "sample.py":
                cited.append(text)
        self.assertTrue(cited)
        self.assertNotIn("writable_flag: bool", cited[0])
        self.assertIn("writable_flag", cited[0])

    def test_caller_definition_stays_with_a_matching_body_line(self):
        (self.root / "secret.cpp").write_text(
            "bool scan_keys(const char* text) {\n"
            "    for (auto key : {\"password\", \"secret\", \"token\"}) {\n"
            "        if (text && key) return true;\n"
            "    }\n"
            "    return false;\n"
            "}\n"
            "bool accept_file(const char* text) {\n"
            "    return scan_keys(text);\n"
            "}\n")
        pad = "x" * 60
        for index in range(30):
            (self.root / f"early-{index:02}.txt").write_text(
                f"secret token later matching line {pad}\n")
        raw = subprocess.check_output(self.command(
            "context", "--task", "Where do the contents contain a secret token?",
            "--compact", "--grouped", "--budget-bytes", "4096", "--json"))
        self.assertLessEqual(len(raw), 4096)
        packet = json.loads(raw)
        cited = []
        paths = []
        path = None
        for row in packet["rows"]:
            if len(row) == 3:
                path, line, text = row
            else:
                line, text = row
            if path not in paths:
                paths.append(path)
            if path == "secret.cpp":
                cited.append(text)
        self.assertIn("secret.cpp", paths)
        self.assertIn("early-29.txt", paths)
        self.assertTrue(any("accept_file" in text for text in cited))

    def test_grouped_budget_cites_later_files_before_second_lines(self):
        pad = "x" * 60
        for index in range(30):
            (self.root / f"early-{index:02}.txt").write_text(
                f"sharedBudget token first {pad}\nsharedBudget token second {pad}\n")
        (self.root / "zz-later.txt").write_text(
            "sharedBudget token later matching source line\n")
        raw = subprocess.check_output(self.command(
            "context", "--task", "sharedBudget token", "--compact", "--grouped",
            "--budget-bytes", "4096", "--json"))
        self.assertLessEqual(len(raw), 4096)
        packet = json.loads(raw)
        paths = []
        seen_second = False
        path = None
        counts = {}
        for row in packet["rows"]:
            if len(row) == 3:
                path = row[0]
            counts[path] = counts.get(path, 0) + 1
            if counts[path] > 1:
                seen_second = True
            if path not in paths:
                paths.append(path)
            if path == "zz-later.txt":
                self.assertFalse(seen_second)
        self.assertIn("zz-later.txt", paths)

    def test_hybrid_tight_budget_keeps_one_line_per_file(self):
        (self.root / "first.txt").write_text(
            "tightBudget token first\n" + "tightBudget token extra\n" * 12)
        (self.root / "second.txt").write_text("tightBudget token later\n")
        packet = self.cli("context", "--task", "tightBudget token", "--budget-bytes", "2048",
                          "--retrieval", "hybrid")
        paths = [span["path"] for span in packet["evidence"]]
        self.assertIn("first.txt", paths)
        self.assertIn("second.txt", paths)
        first_hits = [span for span in packet["evidence"] if span["path"] == "first.txt"]
        self.assertEqual(first_hits[0]["start"], 1)

    def test_architecture_on_with_hybrid_retrieval(self):
        packet = self.cli("context", "--task", "stale", "--budget-bytes", "8192",
                          "--retrieval", "hybrid", "--architecture", "on")
        self.assertTrue(packet["evidence"])
        self.assertIn("architecture", packet)
        self.assertEqual(packet["evidence"][0]["path"], "check.txt")

    def test_git_status_refresh_does_not_change_snapshot(self):
        self.revisions()
        before = self.cli("status")
        subprocess.run(["git", "update-index", "--refresh"], cwd=self.root, check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.git("status", "--porcelain")
        after = self.cli("status")
        self.assertEqual(before["snapshot"], after["snapshot"])
        (self.root / "check.txt").write_text("changed snapshot marker\n")
        self.git("add", "check.txt")
        staged = self.cli("status")
        self.assertNotEqual(after["snapshot"], staged["snapshot"])

    def test_symlinked_git_index_fails_closed(self):
        self.revisions()
        index = self.root / ".git/index"
        target = self.base / "index-target"
        target.write_bytes(index.read_bytes())
        index.unlink()
        index.symlink_to(target)
        self.cli("status", error="invalid_git_index")
        index.unlink()
        index.symlink_to(self.base / "missing-index")
        self.cli("status", error="invalid_git_index")
        index.unlink()
        target.write_bytes(target.read_bytes())
        os.link(target, index)
        self.cli("status", error="invalid_git_index")

    def test_compact_around_fallback_keeps_match(self):
        lines = []
        for i in range(8):
            lines.append("pad-" + ("x" * 180))
            lines.append("aroundFallbackMarker")
            lines.append("pad-" + ("y" * 180))
        (self.root / "crowded.txt").write_text("\n".join(lines) + "\n")
        packet = self.cli("context", "--compact", "--task", "aroundFallbackMarker",
                          "--around", "4", "--budget-bytes", "4096")
        bare = self.cli("context", "--compact", "--task", "aroundFallbackMarker",
                        "--around", "0", "--budget-bytes", "4096")
        self.assertTrue(packet["lines"])
        self.assertTrue(any("aroundFallbackMarker" in row[2] for row in packet["lines"]))
        self.assertEqual(packet["lines"], bare["lines"])
        self.assertTrue(all("pad-" not in row[2] for row in packet["lines"]))
        self.assertEqual(packet.get("omitted", 0), bare.get("omitted", 0))

    def test_mcp_model_cache_and_failed_load_retry(self):
        target = self.base / "weights.gguf"
        target.write_bytes(b"not a model")
        self.sequence = 0
        with subprocess.Popen(self.command("mcp", "--model", str(target)), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE) as self.server:
            self.send("initialize", {"protocolVersion": VERSION, "capabilities": {},
                                     "clientInfo": {"name": "model-cache", "version": "1"}})
            self.send("notifications/initialized", {}, False)
            first = self.tool("context", task="stale")
            self.assertEqual(first["reason"], "invalid_gguf")
            target.write_bytes(struct.pack("<4sIQQ", b"GGUF", 3, 0, 0).ljust(32, b"\0"))
            second = self.tool("context", task="stale")
            expected = "incompatible_model" if self.cli("status")["llama_cpp"] else "llama_backend_not_built"
            self.assertEqual(second["reason"], expected)
            third = self.tool("context", task="stale")
            self.assertEqual(third["reason"], expected)
            self.assertEqual(third["snapshot"], second["snapshot"])
            self.assertEqual(third["mode"], second["mode"])
            self.server.stdin.close()
            self.assertEqual(self.server.wait(timeout=5), 0)

    def test_failed_model_load_retries_through_symlink(self):
        target = self.base / "weights.gguf"
        link = self.base / "cached.gguf"
        target.write_bytes(b"not a model")
        link.symlink_to(target)
        self.assertEqual(self.query("stale", "--model", str(link))["reason"], "invalid_gguf")
        target.write_bytes(struct.pack("<4sIQQ", b"GGUF", 3, 0, 0).ljust(32, b"\0"))
        expected = "incompatible_model" if self.cli("status")["llama_cpp"] else "llama_backend_not_built"
        self.assertEqual(self.query("stale", "--model", str(link))["reason"], expected)

    def test_exclusions_are_visible_without_disclosing_paths(self):
        (self.root / ".hidden-file").write_text("privateMarker")
        (self.root / "build").mkdir()
        (self.root / "build/nested.txt").write_text("privateMarker")
        (self.root / "binary").write_bytes(b"privateMarker\0")
        status = self.cli("status")
        self.assertEqual(status["excluded"], 3)
        missing = self.query("privateMarker")
        self.assertEqual(missing["evidence"], [])
        handle = self.query("stale")["evidence"][0]["handle"]
        expanded = self.cli("expand", "--handle", handle, "--budget-bytes", "4096")
        for packet in (missing, expanded):
            self.assertEqual(packet["coverage"], {"complete": True, "partial_paths": 0, "excluded": 3})
            self.assertIn("excluded", str(packet["unknowns"]))
            self.assertNotIn(".hidden-file", str(packet))
            self.assertNotIn("privateMarker", str(packet))

    def test_budget_and_unknowns(self):
        absent = CASES["registry"]["absent"]
        self.assertEqual(self.query(absent["task"])["evidence"], absent["paths"])
        self.assertEqual(self.query(CASES["registry"]["paraphrase"]["task"])["mode"], "lexical_only")
        self.query("   ", error="invalid_task")
        self.query("stale", "--view", "unsupported", error="unsupported_view")
        for cap in ("0", "-1", "1.5", "1048577"):
            self.cli("context", "--task", "entry", "--budget-bytes", cap, error="invalid_budget")
        self.cli("context", "--task", "stale", "--budget-bytes", "10", error="budget_too_small")
        (self.root / "many.weird").write_text('quoted "value" \U0001f331\n' * 24)
        packet = self.cli("context", "--task", "quoted", "--budget-bytes", "1024")
        self.assertGreater(packet["omitted"]["spans"], 0)
        self.assertEqual(len(packet["evidence"]) + packet["omitted"]["spans"], 24)
        (self.root / "long").write_text("X" * 4097)
        self.assertEqual(self.cli("status")["coverage"], {"complete": False, "partial_paths": 1})

    def test_compact_lookup(self):
        full = self.query("stale")
        compact = self.cli("context", "--compact", "--task", "stale")
        self.assertEqual(compact["lines"], [[s["path"], s["start"], s["text"]] for s in full["evidence"]])
        self.assertEqual(compact["omitted"], 0)
        self.assertEqual(compact["mode"], full["mode"])
        self.assertLess(len(json.dumps(compact)), len(json.dumps(full)) / 2)
        self.assertEqual(self.query("absentQuartzZebra782", "--compact")["lines"], [])
        self.query("stale", "--around", "1", error="invalid_arguments")
        self.query("stale", "--compact", "--view", "repo_map", error="invalid_arguments")
        self.query("stale", "--compact", "--delta", "on", error="invalid_arguments")
        for radius in ("-1", "5", "1.5"):
            self.query("stale", "--compact", "--around", radius, error="invalid_arguments")

    def test_compact_windows_and_budget(self):
        path = self.root / "example.txt"
        path.write_bytes('first\r\n\r\n  uniqueMarker "\u00e9"  \r\nlast'.encode())
        (self.root / ".hidden").write_text("uniqueMarker")
        args = ["--compact", "--task", "uniqueMarker", "--around", "4"]
        raw = subprocess.check_output(self.command("context", *args, "--json"))
        packet = json.loads(raw)
        self.assertEqual(packet["lines"], [[path.name, 1, 'first\n\n  uniqueMarker "\u00e9"  \nlast']])
        self.assertEqual(packet["excluded"], 1)
        size = len(raw)
        self.assertEqual(self.cli("context", *args, "--budget-bytes", str(size)), packet)
        self.cli("context", *args, "--budget-bytes", str(size - 1), error="budget_too_small")
        path.write_text("x" * 4097 + "\nuniqueMarker\n" + "x" * 4097)
        partial = self.cli("context", *args)
        self.assertEqual(partial["partial_paths"], 1)
        self.assertEqual(partial["lines"], [[path.name, 2, "uniqueMarker"]])
        path.write_text("uniqueMarker\n" * 15)
        short = self.cli("context", "--compact", "--task", "uniqueMarker", "--budget-bytes", "220")
        self.assertTrue(short["lines"])
        self.assertGreater(short["omitted"], 0)
        self.assertEqual(len(short["lines"]) + short["omitted"], 15)

    def test_grouped_windows_and_focus(self):
        path = self.root / "lines.txt"
        path.write_text("a\nneedleOne\n\nneedleOne\nb\nc\nd\nneedleOne\n")
        flags = ["--compact", "--grouped"]
        exact = self.query("needleOne", *flags)
        self.assertEqual(exact, {"mode": "lexical_only", "rows": [
            [path.name, 2, "needleOne"], [4, "needleOne"], [8, "needleOne"]]})
        windows = self.query("needleOne", *flags, "--around", "2")
        self.assertEqual(windows["rows"], [[path.name, 1, "a\nneedleOne\n\nneedleOne"],
                                          [5, "b\nc"], [7, "d\nneedleOne"]])
        focus = ["--focus", "lines.txt:4", "--around", "1"]
        focused = self.query("needleOne", *flags, *focus)
        self.assertEqual(focused["rows"], [[path.name, 3, "\nneedleOne\nb"]])
        self.query("needleOne", "--compact", *focus, error="invalid_arguments")
        self.query("needleOne", *flags, "--focus", "../other:1", error="invalid_focus")
        path.write_text("a\nneedleOne\n\nchanged\n")
        self.query("needleOne", *flags, *focus, error="invalid_focus")

    def test_grouped_implies_compact(self):
        plain = subprocess.check_output(self.command("context", "--task", "stale", "--grouped"))
        both = subprocess.check_output(self.command("context", "--task", "stale", "--compact", "--grouped"))
        self.assertEqual(plain, both)
        self.assertIn("rows", json.loads(plain))
        focus = ["--grouped", "--focus", "check.txt:2", "--around", "1"]
        self.assertEqual(self.query("stale", *focus), self.query("stale", "--compact", *focus))
        (self.root / "many.txt").write_text("manyMarker filler\n" * 1000)
        self.assertLessEqual(len(subprocess.check_output(self.command("context", "--task", "manyMarker", "--grouped"))), 4096)
        self.query("stale", "--grouped", "--delta", "on", error="invalid_arguments")
        self.query("stale", "--grouped", "--view", "repo_map", error="invalid_arguments")
        tools = [subprocess.run(self.command("mcp", *flags), text=True, capture_output=True, timeout=10, input="".join(
            json.dumps({"jsonrpc": "2.0", **call}) + "\n" for call in (
                {"id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                             "clientInfo": {"name": "grouped", "version": "1"}}},
                {"method": "notifications/initialized"}, {"id": 2, "method": "tools/list"}))).stdout
                 for flags in (["--grouped"], ["--compact", "--grouped"])]
        self.assertIn("focus", tools[0])
        self.assertEqual(*tools)

    def test_grouped_budget_and_coverage(self):
        path = self.root / "quotes.txt"
        path.write_text('quotedMarker "\u00e9"\n' * 14 + "x" * 4097)
        (self.root / ".hidden").write_text("quotedMarker")
        args = ["--compact", "--grouped", "--task", "quotedMarker"]
        raw = subprocess.check_output(self.command("context", *args))
        size = len(raw)
        for limit in (size, size - 1, 160):
            out = subprocess.check_output(self.command("context", *args, "--budget-bytes", str(limit)))
            self.assertLessEqual(len(out), limit)
            packet = json.loads(out)
            self.assertEqual((packet["excluded"], packet["partial_paths"]), (1, 1))
            self.assertEqual(len(packet["rows"]) + packet.get("omitted", 0), 14)
            self.assertEqual("omitted" in packet, limit < size)
        self.cli("context", *args, "--budget-bytes", "8", error="budget_too_small")

    def test_scoped_search_keeps_project_identity_and_limits_links(self):
        source = self.root / "src"
        source.mkdir()
        (self.root / "src2").mkdir()
        (self.root / "src2/outside.txt").write_text("scopeMarker\n")
        (source / "inner.txt").write_text("insideLink\n")
        (source / "match.txt").write_text("scopeMarker src/inner.txt src2/outside.txt check.txt\n")
        before = self.cli("index")
        handle = self.query("stale")["evidence"][0]["handle"]
        flags = ["--compact", "--scope", "src"]
        scoped = self.query("scopeMarker", *flags)
        self.assertEqual([item[0] for item in scoped["lines"]], ["src/match.txt", "src/inner.txt"])
        self.assertEqual(self.query("stale", *flags)["lines"], [])
        self.assertEqual(self.query("inner.txt", *flags)["lines"][0][0], "src/inner.txt")
        self.query("scopeMarker", *flags, "--grouped", "--focus", "src2/outside.txt:1", error="invalid_focus")
        self.assertEqual(self.cli("status"), before)
        (self.root / "src2/outside.txt").write_text("different\n")
        self.assertEqual(self.query("scopeMarker", *flags)["lines"], scoped["lines"])
        self.stale(handle)
        self.assertEqual(len(list(self.state.glob("*/index.sqlite"))), 1)

    def test_compact_candidate_parity(self):
        (self.root / "caller.txt").write_text("findMarker detail.txt\n")
        (self.root / "detail.txt").write_text("nested.txt\n" + "line\n" * 8)
        (self.root / "nested.txt").write_text("not a second hop\n")
        for task in ("findMarker", "caller.txt", "entries/alpha.txt", "stale", "noSuchMarker"):
            with self.subTest(task=task):
                full = self.query(task)
                compact = self.query(task, "--compact")
                self.assertEqual(compact["lines"],
                                 [[s["path"], s["start"], s["text"]] for s in full["evidence"]])
        rows = self.query("findMarker", "--compact")["lines"]
        self.assertEqual([(p, n) for p, n, _ in rows],
                         [("caller.txt", 1)] + [("detail.txt", n) for n in range(1, 9)])

    def test_scope_never_rebinds_or_falls_back(self):
        (self.root / "link").symlink_to(self.root / "entries")
        (self.root / ".hidden").mkdir()
        (self.root / ".hidden/data.txt").write_text("hiddenMarker")
        for scope in ("../", "/tmp", ".hidden", "link", "missing", "check.txt", "entries/../entries"):
            with self.subTest(scope=scope):
                self.query("stale", "--compact", "--scope", scope, error="invalid_scope")
        self.query("stale", "--scope", "entries", error="invalid_arguments")

    def test_missing_and_invalid_models(self):
        model = self.base / "missing.gguf"
        absent = self.query("stale", "--model", str(model))
        self.assertEqual(absent["reason"], "model_unavailable")
        self.assertEqual(absent["mode"], "lexical_only")
        self.check_span(absent, CASES["registry"]["exact"])
        model.write_bytes(b"not a model")
        self.assertEqual(self.query("stale", "--model", str(model))["reason"], "invalid_gguf")
        model.write_bytes(b"GGUF\x03\0\0\0")
        self.assertEqual(self.query("stale", "--model", str(model))["reason"], "invalid_gguf")
        model.write_bytes(struct.pack("<4sIQQ", b"GGUF", 3, 0, 0).ljust(32, b"\0"))
        expected = "incompatible_model" if self.cli("status")["llama_cpp"] else "llama_backend_not_built"
        self.assertEqual(self.query("stale", "--model", str(model))["reason"], expected)
        self.query("stale", "--model", "relative.gguf", error="invalid_model_path")

    @unittest.skipUnless(MODEL, "no local GGUF supplied")
    def test_real_model(self):
        case = CASES["registry"]["paraphrase"]
        indexed = self.cli("index", "--model", MODEL)
        self.assertEqual(indexed["mode"], "hybrid", indexed)
        answer = self.query(case["task"], "--model", MODEL)
        self.assertEqual(answer["vector_key"], indexed["vector_key"])
        self.assertEqual(answer["evidence"][0]["path"], case["path"])
        self.assertEqual(indexed["generation"], self.cli("status", "--model", MODEL)["generation"])
        empty = self.query("absentTransmitter", "--model", MODEL)
        self.assertEqual(empty["evidence"], [])
        paraphrase = self.query(case["task"], "--model", MODEL, "--retrieval", "dense")
        self.assertEqual(paraphrase["evidence"][0]["path"], case["path"])
        with sqlite3.connect(next(self.state.glob("*/index.sqlite"))) as db:
            vectors = [v for v, in db.execute("SELECT vec FROM spans")]
            self.assertEqual(len(vectors), indexed["spans"])
            for blob in vectors:
                vector = struct.unpack(f"={len(blob) // 4}f", blob)
                self.assertAlmostEqual(math.hypot(*vector), 1.0, places=5)

    def test_anchor_integrity(self):
        handle = self.check_span(self.query("stale"), CASES["registry"]["exact"])
        db = sqlite3.connect(next(self.state.glob("*/index.sqlite")))
        try:
            db.execute("UPDATE spans SET body='wrong' WHERE handle=?", (handle,))
            db.commit()
        finally:
            db.close()
        self.cli("expand", "--handle", handle, "--budget-bytes", "4096", error="storage_corrupt")
        db = sqlite3.connect(next(self.state.glob("*/index.sqlite")))
        try:
            db.execute("UPDATE spans SET body='stale fabricated text' WHERE handle=?", (handle,))
            db.commit()
        finally:
            db.close()
        self.query("stale", "--compact", "--around", "2", error="storage_corrupt")
        for damage in ("UPDATE spans SET body='stale fabricated text' WHERE handle=?",
                       "UPDATE spans SET handle='short' WHERE handle=?", "DELETE FROM spans WHERE handle=?"):
            with self.subTest(damage=damage):
                shutil.rmtree(self.state)
                handle = self.check_span(self.query("stale"), CASES["registry"]["exact"])
                db = sqlite3.connect(next(self.state.glob("*/index.sqlite")))
                try:
                    db.execute(damage, (handle,))
                    db.commit()
                finally:
                    db.close()
                self.query("stale", error="storage_corrupt")

    def test_grouped_rows_name_the_right_file(self):
        """A row without a path belongs to the file of the row before it, even if a row was left out between."""
        for name in "abc":
            # The long lines match better, so they are tried first and leave room for a short one.
            (self.root / f"{name}.txt").write_text("".join(
                f"marker signal {name}{i} {'long ' * (i * 7)}\nmarker {name}{i}\n" for i in range(12)))
        for around in ("0", "2"):
            for budget in range(300, 9000, 90):
                packet = self.cli("context", "--task", "marker signal", "--compact", "--grouped",
                                  "--around", around, "--budget-bytes", str(budget))
                path, seen = None, set()
                for row in packet["rows"]:
                    if len(row) == 3:
                        path, *row = row
                    first, text = row
                    lines = (self.root / path).read_text().split("\n")
                    count = text.count("\n") + 1
                    self.assertEqual("\n".join(lines[first - 1:first - 1 + count]), text, (around, budget, path))
                    cited = {(path, first + n) for n in range(count)}
                    self.assertFalse(cited & seen)
                    seen |= cited

    def test_question_finds_the_definition_it_describes(self):
        """No line of the function has many of the words, but together its lines have most of them."""
        (self.root / "engine.py").write_text(
            "def other():\n    pass\n\n\ndef drain(\n    source,\n    limit=5,\n):\n"
            "    # Close idle sockets.\n    for item in source:\n        item.expire()\n"
            "    # Oldest first.\n    pool.trim(limit)\n    return source\n")
        for i in range(12):
            (self.root / f"note{i:02}.txt").write_text(f"idle sockets expire in chapter {i}\n")
        for task, wanted in (("where are idle sockets closed so the oldest expire and the pool is trimmed", True),
                             ("idle sockets", False)):
            for _ in range(2):
                rows = self.cli("context", "--task", task, "--compact", "--grouped", "--budget-bytes", "700")["rows"]
                path, cited = None, []
                for row in rows:
                    if len(row) == 3:
                        path, *row = row
                    cited.append((path, row[0]))
                self.assertEqual(cited[0] == ("engine.py", 5), wanted, (task, rows))
                if wanted:
                    # Its lines after the signature belong to it, and the best two come with it.
                    self.assertEqual({p for p, _ in cited[:3]}, {"engine.py"})
                    self.assertTrue(all(9 <= line <= 14 for _, line in cited[1:3]), cited)

    def cited(self, task, *flags, budget="4096"):
        packet = self.cli("context", "--task", task, *flags, "--budget-bytes", budget)
        if "evidence" in packet:
            return [(span["path"], span["start"]) for span in packet["evidence"]]
        path, cited = None, []
        for row in packet["rows"]:
            if len(row) == 3:
                path, *row = row
            cited.append((path, row[0]))
        return cited

    def test_question_finds_a_definition_in_braces(self):
        """The closing brace ends the definition, and the end of a wrapped signature does not."""
        inner = ("    // Close idle sockets.\n    for (const item of source) {\n        item.expire();\n    }\n"
                 "    // Oldest first.\n    pool.trim(limit);\n}\n\n")
        engines = {"engine.cpp": ("int other() {\n    return 0;\n}\n\nvoid drain(Source& source,\n           int limit) {\n"
                                  + inner + "int trimmed() {\n    return idle;\n}\n", range(7, 13)),
                   "engine.js": ("function other() {\n    return 0;\n}\n\nfunction drain(\n    source,\n    limit\n) {\n"
                                 + inner + "function trimmed() {\n    return idle;\n}\n", range(9, 15))}
        for i in range(12):
            (self.root / f"note{i:02}.txt").write_text(f"idle sockets expire in chapter {i}\n")
        for name, (text, body) in engines.items():
            with self.subTest(name=name):
                (self.root / name).write_text(text)
                cited = self.cited("where are idle sockets closed so the oldest expire and the pool is trimmed",
                                   "--compact", "--grouped")
                self.assertEqual(cited[0], (name, 5), cited)
                self.assertTrue(all(path == name and line in body for path, line in cited[1:3]), cited)
                (self.root / name).unlink()

    def test_equal_definitions_keep_a_fixed_order(self):
        body = "def drain{}(source):\n    idle = source\n    sockets = idle\n    expire = sockets\n\n\n"
        for name in ("c.py", "a.py", "b.py"):
            (self.root / name).write_text(body.format(1) + body.format(2))
        for i in range(12):
            (self.root / f"note{i:02}.txt").write_text(f"idle sockets expire in chapter {i}\n")
        for _ in range(3):
            cited = self.cited("idle sockets expire", "--compact", "--grouped")
            # The best four definitions are equal: by path, then by line.
            leading = [row for row in cited if row[0].endswith(".py") and row[1] in (1, 7)][:4]
            self.assertEqual(leading, [("a.py", 1), ("a.py", 7), ("b.py", 1), ("b.py", 7)], cited)
            self.assertEqual(cited[0], ("a.py", 1))
            shutil.rmtree(self.state)

    def test_two_terms_do_not_rank_definitions(self):
        (self.root / "engine.py").write_text(
            "def drain(source):\n    a = 'x idle'\n    b = 'x sockets'\n    c = 'x expire'\n    return a, b, c\n")
        for i in range(4):
            (self.root / f"note{i:02}.txt").write_text(f"idle sockets expire in chapter {i}\n")
        self.assertEqual(self.cited("idle sockets expire", "--compact", "--grouped")[0], ("engine.py", 1))
        self.assertNotEqual(self.cited("idle sockets", "--compact", "--grouped")[0][0], "engine.py")

    def test_definitions_leave_room_for_files(self):
        """A report can fill half of the packet. The definitions must not take the rest from the leading files."""
        for i in range(40):
            (self.root / f"part{i:02}").mkdir()
            (self.root / f"part{i:02}/unit.cpp").write_text(
                f"int helper{i}() {{ return 0; }}\nint entry{i}() {{ return helper{i}(); }}\n")
        for i in range(4):
            (self.root / f"engine{i}.py").write_text(
                f"def drain{i}(source):\n    idle = source\n    sockets = idle\n    expire = sockets\n    return expire\n")
        wanted = {f"note{i}.txt" for i in range(5)}
        for name in wanted:
            (self.root / name).write_text("idle sockets expire oldest\n")
        task = "idle sockets expire oldest"
        roomy = self.cited(task, "--compact", "--grouped")
        self.assertEqual(roomy[0], ("engine0.py", 1))
        self.assertLessEqual(wanted, {path for path, _ in roomy})
        for flags, budget in ((("--architecture", "on"), "4096"), (("--architecture", "on", "--changes", "on"), "4096"),
                              ((), "2048")):
            with self.subTest(flags=flags, budget=budget):
                self.assertLessEqual(wanted, {path for path, _ in self.cited(task, *flags, budget=budget)})

    def test_newer_schema(self):
        self.cli("index")
        db = sqlite3.connect(next(self.state.glob("*/index.sqlite")))
        try:
            db.execute("pragma user_version=999")
            db.commit()
            self.query("stale", error="unsupported_schema")
            self.assertEqual(db.execute("pragma user_version").fetchone()[0], 999)
        finally:
            db.close()

    def send(self, method, params, request=True):
        rpc = {"jsonrpc": "2.0", "method": method, "params": params}
        if request:
            self.sequence += 1
            rpc["id"] = self.sequence
        self.server.stdin.write(json.dumps(rpc).encode() + b"\n")
        self.server.stdin.flush()
        if not request:
            return
        if os.name != "nt":
            self.assertTrue(select.select([self.server.stdout], [], [], 5)[0], method)
        reply = json.loads(self.server.stdout.readline())
        self.assertEqual(reply["jsonrpc"], "2.0")
        self.assertEqual(reply["id"], self.sequence)
        return reply

    def tool(self, name, failed=False, **arguments):
        response = self.send("tools/call", {"name": name, "arguments": dict(arguments, budget=CASES["budget"])})
        self.assertEqual(response["result"]["isError"], failed)
        payload = response["result"]["content"][0]["text"]
        self.assertLessEqual(len(payload.encode()), CASES["budget"]["bytes"])
        self.assertGreater(len(json.dumps(response).encode()), len(payload.encode()))
        return json.loads(payload)

    def test_compact_mcp(self):
        (self.root / "many.txt").write_text(("lookupMarker " + "z" * 90 + "\n") * 50)
        self.sequence = 0
        with subprocess.Popen(self.command("mcp", "--compact"), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE) as self.server:
            self.send("initialize", {"protocolVersion": VERSION, "capabilities": {},
                                     "clientInfo": {"name": "compact", "version": "1"}})
            self.send("notifications/initialized", {}, False)
            tool, = self.send("tools/list", {})["result"]["tools"]
            self.assertEqual(tool["name"], "search")
            self.assertEqual(tool["inputSchema"]["required"], ["task"])
            self.assertFalse(tool["inputSchema"]["additionalProperties"])
            for name, args in (("propose", {}), ("context", {"task": "stale", "budget": CASES["budget"]}),
                               ("search", {"task": "stale", "budget": CASES["budget"]}),
                               ("search", {"task": "stale", "scope": "../"}),
                               ("search", {"task": "stale", "root": "."}),
                               ("search", {"task": "stale", "around": True}),
                               ("search", {"task": "stale", "around": 5})):
                error = self.send("tools/call", {"name": name, "arguments": args})["error"]
                self.assertEqual(error["code"], -32602)
            scoped = self.send("tools/call", {"name": "search", "arguments": {"task": "stale", "scope": "entries"}})
            self.assertEqual(json.loads(scoped["result"]["content"][0]["text"])["lines"], [])
            for task, radius in (("lookupMarker", 0), ("stale", 1)):
                response = self.send("tools/call", {"name": "search", "arguments": {"task": task, "around": radius}})
                payload = response["result"]["content"][0]["text"]
                self.assertLessEqual(len(payload.encode()), 4096)
                packet = json.loads(payload)
                cli = self.query(task, "--compact", "--around", str(radius))
                self.assertTrue(packet["lines"], packet)
                self.assertEqual(packet["lines"], cli["lines"][:len(packet["lines"])])
                self.assertIn("complete", packet)
                self.assertIn("snapshot", packet)
                if task == "lookupMarker":
                    self.assertGreater(packet["omitted"], 0)
                    self.assertIs(packet["complete"], False)
                    self.assertTrue(packet.get("more"), packet)
                    seen = list(packet["lines"])
                    handle = packet["more"]
                    finished = False
                    while handle:
                        nxt = self.send("tools/call", {"name": "search", "arguments": {
                            "task": task, "around": radius, "more": handle}})
                        page = json.loads(nxt["result"]["content"][0]["text"])
                        seen.extend(page["lines"])
                        handle = page.get("more")
                        if page.get("complete") is True:
                            finished = True
                            break
                    self.assertTrue(finished, page)
                    self.assertIs(page.get("complete"), True, page)
                    self.assertGreaterEqual(len(seen), len(cli["lines"]), seen)
                    self.assertEqual(seen[:len(cli["lines"])], cli["lines"])
                    self.assertEqual(len(seen), len({tuple(row) for row in seen}))
            self.server.stdin.close()
            self.assertEqual(self.server.wait(timeout=5), 0)

    def mcp_flow(self, case, target, changed):
        self.sequence = 0
        self.server = subprocess.Popen(self.command("mcp"), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, bufsize=0)
        try:
            self.assertEqual(self.send("tools/list", {})["error"]["code"], -32002)
            response = self.send("initialize", {"protocolVersion": VERSION, "capabilities": {},
                                                "clientInfo": {"name": "fixture", "version": "1"}})
            self.assertEqual(response["result"]["protocolVersion"], VERSION)
            self.send("notifications/initialized", {}, False)
            tools = self.send("tools/list", {})["result"]["tools"]
            self.assertEqual({t["name"] for t in tools}, {"context", "expand", "explore", "propose", "read_symbol", "impact", "setup", "stats", "task_context", "outline", "architecture"})
            for tool in tools:
                self.assertFalse(tool["inputSchema"]["additionalProperties"])
            proposal = dict(lesson="pending-marker", rationale="demo", scope="registry", anchors=["check.txt"],
                            example="rename", counterexample="edit", rejected_alternative="count")
            result = self.send("tools/call", {"name": "propose", "arguments": proposal})
            pending = json.loads(result["result"]["content"][0]["text"])
            self.assertEqual(pending["status"], "pending")
            self.assertEqual(self.cli("inspect", "--id", pending["id"])["status"], "pending")
            self.assertNotIn("pending-marker", str(self.tool("context", task="stale")))
            lock = sqlite3.connect(next(self.state.glob("*/index.sqlite")))
            try:
                lock.execute("BEGIN IMMEDIATE")
                call = {"method": "tools/call", "jsonrpc": "2.0", "id": "cancel-me",
                        "params": {"name": "context", "arguments": {"task": "stale", "budget": CASES["budget"]}}}
                self.server.stdin.write(json.dumps(call).encode() + b"\n")
                self.send("notifications/cancelled", {"requestId": "cancel-me"}, False)
                self.assertEqual(self.send("ping", {})["result"], {})
            finally:
                lock.close()
            for key in ("root", "state_dir", "model", "prior_receipt"):
                args = {"task": "stale", "budget": CASES["budget"], key: "forbidden"}
                self.assertEqual(self.send("tools/call", {"name": "context", "arguments": args})
                                 ["error"]["code"], -32602)
            self.assertIn("error", self.send("tools/call", {"name": "approve", "arguments": {}}))
            self.send("notifications/cancelled", {"requestId": "no-such-request"}, False)
            self.assertEqual(self.send("ping", {})["result"], {})
            args = {"task": "stale", "budget": {"bytes": 1}}
            error = self.send("tools/call", {"name": "context", "arguments": args})["error"]
            self.assertEqual(error["data"]["error"], "budget_too_small")
            self.assertTrue(error["message"].startswith("budget_too_small: "))
            before = self.cli("status")
            packet = self.tool("context", task=case["task"])
            handle = self.check_span(packet, case)
            self.check_span(self.tool("expand", handles=[handle]), case)
            self.assertEqual(before, self.cli("status"))
            target.write_bytes(changed)
            update = self.tool("context", task=case["task"])
            current = self.check_span(update, dict(case, replacement=CASES["registry"]["replacement"]), True)
            self.assertNotEqual(packet["snapshot"], update["snapshot"])
            mixed = self.tool("expand", True, handles=[handle, current])
            self.assertEqual(mixed["errors"], [{"handle": handle, "error": "stale_handle"}])
            self.assertEqual(mixed["evidence"], update["evidence"])
            for result in (update, self.query(case["task"])):
                for span in result["evidence"]:
                    span.pop("handle")
                if result is not update:
                    self.assertEqual(result, update)
        finally:
            self.server.stdin.close()
            try:
                self.server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.server.kill()
                self.server.wait()
                raise
            self.assertEqual(self.server.stdout.read(), b"")
            self.assertEqual(self.server.returncode, 0, self.server.stderr.read())
            self.server.stdout.close()
            self.server.stderr.close()

    def test_natural_language_cites_symbol_line_not_header(self):
        (self.root / "widget.cpp").write_text(
            "// helper utilities for the widget module\n"
            "// copyright header line with common words\n"
            "int unrelated() { return 0; }\n"
            "int target_symbol(int value) {\n"
            "    return value + 1;\n"
            "}\n")
        task = "Where is the target_symbol helper defined in this file?"
        for flags in ([], ["--compact"], ["--compact", "--grouped"]):
            with self.subTest(flags=flags):
                raw = subprocess.check_output(self.command(
                    "context", "--task", task, "--budget-bytes", "4096", "--json", *flags))
                self.assertLessEqual(len(raw), 4096)
                packet = json.loads(raw)
                if flags == ["--compact", "--grouped"]:
                    rows = []
                    path = None
                    for row in packet["rows"]:
                        if len(row) == 3:
                            path, line, text = row
                        else:
                            line, text = row
                        rows.append((path, line, text))
                    self.assertTrue(any(path == "widget.cpp" and line == 4 and "target_symbol" in text
                                        for path, line, text in rows))
                    self.assertNotEqual(rows[0][1], 1)
                elif flags == ["--compact"]:
                    self.assertTrue(any(path == "widget.cpp" and line == 4 and "target_symbol" in text
                                        for path, line, text in packet["lines"]))
                    self.assertNotEqual(packet["lines"][0][1], 1)
                else:
                    self.assertEqual(packet["evidence"][0]["path"], "widget.cpp")
                    self.assertEqual(packet["evidence"][0]["start"], 4)
                    self.assertIn("target_symbol", packet["evidence"][0]["text"])

    def test_matching_code_outranks_a_docstring(self):
        (self.root / "sample.py").write_text(
            "def helper():\n"
            "    \"\"\"Explain the retry budget and the retry budget again.\"\"\"\n"
            "    if retry_budget < 1:\n"
            "        return retry_budget\n")
        raw = subprocess.check_output(self.command(
            "context", "--task", "Where is the retry budget checked?",
            "--compact", "--grouped", "--budget-bytes", "4096", "--json"))
        self.assertLessEqual(len(raw), 4096)
        packet = json.loads(raw)
        cited = []
        path = None
        for row in packet["rows"]:
            if len(row) == 3:
                path, line, text = row
            else:
                line, text = row
            if path == "sample.py":
                cited.append(text)
        self.assertTrue(cited)
        self.assertNotIn("Explain the retry budget", cited[0])
        self.assertTrue("retry_budget < 1" in cited[0] or cited[0].startswith("def helper"))

    def test_strict_budget_includes_newline_across_formats(self):
        (self.root / "many.txt").write_text("budgetMarker line\n" * 40)
        for flags in ([], ["--compact"], ["--compact", "--grouped"]):
            with self.subTest(flags=flags):
                for limit in (4096, 512, 220, 160):
                    result = subprocess.run(self.command(
                        "context", "--task", "budgetMarker", "--budget-bytes", str(limit), "--json", *flags),
                        capture_output=True, timeout=10)
                    if result.returncode:
                        self.assertEqual(json.loads(result.stderr)["error"], "budget_too_small")
                        continue
                    self.assertLessEqual(len(result.stdout), limit)
                    json.loads(result.stdout)

    def test_snapshot_freshness_detects_tree_index_and_untracked_changes(self):
        self.revisions()
        before = self.cli("status")
        (self.root / "check.txt").write_text("working tree edit marker\n")
        dirty = self.cli("status")
        self.assertNotEqual(before["snapshot"], dirty["snapshot"])
        (self.root / "check.txt").write_text("stale = listed_names - present_names\n")
        self.git("add", "check.txt")
        staged = self.cli("status")
        self.assertNotEqual(dirty["snapshot"], staged["snapshot"])
        (self.root / "fresh-untracked.txt").write_text("untracked marker\n")
        untracked = self.query("untracked")
        self.assertTrue(any(span["path"] == "fresh-untracked.txt" for span in untracked["evidence"]))
        self.assertNotEqual(staged["snapshot"], self.cli("status")["snapshot"])

    def test_same_size_restored_mtime_and_same_tick_edits_are_detected(self):
        self.revisions()
        self.cli("index")
        path = self.root / "check.txt"
        original = path.read_bytes()
        stamp = path.stat()
        path.write_bytes(original.replace(b"stale", b"stale"))
        path.write_text("stale = listed_names + present_names\n")
        os.utime(path, ns=(stamp.st_mtime_ns, stamp.st_mtime_ns))
        changed = self.query("present_names")
        self.assertTrue(any("present_names" in span["text"] and " + " in span["text"]
                            for span in changed["evidence"]))
        path.write_bytes(original)
        self.cli("index")
        before = self.cli("status")
        path.write_text("short\n")
        path.write_bytes(original.replace(b"stale", b"other"))
        self.assertEqual(path.stat().st_size, len(original))
        after = self.cli("status")
        self.assertNotEqual(before["snapshot"], after["snapshot"])
        (self.root / "gone.txt").write_text("gone marker\n")
        self.cli("index")
        (self.root / "gone.txt").unlink()
        self.assertEqual(self.query("gone")["evidence"], [])


if __name__ == "__main__":
    unittest.main()
