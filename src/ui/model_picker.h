#pragma once

// The reader's curation of a model menu somebody else serves.
//
// A provider here is whoever owns a list: a harness in the deployment's
// `models` reply, or a configured chat provider. The same model key under
// two providers is two choices, because picking it also picks the runtime
// that serves it, so favourites and hidden models are kept per provider
// and never leak across one.
//
// Hiding doesn't delete a favourite. The model leaves every ordinary list,
// and unhiding it brings the star back where it was, which is what makes
// hiding safe to try. Search still finds a hidden model, labelled as
// hidden, or there would be no way back except a settings file.
//
// Order is deliberately modest: favourites keep the order they were
// starred in, everything else keeps the provider's own order. The server
// knows which of its models matter more than a drag handle would.

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::model_picker {

struct ProviderPreferences {
    std::vector<std::string> favourites;  // in the order they were starred
    std::vector<std::string> hidden;
    bool operator==(const ProviderPreferences&) const = default;
};

using Preferences = std::map<std::string, ProviderPreferences>;

inline bool holds(const std::vector<std::string>& list, std::string_view id) {
    return std::find(list.begin(), list.end(), id) != list.end();
}

inline const ProviderPreferences* for_provider(const Preferences& prefs,
                                               std::string_view provider) {
    const auto at = prefs.find(std::string(provider));
    return at == prefs.end() ? nullptr : &at->second;
}
inline bool is_favourite(const Preferences& prefs, std::string_view provider,
                         std::string_view id) {
    const auto* p = for_provider(prefs, provider);
    return p != nullptr && holds(p->favourites, id);
}
inline bool is_hidden(const Preferences& prefs, std::string_view provider,
                      std::string_view id) {
    const auto* p = for_provider(prefs, provider);
    return p != nullptr && holds(p->hidden, id);
}

inline void toggle(std::vector<std::string>& list, const std::string& id) {
    const auto at = std::find(list.begin(), list.end(), id);
    if (at == list.end()) list.push_back(id);
    else list.erase(at);
}
inline void tidy(Preferences& prefs, const std::string& provider) {
    const auto at = prefs.find(provider);
    if (at != prefs.end() && at->second.favourites.empty() &&
        at->second.hidden.empty())
        prefs.erase(at);
}
inline void toggle_favourite(Preferences& prefs, const std::string& provider,
                             const std::string& id) {
    toggle(prefs[provider].favourites, id);
    tidy(prefs, provider);
}
inline void toggle_hidden(Preferences& prefs, const std::string& provider,
                          const std::string& id) {
    toggle(prefs[provider].hidden, id);
    tidy(prefs, provider);
}

struct Candidate {
    std::string provider;       // the preferences key, e.g. a harness token
    std::string provider_name;  // what the heading says
    std::string id;
    std::string name;
    bool server_default = false;
};

struct Row {
    Candidate model;
    bool favourite = false;
    bool hidden = false;
    int jump = 0;  // 1..9 when a digit chord reaches it, else 0
};

struct Section {
    std::string title;
    std::vector<Row> rows;
};

inline std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

// Every word of the query has to appear somewhere in the model's name, its
// key, or its provider, so "bramble fast" and "journal bramble" both work
// and a word that matches nothing empties the list instead of being ignored.
inline bool matches(std::string_view query, const Candidate& model) {
    const std::string hay = lowered(model.name + " " + model.id + " " +
                                    model.provider_name + " " + model.provider);
    const std::string want = lowered(query);
    std::size_t at = 0;
    while (at < want.size()) {
        while (at < want.size() && want[at] == ' ') ++at;
        if (at == want.size()) break;
        std::size_t end = want.find(' ', at);
        if (end == std::string::npos) end = want.size();
        if (hay.find(want.substr(at, end - at)) == std::string::npos)
            return false;
        at = end;
    }
    return true;
}

inline Row row_for(const Candidate& model, const Preferences& prefs) {
    return {model, is_favourite(prefs, model.provider, model.id),
            is_hidden(prefs, model.provider, model.id), 0};
}

// The pinned rows for the picker's top page: every provider's favourites in
// the order the candidates introduce the providers, each provider's own in
// starred order. A model the menu no longer serves, or one since hidden,
// simply isn't here; its preference stays stored in case it comes back.
inline std::vector<Row> favourites(const std::vector<Candidate>& candidates,
                                   const Preferences& prefs) {
    std::vector<Row> out;
    std::vector<std::string> providers;
    for (const auto& c : candidates)
        if (!holds(providers, c.provider)) providers.push_back(c.provider);
    for (const auto& provider : providers) {
        const auto* p = for_provider(prefs, provider);
        if (p == nullptr) continue;
        for (const auto& id : p->favourites)
            for (const auto& c : candidates)
                if (c.provider == provider && c.id == id &&
                    !is_hidden(prefs, provider, id))
                    out.push_back(row_for(c, prefs));
    }
    return out;
}

struct Results {
    std::vector<Section> sections;
    std::size_t left_out = 0;  // matches past the cap, said rather than hidden
};

// What a query (or a provider filter with no query) shows: one section per
// provider with its favourites first, then the hidden matches in a section
// of their own. Digit jumps number the actionable rows in the order they
// are drawn and stop at nine, so a hint on screen is always a chord that
// works. The cap counts drawn rows, hidden ones included.
inline Results search(const std::vector<Candidate>& candidates,
                      const Preferences& prefs, std::string_view query,
                      std::string_view provider_filter, std::size_t cap) {
    std::vector<Row> matched;
    for (const auto& c : candidates) {
        if (!provider_filter.empty() && c.provider != provider_filter) continue;
        if (matches(query, c)) matched.push_back(row_for(c, prefs));
    }
    Results out;
    std::size_t drawn = 0;
    int jump = 1;
    const auto take = [&](Section& section, Row row, bool actionable) {
        if (drawn >= cap) {
            ++out.left_out;
            return;
        }
        ++drawn;
        if (actionable && jump <= 9) row.jump = jump++;
        section.rows.push_back(std::move(row));
    };
    std::vector<std::string> providers;
    for (const auto& r : matched)
        if (!r.hidden && !holds(providers, r.model.provider))
            providers.push_back(r.model.provider);
    for (const auto& provider : providers) {
        Section section;
        for (const auto& r : matched)
            if (r.model.provider == provider) section.title = r.model.provider_name;
        // Favourites in starred order, then the provider's own order.
        const auto* p = for_provider(prefs, provider);
        if (p != nullptr)
            for (const auto& id : p->favourites)
                for (const auto& r : matched)
                    if (!r.hidden && r.model.provider == provider && r.model.id == id)
                        take(section, r, true);
        for (const auto& r : matched)
            if (!r.hidden && !r.favourite && r.model.provider == provider)
                take(section, r, true);
        if (!section.rows.empty()) out.sections.push_back(std::move(section));
    }
    Section hidden{"Hidden", {}};
    for (const auto& r : matched)
        if (r.hidden) take(hidden, r, false);
    if (!hidden.rows.empty()) out.sections.push_back(std::move(hidden));
    return out;
}

// One press of a provider chord. The cycle includes "every provider" (the
// empty filter) as a stop, so the same chord that narrowed the picker also
// widens it again and nobody has to find a clear button.
inline std::string step_provider(const std::vector<std::string>& providers,
                                 std::string_view current, int delta) {
    if (providers.empty() || delta == 0) return std::string(current);
    std::vector<std::string> stops{""};
    stops.insert(stops.end(), providers.begin(), providers.end());
    int at = 0;
    for (int i = 0; i < static_cast<int>(stops.size()); ++i)
        if (stops[static_cast<std::size_t>(i)] == current) at = i;
    const int n = static_cast<int>(stops.size());
    return stops[static_cast<std::size_t>(((at + delta) % n + n) % n)];
}

}  // namespace hanabi::model_picker
