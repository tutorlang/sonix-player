#include "pinyin.h"

#include "pinyin_data.h"

#include <stddef.h>

const char *pinyin_syllable(uint32_t code) {
	if (code < PINYIN_FIRST_CODEPOINT || code > PINYIN_LAST_CODEPOINT) {
		return NULL;
	}
	uint16_t index = PINYIN_INDEX[code - PINYIN_FIRST_CODEPOINT];
	if (index == 0) {
		return NULL;
	}
	return PINYIN_SYLLABLES + PINYIN_OFFSETS[index - 1];
}
