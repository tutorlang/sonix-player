#ifndef PYDICT_H
#define PYDICT_H

#include <stdbool.h>
#include <stddef.h>

// Pinyin to characters and words, with no LVGL and no allocation, so it can be
// tested on a PC (tools/gen_pydict.py writes it). The dictionary is pydict_data.c, kept in flash
// as plain const arrays made by tools/gen_pydict.py: nothing is built at
// start-up and no RAM is used.
//
// The keys are pinyin with no tones and no separators: a syllable for one
// character ("ni"), the readings of a word run together for words ("nihao").
// A reading matches a key exactly, or is a prefix of keys that are longer --
// what has been typed so far of a word ("yiny" finds "yinyue", 音乐).

// The longest candidate that can be handed out, in bytes with the NUL.
#define PYDICT_CAND_MAX 64

// The most letters of a reading the keyboard keeps before the caret.
#define PYDICT_READING_CHARS 32
#define PYDICT_READING_BYTES (PYDICT_READING_CHARS + 1)

// The most keys a prefix offers candidates from. A short prefix matches
// thousands of keys ("zh" about eight thousand, "y" about twelve thousand);
// the ones picked are the heaviest (the commonest word each), so the word one
// means to type is in the first pages. Duplicates are left out: a word filed
// under several readings (最大 as zuida and zuidai) is offered once.
#define PYDICT_PREFIX_KEYS 24

typedef struct {
	const char *exact; // internal: candidates of the key that equals the reading, "/" between them
	int exact_count;
	int prefix_entries[PYDICT_PREFIX_KEYS]; // internal: entries whose key starts with the reading, heaviest first
	int prefix_count;
} pydict_hit_t;

// Look up a reading (lower-case a-z). False when neither a key equals it nor
// any key starts with it.
bool pydict_lookup(const char *reading, pydict_hit_t *hit);

// How many candidates the hit carries: the exact key's, then one (the
// commonest) for each prefix key.
int pydict_candidate_count(const pydict_hit_t *hit);

// Candidate `index` (0 .. pydict_candidate_count()-1) as NUL-terminated UTF-8
// in `out`. The length is returned; 0, and an empty string, for a bad index or
// a `cap` that is too small.
size_t pydict_candidate(const pydict_hit_t *hit, int index, char *out, size_t cap);

// The pinyin letters just before the caret, looked up the way a phone does:
// the run of lower-case a-z before it, up to `max_chars` letters. `text` is the
// whole field and `cursor` the caret counted in characters, as
// lv_textarea_get_cursor_pos() gives it. On a hit, `reading` receives the run
// (NUL-terminated, `cap` bytes, which must hold max_chars + 1) and `chars` how
// many characters of the field it is: the caller replaces those characters
// with a candidate. False when the text before the caret does not end in
// letters, or nothing is known for the run.
bool pydict_lookup_before(const char *text, unsigned cursor, unsigned max_chars, pydict_hit_t *hit,
						  char *reading, size_t cap, unsigned *chars);

#endif /* PYDICT_H */
