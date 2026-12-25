// Raw deflate decoder after the structure of Mark Adler's puff.c: canonical
// Huffman codes decoded a bit at a time, a history window that doubles as the
// output buffer. Small (about 2 KB of code, 1.5 KB of stack) rather than fast;
// it still unpacks far faster than Wi-Fi delivers an update.
#include "inflate.h"

#include <setjmp.h>
#include <string.h>

#define MAXBITS 15
#define MAXLCODES 286
#define MAXDCODES 30
#define FIXLCODES 288

typedef struct {
  short *count;   // codes of each length, [0..MAXBITS]
  short *symbol;  // symbols ordered by code
} huff_t;

typedef struct {
  inflate_get_fn get;
  void *gctx;
  inflate_put_fn put;
  void *pctx;
  uint8_t *win;
  size_t wsize, wpos, flushed;
  long total;
  uint32_t bitbuf;
  int bitcnt;
  jmp_buf env;
} st_t;

enum { E_DATA = 1, E_PUT = 2 };

static int bits(st_t *s, int need) {
  uint32_t val = s->bitbuf;
  while (s->bitcnt < need) {
    int c = s->get(s->gctx);
    if (c < 0) longjmp(s->env, E_DATA);
    val |= (uint32_t)c << s->bitcnt;
    s->bitcnt += 8;
  }
  s->bitbuf = val >> need;
  s->bitcnt -= need;
  return (int)(val & ((1u << need) - 1));
}

static void flush(st_t *s) {
  if (s->wpos > s->flushed && !s->put(s->pctx, s->win + s->flushed, s->wpos - s->flushed)) longjmp(s->env, E_PUT);
  s->flushed = s->wpos;
  if (s->wpos == s->wsize) s->wpos = s->flushed = 0;
}

static inline void out(st_t *s, uint8_t b) {
  s->win[s->wpos++] = b;
  s->total++;
  if (s->wpos == s->wsize) flush(s);
}

static void stored(st_t *s) {
  s->bitbuf = 0;  // to a byte boundary
  s->bitcnt = 0;
  int b[4];
  for (int i = 0; i < 4; i++)
    if ((b[i] = s->get(s->gctx)) < 0) longjmp(s->env, E_DATA);
  unsigned len = (unsigned)b[0] | (unsigned)b[1] << 8;
  if (((unsigned)b[2] | (unsigned)b[3] << 8) != (~len & 0xffff)) longjmp(s->env, E_DATA);
  while (len--) {
    int c = s->get(s->gctx);
    if (c < 0) longjmp(s->env, E_DATA);
    out(s, (uint8_t)c);
  }
}

static int decode(st_t *s, const huff_t *h) {
  int code = 0, first = 0, index = 0;
  for (int len = 1; len <= MAXBITS; len++) {
    code |= bits(s, 1);
    int count = h->count[len];
    if (code - count < first) return h->symbol[index + (code - first)];
    index += count;
    first += count;
    first <<= 1;
    code <<= 1;
  }
  longjmp(s->env, E_DATA);
}

// Returns 0 for a complete code, > 0 incomplete, < 0 over-subscribed.
static int construct(huff_t *h, const short *length, int n) {
  short offs[MAXBITS + 1];
  for (int len = 0; len <= MAXBITS; len++) h->count[len] = 0;
  for (int sym = 0; sym < n; sym++) h->count[length[sym]]++;
  if (h->count[0] == n) return 0;
  int left = 1;
  for (int len = 1; len <= MAXBITS; len++) {
    left <<= 1;
    left -= h->count[len];
    if (left < 0) return left;
  }
  offs[1] = 0;
  for (int len = 1; len < MAXBITS; len++) offs[len + 1] = offs[len] + h->count[len];
  for (int sym = 0; sym < n; sym++)
    if (length[sym]) h->symbol[offs[length[sym]]++] = (short)sym;
  return left;
}

static void codes(st_t *s, const huff_t *lencode, const huff_t *distcode) {
  static const short lbase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                  31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  static const unsigned short dbase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                           193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
  int sym;
  do {
    sym = decode(s, lencode);
    if (sym < 256) {
      out(s, (uint8_t)sym);
    } else if (sym > 256) {
      sym -= 257;
      if (sym >= 29) longjmp(s->env, E_DATA);
      int len = lbase[sym] + bits(s, lext[sym]);
      int d = decode(s, distcode);
      if (d >= 30) longjmp(s->env, E_DATA);
      size_t dist = dbase[d] + (size_t)bits(s, dext[d]);
      if ((long)dist > s->total || dist > s->wsize) longjmp(s->env, E_DATA);
      while (len--) {
        size_t from = s->wpos >= dist ? s->wpos - dist : s->wpos + s->wsize - dist;
        out(s, s->win[from]);
      }
    }
  } while (sym != 256);
}

static void fixed(st_t *s) {
  short lencnt[MAXBITS + 1], lensym[FIXLCODES], distcnt[MAXBITS + 1], distsym[MAXDCODES], lengths[FIXLCODES];
  huff_t lencode = {lencnt, lensym}, distcode = {distcnt, distsym};
  int sym = 0;
  for (; sym < 144; sym++) lengths[sym] = 8;
  for (; sym < 256; sym++) lengths[sym] = 9;
  for (; sym < 280; sym++) lengths[sym] = 7;
  for (; sym < FIXLCODES; sym++) lengths[sym] = 8;
  construct(&lencode, lengths, FIXLCODES);
  for (sym = 0; sym < MAXDCODES; sym++) lengths[sym] = 5;
  construct(&distcode, lengths, MAXDCODES);
  codes(s, &lencode, &distcode);
}

static void dynamic(st_t *s) {
  static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  short lengths[MAXLCODES + MAXDCODES], lencnt[MAXBITS + 1], lensym[MAXLCODES], distcnt[MAXBITS + 1], distsym[MAXDCODES];
  huff_t lencode = {lencnt, lensym}, distcode = {distcnt, distsym};
  int nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4;
  if (nlen > MAXLCODES || ndist > MAXDCODES) longjmp(s->env, E_DATA);
  int index = 0;
  for (; index < ncode; index++) lengths[order[index]] = (short)bits(s, 3);
  for (; index < 19; index++) lengths[order[index]] = 0;
  if (construct(&lencode, lengths, 19) != 0) longjmp(s->env, E_DATA);
  index = 0;
  while (index < nlen + ndist) {
    int sym = decode(s, &lencode), len = 0;
    if (sym < 16) {
      lengths[index++] = (short)sym;
      continue;
    }
    if (sym == 16) {
      if (index == 0) longjmp(s->env, E_DATA);
      len = lengths[index - 1];
      sym = 3 + bits(s, 2);
    } else if (sym == 17) {
      sym = 3 + bits(s, 3);
    } else {
      sym = 11 + bits(s, 7);
    }
    if (index + sym > nlen + ndist) longjmp(s->env, E_DATA);
    while (sym--) lengths[index++] = (short)len;
  }
  if (lengths[256] == 0) longjmp(s->env, E_DATA);
  int err = construct(&lencode, lengths, nlen);
  if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) longjmp(s->env, E_DATA);
  err = construct(&distcode, lengths + nlen, ndist);
  if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) longjmp(s->env, E_DATA);
  codes(s, &lencode, &distcode);
}

long inflate_raw(inflate_get_fn get, void *gctx, inflate_put_fn put, void *pctx, uint8_t *win, size_t winsize) {
  st_t s = {.get = get, .gctx = gctx, .put = put, .pctx = pctx, .win = win, .wsize = winsize};
  int e = setjmp(s.env);
  if (e) return e == E_PUT ? INFLATE_PUT_FAIL : INFLATE_BAD_DATA;
  int last;
  do {
    last = bits(&s, 1);
    int type = bits(&s, 2);
    if (type == 0)
      stored(&s);
    else if (type == 1)
      fixed(&s);
    else if (type == 2)
      dynamic(&s);
    else
      longjmp(s.env, E_DATA);
  } while (!last);
  flush(&s);
  return s.total;
}

typedef struct {
  const uint8_t *p, *end;
} mem_in_t;

static int mem_get(void *c) {
  mem_in_t *m = c;
  return m->p < m->end ? *m->p++ : -1;
}

static bool mem_put(void *c, const uint8_t *p, size_t n) {
  (void)c, (void)p, (void)n;
  return true;  // the window is the output
}

long inflate_mem(const uint8_t *in, size_t in_len, uint8_t *out_buf, size_t out_len) {
  mem_in_t m = {in, in + in_len};
  // The window is the whole output, so it never needs flushing; output that
  // does not fit wraps over the start and the caller sees the wrong size.
  return inflate_raw(mem_get, &m, mem_put, NULL, out_buf, out_len);
}
