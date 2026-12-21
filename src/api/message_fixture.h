#pragma once

// One synthetic transcript, carrying the shapes a real turn has.
//
// Short turns on both sides, attachments, a notice, a quote-reply,
// collapsed thinking and tool rows behind a run header, then a long answer
// with headings, bold-lead bullets and a nested one, an ordered list, a
// quote, shell and JSON fences, inline code, links, a compact table and a
// rule. An element card, an element this build has no renderer for, and
// interrupted and completed dividers finish it. A second, live thread
// carries the same harvest while a run is still in flight: thinking, a
// finished, a failed and a running tool, and a reply stopped inside its
// fence. Every word here is invented for the fixture and every address is
// example.com, so the same content can be rendered anywhere -- the
// reference included -- and the pictures compared like for like. The mock
// seeds the settled threads under HANABI_MESSAGE_FIXTURE_DEMO and the live
// one under HANABI_MESSAGE_LIVE_DEMO; nothing in the ordinary catalog
// carries any of it.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace hanabi::message_fixture {

inline constexpr const char* kTitle = R"MSG(harvest numbers)MSG";

// The settled threads' pinned clock: 2026-06-15T09:01:00Z. Every settled
// stamp is an offset in seconds from here, so a capture's own zone and
// pinned now may spell the footers differently, but the conversation they
// spell is the same one. The live thread is the exception, and has to be:
// a working run reads its elapsed time off the capture clock, so its rows
// are offsets before that moment instead.
inline constexpr std::int64_t kT0 = 1781514060;

inline constexpr const char* kImageName = "north-field.png";
inline constexpr const char* kImageFileId = "900000000000000012";
inline constexpr const char* kNotesName = "harvest-notes.pdf";
inline constexpr const char* kNotesFileId = "900000000000000013";

inline constexpr const char* kNoticeKind = "conversation_lost";
inline constexpr const char* kNotice = R"MSG(The earlier conversation could not be restored onto its replacement host, so this message runs on a fresh conversation.)MSG";

inline constexpr const char* kUserShort = R"MSG(Can you check the harvest numbers?)MSG";

inline constexpr const char* kReplyShort = R"MSG(On it — I'll reconcile the crates first.)MSG";

inline constexpr const char* kUserQuote = R"MSG(> The north field came in at 412 crates.

Does that include the `late` rows, or only what landed before noon? The [field sheet](https://example.com/field-sheet) looks short.)MSG";

inline constexpr const char* kThinking = R"MSG(I should read the ledger first, then count the late rows separately.
The noon cutoff is probably the whole story.)MSG";

inline constexpr const char* kToolRead = R"MSG(notes/harvest-ledger.md)MSG";

inline constexpr const char* kToolReadOut = R"MSG(north = 412
south = 268)MSG";

inline constexpr const char* kToolBash = R"MSG(./count-crates --field north --late)MSG";

inline constexpr const char* kToolBashOut = R"MSG(late rows: 37
[exit code: 0])MSG";

inline constexpr const char* kReplyLong = R"MSG(## The 412 already includes the late rows

The north field landed **412 crates** in total, and `crate_total` counts the 37 late rows rather than listing them twice. The [field notes](https://example.com/field-notes) and https://example.com/ledger agree once you use the *same* cutoff.

- **North field:** 375 crates before noon, then 37 late rows that the sheet appends without changing the total at the top
- **South field:** 268 crates, all before noon, so its two readings were never the ones disagreeing
  - One south pallet was weighed twice; I dropped the second reading
- **Total:** 680 crates across both fields

> Count a crate when it lands, not when somebody writes it down. The writing can happen twice.

1. Read the ledger
2. Counted both fields again
3. Dropped the duplicate pallet

### What I ran

```bash
# one field at a time
for field in north south; do
  ./count-crates --field "$field" --cutoff noon
done
```

The knobs behind that count are small:

```json
{
  "cutoff": "noon",
  "include_late": true,
  "dedupe": 2
}
```

| Field | Before noon | Late | Total |
|---|---:|---:|---:|
| North | 375 | 37 | 412 |
| South | 268 | 0 | 268 |
| Both | 643 | 37 | 680 |

---

#### Bottom line

Nothing's missing. The sheet looked short because it prints the late rows below the total, and a reader scanning for a second number finds the first one again. I'd move the late count into the header and leave the arithmetic alone.)MSG";

inline constexpr const char* kUserThanks = R"MSG(Thanks — that's the number I'll send.)MSG";

inline constexpr const char* kReplyLast = R"MSG(680 it is.)MSG";

// The element card and the unknown element, as the annotated trees the
// server journals. The card's table keeps its numbers as numbers, and its
// actions name their node, so the ladder plans the whole thing natively.
// The widget has no layout and no renderer anywhere: its own text is all
// it carries, which is exactly the fallback a comparison wants in frame.
inline constexpr const char* kCardInstance = "harvest";
inline constexpr const char* kCardTitle = "Harvest total";
inline constexpr const char* kCardProjection =
    "Harvest total\n680 crates across both fields\n"
    "Both fields counted: 100%\nTable: 2 rows (Field, Total, State)";
inline constexpr const char* kCardTree = R"JSON({"t":"std/Card","i":"harvest","o":"Harvest total","p":{"title":"Harvest total","subtitle":"680 crates across both fields"},"c":[
  {"t":"std/Stack","o":"Badges","p":{"direction":"row","gap":"sm"},"c":[
    {"t":"std/Badge","o":"counted","p":{"tone":"ok"},"c":["counted"]},
    {"t":"std/Badge","o":"37 late","p":{"tone":"warn"},"c":["37 late"]},
    {"t":"std/Badge","o":"noon cutoff","p":{"tone":"info"},"c":["noon cutoff"]}]},
  {"t":"std/Progress","o":"Both fields counted: 100%","p":{"label":"Both fields counted","value":100}},
  {"t":"std/Table","o":"Table: 2 rows","p":{"cols":["Field","Total","State"],"rows":[["North",412,"done"],["South",268,"done"]]}},
  {"t":"std/Actions","i":"harvest-actions","o":"Send the total","a":true,"p":{"buttons":[{"id":"send-total","label":"Send the total","tone":"primary"},{"id":"recount","label":"Recount"}]}}
]})JSON";

inline constexpr const char* kWidgetInstance = "gadget";
inline constexpr const char* kWidgetProjection =
    "Scale status: the north scale is warming up";
inline constexpr const char* kWidgetTree =
    R"JSON({"t":"acme/Widget","i":"gadget","o":"Scale status: the north scale is warming up"})JSON";

// ---- The live run --------------------------------------------------------
//
// Offsets are seconds before the capture (the mock owns them, beside the
// seeding). One frame carries every indicator on purpose, so the causality
// isn't product behavior: a real run wouldn't stream prose while a tool is
// still running. The reply stops mid-sentence, with an incomplete table
// row and an unclosed fence, because a finished reply can't show what a
// half-written one reads like.

inline constexpr const char* kLiveUser = R"MSG(Can you recount the north field and show the late rows as they land?)MSG";

inline constexpr const char* kLiveThinking = R"MSG(I should count the late rows separately again, because the noon cutoff was the whole disagreement last time, and then check whether the pallet that was weighed twice is back in the south count before I say anything about the total)MSG";

inline constexpr const char* kLiveEditOut = R"MSG(notes/harvest-ledger.md is read-only
[exit code: 1])MSG";

inline constexpr const char* kLiveBash = R"MSG(./count-crates --field north --late --watch)MSG";

// The trailing newline is part of it: output that is still arriving ends
// where the last line did, not where a result would have trimmed it.
inline constexpr const char* kLiveBashOut = "north: 375 before noon\nlate rows so far: 21\n";

inline constexpr const char* kLiveReply = R"MSG(The recount is landing where the ledger said it would, and the late rows are the only part still moving — so far the north field has

| Field | Before noon | Late |
|---|---:|---:|
| North | 375 | 21 |
| South | 268 |

```bash
./count-crates --field north --late --watch
  late rows: 21 and count)MSG";

// ---- The attached picture ------------------------------------------------
//
// A synthetic 900x500 field, rectangles only, so the thumbnail in a
// comparison is the same picture and never somebody's screenshot. The
// rectangles are written in the bottom-left space they were specified in;
// the encoder flips them into PNG's top-down rows. It's generated here
// rather than committed as a binary because the table below IS the
// fixture -- a reader can check a colour or an edge without decoding
// anything -- and the mock serves the bytes through the durable
// attachment route, which is the path a real sent picture takes.

inline constexpr int kImageW = 900;
inline constexpr int kImageH = 500;

struct FieldRect {
    int x, y, w, h;  // y counts up from the bottom
    std::uint32_t rgb;
};
inline constexpr std::array<FieldRect, 9> kFieldRects{{
    {0, 0, 900, 500, 0x87B5D6},    // sky
    {0, 0, 900, 180, 0x5A7D3C},    // field
    {0, 0, 900, 28, 0x8A7A66},     // road
    {70, 390, 70, 70, 0xF2C14E},   // sun
    {600, 180, 180, 120, 0xA44A3F},  // barn
    {580, 300, 220, 24, 0x6B4A3A},   // roof
    {120, 60, 90, 60, 0xC89B5A},   // crates
    {230, 60, 90, 60, 0xC89B5A},
    {175, 120, 90, 60, 0xB8894A},
}};

namespace detail {

inline void put32(std::string& out, std::uint32_t v) {
    out += static_cast<char>(v >> 24);
    out += static_cast<char>(v >> 16);
    out += static_cast<char>(v >> 8);
    out += static_cast<char>(v);
}

inline std::uint32_t crc32(const std::string& bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (const unsigned char c : bytes) {
        crc ^= c;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xffffffffu;
}

inline void chunk(std::string& out, const char* type, const std::string& body) {
    put32(out, static_cast<std::uint32_t>(body.size()));
    const std::size_t at = out.size();
    out += type;
    out += body;
    put32(out, crc32(out.substr(at)));
}

}  // namespace detail

// The picture as PNG bytes: 8-bit RGB, no filter, stored (uncompressed)
// zlib blocks. Compression would save bytes nobody is short of and cost an
// encoder; a stored block is four lines and every decoder reads it.
inline std::string north_field_png() {
    std::string rows;
    rows.reserve(static_cast<std::size_t>(kImageH) * (1 + kImageW * 3));
    for (int row = 0; row < kImageH; ++row) {
        const int y = kImageH - 1 - row;  // back into the table's space
        rows += '\0';                     // filter: none
        for (int x = 0; x < kImageW; ++x) {
            std::uint32_t rgb = kFieldRects[0].rgb;
            for (const FieldRect& r : kFieldRects)
                if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
                    rgb = r.rgb;
            rows += static_cast<char>(rgb >> 16);
            rows += static_cast<char>(rgb >> 8);
            rows += static_cast<char>(rgb);
        }
    }
    std::string idat = "\x78\x01";  // zlib, no compression window to speak of
    for (std::size_t at = 0; at < rows.size();) {
        const std::size_t n = std::min<std::size_t>(65535, rows.size() - at);
        idat += static_cast<char>(at + n == rows.size() ? 1 : 0);
        idat += static_cast<char>(n);
        idat += static_cast<char>(n >> 8);
        idat += static_cast<char>(~n);
        idat += static_cast<char>(~n >> 8);
        idat.append(rows, at, n);
        at += n;
    }
    std::uint32_t a = 1, b = 0;
    for (const unsigned char c : rows) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    detail::put32(idat, (b << 16) | a);

    std::string out = "\x89PNG\r\n\x1a\n";
    std::string ihdr;
    detail::put32(ihdr, kImageW);
    detail::put32(ihdr, kImageH);
    ihdr.append("\x08\x02\0\0\0", 5);  // 8 bits, RGB, deflate, no interlace
    detail::chunk(out, "IHDR", ihdr);
    detail::chunk(out, "IDAT", idat);
    detail::chunk(out, "IEND", "");
    return out;
}

}  // namespace hanabi::message_fixture
