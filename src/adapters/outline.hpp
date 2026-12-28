#pragma once
#include "core/project.hpp"

// Where the functions, types and calls of a source file are.
namespace lore {
struct Definition {
    string_view name;
    string_view kind;       // function, class, struct, enum, interface, trait, impl, module, type or variable.
    string_view owner;      // The type that a function is written for, when it stands outside of that type.
    size_t begin = 0, end = 0, name_at = 0;     // Offsets. `begin` includes attributes and decorators.
    bool body = false;      // False for a declaration.
    int first = 0, line = 0, last = 0;          // The lines of these offsets.
    int parent = -1;        // The definition around this one, or -1.
};

struct Call {
    string_view name;
    size_t at = 0, open = 0;    // Offsets of the name and of its opening bracket.
    int line = 0;
    int owner = -1;             // The innermost function around it, or -1.
    bool member = false;        // Called on an object.
    bool parsed = false;        // Found by a parser.
};

// A quoted text without its quotes. A template text with variable parts is one for each part between them, and `next` is
// the number of the one after, or -1.
struct Literal {
    size_t begin = 0, end = 0;
    int next = -1;
};

struct Outline {
    // "syntactic" when a parser found the definitions, "textual" when they come from brackets and indentation.
    string_view basis = "textual";
    std::vector<Definition> definitions;    // In order of their start.
    std::vector<Call> calls;
    std::vector<Literal> literals;
    string code;            // The text with comments, and the insides of quoted texts, as spaces. The same length.
    const char* gap = nullptr;
    bool complete = true;   // False when a limit was reached.
};

// The name of the language, or empty when its definitions cannot be found.
string_view source_language(string_view path);
// Whether code in the two languages can call each other by name.
bool same_family(string_view one, string_view other);
// Reads any text in time and memory that grow with its length. The names in the outline view `text`, which must exist longer.
Outline outline(string_view path, const string& text);
Outline outline(string_view path, const string&& text) = delete;
// The same, but with the definitions from a parser if this build has one for the language and the file parses.
// Rust and TypeScript parsers, when Wave 1 adds them, fill this same Outline through
// adapters/rust_ts_extract.hpp. `.ts`, `.tsx`, `.mts` and `.cts` stay in the JavaScript family.
Outline parsed_outline(string_view path, const string& text);
Outline parsed_outline(string_view path, const string&& text) = delete;
// Orders the definitions, and works out their lines and what is inside what.
void settle(string_view text, Outline&);
bool name_character(char c);
// The offsets of each line start.
std::vector<size_t> line_starts(string_view text);
}
