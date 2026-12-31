#ifndef AES128_H
#define AES128_H

#include <stddef.h>

// AES-128 in ECB with PKCS#7 padding, encryption only.
//
// NetEase's EAPI requests (the QR login, and the higher quality song URLs)
// carry their parameters encrypted this way with a fixed key the client
// publishes. Decryption is never needed, so only the forward cipher is here.

// Encrypts `len` bytes and pads to a whole number of blocks. Returns the
// number of bytes written, or 0 when the output does not fit.
size_t aes128_ecb_encrypt_pkcs7(const unsigned char key[16], const unsigned char *in, size_t len, unsigned char *out,
								size_t out_size);

#endif /* AES128_H */
