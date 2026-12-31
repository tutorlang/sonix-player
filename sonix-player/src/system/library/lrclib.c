#include "lrclib.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "src/system/streaming/netease.h"

// Lyrics come from NetEase Cloud Music (music.163.com): a search by the tags
// of the local track, then /api/song/lyric for each candidate that has words.
// The record types and function names below are the ones the lyrics picker was
// written against, so its pages did not have to change when the source did.

// How many search hits to ask for. The first is almost always the song, but a
// few more cover remixes, live versions and the occasional cover version.
#define LYRICS_CANDIDATES 8
// Enough for any real LRC; the longest timed lyrics are well under this.
#define LYRICS_TEXT_MAX 65536

static bool looks_synced(const char *text) {
	for (const char *p = text; (p = strchr(p, '[')) != NULL; p++) {
		const char *q = p + 1;
		if (!isdigit((unsigned char)*q)) {
			continue;
		}
		while (isdigit((unsigned char)*q)) {
			q++;
		}
		if (*q == ':') {
			return true;
		}
	}
	return false;
}

lrclib_result_t lrclib_search(const char *title, const char *artist, const char *album, int duration_secs,
							  lrclib_record_t **records, int *count) {
	*records = NULL;
	*count = 0;
	if (!title || !title[0]) {
		return LRCLIB_NO_TAGS;
	}

	// NetEase's search takes one free-text query. "title artist" is what their
	// own clients send and it ranks the exact song first.
	char query[600];
	if (artist && artist[0]) {
		snprintf(query, sizeof(query), "%.150s %.80s", title, artist);
	} else {
		snprintf(query, sizeof(query), "%.150s", title);
	}

	netease_track_t *hits = calloc(LYRICS_CANDIDATES, sizeof(*hits));
	if (!hits) {
		return LRCLIB_NETWORK;
	}
	int hit_count = netease_search(query, hits, LYRICS_CANDIDATES);
	if (hit_count < 0) {
		fprintf(stderr, "netease-lyrics: search failed: %s\n", netease_last_error());
		free(hits);
		return LRCLIB_NETWORK;
	}
	if (hit_count == 0) {
		free(hits);
		fprintf(stderr, "netease-lyrics: '%s' by '%s': no search hits\n", title, artist ? artist : "");
		return LRCLIB_NOT_FOUND;
	}

	char *lyric = malloc(LYRICS_TEXT_MAX);
	if (!lyric) {
		free(hits);
		return LRCLIB_NETWORK;
	}

	lrclib_record_t *list = NULL;
	int found = 0;
	bool instrumental = false;
	for (int i = 0; i < hit_count; i++) {
		lyric[0] = '\0';
		if (!netease_song_lyric(hits[i].id, lyric, LYRICS_TEXT_MAX) || !lyric[0]) {
			continue;
		}
		if (!looks_synced(lyric) && (strstr(lyric, "纯音乐") || strstr(lyric, "没有填词"))) {
			instrumental = true;
			continue;
		}
		lrclib_record_t *grown = realloc(list, sizeof(*list) * (size_t)(found + 1));
		if (!grown) {
			break;
		}
		list = grown;
		lrclib_record_t *r = &list[found];
		memset(r, 0, sizeof(*r));
		r->text = malloc(strlen(lyric) + 1);
		if (!r->text) {
			break;
		}
		strcpy(r->text, lyric);
		r->synced = looks_synced(lyric);
		snprintf(r->track, sizeof(r->track), "%s", hits[i].title);
		snprintf(r->artist, sizeof(r->artist), "%s", hits[i].artist);
		snprintf(r->album, sizeof(r->album), "%s", hits[i].album);
		r->duration = hits[i].duration;
		found++;
	}

	free(lyric);
	free(hits);

	if (found == 0) {
		free(list);
		lrclib_result_t result = instrumental ? LRCLIB_INSTRUMENTAL : LRCLIB_NOT_FOUND;
		fprintf(stderr, "netease-lyrics: '%s' by '%s': %d\n", title, artist ? artist : "", (int)result);
		return result;
	}

	// Same preference as before: a match in length, timed words, the same album.
	// NetEase ranks by relevance already, and the insertion sort is stable, so
	// equally good hits keep that order.
	for (int i = 1; i < found; i++) {
		lrclib_record_t moving = list[i];
		int score = 0;
		if (duration_secs > 0 && moving.duration > 0) {
			int off = abs(moving.duration - duration_secs);
			if (off <= 2) {
				score += 1000;
			}
			score += off < 99 ? 99 - off : 0;
		}
		if (moving.synced) {
			score += 200;
		}
		if (album && album[0] && strcasecmp(moving.album, album) == 0) {
			score += 100;
		}
		int j = i;
		while (j > 0) {
			lrclib_record_t *prev = &list[j - 1];
			int prev_score = 0;
			if (duration_secs > 0 && prev->duration > 0) {
				int off = abs(prev->duration - duration_secs);
				if (off <= 2) {
					prev_score += 1000;
				}
				prev_score += off < 99 ? 99 - off : 0;
			}
			if (prev->synced) {
				prev_score += 200;
			}
			if (album && album[0] && strcasecmp(prev->album, album) == 0) {
				prev_score += 100;
			}
			if (prev_score >= score) {
				break;
			}
			list[j] = list[j - 1];
			j--;
		}
		list[j] = moving;
	}

	fprintf(stderr, "netease-lyrics: '%s' by '%s': %d records\n", title, artist ? artist : "", found);
	*records = list;
	*count = found;
	return LRCLIB_OK;
}

void lrclib_free(lrclib_record_t *records, int count) {
	if (!records) {
		return;
	}
	for (int i = 0; i < count; i++) {
		free(records[i].text);
	}
	free(records);
}

// "<dir>/<file name without its extension>.lrc".
static bool lrc_path_for(const char *path, char *out, size_t size) {
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	const char *dot = strrchr(base, '.');
	size_t stem = dot && dot != base ? (size_t)(dot - path) : strlen(path);
	int n = snprintf(out, size, "%.*s.lrc", (int)stem, path);
	return n > 0 && (size_t)n < size;
}

// Written to a temporary name and renamed, so a card pulled halfway leaves no
// half file for lyrics_load() to find.
bool lrclib_save(const char *path, const char *text) {
	char target[1100], temp[1110];
	if (!path || !text || !lrc_path_for(path, target, sizeof(target))) {
		return false;
	}
	snprintf(temp, sizeof(temp), "%s.part", target);
	FILE *f = fopen(temp, "wb");
	if (!f) {
		return false;
	}
	size_t len = strlen(text);
	bool ok = fwrite(text, 1, len, f) == len;
	if (ok && len > 0 && text[len - 1] != '\n') {
		ok = fputc('\n', f) != EOF;
	}
	ok = fflush(f) == 0 && ok;
	ok = fsync(fileno(f)) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(temp, target) != 0) {
		unlink(temp);
		fprintf(stderr, "netease-lyrics: could not write %s\n", target);
		return false;
	}
	fprintf(stderr, "netease-lyrics: saved %s (%zu bytes)\n", target, len);
	return true;
}
