#pragma once

// The facts a cold launch needs when no catalog ever arrived.
//
// A backend that was refused before a client existed and a backend whose
// first list timed out look different to the code, but they leave the
// reader in the same place: no rows, one error, and a Try again whose
// meaning depends on which of the two happened. This file holds the
// state and the words both paths share, with no window or socket near
// it, so the unit test can hold the claims to account. The retry itself
// lives with the backend switch, because only that code may replace a
// client.

#include <filesystem>
#include <string>

namespace api::startup_recovery {

struct State {
    // Startup tries that have failed since the last catalog landed.
    // The loader counts a list that didn't get through; the backend switch
    // counts a configuration that is still refused after a retry.
    int failed_tries = 0;
    bool retry_requested = false;
    bool defaults_requested = false;
    // This launch named a Butterfly outright. The bundled helper is
    // the soft case in butterfly_client.cpp and never lands here: a
    // helper nobody asked for that won't start still lets the local
    // file, or the ordinary defaults, open the window.
    bool butterfly_named = false;
    // The endpoint this launch named outright, if it named one. A
    // retry has to honour it rather than quietly choosing something
    // else, because the file may have grown that endpoint since.
    std::string endpoint_override;
    // Offline sample data borrowed from the recovery card. Nothing
    // about the choice is remembered, and the layout on disk isn't
    // written while it stands, so the next launch finds the reader's
    // tabs and endpoint where a working morning left them.
    bool borrowed_defaults = false;
    std::string log_directory;
    bool log_directory_exists = false;

    void note_failure() {
        ++failed_tries;
        std::error_code ec;
        log_directory_exists =
            !log_directory.empty() &&
            std::filesystem::is_directory(log_directory, ec);
    }
};

// Where the launch scripts and the bundled helper put their output.
// The client writes no log of its own there, which is exactly why the
// card says when nothing has been written yet rather than pointing at
// a folder as though it held an answer.
inline std::string log_directory_for(const std::string& home) {
    if (home.empty()) return {};
    return (std::filesystem::path(home) / ".local/state/hanabi").string();
}

// A path as a person reads it on a card somebody may screenshot: their
// own home is `~`, and a path outside it stays whole because shortening
// it would name a different place.
inline std::string display_path(const std::string& path,
                                const std::string& home) {
    if (home.empty() || path.empty()) return path;
    if (path == home) return "~";
    if (path.size() > home.size() && path.compare(0, home.size(), home) == 0 &&
        path[home.size()] == '/')
        return "~" + path.substr(home.size());
    return path;
}

// What trying again will do, and what already happened. A client that
// polls on its own says so; one that doesn't must not leave the reader
// waiting for a retry nobody scheduled.
inline std::string retry_line(int failed_tries, bool trying,
                              bool polls_on_its_own) {
    if (trying)
        return failed_tries <= 0
                   ? "Trying now."
                   : "Trying again now, after " +
                         std::to_string(failed_tries) +
                         (failed_tries == 1 ? " try" : " tries") +
                         " that didn't get through.";
    std::string out =
        failed_tries <= 1
            ? "One try didn't get through."
            : std::to_string(failed_tries) + " tries didn't get through.";
    out += polls_on_its_own
               ? " Hanabi will also ask again on its own."
               : " Hanabi won't keep asking on its own here.";
    return out;
}

// Sample data is a way out only when the reader isn't already on it.
// Offering the mock to a mock launch would be a button that changes
// nothing and calls it recovery.
inline bool offers_defaults(const std::string& endpoint_id,
                            const std::string& backend_label) {
    return endpoint_id != "mock" && backend_label != "mock";
}

// The details a bug report actually needs, and nothing else. The error
// is the one already on the card, in the words the transport or the
// parser chose; those words carry no credential and no configured
// value beyond an address or a path the reader named themselves.
inline std::string diagnostics(const std::string& version,
                               const std::string& log_directory,
                               const std::string& retry,
                               const std::string& error) {
    std::string out = "Hanabi " + version + "\n";
    out += "Logs: " +
           (log_directory.empty() ? std::string("no home directory")
                                  : log_directory) +
           "\n";
    out += "Startup: " + retry + "\n";
    out += "Error: " + error + "\n";
    return out;
}

}  // namespace api::startup_recovery
