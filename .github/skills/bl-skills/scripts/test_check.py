"""Exercise workflow reachability without modifying any workspace skill."""
from pathlib import Path
import re
import unittest
from unittest.mock import patch

import check


class WorkflowLinks(unittest.TestCase):
    def with_link(self, source, target, replacement):
        original = Path.read_text
        text = original(source, encoding="utf-8")
        modified, count = re.subn(r"\[[^\]]+\]\(" + re.escape(target) + r"\)", replacement, text)
        self.assertEqual(count, 1)

        def read(path, *args, **kwargs):
            return modified if path == source else original(path, *args, **kwargs)

        with patch.object(Path, "read_text", read):
            return list(check.validate())

    def test_specialist_requires_link_not_plain_path(self):
        source = check.SKILLS / "bl-architecture" / "SKILL.md"
        target = "../branchlore/references/boundaries.md"
        errors = self.with_link(source, target, f"boundaries ({target})")
        self.assertTrue(any("bl-architecture" in e and "boundaries.md" in e for e in errors), errors)

    def test_shared_handoff_cannot_point_to_another_valid_skill(self):
        for name in ("bl-skill-evolution", "bl-tdd"):
            with self.subTest(skill=name):
                errors = self.with_link(check.BOUNDARIES, f"../../{name}/SKILL.md",
                                        "[workflow](../../bl-debug/SKILL.md)")
                self.assertTrue(any(name in e for e in errors), errors)

    def test_label_does_not_determine_destination(self):
        source = check.SKILLS / "bl-architecture" / "SKILL.md"
        target = "../branchlore/references/boundaries.md"
        self.assertEqual(self.with_link(source, target, f"[operating rules]({target})"), [])


if __name__ == "__main__":
    unittest.main()
