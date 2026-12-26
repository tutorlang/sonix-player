#ifndef PINYIN_H
#define PINYIN_H

#include <stdint.h>

// The reading a Chinese character is filed under, as tone-less lower-case
// ASCII in the spelling pinyin input uses: "ai", "qing", "lv" for lü.
//
// One reading per character, and only one: a polyphone gets the first reading
// pinyin-data lists for it, so it is filed under that syllable wherever it
// appears. Choosing by the word around it needs a phrase dictionary, which
// this is not.
//
// NULL for anything outside the CJK ideographs the table covers (U+3400 to
// U+9FFF, Extension A and the Unified Ideographs) and for the few characters
// in those blocks with no reading at all.
const char *pinyin_syllable(uint32_t code);

#endif
