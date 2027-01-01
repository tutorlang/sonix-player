#ifndef NETEASE_H
#define NETEASE_H

#include <stdbool.h>
#include <stddef.h>

// NetEase Cloud Music (music.163.com), the Chinese service.
//
// The API calls are the plain first-party ones the community clients use:
// /api/search/get/web for search, /api/song/enhance/player/url/v1 for a
// track's address at the chosen quality, /api/song/lyric for lyrics and
// /api/song/detail for the cover. A session is a MUSIC_U cookie obtained by
// scanning a QR code; it is kept beside device_config.ini, the same way the
// Tidal session is, because it is far longer than a config value may be.
//
// Every function that talks to the network blocks. Call them from a worker
// thread, never from the GUI thread -- same rule as http.h and tidal.h.

#define NETEASE_TITLE_MAX 200
#define NETEASE_NAME_MAX 128
#define NETEASE_URL_MAX 1536
#define NETEASE_MAX_TRACKS 500
// One search returns at most this many songs: a hundred is what one request of
// the endpoint takes, so searching is a single request and does not burst it
// into answering 操作频繁.
#define NETEASE_SEARCH_LIMIT 100
// How many songs one page of a list carries: a hundred is what a single
// request of the search, artist and song/detail endpoints takes.
#define NETEASE_PAGE_SIZE 100
#define NETEASE_MAX_CHARTS 70
#define NETEASE_MAX_PLAYLISTS 200
#define NETEASE_MAX_LIKED 5000
#define NETEASE_LOGIN_KEY_MAX 192
// Cover URLs are a few dozen characters; this is generous for any of them and
// keeps the per-track struct small enough for a five-hundred-song list.
#define NETEASE_COVER_MAX 512

typedef struct {
	long long id; // 64-bit: song ids are above 2^31 today
	char title[NETEASE_TITLE_MAX];
	char artist[NETEASE_NAME_MAX];
	char album[NETEASE_TITLE_MAX];
	char cover[NETEASE_COVER_MAX];
	int duration; // seconds
} netease_track_t;

// A singer returned by a search of artists (type=100 in the search API).
typedef struct {
	long long id;
	char name[NETEASE_NAME_MAX];
	int song_count; // how many songs the site files under the artist, 0 unknown
} netease_artist_t;

// A record returned by a search of albums (type=10).
typedef struct {
	long long id;
	char name[NETEASE_TITLE_MAX];
	char artist[NETEASE_NAME_MAX];
} netease_album_t;

typedef struct {
	long long id;
	char name[96];
	char update[64];
	int track_count;
} netease_chart_t;

// Loads the saved session. Call once at startup, after config_init().
void netease_init(void);

bool netease_logged_in(void);
const char *netease_display_name(void);
const char *netease_last_error(void);
void netease_logout(void);

typedef struct {
	long long id;
	char name[96];
	int track_count;
	int special; // playlist specialType; 5 is 我喜欢的音乐
} netease_playlist_t;

// Searches songs. Returns how many were written (0 for none), or -1 on error
// with netease_last_error() set.
int netease_search(const char *query, netease_track_t *out, int max);

// The same search over the other kinds the one endpoint answers: artists
// (type=100), albums (type=10) and playlists (type=1000). One request each, at
// most NETEASE_SEARCH_LIMIT entries. -1 with netease_last_error() on failure.
#define NETEASE_MAX_ARTISTS 50
#define NETEASE_MAX_ALBUMS 50
int netease_search_artists(const char *query, netease_artist_t *out, int max);
int netease_search_albums(const char *query, netease_album_t *out, int max);
int netease_search_playlists(const char *query, netease_playlist_t *out, int max);

// One artist's songs (the site's own order: its most played first), a page of
// at most a hundred ids per call. Needs no session.
int netease_artist_songs(long long artist, netease_track_t *out, int max);

// One album's songs, in running order.
int netease_album_songs(long long album, netease_track_t *out, int max);

// The songs in the account's own cloud drive (我的音乐云盘): what the user
// uploaded, which plays at the bitrate of the uploaded file -- the one place a
// free account hears FLAC. Needs a signed-in session; -1 with the reason set.
int netease_cloud_songs(netease_track_t *out, int max);

// One page of the same lists, for the pages that fetch as the user scrolls:
// `offset` songs in, at most `max` (a hundred is one request). Returns how many
// were written; fewer than `max` means the list has ended. -1 with
// netease_last_error() on failure. The full-list functions above read the same
// lists from the start to the end.
int netease_search_page(const char *query, int offset, netease_track_t *out, int max);
int netease_artist_songs_page(long long artist, int offset, netease_track_t *out, int max);
int netease_playlist_songs_page(long long playlist, int offset, netease_track_t *out, int max);
int netease_liked_songs_page(int offset, netease_track_t *out, int max);
int netease_cloud_songs_page(int offset, netease_track_t *out, int max);

// Daily recommendations. With a signed-in session this asks for the day's
// personal list; without one it falls back to the public new-song picks so the
// page still has something to play. Returns how many were written, or -1.
int netease_recommend(netease_track_t *out, int max);

// The public charts (飙升榜, 热歌榜, ...). Returns how many were written, or -1.
int netease_charts(netease_chart_t *out, int max);

// The songs of one chart, by the chart's playlist id.
int netease_chart_songs(long long id, netease_track_t *out, int max);

// The address of a song at the chosen quality (see the ladder below). `type`
// receives "mp3" or "flac". False on
// error, with the reason in netease_last_error(): no URL, a trial-only clip,
// or a format this player does not play.
bool netease_song_url(long long id, char *url, size_t url_size, char *type, size_t type_size);

// The cover image URL from the song's detail, empty when there is none.
bool netease_song_cover(long long id, char *out, size_t size);

// The LRC text, empty when the song has no lyrics.
bool netease_song_lyric(long long id, char *out, size_t size);

// QR sign-in. `key` identifies one QR code; show
// https://music.163.com/login?codekey=<key> as a QR code and poll with it.
bool netease_login_begin(char *key, size_t key_size);

// The URL to render as the QR code for a key from netease_login_begin(), with
// the chain id the phone app expects.
void netease_login_qr_url(const char *key, char *out, size_t out_size);

typedef enum {
	NETEASE_LOGIN_WAITING = 0, // 801: not scanned yet
	NETEASE_LOGIN_SCANNED,	   // 802: scanned, waiting for confirmation on the phone
	NETEASE_LOGIN_OK,		   // 803: signed in, session saved
	NETEASE_LOGIN_EXPIRED,	   // 800: QR code expired
	NETEASE_LOGIN_ERROR,	   // request failed or the service said no
} netease_login_state_t;

netease_login_state_t netease_login_poll(const char *key);

// Refreshes the nickname and user id from the signed-in account. Failure
// leaves the session untouched, except when the server answers with no
// account at all: that session is expired, so it is cleared and the error
// says to scan again.
bool netease_refresh_profile(void);

// Re-checks the saved session: first asks the token endpoint for a fresher
// credential (best effort, silently ignored when the endpoint says no), then
// refreshes the profile. Returns true while the session is usable; a session
// the server no longer recognises is cleared.
bool netease_session_check(void);

// The quality ladder, in the server's own level names, lowest first:
// standard (128k), higher (192k), exhigh (320k), lossless (FLAC), hires
// (FLAC, above CD) and jymaster (the top tier the account can reach). The
// server downgrades a request by itself when the account or the track has
// nothing better; netease_song_url() steps further down when a level returns
// no URL at all. The cache keys its files on the level's tag, so changing the
// setting never plays a file fetched at another quality.
#define NETEASE_QUALITY_COUNT 6
// The level strings the API takes: standard, higher, exhigh, lossless, hires,
// jymaster ("" for an index out of range).
const char *netease_quality_level(int index);
// The short label for the settings row and toasts.
const char *netease_quality_label(int index);
// The cache tag for the level.
const char *netease_quality_tag(int index);
// Clamps out-of-range values to the ladder. Callers that own the cache key
// also pass netease_quality_tag() to neteasecache_set_variant().
void netease_set_quality_index(int index);
int netease_quality_index(void);


// The songs in 我喜欢的音乐 (up to NETEASE_MAX_TRACKS, newest first as the
// server lists them). Needs a signed-in session; -1 with the reason set.
int netease_liked_songs(netease_track_t *out, int max);

// The account's own and subscribed playlists. Needs a signed-in session.
int netease_user_playlists(netease_playlist_t *out, int max);

// Any playlist's songs (shared with the charts: a chart is a playlist).
int netease_playlist_songs(long long id, netease_track_t *out, int max);

// Adds or removes a song from 我喜欢的音乐. Returns 1 when the song is liked
// afterwards, 0 when it was un-liked, -1 on error.
int netease_toggle_like(long long id);

#endif /* NETEASE_H */
