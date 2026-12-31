#include "aes128.h"

#include <string.h>

// The S-box is generated once from the field arithmetic rather than typed in as
// 256 bytes: a transcription slip in a table is silent and produces a cipher
// that is wrong only for some inputs, which is exactly the sort of bug a
// self-test vector may not catch.

static unsigned char sbox[256];
static int sbox_ready;

static unsigned char xtime(unsigned char x) { return (unsigned char)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

static unsigned char gmul(unsigned char a, unsigned char b) {
	unsigned char p = 0;
	for (int i = 0; i < 8; i++) {
		if (b & 1) {
			p ^= a;
		}
		unsigned char hi = a & 0x80;
		a <<= 1;
		if (hi) {
			a ^= 0x1b;
		}
		b >>= 1;
	}
	return p;
}

static unsigned char ginv(unsigned char a) {
	if (a == 0) {
		return 0;
	}
	unsigned char result = 1;
	unsigned char base = a;
	int e = 254;
	while (e) {
		if (e & 1) {
			result = gmul(result, base);
		}
		base = gmul(base, base);
		e >>= 1;
	}
	return result;
}

static unsigned char rotl8(unsigned char x, int n) { return (unsigned char)((x << n) | (x >> (8 - n))); }

static void build_sbox(void) {
	if (sbox_ready) {
		return;
	}
	for (int i = 0; i < 256; i++) {
		unsigned char x = ginv((unsigned char)i);
		sbox[i] = (unsigned char)(x ^ rotl8(x, 1) ^ rotl8(x, 2) ^ rotl8(x, 3) ^ rotl8(x, 4) ^ 0x63);
	}
	sbox_ready = 1;
}

static void key_expand(const unsigned char key[16], unsigned char rk[176]) {
	memcpy(rk, key, 16);
	unsigned char rcon = 1;
	for (int i = 4; i < 44; i++) {
		unsigned char t[4];
		memcpy(t, rk + (i - 1) * 4, 4);
		if (i % 4 == 0) {
			unsigned char first = t[0];
			t[0] = (unsigned char)(sbox[t[1]] ^ rcon);
			t[1] = sbox[t[2]];
			t[2] = sbox[t[3]];
			t[3] = sbox[first];
			rcon = xtime(rcon);
		}
		for (int j = 0; j < 4; j++) {
			rk[i * 4 + j] = (unsigned char)(rk[(i - 4) * 4 + j] ^ t[j]);
		}
	}
}

static void add_round_key(unsigned char st[16], const unsigned char *rk, int round) {
	for (int i = 0; i < 16; i++) {
		st[i] ^= rk[round * 16 + i];
	}
}

static void sub_bytes(unsigned char st[16]) {
	for (int i = 0; i < 16; i++) {
		st[i] = sbox[st[i]];
	}
}

static void shift_rows(unsigned char st[16]) {
	unsigned char t[16];
	for (int r = 0; r < 4; r++) {
		for (int c = 0; c < 4; c++) {
			t[4 * c + r] = st[4 * ((c + r) % 4) + r];
		}
	}
	memcpy(st, t, 16);
}

static void mix_columns(unsigned char st[16]) {
	for (int c = 0; c < 4; c++) {
		unsigned char *a = st + 4 * c;
		unsigned char all = (unsigned char)(a[0] ^ a[1] ^ a[2] ^ a[3]);
		unsigned char a0 = a[0];
		a[0] ^= (unsigned char)(all ^ xtime((unsigned char)(a[0] ^ a[1])));
		a[1] ^= (unsigned char)(all ^ xtime((unsigned char)(a[1] ^ a[2])));
		a[2] ^= (unsigned char)(all ^ xtime((unsigned char)(a[2] ^ a[3])));
		a[3] ^= (unsigned char)(all ^ xtime((unsigned char)(a[3] ^ a0)));
	}
}

static void encrypt_block(const unsigned char rk[176], const unsigned char in[16], unsigned char out[16]) {
	unsigned char st[16];
	memcpy(st, in, 16);
	add_round_key(st, rk, 0);
	for (int round = 1; round <= 10; round++) {
		sub_bytes(st);
		shift_rows(st);
		if (round != 10) {
			mix_columns(st);
		}
		add_round_key(st, rk, round);
	}
	memcpy(out, st, 16);
}

size_t aes128_ecb_encrypt_pkcs7(const unsigned char key[16], const unsigned char *in, size_t len, unsigned char *out,
								size_t out_size) {
	if (!key || !out) {
		return 0;
	}
	build_sbox();
	unsigned char rk[176];
	key_expand(key, rk);

	size_t pad = 16 - (len % 16);
	size_t total = len + pad;
	if (total > out_size || (in == NULL && len > 0)) {
		return 0;
	}
	unsigned char block[16];
	for (size_t off = 0; off < total; off += 16) {
		for (size_t i = 0; i < 16; i++) {
			size_t pos = off + i;
			block[i] = pos < len ? in[pos] : (unsigned char)pad;
		}
		encrypt_block(rk, block, out + off);
	}
	return total;
}
