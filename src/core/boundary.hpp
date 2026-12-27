#pragma once
#include "core/code_map.hpp"

// Links between code that shares only a text key, such as the name of a command, an event or a route.
namespace lore {
// What is known about the code that answers. `place` is that function, the one that it is written in, a function that has
// the name that is given there, or only where an unknown one is registered.
enum class Answer { function, inside, named, unknown };

// One place that offers something under a key, or that asks for it.
struct Site {
    string_view protocol;
    string key;
    std::vector<string_view> methods;   // Of an HTTP route, or empty when they are not known.
    Place place;                // The function that answers, or the one that asks.
    int line = 0;
    bool handler = false;
    bool sure = false;          // Whether an import shows that this is this protocol, and not only a function with the same name.
    size_t arguments = 0;       // Where the first argument ends, or 0.
    Answer answer = Answer::unknown;    // Of a handler.
};

struct Link {
    const Site *use = nullptr, *handler = nullptr;
    size_t candidates = 1;      // Handlers that the key can mean.
    bool certain = false;
    string_view reason;
    // Whether there is one function that a chain of calls goes on in, and whether all that it calls belongs to the link.
    bool leads() const { return candidates == 1 && handler->answer != Answer::unknown; }
    bool exact() const { return leads() && handler->answer == Answer::function; }
};

class Boundaries {
    const CodeMap& map;
    std::vector<Site> sites;
    std::map<std::pair<string_view, string_view>, std::vector<size_t>> handlers, uses;   // By protocol and command.
    std::map<Place, std::vector<size_t>> at;
    // Handlers of HTTP routes by their last fixed part, each with the parts of its path.
    std::unordered_map<string, std::vector<std::pair<size_t, std::vector<string>>>> routes;
    std::set<string, std::less<>> registered;                   // Commands in a list of handlers.
    std::map<std::pair<string_view, string_view>, std::vector<Place>> functions;         // By name and language of the caller.
    std::optional<Place> function(string_view name, int file);
    // Protocols with a handler whose key could not be read, or with an object that can add some where it is not seen.
    std::set<string_view> open;
    bool replaced = false;      // Whether some file puts another function in the place of one of ipcRenderer.
    bool counted = false;       // Whether all of the sites were kept.
    void read(int file);
    void add(Site);
    std::map<size_t, std::vector<Link>> routed;                 // The routes that each handler answers and each client asks for.
    std::set<string, std::less<>> plugin;                       // Those that only a plugin lists, under a longer key.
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
}
