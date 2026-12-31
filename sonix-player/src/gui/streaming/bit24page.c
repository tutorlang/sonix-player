#include "bit24page.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/keyboard.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/core/utils.h"
#include "src/system/streaming/bit24.h"

// 24bit.net, front end.
//
// One worker thread talks to the site: searching, fetching the chosen
// quality page, passing the site's quota check and downloading the file into
// Music/24bit. Results come back through gui_post(), so the worker never
// touches LVGL.

#define BIT24_RESULTS 30

lv_obj_t *bit24_screen;

static lv_obj_t *search_screen;
static lv_obj_t *search_field;
static keyboard_t *search_keyboard;
static lv_obj_t *results_screen;
static lv_obj_t *results_container;
static lv_obj_t *results_empty;
static lv_obj_t *quality_screen;

static bit24_song_t results[BIT24_RESULTS];
static int result_count;
static bit24_song_t selected_song;
static bool download_active;
static unsigned search_serial;

typedef enum {
	JOB_SEARCH = 0,
	JOB_DOWNLOAD,
} job_kind_t;

typedef struct {
	job_kind_t kind;
	unsigned serial;
	char query[256];
	bit24_song_t song;
	char type[2];
} job_t;

typedef struct {
	job_kind_t kind;
	unsigned serial;
	char error[192];
	bit24_song_t songs[BIT24_RESULTS];
	int count;
	char path[1024];
	char name[BIT24_NAME_MAX];
} result_t;

typedef struct {
	int percent;
	char name[BIT24_NAME_MAX];
} progress_t;

// --- the worker -------------------------------------------------------------

static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_ready = PTHREAD_COND_INITIALIZER;
static job_t pending;
static bool have_pending;
static bool worker_started;
static unsigned job_serial;

static unsigned submit_job(const job_t *job) {
	pthread_mutex_lock(&job_lock);
	pending = *job;
	pending.serial = ++job_serial;
	unsigned serial = pending.serial;
	have_pending = true;
	pthread_cond_signal(&job_ready);
	pthread_mutex_unlock(&job_lock);
	return serial;
}

static void result_cb(void *user);
static void progress_cb(void *user);
static void fill_results(void);

static void download_progress(long long done, long long total, int percent, void *user) {
	(void)done;
	(void)total;
	(void)user;
	progress_t *p = calloc(1, sizeof(*p));
	if (!p) {
		return;
	}
	p->percent = percent;
	snprintf(p->name, sizeof(p->name), "%s", selected_song.name);
	if (!gui_post(progress_cb, p)) {
		free(p);
	}
}

static void *worker_main(void *arg) {
	(void)arg;
	thread_be_background("bit24");
	for (;;) {
		pthread_mutex_lock(&job_lock);
		while (!have_pending) {
			pthread_cond_wait(&job_ready, &job_lock);
		}
		job_t job = pending;
		have_pending = false;
		pthread_mutex_unlock(&job_lock);

		result_t *res = calloc(1, sizeof(*res));
		if (!res) {
			continue;
		}
		res->kind = job.kind;
		res->serial = job.serial;
		switch (job.kind) {
		case JOB_SEARCH:
			res->count = bit24_search(job.query, res->songs, BIT24_RESULTS);
			if (res->count < 0) {
				res->count = 0;
				snprintf(res->error, sizeof(res->error), "%s", bit24_last_error());
			}
			break;
		case JOB_DOWNLOAD: {
			bit24_item_t item;
			if (!bit24_detail(&job.song, job.type, &item)) {
				snprintf(res->error, sizeof(res->error), "%s", bit24_last_error());
				break;
			}
			if (!bit24_allow_download(&item, job.type)) {
				snprintf(res->error, sizeof(res->error), "%s", bit24_last_error());
				bit24_item_free(&item);
				break;
			}
			if (!bit24_download(&item, download_progress, NULL, res->path, sizeof(res->path))) {
				snprintf(res->error, sizeof(res->error), "%s", bit24_last_error());
			} else {
				snprintf(res->name, sizeof(res->name), "%s", item.name);
			}
			bit24_item_free(&item);
			break;
		}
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

// --- GUI callbacks ----------------------------------------------------------

static void progress_cb(void *user) {
	progress_t *p = user;
	if (!p) {
		return;
	}
	if (download_active && lv_screen_active()) {
		char text[BIT24_NAME_MAX + 32];
		snprintf(text, sizeof(text), "正在下载 %.20s… %d%%", p->name, p->percent);
		toast_busy(text);
	}
	free(p);
}

static void result_cb(void *user) {
	result_t *res = user;
	if (!res) {
		return;
	}
	switch (res->kind) {
	case JOB_SEARCH:
		if (res->serial != search_serial) {
			break;
		}
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
			break;
		}
		result_count = res->count;
		if (result_count > BIT24_RESULTS) {
			result_count = BIT24_RESULTS;
		}
		for (int i = 0; i < result_count; i++) {
			results[i] = res->songs[i];
		}
		fill_results();
		switch_screen(results_screen);
		break;
	case JOB_DOWNLOAD:
		download_active = false;
		toast_busy_end();
		if (res->error[0]) {
			toast_error(res->error);
		} else {
			char text[BIT24_NAME_MAX + 48];
			snprintf(text, sizeof(text), "已下载：%s", res->name);
			toast_success(text);
		}
		break;
	}
	free(res);
}

// --- pages ------------------------------------------------------------------

static void row_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	if (download_active) {
		toast_plain("正在下载中，请稍候");
		return;
	}
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (index < 0 || index >= result_count) {
		return;
	}
	selected_song = results[index];
	switch_screen(quality_screen);
}

static void make_row(int index) {
	const bit24_song_t *s = &results[index];
	lv_obj_t *row = lv_btn_create(results_container);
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

	lv_obj_t *title = lv_label_create(row);
	lv_label_set_text(title, s->name);
	lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(title, lv_pct(100));
	lv_obj_set_height(title, lv_font_get_line_height(&font_ui_22));
	lv_obj_add_style(title, &theme_style_text, 0);
	lv_obj_set_style_text_font(title, &font_ui_22, 0);

	lv_obj_t *sub = lv_label_create(row);
	char detail[400];
	if (s->album[0]) {
		snprintf(detail, sizeof(detail), "%s · %s", s->player, s->album);
	} else {
		snprintf(detail, sizeof(detail), "%s", s->player);
	}
	lv_label_set_text(sub, detail);
	lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
	lv_obj_set_width(sub, lv_pct(100));
	lv_obj_set_height(sub, lv_font_get_line_height(&font_ui_18));
	lv_obj_add_style(sub, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(sub, &font_ui_18, 0);
}

static void fill_results(void) {
	lv_obj_clean(results_container);
	for (int i = 0; i < result_count; i++) {
		make_row(i);
	}
	lv_obj_set_hidden(results_empty, result_count != 0);
}

static void search_accept_cb(lv_event_t *e) {
	(void)e;
	if (!search_field) {
		return;
	}
	if (download_active) {
		toast_plain("正在下载中，请稍候");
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
	job_t job = {0};
	job.kind = JOB_SEARCH;
	snprintf(job.query, sizeof(job.query), "%s", start);
	search_serial = submit_job(&job);
	toast_busy("正在搜索…");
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

static void quality_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active()) {
		return;
	}
	if (download_active) {
		toast_plain("正在下载中，请稍候");
		return;
	}
	const char *type = lv_event_get_user_data(e);
	if (!type || !type[0]) {
		return;
	}
	job_t job = {0};
	job.kind = JOB_DOWNLOAD;
	job.song = selected_song;
	snprintf(job.type, sizeof(job.type), "%s", type);
	download_active = true;
	submit_job(&job);
	// The results page is where the user came from; going back there lets the
	// toast stay the only thing that moves while the transfer runs.
	if (lv_screen_active() == quality_screen) {
		switch_screen(results_screen);
	}
	toast_busy("正在准备下载…");
}

static void build_search_page(gui_config_t *cfg) {
	search_screen = lv_obj_create(NULL);
	lv_obj_add_style(search_screen, &theme_style_screen, 0);
	settingsrow_title(search_screen, cfg, "搜索 24bit");
	int top = settingsrow_content_top(cfg);

	search_field = lv_textarea_create(search_screen);
	lv_textarea_set_one_line(search_field, true);
	lv_textarea_set_placeholder_text(search_field, "输入歌名或歌手");
	lv_obj_set_size(search_field, cfg->screen_width - 2 * cfg->padding, 62);
	lv_obj_set_scrollbar_mode(search_field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(search_field, LV_ALIGN_TOP_LEFT, cfg->padding, top);
	lv_obj_add_style(search_field, &theme_style_card, 0);
	lv_obj_set_style_radius(search_field, 12, 0);
	lv_obj_set_style_border_width(search_field, 0, 0);
	lv_obj_set_style_shadow_width(search_field, 0, 0);
	lv_obj_set_style_pad_all(search_field, 14, 0);
	lv_obj_set_style_text_font(search_field, &font_ui_24, 0);
	keyboard_style_caret(search_field);

	search_keyboard = keyboard_create(search_screen, cfg->screen_width, 316, search_field, NULL, "搜索",
									  search_accept_cb, NULL);
	switcher_attach_back_gesture(search_screen);
}

static void build_results_page(gui_config_t *cfg) {
	results_screen = lv_obj_create(NULL);
	lv_obj_add_style(results_screen, &theme_style_screen, 0);
	results_container = settingsrow_page(results_screen, cfg, "搜索结果");

	results_empty = lv_label_create(results_screen);
	lv_label_set_text(results_empty, "没有找到歌曲");
	lv_obj_set_style_text_align(results_empty, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(results_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(results_empty, &font_ui_24, 0);
	lv_obj_align(results_empty, LV_ALIGN_TOP_MID, 0, settingsrow_content_top(cfg) + 100);
	lv_obj_set_hidden(results_empty, true);

	switcher_attach_back_gesture(results_screen);
}

static void build_quality_page(gui_config_t *cfg) {
	quality_screen = lv_obj_create(NULL);
	lv_obj_add_style(quality_screen, &theme_style_screen, 0);
	lv_obj_t *container = settingsrow_page(quality_screen, cfg, "选择音质");
	settingsrow_action(container, "无损 16bit 44kHz", quality_clicked_cb, (void *)"b");
	settingsrow_action(container, "母带 24bit 96kHz", quality_clicked_cb, (void *)"c");
	settingsrow_action(container, "至臻母带 24bit 192kHz", quality_clicked_cb, (void *)"a");
	switcher_attach_back_gesture(quality_screen);
}

void bit24page_init(gui_config_t *cfg) {
	bit24_set_root(cfg->sd_root_path);
	bit24_screen = lv_obj_create(NULL);
	lv_obj_add_style(bit24_screen, &theme_style_screen, 0);
	lv_obj_t *home = settingsrow_page(bit24_screen, cfg, "24bit 无损音乐");
	settingsrow_action(home, "搜索歌曲", open_search_cb, NULL);
	settingsrow_heading(home, "下载保存到 Music/24bit，可在音乐库中扫描到");
	switcher_attach_back_gesture(bit24_screen);

	build_search_page(cfg);
	build_results_page(cfg);
	build_quality_page(cfg);
	start_worker();
}
