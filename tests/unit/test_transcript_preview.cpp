#include <cmath>
#include <cstdio>
#include <string>

#include "../../src/api/ask_history.h"
#include "../../src/api/notice_kinds.h"
#include "../../src/api/wake_detail.h"
#include "../../src/ui/reader_name.h"
#include "../../src/ui/reading_column.h"
#include "../../src/ui/tool_clock.h"
#include "../../src/ui/transcript_chrome.h"
#include "../../src/ui/transcript_metrics.h"
#include "../../src/ui/work_stretch.h"
#include "../../src/util/format.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); ++failures; } } while (0)

static theme::color::Rgb hex(int r,int g,int b){return {r/255.0,g/255.0,b/255.0};}
static bool same(theme::color::Rgb a,int r,int g,int b){auto c=theme::color::to_color(a);return c.r==r&&c.g==g&&c.b==b;}

int main(){
 namespace tr=hanabi::transcript; namespace tc=hanabi::tool_clock;
 // 720 pane: 17 scroller leaves 703; Fit keeps 703, 16+16 insets leave 671.
 CHECK(tr::reading_band(720)==703);
 CHECK(hanabi::reading_column::fit(703)==703);
 CHECK(703-32==671);
 CHECK(tr::lane(671,tr::kReference.message_lane)==536);
 CHECK(tr::lane(671,tr::kReference.thinking_lane)==503);
 CHECK(tr::kReference.bubble_pad_x==12 && tr::kReference.bubble_pad_y==9);
 CHECK(tr::kFooterGap+tr::kFooterVerb==30);
 // Filed metadata answers, flat and over a backdrop.
 const auto night=hex(0x11,0x19,0x23), nightStamp=hex(0xa3,0xad,0xba);
 const auto day=hex(0xf5,0xf8,0xfa), dayStamp=hex(0x5a,0x63,0x72);
 CHECK(same(tr::metadata_ink(nightStamp,night,false),0xa3,0xad,0xba));
 CHECK(same(tr::metadata_ink(nightStamp,night,true),0xe2,0xe6,0xea));
 CHECK(same(tr::metadata_ink(nightStamp,night,true,true),0xb6,0xbe,0xc8));
 CHECK(same(tr::metadata_ink(dayStamp,day,true),0x40,0x46,0x51));
 CHECK(same(tr::metadata_ink(dayStamp,day,true,true),0x57,0x60,0x6f));
 CHECK(tr::initials("Gabe Ochoa",20)=="GO");
 CHECK(tr::initials("Gabe Ochoa",16)=="G");
 CHECK(tr::initials("12345",20).empty());
 CHECK(theme::color::contrast(theme::color::kWhite,tr::avatar_fill("Gabe Ochoa"))>=4.5);
 // The disc's name: an author the wire named, else the reader the
 // backend named, else this Mac's owner. An ordinary thread names no
 // author, which is why every own message drew a generic person.
 CHECK(hanabi::reader::choose("Janet","Fixture","Gabe Ochoa")=="Janet");
 CHECK(hanabi::reader::choose("","Fixture","Gabe Ochoa")=="Fixture");
 CHECK(hanabi::reader::choose("","","Gabe Ochoa")=="Gabe Ochoa");
 CHECK(hanabi::reader::choose("","","").empty());
 CHECK(hanabi::reader::clean_gecos("Gabe Ochoa,,,")=="Gabe Ochoa");
 CHECK(hanabi::reader::clean_gecos("  Gabe Ochoa ,room")=="Gabe Ochoa");
 CHECK(tr::initials(hanabi::reader::choose("","Fixture",""),20)=="F");

 tc::Timing t; t.session_running=true;
 CHECK(tc::caption(t,1000)=="receiving arguments");
 t.session_running=false; CHECK(tc::caption(t,1000)=="Not executed");
 t.intent_ms=1000; t.dispatched_ms=2000; t.timeout_ms=120000;
 CHECK(tc::caption(t,40000).empty());
 CHECK(tc::caption(t,70000).find("taking a while")!=std::string::npos);
 CHECK(tc::caption(t,130000).find("past its 2m limit")!=std::string::npos);
 t.detached_ms=62000; CHECK(tc::caption(t,999000)=="background after 1m 01s");
 CHECK(!tc::failed("bash","failed","nope\n[exit code: 1]"));
 CHECK(tc::failed("bash","failed","[timed out]"));
 CHECK(tc::failed("read","failed","[exit code: 1]"));
 // A settled call's trailing detail is the film's, character for
 // character. The results here are the fixture's own, so a byte count
 // or a duration-only row can't pass by accident.
 CHECK(tc::settled_detail("north = 412\nsouth = 268",4000)=="23 chars \xc2\xb7 4s");
 CHECK(tc::settled_detail("notes/harvest-ledger.md is read-only\n[exit code: 1]",2000)=="51 chars \xc2\xb7 2s");
 CHECK(tc::settled_detail("",4000)=="4s");
 CHECK(tc::settled_detail("abc",0)=="3 chars");
 CHECK(tc::settled_detail("",0).empty());
 CHECK(tc::settled_detail("x",240)=="1 char \xc2\xb7 240ms");
 CHECK(tc::character_count("\xc3\xa9\xc3\xa9")==2);
 CHECK(tc::grouped(1234567)=="1,234,567");
 CHECK(tr::kToolHeaderH==29 && tr::kThinkingHeaderH==27);

 api::AskFacts a; a.kind="approval";
 CHECK(api::ask_history::head(a)=="Waiting for approval");
 a.action="decline"; a.by="user";
 CHECK(api::ask_history::head(a)=="Denied");
 CHECK(api::ask_history::detail(a)=="This was denied, and the tool call was refused.");
 a.action="cancel"; a.by="timeout";
 CHECK(api::ask_history::head(a)=="Timed out");
 CHECK(api::ask_history::detail(a).find("own assumptions")!=std::string::npos);

 using nlohmann::json;
 auto child=api::wake::from_delivery(json{{"subscription",3},{"key",json{{"kind","child"},{"child","c1"},{"outcome","failed"}}},{"body","x"}},json::object(),"probe");
 CHECK(child.label=="sub-agent 'probe' finished (failed)");
 auto timer=api::wake::from_delivery(json{{"subscription",3},{"key",json{{"kind","timer"}}}},json{{"instruction","probe the thing"}});
 CHECK(timer.label=="timer sub-3: \"probe the thing\"");
 auto resume=api::wake::from_delivery(json{{"subscription",3},{"key",json{{"kind","timer"},{"resume",true}}}},json::object());
 CHECK(resume.label.find("scheduled resume")!=std::string::npos);
 auto ev=api::wake::from_delivery(json{{"subscription",17},{"key",json{{"kind","event"},{"source","code_review"},{"event_type","diff.landed"},{"entity","D1"}}}},json::object());
 CHECK(ev.label=="event sub-17: code_review diff.landed D1");

 // One wake row and two runs is one wake: runs are tool groups, so they
 // aren't evidence that another wake happened off the page.
 hanabi::stretch::Facts f; f.runs=2; f.steps=5; f.wakes=1; f.span_ms=3600000;
 CHECK(hanabi::stretch::wake_header(f).find("Woke up 1 time")==0);
 f.wakes=2; f.attributed_wakes=2;
 CHECK(hanabi::stretch::wake_header(f).find("Woke up for 2 subagents")==0);
 f.waiting_ms=90000;
 CHECK(hanabi::stretch::run_line(f).find("Waiting")==0);

 CHECK(api::notice_kinds::one_line("\n \n first \nsecond")=="first");
 std::string many; for(int i=0;i<130;++i)many+="\xc3\xa9";
 const auto folded=api::notice_kinds::one_line(many);
 CHECK(folded.size()==119*2+3);
 // The connecting banner keeps a copy of the thread being asked for,
 // and only that copy. A switch with nothing held keeps the spinner.
 namespace ch=hanabi::transcript_chrome;
 CHECK(ch::load_state(true,true,true,false)==ch::Load::Connecting);
 CHECK(ch::load_state(true,true,false,true)==ch::Load::Connecting);
 CHECK(ch::load_state(true,true,false,false)==ch::Load::Copy);
 CHECK(ch::load_state(true,false,true,false)==ch::Load::Spinner);
 CHECK(ch::load_state(false,false,true,false)==ch::Load::Spinner);
 // The film's own age: a Jun 15 copy read on Dec 20.
 CHECK(ch::updated_label(1781514069,1797795030)=="updated 188d ago");
 CHECK(ch::updated_label(1000,1030)=="updated just now");
 CHECK(ch::updated_label(0,1030).empty());
 // Earlier history: one row, one height. A thread taller than the pane
 // prefetches on open, so Home has a start, and again near the top; one
 // that fits leaves the resting row for the reader.
 CHECK(ch::earlier_state(true,false,false)==ch::Earlier::Load);
 CHECK(ch::earlier_state(true,true,false)==ch::Earlier::Paging);
 CHECK(ch::earlier_state(false,false,false)==ch::Earlier::None);
 CHECK(ch::earlier_h(ch::Earlier::Load)==ch::earlier_h(ch::Earlier::Paging));
 CHECK(ch::earlier_h(ch::Earlier::None)==0);
 CHECK(!ch::should_prefetch(true,false,false,false,true,true,0,600,2000));
 CHECK(!ch::should_prefetch(true,false,false,false,true,false,0,600,500));
 CHECK(ch::should_prefetch(true,false,false,false,true,false,0,600,2000));
 CHECK(!ch::should_prefetch(true,false,false,false,true,false,1300,600,3000));
 CHECK(!ch::should_prefetch(true,true,false,false,true,false,0,600,2000));
 CHECK(ch::should_prefetch(true,false,false,false,true,true,1400,600,2000,true));
 CHECK(!ch::should_prefetch(true,false,false,false,true,true,0,600,500,true));
 // Off refuses both arms -- the open and the approach to the top -- and the
 // row the reader presses doesn't ask this function at all, so earlier_state
 // still offers the load on exactly the thread the prefetch just declined.
 CHECK(!ch::should_prefetch(true,false,false,false,false,false,0,600,2000));
 CHECK(!ch::should_prefetch(true,false,false,false,false,true,1400,600,2000,true));
 CHECK(ch::earlier_state(true,false,false)==ch::Earlier::Load);
 // An empty tail with history behind it pages on its own, once: no
 // scroll geometry exists for the prefetch to read, and the reader's
 // automatic-earlier choice isn't an argument to this function at all.
 // A read in flight goes first, and a pane that already asked leaves
 // the control for the reader instead of asking every frame.
 CHECK(ch::empty_tail_should_page(true,true,false,false,false,false));
 CHECK(!ch::empty_tail_should_page(false,true,false,false,false,false));
 CHECK(!ch::empty_tail_should_page(true,false,false,false,false,false));
 CHECK(!ch::empty_tail_should_page(true,true,true,false,false,false));
 CHECK(!ch::empty_tail_should_page(true,true,false,true,false,false));
 CHECK(!ch::empty_tail_should_page(true,true,false,false,true,false));
 CHECK(!ch::empty_tail_should_page(true,true,false,false,false,true));
 // Only a session with nothing behind its empty rows and no failed
 // fetch earns the empty state. History keeps the paging dots or the
 // control, while a refusal or transport failure keeps its banner.
 CHECK(ch::shows_empty_transcript(true,false,false,false,false));
 CHECK(!ch::shows_empty_transcript(true,true,false,false,false));
 CHECK(!ch::shows_empty_transcript(true,false,true,false,false));
 CHECK(!ch::shows_empty_transcript(true,false,false,true,false));
 CHECK(!ch::shows_empty_transcript(true,false,false,false,true));
 CHECK(!ch::shows_empty_transcript(false,false,false,false,false));
 // The header mark: idle nothing, working the dot, the rest shared.
 using G=ecs::model::StatusGlyph;
 CHECK(ch::header_mark(G::Idle)==ch::HeaderMark::None);
 CHECK(ch::header_mark(G::Running)==ch::HeaderMark::WorkingDot);
 CHECK(ch::header_mark(G::Asking)==ch::HeaderMark::Status);
 CHECK(ch::header_mark(G::Blocked)==ch::HeaderMark::Status);
 CHECK(tr::jump_button_y(40,557)==553);
 CHECK(tr::jump_button_y(76,521)==553);  // a banner moves the top, not the foot
 CHECK(tr::jump_button_y(40,30)==44);
 CHECK(tr::jump_button_x(140)==86 && tr::jump_button_x(40)==4);
 if(failures==0){std::printf("OK\n");return 0;}
 return 1;
}
