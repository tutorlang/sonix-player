#ifndef NETEASECACHE_H
#define NETEASECACHE_H

#include <stdbool.h>
#include <stddef.h>

#include "src/system/streaming/netease.h"

// NetEase tracks downloaded to the card and played while they arrive.
// The file name is the song id, the quality tag and .mp3 (<id>.<tag>.mp3, or
// the plain <id>.mp3 before a tag was set); the container inside may be MP3 or
// FLAC (the decoder looks at the bytes, not the extension). Beside it go
// <file>.tags (metadata), <stem>.lrc (lyrics) and <stem>.jpg (cover), which the
// normal metadata, lyrics and cover readers already understand. A <file>.done
// marker is written once the download finished in full: without it a file left
// over from an interrupted download is not mistaken for a complete one.

#define NETEASECACHE_DIR ".local/netease-cache"
// A single track may be this large. Not 2 GiB: a 32-bit long stops just short
// of it, and a Hi-Res FLAC is tens of megabytes, not hundreds.
#define NETEASECACHE_MAX_BYTES (1900L * 1024L * 1024L)

void neteasecache_set_root(const char *sd_root);
// The quality tag (netease_quality_tag()) every cache file name carries from
// now on; empty keeps the plain <id>.mp3. Set it before anything asks for a
// path, and again whenever the setting changes.
void neteasecache_set_variant(const char *tag);
bool neteasecache_ready(void);
const char *neteasecache_dir(void);
bool neteasecache_owns(const char *path);

// The path a song will occupy, complete or not. Always the same for a given
// id, so a playback queue can be built before any of its tracks is downloaded.
bool neteasecache_path_for(long long id, char *out, size_t size);

// The song id encoded in a cache path (0 when it is not one of ours).
long long neteasecache_id_from_path(const char *path);

// True when the song is already downloaded in full; `out` receives its path.
bool neteasecache_find(long long id, char *out, size_t size);

// Starts downloading a song in the background (unless it is already complete
// or already coming down) and returns its path at once: the player reads the
// growing file through growfile. Must be called from a worker thread. False on
// error with neteasecache_last_error() set.
bool neteasecache_start(long long id, const char *url, const char *type, const netease_track_t *track,
						const char *lyric, const char *cover_url, char *out, size_t size);

// Writes (or completes) the sidecars of a track whose download was started
// without them: tags, lyrics and cover. Safe to call again once the worker
// has fetched them after the audio transfer was already on its way.
void neteasecache_write_sidecars(const char *path, const netease_track_t *track, const char *lyric,
								 const char *cover_url);

const char *neteasecache_last_error(void);

// Any download in flight, 0 when idle.
long long neteasecache_downloading_id(void);
bool neteasecache_is_active(long long id);
void neteasecache_set_network_wanted(bool wanted);
bool neteasecache_network_wanted(void);

// Bytes the cache holds now: audio, sidecars and markers. 0 when empty or the
// card is not there.
long long neteasecache_used_bytes(void);

// The manual clear: removes every cached file that is not being written at
// this moment and returns how many went, or -1 when the card is not there. A
// file already complete may go even while it plays -- the open file keeps its
// bytes until the player closes it.
int neteasecache_clear(void);

// Removes downloaded tracks and their sidecars (shutdown, update, reset).
void neteasecache_clear_on_exit(void);

#endif /* NETEASECACHE_H */
