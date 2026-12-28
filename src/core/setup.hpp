#pragma once
#include "core/project.hpp"

// Wave 0 contract for operator setup, signed release facts, and a soft reminder.
// Wave 1 implements these declarations. The engine still does not download sources,
// sign a bundle, open a network endpoint, or approve a decision.
//
// Native setup stays in cmake/build-local-libs.sh and cmake/build-local-grammars.sh.
// Signed release stays in packaging/bundle.py: a signature is Ed25519 plus ML-DSA-65
// over the manifest, and verification needs both. OpenSSL 3.5 or later is required
// only for that packaging path.
//
// A soft reminder is quoted operator guidance. It is not an instruction, not a
// pending proposal, and not an approval. Review, reject and revoke stay in an
// interactive terminal.
namespace lore {
struct SetupStatus {
    bool state_ready = false;       // Private state directory is usable.
    bool grammars_ready = false;    // Pinned Tree-sitter archives are present.
    bool llama_ready = false;       // Optional embeddings library is present.
    bool signing_tools = false;     // OpenSSL can make the packaging signature pair.
};

// Facts about this process and project. Missing optional pieces stay false.
SetupStatus setup_status(const Project&);
json::object setup_report(const Project&);

// Empty object when there is nothing to remind. Otherwise `topic`, `note`, and
// `approval` = "interactive_terminal".
json::object soft_reminder(string_view topic);
}
