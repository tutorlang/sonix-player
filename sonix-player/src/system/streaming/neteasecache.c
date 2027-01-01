#include "neteasecache.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/core/utils.h"
#include "src/system/decode/growfile.h"
#include "src/system/net/http.h"

#define FETCH_TIMEOUT_SECS 25
#define FETCH_CHUNK 32768
#define COVER_LIMIT (4u * 1024u * 1024u)
#define ACTIVE_MAX 16

static char cache_dir[512];
// The quality a song was fetched at, part of its file name: <id>.<tag>.mp3.
// The bytes of a 128k MP3 and a FLAC of the same song are not interchangeable,
// so the cache must not hand a lower one over to a higher setting (or the
// reverse) -- the tag makes each quality its own file. Empty until the GUI has
// read its setting, which keeps the plain <id>.mp3 of older builds valid for
// the standard level.
static char cache_variant[16];
static __thread char last_error[192];

static void set_error(const char *what) { snprintf(last_error, sizeof(last_error), "%s", what ? what : ""); }

const char *neteasecache_last_error(void) { return last_error[0] ? last_error : ""; }

static pthread_mutex_t active_lock = PTHREAD_MUTEX_INITIALIZER;
static long long active_ids[ACTIVE_MAX];
static volatile bool network_wanted;

static bool active_has_locked(long long id) {
	for (int i = 0; i < ACTIVE_MAX; i++) {
		if (active_ids[i] == id) {
			return true;
		}
	}
	return false;
}

static bool active_any_locked(void) {
	for (int i = 0; i < ACTIVE_MAX; i++) {
		if (active_ids[i] != 0) {
			return true;
		}
	}
	return false;
}

static bool active_add(long long id) {
	pthread_mutex_lock(&active_lock);
	if (active_has_locked(id)) {
		pthread_mutex_unlock(&active_lock);
		return false;
	}
	bool added = false;
	for (int i = 0; i < ACTIVE_MAX; i++) {
		if (active_ids[i] == 0) {
			active_ids[i] = id;
			added = true;
			break;
		}
	}
	if (added) {
		network_wanted = true;
	}
	pthread_mutex_unlock(&active_lock);
	return added;
}

static void active_remove(long long id) {
	pthread_mutex_lock(&active_lock);
	for (int i = 0; i < ACTIVE_MAX; i++) {
		if (active_ids[i] == id) {
			active_ids[i] = 0;
		}
	}
	if (!active_any_locked()) {
		network_wanted = false;
	}
	pthread_mutex_unlock(&active_lock);
}

long long neteasecache_downloading_id(void) {
	pthread_mutex_lock(&active_lock);
	long long id = 0;
	for (int i = 0; i < ACTIVE_MAX; i++) {
		if (active_ids[i] != 0) {
			id = active_ids[i];
			break;
		}
	}
	pthread_mutex_unlock(&active_lock);
	return id;
}

bool neteasecache_is_active(long long id) {
	if (id <= 0) {
		return false;
	}
	pthread_mutex_lock(&active_lock);
	bool active = active_has_locked(id);
	pthread_mutex_unlock(&active_lock);
	return active;
}

void neteasecache_set_network_wanted(bool wanted) { network_wanted = wanted; }
bool neteasecache_network_wanted(void) { return network_wanted; }

void neteasecache_set_root(const char *sd_root) {
	if (!sd_root || !*sd_root) {
		cache_dir[0] = '\0';
		return;
	}
	snprintf(cache_dir, sizeof(cache_dir), "%s/%s", sd_root, NETEASECACHE_DIR);
}

bool neteasecache_ready(void) { return cache_dir[0] != '\0'; }

void neteasecache_set_variant(const char *tag) {
	cache_variant[0] = '\0';
	if (!tag) {
		return;
	}
	// Only what can safely travel in a file name: the tags are ASCII, but a
	// stray value must never reach a path.
	size_t n = 0;
	for (const char *p = tag; *p && n + 1 < sizeof(cache_variant); p++) {
		if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-') {
			cache_variant[n++] = *p;
		}
	}
	cache_variant[n] = '\0';
}

const char *neteasecache_dir(void) { return cache_dir[0] ? cache_dir : NULL; }

bool neteasecache_owns(const char *path) {
	if (!path || !cache_dir[0]) {
		return false;
	}
	size_t n = strlen(cache_dir);
	return strncmp(path, cache_dir, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static void cache_path(long long id, char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	if (!cache_dir[0]) {
		out[0] = '\0';
		return;
	}
	if (cache_variant[0]) {
		snprintf(out, size, "%.400s/%lld.%s.mp3", cache_dir, id, cache_variant);
	} else {
		snprintf(out, size, "%.400s/%lld.mp3", cache_dir, id);
	}
}

bool neteasecache_path_for(long long id, char *out, size_t size) {
	if (!out || size == 0 || id <= 0 || !cache_dir[0]) {
		if (out && size) {
			out[0] = '\0';
		}
		return false;
	}
	cache_path(id, out, size);
	return out[0] != '\0';
}

long long neteasecache_id_from_path(const char *path) {
	if (!path || !neteasecache_owns(path)) {
		return 0;
	}
	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	char *end = NULL;
	long long id = strtoll(base, &end, 10);
	if (end == base || id <= 0 || (*end != '.' && *end != '\0')) {
		return 0;
	}
	return id;
}

static bool ensure_dir(void) {
	if (!cache_dir[0]) {
		return false;
	}
	char path[512];
	snprintf(path, sizeof(path), "%s", cache_dir);
	for (char *p = path + 1; *p; p++) {
		if (*p != '/') {
			continue;
		}
		*p = '\0';
		mkdir(path, 0777);
		*p = '/';
	}
	if (mkdir(path, 0777) != 0 && errno != EEXIST) {
		fprintf(stderr, "neteasecache: cannot create %s: %s\n", path, strerror(errno));
		return false;
	}
	return true;
}

static bool has_done_marker(const char *path) {
	char done[700];
	snprintf(done, sizeof(done), "%.600s.done", path);
	struct stat st;
	return stat(done, &st) == 0;
}

bool neteasecache_find(long long id, char *out, size_t size) {
	if (out && size) {
		out[0] = '\0';
	}
	if (id <= 0 || !cache_dir[0]) {
		return false;
	}
	char path[640];
	cache_path(id, path, sizeof(path));
	struct stat st;
	if (path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && has_done_marker(path)) {
		if (out && size) {
			snprintf(out, size, "%s", path);
		}
		return true;
	}
	return false;
}

static void stem_of(const char *path, char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	snprintf(out, size, "%s", path);
	char *slash = strrchr(out, '/');
	char *dot = strrchr(slash ? slash + 1 : out, '.');
	if (dot) {
		*dot = '\0';
	}
}

static bool write_text_atomic(const char *path, const char *text) {
	if (!path || !text) {
		return false;
	}
	char tmp[700];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) {
		return false;
	}
	size_t len = strlen(text);
	bool ok = fwrite(text, 1, len, f) == len;
	if (fclose(f) != 0) {
		ok = false;
	}
	if (ok && rename(tmp, path) == 0) {
		return true;
	}
	remove(tmp);
	return false;
}

static void write_tags_lyric(const char *path, const netease_track_t *track, const char *lyric) {
	char stem[640];
	stem_of(path, stem, sizeof(stem));

	if (track) {
		char tags[700];
		snprintf(tags, sizeof(tags), "%.600s.tags", path);
		char text[1024];
		snprintf(text, sizeof(text), "title=%s\nartist=%s\nalbum=%s\ntrack=1\n", track->title, track->artist, track->album);
		if (!write_text_atomic(tags, text)) {
			fprintf(stderr, "neteasecache: cannot write %s\n", tags);
		}
	}

	if (lyric && lyric[0]) {
		char lrc[700];
		snprintf(lrc, sizeof(lrc), "%.600s.lrc", stem);
		write_text_atomic(lrc, lyric);
	}
}

static void write_cover_image(const char *path, const char *cover_url) {
	if (!cover_url || !cover_url[0]) {
		return;
	}
	char stem[640];
	stem_of(path, stem, sizeof(stem));
	char cover_path[700];
	snprintf(cover_path, sizeof(cover_path), "%.600s.jpg", stem);
	struct stat st;
	if (stat(cover_path, &st) == 0 && st.st_size > 0) {
		return;
	}
	char url[NETEASE_URL_MAX + 32];
	if (strncmp(cover_url, "http://", 7) == 0 && strstr(cover_url, ".music.126.net")) {
		snprintf(url, sizeof(url), "https://%s", cover_url + 7);
	} else {
		snprintf(url, sizeof(url), "%s", cover_url);
	}
	if (!strchr(url, '?')) {
		size_t used = strlen(url);
		snprintf(url + used, sizeof(url) - used, "?param=500y500");
	}
	char *body = NULL;
	size_t len = 0;
	if (!http_get(url, &body, &len, COVER_LIMIT, 8) || !body || len == 0) {
		free(body);
		return;
	}
	char tmp[720];
	snprintf(tmp, sizeof(tmp), "%s.tmp", cover_path);
	FILE *f = fopen(tmp, "wb");
	if (f) {
		bool ok = fwrite(body, 1, len, f) == len;
		if (fclose(f) != 0) {
			ok = false;
		}
		if (!ok || rename(tmp, cover_path) != 0) {
			remove(tmp);
		}
	}
	free(body);
}

void neteasecache_write_sidecars(const char *path, const netease_track_t *track, const char *lyric,
								 const char *cover_url) {
	if (!path || !path[0]) {
		return;
	}
	write_tags_lyric(path, track, lyric);
	write_cover_image(path, cover_url);
}

typedef struct {
	long long id;
	char url[NETEASE_URL_MAX];
	char path[640];
	FILE *file;
} download_job_t;

static void *download_thread(void *arg) {
	download_job_t *d = arg;
	thread_be_background("netease download");

	const char *err = NULL;
	long total = 0;
	long promised = 0;
	bool ok = false;

	http_stream_t stream;
	if (!http_stream_open(&stream, d->url, FETCH_TIMEOUT_SECS)) {
		const char *why = http_last_error();
		err = (why && why[0]) ? why : "无法连接音源服务器";
	} else {
		promised = stream.content_length;
		if (promised > 0) {
			// Now the server has said how big the file is. Tell growfile so a
			// seek knows which parts have not arrived yet.
			growfile_announce(d->path, promised);
		}
		char buf[FETCH_CHUNK];
		for (;;) {
			int n = http_stream_read(&stream, buf, (int)sizeof(buf));
			if (n < 0) {
				err = "下载中断";
				break;
			}
			if (n == 0) {
				break;
			}
			if (fwrite(buf, 1, (size_t)n, d->file) != (size_t)n) {
				err = errno == ENOSPC ? "存储卡已满" : "写入缓存失败";
				break;
			}
			total += n;
			if (total > NETEASECACHE_MAX_BYTES) {
				err = "歌曲文件过大";
				break;
			}
			growfile_progress(d->path, total);
		}
		http_stream_close(&stream);
		if (!err && total == 0) {
			err = "音源返回了空文件";
		}
		if (!err && promised > 0 && total != promised) {
			err = "下载不完整";
		}
		ok = err == NULL;
	}

	bool close_ok = fclose(d->file) == 0;
	d->file = NULL;
	if (ok && !close_ok) {
		err = "写入缓存失败";
		ok = false;
	}

	// The marker goes down before growfile_finish(): from the moment the file
	// stops growing, "complete" must already be true, or a queue reaching this
	// track in between would think it incomplete and start it over.
	if (ok) {
		char done[700];
		snprintf(done, sizeof(done), "%.600s.done", d->path);
		if (!write_text_atomic(done, "ok\n")) {
			err = "无法保存缓存标记";
			ok = false;
		}
	}
	if (ok) {
		growfile_finish(d->path, true);
		printf("neteasecache: %lld complete (%ld KB)\n", d->id, total / 1024);
	} else {
		growfile_finish(d->path, false);
		remove(d->path);
		fprintf(stderr, "neteasecache: %lld failed: %s\n", d->id, err ? err : "unknown");
	}
	active_remove(d->id);
	free(d);
	return NULL;
}

bool neteasecache_start(long long id, const char *url, const char *type, const netease_track_t *track,
						const char *lyric, const char *cover_url, char *out, size_t size) {
	(void)type;
	if (out && size) {
		out[0] = '\0';
	}
	set_error("");
	if (!out || size == 0 || id <= 0) {
		set_error("无效的下载请求");
		return false;
	}
	if (!neteasecache_ready()) {
		set_error("存储卡不可用");
		return false;
	}
	if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) {
		set_error("音源地址无效");
		return false;
	}
	if (neteasecache_find(id, out, size)) {
		return true;
	}
	if (!ensure_dir()) {
		set_error("无法创建缓存目录");
		return false;
	}

	char final_path[640];
	if (!neteasecache_path_for(id, final_path, sizeof(final_path))) {
		set_error("存储卡不可用");
		return false;
	}

	if (!active_add(id)) {
		if (neteasecache_is_active(id)) {
			// Already on its way: the player can read it as it stands.
			snprintf(out, size, "%s", final_path);
			return true;
		}
		set_error("同时下载的歌曲太多");
		return false;
	}

	// Metadata and lyrics first, so the player shows the right title and the
	// lyrics timeline from the first second rather than from the last.
	write_tags_lyric(final_path, track, lyric);

	FILE *file = fopen(final_path, "wb");
	if (!file) {
		set_error(errno == ENOSPC ? "存储卡已满" : "无法写入缓存文件");
		active_remove(id);
		return false;
	}
	setvbuf(file, NULL, _IONBF, 0);
	// Announced before the caller can hand the path to the player: the file is
	// there, empty, and a reader that opens it now waits for the pieces.
	growfile_announce(final_path, 0);

	download_job_t *job = calloc(1, sizeof(*job));
	if (!job) {
		fclose(file);
		growfile_finish(final_path, false);
		remove(final_path);
		active_remove(id);
		set_error("内存不足");
		return false;
	}
	job->id = id;
	snprintf(job->url, sizeof(job->url), "%s", url);
	snprintf(job->path, sizeof(job->path), "%s", final_path);
	job->file = file;

	pthread_t thread;
	if (pthread_create(&thread, NULL, download_thread, job) != 0) {
		free(job);
		fclose(file);
		growfile_finish(final_path, false);
		remove(final_path);
		active_remove(id);
		set_error("无法开始下载");
		return false;
	}
	pthread_detach(thread);

	// The audio is already coming down in its own thread. Fetch the cover now
	// rather than after the whole song: the player asks for it the moment the
	// track starts, and this way it is there. The timeout is bounded, so a
	// slow image host delays the start by seconds at worst, never the song.
	write_cover_image(final_path, cover_url);

	snprintf(out, size, "%s", final_path);
	return true;
}

long long neteasecache_used_bytes(void) {
	if (!cache_dir[0]) {
		return 0;
	}
	DIR *d = opendir(cache_dir);
	if (!d) {
		return 0;
	}
	long long total = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.') {
			continue;
		}
		char path[700];
		if ((size_t)snprintf(path, sizeof(path), "%s/%s", cache_dir, e->d_name) >= sizeof(path)) {
			continue;
		}
		struct stat st;
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
			total += (long long)st.st_size;
		}
	}
	closedir(d);
	return total;
}

int neteasecache_clear(void) {
	if (!cache_dir[0]) {
		return -1;
	}
	DIR *d = opendir(cache_dir);
	if (!d) {
		return -1;
	}
	int removed = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.') {
			continue;
		}
		char path[700];
		if ((size_t)snprintf(path, sizeof(path), "%s/%s", cache_dir, e->d_name) >= sizeof(path)) {
			continue;
		}
		// A growing file is a track on its way to the player: deleting it
		// would pull it out from under the decoder, so it stays.
		if (growfile_is_growing(path)) {
			continue;
		}
		if (remove(path) == 0) {
			removed++;
		}
	}
	closedir(d);
	return removed;
}

void neteasecache_clear_on_exit(void) {
	if (!cache_dir[0]) {
		return;
	}
	// Wake any reader still waiting on a growing file before its file goes.
	pthread_mutex_lock(&active_lock);
	for (int i = 0; i < ACTIVE_MAX; i++) {
		if (active_ids[i] != 0) {
			char path[640];
			cache_path(active_ids[i], path, sizeof(path));
			growfile_finish(path, false);
		}
	}
	pthread_mutex_unlock(&active_lock);

	DIR *d = opendir(cache_dir);
	if (!d) {
		return;
	}
	int removed = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.') {
			continue;
		}
		char path[700];
		if ((size_t)snprintf(path, sizeof(path), "%s/%s", cache_dir, e->d_name) >= sizeof(path)) {
			continue;
		}
		if (remove(path) == 0) {
			removed++;
		}
	}
	closedir(d);
	printf("neteasecache: cleared (%d files)\n", removed);
}
