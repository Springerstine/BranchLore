#pragma once
#include "core/project.hpp"
#include "core/setup.hpp"

// The one definition of every command, tool and option. The command line, the MCP schemas, --help, the
// argument checks and the details in error messages are all made from it.
namespace lore {
constexpr int64_t token_bytes = 4;  // One token is estimated as this many bytes.
constexpr int max_hops = 6;

enum class Kind { text, integer, choice, toggle, flag, budget, rename, texts, paths };

struct Parameter {
    string_view key, flag;
    Kind kind;
    // The range of a number, or the length of a text or of one item in a list, in bytes.
    int64_t least = 1, most = 1024;
    std::vector<string_view> choices = {};
    string_view fallback = {};                  // The default, as text.
    const char* error = "invalid_arguments";    // The code of a bad value.
    string_view value = {};                     // What the help calls the value.
    string_view about = {};
    int items = 0;          // The most entries in a list.
    bool setting = false;   // Belongs to the process, not to a request.
};

enum Needs : unsigned {
    in_cli = 1, in_mcp = 2, required = 4,
    with_compact = 8,   // Only in compact search.
    with_grouped = 16,  // Only in grouped compact search.
    with_delta = 32,    // Only when --delta is on.
    without_compact = 64
};

struct Use {
    const Parameter* parameter;
    unsigned needs;
    string_view fallback = {};
};

struct Operation {
    string_view name, tool, about;
    std::vector<Use> uses;
};

// A request that breaks the contract. what() is the error code and `detail` says how to correct it.
struct UsageError : Error {
    json::object detail;
    UsageError(const char* code, string_view message) : Error(code), detail{{"message", message}} {}
};

const std::vector<Operation>& operations();
// Finds a command by its name or by the name of its tool. Null if there is none.
const Operation* find_operation(string_view name);
const Operation& search_operation();

struct Command {
    const Operation* operation = nullptr;
    json::object args, settings;
    bool help = false, json = false;
};
Command parse_command(int argc, char** argv);
// Checks the arguments of a request and fills in its budget. Returns the project with the settings that the
// request itself carries, which are taken out of the arguments.
Project prepare(const Operation&, json::object& args, const Project&, bool mcp);
Project configure(Project, const json::object& settings);

string help_text(const Operation*);
json::object help_json(const Operation* only = nullptr);
json::object tool_schema(const Operation&, const Project&);
// Writes the same JSON without raw control, direction or other characters that could change what a terminal shows.
string ascii(const string& json);
// What to send for a failed request.
json::object problem(const Error&, const Operation*, const Project&, bool mcp);
}
