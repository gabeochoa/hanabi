#!/usr/bin/env python3
"""Contrast of the ask card's action labels, measured off the committed baselines.

This validates the BASELINES, which validate-screenshots then holds the build
to at 0.0000%: a source change that moves a label lands here one step later,
when its baseline is re-captured.

Boxes are DERIVED, not written down. Hand-placed rectangles drifted onto
neighbouring buttons, and because the ratio is taken from the extreme pixel in
the box, a spill into a brighter neighbour reads BETTER than the label is --
the direction that hides a regression. Each label's glyph run is found by
scanning the row or band it lives in, so a box cannot name one control and
sample another.
"""

import sys
from collections import Counter
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
BASELINES = ROOT / "docs" / "screenshots" / "baselines"
MIN_RATIO = 4.5
MAX_DISABLED_RATIO = 6.0
NOTE_LINE_COVERAGE = 0.95

# One row per baseline: the action row's vertical band, and the labels it
# carries left to right with whether each is disabled. Disabled-vs-enabled is
# compared WITHIN a row -- same card, same theme, same state -- so a disabled
# label can never be checked against an unrelated control's enabled one.
ROWS = [
    # A multi-question form pages one question at a time: page one's
    # primary button is Next (it advances, so it is enabled with nothing
    # answered), not a disabled Submit.
    ("55_ask_card_dark.png", 614, 644, 320, 1040,
     [("Next", False), ("Decline", False)]),
    ("56_ask_card_light.png", 614, 644, 320, 1040,
     [("Next", False), ("Decline", False)]),
    ("59_ask_approval_dark.png", 614, 644, 320, 1040,
     [("Approve", False), ("Deny", False)]),
    ("61_ask_long_approval_dark.png", 614, 644, 320, 1040,
     [("Approve", False), ("Deny", False)]),
    ("63_ask_unanswerable_backend_dark.png", 614, 644, 320, 1040,
     [("Approve", True), ("Deny", True)]),
    ("57_ask_card_narrow_dark.png", 474, 504, 290, 740,
     [("Next", False), ("Decline", False)]),
    ("65_ask_two_questions_narrow_dark.png", 474, 504, 250, 470,
     [("Next", False), ("Next ask", False), ("Decline", False)]),
    # The sidebar takes the rail at 340 now, so the card gets a usable
    # pane and all three actions fit inside it.
    ("66_ask_two_questions_tiny_dark.png", 474, 504, 70, 325,
     [("Next", False), ("Next ask", False), ("Decline", False)]),
]

# The 1100-wide cards sit in the Fit to pane column (807 at a 820 pane), so
# their note band runs 314..1066; the narrow captures are under the floor
# and did not move.
NOTE_ROWS = [
    ("55_ask_card_dark.png", 589, 607, 304, 1056, 1),
    ("56_ask_card_light.png", 589, 607, 304, 1056, 1),
    ("57_ask_card_narrow_dark.png", 449, 467, 244, 716, 1),
    ("58_ask_card_split_dark.png", 571, 610, 240, 620, 2),
    ("60_ask_full_form_narrow_dark.png", 449, 467, 244, 716, 1),
    ("62_ask_with_attachment_narrow_dark.png", 389, 407, 244, 716, 1),
    ("63_ask_unanswerable_backend_dark.png", 589, 607, 304, 1056, 1),
    ("64_ask_wrapped_options_narrow_dark.png", 413, 467, 244, 443, 3),
    ("65_ask_two_questions_narrow_dark.png", 413, 467, 244, 443, 3),
    ("66_ask_two_questions_tiny_dark.png", 430, 467, 70, 310, 2),
    ("69_ask_too_short_approval_dark.png", 130, 148, 304, 1056, 1),
]


# Rows whose own card cannot show both states get their pair from the baseline
# that shows the same control in the other state: an all-disabled row still has
# to be dimmer than the same button enabled elsewhere.
PAIRED = [
    ("63_ask_unanswerable_backend_dark.png", "59_ask_approval_dark.png"),
    ("63_ask_unanswerable_backend_dark.png", "61_ask_long_approval_dark.png"),
]


# The ask card's body labels: the arity hints beside each prompt ("Pick one",
# "Pick any") and the free-text label under the options ("Or write your own
# answer · Other").
#
# They are neither action labels (no button rect to derive a box from) nor
# note lines (they live inside the scrolling body, beside the question they
# belong to), so they get their own table. What is written down is the BAND
# the label sits in -- the same thing ROWS and NOTE_ROWS write down -- and the
# glyph box is DERIVED inside it, so a band cannot name one label and measure
# the control beside it. The hand-written rects this replaces did exactly
# that: the "Other" rect ran through the free-text input's top border.
#
# Every baseline that draws one of these labels is listed. The gate sampled
# two of them, and the same degradation on 57 passed.
#
# They were drawn in text_faint. Measured off these very baselines that was
# 2.59:1 on the dark card and 4.38:1 on the light one -- and the light figure
# is the reason this is a pixel row and not only a token assertion: the token
# pair computes to 4.5024:1, which passes a unit check and still fails on
# screen once the glyph is anti-aliased onto the card.
BODY_LABELS = [
    # One question per page: page one carries q1's "Pick one" and "Other";
    # q2's "Pick any" is on page two, which no baseline opens. The tab row
    # above the question moves every band down.
    ("55_ask_card_dark.png", [
        ("Pick one", 978, 1042, 434, 454),
        ("Other", 328, 520, 542, 559)]),
    ("56_ask_card_light.png", [
        ("Pick one", 978, 1042, 434, 454),
        ("Other", 328, 520, 542, 559)]),
    ("57_ask_card_narrow_dark.png", [
        ("Pick one", 652, 716, 294, 314),
        ("Other", 254, 446, 402, 419)]),
    ("58_ask_card_split_dark.png", [
        ("Pick one", 580, 644, 416, 436),
        ("Other", 314, 500, 524, 541)]),
    ("60_ask_full_form_narrow_dark.png", [
        ("Pick one", 652, 716, 284, 304),
        ("Other", 254, 446, 435, 452)]),
    ("62_ask_with_attachment_narrow_dark.png", [
        ("Pick one", 652, 716, 284, 304)]),
    ("64_ask_wrapped_options_narrow_dark.png", [
        ("Pick one", 379, 443, 284, 304)]),
    ("65_ask_two_questions_narrow_dark.png", [
        ("Pick one", 379, 443, 284, 304)]),
    ("66_ask_two_questions_tiny_dark.png", [
        ("Pick one", 250, 315, 290, 305)]),
]

# What those labels actually measured, on these very baselines, when they were
# drawn in text_faint. NOT the nominal token: the peak glyph pixel comes back
# a shade off it (the light card read 112,112,123 against a 110,110,122 token),
# and the difference decides the verdict -- the token pair computes to
# 4.5024:1 and the pixels came out at 4.38:1. The self-check paints these back
# to prove every row would catch a return to that ink.
FAINT_INK = {
    "55_ask_card_dark.png": (99, 99, 111),
    "56_ask_card_light.png": (112, 112, 123),
    "57_ask_card_narrow_dark.png": (99, 99, 111),
    "58_ask_card_split_dark.png": (99, 99, 111),
    "60_ask_full_form_narrow_dark.png": (99, 99, 111),
    "62_ask_with_attachment_narrow_dark.png": (99, 99, 111),
    "64_ask_wrapped_options_narrow_dark.png": (99, 99, 111),
    "65_ask_two_questions_narrow_dark.png": (99, 99, 111),
    "66_ask_two_questions_tiny_dark.png": (99, 99, 111),
}


def body_label_box(image, x0, x1, y0, y1):
    """The label's own glyph run inside the band: everything unlike the fill."""
    x1 = min(x1, image.size[0])
    y1 = min(y1, image.size[1])
    pixels = [image.getpixel((x, y))
              for x in range(x0, x1) for y in range(y0, y1)]
    fill = Counter(pixels).most_common(1)[0][0]
    cols = []
    rows = []
    for x in range(x0, x1):
        for y in range(y0, y1):
            pixel = image.getpixel((x, y))
            if sum(abs(pixel[c] - fill[c]) for c in range(3)) > 18:
                cols.append(x)
                rows.append(y)
    if not cols:
        return fill, None
    return fill, (min(cols), max(cols) + 1, min(rows), max(rows) + 1)


def body_label_measure(image, x0, x1, y0, y1):
    fill, box = body_label_box(image, x0, x1, y0, y1)
    if box is None:
        return fill, None, None, None
    pixels = [image.getpixel((x, y))
              for x in range(box[0], box[1]) for y in range(box[2], box[3])]
    ink = max(pixels, key=lambda p: abs(luminance(p) - luminance(fill)))
    return fill, box, ink, contrast(ink, fill)


def body_label_failures(name, rows):
    found = []
    for label, box, ratio, ink in rows:
        if box is None:
            found.append(
                f"{name} body label {label!r} has no ink in its band — the "
                "label moved, or the card no longer draws it")
            continue
        if ratio < MIN_RATIO:
            found.append(
                f"{name} body label {label!r} ink {ink} is {ratio:.2f}:1, "
                f"below {MIN_RATIO}:1")
    return found


def body_label_self_check():
    """Repainting ANY body label in the old faint ink must be rejected."""
    for name, boxes in BODY_LABELS:
        faint = FAINT_INK[name]
        for label, x0, x1, y0, y1 in boxes:
            image = Image.open(BASELINES / name).convert("RGB").copy()
            fill, box, _, clean = body_label_measure(image, x0, x1, y0, y1)
            if box is None:
                raise SystemExit(
                    f"ask-contrast body-label self-check: {name} {label!r} "
                    "has no ink in its band")
            if clean < MIN_RATIO:
                raise SystemExit(
                    f"ask-contrast body-label self-check: {name} {label!r} is "
                    f"already {clean:.2f}:1 before tampering")
            for x in range(box[0], box[1]):
                for y in range(box[2], box[3]):
                    if image.getpixel((x, y)) != fill:
                        image.putpixel((x, y), faint)
            _, _, _, dimmed = body_label_measure(image, x0, x1, y0, y1)
            if dimmed >= MIN_RATIO:
                raise SystemExit(
                    f"ask-contrast body-label self-check: {name} {label!r} "
                    f"repainted in the old faint ink still measures "
                    f"{dimmed:.2f}:1, so the row would not catch a revert")


def luminance(color):
    def channel(value):
        v = value / 255.0
        return v / 12.92 if v <= 0.03928 else ((v + 0.055) / 1.055) ** 2.4

    return (0.2126 * channel(color[0]) + 0.7152 * channel(color[1]) +
            0.0722 * channel(color[2]))


def stands_out(fill, card):
    return sum(abs(fill[c] - card[c]) for c in range(3))


def contrast(a, b):
    la, lb = luminance(a), luminance(b)
    if la < lb:
        la, lb = lb, la
    return (la + 0.05) / (lb + 0.05)


def button_rects(image, y0, y1, x0, card_fill):
    """The action row's buttons: columns differing from the card's own fill."""
    width, height = image.size
    y1 = min(y1, height)
    hit = []
    for x in range(x0, width):
        column = [image.getpixel((x, y)) for y in range(y0, y1)]
        hit.append(any(
            sum(abs(p[c] - card_fill[c]) for c in range(3)) > 18
            for p in column))

    runs = []
    start = None
    for offset, inked in enumerate(hit):
        x = x0 + offset
        if inked and start is None:
            start = x
        if not inked and start is not None:
            runs.append([start, x])
            start = None
    if start is not None:
        runs.append([start, width])

    merged = []
    for run in runs:
        if merged and run[0] - merged[-1][1] < 6:
            merged[-1][1] = run[1]
        else:
            merged.append(run)
    return [tuple(r) for r in merged if r[1] - r[0] >= 28]


def button_extent(image, box, seed_y, card_fill):
    def differs(y):
        return any(
            sum(abs(image.getpixel((x, y))[c] - card_fill[c])
                for c in range(3)) > 18
            for x in range(box[0] + 2, box[1] - 2))

    top = seed_y
    while top > 0 and differs(top - 1):
        top -= 1
    bottom = seed_y
    while bottom + 1 < image.size[1] and differs(bottom + 1):
        bottom += 1
    return top, bottom + 1


def measure(image, box, y0, y1):
    pixels = [image.getpixel((x, y))
              for x in range(box[0] + 2, box[1] - 2)
              for y in range(y0 + 2, min(y1, image.size[1]) - 2)]
    fill = Counter(pixels).most_common(1)[0][0]
    ink = max(pixels, key=lambda p: abs(luminance(p) - luminance(fill)))
    return fill, ink, contrast(ink, fill)


def note_fill(image, y0, y1, x0, x_right):
    return Counter(
        image.getpixel((x, y))
        for x in range(x0, min(x_right, image.size[0]))
        for y in range(y0, min(y1, image.size[1]))).most_common(1)[0][0]


def note_lines(image, y0, y1, x0, x_right, card_fill):
    right = min(x_right, image.size[0])
    base = luminance(card_fill)
    rows = []
    run = None
    for y in range(y0, min(y1, image.size[1])):
        peak = None
        for x in range(x0, right):
            pixel = image.getpixel((x, y))
            if sum(abs(pixel[c] - card_fill[c]) for c in range(3)) <= 18:
                continue
            if peak is None or abs(luminance(pixel) - base) > abs(
                    luminance(peak) - base):
                peak = pixel
        if peak is None:
            run = None
            continue
        if run is None:
            run = [y, y, peak]
            rows.append(run)
            continue
        run[1] = y
        if abs(luminance(peak) - base) > abs(luminance(run[2]) - base):
            run[2] = peak
    return [(top, bottom, ink, contrast(ink, card_fill))
            for top, bottom, ink in rows]


def ink_span(color, card_fill):
    return sum((color[c] - card_fill[c]) ** 2 for c in range(3)) ** 0.5


def note_ink(rows, card_fill):
    return max((r[2] for r in rows), default=None,
               key=lambda p: ink_span(p, card_fill))


def note_failures(name, rows, card_fill, expected):
    found = []
    if len(rows) != expected:
        found.append(
            f"{name}: the note draws {len(rows)} line(s) where {expected} "
            "are reserved — a sentence is cut, or a reserved row is blank")
    ink = note_ink(rows, card_fill)
    if ink is None:
        return found
    span = ink_span(ink, card_fill)
    ratio = contrast(ink, card_fill)
    if ratio < MIN_RATIO:
        found.append(
            f"{name} note ink {ink} is {ratio:.2f}:1, below {MIN_RATIO}:1")
    for top, bottom, line_ink, line_ratio in rows:
        coverage = ink_span(line_ink, card_fill) / span
        if coverage < NOTE_LINE_COVERAGE:
            found.append(
                f"{name} note line y {top}..{bottom} reaches only "
                f"{coverage:.2f} of the note's own ink {ink} — it is drawn in "
                f"a dimmer ink, worth {line_ratio:.2f}:1")
    return found


def note_self_check():
    """Erasing, dimming, or shaving one line of the caveat must be rejected."""
    name, y0, y1, x0, x_right, expected = next(
        r for r in NOTE_ROWS if r[0].startswith("66_"))
    image = Image.open(BASELINES / name).convert("RGB").copy()
    card_fill = note_fill(image, y0, y1, x0, x_right)
    before = note_lines(image, y0, y1, x0, x_right, card_fill)
    if len(before) != expected:
        raise SystemExit(
            f"ask-contrast note self-check: {name} draws {len(before)} note "
            f"lines, not the {expected} the table claims")
    for x in range(x0, min(x_right, image.size[0])):
        for y in range(y1 - 18, y1):
            image.putpixel((x, y), card_fill)
    after = note_lines(image, y0, y1, x0, x_right, card_fill)
    if len(after) >= len(before):
        raise SystemExit(
            "ask-contrast note self-check: erasing the caveat's last line left "
            f"the measured count at {len(after)}, so a cut sentence would pass")

    dimmed = Image.open(BASELINES / name).convert("RGB").copy()
    for x in range(x0, min(x_right, dimmed.size[0])):
        for y in range(y0, y1):
            pixel = dimmed.getpixel((x, y))
            if sum(abs(pixel[c] - card_fill[c]) for c in range(3)) <= 18:
                continue
            dimmed.putpixel((x, y), tuple(
                (pixel[c] + card_fill[c]) // 2 for c in range(3)))
    if not note_failures(name, note_lines(dimmed, y0, y1, x0, x_right,
                                          card_fill), card_fill, expected):
        raise SystemExit(
            "ask-contrast note self-check: a note halfway to its own "
            f"background passed, which the {MIN_RATIO}:1 floor must reject")

    shaved = Image.open(BASELINES / name).convert("RGB").copy()
    top, bottom = before[1][0], before[1][1]
    for x in range(x0, min(x_right, shaved.size[0])):
        for y in range(top, bottom + 1):
            pixel = shaved.getpixel((x, y))
            if sum(abs(pixel[c] - card_fill[c]) for c in range(3)) <= 18:
                continue
            shaved.putpixel((x, y), tuple(
                card_fill[c] + round((pixel[c] - card_fill[c]) * 0.94)
                for c in range(3)))
    rows = note_lines(shaved, y0, y1, x0, x_right, card_fill)
    if len(rows) != expected:
        raise SystemExit(
            "ask-contrast note self-check: shaving one line moved the measured "
            f"count to {len(rows)}, so the coverage floor is untested")
    if not note_failures(name, rows, card_fill, expected):
        raise SystemExit(
            "ask-contrast note self-check: a note line shaved to 0.94 of its "
            "note's own ink passed, so a line dimmer than the rest of its note "
            "would ship")


def self_check():
    """The ceiling must reject a disabled label repainted bright."""
    row = "63_ask_unanswerable_backend_dark.png"
    y0, y1, x0, card_right = next(
        (r[1], r[2], r[3], r[4]) for r in ROWS if r[0] == row)
    image = Image.open(BASELINES / row).convert("RGB").copy()
    card_fill = Counter(
        image.getpixel((x, y0 + 1)) for x in range(x0, image.size[0])
    ).most_common(1)[0][0]
    boxes = [b for b in button_rects(image, y0, y1, x0, card_fill)
             if b[1] <= card_right]
    if not boxes:
        raise SystemExit("ask-contrast self-check: no button to tamper")
    painted = 0
    for x in range(boxes[0][0] + 2, boxes[0][1] - 2):
        for y in range(y0 + 2, y1 - 2):
            pixel = image.getpixel((x, y))
            if sum(abs(pixel[c] - card_fill[c]) for c in range(3)) > 90:
                image.putpixel((x, y), (255, 255, 255))
                painted += 1
    if painted == 0:
        raise SystemExit("ask-contrast self-check: found no label to tamper")
    _, _, ratio = measure(image, boxes[0], y0, y1)
    if ratio <= MAX_DISABLED_RATIO:
        raise SystemExit(
            f"ask-contrast self-check: a white disabled label measured "
            f"{ratio:.2f}:1, which the {MAX_DISABLED_RATIO}:1 ceiling would "
            "accept")


def main():
    failures = []
    total = 0
    by_control = {}
    fills = {}
    inks = {}
    cards = {}
    for name, y0, y1, x0, card_right, labels in ROWS:
        path = BASELINES / name
        if not path.exists():
            raise SystemExit(f"ask-contrast: missing baseline {name}")
        image = Image.open(path).convert("RGB")
        card_fill = Counter(
            image.getpixel((x, y0 + 1)) for x in range(x0, image.size[0])
        ).most_common(1)[0][0]
        detected = button_rects(image, y0, y1, x0, card_fill)
        cards[name] = card_fill
        runs = [r for r in detected if r[1] <= card_right]
        if len(runs) != len(labels):
            failures.append(
                f"{name}: found {len(runs)} action buttons inside the card "
                f"(of {len(detected)} runs), expected {len(labels)} "
                f"({', '.join(l for l, _ in labels)})")
            continue

        measured = []
        for (label, disabled), box in zip(labels, runs):
            top, bottom = button_extent(image, box, y0 + 4, card_fill)
            fill, ink, ratio = measure(image, box, top, bottom)
            total += 1
            print(f"  {name.split('_')[0]:>3} {label:<9} "
                  f"x={box[0]}..{box[1]} fill={fill} ink={ink} -> {ratio:.2f}:1")
            # Disabled labels have their own ceiling and paired check below;
            # holding them to the enabled floor too made the two rules fight.
            if not disabled and ratio < MIN_RATIO:
                failures.append(
                    f"{name} {label} is {ratio:.2f}:1, below {MIN_RATIO}:1")
            if disabled and ratio > MAX_DISABLED_RATIO:
                failures.append(
                    f"{name} disabled {label} is {ratio:.2f}:1, above "
                    f"{MAX_DISABLED_RATIO}:1 — it reads as enabled")
            measured.append((label, disabled, ratio))
            by_control[(name, label)] = ratio
            fills[(name, label)] = fill
            inks[(name, label)] = ink

        dim = [m for m in measured if m[1]]
        lit = [m for m in measured if not m[1]]

        for label, _, ratio in dim:
            for other, _, other_ratio in lit:
                if ratio >= other_ratio:
                    failures.append(
                        f"{name}: disabled {label} ({ratio:.2f}) is not dimmer "
                        f"than enabled {other} ({other_ratio:.2f})")

    notes = 0
    for name, y0, y1, x0, x_right, expected in NOTE_ROWS:
        path = BASELINES / name
        if not path.exists():
            raise SystemExit(f"ask-contrast: missing baseline {name}")
        image = Image.open(path).convert("RGB")
        card_fill = note_fill(image, y0, y1, x0, x_right)
        rows = note_lines(image, y0, y1, x0, x_right, card_fill)
        notes += len(rows)
        ink = note_ink(rows, card_fill)
        span = ink_span(ink, card_fill) if ink is not None else 0.0
        block = contrast(ink, card_fill) if ink is not None else 0.0
        print(f"  {name.split('_')[0]:>3} note      "
              f"{len(rows)}/{expected} line(s) ink {block:.2f}:1 " +
              " ".join(
                  f"[{top}..{bottom} {ratio:.2f}:1 "
                  f"cov {ink_span(line_ink, card_fill) / span:.2f}]"
                  for top, bottom, line_ink, ratio in rows))
        failures.extend(note_failures(name, rows, card_fill, expected))

    labels = 0
    for name, boxes in BODY_LABELS:
        path = BASELINES / name
        if not path.exists():
            raise SystemExit(f"ask-contrast: missing baseline {name}")
        image = Image.open(path).convert("RGB")
        rows = []
        for label, x0, x1, y0, y1 in boxes:
            _, box, ink, ratio = body_label_measure(image, x0, x1, y0, y1)
            rows.append((label, box, ratio, ink))
        labels += len(rows)
        print(f"  {name.split('_')[0]:>3} body      " +
              " ".join(
                  f"[{label} x={box[0]}..{box[1]} y={box[2]}..{box[3]} "
                  f"{ratio:.2f}:1]" if box is not None
                  else f"[{label} NOT FOUND]"
                  for label, box, ratio, _ in rows))
        failures.extend(body_label_failures(name, rows))

    for disabled_row, enabled_row in PAIRED:
        dim = {label for (row, label) in by_control if row == disabled_row}
        lit = {label for (row, label) in by_control if row == enabled_row}
        shared = sorted(dim & lit)
        if not shared:
            failures.append(
                f"{disabled_row}: no control in common with {enabled_row}")
            continue
        for label in shared:
            off_fill = fills[(disabled_row, label)]
            on_fill = fills[(enabled_row, label)]
            if stands_out(on_fill, cards[enabled_row]) > 24:
                if stands_out(off_fill, cards[disabled_row]) > 24:
                    failures.append(
                        f"{label} disabled on {disabled_row} keeps the filled "
                        f"look it has enabled on {enabled_row}")
            elif luminance(inks[(disabled_row, label)]) >= luminance(
                    inks[(enabled_row, label)]):
                failures.append(
                    f"{label} disabled on {disabled_row} is not dimmer than "
                    f"enabled on {enabled_row}")

    if failures:
        print("\nask-contrast: FAIL", file=sys.stderr)
        for text in failures:
            print(f"  {text}", file=sys.stderr)
        raise SystemExit(1)
    print(f"ask-contrast: PASS ({total} action labels, each >= {MIN_RATIO}:1 "
          f"with every disabled one dimmer than its enabled pair and under "
          f"{MAX_DISABLED_RATIO}:1, boxes derived from each button rect; "
          f"{notes} note lines across {len(NOTE_ROWS)} notes, each note's "
          f"ink >= {MIN_RATIO}:1 measured at its best-covered pixel and every "
          f"line drawn in that same ink to within "
          f"{1.0 - NOTE_LINE_COVERAGE:.0%} coverage; "
          f"{labels} body labels across {len(BODY_LABELS)} cards, each "
          f">= {MIN_RATIO}:1, boxes derived from each label's own glyph run)")


if __name__ == "__main__":
    self_check()
    note_self_check()
    body_label_self_check()
    main()
