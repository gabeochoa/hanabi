// The catalog boards' derivations: what each board may show, what it must
// suppress, and the clocks it isn't allowed to invent.
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/catalog_boards.h"

static int failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);       \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

namespace B = hanabi::boards;
using api::ThreadState;
using api::ThreadTag;

static api::SessionSummary row(const char* id, ThreadState state, ThreadTag tag,
                               std::int64_t at = 0) {
    api::SessionSummary s;
    s.id = id;
    s.title = id;
    s.state = state;
    s.tag = tag;
    s.updated_at = at;
    return s;
}

static std::vector<std::string> ids(const std::vector<B::Stop>& stops) {
    std::vector<std::string> out;
    for (const auto& s : stops) out.push_back(s.row->id);
    return out;
}

int main() {
    // Catch Up: wants you first, longest-waiting first, then unseen finishes.
    {
        std::vector<api::SessionSummary> roots = {
            row("done-new", ThreadState::Ready, ThreadTag::Done, 900),
            row("blocked-new", ThreadState::Attention, ThreadTag::Blocked, 800),
            row("failed-old", ThreadState::Attention, ThreadTag::Failed, 100),
            row("waiting", ThreadState::Attention, ThreadTag::Waiting, 400),
            row("done-seen", ThreadState::Ready, ThreadTag::Done, 50),
            row("running", ThreadState::Running, ThreadTag::None, 950),
            row("done-old", ThreadState::Ready, ThreadTag::Done, 200),
        };
        B::Options o;
        o.unseen = {"done-new", "done-old"};
        const auto queue = B::catch_up_queue(roots, {}, o);
        CHECK(ids(queue) == std::vector<std::string>({"failed-old", "waiting",
                                                      "blocked-new", "done-old",
                                                      "done-new"}));
        CHECK(queue[0].reason == "Failed");
        CHECK(queue[1].reason == "Waiting on you");
        CHECK(queue[3].reason == "Finished" && queue[3].pile == 1);
    }

    // The badge's suppressions, every one of them, and a parked question
    // outranking a catalog that still says the run is working.
    {
        auto muted = row("muted", ThreadState::Attention, ThreadTag::Blocked, 1);
        muted.muted = true;
        auto archived = row("archived", ThreadState::Attention, ThreadTag::Blocked, 2);
        archived.server_archived_at_ms = 5;
        auto hidden = row("hidden", ThreadState::Attention, ThreadTag::Blocked, 3);
        hidden.hidden = true;
        auto child = row("child", ThreadState::Attention, ThreadTag::Blocked, 4);
        child.parent_id = "p";
        std::vector<api::SessionSummary> roots = {
            muted, archived, hidden,
            row("snoozed", ThreadState::Attention, ThreadTag::Blocked, 5),
            row("handled", ThreadState::Attention, ThreadTag::Blocked, 6),
            row("asking", ThreadState::Running, ThreadTag::None, 7),
        };
        B::Options o;
        o.snoozed = {"snoozed"};
        o.handled = {"handled"};
        o.asking = {"asking"};
        o.visibility.showHidden = true;  // looking at the machinery isn't a walk
        const std::vector<api::SessionSummary> kids = {child};
        auto queue = B::catch_up_queue(roots, kids, o);
        CHECK(ids(queue) == std::vector<std::string>({"asking"}));
        CHECK(queue[0].reason == "Waiting for your answer");
        o.subagents_silenced = false;
        queue = B::catch_up_queue(roots, kids, o);
        CHECK(ids(queue) == std::vector<std::string>({"child", "asking"}));
    }

    // The walk: reading advances on its own, Next skips, Back returns, the
    // counter keeps what was read, and the end is an end.
    {
        std::vector<api::SessionSummary> roots;
        for (int i = 0; i < 3; ++i)
            roots.push_back(row(("s" + std::to_string(i)).c_str(),
                                ThreadState::Attention, ThreadTag::Blocked,
                                100 + i));
        const auto queue = B::catch_up_queue(roots, {}, B::Options{});
        B::Walk walk;
        auto owed = walk.owed(queue);
        walk.reconcile(owed);
        CHECK(walk.stop(owed)->row->id == "s0");
        CHECK(walk.counter(owed) == "1 of 3");
        CHECK(walk.read_current(owed) == "s0");
        owed = walk.owed(queue);
        walk.reconcile(owed);
        CHECK(walk.stop(owed)->row->id == "s1");  // no Next pressed
        CHECK(walk.counter(owed) == "2 of 3");
        walk.next(owed);
        CHECK(walk.stop(owed)->row->id == "s2");
        walk.back(owed);
        CHECK(walk.stop(owed)->row->id == "s1");
        walk.next(owed);
        walk.next(owed);
        CHECK(walk.at_end(owed));
        walk.next(owed);
        CHECK(walk.at_end(owed));  // no wrap
        walk.back(owed);
        CHECK(walk.stop(owed)->row->id == "s2");

        // An arrival ahead of the current stop doesn't swap the card.
        roots.insert(roots.begin(),
                     row("new", ThreadState::Attention, ThreadTag::Failed, 1));
        const auto moved = B::catch_up_queue(roots, {}, B::Options{});
        owed = walk.owed(moved);
        walk.reconcile(owed);
        CHECK(walk.stop(owed)->row->id == "s2");
    }

    // Live Agents: needs you first, a question is the only Answer, and a
    // dead or finished thread isn't live. The clock never claims a start.
    {
        std::vector<api::SessionSummary> roots = {
            row("run-old", ThreadState::Running, ThreadTag::None, 100),
            row("run-new", ThreadState::Running, ThreadTag::None, 900),
            row("blocked", ThreadState::Attention, ThreadTag::Blocked, 500),
            row("asking", ThreadState::Running, ThreadTag::None, 200),
            row("failed", ThreadState::Attention, ThreadTag::Failed, 950),
            row("done", ThreadState::Ready, ThreadTag::Done, 960),
            row("testimony", ThreadState::Working, ThreadTag::None, 970),
        };
        B::Options o;
        o.asking = {"asking"};
        const auto live = B::live_agents(roots, {}, o);
        std::vector<std::string> got;
        for (const auto& r : live) got.push_back(r.row->id);
        CHECK(got == std::vector<std::string>(
                         {"asking", "blocked", "run-new", "run-old"}));
        CHECK(live[0].needs_you && live[0].asking);
        CHECK(live[1].needs_you && !live[1].asking);
        CHECK(B::active_ago(1000, 46000) == "active 45s ago");
        CHECK(B::active_ago(0, 46000).empty());
        CHECK(B::active_ago(50000, 46000) == "active now");
    }

    // Spaces: the list's order, the filing index's chats, and silence where
    // the list said nothing about who can see one.
    {
        api::spaces::Space a;
        a.id = "111";
        a.name = "Club";
        a.pinned = true;
        a.myRole = "ADMIN";
        a.visibility = "PRIVATE";
        api::spaces::Space b;
        b.id = "222";
        b.name = "Infra";
        b.myRole = "SOMETHING_NEW";
        auto one = row("one", ThreadState::Running, ThreadTag::None, 100);
        one.space_group = "space:111";
        auto two = row("two", ThreadState::Running, ThreadTag::None, 900);
        two.space_group = "space:111";
        auto gone = row("gone", ThreadState::Running, ThreadTag::None, 950);
        gone.space_group = "space:111";
        gone.server_archived_at_ms = 1;
        auto elsewhere = row("elsewhere", ThreadState::Running, ThreadTag::None, 990);
        elsewhere.space_group = "space:999";
        const std::vector<api::spaces::Space> spaces = {a, b};
        const std::vector<api::SessionSummary> filed = {one, two, gone, elsewhere};
        const auto cards =
            B::space_cards(spaces, filed, B::Options{});
        CHECK(cards.size() == 2);
        CHECK(cards[0].chats.size() == 2 && cards[0].chats[0]->id == "two");
        CHECK(cards[1].chats.empty());
        CHECK(B::space_role(a) == "Admin" && B::space_role(b).empty());
        CHECK(B::space_visibility(a) == "Private" && B::space_visibility(b).empty());
        CHECK(B::chat_count(1) == "1 chat" && B::chat_count(3) == "3 chats");
    }

    // Nodes: compute, then an attachment the roster doesn't name, then the
    // rest. One thread on two boxes holds both, once each.
    {
        std::vector<api::NodeInfo> roster = {
            {"laptop", "macos", "managed_laptop", 9},
            {"box-1", "linux", "container", 8},
            {"linux-box", "linux", "linux_server", 7},
        };
        auto one = row("one", ThreadState::Running, ThreadTag::None, 100);
        one.attached_nodes = {"box-1", "quiet-box", "box-1"};
        auto two = row("two", ThreadState::Running, ThreadTag::None, 900);
        two.attached_nodes = {"box-1"};
        const std::vector<api::SessionSummary> holders = {one, two};
        const auto nodes = B::node_allocation(roster, holders, {});
        std::vector<std::string> got;
        for (const auto& n : nodes) got.push_back(n.id);
        CHECK(got == std::vector<std::string>({"box-1", "linux-box", "quiet-box", "laptop"}));
        CHECK(nodes[0].holders.size() == 2 && nodes[0].holders[0]->id == "two");
        CHECK(nodes[2].node == nullptr && nodes[2].holders.size() == 1);
        CHECK(nodes[1].holders.empty());  // announcing, holding nothing
    }

    // The roster walks the whole subtree, decides Failed first off the state
    // word, survives a cycle in the parent links, and keeps a blocked lane
    // out of Finished.
    {
        auto kid = [](const char* id, const char* parent, ThreadState state,
                      ThreadTag tag, const char* word, std::int64_t at) {
            auto s = row(id, state, tag, at);
            s.parent_id = parent;
            s.status = word;
            return s;
        };
        std::vector<api::SessionSummary> children = {
            kid("a", "p", ThreadState::Ready, ThreadTag::Done, "done", 100),
            kid("b", "a", ThreadState::Running, ThreadTag::None, "working", 900),
            kid("c", "b", ThreadState::Attention, ThreadTag::Blocked, "blocked", 800),
            kid("dead", "p", ThreadState::Attention, ThreadTag::Waiting, "failed", 700),
            kid("loop", "c", ThreadState::Running, ThreadTag::None, "working", 600),
            kid("p", "loop", ThreadState::Running, ThreadTag::None, "working", 990),
            kid("other", "someone-else", ThreadState::Running, ThreadTag::None,
                "working", 995),
        };
        const auto roster = B::subagent_roster("p", {}, children, B::Options{});
        CHECK(roster.total() == 5);
        CHECK(roster.failed.size() == 1 && roster.failed[0].row->id == "dead");
        CHECK(B::status_words(*roster.failed[0].row, B::Options{}) == "Failed");
        CHECK(roster.finished.size() == 1 && roster.finished[0].row->id == "a");
        std::vector<std::string> working;
        for (const auto& e : roster.working)
            working.push_back(e.row->id + ":" + std::to_string(e.depth));
        CHECK(working == std::vector<std::string>({"b:2", "c:3", "loop:4"}));
        CHECK(B::subagent_roster("nobody", {}, children, B::Options{}).total() == 0);

        // The archived half arrives as extra rows for one subtree, and
        // the walk goes through them: live work three spawns down
        // doesn't vanish because its parent was archived.
        auto old = kid("old", "p", ThreadState::Archived, ThreadTag::Done,
                       "done", 500);
        old.server_archived_at_ms = 5000;
        const std::vector<api::SessionSummary> live{
            kid("deep", "old", ThreadState::Running, ThreadTag::None,
                "working", 900),
        };
        const std::vector<const api::SessionSummary*> extra{&old};
        const auto through =
            B::subagent_roster("p", {}, live, B::Options{}, extra);
        CHECK(through.total() == 1);
        CHECK(through.working.size() == 1 &&
              through.working[0].row->id == "deep" &&
              through.working[0].depth == 2);
        CHECK(B::subagent_roster("p", {}, live, B::Options{}).total() == 0);
    }

    if (failures == 0) std::printf("catalog boards: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
