#pragma once
#include "core/code_map.hpp"

// Links between code that shares only a text key, such as the name of a command, an event or a route.
namespace lore {
// What is known about the code that answers. `place` is the function that is written there or around it, a function that
// has the name that is given there, or only where an unknown one is registered.
enum class Answer { written, named, unknown };

// One place that offers something under a key, or that asks for it.
struct Site {
    string_view protocol;
    string key;
    std::vector<string_view> methods;   // Of an HTTP route, or empty when they are not known.
    Place place;                // The function that answers, or the one that asks.
    int line = 0;
    bool handler = false;
    bool library = false;       // Whether the file imports the library of this protocol, or uses its attribute.
    size_t arguments = 0;       // Where the first argument ends, or 0.
    Answer answer = Answer::unknown;    // Of a handler.
};

// Every link is a guess from a key. The search for handlers sees only common ways to write one, so it can miss some.
struct Link {
    const Site *use = nullptr, *handler = nullptr;
    size_t candidates = 1;      // Handlers that were found and that the key can mean.
    string_view reason;
    // Whether there is one function that a chain of calls goes on in.
    bool leads() const { return candidates == 1 && handler->answer != Answer::unknown; }
};

class Boundaries {
    const CodeMap& map;
    std::vector<Site> sites;
    std::map<std::pair<string_view, string_view>, std::vector<size_t>> handlers, uses;   // By protocol and command.
    std::map<Place, std::vector<size_t>> at;
    // Handlers of HTTP routes by their last fixed part, each with the parts of its path.
    std::unordered_map<string, std::vector<std::pair<size_t, std::vector<string>>>> routes;
    // Commands in a list of handlers, each with the module that is written in front of it, or "".
    std::set<std::pair<string, string>, std::less<>> registered;
    // The same commands, with the plugin that listed them and the file of that list. Empty plugin: an app command.
    struct Listed { string name, module, plugin; string_view path; };
    std::vector<Listed> listed;
    std::map<std::pair<string, string>, std::vector<size_t>> listed_by_plugin;   // Deduplicated listed entries of each plugin command.
    std::vector<std::pair<string_view, string>> named;   // Plugin names from Builder, with the file that wrote them.
    std::map<std::pair<string_view, string_view>, std::vector<Place>> functions;         // By name and language of the caller.
    std::optional<Place> function(string_view name, int file);
    void read(int file);
    void add(Site);
    std::map<size_t, std::vector<Link>> routed;                 // The routes that each handler answers and each client asks for.
    mutable std::map<std::pair<string, string>, std::vector<size_t>> by_plugin;   // Handlers of a plugin command, filled when asked.
    string_view unlisted(const Site& command) const;
    // Whether a list of this plugin, in the same folder tree, has the command of the handler.
    bool belongs(const Site& handler, string_view plugin) const;
    // Handlers of this plugin command. Built once, from the listed entries of that name.
    const std::vector<size_t>* handlers_of(string_view plugin, string_view name) const;
    bool same_written_key(const Site& use, const Site& handler) const;
    Link judge(const Site& use, const Site& handler, size_t candidates) const;
    // Adds the links of a site. False when there are more than an answer can use.
    bool links(size_t site, std::vector<Link>& out) const;
    std::vector<Link> around(Place, bool handler) const;
    std::vector<Link> route_links(const Site& use, size_t& work) const;
public:
    size_t dynamic = 0;         // Calls whose key is not written as a text.
    mutable bool complete = true;
    explicit Boundaries(const CodeMap&);
    explicit Boundaries(const CodeMap&&) = delete;
    Boundaries(const Boundaries&) = delete;     // Its links point into it.
    // What a function asks for, and who asks for it.
    std::vector<Link> outgoing(Place place) const { return around(place, false); }
    std::vector<Link> incoming(Place place) const { return around(place, true); }
    // Every link of a key, and the sites with this key that have no other side.
    std::vector<Link> keyed(string_view key, std::vector<const Site*>& alone) const;
    // Compares the keys of the arguments on both sides. Empty when they cannot be read.
    json::object arguments(const Link&) const;
};

json::object impact(Database&, const Inventory&, const json::object& args);

// Counts from the last impact scan on this thread. Tests read them with BRANCHLORE_PROFILE.
struct ImpactScan {
    size_t files = 0, bytes = 0, steps = 0, sites = 0, compared = 0;
};
ImpactScan impact_scan();
}
