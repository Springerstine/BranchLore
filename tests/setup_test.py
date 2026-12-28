#!/usr/bin/env python3
"""Setup facts, the soft reminder contract, and the local release check."""
import ast
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SETUP = ROOT / "src/core/setup.cpp"
HEADER = ROOT / "src/core/setup.hpp"
CHECK = ROOT / "scripts/release/check.py"
PACKAGER = ROOT / "packaging/bundle.py"
SKILL = ROOT / ".github/skills/bl-soft-reminder/SKILL.md"
INSTALL = ROOT / "docs/install.md"
OPENSSL = os.environ.get("BRANCHLORE_OPENSSL", "openssl")


class SetupSources(unittest.TestCase):
    def test_header_keeps_the_frozen_signatures(self):
        text = HEADER.read_text(encoding="utf-8")
        self.assertIn("SetupStatus setup_status(const Project&);", text)
        self.assertIn("json::object setup_report(const Project&);", text)
        self.assertIn("json::object soft_reminder(string_view topic);", text)
        self.assertIn("bool state_ready = false;", text)
        self.assertIn("bool grammars_ready = false;", text)
        self.assertIn("bool llama_ready = false;", text)
        self.assertIn("bool signing_tools = false;", text)

    def test_grammars_ready_requires_the_rust_and_typescript_archives(self):
        text = SETUP.read_text(encoding="utf-8")
        for name in ("c-v0.24.1.a", "cpp-v0.23.4.a", "ruby-v0.23.1-p1.a",
                     "javascript-v0.25.0.a", "python-v0.25.0-p1.a",
                     "rust-v0.24.2.a", "typescript-v0.23.2.a", "tsx-v0.23.2.a"):
            self.assertIn(name, text)

    def test_engine_does_not_download_sign_or_listen(self):
        text = SETUP.read_text(encoding="utf-8")
        for banned in ("https://", "http://", "download", "curl ", "wget ",
                       "pkeyutl", "-sign", "bind(", "listen(", "socket("):
            self.assertNotIn(banned, text)

    def test_soft_reminder_skill_and_install_notes_exist(self):
        skill = SKILL.read_text(encoding="utf-8")
        notes = INSTALL.read_text(encoding="utf-8")
        self.assertIn("interactive_terminal", skill)
        self.assertIn("[boundaries](../branchlore/references/boundaries.md)", skill)
        self.assertIn("Ed25519 plus", notes)
        self.assertIn("ML-DSA-65", notes)
        self.assertIn("scripts/release/check.py", notes)
        workbench = (ROOT / ".github/skills/branchlore/SKILL.md").read_text(encoding="utf-8")
        self.assertEqual(workbench.count("[bl-soft-reminder](../bl-soft-reminder/SKILL.md)"), 1)

    def test_release_check_requires_both_public_keys(self):
        result = subprocess.run([sys.executable, "-B", str(CHECK), "missing.tar.gz"],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--ed25519-public", result.stderr)
        self.assertIn("--mldsa65-public", result.stderr)

    def test_release_check_calls_the_packager_and_refuses_one_key(self):
        source = CHECK.read_text(encoding="utf-8")
        tree = ast.parse(source)
        self.assertTrue(any(isinstance(node, ast.Call) and getattr(node.func, "attr", "") == "run"
                            for node in ast.walk(tree)))
        self.assertIn("packaging", source)
        self.assertIn("bundle.py", source)
        with tempfile.TemporaryDirectory() as folder:
            archive = Path(folder) / "repomem-1-linux-x86_64.tar.gz"
            archive.write_bytes(b"not a bundle")
            key = Path(folder) / "ed25519.pub"
            key.write_text("throwaway\n")
            one = subprocess.run(
                [sys.executable, "-B", str(PACKAGER), "verify", str(archive),
                 "--ed25519-public", str(key)],
                capture_output=True, text=True)
            self.assertEqual(one.returncode, 1, one.stderr)
            self.assertIn("give both public keys", one.stderr)
            self.assertIn("One signature alone is never accepted", one.stderr)

    def test_packager_still_requires_the_hybrid_pair(self):
        text = PACKAGER.read_text(encoding="utf-8")
        self.assertIn('ALGORITHMS = {"ed25519": "ED25519", "mldsa65": "ML-DSA-65"}', text)
        self.assertIn("Both signatures are required", text)
        self.assertIn("Ed25519 alone is never used", text)
        self.assertIn("One signature alone is never accepted", text)
        listed = subprocess.run([OPENSSL, "list", "-signature-algorithms"],
                                capture_output=True, text=True)
        if listed.returncode == 0 and "ML-DSA-65" not in listed.stdout:
            refused = subprocess.run(
                [sys.executable, "-B", str(PACKAGER), "sign", "missing.tar.gz",
                 "--openssl", OPENSSL, "--ed25519-key", "a", "--mldsa65-key", "b"],
                capture_output=True, text=True)
            self.assertEqual(refused.returncode, 1)
            self.assertIn("OpenSSL 3.5 or later is needed", refused.stderr)


if __name__ == "__main__":
    unittest.main()
