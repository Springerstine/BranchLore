"""What the secret filter excludes, what it must leave alone, that an excluded file leaves no text behind, and the
list of excluded entries.

Every credential here is made up and put together at run time, so this file has none in it.
Set BRANCHLORE_PREVIOUS_EXE to an earlier build to run the tests that share a database with it.
"""
import errno
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest

EXE = sys.argv.pop(1)
SLOWDOWN = int(os.environ.get("BRANCHLORE_TEST_SLOWDOWN", 1))    # CMake sets it for sanitizer builds.
PREVIOUS = os.environ.get("BRANCHLORE_PREVIOUS_EXE")
PASS, TOKEN, SECRET, KEY = "pass" + "word", "tok" + "en", "sec" + "ret", "api" + "_key"
MIXED = "fAkEvAl" + "xQzWpRtKjHg"        # Mixed case without a two-digit run, so it could be a name.
WORDS = "fake" + "phrase" + "only"
CAMEL = "correct" + "Horse"
LABEL = "auth" + TOKEN.title()
SNAKE = "auth_" + TOKEN
SHAPED = "my" + PASS.title()
DIGITS = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"


class SecretFilter(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root, self.state = Path(tmp.name) / "source", Path(tmp.name) / "state"
        self.root.mkdir()

    def run_cli(self, op, *args, exe=EXE):
        result = subprocess.run([exe, op, "--root", str(self.root), "--state-dir", str(self.state), *args],
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def excluded(self, files):
        """The labels of the files that a scan excludes, from {label: (file name, text)}."""
        paths = {label: f"case{number}/{name}" for number, (label, (name, _)) in enumerate(files.items())}
        for label, path in paths.items():
            (self.root / path).parent.mkdir()
            (self.root / path).write_text(f"{files[label][1]}\nmarkerline\n")
        self.run_cli("index")
        listed = self.listed()
        return {label for label, path in paths.items() if path in listed}

    def hides(self, files):
        self.assertEqual(set(files) - self.excluded(files), set(), "still indexed")

    def keeps(self, files):
        self.assertEqual(self.excluded(files), set(), "excluded")

    def test_unquoted_random_tokens(self):
        self.hides({
            "python": ("a.py", f"{TOKEN} = {MIXED}"),
            "text": ("a.txt", f"{PASS}: {MIXED}"),
            "after a dot": ("a.md", f"{TOKEN}={MIXED}.part"),
            "camelCase name": ("a.txt", f"db{PASS.title()}={MIXED}"),
        })

    def test_unquoted_words_in_scripts_are_text(self):
        value = "FakePhrase" + "Only"
        self.hides({
            "shell": ("a.sh", f"DB_{PASS.upper()}={value}"),
            "makefile": ("Makefile", f"{TOKEN.upper()} := {value}"),
            "dockerfile": ("Dockerfile", f"ENV {TOKEN.upper()}={value}"),
            "camelCase name in YAML": ("a.yaml", f"db{PASS.title()}: {value}"),
        })

    def test_other_assignment_signs(self):
        self.hides({
            "go": ("a.go", f'{PASS} := "{WORDS}"'),
            "go raw": ("a.go", f"{TOKEN} := `{WORDS}`"),
            "php": ("a.php", f"'{PASS}' => '{WORDS}',"),
            "ruby": ("a.rb", f':{SECRET} => "{WORDS}"'),
        })

    def test_typed_assignments(self):
        self.hides({
            "python": ("a.py", f'{PASS}: str = "{WORDS}"'),
            "python generic": ("a.py", f'{TOKEN}: Optional[Dict[str, str]] = "{WORDS}"'),
            "typescript": ("a.ts", f"const {TOKEN}: string | null = '{WORDS}'"),
            "typescript optional": ("a.ts", f"{SECRET}?: string = '{WORDS}'"),
            "rust": ("a.rs", f"const {TOKEN.upper()}: &'static str = \"{WORDS}\";"),
            "kotlin": ("a.kt", f'val {PASS}: String? = "{WORDS}"'),
            "go": ("a.go", f'var {PASS} string = "{WORDS}"'),
            "c array": ("a.c", f'char {PASS}[64] = "{WORDS}";'),
        })

    def test_string_forms(self):
        self.hides({
            "bytes": ("a.py", f'{PASS} = b"{WORDS}"'),
            "raw bytes": ("a.py", f"{PASS} = rb'{WORDS}'"),
            "f-string": ("a.py", f'{PASS} = f"{WORDS}{{suffix}}"'),
            "rust raw": ("a.rs", f'let {TOKEN} = r#"{WORDS}"#;'),
            "c# verbatim": ("a.cs", f'var {PASS} = @"{WORDS}";'),
            "c++ wide": ("a.cpp", f'auto {PASS} = L"{WORDS}";'),
            "triple": ("a.py", f'{PASS} = """{WORDS}"""'),
            "triple on its own line": ("a.py", f"{SECRET} = '''\n    {WORDS}\n'''"),
            "backtick": ("a.js", f"const {TOKEN} = `{WORDS}`"),
            "backtick with a variable": ("a.js", f"const {TOKEN} = `{WORDS}${{suffix}}`"),
        })

    def test_camel_case_names(self):
        self.hides({
            "db": ("a.js", f'db{PASS.title()} = "{WORDS}"'),
            "acronym": ("a.cs", f'DB{PASS.title()} = "{WORDS}"'),
            "json": ("a.json", f'{{"access{TOKEN.title()}": "{WORDS}"}}'),
            "api key": ("a.ts", f"stripeApi{'Key'}: '{WORDS}'"),
        })

    def test_provider_tokens(self):
        body = DIGITS * 2
        tokens = {
            "xox" + "b-": 40, "xox" + "p-": 40, "xap" + "p-": 40, "sk_" + "live_": 24, "rk_" + "test_": 24,
            "whs" + "ec_": 32, "AI" + "za": 35, "GOC" + "SPX-": 28, "glp" + "at-": 20, "np" + "m_": 36,
            "pypi-" + "AgE": 60, "h" + "f_": 34, "dckr" + "_pat_": 27, "dop" + "_v1_": 64, "shp" + "at_": 32,
        }
        files = {prefix: ("a.py", f'send("{prefix}{body[:size]}")') for prefix, size in tokens.items()}
        files["sendgrid"] = ("a.py", f'send("{"S" + "G"}.{body[:22]}.{body[:43]}")')
        files["slack webhook"] = ("a.py", f'post("https://hooks.slack' + f'.com/services/T{body[:9]}/B{body[:9]}/{body[:24]}")')
        self.hides(files)

    def test_look_alikes_stay_indexed(self):
        body = DIGITS * 2
        self.keeps({
            "camelCase value": ("a.py", f"{PASS} = dbPassword\n{TOKEN} = requestTokenFromUser\n{SECRET} = getDbSecretKey"),
            "dotted value": ("a.js", f"{TOKEN} = response.accessTokenValue\n{SECRET} = this.config.clientSecret"),
            "variables after other signs": ("a.go", f"{TOKEN} := parser.NextToken()\n{PASS} := userInput"),
            "variables after an arrow": ("a.php", f"'{PASS}' => $request->input,\n'{TOKEN}' => $csrf,"),
            "arrow functions": ("a.js", f"list.map({TOKEN} => `<li>${{{TOKEN}}}</li>`)"),
            "types only": ("a.ts", f"interface A {{ {TOKEN}: string; access{TOKEN.title()}: string | undefined }}"),
            "typed parameters": ("a.rs", f"fn f({TOKEN}: &'static str, other: &'static str) {{}}"),
            "typed call": ("a.py", f"{TOKEN}: str = load_value(name)"),
            "typed placeholder": ("a.py", f'{PASS}: str = "changeme"'),
            "scope": ("a.php", f"Csrf{TOKEN.title()}::using('something')"),
            "comparison": ("a.js", f'if (next{TOKEN.title()} == "identifier") {{}}'),
            "empty triple": ("a.py", f'{PASS} = """"""'),
            "other words": ("a.py", f'{TOKEN}izer = "{WORDS}"\n{TOKEN}s = "{WORDS}"\n{PASS}less = "{WORDS}"'),
            "scripts": ("a.sh", f"{TOKEN.upper()}=${{INPUT_VALUE}}\n{PASS.upper()}=$OTHER_VALUE"),
            "masked examples": ("a.md", f'{"xox" + "b-"}{"x" * 12}-{"x" * 24}\n{"sk_" + "test_"}{"X" * 24}'),
            "longer names": ("a.py", f'my_{"np" + "m_"}{body[:36]} = 1\n{"np" + "m_"}install_all_of_the_packages_in_the_tree = 1'),
        })

    def test_unquoted_code_stays_indexed(self):
        self.keeps({
            "parameter type": ("a.rs", f"fn store(&mut self, {SECRET}: SealedName) {{}}"),
            "reference type": ("a.rs", f"fn check(port: u16, {TOKEN}: &DoorPass) -> bool {{ true }}"),
            "generic type": ("a.rs", f"struct A {{ {TOKEN}: Option<String>, {SECRET}: Vec<u8> }}"),
            "typed value": ("a.rs", f"let {TOKEN}: Option<String> = None;"),
            "typed path": ("a.rs", f"let {TOKEN}: door::Pass = door::Pass::issue();"),
            "short type": ("a.ts", f"class A {{ find({TOKEN}: string): Partial<Door>; }}"),
            "enum variant": ("a.rs", f"let row = Row {{ {TOKEN}: Kind::Opening, id }};"),
            "path call": ("a.rs", f"let {TOKEN} = DoorPass::issue()?;"),
            "path call with arguments": ("a.rs", f"let {TOKEN} = DoorPass::parse(input, 3)?;"),
            "path that starts with the word": ("a.rs", f"let next = {TOKEN.title()}::parse(line, start);\n"
                                               f"if door == {TOKEN.title()}::Opening && open {{ shut(); }}\n"
                                               f"match {SECRET.title()}::load_from(path) {{ _ => 1 }}"),
            "c++ members": ("a.cpp", f"void {TOKEN.title()}::reset_all(int start) {{}}\n{TOKEN.title()}::~{TOKEN.title()}() {{}}"),
            "call chain": ("a.rs", f'let {SECRET} = fields.get("{SECRET}").and_then(Field::as_text).unwrap_or("");'),
            "call chain on lines": ("a.rs", f'let {TOKEN} = Door::open(id)\n    .await\n    .map_err(|_| Fault::Door)?;'),
            "file read": ("a.rs", f'let {TOKEN} = fs::read_to_string(dir.join("door-{TOKEN}")).expect("the door {TOKEN}");'),
            "format": ("a.rs", f'let {TOKEN} = format!("door {{}}", id);'),
            "format of values": ("a.rs", f'let {TOKEN} = format!("{{:?}}-{{id}}", door);'),
            "format in other languages": ("a.cpp", f'auto {TOKEN} = fmt::format("{{}}-{{}}", door, id);'),
            "after a raw string": ("a.rs", f'let slash = r"\\"; let {TOKEN} = DoorPass::issue()?;'),
            "after simple variable parts": ("a.js", f"const x = `${{a['b']}} ${{c ? 'd' : 'e'}}`; const {TOKEN} = request.headers.get('x-door')?.trim();"),
            "after an f-string": ("a.py", f"x = f\"{{a['b']}}\"\n{TOKEN} = self.door.open(1).name"),
            "after a division": ("a.js", f'const half = size / 2; const {TOKEN} = request.headers.get("x-door")?.trim();'),
            "same name": ("a.rs", f'json!({{\n    "door_{SECRET}": door_{SECRET},\n    "open": open\n}})'),
            "same last word": ("a.py", f"connect({PASS}=door_{PASS}, port=1)"),
            "match arm": ("a.rs", f'match fault {{ Fault::{SECRET.title()} => "the drawer has a {SECRET} note", }}'),
            "index": ("a.c", f"{PASS} = c->argv[1];"),
            "named index": ("a.py", f'{PASS} = self.options["DOOR_{PASS.upper()}"]'),
            "optional chain": ("a.ts", f'const {TOKEN} = request.headers.get("x-door")?.trim();'),
            "typed generic annotation": ("a.py", f"self._{TOKEN}: contextvars.Token[AppContext] | None = None"),
            "typed generic without a value": ("a.py", f"{TOKEN}: contextvars.Token[AppContext] | None"),
            "typed list union": ("a.py", f"{TOKEN}: list[str] | None"),
            "constructor of a variable": ("a.rs", f"webdav_{PASS}: Some({PASS}),"),
            "plain call of a name": ("a.rs", f"let {TOKEN} = wrap({TOKEN});"),
            "quoted field label in a documentation example": ("a.ts",
                "/**\n * ```typescript\n * emit('loaded', { loggedIn: true, "
                f"{TOKEN}: '{LABEL}' }});\n * ```\n */\nexport const n = 1;"),
            "quoted snake label in a documentation example": ("a.js",
                "/**\n * ```js\n * payload."
                f"{TOKEN} = '{SNAKE}';\n * ```\n */\nexport const n = 1;"),
            "template interpolation of a field": ("a.ts",
                f"console.log(`loaded, {TOKEN}: ${{event.payload.{TOKEN}}}`);"),
            "parse.ts after a regex with quotes": ("parse.ts",
                'input.replace(/\\\\/g, "/");\n'
                "export function parseAuth(input = \"\") {\n"
                "  const [username, password] = input.split(\":\");\n"
                "  return { username: decode(username), password: decode(password) };\n"
                "}"),
        })

    def test_quoted_password_after_a_regex_stays_hidden(self):
        self.hides({
            "quoted password": ("a.ts", f'const {PASS} = "{WORDS}";'),
            "quoted password after a regex": ("parse.ts",
                f'input.replace(/\\\\/g, "/");\nconst {PASS} = "{WORDS}";'),
        })

    def test_regex_and_division_after_a_brace(self):
        self.keeps({
            "regex after a brace": ("a.ts",
                "if (ok) {}\n"
                f"/[/\"]/.test(input);\n"
                "export function parseAuth(input = \"\") {\n"
                "  return { password: decode(password) };\n"
                "}"),
        })
    def test_quoted_password_after_division_stays_hidden(self):
        self.hides({
            "quoted password after division": ("a.ts",
                f"const n = {{v: 1}} / 2;\nconst {PASS} = \"{WORDS}\";"),
            "unquoted secret after division": ("a.txt",
                f"n = {{v: 1}} / 2\n{PASS}: {MIXED}"),
        })

    def test_unsure_javascript_still_fail_closes(self):
        self.hides({
            "jsx text": ("a.ts",
                "f(<p>\n</p>);\n"
                "export function parseAuth(input = \"\") {\n"
                "  return { password: decode(password) };\n"
                "}"),
        })

    def test_literals_in_code_stay_hidden(self):
        value = WORDS
        self.hides({
            "call argument": ("a.rs", f'let {TOKEN} = DoorPass::from("{value}");'),
            "raw argument": ("a.rs", f'let {TOKEN} = DoorPass::from(r#"{value}"#);'),
            "argument of a path that starts with the word": ("a.rs", f'open({TOKEN.title()}::from("{value}"));'),
            "default for such a path": ("a.js", f'open({TOKEN.title()}::load_it(1) || "{value}")'),
            "body of such a path": ("a.rs", f'open({TOKEN.title()}::FromText {{ text: "{value}" }});'),
            "next to such a path": ("a.rs", f'open({TOKEN.title()}::PlainText, "{value}");'),
            "lines after such a path": ("a.rs", f'open({TOKEN.title()}::PlainText,\n    3,\n    "{value}");'),
            "added to such a path": ("a.rs", f'let next = {TOKEN.title()}::Opening\n    + "{value}";'),
            "arm of such a path": ("a.rs", f'match next {{ {TOKEN.title()}::Opening =>\n    "{value}", }}'),
            "later in such an arm": ("a.rs", f'match next {{ {TOKEN.title()}::Opening => door\n    .name()\n    .or("{value}"), }}'),
            "nested argument": ("a.rs", f'let {TOKEN} = DoorPass::wrap(Some(Text::new("{value}")))?;'),
            "second argument": ("a.py", f'{TOKEN} = options.get("door", "{value}").strip()'),
            "default": ("a.rs", f'let {SECRET} = fields.get("{SECRET}").unwrap_or("{value}");'),
            "default on the next line": ("a.rs", f'let {TOKEN} = DoorPass::load()\n    .unwrap_or("{value}");'),
            "short default": ("a.rs", f'let {SECRET} = fields.get("{SECRET}").unwrap_or("fake4u");'),
            "or": ("a.js", f"const {TOKEN} = Door::open() || '{value}';"),
            "or on the next line": ("a.py", f'connect({TOKEN}=door.open(1).name\n    or "{value}")'),
            "conditional": ("a.ts", f"const {TOKEN} = door.open(id).ok\n  ? '{value}'\n  : other;"),
            "body": ("a.rs", f'let {TOKEN} = DoorPass::Raw {{ text: "{value}" }};'),
            "typed value": ("a.rs", f'let {TOKEN}: Option<String> = Some("{value}".into());'),
            "same name, other value": ("a.py", f'f(door_{TOKEN}=door_{TOKEN} or "{value}")'),
            "comment in a call": ("a.rs", f'let {TOKEN} = DoorPass::load(1 /* " */, "{value}");'),
            "format": ("a.rs", f'let {TOKEN} = format!("{value}{{}}", id);'),
            "match arm": ("a.rs", f'match kind {{ Kind::{SECRET.title()} => "{value}", }}'),
            "match arm with random words": ("a.rs", f'match kind {{ Kind::{SECRET.title()} => "fake horse lamp river", }}'),
            "sentence for a plain name": ("a.rs", f'let {SECRET} = "the drawer is not a door";'),
            "sentence for a key": ("a.php", f"<?php $a = [Key::{PASS.title()} => 'the drawer is not a door'];"),
            "match arm outside rust": ("a.scala", f'x match {{ case Kind::{SECRET.title()} => "the drawer is not a door" }}'),
            "random name": ("a.rs", f"let {TOKEN} = Kind::{MIXED};"),
            "typed annotation with a literal": ("a.py", f'{TOKEN}: contextvars.Token[AppContext] | None = "{WORDS}"'),
            "constructor of a literal": ("a.rs", f'webdav_{PASS}: Kind::Some("{WORDS}"),'),
            "plain call of a long word": ("a.rs", f"let {TOKEN} = wrap({WORDS});"),
            "quoted camel credential": ("a.py", f'{PASS} = "{CAMEL}"'),
            "quoted field-shaped credential": ("a.py", f'{PASS} = "{SHAPED}"'),
            "quoted field label in code": ("a.ts", f"emit('loaded', {{ loggedIn: true, {TOKEN}: '{LABEL}' }});"),
            "quoted field label in a line comment": ("a.py", f"# {TOKEN}: '{LABEL}'"),
            "quoted field label in a block comment": ("a.ts", f"/* {TOKEN}: '{LABEL}' */\nexport const n = 1;"),
            "quoted credential in a documentation example": ("a.ts",
                "/**\n * ```typescript\n * const x = { "
                f"{PASS}: '{SHAPED}' }};\n * ```\n */\nexport const n = 1;"),
            "template interpolation of a literal": ("a.ts",
                f"console.log(`loaded, {TOKEN}: ${{{WORDS}}}`);"),
            "quoted label in config": ("a.json", f'{{"{TOKEN}": "{LABEL}"}}'),
        })

    def test_braces_do_not_hide_a_literal(self):
        guid = "{" + "0fake0fa-0fak-0fak-0fak-0fake0fake0f" + "}"
        mixed = "a{" + "F9#kE2mA8pK4" + "}z"
        values = {"guid": guid, "braces inside": mixed, "word": "{" + WORDS + "}", "escaped": "{{" + WORDS + "}}",
                  "split": "{fake}{phra}{seon}", "around a hole": "fakephr{}ase"}
        calls = {
            "call": ("a.rs", 'let {} = Client::from("{}");'), "chain": ("a.py", '{} = Client.load("{}").value'),
            "method": ("a.cs", 'var {} = Client.Load("{}").Value;'), "field": ("a.go", 'door.{} = api.New("{}").Value'),
            "format": ("a.rs", 'let {} = format!("{}");'), "format function": ("a.cpp", 'auto {} = fmt::format("{}");'),
        }
        self.hides({f"{call}, {label}": (name, form.replace("{}", TOKEN, 1).replace("{}", value, 1))
                    for call, (name, form) in calls.items() for label, value in values.items()} | {
            "nested formats": ("a.rs", f'let {TOKEN} = format!("fake{{}}", format!("phra{{}}", format!("seon{{}}", x)));'),
            "characters": ("a.rs", f"let {TOKEN} = DoorPass::from([{', '.join(map(repr, WORDS))}]);"),
            "after a raw argument": ("a.rs", f'let {TOKEN} = format!(r"{{}}\\", "{WORDS}", "a");'),
        })

    def test_code_shapes_in_text_stay_hidden(self):
        shapes = {"closing bracket": "FakePhrase)", "path": "Fake::Phrase::Only", "call": "Fake::phrase(only)",
                  "question mark": "FakePhrase?", "same last word": f"fake_{PASS}", "chain": "fake.phrase(only).again()"}
        places = {
            "line comment": ("a.rs", "// {}"), "after a quote": ("a.rs", "let q = '\"'; // {}"), "block": ("a.go", "/*\n{}\n*/"),
            "nested block": ("a.rs", "/* /* a */\n{}\n*/"), "string": ("a.c", 'x = "host {} port";'),
            "raw string": ("a.rs", 'let x = r#"\n"a" {}\n"#;'), "lines": ("a.rs", 'let x = "\n{}\n";'),
            "python comment": ("a.py", "x = 1  # don't\ny = 2  # {}"), "docstring": ("a.py", '"""It\'s\n\n{}\n"""'),
            "backtick": ("a.js", "const x = `${{a}}\n{}\n`;"), "go raw": ("a.go", "var a = `\\`\n// {}"),
            "verbatim": ("a.cs", 'var x = @"a ""\n{}\n";'), "c++ raw": ("a.cpp", 'auto x = R"q(\n"{}\n)q";'),
            "after a raw string": ("a.rs", 'let x = r"\\"; let y = "{}, a";'),
            "after a raw byte string": ("a.rs", 'let x = br"\\"; let y = "{}, a";'),
            "after a raw c string": ("a.rs", 'let x = cr"\\"; let y = "{}, a";'),
            "raw byte string": ("a.rs", 'let x = br#"a " {}, a "#;'), "raw c string": ("a.rs", 'let x = cr#"a " {}, a "#;'),
            "more hashes": ("a.rs", 'let x = br##"a "# {}, a "##;'), "swift raw": ("a.swift", 'let x = #"a " {}, a "#'),
            "escaped triple": ("a.py", 'x = """a \\"""\n{}, a\n"""'), "text block": ("a.java", 'x = """\na \\"""\n{}, a\n""";'),
            "four quotes": ("a.cs", 'var x = """"\na """\n{}, a\n"""";'),
            "after a last quote": ("a.kt", 'val x = """"a""""; val y = "{}, a"'),
            "nested quotes": ("a.kt", 'val x = "${{f("{}, a")}}"'), "nested backticks": ("a.js", "x = `${{a ? `{}, a` : 1}}`;"),
            "backticks after braces": ("a.js", "x = `${{a.map(b => {{ return 1; }}).concat(`{}, a`)}}`;"),
            "backticks after a quoted brace": ("a.js", "x = `${{f('}}', `{}, a`)}}`;"),
            "backticks after an escaped quote": ("a.ts", "x = `${{f('\\'}}', `{}, a`)}}`;"),
            "backticks after a brace in a comment": ("a.js", "x = `${{/* }} */ f(`{}, a`)}}`;"),
            "backticks after a brace in a regex": ("a.js", "x = `${{f(/}}/, `{}, a`)}}`;"),
            "tag after a slash": ("a.js", "x = <p><br/>\n{}, a\n<br/></p>;"),
            "quotes after a quoted brace": ("a.kt", "val x = \"${{f('}}', \"{}, a\")}}\""),
            "quotes after a brace in a comment": ("a.cs", 'var x = $"{{/* }} */ f("{}, a")}}";'),
            "quotes after a quoted brace in python": ("a.py", "x = f'{{f(\"}}\", '{}, a')}}'"),
            "quotes after a quoted bracket": ("a.swift", 'let x = "\\(f("))", "{}, a"))"'),
            "triple in triple": ("a.scala", 'val x = s"""${{f("""{}, a""")}}"""'),
            "verbatim in verbatim": ("a.cs", 'var x = $@"{{f(@"{}, a")}}";'),
            "variable part with lines": ("a.py", 'x = f"{{\n y}} {}, a"'),
            "after a lifetime": ("a.rs", "f::<'a>('\"'); let x = \"{}, a\";"),
            "after a swift regex": ("a.swift", 'let x = /"/; let y = "{}, a"'),
            "swift raw lines": ("a.swift", 'f(\n#"""\n{}, a\n"""#)'),
            "after triple quotes that are none": ("a.js", 'x = """; y = "{}, a";'),
            "after a quoted name": ("a.kt", 'fun `a "b`() {{}}; val x = "{}, a"'),
            "after xml": ("a.scala", 'val x = <p>"</p>; val y = "{}, a"'),
            "comment after a directive": ("a.c", "#define A 1 /* a\n{}, a */"), "spaced directive": ("a.c", "# if 0\n{}, a\n#endif"),
            "regex after a division": ("a.js", "x = a / 2; f(/{}, a/);"),
            "regex": ("a.js", "f(/[/]{}, a/);"), "after a regex": ("a.js", "f(/[/\"]/, \"{}, a\");"),
            "after a long number": ("a.cpp", "int x = 1'000; char y = '\"'; auto z = \"{}, a\";"),
            "comment on two lines": ("a.c", "// a \\\n{}, a"), "directive": ("a.c", "#error {}"), "disabled code": ("a.c", "#if 0\n{}\n#endif"),
            "jsx": ("a.js", "f(<p>\n{}\n</p>);"), "jsx file": ("a.tsx", "{}"), "php": ("a.php", "{}"),
            "text": ("a.txt", "{}"), "markdown": ("a.md", "{}"), "yaml": ("a.yaml", "{}"), "shell": ("a.sh", "{}"),
        }
        self.hides({f"{place}, {shape}": (name, form.format(f"{PASS}: {value}"))
                    for place, (name, form) in places.items() for shape, value in shapes.items()})

    def test_hidden_values_never_reach_an_answer(self):
        (self.root / "hidden.rs").write_text(f'fn doorway() {{ let {TOKEN} = DoorPass::from("{WORDS}"); }}\n')
        (self.root / "shown.rs").write_text(f"fn doorway() {{ let {TOKEN} = DoorPass::issue()?; }}\n")
        calls = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
                     "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}},
                 {"jsonrpc": "2.0", "method": "notifications/initialized"},
                 {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {
                     "name": "context", "arguments": {"task": f"doorway {WORDS}", "budget": {"bytes": 8192}}}}]
        command = [EXE, "mcp", "--mcp-full", "--root", str(self.root), "--state-dir", str(self.state)]
        reply = json.loads(subprocess.run(command, input="".join(json.dumps(call) + "\n" for call in calls), text=True,
                                          capture_output=True, timeout=30).stdout.splitlines()[-1])
        answers = [reply["result"]["content"][0]["text"]]
        answers += [self.run_cli("context", "--task", f"doorway {WORDS}", "--budget-bytes", "8192", *flags)
                    for flags in ((), ("--compact",), ("--grouped",))]
        for answer in answers:
            answer = json.loads(answer)
            answer.pop("task", None)
            self.assertIn("shown.rs", json.dumps(answer))
            self.assertNotIn("hidden.rs", json.dumps(answer))
            self.assertNotIn(f'from(\\"{WORDS}', json.dumps(answer))
        listing = self.run_cli("status", "--excluded")
        self.assertIn("hidden.rs", listing)
        self.assertNotIn(WORDS, listing)
        self.assertEqual(self.leftovers(WORDS), 0)

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_new_rules_apply_to_an_existing_database(self):
        (self.root / "code.rs").write_text(f"fn doorway() {{ let {TOKEN} = DoorPass::issue()?; }}\n")
        (self.root / "hidden.rs").write_text(f'fn doorway() {{ let {TOKEN} = DoorPass::from("{WORDS}"); }}\n')
        self.run_cli("index", exe=PREVIOUS)
        self.assertEqual(json.loads(self.run_cli("status", exe=PREVIOUS))["excluded"], 2)
        found = json.loads(self.run_cli("context", "--task", "doorway", "--budget-bytes", "8192"))["evidence"]
        self.assertEqual({entry["path"] for entry in found}, {"code.rs"})
        self.assertEqual(set(self.listed()), {"hidden.rs"})

    def test_hostile_input_is_quick(self):
        size = 4 * 1024 * 1024 - 64
        begin = "-----" + "BEGIN "
        text = ("http://a ", "eyJ", "eyJ.", begin, f"{TOKEN}=(", f"{TOKEN}=a.b(", f'{TOKEN}=f"', f"{TOKEN}:=",
                f'{TOKEN}="""', f"{TOKEN}=`${{", f"a{TOKEN.title()}=x ", f"{PASS}: List[", f"a{TOKEN.title()}=(", f"{PASS}: a",
                "SG.")
        code = (f"{TOKEN}=A::b(", f"{TOKEN}=A::b<", f"{TOKEN}=A::b\n", f"{TOKEN}=A.b('x')", 'R"', "/*", "a'", 'br#"')
        # Each starts with a line that makes the filter tell code from strings.
        first, half = f"{TOKEN} = DoorPass::issue()?;\n", size // 2
        strings = [("a.cs", '"' * half + "\n" + ('"' * run + "a") * (half // (run + 1))) for run in (100, half - 100)]
        strings += [("a.py", '"' * size), ("a.js", "\\'" * half), ("a.rs", "\\'" * half), ("a.js", "`${" + "'a'" * (size // 3)),
                    ("a.cpp", 'R"' + ")" * half + "(" + ")" * (half - 100))]
        cases = [(name, unit, (unit * (size // len(unit) + 1))[:size])
                 for units, names in ((text, ("a.py", "a.sh")), (code, ("a.rs", "a.cpp"))) for unit in units for name in names]
        cases += [(name, body[:20], first + body[:size - len(first)]) for name, body in strings]
        for name, label, body in cases:
            with self.subTest(label, name=name):
                path = self.root / name
                path.write_text(body + "\n")
                started = time.monotonic()
                self.run_cli("status")
                self.assertLess(time.monotonic() - started, 20 * SLOWDOWN)
                path.unlink()

    def leftovers(self, value):
        return sum(path.read_bytes().lower().count(value.lower().encode())
                   for path in self.state.rglob("*") if path.is_file())

    def excluded_later(self, first):
        """`first` indexes a file. This build then finds a secret in it, or in the same bytes under stricter rules."""
        target = self.root / "a.go"
        plain, hidden = f'other := "{WORDS}"\n', f'{PASS} := "{WORDS}"\n'
        target.write_text(hidden if first != EXE else plain)
        (self.root / "b.go").write_text("package main\n")
        query = ("context", "--task", WORDS, "--delta", "on", "--budget-bytes", "8192")
        self.assertIn(WORDS, self.run_cli(*query, exe=first).split('"evidence"')[1])
        self.assertGreater(self.leftovers(WORDS), 0)
        target.write_text(hidden)
        packet = json.loads(self.run_cli("context", "--task", WORDS, "--budget-bytes", "8192"))
        self.assertEqual([e for e in packet["evidence"] if e["path"] == "a.go"], [])
        self.assertEqual(self.leftovers(WORDS), 0)

    def test_slice_and_impact_erase_what_is_now_excluded(self):
        target = self.root / "a.go"
        (self.root / "b.go").write_text("package main\nfunc door() {}\n")
        for query, code in ((("slice", "--path", "b.go"), 0), (("impact", "--symbol", "door"), 0), (("slice", "--path", "a.go"), 1)):
            with self.subTest(query):
                target.write_text(f'other := "{WORDS}"\n')
                self.run_cli("index")
                db = self.database()
                before = db.execute("SELECT snapshot,generation FROM meta").fetchone()
                self.assertGreater(self.leftovers(WORDS), 0)
                target.write_text(f'{PASS} = "{WORDS}"\n')
                result = subprocess.run([EXE, *query, "--root", str(self.root), "--state-dir", str(self.state)], capture_output=True, timeout=30)
                self.assertEqual(result.returncode, code, result.stderr)
                self.assertEqual(self.leftovers(WORDS), 0)
                self.assertIsNone(self.erases())
                # The rest of the index was kept, and the snapshot before this one is still known.
                self.assertEqual(db.execute("SELECT prior_snapshot FROM meta").fetchone(), before[:1])
                self.assertEqual(db.execute("SELECT path FROM docs").fetchall(), [("b.go",)])
                # With the old text back, the file is indexed again, although the snapshot is the first one again.
                target.write_text(f'other := "{WORDS}"\n')
                self.run_cli("index")
                self.assertEqual(db.execute("SELECT path FROM docs ORDER BY path").fetchall(), [("a.go",), ("b.go",)])
                self.assertEqual(db.execute("SELECT snapshot FROM meta").fetchone(), before[:1])

    def test_an_index_that_lost_a_file_is_completed(self):
        target = self.root / "a.go"
        (self.root / "b.go").write_text("package main\n")
        target.write_text(f'other := "{WORDS}"\n')
        self.run_cli("index")
        target.write_text(f'{PASS} = "{WORDS}"\n')
        self.run_cli("slice", "--path", "b.go")
        target.write_text(f'other := "{WORDS}"\n')
        found = json.loads(self.run_cli("context", "--task", WORDS, "--budget-bytes", "8192"))["evidence"]
        self.assertEqual([entry["path"] for entry in found], ["a.go"])

    def test_failed_context_still_erases_what_is_now_excluded(self):
        target = self.root / "a.go"
        plain, hidden = f'other := "{WORDS}"\n', f'{PASS} := "{WORDS}"\n'
        target.write_text(plain)
        (self.root / "b.go").write_text("package main\n")
        self.run_cli("index")
        self.assertGreater(self.leftovers(WORDS), 0)
        target.write_text(hidden)
        result = subprocess.run([EXE, "context", "--task", WORDS, "--budget-bytes", "1",
                                 "--root", str(self.root), "--state-dir", str(self.state)],
                                capture_output=True, text=True, timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("budget_too_small", result.stderr)
        self.assertEqual(self.leftovers(WORDS), 0)

    def test_newly_excluded_file_leaves_no_text(self):
        self.excluded_later(EXE)

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_upgrade_removes_what_the_previous_build_indexed(self):
        self.excluded_later(PREVIOUS)
        # The previous build indexes it again, and this one removes it again.
        self.run_cli("index", exe=PREVIOUS)
        self.assertGreater(self.leftovers(WORDS), 0)
        self.run_cli("index")
        self.assertEqual(self.leftovers(WORDS), 0)

    def erases(self):
        """Whether a `status` rewrote the database file: None if it did not try."""
        result = subprocess.run([EXE, "status", "--root", str(self.root), "--state-dir", str(self.state)], text=True,
                                capture_output=True, timeout=30, env=dict(os.environ, BRANCHLORE_PROFILE="1"))
        self.assertEqual(result.returncode, 0, result.stderr)
        done = [line for line in result.stderr.splitlines() if line.startswith("profile_erase")]
        return done[0] == "profile_erase done=1" if done else None

    def database(self):
        db = sqlite3.connect(next(self.state.rglob("index.sqlite")), isolation_level=None)
        self.addCleanup(db.close)
        return db

    @unittest.skipUnless(PREVIOUS, "BRANCHLORE_PREVIOUS_EXE is not set")
    def test_first_run_after_an_upgrade_erases_what_was_already_removed(self):
        target = self.root / "a.go"
        target.write_text(f'other := "{WORDS}"\n')
        (self.root / "b.go").write_text("package main\n")
        self.run_cli("index", exe=PREVIOUS)
        # The previous build excludes the file itself, so this build finds nothing that has to leave the index.
        target.write_text(f'{PASS} = "{WORDS}"\n')
        self.run_cli("index", exe=PREVIOUS)
        db = self.database()
        db.execute("INSERT INTO decisions(id,status,lineage,snapshot,proposal,fingerprints) "
                   "VALUES('d','needs_review','files','','{}','{}')")
        db.execute("INSERT INTO reports VALUES('r','s','{}')")
        kept = [db.execute(f"SELECT * FROM {table}").fetchall() for table in ("decisions", "reports")]
        self.assertEqual(db.execute("SELECT count(*) FROM docs WHERE path='a.go'").fetchone(), (0,))
        self.assertGreater(self.leftovers(WORDS), 0)
        before = db.execute("SELECT snapshot,generation FROM meta").fetchone()
        self.assertIs(self.erases(), True)
        self.assertEqual(self.leftovers(WORDS), 0)
        self.assertEqual(db.execute("SELECT snapshot,generation FROM meta").fetchone(), before)
        self.assertEqual(db.execute("PRAGMA user_version").fetchone(), (5,))
        self.assertEqual([db.execute(f"SELECT * FROM {table}").fetchall() for table in ("decisions", "reports")], kept)
        self.assertIsNone(self.erases())
        # The previous build still opens and changes the database. After that, this one erases once more.
        target.write_text(f'other := "{WORDS}"\n')
        self.run_cli("index", exe=PREVIOUS)
        self.assertEqual(db.execute("SELECT count(*) FROM docs WHERE path='a.go'").fetchone(), (1,))
        target.write_text(f'{PASS} = "{WORDS}"\n')
        self.run_cli("index", exe=PREVIOUS)
        self.assertGreater(self.leftovers(WORDS), 0)
        self.assertIs(self.erases(), True)
        self.assertEqual(self.leftovers(WORDS), 0)
        self.assertIsNone(self.erases())

    def test_erasing_is_only_recorded_when_it_finished(self):
        (self.root / "a.go").write_text("package main\n")
        self.assertIsNone(self.erases())  # Nothing can be left in a new database.
        db, reader = self.database(), self.database()

        def pending():
            self.assertEqual(db.execute("SELECT staged_digest FROM meta").fetchone(), ("",))

        def read():
            reader.execute("BEGIN")
            reader.execute("SELECT count(*) FROM spans").fetchall()

        # Without a log, a reader blocks the commit too, and the whole command fails.
        db.execute("UPDATE meta SET staged_digest=''")
        read()
        result = subprocess.run([EXE, "status", "--root", str(self.root), "--state-dir", str(self.state)],
                                capture_output=True, text=True, timeout=30)
        self.assertIn('"storage_busy"', result.stderr)
        pending()
        reader.execute("COMMIT")
        self.assertIs(self.erases(), True)
        # With one, the command works, but the old pages cannot be dropped while the reader needs them.
        self.assertEqual(db.execute("PRAGMA journal_mode=wal").fetchone(), ("wal",))
        db.execute("UPDATE meta SET staged_digest=''")
        read()
        for _ in range(2):
            self.assertIs(self.erases(), False)
            pending()
        reader.execute("COMMIT")
        self.assertIs(self.erases(), True)
        self.assertIsNone(self.erases())

    def test_erasing_covers_unused_space_and_the_log(self):
        (self.root / "a.go").write_text(f'other := "{WORDS}"\n')
        (self.root / "kept.go").write_text("package main\n")
        self.run_cli("index")
        db = self.database()
        db.execute("PRAGMA journal_mode=wal")
        db.execute("PRAGMA secure_delete=off")
        db.execute("CREATE TABLE junk AS SELECT hex(randomblob(2000)) || ? AS text", (WORDS,))
        db.execute("DROP TABLE junk")
        (self.root / "a.go").write_text(f'{PASS} = "{WORDS}"\n')
        self.assertIs(self.erases(), True)
        self.assertEqual(self.leftovers(WORDS), 0)

    def test_only_exclusions_rewrite_the_database(self):
        folder = self.root / "folder"
        folder.mkdir()
        for name in ("one.go", "two.go", "folder/three.go"):
            (self.root / name).write_text(f'other := "{WORDS}"\n')
        self.assertIsNone(self.erases())
        (self.root / "one.go").write_text("package main\n")
        self.assertIsNone(self.erases())
        (self.root / "one.go").unlink()
        self.assertIsNone(self.erases())
        (folder / ".git").mkdir()
        self.assertIs(self.erases(), True)
        (self.root / "two.go").unlink()
        self.assertIsNone(self.erases())
        self.assertEqual(self.leftovers(WORDS), 0)

    def listed(self):
        out = self.run_cli("status", "--excluded")
        self.assertTrue(out.isascii() and out.rstrip("\n").isprintable(), out)
        packet = json.loads(out)
        entries = packet["excluded_entries"]
        self.assertEqual(len(entries), packet["excluded"] + packet["coverage"]["partial_paths"])
        return {entry.pop("path"): entry for entry in entries}

    def test_list_gives_every_reason(self):
        subprocess.run(["git", "init", "-q", str(self.root)], check=True)
        (self.root / ".gitignore").write_text("ignored.txt\n")
        for folder in ("nested/.git", "vendor/inside", "ordinary"):
            (self.root / folder).mkdir(parents=True)
        for name in ("ignored.txt", "server.key", "ordinary/one.txt", "ordinary/visible.txt"):
            (self.root / name).write_text("plain\n")
        os.link(self.root / "ordinary/one.txt", self.root / "ordinary/two.txt")
        (self.root / "link").symlink_to("ordinary")
        if hasattr(os, "mkfifo"):
            os.mkfifo(self.root / "pipe")
        # Windows treats nul.dat as the NUL device, so the bytes never land in a file.
        binary_name = "nulbytes.dat" if os.name == "nt" else "nul.dat"
        (self.root / binary_name).write_bytes(b"a\0b")
        (self.root / "latin.txt").write_bytes(b"caf\xe9\n")
        (self.root / "big.txt").write_bytes(b"a\n" * (2 * 1024 * 1024 + 1))
        (self.root / "long.txt").write_text("short\n\n" + "a" * 5000 + "\n")
        # One level at a time, because macOS takes at most 1,024 bytes in one path.
        if os.name == "nt":
            folder_path = self.root
            for _ in range(11):
                folder_path = folder_path / ("d" * 200)
                folder_path.mkdir()
        else:
            at = os.open(self.root, os.O_RDONLY)
            for _ in range(11):
                os.mkdir("d" * 200, dir_fd=at)
                below = os.open("d" * 200, os.O_RDONLY, dir_fd=at)
                os.close(at)
                at = below
            os.close(at)
        odd = {"odd\\\\\\xff\n.txt": {"reason": "name_not_utf8", "path_escaped": True}}
        try:
            with open(os.fsencode(self.root) + b"/odd\\\xff\n.txt", "w") as file:
                file.write("plain\n")
        except (OSError, UnicodeError) as error:
            # APFS and Windows have no such names.
            if sys.platform == "win32" or (sys.platform == "darwin" and getattr(error, "errno", None) == errno.EILSEQ):
                odd = {}
            else:
                raise
        found = self.listed()
        too_long = [path for path in found if len(path) > 2048]
        self.assertEqual([found.pop(path) for path in too_long], [{"directory": True, "reason": "path_too_long"}])
        folder = {"directory": True}
        expected = {
            ".git": folder | {"reason": "hidden_name"},
            ".gitignore": {"reason": "hidden_name"},
            "vendor": folder | {"reason": "blocked_name"},
            "server.key": {"reason": "blocked_name"},
            "ignored.txt": {"reason": "gitignored"},
            "nested": folder | {"reason": "nested_repository"},
            "ordinary/one.txt": {"reason": "hard_link"},
            "ordinary/two.txt": {"reason": "hard_link"},
            "link": {"reason": "symlink"},
            binary_name: {"reason": "binary"},
            "latin.txt": {"reason": "not_utf8"},
            "big.txt": {"reason": "too_large"},
            "long.txt": {"reason": "long_line", "line": 3},
        }
        if hasattr(os, "mkfifo"):
            expected["pipe"] = {"reason": "special_file"}
        self.assertEqual(found, odd | expected)

    def test_list_gives_rule_and_line_but_no_value(self):
        body = DIGITS * 2
        samples = [
            ("private_key", ["-----" + "BEGIN PRIVATE " + "KEY-----", body[:40], "-----" + "END PRIVATE " + "KEY-----"]),
            ("aws_key", ["AK" + "IA" + "ABCDEFGHIJKLMNOP"]),
            ("github_token", ["gh" + "p_" + body[:36]]),
            ("api_key", ["s" + "k-" + body[:40]]),
            ("jwt", ["ey" + "J" + body[:20] + "." + body[:20] + "." + body[:20]]),
            ("url_password", ["postgres://" + "user:" + body[:12] + "@host/db"]),
            ("assigned_secret", [f'{PASS} = "{WORDS}"']),
            ("provider_token", ["glp" + "at-" + body[:20]]),
        ]
        for number, (rule, lines) in enumerate(samples):
            (self.root / f"{rule}.txt").write_text("\ufefffirst\n" + "neighbourword\n" * number + "\n".join(lines) + "\nafter\n")
        (self.root / "late.py").write_text(f'first\n{SECRET} := "{WORDS}"\n')
        expected = {f"{rule}.txt": {"reason": "secret", "rule": rule, "line": number + 2}
                    for number, (rule, _) in enumerate(samples)}
        expected["late.py"] = {"reason": "secret", "rule": "assigned_secret", "line": 2}
        self.assertEqual(self.listed(), expected)
        out = self.run_cli("status", "--excluded")
        for text in [WORDS, body[:12], "neighbourword", "user", "after", *(line for _, lines in samples for line in lines)]:
            self.assertNotIn(text, out)
        # Exclusion metadata may keep the path and rule. Neighbouring file text must not remain.
        self.assertEqual(self.leftovers("neighbourword"), 0)
        for text in [WORDS, body[:12], "user", "after", *(line for _, lines in samples for line in lines)]:
            self.assertEqual(self.leftovers(text), 0, text)

    def test_list_escapes_odd_names(self):
        names = ["bell\x07\x1b[31m.txt", "delete\x7f.txt", "c1\x9b.txt", "right\u202eleft.txt", 'quote"\\.txt',
                 "caf\u00e9 \U0001f331.txt"]
        if os.name == "nt":
            names = [name for name in names if not set(name) & set('<>:"/\\|?*') and all(ord(c) >= 32 for c in name)]
        for name in names:
            (self.root / name).write_text(f'{PASS} = "{WORDS}"\n')
        out = self.run_cli("status", "--excluded")
        self.assertTrue(out.isascii(), out)
        self.assertTrue(out.endswith("\n") and out[:-1].isprintable(), out)
        self.assertEqual(set(self.listed()), set(names))

    def test_only_status_lists_excluded_entries(self):
        (self.root / "hiddenfile.py").write_text(f'{PASS} = "{WORDS}"\n')
        (self.root / "plain.py").write_text("plain words\n")
        context = ("context", "--task", "plain", "--budget-bytes", "8192")
        self.run_cli("status", "--excluded")
        for command in (context, ("explore", *context[1:]), ("index",), ("status",),
                        ("context", "--task", "plain", "--compact", "--grouped")):
            out = self.run_cli(*command)
            self.assertNotIn("hiddenfile", out)
            self.assertNotIn("excluded_entries", out)
        for command in (context, ("explore", *context[1:]), ("index",), ("expand", "--handle", "x"), ("mcp",), ("inspect",)):
            result = subprocess.run([EXE, *command, "--root", str(self.root), "--state-dir", str(self.state), "--excluded"],
                                    stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('"invalid_arguments"', result.stderr)
        calls = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
                     "protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}},
                 {"jsonrpc": "2.0", "method": "notifications/initialized"},
                 {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
                 {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {
                     "name": "context", "arguments": {"task": "plain", "budget": {"bytes": 8192}}}}]
        result = subprocess.run([EXE, "mcp", "--mcp-full", "--root", str(self.root), "--state-dir", str(self.state)], text=True,
                                input="".join(json.dumps(call) + "\n" for call in calls), capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("plain words", result.stdout)
        self.assertNotIn("hiddenfile", result.stdout)
        self.assertNotIn("excluded_entries", result.stdout)


if __name__ == "__main__":
    unittest.main()
