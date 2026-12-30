#!/usr/bin/env python3
"""impact lists callers, callees and links by key, and says how each was found."""
import json
import os
import re
import subprocess
import unittest

from support import ProjectTest

RUST = """\
use serde::{Deserialize, Serialize};
use tauri::{AppHandle, State};

#[derive(Serialize, Deserialize)]
pub struct UserProfile { id: String }

fn load_row(user_id: &str) -> UserProfile { UserProfile { id: user_id.into() } }

#[tauri::command]
async fn get_user(state: State<'_, Db>, user_id: String, with_posts: Option<bool>) -> Result<UserProfile, String> {
    Ok(load_row(&user_id))
}

#[cfg_attr(feature = "shell", tauri::command(rename_all = "snake_case"))]
fn save_user(app: AppHandle, user_id: String) { app.emit("user-saved", user_id); }

#[tauri::command]
fn orphan() {}

fn main() {
    tauri::Builder::default()
        .invoke_handler(tauri::generate_handler![get_user, commands::save_user])
        .run(tauri::generate_context!());
}
"""

TS = """\
import { invoke } from "@tauri-apps/api/core";
import { listen } from "@tauri-apps/api/event";

export interface UserProfile { id: string }

export async function fetchUser(userId: string) {
  return invoke<UserProfile>("get_user", { userId, extra: 1 });
}

export function saveUser(id: string) {
  // invoke("get_user") in a comment
  return invoke('save_user', { user_id: id });
}

export function callOrphan() { return invoke("orphan"); }

export function anything(name: string) { return invoke(name); }

export function watch() { return listen("user-saved", () => {}); }

export function openPage() { return fetchUser("1"); }
export function start() { return openPage(); }
"""


class Impact(ProjectTest):
    def app(self):
        self.write("src-tauri/src/main.rs", RUST)
        self.write("src/api.ts", TS)

    def impact(self, symbol, *flags):
        return self.cli("impact", "--symbol", symbol, "--budget-bytes", "16384", *flags)

    def impact_scan(self, symbol, *flags):
        env = dict(os.environ, BRANCHLORE_PROFILE="1")
        result = subprocess.run(self.command("impact", "--symbol", symbol, "--budget-bytes", "16384", *flags),
                                capture_output=True, timeout=60, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        packet = json.loads(result.stdout)
        found = re.search(rb"^profile_impact files=(\d+) bytes=(\d+) steps=(\d+) sites=(\d+) compared=(\d+)$",
                          result.stderr, re.M)
        self.assertIsNotNone(found, result.stderr)
        scan = dict(zip(("files", "bytes", "steps", "sites", "compared"), map(int, found.groups())))
        # A linear scan reads each source byte a bounded number of times. Quadratic re-reads grow with nesting.
        self.assertLessEqual(scan["steps"], max(scan["bytes"], 1) * 64, scan)
        return packet, scan

    def test_a_tauri_command_is_linked_with_its_arguments(self):
        self.app()
        packet = self.impact("get_user", "--hops", "3")
        link, = packet["bindings"]
        self.assertEqual((link["protocol"], link["role"], link["path"], link["symbol"], link["certainty"], link["reason"]),
                         ("tauri_command", "used_by", "src/api.ts", "fetchUser", "inferred", "exact_key"))
        self.assertEqual(link["arguments"], {"matched": ["userId"], "unknown": ["extra"]})
        self.assertEqual([(c["symbol"], c["hop"]) for c in packet["callers"]], [("fetchUser", 1), ("openPage", 2), ("start", 3)])
        self.assertEqual([c["certainty"] for c in packet["callers"]], ["inferred"] * 3)
        self.assertEqual([c["symbol"] for c in packet["callees"]], ["load_row"])
        self.assertEqual(packet["dynamic_keys"], 1)
        self.assertTrue(packet["complete"])
        self.assertIn("others can exist", packet["note"])

    def test_the_other_direction_and_the_snake_case_option(self):
        self.app()
        link, = self.impact("saveUser")["bindings"]
        self.assertEqual((link["role"], link["path"], link["symbol"]), ("uses", "src-tauri/src/main.rs", "save_user"))
        self.assertEqual(link["arguments"], {"matched": ["user_id"]})
        packet = self.impact("start", "--hops", "4")
        self.assertIn("load_row", [c["symbol"] for c in packet["callees"]])

    def test_what_is_not_certain(self):
        self.app()
        link, = self.impact("orphan")["bindings"]
        self.assertEqual((link["certainty"], link["reason"]), ("inferred", "not_registered"))
        self.write("src/local.ts", "import { invoke } from './mine';\nexport function other() { return invoke('get_user', { ...rest }); }\n")
        link = next(b for b in self.impact("get_user")["bindings"] if b["path"] == "src/local.ts")
        self.assertEqual((link["certainty"], link["reason"]), ("inferred", "same_key"))
        self.assertNotIn("arguments", link)
        self.write("two/main.rs", RUST)
        packet = self.impact("fetchUser")
        self.assertEqual({(b["reason"], b["certainty"], b["candidates"]) for b in packet["bindings"]}, {("ambiguous", "inferred", 2)})
        self.assertNotIn("load_row", [c.get("symbol") for c in packet["callees"]])
        self.assertTrue(self.impact("get_user")["ambiguous"])
        self.assertEqual(self.impact("get_user", "--path", "two/main.rs")["path"], "two/main.rs")

    def test_events_and_shared_types(self):
        self.app()
        packet = self.impact("user-saved")
        self.assertEqual(packet["kind"], "key")
        link, = packet["bindings"]
        self.assertEqual((link["symbol"], link["handler"]["symbol"], link["certainty"]), ("save_user", "watch", "inferred"))
        packet = self.impact("UserProfile", "--path", "src/api.ts")
        self.assertEqual([(b["protocol"], b["path"], b["certainty"]) for b in packet["bindings"]], [("shared_type", "src-tauri/src/main.rs", "inferred")])

    def test_a_rust_client_with_its_own_name_for_invoke(self):
        self.app()
        self.write("ui/src/bind.rs", '#[wasm_bindgen]\nextern "C" {\n    #[wasm_bindgen(js_namespace = ["__TAURI__", "core"], js_name = invoke, catch)]\n'
                                     '    async fn invoke_args(cmd: &str, args: JsValue) -> Result<JsValue, JsValue>;\n}\n'
                                     'pub async fn save_from_rust() {\n    invoke_args(\n        "save_user", object()).await\n}\n')
        self.assertIn(("save_from_rust", "inferred"), {(b["symbol"], b["certainty"]) for b in self.impact("save_user")["bindings"]})

    def test_electron(self):
        self.write("main.js", "const { ipcMain } = require('electron');\nfunction openFile() { return 1; }\n"
                              "function setup(win) {\n  ipcMain.handle('open-file', () => openFile());\n  win.webContents.send('ready', 1);\n}\n")
        self.write("preload.js", "const { ipcRenderer } = require('electron');\nfunction open() { return ipcRenderer.invoke('open-file'); }\n"
                                 "function onReady(f) { ipcRenderer.on('ready', f); }\n")
        link, = self.impact("open")["bindings"]
        self.assertEqual((link["protocol"], link["path"], link["certainty"]), ("electron_ipc", "main.js", "inferred"))
        link, = self.impact("ready")["bindings"]
        self.assertEqual((link["protocol"], link["path"], link["handler"]["path"]), ("electron_message", "main.js", "preload.js"))

    def test_routes(self):
        self.write("server/api.py", "@app.get('/users/{user_id}')\ndef read_user(user_id):\n    return find(user_id)\n\n"
                                    "@app.post('/users')\ndef create_user():\n    return 1\n\n@app.get('/users/me')\ndef read_me():\n    return 2\n")
        self.write("server/main.rs", "async fn list_items() {}\nasync fn add_item() {}\n#[get(\"/health\")]\nasync fn health() {}\n"
                                     "fn routes() { Router::new().route(\"/items\", get(list_items).post(add_item)); }\n")
        self.write("server/app.js", "function showOrder(req, res) {}\napp.get('/orders/:id', auth, showOrder);\n")
        self.write("web/client.ts", "export const user = (id: string) => fetch(`${BASE}/api/users/${id}`);\n"
                                    "export const me = () => fetch('/users/me');\n"
                                    "export const create = () => fetch('/users', { method: 'POST', body: x });\n"
                                    "export const items = () => axios.get('https://example.test/items?page=1');\n"
                                    "export const add = () => axios.post('/items', {});\n"
                                    "export const health = () => axios.get('/health');\n"
                                    "export const order = (id) => axios.get('/orders/' + id);\n"
                                    "export const order2 = (id) => axios.get(`/orders/${id}`);\n")
        def users(symbol, *flags):
            return {(b["symbol"], b["reason"]) for b in self.impact(symbol, *flags)["bindings"]}
        self.assertEqual(users("read_user"), {("user", "route_suffix")})
        self.assertEqual(users("read_me"), {("me", "same_route")})
        self.assertEqual(users("create_user"), {("create", "same_route")})
        self.assertEqual(users("list_items"), {("items", "same_route")})
        self.assertEqual(users("add_item"), {("add", "same_route")})
        self.assertEqual(users("health", "--path", "server/main.rs"), {("health", "same_route")})
        self.assertEqual(users("showOrder"), {("order2", "same_route")})
        packet = self.impact("/users/:id")
        self.assertEqual(packet["bindings"][0]["handler"]["symbol"], "read_user")
        for symbol in ("read_user", "list_items"):
            self.assertEqual({b["certainty"] for b in self.impact(symbol)["bindings"]}, {"inferred"})

    def test_a_type_counts_the_callers_of_its_methods(self):
        self.write("a.py", "class Store:\n    def save(self):\n        return self.check()\n    def check(self):\n        return 1\n\n"
                           "def use(store):\n    return Store().save()\n")
        packet = self.impact("Store")
        self.assertEqual(packet["members"], 2)
        self.assertEqual([c["symbol"] for c in packet["callers"]], ["use"])

    def test_a_module_name_tells_same_names_apart(self):
        self.write("one.py", "def load():\n    return 1\n")
        self.write("two/__init__.py", "def load():\n    return 2\n")
        self.write("use.py", "import one, two\ndef first():\n    return one.load()\ndef second():\n    return two.load()\n")
        for path, caller in (("one.py", "first"), ("two/__init__.py", "second")):
            packet = self.impact("load", "--path", path)
            self.assertEqual([(c["symbol"], c["reason"], c["certainty"]) for c in packet["callers"]], [(caller, "named_module", "inferred")])

    def test_recursion_ends_and_hops_are_limited(self):
        self.write("a.py", "def a():\n    b()\n\ndef b():\n    c()\n\ndef c():\n    a()\n")
        packet = self.impact("a", "--hops", "6")
        self.assertEqual([c["symbol"] for c in packet["callers"]], ["c", "b"])
        self.assertEqual([c["symbol"] for c in self.impact("a", "--hops", "1")["callers"]], ["c"])
        self.assertIn("6", self.cli("impact", "--symbol", "a", "--hops", "7", error="invalid_arguments")["message"])

    def test_errors_and_excluded_files(self):
        self.app()
        self.write(".env", "SECRET=1\n")
        self.cli("impact", "--symbol", "nothing_like_this", error="symbol_not_found")
        for path in (".env", "missing.py", "../x.py", "/etc/passwd"):
            self.cli("impact", "--symbol", "get_user", "--path", path, error="blocked_path")
        token = "ghp_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8"
        self.write("src/hidden.ts", f"const token = \"{token}\";\nexport function hidden() {{ return invoke('get_user'); }}\n")
        self.assertNotIn("hidden", json.dumps(self.impact("get_user")))

    def test_every_budget_is_a_hard_limit(self):
        self.app()
        whole = len(self.run_cli("impact", "--symbol", "get_user", "--budget-bytes", "16384").stdout)
        self.assertTrue(self.cli("impact", "--symbol", "get_user", "--budget-bytes", whole)["complete"])
        answered = False
        for budget in range(200, whole + 4):
            result = self.run_cli("impact", "--symbol", "get_user", "--budget-bytes", budget)
            if result.returncode:
                self.assertFalse(answered, budget)
                self.assertEqual(json.loads(result.stderr)["error"], "budget_too_small")
                continue
            answered = True
            self.assertLessEqual(len(result.stdout), budget)
            packet = json.loads(result.stdout)
            missing = sum(v for k, v in packet.items() if k.endswith("_omitted"))
            self.assertEqual(packet["complete"], not missing)

    def test_mcp(self):
        self.app()
        self.assertEqual(self.call("impact", symbol="get_user")["bindings"][0]["symbol"], "fetchUser")
        self.call("impact", symbol="get_user", hops=9, error="invalid_arguments")

    def test_hostile_sizes(self):
        many = "".join(f"@app.get('/{'a/' * 20}{{x}}')\ndef f{i}():\n    pass\n" for i in range(3000))
        self.write("a.py", many)
        self.write("b.ts", "".join(f"export const g{i} = () => fetch('/{'a/' * 20}{i}');\n" for i in range(3000)))
        self.write("c.rs", "fn m() { generate_handler![" + "[" * 60000 + "\n}\n" + "#[tauri::command]\nfn z(" + "<" * 60000 + "\n")
        self.write("d.ts", "invoke('z', {" + "{" * 60000 + "\n" + "invoke(`${" * 20000)
        packet, scan = self.impact_scan("f1")
        self.assertIn("impact_limit", packet["gaps"])
        self.assertGreater(scan["bytes"], 0)

    def test_deep_nesting_takes_time_in_proportion_to_size(self):
        """Every bracket that opens a call holds all the later ones. Each must be read once."""
        def nested(start, end, depth, inside="", before="", after=""):
            return before + start * depth + inside + end * depth + after + "\n"
        shapes = {
            "handlers": ("rs", nested("generate_handler![", "]", 3000, before="// command\nfn f() { ", after=" }")),
            "routes with names": ("js", nested('app.get("/a", ', ")", 150, "x " * 1000)),
            "rust routes with names": ("rs", nested('r.route("/a", ', ")", 150, "x " * 1000, "fn f() { ", " }")),
            "rust routes": ("rs", nested('r.route("/a", get(target), ', ")", 140, before="fn f() { ", after=" }")),
            "events": ("js", nested("emit_to(", ")", 10000)),
            "templates": ("js", nested("fetch(`${", "}`)", 300)),
            "calls in options": ("js", nested("fetch('/a', {b: ", "})", 300)),
            "calls in arguments": ("tsx", nested("invoke('target', {a: ", "})", 200)),
            "calls in names": ("tsx", nested("invoke(", ")", 5000)),
            "never closed": ("js", "fetch(`${ emit_to("),
            "tags": ("tsx", '<p>{invoke("a")}'),
        }
        heads = {"rs": "fn target() {}\n", "js": "function target() {}\n", "tsx": 'import { invoke } from "@tauri-apps/api/core";\nfunction target() {}\n'}
        for name, (kind, block) in shapes.items():
            once = None
            for files, size in ((1, 1_000_000), (4, 4_000_000)):
                with self.subTest(name, size=files * size):
                    self.root = self.base / f"{name}{files}"
                    self.root.mkdir()
                    for i in range(files):
                        self.write(f"{i}.{kind}", ("" if i else heads[kind]) + block * (size // len(block)))
                    _, scan = self.impact_scan("target")
                    if once is None:
                        once = scan
                    else:
                        # The larger tree is 4 files of about 4 MB. Work per byte must stay close to the 1 MB case.
                        self.assertLessEqual(scan["steps"] * max(once["bytes"], 1),
                                             once["steps"] * max(scan["bytes"], 1) * 3, (once, scan))

    def test_a_long_list_or_argument_is_read_once(self):
        """One crafted file of about 1 MB must not keep a query busy, and with it all later ones of an MCP session."""
        command = "#[tauri::command]\nfn save() {}\n"
        electron = "import { ipcMain } from 'electron';\n"
        blank = " \n" * 250_000
        names = ", ".join(f"TaTbTcT{i}" for i in range(80_000))
        shapes = {
            "names in a list": ("rs", f"{command}fn m() {{ generate_handler![{names}]; }}\n"),
            "calls in calls": ("rs", "invoke_handler(" * 62_500 + ")" * 62_500),
            "blanks after a name": ("rs", f"{command}fn m() {{ generate_handler![a{blank}b, save{blank}]; }}\n"),
            "a long path": ("rs", f"{command}fn m() {{ generate_handler![{'a::' * 300_000}save]; }}\n"),
            "one name in many modules": ("rs", f"{command}fn m() {{ generate_handler![{', '.join(f'm{i}::save' for i in range(60_000))}]; }}\n"),
            "lists that are not closed": ("rs", "generate_handler![" * 55_000),
            "blanks before a bracket": ("js", electron + f"ipcMain{blank}.{blank}handle{blank}('save', f);\n"),
            "comments before a bracket": ("js", electron + f"ipcMain /* {'x' * 300} */ . handle // y\n ('save', f);\n" * 3000),
            "many other names": ("js", electron + "".join(f"const b{i} = win.webContents.ipc;\nb{i}.handle('k{i}', f);\n" for i in range(15_000))),
            "a long way to a name": ("js", electron + "x = " + "a.ipc?" * 160_000 + ".b;\n"),
            "a long chain": ("js", electron + "ipcMain" + "\n  .on('a', f)" * 70_000 + ".handle('save', f);\n"),
            "chains in chains": ("js", electron + "ipcMain.on('a', " * 50_000 + ").on('b')" * 50_000 + ";\n"),
            "many arguments": ("js", electron + "ipcMain.handle('save', " + "a, " * 300_000 + "f);\n"),
            "a blank before the bang": ("rs", f"{command}fn m() {{ generate_handler{' ' * 1_000_000}! [save]; }}\n"),
            "a comment before the bang": ("rs", f"{command}fn m() {{ generate_handler /* {'x' * 1_000_000} */ ![save]; }}\n"),
            "methods read by a text": ("js", electron + "ipcMain['on']('save', f);\n" * 40_000),
            "a blank before type arguments": ("ts", 'import { invoke } from "@tauri-apps/api/core";\n' + 'invoke <T>("save");\n' * 50_000),
            "plugin builders": ("rs", 'fn m() { tauri::plugin::Builder::new("menu"); }\n' * 21_000),
            "plugin builders with a type": ("rs", 'fn m() { tauri::plugin::Builder::<tauri::Wry>::new("menu"); }\n' * 17_000),
            "plugin builders that are not closed": ("rs", "Builder<" * 125_000),
            "optional methods read by a text": ("js", electron + "ipcMain?.['on']('save', f);\n" * 40_000),
            "text before a line that starts with a bracket": ("tsx", "invoke\n(\"save\")\n" * 62_500),
        }
        for name, (kind, text) in shapes.items():
            with self.subTest(name):
                self.root = self.base / name.replace(" ", "-")
                self.write(f"a.{kind}", text)
                self.write("page.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { invoke("save"); }\n')
                self.impact_scan("page")

    def links(self, head, call, rust=None, name="ui.tsx"):
        self.write("src/main.rs", rust or "#[tauri::command]\nfn get_user() {}\nfn main() { tauri::generate_handler![get_user]; }\n")
        self.write(name, f"{head}\nexport function caller(x) {{ return {call}; }}\n")
        packet = self.impact("caller")
        os.remove(self.root / name)
        return [(b["certainty"], b["reason"]) for b in packet["bindings"]], packet.get("dynamic_keys", 0)

    def test_an_exact_key_is_a_whole_key_for_the_real_invoke(self):
        real = 'import { invoke } from "@tauri-apps/api/core";'
        call = 'invoke("get_user")'
        exact = ([("inferred", "exact_key")], 0)
        for head, text, name in ((real, call, "ui.tsx"), (real, 'invoke<User>("get_user", { x })', "ui.ts"), (real, "invoke(`get_user`,)", "ui.js"),
                                 ('import * as core from "@tauri-apps/api/core";', 'core.invoke("get_user")', "ui.ts"),
                                 ('const { invoke } = require("@tauri-apps/api/core");', call, "ui.js")):
            with self.subTest(head, call=text):
                self.assertEqual(self.links(head, text, name=name), exact)
        for name in ("a.vue", "a.svelte"):
            self.write(name, f"<script>\n{real}\nfunction caller() {{ return {call}; }}\n</script>\n<p>text</p>\n")
            self.assertIn(("exact_key", name), {(b["reason"], b["path"]) for b in self.impact("get_user")["bindings"]})
            os.remove(self.root / name)

        # The library is not imported, or the function belongs to something else.
        other = 'import { listen } from "@tauri-apps/api/event";'
        for head, text in (('import { invoke } from "./rpc";', call), ('import { invoke } from "@tauri-apps-fake/core";', call),
                           ('// import { invoke } from "@tauri-apps/api/core"', call), (real, 'other.invoke("get_user")'),
                           (real, 'this.invoke("get_user")'), (real, 'x?.invoke("get_user")'), (other, 'core.invoke("get_user")')):
            with self.subTest(head, call=text):
                self.assertEqual(self.links(head, text)[0], [("inferred", "same_key")])
        # The key is not the text.
        for text in ('invoke("get_user" + x)', 'invoke("get_user"[0])', 'invoke("get_user" as string)', 'invoke(x ? "get_user" : "b")',
                     "invoke(`get_user${x}`)", 'invoke("get_user".trim())', "invoke(('get_user', x))"):
            with self.subTest(text):
                self.assertEqual(self.links(real, text), ([], 1))

    def test_only_the_command_of_tauri_is_a_handler(self):
        head = 'import { invoke } from "@tauri-apps/api/core";'
        text = "use tauri::State;\nuse clap::Parser;\n#[command(name = \"get_user\")]\nfn get_user() {}\nfn main() { }\n"
        self.assertEqual(self.links(head, 'invoke("get_user")', text)[0], [])
        for use in ("use tauri::command;", "use tauri::{command, State};"):
            text = use + "\n#[command]\nfn get_user() {}\nfn main() { tauri::generate_handler![get_user]; }\n"
            self.assertEqual(self.links(head, 'invoke("get_user")', text)[0], [("inferred", "exact_key")])

    def test_handlers_are_registered_in_any_file(self):
        self.write("src/api.rs", "#[tauri::command]\npub fn get_user() {}\n#[tauri::command]\npub fn other() {}\n")
        self.write("src/main.rs", "mod api;\nfn main() { tauri::generate_handler![api::get_user]; }\n")
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction one() { invoke("get_user"); }\nfunction two() { invoke("other"); }\n')
        self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("one")["bindings"]], [("inferred", "exact_key")])
        self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("two")["bindings"]], [("inferred", "not_registered")])
        for name in ("api::get_user::<tauri::Wry>", "api::get_user ::<Wry, X>", "api::get_user<Wry>"):
            self.write("src/main.rs", f"mod api;\nfn main() {{ tauri::generate_handler![{name}]; }}\n")
            self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("one")["bindings"]], [("inferred", "exact_key")], name)
            self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("two")["bindings"]], [("inferred", "not_registered")], name)

    def test_a_list_of_handlers_names_the_module(self):
        command = "#[tauri::command]\npub fn save() {}\n"
        self.write("page.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { invoke("save"); }\n')
        for name, path, text, entry, want in (
                ("another module", "src/main.rs", command, "files::save", "registration_unclear"),
                ("another crate", "src/api.rs", command, "files::save", "registration_unclear"),
                ("a longer path", "src/main.rs", command, "crate::files::save", "registration_unclear"),
                ("the same file", "src/main.rs", command, "save", "exact_key"), ("this crate", "src/lib.rs", command, "crate::save", "exact_key"),
                ("imported", "src/files.rs", command, "save", "exact_key"), ("a file", "src/files.rs", command, "crate::files::save", "exact_key"),
                ("a folder", "src/files/mod.rs", command, "files::save", "exact_key"), ("exported again", "src/files/write.rs", command, "files::save", "exact_key"),
                ("a crate with a dash", "my-files/src/lib.rs", command, "my_files::save", "exact_key"),
                ("a module in the file", "src/main.rs", f"mod files {{\n{command}}}\n", "files::save", "exact_key"),
                ("the name of the crate", "src/lib.rs", command, "my_app::save", "registration_unclear"),
                ("a module in the library", "src/lib.rs", f"pub mod files {{\n    pub mod disk {{\n{command}    }}\n}}\n", "my_app::files::disk::save", "exact_key"),
                ("exported from it", "src/lib.rs", f"pub mod files {{\n{command}}}\npub use files::save;\n", "my_app::save", "registration_unclear"),
                ("exported from a file", "src/disk.rs", command, "files::save", "registration_unclear"),
                ("a file with another name", "src/disk_unix.rs", command, "disk::save", "registration_unclear"),
                ("not in the list", "src/files.rs", command, "files::load, files::save_all", "not_registered"),
                ("only as a module", "src/files.rs", command, "save::load", "not_registered"),
                ("one of several", "src/files.rs", command, "other::load, files::save::<Wry>, more", "exact_key")):
            with self.subTest(name):
                self.write(path, text)
                self.write("src/run.rs", f"fn run() {{ tauri::generate_handler![{entry}]; }}\n")
                self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("page")["bindings"]], [("inferred", want)])
                os.remove(self.root / path)

    def test_a_key_or_name_used_everywhere_does_not_compare_all_pairs(self):
        many = range(10000)
        cases = {
            "events": ("e", "".join(f"function a{i}() {{ emit('e'); listen('e', x); }}\n" for i in many)),
            "plugins": ("k", "".join(f"function a{i}() {{ invoke('plugin:p|k'); }}\n" for i in many)),
            "handlers": ("/a", "function h() {}\napp.get('/a', h);\n" * len(many)),
            "options": ("/a", "fetch('/a', method);\n" * len(many)),
        }
        self.write("k.rs", "#[tauri::command]\nfn k() {}\n" * len(many))
        for name, (symbol, text) in cases.items():
            with self.subTest(name):
                self.write("many.ts", text)
                _, scan = self.impact_scan(symbol)
                self.assertLessEqual(scan["compared"], max(scan["sites"], 1) * 8, scan)
        # The plugins case above never registers a plugin, so by_plugin stays empty.
        # A listed plugin command must still keep the pair bound, and the index must be built.
        self.write("k.rs", "")
        self.write("p/src/lib.rs", 'use tauri::plugin::Builder;\n' + "#[tauri::command]\nfn k() {}\n" * len(many) +
                   'pub fn init() { Builder::new("p").invoke_handler(tauri::generate_handler![k]); }\n')
        self.write("many.ts", "".join(f"function a{i}() {{ invoke('plugin:p|k'); }}\n" for i in many))
        packet, scan = self.impact_scan("plugin:p|k")
        self.assertTrue(packet["bindings"], packet)
        self.assertEqual({b["handler"]["path"] for b in packet["bindings"]}, {"p/src/lib.rs"})
        self.assertGreaterEqual(scan["compared"], len(many), scan)
        self.assertLessEqual(scan["compared"], max(scan["sites"], 1) * 8, scan)
        # Repeated listings of the same command, including on other plugins, must not multiply the scan.
        repeats = 'pub fn init() { Builder::new("p").invoke_handler(tauri::generate_handler![k]); }\n' * 200
        self.write("p/src/lib.rs", 'use tauri::plugin::Builder;\n' + "#[tauri::command]\nfn k() {}\n" * len(many) + repeats)
        for plugin in ("q", "r"):
            self.write(f"{plugin}/src/lib.rs", 'use tauri::plugin::Builder;\n#[tauri::command]\nfn k() {}\n' +
                       f'pub fn init() {{ Builder::new("{plugin}").invoke_handler(tauri::generate_handler![k]); }}\n' * len(many))
        packet, scan = self.impact_scan("plugin:p|k")
        self.assertTrue(packet["bindings"], packet)
        self.assertEqual({b["handler"]["path"] for b in packet["bindings"]}, {"p/src/lib.rs"})
        self.assertLessEqual(scan["compared"], max(scan["sites"], 1) * 8, scan)
        for path in ("p/src/lib.rs", "q/src/lib.rs", "r/src/lib.rs"):
            os.remove(self.root / path)
        # One of these is in another language, so its name is only clear with a path.
        self.write("many.ts", "function k() { k(); }\n" * len(many))
        self.write("k.rs", "fn k() {}\n")
        self.write("only.py", "def k():\n    k()\n")
        packet, scan = self.impact_scan("k", "--path", "k.rs")
        self.assertLessEqual(scan["compared"], max(scan["sites"], 1) * 8, scan)
        self.assertIn("relation_limit", packet["gaps"])

    def test_an_imported_call_is_certain(self):
        # One name fits inside of a std::string and one does not. A map that only views the names loses each in its own way.
        for name in ("tune", "tune_the_whole_engine_before_every_start"):
            self.write("app.js", f"function start() {{\n  {name}();\n}}\n")
            for path in ("lib.js", "other.js"):
                self.write(path, f"function {name}() {{ return 1; }}\n")
            self.bind(("app.js", 2, name, "lib.js", 1))
            callers, callees = {"symbol": name, "path": "lib.js"}, {"symbol": "start"}
            asked = [("read_symbol", {**callers, "include": ["callers"]}, "callers", "app.js"), ("read_symbol", {**callees, "include": ["callees"]}, "callees", "lib.js"),
                     ("impact", callers, "callers", "app.js"), ("impact", callees, "callees", "lib.js")] * 2
            replies = self.session([("tools/call", {"name": tool, "arguments": arguments}) for tool, arguments, _, _ in asked])
            for (tool, arguments, key, path), reply in zip(asked, replies):
                flags = [word for option, value in arguments.items() for word in (f"--{option}", value[0] if option == "include" else value)]
                for packet in (json.loads(reply["result"]["content"][0]["text"]), self.cli("slice" if tool == "read_symbol" else tool, *flags)):
                    self.assertEqual([(c["path"], c["certainty"], c["reason"]) for c in packet[key]], [(path, "certain", "approved_import")], (tool, key, name))

    def test_an_imported_call_must_be_the_only_one_on_its_line(self):
        self.write("a.js", "class A { run_the_whole_thing() {} }\n")
        self.write("b.js", "class B { run_the_whole_thing() {} }\n")
        self.write("one.js", "function one(x) { x.run_the_whole_thing(); }\n")
        self.write("two.js", "function two(x, y) { x.run_the_whole_thing(); y.run_the_whole_thing(); }\n")
        name = "run_the_whole_thing"
        self.bind(("one.js", 1, name, "a.js", 1), ("two.js", 1, name, "a.js", 1))
        for path in ("one.js", "two.js"):
            symbol = path[:3]
            callees = self.impact(symbol)["callees"]
            again = self.cli("slice", "--symbol", symbol, "--include", "callees")["callees"]
            for rows in (callees, again):
                self.assertEqual([(c["certainty"], c["reason"]) for c in rows], [("certain", "approved_import")] if path == "one.js" else [("inferred", "ambiguous")])
        # Two answers for one call: none is used, and the answer says so.
        self.bind(("one.js", 1, name, "a.js", 1), ("one.js", 1, name, "b.js", 1))
        packet = self.impact("one")
        self.assertEqual([c["certainty"] for c in packet["callees"]], ["inferred"])
        self.assertIn("bindings_rejected", packet["gaps"])

    def test_electron_calls_reach_only_handlers_of_their_kind(self):
        self.write("main.js", "const { ipcMain } = require('electron');\nfunction setup() {\n  ipcMain.on('x', () => 1);\n  ipcMain.handle('y', () => 1);\n"
                              "  ipcMain.on('z', () => 1);\n  ipcMain.handleOnce('z', () => 1);\n}\n")
        for call, key, protocol in (("invoke", "x", None), ("send", "x", "electron_send"), ("sendSync", "x", "electron_send"), ("postMessage", "x", "electron_send"),
                                    ("invoke", "y", "electron_ipc"), ("send", "y", None), ("invoke", "z", "electron_ipc"), ("send", "z", "electron_send")):
            with self.subTest(call=call, key=key):
                self.write("page.js", f"const {{ ipcRenderer }} = require('electron');\nfunction page() {{ return ipcRenderer.{call}('{key}'); }}\n")
                self.assertEqual([(b["protocol"], b["certainty"]) for b in self.impact("page")["bindings"]], [(protocol, "inferred")] if protocol else [])

    def test_a_link_by_key_is_never_certain(self):
        """Boundaries::judge gives the reasons. The text cannot show that no other handler exists, so none of them is certain."""
        rust = "#[tauri::command]\nfn save() {}\nfn main() { tauri::generate_handler![save]; }\n"
        ask = 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("save"); }\n'
        head = "const { ipcRenderer } = require('electron');\n"
        bus = "const { ipcMain } = require('electron');\n"
        main = bus + "function setup() {\n  ipcMain.handle('save', async (event) => 1);\n}\n"
        page = head + "function page() { return ipcRenderer.invoke('save'); }\n"
        tauri, electron = {"main.rs": rust, "page.ts": ask}, {"main.js": main, "page.js": page}
        long, secret = "x = 1\n" * 750_000, 'token = "ghp_' + 'a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8"\n'
        rows = [
            ("tauri", tauri, {}, "exact_key"), ("electron", electron, {}, "exact_key"),
            ("a function", electron, {"main.js": main.replace("async (event) => 1", "function (event) { return 1; }")}, "exact_key"),
            ("one name", electron, {"main.js": main.replace("async (event) => 1", "event => 1")}, "exact_key"),
            ("a send", electron, {"main.js": main.replace("handle", "on"), "page.js": page.replace("invoke", "send")}, "exact_key"),
            ("optional calls", electron, {"page.js": page.replace(".invoke(", "?.invoke?.(")}, "exact_key"),
            ("a call on two lines", electron, {"page.js": page.replace(".invoke(", "\n    .invoke("), "main.js": main.replace(".handle(", ".\n    handle(")}, "exact_key"),
            ("an answer that is used", electron, {"page.js": page.replace("'save')", "'save').then(show)")}, "exact_key"),
            ("a chain", electron, {"main.js": bus + "ipcMain.on('a', f).on('save', () => 1);\n", "page.js": page.replace("invoke", "send")}, "exact_key"),
            ("a chain of the client", electron, {"main.js": bus + "ipcMain.on('save', () => 1);\n", "page.js": page.replace("ipcRenderer.invoke", "ipcRenderer.once('a', f).send")}, "exact_key"),
            ("other files", electron, {"notes.md": "ipcMain\n", "big.txt": long, ".gitignore": "old.js\n", "old.js": main, "a.env": secret, "key.py": "x = 1\n"}, "exact_key"),
            # Another handler, in each of the common ways to write one.
            ("two handlers", electron, {"two.js": main}, "ambiguous"),
            ("two commands", tauri, {"two.rs": "#[tauri::command]\nfn save() {}\n"}, "ambiguous"),
            ("a line break before the dot", electron, {"two.js": bus + "ipcMain\n  .handle('save', () => 2);\n"}, "ambiguous"),
            ("the second one on two lines", electron, {"two.js": main.replace(".handle(", "\n    .handle(")}, "ambiguous"),
            ("after a comment", electron, {"two.js": main.replace(".handle(", " /* save */ .handle(")}, "ambiguous"),
            ("added to what another call returns", electron, {"two.js": bus + "ipcMain.removeAllListeners('other')\n    .handle('save', f);\n"}, "ambiguous"),
            ("in a longer chain", electron, {"two.js": bus + "ipcMain\n  .on('a', (e) => { e.reply(g(1)); }) // first\n  .once('b', g)\n  ?.handle('save', () => 2);\n"}, "ambiguous"),
            ("in a chain of a window", electron, {"two.js": "const bus = win.webContents.ipc;\nbus.on('a', f).handle('save', () => 2);\n"}, "ambiguous"),
            ("a line break after the dot", electron, {"two.js": bus + "ipcMain.\n  handle('save', () => 2);\n"}, "ambiguous"),
            ("a line break before the bracket", electron, {"two.js": bus + "ipcMain.handle\n  ('save', () => 2);\n"}, "ambiguous"),
            ("comments", electron, {"two.js": bus + "ipcMain /* the bus */ . /* " + "x" * 300 + " */ handle // here\n  ('save', () => 2);\n"}, "ambiguous"),
            ("an optional call", electron, {"two.js": bus + "ipcMain\n  ?.handle\n  ?.\n  ('save', () => 2);\n"}, "ambiguous"),
            ("a name that is not null", electron, {"two.ts": bus + "ipcMain!.handle('save', () => 2);\n"}, "ambiguous"),
            ("another way to add one", electron, {"main.js": main.replace("handle", "on"), "page.js": page.replace("invoke", "send"), "two.js": bus + "ipcMain.addListener('save', f);\n"}, "ambiguous"),
            ("the module", electron, {"two.js": "const electron = require('electron');\nelectron.ipcMain.handle('save', () => 2);\n"}, "ambiguous"),
            ("of a window", electron, {"two.js": "win.webContents.ipc.handle('save', () => 2);\n"}, "ambiguous"),
            ("of a window in a variable", electron, {"two.js": "const bus = win.webContents.ipc;\nbus.handle('save', () => 2);\n"}, "ambiguous"),
            ("without a semicolon", electron, {"two.js": "const bus = win\n  .webContents.ipc\nbus.handle('save', () => 2)\n"}, "ambiguous"),
            ("with a type", electron, {"two.ts": "const bus: Electron.IpcMain = getWindow(1)!.webContents.ipc;\nbus.handle('save', () => 2);\n"}, "ambiguous"),
            ("set later", electron, {"two.js": "let bus;\nbus = win.webContents.ipc;\nbus.handle('save', () => 2);\n"}, "ambiguous"),
            ("taken out of it", electron, {"two.js": "const { ipc } = win.webContents;\nipc.handle('save', () => 2);\n"}, "ambiguous"),
            ("taken out with another name", electron, {"two.js": "const { ipcMain: bus } = require('electron');\nbus.handle('save', () => 2);\n"}, "ambiguous"),
            ("imported with another name", electron, {"two.js": "import { app, ipcMain as bus } from 'electron';\nbus.handle('save', () => 2);\n"}, "ambiguous"),
            ("of the module in a variable", electron, {"two.js": "const bus = require('electron').ipcMain;\nbus.handle('save', () => 2);\n"}, "ambiguous"),
            ("in a file with a long line", electron, {"two.js": "x = '" + "a" * 9000 + "';\n" + main}, "ambiguous"),
            # Not another handler.
            ("in a comment", electron, {"two.js": "// ipcMain.handle('save', () => 2);\n"}, "exact_key"),
            ("an object with the name ipc", electron, {"two.js": "import { ipc } from './mine';\nipc.handle('save', () => 2);\n"}, "exact_key"),
            ("a result of the bus", electron, {"two.js": bus + "const bus = ipcMain.eventNames();\nbus.handle('save', () => 2);\n"}, "exact_key"),
            ("in the chain of an argument", electron, {"two.js": bus + "ipcMain.on('a', make(1)).once('b', other(2).handle('save', () => 2));\n"}, "exact_key"),
            ("on what a call returns that is not the bus", electron, {"two.js": bus + "ipcMain.eventNames().handle('save', () => 2);\n"}, "exact_key"),
            ("compared with the bus", electron, {"two.js": bus + "if (bus == ipcMain) bus.handle('save', () => 2);\n"}, "exact_key"),
            # The client has another name for it.
            ("a client with another name", electron, {"page.js": page.replace("{ ipcRenderer }", "{ ipcRenderer: ask }").replace("return ipcRenderer", "return ask")}, "exact_key"),
            ("invoke with another name", tauri, {"page.ts": ask.replace("{ invoke }", "{ invoke as call }").replace("return invoke", "return call")}, "exact_key"),
            # Known limits: these handlers are not found.
            ("in a page", electron, {"index.html": "<script>\n" + main + "</script>\n"}, "exact_key"),
            ("in a page of Astro", electron, {"index.astro": "<script>\n" + main + "</script>\n"}, "exact_key"),
            ("passed on", electron, {"two.js": bus + "register(ipcMain);\nfunction register(any) { any.handle('save', () => 2); }\n"}, "exact_key"),
            ("read by its name", electron, {"two.js": "require('electron')['ipcMain'].handle('save', f);\n"}, "exact_key"),
            ("a renamed attribute", tauri, {"two.rs": "use tauri::command as cmd;\n#[cmd]\nfn save() {}\n"}, "exact_key"),
            ("read by a text", electron, {"two.js": bus + "ipcMain['handle']('save', () => 2);\n"}, "ambiguous"),
            ("a blank before type arguments", tauri, {"page.ts": ask.replace('invoke("save")', 'invoke <T>("save")')}, "exact_key"),
            ("a blank before the bang", tauri, {"main.rs": rust.replace("generate_handler!", "generate_handler !")}, "exact_key"),
            ("a comment before the bang", tauri, {"main.rs": rust.replace("generate_handler!", "generate_handler /* list */ !")}, "exact_key"),
            # Not the library, or another key.
            ("not imported", electron, {"page.js": page[len(head):]}, "same_key"), ("imported from elsewhere", electron, {"page.js": page.replace("'electron'", "'./mine'")}, "same_key"),
            ("a command with another key", tauri, {"main.rs": rust.replace("command]", 'command(rename = "other")]')}, "same_key"),
            ("asked of a plugin", tauri, {"page.ts": ask.replace('"save"', '"plugin:p|save"')}, None),
            # The function that answers is not known, or only by its name.
            ("a handler with a name", electron, {"main.js": main.replace("async (event) => 1", "answer") + "function answer() {}\n"}, "handler_by_name"),
            ("a name that is not found", electron, {"main.js": main.replace("async (event) => 1", "answer")}, "unknown_handler"),
            ("a handler that is made", electron, {"main.js": main.replace("async (event) => 1", "wrap(answer)")}, "unknown_handler"),
            ("a command that is not listed", tauri, {"main.rs": rust.split("fn main")[0]}, "not_registered"),
            # Not one whole key, so there is no link.
            ("a key in two parts", electron, {"page.js": page.replace("'save'", "'save' + x")}, None), ("a key with a variable", electron, {"page.js": page.replace("'save'", "`save${x}`")}, None),
            ("a key that is a name", tauri, {"page.ts": ask.replace('"save"', "save")}, None),
        ]
        for name, files, changes, want in rows:
            with self.subTest(name):
                self.root = self.base / name.replace(" ", "-")
                self.root.mkdir()
                for path, text in {**files, **changes}.items():
                    self.write(path, text)
                if ".gitignore" in changes:
                    (self.root / ".git").mkdir()
                    self.write(".git/HEAD", "ref: refs/heads/main\n")
                packet = self.impact("page", "--path", "page.ts" if files is tauri else "page.js")
                self.assertEqual({(b["certainty"], b["reason"]) for b in packet["bindings"]}, {("inferred", want)} if want else set())
                self.assertEqual(len(packet["bindings"]), 2 if want == "ambiguous" else 1 if want else 0)
                self.assertEqual({c["certainty"] for c in packet["callees"]} - {"inferred"}, set())
                self.assertTrue(packet["complete"])

    def test_complete_is_false_when_source_was_skipped_or_a_limit_was_reached(self):
        head = "const { ipcRenderer } = require('electron');\n"
        self.write("main.js", "const { ipcMain } = require('electron');\nipcMain.handle('save', () => 1);\n")
        self.write("page.js", head + "function page() { return ipcRenderer.invoke('save'); }\n")
        self.assertTrue(self.impact("page")["complete"])
        secret = 'token = "ghp_' + 'a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8"\n'
        for name, path, text, gap in (
                ("too large", "big.js", "x = 1\n" * 750_000, "extraction_limit"), ("too large in another language", "big.py", "x = 1\n" * 750_000, "extraction_limit"),
                ("a secret", "key.js", secret, "source_excluded"), ("a secret in Rust", "key.rs", secret, "source_excluded"),
                ("not text", "odd.js", b"x\0", "source_excluded"), ("another encoding", "odd.js", b"x\xff", "source_excluded"),
                ("too many brackets", "deep.js", "(" * 1500, "extraction_limit"), ("too many texts", "many.js", "''," * 70000, "extraction_limit"),
                ("too many routes", "routes.js", "".join(f"app.get('/r{i}', f);\n" for i in range(2049)), "impact_limit")):
            with self.subTest(name):
                self.write(path, text)
                packet = self.impact("page")
                self.assertEqual((packet["complete"], packet["gaps"]), (False, [gap]))
                self.assertEqual([(b["certainty"], b["reason"]) for b in packet["bindings"]], [("inferred", "exact_key")])
                os.remove(self.root / path)

    def test_a_method_belongs_to_a_type_for_certain_only_inside_of_it(self):
        self.write("a.py", "class Store:\n    def save(self):\n        return 1\n")
        self.write("use.py", "def use(x):\n    return x.save()\n")
        self.bind(("use.py", 2, "save", "a.py", 2))
        self.assertEqual([(c["symbol"], c["certainty"]) for c in self.impact("Store")["callers"]], [("use", "certain")])
        # The block can be for a type with this name in another module.
        self.write("b.rs", "struct Shop;\nimpl Shop {\n    fn sell(&self) {}\n}\n")
        self.write("use.rs", "fn buy(x: X) {\n    x.sell();\n}\n")
        self.bind(("use.rs", 2, "sell", "b.rs", 3))
        self.assertEqual([(c["symbol"], c["certainty"]) for c in self.impact("sell")["callers"]], [("buy", "certain")])
        self.assertEqual([(c["symbol"], c["certainty"]) for c in self.impact("Shop")["callers"]], [("buy", "inferred")])

    def test_a_handler_is_not_the_function_that_registers_it(self):
        self.write("main.js", "const { ipcMain } = require('electron');\nfunction setup() {\n  ipcMain.handle('save', realHandler);\n  ipcMain.handle('open', wrap(other));\n"
                              "  ipcMain.handle('load-one', () => inner());\n}\nfunction realHandler() { store(); }\nfunction store() {}\nfunction inner() {}\n")
        self.write("page.js", "const { ipcRenderer } = require('electron');\nfunction save() { return ipcRenderer.invoke('save'); }\n"
                              "function open() { return ipcRenderer.invoke('open'); }\nfunction load() { return ipcRenderer.invoke('load-one'); }\n")
        self.assertEqual([(c["symbol"], c["hop"]) for c in self.impact("save")["callees"]], [("realHandler", 1), ("store", 2)])
        self.assertEqual([b["symbol"] for b in self.impact("realHandler")["bindings"]], ["save"])
        packet = self.impact("open")
        self.assertEqual([(b["symbol"], b["reason"]) for b in packet["bindings"]], [("setup", "unknown_handler")])
        self.assertEqual([(c["symbol"], c["reason"]) for c in packet["callees"]], [("open", "unknown_handler")])
        # The code is written inside of this one, but what else it calls is not part of the answer.
        self.bind(("main.js", 5, "inner", "main.js", 9))
        self.assertEqual([(c["symbol"], c["certainty"]) for c in self.impact("load")["callees"] if c["symbol"] in ("setup", "inner")], [("setup", "inferred"), ("inner", "inferred")])
        self.assertEqual([c["certainty"] for c in self.impact("load-one")["callees"] if c["symbol"] == "inner"], ["inferred"])

    def test_a_chain_is_not_more_certain_than_its_start(self):
        self.write("page.js", "function save() { return emit('user-saved'); }\nfunction start() {\n  save();\n}\n")
        self.write("other.js", "function finish() {}\nfunction watch() {\n  finish();\n}\nfunction setup() { listen('user-saved', watch); }\n")
        self.bind(("other.js", 3, "finish", "other.js", 1), ("page.js", 3, "save", "page.js", 1))
        for symbol in ("user-saved", "save", "watch"):
            packet = self.impact(symbol, "--hops", "3")
            rows = {c["symbol"]: (c["certainty"], c["reason"]) for key in ("callers", "callees") for c in packet[key]}
            self.assertEqual(rows.get("finish"), ("certain" if symbol == "watch" else "inferred", "approved_import"), symbol)
            self.assertEqual(rows.get("start"), ("certain" if symbol == "save" else "inferred", "approved_import"), symbol)

    def test_routes_are_compared_in_full(self):
        """Whatever a client and a server say about an address and a method counts, or there is no link."""
        long = "/a" * 24
        python = "@app.route('/users', methods=['POST'])\ndef write_users():\n    pass\n"
        go = 'package main\nfunc read_users(w http.ResponseWriter, r *http.Request) {}\nfunc main() { http.HandleFunc("/users", read_users) }\n'
        for name, server, client, want in (
                ("other ends", f"@app.get('{long}/users')\ndef one():\n    pass\n", f"fetch('{long}/orders')", []),
                ("the same end", f"@app.get('{long}/users')\ndef one():\n    pass\n", f"fetch('{long}/users')", ["one"]),
                ("two parts", "@app.get('/users')\ndef one():\n    pass\n", "fetch('/users' + '/me')", []),
                ("two parts and options", "@app.get('/users')\ndef one():\n    pass\n", "axios.get('/users' + id, { x })", []),
                ("a handler in two parts", "@app.get('/users' + '/me')\ndef one():\n    pass\n", "fetch('/users')", []),
                ("GET of POST", python, "fetch('/users')", []), ("POST", python, "fetch('/users', { method: 'POST' })", ["write_users"]),
                ("one of two", python.replace("['POST']", "('PUT', \"GET\")"), "fetch('/users')", ["write_users"]),
                ("none given", python.replace(", methods=['POST']", ", strict=True"), "fetch('/users', { method: 'POST' })", []),
                ("none given, asked", python.replace(", methods=['POST']", ""), "fetch('/users')", ["write_users"]),
                ("not known", python.replace("['POST']", "METHODS"), "fetch('/users')", ["write_users"]), ("not known either", python.replace("methods=['POST']", "**more"), "fetch('/users')", ["write_users"])):
            with self.subTest(name):
                self.write("server.py", server)
                self.write("page.ts", f"export function page(id) {{ return {client}; }}\n")
                packet = self.impact("page")
                self.assertEqual([b["symbol"] for b in packet["bindings"]], want)
                self.assertEqual({b["certainty"] for b in packet["bindings"]}, {"inferred"} if want else set())
                self.assertEqual(packet.get("dynamic_keys", 0), "two parts" in name)
        os.remove(self.root / "server.py")
        self.write("server.go", go)
        for call, method in (('NewRequest("GET", "https://example.test/users", nil)', "GET"), ("NewRequest(http.MethodPost, \"/users\", nil)", "POST"),
                             ('NewRequestWithContext(ctx, "PUT", "/users", nil)', "PUT"), ('NewRequest(kind, "/users", nil)', None)):
            with self.subTest(call):
                self.write("client.go", f"package main\nfunc ask() {{ http.{call} }}\n")
                link, = self.impact("ask")["bindings"]
                self.assertEqual((link["symbol"], link.get("method")), ("read_users", method))

    def test_a_file_that_was_skipped_makes_an_answer_incomplete(self):
        self.write("a.py", "def one():\n    return 1\n")
        self.assertTrue(self.impact("one")["complete"])
        self.assertNotIn("lookup_gaps", self.cli("slice", "--symbol", "one"))
        self.write("b.py", "x = 1\n" * 750_000)
        packet = self.impact("one")
        self.assertEqual((packet["complete"], packet["gaps"]), (False, ["extraction_limit"]))
        self.cli("impact", "--symbol", "two", error="extraction_limit")
        self.assertEqual(self.cli("slice", "--symbol", "one")["lookup_gaps"], ["extraction_limit"])
        self.cli("slice", "--symbol", "two", error="extraction_limit")
        self.write("c.py", "def one():\n    return 2\n")
        self.assertEqual(self.impact("one")["gaps"], ["extraction_limit"])
        self.assertEqual(self.cli("slice", "--symbol", "one")["lookup_gaps"], ["extraction_limit"])

    def test_the_method_in_the_options_of_fetch(self):
        self.write("server.py", "@app.get('/users')\ndef read_all():\n    return 1\n\n@app.post('/users')\ndef create_one():\n    return 1\n")
        both = {"read_all", "create_one"}
        for options, reached in {
                "{ headers: { Accept: 'application/json' } }": {"read_all"}, "{}": {"read_all"}, "{ signal, headers: h(a, b), }": {"read_all"},
                "{ headers: { method: 'POST' } }": {"read_all"}, "{ body: `${a} method: ${f({ method: 1 })}` }": {"read_all"},
                "{ headers: {}, method: 'POST' }": {"create_one"}, "{ 'method': 'POST' }": {"create_one"}, '{ "headers": {}, "method": "post", body }': {"create_one"},
                "{ method: 'POST' as const }": {"create_one"}, "{ method: 'GET', method: 'POST' }": {"create_one"},
                "{ ...rest }": both, "{ headers: {}, ...rest }": both, "{ [key]: 'POST' }": both, "{ method }": both, "{ method: kind }": both,
                "{ method: x ? 'POST' : 'GET' }": both, "{ method: 'P' + rest }": both, "{ get method() { return 'POST'; } }": both, "{ method() {} }": both,
                "options": both}.items():
            with self.subTest(options):
                self.write("page.ts", f"export function page() {{ return fetch('/users', {options}); }}\n")
                rows = self.impact("page")["bindings"]
                self.assertEqual({b["symbol"] for b in rows}, reached)
                self.assertEqual({b["reason"] for b in rows}, {"same_route"} if len(reached) == 1 else {"ambiguous"})

    def test_the_object_of_a_call_is_what_the_dot_belongs_to(self):
        self.write("server.js", "function list() {}\nfunction setup() {\n  app\n    .get('/users', list);\n}\n")
        for call, linked in (("axios.get('/users')", True), ("axios\n    .get('/users')", True), ("axios.\n    get('/users')", True), ("axios\n    ?.get('/users')", True),
                             ("x ? axios : get('/users')", False), ("({ axios: get('/users') })", False), ("[axios, ...get('/users')]", False)):
            with self.subTest(call):
                self.write("page.js", f"function page() {{\n  return {call};\n}}\n")
                self.assertEqual([b["key"] for b in self.impact("page")["bindings"]], ["/users"] if linked else [])

    def test_the_root_route_is_one_like_the_others(self):
        self.write("server.py", "@app.get('/')\ndef read_root():\n    return 1\n\n@app.post('/')\ndef write_root():\n    return 1\n")
        self.write("page.ts", "export function page() { return fetch('/'); }\nexport function other(o) { return fetch('/', o); }\n"
                              "export function far() { return fetch(`${BASE}/`); }\nexport function deep() { return fetch('/deep'); }\n")
        link, = self.impact("page")["bindings"]
        self.assertEqual((link["symbol"], link["reason"]), ("read_root", "same_route"))
        self.assertEqual({(b["symbol"], b["reason"], b["candidates"]) for b in self.impact("other")["bindings"]}, {("read_root", "ambiguous", 2), ("write_root", "ambiguous", 2)})
        self.assertEqual([self.impact(name)["bindings"] for name in ("far", "deep")], [[], []])
        self.write("again.js", "function home() {}\napp.get('/', home);\n")
        self.assertEqual({b["symbol"] for b in self.impact("page")["bindings"]}, {"read_root", "home"})
        self.assertEqual({b["candidates"] for b in self.impact("page")["bindings"]}, {2})

    def test_a_type_with_more_functions_than_the_limit_says_so(self):
        for count in (255, 256):
            self.write("a.py", "class Many:\n" + "".join(f"    def m{i}(self):\n        pass\n" for i in range(count)) + f"\ndef use(x):\n    x.m{count - 1}()\n")
            packet = self.impact("Many")
            self.assertEqual((packet["members"], packet["complete"], packet.get("gaps", [])), (255, count == 255, [] if count == 255 else ["impact_limit"]))

    def test_a_key_is_not_read_from_another_place(self):
        # A parser finds a call here, but does not say where its arguments start.
        self.write("c.js", '\n"/first";\nfunction api() { return fetch?.("/users"); }\n')
        self.write("server.py", "@app.get('/users')\ndef users():\n    return []\n\n@app.get('/first')\ndef first():\n    return []\n")
        self.assertEqual([b["symbol"] for b in self.impact("users")["bindings"]], ["api"])
        self.assertEqual(self.impact("first")["bindings"], [])
        (self.root / "server.py").unlink()
        self.assertIn("api", json.dumps(self.impact("/users")))
        self.cli("impact", "--symbol", "/first", error="symbol_not_found")
        self.write("c.js", '\n"/first";\nfunction api(client) { return client`/users`, new fetch; }\n')
        self.cli("impact", "--symbol", "/first", error="symbol_not_found")

    def test_what_was_not_read_is_not_said_to_be_absent_or_the_only_one(self):
        # More source than the 64 MiB that one query reads. The last file is too long for what is left.
        self.write("a.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction early() { return invoke("get_user"); }\n')
        self.write("a.rs", "#[tauri::command]\nfn get_user() {}\nfn main() { tauri::generate_handler![get_user]; }\n")
        self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("early")["bindings"]], [("inferred", "exact_key")])
        filler = ('"' + "x" * 98 + '"\n') * 10300
        for i in range(64):
            self.write(f"b{i:02}.py", filler)
        self.write("z.py", "def late_name():\n    return 1\n\ndef uses_it():\n    return late_name()\n" + filler)
        self.assertFalse(self.impact("early")["complete"])
        self.assertIn("path", self.cli("impact", "--symbol", "late_name", error="extraction_limit")["message"])
        packet = self.impact("late_name", "--path", "z.py")
        self.assertEqual(([c["symbol"] for c in packet["callers"]], packet["gaps"]), (["uses_it"], ["extraction_limit"]))
        self.cli("impact", "--symbol", "no_such_name", "--path", "z.py", error="symbol_not_found")
        # A symbol alone reads only the files that have the word, so here all of them need it.
        answer = self.cli("slice", "--path", "z.py", "--symbol", "late_name", "--include", "callers")
        self.assertEqual([c["symbol"] for c in answer["callers"]], ["uses_it"])
        for i in range(64):
            self.write(f"b{i:02}.py", "# late_name\n" + filler)
        self.cli("slice", "--symbol", "late_name", error="extraction_limit")

    def test_a_plugin_key_names_its_plugin(self):
        self.write("menu/src/lib.rs", 'use tauri::plugin::Builder;\n#[tauri::command]\nfn popup() {}\n'
                   'pub fn init() { Builder::new("menu").invoke_handler(tauri::generate_handler![popup]); }\n')
        self.write("tray/src/lib.rs", '#[tauri::command]\nfn popup() {}\n'
                   'pub fn init() { tauri::plugin::Builder::<tauri::Wry>::new("tray").invoke_handler(tauri::generate_handler![popup]); }\n')
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:menu|popup"); }\n')
        packet = self.impact("page", "--path", "ui.ts")
        self.assertEqual([(b["path"], b["certainty"], b["reason"]) for b in packet["bindings"]],
                         [("menu/src/lib.rs", "inferred", "exact_key")])
        self.assertEqual(self.impact("page", "--path", "ui.ts")["bindings"][0]["key"], "plugin:menu|popup")
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:other|popup"); }\n')
        self.assertEqual(self.impact("page", "--path", "ui.ts")["bindings"], [])

    def test_a_plugin_key_with_no_handler_in_that_plugin_is_still_shown(self):
        self.write("menu/src/lib.rs", 'use tauri::plugin::Builder;\n#[tauri::command]\nfn popup() {}\n'
                   'pub fn init() { Builder::new("menu").invoke_handler(tauri::generate_handler![popup]); }\n')
        self.write("other/src/lib.rs", '#[tauri::command]\nfn popup() {}\n'
                   'pub fn init() { tauri::plugin::Builder::new("other").invoke_handler(tauri::generate_handler![popup]); }\n')
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:missing|popup"); }\n')
        packet = self.impact("plugin:missing|popup")
        self.assertEqual(packet["kind"], "key")
        self.assertEqual(packet.get("bindings", []), [])
        self.assertEqual([(u["path"], u["role"], u["key"]) for u in packet["unlinked"]],
                         [("ui.ts", "use", "plugin:missing|popup")])
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:menu|popup"); }\n')
        packet = self.impact("plugin:menu|popup")
        self.assertEqual([(b["handler"]["path"], b["certainty"], b["reason"]) for b in packet["bindings"]],
                         [("menu/src/lib.rs", "inferred", "exact_key")])
        self.assertEqual(packet.get("unlinked", []), [])

    def test_a_command_with_root_crate_is_a_handler(self):
        self.write("menu/src/lib.rs", 'use crate::command;\n#[command(root = "crate")]\nfn popup() {}\n'
                   'pub fn init() { tauri::plugin::Builder::new("menu").invoke_handler(tauri::generate_handler![popup]); }\n')
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:menu|popup"); }\n')
        packet = self.impact("plugin:menu|popup")
        self.assertEqual([(b["handler"]["path"], b["handler"]["symbol"], b["certainty"], b["reason"]) for b in packet["bindings"]],
                         [("menu/src/lib.rs", "popup", "inferred", "exact_key")])
        self.write("menu/src/lib.rs", 'use clap::Parser;\n#[command(name = "popup")]\nfn popup() {}\n'
                   'pub fn init() { tauri::plugin::Builder::new("menu").invoke_handler(tauri::generate_handler![popup]); }\n')
        packet = self.impact("plugin:menu|popup")
        self.assertEqual(packet.get("bindings", []), [])
        self.assertEqual([(u["path"], u["role"]) for u in packet["unlinked"]], [("ui.ts", "use")])

    def test_a_plugin_builder_can_name_its_type_and_live_in_another_file(self):
        self.write("tray/src/lib.rs", '#[tauri::command]\nfn popup() {}\n'
                   'pub fn init() { tauri::plugin::Builder::<tauri::Wry>::new("tray").invoke_handler(tauri::generate_handler![popup]); }\n')
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:tray|popup"); }\n')
        self.assertEqual([(b["handler"]["path"], b["certainty"], b["reason"]) for b in self.impact("plugin:tray|popup")["bindings"]],
                         [("tray/src/lib.rs", "inferred", "exact_key")])
        self.write("menu/src/build.rs", 'pub fn init() { tauri::plugin::Builder::new("menu"); }\n')
        self.write("menu/src/lib.rs", '#[tauri::command]\nfn popup() {}\n'
                   'pub fn start() { tauri::generate_handler![popup]; }\n')
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() { return invoke("plugin:menu|popup"); }\n')
        self.assertEqual([(b["handler"]["path"], b["certainty"]) for b in self.impact("plugin:menu|popup")["bindings"]],
                         [("menu/src/lib.rs", "inferred")])

    def test_an_optional_method_read_by_a_text_is_found(self):
        self.write("main.js", "const { ipcMain } = require('electron');\nfunction setup() {\n  ipcMain?.['on']('save', () => 1);\n}\n")
        self.write("page.js", "const { ipcRenderer } = require('electron');\nfunction save() { return ipcRenderer.send('save'); }\n")
        self.assertEqual([(b["protocol"], b["certainty"]) for b in self.impact("save")["bindings"]], [("electron_send", "inferred")])

    def test_a_method_or_invoke_can_be_written_with_a_text_or_a_blank(self):
        self.write("main.js", "const { ipcMain } = require('electron');\nfunction setup() {\n  ipcMain['on']('save', () => 1);\n"
                              "  ipcMain[\"handle\"]('load', () => 1);\n}\n")
        self.write("page.js", "const { ipcRenderer } = require('electron');\nfunction save() { return ipcRenderer.send('save'); }\n"
                              "function load() { return ipcRenderer.invoke('load'); }\n")
        self.assertEqual([(b["protocol"], b["certainty"]) for b in self.impact("save")["bindings"]], [("electron_send", "inferred")])
        self.assertEqual([(b["protocol"], b["certainty"]) for b in self.impact("load")["bindings"]], [("electron_ipc", "inferred")])
        self.write("main.rs", "#[tauri::command]\nfn get_user() {}\nfn main() { tauri::generate_handler![get_user]; }\n")
        self.write("ui.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction caller() { return invoke <User>("get_user"); }\n')
        self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("caller")["bindings"]], [("inferred", "exact_key")])

    def test_text_before_a_line_that_starts_with_a_bracket_is_not_a_call(self):
        self.write("main.rs", "#[tauri::command]\nfn get_user() {}\nfn main() { tauri::generate_handler![get_user]; }\n")
        self.write("ui.tsx", 'import { invoke } from "@tauri-apps/api/core";\nfunction caller() { return invoke("get_user"); }\n'
                             'function Page() {\n  return (\n    <p>\n      invoke\n("get_user")\n    </p>\n  );\n}\n')
        self.write("ui.vue", '<script>\nimport { invoke } from "@tauri-apps/api/core";\nfunction other() { return invoke("get_user"); }\n'
                             '</script>\n<p>\ninvoke\n("get_user")\n</p>\n')
        paths = {b["path"] for b in self.impact("get_user")["bindings"]}
        self.assertEqual(paths, {"ui.tsx", "ui.vue"})
        self.assertEqual({b["symbol"] for b in self.impact("get_user")["bindings"]}, {"caller", "other"})
        self.write("page.ts", 'import { invoke } from "@tauri-apps/api/core";\nfunction page() {\n  return invoke\n    ("get_user");\n}\n')
        self.assertEqual([(b["certainty"], b["reason"]) for b in self.impact("page")["bindings"]], [("inferred", "exact_key")])


if __name__ == "__main__":
    unittest.main()
