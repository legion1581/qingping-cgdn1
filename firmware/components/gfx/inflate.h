#pragma once
// A small raw-deflate (RFC 1951) decoder, compiled with the rest of the firmware
// (not the ROM's, which is unsafe on PSRAM with this chip revision's cache bug).
// Used to unpack the screen artwork at start-up and to install gzipped updates.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef int (*inflate_get_fn)(void *ctx);                                // next input byte, or -1
typedef bool (*inflate_put_fn)(void *ctx, const uint8_t *p, size_t n);  // false = stop

#define INFLATE_BAD_DATA (-1)  // corrupt stream, or the input ran out
#define INFLATE_PUT_FAIL (-2)  // put() returned false

// Decodes one raw deflate stream. win is the history window: a ring of at least
// 32 KB, or a buffer as big as the whole output (then put() sees it in one piece
// at the end). Returns the number of bytes produced, or one of the codes above.
// The byte after the stream is the next get() byte (for a gzip trailer).
long inflate_raw(inflate_get_fn get, void *gctx, inflate_put_fn put, void *pctx, uint8_t *win, size_t winsize);

// Memory to memory: returns the size produced, or a negative code.
long inflate_mem(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len);
