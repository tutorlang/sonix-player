// The lookup of pinyin readings in pydict_data.c.
//
// A reading is matched one of two ways, the way a phone's Chinese keyboard
// offers candidates: the key that equals it exactly (a syllable, or a word
// whose full pinyin has been typed), and the keys that start with it, one
// candidate each (the commonest word of each) as the word is still being
// typed. The exact key's candidates come first.

#include "pydict.h"

#include "pydict_data.h"

#include <stdint.h>
#include <string.h>

// The key of entry `i`, NUL-terminated, out of the flat key table.
static const char *entry_key(int i) { return PYDICT_KEYS + PYDICT_ENTRIES[i].key; }

// The value list of entry `i`: candidates joined by "/".
static const char *entry_val(int i) { return PYDICT_VALS + PYDICT_ENTRIES[i].val; }

// The first entry whose key is not less than `reading`, by bisection.
static int lower_bound(const char *reading) {
	int lo = 0, hi = PYDICT_ENTRY_COUNT;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (strcmp(entry_key(mid), reading) < 0) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return lo;
}

static int count_cands(const char *cands) {
	int count = 1;
	for (; *cands; cands++) {
		if (*cands == '/') {
			count++;
		}
	}
	return count;
}

// The first candidate of a value list, as a length rather than a copy.
static size_t first_cand_len(const char *val, const char **start) {
	const char *slash = strchr(val, '/');
	*start = val;
	return slash ? (size_t)(slash - val) : strlen(val);
}

// True when the first candidate of `val` is already on offer: either one of the
// exact key's candidates, or that of a prefix entry picked before it. A word
// filed under several readings of a polyphone (最大 under zuida and zuidai)
// would otherwise be shown twice in the strip, the second time as a prefix.
static bool first_cand_known(const pydict_hit_t *hit, const char *val, const char *exact_cands) {
	const char *cand = NULL;
	size_t cand_len = first_cand_len(val, &cand);
	if (exact_cands) {
		for (const char *p = exact_cands; *p;) {
			const char *slash = strchr(p, '/');
			size_t len = slash ? (size_t)(slash - p) : strlen(p);
			if (len == cand_len && memcmp(p, cand, len) == 0) {
				return true;
			}
			if (!slash) {
				break;
			}
			p = slash + 1;
		}
	}
	for (int i = 0; i < hit->prefix_count; i++) {
		const char *other = entry_val(hit->prefix_entries[i]);
		const char *o = NULL;
		size_t olen = first_cand_len(other, &o);
		if (olen == cand_len && memcmp(o, cand, olen) == 0) {
			return true;
		}
	}
	return false;
}

bool pydict_lookup(const char *reading, pydict_hit_t *hit) {
	if (!reading || !reading[0] || !hit) {
		return false;
	}
	size_t len = strlen(reading);
	if (len > PYDICT_READING_CHARS) {
		return false;
	}

	hit->exact = NULL;
	hit->exact_count = 0;
	hit->prefix_count = 0;

	int at = lower_bound(reading);
	int start = at;
	if (at < PYDICT_ENTRY_COUNT && strcmp(entry_key(at), reading) == 0) {
		hit->exact = entry_val(at);
		hit->exact_count = count_cands(hit->exact);
		start = at + 1; // the key itself is not one of the longer ones
	}

	// The keys starting with the reading follow it, bytewise. Of all of them
	// keep the PYDICT_PREFIX_KEYS heaviest, in frequency order: a short prefix
	// matches many keys and the strip's first pages should hold the words
	// people actually type.
	for (int i = start; i < PYDICT_ENTRY_COUNT; i++) {
		if (strncmp(entry_key(i), reading, len) != 0) {
			break;
		}
		uint32_t freq = PYDICT_ENTRIES[i].freq;
		if (hit->prefix_count == PYDICT_PREFIX_KEYS && freq <= PYDICT_ENTRIES[hit->prefix_entries[PYDICT_PREFIX_KEYS - 1]].freq) {
			continue; // lighter than every one kept; equal keeps the earlier key
		}
		if (first_cand_known(hit, entry_val(i), hit->exact)) {
			continue; // the same word is already on offer
		}
		int pos = hit->prefix_count < PYDICT_PREFIX_KEYS ? hit->prefix_count : PYDICT_PREFIX_KEYS - 1;
		while (pos > 0 && PYDICT_ENTRIES[hit->prefix_entries[pos - 1]].freq < freq) {
			hit->prefix_entries[pos] = hit->prefix_entries[pos - 1];
			pos--;
		}
		hit->prefix_entries[pos] = i;
		if (hit->prefix_count < PYDICT_PREFIX_KEYS) {
			hit->prefix_count++;
		}
	}
	return hit->exact_count > 0 || hit->prefix_count > 0;
}

int pydict_candidate_count(const pydict_hit_t *hit) {
	if (!hit) {
		return 0;
	}
	return hit->exact_count + hit->prefix_count;
}

// Copies the `skip`-th segment of a "/"-separated list.
static size_t copy_segment(const char *p, int skip, char *out, size_t cap) {
	for (int i = 0; i < skip; i++) {
		const char *slash = strchr(p, '/');
		if (!slash) {
			return 0;
		}
		p = slash + 1;
	}
	const char *end = strchr(p, '/');
	size_t len = end ? (size_t)(end - p) : strlen(p);
	if (len == 0 || len + 1 > cap) {
		return 0;
	}
	memcpy(out, p, len);
	out[len] = '\0';
	return len;
}

size_t pydict_candidate(const pydict_hit_t *hit, int index, char *out, size_t cap) {
	if (cap) {
		out[0] = '\0';
	}
	if (!hit || index < 0 || index >= pydict_candidate_count(hit) || !cap) {
		return 0;
	}
	if (index < hit->exact_count) {
		return copy_segment(hit->exact, index, out, cap);
	}
	// One candidate, the commonest, for each key the reading starts.
	int entry = hit->prefix_entries[index - hit->exact_count];
	return copy_segment(entry_val(entry), 0, out, cap);
}

// True for the ASCII letter at `s`: the letters a pinyin reading is made of.
static bool is_pinyin_letter(char c) { return c >= 'a' && c <= 'z'; }

bool pydict_lookup_before(const char *text, unsigned cursor, unsigned max_chars, pydict_hit_t *hit,
						  char *reading, size_t cap, unsigned *chars) {
	if (!text || !hit || !reading || !chars || max_chars == 0 || cap < (size_t)max_chars + 1) {
		return false;
	}
	if (max_chars > PYDICT_READING_CHARS) {
		max_chars = PYDICT_READING_CHARS;
	}

	// The byte at which the caret stands, found by stepping over `cursor`
	// characters. A cut-off sequence ends the walk rather than running on.
	size_t at = 0;
	for (unsigned seen = 0; seen < cursor; seen++) {
		unsigned char c = (unsigned char)text[at];
		if (!c) {
			return false; // the caret is past the end
		}
		size_t step = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
		for (size_t i = 1; i < step; i++) {
			if (!text[at + i]) {
				return false;
			}
		}
		at += step;
	}

	// The run of lower-case letters before it, newest last.
	unsigned len = 0;
	while (len < max_chars && at > (size_t)len && is_pinyin_letter(text[at - len - 1])) {
		len++;
	}
	if (len == 0) {
		return false;
	}

	memcpy(reading, text + at - len, len);
	reading[len] = '\0';
	if (!pydict_lookup(reading, hit)) {
		reading[0] = '\0';
		return false;
	}
	*chars = len;
	return true;
}
