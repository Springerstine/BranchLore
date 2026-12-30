#include "core/project.hpp"
#include "adapters/git.hpp"
#include "content_rules.hpp"

#include <boost/locale/utf.hpp>
#include <boost/version.hpp>
#include <openssl/evp.h>
#include "adapters/posix.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <set>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <chrono>
#include <thread>
#endif

namespace lore {
namespace {
class Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(), EVP_MD_CTX_free};
public:
    Hash() {
        if (!ctx || !EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr)) throw Error("digest_failed");
    }
    void update(string_view s) {
        if (!EVP_DigestUpdate(ctx.get(), s.data(), s.size())) throw Error("digest_failed");
    }
    string finish() {
        unsigned char bytes[32];
        if (!EVP_DigestFinal_ex(ctx.get(), bytes, nullptr)) throw Error("digest_failed");
        string out;
        for (auto b : bytes) {
            constexpr char hex[] = "0123456789abcdef";
            out += hex[b >> 4];
            out += hex[b & 15];
        }
        return out;
    }
};

void private_dir(const fs::path& dir) {
    ensure_private_directory(dir);
}

string without_bom(string text) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xef &&
        static_cast<unsigned char>(text[1]) == 0xbb && static_cast<unsigned char>(text[2]) == 0xbf)
        text.erase(0, 3);
    return text;
}

constexpr size_t none = string::npos;

// Every rule below returns the offset of its first match, or none.
size_t pem_private_key(const string& text) {
    // Fail closed on a substring match. Line position, JSON quoting, comments and
    // CR-only files must not hide a key. Marker literals are split so this source stays indexed.
    const string begin = string("-----") + "BEGIN ";
    const string key = string("PRIVATE ") + "KEY-----";
    const string pgp = string("PGP PRIVATE ") + "KEY BLOCK-----";
    if (auto at = text.find(pgp); at != none) return at;
    const auto first = text.find(begin), last = text.rfind(key);
    return first != none && last != none && first + begin.size() <= last ? first : none;
}

bool token_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool bounded(const string& text, size_t pos, size_t len) {
    if (pos && token_char(text[pos - 1])) return false;
    if (pos + len < text.size() && token_char(text[pos + len])) return false;
    return true;
}

size_t aws_prefix(const string& text, string_view prefix) {
    for (size_t pos = 0; (pos = text.find(prefix, pos)) != string::npos; ++pos) {
        if (pos + 20 > text.size() || !bounded(text, pos, 20)) continue;
        bool ok = true;
        for (size_t i = prefix.size(); i < 20; ++i) {
            char c = text[pos + i];
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) { ok = false; break; }
        }
        if (ok) return pos;
    }
    return none;
}

size_t prefixed_token(const string& text, string_view prefix, size_t min_len) {
    for (size_t pos = 0; (pos = text.find(prefix, pos)) != string::npos; ++pos) {
        size_t end = pos + prefix.size();
        while (end < text.size() && token_char(text[end])) ++end;
        if (end - pos >= min_len && bounded(text, pos, end - pos)) return pos;
        pos = end ? end - 1 : pos;
    }
    return none;
}

size_t jwt_token(const string& text) {
    for (size_t pos = 0; (pos = text.find("eyJ", pos)) != string::npos; ++pos) {
        if (pos && token_char(text[pos - 1])) continue;
        size_t end = pos;
        int dots = 0;
        while (end < text.size() && dots < 3 && (token_char(text[end]) || text[end] == '.')) {
            if (text[end] == '.') ++dots;
            ++end;
        }
        if (dots == 2 && end - pos >= 20) return pos;
    }
    return none;
}

// Keys of other providers: a fixed prefix, then at least `least` characters, only letters and digits if `plain`.
struct TokenShape {
    string_view prefix;
    size_t least;
    bool plain;
};
constexpr TokenShape providers[] = {
    {"xoxb-", 20, false}, {"xoxp-", 20, false}, {"xoxa-", 20, false}, {"xoxe-", 20, false}, {"xoxr-", 20, false},
    {"xoxs-", 20, false}, {"xapp-", 20, false},                                                // Slack
    {"sk_live_", 24, true}, {"sk_test_", 24, true}, {"rk_live_", 24, true}, {"rk_test_", 24, true},
    {"whsec_", 32, true},                                                                      // Stripe
    {"AIza", 35, false}, {"GOCSPX-", 28, false},                                               // Google
    {"glpat-", 20, false}, {"gldt-", 20, false}, {"glrt-", 20, false},                         // GitLab
    {"npm_", 36, true}, {"pypi-AgE", 50, false}, {"hf_", 34, true}, {"dckr_pat_", 27, false},  // Registries and hubs
    {"dop_v1_", 64, true}, {"doo_v1_", 64, true}, {"dor_v1_", 64, true},                       // DigitalOcean
    {"shpat_", 32, true}, {"shpss_", 32, true}, {"shpca_", 32, true}, {"shppa_", 32, true},    // Shopify
};

size_t provider_token(const string& text) {
    // A bounded token is a whole run of token characters, so one pass over the runs is enough.
    for (size_t pos = 0, end = 0; pos < text.size(); pos = end + 1) {
        for (end = pos; end < text.size() && token_char(text[end]); ) ++end;
        const auto run = string_view(text).substr(pos, end - pos);
        if (run.size() < 24) {
            // SendGrid keys are "SG", 22 characters and 43 characters, with dots between them.
            if (run.size() == 2 && run == "SG" && text.size() - end >= 67 && text[end] == '.' && text[end + 23] == '.' &&
                std::all_of(text.begin() + end + 1, text.begin() + end + 23, token_char) &&
                std::all_of(text.begin() + end + 24, text.begin() + end + 67, token_char)) return pos;
            continue;
        }
        for (const auto& shape : providers) {
            if (!run.starts_with(shape.prefix)) continue;
            const auto rest = run.substr(shape.prefix.size());
            // Examples such as xoxb-xxxx-xxxx repeat a few characters. A real key does not.
            if (rest.size() >= shape.least && (!shape.plain || rest.find_first_of("_-") == string_view::npos) &&
                std::set<char>(rest.begin(), rest.end()).size() >= 8) return pos;
        }
    }
    // The secret part of a Slack webhook follows its channel in the path.
    const string hook = string("hooks.slack.com/") + "services/T";
    for (size_t pos = 0; (pos = text.find(hook, pos)) != string::npos; ++pos) {
        size_t end = pos + hook.size();
        while (end < text.size() && (token_char(text[end]) || text[end] == '/')) ++end;
        if (end - pos >= hook.size() + 36) return pos;
    }
    return none;
}

bool scheme_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
}

size_t url_password(const string& text, const string& lower_text) {
    for (auto scheme : {"postgres://", "postgresql://", "mysql://", "mongodb://", "mongodb+srv://",
                        "redis://", "rediss://", "amqp://", "amqps://", "http://", "https://"}) {
        size_t pos = 0;
        string needle = scheme;
        while ((pos = lower_text.find(needle, pos)) != string::npos) {
            if (pos && scheme_char(lower_text[pos - 1])) { ++pos; continue; }
            auto start = pos + needle.size();
            auto end = start;
            while (end < text.size() && text[end] != '/' && text[end] != ' ' && text[end] != '\t' &&
                   text[end] != '\n' && text[end] != '\r' && text[end] != '"' && text[end] != '\'' &&
                   text[end] != '`')
                ++end;
            const auto user = string_view(text).substr(start, end - start);
            const auto at = user.find('@'), colon = user.substr(0, at).find(':');
            if (at != string_view::npos && colon != string_view::npos && at - colon > 1) return pos;
            ++pos;
        }
    }
    return none;
}

bool name_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool secret_key_at(const string& lower_text, size_t pos, size_t len) {
    if (pos && name_char(lower_text[pos - 1])) return false;
    if (pos + len < lower_text.size() && name_char(lower_text[pos + len])) return false;
    return true;
}

bool ident_start(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool ident_char(char c) {
    return ident_start(c) || (c >= '0' && c <= '9');
}

bool ident_name(string_view value) {
    if (value.empty() || !ident_start(value.front())) return false;
    for (char c : value) if (!ident_char(c)) return false;
    return true;
}

bool digit_run(string_view value) {
    int run = 0;
    for (char c : value) {
        if (c >= '0' && c <= '9') {
            if (++run >= 2) return true;
        } else run = 0;
    }
    return false;
}

bool ident_has_upper(string_view value) {
    for (char c : value) if (c >= 'A' && c <= 'Z') return true;
    return false;
}

bool upper_char(char c) { return c >= 'A' && c <= 'Z'; }
bool lower_char(char c) { return c >= 'a' && c <= 'z'; }
bool digit_char(char c) { return c >= '0' && c <= '9'; }

// Tells a random token from a mixed-case name, whose words are mostly long, have vowels and hold no lone digits.
// Under 1% of the distinct names in 13 public repositories look random, and about 3% of random tokens do not.
bool random_name(string_view value) {
    size_t odd = 0, in_words = 0;
    for (size_t i = 0; i < value.size(); ) {
        if (digit_char(value[i])) { ++odd; ++i; continue; }
        const size_t start = i;
        while (i < value.size() && upper_char(value[i])) ++i;
        const size_t capitals = i - start;
        while (i < value.size() && lower_char(value[i])) ++i;
        const auto word = value.substr(start, i - start);
        if (word.empty()) { ++i; continue; }
        const size_t small = word.size() - capitals;
        if (small >= 4) in_words += small;
        odd += (small == 1 || small == 2) + (capitals == 2 || capitals == 3) +
               (small && word.find_first_of("aeiouyAEIOUY") == string_view::npos);
        for (char c : word) odd += string_view("jqxzJQXZ").find(c) != string_view::npos;
    }
    return 6 * odd >= value.size() + in_words + 4;
}

bool random_part(string_view value) {
    while (!value.empty()) {
        const auto dot = value.find('.');
        const auto part = value.substr(0, dot);
        if ((dot == string_view::npos || part.size() >= 12) && part.size() >= 8 && ident_has_upper(part) &&
            random_name(part)) return true;
        value.remove_prefix(dot == string_view::npos ? value.size() : dot + 1);
    }
    return false;
}

bool placeholder_value(const string& value) {
    auto lowered = lower(value);
    return (value.size() >= 2 && value.front() == '<' && value.back() == '>') ||
           lowered == "changeme" || lowered == "placeholder" || lowered == "example" ||
           lowered == "password" || lowered == "secret" || lowered == "todo" ||
           lowered.starts_with("your_") || lowered.starts_with("xxx");
}

bool env_name(string_view name) {
    if (name.empty()) return false;
    auto start = [](char c) { return (c >= 'A' && c <= 'Z') || c == '_'; };
    auto rest = [&](char c) { return start(c) || (c >= '0' && c <= '9'); };
    if (!start(name.front())) return false;
    for (char c : name) if (!rest(c)) return false;
    return true;
}

bool env_template(string_view value) {
    string_view name;
    if (value.size() >= 4 && value.starts_with("${") && value.back() == '}')
        name = value.substr(2, value.size() - 3);
    else if (value.size() >= 2 && value.front() == '$')
        name = value.substr(1);
    else return false;
    // Real templates use uppercase env-var names. Mixed-case $name values
    // such as $ecretValue are treated as assigned secrets.
    return env_name(name);
}

bool balanced_wrap(string_view value, string_view prefix, char close) {
    if (value.size() <= prefix.size() || !value.starts_with(prefix) || value.back() != close)
        return false;
    int depth = 0;
    char quote = 0;
    for (size_t i = prefix.size() - 1; i < value.size(); ++i) {
        char c = value[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == prefix.back()) ++depth;
        else if (c == close) {
            if (--depth == 0) return i + 1 == value.size() && quote == 0;
            if (depth < 0) return false;
        }
    }
    return false;
}

bool member_ref(string_view value);

string_view trim_view(string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
    return value;
}

bool quoted_text(string_view value) {
    value = trim_view(value);
    return value.size() >= 2 && ((value.front() == '\'' && value.back() == '\'') ||
                                 (value.front() == '"' && value.back() == '"'));
}

bool quoted_lookup(string_view value, string_view prefix, char close) {
    if (!balanced_wrap(value, prefix, close)) return false;
    return quoted_text(value.substr(prefix.size(), value.size() - prefix.size() - 1));
}

bool config_path(string_view path) {
    auto lowered = lower(string(path));
    if (lowered.find(".env.") != string::npos || lowered.ends_with(".env") ||
        lowered.ends_with(".env.txt"))
        return true;
    for (auto suffix : {".yaml", ".yml", ".json", ".ini", ".cfg", ".conf", ".toml", ".properties"})
        if (lowered.ends_with(suffix)) return true;
    return false;
}

// Files where an unquoted word is text, never the name of something else in the code.
bool bare_text_path(string_view path) {
    auto name = lower(string(path.substr(path.rfind('/') + 1)));
    for (auto suffix : {".sh", ".bash", ".zsh", ".ksh", ".mk"}) if (name.ends_with(suffix)) return true;
    return name == "makefile" || name == "gnumakefile" || name.starts_with("dockerfile") || name == "containerfile";
}

bool lookup_form(string_view value) {
    if (env_template(value)) return true;
    if (quoted_lookup(value, "os.environ[", ']')) return true;
    if (quoted_lookup(value, "os.getenv(", ')')) return true;
    if (value.starts_with("process.env.") && ident_name(value.substr(12))) return true;
    auto open = value.find('(');
    if (open == string_view::npos) return false;
    auto callee = value.substr(0, open);
    if (!balanced_wrap(value, value.substr(0, open + 1), ')')) return false;
    if (member_ref(callee) && callee.find('.') != string_view::npos) return true;
    if (!ident_name(callee)) return false;
    auto args = trim_view(value.substr(open + 1, value.size() - open - 2));
    // Keep empty calls and quoted-argument calls. A bare argument such as
    // FakePass(correcthorsebattery) is an assigned literal, not a lookup.
    return args.empty() || quoted_text(args);
}

bool member_ref(string_view value) {
    if (value.empty() || digit_run(value)) return false;
    size_t start = 0;
    while (start <= value.size()) {
        auto dot = value.find('.', start);
        auto part = value.substr(start, dot == string_view::npos ? value.size() - start : dot - start);
        if (!ident_name(part)) return false;
        if (dot == string_view::npos) return true;
        start = dot + 1;
    }
    return false;
}

bool source_reference(string_view value) {
    if (lookup_form(value)) return true;
    if (random_part(value)) return false;
    if (member_ref(value) && value.find('.') != string_view::npos) return true;
    // A template interpolation of a name, such as ${event.payload.token}, is a reference.
    if (value.starts_with("${")) {
        const auto close = value.find('}');
        if (close != string_view::npos && close > 2) {
            const auto inside = trim_view(value.substr(2, close - 2));
            const auto rest = value.substr(close + 1);
            const bool closers = rest.find_first_not_of(")]}`'\"") == string_view::npos;
            if (closers && ((member_ref(inside) && inside.find('.') != string_view::npos) || env_name(inside) ||
                            (ident_name(inside) && ident_has_upper(inside) && !digit_run(inside))))
                return true;
        }
    }
    // Source references keep camelCase/PascalCase names. All-lowercase and
    // snake_case unquoted values are treated as literals, and so are random tokens.
    return ident_name(value) && ident_has_upper(value) && !digit_run(value);
}

// Last identifier word of a camelCase or snake_case name, in lower case.
string last_word(string_view value) {
    if (value.empty()) return {};
    const auto under = value.rfind('_');
    if (under != string_view::npos && under + 1 < value.size()) return lower(string(value.substr(under + 1)));
    size_t i = value.size();
    while (i && lower_char(value[i - 1])) --i;
    if (i && i < value.size()) return lower(string(value.substr(i - 1)));
    return lower(string(value));
}

// A quoted identifier that names the field, such as 'authToken' for token, is a label rather than a credential.
bool quoted_field_label(string_view value, string_view key, string_view name) {
    if (!ident_name(value) || digit_run(value) || random_part(value)) return false;
    if (!ident_has_upper(value) && value.find('_') == string_view::npos) return false;
    const auto word = last_word(value);
    const auto key_word = last_word(key);
    return word == key_word || word == lower(string(key)) || value == name ||
           value.ends_with("_" + string(key));
}

bool reference_value(string value, bool quoted, bool config) {
    if (value.empty()) return true;
    if (placeholder_value(value)) return true;
    // Quoted literals are secrets unless they are placeholders or a strict
    // uppercase ${VAR}/$VAR template. Config files treat unquoted identifier
    // shapes as literals; source files may keep real references and lookups.
    if (quoted) return env_template(value);
    if (config) return lookup_form(value);
    return source_reference(value);
}

string unquoted_assigned_value(const string& text, size_t begin) {
    size_t i = begin;
    int depth = 0;
    char quote = 0;
    while (i < text.size()) {
        char c = text[i];
        if (quote) {
            if (c == quote) quote = 0;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') {
            if (!depth) break;
            quote = c;
            ++i;
            continue;
        }
        if (c == '(' || c == '[') { ++depth; ++i; continue; }
        if (c == ')' || c == ']') {
            if (depth) --depth;
            ++i;
            continue;
        }
        if (!depth && (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' ||
                       c == ';' || c == '\\'))
            break;
        ++i;
    }
    return text.substr(begin, i - begin);
}

bool blank(char c) { return c == ' ' || c == '\t'; }

// True when a documentation block comment has opened a markdown fence before `pos`.
bool fence_line(string_view line) {
    size_t i = 0;
    while (i < line.size() && (blank(line[i]) || line[i] == '\r')) ++i;
    if (i < line.size() && line[i] == '*') {
        ++i;
        while (i < line.size() && blank(line[i])) ++i;
    }
    return line.substr(i).starts_with("```");
}

// Documentation examples sit on JSDoc-style lines inside a fenced block in a block comment.
bool doc_example_line(const string& text, size_t pos) {
    auto line = text.rfind('\n', pos);
    line = line == none ? 0 : line + 1;
    while (line < pos && (blank(text[line]) || text[line] == '\r')) ++line;
    return line < text.size() && text[line] == '*';
}

std::vector<std::pair<size_t, size_t>> doc_fence_ranges(const string& text) {
    std::vector<std::pair<size_t, size_t>> ranges;
    if (text.find("```") == none || text.find("/*") == none) return ranges;
    for (size_t i = 0; i < text.size(); ) {
        const auto open = text.find("/*", i);
        if (open == none) break;
        const auto close = text.find("*/", open + 2);
        if (close == none) break;
        bool fence = false;
        size_t fence_start = none;
        for (size_t line = open; line <= close; ) {
            auto end = text.find('\n', line);
            if (end == none || end > close) end = close;
            if (fence_line(string_view(text).substr(line, end - line))) {
                if (!fence) {
                    fence = true;
                    fence_start = end < close ? end + 1 : close;
                } else {
                    if (fence_start < line) ranges.emplace_back(fence_start, line);
                    fence = false;
                }
            }
            if (end >= close) break;
            line = end + 1;
        }
        i = close + 2;
    }
    return ranges;
}

bool in_doc_fence(const std::vector<std::pair<size_t, size_t>>& ranges, const string& text, size_t pos) {
    if (!doc_example_line(text, pos)) return false;
    for (const auto& range : ranges)
        if (pos >= range.first && pos < range.second) return true;
    return false;
}

// Password keys stay credentials even in a documentation example. Other keys may use a field-name label.
bool doc_field_label(string_view value, string_view key, string_view name) {
    if (key == "password" || key == "passwd" || key == "pwd") return false;
    return quoted_field_label(value, key, name);
}

// Which parts of a source file are code, as opposed to comments and strings. Where it is unsure it says that it is not
// code, so that the stricter rules for text apply.
class CodeParts {
    const string& text;
    const string suffix;
    std::vector<bool> code;

    bool any(std::initializer_list<string_view> suffixes) const {
        return std::find(suffixes.begin(), suffixes.end(), suffix) != suffixes.end();
    }
    bool c_family() const { return any({".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".hxx"}); }
    bool javascript() const { return any({".js", ".mjs", ".cjs", ".ts", ".mts", ".cts"}); }

    // What starts a variable part in a string, or nothing if the string has none.
    string_view hole_sign(char quote, string_view prefix) const {
        if (suffix == ".py") return prefix.find_first_of("fFtT") != string_view::npos ? "{" : "";
        if (suffix == ".cs") return prefix.find('$') != string_view::npos ? "{" : "";
        if (javascript()) return quote == '`' ? "${" : "";
        if (any({".kt", ".kts", ".scala"})) return "${";
        return suffix == ".swift" ? "\\(" : suffix == ".java" ? "\\{" : "";
    }

    // Whether a variable part in text[i, end) is still open at the end, or has anything in it that makes that hard to tell.
    // The quote at `end` may then be inside the variable part, and not the end of the string.
    bool unclear_hole(size_t i, size_t end, string_view sign) const {
        if (sign.empty()) return false;
        const char open = sign.back(), close = open == '(' ? ')' : '}';
        const char stops[] = {'"', '\'', '`', '\\', open, close, '\0'};
        size_t depth = 0;
        for (; i < end; ++i) {
            const char c = text[i];
            if (!depth) {
                if (text.compare(i, sign.size(), sign) == 0) { depth = 1; i += sign.size() - 1; }
            } else if (c == open) ++depth;
            else if (c == close) --depth;
            else if (c == '/' || c == '#' || c == '\\') return true;
            else if (c == '"' || c == '\'' || c == '`') {
                i = text.find_first_of(stops, i + 1);
                if (i >= end || text[i] != c) return true;
            }
        }
        return depth;
    }

    // The end of a character such as 'a' or '\n' that starts at `i`, or none for a name such as 'a.
    size_t character_end(size_t i) const {
        const auto lead = static_cast<unsigned char>(++i < text.size() ? text[i] : 0);
        if (lead == '\\') {
            const auto length = string_view(text).substr(std::min(i + 2, text.size()), 10).find('\'');
            return length == string_view::npos ? none : i + 2 + length;
        }
        i += lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        return i < text.size() && text[i] == '\'' ? i : none;
    }

    // Whether a slash at `i` can start a JavaScript regular expression, from the token before it.
    // A closing brace is left open: a block may be followed by a regex, an object by division.
    int js_slash_kind(size_t i) const {
        while (i && (blank(text[i - 1]) || text[i - 1] == '\n' || text[i - 1] == '\r')) --i;
        if (!i) return 1;
        const char p = text[i - 1];
        if (p == ')' || p == ']' || p == '"' || p == '\'' || p == '`' || (p >= '0' && p <= '9')) return 0;
        if (p == '+' || p == '-') return i >= 2 && text[i - 2] == p ? 0 : 1;
        if (ident_char(p)) {
            size_t start = i;
            while (start && ident_char(text[start - 1])) --start;
            const auto word = string_view(text).substr(start, i - start);
            return word == "return" || word == "case" || word == "throw" || word == "else" || word == "do" ||
                   word == "in" || word == "of" || word == "typeof" || word == "void" || word == "delete" ||
                   word == "new" || word == "instanceof" || word == "yield" || word == "await" ? 1 : 0;
        }
        return p == '}' ? 2 : 1;
    }

    // The end of a JavaScript regular expression that starts at `i`, or none if it does not close on this line.
    size_t js_regex_end(size_t i) const {
        bool cls = false;
        for (++i; i < text.size(); ++i) {
            const char c = text[i];
            if (c == '\n' || c == '\r') return none;
            if (c == '\\') {
                if (i + 1 >= text.size() || text[i + 1] == '\n' || text[i + 1] == '\r') return none;
                ++i;
                continue;
            }
            if (c == '[') cls = true;
            else if (c == ']' && cls) cls = false;
            else if (c == '/' && !cls) {
                ++i;
                while (i < text.size() && ident_char(text[i])) ++i;
                return i;
            }
        }
        return none;
    }

    void read() {
        const bool python = suffix == ".py", rust = suffix == ".rs", scala = suffix == ".scala", swift = suffix == ".swift";
        const bool directives = c_family() || any({".cs", ".swift"});
        const bool nested = rust || any({".kt", ".kts", ".swift", ".scala"});
        const bool raw_backtick = javascript() || suffix == ".go";
        const bool backtick = raw_backtick || scala || swift || any({".kt", ".kts"});
        const bool triple = python || scala || swift || any({".java", ".kt", ".kts", ".cs"});
        const size_t size = text.size();
        code.assign(size, false);
        auto at = [&](size_t i, string_view s) { return text.compare(i, s.size(), s) == 0; };
        auto past = [&](size_t i, const string& s) {
            const auto end = text.find(s, i);
            return end == none ? size : end + s.size();
        };
        auto line_end = [&](size_t i) {
            for (; i < size && text[i] != '\n' && text[i] != '\r'; ++i)
                if (c_family() && text[i] == '\\') i += at(i + 1, "\r\n") ? 2 : 1;
            return std::min(i, size);
        };
        auto unsure = [&] { code.assign(size, false); };
        bool line_start = true;
        for (size_t i = 0; i < size; ) {
            const char c = text[i];
            // A raw string or a regular expression.
            if (swift && (at(i, "#\"") || at(i, "##") || at(i, "#/"))) return unsure();
            if (directives && line_start && c == '#') {
                const auto end = line_end(i);
                string line = text.substr(i, end - i);
                std::erase_if(line, [](char c) { return blank(c) || c == '('; });
                // Code that is switched off may be text. A comment or a string may go on after the line.
                if (line.starts_with("#if0") || line.starts_with("#iffalse") || line.find("R\"") != none ||
                    (line.find("/*") != none && line.rfind("*/") == none)) return unsure();
                i = end;
                continue;
            }
            if (python ? c == '#' : at(i, "//")) {
                i = line_end(i);
                continue;
            }
            // JSX and XML have text without quotes.
            if ((javascript() || scala) && (at(i, "</") || at(i, "<!--"))) return unsure();
            if (!python && at(i, "/*")) {
                int depth = 1;
                for (i += 2; i < size && depth; ) {
                    if (at(i, "*/")) { --depth; i += 2; }
                    else if (nested && at(i, "/*")) { ++depth; i += 2; }
                    else ++i;
                }
                continue;
            }
            if (javascript() && c == '/') {
                // A regular expression is not code, and quotes inside it open no string.
                const int kind = js_slash_kind(i);
                if (kind) {
                    const auto end = js_regex_end(i);
                    if (end != none) {
                        i = end;
                        line_start = false;
                        continue;
                    }
                    if (kind == 1) return unsure();
                }
            }
            if (swift && c == '/') {
                // Two slashes on a line may be a regular expression, whose text is not code and whose quotes open no string.
                const auto rest = string_view(text).substr(i, line_end(i) - i);
                const auto last = rest.rfind('/');
                const bool comment = rest.find("//") != string_view::npos;
                if (rest.find("/*") != string_view::npos || rest.find("</") != string_view::npos ||
                    rest.substr(0, comment ? rest.size() : last).find_first_of("\"'`") != string_view::npos) return unsure();
                if (last) {
                    i += comment ? rest.size() : last + 1;
                    line_start = false;
                    continue;
                }
            }
            if (c == '\'' && (rust || scala)) {
                const auto end = character_end(i);
                if (at(i, "'''") || (end == none && at(i + 1, "\\"))) return unsure();
                if (end != none) i = end;
                ++i;
                line_start = false;
                continue;
            }
            if (c == '"' || c == '\'' || (c == '`' && backtick)) {
                size_t start = i;
                while (start && (ident_char(text[start - 1]) || string_view("#@$").find(text[start - 1]) != string_view::npos))
                    --start;
                const auto prefix = string_view(text).substr(start, i - start);
                const auto hashes = prefix.size() - (prefix.find_last_not_of('#') + 1);
                auto word = prefix.substr(0, prefix.size() - hashes);
                word.remove_prefix(word.find_last_of("#@$") + 1);
                const auto sign = hole_sign(c, prefix);
                const size_t begin = i;
                if (c == '\'' && c_family() && !prefix.empty() && digit_char(prefix[0])) {   // 1'000 in C++.
                    ++i;
                    continue;
                }
                if (rust && c == '"' && (word == "r" || word == "br" || word == "cr")) {
                    i = past(i + 1, '"' + string(hashes, '#'));
                } else if (c == '"' && prefix.ends_with("R") && directives) {
                    const auto open = text.find_first_of("()\\\" \t\r\n", i + 1);
                    if (open == none || text[open] != '(' || open - i > 17) return unsure();
                    i = past(open, ')' + text.substr(i + 1, open - i - 1) + '"');
                } else if (c == '"' && prefix.find('@') != string_view::npos) {
                    for (++i; i < size && (text[i] != '"' || at(i, "\"\"")); ) i += text[i] == '"' ? 2 : 1;
                    if (unclear_hole(begin + 1, i, sign)) return unsure();
                    ++i;
                } else if (c != '`' && at(i, string(3, c))) {
                    if (!triple || (c == '\'' && !python)) return unsure();
                    // C# ends with as many quotes as it starts with. Others but Python may have quotes right before the end.
                    auto run = [&] {
                        size_t length = 0;
                        while (i + length < size && text[i + length] == c && !(python && length == 3)) ++length;
                        return length;
                    };
                    const size_t quotes = suffix == ".cs" ? run() : 3;
                    const string stops{c, python || swift || suffix == ".java" ? '\\' : c};
                    size_t end = size;
                    for (i += quotes; end == size && (i = text.find_first_of(stops, i)) < size; ) {
                        const auto found = text[i] == c ? run() : 0;
                        if (found >= quotes) end = i;
                        i += found ? found : 2;
                    }
                    if (end == size) i = size;
                    if (unclear_hole(begin + quotes, end, sign)) return unsure();
                } else {
                    const bool lines = (c == '`' && raw_backtick) || (c == '"' && rust), escapes = c != '`' || javascript();
                    for (++i; i < size && text[i] != c && (lines || (text[i] != '\n' && text[i] != '\r')); )
                        i += escapes && text[i] == '\\' ? 2 : 1;
                    if (i >= size ? !lines : text[i] != c) return unsure();   // An apostrophe in text, or a variable part with lines.
                    if (unclear_hole(begin + 1, std::min(i, size), sign)) return unsure();
                    ++i;
                }
                line_start = false;
                continue;
            }
            if (c == '\n' || c == '\r') line_start = true;
            else if (!blank(c)) line_start = false;
            code[i++] = true;
        }
    }

public:
    CodeParts(const string& text, const string& path) : text(text), suffix(lower(fs::path(path).extension().string())) {}

    // Languages in which an unquoted value is always an expression or a type. Not those that mix in text without
    // quotes, such as PHP, Ruby and JSX.
    bool known() const {
        return c_family() || javascript() ||
               any({".rs", ".go", ".py", ".java", ".kt", ".kts", ".swift", ".scala", ".cs"});
    }
    bool rust() const { return suffix == ".rs"; }
    bool contains(size_t i) {
        if (code.empty()) read();
        return i < code.size() && code[i];
    }
};

bool plain_word(string_view word) { return !digit_run(word) && !random_part(word); }

// Reads one expression or type in code, such as Kind::Secret, &TokenName or map.get("token")?.trim(). It fails on
// anything else, and on every literal that could be the credential itself or a default for it. It also fails on
// name(argument), Name[argument] and most lower-case names, which look the same as a value in text.
class CodeValue {
    const string& text;
    const bool rust;
    const string_view key, name;   // The word that matched, and the whole name around it.
    const bool gets_value;         // Whether the name gets the value, or is the first part of it.
    size_t i;
    const size_t limit;
    bool called = false;
    size_t written = 0;            // The characters in string arguments that could be part of a credential.
    bool literal_arg = false;      // A call argument that could itself be the credential.

    bool reference_arg(string_view arg) const {
        if (arg.size() < 8 || arg == name || arg == key || arg.ends_with("_" + string(key))) return true;
        return source_reference(arg);
    }

    char peek(size_t ahead = 0) const { return i + ahead < limit ? text[i + ahead] : '\0'; }
    bool next(string_view s) const { return text.compare(i, s.size(), s) == 0; }
    string_view word() {
        const size_t begin = i;
        if (ident_start(peek())) while (ident_char(peek())) ++i;
        return string_view(text).substr(begin, i - begin);
    }
    bool space() {
        bool line = false;
        for (; blank(peek()) || peek() == '\n' || peek() == '\r'; ++i) line = line || !blank(peek());
        return line;
    }

    // A string argument is harmless if it is empty, one character, a placeholder, or a format with little else in it.
    // Some functions take a name, a path or a message, never the value. Only a function that formats fills in braces,
    // and what stands inside them counts too. All that is written out must be too short for a credential in total.
    bool harmless(const string& value, string_view callee, bool only) {
        if (value.empty() || placeholder_value(value)) return true;
        for (auto takes_name : {"get", "var", "var_os", "getenv", "header", "expect", "join"})
            if (only && callee == takes_name) return plain_word(value);
        const bool format = callee == "format" || callee == "format_args" || callee == "Format";
        if (value.size() > 1 && (!format || value.find('{') == none || value.find("{{") != none || value.find("}}") != none))
            return false;
        written += std::count_if(value.begin(), value.end(), [](char c) { return c != '{' && c != '}'; });
        return written < 8;
    }

    // Reads the arguments of a call or an index, from its opening bracket.
    bool arguments(string_view callee) {
        const size_t index = peek() == '[' ? i : none;
        std::vector<string_view> calls;
        string_view last = callee;
        do {
            const char c = peek();
            if (c == '\0' || c == '\\' || (c == '/' && (peek(1) == '/' || peek(1) == '*')) || c == '#') return false;
            if (c == '"' || c == '\'' || c == '`') {
                size_t end = i + 1;
                while (end < limit && text[end] != c && text[end] != '\\' && text[end] != '\n' && text[end] != '\r') ++end;
                const bool closed = end < limit && text[end] == c;
                if (rust && c == '\'' && (!closed || end - i > 5)) { ++i; continue; }
                if (!closed) return false;
                const auto before = text.find_last_not_of(" \t\r\n&", i - 1);
                const auto after = text.find_first_not_of(" \t\r\n", end + 1);
                const bool key_of_index = before == index;
                const bool only = after != none && (key_of_index ? text[after] == ']' : text[before] == '(' && text[after] == ')');
                if (!harmless(text.substr(i + 1, end - i - 1), key_of_index ? "get" : calls.back(), only)) return false;
                i = end + 1;
                last = {};
            } else if (token_char(c)) {
                const size_t begin = i;
                while (token_char(peek())) ++i;
                last = string_view(text).substr(begin, i - begin);
                if (last.size() >= 8 && (!plain_word(last) || digit_char(last[0]) || last.find('-') != string_view::npos))
                    return false;
                if (!reference_arg(last)) literal_arg = true;
            } else {
                if (c == '(' || c == '[' || c == '{') calls.push_back(c == '(' ? last : string_view{});
                else if (c == ')' || c == ']' || c == '}') calls.pop_back();
                if (!blank(c) && c != '!') last = {};
                ++i;
            }
        } while (!calls.empty());
        return true;
    }

    // Reads type arguments such as <Vec<u8>, &'a str> or [AppContext].
    bool generic(char open = '<', char close = '>') {
        int depth = 0;
        do {
            const char c = peek();
            if (c == open) ++depth;
            else if (c == close) --depth;
            else if (ident_start(c)) {
                const auto type_name = word();
                if (open == '<') { if (!plain_word(type_name)) return false; }
                else if (type_name.size() >= 8 && !ident_has_upper(type_name)) return false;
                continue;
            }
            else if (c == '\0' || (c == '\'' && !rust)) return false;
            else if (!digit_char(c) && string_view(" ,:&'[]?.").find(c) == string_view::npos) return false;
            ++i;
        } while (depth);
        return true;
    }

    // Whether nothing after the value can add to it, such as `or "..."` or a body in braces.
    bool ends() {
        const bool line = space();
        const char c = peek();
        if (i >= text.size() || (c && string_view(",;)]}").find(c) != string_view::npos)) return true;
        if (c == '=' && peek(1) != '=' && peek(1) != '>') {
            ++i;
            space();
            if (!next("\"\"")) return read(true);
            i += 2;
            return ends();
        }
        if (!line) return false;
        const auto begin = i;
        const auto after = word();
        i = begin;
        for (auto more : {"or", "and", "if", "else"}) if (after == more) return false;
        return !after.empty() || c == '#' || c == '@';
    }

    // The same for a value that no name gets. A literal on this line, at the start of the next, or later in the same
    // statement or argument list could belong to it.
    bool no_literal_follows() {
        const auto body = text.find_first_not_of(" \t\r\n", i);
        if (body == none) return true;
        if (text[body] == '{' && !called) return false;
        const auto line = std::min(text.find('\n', i), text.size());
        const auto next_line = std::min(text.find_first_not_of(" \t\r\n", line), text.size());
        bool open = true, arm = false;
        for (int depth = 0; i < line || i <= next_line || open; ++i) {
            if (i >= text.size()) return true;
            const char c = peek();
            if (!c || c == '"' || c == '\'' || c == '`') return false;
            if (c == '(' || c == '[') ++depth;
            else if (c == ')' || c == ']') --depth;
            arm = arm || next("=>");
            if (depth < 0 || c == ';' || c == '{' || c == '}' || (arm && !depth && c == ',')) open = false;
        }
        return true;
    }

    bool read(bool assigned) {
        while (peek() == '&' || peek() == '*') ++i;
        auto part = word();
        if (part.empty() || !plain_word(part)) return false;
        const auto first = part;
        bool upper = ident_has_upper(part), scoped = false, joined = false;
        for (;;) {
            const size_t end = i;
            const bool line = space();
            const bool pointer = next("->") && ident_start(peek(2));
            if (next("::") || pointer || (peek() == '.' && ident_start(peek(1)))) {
                const bool scope = next("::");
                scoped = scoped || scope;
                i += scope || pointer ? 2 : 1;
                if (peek() == '<') { if (!generic()) return false; continue; }
                if (scope && peek() == '~') ++i;   // A C++ destructor.
                part = word();
                if (part.empty() || !plain_word(part)) return false;
                upper = upper || ident_has_upper(part);
                joined = joined || !scope || called || upper || peek() == '(';
                continue;
            }
            i = end;
            const char c = peek();
            if (line && c != '\n' && c != '\r' && !blank(c)) return false;
            if (c == '(' || (c == '!' && peek(1) == '(')) {
                const bool macro = c == '!';
                i += macro;
                const size_t begin = i;
                literal_arg = false;
                if (!arguments(part)) return false;
                // A plain call with a literal argument could be a value with brackets in it.
                // Identifier arguments that are themselves names stay ordinary code, such as Some(password).
                if (!joined && !macro && i - begin > 2 && literal_arg) return false;
                called = true;
                part = {};
            } else if (c == '<' && !called) {
                if (!generic()) return false;
                upper = true;
            } else if (c == '[' && peek(1) == ']') {
                i += 2;
                upper = true;
            } else if (c == '[' && joined) {
                if (!arguments({})) return false;
            } else if (c == '[' && (upper || ident_start(peek(1)) || digit_char(peek(1)))) {
                if (!generic('[', ']')) return false;
                upper = true;
            } else if ((c == '?' || c == '!') && peek(1) != '=' && peek(1) != c) {
                ++i;
            } else if (upper) {
                size_t at = i;
                while (at < limit && blank(text[at])) ++at;
                if (at >= limit || text[at] != '|') break;
                i = at + 1;
                space();
                part = word();
                if (part.empty() || !plain_word(part)) return false;
                upper = upper || ident_has_upper(part);
                continue;
            } else break;
        }
        // Too short for a credential, the same name, or one that ends in the same word.
        const bool same = !scoped && (first.size() < 8 || first == name || first.ends_with("_" + string(key)));
        if (!assigned && !joined && !called && !upper && !same) return false;
        return gets_value ? ends() : no_literal_follows();
    }

public:
    CodeValue(const string& text, size_t i, string_view key, string_view name, bool gets_value, bool rust)
        : text(text), rust(rust), key(key), name(name), gets_value(gets_value), i(i), limit(std::min(text.size(), i + 2048)) {}
    bool harmless_code() { return read(false); }
    size_t position() const { return i; }
};

// The whole name around text[pos, pos + len).
string_view name_around(const string& text, size_t pos, size_t len) {
    size_t begin = pos, end = pos + len;
    while (begin && ident_char(text[begin - 1])) --begin;
    while (end < text.size() && ident_char(text[end])) ++end;
    return string_view(text).substr(begin, end - begin);
}

// A sentence, which a passphrase of random words is not: at least four words, with an article or a verb such as `is`.
bool sentence(string_view value) {
    size_t words = 0;
    bool joining = false;
    while (!value.empty()) {
        const auto space = value.find(' ');
        auto part = value.substr(0, space);
        value.remove_prefix(space == string_view::npos ? value.size() : space + 1);
        while (!part.empty() && string_view(",.:;!?").find(part.back()) != string_view::npos) part.remove_suffix(1);
        if (part.empty() || !(upper_char(part[0]) || lower_char(part[0])) ||
            !std::all_of(part.begin() + 1, part.end(), lower_char)) return false;
        ++words;
        for (auto word : {"a", "an", "the", "is", "are", "was", "were", "not"}) joining = joining || part == word;
    }
    return words >= 4 && joining;
}

// Reads the string literal at `i`, with an optional prefix such as b, rb, f, @, $, L or r#. Triple quotes may put a
// single-line value on its own line. What an interpolated string takes from variables is left out.
std::optional<string> string_literal(const string& text, size_t i) {
    constexpr size_t longest = 4096;
    bool holes = false;
    size_t prefix = 0;
    while (i < text.size() && prefix < 3 && string_view("bBfFrRuUL8@$c&").find(text[i]) != string_view::npos) {
        holes = holes || text[i] == 'f' || text[i] == 'F' || text[i] == '$';
        ++i;
        ++prefix;
    }
    while (prefix && i < text.size() && text[i] == '#' && prefix < 8) { ++i; ++prefix; }
    if (i >= text.size() || (text[i] != '"' && text[i] != '\'' && text[i] != '`')) return std::nullopt;
    const char quote = text[i];
    if (quote == '\'' && prefix && text[i - 1] == '&') return std::nullopt;   // A Rust lifetime.
    string value;
    if (quote != '`' && text.compare(i, 3, string(3, quote)) == 0) {
        const auto window = string_view(text).substr(i + 3, longest);
        const auto end = window.find(string(3, quote));
        if (end == string_view::npos) return std::nullopt;
        auto body = window.substr(0, end);
        while (!body.empty() && (blank(body.front()) || body.front() == '\n' || body.front() == '\r')) body.remove_prefix(1);
        while (!body.empty() && (blank(body.back()) || body.back() == '\n' || body.back() == '\r')) body.remove_suffix(1);
        if (body.find('\n') != string_view::npos) return std::nullopt;
        value = body;
    } else {
        const size_t begin = ++i;
        while (i < text.size() && i - begin < longest && text[i] != quote && text[i] != '\n' && text[i] != '\r') ++i;
        if (i >= text.size() || text[i] != quote) return std::nullopt;
        value = text.substr(begin, i - begin);
    }
    const string open = quote == '`' ? "${" : "{";
    if (holes || quote == '`')
        for (size_t at = 0; (at = value.find(open, at)) != string::npos; ) {
            const auto close = value.find('}', at);
            if (close == string::npos) break;
            value.erase(at, close - at + 1);
        }
    return value;
}

// Skips a type such as Optional[str] or &'static str and returns the offset after the `=` that follows it, or none.
size_t after_type(const string& text, size_t i) {
    int depth = 0;
    for (const size_t end = std::min(text.size(), i + 128); i < end; ++i) {
        const char c = text[i];
        if (c == '=') {
            if (depth || (i + 1 < text.size() && (text[i + 1] == '=' || text[i + 1] == '>'))) return none;
            return i + 1;
        }
        if (c == '[' || c == '<' || c == '(') ++depth;
        else if (c == ']' || c == '>' || c == ')') { if (--depth < 0) return none; }
        else if (!ident_char(c) && !blank(c) && !(c == ',' && depth) &&
                 string_view("&'.:|?!*").find(c) == string_view::npos) return none;
    }
    return none;
}

// True for a literal given to a name around `pos` that ends at `i` in a way that assigned_secret does not read: after `:=` or `=>`,
// after a type, with a string prefix, in triple quotes or in backticks.
bool declared_literal(const string& text, size_t pos, size_t i, bool camel, string_view key, const string& path,
                      CodeParts& parts, size_t& work, const std::vector<std::pair<size_t, size_t>>& fences) {
    auto skip = [&]() { while (i < text.size() && blank(text[i])) ++i; };
    auto next = [&](string_view sign) { return text.compare(i, sign.size(), sign) == 0; };
    if (i < text.size() && (text[i] == '"' || text[i] == '\'')) ++i;
    if (i < text.size() && (text[i] == '?' || text[i] == '!')) ++i;
    if (next("[")) {
        // The size of a C array.
        const auto close = text.find_first_not_of("0123456789", i + 1);
        if (close == string::npos || text[close] != ']') return false;
        i = close + 1;
    }
    skip();
    bool typed = false, arrow = false;
    if (next(":=") || next("=>")) {
        arrow = text[i] == '=';
        i += 2;
    } else if (next("string") && i + 6 < text.size() && blank(text[i + 6])) {   // Go puts the type after the name.
        i += 6;
        skip();
        if (!next("=") || next("==")) return false;
        ++i;
    } else if (next("=")) {
        ++i;
        if (next("=") || next("~")) return false;
    } else if (next(":")) {
        ++i;
        if (next(":")) return false;
        typed = true;
    } else return false;
    skip();
    // In JavaScript, token => `...` is a function that uses a token.
    if (arrow && i < text.size() && text[i] == '`') return false;
    auto literal = string_literal(text, i);
    if (!literal && typed) {
        if (auto after = after_type(text, i); after != none) {
            i = after;
            skip();
            literal = string_literal(text, i);
        }
    }
    if (!literal) {
        // Only where an unquoted word is text, or when it looks random.
        const bool bare = bare_text_path(path) || (camel && config_path(path));
        if (!bare && !camel) return false;
        const auto value = unquoted_assigned_value(text, i);
        work += value.size();
        if (bare)
            return value.size() >= 8 && !placeholder_value(value) && !env_template(value) && !lookup_form(value) &&
                   value.find('$') == string::npos;
        return ident_name(value) && random_part(value);
    }
    if (literal->size() < 8 || reference_value(*literal, true, false)) return false;
    if (!config_path(path) && parts.known() &&
        doc_field_label(*literal, key, name_around(text, pos, key.size())) && in_doc_fence(fences, text, i))
        return false;
    // A match arm that turns an enum variant such as Error::Secret into a sentence.
    return !(arrow && !camel && pos >= 2 && text.compare(pos - 2, 2, "::") == 0 && upper_char(text[pos]) &&
             lower_char(text[pos + 1]) && sentence(*literal) && parts.rust() && parts.contains(pos));
}

// The start of an assignment that gives a literal to a password, secret, token or API key.
size_t assigned_secret(const string& text, const string& lower_text, const string& path, bool other_forms) {
    const bool config = config_path(path);
    CodeParts parts(text, path);
    const auto fences = doc_fence_ranges(text);
    // Values that contain each other could make this quadratic. No real file comes near the limit, so stop and exclude.
    size_t work = 0;
    constexpr size_t most = size_t{16} << 20;
    for (string_view key : {"password", "passwd", "pwd", "secret", "api_key", "apikey", "api-key", "token"}) {
        for (size_t pos = 0; (pos = lower_text.find(key, pos)) != string::npos; ++pos) {
            size_t i = pos + key.size();
            const bool whole = secret_key_at(lower_text, pos, key.size());
            if (other_forms) {
                // dbPassword and APIToken, but not tokens or passwordless.
                const bool camel = !whole && upper_char(text[pos]) && lower_char(text[pos + 1]) &&
                                   (i == text.size() || !name_char(text[i]));
                if ((whole || camel) && (declared_literal(text, pos, i, camel, key, path, parts, work, fences) || work > most))
                    return pos;
                continue;
            }
            if (!whole) continue;
            if (i < text.size() && (text[i] == '"' || text[i] == '\'')) ++i;
            while (i < text.size() && blank(text[i])) ++i;
            if (i >= text.size() || (text[i] != '=' && text[i] != ':')) continue;
            const bool path_start = text.compare(i, 2, "::") == 0;
            if (text[i] == ':' && !path_start) {
                // A type annotation is not the value: `token: pkg.Type[Arg] | None = None`.
                if (auto after = after_type(text, i + 1); after != none) i = after;
                else ++i;
            } else ++i;
            while (i < text.size() && blank(text[i])) ++i;
            string value;
            bool quoted = false;
            size_t start = i;
            if (i < text.size() && (text[i] == '"' || text[i] == '\'')) {
                quoted = true;
                char quote = text[i++];
                size_t begin = i;
                while (i < text.size() && text[i] != quote && text[i] != '\n' && text[i] != '\r') ++i;
                if (i < text.size() && text[i] == quote) value = text.substr(begin, i - begin);
            } else {
                value = unquoted_assigned_value(text, i);
            }
            const auto name = name_around(text, pos, key.size());
            const bool label = quoted && !config && parts.known() &&
                               doc_field_label(value, key, name) && in_doc_fence(fences, text, start);
            if (!label && value.size() >= 8 && !reference_value(value, quoted, config)) {
                if (path_start) start = name.data() - text.data();
                if (quoted || !parts.known() || !parts.contains(start)) return pos;
                CodeValue code(text, start, key, name, !path_start, parts.rust());
                if (!code.harmless_code()) return pos;
                work += code.position() - start;
            }
            if ((work += value.size()) > most) return pos;
        }
    }
    return none;
}

struct Secret {
    string_view rule;
    size_t at = none;
};

// The first rule that finds a secret, and where its match starts. `at` is none if no rule does.
Secret find_secret(const string& text, const string& path) {
    const auto lower_text = lower(text);
    Secret found;
    auto check = [&](string_view rule, auto&& find) {
        if (found.at == none) found = {rule, find()};
    };
    check("private_key", [&] { return pem_private_key(text); });
    for (auto prefix : {"AKIA", "ASIA"}) check("aws_key", [&] { return aws_prefix(text, prefix); });
    for (auto prefix : {"ghp_", "gho_", "ghu_", "ghs_", "ghr_"})
        check("github_token", [&] { return prefixed_token(text, prefix, 40); });
    check("github_token", [&] { return prefixed_token(text, "github_pat_", 20); });
    check("api_key", [&] { return prefixed_token(text, "sk-proj-", 20); });
    check("api_key", [&] { return prefixed_token(text, "sk-", 32); });
    check("jwt", [&] { return jwt_token(text); });
    check("url_password", [&] { return url_password(text, lower_text); });
    check("assigned_secret", [&] { return assigned_secret(text, lower_text, path, false); });
    check("provider_token", [&] { return provider_token(text); });
    check("assigned_secret", [&] { return assigned_secret(text, lower_text, path, true); });
    return found;
}

bool blocked(const string& name) {
    static const std::set<string> names{
        "vendor", "node_modules", "build", "out", "target", "dist", "generated", "coverage",
        "logs", "log", "secrets", "private", "credentials", "id_rsa", "id_ed25519", "id_dsa",
        "id_ecdsa", "third_party", "__pycache__", "cmakefiles", "venv"
    };
    if (name.starts_with('.') || names.contains(name) || name.starts_with("cmake-build-") ||
        name.starts_with("credentials.") || name.starts_with("secrets.") ||
        name.find(".env.") != string::npos || name.find(".log.") != string::npos) return true;
    for (auto suffix : {".log", ".pem", ".key", ".p12", ".pfx", ".jks", ".env", ".gguf",
                        ".sqlite", ".sqlite3", ".min.js", ".min.css", ".generated.cpp", ".o", ".a"})
        if (name.ends_with(suffix)) return true;
    return false;
}

struct Descriptor {
    int fd;
    explicit Descriptor(int fd) : fd(fd) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    ~Descriptor() { if (fd >= 0) lore_close(fd); }
};

ssize_t read_retry(int fd, void* buffer, size_t size) {
    for (int attempt = 0; attempt < 64; ++attempt) {
        auto n = lore_read(fd, buffer, size);
        if (n < 0 && errno == EINTR) continue;
        return n;
    }
    errno = EINTR;
    return -1;
}

string read_file(int fd, size_t limit) {
    struct stat st{};
    if (lore_fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1)
        throw Error("blocked_path");
    if (st.st_size < 0 || static_cast<size_t>(st.st_size) > limit) throw Error("file_limit");
    string result(static_cast<size_t>(st.st_size), '\0');
    size_t offset = 0;
    while (offset < result.size()) {
        auto n = read_retry(fd, result.data() + offset, result.size() - offset);
        if (n <= 0) throw Error("snapshot_changed");
        offset += static_cast<size_t>(n);
    }
    char extra;
    auto n = read_retry(fd, &extra, 1);
    if (n != 0) throw Error("snapshot_changed");
    return result;
}

std::optional<string> read_entry(int directory, const string& name, size_t limit) {
    Descriptor file(lore_openat(directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (file.fd < 0) {
        if (errno == ENOENT) return std::nullopt;
        throw Error("blocked_path");
    }
    return read_file(file.fd, limit);
}

struct Walk {
    GitScope& git;
    const Inventory* expected;
    // Null when every check must run.
    const std::map<string, string>* passed;
    const std::map<string, ExcludedCheck>* excluded;
    size_t hashed = 0, skipped = 0, checked = 0;
};

string_view intern_reason(string_view reason) {
    if (reason == "secret") return "secret";
    if (reason == "binary") return "binary";
    if (reason == "not_utf8") return "not_utf8";
    return {};
}

string_view intern_rule(string_view rule) {
    for (auto known : {"private_key", "aws_key", "github_token", "api_key", "jwt",
                       "url_password", "assigned_secret", "provider_token"})
        if (rule == known) return known;
    return {};
}

bool hex_sha256(string_view hash) {
    if (hash.size() != 64) return false;
    for (char c : hash)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

void remember_exclusion(Inventory& inv, const string& path, const string& sha256,
                        string_view reason, string_view rule, size_t line) {
    inv.excluded_checks[path] = {sha256, string(reason), string(rule), line, content_rules()};
}

#ifdef _WIN32
bool test_folder(const string& base) {
    const char* want = std::getenv("BRANCHLORE_TEST_OPENED_DIR");
    if (!want || !*want) return false;
    string folder = base;
    if (!folder.empty() && folder.back() == '/') folder.pop_back();
    return folder == want;
}

void wait_for_test_file(const char* variable) {
    const char* path = std::getenv(variable);
    if (!path || !*path) throw Error("snapshot_changed");
    for (int i = 0; i < 300; ++i) {
        std::error_code ec;
        if (fs::exists(path, ec)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw Error("snapshot_changed");
}

// A test can hold the walk after a directory is open, then replace that path.
// The first visit pauses. Later visits, including the verify walk, do not.
bool pause_opened_directory(const string& base) {
    static bool paused = false;
    const char* ready = std::getenv("BRANCHLORE_TEST_READY");
    const char* go = std::getenv("BRANCHLORE_TEST_GO");
    if (paused || !test_folder(base) || !ready || !*ready || !go || !*go) return false;
    paused = true;
    {
        std::ofstream signal(ready, std::ios::binary);
        signal << "ready\n";
    }
    wait_for_test_file("BRANCHLORE_TEST_GO");
    return true;
}

// Hold the walk after that directory has been read, so the test can put the path back
// before the verify walk opens the root again.
void finish_opened_directory() {
    const char* done = std::getenv("BRANCHLORE_TEST_DONE");
    const char* restored = std::getenv("BRANCHLORE_TEST_RESTORED");
    if (!done || !*done || !restored || !*restored) return;
    {
        std::ofstream signal(done, std::ios::binary);
        signal << "done\n";
    }
    wait_for_test_file("BRANCHLORE_TEST_RESTORED");
}
#endif

void walk(Descriptor& owner, const string& base, Walk& w, Inventory& inv) {
    const int directory = owner.fd;
#ifdef _WIN32
    const bool held = pause_opened_directory(base);
#endif
    std::unique_ptr<DIR, decltype(&lore_closedir)> entries(lore_fdopendir(directory), lore_closedir);
    if (!entries) throw Error("blocked_path");
    owner.fd = -1; // closedir now owns the descriptor used for both enumeration and reads.
    auto ignore = read_entry(directory, ".gitignore", 1 << 20);
    if (ignore) w.git.enter(base, *ignore);
    while (true) {
        errno = 0;
        auto* entry = lore_readdir(entries.get());
        if (!entry) {
            if (errno) throw Error("snapshot_changed");
            break;
        }
        string name = entry->d_name;
        if (name == "." || name == "..") continue;
        string path = base + name;
        struct stat st{};
        if (lore_fstatat(directory, name.c_str(), &st, AT_SYMLINK_NOFOLLOW))
            throw Error(errno == EACCES || errno == EPERM ? "blocked_path" : "snapshot_changed");
        bool dir = S_ISDIR(st.st_mode);
        auto exclude = [&](string_view reason, string_view rule = {}, size_t line = 0) {
            inv.unavailable.push_back(path);
            ++inv.excluded;
            inv.exclusions.push_back({path, reason, rule, line, dir});
        };
        auto skip = [&](string_view reason) {
            ++inv.partial;
            inv.exclusions.push_back({path, reason, {}, 0, dir});
        };
        if (blocked(lower(name))) {
            exclude(name.starts_with('.') ? "hidden_name" : "blocked_name");
            continue;
        }
        if (!dir && !S_ISREG(st.st_mode)) {
            exclude(S_ISLNK(st.st_mode) ? "symlink" : "special_file");
            continue;
        }
        if (w.git.ignored(path, dir)) {
            exclude("gitignored");
            continue;
        }
        if (!utf8(name) || path.size() > 2048) {
            skip(utf8(name) ? "path_too_long" : "name_not_utf8");
            continue;
        }
        if (dir) {
            Descriptor child(lore_openat(directory, name.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
            if (child.fd < 0) {
                // A folder that cannot be opened is left out. Its contents are not listed, so nothing unread is indexed.
                if (errno == EACCES || errno == EPERM) {
                    exclude("unreadable");
                    continue;
                }
                throw Error("blocked_path");
            }
            if (lore_fstatat(child.fd, ".git", &st, AT_SYMLINK_NOFOLLOW) == 0) {
                exclude("nested_repository");
            } else {
                if (errno != ENOENT) throw Error("blocked_path");
                walk(child, path + "/", w, inv);
            }
            continue;
        }
        constexpr size_t limit = 4 * 1024 * 1024;
        if (st.st_nlink != 1) {
            exclude("hard_link");
            continue;
        }
        if (st.st_size < 0 || static_cast<size_t>(st.st_size) > limit) {
            skip("too_large");
            continue;
        }
        Descriptor file(lore_openat(directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
        if (file.fd < 0) {
            if (errno == ENOENT) throw Error("snapshot_changed");
            // Permission denied is not a path-escape. The file is excluded unread, so its bytes are never indexed.
            if (errno == EACCES || errno == EPERM) {
                exclude("unreadable");
                continue;
            }
            throw Error("blocked_path");
        }
        auto text = std::optional<string>(read_file(file.fd, limit));
        auto sha256 = digest(*text);
        ++w.hashed;
        if (w.expected) {
            auto prior = w.expected->files.find(path);
            if (prior != w.expected->files.end() && *text != prior->second) throw Error("snapshot_changed");
        }
        // Only the checks of these same bytes may be skipped, and only for content that passed them
        // or that previously failed them under the same rules. The path is part of the match because
        // some checks depend on the file name. Every walk still reads and hashes the file.
        bool passed = false;
        if (w.passed) {
            auto known = w.passed->find(path);
            passed = known != w.passed->end() && known->second == sha256;
        }
        const ExcludedCheck* cached = nullptr;
        string_view cached_reason, cached_rule;
        if (!passed && w.excluded) {
            auto known = w.excluded->find(path);
            if (known != w.excluded->end() && known->second.sha256 == sha256 &&
                hex_sha256(known->second.sha256) && known->second.rules == content_rules()) {
                cached_reason = intern_reason(known->second.reason);
                cached_rule = known->second.rule.empty() ? string_view{} : intern_rule(known->second.rule);
                if (!cached_reason.empty() &&
                    ((cached_reason == "secret" && !cached_rule.empty()) ||
                     (cached_reason != "secret" && known->second.rule.empty())))
                    cached = &known->second;
            }
        }
        ++(passed || cached ? w.skipped : w.checked);
        if (cached) {
            exclude(cached_reason, cached_rule, cached->line);
            if (!w.expected) remember_exclusion(inv, path, sha256, cached_reason, cached_rule, cached->line);
            continue;
        }
        if (!passed) {
            const bool binary = text->find('\0') != string::npos;
            if (binary || !utf8(*text)) {
                const auto reason = binary ? "binary" : "not_utf8";
                exclude(reason);
                if (!w.expected) remember_exclusion(inv, path, sha256, reason, {}, 0);
                continue;
            }
            const auto body = without_bom(*text);
            if (const auto match = find_secret(body, path); match.at != none) {
                const auto lines = std::count(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(match.at), '\n');
                const auto line = static_cast<size_t>(lines) + 1;
                exclude("secret", match.rule, line);
                if (!w.expected) remember_exclusion(inv, path, sha256, "secret", match.rule, line);
                continue;
            }
        }
        if (w.expected) {
            if (!w.expected->files.contains(path)) throw Error("snapshot_changed");
            inv.files.try_emplace(path);
            continue;
        }
        inv.hashes.emplace(path, std::move(sha256));
        inv.files.emplace(path, std::move(*text));
    }
#ifdef _WIN32
    if (held) finish_opened_directory();
#endif
}

Inventory inventory(const fs::path& root, const Inventory* expected, const PassedChecks* passed) {
    Inventory inv;
    inv.root = root;
    GitScope git(root);
    inv.git_identity = git.identity;
    inv.git = !git.identity.empty();
    inv.lineage = inv.git ? git.lineage : "files";
    Descriptor directory(lore_open(utf8_path(root).c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
    if (directory.fd < 0) throw Error("blocked_path");
    Walk w{git, expected, nullptr, nullptr};
    // Setting this only adds work, so it needs no protection.
    const char* full = std::getenv("BRANCHLORE_FULL_CHECKS");
    if (!full || string_view(full) != "1") {
        if (expected) {
            w.passed = &expected->hashes;
            w.excluded = &expected->excluded_checks;
        } else if (passed && passed->current && passed->project == digest(utf8_path(root))) {
            w.passed = &passed->hashes;
            w.excluded = &passed->excluded;
        }
    }
    walk(directory, "", w, inv);
    git.check_unchanged();
    if (std::getenv("BRANCHLORE_PROFILE"))
        std::fprintf(stderr, "profile_checks phase=%s hashed=%zu skipped=%zu checked=%zu\n",
                     expected ? "verify" : "scan", w.hashed, w.skipped, w.checked);
    inv.partial_entries = inv.partial;
    std::sort(inv.unavailable.begin(), inv.unavailable.end());
    return inv;
}
}

string content_rules() {
    // Boost supplies the UTF-8 decoder. Everything else that decides is in the hashed sources.
    return string(BRANCHLORE_CONTENT_RULES) + ":boost-" + std::to_string(BOOST_VERSION);
}

string digest(string_view data) {
    Hash h;
    h.update(data);
    return h.finish();
}

string digest_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Hash h;
    std::array<char, 65536> buf;
    while (input) {
        input.read(buf.data(), buf.size());
        h.update({buf.data(), static_cast<size_t>(input.gcount())});
    }
    if (!input.eof() || input.bad()) throw ModelError("model_unreadable");
    return h.finish();
}

bool utf8(string_view text) {
    auto p = text.begin();
    while (p != text.end())
        if (boost::locale::utf::utf_traits<char>::decode(p, text.end()) > 0x10ffff) return false;
    return true;
}

string lower(string text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}

Project bind(fs::path root, fs::path state, fs::path model) {
    if (root.empty() || !fs::is_directory(root)) throw Error("invalid_root");
    root = fs::canonical(root);
    if (!model.empty() && !model.is_absolute()) throw Error("invalid_model_path");
    if (state.empty()) {
        const char* home = home_directory();
        if (!home || !fs::path(home).is_absolute()) throw Error("state_unavailable");
#ifdef __APPLE__
        state = fs::path(home) / "Library/Application Support/BranchLore";
#elif defined(_WIN32)
        state = fs::path(home) / "AppData/Local/BranchLore";
#else
        state = fs::path(home) / ".local/share/branchlore";
#endif
    }
    if (fs::is_symlink(fs::absolute(state))) throw Error("state_unavailable");
    state = fs::weakly_canonical(fs::absolute(state));
    auto relative = state.lexically_relative(root);
    if (relative.empty() || *relative.begin() != "..") throw Error("state_inside_root");
    private_dir(state);
    auto folder = state / digest(utf8_path(root));
    if (folder == root) throw Error("state_inside_root");
    private_dir(folder);
    auto db = folder / "index.sqlite";
    if (fs::is_symlink(db)) throw Error("state_unavailable");
    return {root, db, model};
}

Project locate(fs::path root, fs::path state, fs::path model) {
    if (root.empty() || !fs::is_directory(root)) throw Error("invalid_root");
    root = fs::canonical(root);
    if (!model.empty() && !model.is_absolute()) throw Error("invalid_model_path");
    if (state.empty()) {
        const char* home = home_directory();
        if (!home || !fs::path(home).is_absolute()) throw Error("state_unavailable");
#ifdef __APPLE__
        state = fs::path(home) / "Library/Application Support/BranchLore";
#elif defined(_WIN32)
        state = fs::path(home) / "AppData/Local/BranchLore";
#else
        state = fs::path(home) / ".local/share/branchlore";
#endif
    }
    if (fs::is_symlink(fs::absolute(state))) throw Error("state_unavailable");
    state = fs::weakly_canonical(fs::absolute(state));
    auto relative = state.lexically_relative(root);
    if (relative.empty() || *relative.begin() != "..") throw Error("state_inside_root");
    auto folder = state / digest(utf8_path(root));
    if (folder == root) throw Error("state_inside_root");
    return {root, folder / "index.sqlite", model};
}

std::optional<string> read_local(const fs::path& root, const fs::path& relative, size_t limit) {
    Descriptor current(lore_open(utf8_path(root).c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (current.fd < 0 || relative.is_absolute()) throw Error("blocked_path");
    for (const auto& part : relative) {
        if (part == ".." || part == "." || part.empty()) throw Error("blocked_path");
        int next = lore_openat(current.fd, utf8_path(part).c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) {
            if (errno == ENOENT) return std::nullopt;
            throw Error("blocked_path");
        }
        lore_close(current.fd);
        current.fd = next;
    }
    return read_file(current.fd, limit);
}

namespace {
void note_partial_lines(Inventory& inv) {
    for (const auto& [path, text] : inv.files) {
        size_t number = 1;
        for (size_t start = 0; start < text.size(); ++number) {
            auto end = text.find('\n', start);
            if ((end == string::npos ? text.size() : end) - start > max_line) {
                ++inv.partial;
                inv.exclusions.push_back({path, "long_line", {}, number});
                break;
            }
            if (end == string::npos) break;
            start = end + 1;
        }
    }
}

void seal_inventory(Inventory& inv) {
    note_partial_lines(inv);
    Hash hash;
    hash.update("inventory-v1:" + inv.git_identity + ":" + std::to_string(inv.partial) + ":");
    for (const auto& [path, _] : inv.files) {
        hash.update(digest(path));
        hash.update(inv.hashes.at(path));
    }
    for (const auto& path : inv.unavailable) hash.update("excluded:" + digest(path));
    inv.snapshot = hash.finish();
}
}

Inventory scan(const fs::path& root, const PassedChecks* passed) {
    auto inv = inventory(root, nullptr, passed);
    seal_inventory(inv);
    return inv;
}

void verify_snapshot(const fs::path& root, const Inventory& expected) {
    auto observed = inventory(root, &expected, nullptr);
    if (observed.git_identity != expected.git_identity || observed.partial_entries != expected.partial_entries ||
        observed.files.size() != expected.files.size() || observed.unavailable != expected.unavailable)
        throw Error("snapshot_changed");
}

namespace {
bool secret_found(string_view text, string_view path) {
    return find_secret(string(text), string(path)).at != none;
}

constexpr size_t safe_config_file_cap = 2048;
constexpr size_t safe_config_total_cap = 4096;
constexpr string_view safe_config_allowlist[] = {
    ".cursor/mcp.json",
    ".vscode/mcp.json",
    ".mcp.json",
    ".claude/mcp.json",
    ".devcontainer/devcontainer.json",
};

bool structural_config_key(string_view folded) {
    for (auto name : {"mcpservers", "servers", "command", "args", "runargs", "type", "url", "name", "image",
                      "build", "features", "forwardports", "postcreatecommand", "customizations", "extensions",
                      "settings", "mounts", "workspacefolder"})
        if (folded == name) return true;
    return false;
}

bool key_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool key_component_is(string_view folded, string_view name) {
    size_t pos = 0;
    while (pos < folded.size()) {
        while (pos < folded.size() && !key_alnum(folded[pos])) ++pos;
        const size_t start = pos;
        while (pos < folded.size() && key_alnum(folded[pos])) ++pos;
        if (start < pos && folded.substr(start, pos - start) == name) return true;
    }
    return false;
}

bool sensitive_config_key(string_view key) {
    const auto folded = lower(string(key));
    if (structural_config_key(folded)) return false;
    if (folded.size() >= 3 && folded.ends_with("env")) return true;
    if (folded == "key" || folded == "_key" || folded.ends_with("_key")) return true;
    if (folded == "api-key" || folded == "x-api-key" || folded.ends_with("-api-key") ||
        folded.find("api-key") != string::npos)
        return true;
    for (auto name : {"headers", "header", "authorization", "token", "secret", "password", "passphrase", "pass",
                      "passwd", "pwd", "api_key", "apikey", "credential", "credentials", "cookie", "bearer",
                      "auth", "private", "privatekey", "private_key"})
        if (folded == name) return true;
    for (auto part : {"credential", "private", "secret", "token", "password", "passphrase", "passwd",
                      "apikey", "api_key", "cookie", "bearer", "authorization"})
        if (folded.find(part) != string::npos) return true;
    for (auto name : {"pass", "passwd", "password", "passphrase", "pwd"})
        if (key_component_is(folded, name)) return true;
    if (folded.find("auth") != string::npos) return true;
    return false;
}

bool sensitive_cli_flag(string_view flag) {
    const auto folded = lower(string(flag));
    if (folded == "-e" || folded == "-p" || folded == "-h") return true;
    size_t start = 0;
    while (start < folded.size() && folded[start] == '-') ++start;
    if (start == 0 || start == folded.size()) return false;
    return sensitive_config_key(string_view(folded).substr(start));
}

void redact_config(json::value& value);

struct ShellToken {
    size_t start = 0;
    size_t end = 0;
};

bool tokenize_shell(string_view text, std::vector<ShellToken>& tokens) {
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) ++i;
        if (i == text.size()) break;
        const size_t start = i;
        char quote = 0;
        while (i < text.size()) {
            const char c = text[i];
            if (quote) {
                if (c == quote) {
                    quote = 0;
                    ++i;
                    continue;
                }
                if (quote == '"' && c == '\\' && i + 1 < text.size()) {
                    i += 2;
                    continue;
                }
                ++i;
                continue;
            }
            if (c == '\'' || c == '"') {
                quote = c;
                ++i;
                continue;
            }
            if (c == '\\' && i + 1 < text.size()) {
                i += 2;
                continue;
            }
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') break;
            ++i;
        }
        if (quote) return false;
        tokens.push_back({start, i});
    }
    return true;
}

string unquote_shell_token(string_view raw) {
    if (raw.size() >= 2 && ((raw.front() == '"' && raw.back() == '"') || (raw.front() == '\'' && raw.back() == '\'')))
        return string(raw.substr(1, raw.size() - 2));
    return string(raw);
}

string redact_shell(string_view text) {
    std::vector<ShellToken> tokens;
    if (!tokenize_shell(text, tokens)) return "placeholder";
    struct Replacement {
        size_t start = 0;
        size_t end = 0;
        string value;
    };
    std::vector<Replacement> replacements;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto raw = text.substr(tokens[i].start, tokens[i].end - tokens[i].start);
        const auto token = unquote_shell_token(raw);
        const auto eq = token.find('=');
        if (!token.empty() && token.front() == '-') {
            const auto flag = eq == string::npos ? token : token.substr(0, eq);
            if (!sensitive_cli_flag(flag)) continue;
            if (eq != string::npos) {
                replacements.push_back({tokens[i].start, tokens[i].end, flag + "=placeholder"});
            } else if (i + 1 < tokens.size()) {
                replacements.push_back({tokens[i + 1].start, tokens[i + 1].end, "placeholder"});
                ++i;
            } else {
                return "placeholder";
            }
            continue;
        }
        if (eq == string::npos || eq == 0) continue;
        const auto key = token.substr(0, eq);
        if (!sensitive_config_key(key)) continue;
        replacements.push_back({tokens[i].start, tokens[i].end, key + "=placeholder"});
    }
    string out(text);
    for (auto it = replacements.rbegin(); it != replacements.rend(); ++it)
        out.replace(it->start, it->end - it->start, it->value);
    return out;
}

void redact_args(json::value& value) {
    if (!value.is_array()) {
        if (value.is_string()) value = redact_shell(value.as_string());
        else redact_config(value);
        return;
    }
    auto& items = value.as_array();
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i].is_string()) {
            redact_config(items[i]);
            continue;
        }
        const string arg(items[i].as_string());
        const auto eq = arg.find('=');
        const auto flag = eq == string::npos ? arg : arg.substr(0, eq);
        if (sensitive_cli_flag(flag) && !arg.empty() && arg.front() == '-') {
            if (eq != string::npos) {
                items[i] = flag + "=placeholder";
            } else if (i + 1 < items.size() && items[i + 1].is_string()) {
                items[i + 1] = "placeholder";
                ++i;
            }
            continue;
        }
        items[i] = redact_shell(arg);
    }
}

void redact_command(json::value& value) {
    if (value.is_string()) {
        value = redact_shell(value.as_string());
    } else if (value.is_array()) {
        redact_args(value);
    } else {
        redact_config(value);
    }
}

void redact_nested(json::value& value) {
    if (value.is_object()) {
        for (auto& nested : value.as_object()) nested.value() = "placeholder";
    } else if (value.is_array()) {
        for (auto& nested : value.as_array()) nested = "placeholder";
    } else {
        value = "placeholder";
    }
}

void redact_config(json::value& value) {
    if (value.is_object()) {
        for (auto& item : value.as_object()) {
            if (sensitive_config_key(item.key())) {
                redact_nested(item.value());
            } else {
                const auto folded_key = lower(string(item.key()));
                if (folded_key == "args" || folded_key == "runargs") {
                    redact_args(item.value());
                } else if (folded_key == "command" || folded_key == "postcreatecommand") {
                    redact_command(item.value());
                } else {
                    redact_config(item.value());
                }
            }
        }
    } else if (value.is_array()) {
        for (auto& item : value.as_array()) redact_config(item);
    }
}

void write_pretty(const json::value& value, string& out, int indent) {
    if (value.is_object()) {
        out += "{\n";
        bool first = true;
        for (const auto& item : value.as_object()) {
            if (!first) out += ",\n";
            first = false;
            out.append(static_cast<size_t>(indent + 2), ' ');
            out += json::serialize(item.key());
            out += ": ";
            write_pretty(item.value(), out, indent + 2);
        }
        out += '\n';
        out.append(static_cast<size_t>(indent), ' ');
        out += '}';
        return;
    }
    if (value.is_array()) {
        out += "[\n";
        bool first = true;
        for (const auto& item : value.as_array()) {
            if (!first) out += ",\n";
            first = false;
            out.append(static_cast<size_t>(indent + 2), ' ');
            write_pretty(item, out, indent + 2);
        }
        out += '\n';
        out.append(static_cast<size_t>(indent), ' ');
        out += ']';
        return;
    }
    out += json::serialize(value);
}

bool config_secret_hit(string_view text, string_view path) {
    if (secret_found(text, path)) return true;
    string_view rest = text;
    while (!rest.empty()) {
        auto end = rest.find('\n');
        auto line = rest.substr(0, end);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (!line.empty() && secret_found(line, path)) return true;
        if (end == string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return false;
}
}

std::map<string, string> load_safe_config(const fs::path& root) {
    std::map<string, string> found;
    size_t total = 0;
    for (auto relative : safe_config_allowlist) {
        if (relative.find("..") != string_view::npos || relative.starts_with('/') || relative.find('\\') != string_view::npos)
            continue;
        if (total >= safe_config_total_cap) break;
        const size_t room = std::min(safe_config_file_cap, safe_config_total_cap - total);
        std::optional<string> raw;
        try {
            raw = read_local(root, fs::path(string(relative)), room);
        } catch (const Error& error) {
            if (string_view(error.what()) == "snapshot_changed") throw;
            continue;
        }
        if (!raw || raw->empty() || raw->find('\0') != string::npos || !utf8(*raw)) continue;
        if (raw->size() > safe_config_file_cap) continue;
        boost::system::error_code failed;
        auto parsed = json::parse(*raw, failed);
        if (failed) continue;
        redact_config(parsed);
        string pretty;
        write_pretty(parsed, pretty, 0);
        if (pretty.empty() || pretty.size() > room || pretty.size() > safe_config_file_cap) continue;
        if (config_secret_hit(pretty, relative)) continue;
        total += pretty.size();
        found.emplace(string(relative), std::move(pretty));
    }
    return found;
}
}
