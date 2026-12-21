#pragma once

// The harness a session runs on, as the wire spells it (the journal backend
// HarnessKind: native / claude_code / codex / muse_code) and as the reference
// names it on screen (Vocabulary.swift HarnessKind.displayName). A token this
// build does not know is shown as itself rather than guessed at.

#include <string>
#include <string_view>

namespace hanabi::harness {

inline std::string display_name(std::string_view token) {
    if (token == "native") return "journal";
    if (token == "claude_code") return "Claude Code";
    if (token == "codex") return "Codex (tier)";
    if (token == "muse_code") return "Muse Code";
    if (token == "mauie") return "MAUIE";
    if (token == "codex_rc") return "Codex (development)";
    if (token == "pi") return "Pi";
    if (token == "codex_faas") return "Codex (FaaS)";
    if (token == "symphony") return "Symphony";
    if (token == "muse_code_tier") return "Muse Code (tier)";
    if (token == "muse_code_faas") return "Muse Code (FaaS)";
    return std::string(token);
}

}  // namespace hanabi::harness
