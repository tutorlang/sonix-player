#!/usr/bin/env python3
"""Generate src/system/input/pydict_data.c and pydict_data.h.

The data is the pinyin input dictionary of the on-screen keyboard:

  * single characters, from mozillazg/pinyin-data: the readings of
    kHanyuPinlu.txt (the modern frequency dictionary's readings of the 3,800
    commonest characters) where it has the character, and every reading of
    pinyin.txt otherwise, so a common character is filed only under readings it
    is actually read with while a rare one is reachable by any of them. Every
    character of the CJK block is in the dictionary, the rare ones behind the
    common ones;
  * words of two or more characters, from mozillazg/phrase-pinyin-data
    (large_pinyin.txt), keeping every word that also has a jieba frequency
    (about 133,000 of its 411,000 entries);
  * words of two to six characters that jieba knows and phrase-pinyin-data does
    not (DERIVED_MIN_FREQ and up), with the reading spelled out from their
    characters when every one of them is unambiguous;
  * the order of the candidates, from the word frequencies of fxsjy/jieba.

All three are MIT licensed; their notices are copied into pydict_data.c.
Only entries with a reading made of a-z (tones removed, u-umlaut written v)
are kept, so the keyboard's Latin rows can type every key as it is.

    python3 tools/gen_pydict.py path/to/pinyin-data/pinyin.txt \\
        path/to/phrase-pinyin-data/pinyin.txt path/to/jieba/dict.txt
    python3 tools/gen_pydict.py --check ... (the same three files)

--check writes nothing and fails when the committed files differ from what the
script makes.

The exact upstreams are written into the notice at the top of pydict_data.c;
the commits and the SHA-256 of the files read are pinned below so the data can
be reproduced byte for byte.
"""

import argparse
import hashlib
import re
import sys
import unicodedata
from pathlib import Path

PINYIN_REPO = "https://github.com/mozillazg/pinyin-data"
PINYIN_COMMIT = "5294a278fbb187bd8fe966b7e83151e0416f22b3"
PINYIN_SHA256 = "5242bb4fb1efe352a9eeda8276c00cb6a503560f2c4a579382e9e2691e9846dc"
KHANYU_SHA256 = "260ef08aef066ae5e798ed9933e305094d03a87a5d0bcbced6d740cb9084f2f8"

PHRASE_REPO = "https://github.com/mozillazg/phrase-pinyin-data"
PHRASE_COMMIT = "99b9fa87503f6598c94dd7c083c170b71675410b"
PHRASE_SHA256 = "6d88cd05ad11fcd4f855eea2a5a9c639a3c2edc3ea754d2ab402ba128dbe3d2b"

FREQ_REPO = "https://github.com/fxsjy/jieba"
FREQ_COMMIT = "67fa2e36e72f69d9134b8a1037b83fbb070b9775"
FREQ_SHA256 = "7197c3211ddd98962b036cdf40324d1ea2bfaa12bd028e68faa70111a88e12a8"

OUT_DIR = Path(__file__).resolve().parent.parent / "src" / "system" / "input"

# The longest pinyin key a candidate may have, in letters. The keyboard keeps
# a run of at most this many letters before the caret (keyboard.c).
KEY_CHARS_MAX = 32
# Candidates offered per key. A syllable such as "yi" has hundreds of
# characters; the strip pages through the commonest first. 128 brings in the
# rarer characters of a syllable too (print names and the like), which 48 did
# not reach.
CANDS_PER_KEY = 128
# The words kept, by jieba frequency. large_pinyin.txt has over 400,000
# entries but only about 133,000 of them carry a jieba frequency at all; this
# keeps every one of those, the long tail included (singer and band names,
# places, compounds). The entries with no frequency are unnamed rare
# compounds: they are left out, being better typed character by character.
PHRASE_WORDS = 140000
# Words jieba knows but phrase-pinyin-data does not, added with a reading put
# together from their characters, are kept from this frequency up: about
# 49,000 words. That takes the dictionary's data from 1.2 to about 5 megabytes,
# which is what the 5 MB of headroom in the R1 rootfs partition allows; the
# tail below it (140,000 more words) would not fit.
DERIVED_MIN_FREQ = 5
# A word with several characters of more than one reading is filed under each
# combination, up to this many; past that it is left out, the combinations
# being more flash than the word is worth.
DERIVED_MAX_KEYS = 8
# Characters jieba gives no frequency to (the rare ones outside the common
# 11,500 or so) are still filed, at this weight, so a syllable can reach them
# behind the common characters when the strip is paged that far.
RARE_CHAR_FREQ = 1

# The CJK block pinyin-data covers, as in tools/gen_pinyin.py.
FIRST = 0x3400
LAST = 0x9FFF

# The notices of the three data sets, copied as they are in their LICENSE
# files. The data below is a derived work and carries them with it.
def read_license(path):
    text = Path(path).read_text(encoding="utf-8").replace("\r\n", "\n").strip()
    if not text.isascii():
        sys.exit("the license text in %s is not ASCII" % path)
    return text


def c_block_comment(text):
    return "/*\n" + "\n".join((" * " + line).rstrip() for line in text.split("\n")) + "\n */"


# The u-umlaut is written v on a phone keypad, before NFD would turn its
# diaeresis into a combining mark that the tone stripping below drops.
U_UMLAUT = "\u00fc\u01d6\u01d8\u01da\u01dc"


def reading_letters(reading):
    """Tone marks off, u-umlaut as v, lower case; '' unless only a-z is left."""
    text = reading.strip().lower().replace("u:", "v")
    for ch in U_UMLAUT:
        text = text.replace(ch, "v")
    text = unicodedata.normalize("NFD", text)
    text = "".join(c for c in text if unicodedata.category(c) != "Mn")
    return text if re.fullmatch(r"[a-z]+", text) else ""


def read_pinyin(path):
    """char -> [reading, ...] from pinyin-data's pinyin.txt."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or ":" not in line:
            continue
        left, right = line.split(":", 1)
        if not left.startswith("U+"):
            continue
        try:
            code = int(left[2:], 16)
        except ValueError:
            continue
        if code < FIRST or code > LAST:
            continue
        reads = []
        for item in right.split("#")[0].split(","):
            letters = reading_letters(item)
            if letters and letters not in reads:
                reads.append(letters)
        if reads:
            out[chr(code)] = reads
    return out


def read_khanyu(path):
    """char -> [reading, ...] from kHanyuPinlu.txt: the readings a common
    character is read with, rare literary readings left out."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or ":" not in line:
            continue
        left, right = line.split(":", 1)
        if not left.startswith("U+"):
            continue
        try:
            ch = chr(int(left[2:], 16))
        except ValueError:
            continue
        reads = []
        for item in right.split("#")[0].split(","):
            letters = reading_letters(item)
            if letters and letters not in reads:
                reads.append(letters)
        if reads:
            out[ch] = reads
    return out


def read_phrases(path):
    """word -> pinyin key (no separators), from phrase-pinyin-data's large_pinyin.txt."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or ":" not in line:
            continue
        word, pinyin = line.split(":", 1)
        word = word.strip()
        if len(word) < 2 or len(word) > 6 or not all("\u4e00" <= c <= "\u9fff" for c in word):
            continue
        parts = [reading_letters(part) for part in pinyin.split()]
        if not parts or not all(parts):
            continue
        key = "".join(parts)
        if len(key) <= KEY_CHARS_MAX and word not in out:
            out[word] = key
    return out


def read_freqs(path):
    """word -> frequency, from jieba's dict.txt (the largest line for a word)."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if len(parts) < 2 or not parts[1].isdigit():
            continue
        word, freq = parts[0], int(parts[1])
        if word not in out or freq > out[word]:
            out[word] = freq
    return out


def build_entries(pinyin_path, phrase_path, freq_path, khanyu_path):
    pinyin = read_pinyin(pinyin_path)
    khanyu = read_khanyu(khanyu_path)
    phrases = read_phrases(phrase_path)
    freqs = read_freqs(freq_path)

    # key -> list of (freq, candidate)
    entries = {}

    def add(key, cand, freq):
        entries.setdefault(key, []).append((freq, cand))

    # Every character of the block, with or without a frequency: the rare ones
    # carry RARE_CHAR_FREQ so they sort behind the common characters of their
    # syllable instead of being missing from it. A character outside the
    # frequency dictionary files every reading pinyin-data knows, not just the
    # first: 晟 is cheng and sheng, and only one of them would have been found.
    for ch, reads in pinyin.items():
        if not ("\u4e00" <= ch <= "\u9fff"):
            continue
        freq = freqs.get(ch) or RARE_CHAR_FREQ
        for read in khanyu.get(ch, reads):
            if len(read) <= KEY_CHARS_MAX:
                add(read, ch, freq)

    # The commonest words first; an empty key is not a word.
    ranked = sorted(((freqs[w], w, key) for w, key in phrases.items() if freqs.get(w)), key=lambda t: (-t[0], t[1]))
    for freq, word, key in ranked[:PHRASE_WORDS]:
        add(key, word, freq)

    # large_pinyin.txt is heavy on compounds and gaps on the everyday part of
    # the language: 最大, 来说, 一位, 很多 are not in it at all. Those words the
    # frequency dictionary knows, so they are added with a reading spelled out
    # from their own characters. A character that can be read more than one way
    # (的 de/di, 行 xing/hang) files the word under every reading it has, so
    # the key the typist means is always one of them -- 我的 under wo-de, not
    # only under a guess. Words with too many such characters are left out
    # rather than spelled out in combinations; a word the phrase data gives a
    # reading for is never touched.
    readings_of = {}
    for ch, reads in pinyin.items():
        modern = khanyu.get(ch)
        readings_of[ch] = modern if modern else reads

    spelled = 0
    for word, freq in freqs.items():
        if freq < DERIVED_MIN_FREQ or not (2 <= len(word) <= 6) or word in phrases:
            continue
        if not all("\u4e00" <= c <= "\u9fff" for c in word):
            continue
        choices = [readings_of.get(c) for c in word]
        if not all(choices):
            continue
        combos = 1
        for c in choices:
            combos *= len(c)
        if combos > DERIVED_MAX_KEYS:
            continue
        keys = [""]
        for c in choices:
            keys = [k + r for k in keys for r in c]
        keys = [k for k in keys if len(k) <= KEY_CHARS_MAX]
        if not keys:
            continue
        for key in keys:
            add(key, word, freq)
        spelled += 1
    print("words spelled from their characters: %d" % spelled)

    keys = sorted(entries, key=lambda k: k.encode("utf-8"))
    values = []
    weights = []
    for key in keys:
        seen, cands, top = set(), [], 0
        for freq, cand in sorted(entries[key], key=lambda t: (-t[0], -len(t[1]), t[1])):
            if cand in seen:
                continue
            seen.add(cand)
            cands.append(cand)
            if len(cands) == 1:
                top = freq
            if len(cands) >= CANDS_PER_KEY:
                break
        values.append("/".join(cands))
        weights.append(top)
    return keys, values, weights


HEADER = """\
/*
 * pydict_data.c: the pinyin dictionary of the Chinese input mode.
 *
 * Generated by tools/gen_pydict.py. Do not edit.
 *
 * Upstreams:
{upstream}
 *
 * The licenses of the three data sets, copied as they are in their LICENSE
 * files:
 */

{notices}

#include "pydict_data.h"

// clang-format off

// Keys: a pinyin reading (a syllable for one character, the readings of a word
// run together for words), lower-case a-z, no tones, u-umlaut written v. Each
// key ends in a NUL. Sorted bytewise, which is what the bisection in pydict.c
// relies on.
const char PYDICT_KEYS[{keys_size}] =
{keys};

// Candidates, "/" between them, a NUL at the end. The commonest first, at most
// {cands_per_key} per key. Each candidate is UTF-8: a character or a word.
const char PYDICT_VALS[{vals_size}] =
{vals};

// Each entry's freq is the frequency of its first candidate. A prefix pick
// takes the entries starting with the typed letters, the highest freq first.
const pydict_entry_t PYDICT_ENTRIES[PYDICT_ENTRY_COUNT] = {{
{entries}
}};

// clang-format on
"""

DATA_H = """\
// Generated by tools/gen_pydict.py from mozillazg/pinyin-data,
// mozillazg/phrase-pinyin-data and fxsjy/jieba.
// Do not edit. See the notices at the top of pydict_data.c.
#ifndef PYDICT_DATA_H
#define PYDICT_DATA_H

#include <stdint.h>

// clang-format off

#define PYDICT_ENTRY_COUNT {entry_count}
#define PYDICT_KEY_BYTES {keys_size}
#define PYDICT_VAL_BYTES {vals_size}

typedef struct {{
\tuint32_t key; // offset into PYDICT_KEYS
\tuint32_t val; // offset into PYDICT_VALS
\tuint32_t freq; // the frequency of the first candidate: the key's weight for prefix picks
}} pydict_entry_t;

extern const char PYDICT_KEYS[PYDICT_KEY_BYTES];
extern const char PYDICT_VALS[PYDICT_VAL_BYTES];
extern const pydict_entry_t PYDICT_ENTRIES[PYDICT_ENTRY_COUNT];

// clang-format on

#endif
"""


def string_lines(items):
    for item in items:
        if '"' in item or "\\" in item:
            sys.exit("unexpected quote or backslash in %r" % item)
    return "".join('\t"%s" "\\0"\n' % item for item in items)


def make_outputs(pinyin_path, phrase_path, freq_path, khanyu_path, licenses):
    for path, expect in ((pinyin_path, PINYIN_SHA256), (khanyu_path, KHANYU_SHA256),
                         (phrase_path, PHRASE_SHA256), (freq_path, FREQ_SHA256)):
        got = hashlib.sha256(path.read_bytes()).hexdigest()
        if got != expect:
            sys.exit("%s: SHA-256 %s does not match the pinned %s" % (path, got, expect))

    keys, values, weights = build_entries(pinyin_path, phrase_path, freq_path, khanyu_path)

    key_off, offset = [], 0
    for key in keys:
        key_off.append(offset)
        offset += len(key.encode("utf-8")) + 1
    keys_size = offset

    val_off, offset = [], 0
    for val in values:
        val_off.append(offset)
        offset += len(val.encode("utf-8")) + 1
    vals_size = offset

    entries = []
    for i in range(len(keys)):
        entries.append("{%d, %d, %d}" % (key_off[i], val_off[i], weights[i]))
    rows = []
    for i in range(0, len(entries), 3):
        rows.append("\t" + ", ".join(entries[i:i + 3]) + ",\n")

    upstream = "\n".join([
        " *   %s" % PINYIN_REPO,
        " *   commit %s" % PINYIN_COMMIT,
        " *   pinyin.txt, SHA-256 %s" % PINYIN_SHA256,
        " *   kHanyuPinlu.txt, SHA-256 %s" % KHANYU_SHA256,
        " *",
        " *   %s" % PHRASE_REPO,
        " *   commit %s" % PHRASE_COMMIT,
        " *   large_pinyin.txt, SHA-256 %s" % PHRASE_SHA256,
        " *",
        " *   %s" % FREQ_REPO,
        " *   commit %s" % FREQ_COMMIT,
        " *   jieba/dict.txt, SHA-256 %s" % FREQ_SHA256,
    ])
    notices = "\n\n".join(c_block_comment(text) for text in licenses)

    data_c = HEADER.format(upstream=upstream, notices=notices, keys_size=keys_size, vals_size=vals_size,
                           keys=string_lines(keys), vals=string_lines(values),
                           entries="".join(rows), cands_per_key=CANDS_PER_KEY)
    data_h = DATA_H.format(entry_count=len(keys), keys_size=keys_size, vals_size=vals_size)
    if not data_h.isascii():
        sys.exit("the header is not ASCII")
    return data_c, data_h


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pinyin", type=Path, help="pinyin-data/pinyin.txt")
    ap.add_argument("phrases", type=Path, help="phrase-pinyin-data/large_pinyin.txt")
    ap.add_argument("freqs", type=Path, help="jieba/jieba/dict.txt")
    ap.add_argument("--khanyu", type=Path, help="pinyin-data/kHanyuPinlu.txt (default: next to pinyin.txt)")
    ap.add_argument("--licenses", type=Path, nargs=3, metavar=("PINYIN_LICENSE", "PHRASE_LICENSE", "FREQ_LICENSE"),
                    help="the three LICENSE files (default: looked for next to the data)")
    ap.add_argument("--check", action="store_true", help="write nothing; fail if the committed files differ")
    args = ap.parse_args()

    if args.licenses:
        license_paths = args.licenses
    else:
        license_paths = [args.pinyin.parent / "LICENSE", args.phrases.parent / "LICENSE", args.freqs.parent / "LICENSE"]
    licenses = [read_license(p) for p in license_paths]
    khanyu = args.khanyu or (args.pinyin.parent / "kHanyuPinlu.txt")

    data_c, data_h = make_outputs(args.pinyin, args.phrases, args.freqs, khanyu, licenses)
    targets = {OUT_DIR / "pydict_data.c": data_c, OUT_DIR / "pydict_data.h": data_h}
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
