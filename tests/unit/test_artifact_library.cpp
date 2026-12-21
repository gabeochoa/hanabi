// The Artifacts library's model: one record per artifact, hides honoured,
// and a cached transcript that can't resurrect what the live fold took away.
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/artifact_library.h"

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);       \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

namespace L = hanabi::artifact_library;

static api::Message shown(const char* id, const char* file, const char* mime,
                          std::int64_t at, std::int64_t seq = 0,
                          const char* version = "v1", const char* title = "") {
    api::Message m;
    m.id = std::string("m-") + id + "-" + version;
    m.kind = api::EventKind::Artifact;
    m.created_at = at;
    m.subtitle = *title ? title : file;
    m.artifact_mut().id = id;
    m.artifact_mut().version = version;
    m.artifact_mut().file = file;
    m.artifact_mut().media_type = mime;
    m.artifact_mut().shown_seq = seq;
    m.artifact_mut().size_bytes = 2048;
    return m;
}

static api::Session session(const char* id, const char* title,
                            std::vector<api::Message> messages) {
    api::Session s;
    s.summary.id = id;
    s.summary.title = title;
    s.messages = std::move(messages);
    return s;
}

static std::vector<std::string> ids(const std::vector<L::Entry>& entries) {
    std::vector<std::string> out;
    for (const auto& e : entries) out.push_back(e.ref.id);
    return out;
}

int main() {
    // One record per artifact, the newest showing wins, and a row the
    // transcript hid isn't in the library at all.
    {
        api::Message hidden = shown("gone", "gone.png", "image/png", 30, 9);
        hidden.artifact_mut().hidden = true;
        api::Message stale = shown("gone", "gone.png", "image/png", 10, 3);
        auto entries = L::collect(session(
            "t1", "Pricing",
            {shown("chart", "tiers.png", "image/png", 10, 1, "v1"),
             shown("chart", "tiers.png", "image/png", 50, 8, "v2", "Tier chart"),
             shown("chart", "tiers.png", "image/png", 10, 1, "v1"),
             shown("gone", "gone.png", "image/png", 20, 5), hidden, stale,
             shown("report", "report.md", "text/plain", 40, 7)}));
        CHECK(entries.size() == 2);
        const auto chart =
            std::find_if(entries.begin(), entries.end(),
                         [](const L::Entry& e) { return e.ref.id == "chart"; });
        CHECK(chart != entries.end() && chart->ref.version == "v2" &&
              chart->title == "Tier chart" && chart->at == 50 &&
              chart->conversation == "Pricing");
        // A hide isn't forever when the agent shows it again later.
        entries = L::collect(session(
            "t1", "Pricing",
            {hidden, shown("gone", "gone.png", "image/png", 60, 12, "v2")}));
        CHECK(ids(entries) == std::vector<std::string>{"gone"});
        // An unnamed showing falls back to the file, then to the id.
        api::Message bare = shown("bare", "notes.txt", "text/plain", 1, 1);
        bare.subtitle = "bare";
        CHECK(L::collect(session("t", "T", {bare}))[0].title == "notes.txt");
        bare.artifact_mut().file.clear();
        CHECK(L::collect(session("t", "T", {bare}))[0].title == "bare");
        // Fetch state stays with the transcript row.
        api::Message failed = shown("f", "f.png", "image/png", 1, 1);
        failed.artifact_mut().fetch = api::ArtifactFetch::Unavailable;
        failed.artifact_mut().unavailable_reason = "503";
        const auto kept = L::collect(session("t", "T", {failed}))[0];
        CHECK(kept.ref.fetch == api::ArtifactFetch::Idle &&
              kept.ref.unavailable_reason.empty());
    }

    // Kinds read the filename before a header production coerced.
    {
        const auto kind = [](const char* file, const char* mime) {
            api::ArtifactRef r;
            r.file = file;
            r.media_type = mime;
            return L::kind_of(r);
        };
        CHECK(kind("demo.mp4", "application/octet-stream") == L::Kind::Video);
        CHECK(kind("paper.pdf", "application/octet-stream") == L::Kind::Docs);
        CHECK(kind("report.md", "text/plain") == L::Kind::Docs);
        CHECK(kind("reconcile.py", "text/plain") == L::Kind::Code);
        CHECK(kind("chart.png", "image/png") == L::Kind::Images);
        CHECK(kind("", "image/jpeg") == L::Kind::Images);
        CHECK(kind("bundle.zip", "application/zip") == L::Kind::Other);
        CHECK(kind("note.wav", "audio/wav") == L::Kind::Other);
        CHECK(kind("shadow.db", "application/octet-stream") == L::Kind::Other);
        api::ArtifactRef r;
        r.file = "a/b/tiers.CSV";
        CHECK(L::type_label(r) == "CSV");
        r.file.clear();
        r.media_type = "application/octet-stream";
        CHECK(L::type_label(r).empty());
        r.media_type = "image/png";
        CHECK(L::type_label(r) == "PNG");
    }

    // The merge is a conversation at a time: a cached copy can't bring back
    // an artifact the held transcript no longer shows.
    {
        const auto cached = L::collect(session(
            "t1", "Pricing", {shown("old", "old.png", "image/png", 1, 1)}));
        auto other = L::collect(session(
            "t2", "Watchdog", {shown("log", "log.txt", "text/plain", 2, 1)}));
        std::vector<L::Entry> all = cached;
        all.insert(all.end(), other.begin(), other.end());
        CHECK(ids(L::merge(all, {}, {"t1"})) == std::vector<std::string>{"log"});
        CHECK(ids(L::merge(all, cached, {"t1"})) ==
              std::vector<std::string>({"log", "old"}));
    }

    // Search, chips and every sort, with undated rows last either way.
    {
        std::vector<L::Entry> entries;
        for (const auto& s :
             {session("t1", "Pricing tiers",
                      {shown("chart", "tiers.png", "image/png", 50, 1),
                       shown("table", "tiers.csv", "text/csv", 40, 2),
                       shown("code", "reconcile.py", "text/plain", 0, 3)}),
              session("t2", "Launch",
                      {shown("clip", "demo.mp4", "application/octet-stream", 60, 1),
                       shown("zip", "bundle.zip", "application/zip", 30, 2)})}) {
            auto got = L::collect(s);
            entries.insert(entries.end(), got.begin(), got.end());
        }
        L::Filter f;
        CHECK(ids(L::apply(entries, f)) ==
              std::vector<std::string>({"clip", "chart", "table", "zip", "code"}));
        f.sort = L::Sort::Oldest;
        CHECK(ids(L::apply(entries, f)) ==
              std::vector<std::string>({"zip", "table", "chart", "clip", "code"}));
        f.sort = L::Sort::Name;
        CHECK(ids(L::apply(entries, f)).front() == "zip");
        f.sort = L::Sort::Type;
        CHECK(ids(L::apply(entries, f)) ==
              std::vector<std::string>({"table", "clip", "chart", "code", "zip"}));
        f.sort = L::Sort::Session;
        CHECK(ids(L::apply(entries, f)) ==
              std::vector<std::string>({"clip", "zip", "chart", "table", "code"}));
        f = {};
        f.query = "csv pricing";
        CHECK(ids(L::apply(entries, f)) == std::vector<std::string>{"table"});
        f.query = "TIERS";
        CHECK(L::apply(entries, f).size() == 3);  // the conversation matches too
        f.query = "tiers launch";
        CHECK(L::apply(entries, f).empty());
        f = {};
        f.kinds = {L::Kind::Images, L::Kind::Video};
        CHECK(ids(L::apply(entries, f)) ==
              std::vector<std::string>({"clip", "chart"}));
        f.kinds = {L::Kind::Docs};
        CHECK(ids(L::apply(entries, f)) == std::vector<std::string>{"table"});
    }

    // Stored choices round-trip, and a word nobody knows reads as the
    // default instead of refusing the pane.
    {
        for (L::Sort s : {L::Sort::Newest, L::Sort::Oldest, L::Sort::Name,
                          L::Sort::Type, L::Sort::Session})
            CHECK(L::sort_from(L::sort_key(s)) == s);
        CHECK(L::sort_from("sideways") == L::Sort::Newest);
        CHECK(L::kinds_key({L::Kind::Code, L::Kind::Images}) == "images,code");
        CHECK(L::kinds_from("images,code") ==
              std::set<L::Kind>({L::Kind::Images, L::Kind::Code}));
        CHECK(L::kinds_from("other,nonsense").empty());
        CHECK(L::kinds_from("").empty());
    }

    if (failures == 0) std::printf("artifact library: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
