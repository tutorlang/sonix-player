#include "netease.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "src/system/core/aes128.h"
#include "src/system/core/config.h"
#include "src/system/core/json.h"
#include "src/system/core/md5.h"
#include "src/system/net/http.h"

#define API_HOST "https://music.163.com"
#define EAPI_HOST "https://interface3.music.163.com"
#define NETEASE_DESKTOP_UA                                                                                             \
	"Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 (KHTML, like Gecko) Safari/537.36 "                   \
	"Chrome/91.0.4472.164 NeteaseMusicDesktop/2.10.2.200154"
// What the plain (un-signed) API calls say they are. NetEase's risk control
// answers a bare program's User-Agent -- the player's own "SonixPlayer/1.0" --
// with 405 操作频繁 after a few requests, and the desktop client's name without
// its eapi signature with 406, while a desktop browser's is left alone. The
// eapi calls keep NETEASE_DESKTOP_UA, which is what they are supposed to be.
#define NETEASE_BROWSER_UA                                                                                             \
	"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
#define API_TIMEOUT_SECS 25
#define API_BODY_LIMIT (1536u * 1024u)
// Songs per API call. The search endpoint answers an empty body when asked for
// more than a hundred hits at once, and song/detail tops out around two hundred
// songs and half a megabyte, so the long lists are walked a hundred at a time.
#define SONG_PAGE 100
#define SESSION_FILE "netease_session.ini"

// The `header` member of an EAPI login payload is itself JSON, as a string.
#define EAPI_LOGIN_HEADER                                                                                              \
	"{\\\"os\\\":\\\"pc\\\",\\\"appver\\\":\\\"\\\",\\\"osver\\\":\\\"\\\",\\\"deviceId\\\":\\\"pyncm!\\\"}"

static char music_u[2048];
static char csrf[128];
static char user_id[32];
static char display_name[128];
// Other cookies the login flow hands out (NMTID and friends). The QR key and
// the poll must look like the same client, so these are carried from the
// unikey request to every poll and API call, as a browser's cookie jar would.
static char cookie_jar[4096];
// Which QR endpoint issued the current key: 1 = EAPI on interface3, 0 = the
// old plain /api route on music.163.com. The poll must use the same one.
static int login_use_eapi;
// New clients put a chain id in the QR URL (v1_<sDeviceId>_web_login_<ms>).
// The phone app passes it back with the confirmation.
static char login_chain_id[128];
static char login_sdevice[64];
// True once the account check finds that the plain web API will not take this
// session but the interface3 EAPI route does; the signed-in calls then go
// through EAPI as well. Kept per run beside the session.
static bool session_use_eapi;
// 我喜欢的音乐 is the account's special playlist (specialType 5); its id is
// looked up once and read like any other playlist until the account changes.
static long long liked_playlist_id;
// 我喜欢的音乐 ids, loaded on first use for the like toggle.
static long long liked_ids[NETEASE_MAX_LIKED];
static int liked_count;
static bool liked_loaded;
static __thread char last_error[192];

static void clear_error(void) { last_error[0] = '\0'; }

static void set_error(const char *what) { snprintf(last_error, sizeof(last_error), "%s", what ? what : ""); }

const char *netease_last_error(void) { return last_error[0] ? last_error : ""; }

static void session_path(char *out, size_t size) {
	out[0] = '\0';
	const char *cfg = config_path();
	if (!cfg || !cfg[0]) {
		return;
	}
	const char *slash = strrchr(cfg, '/');
	if (slash) {
		snprintf(out, size, "%.*s/%s", (int)(slash - cfg), cfg, SESSION_FILE);
	} else {
		snprintf(out, size, "%s", SESSION_FILE);
	}
}

static void save_session(void) {
	char path[600];
	session_path(path, sizeof(path));
	if (!path[0]) {
		return;
	}
	char tmp[640];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		fprintf(stderr, "netease: cannot save the session to %s\n", tmp);
		return;
	}
	fprintf(f, "music_u=%s\n", music_u);
	fprintf(f, "csrf=%s\n", csrf);
	fprintf(f, "uid=%s\n", user_id);
	fprintf(f, "nickname=%s\n", display_name);
	bool ok = fclose(f) == 0;
	if (!ok || rename(tmp, path) != 0) {
		fprintf(stderr, "netease: the session was not saved\n");
		remove(tmp);
	}
}

static void load_session(void) {
	char path[600];
	session_path(path, sizeof(path));
	if (!path[0]) {
		return;
	}
	FILE *f = fopen(path, "r");
	if (!f) {
		return;
	}
	char line[3072];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = '\0';
		char *eq = strchr(line, '=');
		if (!eq) {
			continue;
		}
		*eq = '\0';
		const char *key = line;
		const char *value = eq + 1;
		if (strcmp(key, "music_u") == 0) {
			snprintf(music_u, sizeof(music_u), "%s", value);
		} else if (strcmp(key, "csrf") == 0) {
			snprintf(csrf, sizeof(csrf), "%s", value);
		} else if (strcmp(key, "uid") == 0) {
			snprintf(user_id, sizeof(user_id), "%s", value);
		} else if (strcmp(key, "nickname") == 0) {
			snprintf(display_name, sizeof(display_name), "%s", value);
		}
	}
	fclose(f);
}

void netease_init(void) {
	load_session();
	printf("netease: %s\n", netease_logged_in() ? "saved session" : "no session");
}

bool netease_logged_in(void) { return music_u[0] != '\0'; }

const char *netease_display_name(void) { return display_name; }

void netease_logout(void) {
	music_u[0] = '\0';
	csrf[0] = '\0';
	user_id[0] = '\0';
	display_name[0] = '\0';
	cookie_jar[0] = '\0';
	liked_loaded = false;
	liked_count = 0;
	liked_playlist_id = 0;
	session_use_eapi = false;
	char path[600];
	session_path(path, sizeof(path));
	if (path[0]) {
		remove(path);
	}
	printf("netease: session closed\n");
}

// name=value pairs out of a Set-Cookie jar or a "cookie" JSON string.
static bool cookie_value(const char *jar, const char *name, char *out, size_t size) {
	if (!jar || !name || !out || size == 0) {
		return false;
	}
	out[0] = '\0';
	size_t name_len = strlen(name);
	const char *p = jar;
	while (p && *p) {
		while (*p == ' ' || *p == ';' || *p == '\t') {
			p++;
		}
		const char *end = strchr(p, ';');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		const char *eq = memchr(p, '=', len);
		if (eq && (size_t)(eq - p) == name_len && strncasecmp(p, name, name_len) == 0) {
			const char *value = eq + 1;
			size_t value_len = len - (size_t)(value - p);
			while (value_len && (value[value_len - 1] == ' ' || value[value_len - 1] == '\t' ||
								 value[value_len - 1] == '\r' || value[value_len - 1] == '\n')) {
				value_len--;
			}
			if (value_len < size) {
				memcpy(out, value, value_len);
				out[value_len] = '\0';
				return out[0] != '\0';
			}
			return false;
		}
		if (!end) {
			break;
		}
		p = end + 1;
	}
	return false;
}

// True when a "name=value; name=value" string already carries `name`.
static bool pairs_has(const char *pairs, const char *name) {
	if (!pairs || !name) {
		return false;
	}
	size_t name_len = strlen(name);
	const char *p = pairs;
	while (p && *p) {
		while (*p == ' ' || *p == ';' || *p == '\t') {
			p++;
		}
		const char *end = strchr(p, ';');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		const char *eq = memchr(p, '=', len);
		if (eq && (size_t)(eq - p) == name_len && strncasecmp(p, name, name_len) == 0) {
			return true;
		}
		if (!end) {
			break;
		}
		p = end + 1;
	}
	return false;
}

static void cookie_jar_add_pair(const char *name, const char *value) {
	if (!name || !name[0] || !value || !value[0] || pairs_has(cookie_jar, name)) {
		return;
	}
	char item[2400];
	int n = snprintf(item, sizeof(item), "%s=%s", name, value);
	if (n <= 0 || (size_t)n >= sizeof(item)) {
		return;
	}
	size_t used = strlen(cookie_jar);
	if (used + (used ? 2 : 0) + strlen(item) + 1 >= sizeof(cookie_jar)) {
		return;
	}
	if (used) {
		memcpy(cookie_jar + used, "; ", 2);
		used += 2;
	}
	memcpy(cookie_jar + used, item, strlen(item) + 1);
}

// Merges a "name=value; name=value" string into the jar, keeping the first
// value of each name (the login cookies are never replaced by a later empty
// one).
static void cookie_jar_add_pairs(const char *pairs) {
	if (!pairs || !*pairs) {
		return;
	}
	const char *p = pairs;
	while (p && *p) {
		while (*p == ' ' || *p == ';' || *p == '\t' || *p == '\r' || *p == '\n') {
			p++;
		}
		const char *end = strchr(p, ';');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		while (len && (p[len - 1] == ' ' || p[len - 1] == '\t' || p[len - 1] == '\r' || p[len - 1] == '\n')) {
			len--;
		}
		const char *eq = memchr(p, '=', len);
		if (eq && eq > p) {
			char name[64];
			size_t name_len = (size_t)(eq - p);
			if (name_len < sizeof(name)) {
				memcpy(name, p, name_len);
				name[name_len] = '\0';
				char value[2300];
				size_t value_len = len - name_len - 1;
				if (value_len < sizeof(value)) {
					memcpy(value, eq + 1, value_len);
					value[value_len] = '\0';
					cookie_jar_add_pair(name, value);
				}
			}
		}
		if (!end) {
			break;
		}
		p = end + 1;
	}
}

static void build_headers(char *out, size_t size) {
	char all[5200];
	snprintf(all, sizeof(all), "%s", cookie_jar);
	if (music_u[0] && !pairs_has(all, "MUSIC_U")) {
		size_t used = strlen(all);
		snprintf(all + used, sizeof(all) - used, "%sMUSIC_U=%s", used ? "; " : "", music_u);
	}
	if (csrf[0] && !pairs_has(all, "__csrf")) {
		size_t used = strlen(all);
		snprintf(all + used, sizeof(all) - used, "%s__csrf=%s", used ? "; " : "", csrf);
	}
	if (all[0]) {
		snprintf(out, size, "Cookie: %s\r\nOrigin: https://music.163.com\r\nReferer: https://music.163.com/\r\n", all);
	} else {
		snprintf(out, size, "Origin: https://music.163.com\r\nReferer: https://music.163.com/\r\n");
	}
}

// GET a first-party API path and parse the JSON body. The HTTP status must be
// 200; service-level code checks are left to the caller because the login poll
// uses 800/801/802/803 as ordinary answers.
static bool api_get(const char *path, char **body, json_doc_t *doc, int *status_out) {
	clear_error();
	char url[1800];
	snprintf(url, sizeof(url), "%s%s", API_HOST, path);
	char headers[5200];
	build_headers(headers, sizeof(headers));

	http_req_t req = {
		.extra_headers = headers,
		.want_error_body = true,
		.allow_empty_body = true,
		.user_agent = NETEASE_BROWSER_UA,
	};
	size_t len = 0;
	int status = 0;
	if (!http_request(url, &req, body, &len, API_BODY_LIMIT, API_TIMEOUT_SECS, &status)) {
		const char *why = http_last_error();
		set_error(why && why[0] ? why : "无法连接网易云");
		return false;
	}
	if (status_out) {
		*status_out = status;
	}
	cookie_jar_add_pairs(http_last_set_cookie());
	if (!json_parse(*body, doc)) {
		free(*body);
		*body = NULL;
		set_error("网易云返回了无法解析的数据");
		return false;
	}
	return true;
}

static void api_done(char *body, json_doc_t *doc) {
	json_free(doc);
	free(body);
}

// POST a form to a first-party API path; same contract as api_get(). Used by
// the like toggle, which is the one write the player sends.
static bool api_post_form(const char *path, const char *form, char **body, json_doc_t *doc, int *status_out) {
	clear_error();
	char url[1800];
	snprintf(url, sizeof(url), "%s%s", API_HOST, path);
	char headers[5200];
	build_headers(headers, sizeof(headers));

	http_req_t req = {
		.method = "POST",
		.body = form ? form : "",
		.content_type = "application/x-www-form-urlencoded",
		.extra_headers = headers,
		.want_error_body = true,
		.allow_empty_body = true,
		.user_agent = NETEASE_BROWSER_UA,
	};
	size_t len = 0;
	int status = 0;
	if (!http_request(url, &req, body, &len, API_BODY_LIMIT, API_TIMEOUT_SECS, &status)) {
		const char *why = http_last_error();
		set_error(why && why[0] ? why : "无法连接网易云");
		return false;
	}
	if (status_out) {
		*status_out = status;
	}
	cookie_jar_add_pairs(http_last_set_cookie());
	if (!json_parse(*body, doc)) {
		free(*body);
		*body = NULL;
		set_error("网易云返回了无法解析的数据");
		return false;
	}
	return true;
}

// EAPI: parameters are a hex AES-128-ECB blob of
//
//   <api path>-36cd479b6b5-<JSON payload>-36cd479b6b5-<md5 of nobody<path>use<JSON>md5forencrypt>
//
// sent as the form field `params`. The key is the one the desktop client uses.
static bool eapi_params(const char *api_path, const char *payload, char *out, size_t out_size) {
	char input[4096];
	int n = snprintf(input, sizeof(input), "nobody%suse%smd5forencrypt", api_path, payload);
	if (n <= 0 || (size_t)n >= sizeof(input)) {
		set_error("登录请求太长");
		return false;
	}
	char digest[MD5_HEX_LEN];
	md5_hex(input, (size_t)n, digest);

	char plain[4096];
	n = snprintf(plain, sizeof(plain), "%s-36cd479b6b5-%s-36cd479b6b5-%s", api_path, payload, digest);
	if (n <= 0 || (size_t)n >= sizeof(plain)) {
		set_error("登录请求太长");
		return false;
	}
	unsigned char encrypted[4128];
	static const unsigned char AES_KEY[16] = {'e', '8', '2', 'c', 'k', 'e', 'n', 'h',
											  '8', 'd', 'i', 'c', 'h', 'e', 'n', '8'};
	size_t enc_len = aes128_ecb_encrypt_pkcs7(AES_KEY, (const unsigned char *)plain, (size_t)n, encrypted,
											  sizeof(encrypted));
	if (!enc_len) {
		set_error("登录请求加密失败");
		return false;
	}
	size_t needed = 7 + enc_len * 2 + 1;
	if (needed > out_size) {
		set_error("登录请求太长");
		return false;
	}
	memcpy(out, "params=", 7);
	static const char HEX[] = "0123456789abcdef";
	for (size_t i = 0; i < enc_len; i++) {
		out[7 + i * 2] = HEX[encrypted[i] >> 4];
		out[7 + i * 2 + 1] = HEX[encrypted[i] & 0x0f];
	}
	out[7 + enc_len * 2] = '\0';
	return true;
}

static bool eapi_post(const char *api_path, const char *payload, char **body, json_doc_t *doc, int *status_out) {
	clear_error();
	char form[8300];
	if (!eapi_params(api_path, payload, form, sizeof(form))) {
		return false;
	}
	char url[256];
	snprintf(url, sizeof(url), "%s/eapi%s", EAPI_HOST, api_path);
	// The session is kept in music_u/csrf rather than in cookie_jar (the jar
	// is per run), so EAPI calls made after a restart have to put it back on
	// the wire here -- otherwise a signed-in account looks anonymous.
	char cookies[5200];
	snprintf(cookies, sizeof(cookies), "os=pc; appver=; osver=; deviceId=pyncm!");
	size_t used = strlen(cookies);
	if (cookie_jar[0] && used + 2 + strlen(cookie_jar) < sizeof(cookies)) {
		snprintf(cookies + used, sizeof(cookies) - used, "; %s", cookie_jar);
	}
	if (music_u[0] && !pairs_has(cookies, "MUSIC_U")) {
		used = strlen(cookies);
		if (used + 10 + strlen(music_u) < sizeof(cookies)) {
			snprintf(cookies + used, sizeof(cookies) - used, "; MUSIC_U=%s", music_u);
		}
	}
	if (csrf[0] && !pairs_has(cookies, "__csrf")) {
		used = strlen(cookies);
		if (used + 9 + strlen(csrf) < sizeof(cookies)) {
			snprintf(cookies + used, sizeof(cookies) - used, "; __csrf=%s", csrf);
		}
	}
	char headers[5600];
	snprintf(headers, sizeof(headers), "Cookie: %s\r\nOrigin: https://music.163.com\r\nReferer: https://music.163.com/\r\n", cookies);
	http_req_t req = {
		.method = "POST",
		.body = form,
		.content_type = "application/x-www-form-urlencoded",
		.want_error_body = true,
		.allow_empty_body = true,
		.user_agent = NETEASE_DESKTOP_UA,
		.extra_headers = headers,
	};
	size_t len = 0;
	int status = 0;
	if (!http_request(url, &req, body, &len, API_BODY_LIMIT, API_TIMEOUT_SECS, &status)) {
		const char *why = http_last_error();
		set_error(why && why[0] ? why : "无法连接网易云");
		return false;
	}
	if (status_out) {
		*status_out = status;
	}
	cookie_jar_add_pairs(http_last_set_cookie());
	if (!json_parse(*body, doc)) {
		free(*body);
		*body = NULL;
		set_error("网易云返回了无法解析的数据");
		return false;
	}
	return true;
}

// The `header` member of a signed-in EAPI call: the login header's fields plus
// the session, which some EAPI routes read from there rather than from the
// Cookie line. Already escaped for embedding as a JSON string.
static void eapi_session_header(char *out, size_t size) {
	snprintf(out, size,
			 "{\\\"os\\\":\\\"pc\\\",\\\"appver\\\":\\\"\\\",\\\"osver\\\":\\\"\\\",\\\"deviceId\\\":\\\"pyncm!\\\",\\\"MUSIC_U\\\":"
			 "\\\"%s\\\",\\\"__csrf\\\":\\\"%s\\\"}",
			 music_u, csrf);
}

static void note_api_message(const json_doc_t *doc, int root, long code);

static void make_chain_id(void) {
	if (!login_sdevice[0]) {
		static const char HEX[] = "0123456789ABCDEF";
		unsigned char raw[26];
		size_t got = 0;
		FILE *f = fopen("/dev/urandom", "rb");
		if (f) {
			got = fread(raw, 1, sizeof(raw), f);
			fclose(f);
		}
		for (size_t i = 0; i < 26; i++) {
			unsigned char b = i < got ? raw[i] : (unsigned char)(rand() & 0xff);
			login_sdevice[i * 2] = HEX[b >> 4];
			login_sdevice[i * 2 + 1] = HEX[b & 0x0f];
		}
		login_sdevice[52] = '\0';
		cookie_jar_add_pair("sDeviceId", login_sdevice);
	}
	memset(login_chain_id, 0, sizeof(login_chain_id));
	long long ms = (long long)time(NULL) * 1000LL;
	snprintf(login_chain_id, sizeof(login_chain_id), "v1_%s_web_login_%lld", login_sdevice, ms);
}

void netease_login_qr_url(const char *key, char *out, size_t out_size) {
	if (!out || out_size == 0) {
		return;
	}
	out[0] = '\0';
	if (!key || !key[0]) {
		return;
	}
	if (login_chain_id[0]) {
		snprintf(out, out_size, "https://music.163.com/login?codekey=%s&chainId=%s", key, login_chain_id);
	} else {
		snprintf(out, out_size, "https://music.163.com/login?codekey=%s", key);
	}
}

static bool take_unikey(const json_doc_t *doc, char *key, size_t key_size) {
	int root = json_root(doc);
	long code = json_obj_long(doc, root, "code", 0);
	char found[NETEASE_LOGIN_KEY_MAX] = "";
	json_obj_str(doc, root, "unikey", found, sizeof(found));
	bool valid = code == 200 && found[0] && strlen(found) > 8 && strlen(found) < key_size;
	for (size_t i = 0; valid && found[i]; i++) {
		char c = found[i];
		valid = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
	}
	if (!valid) {
		note_api_message(doc, root, code);
		return false;
	}
	snprintf(key, key_size, "%s", found);
	return true;
}

static void note_api_message(const json_doc_t *doc, int root, long code) {
	char message[192] = "";
	if (json_obj_str(doc, root, "message", message, sizeof(message)) && message[0]) {
		set_error(message);
		return;
	}
	if (json_obj_str(doc, root, "msg", message, sizeof(message)) && message[0]) {
		set_error(message);
		return;
	}
	char text[96];
	snprintf(text, sizeof(text), "网易云返回错误（%ld）", code);
	set_error(text);
}

static void join_artists(const json_doc_t *doc, int array, char *out, size_t size) {
	if (!out || size == 0) {
		return;
	}
	out[0] = '\0';
	int count = json_len(doc, array);
	size_t used = 0;
	for (int i = 0; i < count; i++) {
		char name[128] = "";
		if (!json_obj_str(doc, json_at(doc, array, i), "name", name, sizeof(name)) || !name[0]) {
			continue;
		}
		size_t len = strlen(name);
		if (used + (used ? 3 : 0) + len + 1 > size) {
			break;
		}
		if (used) {
			memcpy(out + used, " / ", 3);
			used += 3;
		}
		memcpy(out + used, name, len);
		used += len;
		out[used] = '\0';
	}
}

// Reads one song object into `t`. The search, recommendation and chart
// endpoints name the same things slightly differently (artists/ar,
// album/al, duration/dt), so both spellings are accepted.
static bool parse_song_obj(const json_doc_t *doc, int song, netease_track_t *t) {
	if (song < 0 || !t) {
		return false;
	}
	long long id = json_obj_llong(doc, song, "id", 0);
	char title[NETEASE_TITLE_MAX] = "";
	if (id <= 0 || !json_obj_str(doc, song, "name", title, sizeof(title)) || !title[0]) {
		return false;
	}
	memset(t, 0, sizeof(*t));
	t->id = id;
	snprintf(t->title, sizeof(t->title), "%s", title);

	int artists = json_get(doc, song, "artists");
	if (artists < 0) {
		artists = json_get(doc, song, "ar");
	}
	join_artists(doc, artists, t->artist, sizeof(t->artist));

	int album = json_get(doc, song, "album");
	if (album < 0) {
		album = json_get(doc, song, "al");
	}
	if (album >= 0) {
		json_obj_str(doc, album, "name", t->album, sizeof(t->album));
		json_obj_str(doc, album, "picUrl", t->cover, sizeof(t->cover));
	}

	long duration = json_obj_long(doc, song, "duration", 0);
	if (duration <= 0) {
		duration = json_obj_long(doc, song, "dt", 0);
	}
	t->duration = (int)((duration + 500) / 1000);
	return true;
}

// True when a song id is already on the list being built: pages overlap and a
// playlist can name a song twice.
static bool song_seen(const netease_track_t *out, int count, long long id) {
	for (int i = 0; i < count; i++) {
		if (out[i].id == id) {
			return true;
		}
	}
	return false;
}

int netease_search(const char *query, netease_track_t *out, int max) {
	clear_error();
	if (!query || !query[0] || !out || max <= 0) {
		set_error("搜索内容为空");
		return -1;
	}
	char encoded[768];
	if (!http_url_encode(query, encoded, sizeof(encoded)) || !encoded[0]) {
		set_error("搜索内容太长");
		return -1;
	}
	if (max > NETEASE_SEARCH_LIMIT) {
		max = NETEASE_SEARCH_LIMIT;
	}
	// Fifty hits: one call, so a search is a single request. A hundred is the
	// most one call takes -- the endpoint answers a larger limit with an
	// empty body. Pages are walked until the asked-for count is collected or a
	// page comes back short, and an id already on the list is skipped -- the
	// remote index does return the same song on neighbouring pages.
	int written = 0;
	for (int offset = 0; offset < 1000 && written < max; offset += SONG_PAGE) {
		// Ask for what is still missing, up to the hundred one call takes: a
		// search of fifty is one request for fifty.
		int page = max - written;
		if (page > SONG_PAGE) {
			page = SONG_PAGE;
		}
		char path[1400];
		snprintf(path, sizeof(path), "/api/search/get/web?s=%s&type=1&limit=%d&offset=%d", encoded, page, offset);

		char *body = NULL;
		json_doc_t doc;
		int status = 0;
		if (!api_get(path, &body, &doc, &status)) {
			if (written > 0) {
				break;
			}
			return -1;
		}
		int root = json_root(&doc);
		long code = json_obj_long(&doc, root, "code", 200);
		if (code != 200) {
			if (written > 0) {
				api_done(body, &doc);
				break;
			}
			note_api_message(&doc, root, code);
			api_done(body, &doc);
			return -1;
		}
		int result = json_get(&doc, root, "result");
		int songs = result >= 0 ? json_get(&doc, result, "songs") : -1;
		int count = json_len(&doc, songs);
		for (int i = 0; i < count && written < max; i++) {
			if (!parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
				continue;
			}
			if (song_seen(out, written, out[written].id)) {
				continue;
			}
			written++;
		}
		api_done(body, &doc);
		if (count < page) {
			break;
		}
	}
	return written;
}

// One page of the search endpoint for the kinds other than songs: the same
// endpoint answers artists (type=100), albums (type=10) and playlists
// (type=1000), one request each, at most NETEASE_SEARCH_LIMIT entries. Returns
// the "result" object, or -1 with the error set.
static int search_result(const char *query, int type, char **body, json_doc_t *doc) {
	clear_error();
	if (!query || !query[0]) {
		set_error("搜索内容为空");
		return -1;
	}
	char encoded[768];
	if (!http_url_encode(query, encoded, sizeof(encoded)) || !encoded[0]) {
		set_error("搜索内容太长");
		return -1;
	}
	char path[1400];
	snprintf(path, sizeof(path), "/api/search/get/web?s=%s&type=%d&limit=%d&offset=0", encoded, type,
			 NETEASE_SEARCH_LIMIT);
	int status = 0;
	if (!api_get(path, body, doc, &status)) {
		return -1;
	}
	int root = json_root(doc);
	long code = json_obj_long(doc, root, "code", 200);
	if (code != 200) {
		note_api_message(doc, root, code);
		api_done(*body, doc);
		*body = NULL;
		return -1;
	}
	int result = json_get(doc, root, "result");
	if (result < 0) {
		api_done(*body, doc);
		*body = NULL;
		return -1;
	}
	return result;
}

int netease_search_artists(const char *query, netease_artist_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("搜索参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_ARTISTS) {
		max = NETEASE_MAX_ARTISTS;
	}
	if (max > NETEASE_SEARCH_LIMIT) {
		max = NETEASE_SEARCH_LIMIT;
	}
	char *body = NULL;
	json_doc_t doc;
	int result = search_result(query, 100, &body, &doc);
	if (result < 0) {
		return -1;
	}
	int artists = json_get(&doc, result, "artists");
	int count = json_len(&doc, artists);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		int o = json_at(&doc, artists, i);
		long long id = json_obj_llong(&doc, o, "id", 0);
		char name[NETEASE_NAME_MAX] = "";
		if (id <= 0 || !json_obj_str(&doc, o, "name", name, sizeof(name)) || !name[0]) {
			continue;
		}
		memset(&out[written], 0, sizeof(out[written]));
		out[written].id = id;
		snprintf(out[written].name, sizeof(out[written].name), "%s", name);
		out[written].song_count = (int)json_obj_long(&doc, o, "musicSize", 0);
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_search_albums(const char *query, netease_album_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("搜索参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_ALBUMS) {
		max = NETEASE_MAX_ALBUMS;
	}
	if (max > NETEASE_SEARCH_LIMIT) {
		max = NETEASE_SEARCH_LIMIT;
	}
	char *body = NULL;
	json_doc_t doc;
	int result = search_result(query, 10, &body, &doc);
	if (result < 0) {
		return -1;
	}
	int albums = json_get(&doc, result, "albums");
	int count = json_len(&doc, albums);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		int o = json_at(&doc, albums, i);
		long long id = json_obj_llong(&doc, o, "id", 0);
		char name[NETEASE_TITLE_MAX] = "";
		if (id <= 0 || !json_obj_str(&doc, o, "name", name, sizeof(name)) || !name[0]) {
			continue;
		}
		memset(&out[written], 0, sizeof(out[written]));
		out[written].id = id;
		snprintf(out[written].name, sizeof(out[written].name), "%s", name);
		// The album names its artist in a single object; some answers carry a
		// list instead, so both are read.
		int artist = json_get(&doc, o, "artist");
		if (artist < 0 || !json_obj_str(&doc, artist, "name", out[written].artist, sizeof(out[written].artist))) {
			join_artists(&doc, json_get(&doc, o, "artists"), out[written].artist, sizeof(out[written].artist));
		}
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_search_playlists(const char *query, netease_playlist_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("搜索参数无效");
		return -1;
	}
	if (max > NETEASE_SEARCH_LIMIT) {
		max = NETEASE_SEARCH_LIMIT;
	}
	char *body = NULL;
	json_doc_t doc;
	int result = search_result(query, 1000, &body, &doc);
	if (result < 0) {
		return -1;
	}
	int playlists = json_get(&doc, result, "playlists");
	int count = json_len(&doc, playlists);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		int o = json_at(&doc, playlists, i);
		long long id = json_obj_llong(&doc, o, "id", 0);
		char name[96] = "";
		if (id <= 0 || !json_obj_str(&doc, o, "name", name, sizeof(name)) || !name[0]) {
			continue;
		}
		memset(&out[written], 0, sizeof(out[written]));
		out[written].id = id;
		snprintf(out[written].name, sizeof(out[written].name), "%s", name);
		out[written].track_count = (int)json_obj_long(&doc, o, "trackCount", 0);
		out[written].special = (int)json_obj_long(&doc, o, "specialType", 0);
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_artist_songs(long long artist, netease_track_t *out, int max) {
	clear_error();
	if (artist <= 0 || !out || max <= 0) {
		set_error("歌手参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_TRACKS) {
		max = NETEASE_MAX_TRACKS;
	}
	// The artist's songs endpoint pages a hundred at a time, in the site's own
	// order (its most played first); a page asking for less is one request.
	int written = 0;
	for (int offset = 0; offset < 1000 && written < max; offset += SONG_PAGE) {
		int page = max - written;
		if (page > SONG_PAGE) {
			page = SONG_PAGE;
		}
		char path[256];
		snprintf(path, sizeof(path), "/api/v1/artist/songs?id=%lld&limit=%d&offset=%d", artist, page, offset);
		char *body = NULL;
		json_doc_t doc;
		int status = 0;
		if (!api_get(path, &body, &doc, &status)) {
			if (written > 0) {
				break;
			}
			return -1;
		}
		int root = json_root(&doc);
		long code = json_obj_long(&doc, root, "code", 200);
		if (code != 200) {
			if (written > 0) {
				api_done(body, &doc);
				break;
			}
			note_api_message(&doc, root, code);
			api_done(body, &doc);
			return -1;
		}
		int songs = json_get(&doc, root, "songs");
		int count = json_len(&doc, songs);
		for (int i = 0; i < count && written < max; i++) {
			if (!parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
				continue;
			}
			if (song_seen(out, written, out[written].id)) {
				continue;
			}
			written++;
		}
		api_done(body, &doc);
		if (count < page) {
			break;
		}
	}
	return written;
}

int netease_album_songs(long long album, netease_track_t *out, int max) {
	clear_error();
	if (album <= 0 || !out || max <= 0) {
		set_error("专辑参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_TRACKS) {
		max = NETEASE_MAX_TRACKS;
	}
	char path[128];
	snprintf(path, sizeof(path), "/api/v1/album/%lld", album);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int songs = json_get(&doc, root, "songs");
	int count = json_len(&doc, songs);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		if (parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
			written++;
		}
	}
	api_done(body, &doc);
	return written;
}

// The songs in the account's cloud drive (我的音乐云盘). The page carries the
// song objects inline (simpleSong) and is asked for a hundred at a time; any
// id the page names without one is fetched from song/detail afterwards, so a
// changed answer still lists what it can.
int netease_cloud_songs(netease_track_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("云盘参数无效");
		return -1;
	}
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return -1;
	}
	if (max > NETEASE_MAX_TRACKS) {
		max = NETEASE_MAX_TRACKS;
	}
	long long *ids = NULL;
	int nids = 0;
	int ids_cap = 0;
	int written = 0;
	for (int offset = 0; offset < 1000 && written + nids < max; offset += SONG_PAGE) {
		char path[128];
		snprintf(path, sizeof(path), "/api/v1/cloud/get?limit=%d&offset=%d", SONG_PAGE, offset);
		char *body = NULL;
		json_doc_t doc;
		int status = 0;
		if (!api_get(path, &body, &doc, &status)) {
			if (written > 0 || nids > 0) {
				break;
			}
			return -1;
		}
		int root = json_root(&doc);
		long code = json_obj_long(&doc, root, "code", 200);
		if (code != 200) {
			if (written > 0 || nids > 0) {
				api_done(body, &doc);
				break;
			}
			note_api_message(&doc, root, code);
			api_done(body, &doc);
			return -1;
		}
		int data = json_get(&doc, root, "data");
		int count = json_len(&doc, data);
		for (int i = 0; i < count && written + nids < max; i++) {
			int item = json_at(&doc, data, i);
			int simple = json_get(&doc, item, "simpleSong");
			if (simple >= 0 && parse_song_obj(&doc, simple, &out[written]) &&
				!song_seen(out, written, out[written].id)) {
				written++;
				continue;
			}
			long long id = json_obj_llong(&doc, item, "songId", 0);
			if (id <= 0) {
				id = json_obj_llong(&doc, item, "id", 0);
			}
			if (id <= 0 || song_seen(out, written, id)) {
				continue;
			}
			if (nids == ids_cap) {
				int cap = ids_cap ? ids_cap * 2 : 32;
				if (cap > max) {
					cap = max;
				}
				long long *grown = realloc(ids, sizeof(*ids) * (size_t)cap);
				if (!grown) {
					break;
				}
				ids = grown;
				ids_cap = cap;
			}
			ids[nids++] = id;
		}
		bool more = json_obj_bool(&doc, root, "hasMore", count >= SONG_PAGE);
		api_done(body, &doc);
		if (!more) {
			break;
		}
	}
	if (nids > 0) {
		for (int start = 0; start < nids && written < max; start += SONG_PAGE) {
			int batch = nids - start;
			if (batch > SONG_PAGE) {
				batch = SONG_PAGE;
			}
			char path[1400];
			int used = snprintf(path, sizeof(path), "/api/song/detail?ids=%%5B");
			for (int i = 0; i < batch && used > 0 && (size_t)used < sizeof(path); i++) {
				int n = snprintf(path + used, sizeof(path) - (size_t)used, "%s%lld", i ? "," : "", ids[start + i]);
				if (n <= 0 || (size_t)(used + n) >= sizeof(path)) {
					break;
				}
				used += n;
			}
			if ((size_t)used + 3 >= sizeof(path)) {
				break;
			}
			memcpy(path + used, "%5D", 4);
			char *page = NULL;
			json_doc_t pd;
			int pstatus = 0;
			if (!api_get(path, &page, &pd, &pstatus)) {
				break;
			}
			int proot = json_root(&pd);
			long pcode = json_obj_long(&pd, proot, "code", 200);
			if (pcode != 200) {
				api_done(page, &pd);
				break;
			}
			int songs = json_get(&pd, proot, "songs");
			int count = json_len(&pd, songs);
			for (int i = 0; i < count && written < max; i++) {
				if (!parse_song_obj(&pd, json_at(&pd, songs, i), &out[written])) {
					continue;
				}
				if (song_seen(out, written, out[written].id)) {
					continue;
				}
				written++;
			}
			api_done(page, &pd);
		}
	}
	free(ids);
	return written;
}

int netease_recommend(netease_track_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("推荐参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_TRACKS) {
		max = NETEASE_MAX_TRACKS;
	}

	// Signed in: the account's own daily list. The v1 endpoint now answers
	// with an empty "recommend" array even when signed in (so the page used to
	// fall through to the public picks and never looked personal); current
	// clients call v3, which returns data.dailySongs.
	if (netease_logged_in()) {
		char *body = NULL;
		json_doc_t doc;
		int status = 0;
		bool fetched = false;
		if (session_use_eapi) {
			char hdr[2600];
			eapi_session_header(hdr, sizeof(hdr));
			char payload[2800];
			snprintf(payload, sizeof(payload), "{\"header\":\"%s\"}", hdr);
			fetched = eapi_post("/api/v3/discovery/recommend/songs", payload, &body, &doc, &status);
		} else {
			char path[256];
			snprintf(path, sizeof(path), "/api/v3/discovery/recommend/songs?timestamp=%lld",
					 (long long)time(NULL) * 1000LL);
			fetched = api_get(path, &body, &doc, &status);
		}
		if (fetched) {
			int root = json_root(&doc);
			long code = json_obj_long(&doc, root, "code", 200);
			int songs = -1;
			if (code == 200) {
				int data = json_get(&doc, root, "data");
				if (data >= 0) {
					songs = json_get(&doc, data, "dailySongs");
				}
				if (json_len(&doc, songs) == 0) {
					songs = json_get(&doc, root, "recommend");
				}
			}
			int count = json_len(&doc, songs);
			fprintf(stderr, "netease: daily recommend signed in: http=%d code=%ld songs=%d\n", status, code,
					count);
			if (count > max) {
				count = max;
			}
			int written = 0;
			for (int i = 0; i < count; i++) {
				if (parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
					written++;
				}
			}
			api_done(body, &doc);
			if (written > 0) {
				return written;
			}
		} else {
			fprintf(stderr, "netease: daily recommend signed in failed: %s\n", netease_last_error());
		}
	}

	// Not signed in (or the account list came back empty): the public
	// "recommended new songs" picks. The result still carries a nested `song`
	// object with the same fields.
	clear_error();
	char path[160];
	snprintf(path, sizeof(path), "/api/personalized/newsong?limit=%d", max);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int result = json_get(&doc, root, "result");
	int count = json_len(&doc, result);
	if (count > max) {
		count = max;
	}
	int written = 0;
	for (int i = 0; i < count; i++) {
		int item = json_at(&doc, result, i);
		int song = json_get(&doc, item, "song");
		if (song < 0) {
			song = item;
		}
		if (!parse_song_obj(&doc, song, &out[written])) {
			continue;
		}
		if (!out[written].cover[0]) {
			json_obj_str(&doc, item, "picUrl", out[written].cover, sizeof(out[written].cover));
		}
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_charts(netease_chart_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("榜单参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_CHARTS) {
		max = NETEASE_MAX_CHARTS;
	}
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get("/api/toplist/detail", &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int list = json_get(&doc, root, "list");
	int count = json_len(&doc, list);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		int item = json_at(&doc, list, i);
		long long id = json_obj_llong(&doc, item, "id", 0);
		char name[96] = "";
		if (id <= 0 || !json_obj_str(&doc, item, "name", name, sizeof(name)) || !name[0]) {
			continue;
		}
		netease_chart_t *c = &out[written];
		memset(c, 0, sizeof(*c));
		c->id = id;
		snprintf(c->name, sizeof(c->name), "%s", name);
		json_obj_str(&doc, item, "updateFrequency", c->update, sizeof(c->update));
		c->track_count = (int)json_obj_long(&doc, item, "trackCount", 0);
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_chart_songs(long long id, netease_track_t *out, int max) {
	clear_error();
	if (id <= 0 || !out || max <= 0) {
		set_error("榜单参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_TRACKS) {
		max = NETEASE_MAX_TRACKS;
	}

	// playlist detail carries the full trackIds list but only the first ten
	// song objects. The rest are fetched by id in one song/detail call.
	char detail_path[128];
	snprintf(detail_path, sizeof(detail_path), "/api/v6/playlist/detail?id=%lld", id);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(detail_path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int playlist = json_get(&doc, root, "playlist");
	if (playlist < 0) {
		set_error("榜单不存在");
		api_done(body, &doc);
		return -1;
	}

	int track_ids = json_get(&doc, playlist, "trackIds");
	int ids_count = json_len(&doc, track_ids);
	int written = 0;
	if (ids_count > 0) {
		// The ids are copied out first: the detail calls that follow reuse the
		// document, and a five-hundred-song list needs several of them -- one
		// call carries about two hundred songs at half a megabyte of JSON.
		if (ids_count > max) {
			ids_count = max;
		}
		long long *ids = malloc(sizeof(*ids) * (size_t)ids_count);
		if (!ids) {
			set_error("内存不足");
			api_done(body, &doc);
			return -1;
		}
		int nids = 0;
		for (int i = 0; i < ids_count; i++) {
			long long song_id = json_obj_llong(&doc, json_at(&doc, track_ids, i), "id", 0);
			if (song_id > 0) {
				ids[nids++] = song_id;
			}
		}
		api_done(body, &doc);
		body = NULL;
		if (nids == 0) {
			free(ids);
			return 0;
		}

		for (int start = 0; start < nids && written < max; start += SONG_PAGE) {
			int batch = nids - start;
			if (batch > SONG_PAGE) {
				batch = SONG_PAGE;
			}
			char path[1400];
			int used = snprintf(path, sizeof(path), "/api/song/detail?ids=%%5B");
			for (int i = 0; i < batch && used > 0 && (size_t)used < sizeof(path); i++) {
				int n = snprintf(path + used, sizeof(path) - (size_t)used, "%s%lld", i ? "," : "", ids[start + i]);
				if (n <= 0 || (size_t)(used + n) >= sizeof(path)) {
					break;
				}
				used += n;
			}
			if ((size_t)used + 3 >= sizeof(path)) {
				break;
			}
			memcpy(path + used, "%5D", 4);

			char *page = NULL;
			json_doc_t pd;
			int pstatus = 0;
			if (!api_get(path, &page, &pd, &pstatus)) {
				if (written > 0) {
					break;
				}
				free(ids);
				return -1;
			}
			int proot = json_root(&pd);
			long pcode = json_obj_long(&pd, proot, "code", 200);
			if (pcode != 200) {
				if (written > 0) {
					api_done(page, &pd);
					break;
				}
				note_api_message(&pd, proot, pcode);
				api_done(page, &pd);
				free(ids);
				return -1;
			}
			int songs = json_get(&pd, proot, "songs");
			int count = json_len(&pd, songs);
			for (int i = 0; i < count && written < max; i++) {
				if (parse_song_obj(&pd, json_at(&pd, songs, i), &out[written])) {
					written++;
				}
			}
			api_done(page, &pd);
			if (count < batch) {
				// A short page means the ids behind it are gone from the
				// catalogue; asking for them again would only repeat this.
				break;
			}
		}
		free(ids);
		return written;
	}

	// Older responses still carry the songs inline.
	int tracks = json_get(&doc, playlist, "tracks");
	int count = json_len(&doc, tracks);
	if (count > max) {
		count = max;
	}
	for (int i = 0; i < count; i++) {
		if (parse_song_obj(&doc, json_at(&doc, tracks, i), &out[written])) {
			written++;
		}
	}
	api_done(body, &doc);
	return written;
}

// --- the signed-in account's own collections ---------------------------------

int netease_user_playlists(netease_playlist_t *out, int max) {
	clear_error();
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return -1;
	}
	if (!user_id[0]) {
		set_error("无法读取网易云账号，请重新登录");
		return -1;
	}
	if (!out || max <= 0) {
		set_error("歌单参数无效");
		return -1;
	}
	if (max > NETEASE_MAX_PLAYLISTS) {
		max = NETEASE_MAX_PLAYLISTS;
	}
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	bool fetched = false;
	if (session_use_eapi) {
		char hdr[2600];
		eapi_session_header(hdr, sizeof(hdr));
		char payload[2800];
		snprintf(payload, sizeof(payload),
				 "{\"uid\":\"%s\",\"offset\":\"0\",\"limit\":\"%d\",\"includeVideo\":true,\"header\":\"%s\"}", user_id, max, hdr);
		fetched = eapi_post("/api/user/playlist", payload, &body, &doc, &status);
	} else {
		char path[256];
		snprintf(path, sizeof(path), "/api/user/playlist?uid=%s&limit=%d&offset=0", user_id, max);
		fetched = api_get(path, &body, &doc, &status);
	}
	if (!fetched) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int list = json_get(&doc, root, "playlist");
	int count = json_len(&doc, list);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		int item = json_at(&doc, list, i);
		long long id = json_obj_llong(&doc, item, "id", 0);
		char name[96] = "";
		if (id <= 0 || !json_obj_str(&doc, item, "name", name, sizeof(name)) || !name[0]) {
			continue;
		}
		netease_playlist_t *p = &out[written];
		memset(p, 0, sizeof(*p));
		p->id = id;
		snprintf(p->name, sizeof(p->name), "%s", name);
		p->track_count = (int)json_obj_long(&doc, item, "trackCount", 0);
		p->special = (int)json_obj_long(&doc, item, "specialType", 0);
		written++;
	}
	api_done(body, &doc);
	fprintf(stderr, "netease: playlists uid=%s -> %d\n", user_id, written);
	return written;
}

int netease_liked_songs(netease_track_t *out, int max) {
	clear_error();
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return -1;
	}
	// 我喜欢的音乐 is the account's special playlist (specialType 5).
	netease_playlist_t *lists = malloc(sizeof(*lists) * NETEASE_MAX_PLAYLISTS);
	if (!lists) {
		set_error("内存不足");
		return -1;
	}
	int n = netease_user_playlists(lists, NETEASE_MAX_PLAYLISTS);
	long long liked = 0;
	for (int i = 0; i < n; i++) {
		if (lists[i].special == 5) {
			liked = lists[i].id;
			break;
		}
	}
	for (int i = 0; liked <= 0 && i < n; i++) {
		if (strstr(lists[i].name, "我喜欢的音乐")) {
			liked = lists[i].id;
		}
	}
	free(lists);
	if (liked <= 0) {
		if (n < 0) {
			return -1; // the reason is already in last_error
		}
		set_error("没有找到我喜欢的音乐");
		return -1;
	}
	return netease_chart_songs(liked, out, max);
}

int netease_playlist_songs(long long id, netease_track_t *out, int max) {
	return netease_chart_songs(id, out, max);
}

// --- one page at a time ------------------------------------------------------
//
// The pages show a list a hundred songs at a time: the first page when the
// list is opened, the rest as it is scrolled to its end. A page costs one
// request, except the first page of a playlist, which also asks for the detail
// that holds the id list -- the pages after it reuse those ids.

static long long page_list_id = -1;
static long long page_list_ids[NETEASE_MAX_TRACKS];
static int page_list_count;

// Reads the playlist's id list into page_list_ids. The detail answer names
// them in trackIds; an older one lists the songs inline, and those ids are
// taken as well.
static bool playlist_page_ids(long long id) {
	if (page_list_id == id && page_list_count > 0) {
		return true;
	}
	page_list_id = -1;
	page_list_count = 0;
	char path[128];
	snprintf(path, sizeof(path), "/api/v6/playlist/detail?id=%lld", id);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return false;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return false;
	}
	int playlist = json_get(&doc, root, "playlist");
	if (playlist < 0) {
		set_error("歌单不存在");
		api_done(body, &doc);
		return false;
	}
	int n = 0;
	int track_ids = json_get(&doc, playlist, "trackIds");
	int count = json_len(&doc, track_ids);
	for (int i = 0; i < count && n < NETEASE_MAX_TRACKS; i++) {
		long long song_id = json_obj_llong(&doc, json_at(&doc, track_ids, i), "id", 0);
		if (song_id > 0) {
			page_list_ids[n++] = song_id;
		}
	}
	if (n == 0) {
		int tracks = json_get(&doc, playlist, "tracks");
		count = json_len(&doc, tracks);
		for (int i = 0; i < count && n < NETEASE_MAX_TRACKS; i++) {
			long long song_id = json_obj_llong(&doc, json_at(&doc, tracks, i), "id", 0);
			if (song_id > 0) {
				page_list_ids[n++] = song_id;
			}
		}
	}
	api_done(body, &doc);
	page_list_id = id;
	page_list_count = n;
	return true;
}

// `batch` songs by id in one song/detail call.
static int songs_for_ids(const long long *ids, int batch, netease_track_t *out, int max) {
	char path[1400];
	int used = snprintf(path, sizeof(path), "/api/song/detail?ids=%%5B");
	for (int i = 0; i < batch && used > 0 && (size_t)used < sizeof(path); i++) {
		int n = snprintf(path + used, sizeof(path) - (size_t)used, "%s%lld", i ? "," : "", ids[i]);
		if (n <= 0 || (size_t)(used + n) >= sizeof(path)) {
			break;
		}
		used += n;
	}
	if ((size_t)used + 3 >= sizeof(path)) {
		set_error("列表太长");
		return -1;
	}
	memcpy(path + used, "%5D", 4);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int songs = json_get(&doc, root, "songs");
	int count = json_len(&doc, songs);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		if (parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
			written++;
		}
	}
	api_done(body, &doc);
	return written;
}

int netease_playlist_songs_page(long long playlist, int offset, netease_track_t *out, int max) {
	clear_error();
	if (playlist <= 0 || !out || max <= 0 || offset < 0) {
		set_error("歌单参数无效");
		return -1;
	}
	if (max > NETEASE_PAGE_SIZE) {
		max = NETEASE_PAGE_SIZE;
	}
	if (!playlist_page_ids(playlist)) {
		return -1;
	}
	if (offset >= page_list_count) {
		return 0;
	}
	int batch = page_list_count - offset;
	if (batch > max) {
		batch = max;
	}
	return songs_for_ids(page_list_ids + offset, batch, out, max);
}

int netease_liked_songs_page(int offset, netease_track_t *out, int max) {
	clear_error();
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return -1;
	}
	if (liked_playlist_id <= 0) {
		netease_playlist_t *lists = malloc(sizeof(*lists) * NETEASE_MAX_PLAYLISTS);
		if (!lists) {
			set_error("内存不足");
			return -1;
		}
		int n = netease_user_playlists(lists, NETEASE_MAX_PLAYLISTS);
		long long liked = 0;
		for (int i = 0; i < n; i++) {
			if (lists[i].special == 5) {
				liked = lists[i].id;
				break;
			}
		}
		for (int i = 0; liked <= 0 && i < n; i++) {
			if (strstr(lists[i].name, "我喜欢的音乐")) {
				liked = lists[i].id;
			}
		}
		free(lists);
		if (liked <= 0) {
			if (n < 0) {
				return -1;
			}
			set_error("没有找到我喜欢的音乐");
			return -1;
		}
		liked_playlist_id = liked;
	}
	return netease_playlist_songs_page(liked_playlist_id, offset, out, max);
}

int netease_search_page(const char *query, int offset, netease_track_t *out, int max) {
	clear_error();
	if (!query || !query[0] || !out || max <= 0) {
		set_error("搜索内容为空");
		return -1;
	}
	if (offset < 0) {
		offset = 0;
	}
	if (max > NETEASE_PAGE_SIZE) {
		max = NETEASE_PAGE_SIZE;
	}
	char encoded[768];
	if (!http_url_encode(query, encoded, sizeof(encoded)) || !encoded[0]) {
		set_error("搜索内容太长");
		return -1;
	}
	char path[1400];
	snprintf(path, sizeof(path), "/api/search/get/web?s=%s&type=1&limit=%d&offset=%d", encoded, max, offset);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int result = json_get(&doc, root, "result");
	int songs = result >= 0 ? json_get(&doc, result, "songs") : -1;
	int count = json_len(&doc, songs);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		if (!parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
			continue;
		}
		if (song_seen(out, written, out[written].id)) {
			continue;
		}
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_artist_songs_page(long long artist, int offset, netease_track_t *out, int max) {
	clear_error();
	if (artist <= 0 || !out || max <= 0) {
		set_error("歌手参数无效");
		return -1;
	}
	if (offset < 0) {
		offset = 0;
	}
	if (max > NETEASE_PAGE_SIZE) {
		max = NETEASE_PAGE_SIZE;
	}
	char path[256];
	snprintf(path, sizeof(path), "/api/v1/artist/songs?id=%lld&limit=%d&offset=%d", artist, max, offset);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int songs = json_get(&doc, root, "songs");
	int count = json_len(&doc, songs);
	int written = 0;
	for (int i = 0; i < count && written < max; i++) {
		if (!parse_song_obj(&doc, json_at(&doc, songs, i), &out[written])) {
			continue;
		}
		if (song_seen(out, written, out[written].id)) {
			continue;
		}
		written++;
	}
	api_done(body, &doc);
	return written;
}

int netease_cloud_songs_page(int offset, netease_track_t *out, int max) {
	clear_error();
	if (!out || max <= 0) {
		set_error("云盘参数无效");
		return -1;
	}
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return -1;
	}
	if (offset < 0) {
		offset = 0;
	}
	if (max > NETEASE_PAGE_SIZE) {
		max = NETEASE_PAGE_SIZE;
	}
	char path[128];
	snprintf(path, sizeof(path), "/api/v1/cloud/get?limit=%d&offset=%d", max, offset);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 200);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	int data = json_get(&doc, root, "data");
	int count = json_len(&doc, data);
	int written = 0;
	long long *ids = NULL;
	int nids = 0;
	int ids_cap = 0;
	for (int i = 0; i < count && written + nids < max; i++) {
		int item = json_at(&doc, data, i);
		int simple = json_get(&doc, item, "simpleSong");
		if (simple >= 0 && parse_song_obj(&doc, simple, &out[written]) && !song_seen(out, written, out[written].id)) {
			written++;
			continue;
		}
		long long id = json_obj_llong(&doc, item, "songId", 0);
		if (id <= 0) {
			id = json_obj_llong(&doc, item, "id", 0);
		}
		if (id <= 0 || song_seen(out, written, id)) {
			continue;
		}
		if (nids == ids_cap) {
			int cap = ids_cap ? ids_cap * 2 : 32;
			if (cap > max) {
				cap = max;
			}
			long long *grown = realloc(ids, sizeof(*ids) * (size_t)cap);
			if (!grown) {
				break;
			}
			ids = grown;
			ids_cap = cap;
		}
		ids[nids++] = id;
	}
	api_done(body, &doc);
	if (nids > 0) {
		int extra = songs_for_ids(ids, nids, out + written, max - written);
		if (extra > 0) {
			written += extra;
		}
	}
	free(ids);
	return written;
}

// Loads the ids of 我喜欢的音乐 into liked_ids. False (leaving the list empty)
// when the server will not say; the toggle then treats the song as not liked.
static bool load_liked_ids(void) {
	liked_loaded = false;
	liked_count = 0;
	if (!netease_logged_in() || !user_id[0]) {
		return false;
	}
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	bool fetched = false;
	if (session_use_eapi) {
		char hdr[2600];
		eapi_session_header(hdr, sizeof(hdr));
		char payload[2800];
		snprintf(payload, sizeof(payload), "{\"uid\":\"%s\",\"header\":\"%s\"}", user_id, hdr);
		fetched = eapi_post("/api/song/like/get", payload, &body, &doc, &status);
	} else {
		char path[256];
		snprintf(path, sizeof(path), "/api/song/like/get?uid=%s&csrf_token=%s", user_id, csrf);
		fetched = api_get(path, &body, &doc, &status);
	}
	if (!fetched) {
		return false;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 0);
	int ids = json_get(&doc, root, "ids");
	int count = json_len(&doc, ids);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return false;
	}
	for (int i = 0; i < count && liked_count < NETEASE_MAX_LIKED; i++) {
		long long id = json_llong(&doc, json_at(&doc, ids, i), 0);
		if (id > 0) {
			liked_ids[liked_count++] = id;
		}
	}
	liked_loaded = true;
	api_done(body, &doc);
	fprintf(stderr, "netease: liked ids loaded: %d\n", liked_count);
	return true;
}

int netease_toggle_like(long long id) {
	clear_error();
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return -1;
	}
	if (id <= 0) {
		set_error("无效的歌曲");
		return -1;
	}
	if (!liked_loaded) {
		load_liked_ids();
	}
	bool liked = false;
	for (int i = 0; i < liked_count; i++) {
		if (liked_ids[i] == id) {
			liked = true;
			break;
		}
	}
	bool target = !liked;
	bool fetched = false;
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (session_use_eapi) {
		char hdr[2600];
		eapi_session_header(hdr, sizeof(hdr));
		char payload[2800];
		snprintf(payload, sizeof(payload), "{\"trackId\":%lld,\"like\":%s,\"header\":\"%s\"}", id,
				 target ? "true" : "false", hdr);
		fetched = eapi_post("/api/song/like", payload, &body, &doc, &status);
	} else {
		char form[256];
		snprintf(form, sizeof(form), "trackId=%lld&like=%s&csrf_token=%s", id, target ? "true" : "false", csrf);
		fetched = api_post_form("/api/song/like", form, &body, &doc, &status);
	}
	if (!fetched) {
		return -1;
	}
	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 0);
	if (code != 200) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return -1;
	}
	api_done(body, &doc);
	if (target) {
		if (liked_count < NETEASE_MAX_LIKED) {
			liked_ids[liked_count++] = id;
		}
	} else {
		for (int i = 0; i < liked_count; i++) {
			if (liked_ids[i] == id) {
				liked_ids[i] = liked_ids[--liked_count];
				break;
			}
		}
	}
	fprintf(stderr, "netease: like %lld -> %s\n", id, target ? "liked" : "not liked");
	return target ? 1 : 0;
}

static void upgrade_audio_scheme(const char *url, char *out, size_t size) {
	if (strncmp(url, "http://", 7) == 0 && strstr(url, ".music.126.net")) {
		snprintf(out, size, "https://%s", url + 7);
	} else {
		snprintf(out, size, "%s", url);
	}
}

typedef struct {
	const char *level; // what the API calls it
	const char *label; // what the settings row shows
	const char *tag;   // what the cache file carries
} quality_level_t;

static const quality_level_t quality_levels[NETEASE_QUALITY_COUNT] = {
	{"standard", "标准 128k", "128"},
	{"higher", "较高 192k", "192"},
	{"exhigh", "极高 320k", "320"},
	{"lossless", "无损 FLAC", "lossless"},
	{"hires", "Hi-Res", "hires"},
	{"jymaster", "超清母带", "master"},
};

// 320 kbps unless the settings say otherwise: the two levels above it need an
// account that has them, and the server then downgrades by itself.
static int quality_index = 2;

static bool quality_valid(int index) { return index >= 0 && index < NETEASE_QUALITY_COUNT; }

const char *netease_quality_level(int index) { return quality_valid(index) ? quality_levels[index].level : ""; }
const char *netease_quality_label(int index) { return quality_valid(index) ? quality_levels[index].label : ""; }
const char *netease_quality_tag(int index) { return quality_valid(index) ? quality_levels[index].tag : ""; }

void netease_set_quality_index(int index) {
	if (index < 0) {
		index = 0;
	}
	if (index >= NETEASE_QUALITY_COUNT) {
		index = NETEASE_QUALITY_COUNT - 1;
	}
	quality_index = index;
}

int netease_quality_index(void) { return quality_index; }

// One level, one request. `served` receives the level the server actually
// answered with: asking for lossless without the entitlement comes back as
// exhigh (or lower) with a URL rather than an error, and logging the
// difference is what makes a "why is this not FLAC" report answerable.
static bool song_url_level(long long id, int level, char *url, size_t url_size, char *type, size_t type_size,
						   char *served, size_t served_size, long *br_out) {
	clear_error();
	if (id <= 0 || !url || url_size == 0) {
		set_error("无效的歌曲");
		return false;
	}
	if (served && served_size) {
		served[0] = '\0';
	}
	char path[256];
	snprintf(path, sizeof(path), "/api/song/enhance/player/url/v1?ids=%%5B%lld%%5D&level=%s&encodeType=%s", id,
			 quality_levels[level].level, level >= 3 ? "flac" : "mp3");

	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return false;
	}
	int root = json_root(&doc);
	int data = json_get(&doc, root, "data");
	int item = json_at(&doc, data, 0);
	if (item < 0) {
		note_api_message(&doc, root, json_obj_long(&doc, root, "code", 0));
		api_done(body, &doc);
		return false;
	}
	long code = json_obj_long(&doc, item, "code", 0);
	char found[NETEASE_URL_MAX] = "";
	char kind[16] = "";
	char answered[24] = "";
	json_obj_str(&doc, item, "url", found, sizeof(found));
	json_obj_str(&doc, item, "type", kind, sizeof(kind));
	// The server says "FLAC" in capitals for the lossless levels and "mp3" in
	// lower case for the rest; everything here compares the lower-case form.
	for (char *p = kind; *p; p++) {
		if (*p >= 'A' && *p <= 'Z') {
			*p = (char)(*p - 'A' + 'a');
		}
	}
	json_obj_str(&doc, item, "level", answered, sizeof(answered));
	if (br_out) {
		*br_out = json_obj_long(&doc, item, "br", 0);
	}
	int trial = json_get(&doc, item, "freeTrialInfo");
	bool trial_only = trial >= 0 && trial < doc.count && doc.toks[trial].type != JSON_NULL;
	if (code != 200 || !found[0]) {
		set_error(code == 404 ? "网易云没有这首歌的音源" : "这首歌没有可用音源（可能需要登录或会员）");
		api_done(body, &doc);
		return false;
	}
	if (trial_only) {
		set_error("只能试听片段，需要登录或会员才能完整播放");
		api_done(body, &doc);
		return false;
	}
	if (strcmp(kind, "mp3") != 0 && strcmp(kind, "flac") != 0) {
		char text[96];
		snprintf(text, sizeof(text), "暂不支持这种音质格式（%s）", kind[0] ? kind : "未知");
		set_error(text);
		api_done(body, &doc);
		return false;
	}
	char secure[NETEASE_URL_MAX];
	upgrade_audio_scheme(found, secure, sizeof(secure));
	if ((size_t)snprintf(url, url_size, "%s", secure) >= url_size) {
		set_error("音源地址太长");
		api_done(body, &doc);
		return false;
	}
	if (type && type_size) {
		snprintf(type, type_size, "%s", kind);
	}
	if (served && served_size) {
		snprintf(served, served_size, "%s", answered);
	}
	api_done(body, &doc);
	return true;
}

bool netease_song_url(long long id, char *url, size_t url_size, char *type, size_t type_size) {
	clear_error();
	if (id <= 0 || !url || url_size == 0) {
		set_error("无效的歌曲");
		return false;
	}
	int want = quality_index;
	// A level is a request, not a promise. The server usually answers a lower
	// level with that level's URL, but when it has no URL at all (a trial-only
	// track above 128k, a tier the account cannot reach) each rung below is
	// tried, down to standard. Whatever plays is logged with what was asked,
	// so the log says whether the account was refused or the track is short.
	for (int level = want; level >= 0; level--) {
		char served[24] = "";
		long br = 0;
		if (song_url_level(id, level, url, url_size, type, type_size, served, sizeof(served), &br)) {
			const char *kind = (type && type_size && type[0]) ? type : "-";
			if (level < want) {
				fprintf(stderr, "netease: %lld wanted %s, none to be had (%s); playing %s (%s %ld bps)\n", id,
						quality_levels[want].level, netease_last_error(), quality_levels[level].level, kind, br);
			} else if (served[0] && strcmp(served, quality_levels[want].level) != 0) {
				fprintf(stderr, "netease: %lld asked %s, server gave %s (%s %ld bps)\n", id,
						quality_levels[want].level, served, kind, br);
			} else {
				fprintf(stderr, "netease: %lld playing %s (%s %ld bps)\n", id, quality_levels[level].level, kind, br);
			}
			return true;
		}
		if (level > 0) {
			fprintf(stderr, "netease: %lld %s: %s\n", id, quality_levels[level].level, netease_last_error());
			url[0] = '\0';
			if (type && type_size) {
				type[0] = '\0';
			}
		}
	}
	return false;
}

bool netease_song_cover(long long id, char *out, size_t size) {
	if (!out || size == 0) {
		return false;
	}
	out[0] = '\0';
	if (id <= 0) {
		return false;
	}
	char path[256];
	snprintf(path, sizeof(path), "/api/song/detail/?id=%lld&ids=%%5B%lld%%5D", id, id);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return false;
	}
	int root = json_root(&doc);
	int songs = json_get(&doc, root, "songs");
	int song = json_at(&doc, songs, 0);
	bool ok = false;
	if (song >= 0) {
		int album = json_get(&doc, song, "al");
		if (album < 0) {
			album = json_get(&doc, song, "album");
		}
		ok = album >= 0 && json_obj_str(&doc, album, "picUrl", out, size) && out[0];
	}
	api_done(body, &doc);
	return ok;
}

bool netease_song_lyric(long long id, char *out, size_t size) {
	if (!out || size == 0) {
		return false;
	}
	out[0] = '\0';
	if (id <= 0) {
		return false;
	}
	char path[256];
	snprintf(path, sizeof(path), "/api/song/lyric?id=%lld&lv=-1&kv=-1&tv=-1", id);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	if (!api_get(path, &body, &doc, &status)) {
		return false;
	}
	int root = json_root(&doc);
	int lrc = json_get(&doc, root, "lrc");
	bool ok = lrc >= 0 && json_obj_str(&doc, lrc, "lyric", out, size) && out[0];
	api_done(body, &doc);
	return ok;
}

bool netease_login_begin(char *key, size_t key_size) {
	clear_error();
	if (!key || key_size == 0) {
		set_error("登录参数无效");
		return false;
	}
	key[0] = '\0';
	make_chain_id();

	// The EAPI route is what current desktop clients use and is the one that
	// reliably sees the phone's confirmation. The plain route stays as a
	// fallback for networks or server changes that break EAPI.
	char payload[512];
	snprintf(payload, sizeof(payload), "{\"type\":1,\"noCheckToken\":true,\"header\":\"%s\"}", EAPI_LOGIN_HEADER);
	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	bool ok = false;
	if (eapi_post("/api/login/qrcode/unikey", payload, &body, &doc, &status)) {
		ok = take_unikey(&doc, key, key_size);
		api_done(body, &doc);
	}
	if (ok) {
		login_use_eapi = 1;
	} else {
		clear_error();
		body = NULL;
		status = 0;
		if (!api_get("/api/login/qrcode/unikey?type=3", &body, &doc, &status)) {
			return false;
		}
		if (!take_unikey(&doc, key, key_size)) {
			api_done(body, &doc);
			return false;
		}
		login_use_eapi = 0;
		api_done(body, &doc);
	}
	// chain id was generated before the key; refresh the timestamp so the URL
	// carries the moment the code was shown
	make_chain_id();
	fprintf(stderr, "netease: QR key created (%s): %s chain=%s\n", login_use_eapi ? "eapi" : "plain", key,
			login_chain_id);
	return true;
}

// Clears the session in memory and on the card, leaving `why` as the error.
static bool account_parse(const json_doc_t *doc, int root, char *name, size_t name_size, long long *uid_out) {
	int profile = json_get(doc, root, "profile");
	long long uid = profile >= 0 ? json_obj_llong(doc, profile, "userId", 0) : 0;
	if (uid <= 0) {
		return false;
	}
	*uid_out = uid;
	name[0] = '\0';
	json_obj_str(doc, profile, "nickname", name, name_size);
	return true;
}

bool netease_refresh_profile(void) {
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return false;
	}
	char name[128] = "";
	long long uid = 0;

	// 1) The plain web API, the way every other call goes out.
	{
		char *body = NULL;
		json_doc_t doc;
		int status = 0;
		if (api_get("/api/w/nuser/account/get", &body, &doc, &status)) {
			int root = json_root(&doc);
			long code = json_obj_long(&doc, root, "code", 200);
			bool got = code == 200 && account_parse(&doc, root, name, sizeof(name), &uid);
			fprintf(stderr, "netease: account via plain: code=%ld profile=%s\n", code, got ? "yes" : "no");
			api_done(body, &doc);
			if (got) {
				session_use_eapi = false;
			}
		} else {
			fprintf(stderr, "netease: account via plain failed: %s\n", netease_last_error());
		}
	}
	// 2) EAPI on interface3, the channel the QR login itself used, with the
	// session in both the Cookie line and the header. A session minted by the
	// QR login is not always accepted on the plain web route.
	if (uid <= 0) {
		char hdr[2600];
		eapi_session_header(hdr, sizeof(hdr));
		char payload[2800];
		snprintf(payload, sizeof(payload), "{\"header\":\"%s\"}", hdr);
		char *body = NULL;
		json_doc_t doc;
		int status = 0;
		if (eapi_post("/api/w/nuser/account/get", payload, &body, &doc, &status)) {
			int root = json_root(&doc);
			long code = json_obj_long(&doc, root, "code", 200);
			bool got = code == 200 && account_parse(&doc, root, name, sizeof(name), &uid);
			fprintf(stderr, "netease: account via eapi: code=%ld profile=%s\n", code, got ? "yes" : "no");
			api_done(body, &doc);
			if (got) {
				session_use_eapi = true;
			}
		} else {
			fprintf(stderr, "netease: account via eapi failed: %s\n", netease_last_error());
		}
	}
	if (uid <= 0) {
		// Neither channel confirmed the account. Keep the saved credential: an
		// unreachable server or a changed reply must never throw away a login
		// that may still work for the endpoints that matter.
		fprintf(stderr, "netease: account not confirmed; session kept\n");
		set_error("网易云账号未确认");
		return false;
	}
	snprintf(user_id, sizeof(user_id), "%lld", uid);
	snprintf(display_name, sizeof(display_name), "%s", name);
	save_session();
	return true;
}

bool netease_session_check(void) {
	clear_error();
	if (!netease_logged_in()) {
		set_error("请先登录网易云");
		return false;
	}
	// Only the account check: a session that cannot be confirmed is kept, not
	// dropped (see netease_refresh_profile).
	return netease_refresh_profile();
}

netease_login_state_t netease_login_poll(const char *key) {
	clear_error();
	if (!key || !key[0]) {
		set_error("二维码已失效");
		return NETEASE_LOGIN_ERROR;
	}

	char *body = NULL;
	json_doc_t doc;
	int status = 0;
	bool fetched = false;
	if (login_use_eapi) {
		char payload[512];
		snprintf(payload, sizeof(payload), "{\"key\":\"%s\",\"type\":1,\"noCheckToken\":true,\"header\":\"%s\"}", key,
				 EAPI_LOGIN_HEADER);
		fetched = eapi_post("/api/login/qrcode/client/login", payload, &body, &doc, &status);
	} else {
		char path[512];
		snprintf(path, sizeof(path), "/api/login/qrcode/client/login?type=3&key=%s", key);
		fetched = api_get(path, &body, &doc, &status);
	}
	if (!fetched) {
		return NETEASE_LOGIN_ERROR;
	}
	// Read the captured cookies before any other request can overwrite them.
	char jar[4096];
	snprintf(jar, sizeof(jar), "%s", http_last_set_cookie());
	// Newer clients answer the confirmed login with the credential in the
	// x-refresh-token response header and no MUSIC_U cookie at all, so grab it
	// now, while this thread's last response is still the poll.
	char refresh_token[sizeof(music_u)] = "";
	const char *refresh_header = http_last_refresh_token();
	if (refresh_header && refresh_header[0] && strlen(refresh_header) < sizeof(refresh_token)) {
		snprintf(refresh_token, sizeof(refresh_token), "%s", refresh_header);
	}

	int root = json_root(&doc);
	long code = json_obj_long(&doc, root, "code", 0);
	fprintf(stderr, "netease: QR poll key=%s -> code %ld (set-cookie: %s, jar MUSIC_U=%s NMTID=%s, x-refresh-token: %s %zu chars)\n",
			key, code, http_last_set_cookie()[0] ? "yes" : "no", pairs_has(cookie_jar, "MUSIC_U") ? "yes" : "no",
			pairs_has(cookie_jar, "NMTID") ? "yes" : "no", refresh_token[0] ? "yes" : "no",
			refresh_token[0] ? strlen(refresh_token) : (size_t)0);
	if (code == 800) {
		api_done(body, &doc);
		return NETEASE_LOGIN_EXPIRED;
	}
	if (code == 801) {
		api_done(body, &doc);
		return NETEASE_LOGIN_WAITING;
	}
	if (code == 802) {
		api_done(body, &doc);
		return NETEASE_LOGIN_SCANNED;
	}
	if (code != 803) {
		note_api_message(&doc, root, code);
		api_done(body, &doc);
		return NETEASE_LOGIN_ERROR;
	}

	fprintf(stderr, "netease: QR poll 803, cookies: MUSIC_U=%s __csrf=%s NMTID=%s\n",
			pairs_has(cookie_jar, "MUSIC_U") || pairs_has(jar, "MUSIC_U") ? "yes" : "no",
			pairs_has(cookie_jar, "__csrf") || pairs_has(jar, "__csrf") ? "yes" : "no",
			pairs_has(cookie_jar, "NMTID") ? "yes" : "no");

	char found_music[sizeof(music_u)] = "";
	char found_csrf[sizeof(csrf)] = "";
	if (!cookie_value(cookie_jar, "MUSIC_U", found_music, sizeof(found_music))) {
		cookie_value(jar, "MUSIC_U", found_music, sizeof(found_music));
	}
	if (!cookie_value(cookie_jar, "__csrf", found_csrf, sizeof(found_csrf))) {
		cookie_value(jar, "__csrf", found_csrf, sizeof(found_csrf));
	}
	if (!found_music[0]) {
		char json_cookie[4096] = "";
		if (json_obj_str(&doc, root, "cookie", json_cookie, sizeof(json_cookie))) {
			cookie_value(json_cookie, "MUSIC_U", found_music, sizeof(found_music));
			cookie_value(json_cookie, "__csrf", found_csrf, sizeof(found_csrf));
		}
	}
	if (!found_music[0] && refresh_token[0]) {
		// The header token is what the MUSIC_U cookie would have carried.
		snprintf(found_music, sizeof(found_music), "%s", refresh_token);
		fprintf(stderr, "netease: QR poll 803, using x-refresh-token as MUSIC_U (%zu chars)\n",
				strlen(found_music));
	}
	if (!found_music[0]) {
		fprintf(stderr, "netease: QR poll 803 but no MUSIC_U in Set-Cookie, body or x-refresh-token\n");
		set_error("登录成功但没有收到会话，请重试");
		api_done(body, &doc);
		return NETEASE_LOGIN_ERROR;
	}
	snprintf(music_u, sizeof(music_u), "%s", found_music);
	snprintf(csrf, sizeof(csrf), "%s", found_csrf);
	liked_loaded = false;
	liked_count = 0;
	liked_playlist_id = 0;
	session_use_eapi = false;
	cookie_jar_add_pair("MUSIC_U", music_u);
	cookie_jar_add_pair("__csrf", csrf);
	save_session();
	api_done(body, &doc);
	clear_error();
	printf("netease: signed in\n");
	return NETEASE_LOGIN_OK;
}
