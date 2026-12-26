#!/usr/bin/env python3
"""Generate src/system/library/pinyin_data.c and pinyin_data.h.

The input is pinyin.txt from mozillazg/pinyin-data, the readings of every CJK
ideograph with their tone marks. Only the first reading of each code point is
used: the ordering files a character under one reading, and a polyphone is
filed under the reading the data lists first.

    python3 tools/gen_pinyin.py path/to/pinyin.txt
    python3 tools/gen_pinyin.py --check path/to/pinyin.txt

--check writes nothing and fails when the committed files differ from what the
script makes.

The exact upstream is written into the notice at the top of pinyin_data.c: the
repository, the commit (UPSTREAM_COMMIT) and the SHA-256 of the pinyin.txt that
was read, so that the data can be reproduced.
"""

import argparse
import hashlib
import re
import sys
from pathlib import Path

UPSTREAM_REPO = "https://github.com/mozillazg/pinyin-data"
UPSTREAM_COMMIT = "5294a278fbb187bd8fe966b7e83151e0416f22b3"

# The CJK block the table covers, contiguously: Extension A and the Unified
# Ideographs. Everything a Chinese title is realistically written in is here;
# the supplementary planes (Extension B and beyond, four bytes in UTF-8) are
# left out and sort past Z as they did before.
FIRST = 0x3400
LAST = 0x9FFF

OUT_DIR = Path(__file__).resolve().parent.parent / "src" / "system" / "library"

# The MIT licence of pinyin-data, copied as it is in its LICENSE file: the data
# below is a derived work and carries the notice with it.
LICENSE = """\
The MIT License (MIT)

Copyright (c) 2016 mozillazg

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
"""

# Tone marks and the two spellings of u-umlaut, reduced to the letters a pinyin
# input would have typed: "lǜ" -> "lv", "nǚ" -> "nv". The umlaut keeps its own
# letter v rather than folding to u, so lü stays on its own after lu.
FOLD = {
    "ā": "a", "á": "a", "ǎ": "a", "à": "a",
    "ē": "e", "é": "e", "ě": "e", "è": "e",
    "ī": "i", "í": "i", "ǐ": "i", "ì": "i",
    "ō": "o", "ó": "o", "ǒ": "o", "ò": "o",
    "ū": "u", "ú": "u", "ǔ": "u", "ù": "u",
    "ǖ": "v", "ǘ": "v", "ǚ": "v", "ǜ": "v", "ü": "v", "ê": "e",
    "ń": "n", "ň": "n", "ǹ": "n", "ḿ": "m",
}

ENTRY_RE = re.compile(r"U\+([0-9A-Fa-f]+):\s*([^#\n]+)")


def normalise(reading):
    """Lower-case ASCII letters only, or None if the reading has anything else."""
    out = []
    for ch in reading.strip().lower():
        if ch in FOLD:
            out.append(FOLD[ch])
        elif "a" <= ch <= "z":
            out.append(ch)
        else:
            return None
    return "".join(out)


def read_readings(path):
    """code point -> first reading as ASCII, for every code point in range."""
    readings = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        match = ENTRY_RE.match(line)
        if not match:
            sys.exit("cannot parse line: %r" % line)
        code = int(match.group(1), 16)
        if code < FIRST or code > LAST:
            continue
        first = match.group(2).split(",")[0]
        reading = normalise(first)
        if not reading:
            sys.exit("unexpected reading for U+%04X: %r" % (code, first))
        readings[code] = reading
    return readings


def upstream_text(source_bytes):
    lines = [UPSTREAM_REPO]
    if UPSTREAM_COMMIT:
        lines.append("commit " + UPSTREAM_COMMIT)
    lines.append("pinyin.txt, SHA-256 " + hashlib.sha256(source_bytes).hexdigest())
    return "\n".join(" *   " + line for line in lines)


def build(readings, upstream):
    # Syllables sorted bytewise and stored once, each ending in a NUL. The index
    # holds one plus the syllable's number, so zero says "no reading".
    syllables = sorted(set(readings.values()), key=lambda s: s.encode("ascii"))
    number = {s: i + 1 for i, s in enumerate(syllables)}

    offsets = []
    at = 0
    for syllable in syllables:
        offsets.append(at)
        at += len(syllable) + 1
    syllables_size = at
    if syllables_size > 0xFFFF or len(syllables) > 0xFFFF:
        sys.exit("the syllable table no longer fits 16-bit offsets")

    index = [number[readings[code]] if code in readings else 0 for code in range(FIRST, LAST + 1)]

    out = []
    out.append("/*\n")
    out.append(" * pinyin_data.c: the tone-less pinyin reading of every CJK ideograph.\n")
    out.append(" *\n")
    out.append(" * Generated by tools/gen_pinyin.py from pinyin.txt of mozillazg/pinyin-data.\n")
    out.append(" * Do not edit.\n")
    out.append(" *\n")
    out.append(" * Upstream:\n")
    out.append(upstream + "\n")
    out.append(" *\n")
    out.append(" * The data is distributed under the MIT License:\n")
    out.append(" *\n")
    for line in LICENSE.rstrip("\n").split("\n"):
        out.append(" * " + line + "\n" if line else " *\n")
    out.append(" */\n\n")
    out.append('#include "pinyin_data.h"\n\n')
    out.append("// clang-format off\n\n")
    out.append("// Indexed by code point minus PINYIN_FIRST_CODEPOINT: 0 for a character\n")
    out.append("// with no reading, otherwise one plus its syllable in PINYIN_OFFSETS.\n")
    out.append("const uint16_t PINYIN_INDEX[PINYIN_INDEX_COUNT] = {\n")
    for i in range(0, len(index), 16):
        out.append("\t" + ", ".join(str(v) for v in index[i:i + 16]) + ",\n")
    out.append("};\n\n")
    out.append("// Lower-case ASCII without tone marks, each syllable ending in a NUL.\n")
    out.append("const char PINYIN_SYLLABLES[PINYIN_SYLLABLES_SIZE] =\n")
    for syllable in syllables:
        out.append('\t"%s" "\\0"\n' % syllable)
    out.append("\t;\n\n")
    out.append("// Where each syllable starts in PINYIN_SYLLABLES.\n")
    out.append("const uint16_t PINYIN_OFFSETS[PINYIN_SYLLABLE_COUNT] = {\n")
    for i in range(0, len(offsets), 12):
        out.append("\t" + ", ".join(str(v) for v in offsets[i:i + 12]) + ",\n")
    out.append("};\n\n")
    out.append("// clang-format on\n")
    data_c = "".join(out)

    data_h = """\
// Generated by tools/gen_pinyin.py from pinyin.txt of mozillazg/pinyin-data.
// Do not edit. See the notice at the top of pinyin_data.c.
#ifndef PINYIN_DATA_H
#define PINYIN_DATA_H

#include <stdint.h>

#define PINYIN_FIRST_CODEPOINT 0x%04X
#define PINYIN_LAST_CODEPOINT 0x%04X
#define PINYIN_INDEX_COUNT %d
#define PINYIN_SYLLABLE_COUNT %d
#define PINYIN_SYLLABLES_SIZE %d

// clang-format off

// One entry per code point from PINYIN_FIRST_CODEPOINT to PINYIN_LAST_CODEPOINT.
extern const uint16_t PINYIN_INDEX[PINYIN_INDEX_COUNT];
// Every syllable once, NUL-terminated, lower-case ASCII without tone marks.
extern const char PINYIN_SYLLABLES[PINYIN_SYLLABLES_SIZE];
// Where each syllable starts in PINYIN_SYLLABLES.
extern const uint16_t PINYIN_OFFSETS[PINYIN_SYLLABLE_COUNT];

// clang-format on

#endif
""" % (FIRST, LAST, len(index), len(syllables), syllables_size)
    return data_c, data_h


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", type=Path, help="pinyin.txt")
    ap.add_argument("--check", action="store_true", help="write nothing; fail if the committed files differ")
    args = ap.parse_args()

    if not UPSTREAM_COMMIT:
        print("warning: UPSTREAM_COMMIT is empty; the notice names the file's SHA-256 only", file=sys.stderr)
    raw = args.source.read_bytes()
    data_c, data_h = build(read_readings(args.source), upstream_text(raw))
    targets = {OUT_DIR / "pinyin_data.c": data_c, OUT_DIR / "pinyin_data.h": data_h}
    bad = 0
    for path, content in targets.items():
        if args.check:
            if not path.exists() or path.read_text(encoding="utf-8") != content:
                print("differs: %s" % path)
                bad += 1
        else:
            path.write_text(content, encoding="utf-8", newline="\n")
            print("wrote %s" % path)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
