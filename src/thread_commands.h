#pragma once

// `hanabi thread ...` and `hanabi usage <thread>`, in JSON.
//
// Everything here goes through api::Client, the same interface the
// window uses, so the terminal can't grow a verb the transports don't
// have or a field no server sent. That constraint is most of the
// design:
//
//   * Tokens are one thread's lifetime, because that's the only
//     accounting any transport reports. Nothing attributes tokens to
//     a date, and nothing carries a price or a limit, so there's no
//     date-bounded usage, no cost, and no quota here. `hanabi usage`
//     takes a thread for exactly that reason.
//   * Configuring a thread offers the knobs the options patch carries
//     -- model, effort, fast, the compaction boundary -- and starting
//     one adds what only a create carries, a harness and a node. No
//     working directory or output schema flag exists on the wire, so
//     none exists here either.
//   * Settling stays in the app. It's a record in this Mac's settings
//     store with no server verb behind it, and a second process
//     editing that store while the window holds it would lose
//     whichever write landed first. The command says so rather than
//     archiving under settle's name.
//
// Output is JSON on stdout, always: these commands exist for scripts,
// and a script shouldn't have to pass a flag to be spoken to properly.
// A failure is JSON on stderr. Exit codes carry the part a shell acts
// on without parsing anything -- 0 done, 1 the thread failed, 2 it
// needs a person, 3 the backend said no or couldn't be reached, 64
// the command wasn't understood, 75 a wait ran out of time.

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "../vendor/nlohmann/json.hpp"
#include "api/attachments.h"
#include "api/client.h"
#include "api/pins_wire.h"

namespace hanabi::command {

struct ThreadRun {
    int code = 0;
    std::string out;
    std::string err;
};

// The two things a test needs to own: what stdin holds, and how a wait
// passes its time. Everything else is the client's answer.
struct ThreadIo {
    std::function<std::string()> read_stdin;
    std::function<void(std::chrono::milliseconds)> sleep =
        [](std::chrono::milliseconds ms) { std::this_thread::sleep_for(ms); };
    std::function<std::chrono::steady_clock::time_point()> now =
        [] { return std::chrono::steady_clock::now(); };
};

inline constexpr int kThreadFailed = 1;
inline constexpr int kThreadNeedsInput = 2;
inline constexpr int kBackendFailed = 3;
inline constexpr int kUsageError = 64;
inline constexpr int kWaitTimedOut = 75;

namespace thread_detail {

using nlohmann::json;

inline ThreadRun printed(int code, const json& value) {
    return {code, value.dump(2) + "\n", ""};
}
inline ThreadRun refused(int code, const std::string& why) {
    return {code, "", json{{"error", why}}.dump(2) + "\n"};
}
inline ThreadRun usage(const std::string& why) {
    return refused(kUsageError, why);
}

// One argument pass, shared by every subcommand. Flags that take a
// value accept `--name value` and `--name=value`; `--` ends the flags
// so a prompt can start with a dash. An unknown flag is named rather
// than ignored, because a typo'd `--effrot` that quietly did nothing
// would look exactly like a thread configured the way you asked.
struct Args {
    std::vector<std::string> positional;
    std::vector<std::pair<std::string, std::string>> values;
    std::vector<std::string> switches;
    std::string error;

    [[nodiscard]] bool has(const std::string& name) const {
        for (const auto& s : switches)
            if (s == name) return true;
        return false;
    }
    [[nodiscard]] const std::string* value(const std::string& name) const {
        const std::string* found = nullptr;
        for (const auto& [key, held] : values)
            if (key == name) found = &held;
        return found;
    }
};

inline Args parse(const std::vector<std::string>& args,
                  const std::vector<std::string>& valued,
                  const std::vector<std::string>& switches) {
    Args out;
    bool flags = true;
    const auto known = [](const std::vector<std::string>& names,
                          const std::string& name) {
        for (const auto& held : names)
            if (held == name) return true;
        return false;
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (flags && arg == "--") {
            flags = false;
            continue;
        }
        if (!flags || arg.size() < 3 || arg.rfind("--", 0) != 0) {
            if (flags && arg.size() > 1 && arg[0] == '-' && arg != "-") {
                out.error = "unknown flag " + arg;
                return out;
            }
            out.positional.push_back(arg);
            continue;
        }
        std::string name = arg.substr(2);
        std::string held;
        bool inline_value = false;
        if (const std::size_t eq = name.find('='); eq != std::string::npos) {
            held = name.substr(eq + 1);
            name = name.substr(0, eq);
            inline_value = true;
        }
        if (known(switches, name)) {
            if (inline_value) {
                out.error = "--" + name + " takes no value";
                return out;
            }
            out.switches.push_back(name);
        } else if (known(valued, name)) {
            if (!inline_value) {
                if (i + 1 >= args.size()) {
                    out.error = "--" + name + " needs a value";
                    return out;
                }
                held = args[++i];
            }
            out.values.emplace_back(name, held);
        } else {
            out.error = "unknown flag --" + name;
            return out;
        }
    }
    return out;
}

inline bool whole(const std::string& text, long long* out) {
    if (text.empty()) return false;
    char* end = nullptr;
    const long long parsed = std::strtoll(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') return false;
    *out = parsed;
    return true;
}

// A count flag, or the reason it isn't one.
inline std::string count(const Args& args, const char* name, long long low,
                         long long high, long long* out) {
    const std::string* held = args.value(name);
    if (held == nullptr) return "";
    if (!whole(*held, out) || *out < low || *out > high)
        return "--" + std::string(name) + " takes a whole number from " +
               std::to_string(low) + " to " + std::to_string(high);
    return "";
}

inline std::string joined(const std::vector<std::string>& words,
                          std::size_t from = 0) {
    std::string out;
    for (std::size_t i = from; i < words.size(); ++i) {
        if (!out.empty()) out += ' ';
        out += words[i];
    }
    return out;
}

// The words to send: the rest of the line, or all of stdin. Both at
// once is refused, because guessing which one a person meant sends
// the other one nowhere without saying so.
inline std::string prompt_from(const Args& args, std::size_t from,
                               const ThreadIo& io, std::string* error) {
    const std::string words = joined(args.positional, from);
    if (args.has("stdin")) {
        if (!words.empty()) {
            *error = "give the message on the command line or with "
                     "--stdin, not both";
            return "";
        }
        std::string text = io.read_stdin ? io.read_stdin() : std::string();
        while (!text.empty() &&
               (text.back() == '\n' || text.back() == '\r'))
            text.pop_back();
        if (text.empty()) *error = "stdin held no message";
        return text;
    }
    if (words.empty()) *error = "a message is needed (or --stdin)";
    return words;
}

inline const char* state_word(api::ThreadState state) {
    switch (state) {
        case api::ThreadState::Attention: return "attention";
        case api::ThreadState::Ready: return "ready";
        case api::ThreadState::Running: return "running";
        case api::ThreadState::Parked: return "parked";
        case api::ThreadState::Archived: return "archived";
        case api::ThreadState::Working: return "working";
        case api::ThreadState::Unknown: return "unknown";
    }
    return "unknown";
}

inline json summary_json(const api::SessionSummary& s) {
    json out{{"id", s.id}, {"title", s.title}, {"state", state_word(s.state)}};
    if (!s.status.empty()) out["status"] = s.status;
    if (!s.preview.str().empty()) out["preview"] = s.preview.str();
    if (s.updated_at > 0) out["updated_at"] = s.updated_at;
    if (!s.parent_id.empty()) out["parent_id"] = s.parent_id;
    if (!s.attached_nodes.empty())
        out["attached_nodes"] = s.attached_nodes.nodes();
    return out;
}

inline void put(json& out, const char* name, std::int64_t value) {
    if (value >= 0) out[name] = value;
}

// One thread's lifetime tokens, or null when the backend reported
// none. Absent stays absent field by field: a zero would be a claim,
// and the transport didn't make one. There's no total either, because
// cache reads sit inside the input figure on some servers and beside
// it on others, so a sum would mean different things in different
// places while looking like one number.
inline json tokens_json(const api::ContextUsage& t) {
    if (!t.has_lifetime() && !t.counted()) return nullptr;
    json out{{"scope", "thread lifetime"}};
    put(out, "input", t.input_durable);
    put(out, "output", t.output_durable);
    put(out, "cache_read", t.cache_read_durable);
    put(out, "cache_creation", t.cache_creation_durable);
    json children = json::object();
    put(children, "input", t.children_input);
    put(children, "output", t.children_output);
    if (!children.empty()) out["children"] = children;
    json last = json::object();
    put(last, "input", t.last_call_input);
    put(last, "output", t.last_call_output);
    put(last, "cache_read", t.last_call_cache_read);
    put(last, "cache_creation", t.last_call_cache_creation);
    if (!last.empty()) out["last_call"] = last;
    json context = json::object();
    put(context, "used", t.used_tokens);
    put(context, "budget", t.budget_tokens);
    if (!context.empty()) {
        context["stale"] = t.stale;
        out["context"] = context;
    }
    return out;
}

// What a wait can honestly conclude. A pending question outranks
// everything, because a run can be live and parked on a person at the
// same time. After that the server's own status word decides, and a
// backend that never reports one leaves the outcome unknown rather
// than letting a title that happens to say "done" finish the wait --
// the generic transport guesses a tag from title text, and a guess is
// fine for a sidebar mark and not fine for an exit code.
inline std::string outcome_of(const api::Session& s) {
    if (!s.pending_asks.empty()) return "needs_input";
    const std::string& status = s.summary.status;
    if (status == "failed") return "failed";
    if (status == "blocked" || status == "waiting") return "needs_input";
    if (status == "done") return "done";
    if (s.summary.state == api::ThreadState::Running ||
        s.summary.state == api::ThreadState::Working || status == "active")
        return "running";
    // No status bag, but the journal fallback read a completed last
    // run off the wire. That's the server's record, not a guess, and
    // it's the one idle shape that's actually finished.
    if (status == "idle" && s.summary.tag == api::ThreadTag::Done)
        return "done";
    return "unknown";
}

inline bool settled(const std::string& outcome) {
    return outcome == "done" || outcome == "failed" ||
           outcome == "needs_input";
}

inline json message_json(const api::Message& m) {
    const char* role = m.role == api::Role::User      ? "user"
                       : m.role == api::Role::System  ? "system"
                       : m.role == api::Role::Tool    ? "tool"
                                                       : "assistant";
    json out{{"role", role}, {"text", m.text}};
    if (!m.id.empty()) out["id"] = m.id;
    if (m.created_at > 0) out["created_at"] = m.created_at;
    if (!m.subtitle.empty()) out["tool"] = m.subtitle;
    return out;
}

inline json session_json(const api::Session& s, const std::string& outcome) {
    json out = summary_json(s.summary);
    out["outcome"] = outcome;
    json model = json::object();
    if (!s.model.harness.empty()) model["harness"] = s.model.harness;
    // Only a pin is a request; the client fills the other case with
    // the harness default, which nobody asked for.
    if (s.model.model_pinned) model["requested"] = s.model.requested;
    if (!s.model.serving.empty()) model["serving"] = s.model.serving;
    if (!s.model.requested_effort.empty())
        model["effort"] = s.model.requested_effort;
    if (s.model.fast) model["fast"] = true;
    if (s.model.autocompact_pct > 0)
        model["autocompact_pct"] = s.model.autocompact_pct;
    if (s.model.fallback) model["fallback"] = true;
    if (!model.empty()) out["model"] = model;
    if (!s.attached_nodes.empty()) out["attached_nodes"] = s.attached_nodes;
    out["tokens"] = tokens_json(s.context);
    json asks = json::array();
    for (const auto& ask : s.pending_asks) {
        json one{{"id", ask.id()}, {"message", ask.message}};
        if (!ask.tool.empty()) one["tool"] = ask.tool;
        json questions = json::array();
        for (const auto& q : ask.questions)
            questions.push_back({{"key", q.key}, {"prompt", q.prompt}});
        if (!questions.empty()) one["questions"] = questions;
        asks.push_back(one);
    }
    out["pending_asks"] = asks;
    json messages = json::array();
    for (const auto& m : s.messages) messages.push_back(message_json(m));
    out["messages"] = messages;
    out["has_more_older"] = s.has_more_older;
    return out;
}

inline ThreadRun backend(const std::string& why) {
    return refused(kBackendFailed,
                   why.empty() ? "the backend didn't answer" : why);
}

}  // namespace thread_detail

// The thread commands. `args` starts at the subcommand.
inline ThreadRun run_thread_command(api::Client& client,
                                    const std::vector<std::string>& args,
                                    const ThreadIo& io) {
    using namespace thread_detail;
    if (args.empty())
        return usage("thread needs one of: list, start, send, show, configure");
    const std::string& verb = args[0];
    const std::vector<std::string> rest(args.begin() + 1, args.end());

    if (verb == "settle")
        return refused(kBackendFailed,
                       "settling lives in the app: it's a record on this "
                       "Mac with no server verb behind it, and the window "
                       "holds that store. The command won't archive a "
                       "thread under settle's name.");

    if (verb == "list") {
        const Args parsed = parse(rest, {"limit"}, {});
        if (!parsed.error.empty()) return usage(parsed.error);
        if (!parsed.positional.empty())
            return usage("thread list takes no arguments");
        long long limit = 50;
        if (const std::string why = count(parsed, "limit", 0, 100000, &limit);
            !why.empty())
            return usage(why);
        auto listed = client.list_sessions();
        if (!listed.ok) return backend(listed.error);
        const std::size_t total = listed.value.size();
        if (limit > 0 && listed.value.size() > static_cast<std::size_t>(limit))
            listed.value.resize(static_cast<std::size_t>(limit));
        json threads = json::array();
        for (const auto& s : listed.value) threads.push_back(summary_json(s));
        // The total rides along because a capped list that doesn't say
        // it was capped reads as the whole catalog.
        return printed(0, {{"threads", threads},
                           {"count", threads.size()},
                           {"total", total}});
    }

    if (verb == "start") {
        const Args parsed =
            parse(rest, {"title", "model", "effort", "harness", "node",
                         "autocompact-pct"},
                  {"stdin", "fast"});
        if (!parsed.error.empty()) return usage(parsed.error);
        long long pct = 0;
        if (const std::string why =
                count(parsed, "autocompact-pct", api::pins::kAutocompactMin,
                      api::pins::kAutocompactMax, &pct);
            !why.empty())
            return usage(why);
        std::string error;
        const std::string text = prompt_from(parsed, 0, io, &error);
        if (!error.empty()) return usage(error);
        api::OutgoingMessage message;
        message.local_id = api::attachments::make_local_id();
        message.text = text;
        if (const auto* v = parsed.value("title")) message.title = *v;
        if (const auto* v = parsed.value("node")) message.node_id = *v;
        if (const auto* v = parsed.value("model")) message.launch.model = *v;
        if (const auto* v = parsed.value("effort")) message.launch.effort = *v;
        if (const auto* v = parsed.value("harness"))
            message.launch.harness = *v;
        message.launch.fast = parsed.has("fast");
        message.launch.autocompactPct = static_cast<int>(pct);
        auto created = client.create_with_message(message, api::StreamSink{});
        if (!created.ok) return backend(created.error);
        if (!created.value.created)
            return backend(created.value.create_failure.message);
        json out{{"id", created.value.session_id},
                 {"input_accepted", created.value.input_accepted}};
        if (!created.value.input_accepted) {
            // The thread exists and it doesn't hold the message. Both
            // facts go to stdout together, because the id is the one
            // thing a script can't recover from an error line.
            out["error"] = created.value.input_failure.message;
            return printed(kBackendFailed, out);
        }
        return printed(0, out);
    }

    if (verb == "send") {
        const Args parsed = parse(rest, {"apply"}, {"stdin"});
        if (!parsed.error.empty()) return usage(parsed.error);
        if (parsed.positional.empty())
            return usage("thread send needs a thread id");
        const std::string id = parsed.positional[0];
        std::string error;
        const std::string text = prompt_from(parsed, 1, io, &error);
        if (!error.empty()) return usage(error);
        api::OutgoingMessage message;
        message.local_id = api::attachments::make_local_id();
        message.text = text;
        if (const auto* v = parsed.value("apply")) {
            if (*v != "after_tool_round" && *v != "end_of_turn" &&
                *v != "interrupt")
                return usage("--apply takes after_tool_round, end_of_turn "
                             "or interrupt");
            message.apply = api::apply_from_wire(*v);
        }
        if (client.supports_server_queue()) {
            auto sent = client.send_input(id, message);
            if (!sent.ok) return backend(sent.error);
            json out{{"id", id}, {"accepted", true}};
            if (sent.value > 0) out["input"] = sent.value;
            return printed(0, out);
        }
        if (message.apply != api::Apply::AfterToolRound)
            return backend("this backend holds no queue, so it can't take "
                           "a message at that boundary");
        auto sent = client.send_message(id, message);
        if (!sent.ok) return backend(sent.error);
        json out{{"id", id}, {"accepted", true}};
        if (!sent.value.text.empty()) out["reply"] = message_json(sent.value);
        return printed(0, out);
    }

    if (verb == "configure") {
        const Args parsed = parse(
            rest, {"model", "effort", "autocompact-pct"},
            {"fast", "no-fast", "clear-model", "clear-effort",
             "clear-autocompact", "automatic"});
        if (!parsed.error.empty()) return usage(parsed.error);
        if (parsed.positional.size() != 1)
            return usage("thread configure needs one thread id");
        if (parsed.has("fast") && parsed.has("no-fast"))
            return usage("--fast and --no-fast can't both stand");
        if (parsed.has("automatic") &&
            (parsed.value("model") != nullptr ||
             parsed.value("effort") != nullptr || parsed.has("clear-model") ||
             parsed.has("clear-effort")))
            return usage("--automatic already clears the model and effort "
                         "pins; don't also name them");
        const auto conflict = [&](const char* valued, const char* clear) {
            return parsed.value(valued) != nullptr && parsed.has(clear);
        };
        if (conflict("model", "clear-model") ||
            conflict("effort", "clear-effort") ||
            conflict("autocompact-pct", "clear-autocompact"))
            return usage("a knob can't be set and cleared in one command");
        long long pct = 0;
        if (const std::string why =
                count(parsed, "autocompact-pct", api::pins::kAutocompactMin,
                      api::pins::kAutocompactMax, &pct);
            !why.empty())
            return usage(why);
        api::SessionOptionsPatch patch;
        if (parsed.has("automatic")) patch = api::SessionOptionsPatch::automatic();
        if (const auto* v = parsed.value("model")) {
            patch.model = std::optional<std::string>{*v};
            patch.selection = "manual";
        }
        if (parsed.has("clear-model"))
            patch.model = std::optional<std::string>{};
        if (const auto* v = parsed.value("effort"))
            patch.effort = std::optional<std::string>{*v};
        if (parsed.has("clear-effort"))
            patch.effort = std::optional<std::string>{};
        if (pct > 0)
            patch.autocompact_pct = std::optional<int>{static_cast<int>(pct)};
        if (parsed.has("clear-autocompact"))
            patch.autocompact_pct = std::optional<int>{};
        if (parsed.has("fast")) patch.fast = true;
        if (parsed.has("no-fast")) patch.fast = false;
        if (patch.empty())
            return usage("thread configure needs something to change "
                         "(--model, --effort, --fast, --autocompact-pct, "
                         "or a --clear- flag)");
        if (!client.supports_session_options())
            return backend("this backend can't change a thread's model or "
                           "effort");
        auto echoed =
            client.patch_session_options(parsed.positional[0], patch);
        if (!echoed.ok) return backend(echoed.error);
        // What the server settled on, read off its echo. Printing the
        // request back would confirm a change nobody confirmed.
        json out{{"id", parsed.positional[0]}};
        out["model"] = echoed.value.model.empty()
                           ? json(nullptr)
                           : json(echoed.value.model);
        out["effort"] = echoed.value.effort.empty()
                            ? json(nullptr)
                            : json(echoed.value.effort);
        out["autocompact_pct"] = echoed.value.autocompact_pct > 0
                                     ? json(echoed.value.autocompact_pct)
                                     : json(nullptr);
        return printed(0, out);
    }

    if (verb == "show") {
        const Args parsed =
            parse(rest, {"messages", "timeout", "interval"}, {"wait"});
        if (!parsed.error.empty()) return usage(parsed.error);
        if (parsed.positional.size() != 1)
            return usage("thread show needs one thread id");
        long long messages = 20, timeout = 600, interval = 2;
        for (const auto& [name, low, high, held] :
             std::vector<std::tuple<const char*, long long, long long, long long*>>{
                 {"messages", 1, 1000, &messages},
                 {"timeout", 1, 86400, &timeout},
                 {"interval", 1, 300, &interval}}) {
            if (const std::string why = count(parsed, name, low, high, held);
                !why.empty())
                return usage(why);
        }
        if (!parsed.has("wait") &&
            (parsed.value("timeout") != nullptr ||
             parsed.value("interval") != nullptr))
            return usage("--timeout and --interval belong to --wait");
        const std::string id = parsed.positional[0];
        const auto deadline = io.now() +
                              std::chrono::seconds(timeout);
        for (;;) {
            auto held = client.get_session(id, static_cast<int>(messages));
            if (!held.ok) return backend(held.error);
            const std::string outcome = outcome_of(held.value);
            if (!parsed.has("wait"))
                return printed(0, session_json(held.value, outcome));
            if (settled(outcome)) {
                const int code = outcome == "done"     ? 0
                                 : outcome == "failed" ? kThreadFailed
                                                       : kThreadNeedsInput;
                return printed(code, session_json(held.value, outcome));
            }
            if (io.now() >= deadline) {
                json out = session_json(held.value, outcome);
                out["wait"] = "timed out after " + std::to_string(timeout) +
                              "s; the thread hadn't reported an outcome";
                return printed(kWaitTimedOut, out);
            }
            // Polling the attach is what the transports offer a
            // one-shot process. The interval stays the caller's to
            // raise, because every poll re-attaches.
            io.sleep(std::chrono::seconds(interval));
        }
    }

    return usage("thread doesn't know '" + verb +
                 "'. It knows list, start, send, show and configure.");
}

// `hanabi usage <thread>`: that thread's lifetime tokens, alone.
inline ThreadRun run_usage_command(api::Client& client,
                                   const std::vector<std::string>& args) {
    using namespace thread_detail;
    const Args parsed = parse(args, {}, {});
    if (!parsed.error.empty()) {
        // --since and friends get the real answer, not a spelling
        // complaint: the backend doesn't attribute tokens to dates.
        if (parsed.error.find("--since") != std::string::npos ||
            parsed.error.find("--until") != std::string::npos ||
            parsed.error.find("--days") != std::string::npos ||
            parsed.error.find("--cost") != std::string::npos)
            return usage("tokens come per thread, for its whole lifetime. "
                         "No transport attributes them to a date or carries "
                         "a price, so there's no date range or cost to ask "
                         "for: hanabi usage <thread-id>");
        return usage(parsed.error);
    }
    if (parsed.positional.size() != 1)
        return usage("usage takes one thread id, because tokens are "
                     "reported per thread and for its whole lifetime");
    auto held = client.get_session(parsed.positional[0], 1);
    if (!held.ok) return backend(held.error);
    return printed(0, {{"id", parsed.positional[0]},
                       {"tokens", tokens_json(held.value.context)}});
}

}  // namespace hanabi::command
