#pragma once
#include "core/code_map.hpp"

// Tests and importers of a file or symbol. Heuristic matches are labeled inferred.
namespace lore {
bool test_path(string_view path);
json::array related_tests(const Inventory&, string_view path, string_view symbol, size_t& total);
json::array related_importers(const Inventory&, string_view path, size_t& total);
void attach_related(json::object& packet, const Inventory&, string_view path, string_view symbol,
                    const json::object& args, int64_t budget);
}
