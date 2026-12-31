#!/usr/bin/env python3
"""H4 safe-config allowlist: exact paths, caps, and fail-closed redaction."""
import json
import os
import stat
import subprocess
import unittest

from support import ProjectTest

OPAQUE = "opaqueSecretValue_9f3a2c1b"
OPAQUE_TWO = "opaqueSecretValue_7c1e4d80"
MARKER = "allowlist-only-marker-zx9"

MCP = """\
{
  "mcpServers": {
    "demo": {
      "command": "/opt/demo/bin/tool",
      "args": ["mcp"],
      "env": {"DEMO_TOKEN": "%s"}
    }
  }
}
""" % OPAQUE


def pad_config(command, size):
    body = '{"command":"%s","args":["mcp"],"note":"%s"}' % (command, "n" * 8)
    if len(body) > size:
        raise ValueError("command does not fit the requested size")
    pad = size - len(body)
    return '{"command":"%s","args":["mcp"],"note":"%s"}' % (command, "n" * (8 + pad))


def pretty_pad(command, size):
    prefix = '{\n  "command": "%s",\n  "note": "' % command
    suffix = '"\n}'
    fill = size - len(prefix) - len(suffix)
    if fill < 8:
        raise ValueError("command does not fit the requested size")
    return prefix + ("n" * fill) + suffix


class SafeConfig(ProjectTest):
    def entry_packet(self, *extra):
        return self.cli("task_context", "--query", "package.json mcp.json entry point", *extra)

    def packet_blob(self, packet):
        return json.dumps(packet)

    def default_search(self, task):
        requests = [
            {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {
                "name": "search", "arguments": {"task": task}}},
        ]
        result = subprocess.run(
            [str(self.exe), "mcp", "--root", str(self.root), "--state-dir", str(self.state)],
            capture_output=True, timeout=60, text=True,
            input="".join(json.dumps(row) + "\n" for row in requests),
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        reply = json.loads(result.stdout.splitlines()[-1])
        self.assertIn("result", reply, reply)
        self.assertFalse(reply["result"].get("isError", False), reply)
        return json.loads(reply["result"]["content"][0]["text"])

    def assert_secret_gone(self, blob, secret=OPAQUE):
        self.assertNotIn(secret, blob)
        self.assertIn("placeholder", blob)

    def test_allowlisted_mcp_json_is_read_for_entrypoint(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/mcp.json", MCP)
        packet = self.entry_packet()
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertIn(".cursor/mcp.json", paths, packet)
        blob = self.packet_blob(packet)
        self.assertIn("/opt/demo/bin/tool", blob)
        self.assert_secret_gone(blob)
        row = next(item for item in packet["files"] if item["path"] == ".cursor/mcp.json")
        self.assertIn("\n", row["text"])
        self.assertGreaterEqual(row["end_line"], 2)

    def test_non_allowlisted_dotfile_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/other.json", '{"command": "secret-other-marker"}\n')
        self.write(".env", "TOKEN=secret-env-marker\n")
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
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
        blob = self.packet_blob(packet)
        self.assertNotIn("symlink-escape-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_parent_directory_symlink_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        outside = self.base / "outside-cursor"
        outside.mkdir()
        (outside / "mcp.json").write_text('{"command": "parent-symlink-marker"}\n', encoding="utf-8")
        os.symlink(outside, self.root / ".cursor")
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn("parent-symlink-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_hard_link_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        target = self.write(".cursor/mcp.json", '{"command": "hard-link-marker"}\n')
        os.link(target, self.root / "mcp-hardlink-copy.json")
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn("hard-link-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_fifo_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        target = self.root / ".cursor" / "mcp.json"
        target.parent.mkdir(parents=True, exist_ok=True)
        os.mkfifo(target)
        self.assertTrue(stat.S_ISFIFO(target.stat().st_mode))
        packet = self.entry_packet()
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_path_traversal_is_rejected(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        # A sibling of the repo root is reachable only with `..`. The allowlist
        # opens the exact relative path under the repo root and must not follow it.
        outside = self.base / ".cursor"
        outside.mkdir(parents=True, exist_ok=True)
        (outside / "mcp.json").write_text('{"command": "path-traversal-marker"}\n', encoding="utf-8")
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertNotIn("path-traversal-marker", blob)
        self.assertNotIn(".cursor/mcp.json", paths)
        self.assertNotIn("../.cursor/mcp.json", paths)

    def test_byte_caps_omit_oversize_and_overflow(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/mcp.json", pad_config("oversize-file-marker", 2049))
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn("oversize-file-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

        self.write(".cursor/mcp.json", pad_config("cap-first-marker", 1800))
        self.write(".vscode/mcp.json", pad_config("cap-second-marker", 1800))
        self.write(".mcp.json", pad_config("cap-third-marker", 1800))
        # Use a packet budget above the allowlist total so a budget drop is not
        # mistaken for the 4,096-byte allowlist cap.
        packet = self.entry_packet("--budget-bytes", "16384")
        blob = self.packet_blob(packet)
        paths = [row["path"] for row in packet.get("files", [])]
        self.assertIn("cap-first-marker", blob)
        self.assertIn(".cursor/mcp.json", paths)
        self.assertIn("cap-second-marker", blob)
        self.assertIn(".vscode/mcp.json", paths)
        self.assertNotIn("cap-third-marker", blob)
        self.assertNotIn(".mcp.json", paths)

    def test_raw_2048_passes_and_2049_omits(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        exact = pretty_pad("exact-2048-marker", 2048)
        self.assertEqual(len(exact.encode()), 2048)
        self.write(".cursor/mcp.json", exact)
        packet = self.entry_packet("--budget-bytes", "16384")
        blob = self.packet_blob(packet)
        self.assertIn("exact-2048-marker", blob)
        self.assertIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

        self.write(".cursor/mcp.json", pretty_pad("over-2049-marker", 2049))
        packet = self.entry_packet("--budget-bytes", "16384")
        blob = self.packet_blob(packet)
        self.assertNotIn("over-2049-marker", blob)
        self.assertNotIn(".cursor/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_secret_values_are_stripped_fail_closed(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            '{"command": "ok-command", "headers": {"Authorization": "%s"}}\n' % OPAQUE,
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assert_secret_gone(blob)
        self.assertIn("ok-command", blob)

    def test_remote_env_and_container_env_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".devcontainer/devcontainer.json",
            json.dumps({
                "name": "demo",
                "image": "demo-image",
                "remoteEnv": {"APP_CUSTOM_VAL": OPAQUE},
                "containerEnv": {"APP_CUSTOM_VAL": OPAQUE_TWO},
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertIn(".devcontainer/devcontainer.json", [row["path"] for row in packet.get("files", [])], packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("demo-image", blob)

    def test_args_flag_values_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "ok-command",
                "args": ["mcp", "--token", OPAQUE, "--api-key=" + OPAQUE_TWO, "-H", OPAQUE],
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("ok-command", blob)
        self.assertIn("mcp", blob)
        self.assertIn("--token", blob)
        self.assertIn("--api-key=placeholder", blob)

    def test_pass_pwd_and_api_key_names_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "ok-command",
                "DB_PASS": OPAQUE,
                "X-API-Key": OPAQUE_TWO,
                "pwd": OPAQUE,
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("ok-command", blob)

    def test_more_args_flags_and_runargs_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "ok-command",
                "args": [
                    "mcp",
                    "--client-secret", OPAQUE,
                    "--access-token=" + OPAQUE_TWO,
                    "--env", OPAQUE,
                    "-e", OPAQUE_TWO,
                ],
                "runArgs": ["--client-secret", OPAQUE, "--access-token", OPAQUE_TWO],
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("ok-command", blob)
        self.assertIn("--client-secret", blob)
        self.assertIn("--access-token=placeholder", blob)
        self.assertIn("--access-token", blob)
        self.assertIn("runArgs", blob)
        self.assertIn("--env", blob)
        self.assertIn("-e", blob)

    def test_header_flag_values_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "ok-command",
                "args": ["mcp", "--header", OPAQUE, "--header=" + OPAQUE_TWO],
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("ok-command", blob)
        self.assertIn("--header", blob)
        self.assertIn("--header=placeholder", blob)

    def test_shell_strings_in_command_and_args_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "tool --pass " + OPAQUE,
                "args": ["tool --token=" + OPAQUE_TWO, "DB_PASS=" + OPAQUE + " tool"],
            }) + "\n",
        )
        self.write(
            ".devcontainer/devcontainer.json",
            json.dumps({
                "name": "demo",
                "image": "demo-image",
                "postCreateCommand": "tool --pass " + OPAQUE_TWO,
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("--pass", blob)
        self.assertIn("--token=placeholder", blob)
        self.assertIn("DB_PASS=placeholder", blob)
        self.assertIn("demo-image", blob)

    def test_normal_shell_commands_are_preserved(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "node dist/server.js",
                "args": ["npx", "-y", "@modelcontextprotocol/server-filesystem", "/repo"],
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertIn("node dist/server.js", blob)
        self.assertIn("npx", blob)
        self.assertIn("-y", blob)
        self.assertIn("@modelcontextprotocol/server-filesystem", blob)
        self.assertIn("/repo", blob)

    def test_credentials_private_auth_and_pass_are_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            json.dumps({
                "command": "ok-command",
                "credentials": OPAQUE,
                "privateKey": OPAQUE_TWO,
                "auth": OPAQUE,
                "pass": OPAQUE_TWO,
            }) + "\n",
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn(OPAQUE_TWO, blob)
        self.assertIn("placeholder", blob)
        self.assertIn("ok-command", blob)

    def test_scanner_hit_omits_the_whole_file(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(
            ".mcp.json",
            '{"command": "scanner-keep-command", "homepage": "https://user:%s@example.invalid/app"}\n' % OPAQUE,
        )
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn(OPAQUE, blob)
        self.assertNotIn("scanner-keep-command", blob)
        self.assertNotIn(".mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_jsonc_parse_failure_omits_the_file(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".claude/mcp.json", '{\n  "command": "jsonc-fail-marker",\n  // comment\n}\n')
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn("jsonc-fail-marker", blob)
        self.assertNotIn(".claude/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_parse_failure_omits_the_file(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".claude/mcp.json", '{"command": "parse-fail-marker",\n')
        packet = self.entry_packet()
        blob = self.packet_blob(packet)
        self.assertNotIn("parse-fail-marker", blob)
        self.assertNotIn(".claude/mcp.json", [row["path"] for row in packet.get("files", [])])

    def test_non_entry_queries_do_not_return_allowlisted_files(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write("src/app.py", "def helper():\n    return 1\n")
        self.write(".cursor/mcp.json", '{"command": "%s"}\n' % MARKER)
        code = self.cli("task_context", "--query", "helper")
        planning = self.cli("task_context", "--query", "plan the mcp.json install")
        search = self.default_search("mcp.json")
        for packet in (code, planning, search):
            blob = self.packet_blob(packet)
            self.assertNotIn(MARKER, blob, packet)
            self.assertNotIn(".cursor/mcp.json", blob, packet)

    def test_edit_between_pages_invalidates_more(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write("CMakeLists.txt", "add_executable(demo src/main.cpp)\n")
        self.write("src/main.cpp", "int main() { return 0; }\n")
        self.write("install-demo.sh", "#!/bin/sh\necho installing demo\n")
        self.write(".cursor/mcp.json", '{"command": "page-one-command"}\n')
        first = self.entry_packet("--budget-bytes", "700")
        self.assertTrue(first.get("more"), first)
        second = self.cli(
            "task_context",
            "--query",
            "package.json mcp.json entry point",
            "--more",
            first["more"],
            "--budget-bytes",
            "700",
        )
        self.assertTrue(second.get("files") or second.get("more") or second.get("complete"), second)
        self.write(".cursor/mcp.json", '{"command": "page-two-command"}\n')
        self.cli(
            "task_context",
            "--query",
            "package.json mcp.json entry point",
            "--more",
            first["more"],
            "--budget-bytes",
            "700",
            error="stale_handle",
        )

    def test_full_and_plain_text_keep_allowlisted_config_redacted(self):
        self.write("package.json", '{\n  "name": "demo"\n}\n')
        self.write(".cursor/mcp.json", MCP)
        full = self.entry_packet("--full")
        full_blob = self.packet_blob(full)
        self.assertIn(".cursor/mcp.json", [row["path"] for row in full.get("files", [])], full)
        self.assert_secret_gone(full_blob)
        reply, = self.session([("tools/call", {"name": "task_context", "arguments": {
            "query": "package.json mcp.json entry point", "full": True, "plain_text": True,
            "budget": {"bytes": 4096}}})])
        self.assertNotIn("error", reply, reply)
        texts = [item["text"] for item in reply["result"]["content"]]
        blob = "\n".join(texts)
        self.assertIn(".cursor/mcp.json", blob)
        self.assert_secret_gone(blob)
        self.assertNotIn(OPAQUE, blob)


if __name__ == "__main__":
    unittest.main()
