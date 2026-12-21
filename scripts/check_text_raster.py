#!/usr/bin/env python3
"""No label in Hanabi is a GPU image.

A blurred text shadow, a stroke, a gradient fill or a squeeze doesn't draw
from the font atlas in this library. The renderer rasterises the line into
textures of its own -- a mask plus a blurred copy for a halo -- and caches
them by line. That cache holds 64 lines and parks evicted handles in a
retired list until the next render pass, so a single frame isn't bounded by
it at all: a Multiplex over lava exhausted Sokol's image, view and sampler
pools on labels a few dozen pixels wide, and scrolling kept minting more.
afterhours_gaps.md #672 has the mechanism, including the stroke cache whose
retired textures nobody ever releases.

util/gpu_mem.h counts text at zero handles when it adds up what the app may
hold, and that row is only true while nothing here asks for a raster. This
checker is what keeps it true, because the next halo will look like one
innocent config call and will pass every headless script whose fixture
clusters its timestamps.

A hard text shadow is fine and isn't listed: it's a second copy from the
shared atlas, which is exactly what ecs/text_halo.h does.

--selftest plants each spelling so the checker can't quietly stop matching.
"""

from __future__ import annotations

import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Every spelling that reaches text_effect::draw_raster_layers or
# text_stroke::outline_text. `blur_radius` is here because a TextShadow
# aggregate can set it without naming blurred().
RASTER = re.compile(
    r"TextShadow::blurred|TextShadow::soft|with_text_stroke|"
    r"with_text_effects|TextEffects\b|TextStroke\b|TextGradient\b|"
    r"TextChromatic\b|\.blur_radius\s*=|text_effect::|text_stroke::"
)


def check(root: Path) -> list[str]:
    problems = []
    for path in sorted((root / "src").rglob("*")):
        if path.suffix not in {".h", ".cpp", ".mm"} or not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        for number, line in enumerate(
                path.read_text(errors="replace").splitlines(), 1):
            if line.lstrip().startswith(("//", "*", "/*")):
                continue
            if RASTER.search(line):
                problems.append(
                    f"{rel}:{number}: rasterised text ({line.strip()}) -- a "
                    "distinct label becomes GPU images the library cache "
                    "doesn't bound within a frame (afterhours_gaps.md #672, "
                    "ecs/text_halo.h)")
    return problems


def selftest() -> int:
    spellings = [
        "cfg.with_text_shadow(TextShadow::blurred(c, 0.75f, 0, 0));",
        "cfg.with_text_shadow(TextShadow::soft());",
        "cfg.with_text_stroke(c, 2.0f);",
        "cfg.with_text_effects(effects);",
        "TextEffects e;",
        "shadow.blur_radius = 4.0f;",
        "text_effect::draw_layers(f, t, p, s, 1, c, {}, e);",
    ]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "src").mkdir()
        for i, line in enumerate(spellings):
            (root / "src" / f"f{i}.h").write_text(line + "\n")
        (root / "src" / "ok.h").write_text(
            "// TextShadow::blurred in a comment is documentation\n"
            "cfg.with_text_shadow(TextShadow::with_color(c, 0, 0));\n")
        problems = check(root)
    if len(problems) != len(spellings):
        print(f"check_text_raster --selftest: FAIL, {len(problems)} of "
              f"{len(spellings)} planted spellings caught")
        for problem in problems:
            print(f"  {problem}")
        return 1
    print("check_text_raster --selftest: ok "
          f"({len(spellings)} spellings caught, hard shadow left alone)")
    return 0


def main(argv: list[str]) -> int:
    if "--selftest" in argv:
        return selftest()
    problems = check(ROOT)
    for problem in problems:
        print(problem)
    if problems:
        print(f"check_text_raster: FAIL ({len(problems)})")
        return 1
    print("check_text_raster: ok (no label is a GPU image)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
