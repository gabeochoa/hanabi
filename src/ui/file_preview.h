#pragma once

// The kinds a file preview learned after the artifact viewer: a Mermaid
// diagram read as nodes and edges, a font read out of its own tables, and
// the visible words of an HTML page, kept so Find can count what a reader
// sees rather than the markup around it.
//
// Everything here is bounded and pure. The diagram parser covers the two
// Mermaid families people actually put in a repository -- flowcharts and
// sequence diagrams -- and says no to the rest, because a Gantt chart drawn
// as boxes and arrows would be a lie with good manners. Its source stays
// reachable either way. The font reader takes sfnt (TrueType, OpenType and
// the first face of a collection); WOFF isn't decompressed here, so it
// isn't claimed. Nothing in this file runs a script, follows a link or
// touches the disk.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::file_preview {

inline constexpr std::size_t kDiagramNodeCap = 80;
inline constexpr std::size_t kDiagramEdgeCap = 160;
inline constexpr std::size_t kHtmlPreviewCap = 4u * 1024u * 1024u;
inline constexpr std::size_t kHtmlTextCap = 1024u * 1024u;

enum class DiagramKind { Flowchart, Sequence };
enum class Shape { Box, Round, Diamond, Circle, Flag };

struct Node {
    std::string id;
    std::string label;
    Shape shape = Shape::Box;
    int level = 0;   // longest path from a source, for the layout
    int lane = 0;    // place inside that level
};

struct Edge {
    int from = 0;
    int to = 0;
    std::string label;
    bool arrow = true;
    bool dashed = false;
};

struct Diagram {
    DiagramKind kind = DiagramKind::Flowchart;
    std::string direction = "TD";  // TD, LR, RL or BT
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::string note;  // a cap that bit, or statements this reader skipped
    int levels = 1;
    int widest = 1;
};

struct FontInfo {
    std::string family;
    std::string style;
    std::string full_name;
    std::string format;  // "TrueType", "OpenType", "TrueType collection"
    int glyphs = 0;
    int units_per_em = 0;
    int ascender = 0;
    int descender = 0;
    int faces = 1;
    bool bold = false;
    bool italic = false;
};

namespace detail {

inline std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

inline std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline bool word_at(std::string_view s, std::string_view word) {
    return s.size() >= word.size() && s.substr(0, word.size()) == word &&
           (s.size() == word.size() || s[word.size()] == ' ' || s[word.size()] == '\t' ||
            s[word.size()] == ';');
}

inline std::string unquote(std::string_view s) {
    s = trim(s);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        // Mermaid writes a line break as <br> and a quote as #quot;. A node
        // is one line here, so the break becomes a space rather than a
        // second row nobody measured.
        if (s.substr(i, 4) == "<br>" || s.substr(i, 5) == "<br/>") {
            i += s.substr(i, 4) == "<br>" ? 3 : 4;
            out.push_back(' ');
            continue;
        }
        if (s.substr(i, 6) == "#quot;") { i += 5; out.push_back('"'); continue; }
        if (s.substr(i, 5) == "&amp;") { i += 4; out.push_back('&'); continue; }
        if (s.substr(i, 4) == "&lt;") { i += 3; out.push_back('<'); continue; }
        if (s.substr(i, 4) == "&gt;") { i += 3; out.push_back('>'); continue; }
        out.push_back(s[i]);
    }
    while (out.find("  ") != std::string::npos) out.replace(out.find("  "), 2, " ");
    return std::string(trim(out));
}

// Statements, one per line or semicolon, with comments, directives and YAML
// front matter gone. A semicolon inside a quoted label isn't a separator.
inline std::vector<std::string> statements(std::string_view text) {
    std::vector<std::string> out;
    bool front = false;
    bool first = true;
    std::size_t at = 0;
    while (at <= text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = trim(text.substr(at, end - at));
        at = end + 1;
        if (end == text.size() && line.empty()) break;
        if (first && line == "---") { front = true; first = false; continue; }
        first = false;
        if (front) {
            if (line == "---") front = false;
            continue;
        }
        if (line.empty() || line.rfind("%%", 0) == 0) continue;
        std::size_t from = 0;
        bool quoted = false;
        for (std::size_t i = 0; i <= line.size(); ++i) {
            if (i < line.size() && line[i] == '"') quoted = !quoted;
            if (i == line.size() || (line[i] == ';' && !quoted)) {
                const std::string_view part = trim(line.substr(from, i - from));
                if (!part.empty() && part.rfind("%%", 0) != 0) out.emplace_back(part);
                from = i + 1;
            }
        }
        if (end == text.size()) break;
    }
    return out;
}

inline int node_index(Diagram& d, const std::string& id, bool& capped) {
    for (std::size_t i = 0; i < d.nodes.size(); ++i)
        if (d.nodes[i].id == id) return static_cast<int>(i);
    if (d.nodes.size() >= kDiagramNodeCap) { capped = true; return -1; }
    d.nodes.push_back(Node{id, id, Shape::Box, 0, 0});
    return static_cast<int>(d.nodes.size()) - 1;
}

struct NodeToken {
    int index = -1;
    std::size_t end = 0;  // just past the token
};

// One node at `at`: an id, then the shape spelling when there is one. The
// label a statement gives a node replaces the id the first mention left,
// whenever in the file that happens.
inline std::optional<NodeToken> read_node(Diagram& d, std::string_view s, std::size_t at,
                                          bool& capped) {
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) ++at;
    const std::size_t begin = at;
    while (at < s.size()) {
        const char c = s[at];
        const bool id_char = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                             (c >= '0' && c <= '9') || c == '_' || c == '.' ||
                             static_cast<std::uint8_t>(c) >= 0x80;
        // A dash inside an id is common, and a dash that starts an edge is
        // commoner. It belongs to the id only when a word character follows.
        if (c == '-' && at + 1 < s.size() &&
            ((s[at + 1] >= 'A' && s[at + 1] <= 'Z') || (s[at + 1] >= 'a' && s[at + 1] <= 'z') ||
             (s[at + 1] >= '0' && s[at + 1] <= '9'))) {
            ++at;
            continue;
        }
        if (!id_char) break;
        ++at;
    }
    if (at == begin) return std::nullopt;
    const std::string id(s.substr(begin, at - begin));
    const int index = node_index(d, id, capped);
    if (index < 0) return NodeToken{-1, at};
    struct Form {
        const char* open;
        const char* close;
        Shape shape;
    };
    // Longest first, so ((round)) isn't read as a round node holding "(round".
    static constexpr Form kForms[] = {
        {"((", "))", Shape::Circle}, {"[[", "]]", Shape::Box},
        {"([", "])", Shape::Round},  {"[(", ")]", Shape::Round},
        {"{{", "}}", Shape::Diamond}, {"[", "]", Shape::Box},
        {"(", ")", Shape::Round},     {"{", "}", Shape::Diamond},
        {">", "]", Shape::Flag},
    };
    for (const Form& form : kForms) {
        const std::string_view open(form.open);
        if (s.substr(at, open.size()) != open) continue;
        const std::string_view close(form.close);
        // The close is searched past quoted text, so a bracket inside a
        // quoted label doesn't end the node early.
        std::size_t from = at + open.size();
        bool quoted = false;
        std::size_t found = std::string_view::npos;
        for (std::size_t i = from; i + close.size() <= s.size(); ++i) {
            if (s[i] == '"') quoted = !quoted;
            if (!quoted && s.substr(i, close.size()) == close) { found = i; break; }
        }
        if (found == std::string_view::npos) break;
        Node& node = d.nodes[static_cast<std::size_t>(index)];
        const std::string label = unquote(s.substr(from, found - from));
        if (!label.empty()) node.label = label;
        node.shape = form.shape;
        at = found + close.size();
        break;
    }
    // A class assignment rides behind the node (A:::done). Classes are
    // styling this renderer doesn't take, so the spelling is skipped rather
    // than read as an edge.
    if (s.substr(at, 3) == ":::") {
        at += 3;
        while (at < s.size() && s[at] != ' ' && s[at] != '\t') ++at;
    }
    return NodeToken{index, at};
}

struct EdgeToken {
    std::string label;
    bool arrow = true;
    bool dashed = false;
    bool reverse = false;
    std::size_t end = 0;
};

// One edge operator at `at`, in the spellings flowcharts really use:
// --> --- -.-> -.- ==> === --x --o <-- <--> and each with |a label| behind
// it or -- a label --> around the words.
inline std::optional<EdgeToken> read_edge(std::string_view s, std::size_t at) {
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) ++at;
    EdgeToken edge;
    const std::string_view rest = s.substr(at);
    const auto starts = [&](std::string_view p) { return rest.rfind(p, 0) == 0; };
    std::size_t len = 0;
    if (starts("<-->")) len = 4;
    else if (starts("<--")) { len = 3; edge.reverse = true; }
    else if (starts("-.->")) { len = 4; edge.dashed = true; }
    else if (starts("-.-")) { len = 3; edge.dashed = true; edge.arrow = false; }
    else if (starts("==>")) len = 3;
    else if (starts("===")) { len = 3; edge.arrow = false; }
    else if (starts("-->")) len = 3;
    else if (starts("--x") || starts("--o")) len = 3;
    else if (starts("---")) { len = 3; edge.arrow = false; }
    else if (starts("--") || starts("-.") || starts("==")) {
        // -- words --> : the label sits inside the operator. The closing
        // half is what proves it, so a stray dash can't invent an edge.
        const bool dashed = starts("-.");
        std::size_t close = std::string_view::npos;
        std::size_t close_len = 0;
        for (const char* p : {"-->", "-.->", "==>", "---", "--x", "--o"}) {
            const std::size_t found = rest.find(p, 2);
            if (found != std::string_view::npos &&
                (close == std::string_view::npos || found < close)) {
                close = found;
                close_len = std::string_view(p).size();
                edge.arrow = std::string_view(p) != "---";
            }
        }
        if (close == std::string_view::npos || close == 2) return std::nullopt;
        edge.label = unquote(rest.substr(2, close - 2));
        edge.dashed = dashed;
        edge.end = at + close + close_len;
        return edge;
    } else {
        return std::nullopt;
    }
    at += len;
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) ++at;
    if (at < s.size() && s[at] == '|') {
        const std::size_t close = s.find('|', at + 1);
        if (close != std::string_view::npos) {
            edge.label = unquote(s.substr(at + 1, close - at - 1));
            at = close + 1;
        }
    }
    edge.end = at;
    return edge;
}

// Nodes joined by &, which is how a flowchart says "both of these".
inline std::vector<int> read_group(Diagram& d, std::string_view s, std::size_t& at,
                                   bool& capped) {
    std::vector<int> out;
    while (true) {
        const auto token = read_node(d, s, at, capped);
        if (!token) return out;
        if (token->index >= 0) out.push_back(token->index);
        at = token->end;
        std::size_t probe = at;
        while (probe < s.size() && (s[probe] == ' ' || s[probe] == '\t')) ++probe;
        if (probe >= s.size() || s[probe] != '&') return out;
        at = probe + 1;
    }
}

inline void layout(Diagram& d) {
    // Back edges first: a loop's return line shouldn't push every level
    // below it down forever. A depth-first walk names the edges that close
    // a cycle, and the longest path runs over what's left.
    std::vector<int> state(d.nodes.size(), 0);  // 0 unseen, 1 open, 2 done
    std::set<std::size_t> back;
    const std::function<void(int)> walk = [&](int at) {
        state[static_cast<std::size_t>(at)] = 1;
        for (std::size_t i = 0; i < d.edges.size(); ++i) {
            if (d.edges[i].from != at || d.edges[i].from == d.edges[i].to) continue;
            const int to = d.edges[i].to;
            if (state[static_cast<std::size_t>(to)] == 1) back.insert(i);
            else if (state[static_cast<std::size_t>(to)] == 0) walk(to);
        }
        state[static_cast<std::size_t>(at)] = 2;
    };
    for (std::size_t i = 0; i < d.nodes.size(); ++i)
        if (state[i] == 0) walk(static_cast<int>(i));
    for (std::size_t pass = 0; pass < d.nodes.size(); ++pass) {
        bool moved = false;
        for (std::size_t i = 0; i < d.edges.size(); ++i) {
            if (back.count(i)) continue;
            const Edge& e = d.edges[i];
            Node& to = d.nodes[static_cast<std::size_t>(e.to)];
            const int wanted = d.nodes[static_cast<std::size_t>(e.from)].level + 1;
            if (e.from != e.to && wanted > to.level) {
                to.level = wanted;
                moved = true;
            }
        }
        if (!moved) break;
    }
    d.levels = 1;
    for (const Node& n : d.nodes) d.levels = std::max(d.levels, n.level + 1);
    std::map<int, int> lanes;
    // One sweep of crossing reduction: a node stands near the parents it
    // came from, with appearance breaking ties. The full problem is a
    // research project, but the ordinary case -- two branches whose ends
    // were written in the other order -- shouldn't draw an X.
    for (int level = 0; level < d.levels; ++level) {
        std::vector<std::size_t> here;
        for (std::size_t i = 0; i < d.nodes.size(); ++i)
            if (d.nodes[i].level == level) here.push_back(i);
        const auto pull = [&](std::size_t at) {
            double total = 0.0;
            int count = 0;
            for (const Edge& e : d.edges)
                if (e.to == static_cast<int>(at) &&
                    d.nodes[static_cast<std::size_t>(e.from)].level < level) {
                    total += d.nodes[static_cast<std::size_t>(e.from)].lane;
                    ++count;
                }
            return count ? total / count : 0.0;
        };
        std::stable_sort(here.begin(), here.end(),
                         [&](std::size_t a, std::size_t b) { return pull(a) < pull(b); });
        for (const std::size_t i : here) d.nodes[i].lane = lanes[level]++;
    }
    d.widest = 1;
    for (const auto& [level, count] : lanes) d.widest = std::max(d.widest, count);
}

inline std::optional<Diagram> flowchart(const std::vector<std::string>& lines,
                                        std::string direction) {
    Diagram d;
    d.direction = direction;
    bool capped = false;
    int skipped = 0;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const std::string_view s = trim(lines[i]);
        bool styling = s == "end";
        for (const char* word : {"subgraph", "classDef", "class", "style", "click",
                                 "linkStyle", "direction", "accTitle", "accDescr", "title"})
            styling = styling || word_at(s, word) || s.rfind(std::string(word) + ":", 0) == 0;
        if (styling) { ++skipped; continue; }
        std::size_t at = 0;
        std::vector<int> left = read_group(d, s, at, capped);
        if (left.empty()) { ++skipped; continue; }
        while (true) {
            const auto edge = read_edge(s, at);
            if (!edge) break;
            at = edge->end;
            std::vector<int> right = read_group(d, s, at, capped);
            if (right.empty()) break;
            for (const int a : left)
                for (const int b : right) {
                    if (d.edges.size() >= kDiagramEdgeCap) { capped = true; break; }
                    d.edges.push_back(Edge{edge->reverse ? b : a, edge->reverse ? a : b,
                                           edge->label, edge->arrow, edge->dashed});
                }
            left = right;
        }
    }
    if (d.nodes.empty()) return std::nullopt;
    layout(d);
    if (capped)
        d.note = "This preview stops at " + std::to_string(kDiagramNodeCap) + " nodes and " +
                 std::to_string(kDiagramEdgeCap) + " edges. The source is below.";
    else if (skipped > 0)
        d.note = "Subgraphs and styling aren't drawn; every node and edge is. "
                 "The source is below.";
    return d;
}

inline std::optional<Diagram> sequence(const std::vector<std::string>& lines) {
    Diagram d;
    d.kind = DiagramKind::Sequence;
    d.direction = "TD";
    bool capped = false;
    int skipped = 0;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        const std::string_view s = trim(lines[i]);
        if (word_at(s, "participant") || word_at(s, "actor")) {
            std::size_t at = s.find(' ');
            at = at == std::string_view::npos ? s.size() : at + 1;
            const auto token = read_node(d, s, at, capped);
            if (token && token->index >= 0) {
                const std::string_view rest = trim(s.substr(token->end));
                if (rest.rfind("as ", 0) == 0)
                    d.nodes[static_cast<std::size_t>(token->index)].label =
                        unquote(rest.substr(3));
            }
            continue;
        }
        bool other = s == "end" || s == "autonumber";
        for (const char* word : {"Note", "note", "loop", "alt", "opt", "par", "critical",
                                 "break", "rect", "else", "and", "activate", "deactivate",
                                 "box", "create", "destroy", "accTitle", "accDescr", "title"})
            other = other || word_at(s, word) || s.rfind(std::string(word) + ":", 0) == 0;
        if (other) { ++skipped; continue; }
        // A->>B: words, with the dashed and lost-message spellings beside it.
        std::size_t op = std::string_view::npos;
        std::size_t op_len = 0;
        bool dashed = false;
        for (const char* p : {"-->>", "->>", "--x", "-x", "--)", "-)", "-->", "->"}) {
            const std::size_t found = s.find(p);
            if (found != std::string_view::npos &&
                (op == std::string_view::npos || found < op ||
                 (found == op && std::string_view(p).size() > op_len))) {
                op = found;
                op_len = std::string_view(p).size();
                dashed = std::string_view(p).rfind("--", 0) == 0;
            }
        }
        if (op == std::string_view::npos) { ++skipped; continue; }
        std::size_t at = 0;
        const auto from = read_node(d, s.substr(0, op), at, capped);
        std::string_view rest = s.substr(op + op_len);
        if (!rest.empty() && (rest.front() == '+' || rest.front() == '-')) rest.remove_prefix(1);
        const std::size_t colon = rest.find(':');
        const std::string_view who = colon == std::string_view::npos ? rest : rest.substr(0, colon);
        const auto to = read_node(d, who, 0, capped);
        if (!from || !to || from->index < 0 || to->index < 0) continue;
        if (d.edges.size() >= kDiagramEdgeCap) { capped = true; continue; }
        std::string label = colon == std::string_view::npos
                                ? std::string()
                                : std::string(trim(rest.substr(colon + 1)));
        d.edges.push_back(Edge{from->index, to->index, label, true, dashed});
    }
    if (d.nodes.empty() || d.edges.empty()) return std::nullopt;
    for (std::size_t i = 0; i < d.nodes.size(); ++i) {
        d.nodes[i].level = static_cast<int>(i);
        d.nodes[i].lane = 0;
    }
    d.levels = static_cast<int>(d.nodes.size());
    d.widest = 1;
    if (capped)
        d.note = "This preview stops at " + std::to_string(kDiagramEdgeCap) +
                 " messages. The source is below.";
    else if (skipped > 0)
        d.note = "Notes and grouping boxes aren't drawn; every message is. "
                 "The source is below.";
    return d;
}

inline std::uint16_t be16(std::string_view b, std::size_t at) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b[at])) << 8) |
        static_cast<std::uint8_t>(b[at + 1]));
}
inline std::uint32_t be32(std::string_view b, std::size_t at) {
    return (static_cast<std::uint32_t>(be16(b, at)) << 16) | be16(b, at + 2);
}

inline std::string utf8(std::uint32_t cp) {
    std::string out;
    if (cp < 0x80) out.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

}  // namespace detail

// Whether these words open a Mermaid diagram at all, which is what lets a
// .mmd that isn't one -- or one this reader can't draw -- stay source.
inline bool looks_like_diagram(std::string_view text) {
    const auto lines = detail::statements(text);
    if (lines.empty()) return false;
    const std::string_view first = detail::trim(lines.front());
    for (const char* word : {"flowchart", "graph", "sequenceDiagram", "classDiagram",
                             "stateDiagram", "stateDiagram-v2", "erDiagram", "gantt",
                             "pie", "journey", "gitGraph", "mindmap", "timeline",
                             "quadrantChart", "sankey-beta", "xychart-beta"})
        if (detail::word_at(first, word) || first.rfind(std::string(word) + " ", 0) == 0 ||
            (first.size() > std::string_view(word).size() &&
             first.substr(0, std::string_view(word).size()) == word))
            return true;
    return false;
}

inline std::optional<Diagram> parse_diagram(std::string_view text) {
    const auto lines = detail::statements(text);
    if (lines.empty()) return std::nullopt;
    const std::string_view first = detail::trim(lines.front());
    if (first.rfind("sequenceDiagram", 0) == 0) return detail::sequence(lines);
    if (first.rfind("flowchart", 0) == 0 || first.rfind("graph", 0) == 0) {
        std::string direction = "TD";
        const std::size_t space = first.find(' ');
        if (space != std::string_view::npos) {
            const std::string wanted = std::string(detail::trim(first.substr(space + 1)));
            if (wanted == "LR" || wanted == "RL" || wanted == "BT") direction = wanted;
        }
        return detail::flowchart(lines, direction);
    }
    return std::nullopt;
}

// What a screen reader should hear instead of a picture of boxes.
inline std::string diagram_summary(const Diagram& d) {
    std::string out = d.kind == DiagramKind::Sequence ? "Sequence diagram: " : "Flowchart: ";
    for (std::size_t i = 0; i < d.edges.size(); ++i) {
        if (i) out += "; ";
        const Edge& e = d.edges[i];
        out += d.nodes[static_cast<std::size_t>(e.from)].label +
               (d.kind == DiagramKind::Sequence ? " to " : " leads to ") +
               d.nodes[static_cast<std::size_t>(e.to)].label;
        if (!e.label.empty()) out += " (" + e.label + ")";
    }
    if (d.edges.empty())
        for (std::size_t i = 0; i < d.nodes.size(); ++i) {
            if (i) out += ", ";
            out += d.nodes[i].label;
        }
    return out;
}

// A font's own account of itself, or nothing when the bytes aren't sfnt.
// Every offset is checked against the file before it's read: a truncated
// download is the ordinary case, and a hostile one shouldn't be special.
inline std::optional<FontInfo> parse_font(std::string_view b) {
    using namespace detail;
    if (b.size() < 12) return std::nullopt;
    FontInfo info;
    std::size_t base = 0;
    if (b.substr(0, 4) == "ttcf") {
        info.format = "TrueType collection";
        info.faces = static_cast<int>(be32(b, 8));
        if (info.faces < 1 || info.faces > 64 || b.size() < 16) return std::nullopt;
        base = be32(b, 12);
    } else if (b.substr(0, 4) == "OTTO") {
        info.format = "OpenType";
    } else if (b.substr(0, 4) == std::string_view("\x00\x01\x00\x00", 4) ||
               b.substr(0, 4) == "true" || b.substr(0, 4) == "typ1") {
        info.format = "TrueType";
    } else {
        return std::nullopt;
    }
    if (base + 12 > b.size()) return std::nullopt;
    const int tables = be16(b, base + 4);
    if (tables < 1 || tables > 512) return std::nullopt;
    std::map<std::string, std::pair<std::size_t, std::size_t>> where;
    for (int i = 0; i < tables; ++i) {
        const std::size_t at = base + 12 + static_cast<std::size_t>(i) * 16;
        if (at + 16 > b.size()) return std::nullopt;
        const std::size_t offset = be32(b, at + 8);
        const std::size_t length = be32(b, at + 12);
        if (offset > b.size() || length > b.size() - offset) continue;
        where[std::string(b.substr(at, 4))] = {offset, length};
    }
    if (!where.count("head") || (!where.count("glyf") && !where.count("CFF ") &&
                                 !where.count("CFF2")))
        return std::nullopt;
    const auto table = [&](const char* name) -> std::string_view {
        const auto it = where.find(name);
        return it == where.end() ? std::string_view()
                                 : b.substr(it->second.first, it->second.second);
    };
    if (const std::string_view head = table("head"); head.size() >= 46) {
        info.units_per_em = be16(head, 18);
        const std::uint16_t style = be16(head, 44);
        info.bold = (style & 1) != 0;
        info.italic = (style & 2) != 0;
    }
    if (const std::string_view hhea = table("hhea"); hhea.size() >= 8) {
        info.ascender = static_cast<std::int16_t>(be16(hhea, 4));
        info.descender = static_cast<std::int16_t>(be16(hhea, 6));
    }
    if (const std::string_view maxp = table("maxp"); maxp.size() >= 6)
        info.glyphs = be16(maxp, 4);
    // Names, preferring the Windows Unicode records every modern font
    // carries and falling back to Mac Roman for the old ones.
    if (const std::string_view name = table("name"); name.size() >= 6) {
        const int count = be16(name, 2);
        const std::size_t storage = be16(name, 4);
        std::map<int, std::pair<int, std::string>> best;  // name id -> rank, words
        for (int i = 0; i < count; ++i) {
            const std::size_t at = 6 + static_cast<std::size_t>(i) * 12;
            if (at + 12 > name.size()) break;
            const int platform = be16(name, at);
            const int encoding = be16(name, at + 2);
            const int id = be16(name, at + 6);
            const std::size_t length = be16(name, at + 8);
            const std::size_t offset = storage + be16(name, at + 10);
            if (id != 1 && id != 2 && id != 4 && id != 16 && id != 17) continue;
            if (offset > name.size() || length > name.size() - offset || length > 1024)
                continue;
            const std::string_view raw = name.substr(offset, length);
            std::string words;
            int rank = 2;
            if ((platform == 3 && (encoding == 1 || encoding == 10)) || platform == 0) {
                rank = 0;
                for (std::size_t k = 0; k + 1 < raw.size(); k += 2) {
                    std::uint32_t cp = be16(raw, k);
                    if (cp >= 0xD800 && cp <= 0xDBFF && k + 3 < raw.size()) {
                        const std::uint32_t lo = be16(raw, k + 2);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            k += 2;
                        }
                    }
                    if (cp >= 0x20 && !(cp >= 0xD800 && cp <= 0xDFFF)) words += utf8(cp);
                }
            } else if (platform == 1 && encoding == 0) {
                rank = 1;
                for (const char c : raw)
                    if (static_cast<std::uint8_t>(c) >= 0x20 &&
                        static_cast<std::uint8_t>(c) < 0x80)
                        words.push_back(c);
            } else {
                continue;
            }
            if (words.empty()) continue;
            const auto held = best.find(id);
            if (held == best.end() || rank < held->second.first) best[id] = {rank, words};
        }
        const auto take = [&](int id) {
            const auto it = best.find(id);
            return it == best.end() ? std::string() : it->second.second;
        };
        info.family = take(16).empty() ? take(1) : take(16);
        info.style = take(17).empty() ? take(2) : take(17);
        info.full_name = take(4);
    }
    return info;
}

// The words a reader would see on the page. Scripts, styles, templates and
// the head's machinery aren't reading matter, so Find doesn't count them;
// the title is, and an image's alt text is what's there when the picture
// can't load, which in this sandbox is usually the case.
inline std::string html_text(std::string_view html) {
    using namespace detail;
    static constexpr const char* kSkip[] = {"script", "style", "noscript", "template",
                                            "iframe", "object"};
    static constexpr const char* kBlock[] = {
        "p", "div", "section", "article", "header", "footer", "main", "nav", "li",
        "tr", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre", "figure",
        "figcaption", "table", "ul", "ol", "dl", "dt", "dd", "title", "br", "hr",
        "form", "fieldset", "address", "aside", "details", "summary"};
    const auto listed = [](const char* const* names, std::size_t n, const std::string& tag) {
        for (std::size_t i = 0; i < n; ++i)
            if (tag == names[i]) return true;
        return false;
    };
    std::string out;
    const auto put = [&](std::string_view words) {
        if (out.size() < kHtmlTextCap) out += words;
    };
    std::size_t i = 0;
    while (i < html.size() && out.size() < kHtmlTextCap) {
        if (html[i] != '<') {
            const std::size_t next = html.find('<', i);
            std::string_view chunk =
                html.substr(i, (next == std::string_view::npos ? html.size() : next) - i);
            // Entities, the named handful pages really use plus numeric.
            std::string decoded;
            for (std::size_t k = 0; k < chunk.size();) {
                if (chunk[k] == '&') {
                    const std::size_t semi = chunk.find(';', k);
                    if (semi != std::string_view::npos && semi - k <= 12) {
                        const std::string_view body = chunk.substr(k + 1, semi - k - 1);
                        const std::map<std::string_view, const char*> named = {
                            {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""},
                            {"apos", "'"}, {"nbsp", " "}, {"mdash", "\xe2\x80\x94"},
                            {"ndash", "\xe2\x80\x93"}, {"hellip", "\xe2\x80\xa6"},
                            {"copy", "\xc2\xa9"}, {"reg", "\xc2\xae"},
                            {"middot", "\xc2\xb7"}, {"rarr", "\xe2\x86\x92"},
                            {"larr", "\xe2\x86\x90"}, {"times", "\xc3\x97"},
                            {"deg", "\xc2\xb0"}, {"lsquo", "\xe2\x80\x98"},
                            {"rsquo", "\xe2\x80\x99"}, {"ldquo", "\xe2\x80\x9c"},
                            {"rdquo", "\xe2\x80\x9d"}};
                        if (const auto it = named.find(body); it != named.end()) {
                            decoded += it->second;
                            k = semi + 1;
                            continue;
                        }
                        if (body.size() > 1 && body[0] == '#') {
                            std::uint32_t cp = 0;
                            bool ok = true;
                            const bool hex = body.size() > 2 && (body[1] == 'x' || body[1] == 'X');
                            for (std::size_t c = hex ? 2 : 1; c < body.size(); ++c) {
                                const char ch = body[c];
                                int digit = -1;
                                if (ch >= '0' && ch <= '9') digit = ch - '0';
                                else if (hex && ch >= 'a' && ch <= 'f') digit = ch - 'a' + 10;
                                else if (hex && ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10;
                                if (digit < 0) { ok = false; break; }
                                cp = cp * (hex ? 16u : 10u) + static_cast<std::uint32_t>(digit);
                                if (cp > 0x10FFFF) { ok = false; break; }
                            }
                            if (ok && cp >= 0x20 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                                decoded += utf8(cp);
                                k = semi + 1;
                                continue;
                            }
                        }
                    }
                }
                decoded.push_back(chunk[k++]);
            }
            put(decoded);
            i = next == std::string_view::npos ? html.size() : next;
            continue;
        }
        if (html.substr(i, 4) == "<!--") {
            const std::size_t end = html.find("-->", i + 4);
            i = end == std::string_view::npos ? html.size() : end + 3;
            continue;
        }
        const std::size_t close = html.find('>', i);
        if (close == std::string_view::npos) break;
        std::string_view inside = trim(html.substr(i + 1, close - i - 1));
        const bool closing = !inside.empty() && inside.front() == '/';
        if (closing) inside.remove_prefix(1);
        std::size_t name_end = 0;
        while (name_end < inside.size()) {
            const char c = inside[name_end];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '!' || c == '-'))
                break;
            ++name_end;
        }
        const std::string tag = lower(inside.substr(0, name_end));
        if (!closing && tag == "img") {
            const std::string low = lower(inside);
            const std::size_t alt = low.find("alt=");
            if (alt != std::string::npos) {
                std::size_t at = alt + 4;
                if (at < inside.size() && (inside[at] == '"' || inside[at] == '\'')) {
                    const char quote = inside[at++];
                    const std::size_t end = inside.find(quote, at);
                    if (end != std::string_view::npos) {
                        put(" ");
                        put(inside.substr(at, end - at));
                        put(" ");
                    }
                }
            }
        }
        i = close + 1;
        if (!closing && listed(kSkip, sizeof kSkip / sizeof *kSkip, tag)) {
            // To the matching close, or the end of the file when there isn't
            // one: an unclosed script swallowing the rest is what a browser
            // does with it too.
            std::size_t end = std::string_view::npos;
            for (std::size_t k = i; k + 2 + tag.size() <= html.size(); ++k)
                if (html[k] == '<' && html[k + 1] == '/' &&
                    lower(html.substr(k + 2, tag.size())) == tag) {
                    end = k - i;
                    break;
                }
            if (end == std::string_view::npos) break;
            const std::size_t gt = html.find('>', i + end);
            i = gt == std::string_view::npos ? html.size() : gt + 1;
            put("\n");
            continue;
        }
        if (listed(kBlock, sizeof kBlock / sizeof *kBlock, tag)) put("\n");
        else if (tag == "td" || tag == "th") put("  ");
    }
    // One line per block, spaces collapsed, blank lines gone.
    std::string tidy;
    std::size_t at = 0;
    while (at <= out.size()) {
        std::size_t end = out.find('\n', at);
        if (end == std::string::npos) end = out.size();
        std::string line;
        bool space = true;
        for (std::size_t k = at; k < end; ++k) {
            const char c = out[k];
            if (c == ' ' || c == '\t' || c == '\r') {
                space = true;
                continue;
            }
            if (space && !line.empty()) line.push_back(' ');
            space = false;
            line.push_back(c);
        }
        if (!line.empty()) {
            if (!tidy.empty()) tidy.push_back('\n');
            tidy += line;
        }
        if (end == out.size()) break;
        at = end + 1;
    }
    if (tidy.size() > kHtmlTextCap) tidy.resize(kHtmlTextCap);
    return tidy;
}

}  // namespace hanabi::file_preview
