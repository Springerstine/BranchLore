#!/usr/bin/env python3
"""The help, the parser, the error messages and the MCP schemas agree on every option and every bound."""
import json
import re
import subprocess
import unittest

from support import EXE, ProjectTest, REPO

SECRET_LOOKING = "sk-" + "a1B2" * 8


def ask(*args):
    return subprocess.run([str(EXE), *args], capture_output=True, text=True, timeout=30)


HELP = {entry["name"]: entry for entry in json.loads(ask("--help", "--json").stdout)["commands"]}
COMMANDS = {name: entry for name, entry in HELP.items() if name != "search"}


def bounds(option):
    """(value, whether it is allowed) at and next to each limit of a number."""
    schema = option["schema"]
    if option["flag"] == "--budget-bytes":
        schema = schema["properties"]["bytes"]
    low, high = schema["minimum"], schema["maximum"]
    return [(low, True), (high, True), (low - 1, False), (high + 1, False), ("1.5", False), ("x", False)]


class ContractTest(ProjectTest):
    def setUp(self):
        super().setUp()
        self.write("app.py", "def needle():\n    return 1\n")

    def test_help_exits_zero_everywhere(self):
        for args in (["--help"], ["-h"], ["help"], ["--help", "--json"]):
            result = ask(*args)
            self.assertEqual((result.returncode, result.stderr), (0, ""), args)
        for name, entry in COMMANDS.items():
            texts = {ask(*args).stdout for args in ([name, "--help"], [name, "-h"], ["help", name])}
            self.assertEqual(len(texts), 1, name)
            text = texts.pop()
            for option in entry["options"]:
                self.assertIn(option["flag"], text, name)
                schema = option["schema"]
                self.assertTrue(schema["description"], option)
                if "minimum" in schema:
                    self.assertIn(f"from {schema['minimum']} to {schema['maximum']}", text)
        self.assertEqual(ask("context", "--root", "/nowhere", "--help").returncode, 0)

    def test_help_as_json_is_for_the_command_that_was_named(self):
        for name, entry in COMMANDS.items():
            for args in ([name, "--help", "--json"], ["help", name, "--json"]):
                self.assertEqual(json.loads(ask(*args).stdout), {"commands": [entry]}, args)

    def test_help_is_not_taken_from_a_value(self):
        self.write("notes.txt", "help me\n")
        self.assertEqual(self.cli("context", "--task", "--help")["evidence"][0]["text"], "help me")

    def test_schemas_are_the_same_in_help_and_mcp(self):
        tools = self.tools()
        self.assertEqual(tools, {e["tool"]["name"]: e["tool"] for e in COMMANDS.values() if "tool" in e})
        self.assertEqual(self.tools("--grouped"), {"search": HELP["search"]["tool"]})
        for tool in [*tools.values(), HELP["search"]["tool"]]:
            schema = tool["inputSchema"]
            self.assertFalse(schema["additionalProperties"])
            self.assertLessEqual(set(schema["required"]), set(schema["properties"]))
            for name, rule in schema["properties"].items():
                with self.subTest(tool=tool["name"], argument=name):
                    self.assertTrue(rule["description"])
                    limits = {"string": ("enum",) if "enum" in rule else ("minLength", "maxLength"),
                              "integer": ("minimum", "maximum"), "array": ("minItems", "maxItems", "items"),
                              "object": ("properties", "additionalProperties"), "boolean": ()}[rule["type"]]
                    self.assertLessEqual(set(limits), set(rule))
                    # A program that reads "maxLength" counts characters, and the limit is in bytes.
                    texts = [rule, rule.get("items", {}), *(rule.get("properties", {}).values())]
                    for most in {text["maxLength"] for text in texts if "maxLength" in text}:
                        self.assertIn(f"Up to {most} bytes", rule["description"])

    def test_flags_and_schemas_share_their_limits(self):
        for name, entry in COMMANDS.items():
            if "tool" not in entry:
                continue
            flags = {option["key"]: option["schema"] for option in entry["options"]}
            for key, rule in entry["tool"]["inputSchema"]["properties"].items():
                if key in flags:
                    self.assertEqual(flags[key], rule, (name, key))

    def test_every_number_is_refused_outside_its_limits(self):
        needs = {"context": ["--task", "needle"], "explore": ["--task", "needle"], "expand": ["--handle", "x"],
                 "path": ["--from", "a", "--to", "b"], "explain": ["--symbol", "a"], "slice": ["--path", "app.py"], "impact": ["--symbol", "needle"],
                 "task_context": ["--query", "needle"], "outline": ["--path", "app.py"],
                 "report": ["--kind", "changes", "--output", str(self.base / "o.html"), "--task", "needle"]}
        seen = set()
        for name, entry in COMMANDS.items():
            for option in entry["options"]:
                numeric = option["schema"]["type"] == "integer" or option["flag"] == "--budget-bytes"
                if not numeric:
                    continue
                seen.add(option["flag"])
                flags = [*needs.get(name, []), *({"--compact": ["--compact"]}.get(option.get("with"), []))]
                for value, allowed in bounds(option):
                    with self.subTest(command=name, flag=option["flag"], value=value):
                        result = subprocess.run(self.command(name, *flags, option["flag"], value), capture_output=True,
                                                stdin=subprocess.DEVNULL, timeout=30)
                        refused = b"takes a whole number from" in result.stderr
                        self.assertEqual(refused, not allowed, result.stderr)
                        if refused:
                            failure = json.loads(result.stderr)
                            self.assertEqual(failure["parameter"], option["flag"])
                            self.assertIn(option["flag"], failure["valid_flags"])
                            schema = option["schema"]
                            schema = schema["properties"]["bytes"] if option["flag"] == "--budget-bytes" else schema
                            self.assertEqual((failure["minimum"], failure["maximum"]), (schema["minimum"], schema["maximum"]))
        self.assertLessEqual({"--budget-bytes", "--budget-tokens", "--around", "--impact-hops"}, seen)

    def test_mcp_refuses_values_outside_the_schema(self):
        calls, wanted = [], []

        def probe(tool, arguments, allowed):
            calls.append(("tools/call", {"name": tool, "arguments": arguments}))
            wanted.append((tool, arguments, allowed))

        base = {"context": {"task": "needle"}, "expand": {"handles": ["x"]}}
        for tool, entry in base.items():
            for unit, (low, high) in {"bytes": (1, 1048576), "tokens": (1, 262144)}.items():
                for value, allowed in ((low, True), (high, True), (low - 1, False), (high + 1, False), ("9", False), (True, False)):
                    probe(tool, {**entry, "budget": {unit: value}}, allowed)
            probe(tool, {**entry, "budget": {"bytes": 4096, "tokens": 9}}, False)
            probe(tool, {**entry, "budget": 4096}, False)
        for view in COMMANDS["context"]["tool"]["inputSchema"]["properties"]["view"]["enum"]:
            probe("context", {"task": "needle", "view": view, **({"to": "x"} if view == "path" else {})}, True)
        probe("context", {"task": "needle", "view": "other"}, False)
        probe("context", {"task": "x" * 4096}, True)
        probe("context", {"task": "x" * 4097}, False)
        probe("context", {"task": "\u00e9" * 2048}, True)
        probe("context", {"task": "\u00e9" * 2049}, False)
        probe("expand", {"handles": ["x"] * 32}, True)
        probe("expand", {"handles": ["x"] * 33}, False)
        for start in range(0, len(calls), 24):
            for reply, (tool, arguments, allowed) in zip(self.session(calls[start:start + 24]), wanted[start:start + 24]):
                with self.subTest(tool=tool, arguments=str(arguments)[:80]):
                    message = reply.get("error", {}).get("message", "")
                    self.assertEqual(" takes " in message, not allowed, reply)
                    if not allowed:
                        self.assertEqual(reply["error"]["code"], -32602)

    def test_a_whole_number_may_have_a_fraction_of_zero(self):
        self.assertEqual(self.call("context", task="needle", budget={"bytes": 2048.0})["cost"]["limit"], 2048)
        self.assertEqual(self.call("context", task="needle", budget={"tokens": 512.0})["cost"]["limit"], 2048)
        self.assertEqual(self.call("read_symbol", path="app.py", line=1.0), self.call("read_symbol", path="app.py", line=1))
        for line in (1.5, 0.0, -1.0, 1e300, 4194305.0):
            self.call("read_symbol", path="app.py", line=line, error="invalid_arguments")

    def test_first_call_without_a_budget_works(self):
        self.write("many.txt", "needle in a long line of filler text\n" * 2000)
        for result in (self.run_cli("context", "--task", "needle"), self.run_cli("explore", "--task", "needle")):
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertLessEqual(len(result.stdout), 4096)
        packet = self.call("context", task="needle")
        self.assertEqual(packet["cost"]["limit"], 4096)
        self.assertEqual(self.call("context", task="needle", budget={"tokens": 512})["cost"]["limit"], 2048)
        self.assertEqual(self.cli("context", "--task", "needle", "--budget-tokens", 512)["cost"]["limit"], 2048)
        self.cli("context", "--task", "a", "--budget-tokens", 9, "--budget-bytes", 9, error="invalid_budget")

    def test_flags_may_use_an_equals_sign(self):
        self.assertEqual(self.cli("context", "--task=needle", "--budget-bytes=2048"),
                         self.cli("context", "--task", "needle", "--budget-bytes", "2048"))
        self.cli("context", "--task=", error="invalid_task")
        self.cli("context", "--task", "x", "--compact=on", error="invalid_arguments")

    def test_errors_say_what_is_valid(self):
        failure = self.cli("context", "--task", "x", "--limit", "5", error="invalid_arguments")
        self.assertIn("--budget-bytes", failure["valid_flags"])
        self.assertEqual(failure["help"], "repomem context --help")
        self.assertIn("--compact", self.cli("context", "--task", "x", "--around", 1, error="invalid_arguments")["message"])
        self.assertIn("--task", self.cli("context", error="invalid_arguments")["message"])
        self.assertEqual(set(json.loads(ask("nothing").stderr)["valid_commands"]), set(COMMANDS))
        self.assertIn("--root", json.loads(ask("status").stderr)["message"])
        error = self.call("context", error="invalid_arguments", task="x", limit=5)
        for name in COMMANDS["context"]["tool"]["inputSchema"]["properties"]:
            self.assertIn(name, error["message"])
        self.assertNotIn("prior_receipt", error["message"])
        self.assertIn("context, expand", self.call("nothing", error="invalid_tool")["message"])

    def test_errors_do_not_repeat_what_was_typed(self):
        for args in (["context", "--task", "x", "--" + SECRET_LOOKING, "1"], ["context", "--task", "x", SECRET_LOOKING],
                     ["context", "--task", "x", "--view", SECRET_LOOKING], [SECRET_LOOKING],
                     ["context", "--task", "x", "--budget-bytes=" + SECRET_LOOKING]):
            result = ask(*args, "--root", str(self.root), "--state-dir", str(self.state))
            self.assertEqual(result.returncode, 1)
            self.assertNotIn(SECRET_LOOKING, result.stdout + result.stderr)
        error = self.call("context", error="invalid_arguments", **{"task": "x", SECRET_LOOKING: 1})
        self.assertNotIn(SECRET_LOOKING, json.dumps(error))

    def test_unknown_command_leaves_no_state(self):
        ask("nothing", "--root", str(self.root), "--state-dir", str(self.state))
        self.cli("context", "--bad", "1", error="invalid_arguments")
        self.assertFalse(self.state.exists())

    def test_every_error_code_has_a_message(self):
        source = "\n".join(path.read_text() for path in (REPO / "src").rglob("*") if path.suffix in {".cpp", ".hpp"})
        thrown = set(re.findall(r'(?:Error|UsageError)\(\s*"([a-z0-9_]+)"', source))
        models = set(re.findall(r'ModelError\(\s*"([a-z0-9_]+)"', source))
        advice = set(re.findall(r'\{"([a-z0-9_]+)", "', (REPO / "src/core/contract.cpp").read_text()))
        usage_only = {"duplicate_argument", "invalid_tool", "missing_operation", "unsupported_operation"}
        missing = sorted(code for code in thrown - models - usage_only if code not in advice)
        self.assertEqual(missing, [])
        failure = self.call("context", error="invalid_task", task="x" * 193, view="path", to="needle")
        self.assertTrue(failure.get("message"), failure)
        self.assertNotEqual(failure["message"], "invalid_task")
        parse = self.session_raw("{")
        self.assertEqual(parse["error"]["message"], "The request is not valid JSON.")

    def session_raw(self, line):
        requests = [
            {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}},
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
        ]
        payload = "".join(json.dumps(r) + "\n" for r in requests) + line + "\n"
        result = subprocess.run(self.command("mcp"), capture_output=True, timeout=30, text=True, input=payload)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout.splitlines()[-1])

    def test_overlong_mcp_line_is_refused_and_the_server_continues(self):
        with subprocess.Popen(self.command("mcp"), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as server:
            def send(message):
                server.stdin.write(json.dumps({"jsonrpc": "2.0", **message}) + "\n")
                server.stdin.flush()
                return json.loads(server.stdout.readline())
            send({"id": 0, "method": "initialize", "params": {
                "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}})
            server.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
            server.stdin.flush()
            server.stdin.write("x" * 65537 + "\n")
            server.stdin.flush()
            error = json.loads(server.stdout.readline())
            self.assertEqual(error["error"]["message"], "request_too_large")
            self.assertEqual(send({"id": 1, "method": "ping"})["result"], {})
            server.stdin.close()
            self.assertEqual(server.wait(timeout=10), 0)

    def test_retrieval_can_be_chosen_per_call(self):
        packet = self.call("context", task="needle", retrieval="graph")
        self.assertEqual(packet["evidence"], [])
        self.assertTrue(self.call("context", task="needle", retrieval="bm25")["evidence"])
        self.call("context", error="invalid_arguments", task="needle", retrieval="other")


if __name__ == "__main__":
    unittest.main()
