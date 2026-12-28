#pragma once
#include "adapters/structure.hpp"

// Wave 0 contract for the architecture report. The current engine already implements
// these functions in structure.cpp. Wave 1 may move or extend the implementation, and
// keeps this signature and the JSON shape.
//
// `architecture_report` returns an object with:
//   version (1), subsystems, documentation, constraints, violations, drift, gaps
// Each subsystem has `name`, `files` and `symbols`. Documentation items name `path`,
// `target` and `basis`. Constraints include `documented_reference`,
// `subsystem_membership` and `cross_subsystem`. Violations include
// `missing_documented_target` and `undocumented_cross_subsystem`. Drift items include
// `path` and `kind` (`file_changed`, `file_added`, `file_removed`).
//
// `--architecture on` attaches this object to `context`. `report --kind architecture`
// writes a local HTML file outside the indexed root. `trim_architecture` drops items
// from the end until the object fits `limit` bytes and records `*_omitted` counts.
// These remain observations, not a proof that the architecture is correct.
//
// The declarations live in structure.hpp so existing callers keep one include. This
// header is the frozen include for Wave 1.
namespace lore {
}
