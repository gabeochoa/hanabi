#pragma once

// Contextual keybindings: one chord, different commands depending on
// where the keyboard is.
//
// The menu table (shortcuts.h) still owns every menu command and the
// chord the reader recorded for it. This file layers rules over that:
// each menu binding becomes an unconditional rule, commands that have
// no menu row join the same registry, and the reader's own rules from
// settings.json come last. A rule may carry a `when` clause over named
// context keys ("findFocus", "!composerFocus && panelOpen"), and
// resolving a chord takes the LAST rule whose chord matches and whose
// clause holds. Layering is defined rather than accidental, which is
// what lets Cmd+W close the find bar while find has the caret and
// close the tab everywhere else without either command knowing about
// the other.
//
// Two failure rules carry the design. A context key nothing sets is
// false, so a rule written against a key this build doesn't have
// simply never fires instead of firing by accident. And a bad rule
// drops on its own with a warning that names it; the rules around it,
// and the defaults under all of them, keep working.
//
// The registry is also the list later surfaces read: every command a
// chord can reach, menu or not, with its title and section, plus the
// chord that reaches it in a given context. Nothing here dispatches.
// The command system owns what a command does, the same way it owns
// the menu commands today.

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "navigation_history.h"
#include "shortcuts.h"

namespace hanabi::keybindings {

// What is true right now, by name. The command system fills this in
// from live app state when a chord lands; keys it doesn't set read
// false, which is the whole unknown-key rule and needs no table.
struct Context {
    std::map<std::string, bool> values;
    void set(std::string_view key, bool on) { values[std::string(key)] = on; }
    [[nodiscard]] bool get(std::string_view key) const {
        const auto at = values.find(std::string(key));
        return at != values.end() && at->second;
    }
};

// A parsed `when` clause: identifiers combined with !, &&, || and
// parentheses, && binding tighter than ||. An empty clause always
// holds. Parsing is strict about leftovers -- "findOpen composerFocus"
// is a bad rule, not a guess at which operator was meant.
struct When {
    struct Node {
        enum class Kind { Key, Not, And, Or } kind = Kind::Key;
        std::string key;
        std::vector<Node> kids;
    };
    std::optional<Node> root;  // nothing = unconditional
    std::string source;

    [[nodiscard]] bool holds(const Context& context) const {
        return !root || eval(*root, context);
    }
    static bool eval(const Node& node, const Context& context) {
        switch (node.kind) {
            case Node::Kind::Key: return context.get(node.key);
            case Node::Kind::Not: return !eval(node.kids.front(), context);
            case Node::Kind::And:
                return eval(node.kids[0], context) && eval(node.kids[1], context);
            case Node::Kind::Or:
                return eval(node.kids[0], context) || eval(node.kids[1], context);
        }
        return false;
    }
};

inline std::optional<When> parse_when(std::string_view text) {
    std::size_t at = 0;
    struct Parser {
        std::string_view text;
        std::size_t& at;
        void skip() {
            while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) ++at;
        }
        bool take(std::string_view token) {
            skip();
            if (text.substr(at, token.size()) != token) return false;
            at += token.size();
            return true;
        }
        using Node = When::Node;
        std::optional<Node> expr() {  // || , the loosest
            auto left = term();
            if (!left) return std::nullopt;
            while (take("||")) {
                auto right = term();
                if (!right) return std::nullopt;
                Node node{Node::Kind::Or, "", {}};
                node.kids.push_back(std::move(*left));
                node.kids.push_back(std::move(*right));
                left = std::move(node);
            }
            return left;
        }
        std::optional<Node> term() {  // &&
            auto left = factor();
            if (!left) return std::nullopt;
            while (take("&&")) {
                auto right = factor();
                if (!right) return std::nullopt;
                Node node{Node::Kind::And, "", {}};
                node.kids.push_back(std::move(*left));
                node.kids.push_back(std::move(*right));
                left = std::move(node);
            }
            return left;
        }
        std::optional<Node> factor() {
            if (take("!")) {
                auto inner = factor();
                if (!inner) return std::nullopt;
                Node node{Node::Kind::Not, "", {}};
                node.kids.push_back(std::move(*inner));
                return node;
            }
            if (take("(")) {
                auto inner = expr();
                if (!inner || !take(")")) return std::nullopt;
                return inner;
            }
            skip();
            const std::size_t from = at;
            while (at < text.size() &&
                   ((text[at] >= 'a' && text[at] <= 'z') ||
                    (text[at] >= 'A' && text[at] <= 'Z') ||
                    (text[at] >= '0' && text[at] <= '9') || text[at] == '_' ||
                    text[at] == '.'))
                ++at;
            if (at == from || (text[from] >= '0' && text[from] <= '9'))
                return std::nullopt;
            return Node{Node::Kind::Key, std::string(text.substr(from, at - from)), {}};
        }
    };
    Parser parser{text, at};
    parser.skip();
    if (at == text.size()) return When{std::nullopt, ""};
    auto root = parser.expr();
    parser.skip();
    if (!root || at != text.size()) return std::nullopt;
    return When{std::move(root), std::string(text)};
}

// One thing a chord can do. Menu commands keep the id shortcuts.h gave
// them, so a rule and a recorded binding name the same command the
// same way; `menu` says which one, when there is one.
struct CommandInfo {
    std::string id;
    std::string title;
    std::string section;
    std::optional<shortcuts::Command> menu;
};

// The commands with no menu row. Closing a panel or the find bar,
// putting the caret back in the composer, and opening the row menu
// from the keyboard are all things the app already does for a mouse or
// an Escape press; before this registry there was no command to bind
// them to, because the bindable set was the menu. The navigation
// commands below it have no menu row for a plainer reason: nine jump
// rows and a switcher that only exists while a modifier is held aren't
// things a menu can offer honestly.
inline const std::vector<CommandInfo>& extra_commands() {
    static const std::vector<CommandInfo> all{
        {"close_panel", "Close Panel", "Keyboard", std::nullopt},
        {"close_find", "Close Find Bar", "Keyboard", std::nullopt},
        {"focus_composer", "Focus Composer", "Keyboard", std::nullopt},
        {"show_row_menu", "Menu for the Focused Row", "Keyboard", std::nullopt},
        {"star_current_conversation", "Star or Unstar Current Conversation", "Keyboard",
         std::nullopt},
        {"thread.recent.next", "Recent Threads, Next", "Keyboard", std::nullopt},
        {"thread.recent.previous", "Recent Threads, Previous", "Keyboard",
         std::nullopt},
        {"thread.jump.1", "Go to Thread 1", "Keyboard", std::nullopt},
        {"thread.jump.2", "Go to Thread 2", "Keyboard", std::nullopt},
        {"thread.jump.3", "Go to Thread 3", "Keyboard", std::nullopt},
        {"thread.jump.4", "Go to Thread 4", "Keyboard", std::nullopt},
        {"thread.jump.5", "Go to Thread 5", "Keyboard", std::nullopt},
        {"thread.jump.6", "Go to Thread 6", "Keyboard", std::nullopt},
        {"thread.jump.7", "Go to Thread 7", "Keyboard", std::nullopt},
        {"thread.jump.8", "Go to Thread 8", "Keyboard", std::nullopt},
        {"thread.jump.9", "Go to Thread 9", "Keyboard", std::nullopt},
    };
    return all;
}

inline const std::vector<CommandInfo>& all_commands() {
    static const std::vector<CommandInfo> all = [] {
        std::vector<CommandInfo> out;
        for (const auto& def : shortcuts::kDefinitions)
            out.push_back({std::string(def.key), std::string(def.title),
                           std::string(def.section), def.command});
        for (const auto& extra : extra_commands()) out.push_back(extra);
        return out;
    }();
    return all;
}

inline const CommandInfo* find_command(const std::vector<CommandInfo>& commands,
                                       std::string_view id) {
    for (const auto& command : commands)
        if (command.id == id) return &command;
    return nullptr;
}

struct Rule {
    shortcuts::Shortcut chord;
    std::string command;  // a CommandInfo id
    When when;
    bool from_reader = false;
};

// A rule as settings.json spelled it, before anyone trusts it. The
// settings loader flattens JSON into these so this file never needs a
// JSON library, and a shape it couldn't flatten arrives with a
// problem already named.
struct RawRule {
    std::string key;
    std::string command;
    std::string when;
    std::string problem;  // set = not even a rule-shaped object
};

struct Loaded {
    std::vector<Rule> rules;
    std::vector<std::string> warnings;
};

inline constexpr std::size_t kReaderRuleCap = 256;

// The reader's rules, each judged alone. One bad entry costs that
// entry and a warning naming its place in the list; it never costs
// the list. Reserved chords stay reserved here too -- a rule is not a
// way around Cmd+Q or standard text editing -- and so does the
// recorder's chord policy, so a bare letter can't take typing away.
inline Loaded load_reader_rules(const std::vector<RawRule>& raw) {
    const std::vector<CommandInfo>& commands = all_commands();
    Loaded out;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const RawRule& entry = raw[i];
        const std::string place = "Keybinding rule " + std::to_string(i + 1);
        const auto drop = [&](const std::string& why) {
            out.warnings.push_back(place + " was ignored: " + why);
        };
        if (i >= kReaderRuleCap) {
            drop("only the first " + std::to_string(kReaderRuleCap) +
                 " rules are read.");
            continue;
        }
        if (!entry.problem.empty()) {
            drop(entry.problem);
            continue;
        }
        const auto chord = shortcuts::parse(entry.key);
        if (!chord) {
            drop("\"" + entry.key + "\" isn't a chord Hanabi knows.");
            continue;
        }
        if (const auto ok = shortcuts::validate_chord(*chord); !ok.ok) {
            drop(ok.explanation);
            continue;
        }
        if (find_command(commands, entry.command) == nullptr) {
            drop("\"" + entry.command + "\" isn't a command.");
            continue;
        }
        auto when = parse_when(entry.when);
        if (!when) {
            drop("its when clause \"" + entry.when + "\" doesn't parse.");
            continue;
        }
        out.rules.push_back({*chord, entry.command, std::move(*when), true});
    }
    return out;
}

struct Registry {
    std::vector<CommandInfo> commands;
    std::vector<Rule> rules;  // defaults first, the reader's last

    // The command a chord means in this context: the last rule whose
    // chord matches and whose clause holds, or nothing.
    [[nodiscard]] const CommandInfo* resolve(shortcuts::Shortcut chord,
                                             const Context& context) const {
        const Rule* winner = nullptr;
        for (const auto& rule : rules)
            if (rule.chord == chord && rule.when.holds(context)) winner = &rule;
        return winner == nullptr ? nullptr
                                 : find_command(commands, winner->command);
    }

    // Whether any rule the reader wrote names this chord, whatever the
    // context turns out to be. The native chord monitor asks this
    // before it takes a Cmd chord away from the menu, so a chord with
    // no rule over it keeps the exact path it always had.
    [[nodiscard]] bool reader_claims(shortcuts::Shortcut chord) const {
        for (const auto& rule : rules)
            if (rule.from_reader && rule.chord == chord) return true;
        return false;
    }

    // The chord that reaches a command in this context, for a palette
    // or a cheat sheet that wants to print one. The last rule that
    // would actually resolve back to the command wins, so a chord a
    // later rule took away isn't advertised as still working.
    [[nodiscard]] std::optional<shortcuts::Shortcut> chord_for(
        std::string_view command, const Context& context) const {
        std::optional<shortcuts::Shortcut> out;
        for (const auto& rule : rules) {
            if (rule.command != command || !rule.when.holds(context)) continue;
            const CommandInfo* resolved = resolve(rule.chord, context);
            if (resolved != nullptr && resolved->id == command) out = rule.chord;
        }
        return out;
    }

    // Every distinct chord some rule names, in the order rules first
    // name them. The polling path walks this instead of the menu table.
    [[nodiscard]] std::vector<shortcuts::Shortcut> chords() const {
        std::vector<shortcuts::Shortcut> out;
        for (const auto& rule : rules) {
            bool seen = false;
            for (const auto chord : out) seen = seen || chord == rule.chord;
            if (!seen) out.push_back(rule.chord);
        }
        return out;
    }
};

// The registry in force: the menu bindings the reader recorded, as
// unconditional rules in menu order; the keyboard commands that ship
// bound, the row menu conditioned on there being a row to open; then
// the reader's rules, which is why theirs win.
inline Registry build(const shortcuts::Bindings& bindings,
                      const std::vector<Rule>& reader) {
    Registry out;
    out.commands = all_commands();
    for (const auto& def : shortcuts::kDefinitions) {
        const auto chord = bindings[shortcuts::index(def.command)];
        if (chord.empty()) continue;
        out.rules.push_back({chord, std::string(def.key), When{}, false});
        if (const auto alias = shortcuts::shifted_alias(def.command, chord))
            out.rules.push_back({*alias, std::string(def.key), When{}, false});
    }
    out.rules.push_back({{afterhours::keys::F10, shortcuts::ShiftModifier},
                         "show_row_menu", *parse_when("listCursor"), false});
    // Navigation on Control, because Command's digits are spoken for
    // several times over and Control+Tab already walks the tab strip in
    // strip order. The grave key sits beside those digits, so the
    // switcher and the jumps are one neighbourhood of the keyboard: hold
    // Control and tap ` to walk the threads you've been reading, or a
    // digit to land on a thread you haven't opened yet. A reader's own
    // rules still come after these and can put any of it elsewhere.
    out.rules.push_back({{afterhours::keys::GRAVE, shortcuts::ControlModifier},
                         "thread.recent.next", When{}, false});
    out.rules.push_back(
        {{afterhours::keys::GRAVE,
          static_cast<std::uint8_t>(shortcuts::ControlModifier |
                                    shortcuts::ShiftModifier)},
         "thread.recent.previous", When{}, false});
    for (int slot = 1; slot <= 9; ++slot)
        out.rules.push_back(
            {{afterhours::keys::ZERO + slot, shortcuts::ControlModifier},
             navigation::jump_command(slot), When{}, false});
    for (const auto& rule : reader) out.rules.push_back(rule);
    return out;
}

// The chord a native key event names, from the characters it carried
// (modifiers ignored, Shift kept -- which is what AppKit hands over)
// and its modifier flags. This is shortcuts.h's native_key_equivalent
// read backwards, so a rule and a menu row can't disagree about what
// Cmd+Shift+W is. Nothing means a key no rule can name.
inline std::optional<shortcuts::Shortcut> chord_from_native(
    std::string_view characters, std::uint8_t modifiers) {
    using namespace afterhours::keys;
    if (characters.empty()) return std::nullopt;
    const unsigned char first = static_cast<unsigned char>(characters[0]);
    unsigned cp = first;
    if (first >= 0xE0 && characters.size() >= 3)
        cp = ((first & 0x0F) << 12) |
             ((static_cast<unsigned char>(characters[1]) & 0x3F) << 6) |
             (static_cast<unsigned char>(characters[2]) & 0x3F);
    const auto chord = [&](int key) {
        return std::optional<shortcuts::Shortcut>({{key, modifiers}});
    };
    if (cp >= 0xF704 && cp < 0xF704 + 12) return chord(F1 + int(cp - 0xF704));
    switch (cp) {
        case 0xF700: return chord(UP);
        case 0xF701: return chord(DOWN);
        case 0xF702: return chord(LEFT);
        case 0xF703: return chord(RIGHT);
        case 0xF728: return chord(DELETE_KEY);
        case 0xF72A: return chord(HOME);
        case 0xF72B: return chord(END);
        case 0xF72C: return chord(PAGE_UP);
        case 0xF72D: return chord(PAGE_DOWN);
        case '\t': case 0x19: return chord(TAB);
        case '\r': case '\n': return chord(ENTER);
        case ' ': return chord(SPACE);
        case 0x7F: return chord(BACKSPACE);
        default: break;
    }
    if (cp >= 'a' && cp <= 'z') return chord(A + int(cp - 'a'));
    if (cp >= 'A' && cp <= 'Z') return chord(A + int(cp - 'A'));
    if (cp >= '0' && cp <= '9') return chord(ZERO + int(cp - '0'));
    // Shifted spellings of the digit and punctuation row, in the order
    // native_key_equivalent writes them.
    const std::string_view shiftedDigits = ")!@#$%^&*(";
    if (const auto at = shiftedDigits.find(static_cast<char>(cp));
        cp < 0x80 && at != std::string_view::npos)
        return chord(ZERO + int(at));
    struct Pair { char plain; char shifted; int key; };
    for (const Pair pair : {Pair{'\'', '"', APOSTROPHE}, {',', '<', COMMA},
                            {'-', '_', MINUS}, {'.', '>', PERIOD},
                            {'/', '?', SLASH}, {';', ':', SEMICOLON},
                            {'=', '+', EQUAL}, {'[', '{', LEFT_BRACKET},
                            {'\\', '|', BACKSLASH}, {']', '}', RIGHT_BRACKET},
                            {'`', '~', GRAVE}})
        if (cp == static_cast<unsigned>(pair.plain) ||
            cp == static_cast<unsigned>(pair.shifted))
            return chord(pair.key);
    return std::nullopt;
}

}  // namespace hanabi::keybindings
