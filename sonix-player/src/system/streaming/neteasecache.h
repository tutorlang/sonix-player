#ifndef NETEASECACHE_H
#define NETEASECACHE_H

#include <stdbool.h>
#include <stddef.h>

#include "src/system/streaming/netease.h"

// NetEase tracks downloaded to the card and then played like any other file.
// The file name is the song id plus the real container (.mp3 or .flac); beside
// it go <file>.tags (metadata), <stem>.lrc (lyrics) and <stem>.jpg (cover),
// which the normal metadata, lyrics and cover readers already understand.

#define NETEASECACHE_DIR ".local/netease-cache"
#define NETEASECACHE_MAX_BYTES (512L * 1024L * 1024L)

void neteasecache_set_root(const char *sd_root);
bool neteasecache_ready(void);
const char *neteasecache_dir(void);
bool neteasecache_owns(const char *path);

// True when the song is already downloaded in full; `out` receives its path.
bool neteasecache_find(long long id, char *out, size_t size);

// Downloads a song and writes its sidecars. Blocks until the whole file has
// arrived, then returns its final path in `out`. Must be called from a worker
// thread. False on error with neteasecache_last_error() set.
bool neteasecache_download(long long id, const char *url, const char *type, const netease_track_t *track,
						   const char *lyric, const char *cover_url, char *out, size_t size);

const char *neteasecache_last_error(void);

long long neteasecache_downloading_id(void);
void neteasecache_set_network_wanted(bool wanted);
bool neteasecache_network_wanted(void);

// Removes downloaded tracks and their sidecars (shutdown, update, reset).
void neteasecache_clear_on_exit(void);

#endif /* NETEASECACHE_H */
