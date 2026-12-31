#include "bit24.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "src/system/core/json.h"
#include "src/system/net/http.h"

#define BIT24_API "https://www.24bit.net/api"
#define BIT24_WEB "https://www.24bit.net"
#define BIT24_PAGE_LIMIT (512 * 1024)
#define BIT24_API_LIMIT (256 * 1024)
#define BIT24_DOWNLOAD_CHUNK 32768
#define BIT24_MAX_BYTES (1024LL * 1024LL * 1024LL)
// A browser user agent for the site itself: Cloudflare fronts 24bit.net and
// serves a stripped page to unrecognised agents, without the item payload.
#define BIT24_USER_AGENT "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120 Safari/537.36"

static char sd_root[512];
static char session_account[128];
static char session_token[256];
static __thread char last_error[192];
static volatile bool downloading;

static void set_error(const char *what) { snprintf(last_error, sizeof(last_error), "%s", what ? what : ""); }

const char *bit24_last_error(void) { return last_error[0] ? last_error : ""; }

static void session_path(char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	if (!sd_root[0]) {
		out[0] = '\0';
		return;
	}
	snprintf(out, size, "%s/.local/bit24.ini", sd_root);
}

static void load_session(void) {
	session_account[0] = '\0';
	session_token[0] = '\0';
	char path[600];
	session_path(path, sizeof(path));
	if (!path[0]) {
		return;
	}
	FILE *f = fopen(path, "rb");
	if (!f) {
		return;
	}
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		char *nl = strpbrk(line, "\r\n");
		if (nl) {
			*nl = '\0';
		}
		if (strncmp(line, "account=", 8) == 0) {
			snprintf(session_account, sizeof(session_account), "%s", line + 8);
		} else if (strncmp(line, "token=", 6) == 0) {
			snprintf(session_token, sizeof(session_token), "%s", line + 6);
		}
	}
	fclose(f);
}

static void save_session(void) {
	char path[600];
	session_path(path, sizeof(path));
	if (!path[0]) {
		return;
	}
	char dir[600];
	snprintf(dir, sizeof(dir), "%s/.local", sd_root);
	mkdir(dir, 0777);
	char tmp[620];
	snprintf(tmp, sizeof(tmp), "%s.part", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) {
		fprintf(stderr, "bit24: cannot save session\n");
		return;
	}
	fprintf(f, "account=%s\ntoken=%s\n", session_account, session_token);
	bool ok = fflush(f) == 0;
	if (fclose(f) != 0) {
		ok = false;
	}
	if (!ok || rename(tmp, path) != 0) {
		remove(tmp);
		fprintf(stderr, "bit24: cannot save session\n");
	}
}

void bit24_set_root(const char *root) {
	if (!root || !*root) {
		sd_root[0] = '\0';
		return;
	}
	snprintf(sd_root, sizeof(sd_root), "%s", root);
	load_session();
}

bool bit24_logged_in(void) { return session_token[0] != '\0'; }
const char *bit24_account(void) { return session_account; }

bool bit24_downloading(void) { return downloading; }

static bool json_string(const char *s, char *out, size_t size) {
	size_t o = 0;
	if (!out || size < 3) {
		return false;
	}
	out[o++] = '"';
	for (; s && *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			if (o + 2 >= size) {
				return false;
			}
			out[o++] = '\\';
			out[o++] = (char)c;
		} else if (c == '\n' || c == '\r' || c == '\t') {
			if (o + 2 >= size) {
				return false;
			}
			out[o++] = '\\';
			out[o++] = c == '\n' ? 'n' : c == '\r' ? 'r' : 't';
		} else if (c < 0x20) {
			if (o + 6 >= size) {
				return false;
			}
			o += (size_t)snprintf(out + o, size - o, "\\u%04x", c);
		} else {
			if (o + 1 >= size) {
				return false;
			}
			out[o++] = (char)c;
		}
	}
	if (o + 2 > size) {
		return false;
	}
	out[o++] = '"';
	out[o] = '\0';
	return true;
}

// The browser-shaped headers the site answers: Cloudflare fronts it, and a
// request with a foreign user agent is served a challenge or a stripped page.
// The account cookie and Token header are what carry a signed-in session; the
// front end sends both (the cookie by being a same-origin fetch, the header
// explicitly), and the site checks whichever it reads first.
static void build_headers(char *out, size_t size, const char *accept) {
	int n = snprintf(out, size,
					 "Referer: https://www.24bit.net/\r\nOrigin: https://www.24bit.net\r\nAccept: %s\r\n",
					 accept ? accept : "application/json");
	if (n < 0 || (size_t)n >= size || !session_token[0]) {
		return;
	}
	size_t used = (size_t)n;
	snprintf(out + used, size - used, "Token: %s\r\nCookie: account=%s; token=%s\r\n", session_token, session_account,
			 session_token);
}

// POSTs a JSON body to the site's API. The site speaks JSON in and JSON out;
// its responses are small (a search page, a quota answer).
static bool api_post(const char *path, const char *body, char **out, size_t *out_len, int *status_out) {
	char url[512];
	snprintf(url, sizeof(url), "%s%s", BIT24_API, path);
	char headers[1024];
	build_headers(headers, sizeof(headers), "application/json");
	http_req_t req = {0};
	req.method = "POST";
	req.extra_headers = headers;
	req.body = body;
	req.content_type = "application/json";
	req.user_agent = BIT24_USER_AGENT;
	req.want_error_body = true;
	return http_request(url, &req, out, out_len, BIT24_API_LIMIT, 25, status_out);
}

static bool field_str(const json_doc_t *doc, int obj, const char *key, char *out, size_t size) {
	if (out && size) {
		out[0] = '\0';
	}
	if (obj < 0 || !out || size == 0) {
		return false;
	}
	return json_obj_str(doc, obj, key, out, size) && out[0];
}

// Unescapes one level of the RSC script-string escaping: \" becomes " and \\
// becomes \. Everything else (including a JSON \n escape) is left alone, so
// the object that follows can go straight into json_parse().
static char *unescape_rsc(const char *src, size_t len, size_t *out_len) {
	char *dst = malloc(len + 1);
	if (!dst) {
		return NULL;
	}
	size_t o = 0;
	for (size_t i = 0; i < len; i++) {
		if (src[i] == '\\' && i + 1 < len) {
			char c = src[i + 1];
			if (c == '"' || c == '\\') {
				dst[o++] = c;
				i++;
				continue;
			}
		}
		dst[o++] = src[i];
	}
	dst[o] = '\0';
	if (out_len) {
		*out_len = o;
	}
	return dst;
}

// Finds the balanced JSON object after "itemMusic": in the unescaped page.
static bool extract_item_music(const char *html, size_t html_len, char *out, size_t out_size) {
	size_t un_len = 0;
	char *un = unescape_rsc(html, html_len, &un_len);
	if (!un) {
		return false;
	}
	const char *mark = strstr(un, "\"itemMusic\"");
	if (!mark) {
		free(un);
		return false;
	}
	const char *colon = strchr(mark, ':');
	if (!colon) {
		free(un);
		return false;
	}
	const char *brace = strchr(colon, '{');
	if (!brace) {
		free(un);
		return false;
	}
	size_t o = 0;
	int depth = 0;
	bool in_string = false;
	bool escape = false;
	for (const char *p = brace; *p; p++) {
		char c = *p;
		if (o + 1 >= out_size) {
			break;
		}
		out[o++] = c;
		if (in_string) {
			if (escape) {
				escape = false;
			} else if (c == '\\') {
				escape = true;
			} else if (c == '"') {
				in_string = false;
			}
		} else if (c == '"') {
			in_string = true;
		} else if (c == '{') {
			depth++;
		} else if (c == '}') {
			depth--;
			if (depth == 0) {
				break;
			}
		}
	}
	out[o] = '\0';
	free(un);
	return depth == 0 && o > 2;
}

int bit24_search(const char *query, bit24_song_t *out, int max) {
	set_error("");
	if (!query || !query[0] || !out || max <= 0) {
		set_error("搜索内容为空");
		return -1;
	}
	if (max > 30) {
		max = 30;
	}
	char encoded[768];
	if (!http_url_encode(query, encoded, sizeof(encoded))) {
		set_error("搜索内容太长");
		return -1;
	}
	char key_json[1024];
	if (!json_string(encoded, key_json, sizeof(key_json))) {
		set_error("搜索内容太长");
		return -1;
	}
	char body[1200];
	snprintf(body, sizeof(body), "{\"keyword\":%s,\"page\":1}", key_json);

	char *resp = NULL;
	size_t resp_len = 0;
	int status = 0;
	if (!api_post("/player/searchOnlineMusicTwo", body, &resp, &resp_len, &status) || !resp) {
		set_error(status == 0 ? "无法连接 24bit 站点" : "24bit 搜索失败");
		free(resp);
		return -1;
	}
	json_doc_t doc;
	bool parsed = json_parse(resp, &doc);
	free(resp);
	if (!parsed) {
		set_error("24bit 返回了无法识别的数据");
		return -1;
	}
	int root = json_root(&doc);
	bool ok = json_obj_bool(&doc, root, "status", false);
	int result = json_get(&doc, root, "result");
	int count = json_len(&doc, result);
	if (!ok) {
		char message[128] = "";
		if (result >= 0 && doc.toks[result].type == JSON_OBJECT) {
			json_obj_str(&doc, result, "message", message, sizeof(message));
		}
		set_error(message[0] ? message : "24bit 搜索失败");
		json_free(&doc);
		return -1;
	}
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		int song = json_at(&doc, result, i);
		if (song < 0 || doc.toks[song].type != JSON_OBJECT) {
			continue;
		}
		bit24_song_t *s = &out[written];
		memset(s, 0, sizeof(*s));
		if (!field_str(&doc, song, "id", s->id, sizeof(s->id)) || !field_str(&doc, song, "name", s->name, sizeof(s->name))) {
			continue;
		}
		field_str(&doc, song, "player", s->player, sizeof(s->player));
		field_str(&doc, song, "album", s->album, sizeof(s->album));
		field_str(&doc, song, "cover", s->cover, sizeof(s->cover));
		written++;
	}
	json_free(&doc);
	fprintf(stderr, "bit24: search '%s' -> %d\n", query, written);
	return written;
}

void bit24_item_free(bit24_item_t *item) {
	if (!item) {
		return;
	}
	free(item->lrc);
	item->lrc = NULL;
}

static void trim_copy(char *out, size_t size, const char *s) {
	if (!out || size == 0) {
		return;
	}
	if (!s) {
		out[0] = '\0';
		return;
	}
	while (*s && isspace((unsigned char)*s)) {
		s++;
	}
	size_t n = strlen(s);
	while (n > 0 && isspace((unsigned char)s[n - 1])) {
		n--;
	}
	if (n >= size) {
		n = size - 1;
	}
	memcpy(out, s, n);
	out[n] = '\0';
}

static bool same_text(const char *a, const char *b) {
	char ta[BIT24_NAME_MAX], tb[BIT24_NAME_MAX];
	trim_copy(ta, sizeof(ta), a);
	trim_copy(tb, sizeof(tb), b);
	return ta[0] && strcasecmp(ta, tb) == 0;
}

static bool valid_type(const char *type) {
	return type && type[0] && type[1] == '\0' && (type[0] == 'a' || type[0] == 'b' || type[0] == 'c');
}

bool bit24_detail(const bit24_song_t *song, const char *type, bit24_item_t *out) {
	set_error("");
	if (!song || !valid_type(type) || !out) {
		set_error("参数无效");
		return false;
	}
	memset(out, 0, sizeof(*out));
	for (const char *p = song->id; *p; p++) {
		if (!isalnum((unsigned char)*p)) {
			set_error("歌曲编号无效");
			return false;
		}
	}
	char url[512];
	snprintf(url, sizeof(url), "%s/music/%s/%s", BIT24_WEB, type, song->id);
	char *page = NULL;
	size_t page_len = 0;
	int status = 0;
	char headers[1024];
	build_headers(headers, sizeof(headers), "text/html,application/xhtml+xml");
	http_req_t req = {0};
	req.method = "GET";
	req.extra_headers = headers;
	req.user_agent = BIT24_USER_AGENT;
	req.want_error_body = true;
	if (!http_request(url, &req, &page, &page_len, BIT24_PAGE_LIMIT, 25, &status) || !page) {
		set_error(status == 404 ? "这个音质没有资源" : "无法连接 24bit 站点");
		free(page);
		return false;
	}

	char obj[BIT24_PAGE_LIMIT];
	bool found = extract_item_music(page, page_len, obj, sizeof(obj));
	if (!found) {
		// The site puts a friendly HTML notice in place of the page when the
		// anonymous daily visit quota is spent. Say that rather than "not
		// available", because the fix is signing in.
		if (strstr(page, "访问已达限额") || strstr(page, "今日访问已达限额")) {
			set_error("24bit 今日访问已达限额，请登录 24bit 账号");
		} else {
			set_error("这个音质暂不可用");
		}
		free(page);
		return false;
	}
	free(page);
	json_doc_t doc;
	if (!json_parse(obj, &doc)) {
		set_error("24bit 页面数据无法解析");
		return false;
	}
	int root = json_root(&doc);
	field_str(&doc, root, "id", out->id, sizeof(out->id));
	field_str(&doc, root, "name", out->name, sizeof(out->name));
	field_str(&doc, root, "player", out->player, sizeof(out->player));
	field_str(&doc, root, "album", out->album, sizeof(out->album));
	field_str(&doc, root, "cover", out->cover, sizeof(out->cover));
	field_str(&doc, root, "url", out->url, sizeof(out->url));
	field_str(&doc, root, "format", out->format, sizeof(out->format));
	field_str(&doc, root, "quality", out->quality, sizeof(out->quality));
	field_str(&doc, root, "size", out->size, sizeof(out->size));
	char *lrc = malloc(65536);
	if (lrc) {
		lrc[0] = '\0';
		if (json_obj_str(&doc, root, "lrc", lrc, 65536) && lrc[0]) {
			out->lrc = lrc;
		} else {
			free(lrc);
		}
	}
	json_free(&doc);

	if (!out->url[0]) {
		bit24_item_free(out);
		set_error("这个音质没有可下载的文件");
		return false;
	}
	if (strcasecmp(out->format, "flac") != 0 && strcasecmp(out->format, "mp3") != 0) {
		char msg[96];
		snprintf(msg, sizeof(msg), "暂不支持这种格式（%s）", out->format[0] ? out->format : "未知");
		bit24_item_free(out);
		set_error(msg);
		return false;
	}
	// The site sometimes answers with a different song for a quality it does
	// not hold (seen on the 24bit/192k and 24bit/96k pages of popular tracks).
	// Saving that under the requested name would be worse than saying no.
	if (!same_text(out->name, song->name) || !same_text(out->player, song->player)) {
		fprintf(stderr, "bit24: quality %s for '%s' by '%s' returned '%s' by '%s'\n", type, song->name, song->player,
				out->name, out->player);
		bit24_item_free(out);
		set_error("这个音质暂不可用（站点返回了其他歌曲）");
		return false;
	}
	fprintf(stderr, "bit24: %s/%s: %s - %s [%s %s]\n", type, song->id, out->name, out->player, out->quality, out->size);
	return true;
}

bool bit24_allow_download(const bit24_item_t *item, const char *type) {
	set_error("");
	if (!item || !valid_type(type)) {
		set_error("参数无效");
		return false;
	}
	char t[8], n[BIT24_NAME_MAX * 2], p[256], a[BIT24_ALBUM_MAX * 2];
	if (!json_string(type, t, sizeof(t)) || !json_string(item->name, n, sizeof(n)) || !json_string(item->player, p, sizeof(p)) ||
		!json_string(item->album[0] ? item->album : "未知", a, sizeof(a))) {
		set_error("歌曲信息太长");
		return false;
	}
	char body[BIT24_ALBUM_MAX * 2 + BIT24_NAME_MAX * 2 + 512];
	snprintf(body, sizeof(body), "{\"type\":%s,\"name\":%s,\"player\":%s,\"album\":%s}", t, n, p, a);

	char *resp = NULL;
	size_t resp_len = 0;
	int status = 0;
	if (!api_post("/music/getOnlineDownload", body, &resp, &resp_len, &status) || !resp) {
		set_error(status == 0 ? "无法连接 24bit 站点" : "24bit 下载请求失败");
		free(resp);
		return false;
	}
	json_doc_t doc;
	bool parsed = json_parse(resp, &doc);
	free(resp);
	if (!parsed) {
		set_error("24bit 返回了无法识别的数据");
		return false;
	}
	int root = json_root(&doc);
	bool ok = json_obj_bool(&doc, root, "status", false);
	int result = json_get(&doc, root, "result");
	bool allowed = false;
	if (ok) {
		if (result >= 0 && doc.toks[result].type == JSON_STRING) {
			char text[128] = "";
			json_str(&doc, result, text, sizeof(text));
			if (strcmp(text, "limit") == 0) {
				set_error("今日下载额度已用完，登录 24bit 账号可获取更多额度");
			} else {
				allowed = true;
			}
		} else {
			allowed = true;
		}
	} else {
		char message[128] = "";
		if (result >= 0 && doc.toks[result].type == JSON_OBJECT) {
			json_obj_str(&doc, result, "message", message, sizeof(message));
		}
		set_error(message[0] ? message : "站点拒绝了这次下载");
	}
	json_free(&doc);
	return allowed;
}

bool bit24_login(const char *account, const char *password) {
	set_error("");
	if (!account || !account[0] || !password || !password[0]) {
		set_error("请输入账号和密码");
		return false;
	}
	char a[256], p[256];
	if (!json_string(account, a, sizeof(a)) || !json_string(password, p, sizeof(p))) {
		set_error("账号或密码太长");
		return false;
	}
	char body[700];
	snprintf(body, sizeof(body), "{\"account\":%s,\"password\":%s}", a, p);
	char *resp = NULL;
	size_t resp_len = 0;
	int status = 0;
	if (!api_post("/user/login", body, &resp, &resp_len, &status) || !resp) {
		set_error(status == 0 ? "无法连接 24bit 站点" : "24bit 登录失败");
		free(resp);
		return false;
	}
	json_doc_t doc;
	bool parsed = json_parse(resp, &doc);
	free(resp);
	if (!parsed) {
		set_error("24bit 返回了无法识别的数据");
		return false;
	}
	int root = json_root(&doc);
	bool ok = json_obj_bool(&doc, root, "status", false);
	char new_account[128] = "", new_token[256] = "";
	if (ok) {
		int result = json_get(&doc, root, "result");
		if (result >= 0 && doc.toks[result].type == JSON_OBJECT) {
			field_str(&doc, result, "account", new_account, sizeof(new_account));
			field_str(&doc, result, "token", new_token, sizeof(new_token));
		}
		if (!new_token[0]) {
			field_str(&doc, root, "token", new_token, sizeof(new_token));
			field_str(&doc, root, "account", new_account, sizeof(new_account));
		}
	}
	if (!ok || !new_token[0]) {
		char message[128] = "";
		int result = json_get(&doc, root, "result");
		if (result >= 0 && doc.toks[result].type == JSON_OBJECT) {
			json_obj_str(&doc, result, "message", message, sizeof(message));
		}
		set_error(message[0] ? message : "登录失败，请检查账号和密码");
		json_free(&doc);
		return false;
	}
	snprintf(session_account, sizeof(session_account), "%s", new_account[0] ? new_account : account);
	snprintf(session_token, sizeof(session_token), "%s", new_token);
	save_session();
	json_free(&doc);
	fprintf(stderr, "bit24: signed in as %s\n", session_account);
	return true;
}

void bit24_logout(void) {
	session_account[0] = '\0';
	session_token[0] = '\0';
	char path[600];
	session_path(path, sizeof(path));
	if (path[0]) {
		remove(path);
	}
}

static bool ensure_dir(const char *path) {
	char tmp[640];
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p != '/') {
			continue;
		}
		*p = '\0';
		mkdir(tmp, 0777);
		*p = '/';
	}
	if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
		return false;
	}
	return true;
}

static void sanitize(char *dst, size_t size, const char *src) {
	size_t o = 0;
	if (!dst || size == 0) {
		return;
	}
	for (; src && *src && o + 1 < size; src++) {
		unsigned char c = (unsigned char)*src;
		if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
			c == '|') {
			c = '_';
		}
		dst[o++] = (char)c;
	}
	while (o > 0 && (dst[o - 1] == ' ' || dst[o - 1] == '.')) {
		o--;
	}
	dst[o] = '\0';
	if (!dst[0]) {
		snprintf(dst, size, "track");
	}
}

static void stem_of(const char *path, char *out, size_t size) {
	snprintf(out, size, "%s", path);
	char *slash = strrchr(out, '/');
	char *dot = strrchr(slash ? slash + 1 : out, '.');
	if (dot) {
		*dot = '\0';
	}
}

static bool write_text_atomic(const char *path, const char *text, size_t len) {
	char tmp[1100];
	snprintf(tmp, sizeof(tmp), "%s.part", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) {
		return false;
	}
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

static void write_sidecars(const char *final_path, const bit24_item_t *item) {
	char stem[1024];
	stem_of(final_path, stem, sizeof(stem));

	if (item->lrc && item->lrc[0]) {
		char lrc[1100];
		snprintf(lrc, sizeof(lrc), "%s.lrc", stem);
		// Some page payloads keep the line breaks as literal "\n" rather than
		// real newlines. Normalise those, because lyrics_load() reads lines.
		const char *src = item->lrc;
		if (!strchr(src, '\n')) {
			char *fixed = malloc(strlen(src) + 1);
			if (fixed) {
				size_t o = 0;
				for (const char *p = src; *p; p++) {
					if (p[0] == '\\' && p[1] == 'n') {
						fixed[o++] = '\n';
						p++;
					} else {
						fixed[o++] = *p;
					}
				}
				fixed[o] = '\0';
				write_text_atomic(lrc, fixed, o);
				free(fixed);
			}
		} else {
			write_text_atomic(lrc, src, strlen(src));
		}
	}

	char tags[1100];
	snprintf(tags, sizeof(tags), "%.1000s.tags", final_path);
	char text[1024];
	snprintf(text, sizeof(text), "title=%s\nartist=%s\nalbum=%s\ntrack=1\n", item->name, item->player, item->album);
	write_text_atomic(tags, text, strlen(text));

	if (!item->cover[0]) {
		return;
	}
	char *body = NULL;
	size_t len = 0;
	if (!http_get(item->cover, &body, &len, 4 * 1024 * 1024, 12) || !body || len == 0) {
		free(body);
		return;
	}
	char cover_path[1100], tmp[1110];
	snprintf(cover_path, sizeof(cover_path), "%s.jpg", stem);
	snprintf(tmp, sizeof(tmp), "%s.part", cover_path);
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

bool bit24_download(const bit24_item_t *item, bit24_progress_cb cb, void *user, char *out, size_t size) {
	set_error("");
	if (out && size) {
		out[0] = '\0';
	}
	if (!item || !item->url[0] || !out || size == 0) {
		set_error("下载参数无效");
		return false;
	}
	if (!sd_root[0]) {
		set_error("存储卡不可用");
		return false;
	}
	char dir[640];
	snprintf(dir, sizeof(dir), "%s/Music/24bit", sd_root);
	if (!ensure_dir(dir)) {
		set_error("无法创建下载目录");
		return false;
	}
	char name[120], player[80];
	sanitize(name, sizeof(name), item->name);
	sanitize(player, sizeof(player), item->player);
	char final_path[1024];
	const char *ext = strcasecmp(item->format, "mp3") == 0 ? "mp3" : "flac";
	if ((size_t)snprintf(final_path, sizeof(final_path), "%s/%s - %s.%s", dir, name, player[0] ? player : "未知", ext) >= sizeof(final_path)) {
		set_error("文件名太长");
		return false;
	}
	char part_path[1060];
	snprintf(part_path, sizeof(part_path), "%s.part", final_path);

	downloading = true;
	FILE *f = fopen(part_path, "wb");
	if (!f) {
		set_error(errno == ENOSPC ? "存储卡已满" : "无法写入下载文件");
		downloading = false;
		return false;
	}
	http_stream_t stream;
	http_stream_set_user_agent(BIT24_USER_AGENT);
	if (!http_stream_open(&stream, item->url, 30)) {
		const char *why = http_last_error();
		set_error(why && why[0] ? why : "无法连接音频服务器");
		fclose(f);
		remove(part_path);
		downloading = false;
		return false;
	}
	long long total = 0;
	long long promised = stream.content_length;
	char buf[BIT24_DOWNLOAD_CHUNK];
	int last_percent = -1;
	const char *err = NULL;
	for (;;) {
		int n = http_stream_read(&stream, buf, (int)sizeof(buf));
		if (n < 0) {
			err = "下载中断";
			break;
		}
		if (n == 0) {
			break;
		}
		if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
			err = errno == ENOSPC ? "存储卡已满" : "写入下载文件失败";
			break;
		}
		total += n;
		if (total > BIT24_MAX_BYTES) {
			err = "文件过大";
			break;
		}
		int percent = promised > 0 ? (int)(total * 100 / promised) : -1;
		if (cb && percent != last_percent && (percent < 0 || percent == 100 || percent / 2 != last_percent / 2)) {
			cb(total, promised, percent < 0 ? 0 : percent, user);
			last_percent = percent;
		}
	}
	http_stream_close(&stream);

	bool close_ok = fclose(f) == 0;
	if (!err && !close_ok) {
		err = "写入下载文件失败";
	}
	if (!err && total == 0) {
		err = "服务器返回了空文件";
	}
	if (!err && promised > 0 && total != promised) {
		err = "下载不完整";
	}
	if (!err && rename(part_path, final_path) != 0) {
		err = "无法保存下载文件";
	}
	if (err) {
		remove(part_path);
		set_error(err);
		downloading = false;
		return false;
	}

	write_sidecars(final_path, item);
	snprintf(out, size, "%s", final_path);
	downloading = false;
	fprintf(stderr, "bit24: saved %s (%lld KB)\n", final_path, total / 1024);
	return true;
}
