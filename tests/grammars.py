#!/usr/bin/env python3
"""Pinned Rust and TypeScript grammars: checksums, no floating refs, offline when Tree-sitter is off."""
import hashlib
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = (ROOT / "cmake/build-local-grammars.sh").read_text(encoding="utf-8")
CMAKE = (ROOT / "cmake/Structure.cmake").read_text(encoding="utf-8")
ROOT_CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")

PINS = {
    "rust": {
        "tag": "v0.24.2",
        "commit": "77a3747266f4d621d0757825e6b11edcbf991ca5",
        "sha256": "bee5d39ce6f02bcb35f5ae36f679cbb4c4d4a4158b05598612340dd0022833c5",
        "parser": ROOT / "third_party/tree-sitter-rust/src/parser.c",
        "scanner": ROOT / "third_party/tree-sitter-rust/src/scanner.c",
        "extra": sorted((ROOT / "third_party/tree-sitter-rust/src/tree_sitter").glob("*.h")),
        "pin": ROOT / "third_party/tree-sitter-rust/PIN",
        "archive": "rust-v0.24.2.a",
    },
    "typescript": {
        "tag": "v0.23.2",
        "commit": "f975a621f4e7f532fe322e13c4f79495e0a7b2e7",
        "sha256": "4cbcd1e5d76495c6c96f8e05db7e6ddd871b9bde84d0c56ddb881c5d253839bf",
        "parser": ROOT / "third_party/tree-sitter-typescript/typescript/src/parser.c",
        "scanner": ROOT / "third_party/tree-sitter-typescript/typescript/src/scanner.c",
        "extra": [ROOT / "third_party/tree-sitter-typescript/common/scanner.h",
                  *sorted((ROOT / "third_party/tree-sitter-typescript/typescript/src/tree_sitter").glob("*.h"))],
        "pin": ROOT / "third_party/tree-sitter-typescript/PIN",
        "archive": "typescript-v0.23.2.a",
    },
    "tsx": {
        "tag": "v0.23.2",
        "commit": "f975a621f4e7f532fe322e13c4f79495e0a7b2e7",
        "sha256": "2aa11a5f213e6442efe88797e94672c3f9ecdb95fede2ef84a777b4a6e190857",
        "parser": ROOT / "third_party/tree-sitter-typescript/tsx/src/parser.c",
        "scanner": ROOT / "third_party/tree-sitter-typescript/tsx/src/scanner.c",
        "extra": [ROOT / "third_party/tree-sitter-typescript/common/scanner.h",
                  *sorted((ROOT / "third_party/tree-sitter-typescript/tsx/src/tree_sitter").glob("*.h"))],
        "pin": ROOT / "third_party/tree-sitter-typescript/PIN",
        "archive": "tsx-v0.23.2.a",
    },
}


def digest(parser, scanner, extra=()):
    hashed = hashlib.sha256()
    hashed.update(parser.read_bytes())
    hashed.update(scanner.read_bytes())
    for path in extra:
        hashed.update(path.read_bytes())
    return hashed.hexdigest()


class Grammars(unittest.TestCase):
    def test_pins_and_checksums(self):
        for name, pin in PINS.items():
            with self.subTest(name=name):
                self.assertTrue(pin["parser"].is_file(), pin["parser"])
                self.assertTrue(pin["scanner"].is_file(), pin["scanner"])
                self.assertEqual(pin["pin"].read_text(encoding="utf-8").splitlines()[:2],
                                 [pin["tag"], pin["commit"]])
                self.assertEqual(digest(pin["parser"], pin["scanner"], pin.get("extra", ())), pin["sha256"])
                self.assertIn(pin["tag"], SCRIPT)
                self.assertIn(pin["commit"], SCRIPT)
                self.assertIn(pin["sha256"], SCRIPT)
                self.assertIn(pin["archive"], CMAKE)

    def test_no_floating_refs(self):
        rust_ts = SCRIPT.split("vendored rust", 1)[1]
        self.assertNotRegex(rust_ts, r"\b(master|main|HEAD|latest)\b")
        self.assertNotIn("git clone", rust_ts)
        self.assertIn("vendored typescript", rust_ts)
        self.assertIn("vendored tsx", rust_ts)

    def test_tree_sitter_off_does_not_fetch(self):
        self.assertNotIn("build-local-grammars.sh", ROOT_CMAKE)
        self.assertNotRegex(CMAKE, r"(execute_process|add_custom_command|add_custom_target).*build-local-grammars")
        self.assertIn("BRANCHLORE_TREE_SITTER", CMAKE)
        self.assertRegex(CMAKE, r"if\(BRANCHLORE_TREE_SITTER\)")
        self.assertIn("cmake with BRANCHLORE_TREE_SITTER=OFF never runs this script", SCRIPT)

    def test_existing_grammars_stay_pinned(self):
        for tag, commit in (
            ("v0.24.1", "7fa1be1b694b6e763686793d97da01f36a0e5c12"),
            ("v0.23.4", "f41e1a044c8a84ea9fa8577fdd2eab92ec96de02"),
            ("v0.23.1", "71bd32fb7607035768799732addba884a37a6210"),
            ("v0.25.0", "44c892e0be055ac465d5eeddae6d3e194424e7de"),
            ("v0.25.0", "293fdc02038ee2bf0e2e206711b69c90ac0d413f"),
        ):
            self.assertIn(tag, SCRIPT)
            self.assertIn(commit, SCRIPT)


if __name__ == "__main__":
    unittest.main()
