#include "neteasecache.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/net/http.h"

#define FETCH_TIMEOUT_SECS 25
#define FETCH_CHUNK 32768
#define COVER_LIMIT (4u * 1024u * 1024u)

static char cache_dir[512];
static __thread char last_error[192];

static void set_error(const char *what) { snprintf(last_error, sizeof(last_error), "%s", what ? what : ""); }

const char *neteasecache_last_error(void) { return last_error[0] ? last_error : ""; }

static pthread_mutex_t active_lock = PTHREAD_MUTEX_INITIALIZER;
static long long active_id;
static volatile bool network_wanted;

long long neteasecache_downloading_id(void) {
	pthread_mutex_lock(&active_lock);
	long long id = active_id;
	pthread_mutex_unlock(&active_lock);
	return id;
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

const char *neteasecache_dir(void) { return cache_dir[0] ? cache_dir : NULL; }

bool neteasecache_owns(const char *path) {
	if (!path || !cache_dir[0]) {
		return false;
	}
	size_t n = strlen(cache_dir);
	return strncmp(path, cache_dir, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static const char *extension_for(const char *type) {
	return (type && strcmp(type, "flac") == 0) ? "flac" : "mp3";
}

static void cache_path(long long id, const char *ext, char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	if (!cache_dir[0]) {
		out[0] = '\0';
		return;
	}
	snprintf(out, size, "%.400s/%lld.%s", cache_dir, id, ext ? ext : "mp3");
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

bool neteasecache_find(long long id, char *out, size_t size) {
	static const char *const EXTS[] = {"mp3", "flac"};
	for (size_t i = 0; i < sizeof(EXTS) / sizeof(EXTS[0]); i++) {
		char path[640];
		cache_path(id, EXTS[i], path, sizeof(path));
		struct stat st;
		if (path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
			if (out && size) {
				snprintf(out, size, "%s", path);
			}
			return true;
		}
	}
	if (out && size) {
		out[0] = '\0';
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

static void write_sidecars(const char *path, const netease_track_t *track, const char *lyric, const char *cover_url) {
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

	if (!cover_url || !cover_url[0]) {
		return;
	}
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
	if (!http_get(url, &body, &len, COVER_LIMIT, 15) || !body || len == 0) {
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

bool neteasecache_download(long long id, const char *url, const char *type, const netease_track_t *track,
						   const char *lyric, const char *cover_url, char *out, size_t size) {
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

	const char *ext = extension_for(type);
	char final_path[640];
	cache_path(id, ext, final_path, sizeof(final_path));
	char part_path[680];
	snprintf(part_path, sizeof(part_path), "%s.part", final_path);

	pthread_mutex_lock(&active_lock);
	active_id = id;
	pthread_mutex_unlock(&active_lock);
	network_wanted = true;

	FILE *f = fopen(part_path, "wb");
	if (!f) {
		set_error(errno == ENOSPC ? "存储卡已满" : "无法写入缓存文件");
		goto fail;
	}

	http_stream_t stream;
	if (!http_stream_open(&stream, url, FETCH_TIMEOUT_SECS)) {
		const char *why = http_last_error();
		set_error(why && why[0] ? why : "无法连接音源服务器");
		fclose(f);
		f = NULL;
		goto fail;
	}

	long total = 0;
	long promised = stream.content_length;
	char buf[FETCH_CHUNK];
	for (;;) {
		int n = http_stream_read(&stream, buf, (int)sizeof(buf));
		if (n < 0) {
			set_error("下载中断");
			break;
		}
		if (n == 0) {
			break;
		}
		if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
			set_error(errno == ENOSPC ? "存储卡已满" : "写入缓存失败");
			break;
		}
		total += n;
		if (total > NETEASECACHE_MAX_BYTES) {
			set_error("歌曲文件过大");
			break;
		}
	}
	http_stream_close(&stream);
	bool ok = fclose(f) == 0;
	f = NULL;
	if (!ok) {
		if (!last_error[0]) {
			set_error("写入缓存失败");
		}
		goto fail;
	}
	if (!last_error[0] && total == 0) {
		set_error("音源返回了空文件");
	}
	if (!last_error[0] && promised > 0 && total != promised) {
		set_error("下载不完整");
	}
	if (last_error[0]) {
		goto fail;
	}
	if (rename(part_path, final_path) != 0) {
		set_error("无法保存歌曲文件");
		goto fail;
	}
	part_path[0] = '\0';

	write_sidecars(final_path, track, lyric, cover_url);
	snprintf(out, size, "%s", final_path);

	pthread_mutex_lock(&active_lock);
	if (active_id == id) {
		active_id = 0;
	}
	pthread_mutex_unlock(&active_lock);
	network_wanted = false;
	printf("neteasecache: %lld complete (%ld KB)\n", id, total / 1024);
	return true;

fail:
	if (f) {
		fclose(f);
	}
	if (part_path[0]) {
		remove(part_path);
	}
	pthread_mutex_lock(&active_lock);
	if (active_id == id) {
		active_id = 0;
	}
	pthread_mutex_unlock(&active_lock);
	network_wanted = false;
	return false;
}

void neteasecache_clear_on_exit(void) {
	if (!cache_dir[0]) {
		return;
	}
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
