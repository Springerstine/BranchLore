#!/usr/bin/env python3
"""Rust and TypeScript outlines, plus the task_context 64 MiB source-cap gap."""
import os
import unittest

from support import ProjectTest

EXPECT_GRAMMARS = os.environ.get("BRANCHLORE_EXPECT_GRAMMARS") == "1"

RUST = """\
use std::fmt;

/// Counts things.
#[derive(Debug)]
pub struct Counter { value: u32 }

impl Counter {
    /// Adds one.
    #[inline]
    pub fn bump(&mut self) -> u32 {
        self.value += 1;
        self.value
    }
}

trait Shape {
    fn area(&self) -> f64;
}

enum Kind { One }

mod inner {
    pub type Alias = u32;
    pub const LIMIT: u32 = 1;
}

macro_rules! ping {
    () => {};
}

fn main() {}

union Bits { value: u32 }

static FLAG: u32 = 1;
"""

TS = """\
export interface User { id: string }

export class Store {
  async load(id: string): Promise<{ user: User }> {
    return { user: { id } };
  }
}

export const fetchUser = async (id: string): Promise<User> => {
  return { id };
};

export function ping(): void {}

type Pair = { a: string };

enum Flag { On }

const helper = () => 1;
let count = 0;
namespace Space { export const inner = 1; }

class Holder {
  run = () => 2;
  [Symbol.iterator]() { return this; }
}
"""

TSX = """\
export function App() {
  return <div>hi</div>;
}
"""


def names(outline):
    return [(row["name"], row["kind"]) for row in outline["symbols"]]


class OutlineRustTs(ProjectTest):
    def outline(self, path):
        return self.cli("slice", "--path", path)

    def test_rust_definitions(self):
        self.write("src/lib.rs", RUST)
        answer = self.outline("src/lib.rs")
        found = names(answer)
        for item in (("Counter", "struct"), ("Counter", "impl"), ("bump", "function"),
                     ("Shape", "trait"), ("area", "function"), ("Kind", "enum"),
                     ("inner", "module"), ("Alias", "type"), ("LIMIT", "variable"),
                     ("ping", "function"), ("main", "function")):
            self.assertIn(item, found)
        bump = next(row for row in answer["symbols"] if row["name"] == "bump")
        self.assertEqual((bump["start_line"], bump["end_line"]), (9, 13))
        detail = self.cli("slice", "--path", "src/lib.rs", "--symbol", "bump")
        if EXPECT_GRAMMARS:
            self.assertEqual(answer["basis"], "syntactic")
            self.assertEqual(detail["basis"], "syntactic")
            self.assertNotIn("gap", answer)
            self.assertNotIn("gap", detail)
            self.assertIn(("Bits", "struct"), found)
            self.assertIn(("FLAG", "variable"), found)
        else:
            self.assertEqual(answer["basis"], "textual")
            self.assertEqual(detail.get("gap"), "grammar_unavailable")

    def test_typescript_family(self):
        self.write("web/store.ts", TS)
        self.write("web/store.mts", TS)
        self.write("web/store.cts", TS)
        self.write("web/app.tsx", TSX)
        for path in ("web/store.ts", "web/store.mts", "web/store.cts"):
            with self.subTest(path=path):
                answer = self.outline(path)
                found = names(answer)
                for item in (("User", "interface"), ("Store", "class"), ("load", "function"),
                             ("fetchUser", "function"), ("ping", "function"), ("Pair", "type"),
                             ("Flag", "enum")):
                    self.assertIn(item, found)
                detail = self.cli("slice", "--path", path, "--symbol", "load")
                if EXPECT_GRAMMARS:
                    self.assertEqual(answer["basis"], "syntactic")
                    self.assertEqual(detail["basis"], "syntactic")
                    self.assertNotIn("gap", answer)
                    self.assertNotIn("gap", detail)
                    for item in (("helper", "function"), ("count", "variable"),
                                 ("Space", "module"), ("Holder", "class"), ("run", "function")):
                        self.assertIn(item, found)
                    self.assertNotIn(("Symbol", "function"), found)
                else:
                    self.assertEqual(answer["basis"], "textual")
                    self.assertEqual(detail.get("gap"), "grammar_unavailable")
        tsx_answer = self.outline("web/app.tsx")
        tsx = names(tsx_answer)
        self.assertIn(("App", "function"), tsx)
        if EXPECT_GRAMMARS:
            self.assertEqual(tsx_answer["basis"], "syntactic")
            self.assertNotIn("gap", tsx_answer)
        else:
            self.assertEqual(tsx_answer["basis"], "textual")
            tsx_detail = self.cli("slice", "--path", "web/app.tsx", "--symbol", "App")
            self.assertEqual(tsx_detail.get("gap"), "grammar_unavailable")

    def test_failed_parse_keeps_textual_outline(self):
        self.write("broken.rs", "fn ok() {}\nfn broken( {\n")
        answer = self.outline("broken.rs")
        self.assertEqual(answer["basis"], "textual")
        self.assertTrue(any(row["name"] == "ok" for row in answer["symbols"]))
        detail = self.cli("slice", "--path", "broken.rs", "--symbol", "ok")
        self.assertEqual(detail["basis"], "textual")
        self.assertIn(detail.get("gap"), ("grammar_unavailable", "parse_error", "parse_limit",
                                          "parse_timeout", "extraction_limit"))

    def test_task_context_source_cap(self):
        # Stay under the 4 MiB inventory file cap, and cross the 64 MiB query cap.
        written = 0
        index = 0
        pad = "x" * 80
        while written <= 64 * 1024 * 1024:
            body = "fn item_%d() {}\n" % index + (("// %s\n" % pad) * 45000)
            self.write("cap/%03d.rs" % index, body)
            written += len(body.encode())
            index += 1
        packet = self.cli("task_context", "--query", "item_0", "--budget-bytes", "4096")
        self.assertEqual(packet["gaps"], ["extraction_limit"])
        self.assertFalse(packet["coverage"]["complete"])
        self.assertIn("64 MiB", packet["coverage"]["note"])
        self.assertTrue(packet["definitions"])
        self.assertEqual(self.call("task_context", query="item_0")["gaps"], ["extraction_limit"])


if __name__ == "__main__":
    unittest.main()
