#pragma once

// One synthetic transcript, carrying the shapes a real turn has.
//
// Short turns on both sides, a quote-reply, collapsed thinking and tool
// rows behind a run header, then a long answer with headings, bold-lead
// bullets and a nested one, an ordered list, a quote, shell and JSON
// fences, inline code, links, a compact table, a rule, timestamps and the
// completed divider. Every word here is invented for the fixture and every
// address is example.com, so the same content can be rendered anywhere and
// the pictures compared like for like. The mock seeds it under
// HANABI_MESSAGE_FIXTURE_DEMO; nothing in the ordinary catalog carries it.

namespace hanabi::message_fixture {

inline constexpr const char* kTitle = R"MSG(harvest numbers)MSG";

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

}  // namespace hanabi::message_fixture
