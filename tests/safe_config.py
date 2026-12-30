#!/usr/bin/env python3
"""H4 safe-config allowlist: exact paths, caps, and fail-closed redaction."""
import json
import os
import unittest

from support import ProjectTest

MCP = """\
{
  "mcpServers": {
    "demo": {
      "command": "/opt/demo/bin/tool",
      "args": ["mcp"],
      "env": {"DEMO_TOKEN": "ghp_abcdefghijklmnopqrstuvwxyz0123456789ABCD"}
    }
  }
}
"""


def pad_config(command, size):
    body = '{"command":"%s","args":["mcp"],"note":"%s"}' % (command, "n" * 8)
    if len(body) > size:
        raise ValueError("command does not fit the requested size")
    pad = size - len(body)
    return '{"command":"%s","args":["mcp"],"note":"%s"}' % (command, "n" * (8 + pad))


class SafeConfig(ProjectTest):
    def entry_packet(self, *extra):
        return self.cli("task_context", "--query", "package.json mcp.json entry point", *extra)

    def test_allowlisted_mcp_json_is_read_for_entrypoint(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/mcp.json", MCP)
        packet = self.entry_packet()
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertIn(".cursor/mcp.json", paths, packet)
        blob = json.dumps(packet)
        self.assertIn("/opt/demo/bin/tool", blob)
        self.assertNotIn("ghp_abcdefghijklmnopqrstuvwxyz0123456789ABCD", blob)

    def test_non_allowlisted_dotfile_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/other.json", '{"command": "secret-other-marker"}\n')
        self.write(".env", "TOKEN=secret-env-marker\n")
        packet = self.entry_packet()
        blob = json.dumps(packet)
        self.assertNotIn("secret-other-marker", blob)
        self.assertNotIn("secret-env-marker", blob)
        self.assertNotIn(".cursor/other.json", blob)
        self.assertNotIn(".env", blob)

    def test_symlink_escape_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        outside = self.base / "outside-mcp.json"
        outside.write_text('{"command": "symlink-escape-marker"}\n', encoding="utf-8")
        target = self.root / ".cursor" / "mcp.json"
        target.parent.mkdir(parents=True, exist_ok=True)
        os.symlink(outside, target)
        packet = self.entry_packet()
        blob = json.dumps(packet)
        self.assertNotIn("symlink-escape-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_path_traversal_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        # A sibling of the repo root is reachable only with `..`. The allowlist
        # opens the exact relative path under the repo root and must not follow it.
        outside = self.base / ".cursor"
        outside.mkdir(parents=True, exist_ok=True)
        (outside / "mcp.json").write_text('{"command": "path-traversal-marker"}\n', encoding="utf-8")
        packet = self.entry_packet()
        blob = json.dumps(packet)
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertNotIn("path-traversal-marker", blob)
        self.assertNotIn(".cursor/mcp.json", paths)
        self.assertNotIn("../.cursor/mcp.json", paths)

    def test_byte_caps_omit_oversize_and_overflow(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/mcp.json", pad_config("oversize-file-marker", 2049))
        packet = self.entry_packet()
        blob = json.dumps(packet)
        self.assertNotIn("oversize-file-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

        self.write(".cursor/mcp.json", pad_config("cap-first-marker", 1800))
        self.write(".vscode/mcp.json", pad_config("cap-second-marker", 1800))
        self.write(".mcp.json", pad_config("cap-third-marker", 1800))
        # Use a packet budget above the allowlist total so a budget drop is not
        # mistaken for the 4,096-byte allowlist cap.
        packet = self.entry_packet("--budget-bytes", "16384")
        blob = json.dumps(packet)
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertIn("cap-first-marker", blob)
        self.assertIn(".cursor/mcp.json", paths)
        self.assertIn("cap-second-marker", blob)
        self.assertIn(".vscode/mcp.json", paths)
        self.assertNotIn("cap-third-marker", blob)
        self.assertNotIn(".mcp.json", paths)

    def test_secret_values_are_stripped_fail_closed(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            '{"command": "ok-command", "headers": {"Authorization": "Bearer ghp_abcdefghijklmnopqrstuvwxyz0123456789ABCD"}}\n',
        )
        packet = self.entry_packet()
        blob = json.dumps(packet)
        self.assertNotIn("ghp_abcdefghijklmnopqrstuvwxyz0123456789ABCD", blob)
        self.assertNotIn("Bearer ghp_", blob)
        self.assertIn("ok-command", blob)

    def test_parse_failure_omits_the_file(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".claude/mcp.json", '{"command": "parse-fail-marker",\n')
        packet = self.entry_packet()
        blob = json.dumps(packet)
        self.assertNotIn("parse-fail-marker", blob)
        self.assertNotIn(".claude/mcp.json", [row["path"] for row in packet.get("files", [])])


if __name__ == "__main__":
    unittest.main()
