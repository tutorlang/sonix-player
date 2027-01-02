#include "neteasepage.h"

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/keyboard.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "neteaseicons.h"
#include "src/system/core/config.h"
#include "src/system/core/utils.h"
#include "src/system/device/power.h"
#include "src/system/decode/growfile.h"
#include "src/system/playback/device_state.h"
#include "src/system/playback/playlist.h"
#include "src/system/streaming/netease.h"
#include "src/system/streaming/neteasecache.h"

// NetEase, front end.
//
// One worker thread handles every network operation: search, daily
// recommendations, charts, resolving and downloading a song, and the two
// halves of QR sign-in. Results come back to
// the GUI thread through gui_post() with a heap-allocated result, so a late
// answer cannot overwrite one that has not been read yet.
//
// Playback starts as soon as the first bytes arrive: the download writes the
// file in place and the normal local-file player reads it through growfile,
// waiting for more when it catches up (the same route podcasts take). The
// queue holds the whole list, so a track ending moves on to the next one; the
// next track is fetched ahead while the current one plays, and a track reached
// before its download started is prepared on demand. Lyrics, cover and tags
// are written beside the file as sidecars, so the player's own lyrics and
// cover readers work unchanged.

#define LOGIN_LIFETIME_SECS 300
#define LOGIN_POLL_EVERY_SECS 2

lv_obj_t *netease_screen;

static lv_obj_t *search_screen;
static lv_obj_t *search_field;
static keyboard_t *search_keyboard;
static lv_obj_t *list_screen;
static lv_obj_t *list_container;
static lv_obj_t *list_empty;
static lv_obj_t *list_title;
static lv_obj_t *charts_screen;
static lv_obj_t *charts_container;
static lv_obj_t *charts_empty;
static lv_obj_t *playlists_screen;
static lv_obj_t *playlists_container;
static lv_obj_t *playlists_empty;
static lv_obj_t *login_screen;
static lv_obj_t *login_qr;
static lv_obj_t *login_message;
static lv_obj_t *login_countdown;
static lv_obj_t *login_retry;

static netease_track_t list_tracks[NETEASE_MAX_TRACKS];
static int list_count;
static netease_chart_t chart_list[NETEASE_MAX_CHARTS];
static int chart_count;
static netease_playlist_t account_playlist_list[NETEASE_MAX_PLAYLISTS];
static int account_playlist_count;

// The home page: square tiles, like the main menu and the Music page. The
// quality, cache and account tiles carry the current state as a second line,
// repainted in place when it changes.
static lv_obj_t *home_grid;
enum {
	TILE_DAILY = 0,
	TILE_CHARTS,
	TILE_LIKED,
	TILE_PLAYLISTS,
	TILE_SEARCH,
	TILE_CLOUD,
	TILE_QUALITY,
	TILE_CACHE,
	TILE_ACCOUNT,
	TILE_COUNT,
};

// The lists a search over artists, albums or playlists lands on. One page
// serves all three: a row per hit, and what its kind is decides where a tap
// goes.
typedef enum { PICK_ARTIST = 0, PICK_ALBUM, PICK_PLAYLIST } pick_kind_t;

typedef struct {
	char title[NETEASE_NAME_MAX];
	char sub[64];
	long long id;
} pick_item_t;

static lv_obj_t *pick_screen;
static lv_obj_t *pick_container;
static lv_obj_t *pick_empty;
static lv_obj_t *pick_title;
static pick_kind_t pick_kind;
static pick_item_t pick_items[NETEASE_SEARCH_LIMIT];
static int pick_count;

typedef enum {
	JOB_SEARCH = 0,
	JOB_RECOMMEND,
	JOB_CHARTS,
	JOB_CHART_SONGS,
	JOB_PLAY,
	JOB_ENSURE,
	JOB_PREFETCH,
	JOB_LOGIN_BEGIN,
	JOB_LOGIN_POLL,
	JOB_PROFILE,
	JOB_SESSION,
	JOB_LIKED,
	JOB_PLAYLISTS,
	JOB_PLAYLIST_SONGS,
	JOB_LIKE,
	JOB_SEARCH_ARTISTS,
	JOB_SEARCH_ALBUMS,
	JOB_SEARCH_PLAYLISTS,
	JOB_ARTIST_SONGS,
	JOB_ALBUM_SONGS,
	JOB_CLOUD,
} job_kind_t;

typedef struct {
	job_kind_t kind;
	unsigned serial;
	char query[256];
	long long id;
	long long chart_id;
	char chart_name[96];
	char title[96];
	netease_track_t track;
	int queue_index;
	// A track list is read a page at a time: which page, how big, and what the
	// list is (so the page after it can be asked for as the list is scrolled).
	int offset;
	int page;
	char key[NETEASE_LOGIN_KEY_MAX];
} job_t;

typedef struct {
	job_kind_t kind;
	unsigned serial;
	char error[192];
	netease_track_t tracks[NETEASE_MAX_TRACKS];
	netease_chart_t charts[NETEASE_MAX_CHARTS];
	netease_playlist_t playlists[NETEASE_MAX_PLAYLISTS];
	netease_artist_t artists[NETEASE_MAX_ARTISTS];
	netease_album_t albums[NETEASE_MAX_ALBUMS];
	int count;
	int chart_count;
	int account_playlist_count;
	int artist_count;
	int album_count;
	char title[96];
	int queue_index;
	int offset;
	int page;
	char key[NETEASE_LOGIN_KEY_MAX];
	netease_login_state_t login_state;
	char path[640];
} result_t;

// The song list on screen is read a page at a time: the first page when it
// opens, the next one only when it is scrolled to its end -- never on its own,
// and not when a row is played. list_source is what the list is, kept as the
// job that asked for its first page so the following pages can ask for the
// same list again.
#define LIST_PAGE 100

static job_t list_source;
static bool list_more;	  // the last page came back full: another may follow
static bool list_loading; // a page is on its way
static lv_obj_t *list_footer;
// True while the playing queue is the list on screen (play_now() made it so).
// Pages that the user scrolls into view afterwards are then added to the queue
// as well, so the queue grows with the list instead of stopping at the rows
// that were loaded when a row was played.
static bool queue_is_list;

static void play_now(int index);
static void list_load_more(void);
static void list_footer_rebuild(void);
static void list_continue_after_append(void);
static unsigned list_serial;

// --- the worker -------------------------------------------------------------

// The jobs wait in a small ring, not in one slot: a page of the list can be
// asked for right behind a play job, and a single slot would let the second
// overwrite the first.
#define JOB_SLOTS 8
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_ready = PTHREAD_COND_INITIALIZER;
static job_t job_ring[JOB_SLOTS];
static int job_head;
static int job_count;
static bool worker_started;
static unsigned job_serial;

static unsigned submit_job(const job_t *job) {
	pthread_mutex_lock(&job_lock);
	if (job_count == JOB_SLOTS) {
		// A full ring means the worker is far behind: the oldest waiting job
		// goes, since the newest is what the user just asked for.
		job_head = (job_head + 1) % JOB_SLOTS;
		job_count--;
	}
	int tail = (job_head + job_count) % JOB_SLOTS;
	job_ring[tail] = *job;
	job_ring[tail].serial = ++job_serial;
	unsigned serial = job_ring[tail].serial;
	job_count++;
	pthread_cond_signal(&job_ready);
	pthread_mutex_unlock(&job_lock);
	return serial;
}

static void result_cb(void *user);

// How many songs a page may ask for: never more than one request carries.
static int page_of(const job_t *job) {
	int page = job->page > 0 ? job->page : LIST_PAGE;
	if (page > NETEASE_PAGE_SIZE) {
		page = NETEASE_PAGE_SIZE;
	}
	return page;
}

// One page of a list: `source` is the job that asks for the list, `offset`
// songs in.
static unsigned submit_page(const job_t *source, int offset) {
	job_t job = *source;
	job.offset = offset;
	job.page = LIST_PAGE;
	return submit_job(&job);
}

// Opens a track list with its first page: the caller has filled in `source`
// (its kind and whatever that kind needs) and the list is shown when the page
// arrives. The pages after it follow as the list is scrolled.
static unsigned list_open(const job_t *source) {
	list_source = *source;
	list_more = false;
	list_loading = true;
	// Another list is on screen now; the playing queue is not it any more.
	queue_is_list = false;
	return submit_page(source, 0);
}

static void *worker_main(void *arg) {
	(void)arg;
	thread_be_background("netease");
	for (;;) {
		pthread_mutex_lock(&job_lock);
		while (job_count == 0) {
			pthread_cond_wait(&job_ready, &job_lock);
		}
		job_t job = job_ring[job_head];
		job_head = (job_head + 1) % JOB_SLOTS;
		job_count--;
		pthread_mutex_unlock(&job_lock);

		result_t *res = calloc(1, sizeof(*res));
		if (!res) {
			continue;
		}
		res->kind = job.kind;
		res->serial = job.serial;
		res->queue_index = job.queue_index;

		switch (job.kind) {
		case JOB_SEARCH:
			res->count = netease_search_page(job.query, job.offset, res->tracks, page_of(&job));
			res->offset = job.offset;
			res->page = page_of(&job);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_RECOMMEND:
			res->count = netease_recommend(res->tracks, NETEASE_MAX_TRACKS);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_CHARTS:
			res->chart_count = netease_charts(res->charts, NETEASE_MAX_CHARTS);
			if (res->chart_count < 0) {
				res->chart_count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_CHART_SONGS:
			res->count = netease_playlist_songs_page(job.chart_id, job.offset, res->tracks, page_of(&job));
			res->offset = job.offset;
			res->page = page_of(&job);
			snprintf(res->title, sizeof(res->title), "%s", job.chart_name);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_PLAY:
		case JOB_ENSURE:
		case JOB_PREFETCH: {
			// Already in the cache: no network at all, not even for the URL.
			if (neteasecache_find(job.id, res->path, sizeof(res->path))) {
				break;
			}
			char url[NETEASE_URL_MAX] = "";
			char type[16] = "";
			if (!netease_song_url(job.id, url, sizeof(url), type, sizeof(type))) {
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
				break;
			}
			// Start the audio transfer before asking for the lyrics and the
			// cover: those are two more round trips, and the song should not
			// wait for them to begin arriving. They are written beside the
			// file before the result reaches the GUI, so the player still
			// finds everything on its first look.
			if (!neteasecache_start(job.id, url, type, &job.track, NULL, NULL, res->path, sizeof(res->path))) {
				snprintf(res->error, sizeof(res->error), "%s", neteasecache_last_error());
				break;
			}
			char cover[NETEASE_URL_MAX] = "";
			netease_song_cover(job.id, cover, sizeof(cover));
			char *lyric = malloc(65536);
			if (lyric) {
				lyric[0] = '\0';
				netease_song_lyric(job.id, lyric, 65536);
			}
			neteasecache_write_sidecars(res->path, &job.track, lyric, cover);
			free(lyric);
			break;
		}
		case JOB_LOGIN_BEGIN:
			if (!netease_login_begin(res->key, sizeof(res->key))) {
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_LOGIN_POLL:
			res->login_state = netease_login_poll(job.key);
			if (res->login_state == NETEASE_LOGIN_ERROR) {
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_PROFILE:
			res->count = netease_refresh_profile() ? 1 : 0;
			if (res->count == 0) {
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_SESSION:
			res->count = netease_session_check() ? 1 : 0;
			if (res->count == 0) {
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_LIKED:
			res->count = netease_liked_songs_page(job.offset, res->tracks, page_of(&job));
			res->offset = job.offset;
			res->page = page_of(&job);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_PLAYLISTS:
			res->account_playlist_count = netease_user_playlists(res->playlists, NETEASE_MAX_PLAYLISTS);
			if (res->account_playlist_count < 0) {
				res->account_playlist_count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_PLAYLIST_SONGS:
			res->count = netease_playlist_songs_page(job.id, job.offset, res->tracks, page_of(&job));
			res->offset = job.offset;
			res->page = page_of(&job);
			snprintf(res->title, sizeof(res->title), "%s", job.title);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_LIKE:
			res->count = netease_toggle_like(job.id);
			snprintf(res->title, sizeof(res->title), "%s", job.title);
			if (res->count < 0) {
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_SEARCH_ARTISTS:
			res->artist_count = netease_search_artists(job.query, res->artists, NETEASE_MAX_ARTISTS);
			if (res->artist_count < 0) {
				res->artist_count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_SEARCH_ALBUMS:
			res->album_count = netease_search_albums(job.query, res->albums, NETEASE_MAX_ALBUMS);
			if (res->album_count < 0) {
				res->album_count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_SEARCH_PLAYLISTS:
			res->account_playlist_count = netease_search_playlists(job.query, res->playlists, NETEASE_SEARCH_LIMIT);
			if (res->account_playlist_count < 0) {
				res->account_playlist_count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_ARTIST_SONGS:
			res->count = netease_artist_songs_page(job.id, job.offset, res->tracks, page_of(&job));
			res->offset = job.offset;
			res->page = page_of(&job);
			snprintf(res->title, sizeof(res->title), "%s", job.title);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_ALBUM_SONGS:
			res->count = netease_album_songs(job.id, res->tracks, NETEASE_MAX_TRACKS);
			snprintf(res->title, sizeof(res->title), "%s", job.title);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		case JOB_CLOUD:
			res->count = netease_cloud_songs_page(job.offset, res->tracks, page_of(&job));
			res->offset = job.offset;
			res->page = page_of(&job);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", netease_last_error());
			}
			break;
		}

		if (!gui_post(result_cb, res)) {
			free(res);
		}
	}
	return NULL;
}

static void start_worker(void) {
	if (worker_started) {
		return;
	}
	worker_started = true;
	pthread_t thread;
	if (pthread_create(&thread, NULL, worker_main, NULL) == 0) {
		pthread_detach(thread);
	}
}

// --- login state ------------------------------------------------------------

static lv_timer_t *login_timer;
static int login_elapsed;
static bool login_active;
static bool login_polling;
static char login_key[NETEASE_LOGIN_KEY_MAX];

static void login_tick_cb(lv_timer_t *timer);

static void login_stop(void) {
	login_active = false;
	login_polling = false;
	if (login_timer) {
		lv_timer_delete(login_timer);
		login_timer = NULL;
	}
	power_hold_screen_for_view(false);
}

static void login_loaded_cb(lv_event_t *e) {
	(void)e;
	power_hold_screen_for_view(login_active);
}

static void login_show_expired(const char *message) {
	login_stop();
	lv_label_set_text(login_message, message && message[0] ? message : "二维码已过期，请重新获取");
	lv_label_set_text(login_countdown, "");
	lv_obj_set_hidden(login_qr, true);
	lv_obj_set_hidden(login_retry, false);
}

// --- GUI callbacks ----------------------------------------------------------

static void update_account_label(void) {
	if (!home_grid) {
		return;
	}
	char text[192];
	if (netease_logged_in()) {
		const char *name = netease_display_name();
		snprintf(text, sizeof(text), "网易云账号\n%s", name && name[0] ? name : "已登录");
	} else {
		snprintf(text, sizeof(text), "网易云账号\n未登录");
	}
	gridpage_set_tile(home_grid, TILE_ACCOUNT, NULL, text);
}

static void row_clicked_cb(lv_event_t *e);
static void row_long_pressed_cb(lv_event_t *e);

static void make_row(int index) {
	const netease_track_t *t = &list_tracks[index];
	lv_obj_t *row = lv_btn_create(list_container);
	lv_obj_set_size(row, lv_pct(100), 88);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_style_pad_ver(row, 0, 0);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_event_bubble(row, true);
	lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);
	lv_obj_add_event_cb(row, row_long_pressed_cb, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)index);

	lv_obj_t *title = lv_label_create(row);
	lv_label_set_text(title, t->title);
	lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(title, lv_pct(100));
	lv_obj_set_height(title, lv_font_get_line_height(&font_ui_22));
	lv_obj_add_style(title, &theme_style_text, 0);
	lv_obj_set_style_text_font(title, &font_ui_22, 0);

	char detail[320];
	int minutes = t->duration / 60;
	int seconds = t->duration % 60;
	if (t->artist[0]) {
		snprintf(detail, sizeof(detail), "%s \xC2\xB7 %d:%02d", t->artist, minutes, seconds);
	} else {
		snprintf(detail, sizeof(detail), "%d:%02d", minutes, seconds);
	}
	lv_obj_t *sub = lv_label_create(row);
	lv_label_set_text(sub, detail);
	lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
	lv_obj_set_width(sub, lv_pct(100));
	lv_obj_set_height(sub, lv_font_get_line_height(&font_ui_18));
	lv_obj_add_style(sub, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(sub, &font_ui_18, 0);
}

// The line under the last row: whether another page is on its way, waiting for
// the list to be scrolled, or whether this was the last of it.
static void list_footer_update(void) {
	if (!list_footer) {
		return;
	}
	if (list_count == 0) {
		lv_obj_set_hidden(list_footer, true);
		return;
	}
	lv_obj_set_hidden(list_footer, false);
	if (list_loading) {
		lv_label_set_text(list_footer, "正在加载…");
	} else if (list_count >= NETEASE_MAX_TRACKS) {
		lv_label_set_text(list_footer, "已显示 500 首（列表上限）");
	} else if (list_more) {
		lv_label_set_text(list_footer, "继续上滑加载更多");
	} else {
		lv_label_set_text(list_footer, "已经到底了");
	}
}

// It is the last child of the list, so it is made again whenever rows are added
// under it.
static void list_footer_rebuild(void) {
	if (!list_container) {
		return;
	}
	if (list_footer) {
		lv_obj_delete(list_footer);
		list_footer = NULL;
	}
	list_footer = lv_label_create(list_container);
	lv_obj_set_width(list_footer, lv_pct(100));
	lv_obj_set_style_text_align(list_footer, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(list_footer, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(list_footer, &font_ui_18, 0);
	lv_obj_set_style_pad_ver(list_footer, 14, 0);
	list_footer_update();
}

static void fill_list(void) {
	lv_obj_clean(list_container);
	list_footer = NULL;
	for (int i = 0; i < list_count; i++) {
		make_row(i);
	}
	list_footer_rebuild();
	lv_obj_set_hidden(list_empty, list_count != 0);
}

// Asks for the next page of the list on screen. Called only when the list is
// scrolled to its end: a page is never fetched on its own any more, so playing
// a row (or reaching the end of the rows loaded so far) waits for the user to
// ask for the rest by scrolling down again.
static void list_load_more(void) {
	if (!list_more || list_loading || list_count >= NETEASE_MAX_TRACKS) {
		return;
	}
	if (list_source.kind == JOB_RECOMMEND || list_source.kind == JOB_ALBUM_SONGS) {
		return; // those come whole in one answer
	}
	list_loading = true;
	list_footer_update();
	list_serial = submit_page(&list_source, list_count);
}

// A swipe down past the last row: the next page follows. LVGL reports the
// scroll position after every step, so this fires as the end comes into view.
static void list_scrolled_cb(lv_event_t *e) {
	(void)e;
	if (lv_screen_active() != list_screen) {
		return;
	}
	if (lv_obj_get_scroll_bottom(list_container) > 60) {
		return;
	}
	list_load_more();
}

static void show_track_result(const result_t *res, const char *title, const char *empty_text) {
	list_count = res->count;
	if (list_count > NETEASE_MAX_TRACKS) {
		list_count = NETEASE_MAX_TRACKS;
	}
	for (int i = 0; i < list_count; i++) {
		list_tracks[i] = res->tracks[i];
	}
	// A page that came back full means the list may go on; a list that came
	// whole (res->page is 0 for those) never does.
	list_more = res->page > 0 && res->count >= res->page;
	if (list_title) {
		lv_label_set_text(list_title, title);
	}
	lv_label_set_text(list_empty, empty_text);
	fill_list();
	switch_screen(list_screen);
}

// A page asked for while scrolling arrived: its rows are added under the ones
// already there.
static void append_track_result(const result_t *res) {
	int old = list_count;
	for (int i = 0; i < res->count && list_count < NETEASE_MAX_TRACKS; i++) {
		list_tracks[list_count++] = res->tracks[i];
	}
	for (int i = old; i < list_count; i++) {
		make_row(i);
	}
	list_more = res->page > 0 && res->count >= res->page && list_count < NETEASE_MAX_TRACKS;
	list_footer_rebuild();
	list_continue_after_append();
}

// A page of the list on screen arrived, either the first (which replaces what
// is shown) or one asked for later (which is added under the rows).
static void list_result(const result_t *res, const char *title, const char *empty_text) {
	if (res->offset <= 0) {
		toast_busy_end();
		list_loading = false;
		if (res->error[0]) {
			list_more = false;
			toast_error(res->error);
			return;
		}
		show_track_result(res, title, empty_text);
		return;
	}
	list_loading = false;
	if (res->error[0]) {
		list_more = false;
		queue_is_list = false; // no more pages to add to the queue
		list_footer_rebuild();
		toast_error(res->error);
		return;
	}
	append_track_result(res);
}

static bool play_pending;
static unsigned pick_serial;
static unsigned charts_serial;
static unsigned playlists_serial;
static bool session_checked;

// The list the current playback queue was built from. Kept beside the queue
// itself so a track reached later can be looked up by its cache path and
// downloaded on demand (see neteasepage_prepare_track).
static netease_track_t queue_tracks[NETEASE_MAX_TRACKS];
static int queue_count;
static bool waiting_for_track;
static int waiting_index;
// Paths handed to device_state for one queue. One buffer per track, all
// created from neteasecache_path_for(), so the same path is used for the
// download, the queue and the player.
static char queue_paths[NETEASE_MAX_TRACKS][640];

static void chart_row_clicked_cb(lv_event_t *e);

static void make_chart_row(int index) {
	const netease_chart_t *c = &chart_list[index];
	lv_obj_t *row = lv_btn_create(charts_container);
	lv_obj_set_size(row, lv_pct(100), 88);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_style_pad_ver(row, 0, 0);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_event_bubble(row, true);
	lv_obj_add_event_cb(row, chart_row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

	lv_obj_t *title = lv_label_create(row);
	lv_label_set_text(title, c->name);
	lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(title, lv_pct(100));
	lv_obj_set_height(title, lv_font_get_line_height(&font_ui_22));
	lv_obj_add_style(title, &theme_style_text, 0);
	lv_obj_set_style_text_font(title, &font_ui_22, 0);

	if (c->update[0] || c->track_count > 0) {
		char detail[160];
		if (c->update[0] && c->track_count > 0) {
			snprintf(detail, sizeof(detail), "%s · %d 首", c->update, c->track_count);
		} else if (c->track_count > 0) {
			snprintf(detail, sizeof(detail), "%d 首", c->track_count);
		} else {
			snprintf(detail, sizeof(detail), "%s", c->update);
		}
		lv_obj_t *sub = lv_label_create(row);
		lv_label_set_text(sub, detail);
		lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
		lv_obj_set_width(sub, lv_pct(100));
		lv_obj_set_height(sub, lv_font_get_line_height(&font_ui_18));
		lv_obj_add_style(sub, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(sub, &font_ui_18, 0);
	}
}

static void fill_chart_list(void) {
	lv_obj_clean(charts_container);
	for (int i = 0; i < chart_count; i++) {
		make_chart_row(i);
	}
	lv_obj_set_hidden(charts_empty, chart_count != 0);
}

static void chart_row_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (index < 0 || index >= chart_count) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_CHART_SONGS;
	job.chart_id = chart_list[index].id;
	snprintf(job.chart_name, sizeof(job.chart_name), "%s", chart_list[index].name);
	list_serial = list_open(&job);
	toast_busy("正在加载榜单…");
}

// --- the account's playlists -------------------------------------------------

static void playlist_row_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (index < 0 || index >= account_playlist_count) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_PLAYLIST_SONGS;
	job.id = account_playlist_list[index].id;
	snprintf(job.title, sizeof(job.title), "%s", account_playlist_list[index].name);
	list_serial = list_open(&job);
	toast_busy("正在加载歌单…");
}

static void make_playlist_row(int index) {
	const netease_playlist_t *p = &account_playlist_list[index];
	lv_obj_t *row = lv_btn_create(playlists_container);
	lv_obj_set_size(row, lv_pct(100), 88);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_style_pad_ver(row, 0, 0);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_event_bubble(row, true);
	lv_obj_add_event_cb(row, playlist_row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

	lv_obj_t *title = lv_label_create(row);
	lv_label_set_text(title, p->name);
	lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(title, lv_pct(100));
	lv_obj_set_height(title, lv_font_get_line_height(&font_ui_22));
	lv_obj_add_style(title, &theme_style_text, 0);
	lv_obj_set_style_text_font(title, &font_ui_22, 0);

	if (p->track_count > 0) {
		char detail[32];
		snprintf(detail, sizeof(detail), "%d 首", p->track_count);
		lv_obj_t *sub = lv_label_create(row);
		lv_label_set_text(sub, detail);
		lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
		lv_obj_set_width(sub, lv_pct(100));
		lv_obj_set_height(sub, lv_font_get_line_height(&font_ui_18));
		lv_obj_add_style(sub, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(sub, &font_ui_18, 0);
	}
}

static void fill_playlist_list(void) {
	lv_obj_clean(playlists_container);
	for (int i = 0; i < account_playlist_count; i++) {
		make_playlist_row(i);
	}
	lv_obj_set_hidden(playlists_empty, account_playlist_count != 0);
}

static void build_playlists_page(gui_config_t *cfg) {
	playlists_screen = lv_obj_create(NULL);
	lv_obj_add_style(playlists_screen, &theme_style_screen, 0);
	playlists_container = settingsrow_page(playlists_screen, cfg, "我的歌单");

	playlists_empty = lv_label_create(playlists_screen);
	lv_label_set_text(playlists_empty, "还没有歌单");
	lv_obj_set_style_text_align(playlists_empty, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(playlists_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(playlists_empty, &font_ui_24, 0);
	lv_obj_align(playlists_empty, LV_ALIGN_TOP_MID, 0, settingsrow_content_top(cfg) + 100);
	lv_obj_set_hidden(playlists_empty, true);

	switcher_attach_back_gesture(playlists_screen);
}

// --- hits from the other search kinds ---------------------------------------

static void pick_row_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (index < 0 || index >= pick_count) {
		return;
	}
	job_t job = {0};
	job.id = pick_items[index].id;
	snprintf(job.title, sizeof(job.title), "%s", pick_items[index].title);
	switch (pick_kind) {
	case PICK_ARTIST:
		job.kind = JOB_ARTIST_SONGS;
		toast_busy("正在加载歌手歌曲…");
		break;
	case PICK_ALBUM:
		job.kind = JOB_ALBUM_SONGS;
		toast_busy("正在加载专辑…");
		break;
	default:
		job.kind = JOB_PLAYLIST_SONGS;
		toast_busy("正在加载歌单…");
		break;
	}
	list_serial = list_open(&job);
}

static void make_pick_row(int index) {
	const pick_item_t *p = &pick_items[index];
	lv_obj_t *row = lv_btn_create(pick_container);
	lv_obj_set_size(row, lv_pct(100), 88);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 16, 0);
	lv_obj_set_style_pad_ver(row, 0, 0);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_event_bubble(row, true);
	lv_obj_add_event_cb(row, pick_row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

	lv_obj_t *title = lv_label_create(row);
	lv_label_set_text(title, p->title);
	lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(title, lv_pct(100));
	lv_obj_set_height(title, lv_font_get_line_height(&font_ui_22));
	lv_obj_add_style(title, &theme_style_text, 0);
	lv_obj_set_style_text_font(title, &font_ui_22, 0);

	if (p->sub[0]) {
		lv_obj_t *sub = lv_label_create(row);
		lv_label_set_text(sub, p->sub);
		lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
		lv_obj_set_width(sub, lv_pct(100));
		lv_obj_set_height(sub, lv_font_get_line_height(&font_ui_18));
		lv_obj_add_style(sub, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(sub, &font_ui_18, 0);
	}
}

static void fill_pick_list(void) {
	lv_obj_clean(pick_container);
	for (int i = 0; i < pick_count; i++) {
		make_pick_row(i);
	}
	lv_obj_set_hidden(pick_empty, pick_count != 0);
}

static void show_pick(pick_kind_t kind, int count, const char *title, const char *empty_text) {
	pick_kind = kind;
	pick_count = count;
	if (pick_count > NETEASE_SEARCH_LIMIT) {
		pick_count = NETEASE_SEARCH_LIMIT;
	}
	if (pick_count < 0) {
		pick_count = 0;
	}
	if (pick_title) {
		lv_label_set_text(pick_title, title);
	}
	lv_label_set_text(pick_empty, empty_text);
	fill_pick_list();
	switch_screen(pick_screen);
}

static void show_artist_results(const result_t *res) {
	int n = res->artist_count;
	if (n > NETEASE_MAX_ARTISTS) {
		n = NETEASE_MAX_ARTISTS;
	}
	for (int i = 0; i < n; i++) {
		memset(&pick_items[i], 0, sizeof(pick_items[i]));
		snprintf(pick_items[i].title, sizeof(pick_items[i].title), "%s", res->artists[i].name);
		if (res->artists[i].song_count > 0) {
			snprintf(pick_items[i].sub, sizeof(pick_items[i].sub), "%d 首歌", res->artists[i].song_count);
		}
		pick_items[i].id = res->artists[i].id;
	}
	show_pick(PICK_ARTIST, n, "歌手", "没有找到歌手");
}

static void show_album_results(const result_t *res) {
	int n = res->album_count;
	if (n > NETEASE_MAX_ALBUMS) {
		n = NETEASE_MAX_ALBUMS;
	}
	for (int i = 0; i < n; i++) {
		memset(&pick_items[i], 0, sizeof(pick_items[i]));
		snprintf(pick_items[i].title, sizeof(pick_items[i].title), "%s", res->albums[i].name);
		snprintf(pick_items[i].sub, sizeof(pick_items[i].sub), "%s", res->albums[i].artist);
		pick_items[i].id = res->albums[i].id;
	}
	show_pick(PICK_ALBUM, n, "专辑", "没有找到专辑");
}

static void show_playlist_results(const result_t *res) {
	int n = res->account_playlist_count;
	if (n > NETEASE_SEARCH_LIMIT) {
		n = NETEASE_SEARCH_LIMIT;
	}
	for (int i = 0; i < n; i++) {
		memset(&pick_items[i], 0, sizeof(pick_items[i]));
		snprintf(pick_items[i].title, sizeof(pick_items[i].title), "%s", res->playlists[i].name);
		if (res->playlists[i].track_count > 0) {
			snprintf(pick_items[i].sub, sizeof(pick_items[i].sub), "%d 首", res->playlists[i].track_count);
		}
		pick_items[i].id = res->playlists[i].id;
	}
	show_pick(PICK_PLAYLIST, n, "歌单", "没有找到歌单");
}

static void build_pick_page(gui_config_t *cfg) {
	pick_screen = lv_obj_create(NULL);
	lv_obj_add_style(pick_screen, &theme_style_screen, 0);
	pick_container = settingsrow_page(pick_screen, cfg, "搜索结果");
	pick_title = settingsrow_page_title(pick_screen);

	pick_empty = lv_label_create(pick_screen);
	lv_label_set_text(pick_empty, "没有找到");
	lv_obj_set_style_text_align(pick_empty, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(pick_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(pick_empty, &font_ui_24, 0);
	lv_obj_align(pick_empty, LV_ALIGN_TOP_MID, 0, settingsrow_content_top(cfg) + 100);
	lv_obj_set_hidden(pick_empty, true);

	switcher_attach_back_gesture(pick_screen);
}

// Asks the worker to fetch the track at `index` ahead of time, unless it is
// already complete or coming down. Called for the track after the one that
// just started, so "next" normally finds its file growing rather than waiting.
static void prefetch_next(int index) {
	if (index < 0 || index >= queue_count) {
		return;
	}
	long long id = queue_tracks[index].id;
	char path[640];
	if (!neteasecache_path_for(id, path, sizeof(path))) {
		return;
	}
	if (neteasecache_find(id, NULL, 0) || growfile_is_growing(path) || neteasecache_is_active(id)) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_PREFETCH;
	job.id = id;
	job.track = queue_tracks[index];
	job.queue_index = index;
	submit_job(&job);
}

// Called by device_state an instant before a file is started. A NetEase track
// is playable when it is complete, or its growing file is already being
// written (the decoder will wait for each piece). If neither, stop and ask
// the worker to start it; the JOB_ENSURE answer restarts the queue slot.
static bool neteasepage_prepare_track(const char *path) {
	if (!neteasecache_owns(path)) {
		waiting_for_track = false;
		return true;
	}
	long long id = neteasecache_id_from_path(path);
	char canonical[640];
	bool ours = neteasecache_path_for(id, canonical, sizeof(canonical)) && strcmp(canonical, path) == 0;
	if (ours && (neteasecache_find(id, NULL, 0) || growfile_is_growing(path) || neteasecache_is_active(id))) {
		waiting_for_track = false;
		// The one that is starting is ready; line up the one after it.
		prefetch_next(playlist_current_index() + 1);
		return true;
	}

	int index = -1;
	for (int i = 0; i < queue_count; i++) {
		if (queue_tracks[i].id == id) {
			index = i;
			break;
		}
	}
	if (index < 0) {
		// Not in the queue we built: let the decoder try rather than spin here.
		waiting_for_track = false;
		return true;
	}

	fprintf(stderr, "netease: '%s' (id=%lld) not ready: stopping and requesting it\n", path, id);
	waiting_for_track = true;
	waiting_index = index;
	// Stop the outgoing track first: it is still growing and is exactly what
	// the new request is about to abandon. The stop is what keeps its end from
	// advancing the queue onto another missing track.
	device_state_stop();
	job_t job = {0};
	job.kind = JOB_ENSURE;
	job.id = queue_tracks[index].id;
	job.track = queue_tracks[index];
	job.queue_index = index;
	submit_job(&job);
	toast_busy("正在加载歌曲…");
	return false;
}

// The playing queue is the list on screen and the list has grown: the new rows
// go onto the end of the queue, the way "add to the end of the queue" does, so
// playback carries on into them without starting the current track again.
static void queue_extend_from_list(void) {
	if (!queue_is_list || queue_count >= list_count) {
		return;
	}
	if (playlist_count() != queue_count) {
		// The queue is no longer the one play_now() built; leave it alone.
		queue_is_list = false;
		return;
	}
	int added = 0;
	for (int i = queue_count; i < list_count; i++) {
		if (!neteasecache_path_for(list_tracks[i].id, queue_paths[i], sizeof(queue_paths[i]))) {
			break;
		}
		if (!playlist_insert_at(queue_paths[i], INT_MAX)) {
			break;
		}
		queue_tracks[i] = list_tracks[i];
		queue_count = i + 1;
		added++;
	}
	if (added > 0) {
		device_state_queue_changed();
	}
}

// A page that arrived after playback began: its rows join the queue, so
// playing through the list reaches them. The pages still to come stay with the
// user: the list fetches the next one only when it is scrolled to its end
// again (see list_scrolled_cb()).
static void list_continue_after_append(void) {
	if (!queue_is_list) {
		return;
	}
	queue_extend_from_list();
}

static void play_now(int index) {
	if (index < 0 || index >= list_count || play_pending) {
		return;
	}
	// The whole list becomes the queue, in the order it is shown: tracks end
	// one after another instead of the queue being a single song.
	queue_count = list_count;
	for (int i = 0; i < queue_count; i++) {
		queue_tracks[i] = list_tracks[i];
	}
	waiting_for_track = false;
	job_t job = {0};
	job.kind = JOB_PLAY;
	job.id = list_tracks[index].id;
	job.track = list_tracks[index];
	job.queue_index = index;
	submit_job(&job);
	play_pending = true;
	queue_is_list = true;
	toast_busy("正在加载歌曲…");
}

static void play_index(int index) {
	if (index < 0 || index >= list_count || play_pending) {
		return;
	}
	play_now(index);
}

// Tick of the last long press on a track row. A long press is followed by a
// release that LVGL may report as a click; that click must not also start
// playback.
static uint32_t long_press_tick;

static void row_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	if (long_press_tick && lv_tick_elaps(long_press_tick) < 800) {
		return;
	}
	play_index((int)(intptr_t)lv_event_get_user_data(e));
}

// Long press on a track: like it, or take the like back. Whether the song is
// already liked comes from the list the server gives at the first toggle.
static void row_long_pressed_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (index < 0 || index >= list_count) {
		return;
	}
	long_press_tick = lv_tick_get();
	if (!netease_logged_in()) {
		toast_error("请先登录网易云");
		return;
	}
	job_t job = {0};
	job.kind = JOB_LIKE;
	job.id = list_tracks[index].id;
	snprintf(job.title, sizeof(job.title), "%s", list_tracks[index].title);
	submit_job(&job);
	toast_busy("正在处理…");
}

static void show_login_qr(const char *key) {
	snprintf(login_key, sizeof(login_key), "%s", key ? key : "");
	char url[512];
	netease_login_qr_url(login_key, url, sizeof(url));
	fprintf(stderr, "netease: QR url: %s\n", url);
	bool qr_ok = lv_qrcode_update(login_qr, url, (uint32_t)strlen(url)) == LV_RESULT_OK;
	lv_obj_set_hidden(login_qr, !qr_ok);
	lv_label_set_text(login_message, qr_ok ? "请用网易云音乐 App 扫码登录" : url);
	lv_label_set_text(login_countdown, "等待扫码…");
	lv_obj_set_hidden(login_retry, true);

	login_elapsed = 0;
	login_polling = false;
	login_active = true;
	power_hold_screen_for_view(lv_screen_active() == login_screen);
	if (!login_timer) {
		login_timer = lv_timer_create(login_tick_cb, 1000, NULL);
	} else {
		lv_timer_reset(login_timer);
		lv_timer_resume(login_timer);
	}
}

static void login_tick_cb(lv_timer_t *timer) {
	(void)timer;
	if (!login_active) {
		return;
	}
	login_elapsed++;
	if (login_elapsed >= LOGIN_LIFETIME_SECS) {
		login_show_expired("二维码已过期，请重新获取");
		return;
	}
	int left = LOGIN_LIFETIME_SECS - login_elapsed;
	lv_label_set_text_fmt(login_countdown, "等待扫码… %d:%02d", left / 60, left % 60);
	if (login_elapsed % LOGIN_POLL_EVERY_SECS != 0 || login_polling) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_LOGIN_POLL;
	snprintf(job.key, sizeof(job.key), "%s", login_key);
	submit_job(&job);
	login_polling = true;
}

static void result_cb(void *user) {
	result_t *res = user;
	if (!res) {
		return;
	}
	switch (res->kind) {
	case JOB_SEARCH:
		if (res->serial != list_serial) {
			list_loading = false;
			break; // a newer list request has already been asked for
		}
		list_result(res, "搜索结果", "没有找到歌曲");
		break;
	case JOB_RECOMMEND:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, "每日推荐", "暂无推荐歌曲");
		break;
	case JOB_CHARTS:
		if (res->serial != charts_serial) {
			break;
		}
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		chart_count = res->chart_count;
		if (chart_count > NETEASE_MAX_CHARTS) {
			chart_count = NETEASE_MAX_CHARTS;
		}
		for (int i = 0; i < chart_count; i++) {
			chart_list[i] = res->charts[i];
		}
		fill_chart_list();
		switch_screen(charts_screen);
		break;
	case JOB_CHART_SONGS:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, res->title, "榜单里没有歌曲");
		break;
	case JOB_PLAY: {
		play_pending = false;
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		if (queue_count <= 0) {
			break;
		}
		const char *paths[NETEASE_MAX_TRACKS];
		bool paths_ok = true;
		for (int i = 0; i < queue_count; i++) {
			queue_paths[i][0] = '\0';
			if (!neteasecache_path_for(queue_tracks[i].id, queue_paths[i], sizeof(queue_paths[i]))) {
				paths_ok = false;
				break;
			}
			paths[i] = queue_paths[i];
		}
		if (!paths_ok) {
			toast_error("存储卡不可用");
			break;
		}
		int start = res->queue_index >= 0 && res->queue_index < queue_count ? res->queue_index : 0;
		waiting_for_track = false;
		// _ordered: the list's own order, not a shuffle, and the whole list so
		// one track ending moves straight on to the next.
		device_state_play_list_ordered(paths, queue_count, start);
		player_refresh_now_playing();
		switch_screen(player_screen);
		// The pages of the list still to come are not asked for here: the list
		// fetches one only when scrolled to its end, and those rows then join
		// the queue as the next page arrives (queue_extend_from_list()).
		break;
	}
	case JOB_ENSURE:
		toast_busy_end();
		if (res->error[0]) {
			waiting_for_track = false;
			toast_error(res->error);
			break;
		}
		if (!waiting_for_track || res->queue_index != waiting_index) {
			break;
		}
		if (playlist_current_index() != res->queue_index) {
			waiting_for_track = false;
			break;
		}
		waiting_for_track = false;
		device_state_play_queue_index(res->queue_index);
		player_refresh_now_playing();
		break;
	case JOB_PREFETCH:
		// Best effort: if it failed, reaching the track asks again.
		if (res->error[0]) {
			fprintf(stderr, "netease: prefetch %d failed: %s\n", res->queue_index, res->error);
		}
		break;
	case JOB_LOGIN_BEGIN:
		if (res->error[0]) {
			login_show_expired(res->error);
		} else {
			show_login_qr(res->key);
		}
		break;
	case JOB_LOGIN_POLL:
		login_polling = false;
		if (res->login_state == NETEASE_LOGIN_WAITING) {
			break;
		}
		if (res->login_state == NETEASE_LOGIN_SCANNED) {
			lv_label_set_text(login_message, "已扫码，请在手机上确认登录");
			break;
		}
		if (res->login_state == NETEASE_LOGIN_OK) {
			login_stop();
			session_checked = true;
			update_account_label();
			if (lv_screen_active() == login_screen) {
				switch_screen(netease_screen);
			}
			toast_success("登录成功");
			job_t job = {0};
			job.kind = JOB_PROFILE;
			submit_job(&job);
			break;
		}
		if (res->login_state == NETEASE_LOGIN_EXPIRED) {
			login_show_expired("二维码已过期，请重新获取");
			break;
		}
		login_show_expired(res->error[0] ? res->error : "登录失败，请重试");
		break;
	case JOB_PROFILE:
	case JOB_SESSION:
		update_account_label();
		if (res->count == 0 && !netease_logged_in() && res->error[0]) {
			// The server no longer knows this session; the account row already
			// reads 未登录, say why so a new scan is the obvious next step.
			toast_error(res->error);
		}
		break;
	case JOB_LIKED:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, "我喜欢的音乐", "还没有喜欢的歌曲");
		break;
	case JOB_PLAYLISTS:
		if (res->serial != playlists_serial) {
			break;
		}
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		account_playlist_count = res->account_playlist_count;
		if (account_playlist_count > NETEASE_MAX_PLAYLISTS) {
			account_playlist_count = NETEASE_MAX_PLAYLISTS;
		}
		for (int i = 0; i < account_playlist_count; i++) {
			account_playlist_list[i] = res->playlists[i];
		}
		fill_playlist_list();
		switch_screen(playlists_screen);
		break;
	case JOB_PLAYLIST_SONGS:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, res->title, "歌单里没有歌曲");
		break;
	case JOB_LIKE:
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		toast_success(res->count > 0 ? "已喜欢" : "已取消喜欢");
		break;
	case JOB_SEARCH_ARTISTS:
		if (res->serial != pick_serial) {
			break;
		}
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		show_artist_results(res);
		break;
	case JOB_SEARCH_ALBUMS:
		if (res->serial != pick_serial) {
			break;
		}
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		show_album_results(res);
		break;
	case JOB_SEARCH_PLAYLISTS:
		if (res->serial != pick_serial) {
			break;
		}
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		show_playlist_results(res);
		break;
	case JOB_ARTIST_SONGS:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, res->title, "没有找到歌曲");
		break;
	case JOB_ALBUM_SONGS:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, res->title, "专辑里没有歌曲");
		break;
	case JOB_CLOUD:
		if (res->serial != list_serial) {
			list_loading = false;
			break;
		}
		list_result(res, "我的音乐云盘", "云盘里没有歌曲");
		break;
	}
	free(res);
}

// --- pages ------------------------------------------------------------------

// What the search page is looking for: songs by default, and the three other
// kinds the same endpoint answers. The pills on the page pick one; a search
// already typed runs again under the new kind.
static int search_kind;
static lv_obj_t *search_kind_pills[4];

static void search_kind_refresh(void) {
	for (int i = 0; i < 4; i++) {
		if (search_kind_pills[i]) {
			settingsrow_pill_active(search_kind_pills[i], i == search_kind);
		}
	}
}

// --- search history -----------------------------------------------------------
//
// The last few things searched for, kept in the config (one value, the entries
// separated by '|') so they are still there after a restart. They sit under the
// field as chips: a tap puts the text back in the field and runs it again. A
// search that is repeated moves to the front rather than being listed twice.

#define SEARCH_HISTORY_MAX 8
#define SEARCH_HISTORY_LEN 64

static lv_obj_t *search_history_head;
static lv_obj_t *search_history_box;
static char search_history[SEARCH_HISTORY_MAX][SEARCH_HISTORY_LEN];
static int search_history_count;

static void submit_search(void);

static void search_history_save(void) {
	char text[SEARCH_HISTORY_MAX * (SEARCH_HISTORY_LEN + 1)];
	text[0] = '\0';
	size_t used = 0;
	for (int i = 0; i < search_history_count; i++) {
		int n = snprintf(text + used, sizeof(text) - used, "%s%s", i ? "|" : "", search_history[i]);
		if (n <= 0 || (size_t)n >= sizeof(text) - used) {
			break;
		}
		used += (size_t)n;
	}
	config_set("netease", "searches", text);
	config_save();
}

static void search_history_load(void) {
	search_history_count = 0;
	const char *saved = config_get("netease", "searches", "");
	if (!saved) {
		return;
	}
	while (*saved && search_history_count < SEARCH_HISTORY_MAX) {
		const char *sep = strchr(saved, '|');
		size_t len = sep ? (size_t)(sep - saved) : strlen(saved);
		if (len > 0 && len < SEARCH_HISTORY_LEN) {
			memcpy(search_history[search_history_count], saved, len);
			search_history[search_history_count][len] = '\0';
			search_history_count++;
		}
		if (!sep) {
			break;
		}
		saved = sep + 1;
	}
}

static void search_history_chip_cb(lv_event_t *e) {
	if (switcher_back_drag_active() || !search_field) {
		return;
	}
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (index < 0 || index >= search_history_count) {
		return;
	}
	// set_text leaves the caret at the end, so the keyboard goes on from there.
	lv_textarea_set_text(search_field, search_history[index]);
	submit_search();
}

static void search_history_clear_confirmed(void *user) {
	(void)user;
	search_history_count = 0;
	search_history_save();
	if (search_history_box) {
		lv_obj_clean(search_history_box);
	}
	if (search_history_head) {
		lv_obj_set_hidden(search_history_head, true);
	}
	toast_success("已清空搜索历史");
}

static void search_history_clear_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	confirm_show("清空搜索历史", "确定要清空最近搜索吗？", "清空", search_history_clear_confirmed, NULL);
}

// Repaints the chips (and hides the whole block when there is nothing to
// show).
static void search_history_refresh(void) {
	if (!search_history_box || !search_history_head) {
		return;
	}
	lv_obj_clean(search_history_box);
	for (int i = 0; i < search_history_count; i++) {
		lv_obj_t *chip = settingsrow_pill_text(search_history_box, search_history[i], i, search_history_chip_cb);
		lv_obj_set_height(chip, 48);
		lv_obj_set_style_pad_hor(chip, 18, 0);
	}
	lv_obj_set_hidden(search_history_head, search_history_count == 0);
}

static void search_history_add(const char *query) {
	if (!query || !query[0]) {
		return;
	}
	// No '|' inside an entry: it is the separator on disk.
	char entry[SEARCH_HISTORY_LEN];
	size_t used = 0;
	for (const char *p = query; *p && used + 1 < sizeof(entry); p++) {
		entry[used++] = *p == '|' ? ' ' : *p;
	}
	entry[used] = '\0';
	int found = -1;
	for (int i = 0; i < search_history_count; i++) {
		if (strcmp(search_history[i], entry) == 0) {
			found = i;
			break;
		}
	}
	// An entry already on the list is taken out of its place; when the list is
	// full the oldest goes instead. What is left shifts down one and the entry
	// becomes the first.
	int keep;
	if (found >= 0) {
		for (int i = found; i + 1 < search_history_count; i++) {
			memcpy(search_history[i], search_history[i + 1], sizeof(search_history[0]));
		}
		keep = search_history_count - 1;
	} else {
		keep = search_history_count < SEARCH_HISTORY_MAX ? search_history_count : SEARCH_HISTORY_MAX - 1;
	}
	if (keep > 0) {
		memmove(search_history[1], search_history[0], (size_t)keep * sizeof(search_history[0]));
	}
	snprintf(search_history[0], sizeof(search_history[0]), "%s", entry);
	search_history_count = keep + 1;
	search_history_save();
	search_history_refresh();
}

// Trims the field and starts the search the chosen kind asks for.
static void submit_search(void) {
	if (!search_field) {
		return;
	}
	const char *text = lv_textarea_get_text(search_field);
	char query[256];
	snprintf(query, sizeof(query), "%s", text ? text : "");
	char *start = query;
	while (*start == ' ' || *start == '\t') {
		start++;
	}
	char *end = start + strlen(start);
	while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
		*--end = '\0';
	}
	if (!start[0]) {
		return;
	}
	search_history_add(start);
	job_t job = {0};
	snprintf(job.query, sizeof(job.query), "%s", start);
	switch (search_kind) {
	case 1:
		job.kind = JOB_SEARCH_ARTISTS;
		pick_serial = submit_job(&job);
		toast_busy("搜索歌手中…");
		break;
	case 2:
		job.kind = JOB_SEARCH_ALBUMS;
		pick_serial = submit_job(&job);
		toast_busy("搜索专辑中…");
		break;
	case 3:
		job.kind = JOB_SEARCH_PLAYLISTS;
		pick_serial = submit_job(&job);
		toast_busy("搜索歌单中…");
		break;
	default:
		job.kind = JOB_SEARCH;
		list_serial = list_open(&job);
		toast_busy("搜索中…");
		break;
	}
}

static void search_accept_cb(lv_event_t *e) {
	(void)e;
	submit_search();
}

static void search_kind_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	int kind = (int)(intptr_t)lv_event_get_user_data(e);
	if (kind < 0 || kind > 3 || kind == search_kind) {
		return;
	}
	search_kind = kind;
	search_kind_refresh();
	if (search_field && lv_textarea_get_text(search_field) && lv_textarea_get_text(search_field)[0]) {
		submit_search();
	}
}

static void open_daily_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_RECOMMEND;
	list_serial = list_open(&job);
	toast_busy("正在加载每日推荐…");
}

static void open_charts_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_CHARTS;
	charts_serial = submit_job(&job);
	toast_busy("正在加载排行榜…");
}

static void open_liked_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	if (!netease_logged_in()) {
		toast_error("请先登录网易云");
		return;
	}
	job_t job = {0};
	job.kind = JOB_LIKED;
	list_serial = list_open(&job);
	toast_busy("正在加载我喜欢的音乐…");
}

static void open_playlists_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	if (!netease_logged_in()) {
		toast_error("请先登录网易云");
		return;
	}
	job_t job = {0};
	job.kind = JOB_PLAYLISTS;
	playlists_serial = submit_job(&job);
	toast_busy("正在加载歌单…");
}

static void refresh_quality_label(void) {
	if (home_grid) {
		char text[96];
		snprintf(text, sizeof(text), "音质\n%s", netease_quality_label(netease_quality_index()));
		gridpage_set_tile(home_grid, TILE_QUALITY, NULL, text);
	}
}

// Applies a quality everywhere it is used: the URL request, the cache file
// name (so no track is played back at the quality of another setting) and the
// config file. Takes effect from the next song fetched; whatever is already
// playing keeps its own file.
static void apply_quality(int index) {
	netease_set_quality_index(index);
	neteasecache_set_variant(netease_quality_tag(netease_quality_index()));
}

static void quality_row_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	int next = (netease_quality_index() + 1) % NETEASE_QUALITY_COUNT;
	apply_quality(next);
	config_set_int("netease", "quality", next);
	config_save();
	refresh_quality_label();
	char text[64];
	snprintf(text, sizeof(text), "音质：%s", netease_quality_label(next));
	toast_plain(text);
}

// --- cache ------------------------------------------------------------------

// The used space under .local/netease-cache, and the manual clear. The
// directory is wiped on shutdown and on a firmware update anyway; this is for
// the moment before that -- a full card, or the wish to start clean now.

static void format_bytes(long long bytes, char *out, size_t size) {
	const long long k = 1024;
	if (bytes >= k * k * k) {
		snprintf(out, size, "%lld.%lld GB", bytes / (k * k * k), (bytes % (k * k * k)) / (k * k * k / 10));
	} else if (bytes >= k * k) {
		snprintf(out, size, "%lld MB", (bytes + k * k / 2) / (k * k));
	} else if (bytes >= k) {
		snprintf(out, size, "%lld KB", bytes / k);
	} else {
		snprintf(out, size, "%lld B", bytes);
	}
}

static void refresh_cache_label(void) {
	if (home_grid) {
		char used[32];
		format_bytes(neteasecache_used_bytes(), used, sizeof(used));
		char text[64];
		snprintf(text, sizeof(text), "缓存\n%s", used);
		gridpage_set_tile(home_grid, TILE_CACHE, NULL, text);
	}
}

static void cache_clear_confirmed(void *user) {
	(void)user;
	int removed = neteasecache_clear();
	refresh_cache_label();
	if (removed < 0) {
		toast_error("存储卡不可用");
		return;
	}
	char text[48];
	if (removed == 0) {
		snprintf(text, sizeof(text), "缓存已是空的");
	} else {
		snprintf(text, sizeof(text), "已清理 %d 个文件", removed);
	}
	toast_success(text);
}

static void cache_row_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	char used[32];
	format_bytes(neteasecache_used_bytes(), used, sizeof(used));
	char title[64];
	snprintf(title, sizeof(title), "清理缓存（已用 %s）", used);
	confirm_show(title, "已缓存的歌曲、歌词和封面都会被删除，正在播放的歌曲不受影响。", "清理", cache_clear_confirmed,
				 NULL);
}

// Once per run, when the NetEase home first appears: let the token endpoint
// hand out a fresher credential if it wants to, and confirm the account still
// exists. A session the server has forgotten is kept, and the account row
// says it could not be confirmed.
static void home_loaded_cb(lv_event_t *e) {
	(void)e;
	refresh_cache_label();
	if (session_checked || !netease_logged_in()) {
		return;
	}
	session_checked = true;
	job_t job = {0};
	job.kind = JOB_SESSION;
	submit_job(&job);
}

static void open_search_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	lv_textarea_set_text(search_field, "");
	keyboard_reset(search_keyboard);
	lv_obj_add_state(search_field, LV_STATE_FOCUSED);
	lv_obj_send_event(search_field, LV_EVENT_FOCUSED, NULL);
	switch_screen(search_screen);
}

static void logout_confirmed(void *user) {
	(void)user;
	netease_logout();
	update_account_label();
	toast_plain("已退出登录");
}

static void account_row_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	if (netease_logged_in()) {
		confirm_show("退出登录", "确定要退出网易云账号吗？", "退出", logout_confirmed, NULL);
		return;
	}
	switch_screen(login_screen);
	login_stop();
	login_key[0] = '\0';
	login_elapsed = 0;
	lv_obj_set_hidden(login_qr, true);
	lv_obj_set_hidden(login_retry, true);
	lv_label_set_text(login_message, "正在获取二维码…");
	lv_label_set_text(login_countdown, "");
	job_t job = {0};
	job.kind = JOB_LOGIN_BEGIN;
	submit_job(&job);
}

static void login_retry_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active()) {
		return;
	}
	login_stop();
	login_key[0] = '\0';
	login_elapsed = 0;
	lv_obj_set_hidden(login_qr, true);
	lv_obj_set_hidden(login_retry, true);
	lv_label_set_text(login_message, "正在获取二维码…");
	lv_label_set_text(login_countdown, "");
	job_t job = {0};
	job.kind = JOB_LOGIN_BEGIN;
	submit_job(&job);
}

static void login_unloaded_cb(lv_event_t *e) {
	(void)e;
	login_stop();
}

static lv_obj_t *login_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb) {
	lv_obj_t *btn = lv_btn_create(parent);
	lv_obj_set_size(btn, LV_SIZE_CONTENT, 56);
	lv_obj_set_style_pad_hor(btn, 24, 0);
	lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *label = lv_label_create(btn);
	lv_label_set_text(label, text);
	lv_obj_set_style_text_font(label, &font_ui_20, 0);
	lv_obj_center(label);
	return btn;
}

static void build_login_page(gui_config_t *cfg) {
	login_screen = lv_obj_create(NULL);
	lv_obj_add_style(login_screen, &theme_style_screen, 0);
	settingsrow_title(login_screen, cfg, "扫码登录网易云");
	int top = settingsrow_content_top(cfg);

	lv_obj_t *box = lv_obj_create(login_screen);
	lv_obj_set_size(box, cfg->screen_width - 2 * cfg->padding, LV_SIZE_CONTENT);
	lv_obj_align(box, LV_ALIGN_TOP_MID, 0, top + 20);
	lv_obj_set_style_bg_opa(box, 0, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	lv_obj_set_style_pad_row(box, 18, 0);
	lv_obj_set_scrollable(box, false);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

	login_message = lv_label_create(box);
	lv_label_set_long_mode(login_message, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(login_message, lv_pct(100));
	lv_obj_set_style_text_align(login_message, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(login_message, &theme_style_text, 0);
	lv_obj_set_style_text_font(login_message, &font_ui_20, 0);
	lv_label_set_text(login_message, "正在获取二维码…");

	int qr_size = cfg->screen_width - 2 * cfg->padding;
	if (qr_size > 200) {
		qr_size = 200;
	}
	login_qr = lv_qrcode_create(box);
	lv_qrcode_set_size(login_qr, qr_size);
	lv_qrcode_set_dark_color(login_qr, lv_color_black());
	lv_qrcode_set_light_color(login_qr, lv_color_white());
	lv_obj_set_style_border_color(login_qr, lv_color_white(), 0);
	lv_obj_set_style_border_width(login_qr, 10, 0);
	lv_obj_set_style_bg_color(login_qr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(login_qr, LV_OPA_COVER, 0);
	lv_obj_set_hidden(login_qr, true);

	login_countdown = lv_label_create(box);
	lv_obj_add_style(login_countdown, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(login_countdown, &font_ui_18, 0);
	lv_label_set_text(login_countdown, "");

	login_retry = login_button(box, "重新获取二维码", login_retry_cb);
	lv_obj_set_hidden(login_retry, true);

	lv_obj_add_event_cb(login_screen, login_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(login_screen, login_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(login_screen);
}

static void build_search_page(gui_config_t *cfg) {
	search_screen = lv_obj_create(NULL);
	lv_obj_add_style(search_screen, &theme_style_screen, 0);
	settingsrow_title(search_screen, cfg, "搜索");
	int top = settingsrow_content_top(cfg);

	// The kind of hit wanted, as a row of pills above the field: songs,
	// artists, albums or playlists.
	static const char *kind_labels[4] = {"单曲", "歌手", "专辑", "歌单"};
	lv_obj_t *kinds = lv_obj_create(search_screen);
	lv_obj_set_size(kinds, cfg->screen_width - 2 * cfg->padding, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(kinds, 0, 0);
	lv_obj_set_style_border_width(kinds, 0, 0);
	lv_obj_set_style_pad_all(kinds, 0, 0);
	lv_obj_set_style_pad_gap(kinds, 10, 0);
	lv_obj_set_scrollable(kinds, false);
	lv_obj_set_flex_flow(kinds, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(kinds, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_align(kinds, LV_ALIGN_TOP_LEFT, cfg->padding, top);
	for (int i = 0; i < 4; i++) {
		search_kind_pills[i] = settingsrow_pill(kinds, kind_labels[i], i, search_kind_cb);
		// The four fit on one line only with a little less padding than a
		// settings row gives its pills.
		lv_obj_set_style_pad_hor(search_kind_pills[i], 18, 0);
	}
	search_kind_refresh();
	int field_top = top + 56 + 12;

	search_field = lv_textarea_create(search_screen);
	lv_textarea_set_one_line(search_field, true);
	lv_textarea_set_placeholder_text(search_field, "输入名字搜索");
	lv_obj_set_size(search_field, cfg->screen_width - 2 * cfg->padding, 62);
	lv_obj_set_scrollbar_mode(search_field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(search_field, LV_ALIGN_TOP_LEFT, cfg->padding, field_top);
	lv_obj_add_style(search_field, &theme_style_card, 0);
	lv_obj_set_style_radius(search_field, 12, 0);
	lv_obj_set_style_border_width(search_field, 0, 0);
	lv_obj_set_style_shadow_width(search_field, 0, 0);
	lv_obj_set_style_pad_all(search_field, 14, 0);
	lv_obj_set_style_text_font(search_field, &font_ui_24, 0);
	keyboard_style_caret(search_field);

	search_keyboard = keyboard_create(search_screen, cfg->screen_width, 316, search_field, NULL, "搜索",
									  search_accept_cb, NULL);

	// The history block under the field: a heading with a 清空 pill, then the
	// past searches as chips in a box that scrolls when they do not fit above
	// the keyboard.
	int hist_top = field_top + 62 + 16;
	// The keyboard's candidate strip stands on top of the 316-px tray
	// (keyboard.c: a row high, (316 - 16 - 3*7) / 4 = 69 px), so the history
	// block stops above it rather than under it.
	int hist_h = (int)cfg->screen_height - 316 - 69 - 12 - hist_top;
	if (hist_h < 96) {
		hist_h = 96;
	}
	int content_w = cfg->screen_width - 2 * cfg->padding;

	search_history_head = lv_obj_create(search_screen);
	lv_obj_set_size(search_history_head, content_w, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_opa(search_history_head, 0, 0);
	lv_obj_set_style_border_width(search_history_head, 0, 0);
	lv_obj_set_style_pad_all(search_history_head, 0, 0);
	lv_obj_set_scrollable(search_history_head, false);
	lv_obj_set_flex_flow(search_history_head, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(search_history_head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_align(search_history_head, LV_ALIGN_TOP_LEFT, cfg->padding, hist_top);

	lv_obj_t *hist_label = lv_label_create(search_history_head);
	lv_label_set_text(hist_label, "最近搜索");
	lv_obj_add_style(hist_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(hist_label, &font_ui_20, 0);

	lv_obj_t *hist_clear = settingsrow_pill_text(search_history_head, "清空", 0, search_history_clear_cb);
	lv_obj_set_height(hist_clear, 44);
	lv_obj_set_style_pad_hor(hist_clear, 18, 0);

	search_history_box = lv_obj_create(search_screen);
	lv_obj_set_size(search_history_box, content_w, hist_h - 52);
	lv_obj_set_style_bg_opa(search_history_box, 0, 0);
	lv_obj_set_style_border_width(search_history_box, 0, 0);
	lv_obj_set_style_pad_all(search_history_box, 0, 0);
	lv_obj_set_style_pad_gap(search_history_box, 10, 0);
	lv_obj_set_scrollable(search_history_box, true);
	lv_obj_set_scroll_dir(search_history_box, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(search_history_box, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_flex_flow(search_history_box, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(search_history_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_align(search_history_box, LV_ALIGN_TOP_LEFT, cfg->padding, hist_top + 52);

	search_history_load();
	search_history_refresh();
	switcher_attach_back_gesture(search_screen);
}

static void build_list_page(gui_config_t *cfg) {
	list_screen = lv_obj_create(NULL);
	lv_obj_add_style(list_screen, &theme_style_screen, 0);
	list_container = settingsrow_page(list_screen, cfg, "搜索结果");
	list_title = settingsrow_page_title(list_screen);

	list_empty = lv_label_create(list_screen);
	lv_label_set_text(list_empty, "没有找到歌曲");
	lv_obj_set_style_text_align(list_empty, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(list_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(list_empty, &font_ui_24, 0);
	lv_obj_align(list_empty, LV_ALIGN_TOP_MID, 0, settingsrow_content_top(cfg) + 100);
	lv_obj_set_hidden(list_empty, true);

	// Reaching the end of the rows asks for the next page of the list.
	lv_obj_add_event_cb(list_container, list_scrolled_cb, LV_EVENT_SCROLL, NULL);
	switcher_attach_back_gesture(list_screen);
}

static void build_charts_page(gui_config_t *cfg) {
	charts_screen = lv_obj_create(NULL);
	lv_obj_add_style(charts_screen, &theme_style_screen, 0);
	charts_container = settingsrow_page(charts_screen, cfg, "排行榜");

	charts_empty = lv_label_create(charts_screen);
	lv_label_set_text(charts_empty, "暂无榜单");
	lv_obj_set_style_text_align(charts_empty, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(charts_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(charts_empty, &font_ui_24, 0);
	lv_obj_align(charts_empty, LV_ALIGN_TOP_MID, 0, settingsrow_content_top(cfg) + 100);
	lv_obj_set_hidden(charts_empty, true);

	switcher_attach_back_gesture(charts_screen);
}

// --- tile actions ------------------------------------------------------------
//
// A tile's action is a plain function; the callbacks above all took the LVGL
// event they ignore, so they are entered with a null one.

static void tile_daily(void) { open_daily_cb(NULL); }

static void tile_charts(void) { open_charts_cb(NULL); }

static void tile_liked(void) { open_liked_cb(NULL); }

static void tile_playlists(void) { open_playlists_cb(NULL); }

static void tile_search(void) { open_search_cb(NULL); }

static void tile_quality(void) { quality_row_cb(NULL); }

static void tile_cache(void) { cache_row_cb(NULL); }

static void tile_account(void) { account_row_cb(NULL); }

static void tile_cloud(void) {
	if (switcher_back_drag_active()) {
		return;
	}
	if (!netease_logged_in()) {
		toast_error("请先登录网易云");
		return;
	}
	job_t job = {0};
	job.kind = JOB_CLOUD;
	list_serial = list_open(&job);
	toast_busy("正在加载云盘…");
}

void neteasepage_init(gui_config_t *cfg) {
	// "quality" is the ladder index. Older builds stored only "hq" (standard or
	// 320k), so that decides for a config that has no index yet; a fresh install
	// starts at 320k, where the old default was 128k.
	long quality = config_get_int("netease", "quality", -1);
	if (quality < 0) {
		quality = config_get_bool("netease", "hq", true) ? 2 : 0;
		config_set_int("netease", "quality", quality);
		config_save();
	}
	apply_quality((int)quality);
	netease_screen = lv_obj_create(NULL);
	settingsrow_title(netease_screen, cfg, "网易云音乐");
	// The page's tiles: the same square cards as the main menu and the Music
	// page, 2 x 3 with the rest a scroll away. Each one opens what the list of
	// rows above used to, and the last three carry their current state on a
	// second line.
	static const grid_entry_t tiles[TILE_COUNT] = {
		[TILE_DAILY] = {"每日推荐", &ne_tile_daily, NULL, tile_daily},
		[TILE_CHARTS] = {"排行榜", &ne_tile_charts, NULL, tile_charts},
		[TILE_LIKED] = {"我喜欢的音乐", &ne_tile_liked, NULL, tile_liked},
		[TILE_PLAYLISTS] = {"我的歌单", &ne_tile_playlists, NULL, tile_playlists},
		[TILE_SEARCH] = {"搜索", &ne_tile_search, NULL, tile_search},
		[TILE_CLOUD] = {"我的音乐云盘", &ne_tile_cloud, NULL, tile_cloud},
		[TILE_QUALITY] = {"音质", &ne_tile_quality, NULL, tile_quality},
		[TILE_CACHE] = {"缓存", &ne_tile_cache, NULL, tile_cache},
		[TILE_ACCOUNT] = {"网易云账号", &ne_tile_account, NULL, tile_account},
	};
	home_grid = gridpage_build(netease_screen, cfg, tiles, TILE_COUNT, 2, 3, true);
	gridpage_set_scrolling(home_grid);
	refresh_quality_label();
	refresh_cache_label();
	update_account_label();

	build_list_page(cfg);
	build_charts_page(cfg);
	build_playlists_page(cfg);
	build_pick_page(cfg);
	build_search_page(cfg);
	build_login_page(cfg);
	lv_obj_add_event_cb(netease_screen, home_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	device_state_add_prepare_cb(neteasepage_prepare_track);
	start_worker();
}
