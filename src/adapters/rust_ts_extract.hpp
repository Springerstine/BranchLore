#pragma once
#include "adapters/outline.hpp"

// Wave 0 contract for Rust and TypeScript outline extractors. Wave 1 implements these
// declarations. This header does not parse, load a grammar, or change a packet.
//
// `source_language` stays "rust" for `.rs` and "javascript" for `.ts`, `.tsx`, `.mts`
// and `.cts`, so call matching remains in one family. Tree-sitter format names are
// separate: "rust", "typescript" and "tsx".
//
// Parsed definitions keep the existing Outline fields. Compact `slice --path` still
// returns `name`, `kind`, `start_line` and `end_line`. Lines stay 1-indexed.
//
// Caps match the existing parser path: one file at most 1 MiB, 65,536 facts, parse
// memory that grows with the file, 5 seconds of CPU, and a textual fallback when the
// grammar is missing, the file is oversized, or the parse fails. A failed parse leaves
// `basis` as "textual" and sets `gap`.
namespace lore {
inline constexpr size_t rust_ts_most_file = 1024 * 1024;
inline constexpr size_t rust_ts_fact_limit = 65536;
inline constexpr size_t rust_ts_parse_steps = 50000;
inline constexpr int rust_ts_parse_cpu_seconds = 5;

// "rust", "typescript", "tsx", or empty when this path is not one of those files.
string_view rust_ts_format(string_view path);
bool rust_ts_path(string_view path);

// Fill `out` from the matching grammar when this build has one and the file parses.
// `out` already holds the textual outline of `text`. Names in `out` view `text`, which
// must exist longer. On fallback, leave the textual definitions in place.
void rust_ts_extract(string_view path, const string& text, Outline& out);
void rust_ts_extract(string_view path, const string&& text, Outline&) = delete;
}
