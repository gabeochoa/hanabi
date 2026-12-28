#pragma once

// The composer's slash vocabulary: the registry, the capability gates,
// the parser, and the ranking the menu renders. Graphics-free on purpose,
// so the rules are asserted where no window exists.
//
// Two things this file used to get wrong are worth naming, because both
// looked reasonable from inside a client that only knew its own verbs.
// An unknown verb was refused, which meant a person couldn't invoke a
// skill even by typing its exact name; unknown words pass through as
// ordinary input now, which is how skills and workspace commands run.
// And /clear was called a divergence on the theory that there's no
// chat/transcript separation here. There doesn't need to be: exec is a
// server verb, and the transcript staying is its whole design.

#include <branding.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::slash {

struct Command {
    std::string_view name;
    std::string_view arg;
    std::string_view blurb;
    // Sent to the session as ordinary text: the server's ingress consumes
    // the verb before the harness sees it.
    bool sends_as_text = false;
    // A concrete example Tab expands and selects. Empty where an example
    // would invent facts; the ghost shows the hint there instead.
    std::string_view example{};
};

// The reference's inventory, in its order, with its copy. /fast is the
// preview's addition; the audit's eighteen came before it.
inline const std::vector<Command>& all() {
    static const std::vector<Command> kCommands = {
        {"new", "<optional first message>", "Start a new thread and send your typed text", false, "look into the failing checkout"},
        {"compact", "<optional focus instructions>", "Compact the session's context now", false, "keep the decisions and the open questions"},
        {"clear", "", "Forget this conversation; the transcript stays"},
        {"rename", "<new name>", "Rename this session (the name everyone sees)", false, "Checkout retry fix"},
        {"title", "<name>", "Name this chat; your message goes on the next line", false, "Checkout retry fix"},
        {"btw", "<question>", "Ask in a durable fork; parent stays unchanged", false, "why does the retry cap at three?"},
        {"side", "<question>", "Ask in a side chat beside this one; bring the answer back when it's ready", false, "would a smaller cap break the queue?"},
        {"fork", "<optional first message>", "Fork from here and open it", false, "try the other approach"},
        {"draft", "", "Open the drafts saved to your account"},
        {"issue", "<what needs doing>", "File an issue linked to this thread", false, "the queue card needs a face"},
        {"feedback", "<what happened>", "Report a bug or idea", false, "the composer ate my paste"},
        {"goal", "<objective or verb>",
         "Set the session's goal; bare /goal shows it (edit, pause, resume, done, clear)", true},
        {"plan", "<optional instructions>", "Ask for a plan; the checklist is durable", true},
        {"mode", "<plan | manual>", "Switch Claude Code between plan and manual mode", false, "plan"},
        {"sensitive-experimental", "",
         "Experimental. Run under the sensitive policy (starts a session, or switches this one)."},
        {"queue", "<message>", "Send this message at the end of the turn", false, "then run the tests"},
        {"model", "<name | default>", "Pin the session's model mid-session", false, "default"},
        {"effort", "<low|medium|high|xhigh|max | default>", "Set the session's thinking effort", false, "high"},
        {"autocompact", "<25-90 | default>", "Move the autocompact boundary", false, "70"},
        {"fast", "<on | off>", "Turn fast mode on or off (2x token price)", false, "on"},
    };
    return kCommands;
}

// What this composer can actually run, from the attach. One capability
// set drives the menu, the ghost and dispatch, so they can't disagree:
// a row the menu calls unavailable is refused in the same words if
// somebody types it in full.
struct Context {
    bool live = false;        // a session is open and loaded
    bool writable = false;
    bool running = false;
    bool native = true;
    bool claude_code = false;
    bool owner = false;
    bool sensitive_gate = false;
    bool clear_slot_free = true;
    bool capabilities_advertised = false;
    std::vector<std::string> capabilities;
    [[nodiscard]] bool has(std::string_view token) const {
        for (const auto& c : capabilities)
            if (c == token) return true;
        return false;
    }
    // An absent list is a shape this build doesn't know, not evidence.
    [[nodiscard]] bool permits(std::string_view token) const {
        return !capabilities_advertised || has(token);
    }
};

// Why a verb can't run here, or "". The sentences are the reference's.
inline std::string refusal(std::string_view name, const Context& c) {
    const auto live = [&]() -> std::string {
        if (!c.live) return "Open a session first.";
        if (!c.writable) return "This session is read-only.";
        return "";
    };
    const auto offered = [&](std::string_view token) -> std::string {
        return c.permits(token) ? "" : "This connection does not offer this command.";
    };
    if (name == "new" || name == "feedback" || name == "draft" || name == "goal" ||
        name == "plan")
        return "";
    if (name == "title") {
        if (!c.live) return "";
        if (!c.writable) return "This session is read-only.";
        return offered("rename_v1");
    }
    if (name == "sensitive-experimental") {
        if (!c.live)
            return c.sensitive_gate ? "" : "Starting a thread in sensitive mode needs the sensitive-mode rollout.";
        if (!c.owner) return "Only this session's owner can switch it to sensitive mode.";
        return offered("control_mode_switch_v1");
    }
    if (name == "issue" || name == "btw" || name == "side" || name == "fork") {
        if (!c.live) return "Open a session first.";
        if (name == "issue") return "";
        if (name == "btw" || name == "side") return offered("fork_with_prompt_v1");
        return c.permits("fork_v2") || c.permits("fork_with_prompt_v1")
                   ? ""
                   : "This connection does not offer this command.";
    }
    if (const std::string why = live(); !why.empty()) return why;
    if (name == "compact")
        return c.running ? "Wait for the current run to finish." : "";
    if (name == "clear") {
        if (const std::string why = offered("exec_v1"); !why.empty()) return why;
        if (!c.native) return "This session's harness cannot clear its conversation.";
        if (!c.clear_slot_free) return "A clear is already waiting for your next message.";
        return "";
    }
    if (name == "rename") return offered("rename_v1");
    if (name == "mode") {
        if (const std::string why = offered("ingress_commands_v1"); !why.empty()) return why;
        return c.claude_code ? "" : "Mode only applies to Claude Code sessions.";
    }
    if (name == "fast")
        return c.has("fast_command_v1") ? "" : "This server does not support /fast.";
    return "";  // queue, model, effort, autocompact
}

struct Parsed {
    // False for anything that is not a slash command at all.
    bool matched = false;
    // The verb with no slash, lowercased. Empty for a bare "/".
    std::string verb;
    // Everything after the first run of spaces, verbatim.
    std::string args;
    // Whether the verb is one this client knows.
    bool known = false;
};

inline std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline const Command* find(std::string_view verb) {
    const std::string v = lowered(verb);
    for (const Command& c : all())
        if (c.name == v) return &c;
    return nullptr;
}

// A draft is a command only when the slash is the FIRST character: a message
// that merely mentions a path is not a command, and neither is "/ btw".
inline bool is_command_text(std::string_view draft) {
    return !draft.empty() && draft.front() == '/';
}

inline Parsed parse(std::string_view draft) {
    Parsed p;
    if (!is_command_text(draft)) return p;
    const std::string_view rest = draft.substr(1);
    const size_t sp = rest.find_first_of(" \n");
    const std::string_view verb = rest.substr(0, sp);
    // "/ btw" has an empty verb followed by text: a slash and a space is a
    // sentence, not a command.
    if (verb.empty() && sp != std::string_view::npos) return p;
    p.matched = true;
    p.verb = lowered(verb);
    if (sp != std::string_view::npos) {
        std::string_view args = rest.substr(sp + 1);
        while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
        p.args = std::string(args);
    }
    p.known = find(p.verb) != nullptr;
    return p;
}

// Whether a typed draft goes to the session as ordinary text rather than to
// the client's own command handling: a /goal or /plan once its argument has
// begun (or bare, when no menu is up to choose from).
inline bool sends_as_text(std::string_view draft, bool menuOpen) {
    const Parsed p = parse(draft);
    if (!p.matched || !p.known) return false;
    const Command* c = find(p.verb);
    if (c == nullptr || !c->sends_as_text) return false;
    return draft.find(' ') != std::string_view::npos || !menuOpen;
}

// The menu's rows for a draft: every command whose name starts with what has
// been typed so far. A draft that has reached its argument (there is a space)
// has stopped choosing a command, so the menu has nothing to offer.
inline std::vector<const Command*> filter(std::string_view draft) {
    std::vector<const Command*> out;
    const Parsed p = parse(draft);
    if (!p.matched || draft.find(' ') != std::string_view::npos) return out;
    for (const Command& c : all())
        if (c.name.rfind(p.verb, 0) == 0) out.push_back(&c);
    return out;
}

// What the field should hold once a row is chosen: a verb that takes an
// argument leaves the caret after a space, one that does not is complete.
inline std::string completion(const Command& c) {
    std::string text = "/" + std::string(c.name);
    if (!c.arg.empty()) text += " ";
    return text;
}

// The paint-only ghost after an exact verb followed by nothing but
// spaces: its concrete example where it has one, its hint otherwise.
// Unavailable verbs offer none, from the same capability set as the menu.
inline std::string ghost(std::string_view draft, const Context& c) {
    const Parsed p = parse(draft);
    if (!p.matched || !p.args.empty()) return "";
    const Command* cmd = find(p.verb);
    if (cmd == nullptr || draft.substr(1, p.verb.size()) != p.verb ||
        !refusal(cmd->name, c).empty())
        return "";
    for (char ch : draft.substr(1 + p.verb.size()))
        if (ch != ' ') return "";
    if (!cmd->example.empty()) return std::string(cmd->example);
    return std::string(cmd->arg);
}

inline std::string prompt_title(std::string_view prefix, std::string_view prompt) {
    const size_t kMaxSummary = 200 - prefix.size();
    std::string summary;
    summary.reserve(std::min(prompt.size(), kMaxSummary));
    size_t codepoints = 0;
    bool pendingSpace = false;
    for (size_t i = 0; i < prompt.size() && codepoints < kMaxSummary;) {
        const unsigned char lead = static_cast<unsigned char>(prompt[i]);
        size_t width = 1;
        uint32_t cp = lead;
        if ((lead & 0xe0) == 0xc0 && i + 1 < prompt.size()) {
            width = 2;
            cp = ((lead & 0x1f) << 6) |
                 (static_cast<unsigned char>(prompt[i + 1]) & 0x3f);
        } else if ((lead & 0xf0) == 0xe0 && i + 2 < prompt.size()) {
            width = 3;
            cp = ((lead & 0x0f) << 12) |
                 ((static_cast<unsigned char>(prompt[i + 1]) & 0x3f) << 6) |
                 (static_cast<unsigned char>(prompt[i + 2]) & 0x3f);
        } else if ((lead & 0xf8) == 0xf0 && i + 3 < prompt.size()) {
            width = 4;
            cp = ((lead & 0x07) << 18) |
                 ((static_cast<unsigned char>(prompt[i + 1]) & 0x3f) << 12) |
                 ((static_cast<unsigned char>(prompt[i + 2]) & 0x3f) << 6) |
                 (static_cast<unsigned char>(prompt[i + 3]) & 0x3f);
        }
        const bool control = cp < 0x20 || (cp >= 0x7f && cp <= 0x9f);
        const bool hostile = cp == 0x2028 || cp == 0x2029 ||
                             (cp >= 0x200b && cp <= 0x200f) ||
                             (cp >= 0x202a && cp <= 0x202e) ||
                             (cp >= 0x2066 && cp <= 0x2069) || cp == 0xfeff;
        if (!control && !hostile) {
            if (cp == 0x20) {
                pendingSpace = !summary.empty();
            } else {
                if (pendingSpace && codepoints < kMaxSummary) {
                    summary.push_back(' ');
                    ++codepoints;
                }
                if (codepoints < kMaxSummary) {
                    summary.append(prompt.substr(i, width));
                    ++codepoints;
                }
                pendingSpace = false;
            }
        }
        i += width;
    }
    if (summary.empty()) summary = "Question";
    return std::string(prefix) + summary;
}

inline std::string btw_title(std::string_view prompt) {
    return prompt_title("BTW: ", prompt);
}

inline std::string side_title(std::string_view prompt) {
    return prompt_title("Side: ", prompt);
}

}  // namespace hanabi::slash
