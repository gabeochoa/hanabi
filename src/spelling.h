#pragma once

// Spelling for the fields this app draws itself.
//
// A native text field gets the system's spelling for free; the composer
// is a text area this app renders, so it got none at all -- no
// suggestions, no way to teach the dictionary a name, and no sign that
// macOS had an opinion. This seam asks the same spell checker the
// native fields use, and it asks without naming a language: the
// checker reads the languages the person chose in System Settings,
// identifies which one a draft is in when they've left that on, and
// answers in it. A French draft gets French suggestions because the
// system says so, not because this app kept a list.
//
// The check runs when a context menu opens, never per frame and never
// per keystroke. Nothing here underlines anything: suggestions on
// request are the whole feature, and a composer that squiggles code,
// paths and people's names while they type is a different decision.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::spelling {

// One misspelled word, in byte offsets into the draft it was found in.
// `language` is the system's own name for what it read the word as
// ("en", "fr"), empty when it couldn't tell; the suggestions are the
// checker's, in its order, at most five, and empty when it has none.
struct Word {
    std::size_t start = 0;
    std::size_t end = 0;
    std::string language;
    std::vector<std::string> suggestions;
};

// The misspelled word at a byte offset, or nothing when the word there
// is spelled fine, isn't a word, or there's no checker to ask. A caret
// right after a word counts as being on it, because that's where the
// caret is when somebody finishes typing one.
std::optional<Word> misspelled_at(std::string_view text, std::size_t offset);

// Ignore a word for this run of the app, the way the native menu's
// Ignore Spelling does for a document. Learning is the durable one: it
// writes to the person's own dictionary, so every app stops flagging
// the word, and only a menu pick ever calls it.
void ignore(std::string_view word);
void learn(std::string_view word);

}  // namespace hanabi::spelling
