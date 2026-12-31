#ifndef BIT24_H
#define BIT24_H

#include <stdbool.h>
#include <stddef.h>

// 24bit.net (www.24bit.net), the lossless music catalogue and download site.
//
// The site is a Next.js app in front of its own JSON API at
// https://www.24bit.net/api. Search is POST /api/player/searchOnlineMusicTwo
// with a URL-encoded keyword. The download itself is not an API: a track has
// a page at /music/<type>/<id> (type a = 24bit/192kHz, b = 16bit/44kHz,
// c = 24bit/96kHz) whose server payload carries the item's direct audio URL
// and its LRC text. POST /api/music/getOnlineDownload is the site's gate: it
// counts the day's quota and answers "limit" when it is used up.
//
// Every function talks to the network and blocks. Call them from a worker
// thread, never from the interface thread.

#define BIT24_ID_MAX 48
#define BIT24_NAME_MAX 200
#define BIT24_ALBUM_MAX 200
#define BIT24_URL_MAX 1536
#define BIT24_COVER_MAX 640

typedef struct {
	char id[BIT24_ID_MAX];
	char name[BIT24_NAME_MAX];
	char player[128];
	char album[BIT24_ALBUM_MAX];
	char cover[BIT24_COVER_MAX];
} bit24_song_t;

typedef struct {
	char id[BIT24_ID_MAX];
	char name[BIT24_NAME_MAX];
	char player[128];
	char album[BIT24_ALBUM_MAX];
	char cover[BIT24_COVER_MAX];
	char url[BIT24_URL_MAX];
	char format[16];
	char quality[64];
	char size[32];
	char *lrc;
} bit24_item_t;

void bit24_set_root(const char *sd_root);
const char *bit24_last_error(void);

// Account session, saved beside the player's other settings on the card
// (<sd_root>/.local/bit24.ini). The site's anonymous daily visit quota is low;
// a signed-in account is what makes downloading work beyond a few pages.
bool bit24_login(const char *account, const char *password);
void bit24_logout(void);
bool bit24_logged_in(void);
const char *bit24_account(void);

// Searches the site's online catalogue. Returns how many were written, or -1
// with bit24_last_error() set.
int bit24_search(const char *query, bit24_song_t *out, int max);

// Fetches one quality page (type "a", "b" or "c") and parses the embedded item.
// The page must describe the wanted song (same name and player); the site
// occasionally serves another item for a quality it does not have, and that is
// refused here rather than saved under the wrong name.
bool bit24_detail(const bit24_song_t *song, const char *type, bit24_item_t *out);
void bit24_item_free(bit24_item_t *item);

// Asks the site's quota gate before downloading. On success the item may be
// fetched; false means the site refused, with bit24_last_error() explaining.
bool bit24_allow_download(const bit24_item_t *item, const char *type);

typedef void (*bit24_progress_cb)(long long done, long long total, int percent, void *user);

// Downloads the item into <sd_root>/Music/24bit as
// "<name> - <player>.<format>", with .lrc, .jpg and .tags sidecars. `out`
// receives the final path. `cb` may be NULL.
bool bit24_download(const bit24_item_t *item, bit24_progress_cb cb, void *user, char *out, size_t size);

// True while a download is in flight (holds the power/watchdog checks).
bool bit24_downloading(void);

#endif /* BIT24_H */
