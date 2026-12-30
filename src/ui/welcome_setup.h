#pragma once

// What the welcome setup may claim, decided without a window.
//
// The welcome card used to explain the app and set nothing up. It now
// checks the backend and its models, offers the notification kinds, and
// turns capture on with the permissions capture needs. Those are three
// different kinds of fact -- a catalog read, a model menu, and what macOS
// has allowed -- and the card is only worth trusting if it never upgrades
// one into another. Sample data isn't an agent, a backend without a model
// menu hasn't failed, and a permission nobody needs isn't a problem.
//
// This header owns those readings. The pane draws them and owns the
// presses; a unit test can drive every state here without a server, a
// window, or a permission grant.

#include <algorithm>
#include <set>
#include <string>
#include <string_view>

#include "../api/types.h"

namespace hanabi::welcome_setup {

inline constexpr int kSteps = 4;  // backend, notifications, capture, start

inline int clamp_step(int step) { return std::clamp(step, 0, kSteps - 1); }

// How a row reads at a glance. Quiet is a real answer rather than a
// weaker failure: it's what "this doesn't apply here" looks like.
enum class Tone { Ready, Waiting, Attention, Quiet };

struct Row {
    std::string name;
    std::string detail;
    Tone tone = Tone::Quiet;
};

// The backend, as the loader knows it. `answered` means a live catalog
// landed this launch -- rows restored from disk don't count, because a
// saved list beside a dead backend is exactly the case setup has to name.
struct Backend {
    std::string name;  // the reader's name for it, never its host
    bool sample = false;
    bool answered = false;
    int chat_services = 0;  // beside the primary backend, not instead of it
    std::string error;
};

inline Row backend_row(const Backend& b) {
    if (b.sample) {
        if (b.chat_services > 0)
            return {"Backend",
                    "Offline sample data for threads, with " +
                        std::to_string(b.chat_services) +
                        (b.chat_services == 1 ? " chat service" : " chat services") +
                        " in the sidebar.",
                    Tone::Quiet};
        return {"Backend", "Offline sample data. No agent is connected.",
                Tone::Quiet};
    }
    const std::string who = b.name.empty() ? "The backend" : b.name;
    if (b.answered)
        return {"Backend", who + " answered, and its conversations are loaded.",
                Tone::Ready};
    if (!b.error.empty())
        return {"Backend", who + " didn't answer. " + b.error, Tone::Attention};
    return {"Backend", "Asking " + who + " for its conversations\xe2\x80\xa6",
            Tone::Waiting};
}

// The models that backend offers. `listed` is false for a backend with no
// model menu at all, which is a property of the transport rather than a
// failure to report. `chosen` is the model key the reader pinned for new
// threads, or "default" when they haven't: a choice this backend doesn't
// offer is worth catching here, where there's still a button beside it,
// rather than at the first create.
struct Models {
    bool sample = false;
    bool listed = false;
    bool loaded = false;
    std::string error;
    std::string chosen = "default";
    const api::ModelMenu* menu = nullptr;
};

inline Row model_row(const Models& m) {
    if (m.sample)
        return {"Models",
                "Sample threads have no models to check. A chat service "
                "carries its own.",
                Tone::Quiet};
    if (!m.listed)
        return {"Models",
                "This backend doesn't list its models, so threads use its own "
                "default.",
                Tone::Quiet};
    if (!m.loaded || m.menu == nullptr) {
        if (!m.error.empty())
            return {"Models", "Couldn't read the model list. " + m.error,
                    Tone::Attention};
        return {"Models", "Checking which models the backend offers\xe2\x80\xa6",
                Tone::Waiting};
    }
    // One model served by two harnesses is one choice, so keys are what
    // gets counted. A harness the menu doesn't offer contributes nothing.
    std::set<std::string> keys;
    std::string serverDefault, chosenName;
    const bool pinned = !m.chosen.empty() && m.chosen != "default";
    for (const api::ModelMenuHarness& h : m.menu->harnesses) {
        if (!h.offered) continue;
        for (const api::ModelMenuEntry& e : h.models) {
            keys.insert(e.key);
            const std::string& shown = e.name.empty() ? e.key : e.name;
            if (e.is_default && serverDefault.empty()) serverDefault = shown;
            if (pinned && e.key == m.chosen) chosenName = shown;
        }
    }
    if (keys.empty())
        return {"Models", "The backend answered with no models to offer.",
                Tone::Attention};
    if (pinned && chosenName.empty())
        return {"Models",
                "Your chosen model isn't offered here. New threads would ask "
                "for " + m.chosen + ".",
                Tone::Attention};
    std::string detail = std::to_string(keys.size()) +
                         (keys.size() == 1 ? " model available"
                                           : " models available");
    if (!chosenName.empty()) detail += "  \xc2\xb7  your choice: " + chosenName;
    else if (!serverDefault.empty()) detail += "  \xc2\xb7  default: " + serverDefault;
    // A refresh that failed leaves the last good menu standing. Saying
    // only the count would present an old answer as a fresh one.
    if (!m.error.empty())
        return {"Models", detail + ". The last check didn't get through.",
                Tone::Attention};
    return {"Models", detail + ".", Tone::Ready};
}

// What macOS has allowed, in native_extras.h's numbering: 0 unknown,
// 1 allowed, 2 not allowed, 3 not asked yet, 4 this copy can't hold a
// grant. Neither probe asks, so drawing setup never spends a prompt.
inline Row notification_row(bool on, int state) {
    if (!on)
        return {"macOS notifications", "Off in Hanabi, so macOS isn't asked.",
                Tone::Quiet};
    switch (state) {
        case 1:
            return {"macOS notifications", "Allowed. Banners can reach you.",
                    Tone::Ready};
        case 2:
            return {"macOS notifications",
                    "Off in macOS. The choices below still decide what Hanabi "
                    "would send.",
                    Tone::Attention};
        case 3:
            return {"macOS notifications",
                    "macOS hasn't answered yet. Nothing here depends on it.",
                    Tone::Waiting};
        case 4:
            return {"macOS notifications",
                    "This build can't receive notifications. The choices below "
                    "still save.",
                    Tone::Quiet};
        default:
            return {"macOS notifications", "Couldn't check what macOS allows.",
                    Tone::Attention};
    }
}

inline Row capture_permission_row(std::string_view name, int state,
                                  std::string_view why) {
    const std::string who(name);
    switch (state) {
        case 1: return {who, "Allowed. " + std::string(why), Tone::Ready};
        case 3:
            return {who, "Not asked yet. " + std::string(why), Tone::Waiting};
        case 4:
            return {who, "Unavailable in this build.", Tone::Quiet};
        case 2:
            return {who, "Not allowed. " + std::string(why), Tone::Attention};
        default:
            return {who, "Couldn't check what macOS allows.", Tone::Attention};
    }
}

// Accessibility is only capture's business while app text is on. A card
// that flags it either way teaches the reader to ignore the flags.
inline Row app_text_row(bool on, int state) {
    if (!on)
        return {"Accessibility",
                "App text is off, so Hanabi won't ask for it.", Tone::Quiet};
    return capture_permission_row("Accessibility", state,
                                  "It lets a capture read the window's text.");
}

inline Row screen_row(bool captureOn, int state) {
    if (!captureOn && state != 1)
        return {"Screen Recording",
                "Capture is off. Turning it on is what makes this worth "
                "granting.",
                Tone::Quiet};
    return capture_permission_row("Screen Recording", state,
                                  "It lets the shortcut photograph the "
                                  "window in front.");
}

// The last step doesn't turn a choice into a working feature. A banner
// kind under a denied grant and a shortcut without Screen Recording are
// both things the reader chose that macOS still won't do.
inline Row notification_summary(int kinds, int state) {
    if (kinds == 0)
        return {"Notifications", "Quiet. Hanabi won't banner you about a run.",
                Tone::Quiet};
    const std::string chosen =
        std::to_string(kinds) + (kinds == 1 ? " moment chosen" : " moments chosen");
    if (state == 2)
        return {"Notifications", chosen + ", but macOS notifications are off.",
                Tone::Attention};
    if (state == 4)
        return {"Notifications", chosen + ". This build can't receive them.",
                Tone::Quiet};
    return {"Notifications", chosen + ".", Tone::Ready};
}

inline Row capture_summary(bool on, bool textOn, int screen, int access,
                           std::string_view chord) {
    if (!on)
        return {"Screenshot capture",
                "Off. Settings \xe2\x86\x92 Shortcuts can turn it on later.",
                Tone::Quiet};
    if (screen != 1)
        return {"Screenshot capture",
                std::string(chord) + " is on, but Screen Recording isn't allowed.",
                Tone::Attention};
    if (textOn && access != 1)
        return {"Screenshot capture",
                std::string(chord) + " works. App text still needs Accessibility.",
                Tone::Attention};
    return {"Screenshot capture",
            std::string(chord) + (textOn ? ", with the window's text."
                                         : ", pictures only."),
            Tone::Ready};
}

// "Start without an agent" is on every step, including the ones where
// something is broken, because a setup you can't leave is a setup that
// can strand you. It only moves you to sample data when no backend has
// answered this launch. One that answered stays selected -- skipping
// setup isn't a reason to disconnect work somebody already has.
inline bool start_without_needs_sample(const Backend& b) {
    return !b.sample && !b.answered;
}

}  // namespace hanabi::welcome_setup
