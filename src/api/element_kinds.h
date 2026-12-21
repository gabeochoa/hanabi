#pragma once
// Native text for the std element kinds the reference drew natively
// (eec0bb96 cluster), parsed from the wire tree the way element_table.h
// parses std/Table. Pure: no UI, so tests/unit/test_element_kinds.cpp pins it.
// 'the reference' drew StatusDot/Toggle/Collapsible/ItemList/Tabs/Grid/Timer/
// Chart/Artifact as cards; Hanabi's generic element row drew only the server
// projection. This gives each kind its own lines; the row draws those lines
// instead of the projection, and StatusDot also carries a tone for a drawn dot.
// Unknown / malformed kinds return "" so the projection fallback stands.
#include <optional>
#include <string>
#include <vector>
#include "../../vendor/nlohmann/json.hpp"
#include "element_chart.h"
#include "element_tree.h"
namespace api::elements {
inline std::string kind_str(const nlohmann::json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_unsigned()) return std::to_string(v.get<unsigned long long>());
    if (v.is_number_float()) return v.dump();
    return {};
}
inline std::string kind_prop(const nlohmann::json& p, const char* a, const char* b = nullptr) {
    if (p.is_object()) {
        if (p.contains(a)) { auto s = kind_str(p[a]); if (!s.empty()) return s; }
        if (b && p.contains(b)) return kind_str(p[b]);
    }
    return {};
}
inline std::vector<std::string> kind_tags(const nlohmann::json& v) {
    std::vector<std::string> out;
    if (v.is_string()) {
        std::string cur; for (char c: v.get<std::string>()) { if (c==' '||c==','||c=='\t') { if(!cur.empty()){out.push_back(cur);cur.clear();} } else cur+=c; } if(!cur.empty()) out.push_back(cur);
    } else if (v.is_array()) for (auto& e: v) { auto s=kind_str(e); if(!s.empty()) out.push_back(s); }
    return out;
}
// One-line summary of a child tree node, from its own props.
inline std::string kind_child_text(const nlohmann::json& n) {
    if (!n.is_object()) return {};
    const auto& p = n.contains("p") ? n["p"] : nlohmann::json::object();
    std::string t = n.contains("t") ? kind_str(n["t"]) : "";
    for (const char* k : {"title","text","label","name","caption","value"}) { auto s=kind_prop(p,k); if(!s.empty()) return s; }
    if (p.is_object() && p.contains("items") && p["items"].is_array()) return t + ": " + std::to_string(p["items"].size()) + " items";
    // nested children: use first child's text
    if (n.contains("c") && n["c"].is_array() && !n["c"].empty()) return kind_child_text(n["c"][0]);
    return t;
}
inline std::vector<std::string> kind_children_text(const nlohmann::json& tree) {
    std::vector<std::string> out;
    if (tree.is_object() && tree.contains("c") && tree["c"].is_array())
        for (auto& c: tree["c"]) { auto s=kind_child_text(c); if(!s.empty()) out.push_back(s); if(out.size()>=50) break; }
    return out;
}
inline std::string kind_words(const nlohmann::json& tree) {
    std::string out;
    if (tree.is_object() && tree.contains("c") && tree["c"].is_array())
        for (const auto& c : tree["c"]) if (c.is_string()) out += c.get<std::string>();
    return out;
}
struct NativeKind { std::string text; std::string tone; std::string chart_source; };
inline NativeKind native_from_tree(const std::string& el, const nlohmann::json& tree) {
    NativeKind r; if (!tree.is_object()) return r;
    const auto& p = tree.contains("p") ? tree["p"] : nlohmann::json::object();
    auto kids = kind_children_text(tree);
    if (el=="std/StatusDot") {
        auto label=kind_prop(p,"label"); auto tone=kind_prop(p,"tone");
        if(label.empty()||tone.empty()) return r;
        r.text=label; r.tone=tone; return r;
    }
    if (el=="std/ItemList") {
        if(!p.is_object()||!p.contains("items")||!p["items"].is_array()) return r;
        std::string out=kind_prop(p,"title"); if(!out.empty()) out+="\n";
        int n=0; for(auto& it: p["items"]) { if(n++>=50){out+="\xe2\x80\xa6\n";break;}
            std::string title=kind_prop(it,"title","label"); if(title.empty()) title=kind_child_text(it);
            std::string desc=kind_prop(it,"description","subtitle");
            std::string meta=kind_prop(it,"meta"); bool checked=it.is_object()&&it.contains("checked")&&it["checked"].is_boolean();
            out += checked ? (it["checked"].get<bool>()?"[x] ":"[ ] ") : "\xe2\x80\xa2 ";
            out+=title; if(!desc.empty()) out+=" \xe2\x80\x94 "+desc; if(!meta.empty()) out+=" ("+meta+")"; out+="\n"; }
        while(!out.empty()&&out.back()=='\n') out.pop_back(); r.text=out; return r;
    }
    if (el=="std/Collapsible") {
        auto title=kind_prop(p,"title","label"); if(title.empty()) return r;
        std::string summary=kind_prop(p,"summary");
        r.text="\xe2\x96\xb8 "+title+(summary.empty()?"":" ("+summary+")");
        for(auto& k: kids) r.text+="\n  "+k; return r;
    }
    if (el=="std/Toggle") {
        auto label=kind_prop(p,"label"); auto shows=kind_prop(p,"shows"); if(label.empty()) return r;
        int cnt=0; if(tree.contains("c")&&tree["c"].is_array()) for(auto& c: tree["c"]) { auto tags=kind_tags(c.contains("p")&&c["p"].is_object()?c["p"].value("tag",nlohmann::json()):nlohmann::json()); for(auto& t:tags) if(t==shows) cnt++; }
        bool counts = !(p.is_object()&&p.contains("counts")&&p["counts"].is_boolean()&&!p["counts"].get<bool>());
        r.text=label+(counts&&!shows.empty()?" ("+std::to_string(cnt)+")":"");
        for(auto& k: kids) r.text+="\n"+k; return r;
    }
    if (el=="std/Tabs") {
        // The wire says `options` ([{id, label}]), not `tabs`: the old parser
        // read a prop no emit carries and could not fire on a real card.
        std::vector<std::string> labels;
        if(p.is_object()&&p.contains("options")&&p["options"].is_array()) for(auto& t: p["options"]) { auto l=kind_prop(t,"label","id"); if(!l.empty()) labels.push_back(l); }
        if(labels.empty()) return r;
        const std::string chosen=kind_prop(p,"default");
        std::size_t at=0;
        if(!chosen.empty()) for(std::size_t i=0;i<p["options"].size()&&i<labels.size();++i) if(kind_prop(p["options"][i],"id")==chosen) at=i;
        for(std::size_t i=0;i<labels.size();++i){ if(i) r.text+=" | "; r.text+= i==at ? "["+labels[i]+"]" : labels[i]; }
        for(auto& k: kids) r.text+="\n"+k; return r;
    }
    if (el=="std/Grid") {
        if(kids.empty()) return r; int cols=(int)clamp_int(p.is_object()&&p.contains("columns")?p["columns"]:nlohmann::json(),1,4,2);
        for(size_t i=0;i<kids.size();i+=cols){ if(i) r.text+="\n"; for(int j=0;j<cols&&i+j<kids.size();++j){ if(j) r.text+=" | "; r.text+=kids[i+j]; } } return r;
    }
    if (el=="std/Timer") {
        // startedAt/endedAt are the wire; endsAt/seconds never were. The
        // annotated renderer ticks this clock; the text reading names it.
        auto label=kind_prop(p,"label"); auto started=kind_prop(p,"startedAt"); auto ended=kind_prop(p,"endedAt");
        if(started.empty()) return r; r.text="\xe2\x8f\xb1 "+(label.empty()?started:label+" \xc2\xb7 "+started)+(ended.empty()?"":" \xe2\x80\x93 "+ended); return r;
    }
    if (el=="std/Chart") {
        // Data as lines (values readable) AND a plot: the converter
        // (element_chart.h) reads inline series, rows+encoding and
        // segments; chart_source is the fence JSON the transcript's
        // fence plotter draws. Kinds it cannot mark keep the lines only.
        auto chart=element_chart_from_props(p); if(!chart) return r;
        r.text=(chart->title.empty()?"Chart":chart->title)+(chart->kind.empty()?"":" ("+chart->kind+")");
        for(auto& s: chart->series) { r.text+="\n"+s.name+":"; size_t i=0; for(auto& pt: s.points){ std::string v="-"; if(pt.second) v=(*pt.second==std::trunc(*pt.second)&&std::fabs(*pt.second)<9e15)?std::to_string((long long)*pt.second):nlohmann::json(*pt.second).dump(); r.text+=" "+pt.first+"="+v; if(++i>=200) break; } }
        r.chart_source=element_chart_source(*chart);
        return r;
    }
    if (el=="std/Query") {
        // The text reading only: an annotated Query runs through the broker
        // in the renderer. A row without annotations keeps this description.
        std::string src=kind_prop(p,"declared");
        if(src.empty()&&p.is_object()&&p.contains("data")&&p["data"].is_object()) {
            auto eng=kind_prop(p["data"],"engine"); src=eng;
            auto ds=kind_prop(p["data"].contains("events")?p["data"]["events"]:nlohmann::json::object(),"dataset");
            auto ent=kind_prop(p["data"].contains("metrics")?p["data"]["metrics"]:nlohmann::json::object(),"entity");
            if(!ds.empty()) src+=": "+ds; if(!ent.empty()) src+=": "+ent;
        }
        if(src.empty()&&p.is_object()&&p.contains("graphql")) src="GraphQL";
        if(src.empty()) return r;
        r.text="Live query \xe2\x80\x94 "+src;
        auto each=kind_prop(p,"each"); auto key=kind_prop(p,"key"); auto refresh=kind_prop(p,"refreshMs");
        if(!each.empty()) r.text+="\neach "+each+(key.empty()?"":" \xc2\xb7 key "+key)+(refresh.empty()?"":" \xc2\xb7 refresh "+refresh+"ms");
        for(auto& k: kids) r.text+="\n"+k;
        return r;
    }
    // W45 blitz (the reference, 4b34c545 cluster): smallest kinds first.
    // All are pure text; kinds needing new layout engines (Calendar, Tree,
    // Diff, EmbeddedApp, Carousel, Pagination, ScrollArea, TabbedPage, PageTab,
    // Dialog, SelectableCards, ClickableCard, Toolbar, Menu, Popover, Delta)
    // are documented divergences in the bank README, not built here.
    if (el=="std/EmptyState") {
        auto title=kind_prop(p,"title","heading"); auto msg=kind_prop(p,"description"); if(title.empty()) title=msg, msg="";
        if(title.empty()&&!kids.empty()) title=kids[0];
        if(title.empty()) return r; r.text=title; if(!msg.empty()) r.text+="\n"+msg;
        for(auto& k: kids) if(k!=title) r.text+="\n"+k; return r;
    }
    if (el=="std/Quote") {
        // The words are string children; `cite` attributes them.
        auto text=kind_words(tree); auto cite=kind_prop(p,"cite");
        if(text.empty()) return r;
        r.text="\xe2\x80\x9c"+text+"\xe2\x80\x9d"; if(!cite.empty()) r.text+="\n\xe2\x80\x94 "+cite; return r;
    }
    if (el=="std/Kbd") {
        // keys is one string joined with +: "mod+k".
        const std::string keys=kind_prop(p,"keys"); if(keys.empty()) return r;
        std::string cur; bool first=true;
        const auto flush=[&]{ if(cur.empty()) return; if(!first) r.text+=" + "; first=false; r.text+="["+(cur=="mod"?"\xe2\x8c\x98":cur)+"]"; cur.clear(); };
        for(char c: keys){ if(c=='+') flush(); else cur+=c; } flush();
        return r;
    }
    if (el=="std/Facts"||el=="std/Tokens") {
        // Items are {label, icon, href} and {label, color, icon}. No item
        // carries a `value`, so requiring one made both parsers dead.
        if(!p.is_object()||!p.contains("items")||!p["items"].is_array()) return r;
        for(auto& f:p["items"]){ auto l=kind_prop(f,"label"); if(l.empty()) continue; if(!r.text.empty()) r.text+= el=="std/Facts" ? " \xc2\xb7 " : " "; r.text+= el=="std/Facts" ? l : "("+l+")"; }
        return r;
    }
    if (el=="std/Spinner") { auto l=kind_prop(p,"label","text"); r.text="\xe2\x97\x8c "+(l.empty()?"Loading\xe2\x80\xa6":l); return r; }
    if (el=="std/Skeleton") {
        const std::string shape=kind_prop(p,"shape");
        const int lines=shape=="table"?5:shape=="card"?4:1;
        for(int i=0;i<lines;++i){ if(i) r.text+="\n"; r.text+= i%3==2?"\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88":"\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88"; } return r;
    }
    if (el=="std/AvatarGroup") {
        std::vector<std::string> names;
        const char* keysArr[3]={"people","members","items"};
        if(p.is_object()) for(auto* kk:keysArr) if(p.contains(kk)&&p[kk].is_array()) for(auto& a:p[kk]) { auto n=kind_prop(a,"name","unix"); if(n.empty()) n=kind_str(a); if(!n.empty()) names.push_back(n); }
        if(names.empty()) names=kids; if(names.empty()) return r;
        int maxShow=(int)clamp_int(p.is_object()&&p.contains("max")?p["max"]:nlohmann::json(),1,10,5);
        for(size_t i=0;i<names.size()&&i<(size_t)maxShow;++i){ if(i) r.text+=" "; std::string ini; { std::string w; for(char c:names[i]){ if(c==' '){ if(!w.empty()) ini+=w[0]; w.clear(); } else w+=c; } if(!w.empty()) ini+=w[0]; if(ini.size()>2) ini.resize(2); for(auto& ch:ini) if(ch>='a'&&ch<='z') ch-=32; } r.text+="("+ini+")"; }
        if(names.size()>(size_t)maxShow) r.text+=" +"+std::to_string(names.size()-maxShow); return r;
    }
    if (el=="std/Breadcrumbs") {
        std::vector<std::string> crumbs;
        if(p.is_object()&&p.contains("items")&&p["items"].is_array()) for(auto& b:p["items"]) { auto l=kind_prop(b,"label","title"); if(l.empty()) l=kind_str(b); if(!l.empty()) crumbs.push_back(l); }
        if(crumbs.empty()) crumbs=kids; if(crumbs.empty()) return r;
        r.text=crumbs[0]; for(size_t i=1;i<crumbs.size();++i) r.text+=" \xe2\x80\xba "+crumbs[i]; return r;
    }
    if (el=="std/Switch") {
        auto label=kind_prop(p,"label","title"); if(label.empty()) return r;
        bool on=false; bool has=false; if(p.is_object()) for(const char* k:{"on"}) if(p.contains(k)&&p[k].is_boolean()){ on=p[k].get<bool>(); has=true; break; }
        r.text=label+(has?(on?" [on]":" [off]"):""); auto d=kind_prop(p,"description"); if(!d.empty()) r.text+=" \xe2\x80\x94 "+d; return r;
    }
    if (el=="std/Person") {
        auto name=kind_prop(p,"name","unix"); if(name.empty()) return r;
        auto detail=kind_prop(p,"detail"); r.text=name; if(!detail.empty()) r.text+=" \xc2\xb7 "+detail; return r;
    }
    if (el=="std/Sources") {
        if(!p.is_object()||!p.contains("items")||!p["items"].is_array()) { if(kids.empty()) return r; r.text=kids[0]; for(size_t i=1;i<kids.size();++i) r.text+="\n"+kids[i]; return r; }
        int n=0; for(auto& s:p["items"]){ if(n>=20) break; auto t=kind_prop(s,"title","label"); auto u=kind_prop(s,"url","domain"); if(t.empty()) t=u; if(t.empty()) continue; if(n) r.text+="\n"; r.text+="["+std::to_string(++n)+"] "+t; if(!u.empty()&&u!=t) r.text+=" \xe2\x80\x94 "+u; } if(n==0) return r; return r;
    }
    if (el=="std/Icon") { auto n=kind_prop(p,"name","icon"); if(n.empty()) return r; auto l=kind_prop(p,"label"); r.text="\xe2\x97\x86 "+n+(l.empty()?"":" \xe2\x80\x94 "+l); return r; }
    if (el=="std/Code") {
        // The wire says `source`, with `title` heading it.
        auto code=kind_prop(p,"source"); auto title=kind_prop(p,"title"); if(code.empty()) return r; r.text=(title.empty()?"":title+"\n")+code; return r;
    }
    if (el=="std/Artifact") {
        auto name=kind_prop(p,"title"); auto file=kind_prop(p,"caption"); if(name.empty()&&file.empty()) return r; r.text=name+(file.empty()?"":" \xe2\x80\x94 "+file); return r;
    }
    return r;
}
inline std::string native_text_from_tree(const std::string& el, const nlohmann::json& tree){ return native_from_tree(el,tree).text; }
} // namespace api::elements
