/*
 * WinShell File Manager  -  native C (Win32 / GDI) port of FilesV3_1.py
 *
 * Runs on Windows and under Wine/Winlator (Android).  No runtime dependencies
 * other than the Win32 DLLs that ship with Wine.  GDI+ is loaded dynamically
 * (optional: used only for image thumbnails/preview).
 *
 * Build (MinGW-w64, 32-bit  -> works in every Winlator container):
 *   i686-w64-mingw32-gcc -O2 -municode -mwindows winshell_fm.c -o WinShellFM.exe \
 *       -lgdi32 -luser32 -lshell32 -lcomdlg32 -lcomctl32 -lole32 -luuid -lshlwapi -ladvapi32 -lmsimg32 -static
 * 64-bit:  x86_64-w64-mingw32-gcc  (same flags)
 *
 * EXPLORER EDITION: built into the custom Wine explorer.exe project. It is launched by
 * explorer.exe for every folder window. Differences from the stand-alone Files app:
 *   - no layout editor (free editor, on-screen editor, layout themes, button icon editor);
 *   - the side panel shows only the file's big icon and its properties / details
 *     (no text, picture, video, audio, PDF, Office or archive content preview);
 *   - no separate Viewer window;
 *   - new command line option  --select <file>  (open its folder with the file selected).
 *
 * Config file is the same JSON file the Python version uses
 * (%PROGRAMDATA%\WinShell\fm_config.json); unknown keys are preserved.
 */
#define UNICODE
#define _UNICODE
#define WINVER 0x0600
#define _WIN32_WINNT 0x0600
#define _WIN32_IE 0x0600
#define EXPLORER_EDITION 1
#define COBJMACROS
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <wchar.h>
#include <time.h>
#include <math.h>

#define FM_TYPES
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned char u8;
typedef unsigned short u16;
#define ARRLEN(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define CFG_UNSET (-32768)

/* ========================================================================== */
/* small utilities                                                            */
/* ========================================================================== */

/* EXPLORER_EDITION: the Wine desktop may not shrink the monitor work area for the taskbar. Cut the
 * taskbar's own rectangle (window class Shell_TrayWnd) out of a work area so that a maximized Files
 * window stops at the taskbar instead of running underneath it. */
static void fm_clip_taskbar(RECT *wa)
{
    HWND tb = FindWindowW(L"Shell_TrayWnd", NULL);
    RECT t, r;
    if (!tb || !IsWindowVisible(tb) || !GetWindowRect(tb, &t)) return;
    if (!IntersectRect(&r, &t, wa)) return;
    if (t.top >= wa->top + (wa->bottom - wa->top) / 2 && (t.right - t.left) >= (wa->right - wa->left) / 2) wa->bottom = t.top;           /* bar on the bottom */
    else if (t.bottom <= wa->top + (wa->bottom - wa->top) / 2 && (t.right - t.left) >= (wa->right - wa->left) / 2) wa->top = t.bottom;  /* top */
    else if (t.left >= wa->left + (wa->right - wa->left) / 2) wa->right = t.left;                                                        /* right */
    else if (t.right <= wa->left + (wa->right - wa->left) / 2) wa->left = t.right;                                                       /* left */
}

static void scpy(WCHAR *d, int cap, const WCHAR *s) { lstrcpynW(d, s ? s : L"", cap); }
static void scat(WCHAR *d, int cap, const WCHAR *s) {
    int l = lstrlenW(d); if (l < cap - 1) lstrcpynW(d + l, s, cap - l);
}
static void wfmt(WCHAR *d, int cap, const WCHAR *f, ...) {
    va_list a; va_start(a, f); _vsnwprintf(d, cap, f, a); va_end(a); d[cap - 1] = 0;
}
static WCHAR *wdup(const WCHAR *s) {
    size_t n = lstrlenW(s) + 1; WCHAR *p = (WCHAR *)malloc(n * sizeof(WCHAR)); memcpy(p, s, n * sizeof(WCHAR)); return p;
}
static int wieq(const WCHAR *a, const WCHAR *b) { return lstrcmpiW(a, b) == 0; }

/* string builder */
typedef struct { WCHAR *s; int n, cap; } SB;
static void sb_addn(SB *b, const WCHAR *s, int n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2 + 256; b->s = (WCHAR *)realloc(b->s, b->cap * sizeof(WCHAR));
    }
    memcpy(b->s + b->n, s, n * sizeof(WCHAR)); b->n += n; b->s[b->n] = 0;
}
static void sb_add(SB *b, const WCHAR *s) { sb_addn(b, s, lstrlenW(s)); }
static void sb_addc(SB *b, WCHAR c) { sb_addn(b, &c, 1); }
static void sb_addf(SB *b, const WCHAR *f, ...) {
    WCHAR t[512]; va_list a; va_start(a, f); _vsnwprintf(t, 512, f, a); va_end(a); t[511] = 0; sb_add(b, t);
}
static void sb_jstr(SB *b, const WCHAR *s) {
    sb_addc(b, '"');
    for (; *s; s++) {
        WCHAR c = *s;
        if (c == '"' || c == '\\') { sb_addc(b, '\\'); sb_addc(b, c); }
        else if (c == '\n') sb_add(b, L"\\n");
        else if (c == '\r') sb_add(b, L"\\r");
        else if (c == '\t') sb_add(b, L"\\t");
        else if (c < 32 || c > 126) { WCHAR t[12]; wfmt(t, 12, L"\\u%04x", (unsigned)c); sb_add(b, t); }
        else sb_addc(b, c);
    }
    sb_addc(b, '"');
}

/* string list */
typedef struct { WCHAR **v; int n, cap; } SL;
static void sl_add(SL *l, const WCHAR *s) {
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->v = (WCHAR **)realloc(l->v, l->cap * sizeof(WCHAR *)); }
    l->v[l->n++] = wdup(s);
}
static int sl_find(const SL *l, const WCHAR *s) {
    for (int i = 0; i < l->n; i++) if (wieq(l->v[i], s)) return i;
    return -1;
}
static void sl_del(SL *l, int i) {
    free(l->v[i]); memmove(l->v + i, l->v + i + 1, (l->n - i - 1) * sizeof(WCHAR *)); l->n--;
}
static void sl_clear(SL *l) { for (int i = 0; i < l->n; i++) free(l->v[i]); l->n = 0; }
static void sl_front(SL *l, const WCHAR *s, int max) {
    int i = sl_find(l, s); if (i >= 0) sl_del(l, i);
    sl_add(l, s); WCHAR *x = l->v[l->n - 1];
    memmove(l->v + 1, l->v, (l->n - 1) * sizeof(WCHAR *)); l->v[0] = x;
    while (l->n > max) sl_del(l, l->n - 1);
}

/* ========================================================================== */
/* logging + Wine detection                                                   */
/* ========================================================================== */
/* ---- portable document / archive engine ---- */
/* ==========================================================================
   d_zip.h - portable archive engine (no Win32): inflate, deflate, zip, tar, gzip, ISO9660
   ========================================================================== */
#ifndef FM_TYPES
#define FM_TYPES
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef unsigned long long u64; typedef unsigned int u32; typedef unsigned char u8; typedef unsigned short u16;
#endif

/* ---- growable byte / char buffer ---- */
typedef struct { char *s; size_t n, cap; } CBuf;
static void cb_reserve(CBuf *b, size_t add) {
    if (b->n + add + 1 > b->cap) { size_t c = b->cap ? b->cap : 256; while (c < b->n + add + 1) c *= 2; b->s = (char *)realloc(b->s, c); b->cap = c; }
}
static void cb_add(CBuf *b, const char *p, size_t n) { cb_reserve(b, n); memcpy(b->s + b->n, p, n); b->n += n; b->s[b->n] = 0; }
static void cb_adds(CBuf *b, const char *s) { cb_add(b, s, strlen(s)); }
static void cb_addc(CBuf *b, char c) { cb_add(b, &c, 1); }
static void cb_utf8(CBuf *b, u32 cp) {
    char t[4]; int n;
    if (cp < 0x80) { t[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { t[0] = (char)(0xC0 | (cp >> 6)); t[1] = (char)(0x80 | (cp & 63)); n = 2; }
    else if (cp < 0x10000) { t[0] = (char)(0xE0 | (cp >> 12)); t[1] = (char)(0x80 | ((cp >> 6) & 63)); t[2] = (char)(0x80 | (cp & 63)); n = 3; }
    else { /* 4-byte */ char q[4]; q[0] = (char)(0xF0 | (cp >> 18)); q[1] = (char)(0x80 | ((cp >> 12) & 63)); q[2] = (char)(0x80 | ((cp >> 6) & 63)); q[3] = (char)(0x80 | (cp & 63)); cb_add(b, q, 4); return; }
    cb_add(b, t, n);
}

/* ---- random-access reader ---- */
typedef struct Rd { int (*read)(struct Rd *, u64 off, void *buf, size_t n); u64 size; void *ctx; } Rd;
typedef struct { const u8 *p; } MemCtx;
static int mem_read(Rd *r, u64 off, void *buf, size_t n) {
    if (off + n > r->size) return -1; memcpy(buf, ((MemCtx *)r->ctx)->p + off, n); return 0;
}
static void rd_mem(Rd *r, MemCtx *m, const void *p, size_t n) { m->p = (const u8 *)p; r->read = mem_read; r->size = n; r->ctx = m; }
typedef struct { int (*write)(void *, const void *, size_t); void *ctx; } Sink;

/* ---- CRC32 ---- */
static u32 g_crc_t[256]; static int g_crc_init;
static u32 crc32_upd(u32 c, const u8 *p, size_t n) {
    if (!g_crc_init) { for (u32 i = 0; i < 256; i++) { u32 x = i; for (int k = 0; k < 8; k++) x = (x & 1) ? 0xEDB88320u ^ (x >> 1) : x >> 1; g_crc_t[i] = x; } g_crc_init = 1; }
    c = ~c; while (n--) c = g_crc_t[(c ^ *p++) & 255] ^ (c >> 8); return ~c;
}

/* ==========================================================================
   INFLATE (puff-style)
   ========================================================================== */
#define INF_MAXBITS 15
typedef struct { short count[INF_MAXBITS + 1]; short symbol[288]; } InfHuff;
typedef struct { const u8 *in; size_t inlen, incnt; u32 bitbuf; int bitcnt; u8 *out; size_t outcap, outn, limit;
    int stream; Rd *rd; u64 rpos, rend; u8 *ib; Sink sk; size_t fl; u32 crc; u64 total; int (*tick)(void *, size_t); void *tctx; int werr; } Inf;   /* stream mode: input read in 64 KB pieces, output flushed to a sink (any file size) */
static int inf_refill(Inf *s) {
    if (!s->stream || s->rpos >= s->rend) return 1; u64 c = s->rend - s->rpos; if (c > 65536) c = 65536;
    if (s->rd->read(s->rd, s->rpos, s->ib, (size_t)c)) return 1; s->rpos += c; s->in = s->ib; s->inlen = (size_t)c; s->incnt = 0; return 0;
}
static int inf_flush(Inf *s) {
    size_t n = s->outn - s->fl;
    if (n) { s->crc = crc32_upd(s->crc, s->out + s->fl, n); s->total += n; if (s->sk.write(s->sk.ctx, s->out + s->fl, n)) { s->werr = 1; return -1; } if (s->tick && s->tick(s->tctx, n)) { s->werr = 2; return -1; } }
    if (s->outn >= 32768) { memmove(s->out, s->out + s->outn - 32768, 32768); s->outn = 32768; } s->fl = s->outn; return 0;
}
static int inf_bits(Inf *s, int need) {
    u32 val = s->bitbuf;
    while (s->bitcnt < need) { if (s->incnt >= s->inlen && inf_refill(s)) return -1; val |= (u32)s->in[s->incnt++] << s->bitcnt; s->bitcnt += 8; }
    s->bitbuf = val >> need; s->bitcnt -= need; return (int)(val & ((1u << need) - 1));
}
static int inf_put(Inf *s, u8 c) {
    if (s->outn >= s->outcap && s->stream) { if (inf_flush(s)) return -1; }
    else if (s->outn >= s->outcap) { if (s->outcap >= s->limit) return -1; size_t nc = s->outcap ? s->outcap * 2 : 65536; if (nc > s->limit) nc = s->limit; u8 *t = (u8 *)realloc(s->out, nc); if (!t) return -1; s->out = t; s->outcap = nc; }
    s->out[s->outn++] = c; return 0;
}
static int inf_decode(Inf *s, const InfHuff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= INF_MAXBITS; len++) {
        int b = inf_bits(s, 1); if (b < 0) return -1;
        code |= b; int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count; first += count; first <<= 1; code <<= 1;
    }
    return -2;
}
static int inf_build(InfHuff *h, const short *length, int n) {
    short offs[INF_MAXBITS + 1]; memset(h->count, 0, sizeof h->count);
    for (int s = 0; s < n; s++) h->count[length[s]]++;
    if (h->count[0] == n) return 0;
    int left = 1; for (int len = 1; len <= INF_MAXBITS; len++) { left <<= 1; left -= h->count[len]; if (left < 0) return left; }
    offs[1] = 0; for (int len = 1; len < INF_MAXBITS; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int s = 0; s < n; s++) if (length[s]) h->symbol[offs[length[s]]++] = (short)s;
    return left;
}
static int inf_codes(Inf *s, const InfHuff *lc, const InfHuff *dc) {
    static const short lens[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const short lext[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const short dists[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const short dext[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    int sym;
    do {
        sym = inf_decode(s, lc); if (sym < 0) return 1;
        if (sym < 256) { if (inf_put(s, (u8)sym)) return 2; }
        else if (sym > 256) {
            sym -= 257; if (sym >= 29) return 3;
            int len = lens[sym]; int b = inf_bits(s, lext[sym]); if (b < 0) return 1; len += b;
            sym = inf_decode(s, dc); if (sym < 0 || sym >= 30) return 3;
            u32 dist = dists[sym]; b = inf_bits(s, dext[sym]); if (b < 0) return 1; dist += b;
            if (dist > s->outn) return 4;
            while (len--) { if (inf_put(s, s->out[s->outn - dist])) return 2; }
        }
    } while (sym != 256);
    return 0;
}
static int inf_fixed(Inf *s) {
    static InfHuff lc, dc; static int built;
    if (!built) {
        short l[288]; int i; for (i = 0; i < 144; i++) l[i] = 8; for (; i < 256; i++) l[i] = 9; for (; i < 280; i++) l[i] = 7; for (; i < 288; i++) l[i] = 8;
        inf_build(&lc, l, 288); for (i = 0; i < 30; i++) l[i] = 5; inf_build(&dc, l, 30); built = 1;
    }
    return inf_codes(s, &lc, &dc);
}
static int inf_dynamic(Inf *s) {
    static const short order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    short lengths[320]; InfHuff lc, dc;
    int nlen = inf_bits(s, 5), ndist = inf_bits(s, 5), ncode = inf_bits(s, 4); if (ncode < 0) return 1;
    nlen += 257; ndist += 1; ncode += 4; if (nlen > 286 || ndist > 30) return 3;
    int idx; for (idx = 0; idx < ncode; idx++) { int b = inf_bits(s, 3); if (b < 0) return 1; lengths[order[idx]] = (short)b; }
    for (; idx < 19; idx++) lengths[order[idx]] = 0;
    if (inf_build(&lc, lengths, 19) != 0) return 5;
    idx = 0;
    while (idx < nlen + ndist) {
        int sym = inf_decode(s, &lc); if (sym < 0) return 1;
        if (sym < 16) lengths[idx++] = (short)sym;
        else {
            int len = 0, rep;
            if (sym == 16) { if (idx == 0) return 6; len = lengths[idx - 1]; rep = 3 + inf_bits(s, 2); }
            else if (sym == 17) rep = 3 + inf_bits(s, 3); else rep = 11 + inf_bits(s, 7);
            if (idx + rep > nlen + ndist) return 6; while (rep--) lengths[idx++] = (short)len;
        }
    }
    if (lengths[256] == 0) return 9;
    int e = inf_build(&lc, lengths, nlen); if (e < 0 || (e > 0 && nlen - lc.count[0] != 1)) return 7;
    e = inf_build(&dc, lengths + nlen, ndist); if (e < 0 || (e > 0 && ndist - dc.count[0] != 1)) return 8;
    return inf_codes(s, &lc, &dc);
}
/* raw deflate -> malloc'd buffer. limit = max output size. returns 0 on success */
static int inflate_raw(const u8 *in, size_t inlen, u8 **out, size_t *outn, size_t hint, size_t limit) {
    Inf s; memset(&s, 0, sizeof s); s.in = in; s.inlen = inlen; s.limit = limit ? limit : (size_t)0x7FFFFFFF;
    if (hint) { if (hint > s.limit) hint = s.limit; s.out = (u8 *)malloc(hint ? hint : 1); s.outcap = hint; }
    int last, err = 0;
    do {
        last = inf_bits(&s, 1); int type = inf_bits(&s, 2); if (last < 0 || type < 0) { err = 1; break; }
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.incnt + 4 > s.inlen) { err = 2; break; }
            unsigned len = s.in[s.incnt] | (s.in[s.incnt + 1] << 8), nlen = s.in[s.incnt + 2] | (s.in[s.incnt + 3] << 8); s.incnt += 4;
            if (len != (~nlen & 0xFFFF)) { err = 3; break; }
            if (s.incnt + len > s.inlen) { err = 2; break; }
            for (unsigned i = 0; i < len; i++) if (inf_put(&s, s.in[s.incnt++])) { err = 4; break; }
        } else if (type == 1) err = inf_fixed(&s); else if (type == 2) err = inf_dynamic(&s); else err = -1;
    } while (!last && !err);
    if (err) { free(s.out); *out = NULL; *outn = 0; return err; }
    *out = s.out; *outn = s.outn; return 0;
}
/* raw deflate from a reader (offset/length) straight into a sink - constant memory, any size. 0 = ok, -4 write error, -6 cancelled by tick() */
static int inflate_stream(Rd *rd, u64 off, u64 clen, Sink sk, int (*tick)(void *, size_t), void *tctx, u32 *crc, u64 *total) {
    Inf s; memset(&s, 0, sizeof s); s.stream = 1; s.rd = rd; s.rpos = off; s.rend = off + clen; s.ib = (u8 *)malloc(65536); s.out = (u8 *)malloc(1 << 17); s.outcap = 1 << 17; s.limit = (size_t)-1; s.sk = sk; s.tick = tick; s.tctx = tctx;
    if (!s.ib || !s.out) { free(s.ib); free(s.out); return 9; }
    int last, err = 0;
    do {
        last = inf_bits(&s, 1); int type = inf_bits(&s, 2); if (last < 0 || type < 0) { err = 1; break; }
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0; int b0 = inf_bits(&s, 8), b1 = inf_bits(&s, 8), b2 = inf_bits(&s, 8), b3 = inf_bits(&s, 8); if ((b0 | b1 | b2 | b3) < 0) { err = 2; break; }
            unsigned len = b0 | (b1 << 8), nlen = b2 | (b3 << 8); if (len != (~nlen & 0xFFFF)) { err = 3; break; }
            for (unsigned i = 0; i < len; i++) { int b = inf_bits(&s, 8); if (b < 0) { err = 2; break; } if (inf_put(&s, (u8)b)) { err = 4; break; } }
        } else if (type == 1) err = inf_fixed(&s); else if (type == 2) err = inf_dynamic(&s); else err = -1;
    } while (!last && !err);
    if (!err && inf_flush(&s)) err = 4;
    if (s.werr == 2) err = -6; else if (s.werr == 1) err = -4;
    if (crc) *crc = s.crc; if (total) *total = s.total; free(s.ib); free(s.out); return err;
}
static int inflate_zlib(const u8 *in, size_t n, u8 **out, size_t *outn, size_t limit) {
    if (n < 2) return 1; return inflate_raw(in + 2, n - 2, out, outn, n * 4, limit);
}

/* ==========================================================================
   DEFLATE (LZ77 + fixed Huffman, block-wise so it can stream)
   ========================================================================== */
typedef struct { u8 *buf; size_t n, cap; u32 acc; int nb; } BW;
static void bw_put(BW *w, u32 v, int nbits) {
    w->acc |= v << w->nb; w->nb += nbits;
    while (w->nb >= 8) { if (w->n >= w->cap) { w->cap = w->cap ? w->cap * 2 : 65536; w->buf = (u8 *)realloc(w->buf, w->cap); } w->buf[w->n++] = (u8)w->acc; w->acc >>= 8; w->nb -= 8; }
}
static void bw_flush(BW *w) { if (w->nb > 0) bw_put(w, 0, 8 - w->nb); }
static u32 bit_rev(u32 v, int n) { u32 r = 0; while (n--) { r = (r << 1) | (v & 1); v >>= 1; } return r; }
static void bw_lit(BW *w, int sym) {
    if (sym < 144) bw_put(w, bit_rev(0x30 + sym, 8), 8);
    else if (sym < 256) bw_put(w, bit_rev(0x190 + sym - 144, 9), 9);
    else if (sym < 280) bw_put(w, bit_rev(sym - 256, 7), 7);
    else bw_put(w, bit_rev(0xC0 + sym - 280, 8), 8);
}
static const short DF_LEN[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const short DF_LEXT[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const short DF_DIST[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const short DF_DEXT[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
static void bw_match(BW *w, int len, int dist) {
    int i = 28; while (DF_LEN[i] > len) i--;
    bw_lit(w, 257 + i); if (DF_LEXT[i]) bw_put(w, len - DF_LEN[i], DF_LEXT[i]);
    int d = 29; while (DF_DIST[d] > dist) d--;
    bw_put(w, bit_rev(d, 5), 5); if (DF_DEXT[d]) bw_put(w, dist - DF_DIST[d], DF_DEXT[d]);
}
/* compress one block (data[0..n)), matches stay inside the block. final: set BFINAL */
static void deflate_block(BW *w, const u8 *d, size_t n, int final) {
    enum { HB = 15, HS = 1 << HB };
    int *head = (int *)malloc(HS * sizeof(int)); int *prev = (int *)malloc((n ? n : 1) * sizeof(int));
    for (int i = 0; i < HS; i++) head[i] = -1;
    bw_put(w, final ? 1 : 0, 1); bw_put(w, 1, 2);
    size_t i = 0;
    while (i < n) {
        int bl = 0, bd = 0;
        if (i + 3 <= n) {
            u32 h = ((d[i] << 10) ^ (d[i + 1] << 5) ^ d[i + 2]) & (HS - 1);
            int c = head[h], chain = 0;
            while (c >= 0 && chain++ < 24) {
                size_t dist = i - c; if (dist > 32768) break;
                int l = 0; while (i + l < n && l < 258 && d[c + l] == d[i + l]) l++;
                if (l > bl) { bl = l; bd = (int)dist; if (l == 258) break; }
                c = prev[c];
            }
            prev[i] = head[h]; head[h] = (int)i;
        }
        if (bl >= 3) {
            bw_match(w, bl, bd);
            for (int k = 1; k < bl; k++) { size_t p = i + k; if (p + 3 <= n) { u32 h = ((d[p] << 10) ^ (d[p + 1] << 5) ^ d[p + 2]) & (HS - 1); prev[p] = head[h]; head[h] = (int)p; } }
            i += bl;
        } else { bw_lit(w, d[i]); i++; }
    }
    bw_lit(w, 256);
    free(head); free(prev);
}

/* ---- maximum compression: LZ77 with lazy matching + dynamic Huffman (matches may reach back into the previous 32 KiB) ---- */
typedef struct { u16 dist, ll; } DfTok;
static void df_lengths(const u32 *freq, int n, int limit, u8 *len) {   /* Huffman code lengths <= limit */
    u32 f[320]; int nz = 0, last = -1; for (int i = 0; i < n; i++) { f[i] = freq[i]; if (f[i]) { nz++; last = i; } }
    memset(len, 0, n); if (nz == 0) return;
    if (nz == 1) { f[last == 0 ? 1 : 0] = 1; nz = 2; }          /* keep the tree complete: add a dummy symbol */
    for (;;) {
        int idx[320], m = 0; for (int i = 0; i < n; i++) if (f[i]) idx[m++] = i;
        /* simple O(n^2) Huffman using node arrays */
        u64 w[640]; int par[640]; int alive[640], na = 0; int tot = m;
        for (int i = 0; i < m; i++) { w[i] = f[idx[i]]; par[i] = -1; alive[na++] = i; }
        while (na > 1) { int a = 0, b = 1; if (w[alive[b]] < w[alive[a]]) { int t = a; a = b; b = t; }
            for (int k = 2; k < na; k++) { if (w[alive[k]] < w[alive[a]]) { b = a; a = k; } else if (w[alive[k]] < w[alive[b]]) b = k; }
            int na_ = alive[a], nb_ = alive[b]; w[tot] = w[na_] + w[nb_]; par[tot] = -1; par[na_] = tot; par[nb_] = tot;
            int lo = a < b ? a : b, hi = a < b ? b : a; alive[lo] = tot; alive[hi] = alive[na - 1]; na--; tot++; }
        int maxl = 0; u8 tmp[320]; memset(tmp, 0, sizeof tmp);
        for (int i = 0; i < m; i++) { int d = 0, c = i; while (par[c] >= 0) { c = par[c]; d++; } if (d == 0) d = 1; tmp[idx[i]] = (u8)d; if (d > maxl) maxl = d; }
        if (maxl <= limit) { memcpy(len, tmp, n); return; }
        for (int i = 0; i < n; i++) if (f[i]) f[i] = ((f[i] + 1) >> 1) | 1;   /* flatten the distribution and try again */
    }
}
static void df_codes(const u8 *len, int n, u16 *code) {   /* canonical codes, bit-reversed for output */
    int bl_count[16] = { 0 }, next[16]; for (int i = 0; i < n; i++) bl_count[len[i]]++; bl_count[0] = 0; int c = 0; for (int b = 1; b < 16; b++) { c = (c + bl_count[b - 1]) << 1; next[b] = c; }
    for (int i = 0; i < n; i++) if (len[i]) code[i] = (u16)bit_rev(next[len[i]]++, len[i]); else code[i] = 0;
}
static void df_stored(BW *w, const u8 *d, size_t n, int final) {
    size_t off = 0; do { size_t k = n - off; if (k > 65535) k = 65535; int fin = final && off + k >= n; bw_put(w, fin ? 1 : 0, 1); bw_put(w, 0, 2); bw_flush(w); bw_put(w, (u32)k, 16); bw_put(w, (u32)(~k) & 0xFFFF, 16); for (size_t i = 0; i < k; i++) bw_put(w, d[off + i], 8); off += k; } while (off < n);
}
/* compress d[start .. start+n); d[0..start) is the preceding data (window) */
static void deflate_max(BW *w, const u8 *d, size_t start, size_t n, int final) {
    enum { HB = 16, HS = 1 << HB, MAXCH = 1500 }; size_t tot = start + n;
    if (n == 0) { bw_put(w, final ? 1 : 0, 1); bw_put(w, 1, 2); bw_lit(w, 256); return; }
    if (n < 96) { deflate_block(w, d + start, n, final); return; }   /* tiny: fixed Huffman is smaller */
    int *head = (int *)malloc(HS * sizeof(int)); int *prev = (int *)malloc(tot * sizeof(int)); DfTok *tk = (DfTok *)malloc((n + 1) * sizeof(DfTok)); size_t nt = 0;
    if (!head || !prev || !tk) { free(head); free(prev); free(tk); df_stored(w, d + start, n, final); return; }
    for (int i = 0; i < HS; i++) head[i] = -1;
#define DF_H(p) ((((u32)d[p] << 11) ^ ((u32)d[(p) + 1] << 5) ^ d[(p) + 2] ^ ((u32)d[(p) + 2] << 13)) & (HS - 1))
    for (size_t p = 0; p + 3 <= start; p++) { u32 h = DF_H(p); prev[p] = head[h]; head[h] = (int)p; }
    size_t i = start; int pend_len = 0, pend_dist = 0;      /* lazy matching: a match found at i-1 waits to see if i has a longer one */
    #define DF_FIND(pos, BL, BD) { BL = 0; BD = 0; if ((pos) + 3 <= tot) { u32 h_ = DF_H(pos); int c_ = head[h_], ch_ = 0; size_t maxl_ = tot - (pos) < 258 ? tot - (pos) : 258; \
        while (c_ >= 0 && ch_++ < MAXCH) { size_t dd_ = (pos) - c_; if (dd_ > 32768) break; if (d[c_ + BL] == d[(pos) + BL] || BL == 0) { size_t l_ = 0; while (l_ < maxl_ && d[c_ + l_] == d[(pos) + l_]) l_++; if ((int)l_ > BL) { BL = (int)l_; BD = (int)dd_; if (l_ >= maxl_) break; } } c_ = prev[c_]; } } }
    while (i < tot) {
        int bl, bd; DF_FIND(i, bl, bd); if (bl < 3) bl = 0; if (bl == 3 && bd > 4096) bl = 0;
        if (i + 3 <= tot) { u32 h = DF_H(i); prev[i] = head[h]; head[h] = (int)i; }
        if (pend_len) {
            if (bl > pend_len) { tk[nt].dist = 0; tk[nt].ll = d[i - 1]; nt++; pend_len = bl; pend_dist = bd; i++; continue; }   /* better match one byte later: emit the literal */
            tk[nt].dist = (u16)pend_dist; tk[nt].ll = (u16)pend_len; nt++;
            for (size_t k = 2; k + 1 <= (size_t)pend_len; k++) { size_t p = i - 1 + k; if (p + 3 <= tot) { u32 h = DF_H(p); prev[p] = head[h]; head[h] = (int)p; } }
            i = i - 1 + pend_len; pend_len = 0; continue;
        }
        if (bl) { pend_len = bl; pend_dist = bd; i++; }
        else { tk[nt].dist = 0; tk[nt].ll = d[i]; nt++; i++; }
    }
    if (pend_len) { tk[nt].dist = (u16)pend_dist; tk[nt].ll = (u16)pend_len; nt++; }
    free(head); free(prev);
    /* frequencies */
    u32 fl[286] = { 0 }, fd[30] = { 0 }; static const u8 dummy = 0; (void)dummy;
    for (size_t k = 0; k < nt; k++) { if (!tk[k].dist) fl[tk[k].ll]++; else { int li = 28; while (DF_LEN[li] > tk[k].ll) li--; fl[257 + li]++; int di = 29; while (DF_DIST[di] > tk[k].dist) di--; fd[di]++; } } fl[256]++;
    u8 ll[286], dl[30]; u16 lc[286], dc[30]; df_lengths(fl, 286, 15, ll); df_lengths(fd, 30, 15, dl);
    { int anyd = 0; for (int k = 0; k < 30; k++) if (dl[k]) anyd = 1; if (!anyd) { dl[0] = 1; dl[1] = 1; } }
    df_codes(ll, 286, lc); df_codes(dl, 30, dc);
    int hlit = 286; while (hlit > 257 && !ll[hlit - 1]) hlit--; int hdist = 30; while (hdist > 1 && !dl[hdist - 1]) hdist--;
    u8 all[320]; memcpy(all, ll, hlit); memcpy(all + hlit, dl, hdist); int na = hlit + hdist;
    u8 rs[400], rx[400]; int nr = 0; u32 fc[19] = { 0 };
    for (int k = 0; k < na;) { int v = all[k], run = 1; while (k + run < na && all[k + run] == v) run++;
        if (v == 0 && run >= 3) { int r = run > 138 ? 138 : run; if (r >= 11) { rs[nr] = 18; rx[nr++] = (u8)(r - 11); fc[18]++; } else { rs[nr] = 17; rx[nr++] = (u8)(r - 3); fc[17]++; } k += r; }
        else if (v != 0 && run >= 4) { rs[nr] = (u8)v; rx[nr++] = 0; fc[v]++; int r = run - 1; k++; while (r >= 3) { int q = r > 6 ? 6 : r; rs[nr] = 16; rx[nr++] = (u8)(q - 3); fc[16]++; r -= q; k += q; } while (r > 0) { rs[nr] = (u8)v; rx[nr++] = 0; fc[v]++; r--; k++; } }
        else { rs[nr] = (u8)v; rx[nr++] = 0; fc[v]++; k++; } }
    u8 cl[19]; u16 cc[19]; df_lengths(fc, 19, 7, cl); df_codes(cl, 19, cc);
    static const u8 ORD[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 }; int hclen = 19; while (hclen > 4 && !cl[ORD[hclen - 1]]) hclen--;
    u64 bits = 14 + 3 * hclen; for (int k = 0; k < nr; k++) bits += cl[rs[k]] + (rs[k] == 16 ? 2 : rs[k] == 17 ? 3 : rs[k] == 18 ? 7 : 0);
    for (int k = 0; k < 286; k++) bits += (u64)fl[k] * ll[k]; for (int k = 257; k < 286; k++) bits += (u64)fl[k] * DF_LEXT[k - 257]; for (int k = 0; k < 30; k++) bits += (u64)fd[k] * (dl[k] + DF_DEXT[k]);
    if (bits / 8 > n + n / 100 + 16) { free(tk); df_stored(w, d + start, n, final); return; }   /* incompressible: store */
    bw_put(w, final ? 1 : 0, 1); bw_put(w, 2, 2); bw_put(w, hlit - 257, 5); bw_put(w, hdist - 1, 5); bw_put(w, hclen - 4, 4);
    for (int k = 0; k < hclen; k++) bw_put(w, cl[ORD[k]], 3);
    for (int k = 0; k < nr; k++) { bw_put(w, cc[rs[k]], cl[rs[k]]); if (rs[k] == 16) bw_put(w, rx[k], 2); else if (rs[k] == 17) bw_put(w, rx[k], 3); else if (rs[k] == 18) bw_put(w, rx[k], 7); }
    for (size_t k = 0; k < nt; k++) {
        if (!tk[k].dist) bw_put(w, lc[tk[k].ll], ll[tk[k].ll]);
        else { int li = 28; while (DF_LEN[li] > tk[k].ll) li--; bw_put(w, lc[257 + li], ll[257 + li]); if (DF_LEXT[li]) bw_put(w, tk[k].ll - DF_LEN[li], DF_LEXT[li]);
            int di = 29; while (DF_DIST[di] > tk[k].dist) di--; bw_put(w, dc[di], dl[di]); if (DF_DEXT[di]) bw_put(w, tk[k].dist - DF_DIST[di], DF_DEXT[di]); }
    }
    bw_put(w, lc[256], ll[256]); free(tk);
}

/* ==========================================================================
   ZIP reader
   ========================================================================== */
typedef struct { char *name; u64 size, csize, off; u32 crc; int method, isdir; u32 dostime; } AEnt;
typedef struct { AEnt *e; int n; int kind; Rd *rd; u64 dataoff_iso; } FArc;
enum { ARC_NONE, ARC_ZIP, ARC_TAR, ARC_TGZ, ARC_GZ, ARC_ISO, ARC_EXT /* needs 7z */ };
static void arc_free(FArc *a) { for (int i = 0; i < a->n; i++) free(a->e[i].name); free(a->e); memset(a, 0, sizeof *a); }
static AEnt *arc_push(FArc *a, int *cap, const char *name, size_t nl) {
    if (a->n >= *cap) { *cap = *cap ? *cap * 2 : 256; a->e = (AEnt *)realloc(a->e, *cap * sizeof(AEnt)); }
    AEnt *e = &a->e[a->n++]; memset(e, 0, sizeof *e); e->name = (char *)malloc(nl + 1); memcpy(e->name, name, nl); e->name[nl] = 0;
    for (size_t i = 0; i < nl; i++) if (e->name[i] == '\\') e->name[i] = '/';
    return e;
}
static u32 rd16(const u8 *p) { return p[0] | (p[1] << 8); }
static u32 rd32(const u8 *p) { return p[0] | (p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u64 rd64(const u8 *p) { return rd32(p) | ((u64)rd32(p + 4) << 32); }
static int zip_open(FArc *a, Rd *rd) {
    memset(a, 0, sizeof *a); a->rd = rd; a->kind = ARC_ZIP;
    if (rd->size < 22) return -1;
    size_t tail = rd->size < 70000 ? (size_t)rd->size : 70000; u8 *t = (u8 *)malloc(tail);
    if (rd->read(rd, rd->size - tail, t, tail)) { free(t); return -1; }
    long eo = -1; for (long i = (long)tail - 22; i >= 0; i--) if (rd32(t + i) == 0x06054b50) { eo = i; break; }
    if (eo < 0) { free(t); return -2; }
    u64 total = rd16(t + eo + 10), cdsize = rd32(t + eo + 12), cdoff = rd32(t + eo + 16);
    if (total == 0xFFFF || cdoff == 0xFFFFFFFFu || cdsize == 0xFFFFFFFFu) {
        if (eo >= 20 && rd32(t + eo - 20) == 0x07064b50) {
            u64 o64 = rd64(t + eo - 12); u8 b[56];
            if (!rd->read(rd, o64, b, 56) && rd32(b) == 0x06064b50) { total = rd64(b + 32); cdsize = rd64(b + 40); cdoff = rd64(b + 48); }
        }
    }
    free(t);
    if (cdsize > ((u64)1 << 29) || cdoff + cdsize > rd->size) return -3;
    u8 *cd = (u8 *)malloc((size_t)cdsize + 1); if (rd->read(rd, cdoff, cd, (size_t)cdsize)) { free(cd); return -4; }
    int cap = 0; size_t p = 0;
    while (p + 46 <= cdsize && rd32(cd + p) == 0x02014b50) {
        u32 flags = rd16(cd + p + 8), method = rd16(cd + p + 10), tm = rd32(cd + p + 12), crc = rd32(cd + p + 16);
        u64 cs = rd32(cd + p + 20), us = rd32(cd + p + 24); u32 nl = rd16(cd + p + 28), el = rd16(cd + p + 30), cl = rd16(cd + p + 32);
        u64 lo = rd32(cd + p + 42); if (p + 46 + nl + el + cl > cdsize) break;
        const u8 *ex = cd + p + 46 + nl; size_t ep = 0;
        while (ep + 4 <= el) { u32 id = rd16(ex + ep), sz = rd16(ex + ep + 2); if (id == 1) { size_t q = ep + 4; if (us == 0xFFFFFFFFu && q + 8 <= el) { us = rd64(ex + q); q += 8; } if (cs == 0xFFFFFFFFu && q + 8 <= el) { cs = rd64(ex + q); q += 8; } if (lo == 0xFFFFFFFFu && q + 8 <= el) { lo = rd64(ex + q); } } ep += 4 + sz; }
        AEnt *e = arc_push(a, &cap, (const char *)cd + p + 46, nl);
        e->size = us; e->csize = cs; e->off = lo; e->crc = crc; e->method = (int)method; e->dostime = tm;
        e->isdir = nl && (cd[p + 46 + nl - 1] == '/' || cd[p + 46 + nl - 1] == '\\'); (void)flags;
        p += 46 + nl + el + cl; if (a->n > 200000) break;
    }
    free(cd); return 0;
}
/* data offset of an entry (reads the local header) */
static int zip_data_off(FArc *a, AEnt *e, u64 *off) {
    u8 h[30]; if (a->rd->read(a->rd, e->off, h, 30) || rd32(h) != 0x04034b50) return -1;
    *off = e->off + 30 + rd16(h + 26) + rd16(h + 28); return 0;
}
/* extract one entry into a malloc'd buffer (cap bytes) */
static int zip_read_entry(FArc *a, int idx, u8 **out, size_t *outn, size_t cap) {
    AEnt *e = &a->e[idx]; *out = NULL; *outn = 0; u64 off;
    if (e->isdir) return 0;
    if (e->size > cap || e->csize > cap) return -10;
    if (zip_data_off(a, e, &off)) return -1;
    u8 *c = (u8 *)malloc((size_t)e->csize + 1); if (a->rd->read(a->rd, off, c, (size_t)e->csize)) { free(c); return -2; }
    if (e->method == 0) { *out = c; *outn = (size_t)e->csize; return 0; }
    if (e->method != 8) { free(c); return -3; }
    int r = inflate_raw(c, (size_t)e->csize, out, outn, (size_t)e->size, cap); free(c); return r;
}
/* copy n bytes from a reader to a sink in 256 KB pieces; crc updated. 0 ok, -2 read error, -4 write error, -6 cancelled */
static int rd_pump(Rd *rd, u64 off, u64 n, Sink sk, int (*tick)(void *, size_t), void *tctx, u32 *crc) {
    u8 *buf = (u8 *)malloc(1 << 18); if (!buf) return -2; int r = 0;
    while (n) { size_t c = n > (1u << 18) ? (1u << 18) : (size_t)n; if (rd->read(rd, off, buf, c)) { r = -2; break; } if (crc) *crc = crc32_upd(*crc, buf, c); if (sk.write(sk.ctx, buf, c)) { r = -4; break; } off += c; n -= c; if (tick && tick(tctx, c)) { r = -6; break; } }
    free(buf); return r;
}
/* one zip entry -> sink, any size. -3 = unsupported method, -5 = CRC mismatch */
static int zip_stream_entry(FArc *a, int idx, Sink sk, int (*tick)(void *, size_t), void *tctx) {
    AEnt *e = &a->e[idx]; u64 off; if (e->isdir) return 0; if (zip_data_off(a, e, &off)) return -1; u32 crc = 0; u64 tot = 0; int r;
    if (e->method == 0) r = rd_pump(a->rd, off, e->csize, sk, tick, tctx, &crc);
    else if (e->method == 8) r = inflate_stream(a->rd, off, e->csize, sk, tick, tctx, &crc, &tot); else return -3;
    if (!r && e->crc && crc != e->crc) r = -5; return r;
}
static int zip_find(FArc *a, const char *name) {
    for (int i = 0; i < a->n; i++) if (!strcmp(a->e[i].name, name)) return i;
    for (int i = 0; i < a->n; i++) {   /* case-insensitive fallback */
        const char *x = a->e[i].name, *y = name; while (*x && *y && ((*x | 32) == (*y | 32))) { x++; y++; } if (!*x && !*y) return i; }
    return -1;
}
/* ---- gzip wrapper ---- */
static int gzip_unpack(const u8 *in, size_t n, u8 **out, size_t *outn, size_t limit) {
    if (n < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) return -1;
    int fl = in[3]; size_t p = 10;
    if (fl & 4) { if (p + 2 > n) return -1; p += 2 + rd16(in + p); }
    if (fl & 8) { while (p < n && in[p]) p++; p++; }
    if (fl & 16) { while (p < n && in[p]) p++; p++; }
    if (fl & 2) p += 2;
    if (p >= n) return -1;
    size_t hint = n >= 4 ? rd32(in + n - 4) : 0; if (hint > limit) hint = 0;
    return inflate_raw(in + p, n - p - 8 > n ? 0 : n - p - 8, out, outn, hint, limit);
}

/* ==========================================================================
   TAR (in a memory buffer, possibly decompressed from gzip)
   ========================================================================== */
static u64 tar_oct(const u8 *p, int n) {
    u64 v = 0; if (p[0] & 0x80) { for (int i = 1; i < n; i++) v = (v << 8) | p[i]; return v; }
    for (int i = 0; i < n && p[i]; i++) if (p[i] >= '0' && p[i] <= '7') v = v * 8 + (p[i] - '0'); return v;
}
/* start of the deflate data of a .gz read through a reader; data length = size - off - 8 */
static int gzip_hdr_rd(Rd *rd, u64 *off) {
    u8 h[10]; if (rd->size < 18 || rd->read(rd, 0, h, 10) || h[0] != 0x1f || h[1] != 0x8b || h[2] != 8) return -1; u64 p = 10;
    if (h[3] & 4) { u8 x[2]; if (rd->read(rd, p, x, 2)) return -1; p += 2 + rd16(x); }
    for (int f = 8; f <= 16; f <<= 1) if (h[3] & f) { int guard = 0; u8 c = 1; while (c && guard++ < 4096 && p < rd->size) { if (rd->read(rd, p, &c, 1)) return -1; p++; } }
    if (h[3] & 2) p += 2; if (p + 8 >= rd->size) return -1; *off = p; return 0;
}
/* entries' off = byte offset of data inside buf */
static int tar_scan(FArc *a, const u8 *buf, size_t n) {
    int cap = 0; size_t p = 0; char longname[1024]; int havelong = 0;
    while (p + 512 <= n) {
        const u8 *h = buf + p; if (!h[0]) break;
        u64 sz = tar_oct(h + 124, 12); int type = h[156]; p += 512;
        char name[512]; size_t nl = 0; if (havelong) { snprintf(name, sizeof name, "%s", longname); havelong = 0; }
        else { char pre[160] = ""; if (!memcmp(h + 257, "ustar", 5) && h[345]) { memcpy(pre, h + 345, 155); pre[155] = 0; } char nm[101]; memcpy(nm, h, 100); nm[100] = 0; snprintf(name, sizeof name, "%s%s%s", pre, pre[0] ? "/" : "", nm); }
        nl = strlen(name);
        if (type == 'L') { size_t c = sz < 1023 ? (size_t)sz : 1023; if (p + c <= n) { memcpy(longname, buf + p, c); longname[c] = 0; havelong = 1; } }
        else if (type == '0' || type == 0 || type == '5' || type == '7') {
            AEnt *e = arc_push(a, &cap, name, nl); e->size = sz; e->csize = sz; e->off = p; e->isdir = (type == '5') || (nl && name[nl - 1] == '/');
        }
        if (p + sz > n && type != 'L') { if (a->n) a->e[a->n - 1].size = a->e[a->n - 1].csize = n > p ? n - p : 0; break; }
        p += (size_t)((sz + 511) & ~(u64)511); if (a->n > 200000) break;
    }
    return 0;
}

/* same as tar_scan but reads headers through a reader (big .tar files are never loaded whole) */
static int tar_scan_rd(FArc *a, Rd *rd) {
    int cap = 0; u64 p = 0; char longname[1024]; int havelong = 0; u8 h[512]; a->rd = rd;
    while (p + 512 <= rd->size) {
        if (rd->read(rd, p, h, 512) || !h[0]) break;
        u64 sz = tar_oct(h + 124, 12); int type = h[156]; p += 512;
        char name[512]; if (havelong) { snprintf(name, sizeof name, "%s", longname); havelong = 0; }
        else { char pre[160] = ""; if (!memcmp(h + 257, "ustar", 5) && h[345]) { memcpy(pre, h + 345, 155); pre[155] = 0; } char nm[101]; memcpy(nm, h, 100); nm[100] = 0; snprintf(name, sizeof name, "%s%s%s", pre, pre[0] ? "/" : "", nm); }
        size_t nl = strlen(name);
        if (type == 'L') { size_t c = sz < 1023 ? (size_t)sz : 1023; if (p + c <= rd->size && !rd->read(rd, p, longname, c)) { longname[c] = 0; havelong = 1; } }
        else if (type == '0' || type == 0 || type == '5' || type == '7') { AEnt *e = arc_push(a, &cap, name, nl); e->size = sz; e->csize = sz; e->off = p; e->isdir = (type == '5') || (nl && name[nl - 1] == '/'); }
        if (p + sz > rd->size && type != 'L') { if (a->n) a->e[a->n - 1].size = a->e[a->n - 1].csize = rd->size > p ? rd->size - p : 0; break; }
        p += (sz + 511) & ~(u64)511; if (a->n > 200000) break;
    }
    return 0;
}

/* ==========================================================================
   ISO9660
   ========================================================================== */
static int iso_walk(FArc *a, int *cap, Rd *rd, u32 lba, u32 len, const char *prefix, int depth) {
    if (depth > 12 || len > (64u << 20)) return 0;
    u8 *d = (u8 *)malloc(len); if (rd->read(rd, (u64)lba * 2048, d, len)) { free(d); return -1; }
    u32 p = 0;
    while (p < len) {
        u32 rl = d[p]; if (!rl) { p = (p / 2048 + 1) * 2048; continue; } if (p + rl > len || rl < 34) break;
        u32 ext = rd32(d + p + 2), sz = rd32(d + p + 10), fl = d[p + 25], nl = d[p + 32]; const u8 *nm = d + p + 33;
        if (!(nl == 1 && (nm[0] == 0 || nm[0] == 1))) {
            char name[256]; u32 k = 0; for (u32 i = 0; i < nl && k < 250; i++) name[k++] = (char)nm[i]; name[k] = 0;
            char *semi = strchr(name, ';'); if (semi) *semi = 0; k = (u32)strlen(name); if (k && name[k - 1] == '.') name[k - 1] = 0;
            char full[1024]; snprintf(full, sizeof full, "%s%s%s", prefix, name, (fl & 2) ? "/" : "");
            AEnt *e = arc_push(a, cap, full, strlen(full)); e->size = e->csize = sz; e->off = (u64)ext * 2048; e->isdir = (fl & 2) ? 1 : 0;
            if ((fl & 2) && a->n < 100000) { char sub[1024]; snprintf(sub, sizeof sub, "%s", full); int idx = a->n - 1; (void)idx; iso_walk(a, cap, rd, ext, sz, sub, depth + 1); }
        }
        p += rl;
    }
    free(d); return 0;
}
static int iso_open(FArc *a, Rd *rd) {
    memset(a, 0, sizeof *a); a->rd = rd; a->kind = ARC_ISO; u8 v[2048];
    if (rd->size < 2048 * 17 || rd->read(rd, 16 * 2048, v, 2048) || memcmp(v + 1, "CD001", 5)) return -1;
    int cap = 0; return iso_walk(a, &cap, rd, rd32(v + 158), rd32(v + 166), "", 0);
}

/* ==========================================================================
   ZIP writer (streaming; deflate blocks of 256 KiB)
   ========================================================================== */
typedef struct { char *name; u32 crc; u64 csize, usize, off; u32 dostime; int isdir; } ZWEnt;
typedef struct {
    Sink out; u64 pos; ZWEnt *e; int n, cap; BW bw; u32 crc; u64 usize, csize, start; int open; u32 dostime; int err;
    u8 *pend; size_t pendn; int level; size_t wlen;   /* level 1 = maximum compression */
} ZW;
#define ZW_BLOCK (256 * 1024)
static void zw_out(ZW *z, const void *p, size_t n) { if (n && !z->err) { if (z->out.write(z->out.ctx, p, n)) z->err = 1; z->pos += n; } }
static void zw_le(u8 *b, u32 v, int n) { for (int i = 0; i < n; i++) b[i] = (u8)(v >> (8 * i)); }
static void zw_init(ZW *z, Sink s) { memset(z, 0, sizeof *z); z->out = s; }
static int zw_begin(ZW *z, const char *name, int isdir, u32 dostime) {
    if (z->n >= z->cap) { z->cap = z->cap ? z->cap * 2 : 128; z->e = (ZWEnt *)realloc(z->e, z->cap * sizeof(ZWEnt)); }
    ZWEnt *e = &z->e[z->n++]; memset(e, 0, sizeof *e); size_t nl = strlen(name); e->name = (char *)malloc(nl + 2); memcpy(e->name, name, nl);
    if (isdir && (!nl || name[nl - 1] != '/')) e->name[nl++] = '/'; e->name[nl] = 0;
    e->off = z->pos; e->dostime = dostime; e->isdir = isdir; nl = strlen(e->name);
    u8 h[30]; memset(h, 0, 30); zw_le(h, 0x04034b50, 4); zw_le(h + 4, 20, 2); zw_le(h + 6, isdir ? 0x0800 : 0x0808, 2); zw_le(h + 8, isdir ? 0 : 8, 2);
    zw_le(h + 10, dostime, 4); zw_le(h + 26, (u32)nl, 2);
    zw_out(z, h, 30); zw_out(z, e->name, nl);
    memset(&z->bw, 0, sizeof z->bw); z->crc = 0; z->usize = z->csize = 0; z->open = !isdir; z->pendn = 0;
    z->wlen = 0; if (!z->pend) z->pend = (u8 *)malloc(ZW_BLOCK + 32768);
    return 0;
}
static void zw_flush_block(ZW *z, int final) {
    size_t before = z->bw.n;
    if (z->level == 1) { deflate_max(&z->bw, z->pend, z->wlen, z->pendn, final); size_t tot = z->wlen + z->pendn, keep = tot < 32768 ? tot : 32768; memmove(z->pend, z->pend + tot - keep, keep); z->wlen = keep; }
    else deflate_block(&z->bw, z->pend, z->pendn, final); z->pendn = 0;
    if (final) bw_flush(&z->bw);
    zw_out(z, z->bw.buf, z->bw.n); z->csize += z->bw.n; z->bw.n = 0; (void)before;
}
static void zw_feed(ZW *z, const u8 *d, size_t n) {
    z->crc = crc32_upd(z->crc, d, n); z->usize += n;
    while (n) { size_t c = ZW_BLOCK - z->pendn; if (c > n) c = n; memcpy(z->pend + z->wlen + z->pendn, d, c); z->pendn += c; d += c; n -= c; if (z->pendn == ZW_BLOCK) zw_flush_block(z, 0); }
}
static void zw_end(ZW *z) {
    ZWEnt *e = &z->e[z->n - 1]; if (!z->open) return;
    zw_flush_block(z, 1);   /* always emits a final block (possibly empty) */
    e->crc = z->crc; e->csize = z->csize; e->usize = z->usize; z->open = 0;
    u8 dd[16]; zw_le(dd, 0x08074b50, 4); zw_le(dd + 4, e->crc, 4); zw_le(dd + 8, (u32)e->csize, 4); zw_le(dd + 12, (u32)e->usize, 4); zw_out(z, dd, 16);
}
static int zw_finish(ZW *z) {
    u64 cdstart = z->pos;
    for (int i = 0; i < z->n; i++) {
        ZWEnt *e = &z->e[i]; size_t nl = strlen(e->name); u8 h[46], x[28]; memset(h, 0, 46); int big = e->csize >= 0xFFFFFFFFull || e->usize >= 0xFFFFFFFFull || e->off >= 0xFFFFFFFFull; int xl = 0;
        if (big) { zw_le(x, 1, 2); xl = 0; if (e->usize >= 0xFFFFFFFFull) { zw_le(x + 4 + xl, (u32)e->usize, 4); zw_le(x + 8 + xl, (u32)(e->usize >> 32), 4); xl += 8; } if (e->csize >= 0xFFFFFFFFull) { zw_le(x + 4 + xl, (u32)e->csize, 4); zw_le(x + 8 + xl, (u32)(e->csize >> 32), 4); xl += 8; } if (e->off >= 0xFFFFFFFFull) { zw_le(x + 4 + xl, (u32)e->off, 4); zw_le(x + 8 + xl, (u32)(e->off >> 32), 4); xl += 8; } zw_le(x + 2, (u32)xl, 2); }
        zw_le(h, 0x02014b50, 4); zw_le(h + 4, big ? 45 : 20, 2); zw_le(h + 6, big ? 45 : 20, 2); zw_le(h + 8, e->isdir ? 0x0800 : 0x0808, 2); zw_le(h + 10, e->isdir ? 0 : 8, 2);
        zw_le(h + 12, e->dostime, 4); zw_le(h + 16, e->crc, 4); zw_le(h + 20, e->csize >= 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)e->csize, 4); zw_le(h + 24, e->usize >= 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)e->usize, 4); zw_le(h + 28, (u32)nl, 2); zw_le(h + 30, big ? (u32)(xl + 4) : 0, 2);
        zw_le(h + 38, e->isdir ? 0x10 : 0, 4); zw_le(h + 42, e->off >= 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)e->off, 4);
        zw_out(z, h, 46); zw_out(z, e->name, nl); if (big) zw_out(z, x, xl + 4);
    }
    u64 cdsize = z->pos - cdstart; int need64 = z->n >= 0xFFFF || cdstart >= 0xFFFFFFFFull || cdsize >= 0xFFFFFFFFull;
    if (need64) { u64 z64pos = z->pos; u8 r[56], l[20]; memset(r, 0, 56); memset(l, 0, 20); zw_le(r, 0x06064b50, 4); zw_le(r + 4, 44, 4); zw_le(r + 12, 45, 2); zw_le(r + 14, 45, 2); zw_le(r + 24, (u32)z->n, 4); zw_le(r + 32, (u32)z->n, 4); zw_le(r + 40, (u32)cdsize, 4); zw_le(r + 44, (u32)(cdsize >> 32), 4); zw_le(r + 48, (u32)cdstart, 4); zw_le(r + 52, (u32)(cdstart >> 32), 4);
        zw_le(l, 0x07064b50, 4); zw_le(l + 8, (u32)z64pos, 4); zw_le(l + 12, (u32)(z64pos >> 32), 4); zw_le(l + 16, 1, 4); zw_out(z, r, 56); zw_out(z, l, 20); }
    u8 t[22]; memset(t, 0, 22); zw_le(t, 0x06054b50, 4); zw_le(t + 8, need64 ? 0xFFFF : (u32)z->n, 2); zw_le(t + 10, need64 ? 0xFFFF : (u32)z->n, 2); zw_le(t + 12, need64 ? 0xFFFFFFFFu : (u32)cdsize, 4); zw_le(t + 16, need64 ? 0xFFFFFFFFu : (u32)cdstart, 4);
    zw_out(z, t, 22);
    for (int i = 0; i < z->n; i++) free(z->e[i].name); free(z->e); free(z->pend); free(z->bw.buf);
    int er = z->err; memset(z, 0, sizeof *z); return er;
}

/* ==========================================================================
   d_xml.h - tiny XML pull parser + docx / xlsx / pptx text models
   ========================================================================== */

/* ---- document model shared by every format ---- */
enum { B_PARA, B_H1, B_H2, B_H3, B_LIST, B_ROW, B_CELL, B_SHAPE, B_ABS, B_PAGEBREAK, B_TITLE, B_IMG };
typedef struct { int kind, row, col, bold; double x, y, w, h, size; char *text; u8 *img; size_t ilen; u32 fill, line; int hasfill, hasline, geom; double lw; } DBlock;
typedef struct { DBlock *b; int n, cap; char title[160]; double pw, ph; int ncols; u32 bg; int hasbg; } DPage;
enum { DOC_NONE, DOC_FLOW, DOC_SHEETS, DOC_SLIDES, DOC_PDF };
typedef struct { int kind; DPage *pg; int npg, cap; char err[160]; } Doc;
static DPage *doc_newpage(Doc *d, const char *title) {
    if (d->npg >= d->cap) { d->cap = d->cap ? d->cap * 2 : 8; d->pg = (DPage *)realloc(d->pg, d->cap * sizeof(DPage)); }
    DPage *p = &d->pg[d->npg++]; memset(p, 0, sizeof *p); if (title) snprintf(p->title, sizeof p->title, "%s", title); return p;
}
static DBlock *page_add(DPage *p, int kind, const char *text, size_t len) {
    if (p->n >= p->cap) { p->cap = p->cap ? p->cap * 2 : 64; p->b = (DBlock *)realloc(p->b, p->cap * sizeof(DBlock)); }
    DBlock *b = &p->b[p->n++]; memset(b, 0, sizeof *b); b->kind = kind; b->text = (char *)malloc(len + 1); if (len) memcpy(b->text, text, len); b->text[len] = 0; return b;
}
static void doc_free(Doc *d) {
    for (int i = 0; i < d->npg; i++) { for (int k = 0; k < d->pg[i].n; k++) { free(d->pg[i].b[k].text); free(d->pg[i].b[k].img); } free(d->pg[i].b); }
    free(d->pg); memset(d, 0, sizeof *d);
}

/* ---- XML pull parser ---- */
typedef struct { const char *p, *end; } XP;
typedef struct { int kind; /* 0 eof, 1 start, 2 end, 3 text */ char name[80]; const char *attrs; size_t alen; const char *text; size_t tlen; int selfclose; } XEv;
static int xml_next(XP *x, XEv *e) {
    memset(e, 0, sizeof *e);
    for (;;) {
        if (x->p >= x->end) return 0;
        if (*x->p != '<') { const char *s = x->p; while (x->p < x->end && *x->p != '<') x->p++; e->kind = 3; e->text = s; e->tlen = (size_t)(x->p - s); return 3; }
        if (x->end - x->p >= 4 && !memcmp(x->p, "<!--", 4)) { const char *q = x->p + 4; while (q + 3 <= x->end && memcmp(q, "-->", 3)) q++; x->p = q + 3 > x->end ? x->end : q + 3; continue; }
        if (x->end - x->p >= 9 && !memcmp(x->p, "<![CDATA[", 9)) { const char *s = x->p + 9, *q = s; while (q + 3 <= x->end && memcmp(q, "]]>", 3)) q++; e->kind = 3; e->text = s; e->tlen = (size_t)(q - s); e->selfclose = 2; x->p = q + 3 > x->end ? x->end : q + 3; return 3; }
        if (x->p + 1 < x->end && (x->p[1] == '?' || x->p[1] == '!')) { const char *q = x->p; while (q < x->end && *q != '>') q++; x->p = q < x->end ? q + 1 : x->end; continue; }
        const char *q = x->p + 1; int endtag = 0; if (q < x->end && *q == '/') { endtag = 1; q++; }
        size_t nl = 0; while (q + nl < x->end && q[nl] != ' ' && q[nl] != '>' && q[nl] != '/' && q[nl] != '\t' && q[nl] != '\r' && q[nl] != '\n') nl++;
        if (nl > 79) nl = 79; memcpy(e->name, q, nl); e->name[nl] = 0; q += nl;
        const char *as = q; int inq = 0; char qc = 0;
        while (q < x->end && (inq || *q != '>')) { if (!inq && (*q == '"' || *q == '\'')) { inq = 1; qc = *q; } else if (inq && *q == qc) inq = 0; q++; }
        e->attrs = as; e->alen = (size_t)(q - as); if (e->alen && as[e->alen - 1] == '/') { e->selfclose = 1; e->alen--; }
        x->p = q < x->end ? q + 1 : x->end; e->kind = endtag ? 2 : 1; return e->kind;
    }
}
static int xml_attr(const XEv *e, const char *name, char *out, size_t cap) {
    size_t nl = strlen(name); const char *p = e->attrs, *end = e->attrs + e->alen; out[0] = 0;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
        const char *ns = p; while (p < end && *p != '=' && *p != ' ') p++; size_t kl = (size_t)(p - ns);
        while (p < end && (*p == ' ' || *p == '=')) p++;
        if (p >= end) break; char q = *p; if (q != '"' && q != '\'') break; p++; const char *vs = p; while (p < end && *p != q) p++;
        if (kl == nl && !memcmp(ns, name, nl)) { size_t vl = (size_t)(p - vs); if (vl >= cap) vl = cap - 1; memcpy(out, vs, vl); out[vl] = 0; return 1; }
        p++;
    }
    return 0;
}
static void xml_text(const char *s, size_t n, CBuf *o) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '&') {
            const char *e = (const char *)memchr(s + i, ';', n - i > 10 ? 10 : n - i);
            if (e) {
                size_t l = (size_t)(e - (s + i)) - 1; const char *t = s + i + 1;
                if (l == 2 && !memcmp(t, "lt", 2)) { cb_addc(o, '<'); i = (size_t)(e - s); continue; }
                if (l == 2 && !memcmp(t, "gt", 2)) { cb_addc(o, '>'); i = (size_t)(e - s); continue; }
                if (l == 3 && !memcmp(t, "amp", 3)) { cb_addc(o, '&'); i = (size_t)(e - s); continue; }
                if (l == 4 && !memcmp(t, "quot", 4)) { cb_addc(o, '"'); i = (size_t)(e - s); continue; }
                if (l == 4 && !memcmp(t, "apos", 4)) { cb_addc(o, '\''); i = (size_t)(e - s); continue; }
                if (l >= 2 && t[0] == '#') { u32 cp = (t[1] == 'x' || t[1] == 'X') ? (u32)strtoul(t + 2, NULL, 16) : (u32)strtoul(t + 1, NULL, 10); if (cp) cb_utf8(o, cp); i = (size_t)(e - s); continue; }
            }
        }
        cb_addc(o, s[i]);
    }
}

/* ---- load a part of a zip ---- */
static int zip_part(FArc *a, const char *name, u8 **buf, size_t *n) {
    int i = zip_find(a, name); if (i < 0) return -1; return zip_read_entry(a, i, buf, n, 96u << 20);
}
static char *fm_strdup(const char *s) { size_t l = strlen(s); char *p = (char *)malloc(l + 1); memcpy(p, s, l + 1); return p; }

/* ---- OOXML helpers: relationships, theme colours, colour modifiers ---- */
static u64 g_doc_img_bytes;                      /* budget for embedded pictures loaded into one document */
typedef struct { char id[24]; char target[220]; } Rel;
static int rels_load(FArc *a, const char *relname, Rel *out, int max) {
    u8 *buf; size_t n; int c = 0; if (zip_part(a, relname, &buf, &n)) return 0;
    XP x = { (const char *)buf, (const char *)buf + n }; XEv e;
    while (c < max && xml_next(&x, &e)) if (e.kind == 1 && !strcmp(e.name, "Relationship")) { if (xml_attr(&e, "Id", out[c].id, 24) && xml_attr(&e, "Target", out[c].target, 220)) c++; }
    free(buf); return c;
}
static int rel_find(const Rel *r, int n, const char *id) { for (int i = 0; i < n; i++) if (!strcmp(r[i].id, id)) return i; return -1; }
static void part_resolve(const char *base, const char *target, char *out, size_t cap) {
    char tmp[600]; if (target[0] == '/') snprintf(tmp, sizeof tmp, "%s", target + 1); else snprintf(tmp, sizeof tmp, "%s%s", base, target);
    char *seg[48]; int ns = 0; char *p = tmp;
    while (*p) { char *s = p; while (*p && *p != '/') p++; int last = (*p == 0); if (*p) *p++ = 0; if (!strcmp(s, "..")) { if (ns) ns--; } else if (strcmp(s, ".") && *s && ns < 48) seg[ns++] = s; if (last) break; }
    out[0] = 0; for (int i = 0; i < ns; i++) { size_t l = strlen(out); snprintf(out + l, cap - l, "%s%s", i ? "/" : "", seg[i]); }
}
static void part_image(FArc *a, const Rel *rel, int nrel, const char *base, const char *rid, DBlock *b) {
    int ri = rel_find(rel, nrel, rid); if (ri < 0) return; char pn[300]; part_resolve(base, rel[ri].target, pn, sizeof pn);
    int i = zip_find(a, pn); if (i < 0 || a->e[i].size > (16u << 20) || g_doc_img_bytes + a->e[i].size > (120u << 20)) return;
    u8 *buf; size_t n; if (zip_read_entry(a, i, &buf, &n, 16u << 20)) return; g_doc_img_bytes += n; b->img = buf; b->ilen = n;
}
static const char *g_thn[12] = { "dk1", "lt1", "dk2", "lt2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink" };
static void theme_load(FArc *a, u32 *tc) {
    static const u32 df[12] = { 0x000000, 0xFFFFFF, 0x44546A, 0xE7E6E6, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72 };
    for (int i = 0; i < 12; i++) tc[i] = df[i]; u8 *buf; size_t n; if (zip_part(a, "ppt/theme/theme1.xml", &buf, &n)) return;
    XP x = { (const char *)buf, (const char *)buf + n }; XEv e; int cur = -1;
    while (xml_next(&x, &e)) {
        if (e.kind == 1 && !strncmp(e.name, "a:", 2)) { const char *nm = e.name + 2; int hit = -1; for (int i = 0; i < 12; i++) if (!strcmp(nm, g_thn[i])) hit = i;
            if (!strcmp(nm, "fontScheme")) break;
            if (hit >= 0 && !e.selfclose) cur = hit; else if (cur >= 0 && (!strcmp(nm, "srgbClr") || !strcmp(nm, "sysClr"))) { char v[16]; if (xml_attr(&e, !strcmp(nm, "srgbClr") ? "val" : "lastClr", v, 16)) tc[cur] = (u32)strtoul(v, NULL, 16); } }
        else if (e.kind == 2 && cur >= 0 && !strncmp(e.name, "a:", 2) && !strcmp(e.name + 2, g_thn[cur])) cur = -1;
    }
    free(buf);
}
static int scheme_idx(const char *s) {
    if (!strcmp(s, "tx1") || !strcmp(s, "dk1")) return 0; if (!strcmp(s, "bg1") || !strcmp(s, "lt1")) return 1; if (!strcmp(s, "tx2") || !strcmp(s, "dk2")) return 2; if (!strcmp(s, "bg2") || !strcmp(s, "lt2")) return 3;
    if (!strncmp(s, "accent", 6) && s[6] >= '1' && s[6] <= '6') return 3 + (s[6] - '0'); if (!strcmp(s, "hlink")) return 10; if (!strcmp(s, "folHlink")) return 11; return -1;
}
static double hue2(double p, double q, double t) { if (t < 0) t += 1; if (t > 1) t -= 1; if (t < 1.0 / 6) return p + (q - p) * 6 * t; if (t < 0.5) return q; if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6; return p; }
static u32 clr_lum(u32 c, double mod, double off) {
    if (mod == 1.0 && off == 0.0) return c;
    double r = ((c >> 16) & 255) / 255.0, g = ((c >> 8) & 255) / 255.0, b = (c & 255) / 255.0, mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b), l = (mx + mn) / 2, h = 0, s = 0, d = mx - mn;
    if (d > 1e-9) { s = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn); if (mx == r) h = (g - b) / d + (g < b ? 6 : 0); else if (mx == g) h = (b - r) / d + 2; else h = (r - g) / d + 4; h /= 6; }
    l = l * mod + off; if (l < 0) l = 0; if (l > 1) l = 1; double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q, rr, gg, bb;
    if (s < 1e-9) rr = gg = bb = l; else { rr = hue2(p, q, h + 1.0 / 3); gg = hue2(p, q, h); bb = hue2(p, q, h - 1.0 / 3); }
    return ((u32)(rr * 255 + 0.5) << 16) | ((u32)(gg * 255 + 0.5) << 8) | (u32)(bb * 255 + 0.5);
}
static int geom_code(const char *p) {
    if (!strcmp(p, "ellipse")) return 1; if (!strncmp(p, "round", 5) || !strncmp(p, "snip", 4)) return 2; if (!strcmp(p, "triangle") || !strcmp(p, "rtTriangle")) return 3;
    if (!strcmp(p, "line") || !strncmp(p, "straightConnector", 17) || !strncmp(p, "bentConnector", 13) || !strncmp(p, "curvedConnector", 15)) return 4; if (!strcmp(p, "diamond")) return 5; return 0;
}

/* ==========================================================================
   DOCX
   ========================================================================== */
static void para_flush(DPage *pg, CBuf *para, int kind, int bold) {
    DBlock *b = page_add(pg, kind, para->s ? para->s : "", para->n); b->bold = bold; para->n = 0; if (para->s) para->s[0] = 0;
}
static int docx_load(FArc *a, Doc *d) {
    u8 *buf; size_t n; if (zip_part(a, "word/document.xml", &buf, &n)) return -1;
    d->kind = DOC_FLOW; DPage *pg = doc_newpage(d, "Page 1");
    XP x = { (const char *)buf, (const char *)buf + n }; XEv e; CBuf para = { 0 }, row = { 0 };
    int in_t = 0, level = 0, list = 0, intbl = 0, bold = 0, cellcount = 0, pb_before = 0, inp = 0, in_draw = 0; double ew = 0, eh = 0; char blip[24]; blip[0] = 0; g_doc_img_bytes = 0;
    Rel drel[128]; int ndrel = rels_load(a, "word/_rels/document.xml.rels", drel, 128);
    while (xml_next(&x, &e)) {
        if (e.kind == 1) {
            if (!strcmp(e.name, "w:drawing") || !strcmp(e.name, "w:pict")) { in_draw = !e.selfclose; ew = eh = 0; blip[0] = 0; }
            else if (in_draw && !strcmp(e.name, "wp:extent")) { char q[32]; if (xml_attr(&e, "cx", q, 32)) ew = atof(q) / 12700.0; if (xml_attr(&e, "cy", q, 32)) eh = atof(q) / 12700.0; }
            else if (in_draw && !strcmp(e.name, "a:blip")) xml_attr(&e, "r:embed", blip, 24);
            else if (in_draw && !strcmp(e.name, "v:imagedata")) xml_attr(&e, "r:id", blip, 24);
            else if (!strcmp(e.name, "w:p")) { inp = 1; para.n = 0; level = 0; list = 0; bold = 0; pb_before = 0; if (para.s) para.s[0] = 0; }
            else if (!strcmp(e.name, "w:t")) in_t = e.selfclose ? 0 : 1;
            else if (!strcmp(e.name, "w:tab") && inp) cb_addc(&para, '\t');
            else if ((!strcmp(e.name, "w:br") || !strcmp(e.name, "w:cr")) && inp) {
                char t[24]; if (xml_attr(&e, "w:type", t, sizeof t) && !strcmp(t, "page")) {
                    if (para.n) para_flush(pg, &para, list ? B_LIST : B_PARA, 0);
                    if (pg->n) { char tt[32]; snprintf(tt, sizeof tt, "Page %d", d->npg + 1); pg = doc_newpage(d, tt); }
                } else cb_addc(&para, '\n');
            }
            else if (!strcmp(e.name, "w:lastRenderedPageBreak") && !intbl) { if (para.n) para_flush(pg, &para, list ? B_LIST : B_PARA, 0); if (pg->n) { char tt[32]; snprintf(tt, sizeof tt, "Page %d", d->npg + 1); pg = doc_newpage(d, tt); } }
            else if (!strcmp(e.name, "w:pageBreakBefore")) pb_before = 1;
            else if (!strcmp(e.name, "w:pStyle")) { char v[64]; if (xml_attr(&e, "w:val", v, sizeof v)) { if (!strncmp(v, "Heading", 7) || !strncmp(v, "heading", 7)) { int l = atoi(v + 7); level = l < 1 ? 1 : l > 3 ? 3 : l; } else if (!strcmp(v, "Title")) level = 1; else if (!strncmp(v, "List", 4)) list = 1; } }
            else if (!strcmp(e.name, "w:numPr")) list = 1;
            else if (!strcmp(e.name, "w:b") && inp) bold = 1;
            else if (!strcmp(e.name, "w:tbl")) intbl++;
            else if (!strcmp(e.name, "w:tr")) { row.n = 0; if (row.s) row.s[0] = 0; cellcount = 0; }
            else if (!strcmp(e.name, "w:tc")) { if (cellcount++) cb_addc(&row, '\t'); }
            if (pb_before && pg->n && !intbl) { char tt[32]; snprintf(tt, sizeof tt, "Page %d", d->npg + 1); pg = doc_newpage(d, tt); pb_before = 0; }
        } else if (e.kind == 2) {
            if (!strcmp(e.name, "w:t")) in_t = 0;
            else if ((!strcmp(e.name, "w:drawing") || !strcmp(e.name, "w:pict")) && in_draw) {
                in_draw = 0; if (!intbl && blip[0]) { if (para.n) para_flush(pg, &para, list ? B_LIST : B_PARA, 0); DBlock *b = page_add(pg, B_IMG, "[picture]", 9); b->w = ew; b->h = eh; part_image(a, drel, ndrel, "word/", blip, b); }
            }
            else if (!strcmp(e.name, "w:p")) {
                inp = 0;
                if (intbl) { if (para.n) { if (row.n && row.s[row.n - 1] != '\t') cb_addc(&row, ' '); cb_add(&row, para.s, para.n); } }
                else para_flush(pg, &para, level ? B_H1 + level - 1 : list ? B_LIST : B_PARA, bold);
                para.n = 0; if (para.s) para.s[0] = 0;
            }
            else if (!strcmp(e.name, "w:tr")) { if (row.n) page_add(pg, B_ROW, row.s, row.n); row.n = 0; if (row.s) row.s[0] = 0; }
            else if (!strcmp(e.name, "w:tbl")) { if (intbl) intbl--; page_add(pg, B_PARA, "", 0); }
        } else if (e.kind == 3 && in_t) xml_text(e.text, e.tlen, &para);
    }
    free(para.s); free(row.s); free(buf);
    while (d->npg > 1 && d->pg[d->npg - 1].n == 0) { free(d->pg[d->npg - 1].b); d->npg--; }
    return 0;
}

/* ==========================================================================
   XLSX
   ========================================================================== */
static int col_from_ref(const char *r, int *row) {
    int c = 0; while ((*r >= 'A' && *r <= 'Z') || (*r >= 'a' && *r <= 'z')) { c = c * 26 + ((*r & ~32) - 'A' + 1); r++; } *row = atoi(r); return c - 1;
}
static int xlsx_load(FArc *a, Doc *d) {
    d->kind = DOC_SHEETS; char **sst = NULL; int nsst = 0; u8 *buf; size_t n;
    if (!zip_part(a, "xl/sharedStrings.xml", &buf, &n)) {
        XP x = { (const char *)buf, (const char *)buf + n }; XEv e; CBuf cur = { 0 }; int in_si = 0, in_t = 0, cap = 0, in_ph = 0;
        while (xml_next(&x, &e)) {
            if (e.kind == 1 && !strcmp(e.name, "si")) { in_si = 1; cur.n = 0; if (cur.s) cur.s[0] = 0; }
            else if (e.kind == 1 && !strcmp(e.name, "rPh")) in_ph = 1;
            else if (e.kind == 2 && !strcmp(e.name, "rPh")) in_ph = 0;
            else if (e.kind == 1 && !strcmp(e.name, "t")) in_t = e.selfclose ? 0 : 1;
            else if (e.kind == 2 && !strcmp(e.name, "t")) in_t = 0;
            else if (e.kind == 2 && !strcmp(e.name, "si")) { if (nsst >= cap) { cap = cap ? cap * 2 : 256; sst = (char **)realloc(sst, cap * sizeof(char *)); } sst[nsst++] = fm_strdup(cur.s ? cur.s : ""); in_si = 0; }
            else if (e.kind == 3 && in_si && in_t && !in_ph) xml_text(e.text, e.tlen, &cur);
        }
        free(cur.s); free(buf);
    }
    static char names[64][100], rids[64][32], targets[64][160]; int nsheets = 0;
    for (int i = 0; i < 64; i++) targets[i][0] = rids[i][0] = 0;
    if (!zip_part(a, "xl/workbook.xml", &buf, &n)) {
        XP x = { (const char *)buf, (const char *)buf + n }; XEv e;
        while (xml_next(&x, &e)) if (e.kind == 1 && !strcmp(e.name, "sheet") && nsheets < 64) {
            CBuf nm = { 0 }; char v[256]; if (xml_attr(&e, "name", v, sizeof v)) xml_text(v, strlen(v), &nm); snprintf(names[nsheets], 100, "%s", nm.s ? nm.s : "Sheet"); free(nm.s);
            if (!xml_attr(&e, "r:id", rids[nsheets], 32)) rids[nsheets][0] = 0; nsheets++; }
        free(buf);
    }
    if (!zip_part(a, "xl/_rels/workbook.xml.rels", &buf, &n)) {
        XP x = { (const char *)buf, (const char *)buf + n }; XEv e;
        while (xml_next(&x, &e)) if (e.kind == 1 && !strcmp(e.name, "Relationship")) {
            char id[32], tg[200]; if (xml_attr(&e, "Id", id, 32) && xml_attr(&e, "Target", tg, sizeof tg))
                for (int i = 0; i < nsheets; i++) if (!strcmp(rids[i], id)) { if (tg[0] == '/') snprintf(targets[i], 160, "%s", tg + 1); else snprintf(targets[i], 160, "xl/%s", tg); }
        }
        free(buf);
    }
    if (!nsheets) { for (int i = 0; i < a->n && nsheets < 64; i++) if (!strncmp(a->e[i].name, "xl/worksheets/sheet", 19)) { snprintf(names[nsheets], 100, "Sheet%d", nsheets + 1); snprintf(targets[nsheets], 160, "%s", a->e[i].name); nsheets++; } }
    for (int s = 0; s < nsheets; s++) {
        DPage *pg = doc_newpage(d, names[s]); if (!targets[s][0] || zip_part(a, targets[s], &buf, &n)) continue;
        XP x = { (const char *)buf, (const char *)buf + n }; XEv e; CBuf val = { 0 }; int r = 0, c = 0, in_v = 0, in_is = 0, typ = 0, curc = 0, currow = 0, maxc = 0; char t[24];
        while (xml_next(&x, &e)) {
            if (e.kind == 1) {
                if (!strcmp(e.name, "row")) { if (xml_attr(&e, "r", t, sizeof t)) currow = atoi(t) - 1; else currow = r; r = currow + 1; c = 0; }
                else if (!strcmp(e.name, "c")) {
                    char rf[24]; if (xml_attr(&e, "r", rf, sizeof rf)) { int rr; curc = col_from_ref(rf, &rr); if (rr > 0) currow = rr - 1; } else curc = c; c = curc + 1;
                    typ = 0; if (xml_attr(&e, "t", t, sizeof t)) typ = !strcmp(t, "s") ? 1 : !strcmp(t, "inlineStr") ? 2 : !strcmp(t, "b") ? 3 : !strcmp(t, "str") ? 4 : 0;
                    val.n = 0; if (val.s) val.s[0] = 0;
                    if (e.selfclose) continue;
                } else if (!strcmp(e.name, "v") || (!strcmp(e.name, "t") && in_is)) in_v = e.selfclose ? 0 : 1;
                else if (!strcmp(e.name, "is")) in_is = 1;
            } else if (e.kind == 2) {
                if (!strcmp(e.name, "v") || !strcmp(e.name, "t")) in_v = 0;
                else if (!strcmp(e.name, "is")) in_is = 0;
                else if (!strcmp(e.name, "c")) {
                    const char *txt = val.s ? val.s : "";
                    if (typ == 1) { int k = atoi(txt); txt = (k >= 0 && k < nsst) ? sst[k] : ""; }
                    else if (typ == 3) txt = !strcmp(txt, "1") ? "TRUE" : "FALSE";
                    if (*txt) { DBlock *b = page_add(pg, B_CELL, txt, strlen(txt)); b->row = currow; b->col = curc; if (curc + 1 > maxc) maxc = curc + 1; if (pg->n > 120000) break; }
                }
            } else if (e.kind == 3 && in_v) xml_text(e.text, e.tlen, &val);
        }
        pg->ncols = maxc; free(val.s); free(buf);
    }
    for (int i = 0; i < nsst; i++) free(sst[i]); free(sst);
    return nsheets ? 0 : -1;
}

/* ==========================================================================
   PPTX
   ========================================================================== */
static int pptx_slide_num(const char *name) { return atoi(name + 16); }
typedef struct { double tx, ty, sx, sy; } GXf;
static int pptx_load(FArc *a, Doc *d) {
    d->kind = DOC_SLIDES; int idx[500], ns = 0; g_doc_img_bytes = 0;
    for (int i = 0; i < a->n && ns < 500; i++) { const char *nm = a->e[i].name; size_t l = strlen(nm); if (!strncmp(nm, "ppt/slides/slide", 16) && l > 4 && !strcmp(nm + l - 4, ".xml")) idx[ns++] = i; }
    for (int i = 0; i < ns; i++) for (int j = i + 1; j < ns; j++) if (pptx_slide_num(a->e[idx[j]].name) < pptx_slide_num(a->e[idx[i]].name)) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    double SW = 12192000.0, SH = 6858000.0; u8 *buf; size_t n; u32 tc[12]; theme_load(a, tc);
    if (!zip_part(a, "ppt/presentation.xml", &buf, &n)) { XP x = { (const char *)buf, (const char *)buf + n }; XEv e; while (xml_next(&x, &e)) if (e.kind == 1 && !strcmp(e.name, "p:sldSz")) { char v[32]; if (xml_attr(&e, "cx", v, 32)) SW = atof(v); if (xml_attr(&e, "cy", v, 32)) SH = atof(v); break; } free(buf); }
    if (SW < 1 || SH < 1) { SW = 12192000.0; SH = 6858000.0; }
    for (int s = 0; s < ns; s++) {
        char title[32]; snprintf(title, sizeof title, "Slide %d", s + 1); DPage *pg = doc_newpage(d, title); pg->pw = SW / 12700.0; pg->ph = SH / 12700.0;
        Rel rel[96]; int nrel; { const char *nm = a->e[idx[s]].name; const char *bn = strrchr(nm, '/'); char rn[200]; snprintf(rn, sizeof rn, "ppt/slides/_rels/%s.rels", bn ? bn + 1 : nm); nrel = rels_load(a, rn, rel, 96); }
        if (zip_read_entry(a, idx[s], &buf, &n, 32u << 20)) continue;
        XP x = { (const char *)buf, (const char *)buf + n }; XEv e; CBuf para = { 0 }, shape = { 0 };
        int in_sp = 0, in_t = 0, is_title = 0, have_xf = 0, bullet = 0, in_pic = 0, is_cxn = 0, in_sppr = 0, in_ln = 0, in_sty = 0, in_bg = 0, in_gpr = 0, ovf = 0, sp = 0;
        int fill_set = 0, line_set = 0, hasfill = 0, hasline = 0, geom = 0, has_styf = 0, has_styl = 0, pend = 0, ct_once = 0; u32 fillc = 0, linec = 0, styf = 0, styl = 0, base_c = 0; double lw = 0, lmod = 1, loff = 0;
        double ox = 0, oy = 0, cx = 0, cy = 0, gx = 0, gy = 0, gw = 0, gh = 0, cx0 = 0, cy0 = 0, cw = 0, ch = 0; char blip[24]; blip[0] = 0; u32 *ct_c = NULL; int *ct_h = NULL; GXf st[10]; st[0].tx = st[0].ty = 0; st[0].sx = st[0].sy = 1;
        while (xml_next(&x, &e)) {
            if (e.kind == 1) {
                const char *nm = e.name; char v[40];
                if (!strcmp(nm, "p:grpSp")) { if (sp < 8) { st[sp + 1] = st[sp]; sp++; } else ovf++; }
                else if (!strcmp(nm, "p:grpSpPr")) { if (sp > 0) { in_gpr = 1; gx = gy = gw = gh = cx0 = cy0 = cw = ch = 0; } }
                else if (!strcmp(nm, "p:sp") || !strcmp(nm, "p:graphicFrame") || !strcmp(nm, "p:cxnSp")) { in_sp = 1; is_cxn = !strcmp(nm, "p:cxnSp"); shape.n = 0; if (shape.s) shape.s[0] = 0; is_title = 0; have_xf = 0; ox = oy = cx = cy = 0; fill_set = line_set = hasfill = hasline = has_styf = has_styl = 0; geom = 0; lw = 0; }
                else if (!strcmp(nm, "p:pic")) { in_pic = 1; have_xf = 0; ox = oy = cx = cy = 0; blip[0] = 0; }
                else if (!strcmp(nm, "p:spPr")) in_sppr = 1;
                else if (!strcmp(nm, "p:style")) in_sty = 1;
                else if (!strcmp(nm, "p:bg")) in_bg = 1;
                else if (!strcmp(nm, "a:ln") && in_sppr) { in_ln = !e.selfclose; if (xml_attr(&e, "w", v, 40)) lw = atof(v); }
                else if (!strcmp(nm, "a:noFill") && in_sppr) { if (in_ln) { line_set = 1; hasline = 0; } else { fill_set = 1; hasfill = 0; } }
                else if (!strcmp(nm, "a:solidFill") || !strcmp(nm, "a:gradFill")) {
                    ct_c = NULL; ct_once = !strcmp(nm, "a:gradFill");
                    if (in_bg) { ct_c = &pg->bg; ct_h = &pg->hasbg; }
                    else if (in_sppr && in_ln) { if (!line_set || !ct_once) { ct_c = &linec; ct_h = &hasline; line_set = 1; } }
                    else if (in_sppr && !in_pic) { if (!fill_set || !ct_once) { ct_c = &fillc; ct_h = &hasfill; fill_set = 1; } }
                }
                else if (in_sty && (!strcmp(nm, "a:fillRef") || !strcmp(nm, "a:lnRef"))) { ct_c = NULL; ct_once = 0; if (xml_attr(&e, "idx", v, 40) && atoi(v) > 0) { if (nm[2] == 'f') { ct_c = &styf; ct_h = &has_styf; } else { ct_c = &styl; ct_h = &has_styl; } } }
                else if (ct_c && (!strcmp(nm, "a:srgbClr") || !strcmp(nm, "a:schemeClr") || !strcmp(nm, "a:sysClr"))) {
                    int ok = 0; base_c = 0; if (!strcmp(nm, "a:srgbClr")) { if (xml_attr(&e, "val", v, 40)) { base_c = (u32)strtoul(v, NULL, 16); ok = 1; } }
                    else if (!strcmp(nm, "a:sysClr")) { if (xml_attr(&e, "lastClr", v, 40)) { base_c = (u32)strtoul(v, NULL, 16); ok = 1; } }
                    else if (xml_attr(&e, "val", v, 40)) { int k = scheme_idx(v); if (k >= 0) { base_c = tc[k]; ok = 1; } }
                    lmod = 1; loff = 0; if (ok) { if (e.selfclose) { *ct_c = base_c; *ct_h = 1; if (ct_once) ct_c = NULL; } else pend = 1; }
                }
                else if (pend && !strcmp(nm, "a:lumMod")) { if (xml_attr(&e, "val", v, 40)) lmod = atof(v) / 100000.0; }
                else if (pend && !strcmp(nm, "a:lumOff")) { if (xml_attr(&e, "val", v, 40)) loff = atof(v) / 100000.0; }
                else if (in_sp && !strcmp(nm, "a:prstGeom")) { if (xml_attr(&e, "prst", v, 40)) geom = geom_code(v); }
                else if (!strcmp(nm, "a:blip") && in_pic) xml_attr(&e, "r:embed", blip, 24);
                else if (!strcmp(nm, "p:ph")) { char t[40]; if (xml_attr(&e, "type", t, sizeof t) && (!strcmp(t, "title") || !strcmp(t, "ctrTitle"))) is_title = 1; }
                else if (!strcmp(nm, "a:off")) { char q[32]; if (in_gpr) { if (xml_attr(&e, "x", q, 32)) gx = atof(q); if (xml_attr(&e, "y", q, 32)) gy = atof(q); } else { if (xml_attr(&e, "x", q, 32)) { ox = atof(q); have_xf = 1; } if (xml_attr(&e, "y", q, 32)) oy = atof(q); } }
                else if (!strcmp(nm, "a:ext")) { char q[32]; if (in_gpr) { if (xml_attr(&e, "cx", q, 32)) gw = atof(q); if (xml_attr(&e, "cy", q, 32)) gh = atof(q); } else { if (xml_attr(&e, "cx", q, 32)) cx = atof(q); if (xml_attr(&e, "cy", q, 32)) cy = atof(q); } }
                else if (!strcmp(nm, "a:chOff") && in_gpr) { char q[32]; if (xml_attr(&e, "x", q, 32)) cx0 = atof(q); if (xml_attr(&e, "y", q, 32)) cy0 = atof(q); }
                else if (!strcmp(nm, "a:chExt") && in_gpr) { char q[32]; if (xml_attr(&e, "cx", q, 32)) cw = atof(q); if (xml_attr(&e, "cy", q, 32)) ch = atof(q); }
                else if (!strcmp(nm, "a:p")) { para.n = 0; if (para.s) para.s[0] = 0; bullet = 0; }
                else if (!strcmp(nm, "a:buChar") || !strcmp(nm, "a:buAutoNum")) bullet = 1;
                else if (!strcmp(nm, "a:t")) in_t = e.selfclose ? 0 : 1;
                else if (!strcmp(nm, "a:br")) cb_addc(&para, '\n');
                else if (!strcmp(nm, "a:tab")) cb_addc(&para, '\t');
            } else if (e.kind == 2) {
                const char *nm = e.name;
                if (pend && (!strcmp(nm, "a:srgbClr") || !strcmp(nm, "a:schemeClr") || !strcmp(nm, "a:sysClr"))) { pend = 0; if (ct_c) { *ct_c = clr_lum(base_c, lmod, loff); *ct_h = 1; if (ct_once) ct_c = NULL; } }
                else if (!strcmp(nm, "a:solidFill") || !strcmp(nm, "a:gradFill") || !strcmp(nm, "a:fillRef") || !strcmp(nm, "a:lnRef")) { ct_c = NULL; pend = 0; }
                else if (!strcmp(nm, "a:ln")) in_ln = 0;
                else if (!strcmp(nm, "p:spPr")) { in_sppr = 0; in_ln = 0; }
                else if (!strcmp(nm, "p:style")) in_sty = 0;
                else if (!strcmp(nm, "p:bg")) in_bg = 0;
                else if (!strcmp(nm, "p:grpSpPr")) {
                    if (in_gpr && sp > 0) { double s1 = cw > 0 ? gw / cw : 1, s2 = ch > 0 ? gh / ch : 1; const GXf *pa = &st[sp - 1]; st[sp].sx = pa->sx * s1; st[sp].sy = pa->sy * s2; st[sp].tx = pa->tx + pa->sx * (gx - cx0 * s1); st[sp].ty = pa->ty + pa->sy * (gy - cy0 * s2); }
                    in_gpr = 0;
                }
                else if (!strcmp(nm, "p:grpSp")) { if (ovf) ovf--; else if (sp > 0) sp--; }
                else if (!strcmp(nm, "a:t")) in_t = 0;
                else if (!strcmp(nm, "a:p") && in_sp) { if (para.n) { if (shape.n) cb_addc(&shape, '\n'); if (bullet) cb_adds(&shape, "\xE2\x80\xA2 "); cb_add(&shape, para.s, para.n); } para.n = 0; }
                else if (!strcmp(nm, "p:pic") && in_pic) {
                    in_pic = 0; DBlock *b = page_add(pg, B_IMG, "[picture]", 9); b->x = -1;
                    if (have_xf && cx > 0 && cy > 0) { const GXf *g = &st[sp]; b->x = (g->tx + g->sx * ox) / 12700.0; b->y = (g->ty + g->sy * oy) / 12700.0; b->w = g->sx * cx / 12700.0; b->h = g->sy * cy / 12700.0; }
                    if (blip[0]) part_image(a, rel, nrel, "ppt/slides/", blip, b);
                }
                else if ((!strcmp(nm, "p:sp") || !strcmp(nm, "p:graphicFrame") || !strcmp(nm, "p:cxnSp")) && in_sp) {
                    if (!fill_set && has_styf) { hasfill = 1; fillc = styf; } if (!line_set && has_styl) { hasline = 1; linec = styl; } if (is_cxn) geom = 4;
                    int vis = hasfill || hasline || geom == 4;
                    if (shape.n || (vis && have_xf)) {
                        DBlock *b = page_add(pg, B_SHAPE, shape.s ? shape.s : "", shape.n); b->bold = is_title; b->size = is_title; b->x = b->y = -1;
                        if (have_xf) { const GXf *g = &st[sp]; b->x = (g->tx + g->sx * ox) / 12700.0; b->y = (g->ty + g->sy * oy) / 12700.0; b->w = g->sx * cx / 12700.0; b->h = g->sy * cy / 12700.0; }
                        b->hasfill = hasfill; b->fill = fillc; b->hasline = hasline; b->line = linec; b->geom = geom; b->lw = lw / 12700.0 * st[sp].sx;
                    }
                    in_sp = 0; is_cxn = 0;
                }
            } else if (e.kind == 3 && in_t) xml_text(e.text, e.tlen, &para);
        }
        free(para.s); free(shape.s); free(buf);
    }
    return ns ? 0 : -1;
}

/* ---- dispatcher for OOXML ---- fmt: 1 docx 2 xlsx 3 pptx */
static int office_load(Rd *rd, int fmt, Doc *d) {
    FArc a; memset(d, 0, sizeof *d); int r = zip_open(&a, rd);
    if (r) { snprintf(d->err, sizeof d->err, "Not a valid Office package (zip error %d)", r); return r; }
    r = fmt == 1 ? docx_load(&a, d) : fmt == 2 ? xlsx_load(&a, d) : pptx_load(&a, d);
    if (r) snprintf(d->err, sizeof d->err, "Could not read the document content"); arc_free(&a); return r;
}

/* ==========================================================================
   d_pdf.h - PDF text extraction (no rendering): xref-less object scan, object streams,
   Flate streams, ToUnicode maps, page tree walk, simple text-matrix tracking
   ========================================================================== */
#include <math.h>
#include <ctype.h>

typedef struct { const u8 *p, *e; } PRef;
typedef struct { u32 lo, hi, cp[4]; int ncp; } CmapEnt;
typedef struct { int num, two, simple_ok; CmapEnt *m; int nm; } PFont;
typedef struct { double x, y, size; char *t; int len; } Chunk;
typedef struct { const u8 *d; size_t n; PRef *tab; int ntab; u8 **keep; int nkeep, ckeep; PFont fonts[96]; int nfonts; } Pdf;

static const u8 *pd_ws(const u8 *p, const u8 *e) {
    while (p < e) { if (*p == '%') { while (p < e && *p != '\n' && *p != '\r') p++; } else if (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == '\f' || *p == 0) p++; else break; }
    return p;
}
static int pd_delim(u8 c) { return strchr("()<>[]{}/%", c) != NULL; }
static int pd_space(u8 c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
static const u8 *pd_skip(const u8 *p, const u8 *e);
static const u8 *pd_skip_str(const u8 *p, const u8 *e) { int dep = 0; do { if (*p == '\\') p++; else if (*p == '(') dep++; else if (*p == ')') dep--; p++; } while (p < e && dep > 0); return p; }
static const u8 *pd_skip(const u8 *p, const u8 *e) {
    p = pd_ws(p, e); if (p >= e) return e;
    if (*p == '<' && p + 1 < e && p[1] == '<') { p += 2; for (;;) { p = pd_ws(p, e); if (p >= e) return e; if (*p == '>' && p + 1 < e && p[1] == '>') return p + 2; p = pd_skip(p, e); } }
    if (*p == '[') { p++; for (;;) { p = pd_ws(p, e); if (p >= e) return e; if (*p == ']') return p + 1; p = pd_skip(p, e); } }
    if (*p == '(') return pd_skip_str(p, e);
    if (*p == '<') { while (p < e && *p != '>') p++; return p < e ? p + 1 : e; }
    if (*p == '/') { p++; while (p < e && !pd_space(*p) && !pd_delim(*p)) p++; return p; }
    const u8 *s = p; while (p < e && !pd_space(*p) && !pd_delim(*p)) p++;
    if (p == s) return p + 1;
    if (isdigit(*s)) {   /* maybe "N G R" */
        const u8 *q = pd_ws(p, e), *g = q; while (q < e && isdigit(*q)) q++;
        if (q > g) { const u8 *r = pd_ws(q, e); if (r < e && *r == 'R' && (r + 1 >= e || pd_space(r[1]) || pd_delim(r[1]))) return r + 1; }
    }
    return p;
}
static int pd_dget(const u8 *p, const u8 *e, const char *key, const u8 **vs, const u8 **ve) {
    p = pd_ws(p, e); if (p + 1 >= e || p[0] != '<' || p[1] != '<') return 0; p += 2; size_t kl = strlen(key);
    for (;;) {
        p = pd_ws(p, e); if (p >= e || *p == '>') return 0; if (*p != '/') { p = pd_skip(p, e); continue; }
        const u8 *ks = p + 1; const u8 *q = ks; while (q < e && !pd_space(*q) && !pd_delim(*q)) q++;
        const u8 *v = pd_ws(q, e), *vend = pd_skip(v, e);
        if ((size_t)(q - ks) == kl && !memcmp(ks, key, kl)) { *vs = v; *ve = vend; return 1; }
        p = vend;
    }
}
static int pd_isref(const u8 *vs, const u8 *ve, int *num) {
    const u8 *p = vs; if (p >= ve || !isdigit(*p)) return 0; int n = atoi((const char *)p); while (p < ve && isdigit(*p)) p++; p = pd_ws(p, ve);
    if (p >= ve || !isdigit(*p)) return 0; while (p < ve && isdigit(*p)) p++; p = pd_ws(p, ve); if (p < ve && *p == 'R') { *num = n; return 1; } return 0;
}
static double pd_num(const u8 *p, const u8 *e) { char b[40]; size_t l = 0; p = pd_ws(p, e); while (p < e && l < 39 && (isdigit(*p) || *p == '.' || *p == '-' || *p == '+')) b[l++] = (char)*p++; b[l] = 0; return atof(b); }
static int pd_resolve(Pdf *pf, const u8 *vs, const u8 *ve, const u8 **rs, const u8 **re) {
    int n; if (pd_isref(vs, ve, &n)) { if (n < 0 || n >= pf->ntab || !pf->tab[n].p) return 0; *rs = pf->tab[n].p; *re = pf->tab[n].e; return 1; }
    *rs = vs; *re = ve; return 1;
}
static int pd_get(Pdf *pf, const u8 *dp, const u8 *de, const char *key, const u8 **rs, const u8 **re) {
    const u8 *vs, *ve; if (!pd_dget(dp, de, key, &vs, &ve)) return 0; return pd_resolve(pf, vs, ve, rs, re);
}
static void pd_keep(Pdf *pf, u8 *b) { if (pf->nkeep >= pf->ckeep) { pf->ckeep = pf->ckeep ? pf->ckeep * 2 : 16; pf->keep = (u8 **)realloc(pf->keep, pf->ckeep * sizeof(u8 *)); } pf->keep[pf->nkeep++] = b; }
static const u8 *pd_find(const u8 *p, const u8 *e, const char *s) { size_t l = strlen(s); for (; p + l <= e; p++) if (*p == (u8)s[0] && !memcmp(p, s, l)) return p; return NULL; }
/* decode the stream of object [op, oe) ; returns 0 ok (caller frees *out) */
static int pd_stream(Pdf *pf, const u8 *op, const u8 *oe, u8 **out, size_t *outn) {
    *out = NULL; *outn = 0;
    const u8 *ds = pd_ws(op, oe); const u8 *de = pd_skip(ds, oe); const u8 *s = pd_find(de, oe, "stream"); if (!s) return -1;
    s += 6; if (s < oe && *s == '\r') s++; if (s < oe && *s == '\n') s++;
    size_t len = 0; int havelen = 0; const u8 *ls, *le;
    if (pd_dget(ds, de, "Length", &ls, &le)) { const u8 *rs, *re; if (pd_resolve(pf, ls, le, &rs, &re)) { len = (size_t)pd_num(rs, re); havelen = 1; } }
    if (!havelen || s + len > oe || (len && !pd_find(s + len > oe ? oe : s + len, s + len + 20 > oe ? oe : s + len + 20, "endstream"))) {
        const u8 *es = pd_find(s, oe, "endstream"); len = es ? (size_t)(es - s) : (size_t)(oe - s); while (len && (s[len - 1] == '\n' || s[len - 1] == '\r')) len--; }
    const u8 *fs, *fe; int flate = 0;
    if (pd_dget(ds, de, "Filter", &fs, &fe)) { const u8 *q = pd_find(fs, fe, "Fl"); if (q) flate = 1; else if (pd_find(fs, fe, "DCT") || pd_find(fs, fe, "LZW") || pd_find(fs, fe, "JPX") || pd_find(fs, fe, "CCITT") || pd_find(fs, fe, "Crypt")) return -2; }
    u8 *a85 = NULL;
    if (pd_dget(ds, de, "Filter", &fs, &fe) && (pd_find(fs, fe, "A85") || pd_find(fs, fe, "ASCII85"))) {
        a85 = (u8 *)malloc(len + 8); size_t o = 0; u32 grp[5]; int gn = 0;
        for (size_t i = 0; i < len; i++) { u8 ch = s[i]; if (pd_space(ch)) continue; if (ch == '~') break;
            if (ch == 'z' && gn == 0) { memset(a85 + o, 0, 4); o += 4; continue; } if (ch < '!' || ch > 'u') continue;
            grp[gn++] = ch - '!'; if (gn == 5) { u32 v = 0; for (int k = 0; k < 5; k++) v = v * 85 + grp[k]; a85[o++] = v >> 24; a85[o++] = v >> 16; a85[o++] = v >> 8; a85[o++] = v; gn = 0; } }
        if (gn > 1) { for (int k = gn; k < 5; k++) grp[k] = 84; u32 v = 0; for (int k = 0; k < 5; k++) v = v * 85 + grp[k]; for (int k = 0; k < gn - 1; k++) a85[o++] = (u8)(v >> (24 - 8 * k)); }
        s = a85; len = o;
    }
    if (!flate) { *out = (u8 *)malloc(len + 1); memcpy(*out, s, len); *outn = len; free(a85); return 0; }
    int r = inflate_zlib(s, len, out, outn, 128u << 20); free(a85); if (r) { if (!*out) return -3; }
    /* PNG predictor (xref streams / object streams) */
    const u8 *dp, *dpe; if (pd_dget(ds, de, "DecodeParms", &dp, &dpe)) {
        const u8 *ps, *pe; if (pd_dget(dp, dpe, "Predictor", &ps, &pe) && pd_num(ps, pe) >= 10) {
            const u8 *cs, *ce; int cols = 1; if (pd_dget(dp, dpe, "Columns", &cs, &ce)) cols = (int)pd_num(cs, ce);
            size_t row = (size_t)cols + 1, rows = *outn / row; u8 *o2 = (u8 *)malloc(rows * cols + 1);
            for (size_t y = 0; y < rows; y++) { u8 *src = *out + y * row; u8 f = src[0]; u8 *dst = o2 + y * cols; u8 *up = y ? o2 + (y - 1) * cols : NULL;
                for (int x = 0; x < cols; x++) { int a = x ? dst[x - 1] : 0, b = up ? up[x] : 0, cc = (x && up) ? up[x - 1] : 0, v = src[1 + x];
                    if (f == 1) v += a; else if (f == 2) v += b; else if (f == 3) v += (a + b) / 2; else if (f == 4) { int p0 = a + b - cc, pa = abs(p0 - a), pb = abs(p0 - b), pc = abs(p0 - cc); v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : cc); }
                    dst[x] = (u8)v; } }
            free(*out); *out = o2; *outn = rows * cols;
        }
    }
    return 0;
}
static void pd_settab(Pdf *pf, int num, const u8 *p, const u8 *e) {
    if (num < 0 || num > 4000000) return;
    if (num >= pf->ntab) { int nn = num + 1024; pf->tab = (PRef *)realloc(pf->tab, nn * sizeof(PRef)); memset(pf->tab + pf->ntab, 0, (nn - pf->ntab) * sizeof(PRef)); pf->ntab = nn; }
    pf->tab[num].p = p; pf->tab[num].e = e;
}
static void pd_scan(Pdf *pf) {
    const u8 *d = pf->d, *end = pf->d + pf->n;
    for (const u8 *p = d + 4; p + 3 < end; p++) {
        if (p[0] != 'o' || p[1] != 'b' || p[2] != 'j') continue;
        if (p + 3 < end && isalnum(p[3])) continue;
        if (!pd_space(p[-1])) continue;
        const u8 *q = p - 1; while (q > d && pd_space(*q)) q--; const u8 *ge = q + 1; while (q > d && isdigit(*q)) q--; if (!isdigit(q[1]) || q + 1 >= ge) continue;
        while (q > d && pd_space(*q)) q--; const u8 *ne = q + 1; while (q > d && isdigit(*q)) q--; const u8 *ns = isdigit(*q) ? q : q + 1; if (ns >= ne) continue;
        int num = atoi((const char *)ns);
        const u8 *eo = pd_find(p + 3, end, "endobj"); const u8 *oe = eo ? eo : end;
        pd_settab(pf, num, p + 3, oe); p = oe - 1;
    }
    /* object streams */
    int n0 = pf->ntab;
    for (int i = 0; i < n0; i++) {
        PRef r = pf->tab[i]; if (!r.p) continue; const u8 *ts, *te;
        if (!pd_dget(r.p, r.e, "Type", &ts, &te) || te - ts < 7 || memcmp(ts, "/ObjStm", 7)) continue;
        u8 *dec; size_t dn; if (pd_stream(pf, r.p, r.e, &dec, &dn) || !dec) continue; pd_keep(pf, dec);
        const u8 *ns, *ne, *fs, *fe; int N = 0, first = 0; if (pd_dget(r.p, r.e, "N", &ns, &ne)) N = (int)pd_num(ns, ne); if (pd_dget(r.p, r.e, "First", &fs, &fe)) first = (int)pd_num(fs, fe);
        const u8 *h = dec, *he = dec + dn; int *nums = (int *)malloc(sizeof(int) * (N + 1) * 2); int k = 0;
        for (int j = 0; j < N && h < he; j++) { h = pd_ws(h, he); nums[k++] = atoi((const char *)h); while (h < he && isdigit(*h)) h++; h = pd_ws(h, he); nums[k++] = atoi((const char *)h); while (h < he && isdigit(*h)) h++; }
        for (int j = 0; j < k / 2; j++) { size_t o = (size_t)first + nums[2 * j + 1], o2 = (j + 1 < k / 2) ? (size_t)first + nums[2 * j + 3] : dn; if (o < dn && o2 <= dn && o <= o2) pd_settab(pf, nums[2 * j], dec + o, dec + o2); }
        free(nums);
    }
}
/* ---- fonts / ToUnicode ---- */
static u32 pd_hex(const u8 **pp, const u8 *e, int *nbytes, u32 *cps, int *ncp) {
    const u8 *p = *pp; while (p < e && *p != '<') p++; p++; u32 v = 0; int nd = 0; u32 units[8]; int nu = 0, ud = 0; u32 cur = 0;
    while (p < e && *p != '>') { if (isxdigit(*p)) { int dv = isdigit(*p) ? *p - '0' : (*p | 32) - 'a' + 10; v = (v << 4) | dv; nd++; cur = (cur << 4) | dv; if (++ud == 4) { if (nu < 8) units[nu++] = cur; cur = 0; ud = 0; } } p++; }
    if (ud && nu < 8) units[nu++] = cur;
    *pp = p < e ? p + 1 : e; if (nbytes) *nbytes = (nd + 1) / 2;
    if (cps) { int c = 0; for (int i = 0; i < nu && c < 4; i++) { u32 u = units[i]; if (u >= 0xD800 && u < 0xDC00 && i + 1 < nu) { u = 0x10000 + ((u - 0xD800) << 10) + (units[i + 1] - 0xDC00); i++; } cps[c++] = u; } *ncp = c; }
    return v;
}
static void pd_load_cmap(PFont *f, const u8 *s, size_t n) {
    const u8 *e = s + n, *p; int cap = 0; f->two = 0;
    p = pd_find(s, e, "begincodespacerange"); if (p) { int nb = 1; const u8 *q = p + 19; pd_hex(&q, e, &nb, NULL, NULL); f->two = nb >= 2; }
    p = s;
    while ((p = pd_find(p, e, "beginbf")) != NULL) {
        int range = !memcmp(p + 7, "range", 5); p += range ? 12 : 11; const u8 *end = pd_find(p, e, "endbf"); if (!end) end = e;
        while (p < end) {
            p = pd_ws(p, end); if (p >= end || *p != '<') break;
            CmapEnt en; memset(&en, 0, sizeof en); en.lo = pd_hex(&p, end, NULL, NULL, NULL);
            if (range) {
                en.hi = pd_hex(&p, end, NULL, NULL, NULL); p = pd_ws(p, end);
                if (p < end && *p == '[') { p++; u32 c = en.lo; while (p < end) { p = pd_ws(p, end); if (*p == ']') { p++; break; } CmapEnt x; memset(&x, 0, sizeof x); x.lo = x.hi = c++; pd_hex(&p, end, NULL, x.cp, &x.ncp); if (f->nm >= cap) { cap = cap ? cap * 2 : 256; f->m = (CmapEnt *)realloc(f->m, cap * sizeof(CmapEnt)); } f->m[f->nm++] = x; } continue; }
                pd_hex(&p, end, NULL, en.cp, &en.ncp);
            } else { en.hi = en.lo; pd_hex(&p, end, NULL, en.cp, &en.ncp); }
            if (f->nm >= cap) { cap = cap ? cap * 2 : 256; f->m = (CmapEnt *)realloc(f->m, cap * sizeof(CmapEnt)); } f->m[f->nm++] = en;
        }
        p = end;
    }
}
static PFont *pd_font(Pdf *pf, int num, const u8 *os, const u8 *oe) {
    for (int i = 0; i < pf->nfonts; i++) if (pf->fonts[i].num == num && num > 0) return &pf->fonts[i];
    if (pf->nfonts >= 96) return &pf->fonts[0];
    PFont *f = &pf->fonts[pf->nfonts++]; memset(f, 0, sizeof *f); f->num = num;
    const u8 *ts, *te; if (pd_get(pf, os, oe, "ToUnicode", &ts, &te)) { u8 *dec; size_t dn; if (!pd_stream(pf, ts, te, &dec, &dn) && dec) { pd_load_cmap(f, dec, dn); free(dec); } }
    const u8 *st, *se; if (pd_dget(os, oe, "Subtype", &st, &se) && se - st >= 6 && !memcmp(st, "/Type0", 6)) { if (!f->nm) f->two = 1; else if (!f->two) f->two = 0; if (!f->nm) f->simple_ok = 0; }
    else f->two = 0;
    return f;
}
static const u16 CP1252[32] = { 0x20AC,0x20,0x201A,0x192,0x201E,0x2026,0x2020,0x2021,0x2C6,0x2030,0x160,0x2039,0x152,0x20,0x17D,0x20,0x20,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x2DC,0x2122,0x161,0x203A,0x153,0x20,0x17E,0x178 };
static void pd_decode(PFont *f, const u8 *s, size_t n, CBuf *o) {
    size_t step = f && f->two ? 2 : 1;
    for (size_t i = 0; i + step <= n; i += step) {
        u32 code = step == 2 ? (u32)(s[i] << 8 | s[i + 1]) : s[i]; int found = 0;
        if (f && f->nm) for (int k = 0; k < f->nm; k++) if (code >= f->m[k].lo && code <= f->m[k].hi) {
            CmapEnt *m = &f->m[k]; for (int c = 0; c < m->ncp; c++) { u32 cp = m->cp[c]; if (c == 0 && m->hi > m->lo && m->ncp == 1) cp += code - m->lo; if (cp) cb_utf8(o, cp); } found = 1; break; }
        if (found) continue;
        if (f && f->two) { continue; }
        if (code >= 0x80 && code < 0xA0) cb_utf8(o, CP1252[code - 0x80]); else if (code >= 32 || code == '\t') cb_utf8(o, code);
    }
}
/* ---- content stream interpreter ---- */
typedef struct { double a, b, c, d, e, f; } Mx;
static Mx mx_mul(Mx m, Mx n) { Mx r; r.a = m.a * n.a + m.b * n.c; r.b = m.a * n.b + m.b * n.d; r.c = m.c * n.a + m.d * n.c; r.d = m.c * n.b + m.d * n.d; r.e = m.e * n.a + m.f * n.c + n.e; r.f = m.e * n.b + m.f * n.d + n.f; return r; }
typedef struct { Chunk *c; int n, cap; } ChunkList;
static void ch_add(ChunkList *l, double x, double y, double size, const char *t, size_t len) {
    if (!len) return; if (l->n >= l->cap) { l->cap = l->cap ? l->cap * 2 : 256; l->c = (Chunk *)realloc(l->c, l->cap * sizeof(Chunk)); }
    Chunk *c = &l->c[l->n++]; c->x = x; c->y = y; c->size = size; c->t = (char *)malloc(len + 1); memcpy(c->t, t, len); c->t[len] = 0; c->len = 0;
    for (size_t i = 0; i < len; i++) if (((u8)t[i] & 0xC0) != 0x80) c->len++;
}
typedef struct { double num[8]; int nn; u8 *str; size_t slen; int isstr; u8 name[64]; } Opnd;
static int pd_literal(const u8 **pp, const u8 *e, CBuf *o) {
    const u8 *p = *pp + 1; int dep = 1;
    while (p < e && dep > 0) {
        u8 c = *p++;
        if (c == '\\' && p < e) { u8 d = *p++; if (d == 'n') cb_addc(o, '\n'); else if (d == 'r') cb_addc(o, '\r'); else if (d == 't') cb_addc(o, '\t'); else if (d == 'b') cb_addc(o, '\b'); else if (d == 'f') cb_addc(o, '\f');
            else if (d >= '0' && d <= '7') { int v = d - '0'; for (int k = 0; k < 2 && p < e && *p >= '0' && *p <= '7'; k++) v = v * 8 + (*p++ - '0'); cb_addc(o, (char)v); }
            else if (d == '\r') { if (p < e && *p == '\n') p++; } else if (d == '\n') {} else cb_addc(o, (char)d); }
        else if (c == '(') { dep++; cb_addc(o, '('); } else if (c == ')') { if (--dep > 0) cb_addc(o, ')'); } else cb_addc(o, (char)c);
    }
    *pp = p; return 0;
}
static void pd_hexstr(const u8 **pp, const u8 *e, CBuf *o) {
    const u8 *p = *pp + 1; int hi = -1;
    while (p < e && *p != '>') { if (isxdigit(*p)) { int v = isdigit(*p) ? *p - '0' : (*p | 32) - 'a' + 10; if (hi < 0) hi = v; else { cb_addc(o, (char)(hi * 16 + v)); hi = -1; } } p++; }
    if (hi >= 0) cb_addc(o, (char)(hi * 16)); *pp = p < e ? p + 1 : e;
}
typedef struct { const char *name; PFont *f; } FontSlot;
static void pd_run(Pdf *pf, const u8 *s, size_t n, FontSlot *fonts, int nf, ChunkList *out, double ph) {
    const u8 *p = s, *e = s + n; double nums[16]; int nn = 0; CBuf strs[4]; int nstr = 0; memset(strs, 0, sizeof strs);
    CBuf tj[64]; int tjn[64]; double tjk[64]; int ntj = 0, in_arr = 0; (void)tjn; char lastname[64] = "";
    Mx ctm = { 1, 0, 0, 1, 0, 0 }, stack[16]; int sp = 0; Mx tm = { 1, 0, 0, 1, 0, 0 }, tlm = tm; double fsz = 12, lead = 0; PFont *font = NULL;
    for (int i = 0; i < 4; i++) memset(&strs[i], 0, sizeof strs[i]); memset(tj, 0, sizeof tj);
    while (p < e) {
        p = pd_ws(p, e); if (p >= e) break; u8 c = *p;
        if (c == '(') { if (in_arr) { if (ntj < 64) { tj[ntj].n = 0; pd_literal(&p, e, &tj[ntj]); tjk[ntj] = 0; ntj++; } else { CBuf t = { 0 }; pd_literal(&p, e, &t); free(t.s); } } else { if (nstr < 4) { strs[nstr].n = 0; pd_literal(&p, e, &strs[nstr]); nstr++; } else { CBuf t = { 0 }; pd_literal(&p, e, &t); free(t.s); } } continue; }
        if (c == '<' && p + 1 < e && p[1] == '<') { p = pd_skip(p, e); continue; }
        if (c == '<') { if (in_arr) { if (ntj < 64) { tj[ntj].n = 0; pd_hexstr(&p, e, &tj[ntj]); tjk[ntj] = 0; ntj++; } else { CBuf t = { 0 }; pd_hexstr(&p, e, &t); free(t.s); } } else { if (nstr < 4) { strs[nstr].n = 0; pd_hexstr(&p, e, &strs[nstr]); nstr++; } else { CBuf t = { 0 }; pd_hexstr(&p, e, &t); free(t.s); } } continue; }
        if (c == '[') { in_arr = 1; ntj = 0; p++; continue; }
        if (c == ']') { in_arr = 0; p++; continue; }
        if (c == '/') { const u8 *q = p + 1; size_t l = 0; while (q < e && !pd_space(*q) && !pd_delim(*q)) { if (l < 63) lastname[l++] = (char)*q; q++; } lastname[l] = 0; p = q; continue; }
        if (c == '-' || c == '+' || c == '.' || isdigit(c)) {
            const u8 *q = p; char b[40]; size_t l = 0; while (q < e && (isdigit(*q) || *q == '.' || *q == '-' || *q == '+') && l < 39) b[l++] = (char)*q++; b[l] = 0; p = q;
            if (in_arr) { if (ntj < 64) { tj[ntj].n = 0; tjk[ntj] = atof(b); ntj++; } } else if (nn < 16) nums[nn++] = atof(b); continue; }
        if (c == '>' || c == ')' || c == '{' || c == '}') { p++; continue; }
        /* operator */
        char op[8]; size_t l = 0; while (p < e && !pd_space(*p) && !pd_delim(*p)) { if (l < 7) op[l++] = (char)*p; p++; } op[l] = 0;
        double fs_eff = fsz * fabs(tm.d != 0 ? tm.d : tm.a) * fabs(ctm.d != 0 ? ctm.d : ctm.a);
        if (!strcmp(op, "BT")) { tm = tlm = (Mx){ 1, 0, 0, 1, 0, 0 }; }
        else if (!strcmp(op, "q")) { if (sp < 16) stack[sp++] = ctm; }
        else if (!strcmp(op, "Q")) { if (sp > 0) ctm = stack[--sp]; }
        else if (!strcmp(op, "cm") && nn >= 6) { Mx m = { nums[0], nums[1], nums[2], nums[3], nums[4], nums[5] }; ctm = mx_mul(m, ctm); }
        else if (!strcmp(op, "Tf")) { font = NULL; for (int i = 0; i < nf; i++) if (!strcmp(fonts[i].name, lastname)) font = fonts[i].f; if (nn >= 1) fsz = nums[nn - 1]; }
        else if (!strcmp(op, "TL") && nn >= 1) lead = nums[0];
        else if (!strcmp(op, "Td") && nn >= 2) { tlm.e += nums[0] * tlm.a + nums[1] * tlm.c; tlm.f += nums[0] * tlm.b + nums[1] * tlm.d; tm = tlm; }
        else if (!strcmp(op, "TD") && nn >= 2) { lead = -nums[1]; tlm.e += nums[0] * tlm.a + nums[1] * tlm.c; tlm.f += nums[0] * tlm.b + nums[1] * tlm.d; tm = tlm; }
        else if (!strcmp(op, "Tm") && nn >= 6) { tm = tlm = (Mx){ nums[0], nums[1], nums[2], nums[3], nums[4], nums[5] }; }
        else if (!strcmp(op, "T*")) { tlm.e += -lead * tlm.c; tlm.f += -lead * tlm.d; tm = tlm; }
        else if (!strcmp(op, "Tj") || !strcmp(op, "'") || !strcmp(op, "\"") || !strcmp(op, "TJ")) {
            if (op[0] == '\'' || op[0] == '"') { tlm.e += -lead * tlm.c; tlm.f += -lead * tlm.d; tm = tlm; }
            CBuf t = { 0 };
            if (!strcmp(op, "TJ")) {
                for (int i = 0; i < ntj; i++) { if (tj[i].n) pd_decode(font, (const u8 *)tj[i].s, tj[i].n, &t); else if (tjk[i] < -220 && t.n && t.s[t.n - 1] != ' ') cb_addc(&t, ' '); tm.e -= tjk[i] / 1000.0 * fsz * tm.a; }
            } else if (nstr) pd_decode(font, (const u8 *)strs[nstr - 1].s, strs[nstr - 1].n, &t);
            if (t.n) {
                double X = tm.e * ctm.a + tm.f * ctm.c + ctm.e, Y = tm.e * ctm.b + tm.f * ctm.d + ctm.f;
                ch_add(out, X, ph - Y, fs_eff > 1 ? fs_eff : 10, t.s, t.n);
                int chars = 0; for (size_t i = 0; i < t.n; i++) if (((u8)t.s[i] & 0xC0) != 0x80) chars++;
                tm.e += chars * fsz * 0.5 * tm.a;
            }
            free(t.s);
        }
        nn = 0; nstr = 0; ntj = 0; in_arr = 0;
    }
    for (int i = 0; i < 4; i++) free(strs[i].s); for (int i = 0; i < 64; i++) free(tj[i].s);
}
static int ch_cmp(const void *a, const void *b) {
    const Chunk *x = (const Chunk *)a, *y = (const Chunk *)b; double th = (x->size < y->size ? x->size : y->size) * 0.5;
    if (fabs(x->y - y->y) > th) return x->y < y->y ? -1 : 1; return x->x < y->x ? -1 : x->x > y->x ? 1 : 0;
}
static void pd_emit_page(DPage *pg, ChunkList *l) {
    if (!l->n) return; qsort(l->c, l->n, sizeof(Chunk), ch_cmp);
    int i = 0;
    while (i < l->n) {
        CBuf line = { 0 }; Chunk *f = &l->c[i]; double x0 = f->x, y0 = f->y, sz = f->size, endx = f->x; int prevlen = 0; int j = i;
        for (; j < l->n; j++) {
            Chunk *c = &l->c[j]; if (fabs(c->y - y0) > sz * 0.5) break;
            if (j > i) { double gap = c->x - endx; int need = 0;
                if (line.n && line.s[line.n - 1] != ' ' && c->t[0] != ' ') { if (prevlen <= 1 && c->len <= 1) need = gap > c->size * 0.4; else need = gap > c->size * 0.12; }
                if (gap < -c->size * 3) { /* new column on the same baseline */ need = 1; }
                if (need) cb_addc(&line, ' '); }
            cb_adds(&line, c->t); endx = c->x + c->len * c->size * 0.5; prevlen = c->len;
        }
        while (line.n && line.s[line.n - 1] == ' ') line.s[--line.n] = 0;
        if (line.n) { DBlock *b = page_add(pg, B_ABS, line.s, line.n); b->x = x0; b->y = y0 - sz; b->size = sz; }
        free(line.s); i = j > i ? j : i + 1;
    }
}
static void pd_page(Pdf *pf, Doc *d, const u8 *ps, const u8 *pe, const u8 *res_s, const u8 *res_e, double *mb, int *pageno) {
    char title[32]; snprintf(title, sizeof title, "Page %d", ++*pageno); DPage *pg = doc_newpage(d, title);
    double box[4] = { mb[0], mb[1], mb[2], mb[3] }; const u8 *bs, *be;
    if (pd_get(pf, ps, pe, "MediaBox", &bs, &be)) { const u8 *q = bs + 1; for (int i = 0; i < 4; i++) { box[i] = pd_num(q, be); q = pd_ws(q, be); q = pd_skip(q, be); } }
    pg->pw = box[2] - box[0]; pg->ph = box[3] - box[1]; if (pg->pw < 10 || pg->ph < 10) { pg->pw = 612; pg->ph = 792; }
    const u8 *rs = res_s, *re = res_e, *x, *y; if (pd_get(pf, ps, pe, "Resources", &x, &y)) { rs = x; re = y; }
    FontSlot fs[64]; int nf = 0;
    if (rs) { const u8 *fds, *fde; if (pd_get(pf, rs, re, "Font", &fds, &fde)) {
        const u8 *q = pd_ws(fds, fde); if (q + 1 < fde && q[0] == '<' && q[1] == '<') { q += 2;
            while (nf < 64) { q = pd_ws(q, fde); if (q >= fde || *q == '>') break; if (*q != '/') { q = pd_skip(q, fde); continue; }
                const u8 *ks = q + 1, *k2 = ks; while (k2 < fde && !pd_space(*k2) && !pd_delim(*k2)) k2++;
                const u8 *vs = pd_ws(k2, fde), *ve = pd_skip(vs, fde); int num = 0; const u8 *os, *oe; static char names[64][64];
                if (pd_isref(vs, ve, &num) && pd_resolve(pf, vs, ve, &os, &oe)) { size_t l = (size_t)(k2 - ks); if (l > 63) l = 63; memcpy(names[nf], ks, l); names[nf][l] = 0; fs[nf].name = names[nf]; fs[nf].f = pd_font(pf, num, os, oe); nf++; }
                else if (vs + 1 < ve && vs[0] == '<') { size_t l = (size_t)(k2 - ks); if (l > 63) l = 63; memcpy(names[nf], ks, l); names[nf][l] = 0; fs[nf].name = names[nf]; fs[nf].f = pd_font(pf, -(nf + 1), vs, ve); nf++; }
                q = ve; } } } }
    /* contents */
    const u8 *cs, *ce; ChunkList cl = { 0 };
    if (pd_dget(ps, pe, "Contents", &cs, &ce)) {
        const u8 *items[64][2]; int ni = 0; const u8 *a = pd_ws(cs, ce);
        if (*a == '[') { a++; while (ni < 64) { a = pd_ws(a, ce); if (a >= ce || *a == ']') break; const u8 *ve = pd_skip(a, ce); const u8 *os, *oe; if (pd_resolve(pf, a, ve, &os, &oe)) { items[ni][0] = os; items[ni][1] = oe; ni++; } a = ve; } }
        else { const u8 *os, *oe; if (pd_resolve(pf, cs, ce, &os, &oe)) { items[0][0] = os; items[0][1] = oe; ni = 1; } }
        CBuf all = { 0 };
        for (int i = 0; i < ni; i++) { u8 *dec; size_t dn; if (!pd_stream(pf, items[i][0], items[i][1], &dec, &dn) && dec) { cb_add(&all, (const char *)dec, dn); cb_addc(&all, '\n'); free(dec); } }
        if (all.n) pd_run(pf, (const u8 *)all.s, all.n, fs, nf, &cl, pg->ph);
        free(all.s);
    }
    pd_emit_page(pg, &cl); for (int i = 0; i < cl.n; i++) free(cl.c[i].t); free(cl.c);
}
static void pd_walk(Pdf *pf, Doc *d, const u8 *ns, const u8 *ne, const u8 *rs, const u8 *re, double *mb, int *pageno, int depth) {
    if (depth > 24 || d->npg > 3000) return;
    const u8 *ks, *ke; const u8 *r2s = rs, *r2e = re, *x, *y; double box[4] = { mb[0], mb[1], mb[2], mb[3] };
    if (pd_get(pf, ns, ne, "Resources", &x, &y)) { r2s = x; r2e = y; }
    if (pd_get(pf, ns, ne, "MediaBox", &x, &y)) { const u8 *q = x + 1; for (int i = 0; i < 4; i++) { box[i] = pd_num(q, y); q = pd_ws(q, y); q = pd_skip(q, y); } }
    if (pd_dget(ns, ne, "Kids", &ks, &ke)) {
        const u8 *a = pd_ws(ks, ke); const u8 *os, *oe; if (*a != '[') { if (pd_resolve(pf, ks, ke, &os, &oe)) a = pd_ws(os, oe), ke = oe; }
        if (*a == '[') { a++; while (a < ke) { a = pd_ws(a, ke); if (a >= ke || *a == ']') break; const u8 *ve = pd_skip(a, ke); if (pd_resolve(pf, a, ve, &os, &oe)) pd_walk(pf, d, os, oe, r2s, r2e, box, pageno, depth + 1); a = ve; } }
    } else { PFont *dummy = NULL; (void)dummy; pd_page(pf, d, ns, ne, r2s, r2e, box, pageno); }
}
static int pdf_load(const u8 *data, size_t n, Doc *d) {
    memset(d, 0, sizeof *d); d->kind = DOC_PDF; Pdf pf; memset(&pf, 0, sizeof pf); pf.d = data; pf.n = n;
    if (n < 16 || memcmp(data, "%PDF", 4)) { snprintf(d->err, sizeof d->err, "Not a PDF file"); return -1; }
    pd_scan(&pf);
    if (pd_find(data, data + (n > 4000000 ? 4000000 : n), "/Encrypt") && pd_find(data, data + n, "/Encrypt ")) { /* encrypted? only flag when trailer references it */ }
    int root = -1, pagesobj = -1;
    for (int i = 0; i < pf.ntab; i++) { PRef r = pf.tab[i]; if (!r.p) continue; const u8 *ts, *te;
        if (pd_dget(r.p, r.e, "Type", &ts, &te) && te - ts >= 8 && !memcmp(ts, "/Catalog", 8)) { const u8 *vs, *ve; if (pd_dget(r.p, r.e, "Pages", &vs, &ve) && pd_isref(vs, ve, &pagesobj)) { root = i; } } }
    (void)root;
    if (pagesobj < 0 || pagesobj >= pf.ntab || !pf.tab[pagesobj].p) {
        /* fallback: any /Type /Pages without parent */
        for (int i = 0; i < pf.ntab; i++) { PRef r = pf.tab[i]; if (!r.p) continue; const u8 *ts, *te, *ps, *pe; if (pd_dget(r.p, r.e, "Type", &ts, &te) && te - ts >= 6 && !memcmp(ts, "/Pages", 6) && !pd_dget(r.p, r.e, "Parent", &ps, &pe)) { pagesobj = i; break; } }
    }
    if (pagesobj < 0) { snprintf(d->err, sizeof d->err, "No pages found (encrypted or damaged PDF)"); }
    else { double mb[4] = { 0, 0, 612, 792 }; int pn = 0; pd_walk(&pf, d, pf.tab[pagesobj].p, pf.tab[pagesobj].e, NULL, NULL, mb, &pn, 0); }
    for (int i = 0; i < pf.nfonts; i++) free(pf.fonts[i].m);
    for (int i = 0; i < pf.nkeep; i++) free(pf.keep[i]); free(pf.keep); free(pf.tab);
    if (!d->npg && !d->err[0]) snprintf(d->err, sizeof d->err, "No readable pages");
    return d->npg ? 0 : -1;
}


static WCHAR g_logpath[MAX_PATH];
static int ON_WINE = 0;
static void fm_log(const char *fmt, ...) {
    FILE *f = _wfopen(g_logpath, L"ab"); if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d INFO ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a); fputc('\n', f); fclose(f);
}
static void log_init(void) {
    WCHAR t[MAX_PATH]; DWORD n = GetEnvironmentVariableW(L"TEMP", t, MAX_PATH);
    if (!n || n >= MAX_PATH) lstrcpyW(t, L"C:\\");
    wfmt(g_logpath, MAX_PATH, L"%ls%lswinshell_fm.log", t, (t[lstrlenW(t) - 1] == '\\') ? L"" : L"\\");
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (GetFileAttributesExW(g_logpath, GetFileExInfoStandard, &d) && d.nFileSizeLow > 1000000) {
        WCHAR o[MAX_PATH]; wfmt(o, MAX_PATH, L"%ls.1", g_logpath);
        MoveFileExW(g_logpath, o, MOVEFILE_REPLACE_EXISTING);
    }
}
static void detect_wine(void) {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    if (nt && GetProcAddress(nt, "wine_get_version")) { ON_WINE = 1; return; }
    WCHAR b[8];
    if (GetEnvironmentVariableW(L"WINEPREFIX", b, 8) || GetEnvironmentVariableW(L"WINELOADER", b, 8) ||
        GetEnvironmentVariableW(L"WINEARCH", b, 8)) ON_WINE = 1;
}

/* ========================================================================== */
/* colour helpers                                                             */
/* ========================================================================== */
#define RGBH(x) RGB(((x) >> 16) & 255, ((x) >> 8) & 255, (x) & 255)
static COLORREF mixc(COLORREF a, COLORREF b, double t) {
    return RGB((int)(GetRValue(a) * (1 - t) + GetRValue(b) * t),
               (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t),
               (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t));
}
static COLORREF shadec(COLORREF c, double f) {
    int r = (int)(GetRValue(c) * f), g = (int)(GetGValue(c) * f), b = (int)(GetBValue(c) * f);
    return RGB(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
}
static double lumc(COLORREF c) { return 0.299 * GetRValue(c) + 0.587 * GetGValue(c) + 0.114 * GetBValue(c); }
static COLORREF contrast(COLORREF bg) { return lumc(bg) < 140 ? RGB(255, 255, 255) : RGB(0, 0, 0); }
static COLORREF hex_color(const WCHAR *t, COLORREF def) {
    if (!t) return def; if (*t == '#') t++;
    if (lstrlenW(t) < 6) return def;
    WCHAR *e; WCHAR b[7]; lstrcpynW(b, t, 7); u32 v = (u32)wcstoul(b, &e, 16);
    if (*e) return def; return RGBH(v);
}

/* ========================================================================== */
/* CONFIG (JSON, shares file format with the Python version)                  */
/* ========================================================================== */
typedef struct { WCHAR k[64]; WCHAR *raw; } Extra;
typedef struct {
    WCHAR theme[16], accent[16], font[64], view[16], sort[16], last_dir[MAX_PATH];
    WCHAR os_style[16], style_accent[16], sort_dirs[8];
    int font_size, icon_size, preview_width, search_limit, window_w, window_h, window_x, window_y, session_cur;
    double scale;
    int pv_embed, show_hidden, show_preview, asc, restore_session, style_dark, style_fonts, search_subfolders;
    int autostart_enabled, run_at_login, thumbnails;
    WCHAR doc_font[64], search_ext[64];
    int show_tree, checkboxes, thumb_img, thumb_vid, thumb_gfx, drag_drop, rubber, admin_menu, video_mode, pv_zoom, ribbon_open, ribbon_tab, auto_class, about_day, show_counts, nav_col;
    int pvsz0, pvsz1, pvsz2, pvsz3, pvsz4, pvsz5, pvsz6, pvsz7;
    SL free_rects, view_locks, quick, favorites, pins, recent_folders, recent_files, session_tabs, pinned_tabs, autostart_apps;
    SL doc_fonts, search_hist, search_pins, folder_colors, icon_map, assoc;
    int gs_confirm, arc_dialogs, autoadapt, menu_icons, arc_list, gs_auto, arc_max, lazy_icons, pv_min_info, use_7z, auto_scan;
    WCHAR tool_7z[MAX_PATH], tool_rar[MAX_PATH], gs_dir[MAX_PATH], wlb_dir[MAX_PATH], band_ord[8], rib_ord[16];
    int confirm_ops, recycle, dbl_up, drag_margin, ext_icons, pc_tiles, pv_limit_mb, nav_right, hide_apps_sys, pv_dock;
    WCHAR apps_title[32], video_player[MAX_PATH], layout_name[32];
    SL apps, apps_hide, shortcuts, layout_cur, layouts, trash_idx, games, assoc_prev, ctx_off, ctx_order, nav_hide, nav_order, btn_icons, ext_types, wlbs;
    int always_tabs, pv_same, pv_types, grid_gap, grid_pad, list_drag, arc_browse, max_jobs, video_engine, vid_flip;   /* batch 11 (video_engine: 0 auto, 1 frames only, 2 window only) */
    SL btn_tints, rb_cust;
    Extra *extra; int nextra;
} Cfg;
static Cfg C;
#define NAVO(i) (((C.nav_col) >> (i)) & 1)
#define TABS_ON() (S.ntabs > 1 || C.always_tabs)   /* the folder-tab bar: always shown (default) or only with 2+ tabs */   /* nav block collapsed flag */
static WCHAR CONFIG_DIR[MAX_PATH], CONFIG_PATH[MAX_PATH];

enum { FT_STR, FT_INT, FT_BOOL, FT_DBL, FT_LIST };
typedef struct { const WCHAR *key; int type; size_t off; int cap; } Field;
#define FLD_S(k, m) { L##k, FT_STR, offsetof(Cfg, m), (int)(sizeof(((Cfg *)0)->m) / sizeof(WCHAR)) }
#define FLD_I(k, m) { L##k, FT_INT, offsetof(Cfg, m), 0 }
#define FLD_B(k, m) { L##k, FT_BOOL, offsetof(Cfg, m), 0 }
#define FLD_D(k, m) { L##k, FT_DBL, offsetof(Cfg, m), 0 }
#define FLD_L(k, m) { L##k, FT_LIST, offsetof(Cfg, m), 0 }
static const Field CFG_FIELDS[] = {
    FLD_S("theme", theme), FLD_S("accent", accent), FLD_S("font", font), FLD_I("font_size", font_size), FLD_D("scale", scale),
    FLD_S("view", view), FLD_B("show_hidden", show_hidden), FLD_I("icon_size", icon_size), FLD_B("show_preview", show_preview),
    FLD_I("preview_width", preview_width), FLD_L("quick", quick), FLD_L("view_locks", view_locks), FLD_L("free_rects", free_rects), FLD_B("pv_embed", pv_embed), FLD_L("favorites", favorites), FLD_L("pins", pins), FLD_S("sort", sort),
    FLD_B("asc", asc), FLD_S("last_dir", last_dir), FLD_I("window_w", window_w), FLD_I("window_h", window_h),
    FLD_I("window_x", window_x), FLD_I("window_y", window_y), FLD_L("recent_folders", recent_folders),
    FLD_L("recent_files", recent_files), FLD_B("restore_session", restore_session), FLD_L("session_tabs", session_tabs),
    FLD_I("session_cur", session_cur), FLD_L("pinned_tabs", pinned_tabs), FLD_S("os_style", os_style),
    FLD_B("style_dark", style_dark), FLD_S("style_accent", style_accent), FLD_B("style_fonts", style_fonts),
    FLD_B("search_subfolders", search_subfolders), FLD_I("search_limit", search_limit),
    FLD_B("autostart_enabled", autostart_enabled), FLD_L("autostart_apps", autostart_apps),
    FLD_B("run_at_login", run_at_login), FLD_B("thumbnails", thumbnails), FLD_S("sort_dirs", sort_dirs),
    FLD_S("doc_font", doc_font), FLD_S("search_ext", search_ext), FLD_B("show_tree", show_tree), FLD_B("checkboxes", checkboxes),
    FLD_B("thumb_img", thumb_img), FLD_B("thumb_vid", thumb_vid), FLD_B("thumb_gfx", thumb_gfx), FLD_B("drag_drop", drag_drop),
    FLD_B("rubber", rubber), FLD_B("admin_menu", admin_menu), FLD_I("video_mode", video_mode), FLD_I("pv_zoom", pv_zoom),
    FLD_B("ribbon_open", ribbon_open), FLD_I("ribbon_tab", ribbon_tab), FLD_B("auto_class", auto_class), FLD_I("about_day", about_day), FLD_I("nav_col", nav_col),
    FLD_B("show_counts", show_counts), FLD_I("pvsz_text", pvsz0), FLD_I("pvsz_image", pvsz1), FLD_I("pvsz_video", pvsz2), FLD_I("pvsz_pdf", pvsz3),
    FLD_I("pvsz_word", pvsz4), FLD_I("pvsz_excel", pvsz5), FLD_I("pvsz_ppt", pvsz6), FLD_I("pvsz_archive", pvsz7),
    FLD_B("always_tabs", always_tabs), FLD_B("pv_same", pv_same), FLD_I("pv_types", pv_types), FLD_I("grid_gap", grid_gap), FLD_I("grid_pad", grid_pad), FLD_B("list_drag", list_drag), FLD_B("arc_browse", arc_browse), FLD_I("max_jobs", max_jobs), FLD_I("video_engine", video_engine), FLD_B("vid_flip", vid_flip), FLD_L("btn_tints", btn_tints), FLD_L("rb_cust", rb_cust),
    FLD_L("doc_fonts", doc_fonts), FLD_L("search_hist", search_hist), FLD_L("search_pins", search_pins),
    FLD_L("folder_colors", folder_colors), FLD_L("icon_map", icon_map), FLD_L("assoc", assoc),
    FLD_B("confirm_ops", confirm_ops), FLD_B("recycle", recycle), FLD_B("dbl_up", dbl_up), FLD_I("drag_margin", drag_margin), FLD_B("ext_icons", ext_icons),
    FLD_B("pc_tiles", pc_tiles), FLD_I("pv_limit_mb", pv_limit_mb), FLD_B("nav_right", nav_right), FLD_I("pv_dock", pv_dock), FLD_B("hide_apps_sys", hide_apps_sys),
    FLD_S("apps_title", apps_title), FLD_S("video_player", video_player), FLD_S("layout_name", layout_name),
    FLD_L("apps", apps), FLD_L("apps_hide", apps_hide), FLD_L("shortcuts", shortcuts), FLD_L("layout_cur", layout_cur), FLD_L("layouts", layouts), FLD_L("trash_idx", trash_idx), FLD_L("games", games), FLD_L("assoc_prev", assoc_prev), FLD_L("ctx_off", ctx_off), FLD_L("ctx_order", ctx_order), FLD_L("nav_hide", nav_hide), FLD_L("nav_order", nav_order), FLD_L("btn_icons", btn_icons), FLD_L("ext_types", ext_types), FLD_L("wlbs", wlbs),
    FLD_B("gs_confirm", gs_confirm), FLD_B("arc_max", arc_max), FLD_B("use_7z", use_7z), FLD_B("auto_scan", auto_scan), FLD_B("lazy_icons", lazy_icons), FLD_B("arc_dialogs", arc_dialogs), FLD_B("autoadapt", autoadapt), FLD_B("menu_icons", menu_icons), FLD_B("arc_list", arc_list), FLD_B("gs_auto", gs_auto), FLD_S("tool_7z", tool_7z), FLD_S("tool_rar", tool_rar), FLD_S("gs_dir", gs_dir), FLD_S("wlb_dir", wlb_dir), FLD_S("band_ord", band_ord), FLD_S("rib_ord", rib_ord),
};
#define NFIELDS ARRLEN(CFG_FIELDS)

static void cfg_defaults(void) {
    for (int i = 0; i < C.nextra; i++) free(C.extra[i].raw);
    free(C.extra);
    SL *lists[] = { &C.favorites, &C.pins, &C.recent_folders, &C.recent_files, &C.session_tabs, &C.pinned_tabs, &C.autostart_apps,
                    &C.doc_fonts, &C.search_hist, &C.search_pins, &C.folder_colors, &C.icon_map, &C.assoc,
                    &C.apps, &C.apps_hide, &C.shortcuts, &C.layout_cur, &C.layouts, &C.trash_idx, &C.games, &C.assoc_prev, &C.ctx_off, &C.ctx_order, &C.nav_hide, &C.nav_order, &C.btn_icons, &C.ext_types, &C.wlbs, &C.quick, &C.view_locks, &C.free_rects, &C.btn_tints, &C.rb_cust };
    enum { NLISTS = 33 };
    SL keep[NLISTS];
    for (int i = 0; i < NLISTS; i++) { sl_clear(lists[i]); keep[i] = *lists[i]; }
    memset(&C, 0, sizeof C);
    for (int i = 0; i < NLISTS; i++) *lists[i] = keep[i];
    scpy(C.theme, 16, L"dark"); scpy(C.accent, 16, L"#0078D4"); scpy(C.font, 64, L"Segoe UI");
    C.font_size = 14; C.scale = 1.0; scpy(C.view, 16, L"details"); C.icon_size = 64;
    C.show_preview = 0; C.preview_width = 220;   /* heavy features start OFF; Settings > Performance turns them on */ scpy(C.sort, 16, L"name"); C.asc = 1;
    C.window_w = 1180; C.window_h = 720; C.window_x = CFG_UNSET; C.window_y = CFG_UNSET;
    C.pv_embed = 1; C.restore_session = 1; scpy(C.os_style, 16, L"win10"); C.style_fonts = 1; C.search_subfolders = 0;
    C.search_limit = 20000; C.thumbnails = 0; scpy(C.sort_dirs, 8, L"first");
    C.checkboxes = 1; C.thumb_img = 1; C.thumb_vid = 1; C.thumb_gfx = 1; C.drag_drop = 1; C.rubber = 1; C.admin_menu = 1;
    C.video_mode = 0; C.pv_zoom = 100; C.ribbon_open = 1; C.ribbon_tab = 1; C.auto_class = 1; C.show_counts = 0; C.nav_col = 2;   /* Recent starts collapsed (bit 1) */
    C.always_tabs = 1; C.pv_same = 1; C.pv_types = 0x7FFF; C.grid_gap = 10; C.grid_pad = 12; C.list_drag = 0; C.arc_browse = 0; C.max_jobs = 4; C.video_engine = 0; C.vid_flip = 0;
    C.pvsz0 = C.pvsz1 = C.pvsz2 = C.pvsz3 = C.pvsz4 = C.pvsz5 = C.pvsz6 = C.pvsz7 = 0;   /* every preview type starts at the minimum width */
    scpy(C.band_ord, 8, L"SNT"); scpy(C.rib_ord, 16, L"0123456789"); C.gs_confirm = 1; C.lazy_icons = 1; C.use_7z = 1; C.auto_scan = 1; C.arc_dialogs = 1; C.menu_icons = 1; C.gs_auto = 1; scpy(C.gs_dir, MAX_PATH, L"D:\\Games\\Backups\\"); C.confirm_ops = 1; C.recycle = 1; C.dbl_up = 1; C.drag_margin = 48; C.ext_icons = 1; C.pc_tiles = 1; C.pv_limit_mb = 40; scpy(C.apps_title, 32, L"Computer");
}

/* --- tiny JSON reader (operates on UTF-16) --- */
static const WCHAR *js_ws(const WCHAR *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }
static const WCHAR *js_str(const WCHAR *p, WCHAR *out, int cap) {
    int n = 0; p++;
    while (*p && *p != '"') {
        WCHAR c = *p++;
        if (c == '\\') {
            c = *p++;
            switch (c) {
            case 'n': c = '\n'; break; case 't': c = '\t'; break; case 'r': c = '\r'; break;
            case 'b': c = '\b'; break; case 'f': c = '\f'; break;
            case 'u': { unsigned v = 0; for (int i = 0; i < 4 && *p; i++) { WCHAR h = *p++;
                        v = v * 16 + (h >= '0' && h <= '9' ? h - '0' : (h | 32) - 'a' + 10); } c = (WCHAR)v; } break;
            default: break;
            }
        }
        if (out && n < cap - 1) out[n++] = c;
    }
    if (*p == '"') p++;
    if (out) out[n] = 0;
    return p;
}
static const WCHAR *js_skip(const WCHAR *p) {
    p = js_ws(p);
    if (*p == '"') return js_str(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int d = 0;
        do {
            if (*p == '"') { p = js_str(p, NULL, 0); continue; }
            if (*p == '{' || *p == '[') d++; else if (*p == '}' || *p == ']') d--;
            p++;
        } while (*p && d > 0);
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') p++;
    return p;
}
static const WCHAR *js_num(const WCHAR *p, double *v, int *isnull) {
    p = js_ws(p); *isnull = 0; *v = 0;
    if (!wcsncmp(p, L"true", 4)) { *v = 1; return p + 4; }
    if (!wcsncmp(p, L"false", 5)) { return p + 5; }
    if (!wcsncmp(p, L"null", 4)) { *isnull = 1; return p + 4; }
    WCHAR *e; double d = wcstod(p, &e);
    if (e == p) { *isnull = 1; return js_skip(p); }
    *v = d; return e;
}
static void cfg_parse(const WCHAR *p) {
    p = js_ws(p); if (*p != '{') return; p++;
    for (;;) {
        p = js_ws(p);
        if (*p == '}' || !*p) break;
        if (*p == ',') { p++; continue; }
        if (*p != '"') break;
        WCHAR key[64]; p = js_str(p, key, 64); p = js_ws(p); if (*p == ':') p++; p = js_ws(p);
        const Field *f = NULL;
        for (int i = 0; i < (int)NFIELDS; i++) if (!wcscmp(CFG_FIELDS[i].key, key)) { f = &CFG_FIELDS[i]; break; }
        if (!f) {
            const WCHAR *e = js_skip(p);
            C.extra = (Extra *)realloc(C.extra, (C.nextra + 1) * sizeof(Extra));
            Extra *x = &C.extra[C.nextra++]; scpy(x->k, 64, key);
            int n = (int)(e - p); x->raw = (WCHAR *)malloc((n + 1) * sizeof(WCHAR)); memcpy(x->raw, p, n * sizeof(WCHAR)); x->raw[n] = 0;
            p = e; continue;
        }
        u8 *base = (u8 *)&C + f->off;
        if (f->type == FT_STR) {
            if (*p == '"') p = js_str(p, (WCHAR *)base, f->cap); else p = js_skip(p);
        } else if (f->type == FT_LIST) {
            SL *l = (SL *)base;
            if (*p == '[') {
                sl_clear(l); p++;
                for (;;) {
                    p = js_ws(p);
                    if (*p == ']' || !*p) { if (*p) p++; break; }
                    if (*p == ',') { p++; continue; }
                    if (*p == '"') { WCHAR t[MAX_PATH]; p = js_str(p, t, MAX_PATH); sl_add(l, t); }
                    else p = js_skip(p);
                }
            } else p = js_skip(p);
        } else {
            double v; int nl; p = js_num(p, &v, &nl);
            if (!nl) {
                if (f->type == FT_DBL) *(double *)base = v; else *(int *)base = (int)v;
            }
        }
    }
}
static WCHAR *read_text_file(const WCHAR *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD sz = GetFileSize(h, NULL), rd = 0;
    if (sz == INVALID_FILE_SIZE || sz > 64u << 20) { CloseHandle(h); return NULL; }
    char *buf = (char *)malloc(sz + 1); ReadFile(h, buf, sz, &rd, NULL); CloseHandle(h);
    char *s = buf; int n = (int)rd;
    if (n >= 3 && (u8)s[0] == 0xEF && (u8)s[1] == 0xBB && (u8)s[2] == 0xBF) { s += 3; n -= 3; }
    int w = MultiByteToWideChar(CP_UTF8, 0, s, n, NULL, 0);
    WCHAR *out = (WCHAR *)malloc((w + 1) * sizeof(WCHAR));
    MultiByteToWideChar(CP_UTF8, 0, s, n, out, w); out[w] = 0; free(buf); return out;
}
static int write_utf8_file(const WCHAR *path, const WCHAR *w, int n) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w, n, NULL, 0, NULL, NULL);
    char *b = (char *)malloc(len + 1); WideCharToMultiByte(CP_UTF8, 0, w, n, b, len, NULL, NULL);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    int ok = 0;
    if (h != INVALID_HANDLE_VALUE) { DWORD wr; ok = WriteFile(h, b, len, &wr, NULL) && wr == (DWORD)len; CloseHandle(h); }
    free(b); return ok;
}
static void cfg_validate(void);
static int g_viewer;                 /* running as the stand-alone Viewer app: never write the shared settings */
static WCHAR g_vfile[MAX_PATH];     /* the file shown by the Viewer */
/* ---- locked folder views: a folder keeps its own view / sort / icon size ("path|view|sort|dirs|asc|iconsize|thumbs") ---- */
typedef struct { WCHAR view[16], sort[16], dirs[8]; int asc, isz, thumbs; } VLS;
static int g_vl_on; static VLS g_vl_base;   /* g_vl_on: the current folder shows its locked view; g_vl_base: the normal view to go back to */
static void vl_get(VLS *v) { scpy(v->view, 16, C.view); scpy(v->sort, 16, C.sort); scpy(v->dirs, 8, C.sort_dirs); v->asc = C.asc; v->isz = C.icon_size; v->thumbs = C.thumbnails; }
static void vl_set(const VLS *v) { scpy(C.view, 16, v->view); scpy(C.sort, 16, v->sort); scpy(C.sort_dirs, 8, v->dirs); C.asc = v->asc; C.icon_size = v->isz; C.thumbnails = v->thumbs; }
static int vl_find(const WCHAR *path) {
    if (!path || !path[0]) return -1; int l = lstrlenW(path); while (l > 3 && (path[l - 1] == '\\' || path[l - 1] == '/')) l--;
    for (int i = 0; i < C.view_locks.n; i++) { const WCHAR *s = C.view_locks.v[i]; const WCHAR *bar = wcschr(s, '|'); if (bar && (int)(bar - s) == l && !_wcsnicmp(s, path, l)) return i; }
    return -1;
}
static int vl_parse(const WCHAR *s, VLS *v) {
    WCHAR b[MAX_PATH + 120]; scpy(b, MAX_PATH + 120, s); WCHAR *f[7]; int n = 0; f[n++] = b; for (WCHAR *q = b; *q && n < 7; q++) if (*q == '|') { *q = 0; f[n++] = q + 1; }
    if (n < 7) return 0; scpy(v->view, 16, f[1]); scpy(v->sort, 16, f[2]); scpy(v->dirs, 8, f[3]); v->asc = _wtoi(f[4]); v->isz = _wtoi(f[5]); v->thumbs = _wtoi(f[6]);
    if (wcscmp(v->view, L"details") && wcscmp(v->view, L"icons") && wcscmp(v->view, L"tiles")) scpy(v->view, 16, L"details");
    if (wcscmp(v->sort, L"name") && wcscmp(v->sort, L"date") && wcscmp(v->sort, L"type") && wcscmp(v->sort, L"size")) scpy(v->sort, 16, L"name");
    if (wcscmp(v->dirs, L"first") && wcscmp(v->dirs, L"last") && wcscmp(v->dirs, L"mixed")) scpy(v->dirs, 8, L"first"); if (v->isz < 16 || v->isz > 256) v->isz = 64; return 1;
}
static void vl_apply(const WCHAR *path) {   /* called whenever a folder / tab is shown: locked folders get their own view, others the normal one */
    int i = vl_find(path); VLS v;
    if (i >= 0 && vl_parse(C.view_locks.v[i], &v)) { if (!g_vl_on) { vl_get(&g_vl_base); g_vl_on = 1; } vl_set(&v); return; }
    if (g_vl_on) { vl_set(&g_vl_base); g_vl_on = 0; }
}
static void vl_lock(const WCHAR *path) {   /* lock (or update) the view the folder shows now */
    VLS v; vl_get(&v); WCHAR e[MAX_PATH + 120]; wfmt(e, MAX_PATH + 120, L"%ls|%ls|%ls|%ls|%d|%d|%d", path, v.view, v.sort, v.dirs, v.asc, v.isz, v.thumbs);
    int i = vl_find(path); if (i >= 0) { free(C.view_locks.v[i]); C.view_locks.v[i] = wdup(e); } else sl_add(&C.view_locks, e); if (!g_vl_on) { g_vl_base = v; g_vl_on = 1; }
}
static void vl_unlock(const WCHAR *path) { int i = vl_find(path); if (i >= 0) sl_del(&C.view_locks, i); if (g_vl_on) { vl_set(&g_vl_base); g_vl_on = 0; } }
static void cfg_save(void) {
    if (g_viewer) return; VLS vl_cur; int vl_was = g_vl_on; if (vl_was) { vl_get(&vl_cur); vl_set(&g_vl_base); }   /* the file keeps the normal view, not a folder's locked one */
    SB b = { 0 }; sb_add(&b, L"{\n");
    for (int i = 0; i < (int)NFIELDS; i++) {
        const Field *f = &CFG_FIELDS[i]; u8 *base = (u8 *)&C + f->off;
        sb_add(&b, L"  "); sb_jstr(&b, f->key); sb_add(&b, L": ");
        if (f->type == FT_STR) sb_jstr(&b, (WCHAR *)base);
        else if (f->type == FT_BOOL) sb_add(&b, *(int *)base ? L"true" : L"false");
        else if (f->type == FT_INT) { int v = *(int *)base; if (v == CFG_UNSET) sb_add(&b, L"null"); else sb_addf(&b, L"%d", v); }
        else if (f->type == FT_DBL) sb_addf(&b, L"%g", *(double *)base);
        else {
            SL *l = (SL *)base;
            if (!l->n) sb_add(&b, L"[]");
            else { sb_add(&b, L"[\n"); for (int k = 0; k < l->n; k++) { sb_add(&b, L"    "); sb_jstr(&b, l->v[k]); sb_add(&b, k + 1 < l->n ? L",\n" : L"\n"); } sb_add(&b, L"  ]"); }
        }
        sb_add(&b, (i + 1 < (int)NFIELDS || C.nextra) ? L",\n" : L"\n");
    }
    for (int i = 0; i < C.nextra; i++) {
        sb_add(&b, L"  "); sb_jstr(&b, C.extra[i].k); sb_add(&b, L": "); sb_add(&b, C.extra[i].raw);
        sb_add(&b, i + 1 < C.nextra ? L",\n" : L"\n");
    }
    sb_add(&b, L"}\n");
    if (!write_utf8_file(CONFIG_PATH, b.s, b.n)) fm_log("cfg save failed");
    free(b.s); if (vl_was) vl_set(&vl_cur);
}
static void cfg_init_paths(void) {
    WCHAR pd[MAX_PATH];
    if (!GetEnvironmentVariableW(L"PROGRAMDATA", pd, MAX_PATH)) lstrcpyW(pd, L"C:\\ProgramData");
    wfmt(CONFIG_DIR, MAX_PATH, L"%ls\\WinShell", pd);
    wfmt(CONFIG_PATH, MAX_PATH, L"%ls\\fm_config.json", CONFIG_DIR);
}
static void cfg_load(void) {
    cfg_defaults();
    SHCreateDirectoryExW(NULL, CONFIG_DIR, NULL);
    WCHAR *t = read_text_file(CONFIG_PATH);
    if (t) { cfg_parse(t); free(t); }
    cfg_validate();
    cfg_save();
}

/* ========================================================================== */
/* THEMES / PALETTE / OS STYLES                                               */
/* ========================================================================== */
typedef struct { const WCHAR *name; u32 bg, alt; int dark; } Theme;
static const Theme FM_THEMES[] = {
    { L"light", 0xFFFFFF, 0xF3F3F3, 0 }, { L"dark", 0x202020, 0x2B2B2B, 1 },
    { L"amoled", 0x000000, 0x101010, 1 }, { L"midnight", 0x121826, 0x1B2438, 1 },
    { L"ocean", 0x0F2837, 0x17384B, 1 }, { L"nord", 0x2E3440, 0x3B4252, 1 },
};
#define NTHEMES ARRLEN(FM_THEMES)
static const Theme *theme_by_name(const WCHAR *n) {
    for (int i = 0; i < (int)NTHEMES; i++) if (wieq(FM_THEMES[i].name, n)) return &FM_THEMES[i];
    return &FM_THEMES[1];
}
static const WCHAR *FM_ACCENTS[] = { L"#0078D4", L"#15A6F0", L"#E95420", L"#8FA876", L"#3498DB", L"#0A64DC", L"#E81123", L"#8E5BD8" };

typedef struct {
    COLORREF dark, bg, alt, text, dim, line, accent, border, hover, sel, cap, cap_text, input, input_border;
    COLORREF btn, btn_press, btn_border, sb_track, sb_thumb, side, tool, status, cap2, nav_sel, nav_sel_text;
    COLORREF sel_text, zebra, hdr_bg, hdr;
} Pal;

static void palette_core(Pal *p, COLORREF bg, COLORREF alt, COLORREF text, int dark, COLORREF acc) {
    COLORREF black = RGB(0, 0, 0);
    memset(p, 0, sizeof *p);
    p->dark = dark; p->bg = bg; p->alt = alt; p->text = text; p->accent = acc;
    p->dim = mixc(text, bg, 0.42); p->line = mixc(bg, text, 0.16); p->border = mixc(bg, text, 0.28);
    if (dark) {
        p->hover = mixc(bg, text, 0.14); p->sel = mixc(bg, acc, 0.42); p->cap = mixc(bg, black, 0.10);
        p->input = mixc(bg, text, 0.08); p->input_border = mixc(bg, text, 0.30);
        p->btn = mixc(bg, text, 0.12); p->btn_border = mixc(bg, text, 0.34);
        p->sb_track = mixc(bg, black, 0.35); p->sb_thumb = mixc(bg, text, 0.28);
    } else {
        p->hover = mixc(bg, acc, 0.10); p->sel = mixc(bg, acc, 0.20); p->cap = bg; p->input = bg;
        p->input_border = mixc(bg, text, 0.24); p->btn = mixc(bg, black, 0.04); p->btn_border = mixc(bg, text, 0.24);
        p->sb_track = mixc(bg, black, 0.06); p->sb_thumb = mixc(bg, black, 0.25);
    }
    p->cap_text = contrast(p->cap); p->btn_press = mixc(bg, acc, 0.35); p->hdr = p->dim;
    p->side = alt; p->tool = bg; p->status = alt; p->cap2 = p->cap; p->nav_sel = p->sel;
    p->nav_sel_text = text; p->sel_text = text; p->zebra = bg; p->hdr_bg = bg;
}

/* colour table index: 0 bg,1 side,2 text,3 dim,4 line,5 cap,6 cap2,7 cap_text,8 tool,9 status,
   10 input,11 input_b,12 hover,13 sel,14 nav_sel,15 accent,16 zebra,17 hdr_bg */
enum { LAY_RIBBON, LAY_WIN7, LAY_HEADER, LAY_TOOLBAR, LAY_MENUBAR };
typedef struct {
    const WCHAR *key, *label, *info;
    int layout, cap_h_fm, menubar_h, tool_h, field_h, tb_btn, tb_gap, search_w, nav_w, nav_row, row_h, hdr_h, status_h, sb_w;
    int sel_solid, zebra, round, hdr_raised, nav_tree, base_dark;
    const WCHAR *font[4];
    const WCHAR *sec[4];                 /* home, recent, fav, pc */
    u32 folder;                          /* folder icon colour */
    u32 light[18]; u32 dark[18]; int has_dark;
} Style;

#define PAL_(...) { __VA_ARGS__ }
static const Style OS_STYLES[] = {
 { L"win10", L"Windows 10", L"Command bar - flat - Segoe UI", LAY_RIBBON, 32, 0, 40, 28, 34, 4, 240, 220, 24, 22, 26, 24, 17,
   0, 0, 0, 0, 1, 0, { L"Segoe UI" }, { L"Quick Access", L"Recent", L"Favorites", L"This PC" }, 0xF8D775,
   PAL_(0), PAL_(0), 1 },
 { L"win11", L"Windows 11", L"Fluent - rounded - Mica", LAY_TOOLBAR, 36, 0, 48, 32, 34, 4, 250, 230, 32, 30, 32, 28, 12,
   0, 0, 8, 0, 1, 0, { L"Segoe UI Variable Text", L"Segoe UI" }, { L"Home", L"Recent", L"Favorites", L"This PC" }, 0xFFCE4A,
   PAL_(0xFFFFFF,0xF3F3F3,0x1A1A1A,0x616161,0xE5E5E5,0xF3F3F3,0xF3F3F3,0x1A1A1A,0xFFFFFF,0xF9F9F9,0xFFFFFF,0xD0D0D0,0xEAEAEA,0xCCE4F7,0xE4E4E4,0x005FB8,0xFFFFFF,0xFFFFFF),
   PAL_(0x202020,0x2B2B2B,0xFFFFFF,0xB3B3B3,0x3A3A3A,0x2B2B2B,0x2B2B2B,0xFFFFFF,0x202020,0x272727,0x2D2D2D,0x5A5A5A,0x383838,0x2E4A63,0x3A3A3A,0x4CC2FF,0x202020,0x202020), 1 },
 { L"win7", L"Windows 7", L"Aero glass - command bar - details pane", LAY_WIN7, 30, 0, 40, 26, 28, 4, 210, 190, 22, 21, 24, 52, 17,
   0, 0, 3, 1, 1, 0, { L"Segoe UI" }, { L"Favorites", L"Recent Places", L"Libraries", L"Computer" }, 0xF0CF6A,
   PAL_(0xFFFFFF,0xFFFFFF,0x000000,0x6D6D6D,0xD9E1EC,0xBBD1EC,0xE1ECF9,0x000000,0xF1F5FB,0xF1F5FA,0xFFFFFF,0x8E9BB0,0xE6F1FD,0xCCE4FA,0xD3E6FA,0x3399FF,0xFFFFFF,0xF6F9FD),
   PAL_(0), 0 },
 { L"macos", L"macOS", L"Finder - unified toolbar", LAY_HEADER, 52, 0, 0, 28, 30, 2, 190, 200, 26, 24, 24, 28, 12,
   1, 1, 6, 0, 0, 0, { L"SF Pro Text", L"Helvetica Neue", L"Segoe UI" }, { L"Favorites", L"Recents", L"Pinned", L"Locations" }, 0x5AB8F5,
   PAL_(0xFFFFFF,0xE8E6E8,0x1D1D1F,0x86868B,0xD8D6D8,0xECEAEC,0xDEDCDE,0x3C3C43,0xECEAEC,0xF7F6F7,0xF7F6F7,0xCFCDCF,0xEDEDEF,0x0A64DC,0xCFCDD1,0x0A64DC,0xF5F5F7,0xFFFFFF),
   PAL_(0x1E1E1E,0x2A2829,0xF5F5F7,0x98989D,0x3A383A,0x3A383B,0x2F2D30,0xEDEDED,0x3A383B,0x262426,0x2C2A2D,0x4A484B,0x2E2E30,0x0A64DC,0x4A484B,0x0A64DC,0x252525,0x1E1E1E), 1 },
 { L"ubuntu", L"Ubuntu", L"Nautilus - Yaru header bar", LAY_HEADER, 48, 0, 0, 32, 32, 2, 190, 220, 30, 28, 28, 24, 12,
   1, 0, 6, 0, 0, 0, { L"Ubuntu", L"Segoe UI" }, { L"Places", L"Recent", L"Bookmarks", L"Devices" }, 0xE99A5C,
   PAL_(0xFFFFFF,0xF6F5F4,0x333333,0x7E7E7E,0xD5D3CF,0xEBEBEA,0xE1E0DF,0x333333,0xEBEBEA,0xF6F5F4,0xFFFFFF,0xCDC7C2,0xEDEBEA,0xE95420,0xE95420,0xE95420,0xFFFFFF,0xF6F5F4),
   PAL_(0x2B2B2B,0x323232,0xEEEEEC,0xA0A0A0,0x1E1E1E,0x262626,0x202020,0xEEEEEC,0x262626,0x303030,0x1F1F1F,0x4A4A4A,0x3A3A3A,0xE95420,0xE95420,0xE95420,0x2B2B2B,0x303030), 1 },
 { L"zorin", L"Zorin OS", L"Nautilus - rounded - Zorin blue", LAY_HEADER, 50, 0, 0, 32, 32, 2, 190, 220, 32, 30, 28, 26, 12,
   1, 0, 9, 0, 0, 0, { L"Inter", L"Cantarell", L"Segoe UI" }, { L"Places", L"Recent", L"Bookmarks", L"Devices" }, 0x4DB2F2,
   PAL_(0xFAFAFA,0xF1F1F1,0x2B2B2B,0x7A7A7A,0xDEDEDE,0xF4F4F4,0xECECEC,0x2B2B2B,0xF4F4F4,0xF1F1F1,0xFFFFFF,0xD4D4D4,0xE9E9E9,0x15A6F0,0x15A6F0,0x15A6F0,0xFAFAFA,0xF4F4F4),
   PAL_(0x222222,0x1B1B1B,0xEDEDED,0x9A9A9A,0x333333,0x2B2B2B,0x262626,0xEDEDED,0x2B2B2B,0x1E1E1E,0x1A1A1A,0x444444,0x2E2E2E,0x15A6F0,0x15A6F0,0x15A6F0,0x222222,0x262626), 1 },
 { L"mint", L"Linux Mint", L"Nemo - Mint-Y - green toolbar", LAY_TOOLBAR, 30, 0, 42, 28, 32, 2, 180, 200, 26, 24, 26, 26, 14,
   1, 0, 3, 1, 0, 0, { L"Noto Sans", L"DejaVu Sans", L"Segoe UI" }, { L"Places", L"Recent", L"Bookmarks", L"Devices" }, 0x9DB87F,
   PAL_(0xFFFFFF,0xF5F5F5,0x2F2F2F,0x7A7A7A,0xD8D8D8,0xE6E6E6,0xD9D9D9,0x2F2F2F,0xEFEFEF,0xEFEFEF,0xFFFFFF,0xC5C5C5,0xE4E4E4,0x8FA876,0x8FA876,0x8FA876,0xFFFFFF,0xF1F1F1),
   PAL_(0x2F2F2F,0x272727,0xEBEBEB,0x9B9B9B,0x1F1F1F,0x202020,0x1A1A1A,0xEBEBEB,0x343434,0x2A2A2A,0x262626,0x4D4D4D,0x3B3B3B,0x8FA876,0x8FA876,0x8FA876,0x2F2F2F,0x333333), 1 },
 { L"kde", L"KDE Dolphin", L"Breeze - Plasma - places panel", LAY_MENUBAR, 28, 24, 40, 28, 30, 2, 190, 200, 26, 24, 24, 26, 14,
   1, 1, 4, 0, 0, 0, { L"Noto Sans", L"Segoe UI" }, { L"Places", L"Recent", L"Favorites", L"Devices" }, 0x3DAEE9,
   PAL_(0xFCFCFC,0xEFF0F1,0x232627,0x7F8C8D,0xBDC3C7,0xE3E5E7,0xD5D8DB,0x232627,0xEFF0F1,0xEFF0F1,0xFCFCFC,0xBDC3C7,0xDDEFFA,0x3DAEE9,0x3DAEE9,0x3DAEE9,0xF3F4F5,0xEFF0F1),
   PAL_(0x31363B,0x232629,0xEFF0F1,0x7F8C8D,0x4D4D4D,0x2A2E32,0x232629,0xEFF0F1,0x31363B,0x232629,0x232629,0x4D4D4D,0x3B4045,0x3DAEE9,0x3DAEE9,0x3DAEE9,0x2C3035,0x2A2E32), 1 },
 { L"chromeos", L"ChromeOS Files", L"Material - pill search", LAY_HEADER, 52, 0, 0, 36, 34, 2, 240, 230, 36, 34, 32, 28, 12,
   0, 0, 18, 0, 0, 0, { L"Roboto", L"Segoe UI" }, { L"My files", L"Recent", L"Starred", L"Drives" }, 0x5F6368,
   PAL_(0xFFFFFF,0xF8F9FA,0x202124,0x5F6368,0xDADCE0,0xF1F3F4,0xE8EAED,0x202124,0xF8F9FA,0xF8F9FA,0xF1F3F4,0xF1F3F4,0xF1F3F4,0xD2E3FC,0xD2E3FC,0x1A73E8,0xFFFFFF,0xFFFFFF),
   PAL_(0x202124,0x292A2D,0xE8EAED,0x9AA0A6,0x3C4043,0x292A2D,0x202124,0xE8EAED,0x292A2D,0x292A2D,0x3C4043,0x3C4043,0x35363A,0x394457,0x394457,0x8AB4F8,0x202124,0x292A2D), 1 },
 { L"xfce", L"XFCE", L"Thunar - Greybird - menu bar", LAY_MENUBAR, 26, 24, 38, 26, 30, 2, 170, 180, 24, 22, 24, 24, 14,
   1, 0, 2, 1, 0, 0, { L"DejaVu Sans", L"Cantarell", L"Segoe UI" }, { L"Places", L"Recent", L"Bookmarks", L"Devices" }, 0x6FA8DC,
   PAL_(0xFFFFFF,0xFAFAFA,0x3C3C3C,0x7C7C7B,0xCECECD,0xE3E2E1,0xCFCECD,0x3C3C3C,0xEDECEB,0xEDECEB,0xFFFFFF,0xABABAA,0xDDDCDB,0x3498DB,0x3498DB,0x3498DB,0xFFFFFF,0xEDECEB),
   PAL_(0x333333,0x2A2A2A,0xE6E6E6,0x9A9A9A,0x1E1E1E,0x3C3C3C,0x2E2E2E,0xE6E6E6,0x3A3A3A,0x343434,0x2A2A2A,0x555555,0x454545,0x3498DB,0x3498DB,0x3498DB,0x333333,0x3A3A3A), 1 },
 { L"total", L"Total Commander", L"Classic Win95 - navy - raised", LAY_MENUBAR, 22, 20, 34, 22, 26, 2, 170, 170, 18, 18, 20, 20, 16,
   1, 0, 0, 1, 1, 0, { L"MS Sans Serif", L"Tahoma", L"Segoe UI" }, { L"Favorites", L"Recent", L"Pinned", L"Drives" }, 0xFFFF55,
   PAL_(0xFFFFFF,0xC0C0C0,0x000000,0x404040,0x808080,0x000080,0x1084D0,0xFFFFFF,0xC0C0C0,0xC0C0C0,0xFFFFFF,0x808080,0xD4D0C8,0x000080,0x000080,0x000080,0xFFFFFF,0xC0C0C0),
   PAL_(0), 0 },
 { L"mc", L"Midnight Commander", L"Text-mode - blue - monospace", LAY_MENUBAR, 22, 22, 34, 22, 26, 2, 170, 180, 18, 18, 20, 20, 14,
   1, 0, 0, 0, 0, 1, { L"Consolas", L"Courier New", L"DejaVu Sans Mono", L"Segoe UI" }, { L"Panel", L"History", L"Hotlist", L"Drives" }, 0x55FFFF,
   PAL_(0x0000AA,0x0000AA,0xE8E8E8,0xFFFF55,0xAAAAAA,0x00AAAA,0x00AAAA,0x000000,0x00AAAA,0x00AAAA,0x000088,0x55FFFF,0x0000CC,0x00AAAA,0x00AAAA,0x00AAAA,0x0000AA,0x0000AA),
   PAL_(0), 0 },
 { L"winxp", L"Windows XP", L"Luna blue - task pane - classic Explorer", LAY_WIN7, 30, 0, 38, 24, 26, 4, 190, 200, 22, 20, 22, 22, 17,
   1, 0, 3, 1, 1, 0, { L"Tahoma", L"Segoe UI" }, { L"Favorites", L"Recent", L"Folders", L"My Computer" }, 0xF5D96B,
   PAL_(0xFFFFFF,0xD6DFF7,0x000000,0x6B6B6B,0xACA899,0x0A5BD8,0x3D95FF,0xFFFFFF,0xECE9D8,0xECE9D8,0xFFFFFF,0x7F9DB9,0xEFF3FB,0x316AC5,0x316AC5,0x316AC5,0xFFFFFF,0xECE9D8),
   PAL_(0), 0 },
 { L"haiku", L"Haiku Tracker", L"BeOS style - yellow tabs - grey panels", LAY_TOOLBAR, 30, 0, 36, 24, 28, 4, 170, 170, 22, 20, 22, 22, 16,
   0, 0, 0, 1, 0, 0, { L"Noto Sans", L"DejaVu Sans", L"Segoe UI" }, { L"Places", L"Recent", L"Bookmarks", L"Volumes" }, 0xF2C43D,
   PAL_(0xE8E8E8,0xD8D8D8,0x000000,0x666666,0x999999,0xFFCB00,0xFFE066,0x000000,0xD8D8D8,0xD8D8D8,0xFFFFFF,0x888888,0xDADADA,0xB6CCE4,0xB6CCE4,0x3F6FB5,0xE8E8E8,0xD8D8D8),
   PAL_(0), 0 },
 { L"neon", L"Cyber Neon", L"Dark synthwave - neon accents - mono", LAY_HEADER, 48, 0, 0, 32, 32, 2, 220, 210, 30, 28, 28, 24, 12,
   1, 0, 6, 0, 0, 1, { L"Consolas", L"Segoe UI" }, { L"Places", L"Recent", L"Pinned", L"Drives" }, 0xFF2E97,
   PAL_(0x0D0221,0x150634,0xE6E6FF,0x8A7FB8,0x2A1458,0x1A0840,0x2A1260,0x00F5D4,0x150634,0x0A0118,0x1D0A48,0x00F5D4,0x2A1458,0xFF2E97,0x7B2FF7,0x00F5D4,0x120432,0x1A0840),
   PAL_(0), 0 },
 { L"opus", L"Directory Opus", L"Power-user dark - orange - dual toolbar", LAY_TOOLBAR, 28, 0, 40, 26, 28, 3, 200, 200, 24, 22, 24, 24, 12,
   1, 1, 3, 0, 1, 1, { L"Segoe UI" }, { L"Listers", L"Recent", L"Favourites", L"Drives" }, 0xE0A030,
   PAL_(0x2B2F36,0x23262C,0xDADFE6,0x8A93A0,0x3A4049,0x1D2025,0x262A31,0xDADFE6,0x2F343C,0x1D2025,0x23262C,0x4A515C,0x3A404A,0xE07B00,0xE07B00,0xE07B00,0x2F343C,0x262A31),
   PAL_(0), 0 },
};
#define NSTYLES ARRLEN(OS_STYLES)
/* order shown in the Styles menu (indices into OS_STYLES) */
static const int STYLE_ORDER[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

static int style_index(const WCHAR *k) {
    for (int i = 0; i < (int)NSTYLES; i++) if (!wcscmp(OS_STYLES[i].key, k)) return i;
    return 0;
}

static void cfg_validate(void) {
    if (wcscmp(C.view, L"details") && wcscmp(C.view, L"icons") && wcscmp(C.view, L"tiles")) scpy(C.view, 16, L"details");
    if (wcscmp(C.sort, L"name") && wcscmp(C.sort, L"date") && wcscmp(C.sort, L"type") && wcscmp(C.sort, L"size")) scpy(C.sort, 16, L"name");
    if (wcscmp(C.sort_dirs, L"first") && wcscmp(C.sort_dirs, L"last") && wcscmp(C.sort_dirs, L"mixed")) scpy(C.sort_dirs, 8, L"first");
    scpy(C.os_style, 16, OS_STYLES[style_index(C.os_style)].key);
    scpy(C.theme, 16, theme_by_name(C.theme)->name);
    if (C.preview_width < 220) C.preview_width = 220;
    if (C.preview_width > 900) C.preview_width = 900;
    if (C.search_limit < 100) C.search_limit = 100;
    if (C.font_size < 8) C.font_size = 8;
    if (C.font_size > 40) C.font_size = 40;
    if (C.icon_size < 32) C.icon_size = 32;
    if (C.icon_size > 160) C.icon_size = 160;
    if (C.scale < 0.5 || C.scale > 3.0) C.scale = 1.0;
    if (C.window_w < 640) C.window_w = 1180;
    if (C.window_h < 420) C.window_h = 720;
    if (C.pv_zoom < 25 || C.pv_zoom > 400) C.pv_zoom = 100;
    if (C.video_mode < 0 || C.video_mode > 2) C.video_mode = 0; if (C.video_engine < 0 || C.video_engine > 2) C.video_engine = 0;
    if (C.ribbon_tab < 0 || C.ribbon_tab > 9) C.ribbon_tab = 1;
    int *pz[8] = { &C.pvsz0, &C.pvsz1, &C.pvsz2, &C.pvsz3, &C.pvsz4, &C.pvsz5, &C.pvsz6, &C.pvsz7 };
    for (int i = 0; i < 8; i++) if (*pz[i] < 0 || *pz[i] > 3) *pz[i] = 1;
    if (ON_WINE && !wcscmp(C.theme, L"light")) { fm_log("Migrating light->dark on Wine"); scpy(C.theme, 16, L"dark"); }
}

static const Style *cur_style(void) { return &OS_STYLES[style_index(C.os_style)]; }
static int is_win10(void) { return !wcscmp(C.os_style, L"win10"); }
static int is_dark(void) {
    if (is_win10()) return theme_by_name(C.theme)->dark;
    return C.style_dark && cur_style()->has_dark;
}
static void build_pal(Pal *p) {
    const Style *st = cur_style();
    if (is_win10()) {
        const Theme *t = theme_by_name(C.theme);
        COLORREF acc = hex_color(C.accent, RGB(0, 120, 212));
        palette_core(p, RGBH(t->bg), RGBH(t->alt), t->dark ? RGB(255, 255, 255) : RGB(0, 0, 0), t->dark, acc);
        return;
    }
    int dk = C.style_dark && st->has_dark;
    const u32 *v = dk ? st->dark : st->light;
    int isdark = dk || st->base_dark;
    COLORREF acc = RGBH(v[15]);
    if (C.style_accent[0]) acc = hex_color(C.style_accent, acc);
    palette_core(p, RGBH(v[0]), RGBH(v[1]), RGBH(v[2]), isdark, acc);
    p->dim = RGBH(v[3]); p->line = RGBH(v[4]); p->border = mixc(RGBH(v[4]), RGBH(v[2]), 0.12);
    p->hover = RGBH(v[12]); p->cap = RGBH(v[5]); p->cap2 = RGBH(v[6]); p->cap_text = RGBH(v[7]);
    p->tool = RGBH(v[8]); p->status = RGBH(v[9]); p->input = RGBH(v[10]); p->input_border = RGBH(v[11]);
    p->zebra = RGBH(v[16]); p->hdr_bg = RGBH(v[17]); p->hdr = p->dim; p->side = RGBH(v[1]);
    p->btn = mixc(p->tool, RGBH(v[2]), 0.05); p->btn_border = mixc(p->tool, RGBH(v[2]), 0.25);
    p->btn_press = mixc(RGBH(v[0]), acc, 0.35);
    if (st->sel_solid) { p->sel = acc; p->nav_sel = !wcscmp(st->key, L"macos") ? RGBH(v[14]) : acc; }
    else if (!C.style_accent[0]) { p->sel = RGBH(v[13]); p->nav_sel = RGBH(v[14]); }
    else { p->sel = mixc(RGBH(v[0]), acc, 0.22); p->nav_sel = mixc(RGBH(v[0]), acc, 0.18); }
    p->sel_text = st->sel_solid ? contrast(p->sel) : p->text;
    p->nav_sel_text = st->sel_solid ? contrast(p->nav_sel) : p->text;
}

/* ========================================================================== */
/* GDI helpers                                                                */
/* ========================================================================== */
static int px(double v) { int r = (int)(v * C.scale + 0.5); return r < 1 ? 1 : r; }
static void fillr(HDC dc, const RECT *r, COLORREF c) {
    SetBkColor(dc, c); ExtTextOutW(dc, 0, 0, ETO_OPAQUE, r, NULL, 0, NULL);
}
static void fill4(HDC dc, int l, int t, int r, int b, COLORREF c) { RECT q = { l, t, r, b }; fillr(dc, &q, c); }
static void framer(HDC dc, const RECT *r, COLORREF c) {
    fill4(dc, r->left, r->top, r->right, r->top + 1, c); fill4(dc, r->left, r->bottom - 1, r->right, r->bottom, c);
    fill4(dc, r->left, r->top, r->left + 1, r->bottom, c); fill4(dc, r->right - 1, r->top, r->right, r->bottom, c);
}
static void rrect(HDC dc, const RECT *r, COLORREF fillc, COLORREF outline, int rad, int use_outline) {
    HBRUSH b = CreateSolidBrush(fillc); HPEN p = use_outline ? CreatePen(PS_SOLID, 1, outline) : (HPEN)GetStockObject(NULL_PEN);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    if (rad > 1) RoundRect(dc, r->left, r->top, r->right + 1, r->bottom + 1, rad * 2, rad * 2);
    else Rectangle(dc, r->left, r->top, r->right + 1, r->bottom + 1);
    SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(b); if (use_outline) DeleteObject(p);
}
static void linec(HDC dc, int x1, int y1, int x2, int y2, COLORREF c, int w) {
    HPEN p = CreatePen(PS_SOLID, w, c); HGDIOBJ o = SelectObject(dc, p);
    MoveToEx(dc, x1, y1, NULL); LineTo(dc, x2, y2); SelectObject(dc, o); DeleteObject(p);
}
static void poly(HDC dc, const POINT *pt, int n, COLORREF f) {
    HBRUSH b = CreateSolidBrush(f); HPEN p = CreatePen(PS_SOLID, 1, f);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p); Polygon(dc, pt, n);
    SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(b); DeleteObject(p);
}
static void ellipsec(HDC dc, const RECT *r, COLORREF f, COLORREF o, int hasf) {
    HBRUSH b = hasf ? CreateSolidBrush(f) : (HBRUSH)GetStockObject(NULL_BRUSH); HPEN p = CreatePen(PS_SOLID, 1, o);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    Ellipse(dc, r->left, r->top, r->right, r->bottom);
    SelectObject(dc, ob); SelectObject(dc, op); if (hasf) DeleteObject(b); DeleteObject(p);
}
static void textr(HDC dc, const WCHAR *s, const RECT *r, UINT fl, COLORREF c) {
    RECT q = *r; SetTextColor(dc, c); SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s, -1, &q, fl | DT_NOPREFIX);
}
#define TL (DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_LEFT)
#define TC (DT_SINGLELINE | DT_VCENTER | DT_CENTER)
static int text_w(HDC dc, const WCHAR *s) { SIZE z; GetTextExtentPoint32W(dc, s, lstrlenW(s), &z); return z.cx; }
static int in_rect(const RECT *r, int x, int y) { return x >= r->left && x < r->right && y >= r->top && y < r->bottom; }
static void vgrad(HDC dc, const RECT *r, COLORREF a, COLORREF b) {
    int h = r->bottom - r->top; if (h <= 0) return;
    for (int y = 0; y < h; y += 2) fill4(dc, r->left, r->top + y, r->right, r->top + y + 2 > r->bottom ? r->bottom : r->top + y + 2, mixc(a, b, (double)y / h));
}

static void fmt_bytes(u64 n, WCHAR *o, int cap) {
    static const WCHAR *u[] = { L"B", L"KB", L"MB", L"GB", L"TB" }; double v = (double)n; int i = 0;
    while (v >= 1024 && i < 4) { v /= 1024; i++; }
    if (i == 0) wfmt(o, cap, L"%d B", (int)n); else wfmt(o, cap, L"%.1f %ls", v, u[i]);
}
static void fmt_date(const FILETIME *ft, WCHAR *o, int cap) {
    SYSTEMTIME u, l; if (!ft->dwHighDateTime && !ft->dwLowDateTime) { o[0] = 0; return; }
    FileTimeToSystemTime(ft, &u); SystemTimeToTzSpecificLocalTime(NULL, &u, &l);
    wfmt(o, cap, L"%04d-%02d-%02d %02d:%02d", l.wYear, l.wMonth, l.wDay, l.wHour, l.wMinute);
}
static int CALLBACK font_cb(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD ty, LPARAM lp) { (void)lf; (void)tm; (void)ty; *(int *)lp = 1; return 0; }
static int font_available(const WCHAR *n) {
    HDC dc = GetDC(NULL); LOGFONTW lf; memset(&lf, 0, sizeof lf); lf.lfCharSet = DEFAULT_CHARSET; lstrcpynW(lf.lfFaceName, n, 32);
    int found = 0; EnumFontFamiliesExW(dc, &lf, (FONTENUMPROCW)font_cb, (LPARAM)&found, 0); ReleaseDC(NULL, dc); return found;
}
static const WCHAR *pick_font(const WCHAR *const *c) {
    for (int i = 0; i < 4 && c[i]; i++) if (font_available(c[i])) return c[i];
    return L"Segoe UI";
}
static HFONT make_font(const WCHAR *n, int size, int weight) {
    return CreateFontW(-size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, n);
}

static u64 free_space(const WCHAR *path, u64 *total) {
    ULARGE_INTEGER a, t, f; WCHAR root[8]; wfmt(root, 8, L"%c:\\", path[0]);
    if (GetDiskFreeSpaceExW(root, &a, &t, &f)) { if (total) *total = t.QuadPart; return f.QuadPart; }
    if (total) *total = 0; return 0;
}

/* ========================================================================== */
/* GDI+ (dynamic flat API)  - used for thumbnails + preview                   */
/* ========================================================================== */
typedef struct { UINT v; void *cb; BOOL a, b; } GdipInit;
static struct {
    int ok; ULONG_PTR tok;
    int (WINAPI *Startup)(ULONG_PTR *, const GdipInit *, void *);
    int (WINAPI *FromFile)(const WCHAR *, void **);
    int (WINAPI *W)(void *, UINT *); int (WINAPI *H)(void *, UINT *);
    int (WINAPI *FromHDC)(HDC, void **); int (WINAPI *DelG)(void *); int (WINAPI *DelI)(void *);
    int (WINAPI *Interp)(void *, int); int (WINAPI *Draw)(void *, void *, int, int, int, int);
    int (WINAPI *NewScan0)(int, int, int, int, void *, void **); int (WINAPI *GfxImg)(void *, void **);
    int (WINAPI *RotFlip)(void *, int);
} G;
static void gdip_start(void) {
    HMODULE m = LoadLibraryW(L"gdiplus.dll"); if (!m) return;
#define GP(f, n) *(FARPROC *)&G.f = GetProcAddress(m, n)
    GP(Startup, "GdiplusStartup"); GP(FromFile, "GdipCreateBitmapFromFile"); GP(W, "GdipGetImageWidth"); GP(H, "GdipGetImageHeight");
    GP(FromHDC, "GdipCreateFromHDC"); GP(DelG, "GdipDeleteGraphics"); GP(DelI, "GdipDisposeImage");
    GP(Interp, "GdipSetInterpolationMode"); GP(Draw, "GdipDrawImageRectI"); GP(NewScan0, "GdipCreateBitmapFromScan0"); GP(GfxImg, "GdipGetImageGraphicsContext"); GP(RotFlip, "GdipImageRotateFlip");
    if (!G.Startup || !G.FromFile || !G.Draw || !G.FromHDC) return;
    GdipInit in = { 1, NULL, FALSE, FALSE };
    G.ok = (G.Startup(&G.tok, &in, NULL) == 0);
}
/* EXIF orientation: phone photos are stored sideways and rely on the Orientation tag; GDI+ ignores it, so read it ourselves and turn the image upright */
static int exif_orient(const WCHAR *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL); if (f == INVALID_HANDLE_VALUE) return 1;
    u8 buf[65536]; DWORD n = 0; BOOL ok = ReadFile(f, buf, sizeof buf, &n, NULL); CloseHandle(f); if (!ok || n < 14 || buf[0] != 0xFF || buf[1] != 0xD8) return 1;
    DWORD p = 2;
    while (p + 4 <= n) {
        if (buf[p] != 0xFF) { p++; continue; } u8 m = buf[p + 1]; if (m == 0xFF) { p++; continue; }
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { p += 2; continue; } if (m == 0xDA || m == 0xD9) break;
        DWORD len = ((DWORD)buf[p + 2] << 8) | buf[p + 3]; if (len < 2) break;
        if (m == 0xE1 && p + 10 <= n && !memcmp(buf + p + 4, "Exif\0\0", 6)) {
            const u8 *t = buf + p + 10; DWORD tl = n - (p + 10); if (len >= 8 && len - 8 < tl) tl = len - 8; if (tl < 8) return 1; int le = t[0] == 'I';
#define RD16(o) ((o) + 2 > tl ? 0u : (le ? (DWORD)(t[o] | (t[(o) + 1] << 8)) : (DWORD)((t[o] << 8) | t[(o) + 1])))
#define RD32(o) ((o) + 4 > tl ? 0u : (le ? ((DWORD)t[o] | ((DWORD)t[(o) + 1] << 8) | ((DWORD)t[(o) + 2] << 16) | ((DWORD)t[(o) + 3] << 24)) : (((DWORD)t[o] << 24) | ((DWORD)t[(o) + 1] << 16) | ((DWORD)t[(o) + 2] << 8) | (DWORD)t[(o) + 3])))
            DWORD ifd = RD32(4); if (ifd < 8 || ifd + 2 > tl) return 1; DWORD cnt = RD16(ifd);
            for (DWORD i = 0; i < cnt; i++) { DWORD e = ifd + 2 + i * 12; if (e + 12 > tl) break; if (RD16(e) == 0x0112) { DWORD v = RD16(e + 8); return (v >= 1 && v <= 8) ? (int)v : 1; } }
#undef RD16
#undef RD32
            return 1;
        }
        p += 2 + len;
    }
    return 1;
}
static void gdip_orient(void *img, const WCHAR *path) { static const int mp[9] = { 0, 0, 4, 2, 6, 5, 1, 7, 3 }; if (!G.RotFlip) return; int o = exif_orient(path); if (o > 1) G.RotFlip(img, mp[o]); }
/* draw image fitted (aspect preserved) into box; returns 1 on success */
static int gdip_draw_fit(HDC dc, const WCHAR *path, int x, int y, int w, int h, int *iw, int *ih) {
    if (!G.ok) return 0;
    void *img = NULL; if (G.FromFile(path, &img) || !img) return 0; gdip_orient(img, path);
    UINT W_ = 0, H_ = 0; G.W(img, &W_); G.H(img, &H_);
    if (!W_ || !H_) { G.DelI(img); return 0; }
    if (iw) *iw = (int)W_; if (ih) *ih = (int)H_;
    double s = (double)w / W_; if ((double)h / H_ < s) s = (double)h / H_; if (s > 1.0 && w > 200) s = 1.0;
    int dw = (int)(W_ * s), dh = (int)(H_ * s); if (dw < 1) dw = 1; if (dh < 1) dh = 1;
    void *g = NULL; G.FromHDC(dc, &g); if (g) { G.Interp(g, 7); G.Draw(g, img, x + (w - dw) / 2, y + (h - dh) / 2, dw, dh); G.DelG(g); }
    G.DelI(img); return 1;
}

/* thumbnail cache: HBITMAP per (path,size) */
typedef struct { WCHAR path[MAX_PATH]; int size; HBITMAP bmp; int w, h; } Thumb;
static Thumb g_thumbs[256]; static int g_thumb_next;
static int ext_in(const WCHAR *path, const WCHAR *list) {   /* list like L".png.jpg." */
    const WCHAR *e = PathFindExtensionW(path); if (!*e) return 0;
    WCHAR k[24]; wfmt(k, 24, L"%ls.", e); CharLowerW(k);
    return wcsstr(list, k) != NULL;
}
static int is_image(const WCHAR *p) { return ext_in(p, L".png.jpg.jpeg.bmp.gif.tif.tiff.ico.webp.jfif."); }
static int g_thumb_more, g_icon_more; static DWORD g_icon_deadline;   /* icons/thumbnails are loaded in short time slices so a folder shows at once */
static int icon_late(void) { return C.lazy_icons && g_icon_deadline && (int)(GetTickCount() - g_icon_deadline) > 0; }
static HBITMAP thumb_get(HDC dc, const WCHAR *path, int size, int *budget) {
    for (int i = 0; i < 256; i++) if (g_thumbs[i].size == size && !lstrcmpiW(g_thumbs[i].path, path)) return g_thumbs[i].bmp;
    if (!G.ok) return NULL;
    if (*budget <= 0 || icon_late()) { g_thumb_more = 1; return NULL; }
    (*budget)--;
    Thumb *t = &g_thumbs[g_thumb_next]; g_thumb_next = (g_thumb_next + 1) % 256;
    if (t->bmp) DeleteObject(t->bmp);
    scpy(t->path, MAX_PATH, path); t->size = size; t->bmp = NULL;
    HDC m = CreateCompatibleDC(dc); HBITMAP b = CreateCompatibleBitmap(dc, size, size); HGDIOBJ ob = SelectObject(m, b);
    RECT r = { 0, 0, size, size }; fillr(m, &r, RGB(128, 128, 128));
    int ok = gdip_draw_fit(m, path, 0, 0, size, size, NULL, NULL);
    SelectObject(m, ob); DeleteDC(m);
    if (!ok) { DeleteObject(b); b = NULL; }
    t->bmp = b; return b;
}

/* ========================================================================== */
/* icons                                                                      */
/* ========================================================================== */
typedef struct { WCHAR key[MAX_PATH + 4]; HICON ic; } IconEnt;
static IconEnt g_icons[700]; static int g_icon_next;
static HICON lnk_icon(const WCHAR *lnk, int large);
static HICON icon_for(const WCHAR *path, int large, int is_dir) {
    const WCHAR *e = PathFindExtensionW(path); WCHAR key[MAX_PATH + 4];
    int per_file = ext_in(path, L".exe.ico.lnk.scr.cur.ani.msi.msp.");
    if (per_file) wfmt(key, MAX_PATH + 4, L"%c|%ls", large ? 'L' : 'S', path);
    else wfmt(key, MAX_PATH + 4, L"%c|%ls", large ? 'L' : 'S', e);
    CharLowerW(key);
    for (int i = 0; i < 700; i++) if (g_icons[i].ic && !wcscmp(g_icons[i].key, key)) return g_icons[i].ic;
    SHFILEINFOW sfi; memset(&sfi, 0, sizeof sfi);
    if (per_file && icon_late()) {   /* out of time: show the generic icon of this type now, the real one is loaded in the next slice */
        g_icon_more = 1; WCHAR gk[MAX_PATH + 4]; wfmt(gk, MAX_PATH + 4, L"%c|%ls", large ? 'L' : 'S', e); CharLowerW(gk);
        for (int i = 0; i < 700; i++) if (g_icons[i].ic && !wcscmp(g_icons[i].key, gk)) return g_icons[i].ic;
        SHGetFileInfoW(e[0] ? e : L"file", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof sfi, SHGFI_ICON | SHGFI_USEFILEATTRIBUTES | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON));
        IconEnt *g2 = &g_icons[g_icon_next]; g_icon_next = (g_icon_next + 1) % 700; if (g2->ic) DestroyIcon(g2->ic); scpy(g2->key, MAX_PATH + 4, gk); g2->ic = sfi.hIcon; return g2->ic; }
    if (per_file && ext_in(path, L".lnk.")) { HICON li = lnk_icon(path, large); if (li) { IconEnt *g = &g_icons[g_icon_next]; g_icon_next = (g_icon_next + 1) % 700; if (g->ic) DestroyIcon(g->ic); scpy(g->key, MAX_PATH + 4, key); g->ic = li; return li; } }
    UINT fl = SHGFI_ICON | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON);
    if (!per_file) fl |= SHGFI_USEFILEATTRIBUTES;
    SHGetFileInfoW(per_file ? path : (e[0] ? e : L"file"), is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &sfi, sizeof sfi, fl);
    IconEnt *g = &g_icons[g_icon_next]; g_icon_next = (g_icon_next + 1) % 700;
    if (g->ic) DestroyIcon(g->ic);
    scpy(g->key, MAX_PATH + 4, key); g->ic = sfi.hIcon;
    return g->ic;
}
/* ---- modern icon painting: soft gradients and rounded shapes ---- */
static void grad_v(HDC dc, const RECT *r, COLORREF a, COLORREF b) {
    TRIVERTEX v[2]; v[0].x = r->left; v[0].y = r->top; v[0].Red = (COLOR16)(GetRValue(a) << 8); v[0].Green = (COLOR16)(GetGValue(a) << 8); v[0].Blue = (COLOR16)(GetBValue(a) << 8); v[0].Alpha = 0;
    v[1].x = r->right + 1; v[1].y = r->bottom + 1; v[1].Red = (COLOR16)(GetRValue(b) << 8); v[1].Green = (COLOR16)(GetGValue(b) << 8); v[1].Blue = (COLOR16)(GetBValue(b) << 8); v[1].Alpha = 0;
    GRADIENT_RECT gr = { 0, 1 }; GradientFill(dc, v, 2, &gr, 1, GRADIENT_FILL_RECT_V);
}
static void grad_round(HDC dc, const RECT *r, COLORREF a, COLORREF b, int rad) {
    int sv = SaveDC(dc); HRGN rg = CreateRoundRectRgn(r->left, r->top, r->right + 2, r->bottom + 2, rad * 2, rad * 2); ExtSelectClipRgn(dc, rg, RGN_AND); grad_v(dc, r, a, b); RestoreDC(dc, sv); DeleteObject(rg);
}
static void paint_folder(HDC dc, int x, int y, int s, u32 col) {   /* modern folder: back panel with a tab, soft gradient front panel */
    COLORREF c = RGBH(col), back = shadec(c, 0.80), hi = shadec(c, 1.20), lo = shadec(c, 0.97);
    int m = s / 12 + 1, rad = s / 7 + 1;
    RECT tab = { x + m, y + s / 8, x + m + s * 42 / 100, y + s / 8 + s / 4 }; rrect(dc, &tab, back, back, rad, 0);
    RECT bk = { x + m, y + s * 22 / 100, x + s - m, y + s - s / 8 }; rrect(dc, &bk, back, back, rad, 0);
    RECT fr = { x + m, y + s * 34 / 100, x + s - m, y + s - s / 8 }; grad_round(dc, &fr, hi, lo, rad);
    fill4(dc, fr.left + rad, fr.top, fr.right - rad + 1, fr.top + 1, shadec(c, 1.38));
}
/* generic painted glyphs for nav roots / drives */
static void paint_glyph(HDC dc, int kind, int x, int y, int s, COLORREF c) {
    HBRUSH b; RECT r;
    switch (kind) {
    case 1: { POINT p[5] = { { x + s / 2, y + 1 }, { x + s - 1, y + s / 2 }, { x + s - 3, y + s / 2 }, { x + s - 3, y + s - 2 }, { x + 3, y + s - 2 } };
              POINT q[3] = { { x + 1, y + s / 2 }, { x + s / 2, y + 1 }, { x + 3, y + s / 2 } }; (void)q; poly(dc, p, 5, c);
              fill4(dc, x + 3, y + s / 2, x + s - 3, y + s / 2 + 1, c); break; }                           /* home */
    case 2: { RECT e = { x + 1, y + 1, x + s - 1, y + s - 1 }; ellipsec(dc, &e, 0, c, 0);
              linec(dc, x + s / 2, y + s / 2, x + s / 2, y + 3, c, 1); linec(dc, x + s / 2, y + s / 2, x + s - 4, y + s / 2, c, 1); break; } /* recent */
    case 3: { POINT p[10]; for (int i = 0; i < 10; i++) { double a = -1.5708 + i * 0.62832, rr = (i & 1) ? s * 0.22 : s * 0.5;
              p[i].x = x + s / 2 + (int)(cos(a) * rr); p[i].y = y + s / 2 + 1 + (int)(sin(a) * rr); } poly(dc, p, 10, c); break; } /* star */
    case 4: { r.left = x + 1; r.top = y + 2; r.right = x + s - 1; r.bottom = y + s - 5; framer(dc, &r, c); framer(dc, &(RECT){ r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 }, c);
              fill4(dc, x + s / 2 - 2, y + s - 5, x + s / 2 + 2, y + s - 2, c); fill4(dc, x + 3, y + s - 2, x + s - 3, y + s - 1, c); break; } /* pc */
    case 6: { fill4(dc, x + 2, y + 2, x + s - 2, y + 4, c); fill4(dc, x + s / 2 - 2, y, x + s / 2 + 2, y + 2, c); POINT q[4] = { { x + 3, y + 5 }, { x + s - 3, y + 5 }, { x + s - 5, y + s - 1 }, { x + 5, y + s - 1 } }; poly(dc, q, 4, c);
              fill4(dc, x + s / 2 - 1, y + 7, x + s / 2 + 1, y + s - 4, shadec(c, 0.5)); fill4(dc, x + s / 3 - 1, y + 7, x + s / 3 + 1, y + s - 4, shadec(c, 0.5)); fill4(dc, x + s * 2 / 3, y + 7, x + s * 2 / 3 + 2, y + s - 4, shadec(c, 0.5)); break; }        /* recycle bin */
    case 7: { for (int a = 0; a < 2; a++) for (int b2 = 0; b2 < 2; b2++) { RECT q = { x + 1 + a * (s / 2), y + 1 + b2 * (s / 2), x + 1 + a * (s / 2) + s / 2 - 2, y + 1 + b2 * (s / 2) + s / 2 - 2 }; if (a == 1 && b2 == 0) framer(dc, &q, c); else fillr(dc, &q, c); } break; }   /* apps */
    case 8: { RECT b = { x, y + s / 4, x + s - 1, y + s - s / 5 }; framer(dc, &b, c); RECT hh = { x + s / 6, y + s / 2 - 1, x + s / 6 + s / 3, y + s / 2 + 1 }; fillr(dc, &hh, c); RECT vv = { x + s / 6 + s / 6 - 1, y + s / 2 - s / 6, x + s / 6 + s / 6 + 1, y + s / 2 + s / 6 + 1 }; fillr(dc, &vv, c);
        RECT d1 = { x + s * 5 / 8, y + s / 2 - 2, x + s * 5 / 8 + 3, y + s / 2 + 1 }; fillr(dc, &d1, c); RECT d2 = { x + s * 3 / 4 + 1, y + s / 2, x + s * 3 / 4 + 4, y + s / 2 + 3 }; fillr(dc, &d2, c); break; }   /* games */
    case 5: { r.left = x + 1; r.top = y + s / 3; r.right = x + s - 1; r.bottom = y + s * 2 / 3 + 2; b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b);
              fill4(dc, x + s - 5, y + s / 2, x + s - 3, y + s / 2 + 2, RGB(90, 220, 90)); break; }                  /* drive */
    }
}

/* ========================================================================== */
/* MODEL: items, tabs, global state                                           */
/* ========================================================================== */
#define FM_MAXTABS 16
#define WM_APP_REFRESH (WM_APP + 1)
#define WM_APP_EDITKEY (WM_APP + 2)
#define WM_APP_TASKDONE (WM_APP + 3)
#define WM_APP_OPENFILE (WM_APP + 13)
#define WM_APP_VFRAME (WM_APP + 14)
#define WM_APP_ASK (WM_APP + 4)
#define WM_APP_PVDONE (WM_APP + 5)
#define WM_APP_ARCDONE (WM_APP + 6)
#define WM_APP_SCANDONE (WM_APP + 12)
#define TIMER_VID 4
#define TIMER_PREVIEW 5
#define TIMER_MORE 6
#define TIMER_UI 1
#define TIMER_NAV 2
#define TIMER_SEARCH 3
#define FM_CLASS L"WinShellFM.Window"
#define FM_MUTEX L"WinShellFM.Mutex"

typedef struct {
    WCHAR name[256], path[MAX_PATH], type[64];
    int dir, kind, sel; u64 size; FILETIME mt;      /* kind: 0 normal, 1 drive/special */
    u64 freeb; int ord; int pin;
} Item;
typedef struct {
    WCHAR path[MAX_PATH], filter[256];
    SL hist; int hidx;
    Item *it; int n, cap; int *view; int nv;
    int scroll, focus, anchor, searching, pinned;
    int nfold, nfile; u64 tot;
} Tab;
typedef struct { WCHAR label[MAX_PATH], path[MAX_PATH]; int root, glyph, sect, depth, exp, blk; } NavEnt;
typedef struct { RECT r; WCHAR path[MAX_PATH]; } Crumb;
typedef struct { WCHAR path[MAX_PATH]; int kind; WCHAR *text; int tscroll; u64 size; FILETIME mt; WCHAR type[64]; int dir; } Prev;

typedef struct {
    volatile LONG cancel, done, refs; CRITICAL_SECTION cs;
    WCHAR root[MAX_PATH], q[256]; int wild, sub, limit, hidden;
    Item *res; int n, cap, taken;
} SearchCtx;

static struct {
    HWND hwnd, e_addr, e_search, e_rename;
    HFONT font, font_big, font_small; Pal pal; HBRUSH br_input;
    Tab tabs[FM_MAXTABS]; int ntabs, cur;
    SL clip; int clip_cut;
    NavEnt *nav; int nnav, ncap_nav; DWORD nav_t; int nav_scroll; int nav_open[4];
    WCHAR toast[256]; DWORD toast_t; WCHAR title[MAX_PATH + 64];
    SearchCtx *search; WCHAR status_msg[160];
    int hover_item, hover_nav, hover_tab, hover_btn, noevent, addr_edit, rename_item;
    int dragsb, sb_off; Prev prev;
    Crumb crumbs[40]; int ncrumbs;
    WCHAR typebuf[32]; DWORD type_t;
    volatile LONG busy; int autostart_done;
    WNDPROC edit_old;
} S;

static Tab *curtab(void) { return &S.tabs[S.cur]; }
static int g_dirty = 1;
static void redraw(void) { g_dirty = 1; if (S.hwnd) InvalidateRect(S.hwnd, NULL, FALSE); }
static void toast(const WCHAR *s) { scpy(S.toast, 256, s); S.toast_t = GetTickCount(); redraw(); }

/* ---- path helpers ---- */
static int is_special(const WCHAR *p) { return p[0] == ':' && p[1] == ':'; }
static int dir_exists(const WCHAR *p) { DWORD a = GetFileAttributesW(p); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static int path_exists(const WCHAR *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static void path_join(WCHAR *o, int cap, const WCHAR *dir, const WCHAR *name) {
    scpy(o, cap, dir); int l = lstrlenW(o); if (l && o[l - 1] != '\\') scat(o, cap, L"\\"); scat(o, cap, name);
}
static void norm_path(WCHAR *p) {
    WCHAR *s = p; while (*s == ' ' || *s == '"') s++;
    if (s != p) memmove(p, s, (lstrlenW(s) + 1) * sizeof(WCHAR));
    int l = lstrlenW(p); while (l && (p[l - 1] == ' ' || p[l - 1] == '"')) p[--l] = 0;
    for (WCHAR *c = p; *c; c++) if (*c == '/') *c = '\\';
    while (l > 3 && p[l - 1] == '\\') p[--l] = 0;
    if (l == 2 && p[1] == ':') { p[2] = '\\'; p[3] = 0; }
}
static const WCHAR *base_name(const WCHAR *p) {
    const WCHAR *b = wcsrchr(p, '\\'); return b ? b + 1 : p;
}
static void parent_of(const WCHAR *p, WCHAR *o) {
    scpy(o, MAX_PATH, p); int l = lstrlenW(o);
    while (l > 3 && o[l - 1] == '\\') o[--l] = 0;
    if (l <= 3) { o[0] = 0; return; }
    WCHAR *s = wcsrchr(o, '\\'); if (!s) { o[0] = 0; return; }
    if (s - o == 2 && o[1] == ':') s[1] = 0; else *s = 0;
}
static int under_path(const WCHAR *child, const WCHAR *parent) {
    int l = lstrlenW(parent); if (_wcsnicmp(child, parent, l)) return 0;
    return child[l] == '\\' || child[l] == 0 || (l && parent[l - 1] == '\\');
}
static void unique_name(const WCHAR *dir, const WCHAR *name, int isdir, WCHAR *out, int cap) {
    WCHAR stem[MAX_PATH], ext[MAX_PATH] = L""; scpy(stem, MAX_PATH, name);
    if (!isdir) { WCHAR *e = PathFindExtensionW(stem); if (*e) { scpy(ext, MAX_PATH, e); *e = 0; } }
    WCHAR cand[MAX_PATH]; path_join(out, cap, dir, name);
    for (int i = 1; path_exists(out) && i < 10000; i++) {
        if (i == 1) wfmt(cand, MAX_PATH, L"%ls - Copy%ls", stem, ext); else wfmt(cand, MAX_PATH, L"%ls - Copy (%d)%ls", stem, i, ext);
        path_join(out, cap, dir, cand);
    }
}
static void type_name(const WCHAR *name, int dir, WCHAR *o, int cap) {
    if (dir) { scpy(o, cap, L"File folder"); return; }
    const WCHAR *e = PathFindExtensionW(name);
    if (!*e) { scpy(o, cap, L"File"); return; }
    { int el = lstrlenW(e); for (int k = 0; k < C.ext_types.n; k++) { const WCHAR *s = C.ext_types.v[k], *bar = wcsrchr(s, '|'); if (bar && (int)(bar - s) == el && !_wcsnicmp(s, e, el)) { scpy(o, cap, bar + 1); return; } } }
    WCHAR t[40]; scpy(t, 40, e + 1); CharUpperW(t); wfmt(o, cap, L"%ls File", t);
}
static int hidden_name(const WCHAR *n, DWORD attr) { return n[0] == '.' || (attr & FILE_ATTRIBUTE_HIDDEN); }

/* ---- item/tab storage ---- */
static Item *tab_add(Tab *t) {
    if (t->n == t->cap) { t->cap = t->cap ? t->cap * 2 : 256; t->it = (Item *)realloc(t->it, t->cap * sizeof(Item)); }
    Item *i = &t->it[t->n++]; memset(i, 0, sizeof *i); return i;
}
static void tab_clear_items(Tab *t) { t->n = 0; t->nv = 0; t->focus = t->anchor = -1; }
static void item_from_fd(Item *i, const WCHAR *dir, const WIN32_FIND_DATAW *fd) {
    scpy(i->name, 256, fd->cFileName); path_join(i->path, MAX_PATH, dir, fd->cFileName);
    i->dir = (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    i->size = i->dir ? 0 : (((u64)fd->nFileSizeHigh << 32) | fd->nFileSizeLow);
    i->mt = fd->ftLastWriteTime; type_name(fd->cFileName, i->dir, i->type, 64);
}

/* ---- sorting ---- */
static Tab *g_st;
static int is_pinned(const Item *it) { return sl_find(&C.pins, it->path) >= 0; }
static int nat_cmp(const WCHAR *a, const WCHAR *b) {   /* natural, case-insensitive name order (own code: StrCmpLogicalW is very slow on Wine for big folders) */
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0' && a[1] >= '0' && a[1] <= '9') a++; while (*b == '0' && b[1] >= '0' && b[1] <= '9') b++;
            const WCHAR *sa = a, *sb = b; while (*a >= '0' && *a <= '9') a++; while (*b >= '0' && *b <= '9') b++;
            int la = (int)(a - sa), lb = (int)(b - sb); if (la != lb) return la < lb ? -1 : 1;
            for (int i = 0; i < la; i++) if (sa[i] != sb[i]) return sa[i] < sb[i] ? -1 : 1;
            continue;
        }
        WCHAR x = *a, y = *b;
        if (x != y) { if (x < 128) { if (x >= 'A' && x <= 'Z') x += 32; } else x = (WCHAR)towlower(x); if (y < 128) { if (y >= 'A' && y <= 'Z') y += 32; } else y = (WCHAR)towlower(y); if (x != y) return x < y ? -1 : 1; }
        a++; b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}
static int cmp_view(const void *a, const void *b) {
    const Item *x = &g_st->it[*(const int *)a], *y = &g_st->it[*(const int *)b];
    if (!g_st->path[0]) return *(const int *)a - *(const int *)b;                       /* This PC keeps its section order */
    if (!wcscmp(g_st->path, L"::apps") || !wcscmp(g_st->path, L"::games") || !wcscmp(g_st->path, L"::winlator")) { int d = x->ord - y->ord; return d ? d : nat_cmp(x->name, y->name); }
    int px_ = x->pin, py_ = y->pin; if (px_ != py_) return py_ - px_;
    if (wcscmp(C.sort_dirs, L"mixed") && x->dir != y->dir) { int d = y->dir - x->dir; return wcscmp(C.sort_dirs, L"first") ? -d : d; }
    int r = 0;
    if (!wcscmp(C.sort, L"date")) r = CompareFileTime(&x->mt, &y->mt);
    else if (!wcscmp(C.sort, L"size")) r = x->size < y->size ? -1 : x->size > y->size;
    else if (!wcscmp(C.sort, L"type")) { r = lstrcmpiW(x->type, y->type); if (!r) r = nat_cmp(x->name, y->name); }
    else r = nat_cmp(x->name, y->name);
    if (!r) r = nat_cmp(x->name, y->name);
    return C.asc ? r : -r;
}
static int ext_in(const WCHAR *path, const WCHAR *list);
static int ext_filter_ok(const Item *it) {
    if (!C.search_ext[0] || it->dir) return 1;
    return ext_in(it->name, C.search_ext);
}
static void rebuild_view(Tab *t) {
    free(t->view); t->view = (int *)malloc((t->n + 1) * sizeof(int)); t->nv = 0; t->nfold = t->nfile = 0; t->tot = 0;
    for (int i = 0; i < t->n; i++) {
        t->it[i].pin = C.pins.n ? is_pinned(&t->it[i]) : 0;
        if (!t->searching && t->filter[0] && !StrStrIW(t->it[i].name, t->filter)) continue;
        if (!ext_filter_ok(&t->it[i])) continue;
        t->view[t->nv++] = i;
        if (t->it[i].dir) t->nfold++; else { t->nfile++; t->tot += t->it[i].size; }
    }
    g_st = t; qsort(t->view, t->nv, sizeof(int), cmp_view);
}

/* ---- special folders ---- */
static void home_dir(WCHAR *o) {
    if (!GetEnvironmentVariableW(L"USERPROFILE", o, MAX_PATH)) lstrcpyW(o, L"C:\\users\\Public");
}
static void add_folder_item(Tab *t, const WCHAR *path, int kind) {
    if (!dir_exists(path)) return; Item *i = tab_add(t);
    scpy(i->path, MAX_PATH, path); i->dir = 1; i->kind = kind;
    const WCHAR *b = base_name(path); scpy(i->name, 256, *b ? b : path); scpy(i->type, 64, L"File folder");
    WIN32_FILE_ATTRIBUTE_DATA d; if (GetFileAttributesExW(path, GetFileExInfoStandard, &d)) i->mt = d.ftLastWriteTime;
}
/* ---- recycle bin (own, works the same on Wine/Winlator) ---- */
static WCHAR g_trash[MAX_PATH];
static const WCHAR *trash_dir(void) { if (!g_trash[0]) { path_join(g_trash, MAX_PATH, CONFIG_DIR, L"Trash"); CreateDirectoryW(g_trash, NULL); } return g_trash; }
static const WCHAR *trash_orig(const WCHAR *stored) {
    int l = lstrlenW(stored); for (int i = 0; i < C.trash_idx.n; i++) { const WCHAR *s = C.trash_idx.v[i]; const WCHAR *bar = wcschr(s, '|'); if (bar && (int)(bar - s) == l && !_wcsnicmp(s, stored, l)) return bar + 1; } return NULL;
}
static int in_trash(const WCHAR *p) { return under_path(p, trash_dir()); }
/* ---- Computer / apps tab ---- */
static const WCHAR *app_group(const WCHAR *p) {
    if (StrStrIW(p, L"\\Start Menu\\")) return L"Start Menu"; if (StrStrIW(p, L"\\Desktop\\")) return L"Desktop"; if (StrStrIW(p, L"\\Program Files")) return L"Program Files";
    WCHAR w[MAX_PATH]; GetWindowsDirectoryW(w, MAX_PATH); if (under_path(p, w)) return L"System"; return L"Added";
}
static int apps_seen(Tab *t, const WCHAR *p) { for (int i = 0; i < t->n; i++) if (!lstrcmpiW(t->it[i].path, p)) return 1; return 0; }
static int app_skip_name(const WCHAR *n) {
    static const WCHAR *bad[] = { L"unins", L"uninst", L"crash", L"helper", L"update", L"setup", L"redist", L"vc_", L"vcredist", L"dxsetup", L"install", L"dotnet", L"report", NULL };
    for (int i = 0; bad[i]; i++) if (StrStrIW(n, bad[i])) return 1; return 0;
}
static void apps_push(Tab *t, const WCHAR *path, int ordv) {
    if (t->n >= 900 || sl_find(&C.apps_hide, path) >= 0 || apps_seen(t, path)) return; WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return;
    Item *i = tab_add(t); scpy(i->path, MAX_PATH, path); i->dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0; scpy(i->name, 256, base_name(path));
    if (!i->dir) { WCHAR *e = PathFindExtensionW(i->name); if (*e && !lstrcmpiW(e, L".lnk")) *e = 0; else if (*e && (!lstrcmpiW(e, L".exe") || !lstrcmpiW(e, L".bat") || !lstrcmpiW(e, L".cmd") || !lstrcmpiW(e, L".com") || !lstrcmpiW(e, L".msi"))) *e = 0; }
    scpy(i->type, 64, app_group(path)); i->ord = ordv; i->mt = d.ftLastWriteTime; i->size = i->dir ? 0 : (((u64)d.nFileSizeHigh << 32) | d.nFileSizeLow);
}
static void apps_scan(Tab *t, const WCHAR *dir, int depth, int maxd, int lnk, int exe) {
    WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, dir, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do { if (t->n >= 900) break; if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; WCHAR c[MAX_PATH]; path_join(c, MAX_PATH, dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (depth < maxd && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) apps_scan(t, c, depth + 1, maxd, lnk, exe); }
        else { const WCHAR *e = PathFindExtensionW(fd.cFileName); if (app_skip_name(fd.cFileName)) continue; if ((lnk && !lstrcmpiW(e, L".lnk")) || (exe && !lstrcmpiW(e, L".exe"))) apps_push(t, c, 100000 + t->n); } } while (FindNextFileW(h, &fd)); FindClose(h);
}
static void read_games(Tab *t);
static void scan_backups(int force);
static void game_remove(void);
static void game_rename(int idx, const WCHAR *nn);
static void read_wlbs(Tab *t);
static void wlb_remove(void);
static void wlb_rename(int idx, const WCHAR *nn);
static void wlb_open_idx(int idx);
static int wlb_icon_of(int idx, WCHAR *out);
static void read_apps(Tab *t) {
    for (int k = 0; k < C.apps.n; k++) if (path_exists(C.apps.v[k])) apps_push(t, C.apps.v[k], k);
    WCHAR d[MAX_PATH]; static const int sf[] = { 0x10, 0x19 }; for (int k = 0; k < 2; k++) if (SHGetSpecialFolderPathW(NULL, d, sf[k], FALSE)) apps_scan(t, d, 0, 1, 1, 1);
    static const int sm[] = { 0x17, 0x02 }; for (int k = 0; k < 2; k++) if (SHGetSpecialFolderPathW(NULL, d, sm[k], FALSE)) apps_scan(t, d, 0, 3, 1, 0);
    static const WCHAR *pf[] = { L"%ProgramFiles%", L"%ProgramFiles(x86)%", L"%ProgramW6432%", L"C:\\Program Files", L"C:\\Program Files (x86)" };
    for (int k = 0; k < 5; k++) { WCHAR b[MAX_PATH]; ExpandEnvironmentStringsW(pf[k], b, MAX_PATH); if (b[0] != '%' && dir_exists(b)) apps_scan(t, b, 0, 2, 0, 1); }
    if (!C.hide_apps_sys) { WCHAR w[MAX_PATH], s[MAX_PATH]; GetWindowsDirectoryW(w, MAX_PATH); GetSystemDirectoryW(s, MAX_PATH);
        static const WCHAR *sys[] = { L"notepad.exe", L"wordpad.exe", L"write.exe", L"mspaint.exe", L"calc.exe", L"cmd.exe", L"control.exe", L"regedit.exe", L"taskmgr.exe", L"winecfg.exe", L"explorer.exe", L"uninstaller.exe", L"msiexec.exe", L"wineboot.exe", L"winefile.exe", L"clock.exe", L"oleview.exe", L"progman.exe" };
        for (int k = 0; k < 18; k++) { WCHAR p[MAX_PATH]; path_join(p, MAX_PATH, w, sys[k]); if (!path_exists(p)) path_join(p, MAX_PATH, s, sys[k]); if (path_exists(p)) apps_push(t, p, 200000 + k); } }
}
/* archive view (arcview.h): an archive opened like a folder */
static int av_is(const WCHAR *p); static int av_split(const WCHAR *p, WCHAR *arc, WCHAR *inner); static void av_read(Tab *t); static void av_open_item(Item *it); static int av_prepare_preview(const Item *it, Item *out); static void av_up(void); static void av_enter(const WCHAR *archive);
static WCHAR g_av_open_after[MAX_PATH]; static int arc_kind_of(const WCHAR *p);
#define AV_BLOCK() do { if (av_is(curtab()->path)) { toast(L"Archives are read-only here - use Extract (right-click)"); return; } } while (0)
static void read_special(Tab *t) {
    WCHAR h[MAX_PATH], p[MAX_PATH]; home_dir(h);
    if (av_is(t->path)) { av_read(t); return; }
    if (!wcscmp(t->path, L"::apps")) { read_apps(t); return; }
    if (!wcscmp(t->path, L"::games")) { read_games(t); return; }
    if (!wcscmp(t->path, L"::winlator")) { read_wlbs(t); return; }
    if (!wcscmp(t->path, L"::trash")) {
        WCHAR pat[MAX_PATH]; const WCHAR *td = trash_dir(); path_join(pat, MAX_PATH, td, L"*"); WIN32_FIND_DATAW fd; HANDLE f = FindFirstFileW(pat, &fd); if (f == INVALID_HANDLE_VALUE) return;
        do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; Item *i = tab_add(t); item_from_fd(i, td, &fd); const WCHAR *o = trash_orig(fd.cFileName); if (o) { WCHAR par[MAX_PATH]; parent_of(o, par); scpy(i->type, 64, par[0] ? par : o); } } while (FindNextFileW(f, &fd)); FindClose(f); return;
    }
    if (!t->path[0]) {                              /* This PC: folders + drives */
        { static const WCHAR *n[] = { L"Desktop", L"Documents", L"Downloads", L"Music", L"Pictures", L"Videos" }; for (int k = 0; k < 6; k++) { path_join(p, MAX_PATH, h, n[k]); add_folder_item(t, p, 0); } }
        DWORD mask = GetLogicalDrives();
        for (int k = 0; k < 26; k++) {
            if (!(mask & (1u << k))) continue;
            WCHAR root[4] = { (WCHAR)('A' + k), ':', '\\', 0 }; UINT dt = GetDriveTypeW(root);
            const WCHAR *tn = dt == DRIVE_REMOVABLE ? L"Removable Disk" : dt == DRIVE_REMOTE ? L"Network Drive" : dt == DRIVE_CDROM ? L"CD Drive" : L"Local Disk";
            Item *i = tab_add(t); scpy(i->path, MAX_PATH, root); i->dir = 1; i->kind = 1; scpy(i->type, 64, tn);
            wfmt(i->name, 256, L"%lc: (%ls)", root[0], tn);
            u64 tot = 0; u64 fr = free_space(root, &tot); i->size = tot; i->freeb = fr;
        }
    } else if (!wcscmp(t->path, L"::quick")) {
        for (int k = 0; k < C.quick.n; k++) if (dir_exists(C.quick.v[k])) add_folder_item(t, C.quick.v[k], 0);   /* no built-in folders: only what the user pinned */
        for (int k = 0; k < C.favorites.n; k++) if (sl_find(&C.quick, C.favorites.v[k]) < 0) add_folder_item(t, C.favorites.v[k], 0);
    } else if (!wcscmp(t->path, L"::fav")) {
        for (int k = 0; k < C.favorites.n; k++) add_folder_item(t, C.favorites.v[k], 0);
    } else if (!wcscmp(t->path, L"::recent")) {
        for (int k = 0; k < C.recent_files.n; k++) {
            WIN32_FIND_DATAW fd; HANDLE f = FindFirstFileW(C.recent_files.v[k], &fd);
            if (f == INVALID_HANDLE_VALUE) continue; FindClose(f);
            WCHAR dir[MAX_PATH]; parent_of(C.recent_files.v[k], dir); Item *i = tab_add(t); item_from_fd(i, dir, &fd);
            scpy(i->path, MAX_PATH, C.recent_files.v[k]);
        }
        for (int k = 0; k < C.recent_folders.n; k++) add_folder_item(t, C.recent_folders.v[k], 0);
    }
}
static HANDLE ff_first(const WCHAR *pat, WIN32_FIND_DATAW *fd) {   /* basic info level = no 8.3 short names + large fetch buffer: much faster on Wine / Android storage */
    HANDLE h = FindFirstFileExW(pat, (FINDEX_INFO_LEVELS)1, fd, FindExSearchNameMatch, NULL, 2);
    if (h == INVALID_HANDLE_VALUE) { DWORD e = GetLastError(); if (e == ERROR_INVALID_PARAMETER || e == ERROR_CALL_NOT_IMPLEMENTED) h = FindFirstFileW(pat, fd); }
    return h;
}
static void nav_seed(const WCHAR *dir, WCHAR **names, int n);
static void read_dir(Tab *t, WCHAR *err) {
    err[0] = 0; WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, t->path, L"*");
    WIN32_FIND_DATAW fd; HANDLE h = ff_first(pat, &fd); WCHAR **dn = NULL; int nd = 0, dcap = 0;
    if (h == INVALID_HANDLE_VALUE) { wfmt(err, 160, L"Cannot open folder (error %lu)", GetLastError()); return; }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (!C.show_hidden && hidden_name(fd.cFileName, fd.dwFileAttributes)) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && nd < 400) { if (nd == dcap) { dcap = dcap ? dcap * 2 : 32; dn = (WCHAR **)realloc(dn, dcap * sizeof(WCHAR *)); } dn[nd++] = wdup(fd.cFileName); }
        item_from_fd(tab_add(t), t->path, &fd);
    } while (FindNextFileW(h, &fd));
    FindClose(h); nav_seed(t->path, dn, nd);
}

/* ---- recursive search (worker thread) ---- */
static void sctx_release(SearchCtx *c) {
    if (InterlockedDecrement(&c->refs) == 0) { DeleteCriticalSection(&c->cs); free(c->res); free(c); }
}
static void search_walk(SearchCtx *c, const WCHAR *dir, int depth) {
    WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, dir, L"*");
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (c->cancel) break;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (!c->hidden && hidden_name(fd.cFileName, fd.dwFileAttributes)) continue;
        int isd = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int match = c->wild ? PathMatchSpecW(fd.cFileName, c->q) : (StrStrIW(fd.cFileName, c->q) != NULL);
        if (match) {
            EnterCriticalSection(&c->cs);
            if (c->n < c->limit) {
                if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 512; c->res = (Item *)realloc(c->res, c->cap * sizeof(Item)); }
                Item *i = &c->res[c->n++]; memset(i, 0, sizeof *i); item_from_fd(i, dir, &fd); scpy(i->type, 64, dir);
            } else c->cancel = 1;
            LeaveCriticalSection(&c->cs);
        }
        if (isd && c->sub && depth < 24 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            WCHAR sub[MAX_PATH]; path_join(sub, MAX_PATH, dir, fd.cFileName); search_walk(c, sub, depth + 1);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static DWORD WINAPI search_thread(LPVOID p) {
    SearchCtx *c = (SearchCtx *)p; search_walk(c, c->root, 0); c->done = 1; sctx_release(c); return 0;
}
static void cancel_search(void) {
    if (S.search) { S.search->cancel = 1; sctx_release(S.search); S.search = NULL; }
    for (int i = 0; i < S.ntabs; i++) S.tabs[i].searching = 0;
}
static void start_search(const WCHAR *q) {
    Tab *t = curtab(); cancel_search();
    SearchCtx *c = (SearchCtx *)calloc(1, sizeof *c); InitializeCriticalSection(&c->cs); c->refs = 2;
    scpy(c->root, MAX_PATH, t->path); scpy(c->q, 256, q); c->wild = wcspbrk(q, L"*?") != NULL;
    c->sub = C.search_subfolders; c->limit = C.search_limit; c->hidden = C.show_hidden;
    S.search = c; t->searching = 1; tab_clear_items(t); rebuild_view(t); t->scroll = 0;
    HANDLE h = CreateThread(NULL, 0, search_thread, c, 0, NULL);
    if (h) CloseHandle(h); else { c->done = 1; c->refs = 1; t->searching = 0; }
    redraw();
}
static void poll_search(void) {
    SearchCtx *c = S.search; Tab *t = curtab(); if (!c || !t->searching) return;
    int added = 0;
    EnterCriticalSection(&c->cs);
    for (; c->taken < c->n; c->taken++) { Item *d = tab_add(t); *d = c->res[c->taken]; added++; }
    int done = c->done, total = c->n, hit = c->cancel;
    LeaveCriticalSection(&c->cs);
    if (added) rebuild_view(t);
    if (done) {
        wfmt(S.status_msg, 160, L"Search finished: %d found%ls", total, hit ? L" (limit reached)" : L"");
        sctx_release(c); S.search = NULL; t->searching = 1;   /* keep results shown as search mode */
    } else wfmt(S.status_msg, 160, L"Searching... %d found", total);
    if (added || done) redraw();
}

/* ---- reload / navigate ---- */
static void nav_rebuild(void);
static void tree_reveal(const WCHAR *path);
static void sel_clear(Tab *t) { for (int i = 0; i < t->n; i++) t->it[i].sel = 0; t->focus = t->anchor = -1; }
static void preview_update(void);
static void reload(int keep) {
    Tab *t = curtab(); SL keepsel = { 0 };
    if (keep) for (int i = 0; i < t->n; i++) if (t->it[i].sel) sl_add(&keepsel, t->it[i].path);
    int sc = t->scroll;
    if (t->filter[0] && t->path[0] && !is_special(t->path) && C.search_subfolders) {
        S.nav_t = 0; start_search(t->filter); sl_clear(&keepsel); free(keepsel.v); return;
    }
    cancel_search(); t->searching = 0; tab_clear_items(t); WCHAR err[160] = L"";
    if (!t->path[0] || is_special(t->path)) read_special(t); else read_dir(t, err);
    rebuild_view(t);
    for (int i = 0; i < t->n; i++) if (sl_find(&keepsel, t->it[i].path) >= 0) t->it[i].sel = 1;
    sl_clear(&keepsel); free(keepsel.v);
    t->scroll = keep ? sc : 0; scpy(S.status_msg, 160, err); S.nav_t = 0;
    preview_update(); redraw();
}
static void set_title(void) {
    Tab *t = curtab(); WCHAR ti[MAX_PATH + 32];
    const WCHAR *n = !t->path[0] ? L"This PC" : !wcscmp(t->path, L"::apps") ? (C.apps_title[0] ? C.apps_title : L"Computer") : !wcscmp(t->path, L"::trash") ? L"Recycle Bin" : !wcscmp(t->path, L"::games") ? L"Games" : !wcscmp(t->path, L"::winlator") ? L"Winlator Backup" : !wcscmp(t->path, L"::quick") ? cur_style()->sec[0] : !wcscmp(t->path, L"::recent") ? cur_style()->sec[1]
                   : !wcscmp(t->path, L"::fav") ? cur_style()->sec[2] : (base_name(t->path)[0] ? base_name(t->path) : t->path);
    wfmt(ti, MAX_PATH + 32, L"%ls - %ls", n, cur_style()->label); SetWindowTextW(S.hwnd, ti); scpy(S.title, MAX_PATH + 64, ti); redraw();
}
static void set_search_text(const WCHAR *s) { S.noevent++; SetWindowTextW(S.e_search, s); S.noevent--; }
static void navigate(const WCHAR *path, int push) {
    WCHAR p[MAX_PATH]; scpy(p, MAX_PATH, path); Tab *t = curtab();
    if (p[0] && !is_special(p)) { norm_path(p); if (!dir_exists(p)) { toast(L"Folder not found"); return; } }
    cancel_search(); t->filter[0] = 0; set_search_text(L""); scpy(t->path, MAX_PATH, p);
    if (push) {
        while (t->hist.n > t->hidx + 1) sl_del(&t->hist, t->hist.n - 1);
        if (!t->hist.n || !wieq(t->hist.v[t->hist.n - 1], p)) sl_add(&t->hist, p);
        t->hidx = t->hist.n - 1;
    }
    sel_clear(t); t->scroll = 0; tree_reveal(p);
    if (p[0] && !is_special(p)) { sl_front(&C.recent_folders, p, 12); scpy(C.last_dir, MAX_PATH, p); }
    vl_apply(p); reload(0); set_title();
}
static void go_back(void) { Tab *t = curtab(); if (t->hidx > 0) { t->hidx--; navigate(t->hist.v[t->hidx], 0); } }
static void go_fwd(void) { Tab *t = curtab(); if (t->hidx < t->hist.n - 1) { t->hidx++; navigate(t->hist.v[t->hidx], 0); } }
static void go_up(void) {
    Tab *t = curtab(); if (!t->path[0]) return; if (av_is(t->path)) { av_up(); return; }
    if (is_special(t->path)) { navigate(L"", 1); return; }
    WCHAR p[MAX_PATH]; parent_of(t->path, p); navigate(p, 1);
}

/* ---- tabs ---- */
static void tab_init(Tab *t, const WCHAR *path) {
    memset(t, 0, sizeof *t); scpy(t->path, MAX_PATH, path); sl_add(&t->hist, path); t->focus = t->anchor = -1;
}
static void switch_tab(int i) {
    if (i < 0 || i >= S.ntabs) return; cancel_search(); S.cur = i; vl_apply(curtab()->path);
    set_search_text(curtab()->filter); set_title(); reload(1);
}
static void new_tab(const WCHAR *path) {
    if (S.ntabs >= FM_MAXTABS) { toast(L"Too many tabs"); return; }
    WCHAR p[MAX_PATH]; scpy(p, MAX_PATH, path ? path : curtab()->path); if (p[0] && !is_special(p)) norm_path(p);
    if (p[0] && !is_special(p) && !dir_exists(p)) p[0] = 0;
    tab_init(&S.tabs[S.ntabs], p); S.cur = S.ntabs++; set_search_text(L""); set_title(); reload(0);
}
static void tab_free(Tab *t) { sl_clear(&t->hist); free(t->hist.v); free(t->it); free(t->view); }
static void close_tab(int i) {
    if (i < 0 || i >= S.ntabs || S.tabs[i].pinned) return;
    if (S.ntabs == 1) { navigate(L"::quick", 1); return; }
    cancel_search(); tab_free(&S.tabs[i]);
    memmove(&S.tabs[i], &S.tabs[i + 1], (S.ntabs - i - 1) * sizeof(Tab)); S.ntabs--;
    if (S.cur >= S.ntabs) S.cur = S.ntabs - 1; else if (S.cur > i) S.cur--;
    set_search_text(curtab()->filter); set_title(); reload(1);
}

static void tab_move(int from, int to) {   /* drag-to-reorder of the folder tabs */
    if (from < 0 || from >= S.ntabs || to < 0 || to >= S.ntabs || from == to) return; cancel_search(); static Tab tmp; tmp = S.tabs[from];
    if (to < from) memmove(&S.tabs[to + 1], &S.tabs[to], (size_t)(from - to) * sizeof(Tab)); else memmove(&S.tabs[from], &S.tabs[from + 1], (size_t)(to - from) * sizeof(Tab));
    S.tabs[to] = tmp; if (S.cur == from) S.cur = to; else if (from < S.cur && to >= S.cur) S.cur--; else if (from > S.cur && to <= S.cur) S.cur++; set_title(); redraw();
}

/* ---- selection ---- */
static int sel_count(Tab *t, u64 *bytes) {
    int n = 0; u64 b = 0;
    for (int i = 0; i < t->n; i++) if (t->it[i].sel) { n++; b += t->it[i].size; }
    if (bytes) *bytes = b; return n;
}
static Item *focus_item(Tab *t) { return (t->focus >= 0 && t->focus < t->nv) ? &t->it[t->view[t->focus]] : NULL; }
static void sel_view(int vi, int ctrl, int shift) {
    Tab *t = curtab(); if (vi < 0 || vi >= t->nv) return;
    if (shift && t->anchor >= 0 && t->anchor < t->nv) {
        if (!ctrl) for (int i = 0; i < t->n; i++) t->it[i].sel = 0;
        int a = t->anchor < vi ? t->anchor : vi, b = t->anchor < vi ? vi : t->anchor;
        for (int i = a; i <= b; i++) t->it[t->view[i]].sel = 1;
    } else if (ctrl) { Item *x = &t->it[t->view[vi]]; x->sel = !x->sel; t->anchor = vi; }
    else { for (int i = 0; i < t->n; i++) t->it[i].sel = 0; t->it[t->view[vi]].sel = 1; t->anchor = vi; }
    t->focus = vi; preview_update(); redraw();
}
static void select_all(void) { Tab *t = curtab(); for (int i = 0; i < t->nv; i++) t->it[t->view[i]].sel = 1; preview_update(); redraw(); }
static void invert_sel(void) { Tab *t = curtab(); for (int i = 0; i < t->nv; i++) { Item *x = &t->it[t->view[i]]; x->sel = !x->sel; } preview_update(); redraw(); }
static void collect_sel(Tab *t, SL *out) {
    for (int i = 0; i < t->nv; i++) { Item *x = &t->it[t->view[i]]; if (x->sel && x->kind != 1) sl_add(out, x->path); }
}

/* ---- file operations ---- */
static int fm_msgbox(const WCHAR *text, const WCHAR *title, UINT flags);
/* ---- shared progress for background operations (copy, move, delete, compress, extract, backup, restore) ---- */
typedef struct { volatile LONG active, cancel, done, total, errs, nerrlines, del_count, nobytes, sync; DWORD tid; WCHAR title[64], item[MAX_PATH]; WCHAR errlog[2600]; WCHAR msg[160]; DWORD t0; } PG;
/* Every background operation (copy, move, delete, extract, compress, backup ...) owns one progress slot, so several can run at the same time.
   g_pg is the slot of the calling thread (a worker's own operation, or the UI thread's synchronous one); a thread without a slot sees an inactive dummy. */
#define MAXPG 12
static PG g_pgs[MAXPG], g_pg_none; static volatile LONG g_pg_used[MAXPG]; static RECT g_pg_cancel[MAXPG];
static DWORD g_tls_pg = TLS_OUT_OF_INDEXES, g_tls_tc = TLS_OUT_OF_INDEXES; static CRITICAL_SECTION g_ask_cs, g_trash_cs; static volatile LONG g_ask_ready;
static void tls_init(void) { if (g_tls_pg == TLS_OUT_OF_INDEXES) g_tls_pg = TlsAlloc(); if (g_tls_tc == TLS_OUT_OF_INDEXES) g_tls_tc = TlsAlloc(); if (!g_ask_ready) { InitializeCriticalSection(&g_ask_cs); InitializeCriticalSection(&g_trash_cs); g_ask_ready = 1; } }
static void __attribute__((constructor)) tls_ctor(void) { tls_init(); }
static PG *cur_pg(void) { PG *p = g_tls_pg == TLS_OUT_OF_INDEXES ? NULL : (PG *)TlsGetValue(g_tls_pg); return p ? p : &g_pg_none; }
#define g_pg (*cur_pg())
/* per-thread state of an extraction / compression / folder walk (was a set of globals) */
typedef struct { int ex_mode, ex_applied, ex_cancel, ex_nsel; HWND ex_hwnd; char *ex_sel; SL ex_names; u64 ex_ticked; int tp_lo, tp_hi, depth; } TCtx;
static TCtx *tc(void) { tls_init(); TCtx *c = (TCtx *)TlsGetValue(g_tls_tc); if (!c) { c = (TCtx *)calloc(1, sizeof *c); c->ex_mode = 1; c->tp_hi = 100; TlsSetValue(g_tls_tc, c); } return c; }
static void tc_free(void) { if (g_tls_tc == TLS_OUT_OF_INDEXES) return; TCtx *c = (TCtx *)TlsGetValue(g_tls_tc); if (c) { free(c); TlsSetValue(g_tls_tc, NULL); } }
#define g_pg_depth (tc()->depth)
#define g_ex_mode (tc()->ex_mode)
#define g_ex_applied (tc()->ex_applied)
#define g_ex_cancel (tc()->ex_cancel)
#define g_ex_nsel (tc()->ex_nsel)
#define g_ex_hwnd (tc()->ex_hwnd)
#define g_ex_sel (tc()->ex_sel)
#define g_ex_names (tc()->ex_names)
#define g_ex_ticked (tc()->ex_ticked)
#define g_tp_lo (tc()->tp_lo)
#define g_tp_hi (tc()->tp_hi)
#define PG_MINE() (g_pg.active && g_pg.tid == GetCurrentThreadId())   /* only the thread that started the operation reports on it */
static int pg_slot_of(const PG *p) { return (int)(p - g_pgs); }
static void pg_fill(PG *p, const WCHAR *title, LONG total) { memset(p, 0, sizeof *p); scpy(p->title, 64, title); wfmt(p->msg, 160, L"%ls...", title); p->total = total; p->t0 = GetTickCount(); p->tid = GetCurrentThreadId(); p->active = 1; }
static void pg_begin(const WCHAR *title, LONG total) {
    tls_init(); PG *cur = (PG *)TlsGetValue(g_tls_pg); if (cur) { pg_fill(cur, title, total); return; }   /* this thread already owns a slot (the UI thread) */
    for (int i = 0; i < MAXPG; i++) if (InterlockedCompareExchange(&g_pg_used[i], 1, 0) == 0) { pg_fill(&g_pgs[i], title, total); TlsSetValue(g_tls_pg, &g_pgs[i]); return; }
}
static void pg_pump(void) { static DWORD last; DWORD n = GetTickCount(); if (g_pg.sync && n - last > 90) { last = n; InvalidateRect(S.hwnd, NULL, FALSE); UpdateWindow(S.hwnd); } }
static int pg_begin_sync(const WCHAR *title, LONG total) { if (g_pg.active) return 0; pg_begin(title, total); if (!g_pg.active) return 0; g_pg.sync = 1; pg_pump(); return 1; }   /* for work done on the UI thread: repaints itself */
static void pg_total(LONG total) { if (PG_MINE()) g_pg.total = total; }
static void pg_item(const WCHAR *n) { if (!PG_MINE()) return; scpy(g_pg.item, MAX_PATH, n ? n : L""); pg_pump(); }
static void pg_add(LONG n) { if (n > 0 && PG_MINE()) { InterlockedExchangeAdd(&g_pg.done, n); pg_pump(); } }
static void pg_addk(LONG n) { if (!g_pg.nobytes) pg_add(n); }
static LONG pg_kb(u64 b) { return (LONG)((b + 1023) >> 10); }
static void pg_addb(u64 b) { pg_add(pg_kb(b)); }
static void pg_err(const WCHAR *what, const WCHAR *path, DWORD code) {
    if (g_pg.cancel || !PG_MINE()) return; InterlockedIncrement(&g_pg.errs); if (g_pg.nerrlines >= 12) return; WCHAR why[160] = L""; if (code) { FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, why, 150, NULL); int l = lstrlenW(why); while (l > 0 && (why[l - 1] == '\r' || why[l - 1] == '\n' || why[l - 1] == ' ')) why[--l] = 0; }
    WCHAR line[MAX_PATH + 260]; wfmt(line, MAX_PATH + 260, L"%ls: %ls%ls%ls\n", what, path ? path : L"", why[0] ? L"  -  " : L"", why); if (lstrlenW(g_pg.errlog) + lstrlenW(line) < 2500) { lstrcatW(g_pg.errlog, line); InterlockedIncrement(&g_pg.nerrlines); }
}
static void pg_end(void) {
    PG *p = &g_pg; if (p == &g_pg_none || p->tid != GetCurrentThreadId()) return; p->active = 0;
    if (!p->sync) { TlsSetValue(g_tls_pg, NULL); g_pg_used[pg_slot_of(p)] = 0; }   /* a worker gives its slot back; the UI thread keeps its own so pg_report can still read it */
    p->sync = 0;
}
static void pg_report_raw(const WCHAR *summary, LONG errs, LONG nerr, const WCHAR *errlog) {   /* tells the user about problems that happened during the operation */
    if (errs <= 0) return; WCHAR *m = (WCHAR *)malloc(3300 * sizeof(WCHAR)); wfmt(m, 3300, L"%ls\n\n%ld problem(s):\n%ls%ls", summary, (long)errs, errlog, errs > nerr ? L"..." : L"");
    MessageBeep(MB_ICONWARNING); fm_msgbox(m, L"Finished with errors", MB_OK | MB_ICONWARNING); free(m);
}
static void pg_report(const WCHAR *summary) {
    PG *p = &g_pg; if (p->errs <= 0) return; LONG e = p->errs, n = p->nerrlines; WCHAR *lg = wdup(p->errlog); p->errs = 0; p->nerrlines = 0; p->errlog[0] = 0; pg_report_raw(summary, e, n, lg ? lg : L""); free(lg);
}
static int pg_sync_end(const WCHAR *summary) { pg_end(); if (summary) pg_report(summary); InvalidateRect(S.hwnd, NULL, FALSE); return 1; }
/* ---- several operations at once ---- */
typedef struct { WCHAR msg[160]; LONG errs, nerr; WCHAR errlog[2600]; int cancelled; } JobRes;
static volatile LONG g_njobs;
static int job_acquire(void) {   /* UI thread, before a worker is started */
    int mx = C.max_jobs; if (mx < 1) mx = 1; if (mx > 8) mx = 8;
    if (g_njobs >= mx) { WCHAR m[160]; if (mx == 1) scpy(m, 160, L"Another operation is running"); else wfmt(m, 160, L"%d operations are already running - wait for one to finish (limit: Settings > Performance)", mx); toast(m); return 0; }
    InterlockedIncrement(&g_njobs); return 1;
}
static void job_release(void) { if (g_njobs > 0) InterlockedDecrement(&g_njobs); }
static void job_finish(HWND hwnd, int fail, const WCHAR *msg) {   /* last call of every worker: hands the result to the UI thread and frees the slot */
    JobRes *r = (JobRes *)calloc(1, sizeof *r); PG *p = &g_pg; scpy(r->msg, 160, msg ? msg : p->msg); r->errs = p->errs; r->nerr = p->nerrlines; lstrcpynW(r->errlog, p->errlog, 2600); r->cancelled = (int)p->cancel;
    pg_end(); tc_free(); PostMessageW(hwnd, WM_APP_TASKDONE, fail, (LPARAM)r);
}
static int pg_any_active(void) { for (int i = 0; i < MAXPG; i++) if (g_pgs[i].active) return 1; return 0; }
static void pg_cancel_all(void) { for (int i = 0; i < MAXPG; i++) if (g_pgs[i].active) g_pgs[i].cancel = 1; }
static int pg_status(WCHAR *out, int cap) {   /* text for the status bar while background operations run */
    int n = 0; const PG *f = NULL; for (int i = 0; i < MAXPG; i++) if (g_pgs[i].active && !g_pgs[i].sync) { if (!f) f = &g_pgs[i]; n++; }
    if (!n) return 0; if (n == 1) scpy(out, cap, f->msg[0] ? f->msg : f->title); else wfmt(out, cap, L"%d operations running", n); return n;
}
static void tree_scan(const WCHAR *p, int skip_dosdev, u64 *kb, u64 *cnt, int depth) {   /* size (KB, rounded per file) and number of entries */
    if (g_pg.cancel || depth > 60) return; DWORD a = GetFileAttributesW(p); if (a == INVALID_FILE_ATTRIBUTES) return;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { WIN32_FILE_ATTRIBUTE_DATA d; if (GetFileAttributesExW(p, GetFileExInfoStandard, &d)) *kb += ((((u64)d.nFileSizeHigh << 32) | d.nFileSizeLow) + 1023) >> 10; (*cnt)++; return; }
    (*cnt)++; if (a & FILE_ATTRIBUTE_REPARSE_POINT) return; WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, p, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; if (skip_dosdev && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!lstrcmpiW(fd.cFileName, L"dosdevices") || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) continue;
        WCHAR c[MAX_PATH]; path_join(c, MAX_PATH, p, fd.cFileName); tree_scan(c, skip_dosdev, kb, cnt, depth + 1); if (g_pg.cancel) break; } while (FindNextFileW(h, &fd)); FindClose(h);
}
static void clear_ro(const WCHAR *p) {
    DWORD a = GetFileAttributesW(p); if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) SetFileAttributesW(p, a & ~FILE_ATTRIBUTE_READONLY);
}
static int delete_tree(const WCHAR *p) {
    DWORD a = GetFileAttributesW(p); if (a == INVALID_FILE_ATTRIBUTES) return 1; if (g_pg.cancel) return 0; if (g_pg_depth > 60) return 0;
    clear_ro(p);
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
            WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, p, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                     WCHAR c[MAX_PATH]; path_join(c, MAX_PATH, p, fd.cFileName); g_pg_depth++; delete_tree(c); g_pg_depth--; if (g_pg.cancel) break;
                } while (FindNextFileW(h, &fd)); FindClose(h);
            }
        }
        int ok = RemoveDirectoryW(p) != 0; if (g_pg.del_count) pg_add(1); if (!ok) pg_err(L"Cannot delete folder", p, GetLastError()); return ok;
    }
    pg_item(base_name(p)); int ok = DeleteFileW(p) != 0; if (g_pg.del_count) pg_add(1); if (!ok) pg_err(L"Cannot delete", p, GetLastError()); return ok;
}
typedef struct { LONG last, size_kb; } CpState;
static DWORD CALLBACK cp_prog(LARGE_INTEGER tot, LARGE_INTEGER xf, LARGE_INTEGER st, LARGE_INTEGER sx, DWORD stream, DWORD reason, HANDLE hs, HANDLE hd, LPVOID data) {
    (void)st; (void)sx; (void)stream; (void)reason; (void)hs; (void)hd; (void)tot; CpState *s = (CpState *)data; LONG now = (LONG)(xf.QuadPart >> 10); if (now > s->last) { pg_addk(now - s->last); s->last = now; } return g_pg.cancel ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}
static int copy_tree(const WCHAR *src, const WCHAR *dst) {
    if (g_pg.cancel) return 0; DWORD a = GetFileAttributesW(src); if (a == INVALID_FILE_ATTRIBUTES) { pg_err(L"Not found", src, GetLastError()); return 0; }
    if (a & FILE_ATTRIBUTE_DIRECTORY) {
        if (under_path(dst, src)) { pg_err(L"Cannot copy a folder into itself", src, 0); return 0; }
        if (g_pg_depth > 60) { pg_err(L"Folders nested too deeply (link loop?)", src, 0); return 0; }
        if (!CreateDirectoryW(dst, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { pg_err(L"Cannot create folder", dst, GetLastError()); return 0; }
        WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, src, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd);
        int ok = 1; if (h == INVALID_HANDLE_VALUE) return 1;
        do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
             WCHAR s2[MAX_PATH], d2[MAX_PATH]; path_join(s2, MAX_PATH, src, fd.cFileName); path_join(d2, MAX_PATH, dst, fd.cFileName);
             g_pg_depth++; if (!copy_tree(s2, d2)) ok = 0; g_pg_depth--; if (g_pg.cancel) { ok = 0; break; }
        } while (FindNextFileW(h, &fd)); FindClose(h); return ok;
    }
    pg_item(base_name(src)); WIN32_FILE_ATTRIBUTE_DATA ad; CpState cs = { 0, 0 }; if (GetFileAttributesExW(src, GetFileExInfoStandard, &ad)) cs.size_kb = pg_kb(((u64)ad.nFileSizeHigh << 32) | ad.nFileSizeLow);
    if (path_exists(dst)) clear_ro(dst); BOOL cancel = FALSE; int ok = CopyFileExW(src, dst, cp_prog, &cs, &cancel, 0) != 0;
    if (ok) { if (cs.size_kb > cs.last) pg_addk(cs.size_kb - cs.last); } else { DWORD e = GetLastError(); if (cs.last == 0 && !g_pg.cancel && e == ERROR_INVALID_FUNCTION) { ok = CopyFileW(src, dst, FALSE) != 0; if (ok) pg_addk(cs.size_kb); else e = GetLastError(); } if (!ok) { if (g_pg.cancel) DeleteFileW(dst); else pg_err(L"Cannot copy", src, e); if (cs.size_kb > cs.last) pg_addk(cs.size_kb - cs.last); } }
    return ok;
}
static int trash_put_locked(const WCHAR *src) {
    WCHAR dst[MAX_PATH]; const WCHAR *td = trash_dir(); unique_name(td, base_name(src), dir_exists(src), dst, MAX_PATH); clear_ro(src);
    int ok = MoveFileExW(src, dst, MOVEFILE_COPY_ALLOWED) != 0; if (!ok) { ok = copy_tree(src, dst); if (ok) delete_tree(src); else delete_tree(dst); }
    if (ok) { WCHAR e[MAX_PATH * 2 + 4]; wfmt(e, MAX_PATH * 2 + 4, L"%ls|%ls", base_name(dst), src); sl_add(&C.trash_idx, e); } return ok;
}
static int trash_put(const WCHAR *src) { EnterCriticalSection(&g_trash_cs); int ok = trash_put_locked(src); LeaveCriticalSection(&g_trash_cs); return ok; }   /* one at a time: the index and the unique names are shared by every running operation */
static int trash_restore_locked(const WCHAR *stored_path) {
    const WCHAR *o = trash_orig(base_name(stored_path)); WCHAR dst[MAX_PATH], par[MAX_PATH]; if (!o) { WCHAR h[MAX_PATH]; home_dir(h); path_join(dst, MAX_PATH, h, base_name(stored_path)); } else scpy(dst, MAX_PATH, o);
    parent_of(dst, par); if (par[0] && !dir_exists(par)) SHCreateDirectoryExW(NULL, par, NULL);
    if (path_exists(dst)) { WCHAR u[MAX_PATH]; unique_name(par, base_name(dst), dir_exists(stored_path), u, MAX_PATH); scpy(dst, MAX_PATH, u); }
    int ok = MoveFileExW(stored_path, dst, MOVEFILE_COPY_ALLOWED) != 0; if (!ok) { ok = copy_tree(stored_path, dst); if (ok) delete_tree(stored_path); }
    if (ok) { int l = lstrlenW(base_name(stored_path)); for (int i = 0; i < C.trash_idx.n; i++) { const WCHAR *s = C.trash_idx.v[i]; const WCHAR *bar = wcschr(s, '|'); if (bar && (int)(bar - s) == l && !_wcsnicmp(s, base_name(stored_path), l)) { sl_del(&C.trash_idx, i); break; } } } return ok;
}
static int trash_restore_one(const WCHAR *stored_path) { EnterCriticalSection(&g_trash_cs); int ok = trash_restore_locked(stored_path); LeaveCriticalSection(&g_trash_cs); return ok; }
static void trash_empty(void) {
    EnterCriticalSection(&g_trash_cs);
    WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, trash_dir(), L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) { do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; WCHAR c[MAX_PATH]; path_join(c, MAX_PATH, trash_dir(), fd.cFileName); delete_tree(c); } while (FindNextFileW(h, &fd)); FindClose(h); }
    sl_clear(&C.trash_idx); LeaveCriticalSection(&g_trash_cs);
}
typedef struct { WCHAR dest[MAX_PATH]; SL srcs; int move; HWND hwnd; } PasteJob;
typedef struct { SL srcs; int mode; HWND hwnd; } DelJob;   /* mode 0 recycle, 1 permanent, 2 restore */
static DWORD WINAPI delete_thread(LPVOID p) {
    DelJob *j = (DelJob *)p; int done = 0, fail = 0;
    pg_begin(j->mode == 2 ? L"Restoring" : j->mode == 0 ? L"Moving to the Recycle Bin" : L"Deleting", 0);
    if (j->mode == 1) { u64 kb = 0, cnt = 0; for (int i = 0; i < j->srcs.n; i++) tree_scan(j->srcs.v[i], 0, &kb, &cnt, 0); pg_total((LONG)(cnt ? cnt : 1)); g_pg.del_count = 1; } else { pg_total(j->srcs.n ? j->srcs.n : 1); g_pg.nobytes = 1; }
    for (int i = 0; i < j->srcs.n; i++) { if (g_pg.cancel) break; pg_item(base_name(j->srcs.v[i]));
        wfmt(g_pg.msg, 160, L"%ls %d of %d: %ls", j->mode == 2 ? L"Restoring" : j->mode == 0 ? L"Recycling" : L"Deleting", i + 1, j->srcs.n, base_name(j->srcs.v[i])); PostMessageW(j->hwnd, WM_APP_REFRESH, 0, 0);
        int ok = j->mode == 2 ? trash_restore_one(j->srcs.v[i]) : j->mode == 0 ? trash_put(j->srcs.v[i]) : delete_tree(j->srcs.v[i]);
        if (ok) done++; else { fail++; if (j->mode != 1) pg_err(j->mode == 2 ? L"Cannot restore" : L"Cannot move to the Recycle Bin", j->srcs.v[i], GetLastError()); } if (j->mode != 1) pg_add(1);
    }
    g_pg.del_count = 0;
    if (g_pg.cancel) wfmt(g_pg.msg, 160, L"Cancelled - %d item(s) done", done); else
    wfmt(g_pg.msg, 160, L"%d item(s) %ls%ls", done, j->mode == 2 ? L"restored" : j->mode == 0 ? L"moved to the Recycle Bin" : L"deleted", fail ? L" - some failed" : L"");
    HWND hw = j->hwnd; sl_clear(&j->srcs); free(j->srcs.v); free(j); job_finish(hw, fail, NULL); return 0;
}
static void start_delete(SL *s, int mode) {
    if (!job_acquire()) { return; }
    DelJob *j = (DelJob *)calloc(1, sizeof *j); j->mode = mode; j->hwnd = S.hwnd; for (int i = 0; i < s->n; i++) sl_add(&j->srcs, s->v[i]);
    HANDLE h = CreateThread(NULL, 0, delete_thread, j, 0, NULL); if (h) CloseHandle(h); else { job_release(); sl_clear(&j->srcs); free(j->srcs.v); free(j); }
}
typedef struct { const WCHAR *text, *title; UINT flags; int result; int kind, apply, remaining; const WCHAR *o, *n; } AskReq;
static int ask_ui(HWND h, const WCHAR *text, const WCHAR *title, UINT flags) { AskReq a; memset(&a, 0, sizeof a); a.text = text; a.title = title; a.flags = flags; EnterCriticalSection(&g_ask_cs); SendMessageW(h, WM_APP_ASK, 0, (LPARAM)&a); LeaveCriticalSection(&g_ask_cs); return a.result; }
static void file_info_str(const WCHAR *p, WCHAR *out, int cap) {
    WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(p, GetFileExInfoStandard, &d)) { scpy(out, cap, L"-"); return; } WCHAR s[40] = L"", t[64] = L""; if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) fmt_bytes(((u64)d.nFileSizeHigh << 32) | d.nFileSizeLow, s, 40); else lstrcpyW(s, L"Folder");
    fmt_date(&d.ftLastWriteTime, t, 64); wfmt(out, cap, L"%ls   %ls", s, t);
}
/* asks on the UI thread; returns 1 replace, 2 rename, 3 skip, 4 cancel */
static int ask_conflict(HWND h, const WCHAR *name, const WCHAR *info_old, const WCHAR *info_new, int remaining, int *apply) {
    AskReq a; memset(&a, 0, sizeof a); a.kind = 1; a.text = name; a.o = info_old; a.n = info_new; a.remaining = remaining; EnterCriticalSection(&g_ask_cs); SendMessageW(h, WM_APP_ASK, 0, (LPARAM)&a); LeaveCriticalSection(&g_ask_cs); *apply = a.apply; return a.result ? a.result : 4;
}
static DWORD WINAPI paste_thread(LPVOID p) {
    PasteJob *j = (PasteJob *)p; int done = 0, fail = 0, apply = 0, mode = 0;   /* mode 1 replace 2 both 3 skip */
    /* progress: bytes when data is copied, items when a move is only a rename on the same drive */
    int samevol = j->move && j->srcs.n > 0 && j->srcs.v[0][1] == ':' && j->dest[1] == ':' && towupper(j->srcs.v[0][0]) == towupper(j->dest[0]); LONG *kbs = (LONG *)calloc(j->srcs.n + 1, sizeof(LONG));
    pg_begin(j->move ? L"Moving" : L"Copying", 0);
    if (samevol) pg_total(j->srcs.n ? j->srcs.n : 1); else { u64 tk = 0; for (int i = 0; i < j->srcs.n; i++) { u64 kb = 0, cnt = 0; tree_scan(j->srcs.v[i], 0, &kb, &cnt, 0); kbs[i] = (LONG)(kb ? kb : 1); tk += kbs[i]; } pg_total((LONG)(tk ? tk : 1)); }
    LONG base = 0;
    for (int i = 0; i < j->srcs.n; i++) {
        if (g_pg.cancel) break; if (!samevol) base += kbs[i]; else base = i + 1;
        const WCHAR *src = j->srcs.v[i]; WCHAR dst[MAX_PATH], par[MAX_PATH]; const WCHAR *nm = base_name(src);
        parent_of(src, par); int same = wieq(par, j->dest) || (j->dest[0] && wieq(par, j->dest));
        wfmt(g_pg.msg, 160, L"%ls %d of %d: %ls", j->move ? L"Moving" : L"Copying", i + 1, j->srcs.n, nm); pg_item(nm);
        path_join(dst, MAX_PATH, j->dest, nm);
        if (same && j->move) { if ((LONG)g_pg.done < base) pg_add(base - g_pg.done); continue; }
        if (same) unique_name(j->dest, nm, dir_exists(src), dst, MAX_PATH);
        else if (path_exists(dst)) {
            int m = mode;
            if (!apply) {
                WCHAR io[200], in[200]; file_info_str(dst, io, 200); file_info_str(src, in, 200); int ap = 0; int r = ask_conflict(j->hwnd, nm, io, in, j->srcs.n - i - 1, &ap);
                if (r == 4) break; m = r; if (ap) { apply = 1; mode = m; }
            }
            if (m == 3) { if ((LONG)g_pg.done < base) pg_add(base - g_pg.done); continue; }
            if (m == 2) unique_name(j->dest, nm, dir_exists(src), dst, MAX_PATH);
            else if (!dir_exists(src)) clear_ro(dst);      /* Replace: files are overwritten, folders are merged */
        }
        int ok;
        if (j->move) {
            ok = MoveFileExW(src, dst, MOVEFILE_REPLACE_EXISTING) != 0;
            if (!ok) { ok = copy_tree(src, dst); if (ok) delete_tree(src); }
        } else ok = copy_tree(src, dst);
        if (ok) done++; else fail++; if ((LONG)g_pg.done < base) pg_add(base - g_pg.done);
    }
    free(kbs);
    if (g_pg.cancel) wfmt(g_pg.msg, 160, L"Cancelled - %d item(s) %ls", done, j->move ? L"moved" : L"copied"); else
    wfmt(g_pg.msg, 160, L"%d item(s) %ls%ls", done, j->move ? L"moved" : L"copied", fail ? L" - some failed" : L"");
    HWND hw = j->hwnd; sl_clear(&j->srcs); free(j->srcs.v); free(j); job_finish(hw, fail, NULL); return 0;
}
static void start_transfer(const WCHAR *dest, SL *srcs, int move) {
    if (!job_acquire()) { return; }
    PasteJob *j = (PasteJob *)calloc(1, sizeof *j); scpy(j->dest, MAX_PATH, dest); j->move = move; j->hwnd = S.hwnd;
    for (int i = 0; i < srcs->n; i++) sl_add(&j->srcs, srcs->v[i]);
    HANDLE h = CreateThread(NULL, 0, paste_thread, j, 0, NULL);
    if (h) CloseHandle(h); else { job_release(); sl_clear(&j->srcs); free(j->srcs.v); free(j); }
}
static void do_paste(void) {
    AV_BLOCK();
    Tab *t = curtab(); if (!S.clip.n) { toast(L"Clipboard is empty"); return; }
    if (!t->path[0] || is_special(t->path)) { toast(L"Open a folder to paste into"); return; }
    /* Ctrl+V / Paste starts at once (progress bar shows it); only a drag-and-drop move or copy asks first */
    if (!job_acquire()) { return; }
    PasteJob *j = (PasteJob *)calloc(1, sizeof *j); scpy(j->dest, MAX_PATH, t->path); j->move = S.clip_cut; j->hwnd = S.hwnd;
    for (int i = 0; i < S.clip.n; i++) sl_add(&j->srcs, S.clip.v[i]);
    if (S.clip_cut) { sl_clear(&S.clip); S.clip_cut = 0; }
    HANDLE h = CreateThread(NULL, 0, paste_thread, j, 0, NULL);
    if (h) CloseHandle(h); else { job_release(); sl_clear(&j->srcs); free(j->srcs.v); free(j); }
}
static void do_copy(int cut) {
    AV_BLOCK();
    Tab *t = curtab(); if (cut && (!wcscmp(t->path, L"::apps") || !wcscmp(t->path, L"::games") || !wcscmp(t->path, L"::winlator"))) { toast(L"Cut is not available in this tab"); return; } sl_clear(&S.clip); collect_sel(t, &S.clip); S.clip_cut = cut;
    WCHAR m[64]; wfmt(m, 64, L"%d item(s) %ls", S.clip.n, cut ? L"cut" : L"copied"); if (S.clip.n) toast(m);
}
static void do_delete(int force_perm) {
    AV_BLOCK();
    Tab *t = curtab(); SL s = { 0 }; collect_sel(t, &s); if (!s.n) { free(s.v); return; }
    if (!wcscmp(t->path, L"::games")) { sl_clear(&s); free(s.v); game_remove(); return; }
    if (!wcscmp(t->path, L"::winlator")) { sl_clear(&s); free(s.v); wlb_remove(); return; }
    if (!wcscmp(t->path, L"::apps")) {                       /* apps tab: only removes the entry from the list */
        for (int i = 0; i < s.n; i++) { int k = sl_find(&C.apps, s.v[i]); if (k >= 0) sl_del(&C.apps, k); if (sl_find(&C.apps_hide, s.v[i]) < 0) sl_add(&C.apps_hide, s.v[i]); }
        cfg_save(); reload(0); toast(L"Removed from the list (files are untouched)"); sl_clear(&s); free(s.v); return; }
    int in_bin = !wcscmp(t->path, L"::trash"); int perm = force_perm || !C.recycle || in_bin; WCHAR msg[MAX_PATH + 200];
    if (s.n == 1) wfmt(msg, MAX_PATH + 200, perm ? L"Permanently delete \"%ls\"?\nThis cannot be undone." : L"Move \"%ls\" to the Recycle Bin?", base_name(s.v[0]));
    else wfmt(msg, MAX_PATH + 200, perm ? L"Permanently delete %d items?\nThis cannot be undone." : L"Move %d items to the Recycle Bin?", s.n);
    if ((perm || C.confirm_ops) && fm_msgbox(msg, perm ? L"Delete permanently" : L"Recycle Bin", MB_YESNO | (perm ? MB_ICONWARNING : MB_ICONQUESTION)) != IDYES) { sl_clear(&s); free(s.v); return; }
    for (int i = 0; i < s.n; i++) { int k = sl_find(&C.pins, s.v[i]); if (k >= 0) sl_del(&C.pins, k); }
    start_delete(&s, perm ? 1 : 0); sl_clear(&s); free(s.v);
}
static void do_restore_trash(void) {
    Tab *t = curtab(); SL s = { 0 }; collect_sel(t, &s); if (!s.n) { for (int i = 0; i < t->nv; i++) sl_add(&s, t->it[t->view[i]].path); } if (!s.n) { free(s.v); return; }
    start_delete(&s, 2); sl_clear(&s); free(s.v);
}
static void do_empty_trash(void) {
    if (fm_msgbox(L"Permanently delete everything in the Recycle Bin?\nThis cannot be undone.", L"Empty Recycle Bin", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    trash_empty(); cfg_save(); toast(L"Recycle Bin emptied"); reload(0);
}
static void begin_rename(void);
static void unique_new(const WCHAR *dir, const WCHAR *stem, const WCHAR *ext, WCHAR *out, int cap) {
    WCHAR n[MAX_PATH]; wfmt(n, MAX_PATH, L"%ls%ls", stem, ext); path_join(out, cap, dir, n);
    for (int i = 2; path_exists(out) && i < 10000; i++) { wfmt(n, MAX_PATH, L"%ls (%d)%ls", stem, i, ext); path_join(out, cap, dir, n); }
}
static void new_item(int folder) {
    AV_BLOCK();
    Tab *t = curtab(); if (!t->path[0] || is_special(t->path)) { toast(L"Open a folder first"); return; }
    WCHAR p[MAX_PATH]; if (folder) unique_new(t->path, L"New folder", L"", p, MAX_PATH); else unique_new(t->path, L"New Text Document", L".txt", p, MAX_PATH);
    int ok = folder ? CreateDirectoryW(p, NULL) : (CloseHandle(CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL)) != 0);
    if (!ok) { toast(L"Could not create item"); return; }
    reload(0);
    for (int i = 0; i < t->nv; i++) if (wieq(t->it[t->view[i]].path, p)) { sel_view(i, 0, 0); break; }
    begin_rename();
}
static void gs_open(const WCHAR *file);
static void pkg_open(const WCHAR *file);
static void game_open_idx(int idx);
static void open_file_path(const WCHAR *path) {   /* open a real file: your "open with" choice for its type, else Windows' association */
    WCHAR dir[MAX_PATH]; parent_of(path, dir);
    { const WCHAR *ex = PathFindExtensionW(path);
      if (*ex) for (int k = 0; k < C.assoc.n; k++) {
          const WCHAR *bar = wcschr(C.assoc.v[k], '|'); if (!bar) continue;
          int el = (int)(bar - C.assoc.v[k]); if ((int)lstrlenW(ex) == el && !_wcsnicmp(ex, C.assoc.v[k], el) && path_exists(bar + 1)) {
              WCHAR args[MAX_PATH + 4]; wfmt(args, MAX_PATH + 4, L"\"%ls\"", path); ShellExecuteW(S.hwnd, L"open", bar + 1, args, dir[0] ? dir : NULL, SW_SHOWNORMAL); return; } } }
    HINSTANCE r = ShellExecuteW(S.hwnd, L"open", path, NULL, dir[0] ? dir : NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) toast(L"No program is associated with this file - use Open with...");
}
static void open_item(Item *it) {
    if (!it) return;
    if (av_is(curtab()->path)) { av_open_item(it); return; }
    if (C.arc_browse && !it->dir && it->kind != 1 && arc_kind_of(it->path) != ARC_NONE && !ext_in(it->path, L".docx.xlsx.pptx.odt.epub.gs.wcb.fmb.apk.jar.")) { av_enter(it->path); return; }
    if (!wcscmp(curtab()->path, L"::games")) { game_open_idx(it->ord); return; }
    if (!wcscmp(curtab()->path, L"::winlator")) { wlb_open_idx(it->ord); return; }
    if (it->dir) { navigate(it->path, 1); return; }
    if (ext_in(it->path, L".gs.wcb.fmb.")) { pkg_open(it->path); return; }
    sl_front(&C.recent_files, it->path, 20);
    WCHAR dir[MAX_PATH]; parent_of(it->path, dir);
    { const WCHAR *ex = PathFindExtensionW(it->path);
      if (*ex) for (int k = 0; k < C.assoc.n; k++) {
          const WCHAR *bar = wcschr(C.assoc.v[k], '|'); if (!bar) continue;
          int el = (int)(bar - C.assoc.v[k]); if ((int)lstrlenW(ex) == el && !_wcsnicmp(ex, C.assoc.v[k], el) && path_exists(bar + 1)) {
              WCHAR args[MAX_PATH + 4]; wfmt(args, MAX_PATH + 4, L"\"%ls\"", it->path); ShellExecuteW(S.hwnd, L"open", bar + 1, args, dir[0] ? dir : NULL, SW_SHOWNORMAL); return; } } }
    HINSTANCE r = ShellExecuteW(S.hwnd, L"open", it->path, NULL, dir[0] ? dir : NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) toast(L"No program is associated with this file - use Open with...");
}
static void open_with(Item *it);
static void show_properties(Item *it);
static void copy_path_text(Item *it) {
    if (!it || !OpenClipboard(S.hwnd)) return; EmptyClipboard();
    size_t n = (lstrlenW(it->path) + 1) * sizeof(WCHAR); HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
    if (g) { memcpy(GlobalLock(g), it->path, n); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); }
    CloseClipboard(); toast(L"Path copied");
}
static void open_cmd(void) {
    Tab *t = curtab(); WCHAR a[MAX_PATH + 16];
    if (t->path[0] && !is_special(t->path)) wfmt(a, MAX_PATH + 16, L"/k cd /d \"%ls\"", t->path); else lstrcpyW(a, L"/k");
    ShellExecuteW(S.hwnd, L"open", L"cmd.exe", a, NULL, SW_SHOWNORMAL);
}
/* ========================================================================== */
/* THEMED POPUP MENUS (own windows, scrollable, cascading)                    */
/* ========================================================================== */
#define PMF_CHECK 1
#define PMF_DIS 2
#define PMF_SEP 4
#define PMF_HEAD 8
#define PMF_RADIO 16
typedef struct PMenu PMenu;
typedef struct { WCHAR text[200]; WCHAR acc[40]; int id, flags, has_sw; COLORREF sw; PMenu *sub; } PMItem;
struct PMenu { PMItem *it; int n, cap; };
static void menu_item_icon(HDC dc, const PMItem *it, const RECT *r, COLORREF fg);
static PMenu *pm_new(void) { return (PMenu *)calloc(1, sizeof(PMenu)); }
static PMItem *pm_push(PMenu *m) {
    if (m->n == m->cap) { m->cap = m->cap ? m->cap * 2 : 16; m->it = (PMItem *)realloc(m->it, m->cap * sizeof(PMItem)); }
    PMItem *i = &m->it[m->n++]; memset(i, 0, sizeof *i); return i;
}
static void pm_settext(PMItem *i, const WCHAR *s) {
    const WCHAR *t = wcschr(s, '\t');
    if (t) { lstrcpynW(i->text, s, (int)(t - s) + 1 < 200 ? (int)(t - s) + 1 : 200); scpy(i->acc, 40, t + 1); } else scpy(i->text, 200, s);
}
static void pm_add(PMenu *m, int id, const WCHAR *text, int checked, int enabled) {
    PMItem *i = pm_push(m); pm_settext(i, text); i->id = id; i->flags = (checked ? PMF_CHECK : 0) | (enabled ? 0 : PMF_DIS);
}
static void pm_radio(PMenu *m, int id, const WCHAR *text, int checked, int enabled) { pm_add(m, id, text, checked, enabled); m->it[m->n - 1].flags |= PMF_RADIO; }
static void pm_swatch(PMenu *m, int id, const WCHAR *text, COLORREF c, int checked) { pm_add(m, id, text, checked, 1); m->it[m->n - 1].has_sw = 1; m->it[m->n - 1].sw = c; }
static void pm_sep(PMenu *m) { if (!m->n || (m->it[m->n - 1].flags & PMF_SEP)) return; pm_push(m)->flags = PMF_SEP; }
static void pm_head(PMenu *m, const WCHAR *text) { PMItem *i = pm_push(m); pm_settext(i, text); i->flags = PMF_HEAD | PMF_DIS; }
static PMenu *pm_sub(PMenu *m, const WCHAR *text) { PMItem *i = pm_push(m); pm_settext(i, text); i->sub = pm_new(); return i->sub; }
static void pm_free(PMenu *m) { if (!m) return; for (int i = 0; i < m->n; i++) pm_free(m->it[i].sub); free(m->it); free(m); }

typedef struct { PMenu *m; HWND hw; RECT rc; int scroll, hot, content_h, view_h, itemh, parent_item; int w, h; } PMLevel;
static PMLevel g_pml[8]; static int g_pmn, g_pm_res, g_pm_done; static int g_pm_arrow;   /* -1 up, 1 down hover scroll */
#define PM_CLASS L"WinShellFM.Popup"
static int pm_rowh(const PMLevel *L, const PMItem *i) { return (i->flags & PMF_SEP) ? px(9) : L->itemh; }
static int pm_item_y(const PMLevel *L, int idx) { int y = 0; for (int k = 0; k < idx; k++) y += pm_rowh(L, &L->m->it[k]); return y; }
static int pm_arrows(const PMLevel *L) { return L->content_h > L->view_h; }
static int pm_hit(const PMLevel *L, int sx, int sy) {  /* index, or -2 up arrow, -3 down arrow, -1 none */
    int x = sx - L->rc.left, y = sy - L->rc.top; if (x < 0 || y < 0 || x >= L->w || y >= L->h) return -1;
    int bd = 1, ah = pm_arrows(L) ? px(16) : 0;
    if (ah && y < bd + ah) return -2; if (ah && y >= L->h - bd - ah) return -3;
    int yy = y - bd - ah + L->scroll, acc = 0;
    for (int k = 0; k < L->m->n; k++) { int h = pm_rowh(L, &L->m->it[k]); if (yy >= acc && yy < acc + h) return k; acc += h; }
    return -1;
}
static void pm_clamp_scroll(PMLevel *L) {
    int mx = L->content_h - L->view_h; if (mx < 0) mx = 0; if (L->scroll > mx) L->scroll = mx; if (L->scroll < 0) L->scroll = 0;
}
static void pm_ensure_hot(PMLevel *L) {
    if (L->hot < 0) return; int y = pm_item_y(L, L->hot), h = pm_rowh(L, &L->m->it[L->hot]);
    if (y < L->scroll) L->scroll = y; else if (y + h > L->scroll + L->view_h) L->scroll = y + h - L->view_h; pm_clamp_scroll(L);
}
static void pm_paint(HWND hw) {
    PMLevel *L = (PMLevel *)GetWindowLongPtrW(hw, GWLP_USERDATA); PAINTSTRUCT ps; HDC dc = BeginPaint(hw, &ps);
    if (!L) { EndPaint(hw, &ps); return; }
    const Pal *p = &S.pal; const Style *st = cur_style();
    HDC m = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, L->w, L->h); HGDIOBJ ob = SelectObject(m, bm);
    RECT all = { 0, 0, L->w, L->h }; COLORREF bg = mixc(p->tool, p->bg, 0.5); fillr(m, &all, bg); framer(m, &all, p->border); SetBkMode(m, TRANSPARENT);
    SelectObject(m, S.font);
    int ah = pm_arrows(L) ? px(16) : 0, top = 1 + ah, viewb = L->h - 1 - ah;
    HRGN rg = CreateRectRgn(1, top, L->w - 1, viewb); SelectClipRgn(m, rg); DeleteObject(rg);
    int y = top - L->scroll, pad = px(8), gut = px(26);
    for (int k = 0; k < L->m->n; k++) {
        PMItem *it = &L->m->it[k]; int h = pm_rowh(L, it); RECT r = { 2, y, L->w - 2, y + h }; y += h;
        if (r.bottom < top || r.top > viewb) continue;
        if (it->flags & PMF_SEP) { fill4(m, pad, r.top + h / 2, L->w - pad, r.top + h / 2 + 1, p->line); continue; }
        int dis = (it->flags & PMF_DIS) != 0, hot = k == L->hot && !dis && !(it->flags & PMF_HEAD);
        COLORREF fg = dis ? p->dim : p->text;
        if (hot) { rrect(m, &r, st->sel_solid ? p->sel : p->hover, st->sel_solid ? p->sel : p->hover, st->round > 6 ? 5 : (st->round > 2 ? 2 : 0), 0); if (st->sel_solid) fg = p->sel_text; }
        if (it->flags & PMF_HEAD) { SelectObject(m, S.font_big); fg = p->accent; }
        int tx = r.left + gut;
        if (it->flags & PMF_CHECK) {
            int cx = r.left + gut / 2, cy = (r.top + r.bottom) / 2;
            if (it->flags & PMF_RADIO) { RECT e = { cx - 3, cy - 3, cx + 4, cy + 4 }; ellipsec(m, &e, fg, fg, 1); }
            else { linec(m, cx - 4, cy, cx - 1, cy + 3, fg, 2); linec(m, cx - 1, cy + 3, cx + 5, cy - 4, fg, 2); }
        }
        else if (it->id && !(it->flags & (PMF_HEAD | PMF_SEP)) && C.menu_icons) menu_item_icon(m, it, &r, fg);
        if (it->has_sw) { RECT sw = { r.left + px(6), r.top + h / 2 - px(7), r.left + px(6) + px(14), r.top + h / 2 + px(7) }; rrect(m, &sw, it->sw, p->border, 3, 1); tx = r.left + px(26); }
        RECT tr = { tx, r.top, r.right - pad - (it->acc[0] ? text_w(m, it->acc) + px(24) : 0) - (it->sub ? px(14) : 0), r.bottom }; textr(m, it->text, &tr, TL, fg);
        if (it->acc[0]) { RECT ar = { r.right - pad - text_w(m, it->acc) - px(4), r.top, r.right - pad, r.bottom }; textr(m, it->acc, &ar, TL | DT_RIGHT, hot && st->sel_solid ? fg : p->dim); }
        if (it->sub) { int ax = r.right - px(12), ay = (r.top + r.bottom) / 2; POINT tp[3] = { { ax, ay - 4 }, { ax, ay + 4 }, { ax + 4, ay } }; poly(m, tp, 3, fg); }
        if (it->flags & PMF_HEAD) SelectObject(m, S.font);
    }
    SelectClipRgn(m, NULL);
    if (ah) {
        RECT u = { 1, 1, L->w - 1, 1 + ah }, d = { 1, L->h - 1 - ah, L->w - 1, L->h - 1 };
        fillr(m, &u, mixc(bg, p->text, 0.08)); fillr(m, &d, mixc(bg, p->text, 0.08));
        int cx = L->w / 2, cu = (u.top + u.bottom) / 2, cd = (d.top + d.bottom) / 2;
        POINT a1[3] = { { cx - 5, cu + 3 }, { cx + 5, cu + 3 }, { cx, cu - 3 } }, a2[3] = { { cx - 5, cd - 3 }, { cx + 5, cd - 3 }, { cx, cd + 3 } };
        poly(m, a1, 3, L->scroll > 0 ? p->text : p->dim); poly(m, a2, 3, L->scroll < L->content_h - L->view_h ? p->text : p->dim);
        int vh = viewb - top, tl = vh * L->view_h / L->content_h; if (tl < px(18)) tl = px(18); int rng = vh - tl, mx = L->content_h - L->view_h;
        int ty = top + (mx ? L->scroll * rng / mx : 0); RECT th = { L->w - px(7), ty, L->w - 2, ty + tl }; rrect(m, &th, p->sb_thumb, p->sb_thumb, 2, 0);
    }
    BitBlt(dc, 0, 0, L->w, L->h, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(bm); DeleteDC(m); EndPaint(hw, &ps);
}
static LRESULT CALLBACK pm_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) { pm_paint(h); return 0; }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, msg, wp, lp);
}
static void pm_register(void) {
    static int done; if (done) return; done = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = pm_proc; wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.lpszClassName = PM_CLASS; wc.style = CS_SAVEBITS; RegisterClassExW(&wc);
}
static void pm_close_to(int n) {
    while (g_pmn > n) { PMLevel *L = &g_pml[--g_pmn]; if (L->hw) { SetWindowLongPtrW(L->hw, GWLP_USERDATA, 0); DestroyWindow(L->hw); L->hw = NULL; } }
}
static void pm_open_level(PMenu *m, int sx, int sy, int parent_item, const RECT *prc) {
    if (g_pmn >= 8 || !m->n) return; pm_register();
    PMLevel *L = &g_pml[g_pmn]; memset(L, 0, sizeof *L); L->m = m; L->hot = -1; L->parent_item = parent_item;
    HDC sdc = GetDC(NULL); HGDIOBJ of = SelectObject(sdc, S.font); int mw = 0, hasacc = 0, anysub = 0;
    TEXTMETRICW tm; GetTextMetricsW(sdc, &tm); L->itemh = tm.tmHeight + px(12); if (L->itemh < px(26)) L->itemh = px(26);
    for (int k = 0; k < m->n; k++) { PMItem *it = &m->it[k]; int w = text_w(sdc, it->text) + (it->acc[0] ? text_w(sdc, it->acc) + px(30) : 0); if (it->sub) anysub = 1; if (w > mw) mw = w; if (it->acc[0]) hasacc = 1; }
    (void)hasacc; SelectObject(sdc, of); ReleaseDC(NULL, sdc);
    L->w = mw + px(26) + px(24) + (anysub ? px(10) : 0); if (L->w < px(190)) L->w = px(190);
    for (int k = 0; k < m->n; k++) L->content_h += pm_rowh(L, &m->it[k]);
    POINT pt = { sx, sy }; HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST); MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
    RECT wk = mi.rcWork; int maxh = wk.bottom - wk.top - px(8);
    L->h = L->content_h + 2; if (L->h > maxh) L->h = maxh; L->view_h = L->h - 2; if (L->content_h > L->view_h) L->view_h = L->h - 2 - 2 * px(16);
    int x = sx, y = sy;
    if (x + L->w > wk.right) { x = prc ? prc->left - L->w + px(4) : sx - L->w; if (x < wk.left) x = wk.right - L->w; }
    if (x < wk.left) x = wk.left;
    if (y + L->h > wk.bottom) { if (!prc && y - L->h >= wk.top) y = sy - L->h; else y = wk.bottom - L->h; }
    if (y < wk.top) y = wk.top;
    L->rc = (RECT){ x, y, x + L->w, y + L->h };
    L->hw = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, PM_CLASS, L"", WS_POPUP, x, y, L->w, L->h, S.hwnd, NULL, GetModuleHandleW(NULL), NULL);
    SetWindowLongPtrW(L->hw, GWLP_USERDATA, (LONG_PTR)L);
    int rr = cur_style()->round > 8 ? 8 : cur_style()->round; if (rr > 2) SetWindowRgn(L->hw, CreateRoundRectRgn(0, 0, L->w + 1, L->h + 1, rr * 2, rr * 2), TRUE);
    ShowWindow(L->hw, SW_SHOWNOACTIVATE); UpdateWindow(L->hw); g_pmn++;
}
static void pm_open_sub(int lvl, int idx) {
    PMLevel *L = &g_pml[lvl]; PMItem *it = &L->m->it[idx]; if (!it->sub) return;
    pm_close_to(lvl + 1); int y = L->rc.top + 1 + (pm_arrows(L) ? px(16) : 0) + pm_item_y(L, idx) - L->scroll; RECT prc = L->rc;
    pm_open_level(it->sub, L->rc.right - 2, y - 1, idx, &prc);
}
static int pm_level_at(int sx, int sy) { for (int i = g_pmn - 1; i >= 0; i--) { PMLevel *L = &g_pml[i]; if (sx >= L->rc.left && sx < L->rc.right && sy >= L->rc.top && sy < L->rc.bottom) return i; } return -1; }
static void pm_set_hot(int lvl, int idx) {
    PMLevel *L = &g_pml[lvl]; if (L->hot == idx) return; L->hot = idx; InvalidateRect(L->hw, NULL, FALSE);
    if (g_pmn > lvl + 1) pm_close_to(lvl + 1);
    if (idx >= 0 && L->m->it[idx].sub && !(L->m->it[idx].flags & PMF_DIS)) pm_open_sub(lvl, idx);
}
static void pm_activate(int lvl, int idx) {
    PMItem *it = &g_pml[lvl].m->it[idx]; if (it->flags & (PMF_DIS | PMF_SEP | PMF_HEAD)) return;
    if (it->sub) { pm_open_sub(lvl, idx); if (g_pmn > lvl + 1) g_pml[lvl + 1].hot = -1; return; }
    g_pm_res = it->id; g_pm_done = 1;
}
static void pm_scroll(int lvl, int d) { PMLevel *L = &g_pml[lvl]; if (!pm_arrows(L)) return; int o = L->scroll; L->scroll += d; pm_clamp_scroll(L); if (o != L->scroll) InvalidateRect(L->hw, NULL, FALSE); }
static void pm_move_hot(int lvl, int dir) {
    PMLevel *L = &g_pml[lvl]; int n = L->m->n, k = L->hot;
    for (int tries = 0; tries < n; tries++) { k = k < 0 ? (dir > 0 ? 0 : n - 1) : (k + dir + n) % n; PMItem *it = &L->m->it[k]; if (!(it->flags & (PMF_SEP | PMF_DIS | PMF_HEAD))) { L->hot = k; pm_ensure_hot(L); if (g_pmn > lvl + 1) pm_close_to(lvl + 1); InvalidateRect(L->hw, NULL, FALSE); return; } }
}
/* modal: returns the chosen command id (0 = none). The CALLER frees the menu (pm_free). */
static int pm_track(PMenu *m, int sx, int sy) {
    g_pmn = 0; g_pm_res = 0; g_pm_done = 0; g_pm_arrow = 0;
    pm_open_level(m, sx, sy, -1, NULL);
    if (!g_pmn) return 0;
    SetCapture(g_pml[0].hw);
    MSG msg; DWORD t0 = GetTickCount(); int pressed_ok = 0; (void)t0; (void)pressed_ok;
    while (!g_pm_done && g_pmn > 0) {
        if (!PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (g_pm_arrow && g_pmn) pm_scroll(g_pmn - 1, g_pm_arrow * px(18));
            MsgWaitForMultipleObjects(0, NULL, FALSE, 40, QS_ALLINPUT); continue;
        }
        if (msg.message == WM_QUIT) { PostQuitMessage((int)msg.wParam); break; }
        switch (msg.message) {
        case WM_MOUSEMOVE: {
            int sx2 = msg.pt.x, sy2 = msg.pt.y, lv = pm_level_at(sx2, sy2); g_pm_arrow = 0;
            if (lv >= 0) { int h = pm_hit(&g_pml[lv], sx2, sy2); if (h == -2) g_pm_arrow = -1; else if (h == -3) g_pm_arrow = 1; else if (h >= 0) { if (!(g_pml[lv].m->it[h].flags & (PMF_SEP | PMF_HEAD))) pm_set_hot(lv, h); else if (lv == g_pmn - 1 && g_pml[lv].hot >= 0) pm_set_hot(lv, -1); } }
            continue; }
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: {
            int lv = pm_level_at(msg.pt.x, msg.pt.y);
            if (lv < 0) { g_pm_res = 0; g_pm_done = 1; }
            else { int h = pm_hit(&g_pml[lv], msg.pt.x, msg.pt.y); if (h >= 0) pm_activate(lv, h); else if (h == -2) pm_scroll(lv, -px(40)); else if (h == -3) pm_scroll(lv, px(40)); }
            continue; }
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: case WM_LBUTTONDBLCLK: continue;
        case WM_MOUSEWHEEL: { int lv = pm_level_at(msg.pt.x, msg.pt.y); if (lv < 0) lv = g_pmn - 1; short d = (short)HIWORD(msg.wParam); pm_scroll(lv, -d * px(30) / 120); continue; }
        case WM_KEYDOWN: case WM_SYSKEYDOWN: {
            int lv = g_pmn - 1; PMLevel *L = &g_pml[lv];
            if (msg.wParam == VK_ESCAPE) { if (g_pmn > 1) pm_close_to(g_pmn - 1); else g_pm_done = 1; }
            else if (msg.wParam == VK_DOWN) pm_move_hot(lv, 1); else if (msg.wParam == VK_UP) pm_move_hot(lv, -1);
            else if (msg.wParam == VK_RIGHT) { if (L->hot >= 0 && L->m->it[L->hot].sub) { pm_open_sub(lv, L->hot); if (g_pmn > lv + 1) pm_move_hot(lv + 1, 1); } }
            else if (msg.wParam == VK_LEFT) { if (g_pmn > 1) pm_close_to(g_pmn - 1); }
            else if (msg.wParam == VK_RETURN || msg.wParam == VK_SPACE) { if (L->hot >= 0) pm_activate(lv, L->hot); }
            else if (msg.wParam == VK_HOME) { L->hot = -1; pm_move_hot(lv, 1); } else if (msg.wParam == VK_END) { L->hot = -1; pm_move_hot(lv, -1); }
            else if (msg.wParam == VK_NEXT) pm_scroll(lv, L->view_h); else if (msg.wParam == VK_PRIOR) pm_scroll(lv, -L->view_h);
            continue; }
        case WM_KEYUP: case WM_SYSKEYUP: case WM_CHAR: case WM_SYSCHAR: continue;
        case WM_NCLBUTTONDOWN: case WM_NCRBUTTONDOWN: g_pm_done = 1; continue;
        case WM_ACTIVATEAPP: if (!msg.wParam) g_pm_done = 1; break;
        }
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    ReleaseCapture(); pm_close_to(0); int r = g_pm_res; g_pm_res = 0; g_pm_done = 0; return r;
}
static void popup_at(PMenu *m, int x, int y) {        /* client coordinates of the main window */
    POINT pt = { x, y }; ClientToScreen(S.hwnd, &pt); int cmd = pm_track(m, pt.x, pt.y);
    if (cmd) PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
}
/* menu from a button: opens below the rect */
static int pm_pick_below(PMenu *m, const RECT *client_rc) {
    POINT pt = { client_rc->left, client_rc->bottom }; ClientToScreen(S.hwnd, &pt); return pm_track(m, pt.x, pt.y);
}

/* ========================================================================== */
/* THEMED DIALOG FRAMEWORK (immediate rows: headings, checks, choices, lists)  */
/* ========================================================================== */
enum { R_HEAD, R_NOTE, R_CHECK, R_CHOICE, R_SPIN, R_BTN, R_ITEM, R_SWATCH, R_LABEL2, R_SPACE };
typedef struct { int type, id; WCHAR text[300], sub[300]; int *iv; int mn, mx, st, nopts, sel, enabled; const WCHAR *const *opts; u32 chips[6]; COLORREF col; } Row;
typedef struct Dlg {
    WCHAR title[96]; int w, h; Row *rows; int nr, cap; int scroll, total;
    int ntab; WCHAR tabs[12][40]; int tab;
    int nbtn; struct { WCHAR t[40]; int id, primary; } btns[4];
    void (*build)(struct Dlg *); int (*act)(struct Dlg *, Row *, int); void *user;
    HWND hw, owner; int done, result, hover, dragsb, sb_off; RECT rc_body, rc_cap, rc_close, rc_tabs, rc_foot, rc_btn[4], rc_sb; RECT *rrc; int rrc_cap;
    int tabhover, closehover, btnhover, ctl_h;
} Dlg;
static int fm_input(const WCHAR *title, const WCHAR *prompt, WCHAR *buf, int cap);
static Row *dlg_row(Dlg *d, int type, int id, const WCHAR *text) {
    if (d->nr == d->cap) { d->cap = d->cap ? d->cap * 2 : 32; d->rows = (Row *)realloc(d->rows, d->cap * sizeof(Row)); }
    Row *r = &d->rows[d->nr++]; memset(r, 0, sizeof *r); r->type = type; r->id = id; r->enabled = 1; scpy(r->text, 300, text); return r;
}
static void dlg_head(Dlg *d, const WCHAR *t) { dlg_row(d, R_HEAD, 0, t); }
static void dlg_note(Dlg *d, const WCHAR *t) { dlg_row(d, R_NOTE, 0, t); }
static void dlg_check(Dlg *d, int id, const WCHAR *t, int *v) { dlg_row(d, R_CHECK, id, t)->iv = v; }
static void dlg_choice(Dlg *d, int id, const WCHAR *t, int *v, const WCHAR *const *opts, int n) { Row *r = dlg_row(d, R_CHOICE, id, t); r->iv = v; r->opts = opts; r->nopts = n; }
static void dlg_spin(Dlg *d, int id, const WCHAR *t, int *v, int mn, int mx, int st, const WCHAR *unit) { Row *r = dlg_row(d, R_SPIN, id, t); r->iv = v; r->mn = mn; r->mx = mx; r->st = st; if (unit) scpy(r->sub, 300, unit); }
static Row *dlg_btn(Dlg *d, int id, const WCHAR *t) { return dlg_row(d, R_BTN, id, t); }
static Row *dlg_item(Dlg *d, int id, const WCHAR *t, const WCHAR *sub, int selected) { Row *r = dlg_row(d, R_ITEM, id, t); scpy(r->sub, 300, sub); r->sel = selected; return r; }
static void dlg_kv(Dlg *d, const WCHAR *k, const WCHAR *v) { Row *r = dlg_row(d, R_LABEL2, 0, k); scpy(r->sub, 300, v); }
static void dlg_clear(Dlg *d) { d->nr = 0; }
static void dlg_foot(Dlg *d, int id, const WCHAR *t, int primary) { if (d->nbtn < 4) { scpy(d->btns[d->nbtn].t, 40, t); d->btns[d->nbtn].id = id; d->btns[d->nbtn].primary = primary; d->nbtn++; } }

static int dlg_rowh(Dlg *d, Row *r, HDC dc, int width) {
    switch (r->type) {
    case R_HEAD: return px(40);
    case R_SPACE: return px(10);
    case R_NOTE: { RECT q = { 0, 0, width, 0 }; DrawTextW(dc, r->text, -1, &q, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX); return q.bottom + px(10); }
    case R_ITEM: return r->sub[0] ? px(48) : px(36);
    case R_SWATCH: return px(58);
    case R_LABEL2: { RECT q = { 0, 0, width * 6 / 10, 0 }; DrawTextW(dc, r->sub, -1, &q, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX); int h = q.bottom + px(10); return h < px(30) ? px(30) : h; }
    default: return px(38);
    }
}
static void dlg_layout(Dlg *d, HDC dc) {
    RECT cr; GetClientRect(d->hw, &cr); int W = cr.right, H = cr.bottom, cap = px(34), foot = d->nbtn ? px(54) : 0, bd = 1;
    d->rc_cap = (RECT){ 0, 0, W, cap }; d->rc_close = (RECT){ W - px(44), 0, W, cap };
    int tabw = d->ntab ? px(160) : 0;
    d->rc_tabs = (RECT){ bd, cap, tabw, H - foot - bd }; d->rc_foot = (RECT){ bd, H - foot - bd, W - bd, H - bd };
    d->rc_body = (RECT){ tabw + px(4), cap + px(4), W - px(14) - bd, H - foot - bd - px(4) };
    d->rc_sb = (RECT){ W - px(14) - bd, cap, W - bd, H - foot - bd };
    int bw = d->rc_body.right - d->rc_body.left - px(20); if (d->nr > d->rrc_cap) { d->rrc_cap = d->nr + 16; d->rrc = (RECT *)realloc(d->rrc, d->rrc_cap * sizeof(RECT)); }
    HGDIOBJ of = SelectObject(dc, S.font); int y = 0;
    for (int i = 0; i < d->nr; i++) { int h = dlg_rowh(d, &d->rows[i], dc, bw); d->rrc[i] = (RECT){ d->rc_body.left + px(8), d->rc_body.top + y - d->scroll, d->rc_body.right - px(8), d->rc_body.top + y + h - d->scroll }; y += h; }
    d->total = y + px(8); int vh = d->rc_body.bottom - d->rc_body.top, mx = d->total - vh; if (mx < 0) mx = 0; if (d->scroll > mx) { int ds = d->scroll - mx; d->scroll = mx; for (int i = 0; i < d->nr; i++) { d->rrc[i].top += ds; d->rrc[i].bottom += ds; } }
    int x = W - bd - px(14); for (int i = d->nbtn - 1; i >= 0; i--) { int w = text_w(dc, d->btns[i].t) + px(34); if (w < px(90)) w = px(90); d->rc_btn[i] = (RECT){ x - w, d->rc_foot.top + px(10), x, d->rc_foot.bottom - px(10) }; x -= w + px(10); }
    SelectObject(dc, of);
}
static void dlg_button(HDC dc, const RECT *r, const WCHAR *t, int primary, int hot) {
    const Pal *p = &S.pal; const Style *st = cur_style(); int rad = st->round > 8 ? 8 : st->round;
    COLORREF bg = primary ? p->accent : (hot ? p->hover : p->btn), fg = primary ? contrast(p->accent) : p->text;
    if (primary && hot) bg = mixc(p->accent, p->text, 0.15);
    rrect(dc, r, bg, primary ? bg : p->btn_border, rad, 1); textr(dc, t, r, TC, fg);
}
static void dlg_paint(Dlg *d, HDC dc) {
    const Pal *p = &S.pal; const Style *st = cur_style(); RECT cr; GetClientRect(d->hw, &cr); RECT all = cr; SelectObject(dc, S.font); SetBkMode(dc, TRANSPARENT);
    dlg_layout(d, dc);
    fillr(dc, &all, p->bg);
    if (st->layout == LAY_WIN7 || !wcscmp(st->key, L"total")) vgrad(dc, &d->rc_cap, p->cap, p->cap2); else fillr(dc, &d->rc_cap, p->cap);
    RECT tr = { px(12), 0, d->rc_close.left - 4, d->rc_cap.bottom }; SelectObject(dc, S.font_big); textr(dc, d->title, &tr, TL, p->cap_text); SelectObject(dc, S.font);
    if (d->closehover) fillr(dc, &d->rc_close, !wcscmp(st->key, L"macos") ? p->hover : RGB(232, 17, 35));
    { int cx = (d->rc_close.left + d->rc_close.right) / 2, cy = (d->rc_close.top + d->rc_close.bottom) / 2; COLORREF cc = d->closehover ? RGB(255, 255, 255) : p->cap_text;
      linec(dc, cx - 5, cy - 5, cx + 6, cy + 6, cc, 1); linec(dc, cx - 5, cy + 5, cx + 6, cy - 6, cc, 1); }
    fill4(dc, 0, d->rc_cap.bottom - 1, cr.right, d->rc_cap.bottom, p->line);
    framer(dc, &all, p->accent);   /* thin accent frame around every window */
    if (d->ntab) {
        fillr(dc, &d->rc_tabs, p->side); fill4(dc, d->rc_tabs.right - 1, d->rc_tabs.top, d->rc_tabs.right, d->rc_tabs.bottom, p->line);
        for (int i = 0; i < d->ntab; i++) { RECT r = { d->rc_tabs.left + px(6), d->rc_tabs.top + px(8) + i * px(38), d->rc_tabs.right - px(8), d->rc_tabs.top + px(8) + i * px(38) + px(34) };
            int sel = i == d->tab; if (sel) rrect(dc, &r, p->nav_sel, p->nav_sel, st->round > 6 ? 6 : st->round, 0); else if (i == d->tabhover) rrect(dc, &r, p->hover, p->hover, st->round > 6 ? 6 : st->round, 0);
            RECT t2 = { r.left + px(12), r.top, r.right - 4, r.bottom }; textr(dc, d->tabs[i], &t2, TL, sel ? p->nav_sel_text : p->text); }
    }
    HRGN rg = CreateRectRgn(d->rc_body.left, d->rc_body.top, d->rc_body.right, d->rc_body.bottom); SelectClipRgn(dc, rg); DeleteObject(rg);
    int rad = st->round > 8 ? 8 : st->round;
    for (int i = 0; i < d->nr; i++) {
        Row *r = &d->rows[i]; RECT q = d->rrc[i]; if (q.bottom < d->rc_body.top || q.top > d->rc_body.bottom) continue; int hot = i == d->hover && r->enabled;
        COLORREF fg = r->enabled ? p->text : p->dim; int mid = (q.top + q.bottom) / 2;
        switch (r->type) {
        case R_HEAD: SelectObject(dc, S.font_big); { RECT t = q; t.top += px(8); t.left += px(10); fill4(dc, q.left + px(2), q.top + px(12), q.left + px(5), q.bottom - px(8), p->accent); textr(dc, r->text, &t, TL, p->accent); } SelectObject(dc, S.font); fill4(dc, q.left, q.bottom - 2, q.right, q.bottom - 1, p->line); break;
        case R_NOTE: textr(dc, r->text, &q, DT_WORDBREAK, p->dim); break;
        case R_CHECK: { int bs = px(18); RECT b = { q.left + px(4), mid - bs / 2, q.left + px(4) + bs, mid + bs / 2 }; if (hot) rrect(dc, &q, p->hover, p->hover, rad, 0);
            rrect(dc, &b, *r->iv ? p->accent : p->input, *r->iv ? p->accent : p->input_border, 3, 1);
            if (*r->iv) { COLORREF c2 = contrast(p->accent); linec(dc, b.left + 4, mid, b.left + 7, mid + 3, c2, 2); linec(dc, b.left + 7, mid + 3, b.right - 3, mid - 4, c2, 2); }
            RECT t = { b.right + px(10), q.top, q.right, q.bottom }; textr(dc, r->text, &t, TL, fg); break; }
        case R_CHOICE: { if (hot) rrect(dc, &q, p->hover, p->hover, rad, 0); RECT t = { q.left + px(8), q.top, q.left + (q.right - q.left) * 5 / 10, q.bottom }; textr(dc, r->text, &t, TL, fg);
            RECT b = { q.left + (q.right - q.left) * 5 / 10, q.top + px(4), q.right - px(4), q.bottom - px(4) }; rrect(dc, &b, p->input, p->input_border, rad, 1);
            int v = r->iv ? *r->iv : 0; RECT t2 = { b.left + px(10), b.top, b.right - px(24), b.bottom }; textr(dc, v >= 0 && v < r->nopts ? r->opts[v] : L"", &t2, TL, p->text);
            int ax = b.right - px(14); POINT a[3] = { { ax - 4, mid - 2 }, { ax + 4, mid - 2 }, { ax, mid + 3 } }; poly(dc, a, 3, p->dim); break; }
        case R_SPIN: { if (hot) rrect(dc, &q, p->hover, p->hover, rad, 0); RECT t = { q.left + px(8), q.top, q.left + (q.right - q.left) / 2, q.bottom }; textr(dc, r->text, &t, TL, fg);
            int bw = px(34); RECT m1 = { q.right - px(4) - bw * 2 - px(70), q.top + px(4), q.right - px(4) - bw - px(70), q.bottom - px(4) }, m2 = { q.right - px(4) - bw, q.top + px(4), q.right - px(4), q.bottom - px(4) }, vr = { m1.right, q.top, m2.left, q.bottom };
            rrect(dc, &m1, p->btn, p->btn_border, rad, 1); rrect(dc, &m2, p->btn, p->btn_border, rad, 1); textr(dc, L"-", &m1, TC, p->text); textr(dc, L"+", &m2, TC, p->text);
            WCHAR v[60]; wfmt(v, 60, L"%d%ls", r->iv ? *r->iv : 0, r->sub); textr(dc, v, &vr, TC, p->text); break; }
        case R_BTN: { int w = text_w(dc, r->text) + px(34); RECT b = { q.left + px(4), q.top + px(3), q.left + px(4) + w, q.bottom - px(3) }; dlg_button(dc, &b, r->text, 0, hot); break; }
        case R_ITEM: { if (r->sel) rrect(dc, &q, p->sel, p->sel, rad, 0); else if (hot) rrect(dc, &q, p->hover, p->hover, rad, 0);
            COLORREF f2 = r->sel ? p->sel_text : fg; paint_glyph(dc, 5, q.left + px(8), mid - px(8), px(16), f2);
            RECT t = { q.left + px(34), q.top + (r->sub[0] ? px(3) : 0), q.right - px(8), r->sub[0] ? q.top + px(24) : q.bottom }; textr(dc, r->text, &t, TL, f2);
            if (r->sub[0]) { SelectObject(dc, S.font_small); RECT t2 = { q.left + px(34), q.top + px(24), q.right - px(8), q.bottom - px(2) }; textr(dc, r->sub, &t2, TL, r->sel ? f2 : p->dim); SelectObject(dc, S.font); } break; }
        case R_SWATCH: { if (r->sel) rrect(dc, &q, mixc(p->bg, p->accent, 0.2), p->accent, rad, 1); else if (hot) rrect(dc, &q, p->hover, p->border, rad, 1); else rrect(dc, &q, p->bg, p->line, rad, 1);
            RECT t = { q.left + px(12), q.top + px(4), q.left + (q.right - q.left) * 6 / 10, q.top + px(28) }; SelectObject(dc, S.font_big); textr(dc, r->text, &t, TL, p->text); SelectObject(dc, S.font_small);
            RECT t2 = { q.left + px(12), q.top + px(28), q.left + (q.right - q.left) * 6 / 10, q.bottom - px(4) }; textr(dc, r->sub, &t2, TL, p->dim); SelectObject(dc, S.font);
            int cx = q.right - px(14) - 6 * px(22); for (int k = 0; k < 6; k++) { RECT c = { cx + k * px(22), mid - px(10), cx + k * px(22) + px(18), mid + px(10) }; rrect(dc, &c, RGBH(r->chips[k]), p->border, 3, 1); } break; }
        case R_LABEL2: { RECT t = { q.left + px(8), q.top, q.left + (q.right - q.left) * 3 / 10, q.bottom }; textr(dc, r->text, &t, TL, p->dim); RECT t2 = { q.left + (q.right - q.left) * 33 / 100, q.top + px(2), q.right - px(8), q.bottom }; textr(dc, r->sub, &t2, DT_WORDBREAK | DT_VCENTER, p->text); break; }
        }
    }
    SelectClipRgn(dc, NULL);
    int vh = d->rc_body.bottom - d->rc_body.top;
    if (d->total > vh) { int tl = vh * vh / d->total; if (tl < px(24)) tl = px(24); int rng = vh - tl, mx = d->total - vh; int ty = d->rc_body.top + (mx ? d->scroll * rng / mx : 0);
        RECT th = { d->rc_sb.left + px(3), ty, d->rc_sb.right - px(3), ty + tl }; rrect(dc, &th, d->dragsb ? p->text : p->sb_thumb, p->sb_thumb, 4, 0); }
    if (d->nbtn) { fillr(dc, &d->rc_foot, p->status); fill4(dc, d->rc_foot.left, d->rc_foot.top, d->rc_foot.right, d->rc_foot.top + 1, p->line);
        for (int i = 0; i < d->nbtn; i++) dlg_button(dc, &d->rc_btn[i], d->btns[i].t, d->btns[i].primary, d->btnhover == i + 1); }
    framer(dc, &all, p->border);
}
static void dlg_rebuild(Dlg *d) { if (d->build) { d->nr = 0; d->build(d); } }
static int dlg_hit_row(Dlg *d, int x, int y) {
    if (!in_rect(&d->rc_body, x, y)) return -1;
    for (int i = 0; i < d->nr; i++) if (in_rect(&d->rrc[i], x, y)) return i; return -1;
}
static void dlg_finish(Dlg *d, int result) { d->result = result; d->done = 1; }
static void dlg_do_act(Dlg *d, Row *r, int id) {
    int rc = d->act ? d->act(d, r, id) : (r ? 0 : 1);
    if (rc) { dlg_finish(d, rc == 1 && !r ? id : (rc == 1 ? id : rc)); return; }
    if (!d->done) { dlg_rebuild(d); InvalidateRect(d->hw, NULL, FALSE); }
}
static void dlg_click(Dlg *d, int x, int y) {
    if (in_rect(&d->rc_close, x, y)) { dlg_finish(d, 0); return; }
    for (int i = 0; i < d->nbtn; i++) if (in_rect(&d->rc_btn[i], x, y)) { dlg_do_act(d, NULL, d->btns[i].id); return; }
    if (d->ntab && in_rect(&d->rc_tabs, x, y)) { int i = (y - d->rc_tabs.top - px(8)) / px(38); if (i >= 0 && i < d->ntab && i != d->tab) { d->tab = i; d->scroll = 0; dlg_rebuild(d); InvalidateRect(d->hw, NULL, FALSE); } return; }
    if (in_rect(&d->rc_sb, x, y)) { int vh = d->rc_body.bottom - d->rc_body.top; if (d->total > vh) { int tl = vh * vh / d->total; if (tl < px(24)) tl = px(24); int rng = vh - tl, mx = d->total - vh, ty = d->rc_body.top + d->scroll * rng / mx;
        if (y >= ty && y < ty + tl) { d->dragsb = 1; d->sb_off = y - ty; SetCapture(d->hw); } else { d->scroll += y < ty ? -vh : vh; if (d->scroll < 0) d->scroll = 0; InvalidateRect(d->hw, NULL, FALSE); } } return; }
    int i = dlg_hit_row(d, x, y); if (i < 0) return; Row *r = &d->rows[i]; if (!r->enabled) return; RECT q = d->rrc[i];
    switch (r->type) {
    case R_CHECK: *r->iv = !*r->iv; dlg_do_act(d, r, r->id); break;
    case R_CHOICE: { PMenu *m = pm_new(); for (int k = 0; k < r->nopts; k++) pm_radio(m, 1000 + k, r->opts[k], k == *r->iv, 1);
        POINT pt = { q.left + (q.right - q.left) * 5 / 10, q.bottom }; ClientToScreen(d->hw, &pt); int c = pm_track(m, pt.x, pt.y); pm_free(m); if (c >= 1000) { *r->iv = c - 1000; dlg_do_act(d, r, r->id); } break; }
    case R_SPIN: { int bw = px(34); int m2l = q.right - px(4) - bw, m1r = q.right - px(4) - bw - px(70);
        if (x >= m2l) *r->iv += r->st; else if (x < m1r && x >= m1r - bw) *r->iv -= r->st;
        else if (x >= m1r && x < m2l && r->iv) { WCHAR tb[24], pr[120]; wfmt(tb, 24, L"%d", *r->iv); wfmt(pr, 120, L"%ls  (%d to %d)", r->text, r->mn, r->mx); if (!fm_input(L"Type a number", pr, tb, 24)) break; WCHAR *e; long nv = wcstol(tb, &e, 10); if (e == tb) break; *r->iv = (int)nv; }
        else break; if (*r->iv < r->mn) *r->iv = r->mn; if (*r->iv > r->mx) *r->iv = r->mx; dlg_do_act(d, r, r->id); break; }
    case R_BTN: { HDC bdc = GetDC(d->hw); HGDIOBJ bf = SelectObject(bdc, S.font); int w = text_w(bdc, r->text) + px(34); SelectObject(bdc, bf); ReleaseDC(d->hw, bdc); if (x <= q.left + px(4) + w) dlg_do_act(d, r, r->id); break; }
    case R_ITEM: case R_SWATCH: dlg_do_act(d, r, r->id); break;
    default: break;
    }
}
static LRESULT CALLBACK dlg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Dlg *d = (Dlg *)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) { d = (Dlg *)((CREATESTRUCTW *)lp)->lpCreateParams; SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)d); }
    if (!d) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc); HDC m = CreateCompatibleDC(dc); HBITMAP b = CreateCompatibleBitmap(dc, rc.right, rc.bottom); HGDIOBJ ob = SelectObject(m, b);
        dlg_paint(d, m); BitBlt(dc, 0, 0, rc.right, rc.bottom, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(b); DeleteDC(m); EndPaint(h, &ps); return 0; }
    case WM_NCHITTEST: { POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt); if (d->rc_cap.bottom && in_rect(&d->rc_cap, pt.x, pt.y) && !in_rect(&d->rc_close, pt.x, pt.y)) return HTCAPTION; return HTCLIENT; }
    case WM_LBUTTONDOWN: dlg_click(d, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_LBUTTONUP: if (d->dragsb) { d->dragsb = 0; ReleaseCapture(); InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_MOUSEMOVE: { int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (d->dragsb) { int vh = d->rc_body.bottom - d->rc_body.top; int tl = vh * vh / d->total; if (tl < px(24)) tl = px(24); int rng = vh - tl, mx = d->total - vh; int ty = y - d->sb_off - d->rc_body.top; if (ty < 0) ty = 0; if (ty > rng) ty = rng; d->scroll = rng ? ty * mx / rng : 0; InvalidateRect(h, NULL, FALSE); return 0; }
        TRACKMOUSEEVENT te = { sizeof te, TME_LEAVE, h, 0 }; TrackMouseEvent(&te);
        int hr = dlg_hit_row(d, x, y), ch = in_rect(&d->rc_close, x, y), th = -1, bh = 0;
        if (d->ntab && in_rect(&d->rc_tabs, x, y)) { th = (y - d->rc_tabs.top - px(8)) / px(38); if (th >= d->ntab || th < 0) th = -1; }
        for (int i = 0; i < d->nbtn; i++) if (in_rect(&d->rc_btn[i], x, y)) bh = i + 1;
        if (hr != d->hover || ch != d->closehover || th != d->tabhover || bh != d->btnhover) { d->hover = hr; d->closehover = ch; d->tabhover = th; d->btnhover = bh; InvalidateRect(h, NULL, FALSE); } return 0; }
    case WM_MOUSELEAVE: d->hover = -1; d->closehover = 0; d->tabhover = -1; d->btnhover = 0; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_MOUSEWHEEL: { int vh = d->rc_body.bottom - d->rc_body.top; if (d->total > vh) { d->scroll -= (short)HIWORD(wp) * px(60) / 120; if (d->scroll < 0) d->scroll = 0; if (d->scroll > d->total - vh) d->scroll = d->total - vh; InvalidateRect(h, NULL, FALSE); } return 0; }
    case WM_KEYDOWN: if (wp == VK_ESCAPE) { dlg_finish(d, 0); return 0; }
        if (wp == VK_RETURN) { for (int i = 0; i < d->nbtn; i++) if (d->btns[i].primary) { dlg_do_act(d, NULL, d->btns[i].id); return 0; } }
        if (wp == VK_NEXT || wp == VK_PRIOR || wp == VK_DOWN || wp == VK_UP) { int vh = d->rc_body.bottom - d->rc_body.top; int dd = (wp == VK_NEXT ? vh : wp == VK_PRIOR ? -vh : wp == VK_DOWN ? px(40) : -px(40)); d->scroll += dd; if (d->scroll < 0) d->scroll = 0; if (d->total > vh && d->scroll > d->total - vh) d->scroll = d->total - vh; InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_CLOSE: dlg_finish(d, 0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static HWND g_dlg_top;
/* runs the dialog modally; returns d->result */
static int dlg_run(Dlg *d) {
    static int reg; if (!reg) { reg = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = dlg_proc; wc.hInstance = GetModuleHandleW(NULL); wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.lpszClassName = L"WinShellFM.Dlg"; RegisterClassExW(&wc); }
    d->owner = g_dlg_top ? g_dlg_top : S.hwnd; d->hover = -1; d->tabhover = -1; d->done = 0; d->result = 0;
    RECT or_; GetWindowRect(S.hwnd, &or_); MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromWindow(S.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    int sw = mi.rcWork.right - mi.rcWork.left, sh = mi.rcWork.bottom - mi.rcWork.top; int w = d->w, h = d->h; if (w > sw - 10) w = sw - 10; if (h > sh - 10) h = sh - 10;
    int x = (or_.left + or_.right) / 2 - w / 2, y = (or_.top + or_.bottom) / 2 - h / 2; if (x < mi.rcWork.left) x = mi.rcWork.left; if (y < mi.rcWork.top) y = mi.rcWork.top;
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w; if (y + h > mi.rcWork.bottom) y = mi.rcWork.bottom - h;
    dlg_rebuild(d);
    d->hw = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"WinShellFM.Dlg", d->title, WS_POPUP, x, y, w, h, d->owner, NULL, GetModuleHandleW(NULL), d);
    HWND prevtop = g_dlg_top; g_dlg_top = d->hw; EnableWindow(d->owner, FALSE);
    ShowWindow(d->hw, SW_SHOW); SetForegroundWindow(d->hw); SetFocus(d->hw);
    MSG msg; while (!d->done) { if (GetMessageW(&msg, NULL, 0, 0) <= 0) { PostQuitMessage((int)msg.wParam); break; } TranslateMessage(&msg); DispatchMessageW(&msg); }
    EnableWindow(d->owner, TRUE); g_dlg_top = prevtop; DestroyWindow(d->hw); d->hw = NULL; SetForegroundWindow(d->owner); SetFocus(d->owner);
    free(d->rows); d->rows = NULL; free(d->rrc); d->rrc = NULL; d->nr = d->cap = d->rrc_cap = 0; redraw();
    return d->result;
}
/* themed MessageBox replacement */
static void msg_build(Dlg *d) { dlg_note(d, (const WCHAR *)d->user); }
static int msg_act(Dlg *d, Row *r, int id) { (void)d; (void)r; return id ? id : 0; }
static int fm_msgbox(const WCHAR *text, const WCHAR *title, UINT flags) {
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, title ? title : L"WinShell"); d.user = (void *)text;
    HDC dc = GetDC(NULL); HGDIOBJ of = SelectObject(dc, S.font ? S.font : GetStockObject(DEFAULT_GUI_FONT)); RECT q = { 0, 0, px(430), 0 }; DrawTextW(dc, text, -1, &q, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX); SelectObject(dc, of); ReleaseDC(NULL, dc);
    d.w = px(500); d.h = q.bottom + px(34 + 54 + 40); if (d.h < px(190)) d.h = px(190); d.build = msg_build; d.act = msg_act;
    UINT k = flags & 0xF;
    if (k == MB_YESNO || k == MB_YESNOCANCEL) { dlg_foot(&d, IDYES, L"Yes", 1); dlg_foot(&d, IDNO, L"No", 0); if (k == MB_YESNOCANCEL) dlg_foot(&d, IDCANCEL, L"Cancel", 0); }
    else if (k == MB_OKCANCEL) { dlg_foot(&d, IDOK, L"OK", 1); dlg_foot(&d, IDCANCEL, L"Cancel", 0); }
    else dlg_foot(&d, IDOK, L"OK", 1);
    int r = dlg_run(&d); if (!r) r = (k == MB_YESNO) ? IDNO : (k == MB_OK ? IDOK : IDCANCEL); return r;
}

/* ---- "file already exists" window (Replace / Rename / Skip / Cancel + apply to all) ---- */
typedef struct { int apply; const WCHAR *name, *info_old, *info_new; int remaining; } CflCtx;
static void cfl_build(Dlg *d) { CflCtx *c = (CflCtx *)d->user; dlg_head(d, L"This name already exists here"); dlg_note(d, c->name); dlg_kv(d, L"Existing", c->info_old); dlg_kv(d, L"New", c->info_new); if (c->remaining > 0) dlg_check(d, 1, L"Apply to all remaining files", &c->apply); }
static int cfl_act(Dlg *d, Row *r, int id) { (void)d; if (r) return 0; return id; }
/* returns 1 replace, 2 rename (keep both), 3 skip, 4 cancel the whole operation */
static int conflict_dialog(const WCHAR *name, const WCHAR *info_old, const WCHAR *info_new, int remaining, int *apply) {
    CflCtx c; c.apply = 0; c.name = name; c.info_old = info_old; c.info_new = info_new; c.remaining = remaining; Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"File already exists"); d.user = &c; d.w = px(580); d.h = px(340); d.build = cfl_build; d.act = cfl_act;
    dlg_foot(&d, 1, L"Replace", 1); dlg_foot(&d, 2, L"Rename", 0); dlg_foot(&d, 3, L"Skip", 0); dlg_foot(&d, 4, L"Cancel", 0);
    int r = dlg_run(&d); if (r < 1 || r > 4) r = 4; *apply = c.apply; return r;
}
/* ---- small text-input window (name fields) ---- */
typedef struct { WCHAR *buf; int cap, done, ok; HWND ed; } InBox;
static InBox *g_inbox;
static LRESULT CALLBACK inbox_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (g_inbox) { if (m == WM_COMMAND) { if (LOWORD(wp) == IDOK) { GetWindowTextW(g_inbox->ed, g_inbox->buf, g_inbox->cap); g_inbox->ok = 1; g_inbox->done = 1; return 0; } if (LOWORD(wp) == IDCANCEL) { g_inbox->done = 1; return 0; } } if (m == WM_CLOSE) { g_inbox->done = 1; return 0; } }
    return DefWindowProcW(h, m, wp, lp);
}
static int fm_input(const WCHAR *title, const WCHAR *prompt, WCHAR *buf, int cap) {
    static int reg; if (!reg) { reg = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = inbox_proc; wc.hInstance = GetModuleHandleW(NULL); wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.lpszClassName = L"WinShellFM.InBox"; RegisterClassExW(&wc); }
    HWND owner = g_dlg_top ? g_dlg_top : S.hwnd; RECT or_; GetWindowRect(owner, &or_); int w = px(440), h = px(170); int x = (or_.left + or_.right - w) / 2, y = (or_.top + or_.bottom - h) / 2; if (x < 0) x = 0; if (y < 0) y = 0;
    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_DLGMODALFRAME, L"WinShellFM.InBox", title, WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, NULL, GetModuleHandleW(NULL), NULL); if (!hw) return 0;
    HFONT f = S.font ? S.font : (HFONT)GetStockObject(DEFAULT_GUI_FONT); HWND st = CreateWindowExW(0, L"STATIC", prompt, WS_CHILD | WS_VISIBLE, px(14), px(14), w - px(40), px(24), hw, NULL, NULL, NULL);
    HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", buf, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, px(14), px(42), w - px(44), px(26), hw, NULL, NULL, NULL);
    HWND ok = CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, w - px(240), px(84), px(100), px(30), hw, (HMENU)(INT_PTR)IDOK, NULL, NULL);
    HWND ca = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, w - px(130), px(84), px(100), px(30), hw, (HMENU)(INT_PTR)IDCANCEL, NULL, NULL);
    SendMessageW(st, WM_SETFONT, (WPARAM)f, TRUE); SendMessageW(ed, WM_SETFONT, (WPARAM)f, TRUE); SendMessageW(ok, WM_SETFONT, (WPARAM)f, TRUE); SendMessageW(ca, WM_SETFONT, (WPARAM)f, TRUE);
    InBox b; b.buf = buf; b.cap = cap; b.done = 0; b.ok = 0; b.ed = ed; InBox *prev = g_inbox; g_inbox = &b; EnableWindow(owner, FALSE); ShowWindow(hw, SW_SHOW); SetForegroundWindow(hw); SetFocus(ed); SendMessageW(ed, EM_SETSEL, 0, -1);
    MSG msg; while (!b.done) { if (GetMessageW(&msg, NULL, 0, 0) <= 0) { PostQuitMessage((int)msg.wParam); break; } if (!IsDialogMessageW(hw, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); } }
    EnableWindow(owner, TRUE); g_inbox = prev; DestroyWindow(hw); SetForegroundWindow(owner); return b.ok;
}

/* ---- file dialogs that also work under Wine/Winlator ---------------------------------------------
   Explorer-style common dialog first; if the system cannot open it (CommDlgExtendedError != 0) fall back to the
   shell folder tree that also lists files, so choosing an image/file never silently does nothing. */
static int fm_shell_pick(HWND owner, const WCHAR *title, WCHAR *out, int folders_only) {
    BROWSEINFOW bi; memset(&bi, 0, sizeof bi); bi.hwndOwner = owner; bi.lpszTitle = title ? title : L"Choose"; bi.ulFlags = BIF_NEWDIALOGSTYLE | (folders_only ? BIF_RETURNONLYFSDIRS : BIF_BROWSEINCLUDEFILES);
    LPITEMIDLIST pl = SHBrowseForFolderW(&bi); if (!pl) return 0; BOOL ok = SHGetPathFromIDListW(pl, out); CoTaskMemFree(pl); return ok && out[0];
}
static int fm_getopen(OPENFILENAMEW *o) {
    o->Flags |= OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_HIDEREADONLY; if (GetOpenFileNameW(o)) return 1;
    if (CommDlgExtendedError() == 0) return 0;                       /* user pressed Cancel */
    WCHAR tmp[MAX_PATH]; tmp[0] = 0; if (!fm_shell_pick(o->hwndOwner, o->lpstrTitle, tmp, 0)) return 0;
    if (o->nMaxFile < (DWORD)lstrlenW(tmp) + 2) return 0; lstrcpyW(o->lpstrFile, tmp); o->lpstrFile[lstrlenW(tmp) + 1] = 0; return 1;
}
static int fm_getsave(OPENFILENAMEW *o) {
    o->Flags |= OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_HIDEREADONLY; if (GetSaveFileNameW(o)) return 1;
    if (CommDlgExtendedError() == 0) return 0;
    WCHAR dir[MAX_PATH]; dir[0] = 0; if (!fm_shell_pick(o->hwndOwner, o->lpstrTitle ? o->lpstrTitle : L"Choose the folder to save into", dir, 1)) return 0;
    WCHAR name[MAX_PATH]; lstrcpynW(name, o->lpstrFile, MAX_PATH); const WCHAR *b = wcsrchr(name, '\\'); b = b ? b + 1 : name; WCHAR full[MAX_PATH]; int l = lstrlenW(dir); wsprintfW(full, L"%ls%ls%ls", dir, (l && dir[l - 1] == '\\') ? L"" : L"\\", b);
    if (o->nMaxFile < (DWORD)lstrlenW(full) + 1) return 0; lstrcpyW(o->lpstrFile, full); return 1;
}

/* ---- shared globals and the command enum (included before the preview engine) ---- */
static int g_mx = -1, g_my = -1, g_fmx = -1, g_fmy = -1;
enum {
    CMD_NEWTAB = 100, CMD_NEWFOLDER, CMD_NEWFILE, CMD_CMD, CMD_EXIT, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_SELALL, CMD_INVERT, CMD_RENAME, CMD_DELETE,
    CMD_COPYPATH, CMD_PROPS, CMD_OPEN, CMD_OPENWITH, CMD_REFRESH, CMD_VDET, CMD_VICON, CMD_VTILE, CMD_PREVIEW, CMD_HIDDEN, CMD_THUMBS,
    CMD_SORT_NAME, CMD_SORT_DATE, CMD_SORT_TYPE, CMD_SORT_SIZE, CMD_ASC, CMD_DIRS_FIRST, CMD_DIRS_LAST, CMD_DIRS_MIXED,
    CMD_ICON_PLUS, CMD_ICON_MINUS, CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_BACK, CMD_FWD, CMD_UP, CMD_HOME, CMD_PC, CMD_FAV, CMD_RECENT,
    CMD_DARK, CMD_STYLEFONTS, CMD_SUBFOLDERS, CMD_RESTORE, CMD_FONT_PLUS, CMD_FONT_MINUS, CMD_BACKUP, CMD_RESTORE_CFG,
    CMD_AUTO_EN, CMD_AUTO_ADD, CMD_AUTO_RUN, CMD_AUTO_LOGIN, CMD_PIN, CMD_FAVTOGGLE, CMD_TABCLOSE, CMD_TABOTHERS, CMD_TABPIN, CMD_TABDUP,
    CMD_ABOUT, CMD_RESET_ACCENT, CMD_PREVW, CMD_SETTINGS, CMD_STYLES, CMD_OSNEXT, CMD_SHORTCUT, CMD_ADMIN, CMD_EXTRACT_HERE, CMD_EXTRACT_NAME,
    CMD_EXTRACT_TO, CMD_COMPRESS_ZIP, CMD_COMPRESS_TAR, CMD_COMPRESS_TGZ, CMD_COMPRESS_7Z, CMD_COMPRESS_RAR, CMD_FOLDERCOLOR, CMD_FOLDERCOLOR_CLEAR,
    CMD_SETICON, CMD_CLEARICON, CMD_PVFULL, CMD_TREE, CMD_CHECKS, CMD_RIBBON, CMD_SELNONE, CMD_ADDFONT, CMD_HAMBURGER, CMD_SHORTCUT_HERE,
    CMD_THUMB_IMG, CMD_THUMB_VID, CMD_THUMB_GFX, CMD_DRAGDROP, CMD_RUBBER, CMD_ADMINMENU, CMD_COUNTS, CMD_CLEARHIST, CMD_PVSIDE, CMD_ADDSEARCH, CMD_PVPLAY,
    CMD_FOLDERFIRST, CMD_NEWWIN, CMD_SETICON_EXT, CMD_SETICON_DIR, CMD_EXTRACT_MENU, CMD_PVCLOSE, CMD_SRCH_HIST0 = 700, CMD_SRCH_PIN0 = 760, CMD_SRCH_EXT0 = 820, CMD_SRCH_PINCUR = 880, CMD_SRCH_CLEAR, CMD_SRCH_UNPIN0 = 900, CMD_OW0 = 2000, CMD_OW_MORE = 2400,
    CMD_DELETE_PERM = 5000, CMD_RESTORE_TRASH, CMD_EMPTY_TRASH, CMD_TRASH, CMD_APPS, CMD_APP_ADD, CMD_APP_UP, CMD_APP_DOWN, CMD_APP_TOP, CMD_APP_REMOVE, CMD_APP_RESET,
    CMD_LAYOUT_EDIT, CMD_LAYOUT_DRAG, CMD_LAYOUT_SAVE, CMD_LAYOUT_RESET, CMD_LAYOUT_NAVSIDE, CMD_FIT_PAGE, CMD_LOADBIG, CMD_BACKUP_FULL, CMD_RESTORE_FULL, CMD_LAYOUT_LOAD0 = 5100, CMD_LAYOUT_DEL0 = 5150,
    CMD_WLB = 5280, CMD_WLB_BACKUP, CMD_WLB_OPEN, CMD_WLB_BROWSE, CMD_WLB_ICON, CMD_WLB_REMOVE, CMD_GAMES = 5300, CMD_GAME_ADD, CMD_GAME_ADDPATH, CMD_GAME_BACKUP, CMD_GAME_BACKUP_ALL, CMD_GAME_RESTORE, CMD_GAME_REMOVE, CMD_OPEN_VIEWER, CMD_GAME_OPENGS, CMD_GAME_ICON, CMD_GS_ASSOC, CMD_DESK_SHORTCUT, CMD_NAV_SHORTCUT, CMD_NAV_UP, CMD_NAV_DOWN, CMD_NAV_TOP, CMD_NAV_HIDE, CMD_NAV_ADD, CMD_NAV_REMOVE, CMD_NAV_RESET, CMD_NAV_SHOW0 = 5400,
    CMD_TAB0 = 200, CMD_STYLE0 = 300, CMD_THEME0 = 340, CMD_ACCENT0 = 360, CMD_AUTOREM0 = 400, CMD_COLOR0 = 460, CMD_PVBTN0 = 600,
    CMD_QUICKTOGGLE = 5500, CMD_NAV_UNPIN, CMD_SCAN_BACKUPS, CMD_ICO_ITEM, CMD_ICO_EXTWIN, CMD_ICO_FOLDERRESET, CMD_ICO_BTN, CMD_ICO_SETTINGS, CMD_ICO_SHORTCUTS, CMD_ICO_EXTREMOVE, CMD_APP_7ZIP, CMD_APP_WINRAR, CMD_VIEW_LOCK, CMD_VIEW_LOCKUPD, CMD_PV_ASSOC, CMD_PV_UNASSOC, CMD_LAYOUT_OPTS, CMD_ICO_LIB,
    CMD_AV_OPEN = 5600, CMD_AV_EXTRACT_SEL, CMD_AV_EXTRACT_ALL, CMD_AV_EXIT, CMD_AV_UP, CMD_BROWSE_ARC
};
static int g_tab_ctx = 0, g_safe = 0, g_force_big = 0;

/* ==========================================================================
   Video engine "frames": Media Foundation decodes the pictures, the app paints them itself, sound goes through waveOut.
   The old MCI engine lets a DirectShow renderer draw into its own child window - on several Wine / Winlator setups that window stays black.
   Here nothing is drawn by a renderer: every frame is a plain bitmap painted into the preview panel, so a decoded picture is always visible.
   Everything is loaded at run time (mfplat.dll, mfreadwrite.dll); when they are missing, or the file cannot be decoded, the caller falls back to MCI.
   ========================================================================== */
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmsystem.h>

static const GUID K_MF_MAJOR = { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f } };
static const GUID K_MF_SUBTYPE = { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 } };
static const GUID K_MF_FRAMESIZE = { 0x1652c33d, 0xd6b2, 0x4012, { 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d } };
static const GUID K_MF_STRIDE = { 0x644b4e48, 0x1e02, 0x4516, { 0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6 } };
static const GUID K_MF_VIDEO = { 0x73646976, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_AUDIO = { 0x73647561, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_RGB32 = { 0x00000016, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_NV12 = { 0x3231564E, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_YUY2 = { 0x32595559, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_I420 = { 0x30323449, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_IYUV = { 0x56555949, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_YV12 = { 0x32315659, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_PCM = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_MF_PROC = { 0xfb394f3d, 0xccf1, 0x42ee, { 0xbb, 0xb3, 0xf9, 0xb8, 0x45, 0xd5, 0x68, 0x1d } };
static const GUID K_MF_DURATION = { 0x6c990d33, 0xbb8e, 0x477a, { 0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a } };
static const GUID K_MF_ACH = { 0x37e48bf5, 0x645e, 0x4c5b, { 0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a } };
static const GUID K_MF_ARATE = { 0x5faeeae7, 0x0290, 0x4c31, { 0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba } };
static const GUID K_MF_AAVG = { 0x1aab75c8, 0xcfef, 0x451c, { 0xab, 0x95, 0xac, 0x03, 0x4b, 0x8e, 0x17, 0x31 } };
static const GUID K_MF_AALIGN = { 0x322de230, 0x9eeb, 0x43bd, { 0xab, 0x7a, 0xff, 0x41, 0x22, 0x51, 0x54, 0x1d } };
static const GUID K_MF_ABITS = { 0xf2deb57f, 0x40fa, 0x4764, { 0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69 } };
static const GUID K_GNULL = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };

static HRESULT (WINAPI *p_MFStartup)(ULONG, DWORD); static HRESULT (WINAPI *p_MFShutdown)(void);
static HRESULT (WINAPI *p_MFCreateAttributes)(IMFAttributes **, UINT32); static HRESULT (WINAPI *p_MFCreateMediaType)(IMFMediaType **);
static HRESULT (WINAPI *p_MFCreateSourceReaderFromURL)(LPCWSTR, IMFAttributes *, IMFSourceReader **);
static int mfv_avail(void) {   /* 1 when Media Foundation can be used on this system */
    static int st = -1; if (st >= 0) return st; st = 0;
    HMODULE a = LoadLibraryW(L"mfplat.dll"), b = LoadLibraryW(L"mfreadwrite.dll"); if (!a || !b) return 0;
    p_MFStartup = (__typeof__(p_MFStartup))(void *)GetProcAddress(a, "MFStartup"); p_MFShutdown = (__typeof__(p_MFShutdown))(void *)GetProcAddress(a, "MFShutdown");
    p_MFCreateAttributes = (__typeof__(p_MFCreateAttributes))(void *)GetProcAddress(a, "MFCreateAttributes"); p_MFCreateMediaType = (__typeof__(p_MFCreateMediaType))(void *)GetProcAddress(a, "MFCreateMediaType");
    p_MFCreateSourceReaderFromURL = (__typeof__(p_MFCreateSourceReaderFromURL))(void *)GetProcAddress(b, "MFCreateSourceReaderFromURL");
    st = p_MFStartup && p_MFShutdown && p_MFCreateAttributes && p_MFCreateMediaType && p_MFCreateSourceReaderFromURL ? 1 : 0; return st;
}

enum { VF_RGB32 = 1, VF_NV12, VF_YUY2, VF_I420, VF_YV12 };
typedef struct MFAB { WAVEHDR h; BYTE *data; struct MFAB *next; } MFAB;
typedef struct MFV {
    volatile LONG owners, stop, state /* 0 loading, 1 picture ready, 2 failed */, paused, ended, have, pending, noaudio, seek_req;
    volatile LONGLONG seek_to /* 100 ns, relative to the first frame */, len100, pos100;
    WCHAR path[MAX_PATH], err[200]; HWND notify; CRITICAL_SECTION cs; int w, h; u32 *front, *back;
    /* the rest belongs to the decoder thread */
    IMFSourceReader *rd; int vfmt, stride, have_stride, started; LONGLONG t0, target;
    HWAVEOUT wo; int ach, arate, abits, aud_on; DWORD avg; LONGLONG aud_base; int aud_started, aud_eof; MFAB *abl; volatile LONG queued;
    LONGLONG w_base; DWORD w_t0; int w_frozen; LONGLONG last_clk;
} MFV;
static MFV *g_mfv; static RECT g_vid_area; static HWND g_vid_area_wnd; static int g_vid_painted, g_vid_miss;

static void mfv_release(MFV *v) { if (InterlockedDecrement(&v->owners) == 0) { DeleteCriticalSection(&v->cs); free(v->front); free(v->back); free(v); } }
static void mfv_close(void) { MFV *v = g_mfv; g_mfv = NULL; memset(&g_vid_area, 0, sizeof g_vid_area); g_vid_area_wnd = NULL; if (!v) return; v->stop = 1; mfv_release(v); }   /* the thread winds down by itself and frees the rest */

/* ---- pixel conversion: every format ends as top-down 32-bit BGRX in v->back ---- */
static inline BYTE mfv_clip(int x) { return (BYTE)(x < 0 ? 0 : x > 255 ? 255 : x); }
static inline u32 mfv_yuv(int y, int u, int vv, int hd) {
    int c = y - 16, d = u - 128, e = vv - 128; if (c < 0) c = 0; int r, g, b;
    if (hd) { r = (298 * c + 459 * e + 128) >> 8; g = (298 * c - 55 * d - 136 * e + 128) >> 8; b = (298 * c + 541 * d + 128) >> 8; }
    else { r = (298 * c + 409 * e + 128) >> 8; g = (298 * c - 100 * d - 208 * e + 128) >> 8; b = (298 * c + 516 * d + 128) >> 8; }
    return 0xFF000000u | ((u32)mfv_clip(r) << 16) | ((u32)mfv_clip(g) << 8) | mfv_clip(b);
}
static int mfv_convert(MFV *v, const BYTE *d, DWORD len) {
    int w = v->w, h = v->h; u32 *o = v->back; if (!o || w <= 0 || h <= 0) return 0; int hd = h >= 720;
    if (v->vfmt == VF_RGB32) {
        int rs = v->stride < 0 ? -v->stride : v->stride; if (rs < w * 4) rs = w * 4; int bu = v->have_stride ? v->stride < 0 : 1; if ((u64)rs * h > len) return 0;
        for (int y = 0; y < h; y++) memcpy(o + (size_t)y * w, d + (size_t)(bu ? h - 1 - y : y) * rs, (size_t)w * 4); return 1;
    }
    int st = v->stride < 0 ? -v->stride : v->stride;
    if (v->vfmt == VF_NV12) {
        if (st < w) st = w; if ((u64)st * h * 3 / 2 > len) return 0; const BYTE *uv0 = d + (size_t)st * h;
        for (int y = 0; y < h; y++) { const BYTE *yp = d + (size_t)y * st, *uv = uv0 + (size_t)(y >> 1) * st; u32 *op = o + (size_t)y * w; for (int x = 0; x < w; x++) { int k = x & ~1; op[x] = mfv_yuv(yp[x], uv[k], uv[k + 1], hd); } } return 1;
    }
    if (v->vfmt == VF_YUY2) {
        if (st < w * 2) st = w * 2; if ((u64)st * h > len) return 0;
        for (int y = 0; y < h; y++) { const BYTE *p = d + (size_t)y * st; u32 *op = o + (size_t)y * w; for (int x = 0; x < w; x++) { int k = (x & ~1) * 2; op[x] = mfv_yuv(p[x * 2], p[k + 1], p[k + 3], hd); } } return 1;
    }
    /* I420 / YV12: three planes */
    if (st < w) st = w; int cs = st / 2, ch = (h + 1) / 2; if ((u64)st * h + (u64)cs * ch * 2 > len) return 0;
    const BYTE *pu = d + (size_t)st * h, *pv = pu + (size_t)cs * ch; if (v->vfmt == VF_YV12) { const BYTE *t = pu; pu = pv; pv = t; }
    for (int y = 0; y < h; y++) { const BYTE *yp = d + (size_t)y * st, *up = pu + (size_t)(y >> 1) * cs, *vp = pv + (size_t)(y >> 1) * cs; u32 *op = o + (size_t)y * w; for (int x = 0; x < w; x++) op[x] = mfv_yuv(yp[x], up[x >> 1], vp[x >> 1], hd); }
    return 1;
}
/* converts a decoded sample and shows it (swaps it to the front buffer, tells the window) */
static int mfv_show(MFV *v, IMFSample *s) {
    IMFMediaBuffer *b = NULL; if (FAILED(s->lpVtbl->ConvertToContiguousBuffer(s, &b)) || !b) return 0; BYTE *d = NULL; DWORD ml = 0, cl = 0; int ok = 0;
    if (SUCCEEDED(b->lpVtbl->Lock(b, &d, &ml, &cl)) && d) { ok = mfv_convert(v, d, cl); b->lpVtbl->Unlock(b); } b->lpVtbl->Release(b); if (!ok) return 0;
    EnterCriticalSection(&v->cs); u32 *t = v->front; v->front = v->back; v->back = t; v->have = 1; LeaveCriticalSection(&v->cs);
    if (InterlockedExchange(&v->pending, 1) == 0) PostMessageW(v->notify, WM_APP_VFRAME, 0, (LPARAM)v);
    return 1;
}

/* ---- the picture, painted into any DC (fits the rectangle, black bars) ---- */
static void mfv_paint(HDC dc, const RECT *r) {
    MFV *v = g_mfv; int W = r->right - r->left, H = r->bottom - r->top; if (W <= 0 || H <= 0) return;
    if (!v || !v->have) { fill4(dc, r->left, r->top, r->right, r->bottom, RGB(0, 0, 0)); return; }
    EnterCriticalSection(&v->cs);
    int w = v->w, h = v->h; if (w > 0 && h > 0 && v->front) {
        int dw = W, dh = (int)((double)W * h / w + 0.5); if (dh > H) { dh = H; dw = (int)((double)H * w / h + 0.5); } if (dw < 1) dw = 1; if (dh < 1) dh = 1; int dx = r->left + (W - dw) / 2, dy = r->top + (H - dh) / 2;
        if (dy > r->top) fill4(dc, r->left, r->top, r->right, dy, RGB(0, 0, 0)); if (dy + dh < r->bottom) fill4(dc, r->left, dy + dh, r->right, r->bottom, RGB(0, 0, 0));
        if (dx > r->left) fill4(dc, r->left, dy, dx, dy + dh, RGB(0, 0, 0)); if (dx + dw < r->right) fill4(dc, dx + dw, dy, r->right, dy + dh, RGB(0, 0, 0));
        BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = C.vid_flip ? h : -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        int om = SetStretchBltMode(dc, COLORONCOLOR); StretchDIBits(dc, dx, dy, dw, dh, 0, 0, w, h, v->front, &bi, DIB_RGB_COLORS, SRCCOPY); SetStretchBltMode(dc, om);
    }
    LeaveCriticalSection(&v->cs);
}

/* ---- decoder thread ---- */
static IMFSample *mfv_read(MFV *v, DWORD stream, LONGLONG *ts, DWORD *flags) {
    IMFSample *s = NULL; DWORD act = 0, fl = 0; LONGLONG t = 0; HRESULT hr = v->rd->lpVtbl->ReadSample(v->rd, stream, 0, &act, &fl, &t, &s);
    if (FAILED(hr)) { fl |= MF_SOURCE_READERF_ERROR; s = NULL; } *flags = fl; *ts = t; return s;
}
static int mfv_fmt_of(const GUID *g) {
    if (IsEqualGUID(g, &K_MF_RGB32)) return VF_RGB32; if (IsEqualGUID(g, &K_MF_NV12)) return VF_NV12; if (IsEqualGUID(g, &K_MF_YUY2)) return VF_YUY2;
    if (IsEqualGUID(g, &K_MF_I420) || IsEqualGUID(g, &K_MF_IYUV)) return VF_I420; if (IsEqualGUID(g, &K_MF_YV12)) return VF_YV12; return 0;
}
static int mfv_read_vtype(MFV *v) {   /* frame size and stride of the current video type */
    IMFMediaType *mt = NULL; if (FAILED(v->rd->lpVtbl->GetCurrentMediaType(v->rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &mt)) || !mt) return 0;
    UINT64 fs = 0; UINT32 st = 0; int ok = 0; if (SUCCEEDED(mt->lpVtbl->GetUINT64(mt, &K_MF_FRAMESIZE, &fs))) { int w = (int)(fs >> 32), h = (int)(fs & 0xFFFFFFFFu);
        if (w > 0 && h > 0 && w <= 8192 && h <= 8192) { v->have_stride = SUCCEEDED(mt->lpVtbl->GetUINT32(mt, &K_MF_STRIDE, &st)); v->stride = v->have_stride ? (int)(INT32)st : (v->vfmt == VF_RGB32 ? w * 4 : v->vfmt == VF_YUY2 ? w * 2 : w);
            if (w != v->w || h != v->h || !v->back) { EnterCriticalSection(&v->cs); free(v->front); free(v->back); v->front = (u32 *)calloc((size_t)w * h, 4); v->back = (u32 *)calloc((size_t)w * h, 4); v->w = w; v->h = h; v->have = 0; LeaveCriticalSection(&v->cs); } ok = v->front && v->back; } }
    mt->lpVtbl->Release(mt); return ok;
}
static int mfv_try_type(MFV *v, const GUID *sub, int with_size) {
    IMFSourceReader *rd = v->rd; IMFMediaType *mt = NULL, *nt = NULL; DWORD vs = MF_SOURCE_READER_FIRST_VIDEO_STREAM; if (FAILED(p_MFCreateMediaType(&mt)) || !mt) return 0;
    mt->lpVtbl->SetGUID(mt, &K_MF_MAJOR, &K_MF_VIDEO); mt->lpVtbl->SetGUID(mt, &K_MF_SUBTYPE, sub);
    if (with_size && SUCCEEDED(rd->lpVtbl->GetNativeMediaType(rd, vs, 0, &nt)) && nt) { UINT64 fs = 0; if (SUCCEEDED(nt->lpVtbl->GetUINT64(nt, &K_MF_FRAMESIZE, &fs)) && fs) mt->lpVtbl->SetUINT64(mt, &K_MF_FRAMESIZE, fs); nt->lpVtbl->Release(nt); }
    HRESULT hr = rd->lpVtbl->SetCurrentMediaType(rd, vs, NULL, mt); mt->lpVtbl->Release(mt); return SUCCEEDED(hr);
}
static int mfv_pick_video(MFV *v) {   /* 32-bit RGB (colour conversion by Media Foundation) first, else a raw YUV format that this file converts itself */
    static const struct { const GUID *g; int f; } cand[5] = { { &K_MF_RGB32, VF_RGB32 }, { &K_MF_NV12, VF_NV12 }, { &K_MF_YUY2, VF_YUY2 }, { &K_MF_I420, VF_I420 }, { &K_MF_YV12, VF_YV12 } };
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < 5; i++) if (mfv_try_type(v, cand[i].g, pass == 0)) { v->vfmt = cand[i].f; if (mfv_read_vtype(v)) return 1; }
    return 0;
}
static void mfv_pick_audio(MFV *v) {   /* optional: 16-bit PCM for waveOut; any failure just means a silent preview */
    IMFSourceReader *rd = v->rd; DWORD as = MF_SOURCE_READER_FIRST_AUDIO_STREAM; IMFMediaType *mt = NULL; int ok = 0;
    for (int pass = 0; pass < 2 && !ok; pass++) {
        if (FAILED(p_MFCreateMediaType(&mt)) || !mt) return; mt->lpVtbl->SetGUID(mt, &K_MF_MAJOR, &K_MF_AUDIO); mt->lpVtbl->SetGUID(mt, &K_MF_SUBTYPE, &K_MF_PCM); mt->lpVtbl->SetUINT32(mt, &K_MF_ABITS, 16);
        if (pass == 1) { mt->lpVtbl->SetUINT32(mt, &K_MF_ACH, 2); mt->lpVtbl->SetUINT32(mt, &K_MF_ARATE, 44100); mt->lpVtbl->SetUINT32(mt, &K_MF_AALIGN, 4); mt->lpVtbl->SetUINT32(mt, &K_MF_AAVG, 176400); }
        ok = SUCCEEDED(rd->lpVtbl->SetCurrentMediaType(rd, as, NULL, mt)); mt->lpVtbl->Release(mt); mt = NULL;
    }
    if (!ok) return;
    UINT32 ch = 2, rate = 44100, bits = 16; if (SUCCEEDED(rd->lpVtbl->GetCurrentMediaType(rd, as, &mt)) && mt) { UINT32 x; if (SUCCEEDED(mt->lpVtbl->GetUINT32(mt, &K_MF_ACH, &x)) && x) ch = x; if (SUCCEEDED(mt->lpVtbl->GetUINT32(mt, &K_MF_ARATE, &x)) && x) rate = x; if (SUCCEEDED(mt->lpVtbl->GetUINT32(mt, &K_MF_ABITS, &x)) && x) bits = x; mt->lpVtbl->Release(mt); }
    if (bits != 16 || ch < 1 || ch > 2 || rate < 8000 || rate > 192000) { rd->lpVtbl->SetStreamSelection(rd, as, FALSE); return; }   /* surround / float: not played (picture only) */
    WAVEFORMATEX wf; memset(&wf, 0, sizeof wf); wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = (WORD)ch; wf.nSamplesPerSec = rate; wf.wBitsPerSample = 16; wf.nBlockAlign = (WORD)(ch * 2); wf.nAvgBytesPerSec = rate * ch * 2;
    HWAVEOUT wo = NULL; if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !wo) { rd->lpVtbl->SetStreamSelection(rd, as, FALSE); v->noaudio = 1; return; }
    rd->lpVtbl->SetStreamSelection(rd, as, TRUE); v->wo = wo; v->ach = (int)ch; v->arate = (int)rate; v->abits = 16; v->avg = wf.nAvgBytesPerSec; v->aud_on = 1;
}
static int mfv_setup(MFV *v) {   /* opens the file, chooses the output formats and decodes the first picture */
    if (!mfv_avail()) { scpy(v->err, 200, L"Media Foundation is not installed in this Wine / Winlator container"); return 0; }
    if (FAILED(p_MFStartup(0x20070, 0))) { scpy(v->err, 200, L"Media Foundation could not start"); return 0; } v->started = 1;
    IMFAttributes *at = NULL; if (SUCCEEDED(p_MFCreateAttributes(&at, 2)) && at) at->lpVtbl->SetUINT32(at, &K_MF_PROC, 1);
    HRESULT hr = p_MFCreateSourceReaderFromURL(v->path, at, &v->rd); if (at) at->lpVtbl->Release(at);
    if (FAILED(hr) || !v->rd) { wfmt(v->err, 200, L"Media Foundation cannot open this file (0x%08lX) - no demuxer / decoder (GStreamer) in this container", (unsigned long)hr); return 0; }
    IMFSourceReader *rd = v->rd; rd->lpVtbl->SetStreamSelection(rd, MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(rd->lpVtbl->SetStreamSelection(rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE))) { scpy(v->err, 200, L"No video stream found in this file"); return 0; }
    if (!mfv_pick_video(v)) { scpy(v->err, 200, L"No video decoder for this file in this Wine / Winlator container"); return 0; }
    mfv_pick_audio(v);
    PROPVARIANT pv; memset(&pv, 0, sizeof pv); if (SUCCEEDED(rd->lpVtbl->GetPresentationAttribute(rd, MF_SOURCE_READER_MEDIASOURCE, &K_MF_DURATION, &pv)) && pv.vt == VT_UI8) v->len100 = (LONGLONG)pv.uhVal.QuadPart; PropVariantClear(&pv);
    for (int tries = 0; tries < 60 && !v->stop; tries++) {   /* first picture */
        LONGLONG ts = 0; DWORD fl = 0; IMFSample *s = mfv_read(v, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &ts, &fl);
        if (fl & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) mfv_read_vtype(v);
        if (s) { int ok = mfv_show(v, s); s->lpVtbl->Release(s); if (ok) { v->t0 = ts < 0 ? 0 : ts; v->w_base = v->t0; v->w_t0 = timeGetTime(); v->w_frozen = 1; return 1; } wfmt(v->err, 200, L"The decoded picture could not be read (format %d)", v->vfmt); return 0; }
        if (fl & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) break;
    }
    if (!v->stop) scpy(v->err, 200, L"No picture could be decoded from this file (missing codec in this container)"); return 0;
}
static LONGLONG mfv_clock(MFV *v) {   /* 100 ns, absolute stream time: the sound card when sound plays, else the wall clock */
    LONGLONG c;
    if (v->wo && v->aud_started) { MMTIME mt; memset(&mt, 0, sizeof mt); mt.wType = TIME_BYTES; if (waveOutGetPosition(v->wo, &mt, sizeof mt) == MMSYSERR_NOERROR && mt.wType == TIME_BYTES) { c = v->aud_base + (LONGLONG)mt.u.cb * 10000000LL / (v->avg ? v->avg : 1); v->last_clk = c; return c; }
        v->aud_started = 0; v->w_base = v->last_clk; v->w_t0 = timeGetTime(); }   /* the driver cannot report its position: continue on the wall clock */
    c = v->w_frozen ? v->w_base : v->w_base + (LONGLONG)(timeGetTime() - v->w_t0) * 10000LL; v->last_clk = c; return c;
}
static void mfv_audio_reap(MFV *v, int all) {
    MFAB **pp = &v->abl; while (*pp) { MFAB *b = *pp; if (all || (b->h.dwFlags & WHDR_DONE)) { waveOutUnprepareHeader(v->wo, &b->h, sizeof b->h); InterlockedExchangeAdd(&v->queued, -(LONG)b->h.dwBufferLength); *pp = b->next; free(b->data); free(b); } else pp = &b->next; }
}
static void mfv_audio_reset(MFV *v) { if (!v->wo) return; waveOutReset(v->wo); mfv_audio_reap(v, 1); v->queued = 0; v->aud_started = 0; v->aud_eof = 0; }
static void mfv_feed_audio(MFV *v) {
    if (!v->wo) return; mfv_audio_reap(v, 0);
    for (int guard = 0; v->queued < (LONG)(v->avg * 3 / 10) && !v->aud_eof && guard < 10 && !v->stop; guard++) {
        LONGLONG ts = 0; DWORD fl = 0; IMFSample *s = mfv_read(v, MF_SOURCE_READER_FIRST_AUDIO_STREAM, &ts, &fl); if (fl & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) v->aud_eof = 1; if (!s) continue;
        IMFMediaBuffer *b = NULL; BYTE *d = NULL; DWORD ml = 0, cl = 0;
        if (SUCCEEDED(s->lpVtbl->ConvertToContiguousBuffer(s, &b)) && b) { if (SUCCEEDED(b->lpVtbl->Lock(b, &d, &ml, &cl)) && d && cl) {
                MFAB *ab = (MFAB *)calloc(1, sizeof *ab); ab->data = (BYTE *)malloc(cl); memcpy(ab->data, d, cl); ab->h.lpData = (LPSTR)ab->data; ab->h.dwBufferLength = cl;
                if (waveOutPrepareHeader(v->wo, &ab->h, sizeof ab->h) == MMSYSERR_NOERROR && waveOutWrite(v->wo, &ab->h, sizeof ab->h) == MMSYSERR_NOERROR) { ab->next = v->abl; v->abl = ab; InterlockedExchangeAdd(&v->queued, (LONG)cl); if (!v->aud_started) { v->aud_base = ts; v->aud_started = 1; if (v->paused) waveOutPause(v->wo); } }
                else { free(ab->data); free(ab); } }
            if (d) b->lpVtbl->Unlock(b); b->lpVtbl->Release(b); }
        s->lpVtbl->Release(s);
    }
}
static void mfv_do_seek(MFV *v, IMFSample **pend, int *want_first, int *veof) {
    LONGLONG tgt = v->seek_to; if (tgt < 0) tgt = 0; if (v->len100 > 0 && tgt > v->len100) tgt = v->len100; tgt += v->t0;
    if (*pend) { (*pend)->lpVtbl->Release(*pend); *pend = NULL; } mfv_audio_reset(v);
    v->rd->lpVtbl->Flush(v->rd, MF_SOURCE_READER_ALL_STREAMS); PROPVARIANT pv; memset(&pv, 0, sizeof pv); pv.vt = VT_I8; pv.hVal.QuadPart = tgt; v->rd->lpVtbl->SetCurrentPosition(v->rd, &K_GNULL, &pv);
    *veof = 0; v->ended = 0; *want_first = 1; v->target = tgt; v->w_base = tgt; v->w_t0 = timeGetTime(); v->pos100 = tgt - v->t0;
}
static void mfv_run(MFV *v) {
    IMFSample *pend = NULL; LONGLONG pend_ts = 0; int want_first = 0, veof = 0, last_paused = 1; v->pos100 = 0;
    while (!v->stop) {
        if (InterlockedExchange(&v->seek_req, 0)) mfv_do_seek(v, &pend, &want_first, &veof);
        int paused = v->paused;
        if (paused != last_paused) {
            if (paused) { LONGLONG c = mfv_clock(v); v->w_base = c; v->w_frozen = 1; if (v->wo && v->aud_started) waveOutPause(v->wo); }
            else { v->w_t0 = timeGetTime(); v->w_frozen = 0; if (v->wo && v->aud_started) waveOutRestart(v->wo); }
            last_paused = paused;
        }
        if (paused && !want_first) { Sleep(20); continue; }
        if (!paused && v->wo) mfv_feed_audio(v);
        if (!pend && !veof) {
            LONGLONG ts = 0; DWORD fl = 0; IMFSample *s = mfv_read(v, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &ts, &fl); if (fl & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) mfv_read_vtype(v);
            if (fl & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) veof = 1; if (s) { pend = s; pend_ts = ts; }
        }
        if (pend) {
            if (want_first) {   /* after a seek: show the first picture at (or just before) the target, even when paused */
                if (pend_ts + 400000 >= v->target) { if (mfv_show(v, pend)) { want_first = 0; v->pos100 = pend_ts - v->t0; if (!v->aud_started) { v->w_base = pend_ts; v->w_t0 = timeGetTime(); } } }
                pend->lpVtbl->Release(pend); pend = NULL; continue;
            }
            LONGLONG clk = mfv_clock(v);
            if (clk + 50000 >= pend_ts) {   /* due (5 ms early is fine) */
                if (clk > pend_ts + 1200000) { pend->lpVtbl->Release(pend); pend = NULL; }   /* more than 120 ms late: drop it and catch up */
                else { mfv_show(v, pend); pend->lpVtbl->Release(pend); pend = NULL; }
            } else { LONGLONG wait = (pend_ts - clk) / 10000; Sleep(wait > 12 ? 12 : (DWORD)(wait < 1 ? 1 : wait)); }
        } else if (veof) {
            if (v->wo && v->aud_started && !v->aud_eof) { mfv_feed_audio(v); }
            if (!v->wo || !v->aud_started || (v->aud_eof && v->queued <= 0)) { want_first = 0; v->ended = 1; v->paused = 1; v->pos100 = v->len100; last_paused = 1; v->w_frozen = 1; continue; }
            Sleep(15);
        }
        { LONGLONG c = mfv_clock(v) - v->t0; if (c < 0) c = 0; if (v->len100 > 0 && c > v->len100) c = v->len100; v->pos100 = c; }
    }
    if (pend) pend->lpVtbl->Release(pend);
}
static DWORD WINAPI mfv_thread(LPVOID p) {
    MFV *v = (MFV *)p; CoInitializeEx(NULL, COINIT_MULTITHREADED); timeBeginPeriod(1);
    if (mfv_setup(v)) { v->state = 1; if (v->notify && InterlockedExchange(&v->pending, 1) == 0) PostMessageW(v->notify, WM_APP_VFRAME, 0, (LPARAM)v); mfv_run(v); } else v->state = 2;
    if (v->wo) { waveOutReset(v->wo); mfv_audio_reap(v, 1); waveOutClose(v->wo); v->wo = NULL; }
    if (v->rd) { v->rd->lpVtbl->Release(v->rd); v->rd = NULL; } if (v->started) p_MFShutdown();
    timeEndPeriod(1); CoUninitialize(); mfv_release(v); return 0;
}
/* ---- control from the UI thread ---- */
static int mfv_open(const WCHAR *path, HWND notify) {
    if (!mfv_avail()) return 0; MFV *v = (MFV *)calloc(1, sizeof *v); if (!v) return 0; InitializeCriticalSection(&v->cs); v->owners = 2; v->paused = 1; scpy(v->path, MAX_PATH, path); v->notify = notify;
    g_mfv = v; g_vid_miss = 0; HANDLE h = CreateThread(NULL, 0, mfv_thread, v, 0, NULL); if (!h) { g_mfv = NULL; DeleteCriticalSection(&v->cs); free(v); return 0; } CloseHandle(h); return 1;
}
static void mfv_seek_ms(int ms) { MFV *v = g_mfv; if (!v || v->state != 1) return; if (ms < 0) ms = 0; v->seek_to = (LONGLONG)ms * 10000LL; v->pos100 = v->seek_to; InterlockedExchange(&v->seek_req, 1); }

/* ========================================================================== */
/* PREVIEW ENGINE: text, image, PDF, Word/Excel/PowerPoint, archives, media   */
/* ========================================================================== */
enum { PK_NONE, PK_INFO, PK_TEXT, PK_IMAGE, PK_DOC, PK_MEDIA, PK_ARCHIVE, PK_LOADING, PK_ERROR, PK_APP };
typedef struct { int x, y, w, h, fh; u8 bold, mono, kind, sep, right; u32 col; WCHAR *t; int len; u32 col2; u8 geom, hf, hl, pad; int lw; HBITMAP bm; int bw, bh; } PRun;   /* kind 0 text,1 fill,2 frame,3 picture,6 shape (geom 0 rect,1 ellipse,2 round,3 triangle,4 line,5 diamond) */
typedef struct { PRun *r; int n, cap; int w, h; u32 bg; WCHAR title[80]; HBITMAP img; int iw, ih; } PPage;
typedef struct {
    PPage *pg; int npg, cap, cur; int kind, fmt; WCHAR err[220], path[MAX_PATH], info[200];
    int a_run, a_ch, b_run, b_ch, selecting, havesel; int gen; int canext; int arc_n; u64 arc_total; int big;
} PV;
typedef struct { int n; WCHAR k[12][24], v[12][200]; int isdir; } PInfo;
static PInfo g_pinfo;
static PV g_pv;
typedef struct { int id; RECT r; int en, on; } PBtn;
typedef struct {
    RECT area, hdr, tb, body, view, vsb, hsb, mc; PBtn b[20]; int nb; int full; HWND hw; int zoom, rot, sx, sy; int pgnav_x; RECT pgtxt;
    int dragv, dragh, dragoff, selecting; int fit_pending; int last_pg; int hot; RECT seek; RECT closeb;
} PVC;
static PVC g_pc_panel, g_pc_full;
enum { PB_PREV = 1, PB_NEXT, PB_ZOUT, PB_ZIN, PB_FIT, PB_ROTL, PB_ROTR, PB_FONT, PB_FULL, PB_COPY, PB_SIZE, PB_EXTRACT, PB_OPENEXT, PB_PLAY, PB_STOP, PB_BACK10, PB_FWD10, PB_CLOSE, PB_ALL, PB_ADDFONT, PB_LOADBIG, PB_FITPAGE, PB_ASSOC };
/* an associated app shown inside the preview panel (its window is re-parented into the panel) */
static struct { HANDLE hp; DWORD pid; HWND win; DWORD t0; LONG st, ex; RECT last; WCHAR exe[MAX_PATH], path[MAX_PATH]; DWORD pend_t; int pending; } g_pa;
static RECT g_pa_body; static HWND g_fullwnd;
typedef struct { HANDLE hp; HWND win; DWORD t0; LONG st, ex; } PACl; static PACl g_pacl[8]; static int g_npacl;

/* ---- fonts ---- */
static const WCHAR *pv_face(void) { return C.doc_font[0] ? C.doc_font : L"Segoe UI"; }
static struct { int fh, bold, mono; HFONT f; WCHAR face[64]; } g_pvf[40]; static int g_pvf_next;
static void pv_font_reset(void) { for (int i = 0; i < 40; i++) { if (g_pvf[i].f) DeleteObject(g_pvf[i].f); g_pvf[i].f = NULL; } }
static HFONT pv_font(int fh, int bold, int mono) {
    if (fh < 4) fh = 4; const WCHAR *face = mono ? (font_available(L"Consolas") ? L"Consolas" : L"Courier New") : pv_face();
    for (int i = 0; i < 40; i++) if (g_pvf[i].f && g_pvf[i].fh == fh && g_pvf[i].bold == bold && g_pvf[i].mono == mono && !wcscmp(g_pvf[i].face, face)) return g_pvf[i].f;
    int k = g_pvf_next; g_pvf_next = (g_pvf_next + 1) % 40; if (g_pvf[k].f) DeleteObject(g_pvf[k].f);
    g_pvf[k].fh = fh; g_pvf[k].bold = bold; g_pvf[k].mono = mono; scpy(g_pvf[k].face, 64, face); g_pvf[k].f = make_font(face, fh, bold ? 700 : 400); return g_pvf[k].f;
}
static HDC g_pvdc;
static HDC pv_mdc(void) { if (!g_pvdc) g_pvdc = CreateCompatibleDC(NULL); return g_pvdc; }
static int pv_tw(const WCHAR *s, int n, int fh, int bold, int mono) { HDC dc = pv_mdc(); HGDIOBJ o = SelectObject(dc, pv_font(fh, bold, mono)); SIZE z; GetTextExtentPoint32W(dc, s, n, &z); SelectObject(dc, o); return z.cx; }

/* ---- page building ---- */
static PPage *pv_newpage(int w, int h, u32 bg, const WCHAR *title) {
    PV *v = &g_pv; if (v->npg == v->cap) { v->cap = v->cap ? v->cap * 2 : 8; v->pg = (PPage *)realloc(v->pg, v->cap * sizeof(PPage)); }
    PPage *p = &v->pg[v->npg++]; memset(p, 0, sizeof *p); p->w = w; p->h = h; p->bg = bg; scpy(p->title, 80, title ? title : L""); return p;
}
static PRun *pv_run(PPage *p, int kind, int x, int y, int w, int h, int fh, int bold, int mono, u32 col, const WCHAR *t, int len, int sep) {
    if (p->n == p->cap) { p->cap = p->cap ? p->cap * 2 : 128; p->r = (PRun *)realloc(p->r, p->cap * sizeof(PRun)); }
    PRun *r = &p->r[p->n++]; memset(r, 0, sizeof *r); r->kind = (u8)kind; r->x = x; r->y = y; r->w = w; r->h = h; r->fh = fh; r->bold = (u8)bold; r->mono = (u8)mono; r->col = col; r->sep = (u8)sep;
    if (kind == 0 && t) { r->t = (WCHAR *)malloc((len + 1) * sizeof(WCHAR)); memcpy(r->t, t, len * sizeof(WCHAR)); r->t[len] = 0; r->len = len; } return r;
}
static void pv_free(void) {
    PV *v = &g_pv; for (int i = 0; i < v->npg; i++) { for (int k = 0; k < v->pg[i].n; k++) { free(v->pg[i].r[k].t); if (v->pg[i].r[k].bm) DeleteObject(v->pg[i].r[k].bm); } free(v->pg[i].r); if (v->pg[i].img) DeleteObject(v->pg[i].img); }
    free(v->pg); v->pg = NULL; v->npg = v->cap = v->cur = 0; v->havesel = 0; v->err[0] = 0; v->info[0] = 0; v->canext = 0;
}
/* wrap text into lines inside [x, x+maxw]; returns y after last line. sep_first = separator before first run */
static int pv_wrap(PPage *p, const WCHAR *s, int n, int x, int y, int maxw, int fh, int bold, int mono, u32 col, int lineh, int sep_first, int *maxx) {
    HDC dc = pv_mdc(); HGDIOBJ o = SelectObject(dc, pv_font(fh, bold, mono)); int pos = 0, first = 1;
    if (maxw < 40) maxw = 40;
    while (pos <= n) {
        int e = pos; while (e < n && s[e] != '\n') e++;
        int ps = pos, pl = e - pos;
        if (pl == 0) { y += lineh; first = 0; }
        while (pl > 0) {
            int fit = 0; SIZE z; GetTextExtentExPointW(dc, s + ps, pl, maxw, &fit, NULL, &z);
            int take = pl; if (fit < pl) { take = fit < 1 ? 1 : fit; int b = take; while (b > 1 && s[ps + b - 1] != ' ') b--; if (b > 1) take = b; }
            int tl = take; while (tl > 0 && s[ps + tl - 1] == ' ' && tl < pl) tl--;
            GetTextExtentPoint32W(dc, s + ps, tl, &z); if (maxx && x + z.cx > *maxx) *maxx = x + z.cx;
            pv_run(p, 0, x, y, z.cx + 2, lineh, fh, bold, mono, col, s + ps, tl, first ? sep_first : 0); first = 0; y += lineh; ps += take; pl -= take;
            while (pl > 0 && s[ps] == ' ') { ps++; pl--; }
        }
        pos = e + 1; if (e >= n) break;
    }
    SelectObject(dc, o); return y;
}
static WCHAR *pv_u8(const char *s, int *outn) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0); WCHAR *w = (WCHAR *)malloc((n + 1) * sizeof(WCHAR)); MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n); w[n] = 0; if (outn) *outn = n > 0 ? n - 1 : 0; return w;
}
/* plain text -> one tall page */
static void pv_build_text(const WCHAR *text) {
    int W = 760, fh = 15, lh = 20, m = 14, y = m; PPage *p = pv_newpage(W + 2 * m, 100, 0, L"Text"); int len = lstrlenW(text), pos = 0, lines = 0;
    u32 col = 0xFFFFFFFF;   /* theme text colour marker */
    while (pos < len && lines < 12000) {
        int e = pos; while (e < len && text[e] != '\n') e++; int l = e - pos; if (l && text[pos + l - 1] == '\r') l--;
        if (l > 4000) l = 4000; WCHAR *tmp = (WCHAR *)malloc((l + 1) * sizeof(WCHAR)); for (int i = 0; i < l; i++) tmp[i] = text[pos + i] == '\t' ? ' ' : text[pos + i]; tmp[l] = 0;
        int y0 = y; y = pv_wrap(p, tmp, l, m, y, W, fh, 0, 1, col, lh, 0, NULL); lines += (y - y0) / lh; free(tmp); pos = e + 1;
    }
    p->h = y + m; g_pv.kind = PK_TEXT;
}
/* Office / PDF document -> pages */
static int pv_is_num(const char *s) { int dig = 0; for (; *s; s++) { if (*s >= '0' && *s <= '9') dig++; else if (*s != '.' && *s != '-' && *s != ',' && *s != '%' && *s != ' ' && *s != '$') return 0; } return dig > 0; }
static HBITMAP pv_img_from_mem(const u8 *data, size_t n, int *w, int *h, int maxdim);
static u64 g_pv_img_px;
static void pv_build_flow(Doc *d) {
    g_pv_img_px = 0;
    enum { PW = 816, PH = 1056, M = 64 }; int tw = PW - 2 * M; u32 ink = 0x202020; PPage *p = NULL; int y = 0, pn = 0; WCHAR t[40];
    for (int di = 0; di < d->npg; di++) {
        DPage *dp = &d->pg[di]; wfmt(t, 40, L"Page %d", pn + 1); p = pv_newpage(PW, PH, 0xFFFFFF, t); pn++; y = M;
        for (int bi = 0; bi < dp->n; bi++) {
            DBlock *b = &dp->b[bi];
            if (b->kind == B_IMG) {
                double wp = b->w * 96.0 / 72.0, hp = b->h * 96.0 / 72.0; if (wp < 6 || hp < 6) { wp = 220; hp = 150; } if (wp > tw) { hp = hp * tw / wp; wp = tw; } int iw2 = (int)wp, ih2 = (int)hp; if (ih2 > PH - 2 * M) { iw2 = iw2 * (PH - 2 * M) / ih2; ih2 = PH - 2 * M; }
                if (y + ih2 > PH - M && p->n) { wfmt(t, 40, L"Page %d", pn + 1); p = pv_newpage(PW, PH, 0xFFFFFF, t); pn++; y = M; }
                int pw0 = 0, ph0 = 0; HBITMAP bm = b->img ? pv_img_from_mem(b->img, b->ilen, &pw0, &ph0, (iw2 > ih2 ? iw2 : ih2) * 2) : NULL;
                if (bm) { PRun *r = pv_run(p, 3, M, y, iw2, ih2, 0, 0, 0, 0, NULL, 0, 0); r->bm = bm; r->bw = pw0; r->bh = ph0; } else pv_run(p, 2, M, y, iw2, ih2, 0, 0, 0, 0xA0A0A0, NULL, 0, 0);
                y += ih2 + 8; continue;
            }
            int n; WCHAR *w = pv_u8(b->text, &n); int fh = 16, bold = b->bold, lh = 23, x = M, sep = 0;
            if (b->kind == B_H1) { fh = 30; lh = 40; bold = 1; } else if (b->kind == B_H2) { fh = 24; lh = 32; bold = 1; } else if (b->kind == B_H3) { fh = 20; lh = 28; bold = 1; }
            if (b->kind == B_ROW) {
                int nc = 1; for (int i = 0; i < n; i++) if (w[i] == '\t') nc++; int cw = tw / nc, st = 0, rowh = lh + 8, maxy = 0;
                if (y + rowh > PH - M && p->n) { wfmt(t, 40, L"Page %d", pn + 1); p = pv_newpage(PW, PH, 0xFFFFFF, t); pn++; y = M; }
                for (int c = 0; c < nc; c++) { int e = st; while (e < n && w[e] != '\t') e++; int cy = pv_wrap(p, w + st, e - st, M + c * cw + 6, y + 4, cw - 12, 15, 0, 0, ink, 21, c ? 1 : 0, NULL); if (cy > maxy) maxy = cy; st = e + 1; }
                rowh = maxy - y + 4; for (int c = 0; c < nc; c++) pv_run(p, 2, M + c * cw, y, cw, rowh, 0, 0, 0, 0xB0B0B0, NULL, 0, 0);
                y += rowh; free(w); continue;
            }
            if (b->kind == B_LIST) { x = M + 24; WCHAR *w2 = (WCHAR *)malloc((n + 4) * sizeof(WCHAR)); w2[0] = 0x2022; w2[1] = ' '; memcpy(w2 + 2, w, (n + 1) * sizeof(WCHAR)); free(w); w = w2; n += 2; x = M + 8; }
            int need = lh * (n / 90 + 1); if (y + (n ? lh : lh / 2) > PH - M && p->n) { wfmt(t, 40, L"Page %d", pn + 1); p = pv_newpage(PW, PH, 0xFFFFFF, t); pn++; y = M; }
            (void)need; if (!n) { y += lh / 2; free(w); continue; }
            int maxp = PH - M;
            /* wrap line by line so long paragraphs can flow onto the next page */
            int pos = 0; while (pos < n) {
                int fit = 0; SIZE z; HDC dc = pv_mdc(); HGDIOBJ o = SelectObject(dc, pv_font(fh, bold, 0)); int e = pos; while (e < n && w[e] != '\n') e++;
                int pl = e - pos; if (pl == 0) { y += lh; pos = e + 1; SelectObject(dc, o); continue; }
                GetTextExtentExPointW(dc, w + pos, pl, tw - (x - M), &fit, NULL, &z); SelectObject(dc, o);
                int take = pl; if (fit < pl) { take = fit < 1 ? 1 : fit; int bb = take; while (bb > 1 && w[pos + bb - 1] != ' ') bb--; if (bb > 1) take = bb; }
                if (y + lh > maxp && p->n) { wfmt(t, 40, L"Page %d", pn + 1); p = pv_newpage(PW, PH, 0xFFFFFF, t); pn++; y = M; }
                int tl = take; while (tl > 0 && w[pos + tl - 1] == ' ') tl--; int wd = pv_tw(w + pos, tl, fh, bold, 0);
                pv_run(p, 0, x, y, wd + 2, lh, fh, bold, 0, ink, w + pos, tl, sep); sep = 0; y += lh; pos += take; if (pos < n && w[pos] == '\n') pos++; while (pos < n && w[pos] == ' ') pos++;
                if (take == pl && e < n) { pos = e + 1; }
            }
            sep = 0; free(w);
        }
    }
    g_pv.kind = PK_DOC;
}
static void pv_build_sheets(Doc *d) {
    u32 ink = 0x202020, grid = 0xD0D0D0, hdrc = 0xEEEEEE; const int RH = 24, RHW = 46;
    for (int di = 0; di < d->npg; di++) {
        DPage *dp = &d->pg[di]; int maxr = 0, nc = dp->ncols < 1 ? 1 : dp->ncols; if (nc > 200) nc = 200;
        for (int i = 0; i < dp->n; i++) if (dp->b[i].row > maxr) maxr = dp->b[i].row; if (maxr > 20000) maxr = 20000;
        int *cw = (int *)calloc(nc, sizeof(int)); for (int c = 0; c < nc; c++) cw[c] = 64;
        WCHAR **txt = (WCHAR **)calloc(dp->n, sizeof(WCHAR *));
        for (int i = 0; i < dp->n && i < 40000; i++) { DBlock *b = &dp->b[i]; if (b->col >= nc || b->row > 20000) continue; int n; txt[i] = pv_u8(b->text, &n); if (n > 200) { txt[i][200] = 0; n = 200; }
            if (b->row < 400) { int w = pv_tw(txt[i], n, 14, 0, 0) + 16; if (w > cw[b->col]) cw[b->col] = w > 300 ? 300 : w; } }
        int W = RHW; for (int c = 0; c < nc; c++) W += cw[c]; int H = RH * (maxr + 2);
        PPage *p = pv_newpage(W + 1, H + 1, 0xFFFFFF, L""); scpy(p->title, 80, L""); { int n; WCHAR *t = pv_u8(dp->title, &n); scpy(p->title, 80, t); free(t); }
        pv_run(p, 1, 0, 0, W, RH, 0, 0, 0, hdrc, NULL, 0, 0); pv_run(p, 1, 0, 0, RHW, H, 0, 0, 0, hdrc, NULL, 0, 0);
        int x = RHW; for (int c = 0; c < nc; c++) { WCHAR l[8]; int ci = c; int k = 0; WCHAR tmp[8]; do { tmp[k++] = (WCHAR)('A' + ci % 26); ci = ci / 26 - 1; } while (ci >= 0 && k < 4); for (int j = 0; j < k; j++) l[j] = tmp[k - 1 - j]; l[k] = 0;
            pv_run(p, 0, x + cw[c] / 2 - 5 * k, 3, cw[c], RH - 4, 14, 1, 0, 0x606060, l, k, 1); pv_run(p, 1, x, 0, 1, H, 0, 0, 0, grid, NULL, 0, 0); x += cw[c]; }
        pv_run(p, 1, W, 0, 1, H, 0, 0, 0, grid, NULL, 0, 0);
        for (int r = 0; r <= maxr + 1; r++) { pv_run(p, 1, 0, (r + 1) * RH, W, 1, 0, 0, 0, grid, NULL, 0, 0); if (r <= maxr) { WCHAR l[12]; wfmt(l, 12, L"%d", r + 1); pv_run(p, 0, 6, (r + 1) * RH + 3, RHW - 8, RH - 4, 14, 0, 0, 0x606060, l, lstrlenW(l), 0); } }
        int *cx = (int *)malloc(nc * sizeof(int)); x = RHW; for (int c = 0; c < nc; c++) { cx[c] = x; x += cw[c]; }
        for (int i = 0; i < dp->n && i < 40000; i++) { DBlock *b = &dp->b[i]; if (!txt[i]) continue; int n = lstrlenW(txt[i]); int tx = cx[b->col] + 6, w = cw[b->col] - 8;
            if (pv_is_num(b->text)) { int tw2 = pv_tw(txt[i], n, 14, 0, 0); if (tw2 < w) tx = cx[b->col] + cw[b->col] - tw2 - 6; }
            pv_run(p, 0, tx, (b->row + 1) * RH + 3, w, RH - 4, 14, 0, 0, ink, txt[i], n, b->col == 0 ? 0 : 1); free(txt[i]); }
        free(txt); free(cx); free(cw);
    }
    g_pv.kind = PK_DOC;
}
static void pv_build_slides(Doc *d) {
    const double SWd = 960.0; g_pv_img_px = 0;
    for (int di = 0; di < d->npg; di++) {
        DPage *dp = &d->pg[di]; double k = dp->pw > 1 ? SWd / dp->pw : 1.0; int H = (int)(dp->ph * k); if (H < 200) H = 540;
        int n; WCHAR *t = pv_u8(dp->title, &n); u32 bgv = dp->hasbg ? (dp->bg ? dp->bg : 0x000001) : 0xFFFFFF; PPage *p = pv_newpage((int)SWd, H, bgv, t); free(t); int cy = 56, nimg = 0;
        int bl = (int)((((bgv >> 16) & 255) * 299 + ((bgv >> 8) & 255) * 587 + (bgv & 255) * 114) / 1000); u32 pageink = bl < 140 ? 0xF2F2F2 : 0x202020;
        for (int bi = 0; bi < dp->n; bi++) {
            DBlock *b = &dp->b[bi];
            if (b->kind == B_IMG) {
                int bx, by, bw, bh; if (b->x >= 0 && b->w > 0 && b->h > 0) { bx = (int)(b->x * k); by = (int)(b->y * k); bw = (int)(b->w * k); bh = (int)(b->h * k); } else { bx = 560 + nimg * 30; by = H - 160 - nimg * 20; bw = 200; bh = 120; nimg++; }
                if (bw < 2) bw = 2; if (bh < 2) bh = 2; int iw = 0, ih = 0; HBITMAP bm = b->img ? pv_img_from_mem(b->img, b->ilen, &iw, &ih, (bw > bh ? bw : bh) * 2) : NULL;
                if (bm) { PRun *r = pv_run(p, 3, bx, by, bw, bh, 0, 0, 0, 0, NULL, 0, 0); r->bm = bm; r->bw = iw; r->bh = ih; }
                else { pv_run(p, 2, bx, by, bw, bh, 0, 0, 0, 0xA0A0A0, NULL, 0, 0); pv_run(p, 0, bx + bw / 2 - 40, by + bh / 2 - 12, 100, 24, 16, 0, 0, 0x808080, L"[picture]", 9, 0); }
                continue;
            }
            int vis = b->kind == B_SHAPE && b->x >= 0 && b->w > 0 && b->h > 0 && (b->hasfill || b->hasline || b->geom == 4);
            int bx = (int)(b->x * k), by = (int)(b->y * k), bw = (int)(b->w * k), bh = (int)(b->h * k); u32 ink = pageink;
            if (vis) {
                PRun *r = pv_run(p, 6, bx, by, bw, bh, 0, 0, 0, b->fill, NULL, 0, 0); r->col2 = b->hasline ? b->line : 0x404040; r->geom = (u8)b->geom; r->hf = (u8)b->hasfill; r->hl = (u8)(b->hasline || b->geom == 4); r->lw = (int)(b->lw * k); if (r->lw < 1) r->lw = 1;
                if (b->hasfill) { int fl = (int)((((b->fill >> 16) & 255) * 299 + ((b->fill >> 8) & 255) * 587 + (b->fill & 255) * 114) / 1000); ink = fl < 140 ? 0xFFFFFF : 0x202020; }
            }
            if (!b->text[0]) continue;
            WCHAR *w = pv_u8(b->text, &n); int title = b->bold || b->size > 0; int fh = title ? 40 : 24, lh = fh + (title ? 10 : 8);
            int x = 48, y = cy, mw = 864;
            if (b->x >= 0) { x = bx; y = by; mw = b->w > 20 ? bw : 864; if (mw < 100) mw = 100; if (mw > (int)SWd - x - 10) mw = (int)SWd - x - 10; if (mw < 100) mw = 100; if (b->w > 0 && b->h > 0 && b->h * k < 60) fh = 20, lh = 26; }
            int centred = vis && b->hasfill && b->w > 0 && b->h > 0; int inset = centred ? 8 : 0; int i0 = p->n;
            if (centred) { fh = bh < 60 ? 18 : 22; lh = fh + 6; title = 0; }
            int ny = pv_wrap(p, w, n, x + inset, y + (centred ? 4 : 0), mw - 2 * inset, fh, title, 0, ink, lh, 0, NULL); free(w);
            if (centred) { int blk = ny - (y + 4), dy = (bh - blk) / 2 - 4; if (dy < 0) dy = 0; for (int q = i0; q < p->n; q++) { PRun *r = &p->r[q]; r->x += (mw - 2 * inset - r->w) / 2; r->y += dy; } }
            else if (b->x < 0) cy = ny + 16;
            if (ny > H) { p->h = ny + 20; }
        }
    }
    g_pv.kind = PK_DOC;
}
static void pv_build_pdf(Doc *d) {
    u32 ink = 0x202020;
    for (int di = 0; di < d->npg; di++) {
        DPage *dp = &d->pg[di]; double k = dp->pw > 1 ? 816.0 / dp->pw : 1.0; int n; WCHAR *t = pv_u8(dp->title, &n); PPage *p = pv_newpage(816, (int)(dp->ph * k), 0xFFFFFF, t); free(t);
        for (int bi = 0; bi < dp->n; bi++) { DBlock *b = &dp->b[bi]; int fh = (int)(b->size * k); if (fh < 8) fh = 8; if (fh > 60) fh = 60; WCHAR *w = pv_u8(b->text, &n); int wd = pv_tw(w, n, fh, 0, 0);
            pv_run(p, 0, (int)(b->x * k), (int)(b->y * k), wd + 2, fh + 4, fh, 0, 0, ink, w, n, 0); free(w); }
    }
    g_pv.kind = PK_DOC;
}
static void pv_build_arc(FArc *a, const WCHAR *name) {
    int W = 760, y = 14; PPage *p = pv_newpage(W + 28, 100, 0, L"Archive"); u64 tot = 0; int nf = 0, nd = 0; WCHAR b[300];
    for (int i = 0; i < a->n; i++) { if (a->e[i].isdir) nd++; else { nf++; tot += a->e[i].size; } }
    WCHAR sz[40]; fmt_bytes(tot, sz, 40); wfmt(b, 300, L"%ls  -  %d files, %d folders, %ls unpacked", name, nf, nd, sz);
    y = pv_wrap(p, b, lstrlenW(b), 14, y, W, 15, 1, 0, 0xFFFFFFFF, 22, 0, NULL) + 8; pv_run(p, 1, 14, y - 4, W, 1, 0, 0, 0, 0x808080, NULL, 0, 0);
    for (int i = 0; i < a->n && i < 6000; i++) {
        int n; WCHAR *w = pv_u8(a->e[i].name, &n); int depth = 0; for (int k = 0; k < n; k++) if (w[k] == '/' && k < n - 1) depth++;
        if (n && w[n - 1] == '/') w[--n] = 0; const WCHAR *bn = wcsrchr(w, '/'); bn = bn ? bn + 1 : w; int bl = lstrlenW(bn); if (depth > 8) depth = 8;
        WCHAR line[330]; wfmt(line, 330, L"%ls%ls", a->e[i].isdir ? L"\x25B8 " : L"   ", bn); (void)bl;
        pv_run(p, 0, 14 + depth * 16, y, W - 160 - depth * 16, 20, 14, a->e[i].isdir, 0, 0xFFFFFFFF, line, lstrlenW(line), 0);
        if (!a->e[i].isdir) { fmt_bytes(a->e[i].size, sz, 40); pv_run(p, 0, W - 110, y, 120, 20, 14, 0, 0, 0xFFFFFFFE, sz, lstrlenW(sz), 1); }
        free(w); y += 21;
    }
    if (a->n > 6000) { pv_run(p, 0, 14, y, W, 20, 14, 0, 0, 0xFFFFFFFE, L"... (list truncated)", 20, 0); y += 21; }
    p->h = y + 14; g_pv.kind = PK_ARCHIVE;
}
/* ---- image page ---- */
static HBITMAP gdip_load_dib(const WCHAR *path, int maxdim, int *ow, int *oh) {
    if (!G.ok) return NULL; void *img = NULL; if (G.FromFile(path, &img) || !img) return NULL; gdip_orient(img, path); UINT W = 0, H = 0; G.W(img, &W); G.H(img, &H); if (!W || !H) { G.DelI(img); return NULL; }
    double s = 1.0; if ((int)W > maxdim || (int)H > maxdim) s = (double)maxdim / (W > H ? W : H); int w = (int)(W * s), h = (int)(H * s); if (w < 1) w = 1; if (h < 1) h = 1;
    BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL; HBITMAP bm = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0); if (!bm) { G.DelI(img); return NULL; }
    HDC m = CreateCompatibleDC(NULL); HGDIOBJ o = SelectObject(m, bm); RECT r = { 0, 0, w, h }; fillr(m, &r, RGB(255, 255, 255));
    void *g = NULL; G.FromHDC(m, &g); if (g) { G.Interp(g, 7); G.Draw(g, img, 0, 0, w, h); G.DelG(g); } SelectObject(m, o); DeleteDC(m); G.DelI(img); *ow = w; *oh = h; return bm;
}
static HBITMAP pv_img_from_mem(const u8 *data, size_t n, int *w, int *h, int maxdim) {
    if (!data || !n || !G.ok || g_pv_img_px > 60000000ull) return NULL; if (maxdim < 32) maxdim = 32; if (maxdim > 1600) maxdim = 1600;
    WCHAR tmp[MAX_PATH]; path_join(tmp, MAX_PATH, CONFIG_DIR, L"pv_img.tmp"); HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (f == INVALID_HANDLE_VALUE) return NULL;
    DWORD wr = 0; BOOL ok = WriteFile(f, data, (DWORD)n, &wr, NULL); CloseHandle(f); HBITMAP bm = NULL; if (ok && wr == n) bm = gdip_load_dib(tmp, maxdim, w, h); DeleteFileW(tmp);
    if (bm) g_pv_img_px += (u64)(*w) * (u64)(*h); return bm;
}
static void pv_build_image(const WCHAR *path) {
    int w, h; HBITMAP b = gdip_load_dib(path, 3200, &w, &h);
    if (!b) { g_pv.kind = PK_ERROR; scpy(g_pv.err, 220, L"This image format cannot be decoded here"); return; }
    PPage *p = pv_newpage(w, h, 0, L"Image"); p->img = b; p->iw = w; p->ih = h; g_pv.kind = PK_IMAGE;
}
/* rotate a 32bpp DIB: rot 1=90cw 2=180 3=270cw. returns new DIB section */
static HBITMAP pv_rotate_bmp(HBITMAP src, int sw, int sh, int rot, int *ow, int *oh) {
    int dw = (rot & 1) ? sh : sw, dh = (rot & 1) ? sw : sh; BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = sw; bi.bmiHeader.biHeight = -sh; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    u32 *in = (u32 *)malloc((size_t)sw * sh * 4); HDC sdc = GetDC(NULL); GetDIBits(sdc, src, 0, sh, in, &bi, DIB_RGB_COLORS);
    BITMAPINFO bo = bi; bo.bmiHeader.biWidth = dw; bo.bmiHeader.biHeight = -dh; void *bits = NULL; HBITMAP out = CreateDIBSection(sdc, &bo, DIB_RGB_COLORS, &bits, NULL, 0); ReleaseDC(NULL, sdc);
    if (out && bits) { u32 *o = (u32 *)bits;
        for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++) { u32 v = in[(size_t)y * sw + x]; int nx, ny;
            if (rot == 1) { nx = sh - 1 - y; ny = x; } else if (rot == 2) { nx = sw - 1 - x; ny = sh - 1 - y; } else { nx = y; ny = sw - 1 - x; } o[(size_t)ny * dw + nx] = v; } }
    free(in); *ow = dw; *oh = dh; return out;
}

/* ---- geometry ---- */
static PPage *pv_page(void) { PV *v = &g_pv; if (v->cur < 0) v->cur = 0; if (v->cur >= v->npg) v->cur = v->npg - 1; return v->npg ? &v->pg[v->cur] : NULL; }
static void pv_dims(PVC *c, int *w, int *h) {
    PPage *p = pv_page(); if (!p) { *w = *h = 0; return; } int pw = p->w * c->zoom / 100, ph = p->h * c->zoom / 100; if (c->rot & 1) { *w = ph; *h = pw; } else { *w = pw; *h = ph; }
}
static void pv_clamp(PVC *c) {
    int w, h; pv_dims(c, &w, &h); int m = px(10), vw = c->view.right - c->view.left, vh = c->view.bottom - c->view.top;
    int mx = w + 2 * m - vw, my = h + 2 * m - vh; if (mx < 0) mx = 0; if (my < 0) my = 0; if (c->sx > mx) c->sx = mx; if (c->sy > my) c->sy = my; if (c->sx < 0) c->sx = 0; if (c->sy < 0) c->sy = 0;
}
static void pv_fit_ex(PVC *c, int whole) {
    PPage *p = pv_page(); if (!p || !p->w) return; int vw = c->view.right - c->view.left - 2 * px(10) - px(12), vh = c->view.bottom - c->view.top - 2 * px(10);
    int pw = (c->rot & 1) ? p->h : p->w; int z = vw * 100 / (pw ? pw : 1); if (g_pv.kind == PK_IMAGE || whole) { int ph = (c->rot & 1) ? p->w : p->h; int z2 = vh * 100 / (ph ? ph : 1); if (z2 < z) z = z2; }
    if (z < 25) z = 25; if (z > 400) z = 400; c->zoom = z; c->sx = c->sy = 0; pv_clamp(c);
}
static void pv_fit(PVC *c) { pv_fit_ex(c, 0); }
static void pv_set_zoom(PVC *c, int z, int cx, int cy) {
    if (z < 25) z = 25; if (z > 400) z = 400; if (z == c->zoom) return; int oz = c->zoom;
    int ax = c->sx + cx - c->view.left, ay = c->sy + cy - c->view.top; c->zoom = z; c->sx = ax * z / oz - (cx - c->view.left); c->sy = ay * z / oz - (cy - c->view.top); pv_clamp(c);
}
static void pv_goto(PVC *c, int pg) { PV *v = &g_pv; if (pg < 0) pg = 0; if (pg >= v->npg) pg = v->npg - 1; if (pg == v->cur) return; v->cur = pg; v->havesel = 0; c->sx = c->sy = 0; if (g_pc_panel.last_pg != pg) g_pc_panel.last_pg = pg; pv_clamp(c); }

/* ---- layout of the preview widgets ---- */
static int icon_override(HDC dc, const WCHAR *key, int x, int y, int s, COLORREF *col);
static void pv_glyph(HDC dc, int id, const RECT *r, COLORREF c) {
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2, s = (r->bottom - r->top) / 4; if (s < 3) s = 3; POINT t[3];
    { WCHAR kk[8]; wfmt(kk, 8, L"pb%d", id); int is = (r->bottom - r->top) * 6 / 10; if (is < px(10)) is = px(10); if (icon_override(dc, kk, cx - is / 2, cy - is / 2, is, &c)) return; }
    switch (id) {
    case PB_PREV: t[0] = (POINT){ cx + s / 2, cy - s }; t[1] = (POINT){ cx + s / 2, cy + s }; t[2] = (POINT){ cx - s, cy }; poly(dc, t, 3, c); break;
    case PB_NEXT: t[0] = (POINT){ cx - s / 2, cy - s }; t[1] = (POINT){ cx - s / 2, cy + s }; t[2] = (POINT){ cx + s, cy }; poly(dc, t, 3, c); break;
    case PB_ZOUT: linec(dc, cx - s, cy, cx + s + 1, cy, c, 2); break;
    case PB_ZIN: linec(dc, cx - s, cy, cx + s + 1, cy, c, 2); linec(dc, cx, cy - s, cx, cy + s + 1, c, 2); break;
    case PB_FIT: { int a = s + 1; linec(dc, cx - a, cy - a, cx - a + 4, cy - a, c, 2); linec(dc, cx - a, cy - a, cx - a, cy - a + 4, c, 2); linec(dc, cx + a, cy - a, cx + a - 4, cy - a, c, 2); linec(dc, cx + a, cy - a, cx + a, cy - a + 4, c, 2);
        linec(dc, cx - a, cy + a, cx - a + 4, cy + a, c, 2); linec(dc, cx - a, cy + a, cx - a, cy + a - 4, c, 2); linec(dc, cx + a, cy + a, cx + a - 4, cy + a, c, 2); linec(dc, cx + a, cy + a, cx + a, cy + a - 4, c, 2); break; }
    case PB_ROTR: case PB_ROTL: { HPEN pn = CreatePen(PS_SOLID, 2, c); HGDIOBJ o = SelectObject(dc, pn); Arc(dc, cx - s, cy - s, cx + s, cy + s, cx + s, cy, cx, cy - s); SelectObject(dc, o); DeleteObject(pn);
        if (id == PB_ROTR) { t[0] = (POINT){ cx + s - 3, cy - s + 1 }; t[1] = (POINT){ cx + s + 3, cy - s + 1 }; t[2] = (POINT){ cx + s, cy - s + 5 }; } else { t[0] = (POINT){ cx - s - 3, cy - s + 1 }; t[1] = (POINT){ cx - s + 3, cy - s + 1 }; t[2] = (POINT){ cx - s, cy - s + 5 }; } poly(dc, t, 3, c); break; }
    case PB_FONT: { RECT q = *r; SelectObject(dc, S.font_small); textr(dc, L"Aa", &q, TC, c); SelectObject(dc, S.font); break; }
    case PB_FULL: { int a = s + 1; linec(dc, cx - a, cy - a, cx - a + 5, cy - a, c, 2); linec(dc, cx - a, cy - a, cx - a, cy - a + 5, c, 2); linec(dc, cx + a, cy + a, cx + a - 5, cy + a, c, 2); linec(dc, cx + a, cy + a, cx + a, cy + a - 5, c, 2); linec(dc, cx - a, cy - a, cx + a, cy + a, c, 1); break; }
    case PB_COPY: { RECT a = { cx - s, cy - s + 1, cx + s - 2, cy + s + 1 }, b = { cx - s + 3, cy - s - 2, cx + s + 1, cy + s - 2 }; framer(dc, &a, c); framer(dc, &b, c); break; }
    case PB_SIZE: { RECT a = { cx - s - 1, cy - s, cx + s + 2, cy + s + 1 }; framer(dc, &a, c); fill4(dc, cx - s - 1, cy - s, cx + s + 2, cy - s + 2, c); break; }
    case PB_EXTRACT: { linec(dc, cx, cy - s, cx, cy + s - 2, c, 2); t[0] = (POINT){ cx - s + 1, cy }; t[1] = (POINT){ cx + s - 1, cy }; t[2] = (POINT){ cx, cy + s }; poly(dc, t, 3, c); fill4(dc, cx - s - 1, cy + s + 1, cx + s + 2, cy + s + 3, c); break; }
    case PB_OPENEXT: { RECT a = { cx - s, cy - s + 2, cx + s - 1, cy + s + 1 }; framer(dc, &a, c); linec(dc, cx, cy, cx + s + 2, cy - s - 2, c, 2); break; }
    case PB_ASSOC: { for (int k = 0; k < 3; k++) { int yy = cy - s + 1 + k * s; linec(dc, cx - s, yy, cx + s, yy, c, 1); RECT a = { cx - s + (k * 5) % 9 + 1, yy - 2, cx - s + (k * 5) % 9 + 5, yy + 3 }; fillr(dc, &a, c); } break; }
    case PB_PLAY: t[0] = (POINT){ cx - s / 2, cy - s }; t[1] = (POINT){ cx - s / 2, cy + s }; t[2] = (POINT){ cx + s, cy }; poly(dc, t, 3, c); break;
    case PB_STOP: { RECT a = { cx - s + 1, cy - s + 1, cx + s, cy + s }; fillr(dc, &a, c); break; }
    case PB_BACK10: t[0] = (POINT){ cx - 1, cy - s }; t[1] = (POINT){ cx - 1, cy + s }; t[2] = (POINT){ cx - s - 1, cy }; poly(dc, t, 3, c); t[0].x += s; t[1].x += s; t[2].x += s; poly(dc, t, 3, c); break;
    case PB_FWD10: t[0] = (POINT){ cx + 1, cy - s }; t[1] = (POINT){ cx + 1, cy + s }; t[2] = (POINT){ cx + s + 1, cy }; poly(dc, t, 3, c); t[0].x -= s; t[1].x -= s; t[2].x -= s; poly(dc, t, 3, c); break;
    case PB_CLOSE: linec(dc, cx - s, cy - s, cx + s + 1, cy + s + 1, c, 2); linec(dc, cx - s, cy + s, cx + s + 1, cy - s - 1, c, 2); break;
    case PB_ALL: { RECT a = { cx - s, cy - s, cx + s, cy + s }; framer(dc, &a, c); linec(dc, cx - s + 2, cy, cx + s - 2, cy, c, 1); break; }
    case PB_ADDFONT: linec(dc, cx - s, cy, cx + s + 1, cy, c, 2); linec(dc, cx, cy - s, cx, cy + s + 1, c, 2); break;
    case PB_LOADBIG: t[0] = (POINT){ cx - s / 2, cy - s }; t[1] = (POINT){ cx - s / 2, cy + s }; t[2] = (POINT){ cx + s, cy }; poly(dc, t, 3, c); break;
    case PB_FITPAGE: { RECT a = { cx - s, cy - s - 1, cx + s, cy + s + 2 }; framer(dc, &a, c); linec(dc, cx - s + 2, cy - s + 2, cx + s - 2, cy - s + 2, c, 1); linec(dc, cx - s + 2, cy + 1, cx + s - 2, cy + 1, c, 1); break; }
    }
}
static const WCHAR *pv_btn_tip(int id) {
    switch (id) { case PB_PREV: return L"Previous page"; case PB_NEXT: return L"Next page"; case PB_ZOUT: return L"Zoom out"; case PB_ZIN: return L"Zoom in"; case PB_FIT: return L"Fit to width"; case PB_FITPAGE: return L"Fit whole page / image in the panel"; case PB_LOADBIG: return L"Load the preview anyway"; case PB_ROTL: return L"Rotate left"; case PB_ROTR: return L"Rotate right";
    case PB_ASSOC: return L"Choose the app that previews this file type"; case PB_FONT: return L"Document font"; case PB_FULL: return L"Full screen preview"; case PB_COPY: return L"Copy selected text (or whole page)"; case PB_SIZE: return L"Preview size: min / mid / large"; case PB_EXTRACT: return L"Extract archive"; case PB_OPENEXT: return L"Open with default app";
    case PB_PLAY: return L"Play / pause"; case PB_STOP: return L"Stop"; case PB_BACK10: return L"Back 10 s"; case PB_FWD10: return L"Forward 10 s"; case PB_CLOSE: return L"Close"; case PB_ALL: return L"Select all text"; } return L"";
}
static int vid_is_video(void);
/* ---- external player (auto-detected) ---- */
static int find_ext_player(WCHAR *out) {
    if (C.video_player[0] && path_exists(C.video_player)) { scpy(out, MAX_PATH, C.video_player); return 1; }
    static const WCHAR *cand[] = { L"%ProgramFiles%\\VideoLAN\\VLC\\vlc.exe", L"%ProgramFiles(x86)%\\VideoLAN\\VLC\\vlc.exe", L"%ProgramW6432%\\VideoLAN\\VLC\\vlc.exe", L"%ProgramFiles%\\mpv\\mpv.exe", L"%ProgramFiles%\\MPC-HC\\mpc-hc64.exe", L"%ProgramFiles(x86)%\\MPC-HC\\mpc-hc.exe",
        L"%ProgramFiles%\\SMPlayer\\smplayer.exe", L"%ProgramFiles%\\Windows Media Player\\wmplayer.exe", L"%ProgramFiles(x86)%\\Windows Media Player\\wmplayer.exe", L"C:\\Program Files\\VideoLAN\\VLC\\vlc.exe", L"C:\\Program Files (x86)\\VideoLAN\\VLC\\vlc.exe", NULL };
    for (int i = 0; cand[i]; i++) { WCHAR b[MAX_PATH]; ExpandEnvironmentStringsW(cand[i], b, MAX_PATH); if (b[0] != '%' && path_exists(b)) { scpy(out, MAX_PATH, b); return 1; } }
    WCHAR exe[MAX_PATH], dir[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH); parent_of(exe, dir); static const WCHAR *nm[] = { L"vlc.exe", L"mpv.exe", L"mpc-hc64.exe", L"mpc-hc.exe", L"ffplay.exe", L"smplayer.exe", NULL };
    for (int i = 0; nm[i]; i++) { WCHAR b[MAX_PATH]; path_join(b, MAX_PATH, dir, nm[i]); if (path_exists(b)) { scpy(out, MAX_PATH, b); return 1; } lstrcpyW(b, nm[i]); if (PathFindOnPathW(b, NULL)) { scpy(out, MAX_PATH, b); return 1; } } return 0;
}
static void play_external(const WCHAR *path) {
    WCHAR pl[MAX_PATH], dir[MAX_PATH]; parent_of(path, dir);
    if (find_ext_player(pl)) { WCHAR a[MAX_PATH + 4]; wfmt(a, MAX_PATH + 4, L"\"%ls\"", path); ShellExecuteW(S.hwnd, L"open", pl, a, dir[0] ? dir : NULL, SW_SHOWNORMAL); }
    else { HINSTANCE r = ShellExecuteW(S.hwnd, L"open", path, NULL, dir[0] ? dir : NULL, SW_SHOWNORMAL); if ((INT_PTR)r <= 32) toast(L"No video player found - install VLC/mpv or choose one in Settings > Preview"); }
}
static void pv_layout(PVC *c, RECT area, int full) {
    c->area = area; c->full = full; c->nb = 0; int pad = full ? px(14) : px(10), bs = px(full ? 34 : 28), gap = px(4);
    int hh = full ? px(44) : px(54); c->hdr = (RECT){ area.left + pad, area.top + px(8), area.right - pad - (full ? px(50) : 0), area.top + px(8) + hh };
    int tx = area.left + pad, ty = c->hdr.bottom + px(2); int maxx = area.right - pad - (full ? px(56) : 0);
    PV *v = &g_pv; int ids[20], n = 0;
    if (v->kind == PK_DOC || v->kind == PK_IMAGE) { if (v->npg > 1) { ids[n++] = PB_PREV; ids[n++] = PB_NEXT; } ids[n++] = PB_ZOUT; ids[n++] = PB_ZIN; ids[n++] = PB_FIT; ids[n++] = PB_FITPAGE; ids[n++] = PB_ROTL; ids[n++] = PB_ROTR; if (v->kind == PK_DOC) { ids[n++] = PB_FONT; ids[n++] = PB_COPY; } }
    else if (v->kind == PK_TEXT || v->kind == PK_ARCHIVE) { ids[n++] = PB_ZOUT; ids[n++] = PB_ZIN; ids[n++] = PB_FIT; ids[n++] = PB_FITPAGE; ids[n++] = PB_FONT; ids[n++] = PB_COPY; if (v->kind == PK_ARCHIVE) ids[n++] = PB_EXTRACT; }
    else if (v->kind == PK_MEDIA) { ids[n++] = PB_OPENEXT; }
    else if (v->kind == PK_ERROR) { if (v->big) ids[n++] = PB_LOADBIG; ids[n++] = PB_OPENEXT; }
    else if (v->kind == PK_APP) { ids[n++] = PB_OPENEXT; }
    if (v->kind != PK_NONE && v->kind != PK_INFO && !full) ids[n++] = PB_SIZE; if (v->kind != PK_NONE && !full && (v->kind == PK_INFO)) { n = 0; if (v->big) ids[n++] = PB_LOADBIG; }
    if (!full && v->kind >= PK_TEXT && v->kind != PK_LOADING && v->kind != PK_ERROR && v->kind != PK_APP) ids[n++] = PB_FULL;
    if (!full && v->kind != PK_NONE && v->kind != PK_LOADING && S.prev.path[0] && !S.prev.dir) ids[n++] = PB_ASSOC;
    int x = tx, y = ty, rows = 1;
    int pgw = (v->npg > 1 && (v->kind == PK_DOC || v->kind == PK_IMAGE)) ? px(64) : 0;
    for (int i = 0; i < n; i++) {
        int w = bs; if (ids[i] == PB_NEXT) w = bs; if (x + w > maxx && x > tx) { x = tx; y += bs + gap; rows++; }
        PBtn *b = &c->b[c->nb++]; b->id = ids[i]; b->r = (RECT){ x, y, x + w, y + bs }; b->en = 1; b->on = 0; x += w + gap;
        if (ids[i] == PB_PREV && pgw) { c->pgtxt = (RECT){ x, y, x + pgw, y + bs }; x += pgw + gap; }
        if (c->nb >= 18) break;
    }
    c->tb = (RECT){ tx, ty, maxx, n ? y + bs : ty };
    int top = c->tb.bottom + (n ? px(6) : px(4)); int bot = area.bottom - pad; c->mc = (RECT){ 0, 0, 0, 0 };
    if (v->kind == PK_MEDIA) { int mh = px(full ? 84 : 76); c->mc = (RECT){ area.left + pad, bot - mh, area.right - pad, bot }; bot -= mh + px(6); }
    c->body = (RECT){ area.left + pad, top, area.right - pad, bot }; if (c->body.bottom < c->body.top + 20) c->body.bottom = c->body.top + 20;
    int sbw = px(12); int w, h; pv_dims(c, &w, &h); int m = px(10); int vw = c->body.right - c->body.left, vh = c->body.bottom - c->body.top;
    int needv = h + 2 * m > vh, needh = w + 2 * m > vw - (needv ? sbw : 0); if (needh) needv = h + 2 * m > vh - sbw;
    c->view = c->body; if (needv) c->view.right -= sbw; if (needh) c->view.bottom -= sbw;
    c->vsb = needv ? (RECT){ c->view.right, c->view.top, c->body.right, c->view.bottom } : (RECT){ 0, 0, 0, 0 }; c->hsb = needh ? (RECT){ c->view.left, c->view.bottom, c->view.right, c->body.bottom } : (RECT){ 0, 0, 0, 0 };
    c->closeb = full ? (RECT){ area.right - px(54), area.top + px(8), area.right - px(10), area.top + px(8) + px(40) } : (RECT){ 0, 0, 0, 0 };
    if (c->fit_pending && v->npg && (v->kind == PK_DOC || v->kind == PK_IMAGE)) { c->fit_pending = 0; pv_fit(c); }
    pv_clamp(c);
}
/* ---- media (MCI via winmm, loaded dynamically) ---- */
static struct { int open, playing, video; HWND host; WCHAR path[MAX_PATH]; int len; DWORD pos; int err; WCHAR errmsg[160]; DWORD prime; RECT last; int norender; int eng /* 0 none, 1 MCI window, 2 frames (Media Foundation) */; WCHAR mfmsg[200]; } g_vid;
static DWORD (WINAPI *p_mci)(LPCWSTR, LPWSTR, UINT, HWND); static BOOL (WINAPI *p_mcierr)(DWORD, LPWSTR, UINT);
static int mci_init(void) {
    if (p_mci) return 1; HMODULE m = LoadLibraryW(L"winmm.dll"); if (!m) return 0; *(FARPROC *)&p_mci = GetProcAddress(m, "mciSendStringW"); *(FARPROC *)&p_mcierr = GetProcAddress(m, "mciGetErrorStringW"); return p_mci != NULL;
}
static int mci_cmd(const WCHAR *cmd, WCHAR *ret, int rc) {
    if (!mci_init()) return -1; DWORD e = p_mci(cmd, ret, ret ? rc : 0, NULL); if (e && p_mcierr) { p_mcierr(e, g_vid.errmsg, 160); } return (int)e;
}
static int vid_is_video(void) { return g_vid.video; }
static LRESULT CALLBACK vidhost_proc(HWND h, UINT m, WPARAM w, LPARAM l) { if (m == WM_ERASEBKGND) { RECT r; GetClientRect(h, &r); FillRect((HDC)w, &r, (HBRUSH)GetStockObject(BLACK_BRUSH)); return 1; } if (m == WM_LBUTTONDOWN) { PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(PB_PLAY + 5000, 0), 0); return 0; } return DefWindowProcW(h, m, w, l); }
static void vid_close(void) {
    if (g_vid.eng == 2) { mfv_close(); g_vid.eng = 0; g_vid.open = 0; g_vid.playing = 0; KillTimer(S.hwnd, TIMER_VID); return; }
    if (g_vid.open) { mci_cmd(L"stop fmvid", NULL, 0); mci_cmd(L"close fmvid", NULL, 0); g_vid.open = 0; } g_vid.playing = 0;
    if (g_vid.host) { DestroyWindow(g_vid.host); g_vid.host = NULL; } KillTimer(S.hwnd, TIMER_VID);
}
static void vid_place(const RECT *r) { if (g_vid.host && g_vid.open) { if (EqualRect(&g_vid.last, r)) return; g_vid.last = *r; MoveWindow(g_vid.host, r->left, r->top, r->right - r->left, r->bottom - r->top, TRUE); WCHAR c[120]; wfmt(c, 120, L"put fmvid destination at 0 0 %d %d", r->right - r->left, r->bottom - r->top); if (g_vid.video) mci_cmd(c, NULL, 0); } }
static int vid_open_mci(const WCHAR *path, HWND parent, const RECT *area, int is_video) {
    static int reg; if (!reg) { reg = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = vidhost_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"WinShellFM.VidHost"; wc.hCursor = LoadCursorW(NULL, IDC_ARROW); RegisterClassExW(&wc); }
    vid_close(); g_vid.err = 0; g_vid.norender = 0; g_vid.errmsg[0] = 0; g_vid.video = is_video; scpy(g_vid.path, MAX_PATH, path);
    if (is_video) g_vid.host = CreateWindowExW(0, L"WinShellFM.VidHost", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, area->left, area->top, area->right - area->left, area->bottom - area->top, parent, NULL, GetModuleHandleW(NULL), NULL);
    WCHAR cmd[MAX_PATH + 120];
    if (is_video) wfmt(cmd, MAX_PATH + 120, L"open \"%ls\" type mpegvideo alias fmvid style child parent %lu", path, (unsigned long)(ULONG_PTR)g_vid.host);
    else wfmt(cmd, MAX_PATH + 120, L"open \"%ls\" alias fmvid", path);
    int e = mci_cmd(cmd, NULL, 0);
    if (e && is_video) { wfmt(cmd, MAX_PATH + 120, L"open \"%ls\" alias fmvid style child parent %lu", path, (unsigned long)(ULONG_PTR)g_vid.host); e = mci_cmd(cmd, NULL, 0); }
    if (e && is_video) { wfmt(cmd, MAX_PATH + 120, L"open \"%ls\" type avivideo alias fmvid style child parent %lu", path, (unsigned long)(ULONG_PTR)g_vid.host); e = mci_cmd(cmd, NULL, 0); }
    if (e && is_video) { wfmt(cmd, MAX_PATH + 120, L"open \"%ls\" type mpegvideo alias fmvid", path); e = mci_cmd(cmd, NULL, 0); }
    if (e) { g_vid.err = e; if (g_vid.host) { DestroyWindow(g_vid.host); g_vid.host = NULL; } return 0; }
    g_vid.open = 1; mci_cmd(L"set fmvid time format milliseconds", NULL, 0); WCHAR r[40] = L""; if (!mci_cmd(L"status fmvid length", r, 40)) g_vid.len = _wtoi(r);
    if (is_video) { vid_place(area); mci_cmd(L"window fmvid state show", NULL, 0); mci_cmd(L"setaudio fmvid off", NULL, 0); mci_cmd(L"play fmvid", NULL, 0); g_vid.prime = GetTickCount(); if (!g_vid.prime) g_vid.prime = 1; }   /* play muted for a moment so the first frame is drawn (no black box) */
    SetTimer(S.hwnd, TIMER_VID, is_video ? 120 : 400, NULL); return 1;
}
static int vid_open(const WCHAR *path, HWND parent, const RECT *area, int is_video) {
    vid_close(); g_vid.mfmsg[0] = 0;
    if (is_video && C.video_engine != 2 && mfv_avail() && mfv_open(path, parent)) {   /* own picture: decoded frames painted by the app (no renderer window that can stay black) */
        g_vid.eng = 2; g_vid.open = 1; g_vid.video = 1; g_vid.playing = 0; g_vid.err = 0; g_vid.norender = 0; g_vid.errmsg[0] = 0; g_vid.len = 0; g_vid.pos = 0; g_vid.prime = 0; scpy(g_vid.path, MAX_PATH, path); SetTimer(S.hwnd, TIMER_VID, 250, NULL); return 1; }
    return vid_open_mci(path, parent, area, is_video);
}
static void vid_poll(void) {
    if (!g_vid.open) return;
    if (g_vid.eng == 2) {
        MFV *v = g_mfv; if (!v) return;
        if (v->state == 2) {   /* the frame engine could not decode this file */
            WCHAR path[MAX_PATH]; scpy(path, MAX_PATH, g_vid.path); HWND par = v->notify; scpy(g_vid.mfmsg, 200, v->err); WCHAR keep[200]; scpy(keep, 200, v->err); mfv_close(); g_vid.eng = 0; g_vid.open = 0;
            if (C.video_engine == 1) { g_vid.err = 1; scpy(g_vid.errmsg, 160, keep); return; }
            RECT a = { 0, 0, 16, 16 }; vid_open_mci(path, par, &a, 1); scpy(g_vid.mfmsg, 200, keep); return; }   /* Auto: try the old window engine */
        g_vid.len = (int)(v->len100 / 10000); g_vid.pos = (DWORD)(v->pos100 / 10000); g_vid.playing = !v->paused && !v->ended && v->state == 1; return;
    }
    if (g_vid.prime && GetTickCount() - g_vid.prime > 450) {
        DWORD el = GetTickCount() - g_vid.prime; WCHAR q[40] = L""; int p0 = 0; if (!mci_cmd(L"status fmvid position", q, 40)) p0 = _wtoi(q);
        if (p0 <= 0 && el < 2600) { /* decoder still starting: wait a bit more */ }
        else {
            g_vid.prime = 0; mci_cmd(L"pause fmvid", NULL, 0);   /* stay on the frame that is showing - seeking here would blank the picture */
            mci_cmd(L"setaudio fmvid on", NULL, 0); mci_cmd(L"window fmvid state show", NULL, 0); mci_cmd(L"update fmvid", NULL, 0);
            if (p0 <= 0) { g_vid.norender = 1; if (g_vid.host) { DestroyWindow(g_vid.host); g_vid.host = NULL; } mci_cmd(L"seek fmvid to start", NULL, 0); }   /* nothing decoded: show a card instead of a black box */
            SetTimer(S.hwnd, TIMER_VID, 400, NULL);
        }
    }
    WCHAR r[40] = L""; if (!mci_cmd(L"status fmvid position", r, 40)) g_vid.pos = (DWORD)_wtoi(r);
    r[0] = 0; if (!mci_cmd(L"status fmvid mode", r, 40)) g_vid.playing = !wcscmp(r, L"playing");
}
static void vid_toggle(void) {
    if (!g_vid.open) return;
    if (g_vid.eng == 2) { MFV *v = g_mfv; if (!v || v->state != 1) return; if (v->ended) { mfv_seek_ms(0); v->paused = 0; } else v->paused = !v->paused; vid_poll(); return; } if (g_vid.prime) { g_vid.prime = 0; mci_cmd(L"setaudio fmvid on", NULL, 0); mci_cmd(L"seek fmvid to start", NULL, 0); mci_cmd(L"play fmvid", NULL, 0); vid_poll(); return; } vid_poll();
    if (g_vid.playing) mci_cmd(L"pause fmvid", NULL, 0); else { if (g_vid.len && g_vid.pos + 200 >= (DWORD)g_vid.len) mci_cmd(L"seek fmvid to start", NULL, 0); mci_cmd(L"play fmvid", NULL, 0); }
    vid_poll();
}
static void vid_seek(int ms) { if (!g_vid.open) return; if (g_vid.eng == 2) { mfv_seek_ms(ms); g_vid.pos = (DWORD)(ms < 0 ? 0 : ms); return; } if (ms < 0) ms = 0; if (g_vid.len && ms > g_vid.len) ms = g_vid.len; WCHAR c[80]; int was = g_vid.playing; wfmt(c, 80, L"seek fmvid to %d", ms); mci_cmd(c, NULL, 0); if (was) mci_cmd(L"play fmvid", NULL, 0); vid_poll(); }
static void vid_stop(void) { if (!g_vid.open) return; if (g_vid.eng == 2) { if (g_mfv) { g_mfv->paused = 1; mfv_seek_ms(0); } g_vid.pos = 0; g_vid.playing = 0; return; } mci_cmd(L"stop fmvid", NULL, 0); mci_cmd(L"seek fmvid to start", NULL, 0); vid_poll(); }

/* ---- drawing ---- */
static int pv_sel_order(int *r0, int *c0, int *r1, int *c1) {
    PV *v = &g_pv; if (!v->havesel) return 0; *r0 = v->a_run; *c0 = v->a_ch; *r1 = v->b_run; *c1 = v->b_ch;
    if (*r0 > *r1 || (*r0 == *r1 && *c0 > *c1)) { int t = *r0; *r0 = *r1; *r1 = t; t = *c0; *c0 = *c1; *c1 = t; } return 1;
}
static HBITMAP g_rotcache; static int g_rc_page = -1, g_rc_rot = -1, g_rc_w, g_rc_h; static HBITMAP g_rc_src;
static void pv_draw_page(HDC dc, PVC *c, PPage *p, int ox, int oy, const RECT *clip) {
    const Pal *pl = &S.pal; int z = c->zoom; int pw = p->w * z / 100, ph = p->h * z / 100;
    COLORREF paper = p->bg ? RGBH(p->bg) : pl->bg; RECT pr = { ox, oy, ox + pw, oy + ph };
    if (p->bg) { RECT sh = pr; sh.left += 3; sh.top += 3; sh.right += 3; sh.bottom += 3; fillr(dc, &sh, mixc(pl->bg, RGB(0, 0, 0), 0.25)); }
    fillr(dc, &pr, paper); if (p->bg) framer(dc, &pr, mixc(paper, RGB(0, 0, 0), 0.3));
    int r0, c0, r1, c1, hs = pv_sel_order(&r0, &c0, &r1, &c1); (void)hs;
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < p->n; i++) {
        PRun *r = &p->r[i]; int x = ox + r->x * z / 100, y = oy + r->y * z / 100, w = r->w * z / 100, h = r->h * z / 100; if (r->kind != 0 && w < 1) w = 1; if (h < 1) h = 1;
        if (x > clip->right || x + w < clip->left - 4 || y > clip->bottom || y + h < clip->top) continue;
        COLORREF col = r->col == 0xFFFFFFFF ? pl->text : r->col == 0xFFFFFFFE ? pl->dim : RGBH(r->col);
        if (r->kind == 3) {
            if (r->bm) { HDC m = CreateCompatibleDC(dc); HGDIOBJ ob = SelectObject(m, r->bm); int om = SetStretchBltMode(dc, HALFTONE); SetBrushOrgEx(dc, 0, 0, NULL); StretchBlt(dc, x, y, w, h, m, 0, 0, r->bw, r->bh, SRCCOPY); SetStretchBltMode(dc, om); SelectObject(m, ob); DeleteDC(m); }
            else { RECT q = { x, y, x + w, y + h }; framer(dc, &q, RGB(160, 160, 160)); }
            continue; }
        if (r->kind == 6) {
            int lw = r->lw * z / 100; if (lw < 1) lw = 1; HBRUSH br = r->hf ? CreateSolidBrush(RGBH(r->col)) : (HBRUSH)GetStockObject(NULL_BRUSH); HPEN pen = r->hl ? CreatePen(PS_SOLID, lw, RGBH(r->col2)) : (HPEN)GetStockObject(NULL_PEN);
            HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen); POINT pt[4];
            switch (r->geom) {
            case 1: Ellipse(dc, x, y, x + w + 1, y + h + 1); break;
            case 2: { int rr = (w < h ? w : h) / 5; RoundRect(dc, x, y, x + w + 1, y + h + 1, rr, rr); break; }
            case 3: pt[0].x = x + w / 2; pt[0].y = y; pt[1].x = x + w; pt[1].y = y + h; pt[2].x = x; pt[2].y = y + h; Polygon(dc, pt, 3); break;
            case 5: pt[0].x = x + w / 2; pt[0].y = y; pt[1].x = x + w; pt[1].y = y + h / 2; pt[2].x = x + w / 2; pt[2].y = y + h; pt[3].x = x; pt[3].y = y + h / 2; Polygon(dc, pt, 4); break;
            case 4: MoveToEx(dc, x, y, NULL); LineTo(dc, x + w, y + h); break;
            default: Rectangle(dc, x, y, x + w + 1, y + h + 1); break; }
            SelectObject(dc, ob); SelectObject(dc, op); if (r->hf) DeleteObject(br); if (r->hl) DeleteObject(pen); continue; }
        if (r->kind == 1) { fill4(dc, x, y, x + w, y + h, col); continue; }
        if (r->kind == 2) { RECT q = { x, y, x + w, y + h }; framer(dc, &q, col); continue; }
        HFONT f = pv_font(r->fh * z / 100, r->bold, r->mono); HGDIOBJ of = SelectObject(dc, f);
        if (g_pv.havesel && g_pc_panel.rot == 0 && c->rot == 0 && i >= r0 && i <= r1) {
            int a = i == r0 ? c0 : 0, b = i == r1 ? c1 : r->len; if (a > r->len) a = r->len; if (b > r->len) b = r->len; if (b > a || (i > r0 && i < r1)) {
                SIZE za, zb; GetTextExtentPoint32W(dc, r->t, a, &za); GetTextExtentPoint32W(dc, r->t, b, &zb); RECT hl = { x + za.cx, y, x + zb.cx + (b == r->len && i < r1 ? px(4) : 0), y + h }; fillr(dc, &hl, pl->sel); } }
        SetTextColor(dc, col); RECT cr = { x, y, x + w + px(6), y + h + 2 }; ExtTextOutW(dc, x, y + (h - r->fh * z / 100) / 2 > y ? y : y, ETO_CLIPPED, &cr, r->t, r->len, NULL); SelectObject(dc, of);
    }
}
static void pv_scrollbar(HDC dc, const RECT *sb, int vert, int pos, int content, int view) {
    const Pal *p = &S.pal; if (sb->right <= sb->left || sb->bottom <= sb->top) return; fillr(dc, sb, p->sb_track);
    int len = vert ? sb->bottom - sb->top : sb->right - sb->left, tl = (int)((double)len * view / content); if (tl < px(24)) tl = px(24); int rng = len - tl, mx = content - view; int tp = mx > 0 ? (int)((double)pos / mx * rng) : 0;
    RECT t = vert ? (RECT){ sb->left + 2, sb->top + tp, sb->right - 2, sb->top + tp + tl } : (RECT){ sb->left + tp, sb->top + 2, sb->left + tp + tl, sb->bottom - 2 }; rrect(dc, &t, p->sb_thumb, p->sb_thumb, 3, 0);
}
static void pv_media_card(HDC dc, const RECT *body, int video, const WCHAR *msg) {   /* icon tile for music (and for video that cannot show a picture) */
    const Pal *p = &S.pal; int bw = body->right - body->left, bh = body->bottom - body->top; int s = (bw < bh ? bw : bh) * 55 / 100; if (s > px(150)) s = px(150); if (s < px(48)) s = px(48);
    int cx = (body->left + body->right) / 2, top = body->top + (bh - s - px(64)) / 2; if (top < body->top + px(6)) top = body->top + px(6);
    RECT t = { cx - s / 2, top, cx + s / 2, top + s }; COLORREF c1 = video ? RGB(142, 91, 216) : RGB(233, 30, 140), c2 = shadec(c1, 0.62), w = RGB(255, 255, 255);
    grad_round(dc, &t, c1, c2, s / 6);
    if (video) { POINT tri[3] = { { t.left + s * 38 / 100, t.top + s * 28 / 100 }, { t.left + s * 38 / 100, t.top + s * 72 / 100 }, { t.left + s * 74 / 100, t.top + s / 2 } }; poly(dc, tri, 3, w); }
    else {   /* eighth-note pair */
        int hw = s * 19 / 100, hh = s * 14 / 100, sw = s * 5 / 100; if (sw < 2) sw = 2;
        RECT h1 = { t.left + s * 22 / 100, t.top + s * 60 / 100, t.left + s * 22 / 100 + hw, t.top + s * 60 / 100 + hh }, h2 = { t.left + s * 55 / 100, t.top + s * 52 / 100, t.left + s * 55 / 100 + hw, t.top + s * 52 / 100 + hh };
        ellipsec(dc, &h1, w, w, 1); ellipsec(dc, &h2, w, w, 1);
        int y1 = t.top + s * 27 / 100, y2 = t.top + s * 19 / 100, bt = s * 9 / 100; fill4(dc, h1.right - sw, y1, h1.right, h1.top + hh / 2, w); fill4(dc, h2.right - sw, y2, h2.right, h2.top + hh / 2, w);
        POINT beam[4] = { { h1.right - sw, y1 }, { h2.right, y2 }, { h2.right, y2 + bt }, { h1.right - sw, y1 + bt } }; poly(dc, beam, 4, w);
    }
    RECT q = { body->left + px(10), t.bottom + px(10), body->right - px(10), t.bottom + px(32) }; HGDIOBJ of = SelectObject(dc, S.font);
    textr(dc, base_name(g_vid.path), &q, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS, p->text);
    RECT q2 = { q.left, q.bottom, q.right, q.bottom + px(40) }; WCHAR sub[300]; if (msg && msg[0]) scpy(sub, 300, msg); else if (g_vid.len > 0) wfmt(sub, 300, L"%ls  %d:%02d", video ? L"Video" : L"Audio", g_vid.len / 60000, (g_vid.len / 1000) % 60); else scpy(sub, 300, video ? L"Video" : L"Audio");
    textr(dc, sub, &q2, DT_CENTER | DT_WORDBREAK, p->dim); SelectObject(dc, of);
}
static void vid_draw_controls(HDC dc, PVC *c) {
    const Pal *p = &S.pal; RECT m = c->mc; if (m.right <= m.left) return; int bs = px(c->full ? 34 : 30), gap = px(4);
    int ids[5] = { PB_PLAY, PB_STOP, PB_BACK10, PB_FWD10, PB_OPENEXT }, x = m.left, y = m.bottom - bs;
    for (int i = 0; i < 5; i++) { RECT b = { x, y, x + bs, y + bs }; int hot = in_rect(&b, g_mx, g_my) && !c->full; rrect(dc, &b, hot ? p->hover : p->btn, p->btn_border, 4, 1);
        if (ids[i] == PB_PLAY && g_vid.playing) { RECT a = { b.left + bs / 3 - 1, b.top + bs / 4, b.left + bs / 3 + 3, b.bottom - bs / 4 }, a2 = { b.right - bs / 3 - 3, b.top + bs / 4, b.right - bs / 3 + 1, b.bottom - bs / 4 }; fillr(dc, &a, p->text); fillr(dc, &a2, p->text); } else pv_glyph(dc, ids[i], &b, p->text);
        x += bs + gap; }
    WCHAR t[60]; int cur = (int)g_vid.pos / 1000, tot = g_vid.len / 1000; wfmt(t, 60, L"%d:%02d / %d:%02d", cur / 60, cur % 60, tot / 60, tot % 60); RECT tr = { x + px(6), y, m.right, m.bottom }; SelectObject(dc, S.font_small); textr(dc, t, &tr, TL, p->dim);
    c->seek = (RECT){ m.left, m.top + px(6), m.right, m.top + px(22) }; RECT tk = { c->seek.left, c->seek.top + px(5), c->seek.right, c->seek.top + px(11) }; rrect(dc, &tk, p->sb_track, p->border, 3, 1);
    if (g_vid.len > 0) { int w = (int)((double)(tk.right - tk.left) * g_vid.pos / g_vid.len); RECT f = { tk.left, tk.top, tk.left + w, tk.bottom }; rrect(dc, &f, p->accent, p->accent, 3, 0); RECT kn = { tk.left + w - px(6), c->seek.top + px(1), tk.left + w + px(6), c->seek.bottom - px(1) }; ellipsec(dc, &kn, p->accent, p->accent, 1); }
    SelectObject(dc, S.font);
}
static void pv_pick_icon(HDC dc, const RECT *body);
static void pv_paint(HDC dc, PVC *c, const WCHAR *name, const WCHAR *meta) {
    const Pal *p = &S.pal; PV *v = &g_pv; SelectObject(dc, S.font); SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, S.font_big); RECT nr = c->hdr; nr.bottom = nr.top + px(c->full ? 24 : 22); textr(dc, name, &nr, TL, p->text);
    SelectObject(dc, S.font_small); RECT mr = c->hdr; mr.top = nr.bottom; textr(dc, meta, &mr, DT_WORDBREAK | DT_END_ELLIPSIS, p->dim); SelectObject(dc, S.font);
    for (int i = 0; i < c->nb; i++) { PBtn *b = &c->b[i]; int hot = in_rect(&b->r, g_mx, g_my) && !c->full; rrect(dc, &b->r, hot ? p->hover : p->btn, p->btn_border, 4, 1); pv_glyph(dc, b->id, &b->r, b->en ? p->text : p->dim); }
    if (c->pgtxt.right > c->pgtxt.left) { WCHAR t[40]; wfmt(t, 40, L"%d / %d", v->cur + 1, v->npg); textr(dc, t, &c->pgtxt, TC, p->text); }
    if (c->full) { int hot = in_rect(&c->closeb, g_fmx, g_fmy); rrect(dc, &c->closeb, hot ? RGB(200, 40, 40) : p->btn, p->btn_border, 6, 1); pv_glyph(dc, PB_CLOSE, &c->closeb, hot ? RGB(255, 255, 255) : p->text); }
    RECT body = c->body; fillr(dc, &body, mixc(p->bg, p->dark ? RGB(0, 0, 0) : RGB(128, 128, 128), p->dark ? 0.25 : 0.12));
    if (v->kind == PK_LOADING) { textr(dc, L"Loading preview...", &body, TC, p->dim); return; }
    if (v->kind == PK_APP) { if (!c->full) g_pa_body = body; if (!g_pa.win) { WCHAR t[300]; wfmt(t, 300, L"Opening %ls ...", base_name(g_pa.pending ? g_pa.exe : g_pa.exe)); textr(dc, t, &body, TC, p->dim); } return; }
    if (v->kind == PK_ERROR) { RECT q = body; q.left += px(10); q.right -= px(10); q.top += px(14); textr(dc, v->err, &q, DT_WORDBREAK | DT_CENTER, p->dim); }
    else if (v->kind == PK_INFO || v->kind == PK_NONE) { pv_pick_icon(dc, &body); }
    else if (v->kind == PK_MEDIA) {
        if (!g_vid.open) { RECT q = body; q.left += px(10); q.right -= px(10); q.top += px(14); WCHAR t[260]; wfmt(t, 260, L"%ls%ls%ls", g_vid.err ? (g_vid.errmsg[0] ? g_vid.errmsg : L"This media cannot be played here (codec missing?)") : L"Preview not started", g_vid.mfmsg[0] && g_vid.err ? L"\n" : L"", g_vid.err ? g_vid.mfmsg : L""); textr(dc, t, &q, DT_WORDBREAK | DT_CENTER, p->dim); }
        else if (!g_vid.video) pv_media_card(dc, &body, 0, NULL);
        else if (g_vid.eng == 2) {
            if (g_mfv && g_mfv->have) { RECT vr = body; mfv_paint(dc, &vr); g_vid_area = vr; g_vid_area_wnd = c->full ? g_fullwnd : S.hwnd; g_vid_painted = 1; }
            else textr(dc, L"Loading video...", &body, TC, p->dim); }
        else if (g_vid.norender) { WCHAR t[420]; wfmt(t, 420, L"Picture cannot be shown here.%ls%ls\nSound still works - or use Open for an external player.", g_vid.mfmsg[0] ? L"\n" : L"", g_vid.mfmsg); pv_media_card(dc, &body, 1, t); }
        vid_draw_controls(dc, c);
    } else if (v->npg) {
        PPage *pg = pv_page(); int w, h; pv_dims(c, &w, &h); int m = px(10); int vw = c->view.right - c->view.left, vh = c->view.bottom - c->view.top;
        int ox = c->view.left + (w + 2 * m < vw ? (vw - w) / 2 : m - c->sx), oy = c->view.top + (h + 2 * m < vh ? m : m - c->sy);
        HRGN rg = CreateRectRgn(c->view.left, c->view.top, c->view.right, c->view.bottom); SelectClipRgn(dc, rg); DeleteObject(rg);
        if (pg->img || c->rot) {
            HBITMAP src = pg->img; int sw = pg->iw, sh = pg->ih; HBITMAP tmp = NULL;
            if (!src) { /* render run page offscreen at zoom for rotation */
                int zw = pg->w * c->zoom / 100, zh = pg->h * c->zoom / 100; if ((double)zw * zh > 12e6) { zw = zw / 2; zh = zh / 2; }
                BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = zw; bi.bmiHeader.biHeight = -zh; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; void *bits;
                tmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0); HDC m2 = CreateCompatibleDC(dc); HGDIOBJ o2 = SelectObject(m2, tmp); PVC cc = *c; cc.zoom = zw * 100 / (pg->w ? pg->w : 1); RECT big = { 0, 0, zw, zh };
                SelectObject(m2, S.font); pv_draw_page(m2, &cc, pg, 0, 0, &big); SelectObject(m2, o2); DeleteDC(m2); src = tmp; sw = zw; sh = zh; }
            int rw = sw, rh = sh; HBITMAP rot = NULL; if (c->rot) { rot = pv_rotate_bmp(src, sw, sh, c->rot, &rw, &rh); } HBITMAP use = rot ? rot : src;
            HDC m3 = CreateCompatibleDC(dc); HGDIOBJ o3 = SelectObject(m3, use); SetStretchBltMode(dc, HALFTONE); SetBrushOrgEx(dc, 0, 0, NULL); StretchBlt(dc, ox, oy, w, h, m3, 0, 0, rw, rh, SRCCOPY); SelectObject(m3, o3); DeleteDC(m3);
            if (rot) DeleteObject(rot); if (tmp) DeleteObject(tmp);
        } else pv_draw_page(dc, c, pg, ox, oy, &c->view);
        SelectClipRgn(dc, NULL);
        pv_scrollbar(dc, &c->vsb, 1, c->sy, h + 2 * m, c->view.bottom - c->view.top); pv_scrollbar(dc, &c->hsb, 0, c->sx, w + 2 * m, c->view.right - c->view.left);
        WCHAR zt[20]; wfmt(zt, 20, L"%d%%", c->zoom); SelectObject(dc, S.font_small); RECT zr = { c->view.right - px(60) - (c->vsb.right ? 0 : 0), c->view.bottom - px(20), c->view.right - px(4), c->view.bottom - px(2) }; textr(dc, zt, &zr, TL | DT_RIGHT, p->dim); SelectObject(dc, S.font);
    }
}

/* ========================================================================== */
/* ARCHIVE OPERATIONS: file reader, extract, compress, external 7-Zip/WinRAR   */
/* ========================================================================== */
typedef struct { HANDLE h; } FRd;
static int frd_read(Rd *r, u64 off, void *buf, size_t n) {
    FRd *f = (FRd *)r->ctx; LARGE_INTEGER li; li.QuadPart = (LONGLONG)off; if (!SetFilePointerEx(f->h, li, NULL, FILE_BEGIN)) return -1;
    u8 *p = (u8 *)buf; while (n) { DWORD c = n > (1u << 24) ? (1u << 24) : (DWORD)n, got = 0; if (!ReadFile(f->h, p, c, &got, NULL) || !got) return -1; p += got; n -= got; } return 0;
}
static int frd_open(Rd *r, FRd *f, const WCHAR *path) {
    f->h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL); if (f->h == INVALID_HANDLE_VALUE) return -1;
    LARGE_INTEGER sz; GetFileSizeEx(f->h, &sz); r->read = frd_read; r->size = (u64)sz.QuadPart; r->ctx = f; return 0;
}
static u8 *read_whole(const WCHAR *path, size_t *n, size_t cap) {
    Rd r; FRd f; if (frd_open(&r, &f, path)) return NULL; if (r.size > cap) { CloseHandle(f.h); return NULL; }
    u8 *b = (u8 *)malloc((size_t)r.size + 1); if (!b) { CloseHandle(f.h); return NULL; } if (r.size && frd_read(&r, 0, b, (size_t)r.size)) { free(b); CloseHandle(f.h); return NULL; }
    CloseHandle(f.h); *n = (size_t)r.size; return b;
}
static int arc_kind_of(const WCHAR *p) {
    if (ext_in(p, L".zip.jar.apk.docx.xlsx.pptx.odt.epub.gs.wcb.fmb.")) return ARC_ZIP; if (ext_in(p, L".tar.")) return ARC_TAR; if (ext_in(p, L".tgz.")) return ARC_TGZ;
    int l = lstrlenW(p); if (l > 7 && !_wcsicmp(p + l - 7, L".tar.gz")) return ARC_TGZ; if (ext_in(p, L".gz.")) return ARC_GZ; if (ext_in(p, L".iso.")) return ARC_ISO;
    if (ext_in(p, L".7z.rar.bz2.xz.cab.lzh.arj.z.wim.")) return ARC_EXT; return ARC_NONE;
}
/* ---- external tools ---- */
static int find_tool(const WCHAR *const *names, WCHAR *out) {
    WCHAR exe[MAX_PATH], dir[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH); parent_of(exe, dir);
    static const WCHAR *pf[] = { L"Z:\\opt\\apps\\7zip", L"%ProgramFiles%\\7-Zip", L"%ProgramFiles(x86)%\\7-Zip", L"%ProgramW6432%\\7-Zip", L"%ProgramFiles%\\WinRAR", L"%ProgramFiles(x86)%\\WinRAR", L"%ProgramW6432%\\WinRAR", L"C:\\Program Files\\7-Zip", L"C:\\Program Files\\WinRAR", L"C:\\Program Files (x86)\\7-Zip", L"C:\\Program Files (x86)\\WinRAR", L"Z:\\opt\\7-Zip" };
    WCHAR rg[8][MAX_PATH]; int nrg = 0;     /* install folders recorded in the registry (32-bit and 64-bit views) */
    { static const WCHAR *keys[] = { L"SOFTWARE\\7-Zip", L"SOFTWARE\\7-Zip", L"SOFTWARE\\WinRAR", L"SOFTWARE\\WinRAR" }; static const WCHAR *vals[] = { L"Path", L"Path64", L"exe64", L"exe32" };
      for (int v = 0; v < 4; v++) for (int view = 0; view < 2 && nrg < 8; view++) { HKEY k; DWORD sam = KEY_READ | (view ? 0x0200 : 0x0100); /* WOW64_32KEY / WOW64_64KEY */ WCHAR val[MAX_PATH]; DWORD sz = sizeof val, ty = 0; val[0] = 0;
          if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, keys[v], 0, sam, &k) == ERROR_SUCCESS) { if (RegQueryValueExW(k, vals[v], NULL, &ty, (BYTE*)val, &sz) == ERROR_SUCCESS && ty == 1 && val[0]) { if (v >= 2) { WCHAR d[MAX_PATH]; parent_of(val, d); scpy(rg[nrg++], MAX_PATH, d[0] ? d : val); } else scpy(rg[nrg++], MAX_PATH, val); } RegCloseKey(k); } } }
    for (int i = 0; names[i]; i++) {
        path_join(out, MAX_PATH, dir, names[i]); if (path_exists(out)) return 1;
        for (int k = 0; k < nrg; k++) { path_join(out, MAX_PATH, rg[k], names[i]); if (path_exists(out)) return 1; }
        for (int k = 0; k < 12; k++) { WCHAR b[MAX_PATH]; ExpandEnvironmentStringsW(pf[k], b, MAX_PATH); path_join(out, MAX_PATH, b, names[i]); if (path_exists(out)) return 1; }
        WCHAR f[MAX_PATH]; lstrcpyW(f, names[i]); if (PathFindOnPathW(f, NULL)) { lstrcpyW(out, f); return 1; }
    } return 0;
}
static int tool_is_rar(const WCHAR *p) { const WCHAR *b = base_name(p); return StrStrIW(b, L"rar") != NULL && StrStrIW(b, L"7z") == NULL; }
/* 7zFM.exe (the 7-Zip File Manager, what Winlator ships in Z:\\opt\\apps\\7zip) cannot be driven from a command line: the command-line
   programs beside it are used instead (7z.exe, 7zip.exe, 7za.exe, 7zr.exe; 7zG.exe as the last resort, which has a progress window but no text output). */
static int sevenz_cli(const WCHAR *p, int gui_ok, WCHAR *out) {
    const WCHAR *b = base_name(p); if (!StrStrIW(b, L"7zFM") && !StrStrIW(b, L"7zG")) { scpy(out, MAX_PATH, p); return 1; }
    WCHAR d[MAX_PATH]; parent_of(p, d); static const WCHAR *n[] = { L"7z.exe", L"7zip.exe", L"7za.exe", L"7zr.exe", L"7zG.exe" };
    for (int i = 0; i < 5; i++) { if (i == 4 && !gui_ok) break; path_join(out, MAX_PATH, d, n[i]); if (path_exists(out)) return 1; } return 0;
}
static int find_7z_ex(WCHAR *o, int gui_ok) {   /* the exe chosen in Settings wins, then Z:\\opt\\apps\\7zip (Winlator), registry / Program Files (x86 and x64) / app folder / PATH */
    const WCHAR *u[2] = { C.tool_7z, C.tool_rar }; for (int i = 0; i < 2; i++) if (u[i][0] && path_exists(u[i]) && !tool_is_rar(u[i]) && sevenz_cli(u[i], gui_ok, o)) return 1;
    static const WCHAR *w[] = { L"Z:\\opt\\apps\\7zip\\7z.exe", L"Z:\\opt\\apps\\7zip\\7zip.exe", L"Z:\\opt\\apps\\7zip\\7za.exe", L"Z:\\opt\\apps\\7zip\\7zG.exe", L"Z:\\opt\\apps\\7zip\\7zFM.exe" };   /* Winlator: Z:\\opt\\apps\\7zip\\7zFM.exe */
    for (int i = 0; i < 5; i++) if (path_exists(w[i]) && sevenz_cli(w[i], gui_ok, o)) return 1;
    static const WCHAR *n[] = { L"7z.exe", L"7zip.exe", L"7za.exe", L"7zr.exe", L"7zG.exe", L"7zFM.exe", NULL }; WCHAR f[MAX_PATH];
    if (find_tool(n, f) && sevenz_cli(f, gui_ok, o)) return 1; return 0;
}
static int find_7z(WCHAR *o) { return find_7z_ex(o, 1); }
static int find_7z_con(WCHAR *o) { return find_7z_ex(o, 0); }   /* a console 7-Zip that prints (listing) */
static int find_7z_fm(WCHAR *o) {   /* the 7-Zip File Manager (7zFM.exe) for the ribbon button */
    if (C.tool_7z[0] && path_exists(C.tool_7z)) { WCHAR d[MAX_PATH], f[MAX_PATH]; parent_of(C.tool_7z, d); path_join(f, MAX_PATH, d, L"7zFM.exe"); if (path_exists(f)) { scpy(o, MAX_PATH, f); return 1; } }
    if (path_exists(L"Z:\\opt\\apps\\7zip\\7zFM.exe")) { scpy(o, MAX_PATH, L"Z:\\opt\\apps\\7zip\\7zFM.exe"); return 1; }
    static const WCHAR *n[] = { L"7zFM.exe", NULL }; return find_tool(n, o);
}
static int find_winrar_gui(WCHAR *o) {
    if (C.tool_rar[0] && path_exists(C.tool_rar) && StrStrIW(base_name(C.tool_rar), L"winrar")) { scpy(o, MAX_PATH, C.tool_rar); return 1; }
    static const WCHAR *n[] = { L"WinRAR.exe", NULL }; return find_tool(n, o);
}
static WCHAR g_app7p[MAX_PATH], g_apprp[MAX_PATH]; static int g_app7, g_appr; static DWORD g_appt;
static void app_probe(void) {   /* which archive apps are installed (cached for 15 s so the ribbon can ask every paint) */
    DWORD now = GetTickCount(); if (g_appt && now - g_appt < 15000) return; g_appt = now | 1;
    g_app7 = find_7z_fm(g_app7p) || find_7z_ex(g_app7p, 1); g_appr = find_winrar_gui(g_apprp);
}
static int find_rar(WCHAR *o) {
    const WCHAR *u[2] = { C.tool_rar, C.tool_7z }; for (int i = 0; i < 2; i++) if (u[i][0] && path_exists(u[i]) && tool_is_rar(u[i])) { scpy(o, MAX_PATH, u[i]); return 1; }
    static const WCHAR *n[] = { L"rar.exe", L"UnRAR.exe", L"WinRAR.exe", NULL }; return find_tool(n, o);
}
static int find_rar_console(WCHAR *o) {   /* rar.exe / UnRAR.exe can list; WinRAR.exe (GUI) cannot */
    const WCHAR *u[2] = { C.tool_rar, C.tool_7z }; for (int i = 0; i < 2; i++) if (u[i][0] && path_exists(u[i]) && tool_is_rar(u[i]) && !StrStrIW(base_name(u[i]), L"winrar")) { scpy(o, MAX_PATH, u[i]); return 1; }
    static const WCHAR *n[] = { L"UnRAR.exe", L"rar.exe", NULL }; return find_tool(n, o);
}
/* run a command line, capture stdout (up to cap bytes), returns exit code or -1 */
static int run_capture(WCHAR *cmdline, char **out, size_t *outn, DWORD timeout) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE }; HANDLE rd = NULL, wr = NULL; if (!CreatePipe(&rd, &wr, &sa, 0)) return -1; SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si; memset(&si, 0, sizeof si); si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE); si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof pi);
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(rd); CloseHandle(wr); return -1; }
    CloseHandle(wr); size_t cap = 65536, n = 0; char *b = (char *)malloc(cap); DWORD got; DWORD t0 = GetTickCount();
    while (ReadFile(rd, b + n, (DWORD)(cap - n - 1), &got, NULL) && got) { n += got; if (n + 4096 > cap) { if (cap > (64u << 20)) break; cap *= 2; b = (char *)realloc(b, cap); } if (GetTickCount() - t0 > timeout) break; }
    b[n] = 0; DWORD ec = 1; WaitForSingleObject(pi.hProcess, 2000); GetExitCodeProcess(pi.hProcess, &ec); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    if (out) *out = b; else free(b); if (outn) *outn = n; return (int)ec;
}
/* ---- listing through 7-Zip ---- */
static int ext_list_rar(const WCHAR *path, FArc *a) {
    WCHAR z[MAX_PATH]; if (!find_rar_console(z)) return -1; WCHAR cmd[MAX_PATH * 2 + 40]; wfmt(cmd, MAX_PATH * 2 + 40, L"\"%ls\" vt -c- \"%ls\"", z, path);
    char *o; size_t n; int ec = run_capture(cmd, &o, &n, 20000); if (ec < 0) return -1; memset(a, 0, sizeof *a); a->kind = ARC_EXT; int cap = 0; char *p = o; char name[1024] = ""; u64 size = 0; int isdir = 0, have = 0;
    while (*p) { char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p) : strlen(p); char line[1100]; if (l > 1090) l = 1090; memcpy(line, p, l); line[l] = 0; if (l && line[l - 1] == '\r') line[--l] = 0; const char *s = line; while (*s == ' ') s++;
        if (!strncmp(s, "Name: ", 6)) { if (have) { AEnt *x = arc_push(a, &cap, name, strlen(name)); x->size = size; x->isdir = isdir; } snprintf(name, sizeof name, "%s", s + 6); for (char *c = name; *c; c++) if (*c == '\\') *c = '/'; size = 0; isdir = 0; have = 1; }
        else if (!strncmp(s, "Type: ", 6)) isdir = !strncmp(s + 6, "Directory", 9); else if (!strncmp(s, "Size: ", 6)) size = strtoull(s + 6, NULL, 10);
        if (!e) break; p = e + 1; }
    if (have) { AEnt *x = arc_push(a, &cap, name, strlen(name)); x->size = size; x->isdir = isdir; } free(o); return have ? 0 : -1;
}
static int ext_list(const WCHAR *path, FArc *a) {
    WCHAR z[MAX_PATH]; if (!find_7z_con(z)) return ext_list_rar(path, a); WCHAR cmd[MAX_PATH * 2 + 40]; wfmt(cmd, MAX_PATH * 2 + 40, L"\"%ls\" l -slt -ba -sccUTF-8 \"%ls\"", z, path);
    char *o; size_t n; int ec = run_capture(cmd, &o, &n, 20000); if (ec < 0) return -1; memset(a, 0, sizeof *a); a->kind = ARC_EXT; int cap = 0; char *p = o; char name[1024] = ""; u64 size = 0; int isdir = 0, have = 0;
    while (*p) { char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p) : strlen(p); char line[1100]; if (l > 1090) l = 1090; memcpy(line, p, l); line[l] = 0; if (l && line[l - 1] == '\r') line[--l] = 0;
        if (!strncmp(line, "Path = ", 7)) { if (have) { AEnt *x = arc_push(a, &cap, name, strlen(name)); x->size = size; x->isdir = isdir; } snprintf(name, sizeof name, "%s", line + 7); size = 0; isdir = 0; have = 1; }
        else if (!strncmp(line, "Size = ", 7)) size = strtoull(line + 7, NULL, 10); else if (!strncmp(line, "Folder = +", 10)) isdir = 1;
        if (!e) break; p = e + 1; }
    if (have) { AEnt *x = arc_push(a, &cap, name, strlen(name)); x->size = size; x->isdir = isdir; } free(o); return 0;
}
/* ---- extraction ---- */
typedef struct { WCHAR src[MAX_PATH], dest[MAX_PATH]; HWND hwnd; int mode; char *sel; int nsel; SL names; WCHAR open_after[MAX_PATH]; } ExJob;
typedef struct { WCHAR out[MAX_PATH], fmt[8]; SL srcs; HWND hwnd; } CoJob;
static int ensure_dirs(WCHAR *path) {   /* creates all parents of a file path (or the dir itself if trailing '\\') */
    for (WCHAR *p = path + 3; *p; p++) if (*p == '\\') { *p = 0; CreateDirectoryW(path, NULL); *p = '\\'; } return 1;
}
static int safe_rel(const char *n) { if (!n[0] || n[0] == '/' || (n[1] == ':')) return 0; for (const char *p = n; *p; p++) if (p[0] == '.' && p[1] == '.' && (p == n || p[-1] == '/') && (p[2] == '/' || !p[2])) return 0; return 1; }
static int write_file_w(const WCHAR *p, const u8 *d, size_t n) {
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) return -1;
    while (n) { DWORD c = n > (1u << 24) ? (1u << 24) : (DWORD)n, w = 0; if (!WriteFile(h, d, c, &w, NULL) || !w) { CloseHandle(h); return -1; } d += w; n -= w; } CloseHandle(h); return 0;
}
/* extraction state (g_ex_mode: 0 ask, 1 replace, 2 skip, 3 rename; g_ex_* ...) is kept per thread - see TCtx in p1.c */
/* resolves the target of an archive entry (and the replace / skip / rename question).
   returns 0 = failed or cancelled, 1 = write the file to `full`, 2 = folder created, 3 = skipped */
static int ex_target(const WCHAR *dest, const char *name, int isdir, u64 size, WCHAR *full) {
    if (!safe_rel(name)) return 0; int w = MultiByteToWideChar(CP_UTF8, 0, name, -1, NULL, 0); WCHAR *rel = (WCHAR *)malloc((w + 2) * sizeof(WCHAR)); MultiByteToWideChar(CP_UTF8, 0, name, -1, rel, w);
    for (WCHAR *c = rel; *c; c++) if (*c == '/') *c = '\\'; path_join(full, MAX_PATH, dest, rel); free(rel);
    if (isdir) { WCHAR t[MAX_PATH + 8]; wfmt(t, MAX_PATH + 8, L"%ls\\", full); ensure_dirs(t); CreateDirectoryW(full, NULL); return 2; }
    ensure_dirs(full);
    if (path_exists(full)) {
        int m = g_ex_applied ? g_ex_applied : g_ex_mode; if (m == 0 && !g_ex_hwnd) m = 1;
        if (m == 0) { WCHAR io[200], in[200]; file_info_str(full, io, 200); wfmt(in, 200, L"%llu bytes (from the archive)", (unsigned long long)size); int ap = 0; int r = ask_conflict(g_ex_hwnd, base_name(full), io, in, 1, &ap); if (r == 4) { g_ex_cancel = 1; return 0; } m = r == 1 ? 1 : r == 2 ? 3 : 2; if (ap) g_ex_applied = m; }
        if (m == 2) return 3;
        if (m == 3) { WCHAR par[MAX_PATH], u[MAX_PATH]; parent_of(full, par); unique_name(par, base_name(full), 0, u, MAX_PATH); scpy(full, MAX_PATH + 8, u); } else clear_ro(full);
    }
    return 1;
}
static int extract_entry_to(const WCHAR *dest, const AEnt *e, const u8 *data, size_t n) {
    WCHAR full[MAX_PATH + 8]; int r = ex_target(dest, e->name, e->isdir, n, full); if (r == 2 || r == 3) return 1; if (r == 0) return 0; return write_file_w(full, data, n) == 0;
}
/* ---- streaming extraction: any file size, constant memory ---- */
typedef struct { HANDLE h; } OutF;
static int outf_write(void *c, const void *p, size_t n) { HANDLE h = ((OutF *)c)->h; const u8 *b = (const u8 *)p; while (n) { DWORD cc = n > (1u << 24) ? (1u << 24) : (DWORD)n, w = 0; if (!WriteFile(h, b, cc, &w, NULL) || !w) return -1; b += w; n -= w; } return 0; }
static int ex_tick(void *c, size_t n) { (void)c; g_ex_ticked += n; pg_addb(n); return g_ex_cancel || g_pg.cancel; }
static int extract_stream(const WCHAR *dest, FArc *a, int idx, Rd *r, int zipk) {   /* 1 = ok, 0 = failed (reported) */
    AEnt *e = &a->e[idx]; WCHAR full[MAX_PATH + 8], wn[MAX_PATH]; MultiByteToWideChar(CP_UTF8, 0, e->name, -1, wn, MAX_PATH);
    int t = ex_target(dest, e->name, e->isdir, e->size, full);
    if (t == 0) { if (!g_ex_cancel) pg_err(L"Unsafe or invalid name (skipped)", wn, 0); return 0; }
    if (t == 2) return 1; if (t == 3) { pg_addb(e->size); return 1; }
    HANDLE h = CreateFileW(full, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) { pg_err(L"Cannot create", full, GetLastError()); return 0; }
    OutF o = { h }; Sink sk = { outf_write, &o }; g_ex_ticked = 0; int rr; DWORD we = 0;
    if (zipk) rr = zip_stream_entry(a, idx, sk, ex_tick, NULL); else { u32 c = 0; rr = rd_pump(r, e->off, e->size, sk, ex_tick, NULL, &c); }
    if (rr == -4) we = GetLastError(); CloseHandle(h);
    if (rr) { DeleteFileW(full); if (rr == -6) { g_ex_cancel = 1; return 0; }
        pg_err(rr == -3 ? L"Unsupported compression method (needs 7-Zip)" : rr == -5 ? L"Checksum mismatch - damaged archive" : rr == -4 ? L"Cannot write (disk full?)" : L"Cannot read from the archive", rr == -4 ? full : wn, we); return 0; }
    if (g_ex_ticked < e->size) pg_addb(e->size - g_ex_ticked); return 1;
}
static void ex_loop(const WCHAR *dest, FArc *a, Rd *r, int zipk, int *ok, int *bad) {
    { u64 tk = 0; for (int i = 0; i < a->n; i++) if (!(g_ex_sel && i < g_ex_nsel && !g_ex_sel[i])) tk += pg_kb(a->e[i].size) + 1; pg_total((LONG)g_pg.done + (LONG)(tk ? tk : 1)); }
    for (int i = 0; i < a->n; i++) {
        if (g_ex_cancel || g_pg.cancel) break; if (g_ex_sel && i < g_ex_nsel && !g_ex_sel[i]) continue;
        { WCHAR wn[MAX_PATH]; MultiByteToWideChar(CP_UTF8, 0, a->e[i].name, -1, wn, MAX_PATH); pg_item(base_name(wn)); } pg_add(1);
        if (extract_stream(dest, a, i, r, zipk)) (*ok)++; else (*bad)++;
    }
}
/* ---- run 7-Zip / rar with a live progress bar (it prints "NN%"), Cancel kills it ---- */
static void tool_progress(int pct) { LONG want = g_tp_lo + (LONG)pct * (g_tp_hi - g_tp_lo) / 100; if (want > (LONG)g_pg.done) pg_add(want - (LONG)g_pg.done); }
static void tool_line(char *l, CBuf *txt) {
    while (*l == ' ') l++; if (!*l) return;
    if (*l >= '0' && *l <= '9') { char *p = l; int v = 0; while (*p >= '0' && *p <= '9' && v < 1000) v = v * 10 + (*p++ - '0');
        if (*p == '%') { if (v > 100) v = 100; tool_progress(v); char *nm = strstr(p, " - "); if (nm && nm[3]) { WCHAR w[300]; MultiByteToWideChar(CP_UTF8, 0, nm + 3, -1, w, 300); w[299] = 0; pg_item(base_name(w)); } return; } }
    if (txt && txt->n < 8000) { cb_adds(txt, l); cb_addc(txt, '\n'); }
}
static int run_tool_pg(WCHAR *cmdline, CBuf *txt, int *cancelled) {   /* exit code, -1 = could not start */
    *cancelled = 0; SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE }; HANDLE rd = NULL, wr = NULL; if (!CreatePipe(&rd, &wr, &sa, 0)) return -1; SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);   /* no console input: a password prompt ends instead of hanging */
    STARTUPINFOW si; memset(&si, 0, sizeof si); si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = nul != INVALID_HANDLE_VALUE ? nul : GetStdHandle(STD_INPUT_HANDLE); si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof pi); BOOL okp = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr); if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul); if (!okp) { CloseHandle(rd); return -1; }
    char buf[4096], line[1024]; int ll = 0;
    for (;;) {
        DWORD avail = 0; if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) break;
        if (avail) { DWORD got = 0; if (!ReadFile(rd, buf, avail > sizeof buf ? (DWORD)sizeof buf : avail, &got, NULL) || !got) break;
            for (DWORD i = 0; i < got; i++) { char c = buf[i]; if (c == '\r' || c == '\n') { line[ll] = 0; if (ll) tool_line(line, txt); ll = 0; } else if (ll < 1000) line[ll++] = c; } }
        else { if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break; Sleep(40); }
        if (g_pg.cancel) { TerminateProcess(pi.hProcess, 1); *cancelled = 1; break; }
    }
    if (ll) { line[ll] = 0; tool_line(line, txt); }
    DWORD ec = 1; WaitForSingleObject(pi.hProcess, *cancelled ? 3000 : 10000); GetExitCodeProcess(pi.hProcess, &ec); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd); return (int)ec;
}
static int run_7z(const WCHAR *z, const WCHAR *verb, const WCHAR *tail, int *cancelled, CBuf *txt) {   /* newer 7-Zip: -bsp1 progress; very old builds refuse the switch (exit 7) and are run again without it */
    if (lstrlenW(tail) > 30000) return -2; WCHAR *cmd = (WCHAR *)malloc(32768 * sizeof(WCHAR)); int ec = -1;
    for (int rich = StrStrIW(base_name(z), L"7zG") ? 0 : 1; rich >= 0; rich--) {
        wfmt(cmd, 32768, L"\"%ls\" %ls%ls %ls", z, verb, rich ? L" -bsp1 -bso0 -sccUTF-8" : L"", tail);
        if (txt) { free(txt->s); memset(txt, 0, sizeof *txt); } ec = run_tool_pg(cmd, txt, cancelled); if (ec != 7 || *cancelled) break;
    }
    free(cmd); return ec;
}
static void tool_report(CBuf *txt) {   /* the tool's own error / warning lines go to the error list */
    if (!txt || !txt->s) return; int n = 0; char *p = txt->s;
    while (*p && n < 25) { char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p) : strlen(p); char ln[400]; if (l > 390) l = 390; memcpy(ln, p, l); ln[l] = 0;
        if (!strncmp(ln, "ERROR", 5) || !strncmp(ln, "WARNING", 7) || strstr(ln, "Can not") || strstr(ln, "Cannot") || strstr(ln, "Wrong password")) { WCHAR w[400]; MultiByteToWideChar(CP_UTF8, 0, ln, -1, w, 400); pg_err(L"Archiver", w, 0); n++; }
        if (!e) break; p = e + 1; }
}
static void rm_quiet(const WCHAR *p) { LONG c = g_pg.cancel; g_pg.cancel = 0; delete_tree(p); g_pg.cancel = c; }
static int tar_layer(const WCHAR *src, int k) {   /* .tar.gz / .tar.xz / .tar.bz2 / .tgz: 7-Zip needs two steps */
    if (k == ARC_TGZ) return 1; if (k != ARC_EXT && k != ARC_GZ) return 0; WCHAR b[MAX_PATH]; scpy(b, MAX_PATH, base_name(src)); WCHAR *x = PathFindExtensionW(b); if (!*x) return 0; *x = 0; x = PathFindExtensionW(b); return !_wcsicmp(x, L".tar");
}
static void trim_dest(const WCHAR *dest, WCHAR *out) { scpy(out, MAX_PATH, dest); int l = lstrlenW(out); if (l > 3 && out[l - 1] == '\\') out[l - 1] = 0; else if (l == 3 && out[2] == '\\') scat(out, MAX_PATH, L"."); }
static int ex_folder_mode(const WCHAR *dest) {   /* the replace / skip / rename answer for tools that cannot ask per file; -1 = cancelled */
    int m = g_ex_applied ? g_ex_applied : g_ex_mode;
    if (m == 0) { WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, dest, L"*"); WIN32_FIND_DATAW q; HANDLE qh = FindFirstFileW(pat, &q); int any = 0; if (qh != INVALID_HANDLE_VALUE) { do { if (wcscmp(q.cFileName, L".") && wcscmp(q.cFileName, L"..")) any = 1; } while (!any && FindNextFileW(qh, &q)); FindClose(qh); }
        if (any && g_ex_hwnd) { int ap = 0; int r = ask_conflict(g_ex_hwnd, dest, L"Files with the same names in this folder", L"will be replaced, renamed or skipped as you choose", 0, &ap); if (r == 4) return -1; m = r == 1 ? 1 : r == 2 ? 3 : 2; g_ex_applied = m; } else m = 1; }
    return m;
}
static int ex_via_7z(const WCHAR *z, const WCHAR *src, const WCHAR *dest, int m, int k, WCHAR *msg) {   /* 1 ok, 0 failed (msg set), -1 cancelled */
    int canc = 0, ec; CBuf txt; memset(&txt, 0, sizeof txt); WCHAR *tail = (WCHAR *)malloc(32768 * sizeof(WCHAR)); WCHAR verb[64], d1[MAX_PATH + 4]; trim_dest(dest, d1);
    wfmt(verb, 64, L"x -y %ls", m == 2 ? L"-aos" : m == 3 ? L"-aou" : L"-aoa"); pg_total(100); g_tp_lo = 0; g_tp_hi = 100; int two = tar_layer(src, k);
    WCHAR names[16000]; names[0] = 0; for (int i = 0; i < g_ex_names.n && lstrlenW(names) < 15000; i++) { scat(names, 16000, L" \""); scat(names, 16000, g_ex_names.v[i]); scat(names, 16000, L"\""); }
    if (!two) { wfmt(tail, 32768, L"\"-o%ls\" \"%ls\"%ls", d1, src, names); ec = run_7z(z, verb, tail, &canc, &txt); }
    else {
        WCHAR tmp[MAX_PATH + 24], t1[MAX_PATH + 24]; wfmt(tmp, MAX_PATH + 24, L"%ls\\~fm_%lu", dest, (unsigned long)GetTickCount()); CreateDirectoryW(tmp, NULL); trim_dest(tmp, t1); g_tp_hi = 35;
        wfmt(tail, 32768, L"\"-o%ls\" \"%ls\"", t1, src); ec = run_7z(z, L"x -y -aoa", tail, &canc, &txt);
        if (!canc && (ec == 0 || ec == 1)) {
            WCHAR pat[MAX_PATH + 24], inner[MAX_PATH + 24] = L""; path_join(pat, MAX_PATH, tmp, L"*"); WIN32_FIND_DATAW q; HANDLE qh = FindFirstFileW(pat, &q);
            if (qh != INVALID_HANDLE_VALUE) { do { if (!(q.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { path_join(inner, MAX_PATH, tmp, q.cFileName); break; } } while (FindNextFileW(qh, &q)); FindClose(qh); }
            if (!inner[0]) ec = 2; else { g_tp_lo = 35; g_tp_hi = 100; wfmt(tail, 32768, L"\"-o%ls\" \"%ls\"%ls", d1, inner, names); free(txt.s); memset(&txt, 0, sizeof txt); ec = run_7z(z, verb, tail, &canc, &txt); }
        }
        rm_quiet(tmp);
    }
    free(tail); tool_report(&txt); free(txt.s); if (canc) return -1; if (ec == 0 || ec == 1) return 1;
    if (ec == -1) scpy(msg, 160, L"Could not start 7-Zip"); else wfmt(msg, 160, L"7-Zip reported an error (code %d)", ec); return 0;
}
static int do_extract(const WCHAR *src, const WCHAR *dest, WCHAR *msg) {
    int k = arc_kind_of(src); int ok = 0, bad = 0; pg_total(0); CreateDirectoryW(dest, NULL); WCHAR d2[MAX_PATH + 4]; wfmt(d2, MAX_PATH + 4, L"%ls\\x", dest); ensure_dirs(d2);
    WCHAR z[MAX_PATH]; int have7 = find_7z(z);
    if (have7 && k != ARC_NONE && (k == ARC_EXT || (C.use_7z && !(g_ex_sel && !g_ex_names.n)))) {   /* 7-Zip first (Winlator: Z:\opt\apps\7zip\7zip.exe) */
        int m = ex_folder_mode(dest); if (m < 0) { scpy(msg, 160, L"Cancelled"); g_ex_cancel = 1; return 0; }
        int r = ex_via_7z(z, src, dest, m, k, msg); if (r == 1) { scpy(msg, 160, L"Extracted"); return 1; } if (r == -1) { g_ex_cancel = 1; scpy(msg, 160, L"Cancelled"); return 0; }
        if (k == ARC_EXT) return 0;
        pg_err(L"7-Zip failed - using the built-in extractor", src, 0); InterlockedExchange(&g_pg.done, 0); pg_total(0);
    }
    if (k == ARC_ZIP || k == ARC_ISO || k == ARC_TAR) {
        Rd r; FRd f; if (frd_open(&r, &f, src)) { scpy(msg, 160, L"Cannot open archive"); return 0; } FArc a; memset(&a, 0, sizeof a); int rc = 0;
        if (k == ARC_ZIP) rc = zip_open(&a, &r); else if (k == ARC_ISO) rc = iso_open(&a, &r); else rc = tar_scan_rd(&a, &r); if (rc) { CloseHandle(f.h); scpy(msg, 160, L"Archive is damaged or unsupported"); return 0; }
        a.rd = &r; ex_loop(dest, &a, &r, k == ARC_ZIP, &ok, &bad); arc_free(&a); CloseHandle(f.h);
    } else if (k == ARC_TGZ || k == ARC_GZ) {
        Rd r; FRd f; u64 off; if (frd_open(&r, &f, src)) { scpy(msg, 160, L"Cannot open archive"); return 0; }
        if (gzip_hdr_rd(&r, &off)) { CloseHandle(f.h); scpy(msg, 160, L"Not a valid gzip file"); return 0; }
        u8 tl[8]; r.read(&r, r.size - 8, tl, 8); u32 wantcrc = rd32(tl); u64 isz = rd32(tl + 4); pg_total((LONG)(pg_kb(isz) * (k == ARC_TGZ ? 2 : 1) + 2));
        WCHAR tmp[MAX_PATH + 24]; wfmt(tmp, MAX_PATH + 24, L"%ls\\~fm_%lu.tmp", dest, (unsigned long)GetTickCount());
        HANDLE th = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (th == INVALID_HANDLE_VALUE) { CloseHandle(f.h); wfmt(msg, 160, L"Cannot write in %ls", dest); pg_err(L"Cannot create temporary file", tmp, GetLastError()); return 0; }
        OutF o = { th }; Sink sk = { outf_write, &o }; u32 crc = 0; u64 tot = 0; g_ex_ticked = 0; pg_item(base_name(src)); int rr = inflate_stream(&r, off, r.size - off - 8, sk, ex_tick, NULL, &crc, &tot); DWORD we = GetLastError(); CloseHandle(th); CloseHandle(f.h);
        if (rr) { DeleteFileW(tmp); if (rr == -6) { g_ex_cancel = 1; scpy(msg, 160, L"Cancelled"); } else { scpy(msg, 160, rr == -4 ? L"Cannot write (disk full?)" : L"The gzip data is damaged"); pg_err(rr == -4 ? L"Cannot write" : L"Damaged archive", rr == -4 ? tmp : src, rr == -4 ? we : 0); } return 0; }
        if (crc != wantcrc) pg_err(L"Checksum mismatch - the file may be damaged", src, 0);
        Rd r2; FRd f2; if (frd_open(&r2, &f2, tmp)) { DeleteFileW(tmp); scpy(msg, 160, L"Cannot read the unpacked data"); return 0; }
        u8 hd[512]; int istar = tot >= 512 && !r2.read(&r2, 0, hd, 512) && !memcmp(hd + 257, "ustar", 5);
        if (istar) { FArc a; memset(&a, 0, sizeof a); tar_scan_rd(&a, &r2); ex_loop(dest, &a, &r2, 0, &ok, &bad); arc_free(&a); CloseHandle(f2.h); }
        else { CloseHandle(f2.h); WCHAR nm[MAX_PATH]; scpy(nm, MAX_PATH, base_name(src)); int l = lstrlenW(nm); if (l > 3 && !_wcsicmp(nm + l - 3, L".gz")) nm[l - 3] = 0; else if (l > 4 && !_wcsicmp(nm + l - 4, L".tgz")) { nm[l - 4] = 0; scat(nm, MAX_PATH, L".tar"); }
            char un[MAX_PATH * 3]; WideCharToMultiByte(CP_UTF8, 0, nm, -1, un, sizeof un, NULL, NULL); WCHAR full[MAX_PATH + 8]; int t = ex_target(dest, un, 0, tot, full);
            if (t == 1) { if (MoveFileExW(tmp, full, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) { SetFileAttributesW(full, FILE_ATTRIBUTE_NORMAL); ok++; } else { bad++; pg_err(L"Cannot write", full, GetLastError()); } } else if (t == 3) ok++; else bad++; }
        DeleteFileW(tmp);
    } else {
        WCHAR rr[MAX_PATH] = L""; if (!have7 && !find_rar(rr)) { scpy(msg, 160, L"No archive program found. Install 7-Zip or WinRAR (or choose its exe in Settings > Archives)"); return 0; }
        int m = ex_folder_mode(dest); if (m < 0) { scpy(msg, 160, L"Cancelled"); return 0; }
        if (have7) { int r = ex_via_7z(z, src, dest, m, k, msg); if (r == 1) { scpy(msg, 160, L"Extracted"); return 1; } if (r == -1) { g_ex_cancel = 1; scpy(msg, 160, L"Cancelled"); } return 0; }
        WCHAR *cmd = (WCHAR *)malloc(32768 * sizeof(WCHAR)); int canc = 0; pg_total(100); g_tp_lo = 0; g_tp_hi = 100;
        wfmt(cmd, 32768, L"\"%ls\" x -y %ls %ls \"%ls\" \"%ls\\\\\"", rr, m == 2 ? L"-o-" : m == 3 ? L"-or" : L"-o+", StrStrIW(base_name(rr), L"winrar") ? L"-ibck" : L"", src, dest);
        for (int i = 0; i < g_ex_names.n; i++) { scat(cmd, 32768, L" \""); scat(cmd, 32768, g_ex_names.v[i]); scat(cmd, 32768, L"\""); }
        CBuf txt; memset(&txt, 0, sizeof txt); int ec = run_tool_pg(cmd, &txt, &canc); free(cmd); tool_report(&txt); free(txt.s);
        if (canc) { g_ex_cancel = 1; scpy(msg, 160, L"Cancelled"); return 0; } if (ec == 0) { scpy(msg, 160, L"Extracted"); return 1; } wfmt(msg, 160, L"WinRAR reported an error (code %d)", ec); return 0;
    }
    if (g_ex_cancel || g_pg.cancel) { scpy(msg, 160, L"Cancelled"); return ok > 0; }
    if (bad) wfmt(msg, 160, L"Extracted %d item(s), %d failed", ok, bad); else wfmt(msg, 160, L"Extracted %d item(s)", ok); return ok > 0;
}
static int ex_own(const WCHAR *file, const WCHAR *stage, const WCHAR *title, WCHAR *msg) {
    /* Our own .gs / .fmb packages are read on the UI thread with the built-in extractor (no 7-Zip window, no prompts). The state left behind by an
       earlier extraction (a cancelled flag, a "replace all" answer, a selection) is cleared first - a stale cancel flag made every later .gs look invalid. */
    int pm = g_ex_mode, pu = C.use_7z; g_ex_mode = 1; g_ex_applied = 0; g_ex_cancel = 0; g_ex_hwnd = NULL; g_ex_sel = NULL; g_ex_nsel = 0; memset(&g_ex_names, 0, sizeof g_ex_names); C.use_7z = 0; msg[0] = 0;
    int pgs = pg_begin_sync(title, 0); int ok = do_extract(file, stage, msg);
    if (!ok && !g_ex_cancel) { C.use_7z = pu; g_ex_cancel = 0; msg[0] = 0; ok = do_extract(file, stage, msg); }   /* the built-in reader failed: let 7-Zip try */
    if (pgs) pg_sync_end(NULL); C.use_7z = pu; g_ex_mode = pm; g_ex_cancel = 0; return ok;
}
static DWORD WINAPI extract_thread(LPVOID p) {
    ExJob *j = (ExJob *)p; WCHAR msg[160] = L""; g_ex_mode = j->mode; g_ex_applied = 0; g_ex_cancel = 0; g_ex_hwnd = j->hwnd; g_ex_sel = j->sel; g_ex_nsel = j->nsel; g_ex_names = j->names;
    pg_begin(L"Extracting", 0); scpy(g_pg.item, MAX_PATH, base_name(j->src)); int exok = do_extract(j->src, j->dest, msg); if (g_ex_cancel || g_pg.cancel) scpy(msg, 160, L"Extraction cancelled"); else if (!exok && !g_pg.errs) pg_err(L"Extraction failed", msg, 0);
    g_ex_mode = 1; g_ex_applied = 0; g_ex_hwnd = NULL; g_ex_sel = NULL; g_ex_nsel = 0; memset(&g_ex_names, 0, sizeof g_ex_names);
    if (j->open_after[0] && exok && !g_ex_cancel) PostMessageW(j->hwnd, WM_APP_OPENFILE, 0, (LPARAM)wdup(j->open_after)); HWND hw = j->hwnd; free(j->sel); sl_clear(&j->names); free(j->names.v); free(j); job_finish(hw, 0, msg); return 0;
}
static void start_extract_ex(const WCHAR *src, const WCHAR *dest, int mode, char *sel, int nsel, SL *names);
static void start_extract(const WCHAR *src, const WCHAR *dest) { start_extract_ex(src, dest, 0, NULL, 0, NULL); }
static void start_extract_ex(const WCHAR *src, const WCHAR *dest, int mode, char *sel, int nsel, SL *names) {
    if (!job_acquire()) { free(sel); g_av_open_after[0] = 0; return; } ExJob *j = (ExJob *)calloc(1, sizeof *j); scpy(j->src, MAX_PATH, src); scpy(j->dest, MAX_PATH, dest); scpy(j->open_after, MAX_PATH, g_av_open_after); g_av_open_after[0] = 0; j->hwnd = S.hwnd; j->mode = mode; j->sel = sel; j->nsel = nsel;
    if (names) for (int i = 0; i < names->n; i++) sl_add(&j->names, names->v[i]);
    scpy(S.status_msg, 160, L"Extracting..."); redraw(); HANDLE h = CreateThread(NULL, 0, extract_thread, j, 0, NULL); if (h) CloseHandle(h);
}
/* ---- compression ---- */
static int fsink_write(void *ctx, const void *p, size_t n) { HANDLE h = (HANDLE)ctx; const u8 *b = (const u8 *)p; while (n) { DWORD w = 0, c = n > (1u << 24) ? (1u << 24) : (DWORD)n; if (!WriteFile(h, b, c, &w, NULL) || !w) return -1; b += w; n -= w; } return 0; }
static u32 dos_time_now(void) { FILETIME ft; WORD d, t; GetSystemTimeAsFileTime(&ft); FileTimeToLocalFileTime(&ft, &ft); FileTimeToDosDateTime(&ft, &d, &t); return ((u32)d << 16) | t; }
typedef struct { ZW *z; CBuf tar; int mode; /* 0 zip, 1 tar */ int count; int skip_dosdev; int skipped; } CompCtx;
static void tar_hdr(CBuf *t, const char *name, u64 size, int isdir) {
    u8 h[512]; memset(h, 0, 512); size_t nl = strlen(name); if (nl > 99) nl = 99; memcpy(h, name, nl); snprintf((char *)h + 100, 8, "%07o", isdir ? 0755 : 0644); snprintf((char *)h + 108, 8, "%07o", 0); snprintf((char *)h + 116, 8, "%07o", 0);
    snprintf((char *)h + 124, 12, "%011llo", (unsigned long long)size); snprintf((char *)h + 136, 12, "%011llo", (unsigned long long)time(NULL)); memset(h + 148, ' ', 8); h[156] = isdir ? '5' : '0'; memcpy(h + 257, "ustar", 5); h[262] = 0; memcpy(h + 263, "00", 2);
    unsigned sum = 0; for (int i = 0; i < 512; i++) sum += h[i]; snprintf((char *)h + 148, 7, "%06o", sum); h[154] = 0; h[155] = ' '; cb_add(t, (char *)h, 512);
}
static void comp_add(CompCtx *c, const WCHAR *full, const char *rel, int isdir, int depth) {
    if (depth > 40 || g_pg.cancel) return;
    if (isdir) {
        char r2[1100]; snprintf(r2, sizeof r2, "%s/", rel); if (c->mode == 0) { zw_begin(c->z, r2, 1, dos_time_now()); } else tar_hdr(&c->tar, r2, 0, 1);
        WCHAR pat[MAX_PATH + 4]; path_join(pat, MAX_PATH, full, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
        do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if (c->skip_dosdev && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!lstrcmpiW(fd.cFileName, L"dosdevices") || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) continue;   /* Winlator: dosdevices links to every drive - never enter it */
            WCHAR cf[MAX_PATH]; path_join(cf, MAX_PATH, full, fd.cFileName); char nm[600]; WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, 600, NULL, NULL);
            char cr[1100]; snprintf(cr, sizeof cr, "%s/%s", rel, nm); comp_add(c, cf, cr, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, depth + 1); } while (FindNextFileW(h, &fd)); FindClose(h);
    } else {
        HANDLE f = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL); if (f == INVALID_HANDLE_VALUE) { c->skipped++; pg_err(L"Cannot read (skipped)", full, GetLastError()); return; } LARGE_INTEGER sz; GetFileSizeEx(f, &sz); pg_item(base_name(full));
        if (c->mode == 0) { zw_begin(c->z, rel, 0, dos_time_now()); u8 *buf = (u8 *)malloc(1 << 18); DWORD got; while (!g_pg.cancel && ReadFile(f, buf, 1 << 18, &got, NULL) && got) { zw_feed(c->z, buf, got); pg_addb(got); } free(buf); zw_end(c->z); }
        else { tar_hdr(&c->tar, rel, (u64)sz.QuadPart, 0); u8 *buf = (u8 *)malloc(1 << 18); DWORD got; u64 tot = 0; while (!g_pg.cancel && ReadFile(f, buf, 1 << 18, &got, NULL) && got) { cb_add(&c->tar, (char *)buf, got); tot += got; pg_addb(got); } free(buf); size_t pad = (size_t)((512 - (tot & 511)) & 511); if (pad) { char z[512] = { 0 }; cb_add(&c->tar, z, pad); } }
        CloseHandle(f); c->count++;
    }
}
static int comp_via_7z(const WCHAR *z, CoJob *j, WCHAR *msg) {   /* 1 ok, 0 failed (msg set), -1 cancelled */
    int canc = 0, ec = -1; CBuf txt; memset(&txt, 0, sizeof txt); WCHAR *tail = (WCHAR *)malloc(32768 * sizeof(WCHAR)); WCHAR verb[96], *srcs = (WCHAR *)malloc(16000 * sizeof(WCHAR)); srcs[0] = 0;
    for (int i = 0; i < j->srcs.n; i++) { if (lstrlenW(srcs) + lstrlenW(j->srcs.v[i]) > 15000) { free(tail); free(srcs); scpy(msg, 200, L"Too many items for one 7-Zip command"); return 0; } scat(srcs, 16000, L" \""); scat(srcs, 16000, j->srcs.v[i]); scat(srcs, 16000, L"\""); }
    int lvl = C.arc_max ? 9 : 5, tgz = !wcscmp(j->fmt, L"tgz"); const WCHAR *ty = !wcscmp(j->fmt, L"zip") ? L"zip" : !wcscmp(j->fmt, L"7z") ? L"7z" : L"tar";
    DeleteFileW(j->out); pg_total(100); g_tp_lo = 0; g_tp_hi = 100;
    if (!tgz) { wfmt(verb, 96, L"a -t%ls -mx=%d -y", ty, lvl); wfmt(tail, 32768, L"\"%ls\"%ls", j->out, srcs); ec = run_7z(z, verb, tail, &canc, &txt); }
    else {   /* .tar.gz = tar first, then gzip */
        WCHAR dir[MAX_PATH], td[MAX_PATH + 24], tn[MAX_PATH], tf[MAX_PATH + 24]; parent_of(j->out, dir); wfmt(td, MAX_PATH + 24, L"%ls\\~fm_%lu_%lu", dir, (unsigned long)GetTickCount(), (unsigned long)GetCurrentThreadId()); CreateDirectoryW(td, NULL);
        scpy(tn, MAX_PATH, base_name(j->out)); int l = lstrlenW(tn); if (l > 3 && !_wcsicmp(tn + l - 3, L".gz")) tn[l - 3] = 0; path_join(tf, MAX_PATH, td, tn); g_tp_hi = 60;
        wfmt(tail, 32768, L"\"%ls\"%ls", tf, srcs); ec = run_7z(z, L"a -ttar -y", tail, &canc, &txt);
        if (!canc && (ec == 0 || ec == 1)) { free(txt.s); memset(&txt, 0, sizeof txt); g_tp_lo = 60; g_tp_hi = 100; wfmt(verb, 96, L"a -tgzip -mx=%d -y", lvl); wfmt(tail, 32768, L"\"%ls\" \"%ls\"", j->out, tf); ec = run_7z(z, verb, tail, &canc, &txt); }
        rm_quiet(td);
    }
    free(tail); free(srcs); tool_report(&txt); free(txt.s);
    if (canc) { DeleteFileW(j->out); wfmt(msg, 200, L"Cancelled - %ls was not created", base_name(j->out)); return -1; }
    if (ec == 0 || ec == 1) return 1; DeleteFileW(j->out); if (ec == -1) scpy(msg, 200, L"Could not start 7-Zip"); else wfmt(msg, 200, L"7-Zip failed (code %d)", ec); return 0;
}
static DWORD WINAPI compress_thread(LPVOID p) {
    CoJob *j = (CoJob *)p; WCHAR msg[200] = L""; int ok = 0, done7 = 0; pg_begin(L"Compressing", 0);
    int stdfmt = !wcscmp(j->fmt, L"zip") || !wcscmp(j->fmt, L"tar") || !wcscmp(j->fmt, L"tgz"), is7 = !wcscmp(j->fmt, L"7z"); WCHAR t7[MAX_PATH];
    if ((is7 || (stdfmt && C.use_7z)) && find_7z(t7)) {   /* 7-Zip first (Winlator: Z:\opt\apps\7zip\7zip.exe) */
        int r = comp_via_7z(t7, j, msg);
        if (r == 1) { ok = 1; done7 = 1; wfmt(msg, 200, L"Created %ls", base_name(j->out)); } else if (r == -1) done7 = 1;
        else if (stdfmt) { pg_err(L"7-Zip failed - using the built-in compressor", j->out, 0); InterlockedExchange(&g_pg.done, 0); pg_total(0); } else done7 = 1;
    }
    if (done7) { }
    else if (stdfmt) {
        CompCtx c; memset(&c, 0, sizeof c); HANDLE h = CreateFileW(j->out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) scpy(msg, 200, L"Cannot create the archive file");
        else {
            { u64 kb = 0, cnt = 0; for (int i = 0; i < j->srcs.n; i++) tree_scan(j->srcs.v[i], 0, &kb, &cnt, 0); pg_total((LONG)(kb ? kb : 1)); }
            ZW z; if (!wcscmp(j->fmt, L"zip")) { Sink s = { fsink_write, h }; zw_init(&z, s); if (C.arc_max) z.level = 1; c.z = &z; c.mode = 0; } else c.mode = 1;
            for (int i = 0; i < j->srcs.n; i++) { char nm[600]; WideCharToMultiByte(CP_UTF8, 0, base_name(j->srcs.v[i]), -1, nm, 600, NULL, NULL); comp_add(&c, j->srcs.v[i], nm, dir_exists(j->srcs.v[i]), 0); }
            if (c.mode == 0) { ok = zw_finish(&z) == 0; }
            else { char z2[1024] = { 0 }; cb_add(&c.tar, z2, 1024);
                if (!wcscmp(j->fmt, L"tar")) ok = fsink_write(h, c.tar.s, c.tar.n) == 0;
                else { BW w; memset(&w, 0, sizeof w); u8 hd[10] = { 0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255 }; fsink_write(h, hd, 10); u32 crc = crc32_upd(0, (u8 *)c.tar.s, c.tar.n); size_t off = 0;
                    while (off < c.tar.n) { size_t k = c.tar.n - off; if (k > (1u << 18)) k = 1u << 18; int fin = off + k >= c.tar.n; deflate_block(&w, (u8 *)c.tar.s + off, k, fin); off += k; if (fin) bw_flush(&w); fsink_write(h, w.buf, w.n); w.n = 0; }
                    u8 tr[8]; zw_le(tr, crc, 4); zw_le(tr + 4, (u32)c.tar.n, 4); fsink_write(h, tr, 8); free(w.buf); ok = 1; }
                free(c.tar.s); }
            CloseHandle(h); if (g_pg.cancel) { ok = 0; wfmt(msg, 200, L"Cancelled - %ls was not created", base_name(j->out)); } else wfmt(msg, 200, ok ? L"Created %ls%ls" : L"Failed to write %ls", base_name(j->out), c.skipped ? L" (some files could not be read)" : L""); if (!ok) DeleteFileW(j->out);
        }
    } else {
        WCHAR tool[MAX_PATH]; int found = is7 ? find_7z(tool) : (find_rar(tool) || find_7z(tool)); int israr = !is7;
        if (!found) scpy(msg, 200, is7 ? L"7z needs 7-Zip: put 7z.exe next to this program or install it" : L"RAR needs WinRAR's rar.exe next to this program or installed");
        else { WCHAR *cmd = (WCHAR *)malloc(32768 * sizeof(WCHAR)); int rarexe = israr && wcsstr(tool, L"rar") && !wcsstr(tool, L"7z");
            if (israr && !rarexe) { scpy(msg, 200, L"Creating .rar needs WinRAR (rar.exe); 7-Zip cannot create RAR"); }
            else { wfmt(cmd, 32768, rarexe ? L"\"%ls\" a -ep1 -y \"%ls\"" : L"\"%ls\" a -y \"%ls\"", tool, j->out);
                for (int i = 0; i < j->srcs.n; i++) { scat(cmd, 32768, L" \""); scat(cmd, 32768, j->srcs.v[i]); scat(cmd, 32768, L"\""); }
                int canc = 0; CBuf txt; memset(&txt, 0, sizeof txt); pg_total(100); g_tp_lo = 0; g_tp_hi = 100; int ec = run_tool_pg(cmd, &txt, &canc); tool_report(&txt); free(txt.s);
                if (canc) { DeleteFileW(j->out); wfmt(msg, 200, L"Cancelled - %ls was not created", base_name(j->out)); } else { ok = ec == 0 || ec == 1; if (ok) wfmt(msg, 200, L"Created %ls", base_name(j->out)); else wfmt(msg, 200, L"Archiver failed (code %d)", ec); } }
            free(cmd); }
    }
    if (!ok && !g_pg.cancel && !g_pg.errs) pg_err(L"Compression failed", j->out, 0);
    HWND hw = j->hwnd; sl_clear(&j->srcs); free(j->srcs.v); free(j); job_finish(hw, 0, msg); return 0;
}
static void start_compress_job(SL *s, const WCHAR *fmt, const WCHAR *out) {   /* takes ownership of s' strings */
    if (!job_acquire()) { sl_clear(s); free(s->v); return; }
    CoJob *j = (CoJob *)calloc(1, sizeof *j); j->srcs = *s; j->hwnd = S.hwnd; scpy(j->fmt, 8, fmt); scpy(j->out, MAX_PATH, out);
    scpy(S.status_msg, 160, L"Compressing..."); redraw(); HANDLE h = CreateThread(NULL, 0, compress_thread, j, 0, NULL); if (h) CloseHandle(h);
}
static void start_compress_quick(const WCHAR *fmt) {
    Tab *t = curtab(); SL s = { 0 }; collect_sel(t, &s); if (!s.n) { toast(L"Select files or folders first"); free(s.v); return; }
    if (!job_acquire()) { sl_clear(&s); free(s.v); return; }
    CoJob *j = (CoJob *)calloc(1, sizeof *j); j->srcs = s; j->hwnd = S.hwnd; scpy(j->fmt, 8, fmt);
    WCHAR dir[MAX_PATH], stem[MAX_PATH]; parent_of(s.v[0], dir); if (!dir[0]) scpy(dir, MAX_PATH, t->path);
    if (s.n == 1) { scpy(stem, MAX_PATH, base_name(s.v[0])); if (!dir_exists(s.v[0])) { WCHAR *e = PathFindExtensionW(stem); if (*e) *e = 0; } } else { WCHAR dn[MAX_PATH]; scpy(dn, MAX_PATH, base_name(dir)); scpy(stem, MAX_PATH, dn[0] ? dn : L"Archive"); }
    WCHAR ext[16]; wfmt(ext, 16, L".%ls", !wcscmp(fmt, L"tgz") ? L"tar.gz" : fmt); unique_new(dir, stem, ext, j->out, MAX_PATH);
    scpy(S.status_msg, 160, L"Compressing..."); redraw(); HANDLE h = CreateThread(NULL, 0, compress_thread, j, 0, NULL); if (h) CloseHandle(h);
}

/* ========================================================================== */
/* PREVIEW I/O: loading, selection/copy, input handling, fonts, fullscreen     */
/* ========================================================================== */
static void pv_ctx_redraw(PVC *c);
static int g_pv_cls = -1, g_pv_override;
static const WCHAR *PV_TEXT = L".txt.md.log.ini.cfg.json.xml.csv.tsv.c.h.cpp.hpp.cc.py.js.ts.tsx.jsx.html.htm.css.bat.cmd.sh.yaml.yml.lua.java.rs.go.conf.inf.reg.srt.toml.properties.php.sql.rb.cs.vb.ps1.tex.rtf.diff.patch.gitignore.";
static const WCHAR *PV_VIDEO = L".mp4.avi.wmv.mkv.mov.mpg.mpeg.m4v.webm.flv.3gp.3g2.ts.m2ts.mts.vob.ogv.asf.divx.rm.rmvb.f4v.mxf.qt.mp3.wav.wma.m4a.ogg.flac.aac.mid.midi.opus.mka.ape.wv.amr.aif.aiff.";
static int pv_is_audio(const WCHAR *p) { return ext_in(p, L".mp3.wav.wma.m4a.ogg.flac.aac.mid.midi.opus.mka.ape.wv.amr.aif.aiff."); }
/* class: 0 text 1 image 2 video 3 pdf 4 word 5 excel 6 ppt 7 archive, -1 none */
static int pv_class(const WCHAR *p) {
    if (ext_in(p, PV_TEXT)) return 0; if (is_image(p)) return 1; if (ext_in(p, PV_VIDEO)) return 2; if (ext_in(p, L".pdf.")) return 3; if (ext_in(p, L".docx.")) return 4;
    if (ext_in(p, L".xlsx.")) return 5; if (ext_in(p, L".pptx.")) return 6; if (arc_kind_of(p) != ARC_NONE && !ext_in(p, L".docx.xlsx.pptx.")) return 7; return -1;
}
static int pv_width_for(int cls) {
    int *pz[8] = { &C.pvsz0, &C.pvsz1, &C.pvsz2, &C.pvsz3, &C.pvsz4, &C.pvsz5, &C.pvsz6, &C.pvsz7 }; if (cls < 0) return C.preview_width; int v = *pz[cls];
    return v <= 0 ? 240 : v == 1 ? 360 : v == 2 ? 560 : 360;
}
static WCHAR *load_text_file(const WCHAR *path) {
    size_t n; u8 *b = read_whole(path, &n, 1u << 30); if (!b) { HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL); if (h == INVALID_HANDLE_VALUE) return NULL;
        b = (u8 *)malloc(524289); DWORD rd = 0; ReadFile(h, b, 524288, &rd, NULL); CloseHandle(h); n = rd; }
    if (n > 524288) n = 524288; if (!n) { free(b); return NULL; } WCHAR *out;
    if (n >= 2 && b[0] == 0xFF && b[1] == 0xFE) { int k = (int)(n - 2) / 2; out = (WCHAR *)malloc((k + 1) * sizeof(WCHAR)); memcpy(out, b + 2, k * 2); out[k] = 0; }
    else { u8 *s = b; size_t m = n; if (m >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF) { s += 3; m -= 3; } UINT cp = CP_UTF8; int w = 0;
        for (int cut = 0; cut < 4 && m > (size_t)cut; cut++) { w = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (char *)s, (int)(m - cut), NULL, 0); if (w > 0) { m -= cut; break; } }
        if (w <= 0) { cp = CP_ACP; w = MultiByteToWideChar(cp, 0, (char *)s, (int)m, NULL, 0); } out = (WCHAR *)malloc((w + 1) * sizeof(WCHAR)); MultiByteToWideChar(cp, cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0, (char *)s, (int)m, out, w); out[w] = 0; }
    free(b); return out;
}
static void pv_set_err(const WCHAR *m) { g_pv.kind = PK_ERROR; scpy(g_pv.err, 220, m); }
static void pv_load_office(const WCHAR *path, int fmt) {
    Rd r; FRd f; if (frd_open(&r, &f, path)) { pv_set_err(L"Cannot open the file"); return; } Doc d; int rc = office_load(&r, fmt, &d); CloseHandle(f.h);
    if (rc || !d.npg) { WCHAR e[220]; MultiByteToWideChar(CP_UTF8, 0, d.err[0] ? d.err : "Nothing to preview", -1, e, 220); pv_set_err(e); doc_free(&d); return; }
    if (fmt == 1) pv_build_flow(&d); else if (fmt == 2) pv_build_sheets(&d); else pv_build_slides(&d); doc_free(&d);
}
static void pv_load_pdf(const WCHAR *path) {
    size_t n; u8 *b = read_whole(path, &n, 96u << 20); if (!b) { pv_set_err(L"PDF is too large or unreadable"); return; } Doc d; int rc = pdf_load(b, n, &d);
    if (rc || !d.npg) { WCHAR e[220]; MultiByteToWideChar(CP_UTF8, 0, d.err[0] ? d.err : "No text found", -1, e, 220); WCHAR m[260]; wfmt(m, 260, L"%ls\n(Scanned/image-only or encrypted PDFs cannot be shown as text.)", e); pv_set_err(m); free(b); doc_free(&d); return; }
    pv_build_pdf(&d); doc_free(&d); free(b); g_pv.info[0] = 0;
}
static void pv_load_archive(const WCHAR *path) {
    int k = arc_kind_of(path); FArc a; memset(&a, 0, sizeof a); int rc = -1; Rd r; FRd f; int opened = 0;
    if (k == ARC_ZIP || k == ARC_ISO) { if (!frd_open(&r, &f, path)) { opened = 1; rc = k == ARC_ZIP ? zip_open(&a, &r) : iso_open(&a, &r); } }
    else if (k == ARC_TAR || k == ARC_TGZ || k == ARC_GZ) { size_t n; u8 *b = read_whole(path, &n, 400u << 20); if (b) { u8 *t = b; size_t tn = n; rc = 0; if (k != ARC_TAR) { if (gzip_unpack(b, n, &t, &tn, 600u << 20)) rc = -1; else { free(b); b = t; } }
        if (!rc) { if (k == ARC_GZ && !(tn > 512 && !memcmp(t + 257, "ustar", 5))) { int cap = 0; WCHAR nm[MAX_PATH]; scpy(nm, MAX_PATH, base_name(path)); int l = lstrlenW(nm); if (l > 3) nm[l - 3] = 0; char u[MAX_PATH * 3]; WideCharToMultiByte(CP_UTF8, 0, nm, -1, u, sizeof u, NULL, NULL); AEnt *e = arc_push(&a, &cap, u, strlen(u)); e->size = tn; }
            else tar_scan(&a, t, tn); } free(b); } }
    else { rc = ext_list(path, &a); if (rc) { { WCHAR tp[MAX_PATH]; if (find_7z(tp) || find_rar_console(tp)) { WCHAR em[MAX_PATH + 200]; wfmt(em, MAX_PATH + 200, L"%ls is installed (%ls),\nbut it could not list this archive (damaged, encrypted or unsupported).", tool_is_rar(tp) ? L"WinRAR" : L"7-Zip", tp); pv_set_err(em); } else pv_set_err(L"This archive type needs 7-Zip or WinRAR to preview/extract.\nInstall one of them (or choose its exe in Settings > Archives & Games)."); } g_pv.canext = 0; return; } }
    if (rc) { pv_set_err(L"Archive is damaged or unsupported"); if (opened) CloseHandle(f.h); arc_free(&a); return; }
    WCHAR nm[MAX_PATH]; scpy(nm, MAX_PATH, base_name(path)); pv_build_arc(&a, nm); g_pv.canext = 1; arc_free(&a); if (opened) CloseHandle(f.h);
}
/* ---- the app you associated with an extension shows the file inside the preview panel ---- */
static void assoc_prev_pick(const WCHAR *ext);   /* ui_b.h */
static int pv_user_app(const WCHAR *path, WCHAR *out) {   /* only what the user chose in the association list */
    out[0] = 0; const WCHAR *e = PathFindExtensionW(path); if (!*e) return 0; int el = lstrlenW(e);
    for (int i = 0; i < C.assoc_prev.n; i++) { const WCHAR *b = wcschr(C.assoc_prev.v[i], '|'); if (b && (int)(b - C.assoc_prev.v[i]) == el && !_wcsnicmp(C.assoc_prev.v[i], e, el) && path_exists(b + 1)) { scpy(out, MAX_PATH, b + 1); return 1; } }
    return 0;
}
static BOOL CALLBACK pa_enum(HWND w, LPARAM lp) {
    DWORD pid = 0; GetWindowThreadProcessId(w, &pid); if (pid == g_pa.pid && w != S.hwnd && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) { *(HWND *)lp = w; return FALSE; } return TRUE;
}
static void pa_unembed(HWND w, LONG st, LONG ex) {   /* give the window back to the desktop as a normal window */
    if (!IsWindow(w)) return; SetParent(w, NULL); SetWindowLongW(w, GWL_STYLE, st); SetWindowLongW(w, GWL_EXSTYLE, ex); SetWindowPos(w, HWND_TOP, 80, 80, 900, 640, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}
static void pv_app_close(void) {   /* never blocks and never kills an app that is asking to save something */
    g_pa.pending = 0;
    if (!g_pa.hp) return;
    if (g_pa.win && IsWindow(g_pa.win)) {
        ShowWindow(g_pa.win, SW_HIDE); PostMessageW(g_pa.win, WM_CLOSE, 0, 0);
        if (g_npacl < 8) { PACl *c = &g_pacl[g_npacl++]; c->hp = g_pa.hp; c->win = g_pa.win; c->t0 = GetTickCount(); c->st = g_pa.st; c->ex = g_pa.ex; }
        else { pa_unembed(g_pa.win, g_pa.st, g_pa.ex); CloseHandle(g_pa.hp); }
    } else CloseHandle(g_pa.hp);   /* still starting: it keeps running as a normal window */
    memset(&g_pa, 0, sizeof g_pa);
}
static void pv_app_start(const WCHAR *path, const WCHAR *exe) {
    WCHAR cmd[MAX_PATH * 2 + 8], dir[MAX_PATH]; wfmt(cmd, MAX_PATH * 2 + 8, L"\"%ls\" \"%ls\"", exe, path); parent_of(path, dir);
    STARTUPINFOW si; memset(&si, 0, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi; memset(&pi, 0, sizeof pi);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir[0] ? dir : NULL, &si, &pi)) { pv_set_err(L"The associated app could not be started"); return; }
    CloseHandle(pi.hThread); g_pa.hp = pi.hProcess; g_pa.pid = pi.dwProcessId; g_pa.t0 = GetTickCount(); g_pa.win = NULL; memset(&g_pa.last, 0, sizeof g_pa.last);
}
static void pv_app_poll(void) {   /* every 250 ms: start after a short pause, find + embed the window, keep it sized to the panel, tidy up closed ones */
    for (int i = 0; i < g_npacl; i++) { PACl *c = &g_pacl[i]; int done = WaitForSingleObject(c->hp, 0) == WAIT_OBJECT_0 || !IsWindow(c->win);
        if (!done && GetTickCount() - c->t0 > 4000) { pa_unembed(c->win, c->st, c->ex); done = 1; }   /* it is asking something (save changes?) - show it normally */
        if (done) { CloseHandle(c->hp); g_pacl[i--] = g_pacl[--g_npacl]; } }
    if (g_pa.pending && !g_pa.hp) { if (GetTickCount() - g_pa.pend_t < 350) return; g_pa.pending = 0; pv_app_start(g_pa.path, g_pa.exe); if (!g_pa.hp) { redraw(); return; } }
    if (!g_pa.hp) return;
    int gone = WaitForSingleObject(g_pa.hp, 0) == WAIT_OBJECT_0; if (g_pa.win && !IsWindow(g_pa.win)) gone = 1;
    if (gone) { int had = g_pa.win != 0; CloseHandle(g_pa.hp); memset(&g_pa, 0, sizeof g_pa); if (g_pv.kind == PK_APP) pv_set_err(had ? L"The app was closed. Select the file again to reopen it." : L"The app opened the file in its own window - it cannot be shown inside the panel."); redraw(); return; }
    if (!g_pa.win) { HWND f = NULL; EnumWindows(pa_enum, (LPARAM)&f);
        if (!f) { if (GetTickCount() - g_pa.t0 > 20000) { CloseHandle(g_pa.hp); memset(&g_pa, 0, sizeof g_pa); if (g_pv.kind == PK_APP) pv_set_err(L"The app did not show a window that can be placed in the panel."); redraw(); } return; }
        g_pa.win = f; g_pa.st = GetWindowLongW(f, GWL_STYLE); g_pa.ex = GetWindowLongW(f, GWL_EXSTYLE); if (g_pa.st & (WS_MAXIMIZE | WS_MINIMIZE)) ShowWindow(f, SW_SHOWNORMAL);
        SetWindowLongW(f, GWL_STYLE, (g_pa.st & ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_BORDER | WS_DLGFRAME)) | WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS);
        SetWindowLongW(f, GWL_EXSTYLE, g_pa.ex & ~(WS_EX_APPWINDOW | WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE | WS_EX_TOPMOST)); SetParent(f, S.hwnd); redraw(); }
    RECT r = g_pa_body; int show = g_pv.kind == PK_APP && C.show_preview && !g_fullwnd && r.right - r.left > 8 && r.bottom - r.top > 8;
    if (!show) { if (IsWindowVisible(g_pa.win)) ShowWindow(g_pa.win, SW_HIDE); memset(&g_pa.last, 0, sizeof g_pa.last); return; }
    if (!EqualRect(&r, &g_pa.last) || !IsWindowVisible(g_pa.win)) { SetWindowPos(g_pa.win, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED); g_pa.last = r; }
}
static void preview_free(void) { pv_app_close(); vid_close(); pv_free(); pv_font_reset(); g_pv.kind = PK_NONE; }
static void pv_reset_view(PVC *c) { c->zoom = 100; c->rot = 0; c->sx = c->sy = 0; c->fit_pending = 1; c->dragv = c->dragh = 0; }
static void pv_info_add(const WCHAR *k, const WCHAR *v) { PInfo *I = &g_pinfo; if (I->n >= 12) return; scpy(I->k[I->n], 24, k); scpy(I->v[I->n], 200, v); I->n++; }
static void pv_build_info(const Item *it) {
    PInfo *I = &g_pinfo; I->n = 0; I->isdir = it->dir; WCHAR b[260], s[40]; pv_info_add(L"Name", it->name); pv_info_add(L"Type", it->kind == 1 ? it->type : (it->dir ? L"File folder" : it->type));
    if (av_is(it->path)) { WCHAR aa[MAX_PATH], in[MAX_PATH]; av_split(it->path, aa, in); pv_info_add(L"Archive", base_name(aa)); if (!it->dir) { fmt_bytes(it->size, s, 40); pv_info_add(L"Size", s); } fmt_date(&it->mt, b, 260); pv_info_add(L"Modified", b); if (!it->dir) pv_info_add(L"Preview", L"Double-click to extract and open it"); return; }
    WCHAR par[MAX_PATH]; parent_of(it->path, par); if (it->kind != 1) pv_info_add(L"Location", par[0] ? par : L"-");
    if (it->kind == 1) { fmt_bytes(it->size, s, 40); pv_info_add(L"Capacity", s); fmt_bytes(it->freeb, s, 40); pv_info_add(L"Free space", s); fmt_bytes(it->size > it->freeb ? it->size - it->freeb : 0, s, 40); pv_info_add(L"Used", s); return; }
    if (it->dir) { pv_info_add(L"Size", L"Not scanned (right-click > Properties)"); }   /* never walk the sub-folders of a clicked folder: that is what made folders slow to open / select */
    else { fmt_bytes(it->size, s, 40); wfmt(b, 260, L"%ls (%I64u bytes)", s, (unsigned long long)it->size); pv_info_add(L"Size", b); const WCHAR *e = PathFindExtensionW(it->name); if (*e) { WCHAR x[24]; scpy(x, 24, e + 1); CharUpperW(x); pv_info_add(L"Extension", x); } }
    WIN32_FILE_ATTRIBUTE_DATA ad; if (GetFileAttributesExW(it->path, GetFileExInfoStandard, &ad)) { fmt_date(&ad.ftCreationTime, b, 260); pv_info_add(L"Created", b); fmt_date(&ad.ftLastWriteTime, b, 260); pv_info_add(L"Modified", b);
        wfmt(b, 260, L"%ls%ls%ls%ls", ad.dwFileAttributes & FILE_ATTRIBUTE_READONLY ? L"Read-only  " : L"", ad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN ? L"Hidden  " : L"", ad.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM ? L"System  " : L"", ad.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE ? L"Archive" : L""); pv_info_add(L"Attributes", b[0] ? b : L"Normal"); }
}
/* the program that "owns" a file type for the preview panel: the one you associated, else the installed archiver for archives */
static int preview_app_for(const WCHAR *path, WCHAR *out) {
    out[0] = 0; const WCHAR *e = PathFindExtensionW(path); if (!*e) return 0; if (pv_user_app(path, out)) return 1;
    if (arc_kind_of(path) == ARC_EXT) { if (!_wcsicmp(e, L".rar")) { if (find_rar(out)) return 1; } if (find_7z(out)) return 1; if (find_rar(out)) return 1; }
    return 0;
}
/* the launcher icon packed inside an .apk (largest ic_launcher png), cached on disk */
static int apk_icon_file(const WCHAR *apk, WCHAR *out) {
    static WCHAR last[MAX_PATH], lastout[MAX_PATH]; static int lastok; if (!wcscmp(last, apk)) { scpy(out, MAX_PATH, lastout); return lastok; }
    scpy(last, MAX_PATH, apk); lastout[0] = 0; lastok = 0; out[0] = 0; Rd r; FRd f; if (frd_open(&r, &f, apk)) return 0; FArc a; if (zip_open(&a, &r)) { CloseHandle(f.h); return 0; }
    int best = -1; u64 bs = 0; for (int i = 0; i < a.n; i++) { const char *n = a.e[i].name; size_t l = strlen(n); if (a.e[i].isdir || l < 5 || _stricmp(n + l - 4, ".png")) continue; if (!strstr(n, "ic_launcher") && !strstr(n, "/icon.") && !strstr(n, "app_icon")) continue; if (strstr(n, "round") && best >= 0) continue; if (a.e[i].size > bs && a.e[i].size < (3u << 20)) { bs = a.e[i].size; best = i; } }
    if (best >= 0) { u8 *d = NULL; size_t n = 0; if (!zip_read_entry(&a, best, &d, &n, 4u << 20) && d && n > 8) { WCHAR dd[MAX_PATH], nm[40]; path_join(dd, MAX_PATH, CONFIG_DIR, L"apk_icons"); CreateDirectoryW(dd, NULL); unsigned h = 5381; for (const WCHAR *c = apk; *c; c++) h = h * 33 + *c; wfmt(nm, 40, L"%08x.png", h); path_join(lastout, MAX_PATH, dd, nm); lastok = write_file_w(lastout, d, n) == 0; } free(d); }
    arc_free(&a); CloseHandle(f.h); scpy(out, MAX_PATH, lastout); return lastok;
}
static void preview_update(void) {
    preview_free(); Tab *t = curtab(); Item *it = NULL; int ns = sel_count(t, NULL);
    if (ns == 1) for (int i = 0; i < t->n; i++) if (t->it[i].sel) { it = &t->it[i]; break; }
    static Item vit; if (g_viewer && g_vfile[0]) { WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW(g_vfile, &fd); memset(&vit, 0, sizeof vit); if (fh != INVALID_HANDLE_VALUE) { FindClose(fh); WCHAR par[MAX_PATH]; parent_of(g_vfile, par); item_from_fd(&vit, par, &fd); scpy(vit.path, MAX_PATH, g_vfile); it = &vit; } }
    static Item avit; if (it && av_is(it->path) && av_prepare_preview(it, &avit)) it = &avit;   /* a file inside an archive: unpacked to the temp folder, then previewed like any file */
    S.prev.path[0] = 0; g_pv.path[0] = 0; if (!it) { g_pv_cls = -1; return; }
    scpy(S.prev.path, MAX_PATH, it->path); scpy(S.prev.type, 64, it->type); S.prev.size = it->size; S.prev.mt = it->mt; S.prev.dir = it->dir; scpy(g_pv.path, MAX_PATH, it->path);
    pv_reset_view(&g_pc_panel); g_pv.kind = PK_INFO; g_pv.big = 0; pv_build_info(it); g_pv_cls = -1; return;   /* EXPLORER_EDITION: only the big icon and the properties, never the content */
    if (g_safe) { g_pv_cls = -1; return; }
    { WCHAR pa[MAX_PATH]; if (C.pv_embed && !g_viewer && C.show_preview && pv_user_app(it->path, pa)) { scpy(g_pa.exe, MAX_PATH, pa); scpy(g_pa.path, MAX_PATH, it->path); g_pa.pend_t = GetTickCount(); g_pa.pending = 1; g_pv.kind = PK_APP; g_pv_cls = -1; return; } }
    int cls = pv_class(it->path);
    if (cls >= 0 && !(C.pv_types & (1 << cls))) { g_pv_cls = -1; if (g_pinfo.n) scpy(g_pinfo.v[g_pinfo.n - 1], 200, L"Preview of this file type is turned off (Settings > Preview)"); return; }   /* per-type on/off: only the icon and properties */
    if (cls >= 0 && cls != 2 && !g_force_big && it->size > ((u64)C.pv_limit_mb << 20)) { WCHAR m[200], s[40]; fmt_bytes(it->size, s, 40); wfmt(m, 200, L"Large file (%ls): only the icon and properties are shown. Press Load preview to show it.", s); if (g_pinfo.n) scpy(g_pinfo.v[g_pinfo.n - 1], 200, m); g_pv.big = 1; g_pv_cls = -1; return; } if (cls != g_pv_cls) g_pv_override = 0; g_pv_cls = cls; if (cls < 0 || !C.show_preview) return;   /* .exe and types without a preview: only the big icon and the properties */
    switch (cls) {
    case 0: { WCHAR *w = load_text_file(it->path); if (w) { pv_build_text(w); free(w); g_pc_panel.fit_pending = 0; } else pv_set_err(L"Empty or unreadable file"); break; }
    case 1: pv_build_image(it->path); break;
    case 2: g_pv.kind = PK_MEDIA; if (C.video_mode == 0 || pv_is_audio(it->path)) { RECT r = { 0, 0, 16, 16 }; vid_open(it->path, S.hwnd, &r, !pv_is_audio(it->path)); } break;
    case 3: pv_load_pdf(it->path); break;
    case 4: pv_load_office(it->path, 1); break; case 5: pv_load_office(it->path, 2); break; case 6: pv_load_office(it->path, 3); break;
    case 7: if (C.arc_list || g_force_big) pv_load_archive(it->path); break;   /* default: thumbnail (app icon + info); listing is a Performance-tab option */
    }
    if (g_pv.kind == PK_ERROR && g_force_big && C.confirm_ops) fm_msgbox(g_pv.err, L"Preview could not be loaded", MB_OK | MB_ICONWARNING);
    int *pz[8] = { &C.pvsz0, &C.pvsz1, &C.pvsz2, &C.pvsz3, &C.pvsz4, &C.pvsz5, &C.pvsz6, &C.pvsz7 };
    if (g_pv.kind == PK_ERROR) return;
    if (*pz[cls] == 3 || (cls == 2 && C.video_mode == 1)) PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(CMD_PVFULL, 0), 0);
}
/* ---- text selection / copy ---- */
static int pv_hit(PVC *c, int x, int y, int *run, int *ch) {
    PPage *p = pv_page(); if (!p || c->rot || !p->n) return 0; int w, h; pv_dims(c, &w, &h); int m = px(10), vw = c->view.right - c->view.left, vh = c->view.bottom - c->view.top;
    int ox = c->view.left + (w + 2 * m < vw ? (vw - w) / 2 : m - c->sx), oy = c->view.top + (h + 2 * m < vh ? m : m - c->sy); int zx = (x - ox) * 100 / c->zoom, zy = (y - oy) * 100 / c->zoom;
    int best = -1, bd = 1 << 30; for (int i = 0; i < p->n; i++) { PRun *r = &p->r[i]; if (r->kind != 0) continue; int dy = zy < r->y ? r->y - zy : zy > r->y + r->h ? zy - r->y - r->h : 0; int dx = zx < r->x ? r->x - zx : zx > r->x + r->w ? zx - r->x - r->w : 0; int d = dy * 1000 + dx; if (d < bd) { bd = d; best = i; } }
    if (best < 0) return 0; PRun *r = &p->r[best]; int off = zx - r->x; int cc = 0; if (off > 0) { HDC dc = pv_mdc(); HGDIOBJ o = SelectObject(dc, pv_font(r->fh, r->bold, r->mono)); int fit = 0; SIZE z; GetTextExtentExPointW(dc, r->t, r->len, off, &fit, NULL, &z);
        if (fit < r->len) { SIZE a, b; GetTextExtentPoint32W(dc, r->t, fit, &a); GetTextExtentPoint32W(dc, r->t, fit + 1, &b); if (off > (a.cx + b.cx) / 2) fit++; } cc = fit; SelectObject(dc, o); }
    *run = best; *ch = cc; return 1;
}
static WCHAR *pv_selected_text(int whole) {
    PPage *p = pv_page(); if (!p) return NULL; int r0, c0, r1, c1; int hs = pv_sel_order(&r0, &c0, &r1, &c1); if (!hs || whole) { r0 = 0; c0 = 0; r1 = p->n - 1; c1 = 1 << 20; }
    size_t cap = 4096, n = 0; WCHAR *o = (WCHAR *)malloc(cap * sizeof(WCHAR)); int lasty = -1, lastr = -1;
    for (int i = r0; i <= r1 && i < p->n; i++) { PRun *r = &p->r[i]; if (r->kind != 0) continue; int a = i == r0 ? c0 : 0, b = i == r1 ? c1 : r->len; if (a > r->len) a = r->len; if (b > r->len) b = r->len; if (b <= a && !(i > r0 && i < r1)) continue;
        if (n + (b - a) + 4 > cap) { cap = (cap + b - a + 4) * 2; o = (WCHAR *)realloc(o, cap * sizeof(WCHAR)); }
        if (lasty >= 0) { if (r->y > lasty + 2 || r->y + r->h < lastr - 2) o[n++] = '\n'; else if (r->sep) o[n++] = '\t'; } memcpy(o + n, r->t + a, (b - a) * sizeof(WCHAR)); n += b - a; lasty = r->y; lastr = r->y + r->h; }
    o[n] = 0; return o;
}
static void pv_copy(int whole) {
    WCHAR *t = pv_selected_text(whole); if (!t) return; if (!t[0]) { free(t); return; } if (OpenClipboard(S.hwnd)) { EmptyClipboard(); size_t n = (lstrlenW(t) + 1) * sizeof(WCHAR); HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n); if (g) { memcpy(GlobalLock(g), t, n); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); } CloseClipboard(); toast(g_pv.havesel && !whole ? L"Selection copied" : L"Page text copied"); } free(t);
}
/* ---- fonts: TTF family parse + menu ---- */
static int ttf_family(const WCHAR *path, WCHAR *out, int cap) {
    size_t n; u8 *b = read_whole(path, &n, 64u << 20); if (!b || n < 12) { free(b); return 0; } u32 off = 0; if (!memcmp(b, "ttcf", 4)) off = (b[12] << 24) | (b[13] << 16) | (b[14] << 8) | b[15]; if (off + 12 > n) { free(b); return 0; }
    int nt = (b[off + 4] << 8) | b[off + 5]; int ok = 0;
    for (int i = 0; i < nt && off + 12 + 16 * (i + 1) <= n; i++) { u8 *t = b + off + 12 + 16 * i; if (memcmp(t, "name", 4)) continue; u32 to = (t[8] << 24) | (t[9] << 16) | (t[10] << 8) | t[11]; if (to + 6 > n) break; u8 *nm = b + to; int cnt = (nm[2] << 8) | nm[3]; u32 so = to + ((nm[4] << 8) | nm[5]);
        for (int k = 0; k < cnt && to + 6 + 12 * (k + 1) <= n; k++) { u8 *r = nm + 6 + 12 * k; int pid = (r[0] << 8) | r[1], nid = (r[6] << 8) | r[7], len = (r[8] << 8) | r[9]; u32 o2 = so + ((r[10] << 8) | r[11]); if (nid != 1 || o2 + len > n) continue;
            if (pid == 3) { int m = len / 2; if (m > cap - 1) m = cap - 1; for (int j = 0; j < m; j++) out[j] = (b[o2 + 2 * j] << 8) | b[o2 + 2 * j + 1]; out[m] = 0; ok = 1; break; } else if (pid == 1 && !ok) { int m = len; if (m > cap - 1) m = cap - 1; for (int j = 0; j < m; j++) out[j] = b[o2 + j]; out[m] = 0; ok = 1; } } break; }
    free(b); return ok;
}
static void doc_fonts_load(void) {
    for (int i = 0; i < C.doc_fonts.n; i++) if (path_exists(C.doc_fonts.v[i])) AddFontResourceExW(C.doc_fonts.v[i], FR_PRIVATE, 0);
}
static void add_font_file(void) {
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Fonts (*.ttf;*.otf;*.ttc)\0*.ttf;*.otf;*.ttc\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!fm_getopen(&o)) return; if (!AddFontResourceExW(f, FR_PRIVATE, 0)) { toast(L"Could not load that font file"); return; } if (sl_find(&C.doc_fonts, f) < 0) sl_add(&C.doc_fonts, f);
    WCHAR fam[64]; if (ttf_family(f, fam, 64)) { scpy(C.doc_font, 64, fam); } pv_font_reset(); cfg_save(); preview_update(); toast(L"Font added and selected");
}
static WCHAR g_fontnames[260][40]; static int g_nfonts;
static int CALLBACK fontenum_cb(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD ty, LPARAM lp) { (void)tm; (void)ty; (void)lp; if (lf->lfFaceName[0] == '@' || g_nfonts >= 260) return 1;
    for (int i = 0; i < g_nfonts; i++) if (!lstrcmpW(g_fontnames[i], lf->lfFaceName)) return 1; lstrcpynW(g_fontnames[g_nfonts++], lf->lfFaceName, 40); return 1; }
static int font_menu(int sx, int sy) {
    g_nfonts = 0; HDC dc = GetDC(NULL); LOGFONTW lf; memset(&lf, 0, sizeof lf); lf.lfCharSet = DEFAULT_CHARSET; EnumFontFamiliesExW(dc, &lf, (FONTENUMPROCW)fontenum_cb, 0, 0); ReleaseDC(NULL, dc);
    PMenu *m = pm_new(); pm_head(m, L"Document font"); pm_radio(m, 8999, L"Default (Segoe UI)", !C.doc_font[0], 1);
    static const WCHAR *common[] = { L"Segoe UI", L"Arial", L"Times New Roman", L"Calibri", L"Cambria", L"Georgia", L"Verdana", L"Tahoma", L"Nirmala UI", L"Mangal", L"Kokila", L"Noto Sans", L"DejaVu Sans", L"Courier New" };
    int idx = 0; for (int i = 0; i < 14; i++) if (font_available(common[i])) { pm_radio(m, 9000 + i, common[i], wieq(C.doc_font, common[i]), 1); idx++; }
    if (C.doc_fonts.n) { pm_sep(m); pm_head(m, L"Your font files"); for (int i = 0; i < C.doc_fonts.n && i < 30; i++) { WCHAR fam[64]; if (!ttf_family(C.doc_fonts.v[i], fam, 64)) lstrcpyW(fam, base_name(C.doc_fonts.v[i])); pm_radio(m, 9100 + i, fam, wieq(C.doc_font, fam), 1); } }
    pm_sep(m); PMenu *all = pm_sub(m, L"All installed fonts"); for (int i = 0; i < g_nfonts; i++) pm_radio(all, 9300 + i, g_fontnames[i], wieq(C.doc_font, g_fontnames[i]), 1);
    pm_sep(m); pm_add(m, 9999, L"Add font file...", 0, 1);
    int r = pm_track(m, sx, sy); pm_free(m); if (!r) return 0;
    if (r == 8999) C.doc_font[0] = 0; else if (r == 9999) { add_font_file(); return 1; }
    else if (r >= 9000 && r < 9100) scpy(C.doc_font, 64, common[r - 9000]); else if (r >= 9100 && r < 9300) { WCHAR fam[64]; int i = r - 9100; if (ttf_family(C.doc_fonts.v[i], fam, 64)) scpy(C.doc_font, 64, fam); }
    else if (r >= 9300 && r - 9300 < g_nfonts) scpy(C.doc_font, 64, g_fontnames[r - 9300]);
    pv_font_reset(); cfg_save(); preview_update(); return 1;
}
/* ---- fullscreen window ---- */
static void pv_open_full(void);
static void pv_close_full(void) { if (g_fullwnd) { HWND w = g_fullwnd; g_fullwnd = NULL; g_pc_full.hw = NULL; vid_close(); DestroyWindow(w); if (g_viewer) { DestroyWindow(S.hwnd); return; } SetForegroundWindow(S.hwnd); preview_update(); redraw(); } }
static void pv_size_menu(int sx, int sy) {
    if (g_pv_cls < 0) { toast(L"Select a previewable file"); return; } int *pz[8] = { &C.pvsz0, &C.pvsz1, &C.pvsz2, &C.pvsz3, &C.pvsz4, &C.pvsz5, &C.pvsz6, &C.pvsz7 }; static const WCHAR *cn[8] = { L"text", L"image", L"video/audio", L"PDF", L"Word", L"Excel", L"PowerPoint", L"archive" };
    PMenu *m = pm_new(); WCHAR h[80]; wfmt(h, 80, L"Preview size for %ls files", cn[g_pv_cls]); pm_head(m, h); static const WCHAR *nm[4] = { L"Min (narrow panel)", L"Mid", L"Large", L"Full screen" };
    for (int i = 0; i < 4; i++) pm_radio(m, 1 + i, nm[i], *pz[g_pv_cls] == i, 1); pm_sep(m); pm_add(m, 10, L"Drag the divider to resize the panel", 0, 0);
    int r = pm_track(m, sx, sy); pm_free(m); if (r >= 1 && r <= 4) { *pz[g_pv_cls] = r - 1; g_pv_override = 0; cfg_save(); if (r == 4) pv_open_full(); else { redraw(); } }
}
static void pv_do_btn(PVC *c, int id, int sx, int sy) {
    PV *v = &g_pv; switch (id) {
    case PB_PREV: pv_goto(c, v->cur - 1); break; case PB_NEXT: pv_goto(c, v->cur + 1); break;
    case PB_ZOUT: pv_set_zoom(c, c->zoom * 4 / 5, (c->view.left + c->view.right) / 2, (c->view.top + c->view.bottom) / 2); break; case PB_ZIN: pv_set_zoom(c, c->zoom * 5 / 4 + 1, (c->view.left + c->view.right) / 2, (c->view.top + c->view.bottom) / 2); break;
    case PB_FIT: pv_fit(c); break; case PB_FITPAGE: pv_fit_ex(c, 1); break; case PB_LOADBIG: PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(CMD_LOADBIG, 0), 0); break; case PB_ROTL: c->rot = (c->rot + 3) & 3; pv_fit(c); break; case PB_ROTR: c->rot = (c->rot + 1) & 3; pv_fit(c); break;
    case PB_FONT: font_menu(sx, sy); break; case PB_COPY: pv_copy(0); break; case PB_ALL: { PPage *p = pv_page(); if (p && p->n) { v->havesel = 1; v->a_run = 0; v->a_ch = 0; v->b_run = p->n - 1; v->b_ch = p->r[p->n - 1].len; } break; }
    case PB_FULL: pv_open_full(); break; case PB_SIZE: pv_size_menu(sx, sy); break;
    case PB_EXTRACT: PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(CMD_EXTRACT_MENU, 0), 0); break;
    case PB_ASSOC: { const WCHAR *e = PathFindExtensionW(v->path); WCHAR l1[120], ex[40]; scpy(ex, 40, *e ? e : L"(none)"); PMenu *m = pm_new(); wfmt(l1, 120, L"Choose the app that previews %ls files...", ex); pm_add(m, CMD_PV_ASSOC, l1, 0, *e != 0); WCHAR pa[MAX_PATH]; pm_add(m, CMD_PV_UNASSOC, L"Back to the built-in preview", 0, pv_user_app(v->path, pa)); popup_at(m, g_mx, g_my); pm_free(m); break; }
    case PB_OPENEXT: { if (ext_in(v->path, PV_VIDEO)) { vid_close(); play_external(v->path); break; } Item tmp; memset(&tmp, 0, sizeof tmp); scpy(tmp.path, MAX_PATH, v->path); open_item(&tmp); break; }
    case PB_PLAY: vid_toggle(); break; case PB_STOP: vid_stop(); break; case PB_BACK10: vid_poll(); vid_seek((int)g_vid.pos - 10000); break; case PB_FWD10: vid_poll(); vid_seek((int)g_vid.pos + 10000); break;
    }
    pv_clamp(c); pv_ctx_redraw(c);
}
static void pv_ctx_redraw(PVC *c) { if (c->full && c->hw) InvalidateRect(c->hw, NULL, FALSE); else redraw(); }
static int pv_sbdrag_calc(PVC *c, int vert, int pos) {
    int w, h; pv_dims(c, &w, &h); int m = px(10); const RECT *sb = vert ? &c->vsb : &c->hsb; int content = (vert ? h : w) + 2 * m, view = vert ? c->view.bottom - c->view.top : c->view.right - c->view.left; int len = vert ? sb->bottom - sb->top : sb->right - sb->left;
    int tl = (int)((double)len * view / content); if (tl < px(24)) tl = px(24); int rng = len - tl; if (rng <= 0) return 0; int p = pos - c->dragoff - (vert ? sb->top : sb->left); if (p < 0) p = 0; if (p > rng) p = rng; return (int)((double)p / rng * (content - view));
}
/* returns 1 when the click was handled */
static int pv_click(PVC *c, int x, int y, int sx, int sy) {
    PV *v = &g_pv; if (c->full && in_rect(&c->closeb, x, y)) { pv_close_full(); return 1; }
    for (int i = 0; i < c->nb; i++) if (in_rect(&c->b[i].r, x, y)) { pv_do_btn(c, c->b[i].id, sx, sy); return 1; }
    if (v->kind == PK_MEDIA) {
        if (c->mc.right > c->mc.left) { int bs = px(c->full ? 34 : 30), gap = px(4), by = c->mc.bottom - bs; int ids[5] = { PB_PLAY, PB_STOP, PB_BACK10, PB_FWD10, PB_OPENEXT };
            for (int i = 0; i < 5; i++) { RECT b = { c->mc.left + i * (bs + gap), by, c->mc.left + i * (bs + gap) + bs, by + bs }; if (in_rect(&b, x, y)) { pv_do_btn(c, ids[i], sx, sy); return 1; } }
            if (in_rect(&c->seek, x, y) && g_vid.len > 0) { double f = (double)(x - c->seek.left) / (c->seek.right - c->seek.left); vid_seek((int)(f * g_vid.len)); pv_ctx_redraw(c); return 1; } }
        return in_rect(&c->body, x, y);
    }
    if (in_rect(&c->vsb, x, y)) { int w, h; pv_dims(c, &w, &h); int m = px(10), content = h + 2 * m, view = c->view.bottom - c->view.top, len = c->vsb.bottom - c->vsb.top; int tl = (int)((double)len * view / content); if (tl < px(24)) tl = px(24);
        int mx = content - view, ty = c->vsb.top + (mx > 0 ? (int)((double)c->sy / mx * (len - tl)) : 0); if (y >= ty && y < ty + tl) { c->dragv = 1; c->dragoff = y - ty; } else { c->sy += y < ty ? -view : view; pv_clamp(c); } pv_ctx_redraw(c); return 1; }
    if (in_rect(&c->hsb, x, y)) { int w, h; pv_dims(c, &w, &h); int m = px(10), content = w + 2 * m, view = c->view.right - c->view.left, len = c->hsb.right - c->hsb.left; int tl = (int)((double)len * view / content); if (tl < px(24)) tl = px(24);
        int mx = content - view, tx = c->hsb.left + (mx > 0 ? (int)((double)c->sx / mx * (len - tl)) : 0); if (x >= tx && x < tx + tl) { c->dragh = 1; c->dragoff = x - tx; } else { c->sx += x < tx ? -view : view; pv_clamp(c); } pv_ctx_redraw(c); return 1; }
    if (in_rect(&c->view, x, y) && v->npg && (v->kind == PK_DOC || v->kind == PK_TEXT || v->kind == PK_ARCHIVE)) { int r, ch; if (pv_hit(c, x, y, &r, &ch)) { v->havesel = 1; v->a_run = v->b_run = r; v->a_ch = v->b_ch = ch; v->selecting = 1; c->selecting = 1; pv_ctx_redraw(c); } return 1; }
    return in_rect(&c->body, x, y) || in_rect(&c->hdr, x, y);
}
static int pv_move(PVC *c, int x, int y) {
    if (c->dragv) { c->sy = pv_sbdrag_calc(c, 1, y); pv_clamp(c); pv_ctx_redraw(c); return 1; } if (c->dragh) { c->sx = pv_sbdrag_calc(c, 0, x); pv_clamp(c); pv_ctx_redraw(c); return 1; }
    if (c->selecting) { int r, ch; if (y < c->view.top) { c->sy -= px(20); pv_clamp(c); } else if (y > c->view.bottom) { c->sy += px(20); pv_clamp(c); } if (pv_hit(c, x < c->view.left ? c->view.left : x, y < c->view.top ? c->view.top : y > c->view.bottom ? c->view.bottom - 2 : y, &r, &ch)) { g_pv.b_run = r; g_pv.b_ch = ch; } pv_ctx_redraw(c); return 1; }
    return 0;
}
static int pv_up(PVC *c) { int was = c->dragv || c->dragh || c->selecting; c->dragv = c->dragh = 0; if (c->selecting) { c->selecting = 0; g_pv.selecting = 0; if (g_pv.a_run == g_pv.b_run && g_pv.a_ch == g_pv.b_ch) g_pv.havesel = 0; } return was; }
static int pv_wheel(PVC *c, int d, int ctrl, int x, int y) {
    if (g_pv.kind == PK_MEDIA || !g_pv.npg) return 0; if (ctrl) { pv_set_zoom(c, d > 0 ? c->zoom * 11 / 10 + 1 : c->zoom * 10 / 11, x, y); }
    else if (GetKeyState(VK_SHIFT) < 0) c->sx -= d * px(60) / 120; else c->sy -= d * px(60) / 120; pv_clamp(c); pv_ctx_redraw(c); return 1;
}
static void pv_key(PVC *c, WPARAM vk) {
    int ctrl = GetKeyState(VK_CONTROL) < 0, vh = c->view.bottom - c->view.top;
    switch (vk) { case VK_UP: c->sy -= px(40); break; case VK_DOWN: c->sy += px(40); break; case VK_LEFT: c->sx -= px(40); break; case VK_RIGHT: c->sx += px(40); break;
    case VK_PRIOR: if (c->sy <= 0) pv_goto(c, g_pv.cur - 1); else c->sy -= vh - px(20); break; case VK_NEXT: { int w, h; pv_dims(c, &w, &h); if (c->sy + vh >= h) pv_goto(c, g_pv.cur + 1); else c->sy += vh - px(20); break; }
    case VK_HOME: c->sy = 0; break; case VK_END: c->sy = 1 << 28; break; case VK_OEM_PLUS: case VK_ADD: pv_do_btn(c, PB_ZIN, 0, 0); return; case VK_OEM_MINUS: case VK_SUBTRACT: pv_do_btn(c, PB_ZOUT, 0, 0); return;
    case 'C': if (ctrl) pv_copy(0); return; case 'A': if (ctrl) pv_do_btn(c, PB_ALL, 0, 0); return; case '0': if (ctrl) pv_fit(c); break; case VK_SPACE: if (g_pv.kind == PK_MEDIA) vid_toggle(); break; default: return; }
    pv_clamp(c); pv_ctx_redraw(c);
}
static LRESULT CALLBACK full_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    PVC *c = &g_pc_full;
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: if (wp != SIZE_MINIMIZED) InvalidateRect(h, NULL, FALSE); return 0;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc); HDC m = CreateCompatibleDC(dc); HBITMAP b = CreateCompatibleBitmap(dc, rc.right, rc.bottom); HGDIOBJ ob = SelectObject(m, b);
        RECT all = rc; fillr(m, &all, S.pal.bg); pv_layout(c, rc, 1); WCHAR meta[200], sz[32], dt[40]; fmt_bytes(S.prev.size, sz, 32); fmt_date(&S.prev.mt, dt, 40); wfmt(meta, 200, L"%ls - %ls - %ls   (Esc or X to close)", S.prev.type, sz, dt);
        pv_paint(m, c, base_name(S.prev.path), meta); if (g_vid.open && g_vid.video) { RECT vr = c->view; vid_place(&vr); }
        BitBlt(dc, 0, 0, rc.right, rc.bottom, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(b); DeleteDC(m); EndPaint(h, &ps); return 0; }
    case WM_LBUTTONDOWN: { POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ClientToScreen(h, &pt); SetFocus(h); pv_click(c, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), pt.x, pt.y + px(36)); if (c->selecting || c->dragv || c->dragh) SetCapture(h); return 0; }
    case WM_LBUTTONUP: if (pv_up(c)) { ReleaseCapture(); InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_MOUSEMOVE: g_fmx = GET_X_LPARAM(lp); g_fmy = GET_Y_LPARAM(lp); if (!pv_move(c, g_fmx, g_fmy)) { static int k; int nk = (in_rect(&c->closeb, g_fmx, g_fmy) ? 1 : 0); if (nk != k) { k = nk; InvalidateRect(h, NULL, FALSE); } } return 0;
    case WM_MOUSEWHEEL: { POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt); pv_wheel(c, GET_WHEEL_DELTA_WPARAM(wp), (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0, pt.x, pt.y); return 0; }
    case WM_KEYDOWN: if (wp == VK_ESCAPE) { PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(CMD_PVCLOSE, 0), 0); return 0; } pv_key(c, wp); return 0;
    case WM_COMMAND: if (LOWORD(wp) == PB_PLAY + 5000) vid_toggle(); return 0;
    case WM_APP_VFRAME: { MFV *mv = (MFV *)lp; if (mv && mv == g_mfv) { mv->pending = 0; InvalidateRect(h, NULL, FALSE); } return 0; }
    case WM_TIMER: if (wp == TIMER_VID) { vid_poll(); InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_CLOSE: PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(CMD_PVCLOSE, 0), 0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void pv_open_full(void) {
    if (g_fullwnd || g_pv.kind < PK_TEXT || g_pv.kind == PK_ERROR || g_pv.kind == PK_LOADING || g_pv.kind == PK_APP) return;
    static int reg; if (!reg) { reg = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = full_proc; wc.hInstance = GetModuleHandleW(NULL); wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1)); wc.lpszClassName = L"WinShellFM.Full"; RegisterClassExW(&wc); }
    MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromWindow(S.hwnd, MONITOR_DEFAULTTONEAREST), &mi); RECT r = mi.rcMonitor; int media = g_pv.kind == PK_MEDIA; vid_close();
    WCHAR ttl[320]; scpy(ttl, 320, L"Details");
    if (g_viewer) { RECT wa = mi.rcWork; int ww = (wa.right - wa.left) * 85 / 100, hh = (wa.bottom - wa.top) * 88 / 100; r.left = wa.left + ((wa.right - wa.left) - ww) / 2; r.top = wa.top + ((wa.bottom - wa.top) - hh) / 2; r.right = r.left + ww; r.bottom = r.top + hh; wfmt(ttl, 320, L"%ls - Files Viewer", base_name(S.prev.path)); }
    g_fullwnd = CreateWindowExW(g_viewer ? 0 : WS_EX_TOPMOST, L"WinShellFM.Full", ttl, g_viewer ? (WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN) : (WS_POPUP | WS_CLIPCHILDREN), r.left, r.top, r.right - r.left, r.bottom - r.top, g_viewer ? NULL : S.hwnd, NULL, GetModuleHandleW(NULL), NULL); if (!g_fullwnd) return;
    g_pc_full.hw = g_fullwnd; g_pc_full.zoom = 100; g_pc_full.rot = 0; g_pc_full.sx = g_pc_full.sy = 0; g_pc_full.fit_pending = 1; g_pc_full.full = 1;
    if (media) { RECT a = { 0, 0, 16, 16 }; vid_open(S.prev.path, g_fullwnd, &a, !pv_is_audio(S.prev.path)); }
    ShowWindow(g_fullwnd, SW_SHOW); SetForegroundWindow(g_fullwnd); SetFocus(g_fullwnd); InvalidateRect(g_fullwnd, NULL, FALSE);
}

/* ========================================================================== */
/* LAYOUT                                                                     */
/* ========================================================================== */
typedef struct {
    RECT caption, capbtn[3], ribtabs, ribtab[10], ribcol, strip, navbar, tabs, nav, content, preview, split, status, hdr, body, sb;
    RECT back, fwd, up, refresh, menu, addr, search, sub, sdrop, osb, cmdb, setb, views[3]; int capkind, has_strip;
} Lay;
static Lay LY;
static int g_nav_dirty = 1, g_maxed;
static RECT g_tabr[FM_MAXTABS], g_tabplus, g_rb[64]; static int g_rb_id[64], g_nrb, g_strip_off;
static const WCHAR *RIB_TABS[10] = { L"File", L"Home", L"Share", L"View", L"Style & Look", L"Tools", L"Computer", L"Games", L"Winlator Backup", L"Icons & Shortcuts" };
#define RIB_N 10
static int g_tdk, g_tdp = -1, g_td, g_tdto = -1, g_tdx;   /* drag-to-reorder of tabs: kind (1 folder tab, 2 menu tab), pending index, dragging, drop position, start x */
static int rib_id_at(int pos) { return pos >= 0 && pos < RIB_N && C.rib_ord[pos] >= '0' && C.rib_ord[pos] < '0' + RIB_N ? C.rib_ord[pos] - '0' : pos; }
static void rib_fix_order(void) {   /* the stored order must be a permutation of all tab ids (new tabs are appended) */
    WCHAR o[16]; int n = 0; int seen[RIB_N]; memset(seen, 0, sizeof seen);
    for (int i = 0; C.rib_ord[i] && n < RIB_N; i++) { int d = C.rib_ord[i] - '0'; if (d >= 0 && d < RIB_N && !seen[d]) { seen[d] = 1; o[n++] = (WCHAR)('0' + d); } }
    for (int d = 0; d < RIB_N; d++) if (!seen[d]) o[n++] = (WCHAR)('0' + d); o[n] = 0; if (wcscmp(o, C.rib_ord)) scpy(C.rib_ord, 16, o);
}
static int rib_pos_of(int id) { for (int q = 0; q < RIB_N; q++) if (rib_id_at(q) == id) return q; return id; }
static void rib_move(int id, int to) {
    int from = rib_pos_of(id); if (from == to || to < 0 || to >= RIB_N) return; WCHAR c = C.rib_ord[from];
    if (to < from) for (int i = from; i > to; i--) C.rib_ord[i] = C.rib_ord[i - 1]; else for (int i = from; i < to; i++) C.rib_ord[i] = C.rib_ord[i + 1]; C.rib_ord[to] = c;
}
static const WCHAR *rib_name(int i);
static void draw_thispc(HDC dc);
static COLORREF lay_col(const WCHAR *id, COLORREF def);
static void lay_draw_launchers(HDC dc);
static void lay_overlay(HDC dc, int W, int H);
static void lay_paint_widgets(HDC dc);
static void paint_drive(HDC dc, int x, int y, int s, COLORREF col);
static int draw_custom_icon2(HDC dc, const Item *it, int x, int y, int s);
static int draw_icon_file(HDC dc, const WCHAR *f, int x, int y, int s);
static void paint_ext_icon(HDC dc, const WCHAR *path, int x, int y, int s, int u);
static void cicons_flush(void);
static void lay_apply(Lay *L, int W, int H);
static void fr_apply(Lay *L, int W, int H);
static const char *fr_zorder(void);
static int lay_dh(const WCHAR *id);
static int lay_dw(const WCHAR *id);
static int pc_geom(int *cw, int *ch, int *per);
static RECT pc_rect(int vi);
static int pc_total_h(void);
static int view_mode(void) { Tab *t = curtab(); if (!t->path[0]) return C.pc_tiles ? 3 : 0; return !wcscmp(C.view, L"icons") ? 1 : !wcscmp(C.view, L"tiles") ? 2 : 0; }
static int tw_(const WCHAR *s, HFONT f) { HDC dc = pv_mdc(); HGDIOBJ o = SelectObject(dc, f ? f : S.font); SIZE z; GetTextExtentPoint32W(dc, s, lstrlenW(s), &z); SelectObject(dc, o); return z.cx; }
static int cap_kind(const Style *st) {
    const WCHAR *k = st->key; if (!wcscmp(k, L"macos")) return 1; if (!wcscmp(k, L"ubuntu") || !wcscmp(k, L"zorin") || !wcscmp(k, L"mint") || !wcscmp(k, L"chromeos") || !wcscmp(k, L"neon")) return 2;
    if (!wcscmp(k, L"total") || !wcscmp(k, L"mc") || !wcscmp(k, L"haiku") || !wcscmp(k, L"opus")) return 3; return 0;
}
static int eff_pv_width(void) { return (C.pv_same || g_pv_override) ? C.preview_width : (g_pv_cls >= 0 ? pv_width_for(g_pv_cls) : C.preview_width); }
static int rb_count(int tab, int *ids, const WCHAR **lab);
static int lay_arr(const Style *st) { const WCHAR *k = st->key; if (!wcscmp(k, L"macos") || !wcscmp(k, L"chromeos") || !wcscmp(k, L"ubuntu")) return 3; if (!wcscmp(k, L"zorin") || !wcscmp(k, L"mint") || !wcscmp(k, L"xfce")) return 1; if (!wcscmp(k, L"total") || !wcscmp(k, L"mc") || !wcscmp(k, L"opus") || !wcscmp(k, L"haiku") || !wcscmp(k, L"neon")) return 2; return 0; }
static void do_layout(int W, int H) {
    const Style *st = cur_style(); Lay *L = &LY; memset(L, 0, sizeof *L); int y = 0; L->capkind = cap_kind(st);
    int ch = px(L->capkind == 2 ? 38 : L->capkind == 1 ? 30 : 32); L->caption = (RECT){ 0, 0, W, ch }; y = ch;
    int bw = px(L->capkind == 0 ? 46 : L->capkind == 3 ? 26 : 24);
    if (L->capkind == 1) { int d = px(13); for (int i = 0; i < 3; i++) L->capbtn[i] = (RECT){ px(12) + i * px(21), ch / 2 - d / 2, px(12) + i * px(21) + d, ch / 2 + d / 2 }; }
    else if (L->capkind == 0) { for (int i = 0; i < 3; i++) L->capbtn[i] = (RECT){ W - bw * (3 - i), 0, W - bw * (2 - i), ch - (g_maxed ? 0 : 1) }; }
    else { int g = px(6), d = L->capkind == 2 ? px(24) : px(22); for (int i = 0; i < 3; i++) L->capbtn[i] = (RECT){ W - px(10) - (d + g) * (3 - i) + g, ch / 2 - d / 2, W - px(10) - (d + g) * (3 - i) + g + d, ch / 2 + d / 2 }; }
    int rh = px(28); L->ribtabs = (RECT){ 0, y, W, y + rh }; int x = px(8);
    rib_fix_order(); for (int q = 0; q < RIB_N; q++) { int i = rib_id_at(q); int w = tw_(rib_name(i), S.font) + px(22); L->ribtab[i] = (RECT){ x, y + 2, x + w, y + rh }; x += w + px(2); }
    L->ribcol = (RECT){ W - px(30), y + 2, W - px(4), y + rh - 2}; y += rh;
    int sth = 0; if (C.ribbon_open) { L->has_strip = 1; sth = px(68) + lay_dh(L"strip"); if (sth < px(30)) sth = px(30); }
    int th = st->layout == LAY_HEADER ? px(st->cap_h_fm) : px(st->tool_h); if (th < px(38)) th = px(38); th += lay_dh(L"navbar"); if (th < px(30)) th = px(30); int tbh = TABS_ON() ? px(28) : 0;
    { const WCHAR *bo = C.band_ord; if (lstrlenW(bo) != 3 || !wcschr(bo, 'S') || !wcschr(bo, 'N') || !wcschr(bo, 'T')) bo = L"SNT";   /* order of strip / toolbar / tab bar (layout editor: drag a band up or down) */
      for (int k = 0; k < 3; k++) { if (bo[k] == 'S' && sth) { L->strip = (RECT){ 0, y, W, y + sth }; y += sth; } else if (bo[k] == 'N') { L->navbar = (RECT){ 0, y, W, y + th }; y += th; } else if (bo[k] == 'T' && tbh) { L->tabs = (RECT){ 0, y, W, y + tbh }; y += tbh; } } }
    int sh = px(st->status_h) + lay_dh(L"status"); if (sh < px(20)) sh = px(20); int bottom = H - sh; if (bottom < y) bottom = y; L->status = (RECT){ 0, bottom, W, H };
    int navw = px(st->nav_w) + lay_dw(L"nav"); if (navw > W / 3) navw = W / 3; if (navw < px(90)) navw = px(90); int pw = 0;
    if (C.show_preview) { pw = px(eff_pv_width()); if (pw > W - navw - px(280)) pw = W - navw - px(280); if (pw < px(140)) pw = 0; }
    { int rx0, rx1; if (C.nav_right) { rx1 = W - navw; rx0 = 0; L->nav = (RECT){ rx1, y, W, bottom }; } else { rx0 = navw; rx1 = W; L->nav = (RECT){ 0, y, navw, bottom }; }
      if (C.pv_dock == 2 && pw) { int ph = pw; if (ph > (bottom - y) * 2 / 3) ph = (bottom - y) * 2 / 3; if (ph < px(100)) ph = 0;   /* preview docked at the bottom */
          if (ph) { L->content = (RECT){ rx0, y, rx1, bottom - ph }; L->preview = (RECT){ rx0, bottom - ph, rx1, bottom }; L->split = (RECT){ rx0, bottom - ph - px(3), rx1, bottom - ph + px(3) }; } else L->content = (RECT){ rx0, y, rx1, bottom }; }
      else if (C.pv_dock == 1 && pw) { L->preview = (RECT){ rx0, y, rx0 + pw, bottom }; L->content = (RECT){ rx0 + pw, y, rx1, bottom }; L->split = (RECT){ rx0 + pw - px(3), y, rx0 + pw + px(3), bottom }; }
      else { L->content = (RECT){ rx0, y, rx1 - pw, bottom }; L->preview = (RECT){ rx1 - pw, y, rx1, bottom }; if (pw) L->split = (RECT){ rx1 - pw - px(3), y, rx1 - pw + px(3), bottom }; } }
    int bh = px(st->tb_btn), fh = px(st->field_h), gap = px(st->tb_gap), cy = (L->navbar.top + L->navbar.bottom) / 2;
    { static const char *ARR[4] = { "BAST", "TBAS", "BSAT", "BATS" }; const char *ord = ARR[lay_arr(st)]; int gb = 4 * bh + 3 * gap, sw = px(st->search_w) + px(60), fixed = 0, ng = 0;
      for (const char *c = ord; *c; c++) { fixed += *c == 'S' ? sw : (*c == 'A' ? 0 : gb); ng++; } int flex = W - px(16) - fixed - (ng - 1) * gap * 2; if (flex < px(140)) { sw -= px(140) - flex; if (sw < px(120)) sw = px(120); flex = px(140); }
      int x = px(8); RECT *bg[4] = { &L->back, &L->fwd, &L->up, &L->refresh }, *tg[4] = { &L->osb, &L->cmdb, &L->setb, &L->menu };
      for (const char *c = ord; *c; c++) {
          if (*c == 'B' || *c == 'T') { RECT **g = *c == 'B' ? (RECT **)bg : (RECT **)tg; for (int i = 0; i < 4; i++) { *g[i] = (RECT){ x, cy - bh / 2, x + bh, cy - bh / 2 + bh }; x += bh + gap; } x -= gap; }
          else if (*c == 'A') { L->addr = (RECT){ x, cy - fh / 2, x + flex, cy - fh / 2 + fh }; x += flex; }
          else { L->search = (RECT){ x, cy - fh / 2, x + sw, cy - fh / 2 + fh }; x += sw; }
          x += gap * 2; }
      L->sdrop = (RECT){ L->search.right - fh * 7 / 10 - px(2), L->search.top, L->search.right - px(2), L->search.bottom }; int subw = tw_(L"Sub", S.font_small) + px(26); L->sub = (RECT){ L->sdrop.left - subw, L->search.top, L->sdrop.left, L->search.bottom }; }
    int det = view_mode() == 0, sbw = px(st->sb_w); if (sbw < px(10)) sbw = px(10); int hh = det ? px(st->hdr_h) : 0;
    L->hdr = (RECT){ L->content.left, L->content.top, L->content.right, L->content.top + hh }; L->body = (RECT){ L->content.left, L->content.top + hh, L->content.right - sbw, bottom }; L->sb = (RECT){ L->content.right - sbw, L->body.top, L->content.right, bottom };
    lay_apply(L, W, H); fr_apply(L, W, H);
    { int sh2 = L->status.bottom - L->status.top; int vb = sh2 - px(4); if (vb < px(18)) vb = px(18); for (int i = 0; i < 3; i++) L->views[i] = (RECT){ L->status.right - px(10) - vb * (3 - i), L->status.top + (sh2 - vb) / 2, L->status.right - px(10) - vb * (2 - i), L->status.top + (sh2 - vb) / 2 + vb }; (void)sh; }
}
static int gutter(void) { return (view_mode() == 0 && C.checkboxes) ? px(26) : 0; }
static void col_x(int bw, int c[5]) {
    if (bw - px(C.drag_margin) > px(420)) bw -= px(C.drag_margin);   /* list mode keeps a blank strip on the right for drag-selecting */
    int date = px(150), typ = px(curtab()->searching ? 230 : 130), size = px(90); int name = bw - date - typ - size; if (name < px(160)) name = px(160);
    c[0] = 0; c[1] = name; c[2] = name + date; c[3] = name + date + typ; c[4] = name + date + typ + size;
}
#define GGAP() px(C.grid_gap < 0 ? 0 : C.grid_gap > 60 ? 60 : C.grid_gap)   /* space between items in icons / tiles view */
#define GPAD() px(C.grid_pad < 0 ? 0 : C.grid_pad > 80 ? 80 : C.grid_pad)   /* space left of (and above) the list in icons / tiles view */
static int cell_geom(int *cw, int *chh, int *per) {
    int bw = LY.body.right - LY.body.left; int m = view_mode(); if (m == 3) return pc_geom(cw, chh, per); if (m == 1) { *cw = px(C.icon_size * 1.5 + 30); *chh = px(C.icon_size + 52); } else { *cw = px(230); *chh = px(58); }
    *cw += GGAP() - px(4); *chh += GGAP() - px(4);   /* cell pitch = item + the gap you chose (the drawn item keeps its size) */
    *per = (bw - 2 * GPAD() - px(C.drag_margin) + GGAP()) / *cw; if (*per < 1) *per = 1; return m;
}
static int total_h(void) { Tab *t = curtab(); int m = view_mode(); if (m == 3) return pc_total_h(); if (m == 0) return t->nv * px(cur_style()->row_h) + px(4) + px(C.drag_margin); int cw, ch, per; cell_geom(&cw, &ch, &per); return ((t->nv + per - 1) / per) * ch + 2 * GPAD() + px(C.drag_margin); }
static void clamp_scroll(void) { Tab *t = curtab(); int vh = LY.body.bottom - LY.body.top, mx = total_h() - vh; if (mx < 0) mx = 0; if (t->scroll > mx) t->scroll = mx; if (t->scroll < 0) t->scroll = 0; }
static RECT item_rect(int i) {
    Tab *t = curtab(); int m = view_mode(); RECT r; int sc = t->scroll; if (m == 3) { r = pc_rect(i); OffsetRect(&r, 0, -sc); return r; }
    if (m == 0) { int rh = px(cur_style()->row_h); int rt = LY.body.right; if (LY.body.right - LY.body.left - px(C.drag_margin) > px(420)) rt -= px(C.drag_margin); r = (RECT){ LY.body.left, LY.body.top + i * rh - sc, rt, LY.body.top + (i + 1) * rh - sc }; return r; }
    int cw, ch, per; cell_geom(&cw, &ch, &per); int col = i % per, row = i / per; r.left = LY.body.left + GPAD() + col * cw; r.top = LY.body.top + GPAD() + row * ch - sc; r.right = r.left + cw - GGAP(); r.bottom = r.top + ch - GGAP(); return r;
}
static int hit_item(int x, int y) {
    Tab *t = curtab(); if (!in_rect(&LY.body, x, y)) return -1; int m = view_mode(), vi;
    if (m == 3) { for (int i = 0; i < t->nv; i++) { RECT r = item_rect(i); if (in_rect(&r, x, y)) return i; } return -1; }
    if (m == 0) { RECT r0 = item_rect(0); if (x >= r0.right) return -1; vi = (y - LY.body.top + t->scroll) / px(cur_style()->row_h); }
    else { int cw, ch, per; cell_geom(&cw, &ch, &per); if (x < LY.body.left + GPAD() || y < LY.body.top + GPAD() - t->scroll) return -1; int col = (x - LY.body.left - GPAD()) / cw, row = (y - LY.body.top - GPAD() + t->scroll) / ch; if (col >= per || col < 0 || row < 0) return -1; vi = row * per + col; }
    if (vi < 0 || vi >= t->nv) return -1; if (m != 0) { RECT r = item_rect(vi); if (!in_rect(&r, x, y)) return -1; } return vi;
}
static RECT check_rect(int vi) {
    RECT r = item_rect(vi); int s = px(16); if (view_mode() == 0) return (RECT){ r.left + px(5), (r.top + r.bottom) / 2 - s / 2, r.left + px(5) + s, (r.top + r.bottom) / 2 + s / 2 };
    int m2 = px(4); return (RECT){ r.right - s - m2, r.top + m2, r.right - m2, r.top + m2 + s };
}
static void ensure_visible(int vi) {
    Tab *t = curtab(); if (vi < 0 || vi >= t->nv) return; RECT r = item_rect(vi);
    if (r.top < LY.body.top) t->scroll -= LY.body.top - r.top; else if (r.bottom > LY.body.bottom) t->scroll += r.bottom - LY.body.bottom; clamp_scroll();
}
/* ---- nav model with tree ---- */
static SL g_tree_open;   /* folders shown expanded */
static SL g_tree_user;   /* the ones YOU expanded with the arrow (only these are ever scanned); the others are just the path to the open folder */
static int g_nav_cur_blk;
static void nav_add(const WCHAR *label, const WCHAR *path, int root, int glyph, int sect, int depth, int exp) {
    if (S.nnav == S.ncap_nav) { S.ncap_nav = S.ncap_nav ? S.ncap_nav * 2 : 64; S.nav = (NavEnt *)realloc(S.nav, S.ncap_nav * sizeof(NavEnt)); }
    NavEnt *e = &S.nav[S.nnav++]; scpy(e->label, MAX_PATH, label); scpy(e->path, MAX_PATH, path); e->root = root; e->glyph = glyph; e->sect = sect; e->depth = depth; e->exp = exp; e->blk = g_nav_cur_blk;
}
static int cmp_wstr(const void *a, const void *b) { return lstrcmpiW(*(WCHAR *const *)a, *(WCHAR *const *)b); }
static int g_nav_reveal;
/* The navigation tree used to scan folders inside WM_PAINT every time you opened a folder (a freeze of seconds on Wine / Android storage).
   Now: the only folder that is read is the one you open. The tree gets that listing for free (read_dir), the path above it is drawn from the address alone,
   and a folder is scanned for the tree only when you click its arrow (cached until Refresh). */
typedef struct { WCHAR path[MAX_PATH]; int has; DWORD t; } HSEnt;
static HSEnt g_hs[512];
typedef struct { WCHAR path[MAX_PATH]; WCHAR **names; int n; DWORD t; int hid, busy; } NTC;
#define NTC_N 64
static NTC g_ntc[NTC_N]; static int g_ntc_next;
static unsigned hs_hash(const WCHAR *p) { unsigned h = 5381; for (; *p; p++) { WCHAR c = *p; if (c >= 'A' && c <= 'Z') c += 32; h = h * 33 + c; } return h; }
static int hs_get(const WCHAR *p) { HSEnt *e = &g_hs[hs_hash(p) & 511]; if (e->path[0] && (int)(GetTickCount() - e->t) < 60000 && !lstrcmpiW(e->path, p)) return e->has; return -1; }
static void hs_note(const WCHAR *p, int has) { if (!p[0]) return; HSEnt *e = &g_hs[hs_hash(p) & 511]; scpy(e->path, MAX_PATH, p); e->has = has; e->t = GetTickCount(); }
static void ntc_free(NTC *c) { for (int i = 0; i < c->n; i++) free(c->names[i]); free(c->names); memset(c, 0, sizeof *c); }
static void nav_cache_flush(void) { memset(g_hs, 0, sizeof g_hs); for (int i = 0; i < NTC_N; i++) if (!g_ntc[i].busy) ntc_free(&g_ntc[i]); }
static int has_subdirs(const WCHAR *dir) { int cv = hs_get(dir); return cv < 0 ? 1 : cv; }   /* never scans while drawing: unknown = show an arrow (like the original); the real answer is learnt when a folder is read or expanded */
static void nav_seed(const WCHAR *dir, WCHAR **names, int n) {   /* called by read_dir with the folders it just listed: the tree gets that listing for free */
    if (!dir[0]) { for (int i = 0; i < n; i++) free(names[i]); free(names); return; }
    hs_note(dir, n > 0); if (n) qsort(names, n, sizeof(WCHAR *), cmp_wstr);
    NTC *c = NULL; for (int i = 0; i < NTC_N; i++) if (g_ntc[i].path[0] && !g_ntc[i].busy && !lstrcmpiW(g_ntc[i].path, dir)) { c = &g_ntc[i]; break; }
    if (c) { int same = c->hid == C.show_hidden && c->n == n; for (int i = 0; same && i < n; i++) if (wcscmp(c->names[i], names[i])) same = 0; if (!same) g_nav_dirty = 1; ntc_free(c); }
    else { for (int k = 0; k < NTC_N && !c; k++) { NTC *q = &g_ntc[(g_ntc_next + k) % NTC_N]; if (!q->busy) { c = q; g_ntc_next = (g_ntc_next + k + 1) % NTC_N; } } if (c) ntc_free(c); }
    if (!c) { for (int i = 0; i < n; i++) free(names[i]); free(names); return; }
    scpy(c->path, MAX_PATH, dir); c->names = names; c->n = n; c->t = GetTickCount(); c->hid = C.show_hidden;
}
static NTC *ntc_peek(const WCHAR *dir) {   /* cached list only - never touches the disk */
    for (int i = 0; i < NTC_N; i++) if (g_ntc[i].path[0] && g_ntc[i].hid == C.show_hidden && !lstrcmpiW(g_ntc[i].path, dir)) return &g_ntc[i];
    return NULL;
}
static NTC *ntc_get(const WCHAR *dir) {   /* sorted list of the sub-folders of `dir`: cached, else scanned once (only for folders you expanded yourself) */
    NTC *pk = ntc_peek(dir); if (pk) return pk; DWORD now = GetTickCount();
    WCHAR pat[MAX_PATH + 4]; path_join(pat, MAX_PATH, dir, L"*"); WIN32_FIND_DATAW fd; HANDLE h = ff_first(pat, &fd); if (h == INVALID_HANDLE_VALUE) return NULL;
    WCHAR **names = NULL; int n = 0, cap = 0;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; if (!C.show_hidden && hidden_name(fd.cFileName, fd.dwFileAttributes)) continue;
        if (n == cap) { cap = cap ? cap * 2 : 32; names = (WCHAR **)realloc(names, cap * sizeof(WCHAR *)); } names[n++] = wdup(fd.cFileName); } while (FindNextFileW(h, &fd) && n < 400);
    FindClose(h); if (n) qsort(names, n, sizeof(WCHAR *), cmp_wstr);
    NTC *c = NULL; for (int k = 0; k < NTC_N && !c; k++) { NTC *q = &g_ntc[(g_ntc_next + k) % NTC_N]; if (!q->busy) { c = q; g_ntc_next = (g_ntc_next + k + 1) % NTC_N; } }
    if (!c) { for (int i = 0; i < n; i++) free(names[i]); free(names); return NULL; }
    ntc_free(c); scpy(c->path, MAX_PATH, dir); c->names = names; c->n = n; c->t = now; c->hid = C.show_hidden; hs_note(dir, n > 0); return c;
}
static void nav_tree(const WCHAR *dir, int depth, int sect);
static int chain_child(const WCHAR *dir, WCHAR *name, WCHAR *full) {   /* next folder on the way from `dir` to the folder that is open now - taken from the address, no disk access */
    Tab *t = curtab(); const WCHAR *cur = t->path; if (!cur[0] || is_special(cur)) return 0;
    int l = lstrlenW(dir); if (!l || _wcsnicmp(cur, dir, l)) return 0; const WCHAR *r = cur + l;
    if (dir[l - 1] != '\\') { if (*r != '\\') return 0; r++; }
    int k = 0; while (r[k] && r[k] != '\\') k++; if (!k || k >= 256) return 0;
    memcpy(name, r, k * sizeof(WCHAR)); name[k] = 0; path_join(full, MAX_PATH, dir, name); return 1;
}
static NTC *tree_list(const WCHAR *dir) { return sl_find(&g_tree_user, dir) >= 0 ? ntc_get(dir) : ntc_peek(dir); }
static int tree_state(const WCHAR *path) {   /* 1 = shown expanded, 0 = collapsed (arrow), -1 = no sub-folders */
    if (sl_find(&g_tree_open, path) < 0) return has_subdirs(path) ? 0 : -1;
    WCHAR cn[MAX_PATH], cp[MAX_PATH]; NTC *c = tree_list(path); if (c) return c->n ? 1 : -1;
    return chain_child(path, cn, cp) ? 1 : 0;
}
static void nav_folder(const WCHAR *label, const WCHAR *path, int sect, int depth) {
    int exp = C.show_tree ? tree_state(path) : -1;
    nav_add(label, path, 0, 0, sect, depth, exp); if (exp == 1) nav_tree(path, depth + 1, sect);
}
static void nav_tree(const WCHAR *dir, int depth, int sect) {
    if (depth > 8) return; NTC *c = tree_list(dir);
    if (!c) { WCHAR cn[MAX_PATH], cp[MAX_PATH]; if (chain_child(dir, cn, cp)) nav_folder(cn, cp, sect, depth); return; }
    c->busy++;
    for (int i = 0; i < c->n; i++) { WCHAR p[MAX_PATH]; path_join(p, MAX_PATH, dir, c->names[i]); nav_folder(c->names[i], p, sect, depth); }
    c->busy--;
}
/* ---- navigation pane blocks: order / hide / custom folders ---- */
static const WCHAR *const NAV_DEF[8] = { L"apps", L"games", L"winlator", L"trash", L"recent", L"quick", L"fav", L"pc" };   /* starred (quick) + bookmarked (fav) sit right above My PC / Devices; Recent is collapsed by default */
static WCHAR g_nav_keys[48][MAX_PATH]; static int g_nav_nk;
static int nav_key_valid(const WCHAR *k) { for (int i = 0; i < 8; i++) if (!wcscmp(k, NAV_DEF[i])) return 1; return k[0] == '+' && k[1] && dir_exists(k + 1); }
static void nav_order_full(void) {   /* g_nav_keys = saved order (valid keys), then any default block that is missing */
    g_nav_nk = 0; for (int i = 0; i < C.nav_order.n && g_nav_nk < 48; i++) { const WCHAR *k = C.nav_order.v[i]; if (!nav_key_valid(k)) continue; int dup = 0; for (int j = 0; j < g_nav_nk; j++) if (!wcscmp(g_nav_keys[j], k)) dup = 1; if (!dup) scpy(g_nav_keys[g_nav_nk++], MAX_PATH, k); }
    for (int i = 0; i < 8; i++) { int has = 0; for (int j = 0; j < g_nav_nk; j++) if (!wcscmp(g_nav_keys[j], NAV_DEF[i])) has = 1; if (!has && g_nav_nk < 48) scpy(g_nav_keys[g_nav_nk++], MAX_PATH, NAV_DEF[i]); }
}
static void nav_order_store(void) { sl_clear(&C.nav_order); for (int i = 0; i < g_nav_nk; i++) sl_add(&C.nav_order, g_nav_keys[i]); }
static int nav_key_index(const WCHAR *k) { for (int i = 0; i < g_nav_nk; i++) if (!wcscmp(g_nav_keys[i], k)) return i; return -1; }
static void nav_move_block(int from, int to) {   /* put block `from` at position `to` */
    if (from < 0 || from >= g_nav_nk || to < 0 || to >= g_nav_nk || from == to) return; WCHAR tmp[MAX_PATH]; scpy(tmp, MAX_PATH, g_nav_keys[from]);
    if (to < from) for (int i = from; i > to; i--) scpy(g_nav_keys[i], MAX_PATH, g_nav_keys[i - 1]); else for (int i = from; i < to; i++) scpy(g_nav_keys[i], MAX_PATH, g_nav_keys[i + 1]); scpy(g_nav_keys[to], MAX_PATH, tmp); nav_order_store(); cfg_save(); g_nav_dirty = 1;
}
static const WCHAR *nav_key_label(const WCHAR *k) {
    static WCHAR b[MAX_PATH]; const Style *st = cur_style(); if (!wcscmp(k, L"apps")) return C.apps_title[0] ? C.apps_title : L"Computer"; if (!wcscmp(k, L"games")) return L"Games"; if (!wcscmp(k, L"winlator")) return L"Winlator Backup"; if (!wcscmp(k, L"trash")) return L"Recycle Bin";
    if (!wcscmp(k, L"quick")) return st->sec[0]; if (!wcscmp(k, L"recent")) return st->sec[1]; if (!wcscmp(k, L"fav")) return st->sec[2]; if (!wcscmp(k, L"pc")) return st->sec[3]; if (k[0] == '+') { const WCHAR *bn = base_name(k + 1); scpy(b, MAX_PATH, *bn ? bn : k + 1); return b; } return k;
}
static void nav_block(const WCHAR *key, int blk) {
    const Style *st = cur_style(); WCHAR h[MAX_PATH], p[MAX_PATH]; home_dir(h); g_nav_cur_blk = blk;
    if (!wcscmp(key, L"quick")) { nav_add(st->sec[0], L"::quick", 1, 1, 0, 0, -1);
        if (!NAVO(0)) for (int k = 0; k < C.quick.n; k++) if (dir_exists(C.quick.v[k])) { const WCHAR *b = base_name(C.quick.v[k]); nav_folder(*b ? b : C.quick.v[k], C.quick.v[k], 0, 0); } }   /* only folders the user pinned */
    else if (!wcscmp(key, L"recent")) { nav_add(st->sec[1], L"::recent", 1, 2, 1, 0, -1);
        if (!NAVO(1)) for (int k = 0; k < C.recent_folders.n && k < 8; k++) if (dir_exists(C.recent_folders.v[k])) { const WCHAR *b = base_name(C.recent_folders.v[k]); nav_add(*b ? b : C.recent_folders.v[k], C.recent_folders.v[k], 0, 0, 1, 0, -1); } }
    else if (!wcscmp(key, L"fav")) { nav_add(st->sec[2], L"::fav", 1, 3, 2, 0, -1);
        if (!NAVO(2)) for (int k = 0; k < C.favorites.n; k++) if (dir_exists(C.favorites.v[k])) { const WCHAR *b = base_name(C.favorites.v[k]); nav_folder(*b ? b : C.favorites.v[k], C.favorites.v[k], 2, 0); } }
    else if (!wcscmp(key, L"pc")) { nav_add(st->sec[3], L"", 1, 4, 3, 0, -1);
        if (!NAVO(3)) { DWORD mask = GetLogicalDrives();
            for (int k = 0; k < 26; k++) if (mask & (1u << k)) { WCHAR root[4] = { (WCHAR)('A' + k), ':', '\\', 0 }, lab[40]; UINT ty = GetDriveTypeW(root); wfmt(lab, 40, L"%lc: (%ls)", root[0], ty == DRIVE_CDROM ? L"CD" : ty == DRIVE_REMOVABLE ? L"Removable" : ty == DRIVE_REMOTE ? L"Network" : L"Local Disk");
                int st = C.show_tree ? tree_state(root) : -1; if (C.show_tree && st < 0) st = 0; nav_add(lab, root, 0, 5, 3, 0, st); if (st == 1) nav_tree(root, 1, 3); } } }
    else if (!wcscmp(key, L"apps")) nav_add(C.apps_title[0] ? C.apps_title : L"Computer", L"::apps", 1, 7, 4, 0, -1);
    else if (!wcscmp(key, L"games")) nav_add(L"Games", L"::games", 1, 8, 6, 0, -1);
    else if (!wcscmp(key, L"winlator")) nav_add(L"Winlator Backup", L"::winlator", 1, 8, 6, 0, -1);
    else if (!wcscmp(key, L"trash")) nav_add(L"Recycle Bin", L"::trash", 1, 6, 5, 0, -1);
    else if (key[0] == '+') { const WCHAR *b = base_name(key + 1); nav_folder(*b ? b : key + 1, key + 1, 7, 0); }
}
static void nav_reveal_scroll(void) {
    const Style *st = cur_style(); { Tab *t = curtab(); int best = -1; for (int i = 0; i < S.nnav; i++) if (!S.nav[i].root && wieq(S.nav[i].path, t->path)) { if (best < 0 || S.nav[i].sect == 3) best = i; }
        if (best >= 0) { int rh = px(st->nav_row), vh = LY.nav.bottom - LY.nav.top; int y0 = best * rh; if (vh > rh) { if (y0 < S.nav_scroll) S.nav_scroll = y0; else if (y0 + rh + px(8) > S.nav_scroll + vh) S.nav_scroll = y0 + rh + px(8) - vh; if (S.nav_scroll < 0) S.nav_scroll = 0; } } }
}
static void nav_rebuild(void) {
    S.nnav = 0; g_nav_dirty = 0; nav_order_full();
    for (int i = 0; i < g_nav_nk; i++) { if (sl_find(&C.nav_hide, g_nav_keys[i]) >= 0) continue; nav_block(g_nav_keys[i], i); }
    S.nav_t = GetTickCount();
    if (g_nav_reveal) { g_nav_reveal = 0; nav_reveal_scroll(); }
}
static void tree_reveal(const WCHAR *path) {
    if (!path[0] || is_special(path)) return; WCHAR p[MAX_PATH]; parent_of(path, p); int ch = 0;
    while (p[0]) { if (sl_find(&g_tree_open, p) < 0) { sl_add(&g_tree_open, p); ch = 1; } WCHAR q[MAX_PATH]; parent_of(p, q); scpy(p, MAX_PATH, q); }
    if (C.show_tree) { if (ch || !S.nnav) { g_nav_reveal = 1; g_nav_dirty = 1; } else nav_reveal_scroll(); }   /* nothing new opened: no rescan, just scroll to the folder */
}
static int g_navd_pend = -1, g_navd, g_navd_drop = -1, g_navd_after, g_navd_x, g_navd_y, g_nav_ctx = -1;
static int nav_hit(int x, int y) { if (!in_rect(&LY.nav, x, y)) return -1; int rh = px(cur_style()->nav_row); int i = (y - LY.nav.top - px(4) + S.nav_scroll) / rh; return (i >= 0 && i < S.nnav) ? i : -1; }
static int nav_arrow_hit(const NavEnt *e, int x) { int ix = LY.nav.left + px(4) + px(24) + e->depth * px(14); return abs(x - (ix - px(12))) <= px(9); }
static void nav_toggle(int i) {
    NavEnt *e = &S.nav[i]; int k = sl_find(&g_tree_open, e->path); if (k >= 0) { sl_del(&g_tree_open, k); k = sl_find(&g_tree_user, e->path); if (k >= 0) sl_del(&g_tree_user, k); } else { sl_add(&g_tree_open, e->path); if (sl_find(&g_tree_user, e->path) < 0) sl_add(&g_tree_user, e->path); } nav_rebuild(); redraw();
}
/* ---- palette / fonts ---- */
static void update_pal(void) { build_pal(&S.pal); if (S.br_input) DeleteObject(S.br_input); S.br_input = CreateSolidBrush(S.pal.input); }
static void apply_fonts(void) {
    if (S.font) DeleteObject(S.font); if (S.font_big) DeleteObject(S.font_big); if (S.font_small) DeleteObject(S.font_small);
    int size = px(C.font_size); const WCHAR *fn = C.font[0] ? C.font : L"Segoe UI"; if (C.style_fonts) fn = pick_font(cur_style()->font);
    S.font = make_font(fn, size, 400); S.font_big = make_font(fn, size + 2, 600); S.font_small = make_font(fn, size > 10 ? size - 1 : size, 400);
    if (S.e_addr) { SendMessageW(S.e_addr, WM_SETFONT, (WPARAM)S.font, TRUE); SendMessageW(S.e_search, WM_SETFONT, (WPARAM)S.font, TRUE); SendMessageW(S.e_rename, WM_SETFONT, (WPARAM)S.font, TRUE); }
    pv_font_reset();
}
/* ---- icons: custom + folder colours ---- */
typedef struct { WCHAR key[MAX_PATH]; HICON ic; HBITMAP bm; int w, h, tried; void *gp; } CIcon;
static CIcon g_cicons[48]; static int g_cic_next;
static const WCHAR *icon_map_find_in(const SL *l, const WCHAR *key) { int n = lstrlenW(key); for (int i = 0; i < l->n; i++) { const WCHAR *s = l->v[i]; const WCHAR *bar = wcsrchr(s, '|'); if (!bar) continue; if ((int)(bar - s) == n && !_wcsnicmp(s, key, n)) return bar + 1; } return NULL; }
static const WCHAR *btn_icon_key(const WCHAR *k) { return icon_map_find_in(&C.btn_icons, k); }
static int draw_icon_tint(HDC dc, const WCHAR *f, int x, int y, int s, COLORREF tint);
static int btn_tint_get(const WCHAR *key, COLORREF *out) { const WCHAR *v = icon_map_find_in(&C.btn_tints, key); if (!v || !*v) return 0; unsigned long x = wcstoul(v, NULL, 16); *out = RGB((x >> 16) & 255, (x >> 8) & 255, x & 255); return 1; }
/* user override of a built-in icon: your own image (any colour image) and / or your own colour for it. Returns 1 when the image was drawn; a colour alone changes *col. */
static int icon_override(HDC dc, const WCHAR *key, int x, int y, int s, COLORREF *col) {
    if (!C.btn_icons.n && !C.btn_tints.n) return 0; COLORREF t = 0; int ht = C.btn_tints.n && btn_tint_get(key, &t); if (ht && col) *col = t;
    if (C.btn_icons.n) { const WCHAR *uf = btn_icon_key(key); if (uf) return ht ? draw_icon_tint(dc, uf, x, y, s, t) : draw_icon_file(dc, uf, x, y, s); }
    return 0;
}
static void nav_glyph(HDC dc, int kind, int x, int y, int s, COLORREF c) { WCHAR k[8]; wfmt(k, 8, L"nv%d", kind); if (icon_override(dc, k, x, y, s, &c)) return; paint_glyph(dc, kind, x, y, s, c); }
static void nav_folder_glyph(HDC dc, int x, int y, int s, COLORREF c) { if (icon_override(dc, L"nvf", x, y, s, &c)) return; paint_folder(dc, x, y, s, c); }
static const WCHAR *btn_icon_file(int id) { WCHAR k[16]; wfmt(k, 16, L"%d", id); return btn_icon_key(k); }
static const WCHAR *icon_map_find(const WCHAR *key) { int l = lstrlenW(key); for (int i = 0; i < C.icon_map.n; i++) { const WCHAR *s = C.icon_map.v[i]; const WCHAR *bar = wcsrchr(s, '|'); if (!bar) continue; if ((int)(bar - s) == l && !_wcsnicmp(s, key, l)) return bar + 1; } return NULL; }
static CIcon *cicon_load(const WCHAR *file) {
    for (int i = 0; i < 48; i++) if (g_cicons[i].tried && !wcscmp(g_cicons[i].key, file)) return &g_cicons[i];
    CIcon *c = &g_cicons[g_cic_next]; g_cic_next = (g_cic_next + 1) % 48; if (c->ic) DestroyIcon(c->ic); if (c->bm) DeleteObject(c->bm); memset(c, 0, sizeof *c); scpy(c->key, MAX_PATH, file); c->tried = 1;
    if (ext_in(file, L".ico.")) c->ic = (HICON)LoadImageW(NULL, file, IMAGE_ICON, 64, 64, LR_LOADFROMFILE); else if (is_image(file)) c->bm = gdip_load_dib(file, 128, &c->w, &c->h);
    return c;
}
static int draw_custom_icon(HDC dc, const Item *it, int x, int y, int s) {
    if (!C.icon_map.n) return 0; const WCHAR *f = icon_map_find(it->path); if (!f) { if (it->dir) f = icon_map_find(L"::folder"); else { const WCHAR *e = PathFindExtensionW(it->name); if (*e) f = icon_map_find(e); } }
    if (!f) return 0; CIcon *c = cicon_load(f); if (c->ic) { DrawIconEx(dc, x, y, c->ic, s, s, 0, NULL, DI_NORMAL); return 1; }
    if (c->bm) { HDC m = CreateCompatibleDC(dc); HGDIOBJ o = SelectObject(m, c->bm); SetStretchBltMode(dc, HALFTONE); StretchBlt(dc, x, y, s, s, m, 0, 0, c->w, c->h, SRCCOPY); SelectObject(m, o); DeleteDC(m); return 1; } return 0;
}
static u32 folder_col(const WCHAR *path, u32 def) { int l = lstrlenW(path); for (int i = 0; i < C.folder_colors.n; i++) { const WCHAR *s = C.folder_colors.v[i]; const WCHAR *bar = wcsrchr(s, '|'); if (bar && (int)(bar - s) == l && !_wcsnicmp(s, path, l)) { COLORREF c = hex_color(bar + 1, 0xFFFFFFFF); if (c != 0xFFFFFFFF) return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); } } return def; }
static int is_gfx_thumb(const WCHAR *p) { return ext_in(p, L".ico.bmp.gif.tif.tiff.webp."); }
static void draw_item_icon(HDC dc, const Item *it, int x, int y, int s, int thumbs, int *budget, int badge) {
    const Style *st = cur_style(); if (it->kind == 1) { paint_glyph(dc, 5, x, y, s, S.pal.text); return; }
    if (draw_custom_icon2(dc, it, x, y, s)) return;
    if (it->dir) { paint_folder(dc, x, y, s, folder_col(it->path, st->folder)); return; }
    if (thumbs && !g_safe && C.thumbnails && is_image(it->path) && ((is_gfx_thumb(it->path) && C.thumb_gfx) || (!is_gfx_thumb(it->path) && C.thumb_img))) {
        HBITMAP b = thumb_get(dc, it->path, s, budget); if (b) { HDC m = CreateCompatibleDC(dc); HGDIOBJ o = SelectObject(m, b); BitBlt(dc, x, y, s, s, m, 0, 0, SRCCOPY); SelectObject(m, o); DeleteDC(m);
            if (badge) { HICON ic = icon_for(it->path, 0, 0); int bs = px(16); RECT bg = { x - 1, y + s - bs - 2, x + bs + 3, y + s + 1 }; rrect(dc, &bg, S.pal.bg, S.pal.border, 3, 1); if (ic) DrawIconEx(dc, x + 1, y + s - bs, ic, bs, bs, 0, NULL, DI_NORMAL); } return; } }
    if (C.ext_icons && !ext_in(it->path, L".exe.ico.lnk.scr.cur.ani.msi.msp.")) paint_ext_icon(dc, it->path, x, y, s, 0); else { HICON ic = icon_for(it->path, s > 20, 0); if (ic) DrawIconEx(dc, x, y, ic, s, s, 0, NULL, DI_NORMAL); }
    if (thumbs && C.thumb_vid && ext_in(it->path, PV_VIDEO) && !pv_is_audio(it->path)) { int d = s / 3 + 2; POINT t[3] = { { x + s - d - 1, y + s - d - 1 }, { x + s - d - 1, y + s - 1 }, { x + s - 1, y + s - d / 2 - 1 } }; poly(dc, t, 3, S.pal.accent); }
}
static void pv_pick_icon(HDC dc, const RECT *body) {
    const Pal *p = &S.pal; if (!g_pv.path[0]) { SelectObject(dc, S.font); RECT r = *body; textr(dc, L"Select a file or folder to see its details", &r, TC, p->dim); return; }
    Item tmp; memset(&tmp, 0, sizeof tmp); scpy(tmp.path, MAX_PATH, g_pv.path); scpy(tmp.name, 256, base_name(g_pv.path)); tmp.dir = S.prev.dir; int bud = 0; int bw = body->right - body->left; int isz = px(96); if (isz > bw - px(20)) isz = bw - px(20); if (isz < px(32)) isz = px(32);
    int ix = body->left + (bw - isz) / 2, iy = body->top + px(18); WCHAR dr[4]; int drive = 0; if (g_pinfo.n && !wcscmp(g_pinfo.k[0], L"Name") && g_pv.path[1] == ':' && g_pv.path[2] == '\\' && !g_pv.path[3]) drive = 1; (void)dr;
    HRGN rg = CreateRectRgn(body->left, body->top, body->right, body->bottom); SelectClipRgn(dc, rg); DeleteObject(rg);
    if (drive) paint_drive(dc, ix, iy, isz, mixc(p->dim, p->text, 0.35));
    else if (tmp.dir) draw_item_icon(dc, &tmp, ix, iy, isz, 0, &bud, 0);
    else { WCHAR papp[MAX_PATH], apkic[MAX_PATH]; int done = 0, own = ext_in(tmp.path, L".exe.ico.lnk.scr.msi.msp.bat.cmd.com.");   /* programs show their own icon in every mode */
        if (!own && draw_custom_icon2(dc, &tmp, ix, iy, isz)) done = 1;
        if (!done && ext_in(tmp.path, L".apk.") && apk_icon_file(tmp.path, apkic) && draw_icon_file(dc, apkic, ix, iy, isz)) done = 1;
        if (!done && !own && preview_app_for(tmp.path, papp)) { HICON ic = icon_for(papp, 1, 0); if (ic) { DrawIconEx(dc, ix, iy, ic, isz, isz, 0, NULL, DI_NORMAL); done = 1; } }
        if (!done && !own) { paint_ext_icon(dc, tmp.path, ix, iy, isz, 0); done = 1; }
        if (!done) { HICON ic = icon_for(tmp.path, 1, 0); if (ic) DrawIconEx(dc, ix, iy, ic, isz, isz, 0, NULL, DI_NORMAL); } }
    int y = iy + isz + px(14); SelectObject(dc, S.font_big); RECT nr = { body->left + px(10), y, body->right - px(10), y + px(44) }; textr(dc, tmp.name, &nr, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS, p->text); y += px(48); SelectObject(dc, S.font_small);
    for (int i = 1; i < g_pinfo.n; i++) { RECT kr = { body->left + px(12), y, body->left + px(92), y + px(30) }, vr = { body->left + px(96), y, body->right - px(10), y + px(30) }; textr(dc, g_pinfo.k[i], &kr, DT_SINGLELINE | DT_END_ELLIPSIS, p->dim);
        RECT mr = vr; DrawTextW(dc, g_pinfo.v[i], -1, &mr, DT_CALCRECT | DT_WORDBREAK); int hh = mr.bottom - mr.top; if (hh < px(16)) hh = px(16); vr.bottom = vr.top + hh; textr(dc, g_pinfo.v[i], &vr, DT_WORDBREAK | DT_END_ELLIPSIS, p->text); y += hh + px(8); if (y > body->bottom) break; }
    SelectObject(dc, S.font); SelectClipRgn(dc, NULL);
}
/* ---- draw helpers ---- */
static void tb_glyph(HDC dc, int kind, const RECT *r, COLORREF c) {
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2, s = (r->bottom - r->top) / 5; if (s < 3) s = 3;
    if (C.btn_icons.n || C.btn_tints.n) { WCHAR kk[8]; wfmt(kk, 8, L"tb%d", kind); int is = (r->bottom - r->top) * 7 / 10; if (is > px(28)) is = px(28); if (is < px(12)) is = px(12); if (icon_override(dc, kk, cx - is / 2, cy - is / 2, is, &c)) return; }
    switch (kind) {
    case 0: linec(dc, cx + s, cy, cx - s, cy, c, 2); linec(dc, cx - s, cy, cx, cy - s, c, 2); linec(dc, cx - s, cy, cx, cy + s, c, 2); break;
    case 1: linec(dc, cx - s, cy, cx + s, cy, c, 2); linec(dc, cx + s, cy, cx, cy - s, c, 2); linec(dc, cx + s, cy, cx, cy + s, c, 2); break;
    case 2: linec(dc, cx, cy + s, cx, cy - s, c, 2); linec(dc, cx, cy - s, cx - s, cy, c, 2); linec(dc, cx, cy - s, cx + s, cy, c, 2); break;
    case 3: { HPEN p = CreatePen(PS_SOLID, 2, c); HGDIOBJ o = SelectObject(dc, p); Arc(dc, cx - s, cy - s, cx + s, cy + s, cx + s * 9 / 10, cy + s / 2, cx + s / 2, cy - s * 9 / 10); SelectObject(dc, o); DeleteObject(p); POINT t[3] = { { cx + s / 2 - 2, cy - s - 3 }, { cx + s / 2 + 5, cy - s + 1 }, { cx + s / 2 - 1, cy - s + 5 } }; poly(dc, t, 3, c); break; }
    case 4: linec(dc, cx - s, cy - s, cx + s, cy - s, c, 2); linec(dc, cx - s, cy, cx + s, cy, c, 2); linec(dc, cx - s, cy + s, cx + s, cy + s, c, 2); break;
    case 5: { HPEN p = CreatePen(PS_SOLID, 2, c); HGDIOBJ o = SelectObject(dc, p), ob = SelectObject(dc, GetStockObject(NULL_BRUSH)); Ellipse(dc, cx - s, cy - s, cx + s - 1, cy + s - 1); SelectObject(dc, o); SelectObject(dc, ob); DeleteObject(p); linec(dc, cx + s / 2, cy + s / 2, cx + s + 2, cy + s + 2, c, 2); break; }
    case 6: linec(dc, cx - s, cy, cx + s, cy, c, 2); linec(dc, cx, cy - s, cx, cy + s, c, 2); break;
    case 7: for (int i = 0; i < 3; i++) { fill4(dc, cx - s, cy - s + i * s - 1, cx - s + 3, cy - s + i * s + 2, c); fill4(dc, cx - s + 5, cy - s + i * s, cx + s, cy - s + i * s + 1, c); } break;
    case 8: for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) { RECT q = { cx - s + a * (s + 1), cy - s + b * (s + 1), cx - s + a * (s + 1) + s - 1, cy - s + b * (s + 1) + s - 1 }; fillr(dc, &q, c); } break;
    case 9: for (int a = 0; a < 2; a++) { RECT q = { cx - s, cy - s + a * (s + 1), cx - s + 4, cy - s + a * (s + 1) + s - 1 }; fillr(dc, &q, c); fill4(dc, cx - s + 6, cy - s + a * (s + 1) + 2, cx + s, cy - s + a * (s + 1) + 3, c); } break;
    case 10: { RECT a = { cx - s - 1, cy - s, cx + s + 1, cy + s }; framer(dc, &a, c); linec(dc, cx - s + 1, cy - s + 3, cx - 1, cy, c, 1); linec(dc, cx - s + 1, cy + s - 3, cx - 1, cy, c, 1); linec(dc, cx + 1, cy + s - 3, cx + s, cy + s - 3, c, 1); break; }   /* terminal */
    case 11: { HPEN p = CreatePen(PS_SOLID, 2, c); HGDIOBJ o = SelectObject(dc, p), ob = SelectObject(dc, GetStockObject(NULL_BRUSH)); Ellipse(dc, cx - s, cy - s, cx + s, cy + s); SelectObject(dc, o); SelectObject(dc, ob); DeleteObject(p);
            for (int i = 0; i < 4; i++) { static const int dx[4] = { 1, 0, -1, 0 }, dy[4] = { 0, 1, 0, -1 }; linec(dc, cx + dx[i] * s, cy + dy[i] * s, cx + dx[i] * (s + 3), cy + dy[i] * (s + 3), c, 2); } break; }   /* settings */
    case 12: { RECT a = { cx - s, cy - s, cx - 1, cy - 1 }, b = { cx + 1, cy - s, cx + s, cy - 1 }, d = { cx - s, cy + 1, cx - 1, cy + s }, e = { cx + 1, cy + 1, cx + s, cy + s }; fillr(dc, &a, c); framer(dc, &b, c); framer(dc, &d, c); fillr(dc, &e, c); break; }   /* os switch */
    }
}
static void tb_btn(HDC dc, const RECT *r, int kind, int enabled, int hover) {
    const Pal *p = &S.pal; const Style *st = cur_style(); if (hover && enabled) rrect(dc, r, p->hover, p->hover, st->round > 8 ? 8 : st->round, 0);
    tb_glyph(dc, kind, r, enabled ? p->text : mixc(p->text, p->tool, 0.65));
}
static const WCHAR *av_label(const WCHAR *p);
static const WCHAR *special_label(const WCHAR *p) {
    if (av_is(p)) return av_label(p);
    const Style *st = cur_style(); if (!p[0]) return st->sec[3]; if (!wcscmp(p, L"::quick")) return st->sec[0]; if (!wcscmp(p, L"::recent")) return st->sec[1]; if (!wcscmp(p, L"::fav")) return st->sec[2]; if (!wcscmp(p, L"::apps")) return C.apps_title[0] ? C.apps_title : L"Computer"; if (!wcscmp(p, L"::trash")) return L"Recycle Bin"; if (!wcscmp(p, L"::games")) return L"Games"; if (!wcscmp(p, L"::winlator")) return L"Winlator Backup"; return p;
}
static void draw_check(HDC dc, const RECT *r, int on, int hot, int round) {
    const Pal *p = &S.pal; if (on) { if (round) { ellipsec(dc, r, p->accent, p->accent, 1); } else rrect(dc, r, p->accent, p->accent, 3, 0); int cx = r->left, cy = r->top, w = r->right - r->left; COLORREF wc = contrast(p->accent);
        linec(dc, cx + w * 24 / 100, cy + w * 52 / 100, cx + w * 43 / 100, cy + w * 70 / 100, wc, 2); linec(dc, cx + w * 43 / 100, cy + w * 70 / 100, cx + w * 76 / 100, cy + w * 30 / 100, wc, 2); }
    else { if (round) ellipsec(dc, r, hot ? p->hover : p->bg, p->dim, 1); else rrect(dc, r, hot ? p->hover : p->bg, p->dim, 3, 1); }
}
static int av_crumbs(const WCHAR *path, WCHAR segs[][MAX_PATH], WCHAR tg[][MAX_PATH]);
static void draw_crumbs(HDC dc) {
    const Pal *p = &S.pal; Tab *t = curtab(); RECT a = LY.addr; S.ncrumbs = 0; static WCHAR segs[40][MAX_PATH], tg[40][MAX_PATH]; int n = 0;
    if (av_is(t->path)) { n = av_crumbs(t->path, segs, tg); }
    else if (!t->path[0] || is_special(t->path)) { scpy(segs[0], MAX_PATH, special_label(t->path)); scpy(tg[0], MAX_PATH, t->path); n = 1; }
    else { const WCHAR *sp = t->path; WCHAR cum[MAX_PATH] = L""; while (*sp && n < 39) { while (*sp == '\\') sp++; if (!*sp) break; const WCHAR *e = sp; while (*e && *e != '\\') e++; int l = (int)(e - sp); if (l >= MAX_PATH) l = MAX_PATH - 1; memcpy(segs[n], sp, l * sizeof(WCHAR)); segs[n][l] = 0;
        if (n == 0) wfmt(cum, MAX_PATH, L"%ls\\", segs[0]); else path_join(cum, MAX_PATH, cum, segs[n]); scpy(tg[n], MAX_PATH, cum); n++; sp = e; } }
    int pad = px(8), sep = px(14), avail = a.right - a.left - px(16), wid[40], tot = 0; for (int i = 0; i < n; i++) { wid[i] = text_w(dc, segs[i]) + pad * 2; tot += wid[i] + (i ? sep : 0); }
    int first = 0; while (first < n - 1 && tot > avail) { tot -= wid[first] + (first ? sep : 0); first++; } int x = a.left + px(8), cy = (a.top + a.bottom) / 2;
    for (int i = first; i < n; i++) { if (i > first) { int sx = x + sep / 2; linec(dc, sx - 2, cy - 4, sx + 2, cy, p->dim, 1); linec(dc, sx + 2, cy, sx - 2, cy + 4, p->dim, 1); x += sep; }
        RECT r = { x, a.top + 2, x + wid[i], a.bottom - 2 }; if (r.right > a.right - 2) r.right = a.right - 2; if (in_rect(&r, g_mx, g_my)) rrect(dc, &r, p->hover, p->hover, 3, 0); textr(dc, segs[i], &r, TC, p->text);
        if (S.ncrumbs < 40) { S.crumbs[S.ncrumbs].r = r; scpy(S.crumbs[S.ncrumbs].path, MAX_PATH, tg[i]); S.ncrumbs++; } x += wid[i]; }
}
/* ---- caption (custom title bar for every style) ---- */
static void cap_glyph(HDC dc, int which, const RECT *r, COLORREF c) {
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2, s = px(4);
    if (C.btn_icons.n || C.btn_tints.n) { WCHAR kk[8]; wfmt(kk, 8, L"cp%d", which); int is = (r->bottom - r->top) * 6 / 10; if (is < px(10)) is = px(10); if (icon_override(dc, kk, cx - is / 2, cy - is / 2, is, &c)) return; }
    if (which == 0) linec(dc, cx - s, cy + 2, cx + s + 1, cy + 2, c, 1);
    else if (which == 1) { if (g_maxed) { RECT a = { cx - s, cy - s + 2, cx + s - 1, cy + s + 1 }, b = { cx - s + 2, cy - s, cx + s + 1, cy + s - 1 }; framer(dc, &a, c); linec(dc, b.left, b.top, b.right, b.top, c, 1); linec(dc, b.right - 1, b.top, b.right - 1, b.bottom - 2, c, 1); } else { RECT a = { cx - s, cy - s, cx + s + 1, cy + s + 1 }; framer(dc, &a, c); } }
    else { linec(dc, cx - s, cy - s, cx + s + 1, cy + s + 1, c, 1); linec(dc, cx - s, cy + s, cx + s + 1, cy - s - 1, c, 1); }
}
static void draw_caption(HDC dc) {
    const Pal *p = &S.pal; const Style *st = cur_style(); RECT c = LY.caption; int kind = LY.capkind; int act = GetForegroundWindow() == S.hwnd || (g_dlg_top != NULL);
    COLORREF bg = p->cap; if (!wcscmp(st->key, L"win7")) { vgrad(dc, &c, mixc(p->cap, RGB(255, 255, 255), 0.35), p->cap); } else fillr(dc, &c, bg);
    if (kind == 3) { fill4(dc, 0, c.bottom - 1, c.right, c.bottom, p->border); fill4(dc, 0, c.top, c.right, c.top + 1, mixc(bg, RGB(255, 255, 255), 0.4)); } else fill4(dc, 0, c.bottom - 1, c.right, c.bottom, p->line);
    SelectObject(dc, S.font); WCHAR title[MAX_PATH + 80]; Tab *t = curtab(); const WCHAR *fn = !t->path[0] ? L"This PC" : is_special(t->path) ? special_label(t->path) : (base_name(t->path)[0] ? base_name(t->path) : t->path);
    wfmt(title, MAX_PATH + 80, L"%ls  -  Files(Winlator/Wine\xD83C\xDF77)", fn); COLORREF tc = act ? p->cap_text : mixc(p->cap_text, bg, 0.45);
    if (kind == 1) {
        static const COLORREF mc[3] = { RGB(255, 95, 87), RGB(254, 188, 46), RGB(40, 200, 64) }; int hov = 0; for (int i = 0; i < 3; i++) if (in_rect(&LY.capbtn[i], g_mx, g_my)) hov = 1;
        for (int i = 0; i < 3; i++) { RECT b = LY.capbtn[i]; ellipsec(dc, &b, act || hov ? mc[i] : mixc(bg, p->dim, 0.5), act || hov ? shadec(mc[i], 0.8) : p->border, 1); if (hov) cap_glyph(dc, i == 0 ? 2 : i == 1 ? 0 : 1, &b, RGB(70, 30, 20)); }
        RECT tr = { px(80), c.top, c.right - px(80), c.bottom }; textr(dc, title, &tr, TC, tc);
    } else {
        int ix = px(10); RECT ir = { ix, c.top + (c.bottom - c.top) / 2 - px(9), ix + px(18), c.top + (c.bottom - c.top) / 2 + px(9) }; paint_folder(dc, ir.left, ir.top, px(18), st->folder);
        RECT tr = { ir.right + px(8), c.top, LY.capbtn[0].left - px(8), c.bottom }; textr(dc, title, &tr, TL, tc);
        for (int i = 0; i < 3; i++) { RECT b = LY.capbtn[i]; int hot = in_rect(&b, g_mx, g_my); int isclose = i == 2;
            if (kind == 0) { if (hot) fillr(dc, &b, isclose ? RGB(232, 17, 35) : p->hover); cap_glyph(dc, i, &b, hot && isclose ? RGB(255, 255, 255) : p->cap_text); }
            else if (kind == 2) { ellipsec(dc, &b, hot ? (isclose ? RGB(220, 60, 50) : p->hover) : mixc(bg, p->text, 0.10), hot && isclose ? RGB(220, 60, 50) : mixc(bg, p->text, 0.10), 1); cap_glyph(dc, i, &b, hot && isclose ? RGB(255, 255, 255) : p->cap_text); }
            else { fillr(dc, &b, mixc(bg, RGB(128, 128, 128), 0.25)); framer(dc, &b, p->border); if (hot) fillr(dc, &(RECT){ b.left + 1, b.top + 1, b.right - 1, b.bottom - 1 }, p->hover); cap_glyph(dc, i, &b, p->cap_text); } }
    }
}
/* ---- ribbon tabs + command strip ---- */
typedef struct { int id; const WCHAR *label; } RBI;
static int cmd_checked(int id) {
    switch (id) { case CMD_PREVIEW: return C.show_preview; case CMD_TREE: return C.show_tree; case CMD_CHECKS: return C.checkboxes; case CMD_HIDDEN: return C.show_hidden; case CMD_THUMBS: return C.thumbnails;
    case CMD_VDET: return view_mode() == 0; case CMD_VICON: return view_mode() == 1; case CMD_VTILE: return view_mode() == 2; case CMD_DARK: return C.style_dark; case CMD_DRAGDROP: return C.drag_drop; case CMD_VIEW_LOCK: return vl_find(curtab()->path) >= 0; case CMD_COUNTS: return C.show_counts; } return 0;
}
static const WCHAR *rib_name(int i) { return i == 6 && C.apps_title[0] ? C.apps_title : RIB_TABS[i]; }
static int rb_items_def(int tab, RBI *o) {
    static const RBI file[] = { { CMD_NEWTAB, L"New tab" }, { CMD_NEWFOLDER, L"New folder" }, { CMD_NEWFILE, L"New file" }, { CMD_CMD, L"Open CMD" }, { CMD_NEWWIN, L"Duplicate tab" }, { CMD_SETTINGS, L"Settings" }, { CMD_ABOUT, L"About" }, { CMD_EXIT, L"Exit" } };
    static const RBI home[] = { { CMD_CUT, L"Cut" }, { CMD_COPY, L"Copy" }, { CMD_PASTE, L"Paste" }, { CMD_DELETE, L"Delete" }, { CMD_RENAME, L"Rename" }, { CMD_OPEN, L"Open" }, { CMD_OPENWITH, L"Open with" }, { CMD_SELALL, L"Select all" }, { CMD_SELNONE, L"Select none" }, { CMD_INVERT, L"Invert" }, { CMD_PROPS, L"Properties" } };
    static const RBI share[] = { { CMD_COMPRESS_ZIP, L"Zip" }, { CMD_COMPRESS_7Z, L"7z" }, { CMD_COMPRESS_TGZ, L"tar.gz" }, { CMD_COMPRESS_RAR, L"RAR" }, { CMD_EXTRACT_MENU, L"Extract" }, { CMD_BROWSE_ARC, L"Browse archive" }, { CMD_SHORTCUT, L"Desktop shortcut" }, { CMD_SHORTCUT_HERE, L"Shortcut here" }, { CMD_COPYPATH, L"Copy path" }, { CMD_APP_7ZIP, L"7-Zip" }, { CMD_APP_WINRAR, L"WinRAR" } };
    static const RBI view[] = { { CMD_VDET, L"Details" }, { CMD_VICON, L"Icons" }, { CMD_VTILE, L"Tiles" }, { CMD_PREVIEW, L"Details pane" }, { CMD_TREE, L"Tree" }, { CMD_CHECKS, L"Checkboxes" }, { CMD_HIDDEN, L"Hidden" }, { CMD_THUMBS, L"Thumbnails" }, { CMD_SORT_NAME + 0x4000, L"Sort by" }, { CMD_ZOOM_IN, L"Zoom +" }, { CMD_ZOOM_OUT, L"Zoom -" }, { CMD_VIEW_LOCK, L"Lock view" } };
    static const RBI style[] = { { CMD_STYLES, L"Styles" }, { CMD_OSNEXT, L"Next theme" }, { CMD_DARK, L"Dark mode" }, { CMD_ACCENT0 + 0x4000, L"Accent" }, { CMD_FOLDERCOLOR, L"Folder colour" }, { CMD_SETICON, L"Custom icon" }, { CMD_FONT_PLUS, L"Font +" }, { CMD_FONT_MINUS, L"Font -" } };
    static const RBI tools[] = { { CMD_CMD, L"Open CMD" }, { CMD_ADMIN, L"Run as admin" }, { CMD_AUTO_RUN, L"Run autostart" }, { CMD_SETTINGS, L"Settings" }, { CMD_BACKUP, L"Backup" }, { CMD_RESTORE_CFG, L"Restore" }, { CMD_REFRESH, L"Refresh" } };
    static const RBI comp[] = { { CMD_APPS, L"Open" }, { CMD_APP_ADD, L"Add app" }, { CMD_APP_UP, L"Move up" }, { CMD_APP_DOWN, L"Move down" }, { CMD_APP_TOP, L"To top" }, { CMD_APP_REMOVE, L"Remove" }, { CMD_APP_RESET, L"Reset list" }, { CMD_SETTINGS, L"Settings" } };
    static const RBI games[] = { { CMD_GAMES, L"Games" }, { CMD_GAME_ADD, L"Add game" }, { CMD_GAME_BACKUP, L"Backup New Save" }, { CMD_GAME_BACKUP_ALL, L"Backup all" }, { CMD_GAME_OPENGS, L"Open .gs" }, { CMD_GAME_RESTORE, L"Browse .gs" }, { CMD_GAME_ICON, L"Game icon" }, { CMD_GAME_ADDPATH, L"Save paths" }, { CMD_GAME_REMOVE, L"Remove" }, { CMD_GS_ASSOC, L".gs assoc." }, { CMD_SCAN_BACKUPS, L"Scan backups" } };
    static const RBI wlb[] = { { CMD_WLB, L"Winlator Backup" }, { CMD_WLB_BACKUP, L"Backup containers" }, { CMD_WLB_OPEN, L"Open backup" }, { CMD_WLB_BROWSE, L"Browse .wcb" }, { CMD_WLB_ICON, L"Backup icon" }, { CMD_WLB_REMOVE, L"Remove" }, { CMD_GS_ASSOC, L"File assoc." }, { CMD_SCAN_BACKUPS, L"Scan backups" } };
    static const RBI icn[] = { { CMD_ICO_ITEM, L"Custom icon" }, { CMD_CLEARICON, L"Remove item icon" }, { CMD_ICO_EXTWIN, L"File type icon" }, { CMD_ICO_EXTREMOVE, L"Remove type icon" }, { CMD_SETICON_DIR, L"All folder icons" }, { CMD_ICO_FOLDERRESET, L"Remove folder icon" }, { CMD_FOLDERCOLOR, L"Folder colour" }, { CMD_ICO_LIB, L"Windows icons" }, { CMD_DESK_SHORTCUT, L"Desktop shortcut" } };
    const RBI *s; int n; switch (tab) { case 9: s = icn; n = 9; break; case 6: s = comp; n = 8; break; case 7: s = games; n = 11; break; case 8: s = wlb; n = 8; break; case 0: s = file; n = 8; break; case 1: s = home; n = 11; break; case 2: s = share; n = 11; break; case 3: s = view; n = 12; break; case 4: s = style; n = 8; break; default: s = tools; n = 7; }
    for (int i = 0; i < n; i++) o[i] = s[i]; return n;
}
#define RB_MAX 48
static void set_map(SL *l, const WCHAR *key, const WCHAR *val);
/* every command that can be put on a ribbon tab / as a button: all default ribbon buttons plus a few more */
static RBI g_rbpool[160]; static int g_nrbpool;
static const RBI RB_EXTRA[] = { { CMD_BACK, L"Back" }, { CMD_FWD, L"Forward" }, { CMD_UP, L"Up" }, { CMD_HOME, L"Home / Starred" }, { CMD_PC, L"This PC" }, { CMD_TRASH, L"Recycle Bin" }, { CMD_LAYOUT_OPTS, L"Layout editor" }, { CMD_LAYOUT_EDIT, L"Edit on screen" },
    { CMD_PVFULL, L"Full-screen preview" }, { CMD_EXTRACT_HERE, L"Extract here" }, { CMD_EXTRACT_NAME, L"Extract to folder" }, { CMD_COMPRESS_TAR, L"TAR" }, { CMD_PIN, L"Pin item" }, { CMD_FAVTOGGLE, L"Favourite" }, { CMD_SUBFOLDERS, L"Search subfolders" },
    { CMD_ASC, L"Ascending" }, { CMD_COUNTS, L"Counts" }, { CMD_RIBBON, L"Hide ribbon" }, { CMD_BACKUP_FULL, L"Full backup" }, { CMD_RESTORE_FULL, L"Full restore" }, { CMD_PREVW, L"Preview wider" }, { CMD_NEWTAB, L"New tab" } };
static void rb_pool_build(void) {
    if (g_nrbpool) return; RBI tmp[RB_MAX];
    for (int t = 0; t < 10; t++) { int n = rb_items_def(t, tmp); for (int i = 0; i < n && g_nrbpool < 150; i++) { int dup = 0; for (int j = 0; j < g_nrbpool; j++) if (g_rbpool[j].id == tmp[i].id) dup = 1; if (!dup) g_rbpool[g_nrbpool++] = tmp[i]; } }
    for (int i = 0; i < (int)ARRLEN(RB_EXTRA) && g_nrbpool < 158; i++) { int dup = 0; for (int j = 0; j < g_nrbpool; j++) if (g_rbpool[j].id == RB_EXTRA[i].id) dup = 1; if (!dup) g_rbpool[g_nrbpool++] = RB_EXTRA[i]; }
}
static const WCHAR *rb_label_of(int id) { rb_pool_build(); for (int i = 0; i < g_nrbpool; i++) if (g_rbpool[i].id == id) return g_rbpool[i].label; return L"?"; }
static int rb_items(int tab, RBI *o) {   /* the buttons of a ribbon tab: the default ones, or your own order / additions */
    char dummy = 0; (void)dummy; int n = rb_items_def(tab, o); if (!C.rb_cust.n) return n; WCHAR k[8]; wfmt(k, 8, L"%d", tab); const WCHAR *v = icon_map_find_in(&C.rb_cust, k); if (!v || !*v) return n;
    n = 0; const WCHAR *p = v; while (*p && n < RB_MAX) { WCHAR *e; long id = wcstol(p, &e, 10); if (e == p) break; if (id > 0) { o[n].id = (int)id; o[n].label = rb_label_of((int)id); n++; } p = e; if (*p == ',') p++; else break; }
    return n;
}
static void rb_cust_set(int tab, const RBI *l, int n) {
    WCHAR k[8]; wfmt(k, 8, L"%d", tab); WCHAR v[RB_MAX * 8 + 8]; v[0] = 0; for (int i = 0; i < n; i++) { WCHAR t[12]; wfmt(t, 12, L"%ls%d", i ? L"," : L"", l[i].id); scat(v, RB_MAX * 8 + 8, t); }
    set_map(&C.rb_cust, k, n ? v : NULL);
}
static void rb_glyph(HDC dc, int id, const RECT *r, COLORREF c) {
    int cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2, s = px(8); id &= 0x3FFF; RECT q;
    if (C.btn_icons.n || C.btn_tints.n) { WCHAR kk[16]; wfmt(kk, 16, L"%d", id); int is = px(24); if (is > r->bottom - r->top) is = r->bottom - r->top; if (icon_override(dc, kk, cx - is / 2, cy - is / 2, is, &c)) return; }
    switch (id) {
    case CMD_NEWFOLDER: paint_folder(dc, cx - s - 2, cy - s - 2, s * 2 + 4, cur_style()->folder); linec(dc, cx + s, cy + 1, cx + s + 5, cy + 1, c, 2); linec(dc, cx + s + 2, cy - 2, cx + s + 2, cy + 4, c, 2); return;
    case CMD_NEWFILE: case CMD_NEWTAB: q = (RECT){ cx - s + 2, cy - s, cx + s - 2, cy + s }; framer(dc, &q, c); linec(dc, cx + s - 1, cy - s + 4, cx + s + 4, cy - s + 4, c, 2); linec(dc, cx + s + 1, cy - s + 1, cx + s + 1, cy - s + 7, c, 2); return;
    case CMD_CMD: tb_glyph(dc, 10, r, c); return; case CMD_SETTINGS: tb_glyph(dc, 11, r, c); return; case CMD_OSNEXT: case CMD_STYLES: tb_glyph(dc, 12, r, c); return;
    case CMD_COPY: case CMD_COPYPATH: q = (RECT){ cx - s, cy - s + 2, cx + 2, cy + s + 2 }; framer(dc, &q, c); q = (RECT){ cx - 2, cy - s - 2, cx + s + 2, cy + s - 2 }; framer(dc, &q, c); return;
    case CMD_PASTE: q = (RECT){ cx - s, cy - s + 2, cx + s, cy + s + 1 }; framer(dc, &q, c); fill4(dc, cx - 4, cy - s, cx + 4, cy - s + 4, c); return;
    case CMD_CUT: linec(dc, cx - s, cy + s, cx + s, cy - s, c, 2); linec(dc, cx + s, cy + s, cx - s, cy - s, c, 2); return;
    case CMD_DELETE: q = (RECT){ cx - s + 2, cy - s + 5, cx + s - 2, cy + s + 1 }; framer(dc, &q, c); linec(dc, cx - s, cy - s + 4, cx + s + 1, cy - s + 4, c, 2); fill4(dc, cx - 3, cy - s + 1, cx + 3, cy - s + 3, c); return;
    case CMD_VDET: tb_glyph(dc, 7, r, c); return; case CMD_VICON: tb_glyph(dc, 8, r, c); return; case CMD_VTILE: tb_glyph(dc, 9, r, c); return; case CMD_REFRESH: tb_glyph(dc, 3, r, c); return;
    case CMD_PREVIEW: q = (RECT){ cx - s, cy - s, cx + s + 1, cy + s }; framer(dc, &q, c); fill4(dc, cx + 1, cy - s + 1, cx + s, cy + s - 1, c); return;
    case CMD_COMPRESS_ZIP: case CMD_COMPRESS_7Z: case CMD_COMPRESS_TGZ: case CMD_COMPRESS_RAR: q = (RECT){ cx - s + 2, cy - s, cx + s - 2, cy + s }; framer(dc, &q, c); for (int i = 0; i < 4; i++) fill4(dc, cx - 2, cy - s + 1 + i * 4, cx + 2, cy - s + 3 + i * 4, i & 1 ? c : S.pal.accent); return;
    case CMD_EXTRACT_MENU: linec(dc, cx, cy - s, cx, cy + 3, c, 2); linec(dc, cx - 4, cy - 1, cx, cy + 4, c, 2); linec(dc, cx + 4, cy - 1, cx, cy + 4, c, 2); fill4(dc, cx - s, cy + s - 2, cx + s + 1, cy + s, c); return;
    case CMD_FOLDERCOLOR: paint_folder(dc, cx - s - 2, cy - s - 2, s * 2 + 4, 0x4D8DF2); return;
    case CMD_APPS: case CMD_APP_ADD: case CMD_APP_RESET: q = (RECT){ cx - s, cy - s + 1, cx + s, cy + 3 }; framer(dc, &q, c); linec(dc, cx, cy + 3, cx, cy + s, c, 2); linec(dc, cx - 5, cy + s, cx + 5, cy + s, c, 2); if (id == CMD_APP_ADD) { linec(dc, cx - 3, cy - 3, cx + 3, cy - 3, c, 2); linec(dc, cx, cy - 6, cx, cy, c, 2); } return;
    case CMD_APP_UP: linec(dc, cx, cy + s - 2, cx, cy - s + 2, c, 2); linec(dc, cx - 5, cy - 2, cx, cy - s + 2, c, 2); linec(dc, cx + 5, cy - 2, cx, cy - s + 2, c, 2); return;
    case CMD_APP_DOWN: linec(dc, cx, cy - s + 2, cx, cy + s - 2, c, 2); linec(dc, cx - 5, cy + 2, cx, cy + s - 2, c, 2); linec(dc, cx + 5, cy + 2, cx, cy + s - 2, c, 2); return;
    case CMD_APP_TOP: fill4(dc, cx - s, cy - s, cx + s + 1, cy - s + 2, c); linec(dc, cx, cy + s - 2, cx, cy - s + 4, c, 2); linec(dc, cx - 5, cy - 1, cx, cy - s + 4, c, 2); linec(dc, cx + 5, cy - 1, cx, cy - s + 4, c, 2); return;
    case CMD_APP_REMOVE: case CMD_GAME_REMOVE: linec(dc, cx - s + 2, cy - s + 2, cx + s - 2, cy + s - 2, c, 2); linec(dc, cx + s - 2, cy - s + 2, cx - s + 2, cy + s - 2, c, 2); return;
    case CMD_WLB: case CMD_WLB_BACKUP: case CMD_WLB_OPEN: case CMD_WLB_BROWSE: case CMD_WLB_ICON: case CMD_GAMES: case CMD_GAME_ADD: case CMD_GAME_ICON: case CMD_GAME_OPENGS: case CMD_GAME_RESTORE: case CMD_GAME_BACKUP: case CMD_GAME_BACKUP_ALL: case CMD_GAME_ADDPATH: case CMD_GS_ASSOC:
        q = (RECT){ cx - s - 3, cy - 5, cx + s + 4, cy + 5 }; framer(dc, &q, c); linec(dc, cx - s + 1, cy, cx - s + 5, cy, c, 2); linec(dc, cx - s + 3, cy - 2, cx - s + 3, cy + 3, c, 2); fill4(dc, cx + 3, cy - 2, cx + 5, cy, c); fill4(dc, cx + 6, cy, cx + 8, cy + 2, c);
        if (id == CMD_GAME_ADD || id == CMD_GAME_ADDPATH) { linec(dc, cx + s - 1, cy - s - 1, cx + s + 5, cy - s - 1, c, 2); linec(dc, cx + s + 2, cy - s - 4, cx + s + 2, cy - s + 2, c, 2); } return;
    case CMD_OPEN: case CMD_OPENWITH: q = (RECT){ cx - s, cy - s + 3, cx + s - 2, cy + s }; framer(dc, &q, c); linec(dc, cx, cy, cx + s, cy - s, c, 2); return;
    }
    WCHAR l[3] = { 0, 0, 0 }; RBI tmp[16]; (void)tmp; l[0] = id == CMD_SELALL ? 'A' : id == CMD_SELNONE ? 'N' : id == CMD_INVERT ? 'I' : id == CMD_RENAME ? 'R' : id == CMD_PROPS ? 'i' : id == CMD_ADMIN ? '!' : id == CMD_EXIT ? 'x' : id == CMD_ABOUT ? '?' : id == CMD_TREE ? 'T' :
        id == CMD_HIDDEN ? 'H' : id == CMD_THUMBS ? 'P' : id == CMD_CHECKS ? 'V' : id == CMD_DARK ? 'D' : id == CMD_ACCENT0 ? 'C' : id == CMD_SHORTCUT || id == CMD_SHORTCUT_HERE ? 'S' : id == CMD_ZOOM_IN || id == CMD_FONT_PLUS ? '+' : id == CMD_ZOOM_OUT || id == CMD_FONT_MINUS ? '-' : id == CMD_SETICON || id == CMD_ICO_ITEM || id == CMD_ICO_EXTWIN || id == CMD_SETICON_DIR ? 'I' : id == CMD_CLEARICON || id == CMD_ICO_EXTREMOVE || id == CMD_ICO_FOLDERRESET ? 'x' : id == CMD_DESK_SHORTCUT ? 'S' : id == CMD_ICO_LIB ? 'I' : id == CMD_VIEW_LOCK ? 'L' : id == CMD_APP_7ZIP ? '7' : id == CMD_APP_WINRAR ? 'R' : id == CMD_NEWWIN ? 'W' :
        id == CMD_BACKUP ? 'B' : id == CMD_RESTORE_CFG ? 'R' : id == CMD_AUTO_RUN ? 'A' : id == CMD_SORT_NAME ? 'S' : '*';
    SelectObject(dc, S.font_big); RECT t = *r; textr(dc, l, &t, TC, c); SelectObject(dc, S.font);
}
static void draw_ribbon(HDC dc) {
    const Pal *p = &S.pal; const Style *st = cur_style(); int pill = st->round >= 9; RECT rt = LY.ribtabs; fillr(dc, &rt, lay_col(L"ribtabs", p->tool)); SelectObject(dc, S.font);
    for (int i = 0; i < RIB_N; i++) { RECT r = LY.ribtab[i]; int act = i == C.ribbon_tab && C.ribbon_open, hot = in_rect(&r, g_mx, g_my);
        if (pill) { if (act) rrect(dc, &r, p->sel, p->sel, st->round > 12 ? (r.bottom - r.top) / 2 : st->round, 0); else if (hot) rrect(dc, &r, p->hover, p->hover, st->round > 12 ? (r.bottom - r.top) / 2 : st->round, 0); textr(dc, rib_name(i), &r, TC, act ? p->sel_text : p->text); }
        else { if (hot && !act) fillr(dc, &r, p->hover); if (act) { RECT t = r; fillr(dc, &t, p->tool); fill4(dc, r.left, r.bottom - 3, r.right, r.bottom, p->accent); } textr(dc, rib_name(i), &r, TC, act ? p->text : p->dim); } }
    if (g_td && g_tdk == 2 && g_tdto >= 0) { int a = rib_pos_of(g_tdp); RECT rr2 = LY.ribtab[rib_id_at(g_tdto)]; int bx = g_tdto > a ? rr2.right : rr2.left; fill4(dc, bx - 1, rt.top + 3, bx + 2, rt.bottom - 3, p->accent); }
    RECT cr = LY.ribcol; if (in_rect(&cr, g_mx, g_my)) rrect(dc, &cr, p->hover, p->hover, 3, 0); int cx = (cr.left + cr.right) / 2, cy = (cr.top + cr.bottom) / 2; if (C.ribbon_open) { linec(dc, cx - 4, cy + 2, cx, cy - 2, p->dim, 2); linec(dc, cx, cy - 2, cx + 5, cy + 2, p->dim, 2); } else { linec(dc, cx - 4, cy - 2, cx, cy + 2, p->dim, 2); linec(dc, cx, cy + 2, cx + 5, cy - 2, p->dim, 2); }
    if (!C.ribbon_open) fill4(dc, 0, rt.bottom - 1, rt.right, rt.bottom, p->line);
    g_nrb = 0; if (!LY.has_strip) return; RECT sr = LY.strip; fillr(dc, &sr, mixc(p->tool, p->bg, 0.5)); fill4(dc, 0, sr.top, sr.right, sr.top + 1, p->line); fill4(dc, 0, sr.bottom - 1, sr.right, sr.bottom, p->line);
    RBI it[RB_MAX]; int n = rb_items(C.ribbon_tab, it); int x = px(8) - g_strip_off; Tab *t = curtab(); int real = t->path[0] && !is_special(t->path); int ns = sel_count(t, NULL); SelectObject(dc, S.font_small);
    for (int i = 0; i < n && g_nrb < 60; i++) { int w = tw_(it[i].label, S.font_small) + px(20); if (w < px(58)) w = px(58); RECT b = { x, sr.top + px(4), x + w, sr.bottom - px(4) }; if (b.left > sr.right) break; if (b.left < sr.left + px(2) || b.right > sr.right - px(4)) { x += w + px(2); continue; }
        int id = it[i].id & 0x3FFF, en = 1; if (id == CMD_PASTE) en = S.clip.n > 0 && real; else if (id == CMD_NEWFOLDER || id == CMD_NEWFILE || id == CMD_SHORTCUT_HERE) en = real; else if (id == CMD_CUT || id == CMD_COPY || id == CMD_DELETE || id == CMD_COMPRESS_ZIP || id == CMD_COMPRESS_7Z || id == CMD_COMPRESS_TGZ || id == CMD_COMPRESS_RAR || id == CMD_SHORTCUT) en = ns > 0;
        else if (id == CMD_VIEW_LOCK) en = real;
        else if (id == CMD_APP_7ZIP || id == CMD_APP_WINRAR) { app_probe(); en = id == CMD_APP_7ZIP ? g_app7 : g_appr; }
        else if (id == CMD_RENAME || id == CMD_PROPS || id == CMD_COPYPATH || id == CMD_OPENWITH || id == CMD_EXTRACT_MENU || id == CMD_ADMIN || id == CMD_FOLDERCOLOR || id == CMD_SETICON) en = ns == 1 || (id == CMD_COPYPATH && ns >= 1);
        int on = cmd_checked(id) && !(it[i].id & 0x4000), hot = in_rect(&b, g_mx, g_my) && en; if (on) rrect(dc, &b, p->sel, p->accent, st->round > 8 ? 6 : st->round, 1); else if (hot) rrect(dc, &b, p->hover, p->hover, st->round > 8 ? 6 : st->round, 0);
        RECT gr = { b.left, b.top, b.right, b.top + (b.bottom - b.top) * 6 / 10 }; COLORREF fg = en ? (on ? p->sel_text : p->text) : mixc(p->text, p->bg, 0.6); rb_glyph(dc, it[i].id, &gr, fg); if (en && (id == CMD_APP_7ZIP || id == CMD_APP_WINRAR)) { RECT dd = { b.right - px(11), b.top + px(3), b.right - px(4), b.top + px(10) }; rrect(dc, &dd, RGB(46, 160, 67), RGB(46, 160, 67), px(4), 0); }
        RECT lr = { b.left + 1, gr.bottom - 2, b.right - 1, b.bottom }; textr(dc, it[i].label, &lr, TC, fg); g_rb[g_nrb] = b; g_rb_id[g_nrb] = en ? it[i].id : 0; g_nrb++; x += w + px(2);
        if (i < n - 1 && (id == CMD_PROPS || id == CMD_PASTE || id == CMD_ABOUT)) {} }
    if (g_strip_off > 0 && x - px(2) < sr.right - px(8)) { g_strip_off -= sr.right - px(8) - (x - px(2)); if (g_strip_off < 0) g_strip_off = 0; }   /* scrolled past the end: pull back */
    SelectObject(dc, S.font);
}
static void draw_toolbar(HDC dc) {
    const Pal *p = &S.pal; const Style *st = cur_style(); Tab *t = curtab(); fillr(dc, &LY.navbar, lay_col(L"navbar", st->layout == LAY_HEADER ? p->cap : p->tool)); lay_paint_widgets(dc); fill4(dc, 0, LY.navbar.bottom - 1, LY.navbar.right, LY.navbar.bottom, p->line); SelectObject(dc, S.font);
    tb_btn(dc, &LY.back, 0, t->hidx > 0, in_rect(&LY.back, g_mx, g_my)); tb_btn(dc, &LY.fwd, 1, t->hidx < t->hist.n - 1, in_rect(&LY.fwd, g_mx, g_my)); tb_btn(dc, &LY.up, 2, t->path[0] != 0, in_rect(&LY.up, g_mx, g_my)); tb_btn(dc, &LY.refresh, 3, 1, in_rect(&LY.refresh, g_mx, g_my));
    tb_btn(dc, &LY.menu, 4, 1, in_rect(&LY.menu, g_mx, g_my)); tb_btn(dc, &LY.setb, 11, 1, in_rect(&LY.setb, g_mx, g_my)); tb_btn(dc, &LY.cmdb, 10, 1, in_rect(&LY.cmdb, g_mx, g_my)); tb_btn(dc, &LY.osb, 12, 1, in_rect(&LY.osb, g_mx, g_my));
    int rr = st->round > 12 ? (LY.addr.bottom - LY.addr.top) / 2 : st->round; rrect(dc, &LY.addr, lay_col(L"addr", p->input), p->input_border, rr, 1); if (!S.addr_edit) draw_crumbs(dc);
    rrect(dc, &LY.search, lay_col(L"search", p->input), p->input_border, rr, 1); RECT mg = { LY.search.left + px(4), LY.search.top, LY.search.left + px(4) + (LY.search.bottom - LY.search.top), LY.search.bottom }; tb_glyph(dc, 5, &mg, p->dim);
    int fh = LY.search.bottom - LY.search.top, bs = px(14); RECT cb = { LY.sub.left + px(2), LY.sub.top + (fh - bs) / 2, LY.sub.left + px(2) + bs, LY.sub.top + (fh - bs) / 2 + bs }; draw_check(dc, &cb, C.search_subfolders, in_rect(&LY.sub, g_mx, g_my), 0);
    SelectObject(dc, S.font_small); RECT sl = { cb.right + px(3), LY.sub.top, LY.sub.right, LY.sub.bottom }; textr(dc, L"Sub", &sl, TL, p->text); SelectObject(dc, S.font);
    if (in_rect(&LY.sdrop, g_mx, g_my)) rrect(dc, &LY.sdrop, p->hover, p->hover, 3, 0); int cx = (LY.sdrop.left + LY.sdrop.right) / 2, cy = (LY.sdrop.top + LY.sdrop.bottom) / 2; linec(dc, cx - 4, cy - 2, cx, cy + 2, p->dim, 2); linec(dc, cx, cy + 2, cx + 5, cy - 2, p->dim, 2);
    if (C.search_ext[0]) { RECT d = { LY.sdrop.left - px(8), cy - 3, LY.sdrop.left - px(2), cy + 3 }; ellipsec(dc, &d, p->accent, p->accent, 1); }
}
static void draw_tabs(HDC dc) {
    if (!TABS_ON()) return; const Pal *p = &S.pal; RECT tr = LY.tabs; fillr(dc, &tr, p->cap); SelectObject(dc, S.font); int W = tr.right - tr.left, tw = px(180), pw = px(40); if (S.ntabs * tw > W - pw) tw = (W - pw) / S.ntabs; int x = tr.left + px(4);
    for (int i = 0; i < S.ntabs; i++) { Tab *t = &S.tabs[i]; RECT r = { x, tr.top + px(3), x + tw - px(2), tr.bottom }; g_tabr[i] = r; int act = i == S.cur; COLORREF bg = act ? p->bg : (in_rect(&r, g_mx, g_my) ? p->hover : p->cap);
        rrect(dc, &r, bg, bg, 4, 0); if (act) fill4(dc, r.left + 2, r.bottom - 2, r.right - 2, r.bottom, p->accent);
        const WCHAR *n = !t->path[0] ? L"This PC" : is_special(t->path) ? special_label(t->path) : (base_name(t->path)[0] ? base_name(t->path) : t->path); RECT tx = { r.left + px(8), r.top, r.right - (t->pinned ? px(8) : px(24)), r.bottom }; textr(dc, n, &tx, TL, act ? p->text : p->dim);
        if (t->pinned) { RECT d = { r.right - px(12), (r.top + r.bottom) / 2 - 3, r.right - px(6), (r.top + r.bottom) / 2 + 3 }; ellipsec(dc, &d, p->accent, p->accent, 1); }
        else if (S.ntabs > 1) { int cx = r.right - px(12), cy = (r.top + r.bottom) / 2; COLORREF cc = in_rect(&r, g_mx, g_my) ? p->text : p->dim; linec(dc, cx - 3, cy - 3, cx + 4, cy + 4, cc, 1); linec(dc, cx - 3, cy + 3, cx + 4, cy - 4, cc, 1); } x += tw; }
    if (g_td && g_tdk == 1 && g_tdto >= 0 && g_tdto < S.ntabs) { RECT q = g_tabr[g_tdto]; int bx = g_tdto > g_tdp ? q.right : q.left; fill4(dc, bx - 1, tr.top + 3, bx + 2, tr.bottom - 2, p->accent); }
    g_tabplus = (RECT){ x + px(2), tr.top + px(3), x + px(2) + px(28), tr.bottom }; tb_glyph(dc, 6, &g_tabplus, in_rect(&g_tabplus, g_mx, g_my) ? p->text : p->dim); fill4(dc, 0, tr.bottom - 1, tr.right, tr.bottom, p->line);
}
static void sort_arrow(HDC dc, int cx, int cy, COLORREF c, int up) { POINT t[3]; if (up) { t[0] = (POINT){ cx - 4, cy + 2 }; t[1] = (POINT){ cx + 4, cy + 2 }; t[2] = (POINT){ cx, cy - 3 }; } else { t[0] = (POINT){ cx - 4, cy - 2 }; t[1] = (POINT){ cx + 4, cy - 2 }; t[2] = (POINT){ cx, cy + 3 }; } poly(dc, t, 3, c); }
/* drag/rubber state (declared here: used by drawing) */
static struct { int rb_on, rb_x0, rb_y0, rb_x1, rb_y1; int drag_pend, dragging, drag_x0, drag_y0, drop_item, drop_nav; SL base; } g_in;
static BOOL (WINAPI *p_alpha)(HDC, int, int, int, int, HDC, int, int, int, int, BLENDFUNCTION);
static void fill_alpha(HDC dc, const RECT *r, COLORREF c, int a) {
    int w = r->right - r->left, h = r->bottom - r->top; if (w <= 0 || h <= 0) return; if (!p_alpha) { HMODULE m = LoadLibraryW(L"msimg32.dll"); if (m) *(FARPROC *)&p_alpha = GetProcAddress(m, "AlphaBlend"); }
    if (!p_alpha) { framer(dc, r, c); return; } HDC m = CreateCompatibleDC(dc); HBITMAP b = CreateCompatibleBitmap(dc, 1, 1); HGDIOBJ o = SelectObject(m, b); SetPixel(m, 0, 0, c); BLENDFUNCTION bf = { AC_SRC_OVER, 0, (BYTE)a, 0 }; p_alpha(dc, r->left, r->top, w, h, m, 0, 0, 1, 1, bf); SelectObject(m, o); DeleteObject(b); DeleteDC(m);
}
static void draw_content(HDC dc) {
    const Pal *p = &S.pal; const Style *st = cur_style(); Tab *t = curtab(); int m = view_mode(); int budget = 10; g_thumb_more = 0; g_icon_more = 0; g_icon_deadline = C.lazy_icons ? GetTickCount() + 45 : 0; fillr(dc, &LY.content, p->bg); clamp_scroll(); int rr = st->round > 8 ? 6 : st->round;
    if (m == 0) { int c[5]; col_x(LY.body.right - LY.body.left, c); RECT h = LY.hdr; fillr(dc, &h, p->hdr_bg); static const WCHAR *lab[4] = { L"Name", L"Date modified", L"Type", L"Size" }; static const WCHAR *key[4] = { L"name", L"date", L"type", L"size" }; SelectObject(dc, S.font_small);
        for (int i = 0; i < 4; i++) { RECT r = { h.left + c[i], h.top, h.left + c[i + 1], h.bottom }; RECT tr = { r.left + px(8) + (i == 0 ? gutter() : 0), r.top, r.right - px(18), r.bottom }; textr(dc, t->searching && i == 2 ? L"Location" : lab[i], &tr, TL | (i == 3 ? DT_RIGHT : 0), p->hdr);
            if (!wcscmp(C.sort, key[i])) sort_arrow(dc, r.right - px(10), (r.top + r.bottom) / 2, p->hdr, C.asc); if (i) fill4(dc, r.left, r.top + 3, r.left + 1, r.bottom - 3, p->line); }
        fill4(dc, h.left, h.bottom - 1, h.right, h.bottom, p->line); }
    HRGN rg = CreateRectRgn(LY.body.left, LY.body.top, LY.body.right, LY.body.bottom); SelectClipRgn(dc, rg); DeleteObject(rg);
    int first = 0, last = t->nv - 1; if (m == 0) { int rh = px(st->row_h); first = t->scroll / rh; last = (t->scroll + LY.body.bottom - LY.body.top) / rh; if (last >= t->nv) last = t->nv - 1; }
    int c[5]; col_x(LY.body.right - LY.body.left, c); int gt = gutter(); if (m == 3) { draw_thispc(dc); first = 0; last = -1; }
    for (int vi = first < 0 ? 0 : first; vi <= last; vi++) {
        Item *it = &t->it[t->view[vi]]; RECT r = item_rect(vi); if (r.bottom < LY.body.top || r.top > LY.body.bottom) continue; int hov = in_rect(&r, g_mx, g_my) && in_rect(&LY.body, g_mx, g_my) && !g_in.dragging; COLORREF bg = p->bg, fg = p->text;
        if (m == 0 && st->zebra && (vi & 1)) bg = p->zebra; if (it->sel) { bg = p->sel; fg = p->sel_text; } else if (hov) bg = p->hover;
        if (g_in.dragging && vi == g_in.drop_item) { bg = p->accent; fg = contrast(p->accent); }
        if (bg != p->bg) { if (m == 0) { RECT q = r; if (rr > 2) { q.left += px(4); q.right -= px(4); } rrect(dc, &q, bg, bg, rr > 2 ? rr : 0, 0); } else rrect(dc, &r, bg, bg, rr, 0); }
        if (vi == t->focus) { RECT q = { r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 }; HPEN pn = CreatePen(PS_DOT, 1, it->sel ? fg : p->dim); HGDIOBJ op = SelectObject(dc, pn), ob = SelectObject(dc, GetStockObject(NULL_BRUSH)); Rectangle(dc, q.left, q.top, q.right, q.bottom); SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pn); }
        if (m == 0) {
            int isz = px(18); int iy = r.top + (r.bottom - r.top - isz) / 2; SelectObject(dc, S.font); draw_item_icon(dc, it, r.left + px(10) + gt, iy, isz, 0, &budget, 0);
            RECT nr = { r.left + px(10) + gt + isz + px(8), r.top, r.left + c[1] - px(4), r.bottom }; textr(dc, it->name, &nr, TL, fg); WCHAR b[64]; RECT dr = { r.left + c[1] + px(8), r.top, r.left + c[2] - px(4), r.bottom }; fmt_date(&it->mt, b, 64); textr(dc, b, &dr, TL, it->sel ? fg : p->dim);
            RECT tr = { r.left + c[2] + px(8), r.top, r.left + c[3] - px(4), r.bottom }; textr(dc, it->type, &tr, TL, it->sel ? fg : p->dim); RECT sr = { r.left + c[3], r.top, r.left + c[4] - px(12), r.bottom };
            if (!it->dir || it->kind == 1) { if (it->size || !it->dir) fmt_bytes(it->size, b, 64); else b[0] = 0; textr(dc, b, &sr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT, it->sel ? fg : p->dim); }
            if (C.checkboxes && it->kind != 1 && (it->sel || (in_rect(&r, g_mx, g_my) && in_rect(&LY.body, g_mx, g_my)))) { RECT cb = check_rect(vi); draw_check(dc, &cb, it->sel, in_rect(&cb, g_mx, g_my), 0); }
        } else if (m == 1) {
            int isz = px(C.icon_size); draw_item_icon(dc, it, r.left + (r.right - r.left - isz) / 2, r.top + px(6), isz, 1, &budget, 1); SelectObject(dc, S.font_small);
            RECT nr = { r.left + px(3), r.top + isz + px(10), r.right - px(3), r.bottom - px(2) }; textr(dc, it->name, &nr, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS, fg);
            if (C.checkboxes && it->kind != 1 && (it->sel || (in_rect(&r, g_mx, g_my) && in_rect(&LY.body, g_mx, g_my)))) { RECT cb = check_rect(vi); draw_check(dc, &cb, it->sel, in_rect(&cb, g_mx, g_my), 1); }
        } else {
            int isz = px(40); draw_item_icon(dc, it, r.left + px(8), r.top + (r.bottom - r.top - isz) / 2, isz, 1, &budget, 1); int x0 = r.left + isz + px(16); WCHAR b[64];
            RECT n1 = { x0, r.top + px(4), r.right - px(24), r.top + (r.bottom - r.top) / 2 + 2 }; SelectObject(dc, S.font); textr(dc, it->name, &n1, TL, fg); SelectObject(dc, S.font_small); RECT n2 = { x0, n1.bottom - 2, r.right - px(4), r.bottom - px(2) };
            if (it->dir) wfmt(b, 64, L"%ls", it->type); else { WCHAR s[32]; fmt_bytes(it->size, s, 32); wfmt(b, 64, L"%ls - %ls", it->type, s); } textr(dc, b, &n2, TL, it->sel ? fg : p->dim);
            if (C.checkboxes && it->kind != 1 && (it->sel || (in_rect(&r, g_mx, g_my) && in_rect(&LY.body, g_mx, g_my)))) { RECT cb = check_rect(vi); draw_check(dc, &cb, it->sel, in_rect(&cb, g_mx, g_my), 1); }
        }
    }
    if (!t->nv) { SelectObject(dc, S.font); RECT r = LY.body; r.top += px(30); textr(dc, S.status_msg[0] && !t->searching ? S.status_msg : (t->searching ? L"Searching..." : (t->filter[0] ? L"No matching items" : (!wcscmp(t->path, L"::trash") ? L"The Recycle Bin is empty" : (!wcscmp(t->path, L"::winlator") ? L"No Winlator backups yet - choose Backup containers to create a .wcb" : !wcscmp(t->path, L"::games") ? L"No games yet - right-click and choose Add game to back up its saves" : !wcscmp(t->path, L"::apps") ? L"No programs found - use Add application" : L"This folder is empty")))), &r, DT_CENTER | DT_SINGLELINE, p->dim); }
    if (g_in.rb_on) { RECT q = { g_in.rb_x0 < g_in.rb_x1 ? g_in.rb_x0 : g_in.rb_x1, 0, g_in.rb_x0 < g_in.rb_x1 ? g_in.rb_x1 : g_in.rb_x0, 0 }; int y0 = g_in.rb_y0 - t->scroll + LY.body.top, y1 = g_in.rb_y1 - t->scroll + LY.body.top; q.top = y0 < y1 ? y0 : y1; q.bottom = y0 < y1 ? y1 : y0; q.left += LY.body.left; q.right += LY.body.left;
        fill_alpha(dc, &q, p->accent, 60); framer(dc, &q, p->accent); }
    SelectClipRgn(dc, NULL);
    int th = total_h(), vh = LY.sb.bottom - LY.sb.top; fillr(dc, &LY.sb, p->bg);
    if (th > vh && vh > 0) { int tl = vh * vh / th; if (tl < px(24)) tl = px(24); int rng = vh - tl, mx = th - vh; int ty = LY.sb.top + (mx ? (int)((double)t->scroll / mx * rng) : 0); RECT tr = { LY.sb.left + px(3), ty, LY.sb.right - px(3), ty + tl }; rrect(dc, &tr, S.dragsb ? mixc(p->sb_thumb, p->text, 0.3) : p->sb_thumb, p->sb_thumb, 4, 0); }
    g_icon_deadline = 0; if (g_icon_more || g_thumb_more) SetTimer(S.hwnd, TIMER_MORE, 30, NULL);
}
static void draw_nav(HDC dc) {
    const Pal *p = &S.pal; const Style *st = cur_style(); Tab *t = curtab(); RECT nr = LY.nav; fillr(dc, &nr, lay_col(L"nav", p->side)); if (C.nav_right) fill4(dc, nr.left, nr.top, nr.left + 1, nr.bottom, p->line); else fill4(dc, nr.right - 1, nr.top, nr.right, nr.bottom, p->line);
    HRGN rg = CreateRectRgn(nr.left, nr.top, nr.right - 1, nr.bottom); SelectClipRgn(dc, rg); DeleteObject(rg); int rh = px(st->nav_row), y = nr.top + px(4) - S.nav_scroll, rr = st->round > 8 ? 6 : st->round;
    if (!S.nnav || g_nav_dirty) nav_rebuild();
    for (int i = 0; i < S.nnav; i++, y += rh) { NavEnt *e = &S.nav[i]; RECT r = { nr.left + px(4), y, nr.right - px(6), y + rh }; if (r.bottom < nr.top || r.top > nr.bottom) continue;
        int cur = wieq(e->path, t->path) && (!e->root || t->path[0] == ':' || !t->path[0]); int hov = i == S.hover_nav; COLORREF fg = p->text;
        if (g_in.dragging && i == g_in.drop_nav) { rrect(dc, &r, p->accent, p->accent, rr, 0); fg = contrast(p->accent); } else if (cur) { rrect(dc, &r, p->nav_sel, p->nav_sel, rr, 0); fg = p->nav_sel_text; } else if (hov) rrect(dc, &r, p->hover, p->hover, rr, 0);
        int ix = r.left + px(e->root ? 6 : 24) + e->depth * px(14), isz = px(16), iy = y + (rh - isz) / 2;
        if (e->root) { int open = e->sect < 4 ? !NAVO(e->sect) : 1, ax = r.left + px(8), ay = y + rh / 2; if (e->sect < 4) { if (open) { linec(dc, ax - 3, ay - 2, ax, ay + 2, p->dim, 1); linec(dc, ax, ay + 2, ax + 4, ay - 2, p->dim, 1); } else { linec(dc, ax - 2, ay - 3, ax + 2, ay, p->dim, 1); linec(dc, ax + 2, ay, ax - 2, ay + 4, p->dim, 1); } }
            ix = r.left + px(20); SelectObject(dc, S.font_big); nav_glyph(dc, e->glyph, ix, iy, isz, cur ? fg : p->accent); }
        else { SelectObject(dc, S.font); if (e->exp >= 0) { int ax = ix - px(12), ay = y + rh / 2; if (e->exp) { linec(dc, ax - 3, ay - 2, ax, ay + 2, p->dim, 1); linec(dc, ax, ay + 2, ax + 4, ay - 2, p->dim, 1); } else { linec(dc, ax - 2, ay - 3, ax + 2, ay, p->dim, 1); linec(dc, ax + 2, ay, ax - 2, ay + 4, p->dim, 1); } }
            if (e->glyph == 5) nav_glyph(dc, 5, ix, iy, isz, fg); else nav_folder_glyph(dc, ix, iy, isz, folder_col(e->path, st->folder)); }
        RECT tx = { ix + isz + px(8), y, r.right - px(4), y + rh }; textr(dc, e->label, &tx, TL, fg);
        if (g_navd && g_navd_drop >= 0 && e->blk == g_navd_drop) { int first = i == 0 || S.nav[i - 1].blk != e->blk, last = i == S.nnav - 1 || S.nav[i + 1].blk != e->blk; if (!g_navd_after && first) fill4(dc, nr.left + 2, y, nr.right - 3, y + 2, p->accent); if (g_navd_after && last) fill4(dc, nr.left + 2, y + rh - 2, nr.right - 3, y + rh, p->accent); } }
    SelectClipRgn(dc, NULL);
}
static void draw_preview(HDC dc) {
    if (LY.preview.right - LY.preview.left < 2) return; const Pal *p = &S.pal; RECT pr = LY.preview; fillr(dc, &pr, lay_col(L"preview", p->side)); fill4(dc, pr.left, pr.top, pr.left + 1, pr.bottom, p->line);
    if (in_rect(&LY.split, g_mx, g_my)) { if (LY.split.right - LY.split.left > LY.split.bottom - LY.split.top) fill4(dc, LY.split.left, LY.split.top + px(2), LY.split.right, LY.split.top + px(4), p->accent); else fill4(dc, LY.split.left + px(2), LY.split.top, LY.split.left + px(4), LY.split.bottom, p->accent); }
    HRGN rg = CreateRectRgn(pr.left + 1, pr.top, pr.right, pr.bottom); SelectClipRgn(dc, rg); DeleteObject(rg); PV *v = &g_pv;
    if (!S.prev.path[0]) { SelectObject(dc, S.font); textr(dc, L"Select a file to preview", &pr, TC, p->dim); SelectClipRgn(dc, NULL); g_pc_panel.nb = 0; return; }
    pv_layout(&g_pc_panel, pr, 0); WCHAR meta[220], sz[32], dt[40]; fmt_bytes(S.prev.size, sz, 32); fmt_date(&S.prev.mt, dt, 40);
    if (S.prev.dir) wfmt(meta, 220, L"%ls\n%ls", S.prev.type, dt); else wfmt(meta, 220, L"%ls - %ls\n%ls%ls%ls", S.prev.type, sz, dt, v->info[0] ? L"\n" : L"", v->info);
    pv_paint(dc, &g_pc_panel, base_name(S.prev.path), meta);
    if (v->kind == PK_MEDIA && g_vid.open && g_vid.video && !g_fullwnd) { RECT vr = g_pc_panel.body; vid_place(&vr); }
    SelectClipRgn(dc, NULL);
}
static void draw_status(HDC dc) {
    const Pal *p = &S.pal; Tab *t = curtab(); RECT r = LY.status; fillr(dc, &r, lay_col(L"status", p->status)); fill4(dc, r.left, r.top, r.right, r.top + 1, p->line); SelectObject(dc, S.font_small); u64 by; int ns = sel_count(t, &by); WCHAR m[400], b[40], b2[40];
    int nd = 0, nf = 0; u64 tot = 0; for (int i = 0; i < t->nv; i++) { Item *x = &t->it[t->view[i]]; if (x->dir) nd++; else { nf++; tot += x->size; } }
    WCHAR jm[200]; if (pg_status(jm, 200)) scpy(m, 400, jm); else if (S.status_msg[0] && t->searching) scpy(m, 400, S.status_msg);
    else { fmt_bytes(tot, b, 40); if (C.show_counts) wfmt(m, 400, L"%d folder%ls, %d file%ls  -  %ls", nd, nd == 1 ? L"" : L"s", nf, nf == 1 ? L"" : L"s", b); else wfmt(m, 400, L"%d item%ls", t->nv, t->nv == 1 ? L"" : L"s");
        if (ns) { fmt_bytes(by, b2, 40); wfmt(m + lstrlenW(m), 100, L"    |    %d selected%ls%ls", ns, by ? L"  " : L"", by ? b2 : L""); }
        if (!ns && t->path[0] && !is_special(t->path)) { u64 tt; u64 fr = free_space(t->path, &tt); if (tt) { fmt_bytes(fr, b2, 40); wfmt(m + lstrlenW(m), 100, L"    |    %ls free", b2); } } }
    RECT tr = { r.left + px(12), r.top, LY.views[0].left - px(8), r.bottom }; textr(dc, m, &tr, TL, p->dim); int cur = view_mode();
    for (int i = 0; i < 3; i++) { RECT v = LY.views[i]; if (cur == i) rrect(dc, &v, p->sel, p->sel, 3, 0); else if (in_rect(&v, g_mx, g_my)) rrect(dc, &v, p->hover, p->hover, 3, 0); tb_glyph(dc, 7 + i, &v, cur == i ? p->sel_text : p->dim); }
}
static void pg_draw(HDC dc) {   /* one progress panel per running operation, stacked upwards: title, percent, bar, current item, Cancel */
    memset(g_pg_cancel, 0, sizeof g_pg_cancel); const Pal *p = &S.pal; int w = px(430), h = px(86), gap = px(6), k = 0;
    for (int sl = 0; sl < MAXPG; sl++) {
        PG *g = &g_pgs[sl]; if (!g->active) continue; int bot = LY.status.top - px(10) - k * (h + gap); k++;
        RECT r = { LY.status.right - w - px(14), bot - h, LY.status.right - px(14), bot }; if (r.left < px(8)) r.left = px(8); if (r.top < 0) break;
        RECT sh = { r.left + px(3), r.top + px(4), r.right + px(3), r.bottom + px(4) }; rrect(dc, &sh, RGB(0, 0, 0), RGB(0, 0, 0), 10, 0); rrect(dc, &r, p->cap, p->accent, 10, 1);
        LONG tot = g->total, dn = g->done; int pc = tot > 0 ? (int)((double)dn * 100.0 / tot) : 0; if (pc > 100) pc = 100; WCHAR t[160]; DWORD el = (GetTickCount() - g->t0) / 1000;
        if (tot > 0) wfmt(t, 160, L"%ls  -  %d%%", g->title, pc); else wfmt(t, 160, L"%ls...", g->title);
        SelectObject(dc, S.font_big); RECT tr = { r.left + px(14), r.top + px(8), r.right - px(100), r.top + px(30) }; textr(dc, t, &tr, TL, p->text);
        RECT cb = { r.right - px(86), r.top + px(8), r.right - px(12), r.top + px(32) }; g_pg_cancel[sl] = cb; rrect(dc, &cb, in_rect(&cb, g_mx, g_my) ? p->hover : p->btn, p->line, 6, 1); SelectObject(dc, S.font_small); textr(dc, g->cancel ? L"Stopping..." : L"Cancel", &cb, TC, p->text);
        RECT bar = { r.left + px(14), r.top + px(38), r.right - px(14), r.top + px(48) }; rrect(dc, &bar, p->btn, p->line, 5, 1);
        if (tot > 0) { RECT f = bar; f.right = bar.left + (int)((bar.right - bar.left) * (double)pc / 100.0); if (f.right > f.left + px(4)) rrect(dc, &f, p->accent, p->accent, 5, 0); }
        else { int bw = (bar.right - bar.left) / 4, pos = (int)((GetTickCount() / 8) % (DWORD)((bar.right - bar.left) + bw)) - bw; RECT f = { bar.left + (pos > 0 ? pos : 0), bar.top, bar.left + pos + bw, bar.bottom }; if (f.right > bar.right) f.right = bar.right; if (f.right > f.left) rrect(dc, &f, p->accent, p->accent, 5, 0); }
        WCHAR it[MAX_PATH + 40]; wfmt(it, MAX_PATH + 40, L"%ls   (%lu s)", g->item, (unsigned long)el); RECT ir = { r.left + px(14), r.top + px(54), r.right - px(14), r.bottom - px(8) }; textr(dc, it, &ir, TL, p->dim);
    }
}
static void draw_client(HDC dc, int W, int H) {
    g_vid_painted = 0;
    const Pal *p = &S.pal; RECT all = { 0, 0, W, H }; fillr(dc, &all, p->bg); do_layout(W, H); SetBkMode(dc, TRANSPARENT);
    draw_caption(dc); { const char *zo = fr_zorder(); for (int zk = 0; zk < 7; zk++) switch (zo[zk]) { case '0': draw_ribbon(dc); break; case '1': draw_toolbar(dc); break; case '2': draw_tabs(dc); break; case '3': draw_nav(dc); break; case '4': draw_content(dc); break; case '5': draw_preview(dc); break; case '6': draw_status(dc); break; } } lay_draw_launchers(dc); pg_draw(dc); lay_overlay(dc, W, H);
    if (!g_maxed) { RECT wb = all; HBRUSH nb = (HBRUSH)GetStockObject(NULL_BRUSH); (void)nb; framer(dc, &wb, p->border); }
    if (g_in.dragging) { WCHAR t[300]; u64 by; int ns = sel_count(curtab(), &by); const WCHAR *dest = NULL; if (g_in.drop_item >= 0 && g_in.drop_item < curtab()->nv) dest = curtab()->it[curtab()->view[g_in.drop_item]].name; else if (g_in.drop_nav >= 0 && g_in.drop_nav < S.nnav) dest = S.nav[g_in.drop_nav].label;
        wfmt(t, 300, L"%ls %d item%ls%ls%ls", GetKeyState(VK_CONTROL) < 0 ? L"Copy" : L"Move", ns, ns == 1 ? L"" : L"s", dest ? L" to " : L"", dest ? dest : L""); SelectObject(dc, S.font); int tw = text_w(dc, t) + px(20), th = px(26); RECT r = { g_mx + px(14), g_my + px(10), g_mx + px(14) + tw, g_my + px(10) + th };
        if (r.right > W) { r.left -= r.right - W; r.right = W; } rrect(dc, &r, p->accent, p->accent, 5, 0); textr(dc, t, &r, TC, contrast(p->accent)); }
    if (S.toast[0] && GetTickCount() - S.toast_t < 3000) { SelectObject(dc, S.font); int tw = text_w(dc, S.toast) + px(36), th = px(34); RECT r = { (W - tw) / 2, LY.status.top - th - px(14), (W + tw) / 2, LY.status.top - px(14) }; rrect(dc, &r, p->dark ? RGB(70, 70, 70) : RGB(40, 40, 40), p->border, 8, 1); textr(dc, S.toast, &r, TC, RGB(255, 255, 255)); }
}

/* ========================================================================== */
/* EXTRAS: This-PC tiles, built-in extension icons, alpha custom icons        */
/* ========================================================================== */
static int pc_style(void) {
    const WCHAR *k = cur_style()->key;
    if (!wcscmp(k, L"macos") || !wcscmp(k, L"ubuntu") || !wcscmp(k, L"zorin") || !wcscmp(k, L"mint") || !wcscmp(k, L"chromeos") || !wcscmp(k, L"kde")) return 1;
    if (!wcscmp(k, L"total") || !wcscmp(k, L"mc") || !wcscmp(k, L"opus") || !wcscmp(k, L"haiku") || !wcscmp(k, L"neon") || !wcscmp(k, L"xfce")) return 2; return 0;
}
static int pc_geom(int *cw, int *chh, int *per) {
    int bw = LY.body.right - LY.body.left - px(24), s = pc_style(); if (s == 0) { *cw = px(284); *chh = px(86); } else if (s == 1) { *cw = px(172); *chh = px(146); } else { *cw = bw; *chh = px(34); }
    *per = bw / (*cw ? *cw : 1); if (*per < 1 || s == 2) *per = 1; return 3;
}
static int pc_nf(void) { Tab *t = curtab(); int n = 0; for (int i = 0; i < t->nv; i++) if (t->it[t->view[i]].kind != 1) n++; return n; }
static RECT pc_rect(int vi) {
    int cw, ch, per; pc_geom(&cw, &ch, &per); int nf = pc_nf(), hh = px(38), x0 = LY.body.left + px(12), y0 = LY.body.top + px(6), s = pc_style();
    int yd = y0 + (nf ? hh + ((nf + per - 1) / per) * ch + px(12) : 0); RECT r; int k = vi < nf ? vi : vi - nf, base = vi < nf ? y0 + hh : yd + hh;
    r.left = x0 + (k % per) * cw; r.top = base + (k / per) * ch; r.right = r.left + cw - (s == 2 ? 0 : px(8)); r.bottom = r.top + ch - px(6); return r;
}
static int pc_total_h(void) {
    Tab *t = curtab(); int cw, ch, per; pc_geom(&cw, &ch, &per); int nf = pc_nf(), nd = t->nv - nf, hh = px(38); int h = px(6);
    if (nf) h += hh + ((nf + per - 1) / per) * ch + px(12); if (nd) h += hh + ((nd + per - 1) / per) * ch; return h + px(16) + px(C.drag_margin);
}
static void paint_drive(HDC dc, int x, int y, int s, COLORREF col) {
    RECT b = { x, y + s * 28 / 100, x + s, y + s * 78 / 100 }; rrect(dc, &b, shadec(col, 0.65), shadec(col, 0.65), s / 7, 1); RECT bi = { x + 1, y + s * 28 / 100 + 1, x + s - 1, y + s * 78 / 100 - 1 }; grad_round(dc, &bi, shadec(col, 1.2), shadec(col, 0.92), s / 8);
    fill4(dc, x + s / 10, y + s * 40 / 100, x + s * 9 / 10, y + s * 46 / 100, shadec(col, 0.55)); RECT led = { x + s * 76 / 100, y + s * 60 / 100, x + s * 86 / 100, y + s * 68 / 100 }; fillr(dc, &led, RGB(80, 220, 100));
    fill4(dc, x + s / 8, y + s * 62 / 100, x + s * 5 / 10, y + s * 66 / 100, shadec(col, 1.3));
}
static void pc_titles(WCHAR *h1, WCHAR *h2, int nf, int nd) {
    const WCHAR *k = cur_style()->key; int s = pc_style();
    if (!wcscmp(k, L"macos")) { wfmt(h1, 60, L"Favourites"); wfmt(h2, 60, L"Locations"); }
    else if (!wcscmp(k, L"chromeos")) { wfmt(h1, 60, L"My files"); wfmt(h2, 60, L"Storage devices"); }
    else if (s == 1) { wfmt(h1, 60, L"Places"); wfmt(h2, 60, L"Devices"); }
    else if (s == 2) { wfmt(h1, 60, L"Folders"); wfmt(h2, 60, L"Drives"); }
    else { wfmt(h1, 60, L"Folders (%d)", nf); wfmt(h2, 60, L"Devices and drives (%d)", nd); }
}
static void draw_thispc(HDC dc) {
    const Pal *p = &S.pal; Tab *t = curtab(); int s = pc_style(), cw, ch, per; pc_geom(&cw, &ch, &per); int nf = pc_nf(), nd = t->nv - nf, rr = cur_style()->round > 8 ? 8 : cur_style()->round; WCHAR h1[64], h2[64]; pc_titles(h1, h2, nf, nd); int bud = 8;
    SelectObject(dc, S.font_big);
    for (int sec = 0; sec < 2; sec++) { int cnt = sec ? nd : nf; if (!cnt) continue; RECT r0 = item_rect(sec ? nf : 0); int hy = r0.top - px(32); RECT hr = { LY.body.left + px(14), hy, LY.body.right - px(10), hy + px(26) }; const WCHAR *tt = sec ? h2 : h1;
        textr(dc, tt, &hr, TL, s == 2 ? p->accent : p->text); int tw = text_w(dc, tt); fill4(dc, hr.left + tw + px(10), hy + px(13), hr.right, hy + px(14), p->line); }
    SelectObject(dc, S.font);
    for (int vi = 0; vi < t->nv; vi++) {
        Item *it = &t->it[t->view[vi]]; RECT r = item_rect(vi); if (r.bottom < LY.body.top || r.top > LY.body.bottom) continue; int hov = in_rect(&r, g_mx, g_my) && in_rect(&LY.body, g_mx, g_my) && !g_in.dragging; COLORREF fg = p->text, bg = p->bg;
        if (it->sel) { bg = p->sel; fg = p->sel_text; } else if (hov) bg = p->hover; if (g_in.dragging && vi == g_in.drop_item) { bg = p->accent; fg = contrast(p->accent); }
        if (bg != p->bg) rrect(dc, &r, bg, bg, rr, 0); else if (s == 0 && it->kind == 1) rrect(dc, &r, p->bg, p->line, rr, 1);
        if (vi == t->focus) { RECT q = { r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 }; framer(dc, &q, it->sel ? fg : p->dim); }
        int drive = it->kind == 1; double used = (drive && it->size) ? 1.0 - (double)it->freeb / (double)it->size : 0; WCHAR a[40], b[40], line[100]; if (drive) { fmt_bytes(it->freeb, a, 40); fmt_bytes(it->size, b, 40); wfmt(line, 100, L"%ls free of %ls", a, b); }
        COLORREF barc = used > 0.9 ? RGB(218, 56, 56) : p->accent;
        if (s == 0) { int isz = px(50); int ix = r.left + px(12), iy = r.top + (r.bottom - r.top - isz) / 2; if (drive) paint_drive(dc, ix, iy, isz, mixc(p->dim, p->text, 0.35)); else draw_item_icon(dc, it, ix, iy, isz, 0, &bud, 0);
            RECT nr = { ix + isz + px(12), r.top + px(drive ? 12 : 0), r.right - px(8), drive ? r.top + px(34) : r.bottom }; textr(dc, it->name, &nr, TL, fg);
            if (drive) { RECT bar = { nr.left, r.top + px(38), r.right - px(14), r.top + px(48) }; rrect(dc, &bar, p->sb_track, p->border, 2, 1); if (it->size) { RECT f = bar; f.right = f.left + (int)((bar.right - bar.left) * used); if (f.right > f.left) rrect(dc, &f, barc, barc, 2, 0); }
                SelectObject(dc, S.font_small); RECT lr = { nr.left, r.top + px(52), r.right - px(8), r.bottom - px(4) }; textr(dc, line, &lr, TL, it->sel ? fg : p->dim); SelectObject(dc, S.font); } }
        else if (s == 1) { int isz = px(64); int ix = r.left + (r.right - r.left - isz) / 2; if (drive) paint_drive(dc, ix, r.top + px(12), isz, mixc(p->dim, p->text, 0.35)); else draw_item_icon(dc, it, ix, r.top + px(12), isz, 0, &bud, 0);
            RECT nr = { r.left + px(4), r.top + px(82), r.right - px(4), r.top + px(102) }; textr(dc, it->name, &nr, TC | DT_END_ELLIPSIS, fg);
            if (drive) { SelectObject(dc, S.font_small); RECT lr = { r.left + px(4), r.top + px(104), r.right - px(4), r.bottom - px(2) }; textr(dc, line, &lr, TC | DT_END_ELLIPSIS, it->sel ? fg : p->dim); SelectObject(dc, S.font);
                RECT bar = { r.left + px(18), r.bottom - px(12), r.right - px(18), r.bottom - px(6) }; rrect(dc, &bar, p->sb_track, p->border, 2, 1); RECT f = bar; f.right = f.left + (int)((bar.right - bar.left) * used); if (it->size && f.right > f.left) rrect(dc, &f, barc, barc, 2, 0); } }
        else { int isz = px(20); int ix = r.left + px(8), iy = r.top + (r.bottom - r.top - isz) / 2; if (drive) paint_drive(dc, ix, iy, isz, mixc(p->dim, p->text, 0.35)); else draw_item_icon(dc, it, ix, iy, isz, 0, &bud, 0);
            RECT nr = { ix + isz + px(10), r.top, r.right - px(drive ? 360 : 10), r.bottom }; textr(dc, it->name, &nr, TL, fg);
            if (drive) { RECT lr = { r.right - px(220), r.top, r.right - px(10), r.bottom }; textr(dc, line, &lr, TL | DT_RIGHT, it->sel ? fg : p->dim); RECT bar = { r.right - px(350), r.top + px(11), r.right - px(236), r.bottom - px(11) }; rrect(dc, &bar, p->sb_track, p->border, 2, 1); RECT f = bar; f.right = f.left + (int)((bar.right - bar.left) * used); if (it->size && f.right > f.left) rrect(dc, &f, barc, barc, 2, 0); } }
    }
}
/* ---- built-in icons for every extension ---- */
static COLORREF ext_color(const WCHAR *e) {
    if (ext_in(e, L".png.jpg.jpeg.gif.bmp.webp.tif.tiff.svg.heic.jfif.psd.raw.") ) return RGB(46, 158, 107); if (ext_in(e, L".mp4.avi.mkv.mov.wmv.flv.webm.mpg.mpeg.m4v.3gp.ts.m2ts.vob.ogv.asf.divx.rm.rmvb.mts.f4v.")) return RGB(142, 91, 216);
    if (ext_in(e, L".mp3.wav.flac.ogg.m4a.wma.aac.mid.midi.opus.")) return RGB(233, 30, 140); if (ext_in(e, L".pdf.")) return RGB(208, 49, 45); if (ext_in(e, L".doc.docx.rtf.odt.dot.dotx.")) return RGB(43, 108, 176);
    if (ext_in(e, L".xls.xlsx.csv.ods.xlsm.tsv.")) return RGB(30, 123, 69); if (ext_in(e, L".ppt.pptx.odp.pps.ppsx.")) return RGB(211, 84, 0); if (ext_in(e, L".zip.rar.7z.tar.gz.bz2.xz.iso.cab.tgz.img.")) return RGB(201, 146, 26);
    if (ext_in(e, L".c.h.cpp.hpp.cc.py.js.ts.html.htm.css.json.xml.java.cs.go.rs.php.rb.lua.sh.bat.cmd.ps1.sql.yml.yaml.")) return RGB(84, 110, 122); if (ext_in(e, L".txt.md.log.ini.cfg.conf.inf.reg.")) return RGB(117, 117, 117);
    if (ext_in(e, L".ttf.otf.ttc.fon.woff.")) return RGB(109, 76, 65); if (ext_in(e, L".dll.sys.drv.ocx.so.dat.bin.tmp.bak.")) return RGB(96, 125, 139);
    unsigned h = 7; for (const WCHAR *c = PathFindExtensionW(e); *c; c++) h = h * 31 + (*c | 32); static const COLORREF pal[8] = { RGB(0, 150, 136), RGB(63, 81, 181), RGB(121, 85, 72), RGB(0, 137, 190), RGB(156, 39, 176), RGB(76, 175, 80), RGB(255, 87, 34), RGB(96, 125, 139) }; return pal[h & 7];
}
static void paint_ext_icon(HDC dc, const WCHAR *path, int x, int y, int s, int is_dir_unused) {   /* modern file icon: clean page with a folded corner and a coloured type pill */
    (void)is_dir_unused; const Pal *p = &S.pal; COLORREF col = ext_color(path); int l = x + s * 17 / 100, r = x + s * 83 / 100, t = y + s * 4 / 100, b = y + s * 96 / 100, f = s * 22 / 100;
    COLORREF paper = p->dark ? RGB(62, 64, 71) : RGB(255, 255, 255), edge = p->dark ? RGB(112, 115, 124) : RGB(196, 201, 211);
    POINT pg[5] = { { l, t }, { r - f, t }, { r, t + f }, { r, b }, { l, b } }; HBRUSH br = CreateSolidBrush(paper); HPEN pn = CreatePen(PS_SOLID, 1, edge); HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn); Polygon(dc, pg, 5); SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(br); DeleteObject(pn);
    POINT fo[3] = { { r - f, t }, { r - f, t + f }, { r, t + f } }; poly(dc, fo, 3, mixc(paper, edge, 0.45)); int bh = s * 26 / 100; RECT band = { l - s * 9 / 100, b - bh - s * 9 / 100, r + s * 9 / 100, b - s * 9 / 100 }; rrect(dc, &band, col, shadec(col, 0.8), bh / 2 + 1, 0);
    WCHAR e[8]; const WCHAR *ex = PathFindExtensionW(path); if (*ex == '.') ex++; int n = 0; while (ex[n] && n < 4) { e[n] = ex[n]; n++; } e[n] = 0; CharUpperW(e);
    if (s >= 24 && n) { static HFONT f1; static int fs; int want = s * (n > 3 ? 16 : 19) / 100; if (want < 7) want = 7; if (!f1 || fs != want) { if (f1) DeleteObject(f1); f1 = make_font(L"Segoe UI", want, 700); fs = want; } HGDIOBJ of = SelectObject(dc, f1); int om = SetBkMode(dc, TRANSPARENT); textr(dc, e, &band, TC, RGB(255, 255, 255)); SetBkMode(dc, om); SelectObject(dc, of); }
    if (s >= 14) { for (int i = 0; i < 2; i++) fill4(dc, l + s * 12 / 100, t + s * (24 + i * 13) / 100, r - s * 12 / 100 - (i ? s * 12 / 100 : 0), t + s * (28 + i * 13) / 100, mixc(paper, edge, 0.6)); }
}
/* ---- custom icons: any image (alpha preserved), .ico, or icon inside an exe/dll ---- */
static void cicons_flush(void) { for (int i = 0; i < 48; i++) { if (g_cicons[i].ic) DestroyIcon(g_cicons[i].ic); if (g_cicons[i].bm) DeleteObject(g_cicons[i].bm); if (g_cicons[i].gp && G.DelI) G.DelI(g_cicons[i].gp); } memset(g_cicons, 0, sizeof g_cicons); g_cic_next = 0; }
static CIcon *cicon_load2(const WCHAR *file) {
    for (int i = 0; i < 48; i++) if (g_cicons[i].tried && !wcscmp(g_cicons[i].key, file)) return &g_cicons[i];
    CIcon *c = &g_cicons[g_cic_next]; g_cic_next = (g_cic_next + 1) % 48; if (c->ic) DestroyIcon(c->ic); if (c->bm) DeleteObject(c->bm); if (c->gp && G.DelI) G.DelI(c->gp); memset(c, 0, sizeof *c); scpy(c->key, MAX_PATH, file); c->tried = 1;
    if (ext_in(file, L".exe.dll.icl.scr.ocx.")) { HICON big = NULL; if (ExtractIconExW(file, 0, &big, NULL, 1) >= 1 && big) c->ic = big; return c; }
    if (ext_in(file, L".ico.")) c->ic = (HICON)LoadImageW(NULL, file, IMAGE_ICON, 128, 128, LR_LOADFROMFILE);
    if (!c->ic && G.ok) { void *img = NULL; if (!G.FromFile(file, &img) && img) { gdip_orient(img, file); UINT w = 0, h = 0; G.W(img, &w); G.H(img, &h); if (w && h) { c->gp = img; c->w = (int)w; c->h = (int)h; } else G.DelI(img); } }
    return c;
}
static int draw_icon_file(HDC dc, const WCHAR *f, int x, int y, int s) {
    if (!f || !f[0]) return 0; CIcon *c = cicon_load2(f);   /* cached (also "missing"), no file-system call per drawn icon */ if (c->ic) { DrawIconEx(dc, x, y, c->ic, s, s, 0, NULL, DI_NORMAL); return 1; }
    if (c->gp) { double k = (double)s / (c->w > c->h ? c->w : c->h); int dw = (int)(c->w * k), dh = (int)(c->h * k); if (dw < 1) dw = 1; if (dh < 1) dh = 1; void *g = NULL; G.FromHDC(dc, &g); if (g) { G.Interp(g, 7); G.Draw(g, c->gp, x + (s - dw) / 2, y + (s - dh) / 2, dw, dh); G.DelG(g); return 1; } }
    return 0;
}
/* the same image / icon drawn in ONE colour (its alpha / shape is kept): drawn once on black and once on white to recover the transparency */
static int draw_icon_tint(HDC dc, const WCHAR *f, int x, int y, int s, COLORREF tint) {
    if (s < 4 || s > 256) return draw_icon_file(dc, f, x, y, s);
    BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = s; bi.bmiHeader.biHeight = -s; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    u32 *pb = NULL, *pw = NULL; HBITMAP bb = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&pb, NULL, 0), bw = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&pw, NULL, 0);
    if (!bb || !bw || !pb || !pw) { if (bb) DeleteObject(bb); if (bw) DeleteObject(bw); return draw_icon_file(dc, f, x, y, s); }
    HDC mb = CreateCompatibleDC(dc), mw = CreateCompatibleDC(dc); HGDIOBJ ob = SelectObject(mb, bb), ow = SelectObject(mw, bw); size_t n = (size_t)s * (size_t)s;
    for (size_t i = 0; i < n; i++) { pb[i] = 0x00000000u; pw[i] = 0x00FFFFFFu; }
    int ok = draw_icon_file(mb, f, 0, 0, s); if (ok) draw_icon_file(mw, f, 0, 0, s); GdiFlush();
    if (ok) {
        int tr = GetRValue(tint), tg = GetGValue(tint), tl = GetBValue(tint);
        for (size_t i = 0; i < n; i++) { u32 b0 = pb[i], w0 = pw[i]; int dr = (int)((w0 >> 16) & 255) - (int)((b0 >> 16) & 255), dg = (int)((w0 >> 8) & 255) - (int)((b0 >> 8) & 255), db = (int)(w0 & 255) - (int)(b0 & 255);
            int d = dr > dg ? dr : dg; if (db > d) d = db; int a = 255 - d; if (a < 0) a = 0; if (a > 255) a = 255;
            pb[i] = ((u32)a << 24) | ((u32)(tr * a / 255) << 16) | ((u32)(tg * a / 255) << 8) | (u32)(tl * a / 255); }
        BLENDFUNCTION bf; bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.SourceConstantAlpha = 255; bf.AlphaFormat = AC_SRC_ALPHA; AlphaBlend(dc, x, y, s, s, mb, 0, 0, s, s, bf);
    }
    SelectObject(mb, ob); SelectObject(mw, ow); DeleteDC(mb); DeleteDC(mw); DeleteObject(bb); DeleteObject(bw); return ok;
}
static int game_icon_of(int idx, WCHAR *out);
static int draw_custom_icon2(HDC dc, const Item *it, int x, int y, int s) {
    if (it->kind != 1 && !wcscmp(curtab()->path, L"::winlator")) { WCHAR wi[MAX_PATH]; if (wlb_icon_of(it->ord, wi) && draw_icon_file(dc, wi, x, y, s)) return 1; }
    if (it->kind != 1 && !wcscmp(curtab()->path, L"::games")) { WCHAR gi[MAX_PATH]; if (game_icon_of(it->ord, gi) && draw_icon_file(dc, gi, x, y, s)) return 1; }
    if (!C.icon_map.n) return 0; const WCHAR *f = icon_map_find(it->path); if (!f) { if (it->dir) f = icon_map_find(L"::folder"); else { const WCHAR *e = PathFindExtensionW(it->name); if (*e) f = icon_map_find(e); } }
    return draw_icon_file(dc, f, x, y, s);
}

/* ========================================================================== */
/* ICON LIBRARIES: browse and use the icons inside shell32.dll (Windows 7),   */
/* imageres.dll (Windows 10), any other .dll / .exe / .icl. The chosen icon   */
/* is extracted to a real .ico file (256 px, with transparency) that every    */
/* "custom icon" feature of the app can use, or saved wherever you like.      */
/* ========================================================================== */
typedef UINT (WINAPI *PEIW)(LPCWSTR, int, int, int, HICON *, UINT *, UINT, UINT);
static UINT icl_extract(const WCHAR *lib, int idx, int sz, HICON *out) {
    static PEIW pf; static int tried; if (!tried) { tried = 1; HMODULE u = GetModuleHandleW(L"user32.dll"); if (u) pf = (PEIW)GetProcAddress(u, "PrivateExtractIconsW"); }
    *out = NULL; if (pf) { HICON h = NULL; UINT n = pf(lib, idx, sz, sz, &h, NULL, 1, LR_DEFAULTCOLOR); if (n && n != 0xFFFFFFFFu && h) { *out = h; return 1; } }
    { HICON big = NULL, sm = NULL; if (ExtractIconExW(lib, idx, &big, &sm, 1) > 0) { *out = big ? big : sm; if (big && sm) DestroyIcon(sm); return *out != NULL; } }
    return 0;
}
static int icl_count(const WCHAR *lib) { int n = (int)ExtractIconExW(lib, -1, NULL, NULL, 0); return n > 0 ? n : 0; }
/* HICON -> 32-bit .ico with a real alpha channel: the icon is drawn on black and on white and the alpha is recovered from the difference */
static int hicon_to_ico(HICON hi, int N, const WCHAR *path) {
    HDC sd = GetDC(NULL); HDC m = CreateCompatibleDC(sd); BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = N; bi.bmiHeader.biHeight = -N; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    u8 *pb = NULL; HBITMAP db = CreateDIBSection(sd, &bi, DIB_RGB_COLORS, (void **)&pb, NULL, 0); ReleaseDC(NULL, sd); if (!db || !pb) { DeleteDC(m); if (db) DeleteObject(db); return 0; }
    HGDIOBJ ob = SelectObject(m, db); size_t bytes = (size_t)N * N * 4; u8 *bk = (u8 *)malloc(bytes), *wh = (u8 *)malloc(bytes);
    memset(pb, 0, bytes); DrawIconEx(m, 0, 0, hi, N, N, 0, NULL, DI_NORMAL); GdiFlush(); memcpy(bk, pb, bytes);
    memset(pb, 255, bytes); DrawIconEx(m, 0, 0, hi, N, N, 0, NULL, DI_NORMAL); GdiFlush(); memcpy(wh, pb, bytes);
    SelectObject(m, ob); DeleteObject(db); DeleteDC(m);
    int mrow = ((N + 31) / 32) * 4; int dib = 40 + (int)bytes + mrow * N; int tot = 22 + dib; u8 *o = (u8 *)calloc(tot, 1);
    o[2] = 1; o[4] = 1; o[6] = (u8)(N >= 256 ? 0 : N); o[7] = (u8)(N >= 256 ? 0 : N); o[10] = 1; o[12] = 32; *(DWORD *)(o + 14) = dib; *(DWORD *)(o + 18) = 22;
    u8 *b = o + 22; *(DWORD *)b = 40; *(LONG *)(b + 4) = N; *(LONG *)(b + 8) = N * 2; *(WORD *)(b + 12) = 1; *(WORD *)(b + 14) = 32; *(DWORD *)(b + 20) = (DWORD)bytes;
    for (int r = 0; r < N; r++) for (int c = 0; c < N; c++) {
        const u8 *k = bk + ((size_t)r * N + c) * 4, *w = wh + ((size_t)r * N + c) * 4; u8 *d = b + 40 + ((size_t)(N - 1 - r) * N + c) * 4;
        int dm = w[0] - k[0]; if (w[1] - k[1] > dm) dm = w[1] - k[1]; if (w[2] - k[2] > dm) dm = w[2] - k[2]; int a = 255 - dm; if (a < 0) a = 0; if (a > 255) a = 255;
        if (a == 0) { d[0] = d[1] = d[2] = d[3] = 0; continue; }
        for (int q = 0; q < 3; q++) { int v = k[q] * 255 / a; d[q] = (u8)(v > 255 ? 255 : v); } d[3] = (u8)a;
    }
    free(bk); free(wh); HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); int ok = 0; if (f != INVALID_HANDLE_VALUE) { DWORD wr = 0; ok = WriteFile(f, o, tot, &wr, NULL) && (int)wr == tot; CloseHandle(f); } free(o); return ok;
}
static int icl_save_ico(const WCHAR *lib, int idx, const WCHAR *path) {   /* extract icon `idx` of a library to a .ico file */
    HICON h = NULL; int sizes[4] = { 256, 128, 64, 48 }; for (int k = 0; k < 4 && !h; k++) icl_extract(lib, idx, sizes[k], &h); if (!h) return 0;
    int ok = hicon_to_ico(h, 256, path); DestroyIcon(h); return ok;
}

static struct { HWND w, grid; WCHAR lib[MAX_PATH], out[MAX_PATH]; int n, sel, cols, cell, done, ok, top; HICON *ic; } g_il;
enum { IL_SHELL = 201, IL_IMAGERES = 202, IL_BROWSE = 203, IL_SAVE = 205, IL_USE = 206, IL_CANCEL = 207, IL_GRID = 300 };
static void il_free(void) { if (g_il.ic) { for (int i = 0; i < g_il.n; i++) if (g_il.ic[i]) DestroyIcon(g_il.ic[i]); free(g_il.ic); g_il.ic = NULL; } g_il.n = 0; g_il.sel = -1; }
static int il_find(const WCHAR *name, WCHAR *out) {   /* shell32.dll / imageres.dll: the system folder, the app folder, the settings folder, next to the files */
    WCHAR d[MAX_PATH], exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH); WCHAR ad[MAX_PATH]; parent_of(exe, ad);
    const WCHAR *dirs[5]; WCHAR sys[MAX_PATH], win[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH); GetWindowsDirectoryW(win, MAX_PATH); WCHAR sw[MAX_PATH]; path_join(sw, MAX_PATH, win, L"SysWOW64"); dirs[0] = ad; dirs[1] = CONFIG_DIR; dirs[2] = sys; dirs[3] = sw; dirs[4] = win;
    for (int i = 0; i < 5; i++) { path_join(d, MAX_PATH, dirs[i], name); if (path_exists(d)) { scpy(out, MAX_PATH, d); return 1; } } return 0;
}
static void il_load(const WCHAR *lib) {
    HCURSOR oc = SetCursor(LoadCursor(NULL, IDC_WAIT)); il_free(); scpy(g_il.lib, MAX_PATH, lib); g_il.n = icl_count(lib); if (g_il.n > 3000) g_il.n = 3000;
    if (g_il.n) { g_il.ic = (HICON *)calloc(g_il.n, sizeof(HICON)); for (int i = 0; i < g_il.n; i++) icl_extract(lib, i, 48, &g_il.ic[i]); }
    g_il.sel = -1; g_il.top = 0; SetCursor(oc); if (g_il.w) { WCHAR t[MAX_PATH + 80]; wfmt(t, MAX_PATH + 80, L"Icon library - %ls (%d icons)", base_name(lib), g_il.n); SetWindowTextW(g_il.w, t); }
    if (g_il.grid) { SetScrollPos(g_il.grid, SB_VERT, 0, TRUE); InvalidateRect(g_il.grid, NULL, TRUE); }
}
static void il_scrollinfo(void) {
    if (!g_il.grid) return; RECT r; GetClientRect(g_il.grid, &r); g_il.cell = px(76); g_il.cols = (r.right - px(8)) / g_il.cell; if (g_il.cols < 1) g_il.cols = 1;
    int rows = (g_il.n + g_il.cols - 1) / g_il.cols; SCROLLINFO si; memset(&si, 0, sizeof si); si.cbSize = sizeof si; si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS; si.nMin = 0; si.nMax = rows * g_il.cell; si.nPage = r.bottom; si.nPos = g_il.top; SetScrollInfo(g_il.grid, SB_VERT, &si, TRUE);
}
static int il_hit(int x, int y) { int c = (x - px(4)) / g_il.cell, r = (y + g_il.top - px(4)) / g_il.cell; if (x < px(4) || y + g_il.top < px(4) || c >= g_il.cols) return -1; int i = r * g_il.cols + c; return i >= 0 && i < g_il.n ? i : -1; }
static LRESULT CALLBACK il_grid_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: il_scrollinfo(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT cr; GetClientRect(h, &cr); HDC m = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, cr.right, cr.bottom); HGDIOBJ ob = SelectObject(m, bm); const Pal *p = &S.pal; fillr(m, &cr, p->bg); SelectObject(m, S.font_small); SetBkMode(m, TRANSPARENT);
        if (!g_il.n) { RECT t = { px(10), px(10), cr.right - px(10), px(80) }; textr(m, L"No icons were found in this file. Use Browse... to open a .dll, .exe or .icl that contains icons (for example the shell32.dll of Windows 7 or the imageres.dll of Windows 10).", &t, DT_WORDBREAK, p->dim); }
        for (int i = 0; i < g_il.n; i++) { int c = i % g_il.cols, r = i / g_il.cols; RECT q = { px(4) + c * g_il.cell, px(4) + r * g_il.cell - g_il.top, px(4) + (c + 1) * g_il.cell - px(4), px(4) + (r + 1) * g_il.cell - g_il.top - px(4) }; if (q.bottom < 0 || q.top > cr.bottom) continue;
            if (i == g_il.sel) rrect(m, &q, mixc(p->bg, p->accent, 0.30), p->accent, px(6), 1);
            if (g_il.ic[i]) DrawIconEx(m, (q.left + q.right) / 2 - px(24), q.top + px(4), g_il.ic[i], px(48), px(48), 0, NULL, DI_NORMAL);
            WCHAR n[12]; wfmt(n, 12, L"%d", i); RECT tr = { q.left, q.bottom - px(15), q.right, q.bottom }; textr(m, n, &tr, TC, p->dim); }
        BitBlt(dc, 0, 0, cr.right, cr.bottom, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(bm); DeleteDC(m); EndPaint(h, &ps); return 0; }
    case WM_VSCROLL: { SCROLLINFO si; memset(&si, 0, sizeof si); si.cbSize = sizeof si; si.fMask = SIF_ALL; GetScrollInfo(h, SB_VERT, &si); int np = g_il.top;
        switch (LOWORD(wp)) { case SB_LINEUP: np -= g_il.cell / 2; break; case SB_LINEDOWN: np += g_il.cell / 2; break; case SB_PAGEUP: np -= (int)si.nPage; break; case SB_PAGEDOWN: np += (int)si.nPage; break; case SB_THUMBTRACK: case SB_THUMBPOSITION: np = si.nTrackPos; break; case SB_TOP: np = 0; break; case SB_BOTTOM: np = si.nMax; break; }
        int mx = si.nMax - (int)si.nPage; if (mx < 0) mx = 0; if (np > mx) np = mx; if (np < 0) np = 0; g_il.top = np; il_scrollinfo(); InvalidateRect(h, NULL, FALSE); return 0; }
    case WM_MOUSEWHEEL: SendMessageW(h, WM_VSCROLL, (short)HIWORD(wp) > 0 ? SB_LINEUP : SB_LINEDOWN, 0); SendMessageW(h, WM_VSCROLL, (short)HIWORD(wp) > 0 ? SB_LINEUP : SB_LINEDOWN, 0); return 0;
    case WM_LBUTTONDOWN: SetFocus(h); g_il.sel = il_hit((short)LOWORD(lp), (short)HIWORD(lp)); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONDBLCLK: g_il.sel = il_hit((short)LOWORD(lp), (short)HIWORD(lp)); if (g_il.sel >= 0) PostMessageW(GetParent(h), WM_COMMAND, IL_USE, 0); return 0;
    case WM_KEYDOWN: { int d = wp == VK_LEFT ? -1 : wp == VK_RIGHT ? 1 : wp == VK_UP ? -g_il.cols : wp == VK_DOWN ? g_il.cols : 0; if (d && g_il.n) { int s = g_il.sel < 0 ? 0 : g_il.sel + d; if (s < 0) s = 0; if (s >= g_il.n) s = g_il.n - 1; g_il.sel = s;
            int ty = s / g_il.cols * g_il.cell; RECT cr; GetClientRect(h, &cr); if (ty < g_il.top) g_il.top = ty; if (ty + g_il.cell > g_il.top + cr.bottom) g_il.top = ty + g_il.cell - cr.bottom; il_scrollinfo(); InvalidateRect(h, NULL, FALSE); } else if (wp == VK_RETURN && g_il.sel >= 0) PostMessageW(GetParent(h), WM_COMMAND, IL_USE, 0); return 0; }
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void il_layout(int cw, int ch) {
    int bh = px(30), g = px(8), top = px(46); const int ids[3] = { IL_SHELL, IL_IMAGERES, IL_BROWSE }; int x = g; HWND b;
    for (int k = 0; k < 3; k++) { if ((b = GetDlgItem(g_il.w, ids[k]))) MoveWindow(b, x, g, px(k == 2 ? 120 : 150), bh, TRUE); x += px(k == 2 ? 120 : 150) + g; }
    MoveWindow(g_il.grid, g, top, cw - 2 * g, ch - top - px(52), TRUE);
    int y = ch - px(42); if ((b = GetDlgItem(g_il.w, IL_SAVE))) MoveWindow(b, g, y, px(150), bh, TRUE); if ((b = GetDlgItem(g_il.w, IL_CANCEL))) MoveWindow(b, cw - g - px(110), y, px(110), bh, TRUE); if ((b = GetDlgItem(g_il.w, IL_USE))) MoveWindow(b, cw - g - px(110) - g - px(170), y, px(170), bh, TRUE);
    il_scrollinfo();
}
static int il_open_lib(const WCHAR *name) { WCHAR f[MAX_PATH]; if (!il_find(name, f)) { WCHAR m[400]; wfmt(m, 400, L"%ls was not found in the Windows folder or next to Files.\n\nCopy it from a Windows PC (Windows 7: shell32.dll, Windows 10: imageres.dll, both in C:\\Windows\\System32) into the Files folder, or use Browse... and pick your copy.", name); fm_msgbox(m, L"Icon library", MB_OK | MB_ICONINFORMATION); return 0; } il_load(f); return 1; }
static LRESULT CALLBACK il_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: { g_il.w = h; HINSTANCE hi = GetModuleHandleW(NULL); static const struct { int id; const WCHAR *t; } B[] = { { IL_SHELL, L"shell32.dll (Windows 7)" }, { IL_IMAGERES, L"imageres.dll (Windows 10)" }, { IL_BROWSE, L"Browse..." }, { IL_SAVE, L"Save as .ico..." }, { IL_USE, L"Use this icon" }, { IL_CANCEL, L"Cancel" } };
        for (int k = 0; k < 6; k++) { HWND b = CreateWindowExW(0, L"BUTTON", B[k].t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 10, 10, h, (HMENU)(INT_PTR)B[k].id, hi, NULL); SendMessageW(b, WM_SETFONT, (WPARAM)S.font, TRUE); }
        g_il.grid = CreateWindowExW(WS_EX_CLIENTEDGE, L"FmIconGrid", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP, 0, 0, 10, 10, h, (HMENU)(INT_PTR)IL_GRID, hi, NULL); RECT cr; GetClientRect(h, &cr); il_layout(cr.right, cr.bottom); return 0; }
    case WM_SIZE: il_layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_GETMINMAXINFO: { MINMAXINFO *mm = (MINMAXINFO *)lp; mm->ptMinTrackSize.x = px(640); mm->ptMinTrackSize.y = px(420); return 0; }
    case WM_COMMAND: { int id = LOWORD(wp);
        if (id == IL_SHELL) il_open_lib(L"shell32.dll"); else if (id == IL_IMAGERES) il_open_lib(L"imageres.dll");
        else if (id == IL_BROWSE) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = h; o.lpstrFilter = L"Icon libraries (*.dll;*.exe;*.icl;*.ocx;*.cpl)\0*.dll;*.exe;*.icl;*.ocx;*.cpl\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose a file that contains icons"; if (fm_getopen(&o)) il_load(f); }
        else if (id == IL_SAVE || id == IL_USE) { if (g_il.sel < 0) { MessageBoxW(h, L"Click an icon first.", L"Icon library", MB_OK | MB_ICONINFORMATION); return 0; }
            WCHAR nm[MAX_PATH]; scpy(nm, MAX_PATH, base_name(g_il.lib)); WCHAR *e = PathFindExtensionW(nm); if (*e) *e = 0; WCHAR fn[MAX_PATH + 12]; wfmt(fn, MAX_PATH + 12, L"%ls_%d.ico", nm, g_il.sel);
            if (id == IL_SAVE) { WCHAR f[MAX_PATH]; scpy(f, MAX_PATH, fn); OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = h; o.lpstrFilter = L"Icon (*.ico)\0*.ico\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.lpstrDefExt = L"ico"; o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Save the icon as"; if (fm_getsave(&o)) { if (icl_save_ico(g_il.lib, g_il.sel, f)) toast(L"Icon saved"); else MessageBoxW(h, L"The icon could not be extracted or saved.", L"Icon library", MB_OK | MB_ICONWARNING); } }
            else { WCHAR dd[MAX_PATH], out[MAX_PATH]; path_join(dd, MAX_PATH, CONFIG_DIR, L"icon_lib"); CreateDirectoryW(dd, NULL); path_join(out, MAX_PATH, dd, fn);
                if (icl_save_ico(g_il.lib, g_il.sel, out)) { scpy(g_il.out, MAX_PATH, out); g_il.ok = 1; DestroyWindow(h); } else MessageBoxW(h, L"The icon could not be extracted from this file.", L"Icon library", MB_OK | MB_ICONWARNING); } }
        else if (id == IL_CANCEL) DestroyWindow(h);
        return 0; }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: g_il.w = NULL; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static int icon_lib_window(WCHAR *out, const WCHAR *start) {   /* 1 = `out` holds a .ico extracted from the chosen library icon */
    if (g_il.w) return 0; HWND owner = g_dlg_top ? g_dlg_top : S.hwnd; static int reg; HINSTANCE hi = GetModuleHandleW(NULL);
    if (!reg) { reg = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpfnWndProc = il_proc; wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.lpszClassName = L"FmIconLib"; RegisterClassExW(&wc);
        wc.lpfnWndProc = il_grid_proc; wc.hbrBackground = NULL; wc.style = CS_DBLCLKS; wc.lpszClassName = L"FmIconGrid"; RegisterClassExW(&wc); }
    memset(&g_il, 0, sizeof g_il); g_il.sel = -1;
    MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi); int mw = mi.rcWork.right - mi.rcWork.left, mh = mi.rcWork.bottom - mi.rcWork.top; int w = px(820), h = px(640); if (w > mw * 95 / 100) w = mw * 95 / 100; if (h > mh * 95 / 100) h = mh * 95 / 100;
    HWND win = CreateWindowExW(WS_EX_DLGMODALFRAME, L"FmIconLib", L"Icon library", WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN, mi.rcWork.left + (mw - w) / 2, mi.rcWork.top + (mh - h) / 2, w, h, owner, NULL, hi, NULL); if (!win) return 0;
    EnableWindow(owner, FALSE);
    if (start && start[0] && path_exists(start)) il_load(start); else if (!il_open_lib(L"shell32.dll") && !g_il.n) { WCHAR t[MAX_PATH]; (void)t; }
    MSG m; while (g_il.w && GetMessageW(&m, NULL, 0, 0) > 0) { if (!IsDialogMessageW(g_il.w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); } }
    if (g_il.w) { DestroyWindow(g_il.w); PostQuitMessage(0); }
    EnableWindow(owner, TRUE); SetForegroundWindow(owner); il_free(); if (g_il.ok) { scpy(out, MAX_PATH, g_il.out); return 1; } return 0;
}
/* the "choose an icon" file dialog: a .dll / .icl opens the icon library, everything else is used as it is */
static int fm_getopen_icon(OPENFILENAMEW *o) {
    if (!fm_getopen(o)) return 0; const WCHAR *e = PathFindExtensionW(o->lpstrFile);
    if (!lstrcmpiW(e, L".dll") || !lstrcmpiW(e, L".icl") || !lstrcmpiW(e, L".ocx") || !lstrcmpiW(e, L".cpl")) { WCHAR out[MAX_PATH]; if (!icon_lib_window(out, o->lpstrFile)) return 0; lstrcpynW(o->lpstrFile, out, (int)o->nMaxFile); }
    return 1;
}

/* ========================================================================== */
/* COMMANDS, MENUS AND DIALOGS                                                */
/* ========================================================================== */
static void place_edits(void);
static void backup_full(int restore, const WCHAR *pre);
static void lay_commit(void);
static void choose_video_player(void);
static void style_changed(void) { update_pal(); apply_fonts(); set_title(); g_nav_dirty = 1; cfg_save(); place_edits(); redraw(); }
static int exe_path(WCHAR *o, int cap) { return (int)GetModuleFileNameW(NULL, o, cap); }
static int run_at_login_enabled(void) { HKEY k; int on = C.run_at_login; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &k) == ERROR_SUCCESS) { DWORD ty, n = 0; on = RegQueryValueExW(k, L"WinShellFM", NULL, &ty, NULL, &n) == ERROR_SUCCESS; RegCloseKey(k); } return on; }
static void set_run_at_login(int on) {
    C.run_at_login = on; HKEY k; if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (on) { WCHAR e[MAX_PATH + 4], q[MAX_PATH + 4]; exe_path(e, MAX_PATH); wfmt(q, MAX_PATH + 4, L"\"%ls\"", e); RegSetValueExW(k, L"WinShellFM", 0, REG_SZ, (BYTE *)q, (lstrlenW(q) + 1) * sizeof(WCHAR)); } else RegDeleteValueW(k, L"WinShellFM"); RegCloseKey(k);
}
static void run_autostart(int force) {
    if (S.autostart_done && !force) return; S.autostart_done = 1; if (!force && !C.autostart_enabled) return;
    for (int i = 0; i < C.autostart_apps.n; i++) { const WCHAR *p = C.autostart_apps.v[i]; if (path_exists(p)) { WCHAR d[MAX_PATH]; parent_of(p, d); ShellExecuteW(NULL, L"open", p, NULL, d[0] ? d : NULL, SW_SHOWNORMAL); } else fm_log("autostart: missing %ls", p); }
}
static void backup_settings(int restore) {
    WCHAR f[MAX_PATH] = L"winshell_fm_backup.json"; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"JSON (*.json)\0*.json\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.lpstrDefExt = L"json";
    if (restore) { o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; if (!fm_getopen(&o)) return; } else { o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST; if (!fm_getsave(&o)) return; }
    if (restore) { if (!CopyFileW(f, CONFIG_PATH, FALSE)) { toast(L"Could not restore settings"); return; } cfg_load(); update_pal(); apply_fonts(); place_edits(); g_nav_dirty = 1; reload(0); toast(L"Settings restored"); }
    else { cfg_save(); toast(CopyFileW(CONFIG_PATH, f, FALSE) ? L"Settings saved" : L"Could not save settings"); }
}
static void add_autostart(void) {
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Programs (*.exe;*.bat;*.cmd;*.lnk)\0*.exe;*.bat;*.cmd;*.lnk\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (fm_getopen(&o) && sl_find(&C.autostart_apps, f) < 0) { sl_add(&C.autostart_apps, f); cfg_save(); toast(L"Added to autostart"); }
}
static void sort_by(const WCHAR *k) { if (!wcscmp(C.sort, k)) C.asc = !C.asc; else { scpy(C.sort, 16, k); C.asc = 1; } cfg_save(); rebuild_view(curtab()); redraw(); }
static void set_pref_redraw(void) { cfg_save(); rebuild_view(curtab()); clamp_scroll(); place_edits(); redraw(); }
/* ---- shortcuts, run as admin ---- */
static int make_lnk(const WCHAR *target, const WCHAR *lnk) {
    IShellLinkW *sl = NULL; if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)) || !sl) return 0; int ok = 0; IPersistFile *pf = NULL; WCHAR dir[MAX_PATH];
    sl->lpVtbl->SetPath(sl, target); if (dir_exists(target)) lstrcpyW(dir, target); else parent_of(target, dir); if (dir[0]) sl->lpVtbl->SetWorkingDirectory(sl, dir);
    if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) && pf) { ok = SUCCEEDED(pf->lpVtbl->Save(pf, lnk, TRUE)); pf->lpVtbl->Release(pf); } sl->lpVtbl->Release(sl); return ok;
}
static int make_lnk_ex(const WCHAR *target, const WCHAR *args, const WCHAR *lnk, const WCHAR *icon, int iidx, const WCHAR *desc) {
    IShellLinkW *sl = NULL; if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)) || !sl) return 0; int ok = 0; IPersistFile *pf = NULL; WCHAR dir[MAX_PATH];
    sl->lpVtbl->SetPath(sl, target); if (dir_exists(target)) lstrcpyW(dir, target); else parent_of(target, dir); if (dir[0]) sl->lpVtbl->SetWorkingDirectory(sl, dir); if (args && args[0]) sl->lpVtbl->SetArguments(sl, args); if (icon && icon[0]) sl->lpVtbl->SetIconLocation(sl, icon, iidx); if (desc && desc[0]) sl->lpVtbl->SetDescription(sl, desc);
    if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) && pf) { ok = SUCCEEDED(pf->lpVtbl->Save(pf, lnk, TRUE)); pf->lpVtbl->Release(pf); } sl->lpVtbl->Release(sl); return ok;
}
/* any image -> 64x64 32-bit .ico (BMP-format entry, works in Wine and Windows) */
static int image_to_ico(const WCHAR *src, const WCHAR *ico) {
    if (ext_in(src, L".ico.")) return CopyFileW(src, ico, FALSE) != 0; if (!G.ok || !G.NewScan0 || !G.GfxImg) return 0;
    void *img = NULL; if (G.FromFile(src, &img) || !img) return 0; gdip_orient(img, src); UINT w = 0, h = 0; G.W(img, &w); G.H(img, &h); if (!w || !h) { G.DelI(img); return 0; }
    enum { N = 64 }; u8 *pxl = (u8 *)calloc(N * N, 4); void *bm = NULL; if (G.NewScan0(N, N, N * 4, 0x26200A, pxl, &bm) || !bm) { free(pxl); G.DelI(img); return 0; }
    void *g = NULL; G.GfxImg(bm, &g); if (g) { double s = (double)N / w; if ((double)N / h < s) s = (double)N / h; int dw = (int)(w * s), dh = (int)(h * s); if (dw < 1) dw = 1; if (dh < 1) dh = 1; G.Interp(g, 7); G.Draw(g, img, (N - dw) / 2, (N - dh) / 2, dw, dh); G.DelG(g); }
    G.DelI(bm); G.DelI(img);
    int dib = 40 + N * N * 4 + N * (N / 8); int tot = 22 + dib; u8 *o = (u8 *)calloc(tot, 1); o[2] = 1; o[4] = 1; o[6] = N; o[7] = N; o[10] = 1; o[12] = 32; *(DWORD *)(o + 14) = dib; *(DWORD *)(o + 18) = 22;
    u8 *b = o + 22; *(DWORD *)b = 40; *(LONG *)(b + 4) = N; *(LONG *)(b + 8) = N * 2; *(WORD *)(b + 12) = 1; *(WORD *)(b + 14) = 32; *(DWORD *)(b + 20) = N * N * 4; for (int r = 0; r < N; r++) memcpy(b + 40 + (N - 1 - r) * N * 4, pxl + r * N * 4, N * 4);
    free(pxl); HANDLE f = CreateFileW(ico, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); int ok = 0; if (f != INVALID_HANDLE_VALUE) { DWORD wr = 0; ok = WriteFile(f, o, tot, &wr, NULL) && (int)wr == tot; CloseHandle(f); } free(o); return ok;
}
/* ---- desktop shortcut to anything: a navigation section, a file or a folder, with your own icon and name ---- */
static struct { WCHAR target[MAX_PATH], args[40], icon[MAX_PATH], name[100]; int special; } g_ds;
static void ds_build(Dlg *d) {
    WCHAR b[MAX_PATH + 120]; dlg_head(d, L"Desktop shortcut");
    wfmt(b, MAX_PATH + 120, L"1. Element / file / folder (directory):  %ls", g_ds.target[0] ? g_ds.target : L"(click to choose)"); dlg_btn(d, 1, b);
    wfmt(b, MAX_PATH + 120, L"2. Icon (any image or exe):  %ls", g_ds.icon[0] ? g_ds.icon : L"(optional - click to choose)"); dlg_btn(d, 2, b);
    wfmt(b, MAX_PATH + 120, L"3. Name:  %ls", g_ds.name[0] ? g_ds.name : L"(click to type)"); dlg_btn(d, 3, b);
    dlg_note(d, L"The shortcut is created on the Wine desktop. Sections, files and folders all open inside Files.");
}
static void ds_set_special(const WCHAR *args, const WCHAR *name) { g_ds.special = 1; scpy(g_ds.args, 40, args); scpy(g_ds.target, MAX_PATH, name); if (!g_ds.name[0]) scpy(g_ds.name, 100, name); }
static int ds_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id; HWND ow = g_dlg_top ? g_dlg_top : S.hwnd;
    if (id == 1) { PMenu *m = pm_new(); pm_head(m, L"Shortcut to"); static const WCHAR *nm[8] = { L"Recycle Bin", L"This PC (My PC)", L"Computer (apps)", L"Games", L"Quick access", L"Recent", L"Favorites", L"Winlator Backup" }; for (int i = 0; i < 8; i++) pm_add(m, 10 + i, nm[i], 0, 1); pm_sep(m); pm_add(m, 30, L"A file...", 0, 1); pm_add(m, 31, L"A folder...", 0, 1);
        POINT pt; GetCursorPos(&pt); int c = pm_track(m, pt.x, pt.y); pm_free(m); static const WCHAR *ar[8] = { L"::trash", L"::pc", L"::apps", L"::games", L"::quick", L"::recent", L"::fav", L"::winlator" };
        if (c >= 10 && c < 18) ds_set_special(ar[c - 10], nm[c - 10]); else if (c == 30) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = ow; o.lpstrFilter = L"All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; if (fm_getopen(&o)) { g_ds.special = 0; g_ds.args[0] = 0; scpy(g_ds.target, MAX_PATH, f); if (!g_ds.name[0]) { scpy(g_ds.name, 100, base_name(f)); WCHAR *e = PathFindExtensionW(g_ds.name); if (*e) *e = 0; } } }
        else if (c == 31) { WCHAR f[MAX_PATH]; if (fm_shell_pick(ow, L"Folder for the shortcut", f, 1)) { g_ds.special = 0; g_ds.args[0] = 0; scpy(g_ds.target, MAX_PATH, f); if (!g_ds.name[0]) scpy(g_ds.name, 100, base_name(f)[0] ? base_name(f) : f); } } }
    else if (id == 2) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = ow; o.lpstrFilter = L"Icons and images\0*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.jfif;*.exe;*.dll;*.icl\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the shortcut icon"; if (fm_getopen_icon(&o)) scpy(g_ds.icon, MAX_PATH, f); }
    else if (id == 3) { WCHAR t[100]; scpy(t, 100, g_ds.name); if (fm_input(L"Shortcut name", L"Name of the shortcut:", t, 100) && t[0]) { for (WCHAR *c = t; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '_'; scpy(g_ds.name, 100, t); } }
    return 0;
}
static void ds_prefill(void) {   /* the selected file / folder (or the open folder) fills the element, name and icon fields */
    Tab *t = curtab(); Item *f = t ? focus_item(t) : NULL; const WCHAR *tp = NULL; int dir = 0;
    if (f && f->path[0] && !is_special(f->path)) { tp = f->path; dir = f->dir; } else if (t && t->path[0] && !is_special(t->path)) { tp = t->path; dir = 1; }
    if (!tp) return; g_ds.special = 0; g_ds.args[0] = 0; scpy(g_ds.target, MAX_PATH, tp); scpy(g_ds.name, 100, base_name(tp)[0] ? base_name(tp) : tp); if (!dir) { WCHAR *e = PathFindExtensionW(g_ds.name); if (*e) *e = 0; } for (WCHAR *c = g_ds.name; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '_';
    const WCHAR *ci = icon_map_find(tp); if (!ci) { if (dir) ci = icon_map_find(L"::folder"); else { const WCHAR *e = PathFindExtensionW(tp); if (*e) ci = icon_map_find(e); } }
    if (ci && ci[0] && path_exists(ci)) scpy(g_ds.icon, MAX_PATH, ci); else if (!dir && ext_in(tp, L".exe.ico.png.jpg.jpeg.bmp.gif.webp.tif.tiff.jfif.")) scpy(g_ds.icon, MAX_PATH, tp);
}
static void desktop_shortcut_window(const WCHAR *preargs, const WCHAR *prename) {
    memset(&g_ds, 0, sizeof g_ds); if (preargs && preargs[0]) ds_set_special(preargs, prename); else ds_prefill();
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Create desktop shortcut"); d.w = px(720); d.h = px(360); d.build = ds_build; d.act = ds_act; dlg_foot(&d, 90, L"Create", 1); dlg_foot(&d, 91, L"Cancel", 0); if (dlg_run(&d) != 90) return;
    if (!g_ds.target[0] || !g_ds.name[0]) { fm_msgbox(L"Choose an element, file or folder and give the shortcut a name.", L"Desktop shortcut", MB_OK | MB_ICONINFORMATION); return; }
    WCHAR dd[MAX_PATH], out[MAX_PATH], fn[140], icof[MAX_PATH] = L""; int iidx = 0; if (!SHGetSpecialFolderPathW(NULL, dd, CSIDL_DESKTOPDIRECTORY, TRUE)) { WCHAR h[MAX_PATH]; home_dir(h); path_join(dd, MAX_PATH, h, L"Desktop"); CreateDirectoryW(dd, NULL); }
    if (g_ds.icon[0]) { if (ext_in(g_ds.icon, L".exe.dll.")) scpy(icof, MAX_PATH, g_ds.icon); else { WCHAR id[MAX_PATH], nm[160]; path_join(id, MAX_PATH, CONFIG_DIR, L"shortcut_icons"); CreateDirectoryW(id, NULL); wfmt(nm, 160, L"%ls.ico", g_ds.name); path_join(icof, MAX_PATH, id, nm); if (!image_to_ico(g_ds.icon, icof)) { icof[0] = 0; toast(L"The icon image could not be converted - shortcut made without it"); } } }
    wfmt(fn, 140, L"%ls.lnk", g_ds.name); path_join(out, MAX_PATH, dd, fn); if (path_exists(out)) unique_new(dd, g_ds.name, L".lnk", out, MAX_PATH);
    WCHAR exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH); int ok; if (g_ds.special) { if (!icof[0]) { scpy(icof, MAX_PATH, exe); iidx = 0; } ok = make_lnk_ex(exe, g_ds.args, out, icof, iidx, g_ds.name); }
    else { /* files and folders open inside Files: the shortcut starts this app with the path */ WCHAR q[MAX_PATH + 4]; wfmt(q, MAX_PATH + 4, L"\"%ls\"", g_ds.target);
        if (!icof[0]) { if (!dir_exists(g_ds.target) && ext_in(g_ds.target, L".exe.ico.dll.")) scpy(icof, MAX_PATH, g_ds.target); else { scpy(icof, MAX_PATH, exe); iidx = 0; } }
        ok = make_lnk_ex(exe, q, out, icof, iidx, g_ds.name); }
    if (ok) { if (sl_find(&C.shortcuts, out) < 0) sl_add(&C.shortcuts, out); cfg_save(); toast(L"Desktop shortcut created"); } else toast(L"Could not create the shortcut");
}
static void create_shortcuts(int desktop) {
    Tab *t = curtab(); SL s = { 0 }; collect_sel(t, &s); if (!s.n) { toast(L"Select a file or folder first"); free(s.v); return; } WCHAR dd[MAX_PATH]; int okc = 0;
    if (desktop) { if (!SHGetSpecialFolderPathW(NULL, dd, CSIDL_DESKTOPDIRECTORY, TRUE)) { WCHAR h[MAX_PATH]; home_dir(h); path_join(dd, MAX_PATH, h, L"Desktop"); CreateDirectoryW(dd, NULL); } } else scpy(dd, MAX_PATH, t->path);
    for (int i = 0; i < s.n; i++) { WCHAR nm[MAX_PATH], stem[MAX_PATH], out[MAX_PATH]; scpy(stem, MAX_PATH, base_name(s.v[i])); wfmt(nm, MAX_PATH, L"%ls - Shortcut.lnk", stem);
        if (desktop) wfmt(nm, MAX_PATH, L"%ls.lnk", stem); path_join(out, MAX_PATH, dd, nm); if (path_exists(out)) unique_new(dd, stem, L".lnk", out, MAX_PATH); if (make_lnk(s.v[i], out)) { okc++; if (desktop && sl_find(&C.shortcuts, out) < 0) sl_add(&C.shortcuts, out); } }
    for (int i = 0; i < s.n; i++) free(s.v[i]); free(s.v);
    if (okc && desktop) cfg_save();
    WCHAR m[200]; if (okc) wfmt(m, 200, desktop ? L"Shortcut created on the Desktop (%d)" : L"Shortcut created (%d)", okc); else scpy(m, 200, L"Could not create the shortcut"); toast(m); if (!desktop) reload(1);
}
static void run_as_admin(Item *it) { if (!it) return; WCHAR d[MAX_PATH]; parent_of(it->path, d); HINSTANCE r = ShellExecuteW(S.hwnd, L"runas", it->path, NULL, d[0] ? d : NULL, SW_SHOWNORMAL); if ((INT_PTR)r <= 32) toast(L"Could not run as administrator"); }
/* ---- folder colours / custom icons ---- */
static void set_map(SL *l, const WCHAR *key, const WCHAR *val) {
    int kl = lstrlenW(key); for (int i = 0; i < l->n; i++) { const WCHAR *bar = wcsrchr(l->v[i], '|'); if (bar && (int)(bar - l->v[i]) == kl && !_wcsnicmp(l->v[i], key, kl)) { sl_del(l, i); break; } }
    if (val && val[0]) { WCHAR *e = (WCHAR *)malloc((kl + lstrlenW(val) + 2) * sizeof(WCHAR)); wsprintfW(e, L"%ls|%ls", key, val); sl_add(l, e); free(e); } cfg_save(); cicons_flush(); redraw();
}
static const u32 FOLDER_PALETTE[] = { 0xF8D775, 0xE95420, 0xE74C3C, 0xF39C12, 0x2ECC71, 0x1ABC9C, 0x3498DB, 0x8E5BD8, 0xE91E8C, 0x95A5A6, 0x34495E, 0x8B5A2B };
static const WCHAR *FOLDER_PAL_NAMES[] = { L"Yellow", L"Orange", L"Red", L"Amber", L"Green", L"Teal", L"Blue", L"Purple", L"Pink", L"Grey", L"Slate", L"Brown" };
static void apply_folder_color(int idx) {
    Tab *t = curtab(); SL s = { 0 }; collect_sel(t, &s); WCHAR hx[16]; if (idx >= 0) wfmt(hx, 16, L"#%06X", FOLDER_PALETTE[idx]);
    for (int i = 0; i < s.n; i++) if (dir_exists(s.v[i])) set_map(&C.folder_colors, s.v[i], idx >= 0 ? hx : NULL); for (int i = 0; i < s.n; i++) free(s.v[i]); free(s.v);
}
static void pick_icon(int scope) {   /* 0 this item, 1 all of this extension, 2 all folders, 3 remove for item/ext */
    Tab *t = curtab(); Item *f = focus_item(t); if (!f && scope != 2) return; WCHAR key[MAX_PATH]; HWND ow = g_dlg_top ? g_dlg_top : S.hwnd;
    if (scope == 2) lstrcpyW(key, L"::folder"); else if (scope == 1) { const WCHAR *e = PathFindExtensionW(f->name); if (!*e) { toast(L"This file has no extension"); return; } lstrcpyW(key, e); } else lstrcpyW(key, f->path);
    WCHAR file[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = ow; o.lpstrFilter = L"Icons and images\0*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.jfif;*.exe;*.dll\0All files\0*.*\0"; o.lpstrFile = file; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!fm_getopen_icon(&o)) return; set_map(&C.icon_map, key, file); cicons_flush(); toast(L"Custom icon set");
}
static void clear_icon(void) {
    Tab *t = curtab(); Item *f = focus_item(t); if (!f) return; set_map(&C.icon_map, f->path, NULL); cicons_flush(); cfg_save(); reload(1); toast(L"Custom icon of this item removed");
}
static void clear_ext_icon(void) {   /* remove the icon given to every file of the focused item's extension */
    Tab *t = curtab(); Item *f = focus_item(t); if (!f || f->dir) { toast(L"Select a file first"); return; } const WCHAR *e = PathFindExtensionW(f->name); if (!*e) { toast(L"This file has no extension"); return; }
    set_map(&C.icon_map, e, NULL); set_map(&C.ext_types, e, NULL); cicons_flush(); cfg_save(); reload(1); toast(L"Icon of this file type removed");
}
/* ---- Open with ---- */
typedef struct { WCHAR name[64], path[MAX_PATH]; } OWApp;
static OWApp g_ow[300]; static int g_now;
static int lnk_target(const WCHAR *lnk, WCHAR *out);
static void ow_add(const WCHAR *path, const WCHAR *name) {
    if (g_now >= 300 || !path[0] || !path_exists(path)) return; for (int i = 0; i < g_now; i++) if (wieq(g_ow[i].path, path)) return; OWApp *a = &g_ow[g_now++]; scpy(a->path, MAX_PATH, path);
    if (name && name[0]) scpy(a->name, 64, name); else { scpy(a->name, 64, base_name(path)); WCHAR *e = PathFindExtensionW(a->name); if (*e) *e = 0; if (a->name[0] >= 'a' && a->name[0] <= 'z') a->name[0] -= 32; }
}
static int cmp_ow(const void *a, const void *b) { return lstrcmpiW(((const OWApp *)a)->name, ((const OWApp *)b)->name); }
static void ow_collect(void) {
    g_now = 0; WCHAR win[MAX_PATH], p[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH); static const WCHAR *sys[] = { L"notepad.exe", L"write.exe", L"mspaint.exe", L"explorer.exe", L"regedit.exe", L"wordpad.exe", L"calc.exe" };
    for (int i = 0; i < 7; i++) { path_join(p, MAX_PATH, win, sys[i]); ow_add(p, NULL); } WCHAR s32[MAX_PATH]; GetSystemDirectoryW(s32, MAX_PATH); for (int i = 0; i < 7; i++) { path_join(p, MAX_PATH, s32, sys[i]); ow_add(p, NULL); }
    HKEY roots[2] = { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER };
    for (int r = 0; r < 2; r++) { HKEY k; if (RegOpenKeyExW(roots[r], L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths", 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD i = 0; i < 400; i++) { WCHAR sub[260]; DWORD sl = 260; if (RegEnumKeyExW(k, i, sub, &sl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break; HKEY k2; if (RegOpenKeyExW(k, sub, 0, KEY_READ, &k2) != ERROR_SUCCESS) continue;
            WCHAR v[MAX_PATH]; DWORD vl = sizeof v, ty; if (RegQueryValueExW(k2, NULL, NULL, &ty, (BYTE *)v, &vl) == ERROR_SUCCESS && (ty == REG_SZ || ty == REG_EXPAND_SZ)) { WCHAR x[MAX_PATH], q[MAX_PATH]; ExpandEnvironmentStringsW(v, x, MAX_PATH); scpy(q, MAX_PATH, x); PathUnquoteSpacesW(q); if (ext_in(q, L".exe.")) ow_add(q, NULL); } RegCloseKey(k2); } RegCloseKey(k); }
    for (int i = 0; i < C.assoc.n; i++) { const WCHAR *b = wcschr(C.assoc.v[i], '|'); if (b) ow_add(b + 1, NULL); } /* programs from the Computer tab: shortcuts (.lnk) are resolved to the program they start, so the list shows the real app icon */
    for (int i = 0; i < C.apps.n && i < 200; i++) { const WCHAR *ap = C.apps.v[i]; if (ext_in(ap, L".lnk.")) { WCHAR tg[MAX_PATH], nm[64]; if (lnk_target(ap, tg) && tg[0] && ext_in(tg, L".exe.bat.cmd.com.") ) { scpy(nm, 64, base_name(ap)); WCHAR *e = PathFindExtensionW(nm); if (*e) *e = 0; ow_add(tg, nm); } } else if (ext_in(ap, L".exe.")) ow_add(ap, NULL); }
    qsort(g_ow, g_now, sizeof(OWApp), cmp_ow);
}
static void launch_with(const WCHAR *app, const WCHAR *file) { WCHAR a[MAX_PATH + 4], d[MAX_PATH]; wfmt(a, MAX_PATH + 4, L"\"%ls\"", file); parent_of(file, d); HINSTANCE r = ShellExecuteW(S.hwnd, L"open", app, a, d[0] ? d : NULL, SW_SHOWNORMAL); if ((INT_PTR)r <= 32) toast(L"Could not start that program"); else sl_front(&C.recent_files, file, 20); }
static struct { WCHAR file[MAX_PATH], browse[MAX_PATH]; int always; } g_owd;
static void ow_build(Dlg *d) {
    WCHAR n[MAX_PATH + 40]; wfmt(n, MAX_PATH + 40, L"Choose a program to open \"%ls\"", base_name(g_owd.file)); dlg_note(d, n); for (int i = 0; i < g_now; i++) dlg_item(d, 1000 + i, g_ow[i].name, g_ow[i].path, 0);
    const WCHAR *e = PathFindExtensionW(g_owd.file); if (*e) { WCHAR t[100]; wfmt(t, 100, L"Always use the chosen program for %ls files", e); dlg_check(d, 5, t, &g_owd.always); }
}
static int ow_act(Dlg *d, Row *r, int id) {
    (void)d; (void)r; if (id == 9001) return 1; if (id == 9002) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = d->hw; o.lpstrFilter = L"Programs (*.exe;*.bat;*.cmd)\0*.exe;*.bat;*.cmd\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (fm_getopen(&o)) { scpy(g_owd.browse, MAX_PATH, f); return 1; } return 0; } return id >= 1000 ? 1 : 0;
}
static void open_with(Item *it) {
    if (!it || it->dir) return; ow_collect(); memset(&g_owd, 0, sizeof g_owd); scpy(g_owd.file, MAX_PATH, it->path); Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Open with"); d.w = px(520); d.h = px(560); d.build = ow_build; d.act = ow_act; dlg_foot(&d, 9002, L"Browse...", 0); dlg_foot(&d, 9001, L"Cancel", 0);
    int rc = dlg_run(&d); WCHAR app[MAX_PATH] = L""; if (rc >= 1000 && rc - 1000 < g_now) scpy(app, MAX_PATH, g_ow[rc - 1000].path); else if (rc == 9002) scpy(app, MAX_PATH, g_owd.browse); if (!app[0]) return;
    if (g_owd.always) { const WCHAR *e = PathFindExtensionW(it->path); if (*e) set_map(&C.assoc, e, app); } launch_with(app, it->path);
}
/* ---- Properties ---- */
static void dir_size_walk(const WCHAR *dir, u64 *sz, int *nf, int *nd, int *budget, int depth) {
    if (depth > 20 || *budget <= 0) return; WCHAR pat[MAX_PATH + 4]; path_join(pat, MAX_PATH, dir, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; (*budget)--; if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { (*nd)++; WCHAR c[MAX_PATH]; path_join(c, MAX_PATH, dir, fd.cFileName); dir_size_walk(c, sz, nf, nd, budget, depth + 1); } else { (*nf)++; *sz += ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; } } while (*budget > 0 && FindNextFileW(h, &fd)); FindClose(h);
}
static Item g_propit;
static void props_build(Dlg *d) {
    Item *it = &g_propit; WCHAR b[300], s[40]; dlg_kv(d, L"Name", it->name); dlg_kv(d, L"Type", it->type); WCHAR par[MAX_PATH]; parent_of(it->path, par); dlg_kv(d, L"Location", par[0] ? par : L"-"); dlg_kv(d, L"Full path", it->path);
    if (it->dir) { u64 sz = 0; int nf = 0, nd = 0, bud = 30000; dir_size_walk(it->path, &sz, &nf, &nd, &bud, 0); fmt_bytes(sz, s, 40); wfmt(b, 300, L"%ls (%I64u bytes)%ls", s, (unsigned long long)sz, bud <= 0 ? L" - partial" : L""); dlg_kv(d, L"Size", b); wfmt(b, 300, L"%d files, %d folders", nf, nd); dlg_kv(d, L"Contains", b); }
    else { fmt_bytes(it->size, s, 40); wfmt(b, 300, L"%ls (%I64u bytes)", s, (unsigned long long)it->size); dlg_kv(d, L"Size", b); }
    WIN32_FILE_ATTRIBUTE_DATA ad; if (GetFileAttributesExW(it->path, GetFileExInfoStandard, &ad)) { fmt_date(&ad.ftCreationTime, b, 300); dlg_kv(d, L"Created", b); fmt_date(&ad.ftLastWriteTime, b, 300); dlg_kv(d, L"Modified", b); fmt_date(&ad.ftLastAccessTime, b, 300); dlg_kv(d, L"Accessed", b);
        wfmt(b, 300, L"%ls%ls%ls%ls", ad.dwFileAttributes & FILE_ATTRIBUTE_READONLY ? L"Read-only  " : L"", ad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN ? L"Hidden  " : L"", ad.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM ? L"System  " : L"", ad.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE ? L"Archive" : L""); dlg_kv(d, L"Attributes", b[0] ? b : L"Normal"); }
}
static int props_act(Dlg *d, Row *r, int id) { (void)d; (void)r; return id == 1 ? 1 : 0; }
static void show_properties(Item *it) { if (!it || it->kind == 1) return; g_propit = *it; Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Properties"); d.w = px(560); d.h = px(430); d.build = props_build; d.act = props_act; dlg_foot(&d, 1, L"Close", 1); dlg_run(&d); }
/* ---- About / support panel (first run + every 15 days) ---- */
#define FM_GITHUB L"https://github.com/monty786-dev/Winlator-Files-Application"
#define FM_GITHUB2 L"https://github.com/monty786-dev/Winlator-Wine-Look-changer-Win4Wine-Android-"
static int today_days(void) { FILETIME ft; GetSystemTimeAsFileTime(&ft); ULARGE_INTEGER u; u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime; return (int)(u.QuadPart / 864000000000ULL); }
static void about_build(Dlg *d) {
    dlg_head(d, L"Support me on GitHub.");
    dlg_note(d, L"APPLICATION - FILES"); dlg_note(d, L"A FILE MANAGER APPLICATION FOR WINE & WINLATOR."); dlg_kv(d, L"GITHUB LINK", FM_GITHUB);
    dlg_head(d, L"DEVELOPED APPLICATION:");
    dlg_note(d, L"DESKMON BY MONTY"); dlg_note(d, L"A DESKTOP INTERFACE FOR WINLATOR & WINE."); dlg_note(d, L"CREATOR - MADE AND DEVELOPED BY MONTY."); dlg_kv(d, L"GITHUB LINK", FM_GITHUB2);
    dlg_note(d, L"Looks: Windows 10/11/7/XP, macOS, Ubuntu, Zorin, Mint, KDE, ChromeOS, XFCE, Total Commander, Midnight Commander, Haiku, Cyber Neon, Directory Opus");
}
static int about_act(Dlg *d, Row *r, int id) { (void)d; (void)r; if (id == 2) { ShellExecuteW(NULL, L"open", FM_GITHUB, NULL, NULL, SW_SHOWNORMAL); return 0; } if (id == 3) { ShellExecuteW(NULL, L"open", FM_GITHUB2, NULL, NULL, SW_SHOWNORMAL); return 0; } return id == 1 ? 1 : 0; }
static void show_about(void) { Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"About"); d.w = px(700); d.h = px(520); d.build = about_build; d.act = about_act; dlg_foot(&d, 2, L"\x2B50 Support Files on GitHub", 1); dlg_foot(&d, 3, L"DeskMon on GitHub", 0); dlg_foot(&d, 1, L"Close", 0); dlg_run(&d); }
/* ---- Styles dialog ---- */
static int g_st_acc, g_st_theme;
static void styles_build(Dlg *d) {
    dlg_head(d, L"Choose a look"); dlg_note(d, L"Every look gets its own window frame, title bar buttons, menus, dialogs and file-list style.");
    for (int k = 0; k < (int)NSTYLES; k++) { int i = STYLE_ORDER[k]; const Style *s = &OS_STYLES[i]; Row *r = dlg_row(d, R_SWATCH, 1000 + i, s->label); scpy(r->sub, 300, s->info); r->sel = i == style_index(C.os_style);
        int dk = C.style_dark && s->has_dark; const u32 *v = dk ? s->dark : s->light; if (i == 0) { const Theme *t = theme_by_name(C.theme); r->chips[0] = t->bg; r->chips[1] = t->alt; r->chips[2] = t->dark ? 0xFFFFFF : 0; r->chips[3] = 0x0078D4; r->chips[4] = s->folder; r->chips[5] = t->dark ? 0x3A3A3A : 0xE5E5E5; }
        else { r->chips[0] = v[0]; r->chips[1] = v[1]; r->chips[2] = v[5]; r->chips[3] = v[13]; r->chips[4] = v[15]; r->chips[5] = s->folder; } }
    dlg_head(d, L"Options"); dlg_check(d, 1, L"Dark variant (when the look has one)", &C.style_dark); dlg_check(d, 2, L"Use the look's own fonts", &C.style_fonts);
    static const WCHAR *const accn[8] = { L"Blue", L"Sky", L"Orange", L"Sage", L"Azure", L"Deep blue", L"Red", L"Violet" }; dlg_choice(d, 3, L"Accent colour", &g_st_acc, accn, 8);
    if (is_win10()) { static const WCHAR *const thn[6] = { L"light", L"dark", L"amoled", L"midnight", L"ocean", L"nord" }; dlg_choice(d, 4, L"Windows 10 theme", &g_st_theme, thn, 6); }
    dlg_btn(d, 5, L"Reset accent to the look's default");
}
static int styles_act(Dlg *d, Row *r, int id) {
    (void)d; (void)r;
    if (id >= 1000 && id < 1000 + (int)NSTYLES) { scpy(C.os_style, 16, OS_STYLES[id - 1000].key); style_changed(); return 0; } if (id == 3) { if (is_win10()) scpy(C.accent, 16, FM_ACCENTS[g_st_acc]); else scpy(C.style_accent, 16, FM_ACCENTS[g_st_acc]); style_changed(); return 0; }
    if (id == 4) { scpy(C.theme, 16, FM_THEMES[g_st_theme].name); style_changed(); return 0; } if (id == 5) { C.style_accent[0] = 0; style_changed(); return 0; } if (id == 1 || id == 2) { style_changed(); return 0; } return id == 9 ? 1 : 0;
}
static void show_styles(void) {
    g_st_acc = 0; for (int i = 0; i < 8; i++) if (wieq(is_win10() ? C.accent : C.style_accent, FM_ACCENTS[i])) g_st_acc = i; g_st_theme = 1; for (int i = 0; i < (int)NTHEMES; i++) if (wieq(C.theme, FM_THEMES[i].name)) g_st_theme = i;
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Styles & Look"); d.w = px(720); d.h = px(660); d.build = styles_build; d.act = styles_act; dlg_foot(&d, 9, L"Done", 1); dlg_run(&d); style_changed();
}
/* ---- menu icons: app icons for "Open with" (shortcuts resolve to their program), glyphs for commands, user images ---- */
static int menu_glyph_cmd(const PMItem *it) {
    if (it->id) switch (it->id) { case CMD_OPEN: case CMD_OPEN_VIEWER: case CMD_OPENWITH: case CMD_CUT: case CMD_COPY: case CMD_PASTE: case CMD_DELETE: case CMD_DELETE_PERM: case CMD_COPYPATH: case CMD_RENAME: case CMD_PROPS: case CMD_NEWFOLDER: case CMD_NEWFILE: case CMD_CMD: case CMD_REFRESH: case CMD_SETTINGS: case CMD_STYLES:
        case CMD_SHORTCUT: case CMD_SHORTCUT_HERE: case CMD_SELALL: case CMD_SELNONE: case CMD_INVERT: case CMD_ADMIN: case CMD_EXTRACT_MENU: case CMD_COMPRESS_ZIP: case CMD_COMPRESS_7Z: case CMD_COMPRESS_TGZ: case CMD_COMPRESS_RAR: case CMD_VDET: case CMD_VICON: case CMD_VTILE: case CMD_PREVIEW: case CMD_FOLDERCOLOR: case CMD_SETICON: case CMD_ABOUT: case CMD_GAME_ADD: case CMD_GAME_BACKUP: case CMD_GAME_BACKUP_ALL: case CMD_GAME_RESTORE: case CMD_APP_ADD: case CMD_APP_UP: case CMD_APP_DOWN: case CMD_APP_TOP: case CMD_APP_REMOVE: case CMD_GAME_REMOVE: return it->id; default: return 0; }
    if (it->sub) { if (!wcscmp(it->text, L"Open with")) return CMD_OPENWITH; if (!wcscmp(it->text, L"Extract")) return CMD_EXTRACT_MENU; if (!wcscmp(it->text, L"Compress to")) return CMD_COMPRESS_ZIP; if (!wcscmp(it->text, L"Folder colour")) return CMD_FOLDERCOLOR; if (!wcscmp(it->text, L"Custom icon")) return CMD_SETICON; if (!wcscmp(it->text, L"New")) return CMD_NEWFOLDER; }
    return 0;
}
static void menu_item_icon(HDC dc, const PMItem *it, const RECT *r, COLORREF fg) {
    int s = px(16), x = r->left + px(5), y = (r->top + r->bottom - s) / 2;
    if (it->id >= CMD_OW0 && it->id < CMD_OW0 + 300) { int i = it->id - CMD_OW0; if (i < g_now) { const WCHAR *ap = g_ow[i].path; HICON ic = icon_for(ap, 0, 0); if (ic) DrawIconEx(dc, x, y, ic, s, s, 0, NULL, DI_NORMAL); } return; }
    if (it->id >= CMD_OW0 && it->id < CMD_OW0 + 300) return;
    int g = menu_glyph_cmd(it); if (C.btn_icons.n || C.btn_tints.n) { WCHAR kk[16]; wfmt(kk, 16, L"%d", it->id ? it->id : g); if (icon_override(dc, kk, x, y, s, &fg)) return; }
    if (g) { RECT b = { r->left + px(3), y - px(2), r->left + px(23), y + s + px(2) }; rb_glyph(dc, g, &b, fg); }
}
/* ---- Settings: archives & games, context menu editor, navigation pane ---- */
static void nav_cmd(int id);
static void gs_associate(void);
static void pick_tool(int rar) {
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = rar ? L"WinRAR / rar.exe / UnRAR.exe\0WinRAR.exe;rar.exe;UnRAR.exe\0Programs\0*.exe\0" : L"7-Zip (7zFM.exe / 7z.exe / 7zip.exe)\0" L"7zFM.exe;7z.exe;7zip.exe;7za.exe;7zr.exe;7zG.exe\0Programs\0*.exe\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = rar ? L"Choose WinRAR (WinRAR.exe / rar.exe)" : L"Choose 7-Zip (7z.exe)";
    if (fm_getopen(&o)) { if (rar) scpy(C.tool_rar, MAX_PATH, f); else scpy(C.tool_7z, MAX_PATH, f); cfg_save(); }
}
static void assoc_prev_pick(const WCHAR *e2);
static void assoc_prev_add(void) {
    WCHAR ext[32] = L""; if (!fm_input(L"Preview app", L"File extension to associate (for example .rar):", ext, 32) || !ext[0]) return; WCHAR e2[40]; if (ext[0] != '.') wfmt(e2, 40, L".%ls", ext); else scpy(e2, 40, ext); CharLowerW(e2); assoc_prev_pick(e2);
}
static void assoc_prev_pick(const WCHAR *e2) {   /* choose any application for one extension; the app then shows those files inside the preview panel */
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Programs\0*.exe\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the app that previews these files";
    if (!fm_getopen(&o)) return; for (int i = 0; i < C.assoc_prev.n; i++) { const WCHAR *b = wcschr(C.assoc_prev.v[i], '|'); if (b && (int)(b - C.assoc_prev.v[i]) == lstrlenW(e2) && !_wcsnicmp(C.assoc_prev.v[i], e2, lstrlenW(e2))) { sl_del(&C.assoc_prev, i); break; } }
    WCHAR *s = (WCHAR *)malloc((lstrlenW(e2) + lstrlenW(f) + 3) * sizeof(WCHAR)); wsprintfW(s, L"%ls|%ls", e2, f); sl_add(&C.assoc_prev, s); free(s);
    if (ext_in(e2, L".zip.rar.7z.tar.gz.bz2.xz.cab.iso.tgz.lzh.arj.wim.")) { if (tool_is_rar(f)) scpy(C.tool_rar, MAX_PATH, f); else scpy(C.tool_7z, MAX_PATH, f); }   /* the archive tool also lists/extracts */
    cfg_save(); preview_update();
}
/* ---- add an extension icon: extension(s) + icon image + file type name ---- */
static struct { WCHAR ext[120], icon[MAX_PATH], type[64]; } g_ei;
static void ei_build(Dlg *d) {
    WCHAR b[MAX_PATH + 100]; dlg_head(d, L"Extension / file format icon");
    wfmt(b, MAX_PATH + 100, L"1. Extension(s):  %ls", g_ei.ext[0] ? g_ei.ext : L"(click to type, e.g. .png .jpg)"); dlg_btn(d, 1, b);
    wfmt(b, MAX_PATH + 100, L"2. Icon (any image or exe):  %ls", g_ei.icon[0] ? g_ei.icon : L"(click to choose)"); dlg_btn(d, 2, b);
    wfmt(b, MAX_PATH + 100, L"3. File type name:  %ls", g_ei.type[0] ? g_ei.type : L"(optional, click to type)"); dlg_btn(d, 3, b);
    dlg_note(d, L"All files with these extensions get this icon, except files that have their own custom icon. You can add several extensions at once.");
}
static int ei_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id;
    if (id == 1) { WCHAR t[120]; scpy(t, 120, g_ei.ext); if (fm_input(L"Extension", L"Extension(s) / file format, separated by spaces:", t, 120)) scpy(g_ei.ext, 120, t); }
    else if (id == 2) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Icons and images\0*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.jfif;*.exe;*.dll;*.icl\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the icon for this extension"; if (fm_getopen_icon(&o)) scpy(g_ei.icon, MAX_PATH, f); }
    else if (id == 3) { WCHAR t[64]; scpy(t, 64, g_ei.type); if (fm_input(L"File type", L"File type name (shown in the Type column):", t, 64)) { for (WCHAR *c = t; *c; c++) if (*c == '|') *c = ' '; scpy(g_ei.type, 64, t); } }
    return 0;
}
static void ext_icon_window(void) {
    memset(&g_ei, 0, sizeof g_ei); Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Add extension icon"); d.w = px(700); d.h = px(330); d.build = ei_build; d.act = ei_act; dlg_foot(&d, 90, L"Add", 1); dlg_foot(&d, 91, L"Cancel", 0);
    if (dlg_run(&d) != 90) return; if (!g_ei.ext[0] || !g_ei.icon[0]) { fm_msgbox(L"Type at least one extension and choose an icon.", L"Extension icon", MB_OK | MB_ICONINFORMATION); return; }
    int n = 0; WCHAR *tok = g_ei.ext; while (*tok) { while (*tok == ' ' || *tok == ',' || *tok == ';') tok++; if (!*tok) break; WCHAR *e = tok; while (*e && *e != ' ' && *e != ',' && *e != ';') e++; WCHAR sv = *e; *e = 0; WCHAR k[40]; const WCHAR *src = tok; while (*src == '*') src++; if (*src == '.') src++; if (*src) { wfmt(k, 40, L".%ls", src); CharLowerW(k); set_map(&C.icon_map, k, g_ei.icon); set_map(&C.ext_types, k, g_ei.type[0] ? g_ei.type : NULL); n++; } *e = sv; tok = e; }
    cicons_flush(); cfg_save(); reload(0); WCHAR m[80]; wfmt(m, 80, L"Icon set for %d extension(s)", n); toast(m);
}
static void arc_tab_build(Dlg *d) {
    WCHAR t[MAX_PATH + 40], p[MAX_PATH]; dlg_head(d, L"Archive programs");
    if (find_7z(p)) wfmt(t, MAX_PATH + 40, L"installed - %ls", p); else scpy(t, MAX_PATH + 40, L"not installed"); dlg_kv(d, L"7-Zip", t);
    if (find_rar(p)) wfmt(t, MAX_PATH + 40, L"installed - %ls", p); else scpy(t, MAX_PATH + 40, L"not installed"); dlg_kv(d, L"WinRAR", t);
    dlg_check(d, 150, L"Use 7-Zip for all extracting and compressing when it is found (Winlator: Z:\\opt\\apps\\7zip\\7zFM.exe, its console 7z.exe is used); otherwise the built-in code is used", &C.use_7z); dlg_btn(d, 140, L"Choose the 7-Zip exe (7zip.exe / 7z.exe)..."); dlg_btn(d, 141, L"Choose the WinRAR exe (WinRAR.exe / rar.exe)..."); dlg_btn(d, 142, L"Forget the chosen exe files (detect again)");
    dlg_check(d, 153, L"Double-click on an archive opens it like a folder (shows all its folders and files). Off = it opens with its program; the right-click menu always has \"Open as folder\"", &C.arc_browse);
    dlg_check(d, 143, L"Show the extract / compress windows (choose files, folder, format - like WinRAR)", &C.arc_dialogs);
    dlg_head(d, L"Preview app per extension"); dlg_note(d, L"Associate a program with an extension so the preview panel can use it (for archives, the chosen 7-Zip / WinRAR lists the contents). Archives open in thumbnail mode.");
    dlg_btn(d, 144, L"Associate an app with an extension..."); for (int i = 0; i < C.assoc_prev.n && i < 40; i++) dlg_item(d, 5000 + i, C.assoc_prev.v[i], L"Click to remove", 0);
    dlg_head(d, L"Games (.gs files)"); dlg_check(d, 145, L"Ask for confirmation before Restore Save replaces files", &C.gs_confirm); dlg_check(d, 151, L"Scan for existing .gs / .wcb backup files automatically when the Games / Winlator tab opens", &C.auto_scan); dlg_check(d, 148, L"Always open .gs files with Files (registers the association at start)", &C.gs_auto);
    wfmt(t, MAX_PATH + 40, L"Default folder for .gs files:  %ls", C.gs_dir[0] ? C.gs_dir : L"D:\\Games\\Backups\\"); dlg_btn(d, 146, t); dlg_btn(d, 147, L"Open .gs / .wcb / .fmb files with Files (Windows / Wine association)"); dlg_check(d, 149, L"Maximum compression for new .zip files (slower, smaller)", &C.arc_max);
}
static int arc_tab_act(int id) {
    if (id == 140) { pick_tool(0); return 1; } if (id == 141) { pick_tool(1); return 1; } if (id == 142) { C.tool_7z[0] = C.tool_rar[0] = 0; cfg_save(); return 1; } if (id == 143 || id == 153 || id == 145 || id == 148 || id == 149 || id == 150 || id == 151) { cfg_save(); return 1; }
    if (id == 144) { assoc_prev_add(); return 1; } if (id >= 5000 && id < 5040) { if (id - 5000 < C.assoc_prev.n) sl_del(&C.assoc_prev, id - 5000); cfg_save(); return 1; }
    if (id == 146) { WCHAR f[MAX_PATH]; if (fm_shell_pick(g_dlg_top ? g_dlg_top : S.hwnd, L"Default folder for .gs files", f, 1)) { scpy(C.gs_dir, MAX_PATH, f); cfg_save(); } return 1; } if (id == 147) { gs_associate(); return 1; } return 0;
}
static const struct { int id; const WCHAR *sub, *label; } CTX_EL[] = {
    { CMD_OPEN, NULL, L"Open" }, { CMD_OPEN_VIEWER, NULL, L"Open in Viewer (not in this edition)" }, { 0, L"Open with", L"Open with" }, { CMD_ADMIN, NULL, L"Run as administrator" }, { 0, L"Extract", L"Extract" }, { 0, L"Compress to", L"Compress to" }, { CMD_CUT, NULL, L"Cut" }, { CMD_COPY, NULL, L"Copy" }, { CMD_COPYPATH, NULL, L"Copy path" },
    { CMD_RENAME, NULL, L"Rename" }, { CMD_DELETE, NULL, L"Delete" }, { CMD_DELETE_PERM, NULL, L"Delete permanently" }, { CMD_PIN, NULL, L"Pin to top" }, { CMD_FAVTOGGLE, NULL, L"Add to / remove from Favorites" }, { CMD_QUICKTOGGLE, NULL, L"Pin to / unpin from Quick access" }, { 0, L"Folder colour", L"Folder colour" }, { 0, L"Custom icon", L"Custom icon" },
    { CMD_SHORTCUT, NULL, L"Create shortcut on Desktop" }, { CMD_SHORTCUT_HERE, NULL, L"Create shortcut here" }, { CMD_PROPS, NULL, L"Properties" } };
#define NCTX ((int)(sizeof CTX_EL / sizeof CTX_EL[0]))
static void ctx_key(const PMItem *it, WCHAR *k) { k[0] = 0; if (it->flags & PMF_SEP) return; if (it->id) wfmt(k, 60, L"c%d", it->id); else if (it->sub) wfmt(k, 60, L"s:%ls", it->text); }
static void ctx_el_key(int i, WCHAR *k) { if (CTX_EL[i].id) wfmt(k, 60, L"c%d", CTX_EL[i].id); else wfmt(k, 60, L"s:%ls", CTX_EL[i].sub); }
static void ctx_order_full(WCHAR keys[][60]) {   /* saved order first, then the rest in the built-in order */
    int n = 0; for (int i = 0; i < C.ctx_order.n && n < NCTX; i++) { int ok = 0; for (int e = 0; e < NCTX; e++) { WCHAR k[60]; ctx_el_key(e, k); if (!wcscmp(k, C.ctx_order.v[i])) ok = 1; } int dup = 0; for (int j = 0; j < n; j++) if (!wcscmp(keys[j], C.ctx_order.v[i])) dup = 1; if (ok && !dup) scpy(keys[n++], 60, C.ctx_order.v[i]); }
    for (int e = 0; e < NCTX; e++) { WCHAR k[60]; ctx_el_key(e, k); int has = 0; for (int j = 0; j < n; j++) if (!wcscmp(keys[j], k)) has = 1; if (!has) scpy(keys[n++], 60, k); }
}
static const WCHAR *ctx_label_of(const WCHAR *k) { for (int e = 0; e < NCTX; e++) { WCHAR kk[60]; ctx_el_key(e, kk); if (!wcscmp(kk, k)) return CTX_EL[e].label; } return k; }
static void ctx_apply(PMenu *m) {   /* hide switched-off elements, reorder, tidy separators */
    if (!C.ctx_off.n && !C.ctx_order.n) return; int n = m->n; PMItem *src = m->it; int *grp = (int *)calloc(n + 1, sizeof(int)); WCHAR (*ks)[60] = (WCHAR (*)[60])calloc(n + 1, 60 * sizeof(WCHAR)); int g = 0;
    for (int i = 0; i < n; i++) { if (src[i].flags & PMF_SEP) g++; grp[i] = g; ctx_key(&src[i], ks[i]); }
    int *used = (int *)calloc(n + 1, sizeof(int)); int *ord = (int *)malloc((n + 1) * sizeof(int)); int no = 0;
    for (int i = 0; i < n; i++) if (ks[i][0] && sl_find(&C.ctx_off, ks[i]) >= 0) used[i] = 2;   /* removed */
    if (C.ctx_order.n) { WCHAR keys[40][60]; ctx_order_full(keys); for (int k = 0; k < NCTX; k++) for (int i = 0; i < n; i++) if (!used[i] && !wcscmp(ks[i], keys[k])) { used[i] = 1; ord[no++] = i; break; } }
    for (int i = 0; i < n; i++) if (!used[i] && !(src[i].flags & PMF_SEP)) { used[i] = 1; ord[no++] = i; }
    PMenu *o = pm_new(); int lastg = -1; for (int k = 0; k < no; k++) { int i = ord[k]; if (lastg >= 0 && grp[i] != lastg && !C.ctx_order.n) {} if (lastg >= 0 && grp[i] != lastg) pm_sep(o); lastg = grp[i]; PMItem *d = pm_push(o); *d = src[i]; src[i].sub = NULL; }
    for (int i = 0; i < n; i++) if (used[i] == 2 && src[i].sub) pm_free(src[i].sub);
    while (o->n && (o->it[o->n - 1].flags & PMF_SEP)) o->n--;
    for (int i = 0; i < n; i++) if (src[i].sub && used[i] == 1) {} free(src); m->it = o->it; m->n = o->n; m->cap = o->cap; free(o); free(grp); free(ks); free(used); free(ord);
}
static void menus_tab_build(Dlg *d) {
    dlg_head(d, L"Context menu (right-click on a file or folder)"); dlg_check(d, 150, L"Show an icon next to every command", &C.menu_icons); dlg_note(d, L"Click an element to switch it on or off. Use the order list below to rearrange.");
    WCHAR keys[40][60]; ctx_order_full(keys);
    for (int i = 0; i < NCTX; i++) { WCHAR lab[120]; int off = sl_find(&C.ctx_off, keys[i]) >= 0; wfmt(lab, 120, L"%ls", ctx_label_of(keys[i])); dlg_item(d, 6000 + i, lab, off ? L"OFF - click to show" : L"ON - click to hide", 0); }
    dlg_head(d, L"Order (click to move up)"); for (int i = 0; i < NCTX; i++) dlg_item(d, 6100 + i, ctx_label_of(keys[i]), i ? L"Click: move up" : L"top", 0);
    dlg_btn(d, 151, L"Reset the context menu");
    dlg_head(d, L"Navigation pane"); dlg_note(d, L"Right-click or drag items in the pane itself to rearrange; here you can show or hide sections.");
    nav_order_full(); for (int i = 0; i < g_nav_nk && i < 40; i++) { int hid = sl_find(&C.nav_hide, g_nav_keys[i]) >= 0; dlg_item(d, 6200 + i, nav_key_label(g_nav_keys[i]), hid ? L"HIDDEN - click to show" : L"Shown - click to hide", 0); }
    dlg_btn(d, 152, L"Add a folder to the navigation pane..."); dlg_btn(d, 153, L"Reset the navigation pane");
}
static int menus_tab_act(int id) {
    WCHAR keys[40][60]; if (id == 150) { cfg_save(); return 1; }
    if (id >= 6000 && id < 6000 + NCTX) { ctx_order_full(keys); int i = id - 6000; int k = sl_find(&C.ctx_off, keys[i]); if (k >= 0) sl_del(&C.ctx_off, k); else sl_add(&C.ctx_off, keys[i]); cfg_save(); return 1; }
    if (id >= 6100 && id < 6100 + NCTX) { ctx_order_full(keys); int i = id - 6100; if (i > 0) { WCHAR t[60]; scpy(t, 60, keys[i]); scpy(keys[i], 60, keys[i - 1]); scpy(keys[i - 1], 60, t); } sl_clear(&C.ctx_order); for (int k = 0; k < NCTX; k++) sl_add(&C.ctx_order, keys[k]); cfg_save(); return 1; }
    if (id == 151) { sl_clear(&C.ctx_off); sl_clear(&C.ctx_order); cfg_save(); return 1; }
    if (id >= 6200 && id < 6240) { nav_order_full(); int i = id - 6200; if (i < g_nav_nk) { int k = sl_find(&C.nav_hide, g_nav_keys[i]); if (k >= 0) sl_del(&C.nav_hide, k); else sl_add(&C.nav_hide, g_nav_keys[i]); } cfg_save(); g_nav_dirty = 1; return 1; }
    if (id == 152) { g_nav_ctx = -1; nav_cmd(CMD_NAV_ADD); return 1; } if (id == 153) { nav_cmd(CMD_NAV_RESET); return 1; } return 0;
}
/* ---- Settings dialog ---- */
static struct { int view, sortk, dirs, scale, login, theme, apps_name; int pvt[8]; } ST;
static const WCHAR *const SZ_NAMES[4] = { L"Min", L"Mid", L"Large", L"Full screen" };
static void settings_commit(void) {
    static const WCHAR *vv[3] = { L"details", L"icons", L"tiles" }, *sk[4] = { L"name", L"date", L"type", L"size" }, *dd[3] = { L"first", L"last", L"mixed" };
    { int bits = C.pv_types & ~0xFF; for (int i = 0; i < 8; i++) if (ST.pvt[i]) bits |= 1 << i; C.pv_types = bits; }
    g_vl_on = 0; scpy(C.view, 16, vv[ST.view]); scpy(C.sort, 16, sk[ST.sortk]); scpy(C.sort_dirs, 8, dd[ST.dirs]); C.scale = ST.scale / 100.0; if (C.scale < 0.6) C.scale = 0.6; if (C.scale > 2.5) C.scale = 2.5; if (run_at_login_enabled() != ST.login) set_run_at_login(ST.login);
    update_pal(); apply_fonts(); set_title(); g_nav_dirty = 1; cfg_save(); rebuild_view(curtab()); clamp_scroll(); place_edits(); preview_update(); redraw();
}
static void settings_build(Dlg *d) {
    static const WCHAR *const vw[3] = { L"Details", L"Icons", L"Tiles" }, *const sk[4] = { L"Name", L"Date modified", L"Type", L"Size" }, *const dd[3] = { L"Folders first", L"Folders last", L"Mixed" }, *const vm[3] = { L"In the preview panel (paused)", L"Open full screen", L"Do not preview (play externally)" };
    switch (d->tab) {
    case 0: dlg_head(d, L"General"); dlg_check(d, 1, L"Restore tabs on start", &C.restore_session); dlg_check(d, 2, L"Show hidden files", &C.show_hidden);
        dlg_check(d, 4, L"Show \"Run as administrator\" in the context menu", &C.admin_menu); dlg_check(d, 5, L"Start with Windows (Run key)", &ST.login); dlg_check(d, 6, L"Keep the command strip (ribbon) open", &C.ribbon_open);
        dlg_head(d, L"Safety"); dlg_check(d, 7, L"Ask for confirmation before a drag-and-drop copy / move, before delete, and when a preview cannot load", &C.confirm_ops); dlg_check(d, 8, L"Delete moves files to the Recycle Bin (Shift+Delete deletes for good)", &C.recycle); dlg_btn(d, 9, L"Empty the Recycle Bin...");
        dlg_head(d, L"Mouse"); dlg_check(d, 10, L"Double-click on empty space goes up one folder", &C.dbl_up); dlg_spin(d, 11, L"Blank area for drag-select (below / beside items)", &C.drag_margin, 0, 200, 8, L"px"); break;
    case 1: dlg_head(d, L"Appearance"); dlg_btn(d, 20, L"Choose look (Styles dialog)..."); dlg_check(d, 21, L"Dark variant", &C.style_dark); dlg_check(d, 22, L"Use the look's own fonts", &C.style_fonts); dlg_spin(d, 23, L"Interface zoom", &ST.scale, 60, 250, 10, L"%"); dlg_spin(d, 24, L"Font size", &C.font_size, 9, 28, 1, L"pt");
        dlg_spin(d, 25, L"Icon size (icons view)", &C.icon_size, 32, 160, 16, L"px"); dlg_btn(d, 26, L"Document font..."); dlg_btn(d, 27, L"Add a font file for documents...");
        dlg_head(d, L"Layout"); dlg_check(d, 31, L"Navigation pane on the right side", &C.nav_right); dlg_check(d, 34, L"Always show the folder tab bar (off = only when 2 or more tabs are open)", &C.always_tabs);
        { static const WCHAR *const an[8] = { L"Computer", L"Programs", L"Apps", L"My PC", L"Applications", L"Wine apps", L"Winlator", L"Launcher" }; dlg_choice(d, 32, L"Name of the apps tab in the side pane", &ST.apps_name, an, 8); } dlg_check(d, 33, L"Hide Windows/Wine system tools in the apps tab", &C.hide_apps_sys); break;
    case 2: dlg_head(d, L"View & files"); dlg_choice(d, 40, L"Default view", &ST.view, vw, 3); dlg_choice(d, 41, L"Sort by", &ST.sortk, sk, 4); dlg_check(d, 42, L"Ascending order", &C.asc); dlg_choice(d, 43, L"Folders", &ST.dirs, dd, 3);
        dlg_check(d, 45, L"Selection tick boxes (hover tick in list, corner tick in grid)", &C.checkboxes); dlg_head(d, L"Mouse"); dlg_check(d, 50, L"Drag files to move (hold Ctrl to copy) in icons / tiles view", &C.drag_drop); dlg_check(d, 52, L"Also drag to move / copy in list (details) view (off = dragging over files and folders selects them)", &C.list_drag); dlg_check(d, 51, L"Rubber-band (drag box) selection", &C.rubber);
        dlg_head(d, L"Icons and tiles view spacing"); dlg_spin(d, 53, L"Space on the left of (and above) the file list", &C.grid_pad, 0, 80, 2, L"px"); dlg_spin(d, 54, L"Space between files and folders", &C.grid_gap, 0, 60, 2, L"px"); break;
    case 3: dlg_head(d, L"Info panel"); dlg_note(d, L"In this edition the panel on the right shows only the big icon of the selected file or folder and its properties / details. Text, picture, video, audio, document and archive previews are not part of it. Turn the panel itself on or off under Performance."); break;
    case 4: dlg_head(d, L"Search"); dlg_note(d, L"Searching inside subfolders and the result limit are under Performance."); dlg_btn(d, 82, L"Clear search history"); dlg_btn(d, 83, L"Clear pinned searches"); dlg_btn(d, 84, L"Clear extension filter"); break;
    case 5: dlg_head(d, L"Autostart - apps opened when Files starts"); dlg_check(d, 100, L"Enable autostart", &C.autostart_enabled); dlg_btn(d, 101, L"Add program or file..."); dlg_btn(d, 102, L"Run them now");
        for (int i = 0; i < C.autostart_apps.n && i < 40; i++) dlg_item(d, 1000 + i, base_name(C.autostart_apps.v[i]), C.autostart_apps.v[i], 0); if (C.autostart_apps.n) dlg_note(d, L"Click an entry to remove it."); break;
    case 6: dlg_head(d, L"Folder colours"); for (int i = 0; i < C.folder_colors.n && i < 60; i++) dlg_item(d, 2000 + i, base_name(C.folder_colors.v[i]), C.folder_colors.v[i], 0);
        dlg_head(d, L"Custom icons"); for (int i = 0; i < C.icon_map.n && i < 60; i++) dlg_item(d, 3000 + i, C.icon_map.v[i], L"Click to remove", 0); dlg_head(d, L"\"Open with\" associations"); for (int i = 0; i < C.assoc.n && i < 60; i++) dlg_item(d, 4000 + i, C.assoc.v[i], L"Click to remove", 0);
        dlg_head(d, L"Add icons here"); dlg_note(d, L"These work like the app's custom icons: an extension icon applies to every file of that type, the folder icon to every folder. A file or folder that has its own custom icon keeps it."); dlg_btn(d, 3900, L"1. Change the icon of a file extension - for all files of this type (extension, icon, file type)..."); dlg_btn(d, 3901, L"2. Change the icon of all folders..."); dlg_btn(d, 3902, L"Back to the normal folder icon"); dlg_btn(d, 3903, L"3. Create a desktop shortcut (any section, file or folder, with your icon)...");
        dlg_note(d, L"Files and folders that have their own custom icon (context menu > Custom icon) keep it. Click an entry above to remove it."); break;
    case 7: arc_tab_build(d); break;
    case 8: dlg_head(d, L"Performance - features that can slow the app (all OFF by default)"); dlg_note(d, L"Turn on only what you need. Each one makes folders open slower on weak devices.");
        dlg_head(d, L"Preview and thumbnails"); dlg_check(d, 60, L"Show preview panel", &C.show_preview); dlg_spin(d, 70, L"Ask before previewing files larger than", &C.pv_limit_mb, 1, 500, 5, L"MB"); dlg_check(d, 85, L"Archives: list the contents in the preview panel (off = thumbnail with the app icon)", &C.arc_list); dlg_check(d, 86, L"Fast folder entry: open the folder first, then load icons, thumbnails and file details after entering (on / off)", &C.lazy_icons); dlg_check(d, 46, L"Show thumbnails", &C.thumbnails); dlg_check(d, 47, L"  Photos (jpg / png)", &C.thumb_img); dlg_check(d, 48, L"  Video (play badge)", &C.thumb_vid); dlg_check(d, 49, L"  Graphics (ico / bmp / gif / webp)", &C.thumb_gfx);
        dlg_head(d, L"Folder contents"); dlg_check(d, 3, L"Folder / file counts and total size in the status bar", &C.show_counts); dlg_check(d, 44, L"Tree view in the navigation pane", &C.show_tree); dlg_check(d, 28, L"Built-in icon for every file extension (off = system icons)", &C.ext_icons); dlg_check(d, 29, L"Tile layout for This PC / devices", &C.pc_tiles);
        dlg_head(d, L"Search"); dlg_check(d, 80, L"Search inside subfolders", &C.search_subfolders); dlg_spin(d, 81, L"Maximum results", &C.search_limit, 100, 20000, 100, NULL);
        dlg_head(d, L"Operations"); dlg_spin(d, 155, L"Copy / move / delete / extract / compress operations that may run at the same time", &C.max_jobs, 1, 8, 1, NULL); dlg_note(d, L"Each running operation has its own progress panel with its own Cancel button."); break;
    case 9: menus_tab_build(d); break;
    default: dlg_head(d, L"Backup"); dlg_btn(d, 123, L"Full backup (.fmb): settings, custom icons, fonts, game/Winlator lists, desktop shortcuts..."); dlg_btn(d, 124, L"Full restore (adds shortcuts back to the Wine desktop and the Computer tab)..."); dlg_btn(d, 120, L"Back up settings only..."); dlg_btn(d, 121, L"Restore settings only..."); dlg_head(d, L"About"); dlg_btn(d, 122, L"About Files(Winlator/Wine)..."); break;
    }
}
static int settings_act(Dlg *d, Row *r, int id) {
    (void)d; (void)r;
    if (id == 20) { show_styles(); return 0; } if (id == 26) { POINT pt; GetCursorPos(&pt); font_menu(pt.x, pt.y); return 0; } if (id == 27) { add_font_file(); return 0; } if (id == 82) sl_clear(&C.search_hist); else if (id == 83) sl_clear(&C.search_pins); else if (id == 84) { C.search_ext[0] = 0; rebuild_view(curtab()); }
    else if (id == 101) add_autostart(); else if (id == 102) run_autostart(1); else if (id >= 1000 && id < 1100) { if (id - 1000 < C.autostart_apps.n) sl_del(&C.autostart_apps, id - 1000); } else if (id >= 2000 && id < 2100) { if (id - 2000 < C.folder_colors.n) sl_del(&C.folder_colors, id - 2000); }
    else if (id == 3900) { ext_icon_window(); } else if (id == 3903) desktop_shortcut_window(NULL, NULL); else if (id == 3901) pick_icon(2); else if (id == 3902) { set_map(&C.icon_map, L"::folder", NULL); cicons_flush(); } else if (id >= 3000 && id < 3100) { if (id - 3000 < C.icon_map.n) { const WCHAR *s = C.icon_map.v[id - 3000], *bar = wcsrchr(s, '|'); if (bar && s[0] == '.') { WCHAR k[40]; int l = (int)(bar - s); if (l > 38) l = 38; memcpy(k, s, l * sizeof(WCHAR)); k[l] = 0; set_map(&C.ext_types, k, NULL); } sl_del(&C.icon_map, id - 3000); } cicons_flush(); } else if (id >= 4000 && id < 4100) { if (id - 4000 < C.assoc.n) sl_del(&C.assoc, id - 4000); }
    else if (id == 123) { backup_full(0, NULL); return 0; } else if (id == 124) { backup_full(1, NULL); return 0; } else if (id == 9) { do_empty_trash(); return 0; } else if (id == 30) { PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(CMD_LAYOUT_EDIT, 0), 0); return 1; } else if (id == 71) { choose_video_player(); return 0; }
    else if (id == 120) { backup_settings(0); return 0; } else if (id == 121) { backup_settings(1); return 0; } else if (id == 122) { show_about(); return 0; } else if (id == 999) return 1;
    if (arc_tab_act(id)) return 0; if (menus_tab_act(id)) return 0;
    if (id == 31) { lay_commit(); } if (id == 32) { static const WCHAR *an[8] = { L"Computer", L"Programs", L"Apps", L"My PC", L"Applications", L"Wine apps", L"Winlator", L"Launcher" }; scpy(C.apps_title, 32, an[ST.apps_name]); g_nav_dirty = 1; set_title(); }
    settings_commit(); return 0;
}
static int g_st_tab0;
static void show_settings(void) {
    ST.view = !wcscmp(C.view, L"icons") ? 1 : !wcscmp(C.view, L"tiles") ? 2 : 0; ST.sortk = !wcscmp(C.sort, L"date") ? 1 : !wcscmp(C.sort, L"type") ? 2 : !wcscmp(C.sort, L"size") ? 3 : 0; ST.dirs = !wcscmp(C.sort_dirs, L"last") ? 1 : !wcscmp(C.sort_dirs, L"mixed") ? 2 : 0; ST.scale = (int)(C.scale * 100 + 0.5); ST.login = run_at_login_enabled(); for (int i = 0; i < 8; i++) ST.pvt[i] = (C.pv_types >> i) & 1; ST.apps_name = 0; { static const WCHAR *an[8] = { L"Computer", L"Programs", L"Apps", L"My PC", L"Applications", L"Wine apps", L"Winlator", L"Launcher" }; for (int i = 0; i < 8; i++) if (wieq(C.apps_title, an[i])) ST.apps_name = i; }
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Settings"); d.w = px(780); d.h = px(620); d.build = settings_build; d.act = settings_act; d.ntab = 11; d.tab = g_st_tab0; g_st_tab0 = 0; static const WCHAR *tn[11] = { L"General", L"Appearance", L"View & Files", L"Info panel", L"Search", L"Autostart", L"Icons", L"Archives & Games", L"Performance", L"Menus & Pane", L"Backup / About" };
    for (int i = 0; i < 11; i++) scpy(d.tabs[i], 40, tn[i]); dlg_foot(&d, 999, L"Close", 1); dlg_run(&d); settings_commit();
}

/* ========================================================================== */
/* LAYOUT EDITOR: move / resize / hide / recolour elements, add launcher       */
/* buttons, save and load your own layout themes                               */
/* ========================================================================== */
static void place_edits(void);
static void hide_addr(void);
static int fm_msgbox(const WCHAR *text, const WCHAR *title, UINT flags);
typedef struct { WCHAR id[12]; int dx, dy, dw, dh, hide; u32 col; WCHAR label[24], path[MAX_PATH]; } LOv;
static int g_ed_pan, g_ed_cx, g_ed_cy, g_ed_moved; static LOv g_ov[24]; static int g_nov, g_ed, g_ed_sel = -1, g_ed_op, g_ed_x, g_ed_y, g_ed_b[4]; static RECT g_lrect[8]; static int g_nlr;
typedef struct { const WCHAR *id, *label; int off, kind; } LEl;
#define LO(n) ((int)offsetof(Lay, n))
static const LEl LEL[] = { { L"back", L"Back", LO(back), 0 }, { L"fwd", L"Forward", LO(fwd), 0 }, { L"up", L"Up", LO(up), 0 }, { L"refresh", L"Refresh", LO(refresh), 0 }, { L"menu", L"Menu", LO(menu), 0 }, { L"setb", L"Settings", LO(setb), 0 },
    { L"cmdb", L"CMD", LO(cmdb), 0 }, { L"osb", L"OS theme", LO(osb), 0 }, { L"addr", L"Address bar", LO(addr), 0 }, { L"search", L"Search box", LO(search), 0 },
    { L"navbar", L"Toolbar", LO(navbar), 2 }, { L"strip", L"Command strip", LO(strip), 2 }, { L"status", L"Status bar", LO(status), 2 }, { L"nav", L"Navigation pane", LO(nav), 3 }, { L"preview", L"Preview panel", LO(preview), 5 }, { L"tabs", L"Tab bar", LO(tabs), 5 }, { L"ribtabs", L"Menu tabs", LO(ribtabs), 5 } };
#define NLEL ((int)(sizeof LEL / sizeof LEL[0]))
static LOv *lay_find(const WCHAR *id, int create) {
    for (int i = 0; i < g_nov; i++) if (!wcscmp(g_ov[i].id, id)) return &g_ov[i];
    if (!create || g_nov >= 24) return NULL; LOv *o = &g_ov[g_nov++]; memset(o, 0, sizeof *o); scpy(o->id, 12, id); return o;
}
/* free rectangles of the free layout editor: x y w h in 1/10000 of the window width / height */
#define FPM 10000
typedef struct { WCHAR id[12]; int x, y, w, h; } FR;
static FR g_fr[24]; static int g_nfr; static char g_frz[8] = "0123456";
static FR *fr_find(const WCHAR *id) { for (int i = 0; i < g_nfr; i++) if (!wcscmp(g_fr[i].id, id)) return &g_fr[i]; return NULL; }
static void fr_load(void);
static int lay_dh(const WCHAR *id) { LOv *o = lay_find(id, 0); return o ? px(o->dh) : 0; }
static int lay_dw(const WCHAR *id) { LOv *o = lay_find(id, 0); return o ? px(o->dw) : 0; }
static COLORREF lay_col(const WCHAR *id, COLORREF def) { LOv *o = lay_find(id, 0); return (o && (o->col & 0x01000000)) ? (COLORREF)(o->col & 0xFFFFFF) : def; }
static int lay_hidden(const WCHAR *id) { LOv *o = lay_find(id, 0); return o && o->hide && !g_ed; }
static void lay_apply(Lay *L, int W, int H) {
    int bh = px(cur_style()->tb_btn);
    for (int i = 0; i < NLEL; i++) { if (LEL[i].kind != 0) continue; LOv *o = lay_find(LEL[i].id, 0); if (!o) continue; RECT *r = (RECT *)((char *)L + LEL[i].off);
        r->left += px(o->dx); r->right += px(o->dx + o->dw); r->top += px(o->dy); r->bottom += px(o->dy + o->dh); if (r->right < r->left + px(16)) r->right = r->left + px(16); if (r->bottom < r->top + px(12)) r->bottom = r->top + px(12); if (o->hide && !g_ed) memset(r, 0, sizeof *r); }
    if (C.autoadapt) for (int i = 0; i < NLEL; i++) { if (LEL[i].kind != 0) continue; RECT *r = (RECT *)((char *)L + LEL[i].off); if (r->right <= r->left) continue; int w = r->right - r->left, h2 = r->bottom - r->top;
        if (r->right > W - px(4)) { r->right = W - px(4); r->left = r->right - w; } if (r->left < px(4)) { r->left = px(4); if (r->right > W - px(4)) r->right = W - px(4); } if (r->top < 0) { r->top = 0; r->bottom = h2; } if (H > 0 && r->bottom > H - px(4)) { r->bottom = H - px(4); r->top = r->bottom - h2; if (r->top < 0) r->top = 0; } }
    { int fh = L->search.bottom - L->search.top; L->sdrop = (RECT){ L->search.right - fh * 7 / 10 - px(2), L->search.top, L->search.right - px(2), L->search.bottom }; int subw = tw_(L"Sub", S.font_small) + px(26); L->sub = (RECT){ L->sdrop.left - subw, L->search.top, L->sdrop.left, L->search.bottom };
      if (lay_hidden(L"search")) { memset(&L->sdrop, 0, sizeof L->sdrop); memset(&L->sub, 0, sizeof L->sub); } }
    g_nlr = 0; for (int i = 0; i < g_nov && g_nlr < 8; i++) { LOv *o = &g_ov[i]; if (o->id[0] != 'L' || o->id[1] < '0' || o->id[1] > '9') continue; int k = o->id[1] - '0'; if (k > 7) continue;
        RECT r = { W - px(40) - (k + 1) * px(36), L->ribtabs.top + 2, W - px(40) - (k + 1) * px(36) + bh, L->ribtabs.top + 2 + bh }; r.left += px(o->dx); r.right += px(o->dx + o->dw); r.top += px(o->dy); r.bottom += px(o->dy + o->dh); if (r.right < r.left + px(20)) r.right = r.left + px(20);
        if (o->hide && !g_ed) memset(&r, 0, sizeof r); g_lrect[k] = r; if (k + 1 > g_nlr) g_nlr = k + 1; }
}
static void lay_ser(WCHAR *b, int cap) {
    b[0] = 0; WCHAR e[MAX_PATH + 160]; wfmt(e, 160, L"flags?%d?%d?%ls?0?0?0??", C.nav_right, C.pv_dock, C.band_ord[0] ? C.band_ord : L"SNT"); scat(b, cap, e);
    for (int i = 0; i < g_nov; i++) { LOv *o = &g_ov[i]; wfmt(e, MAX_PATH + 160, L"*%ls?%d?%d?%d?%d?%d?%u?%ls?%ls", o->id, o->dx, o->dy, o->dw, o->dh, o->hide, o->col, o->label, o->path); scat(b, cap, e); }
}
static void lay_parse(const WCHAR *s) {
    g_nov = 0; C.nav_right = 0; C.pv_dock = 0; scpy(C.band_ord, 8, L"SNT"); WCHAR *cp = wdup(s), *rec = cp; while (rec && *rec) { WCHAR *nx = wcschr(rec, '*'); if (nx) *nx++ = 0; WCHAR *f[9] = { 0 }; int n = 0; WCHAR *q = rec; while (n < 9) { f[n++] = q; q = wcschr(q, '?'); if (!q) break; *q++ = 0; }
        if (n >= 7 && f[0][0]) { if (!wcscmp(f[0], L"flags")) { C.nav_right = _wtoi(f[1]); C.pv_dock = _wtoi(f[2]); if (C.pv_dock < 0 || C.pv_dock > 2) C.pv_dock = 0; if (lstrlenW(f[3]) == 3 && wcschr(f[3], L'S') && wcschr(f[3], L'N') && wcschr(f[3], L'T')) scpy(C.band_ord, 8, f[3]); } else if (g_nov < 24) { LOv *o = &g_ov[g_nov++]; memset(o, 0, sizeof *o); scpy(o->id, 12, f[0]); o->dx = _wtoi(f[1]); o->dy = _wtoi(f[2]); o->dw = _wtoi(f[3]); o->dh = _wtoi(f[4]); o->hide = _wtoi(f[5]); o->col = (u32)wcstoul(f[6], NULL, 10); if (n > 7) scpy(o->label, 24, f[7]); if (n > 8) scpy(o->path, MAX_PATH, f[8]); } }
        rec = nx; } free(cp);
}
static void lay_commit(void) { WCHAR *b = (WCHAR *)malloc(24 * (MAX_PATH + 160) * sizeof(WCHAR)); lay_ser(b, 24 * (MAX_PATH + 160)); sl_clear(&C.layout_cur); sl_add(&C.layout_cur, b); free(b); cfg_save(); g_nav_dirty = 1; place_edits(); redraw(); }
static void lay_load_cur(void) { if (C.layout_cur.n) lay_parse(C.layout_cur.v[0]); fr_load(); }
static void lay_save_named(const WCHAR *name) {
    WCHAR *b = (WCHAR *)malloc(24 * (MAX_PATH + 160) * sizeof(WCHAR)); lay_ser(b, 24 * (MAX_PATH + 160)); WCHAR clean[40]; scpy(clean, 40, name); for (WCHAR *c = clean; *c; c++) if (*c == '|') *c = ' ';
    WCHAR *e = (WCHAR *)malloc((lstrlenW(b) + 60) * sizeof(WCHAR)); wsprintfW(e, L"%ls|%ls", clean, b); int cl = lstrlenW(clean);
    for (int i = 0; i < C.layouts.n; i++) { const WCHAR *bar = wcschr(C.layouts.v[i], '|'); if (bar && (int)(bar - C.layouts.v[i]) == cl && !_wcsnicmp(C.layouts.v[i], clean, cl)) { sl_del(&C.layouts, i); break; } }
    sl_add(&C.layouts, e); scpy(C.layout_name, 32, clean); free(e); free(b); lay_commit(); toast(L"Layout theme saved");
}
static void lay_set_ed(int on) {
    if (on) return;   /* EXPLORER_EDITION: the on-screen layout editor can never be switched on */
    g_ed = on; g_ed_sel = -1; g_ed_op = 0; if (S.e_search) ShowWindow(S.e_search, on ? SW_HIDE : SW_SHOW); if (S.addr_edit) hide_addr(); place_edits(); if (!on) lay_commit(); redraw();
    if (on) toast(L"Layout editor: drag elements, right-click for options");
}
static void lay_reset(void) { g_nfr = 0; strcpy(g_frz, "0123456"); sl_clear(&C.free_rects); g_nov = 0; C.nav_right = 0; C.pv_dock = 0; scpy(C.band_ord, 8, L"SNT"); C.layout_name[0] = 0; lay_commit(); }
static int lay_el_at(int x, int y, int *kind) {   /* topmost element index: launchers (1000+k), widgets, bands */
    for (int k = g_nlr - 1; k >= 0; k--) { WCHAR id[4]; wfmt(id, 4, L"L%d", k); if (lay_find(id, 0) && in_rect(&g_lrect[k], x, y)) { *kind = 0; return 1000 + k; } }
    for (int i = 0; i < NLEL; i++) if (LEL[i].kind == 0) { RECT *r = (RECT *)((char *)&LY + LEL[i].off); if (in_rect(r, x, y)) { *kind = 0; return i; } }
    for (int i = 0; i < NLEL; i++) if (LEL[i].kind != 0) { RECT *r = (RECT *)((char *)&LY + LEL[i].off); if (r->right > r->left && in_rect(r, x, y)) { *kind = LEL[i].kind; return i; } } return -1;
}
static RECT *lay_el_rect(int idx) { return idx >= 1000 ? &g_lrect[idx - 1000] : (RECT *)((char *)&LY + LEL[idx].off); }
static void lay_el_id(int idx, WCHAR *id) { if (idx >= 1000) wfmt(id, 12, L"L%d", idx - 1000); else scpy(id, 12, LEL[idx].id); }
static const WCHAR *lay_el_label(int idx) { if (idx >= 1000) { WCHAR id[12]; lay_el_id(idx, id); LOv *o = lay_find(id, 0); return o && o->label[0] ? o->label : L"Button"; } return LEL[idx].label; }
static RECT lay_handle(int idx) {
    RECT *r = lay_el_rect(idx); int hs = px(12), k = idx >= 1000 ? 0 : LEL[idx].kind;
    if (k == 0) return (RECT){ r->right - hs, r->bottom - hs, r->right + 2, r->bottom + 2 }; if (k == 2) return (RECT){ (r->left + r->right) / 2 - px(24), r->bottom - hs, (r->left + r->right) / 2 + px(24), r->bottom }; if (k == 3) { int nr = C.nav_right; return (RECT){ nr ? r->left : r->right - hs, (r->top + r->bottom) / 2 - px(24), nr ? r->left + hs : r->right, (r->top + r->bottom) / 2 + px(24) }; } return (RECT){ 0, 0, 0, 0 };
}
static void lay_paint_widgets(HDC dc) {
    for (int i = 0; i < NLEL; i++) { if (LEL[i].kind != 0 || i >= 8) continue; LOv *o = lay_find(LEL[i].id, 0); if (!o || !(o->col & 0x01000000)) continue; RECT *r = (RECT *)((char *)&LY + LEL[i].off); if (r->right > r->left) { COLORREF c = o->col & 0xFFFFFF; rrect(dc, r, c, c, 6, 0); } }
}
static void lay_draw_launchers(HDC dc) {
    const Pal *p = &S.pal; for (int k = 0; k < g_nlr; k++) { WCHAR id[4]; wfmt(id, 4, L"L%d", k); LOv *o = lay_find(id, 0); if (!o || g_lrect[k].right <= g_lrect[k].left) continue; RECT r = g_lrect[k]; int hot = in_rect(&r, g_mx, g_my);
        COLORREF bg = (o->col & 0x01000000) ? (COLORREF)(o->col & 0xFFFFFF) : (hot ? p->hover : p->btn); rrect(dc, &r, bg, p->btn_border, 6, 1); RECT tr2 = r; if (!wcsncmp(o->path, L"cmd:", 4)) { int gs = r.bottom - r.top; RECT gr = { r.left, r.top, r.left + gs, r.bottom }; rb_glyph(dc, _wtoi(o->path + 4), &gr, contrast(bg)); tr2.left += gs; } SelectObject(dc, S.font_small); textr(dc, o->label[0] ? o->label : L"?", &tr2, TC | DT_END_ELLIPSIS, contrast(bg)); SelectObject(dc, S.font); }
}
/* ---- on-screen properties panel for the selected element: size, position, dock, colour, hide, reset (all by click or arrow keys) ---- */
static void layout_window(void);
static void lay_menu_for(int idx, int x, int y);
static RECT g_lpn; static struct { RECT r; int act; } g_lpb[40]; static int g_nlpb;
static int lay_el_kind(int idx) { return idx >= 1000 ? 0 : LEL[idx].kind; }
static void lay_band_move(char me, int dir) {   /* swap a band (S strip, N toolbar, T tab bar) with its neighbour */
    WCHAR cur[8]; scpy(cur, 8, lstrlenW(C.band_ord) == 3 ? C.band_ord : L"SNT"); int pos = -1; for (int k = 0; k < 3; k++) if (cur[k] == me) pos = k; int to = pos + dir; if (pos < 0 || to < 0 || to > 2) return;
    WCHAR t = cur[pos]; cur[pos] = cur[to]; cur[to] = t; scpy(C.band_ord, 8, cur);
}
static void lay_nudge(int ddx, int ddy, int ddw, int ddh) {
    if (!g_ed || g_ed_sel < 0) return; WCHAR id[12]; lay_el_id(g_ed_sel, id); LOv *o = lay_find(id, 1); if (!o) return; int k = lay_el_kind(g_ed_sel);
    if (k == 0) { o->dx += ddx; o->dy += ddy; o->dw += ddw; o->dh += ddh; if (o->dx < -600) o->dx = -600; if (o->dx > 600) o->dx = 600; if (o->dy < -300) o->dy = -300; if (o->dy > 300) o->dy = 300; if (o->dw < -200) o->dw = -200; if (o->dw > 600) o->dw = 600; if (o->dh < -100) o->dh = -100; if (o->dh > 200) o->dh = 200; }
    else if (k == 2) { o->dh += ddy + ddh; if (o->dh < -60) o->dh = -60; if (o->dh > 200) o->dh = 200; }
    else if (k == 3) { const WCHAR *eid = LEL[g_ed_sel].id; if (!wcscmp(eid, L"nav")) { o->dw += ddx + ddw; if (o->dw < -200) o->dw = -200; if (o->dw > 400) o->dw = 400; } else if (!wcscmp(eid, L"preview")) { C.preview_width += -(ddx + ddw); if (C.preview_width < 120) C.preview_width = 120; if (C.preview_width > 1600) C.preview_width = 1600; } }
    lay_commit();
}
static void lay_prop_act(int a) {
    if (g_ed_sel < 0) return; WCHAR id[12]; lay_el_id(g_ed_sel, id); LOv *o = lay_find(id, 1); int k = lay_el_kind(g_ed_sel); static const int D[4] = { -10, -1, 1, 10 };
    if (a >= 1000 && a < 1100) { int f = (a - 1000) / 10, d = D[(a - 1000) % 10]; lay_nudge(f == 0 ? d : 0, f == 1 ? d : 0, f == 2 ? d : 0, f == 3 ? d : 0); return; }
    if (a == 2001) { C.nav_right = 0; lay_commit(); } else if (a == 2002) { C.nav_right = 1; lay_commit(); }
    else if (a >= 2010 && a <= 2012) { C.pv_dock = a - 2010 == 0 ? 0 : a - 2010 == 1 ? 1 : 2; C.show_preview = 1; lay_commit(); }
    else if (a == 2020 || a == 2021) { const WCHAR *eid = g_ed_sel < NLEL ? LEL[g_ed_sel].id : L""; char me = !wcscmp(eid, L"strip") ? 'S' : !wcscmp(eid, L"navbar") ? 'N' : !wcscmp(eid, L"tabs") ? 'T' : 0; if (me) { lay_band_move(me, a == 2020 ? -1 : 1); lay_commit(); } }
    else if (a == 3001) { POINT pt = { g_lpn.left, g_lpn.bottom }; lay_menu_for(g_ed_sel, pt.x, pt.y - px(10)); }
    else if (a == 3002 && o) { o->hide = !o->hide; lay_commit(); } else if (a == 3003 && o) { o->dx = o->dy = o->dw = o->dh = 0; if (k == 3) { } lay_commit(); }
    else if (a == 3004) layout_window(); else if (a == 3005) { g_ed_sel = -1; redraw(); }
}
static void lay_prop_draw(HDC dc, int W, int H) {
    (void)H; g_nlpb = 0; memset(&g_lpn, 0, sizeof g_lpn); if (!g_ed || g_ed_sel < 0 || g_ed_op) return; const Pal *p = &S.pal; int k = lay_el_kind(g_ed_sel); const WCHAR *eid = g_ed_sel >= 1000 ? L"L" : LEL[g_ed_sel].id; WCHAR id[12]; lay_el_id(g_ed_sel, id); LOv *o = lay_find(id, 0);
    int rows = 0; int hasxy = k == 0, hash = k == 0 || k == 2, isnav = !wcscmp(eid, L"nav"), ispv = !wcscmp(eid, L"preview"), isband = !wcscmp(eid, L"strip") || !wcscmp(eid, L"navbar") || !wcscmp(eid, L"tabs");
    if (hasxy) rows += 4; else if (hash) rows += 1; if (isnav || ispv) rows += 2; if (isband) rows += 1; rows += 1;
    int w = px(270), rh = px(28), h = px(34) + rows * rh + px(10); int x0 = W - w - px(12), y0 = LY.navbar.bottom + px(10); if (y0 + h > LY.status.top - px(60)) y0 = LY.navbar.bottom + px(4);
    RECT pn = { x0, y0, x0 + w, y0 + h }; g_lpn = pn; RECT sh = { pn.left + px(3), pn.top + px(4), pn.right + px(3), pn.bottom + px(4) }; rrect(dc, &sh, RGB(0, 0, 0), RGB(0, 0, 0), 10, 0); rrect(dc, &pn, p->cap, p->accent, 10, 1);
    SelectObject(dc, S.font_big); RECT tr = { pn.left + px(12), pn.top + px(4), pn.right - px(34), pn.top + px(32) }; WCHAR tt[80]; wfmt(tt, 80, L"%ls", lay_el_label(g_ed_sel)); textr(dc, tt, &tr, TL, p->text);
    SelectObject(dc, S.font_small); int y = pn.top + px(34);
    #define LPBTN(rc, lbl_, actv_) { RECT b_ = rc; rrect(dc, &b_, in_rect(&b_, g_mx, g_my) ? p->hover : p->btn, p->line, 5, 1); textr(dc, lbl_, &b_, TC, p->text); if (g_nlpb < 40) { g_lpb[g_nlpb].r = b_; g_lpb[g_nlpb].act = (actv_); g_nlpb++; } }
    #define LPROW(labeltxt, fld, valtxt) { RECT lr = { pn.left + px(12), y, pn.left + px(70), y + rh }; textr(dc, labeltxt, &lr, TL, p->dim); static const WCHAR *bt[4] = { L"-10", L"-1", L"+1", L"+10" }; for (int q_ = 0; q_ < 4; q_++) { RECT br = { pn.left + px(74) + q_ * px(44), y + px(2), pn.left + px(74) + q_ * px(44) + px(40), y + rh - px(2) }; LPBTN(br, bt[q_], 1000 + (fld) * 10 + q_); } (void)valtxt; y += rh; }
    if (hasxy) { LPROW(L"Left / right", 0, NULL); LPROW(L"Up / down", 1, NULL); LPROW(L"Width", 2, NULL); LPROW(L"Height", 3, NULL); }
    else if (hash) { LPROW(L"Height", 3, NULL); }
    if (isnav) { RECT lr = { pn.left + px(12), y, pn.left + px(70), y + rh }; textr(dc, L"Dock", &lr, TL, p->dim); RECT a = { pn.left + px(74), y + px(2), pn.left + px(74) + px(86), y + rh - px(2) }, b = { a.right + px(4), a.top, a.right + px(4) + px(86), a.bottom }; LPBTN(a, L"Left", 2001); LPBTN(b, L"Right", 2002); y += rh; LPROW(L"Width", 0, NULL); }
    if (ispv) { RECT lr = { pn.left + px(12), y, pn.left + px(70), y + rh }; textr(dc, L"Dock", &lr, TL, p->dim); int bw3 = px(56); for (int q = 0; q < 3; q++) { RECT a = { pn.left + px(74) + q * (bw3 + px(4)), y + px(2), pn.left + px(74) + q * (bw3 + px(4)) + bw3, y + rh - px(2) }; LPBTN(a, q == 0 ? L"Right" : q == 1 ? L"Left" : L"Bottom", 2010 + q); } y += rh; LPROW(L"Size", 0, NULL); }
    if (isband) { RECT lr = { pn.left + px(12), y, pn.left + px(70), y + rh }; textr(dc, L"Order", &lr, TL, p->dim); RECT a = { pn.left + px(74), y + px(2), pn.left + px(74) + px(86), y + rh - px(2) }, b = { a.right + px(4), a.top, a.right + px(4) + px(86), a.bottom }; LPBTN(a, L"Move up", 2020); LPBTN(b, L"Move down", 2021); y += rh; }
    { int bw4 = (w - px(24) - px(12)) / 4; static const WCHAR *lb[4] = { L"Colour", L"Hide", L"Reset", L"More..." }; static const int ac[4] = { 3001, 3002, 3003, 3004 };
      for (int q = 0; q < 4; q++) { RECT a = { pn.left + px(12) + q * (bw4 + px(4)), y + px(2), pn.left + px(12) + q * (bw4 + px(4)) + bw4, y + rh - px(2) }; LPBTN(a, q == 1 && o && o->hide ? L"Show" : lb[q], ac[q]); } }
    RECT cx = { pn.right - px(28), pn.top + px(6), pn.right - px(8), pn.top + px(26) }; LPBTN(cx, L"x", 3005);
    #undef LPBTN
    #undef LPROW
}
static int lay_prop_click(int x, int y) {   /* 1 if the click was inside the panel */
    if (g_lpn.right <= g_lpn.left || !in_rect(&g_lpn, x, y)) return 0; for (int i = 0; i < g_nlpb; i++) if (in_rect(&g_lpb[i].r, x, y)) { lay_prop_act(g_lpb[i].act); break; } return 1;
}
static void lay_overlay(HDC dc, int W, int H) {
    if (!g_ed) return; const Pal *p = &S.pal; SelectObject(dc, S.font_small);
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < NLEL + 8; i++) { int idx = i < NLEL ? i : 1000 + (i - NLEL); if (idx >= 1000 && (idx - 1000 >= g_nlr || g_lrect[idx - 1000].right <= g_lrect[idx - 1000].left)) continue; if ((idx == g_ed_sel) != (pass == 1)) continue;
        RECT r = *lay_el_rect(idx); if (r.right <= r.left) continue; WCHAR id[12]; lay_el_id(idx, id); LOv *o = lay_find(id, 0); int hid = o && o->hide; COLORREF c = idx == g_ed_sel ? p->accent : (hid ? p->dim : mixc(p->accent, p->text, 0.35));
        HPEN pn = CreatePen(idx == g_ed_sel ? PS_SOLID : PS_DOT, idx == g_ed_sel ? 2 : 1, c); HGDIOBJ op = SelectObject(dc, pn), ob = SelectObject(dc, GetStockObject(NULL_BRUSH)); Rectangle(dc, r.left, r.top, r.right, r.bottom); SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pn);
        if (hid) { fill_alpha(dc, &r, p->bg, 150); } WCHAR t[60]; wfmt(t, 60, hid ? L"%ls (hidden)" : L"%ls", lay_el_label(idx)); int tw = text_w(dc, t) + px(8); if (r.right - r.left >= tw && r.bottom - r.top >= px(16) && (idx == g_ed_sel || r.bottom - r.top > px(34))) { RECT tr = { r.left + 1, r.top + 1, r.left + tw, r.top + px(15) }; fillr(dc, &tr, c); textr(dc, t, &tr, TC, contrast(c)); }
        if (idx == g_ed_sel) { RECT hd = lay_handle(idx); if (hd.right > hd.left) { fillr(dc, &hd, p->accent); framer(dc, &hd, contrast(p->accent)); } } }
    if (g_ed_op == 3 && g_ed_moved) { RECT z; int top = LY.navbar.bottom, bot = LY.status.top, hw = W / 2;
        if (g_ed_pan == 1) z = g_ed_cx > hw ? (RECT){ hw, top, W, bot } : (RECT){ 0, top, hw, bot };
        else if (g_ed_pan == 2) z = g_ed_cy > bot - (bot - top) / 4 ? (RECT){ 0, bot - (bot - top) / 3, W, bot } : g_ed_cx < hw ? (RECT){ 0, top, hw / 2, bot } : (RECT){ W - hw / 2, top, W, bot };
        else { int by = g_ed_cy; z = (RECT){ 0, by - px(16), W, by + px(16) }; }
        fill_alpha(dc, &z, p->accent, 70); framer(dc, &z, p->accent); }
    int bw = px(86), n = 9, tw = n * bw + px(16), x0 = (W - tw) / 2, y0 = LY.status.top - px(58); if (y0 < LY.navbar.bottom + px(20)) y0 = LY.navbar.bottom + px(20); RECT pn = { x0, y0, x0 + tw, y0 + px(46) }; rrect(dc, &pn, p->cap, p->accent, 8, 1);
    static const WCHAR *lab[9] = { L"Done", L"Save as...", L"Themes", L"Add button", L"Hide/Show", L"Colour", L"Nav side", L"Reset", L"Preview side" };
    for (int i = 0; i < n; i++) { RECT b = { x0 + px(8) + i * bw, y0 + px(7), x0 + px(8) + (i + 1) * bw - px(4), y0 + px(39) }; int hot = in_rect(&b, g_mx, g_my); rrect(dc, &b, i == 0 ? p->accent : (hot ? p->hover : p->btn), p->btn_border, 5, 1); textr(dc, lab[i], &b, TC, i == 0 ? contrast(p->accent) : p->text); }
    (void)H; SelectObject(dc, S.font);
    lay_prop_draw(dc, W, H);
}
static int lay_panel_hit(int x, int y, int *which) {
    int W = LY.status.right, bw = px(86), n = 9, tw = n * bw + px(16), x0 = (W - tw) / 2, y0 = LY.status.top - px(58); if (y0 < LY.navbar.bottom + px(20)) y0 = LY.navbar.bottom + px(20); RECT pn = { x0, y0, x0 + tw, y0 + px(46) };
    if (!in_rect(&pn, x, y)) return 0; *which = -1; for (int i = 0; i < n; i++) { RECT b = { x0 + px(8) + i * bw, y0 + px(7), x0 + px(8) + (i + 1) * bw - px(4), y0 + px(39) }; if (in_rect(&b, x, y)) { *which = i; break; } } return 1;
}
static void lay_prompt_name(void) {
    int W = LY.status.right; int eh = px(C.font_size) + px(8), w = px(260), x = (W - w) / 2, y = LY.status.top - px(110); S.rename_item = -2; SetWindowTextW(S.e_rename, C.layout_name[0] ? C.layout_name : L"My layout"); MoveWindow(S.e_rename, x, y, w, eh, TRUE); ShowWindow(S.e_rename, SW_SHOW); SetFocus(S.e_rename); SendMessageW(S.e_rename, EM_SETSEL, 0, -1); toast(L"Type a name for this layout theme, press Enter");
}
static void lay_add_button(int folder) {
    int slot = -1; for (int k = 0; k < 8; k++) { WCHAR id[4]; wfmt(id, 4, L"L%d", k); if (!lay_find(id, 0)) { slot = k; break; } } if (slot < 0) { toast(L"Up to 8 extra buttons"); return; }
    WCHAR f[MAX_PATH] = L""; if (folder) { BROWSEINFOW bi; memset(&bi, 0, sizeof bi); bi.hwndOwner = S.hwnd; bi.lpszTitle = L"Choose a folder for the new button"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE; LPITEMIDLIST pl = SHBrowseForFolderW(&bi); if (!pl) return; BOOL ok = SHGetPathFromIDListW(pl, f); CoTaskMemFree(pl); if (!ok) return; }
    else { OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Programs and files\0*.exe;*.bat;*.cmd;*.lnk\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; if (!fm_getopen(&o)) return; }
    WCHAR id[4]; wfmt(id, 4, L"L%d", slot); LOv *o = lay_find(id, 1); if (!o) return; scpy(o->path, MAX_PATH, f); WCHAR lb[40]; scpy(lb, 40, base_name(f)); WCHAR *e = PathFindExtensionW(lb); if (*e && !folder) *e = 0; for (WCHAR *c = lb; *c; c++) if (*c == '?' || *c == '*') *c = ' '; scpy(o->label, 24, lb); lay_commit(); g_ed_sel = 1000 + slot;
}
static void lay_menu_for(int idx, int x, int y) {
    if (idx < 0) return; g_ed_sel = idx; redraw(); WCHAR id[12]; lay_el_id(idx, id); LOv *o = lay_find(id, 0); PMenu *m = pm_new(); pm_head(m, lay_el_label(idx));
    pm_add(m, 1, o && o->hide ? L"Show this element" : L"Hide this element", 0, 1); PMenu *c = pm_sub(m, L"Colour"); for (int k = 0; k < 12; k++) pm_swatch(c, 10 + k, FOLDER_PAL_NAMES[k], RGB((FOLDER_PALETTE[k] >> 16) & 255, (FOLDER_PALETTE[k] >> 8) & 255, FOLDER_PALETTE[k] & 255), 0); pm_sep(c); pm_add(c, 30, L"Theme colour (default)", 0, 1);
    pm_add(m, 2, L"Reset position and size", 0, 1); if (idx >= 1000) pm_add(m, 3, L"Delete this button", 0, 1);
    POINT pt = { x, y }; ClientToScreen(S.hwnd, &pt); int r = pm_track(m, pt.x, pt.y); pm_free(m); if (!r) return; o = lay_find(id, 1); if (!o) return;
    if (r == 1) o->hide = !o->hide; else if (r == 2) { o->dx = o->dy = o->dw = o->dh = 0; } else if (r == 3) { int k = (int)(o - g_ov); for (int i = k; i < g_nov - 1; i++) g_ov[i] = g_ov[i + 1]; g_nov--; g_ed_sel = -1; } else if (r >= 10 && r < 22) { u32 c2 = FOLDER_PALETTE[r - 10]; o->col = 0x01000000 | RGB((c2 >> 16) & 255, (c2 >> 8) & 255, c2 & 255); } else if (r == 30) o->col = 0;
    lay_commit();
}
static void lay_context(int x, int y) { int kind; lay_menu_for(lay_el_at(x, y, &kind), x, y); }
static void lay_themes_menu(int x, int y) {
    PMenu *m = pm_new(); if (!C.layouts.n) pm_head(m, L"No saved layout themes yet"); for (int i = 0; i < C.layouts.n && i < 40; i++) { const WCHAR *bar = wcschr(C.layouts.v[i], '|'); WCHAR nm[48]; int l = bar ? (int)(bar - C.layouts.v[i]) : 0; if (l > 46) l = 46; memcpy(nm, C.layouts.v[i], l * sizeof(WCHAR)); nm[l] = 0; pm_add(m, CMD_LAYOUT_LOAD0 + i, nm, wieq(nm, C.layout_name), 1); }
    if (C.layouts.n) { pm_sep(m); PMenu *d = pm_sub(m, L"Delete theme"); for (int i = 0; i < C.layouts.n && i < 40; i++) { const WCHAR *bar = wcschr(C.layouts.v[i], '|'); WCHAR nm[48]; int l = bar ? (int)(bar - C.layouts.v[i]) : 0; if (l > 46) l = 46; memcpy(nm, C.layouts.v[i], l * sizeof(WCHAR)); nm[l] = 0; pm_add(d, CMD_LAYOUT_DEL0 + i, nm, 0, 1); } }
    POINT pt = { x, y }; ClientToScreen(S.hwnd, &pt); int r = pm_track(m, pt.x, pt.y); pm_free(m);
    if (r >= CMD_LAYOUT_LOAD0 && r < CMD_LAYOUT_LOAD0 + 40) { int i = r - CMD_LAYOUT_LOAD0; if (i < C.layouts.n) { const WCHAR *bar = wcschr(C.layouts.v[i], '|'); if (bar) { lay_parse(bar + 1); WCHAR nm[40]; int l = (int)(bar - C.layouts.v[i]); if (l > 38) l = 38; memcpy(nm, C.layouts.v[i], l * sizeof(WCHAR)); nm[l] = 0; scpy(C.layout_name, 32, nm); lay_commit(); } } }
    else if (r >= CMD_LAYOUT_DEL0 && r < CMD_LAYOUT_DEL0 + 40) { int i = r - CMD_LAYOUT_DEL0; if (i < C.layouts.n) { sl_del(&C.layouts, i); cfg_save(); } }
}
static void lay_down(int x, int y) {
    if (lay_prop_click(x, y)) { redraw(); return; }
    int w; if (lay_panel_hit(x, y, &w)) { if (w == 0) lay_set_ed(0); else if (w == 1) lay_prompt_name(); else if (w == 2) lay_themes_menu(x, y - px(10));
        else if (w == 3) { PMenu *m = pm_new(); pm_add(m, 1, L"Program or file...", 0, 1); pm_add(m, 2, L"Folder...", 0, 1); POINT pt = { x, y }; ClientToScreen(S.hwnd, &pt); int r = pm_track(m, pt.x, pt.y - px(50)); pm_free(m); if (r == 1) lay_add_button(0); else if (r == 2) lay_add_button(1); }
        else if (w == 4 && g_ed_sel >= 0) { WCHAR id[12]; lay_el_id(g_ed_sel, id); LOv *o = lay_find(id, 1); if (o) { o->hide = !o->hide; lay_commit(); } } else if (w == 4) toast(L"Click an element first");
        else if (w == 5 && g_ed_sel >= 0) lay_menu_for(g_ed_sel, x, y - px(10)); else if (w == 5) toast(L"Click an element first");
        else if (w == 6) { C.nav_right = !C.nav_right; lay_commit(); } else if (w == 8) { C.pv_dock = (C.pv_dock + 1) % 3; C.show_preview = 1; lay_commit(); } else if (w == 7) { if (fm_msgbox(L"Reset the whole layout to the look's default?", L"Layout editor", MB_YESNO | MB_ICONQUESTION) == IDYES) lay_reset(); } return; }
    if (g_ed_sel >= 0) { RECT hd = lay_handle(g_ed_sel); if (hd.right > hd.left && in_rect(&hd, x, y)) { WCHAR id[12]; lay_el_id(g_ed_sel, id); LOv *o = lay_find(id, 1); if (o) { g_ed_op = 2; g_ed_x = x; g_ed_y = y; g_ed_b[0] = o->dx; g_ed_b[1] = o->dy; g_ed_b[2] = o->dw; g_ed_b[3] = o->dh; return; } } }
    int kind; int idx = lay_el_at(x, y, &kind); g_ed_sel = idx;
    if (idx >= 0 && idx < 1000 && LEL[idx].kind != 0) { const WCHAR *id = LEL[idx].id; g_ed_pan = !wcscmp(id, L"nav") ? 1 : !wcscmp(id, L"preview") ? 2 : !wcscmp(id, L"navbar") ? 3 : !wcscmp(id, L"strip") ? 4 : !wcscmp(id, L"tabs") ? 5 : 0; if (g_ed_pan) { g_ed_op = 3; g_ed_x = g_ed_cx = x; g_ed_y = g_ed_cy = y; g_ed_moved = 0; redraw(); return; } }
    if (idx >= 0 && (idx >= 1000 || LEL[idx].kind == 0)) { WCHAR id[12]; lay_el_id(idx, id); LOv *o = lay_find(id, 1); if (o) { g_ed_op = 1; g_ed_x = x; g_ed_y = y; g_ed_b[0] = o->dx; g_ed_b[1] = o->dy; g_ed_b[2] = o->dw; g_ed_b[3] = o->dh; } } redraw();
}
static void lay_move(int x, int y) {
    if (g_ed_op == 3) { g_ed_cx = x; g_ed_cy = y; if (abs(x - g_ed_x) > px(10) || abs(y - g_ed_y) > px(10)) g_ed_moved = 1; redraw(); return; }
    if (!g_ed_op || g_ed_sel < 0) return; WCHAR id[12]; lay_el_id(g_ed_sel, id); LOv *o = lay_find(id, 1); if (!o) return; int ddx = (int)((x - g_ed_x) / C.scale), ddy = (int)((y - g_ed_y) / C.scale); int k = g_ed_sel >= 1000 ? 0 : LEL[g_ed_sel].kind;
    if (g_ed_op == 1) { o->dx = g_ed_b[0] + ddx; o->dy = g_ed_b[1] + ddy; }
    else { if (k == 0) { o->dw = g_ed_b[2] + ddx; o->dh = g_ed_b[3] + ddy; if (o->dw < -60) o->dw = -60; } else if (k == 2) { o->dh = g_ed_b[3] + ddy; if (o->dh < -40) o->dh = -40; if (o->dh > 160) o->dh = 160; } else if (k == 3) { o->dw = g_ed_b[2] + (C.nav_right ? -ddx : ddx); if (o->dw < -80) o->dw = -80; if (o->dw > 400) o->dw = 400; } }
    place_edits(); redraw();
}
static int lay_band_y(char c) { const RECT *r = c == 'S' ? &LY.strip : c == 'N' ? &LY.navbar : &LY.tabs; return r->bottom > r->top ? (r->top + r->bottom) / 2 : -1; }
static void lay_drop(void) {   /* a panel or band was dragged: dock it / move it to the dropped position and let everything else re-flow */
    int W = LY.status.right, x = g_ed_cx, y = g_ed_cy;
    if (g_ed_pan == 1) { int nr = x > W / 2; if (nr != C.nav_right) C.nav_right = nr; }
    else if (g_ed_pan == 2) { int top = LY.navbar.bottom, bot = LY.status.top; if (y > bot - (bot - top) / 4) C.pv_dock = 2; else C.pv_dock = x < W / 2 ? 1 : 0; if (!C.show_preview) C.show_preview = 1; }
    else if (g_ed_pan >= 3) { char me = g_ed_pan == 3 ? 'N' : g_ed_pan == 4 ? 'S' : 'T'; WCHAR cur[8]; scpy(cur, 8, lstrlenW(C.band_ord) == 3 ? C.band_ord : L"SNT"); WCHAR rest[4]; int nr = 0; for (int k = 0; k < 3; k++) if (cur[k] != me) rest[nr++] = cur[k];
        int before = 0, lastpos = -1; for (int k = 0; k < nr; k++) { int cy = lay_band_y((char)rest[k]); if (cy >= 0 && cy < y) { before++; lastpos = k; } } int pos = lastpos + 1;   /* right after the last present band that is above the drop point */
        WCHAR no[8]; int o = 0; for (int k = 0; k <= nr; k++) { if (k == pos) no[o++] = me; if (k < nr) no[o++] = rest[k]; } no[o] = 0; (void)before; if (o == 3) scpy(C.band_ord, 8, no); }
    g_ed_pan = 0; }
static void lay_up(void) { if (g_ed_op == 3) { g_ed_op = 0; if (g_ed_moved) lay_drop(); g_ed_pan = 0; g_ed_moved = 0; lay_commit(); return; } if (g_ed_op) { g_ed_op = 0; lay_commit(); } }
/* ---- Layout editor WINDOW: elements, icons (any image), auto-adjust / auto-adapt, themes ---- */
static struct { int sel; int act; int isel, rbt, rbsel; } g_lw;
typedef struct { WCHAR key[12]; WCHAR label[64]; } LwIcon;
static LwIcon g_lwi[240]; static int g_nlwi;
static void lw_icon_add(const WCHAR *key, const WCHAR *label) { if (g_nlwi >= 240) return; for (int j = 0; j < g_nlwi; j++) if (!wcscmp(g_lwi[j].key, key)) return; scpy(g_lwi[g_nlwi].key, 12, key); scpy(g_lwi[g_nlwi].label, 64, label); g_nlwi++; }
static void lw_collect_icons(void) {
    static const WCHAR *tbn[13] = { L"Toolbar: Back", L"Toolbar: Forward", L"Toolbar: Up", L"Toolbar: Refresh", L"Toolbar: Menu", L"Toolbar: Search", L"Toolbar: New tab (+)", L"Toolbar: Details view", L"Toolbar: Icons view", L"Toolbar: Tiles view", L"Toolbar: CMD", L"Toolbar: Settings", L"Toolbar: Theme / look" };
    static const WCHAR *nvn[9] = { L"Navigation: Starred / Quick access", L"Navigation: Recent", L"Navigation: Favorites / Bookmarks", L"Navigation: This PC / Devices", L"Navigation: Drive", L"Navigation: Recycle Bin", L"Navigation: Computer (apps)", L"Navigation: Games / Winlator", L"Navigation: Folder in the tree" };
    static const WCHAR *cpn[3] = { L"Window: Minimise", L"Window: Maximise / Restore", L"Window: Close" };
    WCHAR key[12]; g_nlwi = 0;
    for (int k = 0; k < 13; k++) { wfmt(key, 12, L"tb%d", k); lw_icon_add(key, tbn[k]); }
    for (int k = 0; k < 8; k++) { wfmt(key, 12, L"nv%d", k + 1); lw_icon_add(key, nvn[k]); } lw_icon_add(L"nvf", nvn[8]);
    for (int k = 0; k < 3; k++) { wfmt(key, 12, L"cp%d", k); lw_icon_add(key, cpn[k]); }
    rb_pool_build(); for (int i = 0; i < g_nrbpool; i++) { wfmt(key, 12, L"%d", g_rbpool[i].id & 0x3FFF); WCHAR l[64]; wfmt(l, 64, L"Ribbon / strip: %ls", g_rbpool[i].label); lw_icon_add(key, l); }
    for (int id = 1; id <= 23; id++) { const WCHAR *tp = pv_btn_tip(id); if (tp && tp[0]) { wfmt(key, 12, L"pb%d", id); WCHAR l[64]; wfmt(l, 64, L"Preview panel: %ls", tp); lw_icon_add(key, l); } }
}
static int pick_color(COLORREF *c) {
    static COLORREF cust[16]; CHOOSECOLORW cc; memset(&cc, 0, sizeof cc); cc.lStructSize = sizeof cc; cc.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; cc.rgbResult = *c; cc.lpCustColors = cust; cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!ChooseColorW(&cc)) return 0; *c = cc.rgbResult; return 1;
}
static void tint_set(const WCHAR *key, COLORREF c) { WCHAR hex[12]; wfmt(hex, 12, L"%06X", ((unsigned)GetRValue(c) << 16) | ((unsigned)GetGValue(c) << 8) | (unsigned)GetBValue(c)); set_map(&C.btn_tints, key, hex); }
/* ---- a list of every command, to pick one ---- */
static void pc_build(Dlg *d) { rb_pool_build(); dlg_head(d, L"Choose a command"); dlg_note(d, L"Click a command to use it."); for (int i = 0; i < g_nrbpool; i++) dlg_item(d, 1000 + i, g_rbpool[i].label, L"", 0); }
static int pc_act(Dlg *d, Row *r, int id) { (void)d; if (!r) return id; return id >= 1000 ? id : 0; }
static int pick_command(const WCHAR *title) {
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, title); d.w = px(520); d.h = px(600); d.build = pc_build; d.act = pc_act; dlg_foot(&d, 91, L"Cancel", 0); int rc = dlg_run(&d);
    return (rc >= 1000 && rc - 1000 < g_nrbpool) ? g_rbpool[rc - 1000].id : 0;
}
static void lay_add_cmd_button(int cmd) {
    int slot = -1; for (int k = 0; k < 8; k++) { WCHAR id[4]; wfmt(id, 4, L"L%d", k); if (!lay_find(id, 0)) { slot = k; break; } } if (slot < 0) { toast(L"Up to 8 extra buttons"); return; }
    WCHAR id[4]; wfmt(id, 4, L"L%d", slot); LOv *o = lay_find(id, 1); if (!o) return; wfmt(o->path, MAX_PATH, L"cmd:%d", cmd); scpy(o->label, 24, rb_label_of(cmd)); o->dw = 56; lay_commit(); g_ed_sel = 1000 + slot;
}
static void lw_commit_now(void) { lay_commit(); }
static void lw_build(Dlg *d) {
    if (d->tab == 0) {
        dlg_head(d, L"Elements - click one, then set its position and size"); dlg_note(d, L"Offsets are relative to the look's default position. Toolbar buttons, bars and panels can be moved or resized; panels resize only.");
        for (int i = 0; i < NLEL; i++) { LOv *o = lay_find(LEL[i].id, 0); WCHAR sub[100]; if (o && (o->dx || o->dy || o->dw || o->dh || o->hide)) wfmt(sub, 100, L"%ls  x%+d  y%+d  w%+d  h%+d", o->hide ? L"HIDDEN" : L"moved", o->dx, o->dy, o->dw, o->dh); else scpy(sub, 100, L"default"); dlg_item(d, 100 + i, LEL[i].label, sub, g_lw.sel == i); }
        for (int k = 0; k < 8; k++) { WCHAR id[4]; wfmt(id, 4, L"L%d", k); LOv *o = lay_find(id, 0); if (!o) continue; dlg_item(d, 140 + k, o->label[0] ? o->label : L"Button", o->path, g_lw.sel == 1000 + k); }
        if (g_lw.sel >= 0) { WCHAR id[12]; lay_el_id(g_lw.sel, id); LOv *o = lay_find(id, 1); if (o) { int kind = g_lw.sel >= 1000 ? 0 : LEL[g_lw.sel].kind; WCHAR h[80]; wfmt(h, 80, L"Selected: %ls", lay_el_label(g_lw.sel)); dlg_head(d, h);
            if (kind == 0 || g_lw.sel >= 1000) { dlg_spin(d, 160, L"Move right (+) / left (-)", &o->dx, -600, 600, 4, L"px"); dlg_spin(d, 161, L"Move down (+) / up (-)", &o->dy, -300, 300, 2, L"px"); }
            if (kind == 0 || g_lw.sel >= 1000) dlg_spin(d, 162, L"Wider (+) / narrower (-)", &o->dw, -200, 600, 4, L"px"); if (kind == 0 || g_lw.sel >= 1000 || kind == 2) dlg_spin(d, 163, L"Taller (+) / shorter (-)", &o->dh, -40, 200, 2, L"px"); if (kind == 3 || kind == 5) dlg_spin(d, 162, L"Wider (+) / narrower (-)", &o->dw, -200, 400, 4, L"px");
            dlg_check(d, 164, L"Hide this element", &o->hide); dlg_btn(d, 165, L"Reset this element"); if (g_lw.sel >= 1000) dlg_btn(d, 166, L"Delete this button"); } }
        dlg_head(d, L"New launcher button"); dlg_btn(d, 170, L"Add a button that opens a program or file..."); dlg_btn(d, 171, L"Add a button that opens a folder...");
    } else if (d->tab == 1) {
        dlg_head(d, L"Icons - change any button's icon with an image, and recolour each button separately"); dlg_note(d, L"Click a button in the list below, then choose an image (any colours: png, jpg, bmp, gif, webp, ico or an exe) and / or a colour. A colour repaints the whole icon (its shape stays). Works for the toolbar, command strip, ribbon, navigation pane, window buttons, preview buttons and menus.");
        lw_collect_icons();
        if (g_lw.isel >= 0 && g_lw.isel < g_nlwi) { WCHAR h[100]; wfmt(h, 100, L"Selected: %ls", g_lwi[g_lw.isel].label); dlg_head(d, h); dlg_btn(d, 291, L"Choose an image for this button..."); dlg_btn(d, 292, L"Recolour this button..."); dlg_btn(d, 293, L"Remove the recolour"); dlg_btn(d, 294, L"Back to the built-in icon"); }
        dlg_head(d, L"All buttons (click to select)");
        for (int i = 0; i < g_nlwi; i++) { const WCHAR *f = btn_icon_key(g_lwi[i].key); COLORREF tc = 0; int ht = btn_tint_get(g_lwi[i].key, &tc); WCHAR sub[360]; wfmt(sub, 360, L"%ls", f ? f : L"built-in icon"); if (ht) { WCHAR cc[24]; wfmt(cc, 24, L"    colour #%02X%02X%02X", GetRValue(tc), GetGValue(tc), GetBValue(tc)); scat(sub, 360, cc); } dlg_item(d, 200 + i, g_lwi[i].label, sub, g_lw.isel == i); }
        dlg_btn(d, 295, L"Recolour ALL buttons with one colour..."); dlg_btn(d, 290, L"Reset all icons and colours to the built-in ones");
    } else if (d->tab == 3) {
        dlg_head(d, L"Command strip / ribbon - rearrange, add or remove buttons"); dlg_note(d, L"The command strip under the ribbon shows the buttons of the open ribbon tab. Pick a tab, click a button, then move or remove it. Add any command with the button below. (With many buttons, scroll the strip with the mouse wheel.)");
        dlg_choice(d, 400, L"Ribbon tab", &g_lw.rbt, RIB_TABS, 10);
        { RBI it[RB_MAX]; int n = rb_items(g_lw.rbt, it); if (g_lw.rbsel >= n) g_lw.rbsel = -1;
          for (int i = 0; i < n; i++) { WCHAR sub[24]; wfmt(sub, 24, L"position %d", i + 1); dlg_item(d, 410 + i, it[i].label, sub, g_lw.rbsel == i); }
          if (g_lw.rbsel >= 0) { WCHAR h[100]; wfmt(h, 100, L"Selected: %ls", it[g_lw.rbsel].label); dlg_head(d, h); dlg_btn(d, 450, L"Move left"); dlg_btn(d, 451, L"Move right"); dlg_btn(d, 452, L"Move to the start"); dlg_btn(d, 453, L"Move to the end"); dlg_btn(d, 454, L"Remove this button from the tab"); } }
        dlg_btn(d, 455, L"Add a button (any command) to this tab..."); dlg_btn(d, 456, L"Reset this tab to its default buttons");
        dlg_head(d, L"Free feature buttons - any feature, anywhere"); dlg_note(d, L"A feature button sits in the toolbar area and can be dragged anywhere (Elements tab, or 'Edit on the screen'). Up to 8 extra buttons (programs, folders and features together).");
        dlg_btn(d, 460, L"Add a feature button...");
    } else {
        dlg_head(d, L"Auto layout"); dlg_btn(d, 300, L"Auto-adjust now - re-flow every button, bar and panel to the default positions and sizes (keeps hidden / colours)");
        dlg_check(d, 301, L"Auto-adapt - keep buttons and panels inside the window when its size or the zoom changes", &C.autoadapt); dlg_check(d, 302, L"Navigation pane on the right side", &C.nav_right);
        { static const WCHAR *pvn[3] = { L"right", L"left", L"bottom" }; WCHAR b[160]; wfmt(b, 160, L"Preview panel side: %ls  (click to change: right / left / bottom)", pvn[C.pv_dock < 0 || C.pv_dock > 2 ? 0 : C.pv_dock]); dlg_btn(d, 304, b);
          WCHAR nm[96] = L""; const WCHAR *bo = lstrlenW(C.band_ord) == 3 ? C.band_ord : L"SNT"; for (int k = 0; k < 3; k++) { lstrcatW(nm, bo[k] == 'S' ? L"Command strip" : bo[k] == 'N' ? L"Toolbar" : L"Tab bar"); if (k < 2) lstrcatW(nm, L"  >  "); } wfmt(b, 160, L"Top-to-bottom order: %ls  (click to change)", nm); dlg_btn(d, 305, b); }
        dlg_head(d, L"Edit on the screen"); dlg_btn(d, 303, L"Close this window and drag elements directly on the screen...");
        dlg_head(d, L"Layout themes"); dlg_btn(d, 310, L"Save the current layout as a theme..."); for (int i = 0; i < C.layouts.n && i < 40; i++) { const WCHAR *bar = wcschr(C.layouts.v[i], '|'); WCHAR nm[48]; int l = bar ? (int)(bar - C.layouts.v[i]) : 0; if (l > 46) l = 46; memcpy(nm, C.layouts.v[i], l * sizeof(WCHAR)); nm[l] = 0; dlg_item(d, 320 + i, nm, L"Click to load", wieq(nm, C.layout_name)); }
        dlg_btn(d, 399, L"Reset the whole layout");
    }
}
static int lw_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id;
    if (id >= 100 && id < 100 + NLEL) g_lw.sel = id - 100; else if (id >= 140 && id < 148) g_lw.sel = 1000 + id - 140;
    else if (id >= 160 && id <= 164) { lw_commit_now(); return 0; }
    else if (id == 165 || id == 166) { if (g_lw.sel >= 0) { WCHAR ids[12]; lay_el_id(g_lw.sel, ids); LOv *o = lay_find(ids, 1); if (o) { if (id == 166 && g_lw.sel >= 1000) { int k = (int)(o - g_ov); for (int i = k; i < g_nov - 1; i++) g_ov[i] = g_ov[i + 1]; g_nov--; g_lw.sel = -1; } else { o->dx = o->dy = o->dw = o->dh = 0; o->hide = 0; o->col = 0; } lw_commit_now(); } } }
    else if (id == 170) { lay_add_button(0); lw_commit_now(); } else if (id == 171) { lay_add_button(1); lw_commit_now(); }
    else if (id >= 200 && id < 200 + g_nlwi) { g_lw.isel = id - 200; }
    else if (id >= 291 && id <= 294) { if (g_lw.isel < 0 || g_lw.isel >= g_nlwi) return 0; const WCHAR *key = g_lwi[g_lw.isel].key;
        if (id == 291) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Images and icons\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp;*.ico;*.tif;*.tiff;*.jfif;*.exe;*.dll\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH;
            if (fm_getopen_icon(&o)) { set_map(&C.btn_icons, key, f); cicons_flush(); } }
        else if (id == 292) { COLORREF c = S.pal.accent; btn_tint_get(key, &c); if (pick_color(&c)) tint_set(key, c); }
        else if (id == 293) set_map(&C.btn_tints, key, NULL); else set_map(&C.btn_icons, key, NULL);
        cfg_save(); redraw(); }
    else if (id == 295) { COLORREF c = S.pal.accent; if (pick_color(&c)) { lw_collect_icons(); for (int i = 0; i < g_nlwi; i++) tint_set(g_lwi[i].key, c); cfg_save(); redraw(); } }
    else if (id == 290) { sl_clear(&C.btn_icons); sl_clear(&C.btn_tints); cicons_flush(); g_lw.isel = -1; cfg_save(); redraw(); }
    else if (id == 400) { g_lw.rbsel = -1; }
    else if (id >= 410 && id < 410 + RB_MAX) { g_lw.rbsel = id - 410; }
    else if (id >= 450 && id <= 454) { RBI it[RB_MAX]; int n = rb_items(g_lw.rbt, it), k = g_lw.rbsel; if (k >= 0 && k < n) { RBI t = it[k];
            if (id == 450 && k > 0) { it[k] = it[k - 1]; it[k - 1] = t; g_lw.rbsel = k - 1; } else if (id == 451 && k < n - 1) { it[k] = it[k + 1]; it[k + 1] = t; g_lw.rbsel = k + 1; }
            else if (id == 452 && k > 0) { for (int i = k; i > 0; i--) it[i] = it[i - 1]; it[0] = t; g_lw.rbsel = 0; } else if (id == 453 && k < n - 1) { for (int i = k; i < n - 1; i++) it[i] = it[i + 1]; it[n - 1] = t; g_lw.rbsel = n - 1; }
            else if (id == 454) { for (int i = k; i < n - 1; i++) it[i] = it[i + 1]; n--; g_lw.rbsel = -1; }
            rb_cust_set(g_lw.rbt, it, n); cfg_save(); redraw(); } }
    else if (id == 455) { int c = pick_command(L"Add a button to this tab"); if (c) { RBI it[RB_MAX]; int n = rb_items(g_lw.rbt, it); int dup = 0; for (int i = 0; i < n; i++) if (it[i].id == c) dup = 1; if (dup) toast(L"That button is already on this tab"); else if (n < RB_MAX - 1) { it[n].id = c; it[n].label = rb_label_of(c); n++; rb_cust_set(g_lw.rbt, it, n); g_lw.rbsel = n - 1; cfg_save(); redraw(); } } }
    else if (id == 456) { WCHAR k[8]; wfmt(k, 8, L"%d", g_lw.rbt); set_map(&C.rb_cust, k, NULL); g_lw.rbsel = -1; cfg_save(); redraw(); }
    else if (id == 460) { int c = pick_command(L"Add a feature button"); if (c) { lay_add_cmd_button(c); lw_commit_now(); } }
    else if (id == 300) { for (int i = 0; i < g_nov; i++) { g_ov[i].dx = g_ov[i].dy = g_ov[i].dw = g_ov[i].dh = 0; } lw_commit_now(); toast(L"Layout auto-adjusted"); }
    else if (id == 301 || id == 302) { lw_commit_now(); }
    else if (id == 304) { C.pv_dock = (C.pv_dock + 1) % 3; C.show_preview = 1; lw_commit_now(); }
    else if (id == 305) { static const WCHAR *po[6] = { L"SNT", L"NST", L"TSN", L"TNS", L"STN", L"NTS" }; int k = 0; for (int i = 0; i < 6; i++) if (!wcscmp(C.band_ord, po[i])) k = i; scpy(C.band_ord, 8, po[(k + 1) % 6]); lw_commit_now(); } else if (id == 303) return 90;
    else if (id == 310) { WCHAR n[40]; scpy(n, 40, C.layout_name[0] ? C.layout_name : L"My layout"); if (fm_input(L"Save layout theme", L"Name of the layout theme:", n, 40) && n[0]) lay_save_named(n); }
    else if (id >= 320 && id < 360) { int i = id - 320; if (i < C.layouts.n) { const WCHAR *bar = wcschr(C.layouts.v[i], '|'); if (bar) { lay_parse(bar + 1); int l = (int)(bar - C.layouts.v[i]); if (l > 30) l = 30; memcpy(C.layout_name, C.layouts.v[i], l * sizeof(WCHAR)); C.layout_name[l] = 0; lw_commit_now(); } } }
    else if (id == 399) { if (fm_msgbox(L"Reset the whole layout to the look's default?", L"Layout editor", MB_YESNO | MB_ICONQUESTION) == IDYES) { lay_reset(); g_lw.sel = -1; } }
    return 0;
}
static int g_lw_tab0;
static void layout_window(void) {
    return;   /* EXPLORER_EDITION: layout / icon / theme editor window removed */
    memset(&g_lw, 0, sizeof g_lw); g_lw.sel = -1; g_lw.isel = -1; g_lw.rbsel = -1; g_lw.rbt = C.ribbon_tab; Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Layout editor"); d.w = px(780); d.h = px(660); d.build = lw_build; d.act = lw_act; d.ntab = 4; d.tab = g_lw_tab0; g_lw_tab0 = 0; scpy(d.tabs[0], 40, L"Elements"); scpy(d.tabs[1], 40, L"Icons"); scpy(d.tabs[2], 40, L"Auto layout & themes"); scpy(d.tabs[3], 40, L"Ribbon & buttons");
    dlg_foot(&d, 91, L"Done", 1); int rc = dlg_run(&d); lay_commit(); if (rc == 90) lay_set_ed(1);
}

/* ========================================================================== */
/* FREE LAYOUT EDITOR: a window with a live, scaled copy of the app in the    */
/* current theme. Every element can be dragged anywhere, resized to any size  */
/* and overlap other elements; the real window follows at once.               */
/* ========================================================================== */
typedef struct { const WCHAR *id, *label; int off, grp, par; } FEl;   /* grp = stacking group (0 menu tabs + strip, 1 toolbar, 2 tabs, 3 nav, 4 list, 5 preview, 6 status); par = container */
static const FEl FE[] = {
    { L"ribtabs", L"Menu tabs", LO(ribtabs), 0, -1 }, { L"strip", L"Command strip", LO(strip), 0, -1 },
    { L"navbar", L"Toolbar", LO(navbar), 1, -1 }, { L"back", L"Back button", LO(back), 1, 2 }, { L"fwd", L"Forward button", LO(fwd), 1, 2 }, { L"up", L"Up button", LO(up), 1, 2 }, { L"refresh", L"Refresh button", LO(refresh), 1, 2 },
    { L"menu", L"Menu button", LO(menu), 1, 2 }, { L"setb", L"Settings button", LO(setb), 1, 2 }, { L"cmdb", L"CMD button", LO(cmdb), 1, 2 }, { L"osb", L"OS theme button", LO(osb), 1, 2 }, { L"addr", L"Address bar", LO(addr), 1, 2 }, { L"search", L"Search box", LO(search), 1, 2 },
    { L"tabs", L"Folder tabs", LO(tabs), 2, -1 }, { L"nav", L"Navigation pane", LO(nav), 3, -1 }, { L"content", L"File list", LO(content), 4, -1 }, { L"preview", L"Preview panel", LO(preview), 5, -1 }, { L"status", L"Status bar", LO(status), 6, -1 } };
#define NFE ((int)(sizeof FE / sizeof FE[0]))
enum { FE_NAVBAR = 2, FE_SEARCH = 12, FE_CONTENT = 15, FE_PREVIEW = 16 };

static void fr_save(void) {
    sl_clear(&C.free_rects); WCHAR e[64];
    for (int i = 0; i < g_nfr; i++) { wfmt(e, 64, L"%ls|%d|%d|%d|%d", g_fr[i].id, g_fr[i].x, g_fr[i].y, g_fr[i].w, g_fr[i].h); sl_add(&C.free_rects, e); }
    if (strcmp(g_frz, "0123456")) { WCHAR z[16] = L"@z|"; int n = 3; for (int k = 0; k < 7; k++) z[n++] = (WCHAR)g_frz[k]; z[n] = 0; sl_add(&C.free_rects, z); }
    cfg_save();
}
static void fr_load(void) {
    g_nfr = 0; strcpy(g_frz, "0123456");
    for (int i = 0; i < C.free_rects.n; i++) {
        WCHAR b[96]; scpy(b, 96, C.free_rects.v[i]); WCHAR *f[5]; int n = 0; f[n++] = b; for (WCHAR *q = b; *q && n < 5; q++) if (*q == '|') { *q = 0; f[n++] = q + 1; }
        if (!wcscmp(b, L"@z")) { if (n >= 2 && lstrlenW(f[1]) == 7) { int ok = 1, seen[7] = { 0 }; for (int k = 0; k < 7; k++) { int d = f[1][k] - '0'; if (d < 0 || d > 6 || seen[d]++) ok = 0; } if (ok) for (int k = 0; k < 7; k++) g_frz[k] = (char)f[1][k]; } continue; }
        if (n < 5 || g_nfr >= 24) continue; int known = 0; for (int k = 0; k < NFE; k++) if (!wcscmp(FE[k].id, b)) known = 1; if (!known) continue;
        FR *r = &g_fr[g_nfr++]; scpy(r->id, 12, b); r->x = _wtoi(f[1]); r->y = _wtoi(f[2]); r->w = _wtoi(f[3]); r->h = _wtoi(f[4]); if (r->w < 20) r->w = 20; if (r->h < 20) r->h = 20;
    }
}
static const char *fr_zorder(void) { return g_frz; }
static void fr_apply(Lay *L, int W, int H) {   /* called by do_layout: moves/resizes the elements that have a free rectangle */
    if (!g_nfr || W < 10 || H < 10) return; int ovc = 0, ovp = 0;
    for (int i = 0; i < NFE; i++) {
        FR *f = fr_find(FE[i].id); if (!f) continue; RECT *r = (RECT *)((char *)L + FE[i].off); if (r->right <= r->left || r->bottom <= r->top) continue;   /* absent elements (no preview, one tab, ...) stay absent */
        RECT nr = { (int)((long long)f->x * W / FPM), (int)((long long)f->y * H / FPM), (int)((long long)(f->x + f->w) * W / FPM), (int)((long long)(f->y + f->h) * H / FPM) };
        if (nr.right < nr.left + px(16)) nr.right = nr.left + px(16); if (nr.bottom < nr.top + px(12)) nr.bottom = nr.top + px(12);
        int dx = nr.left - r->left, dy = nr.top - r->top;
        if (i == 0) { for (int k = 0; k < 10; k++) OffsetRect(&L->ribtab[k], dx, dy); OffsetRect(&L->ribcol, dx, dy); }   /* what sits inside a moved container moves with it */
        if (i == FE_NAVBAR) { RECT *k2[] = { &L->back, &L->fwd, &L->up, &L->refresh, &L->menu, &L->setb, &L->cmdb, &L->osb, &L->addr, &L->search, &L->sub, &L->sdrop }; for (int k = 0; k < 12; k++) OffsetRect(k2[k], dx, dy); }
        *r = nr; if (i == FE_CONTENT) ovc = 1; if (i == FE_PREVIEW) ovp = 1;
    }
    if (fr_find(L"search") && L->search.right > L->search.left) { int fh = L->search.bottom - L->search.top; L->sdrop = (RECT){ L->search.right - fh * 7 / 10 - px(2), L->search.top, L->search.right - px(2), L->search.bottom }; int subw = tw_(L"Sub", S.font_small) + px(26); L->sub = (RECT){ L->sdrop.left - subw, L->search.top, L->sdrop.left, L->search.bottom }; }
    if (ovc) { const Style *st = cur_style(); int det = view_mode() == 0, sbw = px(st->sb_w); if (sbw < px(10)) sbw = px(10); int hh = det ? px(st->hdr_h) : 0; RECT c = L->content;
        L->hdr = (RECT){ c.left, c.top, c.right, c.top + hh }; L->body = (RECT){ c.left, c.top + hh, c.right - sbw, c.bottom }; L->sb = (RECT){ c.right - sbw, c.top + hh, c.right, c.bottom }; }
    if (ovc || ovp) memset(&L->split, 0, sizeof L->split);   /* no divider between free-floating panels */
}

/* ---- the editor window ---- */
typedef struct {
    HWND w, list, ed[4], snap; HBITMAP bm; double sc; RECT cv, dest; int W, H, sel, op, hnd, dsnap, nlist, map[24], done, nbak; POINT d0; RECT r0, rn, hv; FR bak[24]; char bakz[8];
} FEd;
static FEd g_fe;
enum { FI_LIST = 100, FI_X = 110, FI_SET = 120, FI_FRONT, FI_BACK, FI_RESETEL, FI_RESETALL, FI_SNAP, FI_MORE, FI_CANCEL, FI_DONE };
static RECT *fe_rect(int i) { return (RECT *)((char *)&LY + FE[i].off); }
static int fe_present(int i) { RECT *r = fe_rect(i); return r->right > r->left && r->bottom > r->top; }
static void fe_order(int *o, int *n) {   /* bottom to top: stacking groups, containers before the things inside them */
    *n = 0; const char *z = fr_zorder(); for (int k = 0; k < 7; k++) for (int i = 0; i < NFE; i++) if (FE[i].grp == z[k] - '0' && fe_present(i)) o[(*n)++] = i;
}
static void fe_render(void) {   /* the real app drawn at its real size into a bitmap; scaled down when the window paints */
    RECT cr; GetClientRect(S.hwnd, &cr); int W = cr.right, H = cr.bottom; if (W < 200 || H < 150) return; HDC wdc = GetDC(g_fe.w); HDC m = CreateCompatibleDC(wdc);
    if (g_fe.bm) DeleteObject(g_fe.bm); g_fe.bm = CreateCompatibleBitmap(wdc, W, H); ReleaseDC(g_fe.w, wdc); HGDIOBJ ob = SelectObject(m, g_fe.bm);
    draw_client(m, W, H); SelectObject(m, ob); DeleteDC(m); g_fe.W = W; g_fe.H = H;
}
static void fe_fill_list(void) {
    SendMessageW(g_fe.list, LB_RESETCONTENT, 0, 0); g_fe.nlist = 0; int cur = -1;
    for (int i = 0; i < NFE; i++) { if (!fe_present(i)) continue; WCHAR t[64]; wfmt(t, 64, L"%ls%ls%ls", FE[i].par >= 0 ? L"    " : L"", FE[i].label, fr_find(FE[i].id) ? L"  *" : L""); SendMessageW(g_fe.list, LB_ADDSTRING, 0, (LPARAM)t); g_fe.map[g_fe.nlist] = i; if (i == g_fe.sel) cur = g_fe.nlist; g_fe.nlist++; }
    SendMessageW(g_fe.list, LB_SETCURSEL, cur, 0);
}
static void fe_sync_edits(void) {
    for (int k = 0; k < 4; k++) { if (g_fe.sel < 0 || !fe_present(g_fe.sel)) { SetWindowTextW(g_fe.ed[k], L""); continue; } RECT *r = fe_rect(g_fe.sel); int v = k == 0 ? r->left : k == 1 ? r->top : k == 2 ? r->right - r->left : r->bottom - r->top; WCHAR t[16]; wfmt(t, 16, L"%d", v); SetWindowTextW(g_fe.ed[k], t); }
}
static void fe_refresh(void) {   /* after any change: the real window, the mock and the side panel */
    place_edits(); g_nav_dirty = 1; redraw(); fe_render(); fe_fill_list(); fe_sync_edits(); InvalidateRect(g_fe.w, NULL, FALSE);
}
static void fe_set_rect(int i, RECT r) {   /* absolute rectangle in real window pixels */
    int W = g_fe.W, H = g_fe.H; if (W < 10 || H < 10) return; if (r.right < r.left + px(16)) r.right = r.left + px(16); if (r.bottom < r.top + px(12)) r.bottom = r.top + px(12);
    int w = r.right - r.left, h = r.bottom - r.top; if (r.left > W - 24) r.left = W - 24; if (r.left < 24 - w) r.left = 24 - w; if (r.top > H - 16) r.top = H - 16; if (r.top < 16 - h) r.top = 16 - h; r.right = r.left + w; r.bottom = r.top + h;
    FR *f = fr_find(FE[i].id); if (!f) { if (g_nfr >= 24) return; f = &g_fr[g_nfr++]; memset(f, 0, sizeof *f); scpy(f->id, 12, FE[i].id); }
    f->x = (int)((long long)r.left * FPM / W); f->y = (int)((long long)r.top * FPM / H); f->w = (int)((long long)w * FPM / W); f->h = (int)((long long)h * FPM / H);
}
static void fe_reset_el(int i) { for (int k = 0; k < g_nfr; k++) if (!wcscmp(g_fr[k].id, FE[i].id)) { g_fr[k] = g_fr[--g_nfr]; break; } }
static void fe_layout(int cw, int ch) {
    int pw = px(262), x0 = cw - pw + px(8), w = pw - px(16), y = px(10), bh = px(26), g = px(6);
    g_fe.cv = (RECT){ px(8), px(8), cw - pw - px(4), ch - px(8) };
    MoveWindow(g_fe.list, x0, y + px(20), w, px(210), TRUE); y += px(20) + px(210) + g;
    for (int k = 0; k < 4; k++) { int cx = x0 + (k % 2) * (w / 2 + px(2)); int cy = y + (k / 2) * (bh + g); MoveWindow(g_fe.ed[k], cx + px(44), cy, w / 2 - px(46) - px(4), bh, TRUE); }
    y += 2 * (bh + g); HWND b;
    if ((b = GetDlgItem(g_fe.w, FI_SET))) MoveWindow(b, x0, y, w, bh, TRUE); y += bh + g;
    if ((b = GetDlgItem(g_fe.w, FI_FRONT))) MoveWindow(b, x0, y, w / 2 - px(2), bh, TRUE); if ((b = GetDlgItem(g_fe.w, FI_BACK))) MoveWindow(b, x0 + w / 2 + px(2), y, w / 2 - px(2), bh, TRUE); y += bh + g;
    if ((b = GetDlgItem(g_fe.w, FI_RESETEL))) MoveWindow(b, x0, y, w / 2 - px(2), bh, TRUE); if ((b = GetDlgItem(g_fe.w, FI_RESETALL))) MoveWindow(b, x0 + w / 2 + px(2), y, w / 2 - px(2), bh, TRUE); y += bh + g;
    MoveWindow(g_fe.snap, x0, y, w, bh, TRUE); y += bh + g;
    if ((b = GetDlgItem(g_fe.w, FI_MORE))) MoveWindow(b, x0, y, w, bh, TRUE);
    if ((b = GetDlgItem(g_fe.w, FI_CANCEL))) MoveWindow(b, x0, ch - px(10) - bh, w / 2 - px(2), bh, TRUE); if ((b = GetDlgItem(g_fe.w, FI_DONE))) MoveWindow(b, x0 + w / 2 + px(2), ch - px(10) - bh, w / 2 - px(2), bh, TRUE);
}
static int fe_hit(int mx, int my) {   /* topmost element under the pointer (real-window coordinates) */
    int o[NFE], n; fe_order(o, &n); for (int k = n - 1; k >= 0; k--) if (in_rect(fe_rect(o[k]), mx, my)) return o[k]; return -1;
}
static void fe_handles(const RECT *r, RECT h[8]) {
    int s = (int)(7 / g_fe.sc) + 1, cx = (r->left + r->right) / 2, cy = (r->top + r->bottom) / 2; int xs[8] = { r->left, cx, r->right, r->right, r->right, cx, r->left, r->left }, ys[8] = { r->top, r->top, r->top, cy, r->bottom, r->bottom, r->bottom, cy };
    for (int k = 0; k < 8; k++) h[k] = (RECT){ xs[k] - s, ys[k] - s, xs[k] + s, ys[k] + s };
}
static int fe_to_real_x(int x) { return (int)((x - g_fe.dest.left) / g_fe.sc); }
static int fe_to_real_y(int y) { return (int)((y - g_fe.dest.top) / g_fe.sc); }
static RECT fe_to_view(RECT r) { return (RECT){ g_fe.dest.left + (int)(r.left * g_fe.sc), g_fe.dest.top + (int)(r.top * g_fe.sc), g_fe.dest.left + (int)(r.right * g_fe.sc), g_fe.dest.top + (int)(r.bottom * g_fe.sc) }; }
static void fe_paint(HDC dc, int cw, int ch) {
    const Pal *p = &S.pal; RECT all = { 0, 0, cw, ch }; fillr(dc, &all, mixc(p->bg, p->dark ? RGB(0, 0, 0) : RGB(128, 128, 128), 0.18)); SetBkMode(dc, TRANSPARENT);
    RECT cv = g_fe.cv; int aw = cv.right - cv.left, ah = cv.bottom - cv.top; if (g_fe.W < 1 || g_fe.H < 1 || aw < 50 || ah < 50) return;
    double sc = (double)aw / g_fe.W; if ((double)ah / g_fe.H < sc) sc = (double)ah / g_fe.H; if (sc > 1.0) sc = 1.0; g_fe.sc = sc; int dw = (int)(g_fe.W * sc), dh = (int)(g_fe.H * sc);
    g_fe.dest = (RECT){ cv.left + (aw - dw) / 2, cv.top + (ah - dh) / 2, cv.left + (aw - dw) / 2 + dw, cv.top + (ah - dh) / 2 + dh };
    if (g_fe.bm) { HDC m = CreateCompatibleDC(dc); HGDIOBJ ob = SelectObject(m, g_fe.bm); SetStretchBltMode(dc, HALFTONE); SetBrushOrgEx(dc, 0, 0, NULL); StretchBlt(dc, g_fe.dest.left, g_fe.dest.top, dw, dh, m, 0, 0, g_fe.W, g_fe.H, SRCCOPY); SelectObject(m, ob); DeleteDC(m); }
    framer(dc, &g_fe.dest, p->line); SelectObject(dc, S.font_small);
    int o[NFE], n; fe_order(o, &n);
    for (int k = 0; k < n; k++) { int i = o[k]; RECT r = *fe_rect(i); if (g_fe.op && i == g_fe.sel) r = g_fe.rn; RECT v = fe_to_view(r); int sel = i == g_fe.sel; COLORREF c = sel ? p->accent : mixc(p->accent, p->text, 0.4);
        HPEN pn = CreatePen(sel ? PS_SOLID : PS_DOT, sel ? 2 : 1, c); HGDIOBJ op = SelectObject(dc, pn), obr = SelectObject(dc, GetStockObject(NULL_BRUSH)); Rectangle(dc, v.left, v.top, v.right, v.bottom); SelectObject(dc, op); SelectObject(dc, obr); DeleteObject(pn);
        if (sel) { fill_alpha(dc, &v, p->accent, 40); WCHAR t[80]; wfmt(t, 80, L"%ls  %dx%d", FE[i].label, r.right - r.left, r.bottom - r.top); RECT tr = { v.left, v.top - px(18), v.left + text_w(dc, t) + px(10), v.top - 1 }; if (tr.top < g_fe.dest.top) OffsetRect(&tr, 0, v.bottom - v.top + px(18)); rrect(dc, &tr, p->accent, p->accent, 4, 0); textr(dc, t, &tr, TC, contrast(p->accent)); } }
    if (g_fe.sel >= 0 && fe_present(g_fe.sel)) { RECT r = g_fe.op ? g_fe.rn : *fe_rect(g_fe.sel), h[8]; fe_handles(&r, h); for (int k = 0; k < 8; k++) { RECT v = fe_to_view(h[k]); int hs = px(4); RECT q = { (v.left + v.right) / 2 - hs, (v.top + v.bottom) / 2 - hs, (v.left + v.right) / 2 + hs, (v.top + v.bottom) / 2 + hs }; fillr(dc, &q, p->accent); framer(dc, &q, contrast(p->accent)); } }
    SelectObject(dc, S.font);
    RECT hr = { cv.left, cv.bottom - px(2), cv.right, cv.bottom }; (void)hr;
}
static void fe_select(int i) { g_fe.sel = i; fe_fill_list(); fe_sync_edits(); InvalidateRect(g_fe.w, NULL, FALSE); }
static void fe_nudge(int dx, int dy) { if (g_fe.sel < 0 || !fe_present(g_fe.sel)) return; RECT r = *fe_rect(g_fe.sel); OffsetRect(&r, dx, dy); fe_set_rect(g_fe.sel, r); fe_refresh(); }
static void fe_from_edits(void) {
    if (g_fe.sel < 0 || !fe_present(g_fe.sel)) return; int v[4]; for (int k = 0; k < 4; k++) { WCHAR t[24]; GetWindowTextW(g_fe.ed[k], t, 24); v[k] = _wtoi(t); }
    RECT r = { v[0], v[1], v[0] + v[2], v[1] + v[3] }; fe_set_rect(g_fe.sel, r); fe_refresh();
}
static void fe_more(void) { HWND old = g_dlg_top; g_dlg_top = g_fe.w; layout_window(); g_dlg_top = old; fe_refresh(); }
static void fe_finish(int keep) {
    g_fe.done = keep ? 1 : 2; if (!keep) { memcpy(g_fr, g_fe.bak, sizeof g_fr); g_nfr = g_fe.nbak; memcpy(g_frz, g_fe.bakz, 8); }
    DestroyWindow(g_fe.w);
}
static LRESULT CALLBACK fe_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_fe.w = h; HINSTANCE hi = GetModuleHandleW(NULL); HFONT f = S.font;
        g_fe.list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 0, 0, 10, 10, h, (HMENU)(INT_PTR)FI_LIST, hi, NULL);
        for (int k = 0; k < 4; k++) g_fe.ed[k] = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER, 0, 0, 10, 10, h, (HMENU)(INT_PTR)(FI_X + k), hi, NULL);
        static const struct { int id; const WCHAR *t; } B[] = { { FI_SET, L"Apply the numbers" }, { FI_FRONT, L"Bring to front" }, { FI_BACK, L"Send to back" }, { FI_RESETEL, L"Reset this one" }, { FI_RESETALL, L"Reset all" }, { FI_MORE, L"Icons, themes, auto layout..." }, { FI_CANCEL, L"Cancel" }, { FI_DONE, L"Done" } };
        for (int k = 0; k < 8; k++) { HWND b = CreateWindowExW(0, L"BUTTON", B[k].t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | (B[k].id == FI_DONE ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON), 0, 0, 10, 10, h, (HMENU)(INT_PTR)B[k].id, hi, NULL); SendMessageW(b, WM_SETFONT, (WPARAM)f, TRUE); }
        g_fe.snap = CreateWindowExW(0, L"BUTTON", L"Snap to an 8 px grid", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 0, 10, 10, h, (HMENU)(INT_PTR)FI_SNAP, hi, NULL); SendMessageW(g_fe.snap, WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(g_fe.list, WM_SETFONT, (WPARAM)f, TRUE); for (int k = 0; k < 4; k++) SendMessageW(g_fe.ed[k], WM_SETFONT, (WPARAM)f, TRUE);
        RECT cr; GetClientRect(h, &cr); fe_layout(cr.right, cr.bottom); return 0; }
    case WM_SIZE: fe_layout(LOWORD(lp), HIWORD(lp)); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_GETMINMAXINFO: { MINMAXINFO *mm = (MINMAXINFO *)lp; mm->ptMinTrackSize.x = px(880); mm->ptMinTrackSize.y = px(560); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT cr; GetClientRect(h, &cr); HDC m = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, cr.right, cr.bottom); HGDIOBJ ob = SelectObject(m, bm); SelectObject(m, S.font); fe_paint(m, cr.right, cr.bottom);
        const Pal *p = &S.pal; int pw = px(262), x0 = cr.right - pw + px(8), y = px(10); SetBkMode(m, TRANSPARENT); SelectObject(m, S.font_small);
        RECT t1 = { x0, y, x0 + pw, y + px(18) }; textr(m, L"Elements (* = moved)", &t1, TL, p->text);
        int ly = y + px(20) + px(210) + px(6), bh = px(26), g = px(6); static const WCHAR *lb[4] = { L"X", L"Y", L"Width", L"Height" };
        for (int k = 0; k < 4; k++) { RECT q = { x0 + (k % 2) * ((pw - px(16)) / 2 + px(2)), ly + (k / 2) * (bh + g), x0 + (k % 2) * ((pw - px(16)) / 2 + px(2)) + px(42), ly + (k / 2) * (bh + g) + bh }; textr(m, lb[k], &q, TL | DT_VCENTER | DT_SINGLELINE, p->dim); }
        RECT nt = { x0, cr.bottom - px(10) - bh - px(118), x0 + pw - px(16), cr.bottom - px(10) - bh - px(6) }; textr(m, L"Drag a box to move it, drag its squares to resize. Arrow keys nudge (Shift = 10 px, Delete = reset). Boxes may overlap and go anywhere: use Bring to front / Send to back to choose which one is on top.", &nt, DT_WORDBREAK, p->dim);
        BitBlt(dc, 0, 0, cr.right, cr.bottom, m, 0, 0, SRCCOPY); SelectObject(m, ob); DeleteObject(bm); DeleteDC(m); EndPaint(h, &ps); return 0; }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: break;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp); SetFocus(h); if (!in_rect(&g_fe.dest, x, y) && !(g_fe.sel >= 0)) return 0; int rx = fe_to_real_x(x), ry = fe_to_real_y(y); g_fe.hnd = -1;
        if (g_fe.sel >= 0 && fe_present(g_fe.sel)) { RECT hh[8]; fe_handles(fe_rect(g_fe.sel), hh); for (int k = 0; k < 8; k++) if (in_rect(&hh[k], rx, ry)) g_fe.hnd = k; }
        if (g_fe.hnd < 0) { if (!in_rect(&g_fe.dest, x, y)) return 0; int i = fe_hit(rx, ry); if (i < 0) { fe_select(-1); return 0; } if (i != g_fe.sel) fe_select(i); }
        g_fe.op = g_fe.hnd >= 0 ? 2 : 1; g_fe.d0 = (POINT){ rx, ry }; g_fe.r0 = *fe_rect(g_fe.sel); g_fe.rn = g_fe.r0; SetCapture(h); InvalidateRect(h, NULL, FALSE); return 0; }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp); if (!g_fe.op) { int rx = fe_to_real_x(x), ry = fe_to_real_y(y); int hot = 0; if (g_fe.sel >= 0 && fe_present(g_fe.sel)) { RECT hh[8]; fe_handles(fe_rect(g_fe.sel), hh); for (int k = 0; k < 8; k++) if (in_rect(&hh[k], rx, ry)) { const LPCWSTR cur[8] = { IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE, IDC_SIZENWSE, IDC_SIZENS, IDC_SIZENESW, IDC_SIZEWE }; SetCursor(LoadCursorW(NULL, cur[k])); hot = 1; } }
            if (!hot && in_rect(&g_fe.dest, x, y) && fe_hit(rx, ry) >= 0) { SetCursor(LoadCursorW(NULL, IDC_SIZEALL)); } else if (!hot) SetCursor(LoadCursorW(NULL, IDC_ARROW)); return 0; }
        int dx = fe_to_real_x(x) - g_fe.d0.x, dy = fe_to_real_y(y) - g_fe.d0.y; RECT r = g_fe.r0; int hn = g_fe.hnd;
        if (g_fe.op == 1) OffsetRect(&r, dx, dy);
        else { if (hn == 0 || hn == 6 || hn == 7) r.left += dx; if (hn == 2 || hn == 3 || hn == 4) r.right += dx; if (hn == 0 || hn == 1 || hn == 2) r.top += dy; if (hn == 4 || hn == 5 || hn == 6) r.bottom += dy; }
        if (SendMessageW(g_fe.snap, BM_GETCHECK, 0, 0) == BST_CHECKED) { int gr = 8; r.left = (r.left + gr / 2) / gr * gr; r.top = (r.top + gr / 2) / gr * gr; if (g_fe.op == 1) { r.right = r.left + (g_fe.r0.right - g_fe.r0.left); r.bottom = r.top + (g_fe.r0.bottom - g_fe.r0.top); } else { r.right = (r.right + gr / 2) / gr * gr; r.bottom = (r.bottom + gr / 2) / gr * gr; } }
        if (r.right < r.left + px(16)) { if (hn == 0 || hn == 6 || hn == 7) r.left = r.right - px(16); else r.right = r.left + px(16); } if (r.bottom < r.top + px(12)) { if (hn == 0 || hn == 1 || hn == 2) r.top = r.bottom - px(12); else r.bottom = r.top + px(12); }
        g_fe.rn = r; InvalidateRect(h, NULL, FALSE); return 0; }
    case WM_LBUTTONUP: if (g_fe.op) { ReleaseCapture(); int was = g_fe.op; g_fe.op = 0; if (was && (g_fe.rn.left != g_fe.r0.left || g_fe.rn.top != g_fe.r0.top || g_fe.rn.right != g_fe.r0.right || g_fe.rn.bottom != g_fe.r0.bottom)) { fe_set_rect(g_fe.sel, g_fe.rn); fe_refresh(); } else InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_KEYDOWN: { int st = GetKeyState(VK_SHIFT) < 0 ? 10 : 1; if (wp == VK_LEFT) fe_nudge(-st, 0); else if (wp == VK_RIGHT) fe_nudge(st, 0); else if (wp == VK_UP) fe_nudge(0, -st); else if (wp == VK_DOWN) fe_nudge(0, st);
        else if (wp == VK_DELETE && g_fe.sel >= 0) { fe_reset_el(g_fe.sel); fe_refresh(); } else if (wp == VK_ESCAPE) fe_finish(0); return 0; }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == FI_LIST && code == LBN_SELCHANGE) { int k = (int)SendMessageW(g_fe.list, LB_GETCURSEL, 0, 0); if (k >= 0 && k < g_fe.nlist) { g_fe.sel = g_fe.map[k]; fe_sync_edits(); InvalidateRect(h, NULL, FALSE); } }
        else if (id == FI_SET) fe_from_edits();
        else if (id >= FI_X && id < FI_X + 4 && code == EN_KILLFOCUS) fe_from_edits();
        else if (id == FI_FRONT || id == FI_BACK) { if (g_fe.sel >= 0) { char g = (char)('0' + FE[g_fe.sel].grp), nz[8]; int n = 0; if (id == FI_BACK) nz[n++] = g; for (int k = 0; k < 7; k++) if (g_frz[k] != g) nz[n++] = g_frz[k]; if (id == FI_FRONT) nz[n++] = g; nz[7] = 0; memcpy(g_frz, nz, 8); fe_refresh(); } }
        else if (id == FI_RESETEL) { if (g_fe.sel >= 0) { fe_reset_el(g_fe.sel); fe_refresh(); } }
        else if (id == FI_RESETALL) { g_nfr = 0; strcpy(g_frz, "0123456"); fe_refresh(); }
        else if (id == FI_MORE) fe_more();
        else if (id == FI_CANCEL) fe_finish(0);
        else if (id == FI_DONE) fe_finish(1);
        return 0; }
    case WM_CLOSE: fe_finish(1); return 0;
    case WM_DESTROY: if (g_fe.bm) { DeleteObject(g_fe.bm); g_fe.bm = NULL; } g_fe.w = NULL; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void free_editor(void) {
    return;   /* EXPLORER_EDITION: free layout editor removed */
    if (g_fe.w) { SetForegroundWindow(g_fe.w); return; } if (g_ed) lay_set_ed(0);
    static int reg; HINSTANCE hi = GetModuleHandleW(NULL); if (!reg) { reg = 1; WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.lpfnWndProc = fe_proc; wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.lpszClassName = L"FmFreeLayout"; wc.hbrBackground = NULL; RegisterClassExW(&wc); }
    memset(&g_fe, 0, sizeof g_fe); g_fe.sel = -1; memcpy(g_fe.bak, g_fr, sizeof g_fr); g_fe.nbak = g_nfr; memcpy(g_fe.bakz, g_frz, 8);
    MONITORINFO mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromWindow(S.hwnd, MONITOR_DEFAULTTONEAREST), &mi); int mw = mi.rcWork.right - mi.rcWork.left, mh = mi.rcWork.bottom - mi.rcWork.top;
    int w = px(1180), h = px(780); if (w > mw * 95 / 100) w = mw * 95 / 100; if (h > mh * 95 / 100) h = mh * 95 / 100;
    HWND win = CreateWindowExW(0, L"FmFreeLayout", L"Edit layout - move, resize and overlap any element", WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN, mi.rcWork.left + (mw - w) / 2, mi.rcWork.top + (mh - h) / 2, w, h, S.hwnd, NULL, hi, NULL);
    if (!win) { toast(L"The layout editor window could not be opened"); return; }
    EnableWindow(S.hwnd, FALSE); fe_render(); fe_fill_list(); InvalidateRect(win, NULL, FALSE); UpdateWindow(win);
    MSG m; while (g_fe.w && GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (g_fe.w) { DestroyWindow(g_fe.w); PostQuitMessage(0); }
    EnableWindow(S.hwnd, TRUE); SetForegroundWindow(S.hwnd); if (g_fe.done != 2) fr_save(); place_edits(); g_nav_dirty = 1; redraw();
}

/* ========================================================================== */
/* COMPUTER (apps) TAB, FULL BACKUP/RESTORE, DESKTOP SHORTCUTS, CRASH GUARD      */
/* ========================================================================== */
static HANDLE g_mtx;
static void apps_materialize(void) { Tab *t = curtab(); sl_clear(&C.apps); for (int i = 0; i < t->nv; i++) sl_add(&C.apps, t->it[t->view[i]].path); }
static void apps_move(int how) {   /* -1 up, 1 down, 2 top, 3 bottom */
    Tab *t = curtab(); if (wcscmp(t->path, L"::apps")) return; Item *f = focus_item(t); if (!f) { toast(L"Select a program first"); return; } int vi = t->focus; if (vi < 0) return; apps_materialize();
    int k = sl_find(&C.apps, f->path); if (k < 0) return; int to = how == 2 ? 0 : how == 3 ? C.apps.n - 1 : k + how; if (to < 0 || to >= C.apps.n || to == k) return;
    WCHAR *tmp = C.apps.v[k]; if (to < k) for (int i = k; i > to; i--) C.apps.v[i] = C.apps.v[i - 1]; else for (int i = k; i < to; i++) C.apps.v[i] = C.apps.v[i + 1]; C.apps.v[to] = tmp; cfg_save(); reload(1);
}
static void apps_add_dialog(void) {
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Programs (*.exe;*.lnk;*.bat;*.cmd)\0*.exe;*.lnk;*.bat;*.cmd\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!fm_getopen(&o)) return; int h = sl_find(&C.apps_hide, f); if (h >= 0) sl_del(&C.apps_hide, h); if (sl_find(&C.apps, f) < 0) sl_add(&C.apps, f); cfg_save(); if (!wcscmp(curtab()->path, L"::apps")) reload(1); toast(L"Application added");
}
static void apps_add_path(const WCHAR *p) { if (path_exists(p) && sl_find(&C.apps, p) < 0) { sl_add(&C.apps, p); int h = sl_find(&C.apps_hide, p); if (h >= 0) sl_del(&C.apps_hide, h); } }
static void apps_reset(void) { sl_clear(&C.apps); sl_clear(&C.apps_hide); cfg_save(); reload(0); toast(L"List reset - everything found is shown again"); }
/* ---- shortcuts ---- */
static int lnk_target(const WCHAR *lnk, WCHAR *out) {
    IShellLinkW *sl = NULL; IPersistFile *pf = NULL; int ok = 0; out[0] = 0; if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)) || !sl) return 0;
    if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) && pf) { if (SUCCEEDED(pf->lpVtbl->Load(pf, lnk, 0))) { WCHAR t[MAX_PATH]; t[0] = 0; if (SUCCEEDED(sl->lpVtbl->GetPath(sl, t, MAX_PATH, NULL, 0)) && t[0]) { scpy(out, MAX_PATH, t); ok = 1; } } pf->lpVtbl->Release(pf); }
    sl->lpVtbl->Release(sl); return ok;
}
static HICON lnk_icon(const WCHAR *lnk, int large) {   /* the icon a shortcut shows: its own icon location, else its program's icon */
    IShellLinkW *sl = NULL; IPersistFile *pf = NULL; HICON res = NULL; if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)) || !sl) return NULL;
    if (SUCCEEDED(sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf)) && pf) { if (SUCCEEDED(pf->lpVtbl->Load(pf, lnk, 0))) {
        WCHAR ip[MAX_PATH] = L"", ex[MAX_PATH] = L"", tg[MAX_PATH] = L""; int idx = 0; sl->lpVtbl->GetIconLocation(sl, ip, MAX_PATH, &idx); if (ip[0]) { ExpandEnvironmentStringsW(ip, ex, MAX_PATH); scpy(ip, MAX_PATH, ex); }
        sl->lpVtbl->GetPath(sl, tg, MAX_PATH, NULL, 0); const WCHAR *src = ip[0] ? ip : tg;
        if (src[0] && path_exists(src) && !dir_exists(src)) { if (ext_in(src, L".ico.")) { int s = large ? 32 : 16; res = (HICON)LoadImageW(NULL, src, IMAGE_ICON, s, s, LR_LOADFROMFILE); }
            else { HICON lg = NULL, sm = NULL; if (ExtractIconExW(src, idx, &lg, &sm, 1) > 0) { res = large ? lg : sm; if (large && sm) DestroyIcon(sm); if (!large && lg) DestroyIcon(lg); } } }
        if (!res && tg[0] && path_exists(tg)) { SHFILEINFOW sfi; memset(&sfi, 0, sizeof sfi); if (SHGetFileInfoW(tg, 0, &sfi, sizeof sfi, SHGFI_ICON | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON))) res = sfi.hIcon; } }
        pf->lpVtbl->Release(pf); }
    sl->lpVtbl->Release(sl); return res;
}
static void desktop_dir(WCHAR *dd) { if (!SHGetSpecialFolderPathW(NULL, dd, 0x10, TRUE)) { WCHAR h[MAX_PATH]; home_dir(h); path_join(dd, MAX_PATH, h, L"Desktop"); CreateDirectoryW(dd, NULL); } }
/* ---- full backup (.zip): settings + custom icons + fonts + desktop shortcuts ---- */
static void stage_icons(const WCHAR *stage, SL *list, const WCHAR *sub, int keyed) {
    WCHAR d[MAX_PATH]; path_join(d, MAX_PATH, stage, sub); CreateDirectoryW(d, NULL);
    for (int i = 0; i < list->n; i++) { WCHAR *e = list->v[i]; WCHAR *bar = keyed ? wcsrchr(e, '|') : NULL; const WCHAR *file = keyed ? (bar ? bar + 1 : NULL) : e; if (!file || !path_exists(file) || file[0] == '@') continue;
        WCHAR nm[MAX_PATH], dst[MAX_PATH], ne[MAX_PATH * 2 + 8]; wfmt(nm, MAX_PATH, L"%d_%ls", i, base_name(file)); path_join(dst, MAX_PATH, d, nm); if (!CopyFileW(file, dst, FALSE)) continue;
        if (keyed) { int kl = (int)(bar - e); WCHAR key[MAX_PATH]; memcpy(key, e, kl * sizeof(WCHAR)); key[kl] = 0; wfmt(ne, MAX_PATH * 2 + 8, L"%ls|@%ls\\%ls", key, sub, nm); } else wfmt(ne, MAX_PATH * 2 + 8, L"@%ls\\%ls", sub, nm);
        free(list->v[i]); list->v[i] = wdup(ne); }
}
static const WCHAR *FMB_EXTRA[2] = { L"game_icons", L"shortcut_icons" };   /* whole folders kept inside the .fmb as they are */
static void backup_full(int restore, const WCHAR *pre) {
    WCHAR f[MAX_PATH] = L"Files_backup.fmb"; if (pre) scpy(f, MAX_PATH, pre); OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Files backup (*.fmb)\0*.fmb\0Older backups (*.zip)\0*.zip\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.lpstrDefExt = L"fmb";
    WCHAR stage[MAX_PATH]; path_join(stage, MAX_PATH, CONFIG_DIR, restore ? L"restore_tmp" : L"bak_stage");
    if (!restore) {
        o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST; if (!fm_getsave(&o)) return; if (!ext_in(PathFindExtensionW(f), L".fmb.zip.")) lstrcatW(f, L".fmb"); delete_tree(stage); CreateDirectoryW(stage, NULL);
        SL ic = { 0 }, fo = { 0 }; for (int i = 0; i < C.icon_map.n; i++) sl_add(&ic, C.icon_map.v[i]); for (int i = 0; i < C.doc_fonts.n; i++) sl_add(&fo, C.doc_fonts.v[i]);
        stage_icons(stage, &ic, L"icons", 1); stage_icons(stage, &fo, L"fonts", 0); SL bi = { 0 }; for (int i = 0; i < C.btn_icons.n; i++) sl_add(&bi, C.btn_icons.v[i]); stage_icons(stage, &bi, L"btnicons", 1);
        for (int i = 0; i < 2; i++) { WCHAR s0[MAX_PATH], d0[MAX_PATH]; path_join(s0, MAX_PATH, CONFIG_DIR, FMB_EXTRA[i]); if (dir_exists(s0)) { path_join(d0, MAX_PATH, stage, FMB_EXTRA[i]); copy_tree(s0, d0); } }
        SL oi = C.icon_map, of = C.doc_fonts, ob = C.btn_icons; C.icon_map = ic; C.doc_fonts = fo; C.btn_icons = bi; cfg_save(); WCHAR sj[MAX_PATH]; path_join(sj, MAX_PATH, stage, L"settings.json"); CopyFileW(CONFIG_PATH, sj, FALSE); C.icon_map = oi; C.doc_fonts = of; C.btn_icons = ob; sl_clear(&ic); free(ic.v); sl_clear(&fo); free(fo.v); sl_clear(&bi); free(bi.v); cfg_save();
        WCHAR sd[MAX_PATH]; path_join(sd, MAX_PATH, stage, L"shortcuts"); CreateDirectoryW(sd, NULL); int ns = 0;
        for (int i = 0; i < C.shortcuts.n; i++) if (path_exists(C.shortcuts.v[i])) { WCHAR dst[MAX_PATH]; path_join(dst, MAX_PATH, sd, base_name(C.shortcuts.v[i])); if (CopyFileW(C.shortcuts.v[i], dst, FALSE)) ns++; }
        HANDLE h = CreateFileW(f, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); int ok = 0; if (h != INVALID_HANDLE_VALUE) { CompCtx c; memset(&c, 0, sizeof c); ZW z; Sink sk = { fsink_write, h }; zw_init(&z, sk); z.level = 1; c.z = &z; c.mode = 0; int pgs; { u64 kb = 0, cnt = 0; tree_scan(stage, 0, &kb, &cnt, 0); pgs = pg_begin_sync(L"Saving the backup", (LONG)(kb ? kb : 1)); }
            WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, stage, L"*"); WIN32_FIND_DATAW fd; HANDLE q = FindFirstFileW(pat, &fd);
            if (q != INVALID_HANDLE_VALUE) { do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; WCHAR cf[MAX_PATH]; path_join(cf, MAX_PATH, stage, fd.cFileName); char nm[600]; WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, nm, 600, NULL, NULL); comp_add(&c, cf, nm, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, 0); } while (FindNextFileW(q, &fd)); FindClose(q); }
            ok = zw_finish(&z) == 0; CloseHandle(h); if (!ok) DeleteFileW(f); if (pgs) pg_sync_end(L"The backup was saved, but some files could not be included"); }
        delete_tree(stage); WCHAR m[160]; if (ok) wfmt(m, 160, L"Backup saved (settings, %d icon/font file(s) and %d shortcut(s))", ic.n, ns); toast(ok ? L"Full backup saved (settings, icons, fonts, shortcuts)" : L"Could not write the backup"); (void)m; return;
    }
    if (!pre) { o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; if (!fm_getopen(&o)) return; } delete_tree(stage); CreateDirectoryW(stage, NULL); WCHAR msg[160] = L""; ex_own(f, stage, L"Reading the backup", msg);
    WCHAR sj[MAX_PATH]; path_join(sj, MAX_PATH, stage, L"settings.json"); if (!path_exists(sj)) { fm_msgbox(L"This file is not a Files backup (settings.json is missing).", L"Restore", MB_OK | MB_ICONWARNING); delete_tree(stage); return; }
    if (fm_msgbox(L"Restore this backup? Your current settings, icons and shortcuts will be replaced.", L"Restore backup", MB_YESNO | MB_ICONQUESTION) != IDYES) { delete_tree(stage); return; }
    if (!CopyFileW(sj, CONFIG_PATH, FALSE)) { toast(L"Could not restore settings"); delete_tree(stage); return; } cfg_load();
    WCHAR idir[MAX_PATH], fdir[MAX_PATH]; path_join(idir, MAX_PATH, CONFIG_DIR, L"icons"); path_join(fdir, MAX_PATH, CONFIG_DIR, L"fonts"); CreateDirectoryW(idir, NULL); CreateDirectoryW(fdir, NULL);
    { static const WCHAR *SUB[3] = { L"icons", L"fonts", L"btnicons" }; static const WCHAR *DST[3] = { L"icons", L"fonts", L"btn_icons" };
      for (int pass = 0; pass < 3; pass++) { SL *l = pass == 0 ? &C.icon_map : pass == 1 ? &C.doc_fonts : &C.btn_icons; int keyed = pass != 1; WCHAR dd[MAX_PATH], mark[40]; path_join(dd, MAX_PATH, CONFIG_DIR, DST[pass]); CreateDirectoryW(dd, NULL); wfmt(mark, 40, keyed ? L"|@%ls\\" : L"@%ls\\", SUB[pass]); int ml = lstrlenW(mark);
        for (int i = 0; i < l->n; i++) { WCHAR *e = l->v[i]; WCHAR *at = keyed ? wcsstr(e, mark) : (!wcsncmp(e, mark, ml) ? e : NULL); if (!at) continue; const WCHAR *rel = at + ml;
            WCHAR src[MAX_PATH], dst[MAX_PATH]; path_join(src, MAX_PATH, stage, SUB[pass]); path_join(src, MAX_PATH, src, rel); path_join(dst, MAX_PATH, dd, rel); CopyFileW(src, dst, FALSE);
            WCHAR ne[MAX_PATH * 2 + 8]; if (!keyed) scpy(ne, MAX_PATH * 2 + 8, dst); else { int kl = (int)(at - e); WCHAR key[MAX_PATH]; memcpy(key, e, kl * sizeof(WCHAR)); key[kl] = 0; wfmt(ne, MAX_PATH * 2 + 8, L"%ls|%ls", key, dst); } free(l->v[i]); l->v[i] = wdup(ne); } } }
    for (int i = 0; i < 2; i++) { WCHAR s0[MAX_PATH], d0[MAX_PATH]; path_join(s0, MAX_PATH, stage, FMB_EXTRA[i]); if (dir_exists(s0)) { path_join(d0, MAX_PATH, CONFIG_DIR, FMB_EXTRA[i]); copy_tree(s0, d0); } }
    doc_fonts_load(); WCHAR sd[MAX_PATH], dd[MAX_PATH]; path_join(sd, MAX_PATH, stage, L"shortcuts"); desktop_dir(dd); int ns = 0; WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, sd, L"*.lnk"); WIN32_FIND_DATAW fd; HANDLE q = FindFirstFileW(pat, &fd);
    if (q != INVALID_HANDLE_VALUE) { do { WCHAR src[MAX_PATH], dst[MAX_PATH], tg[MAX_PATH]; path_join(src, MAX_PATH, sd, fd.cFileName); path_join(dst, MAX_PATH, dd, fd.cFileName); if (CopyFileW(src, dst, FALSE)) { ns++; if (sl_find(&C.shortcuts, dst) < 0) sl_add(&C.shortcuts, dst); if (lnk_target(dst, tg)) apps_add_path(tg); } } while (FindNextFileW(q, &fd)); FindClose(q); }
    delete_tree(stage); cicons_flush(); cfg_save(); update_pal(); apply_fonts(); lay_load_cur(); place_edits(); g_nav_dirty = 1; reload(0); WCHAR m[120]; wfmt(m, 120, L"Backup restored (%d shortcut(s) added to the desktop and the Computer tab)", ns); toast(m);
}
/* ---- crash guard: log, tell the user, restart in safe mode ---- */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    static volatile LONG once; if (InterlockedExchange(&once, 1)) return EXCEPTION_EXECUTE_HANDLER;
    fm_log("CRASH code=%08lx addr=%p safe=%d", (unsigned long)ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress, g_safe);
    if (g_viewer) { MessageBoxW(NULL, L"Files Viewer hit an unexpected problem while drawing this file and will close.\nYour files are not affected. Try \"Open in Viewer\" again, or preview the file in the main Files app.", L"Files Viewer", MB_OK | MB_ICONWARNING | MB_TOPMOST); ExitProcess(1); }
    if (!g_safe) { MessageBoxW(NULL, L"Files hit an unexpected problem and will restart in safe mode (no thumbnails or previews).\nYour settings and files are not affected.", L"Files(Winlator/Wine)", MB_OK | MB_ICONWARNING | MB_TOPMOST);
        WCHAR exe[MAX_PATH], cmd[MAX_PATH + 24]; GetModuleFileNameW(NULL, exe, MAX_PATH); wfmt(cmd, MAX_PATH + 24, L"\"%ls\" --safe", exe); if (g_mtx) CloseHandle(g_mtx);
        STARTUPINFOW si; memset(&si, 0, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi; memset(&pi, 0, sizeof pi); if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); } }
    ExitProcess(1); return EXCEPTION_EXECUTE_HANDLER;
}
static void choose_video_player(void) {
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Programs\0*.exe\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (fm_getopen(&o)) { scpy(C.video_player, MAX_PATH, f); cfg_save(); toast(L"External video player set"); } else if (C.video_player[0] && fm_msgbox(L"Clear the chosen external player (auto-detect again)?", L"Video player", MB_YESNO) == IDYES) { C.video_player[0] = 0; cfg_save(); }
}

/* ---- stand-alone Viewer: FilesViewer_x86/x64.exe, or the main exe started with --viewer <file> ---- */
static int viewer_pick(WCHAR *path) {
    WCHAR full[MAX_PATH] = L""; if (path[0] && GetFullPathNameW(path, MAX_PATH, full, NULL) && path_exists(full) && !dir_exists(full)) { scpy(path, MAX_PATH, full); return 1; }
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.lpstrFilter = L"All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR; o.lpstrTitle = L"Files Viewer - choose a file to view";
    if (!fm_getopen(&o)) return 0; scpy(path, MAX_PATH, f); return 1;
}
static void viewer_start(void) {
    C.show_preview = 1; preview_update();
    if (g_pv.kind == PK_ERROR && g_pv.big && MessageBoxW(NULL, L"This file is very large. Opening it can be slow and use a lot of memory.\nLoad it anyway?", L"Files Viewer", MB_YESNO | MB_ICONQUESTION) == IDYES) { g_force_big = 1; preview_update(); g_force_big = 0; }
    if (g_pv.kind >= PK_TEXT && g_pv.kind <= PK_ARCHIVE) { pv_open_full(); if (g_fullwnd) return; }
    WCHAR m[1400]; if (g_pv.kind == PK_ERROR) wfmt(m, 1400, L"%ls\n\n%ls", base_name(g_vfile), g_pv.err);
    else { wfmt(m, 1400, L"%ls\n\nThere is no graphic preview for this kind of file. Details:\n", base_name(g_vfile)); for (int i = 0; i < g_pinfo.n; i++) { WCHAR l[300]; wfmt(l, 300, L"\n%ls: %ls", g_pinfo.k[i], g_pinfo.v[i]); if (lstrlenW(m) + lstrlenW(l) < 1390) lstrcatW(m, l); } }
    MessageBoxW(NULL, m, L"Files Viewer", MB_OK | MB_ICONINFORMATION); DestroyWindow(S.hwnd);
}
static void open_in_viewer(const WCHAR *file) {
    WCHAR exe[MAX_PATH], dir[MAX_PATH], v[MAX_PATH], cmd[2 * MAX_PATH + 40]; GetModuleFileNameW(NULL, exe, MAX_PATH); parent_of(exe, dir);
#ifdef _WIN64
    static const WCHAR *names[] = { L"FilesViewer_x64.exe", L"FilesViewer.exe", L"FilesViewer_x86.exe", NULL };
#else
    static const WCHAR *names[] = { L"FilesViewer_x86.exe", L"FilesViewer.exe", NULL };
#endif
    int sep = 0; for (int i = 0; names[i] && !sep; i++) { path_join(v, MAX_PATH, dir, names[i]); if (path_exists(v)) sep = 1; }
    if (sep) wfmt(cmd, 2 * MAX_PATH + 40, L"\"%ls\" \"%ls\"", v, file); else wfmt(cmd, 2 * MAX_PATH + 40, L"\"%ls\" --viewer \"%ls\"", exe, file);
    STARTUPINFOW si; memset(&si, 0, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi; memset(&pi, 0, sizeof pi);
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); } else toast(L"Could not start the Viewer");
}

/* ========================================================================== */
/* GAMES: a game entry + .gs files (game card + saved progress)                  */
/*   C.games entry:  "Name|*icon path|@last .gs path|save path 1|save path 2|..."  */
/*   .gs file = zip container: _gamesave.txt manifest, p<i>_<name> save entries,    */
/*   optional embedded icon image.                                                   */
/* ========================================================================== */
static WCHAR g_gs_pending[MAX_PATH];
typedef struct { WCHAR *buf, *name, *icon, *gs, *p[16]; int np; } GameE;
static void game_parse(const WCHAR *e, GameE *g) {
    memset(g, 0, sizeof *g); g->buf = wdup(e); g->name = g->buf; WCHAR *s = g->buf, *b = wcschr(s, '|'); if (!b) return; *b = 0; s = b + 1;
    while (*s) { WCHAR *nx = wcschr(s, '|'); if (nx) *nx = 0; if (*s == '*') g->icon = s + 1; else if (*s == '@') g->gs = s + 1; else if (*s && g->np < 16) g->p[g->np++] = s; if (!nx) break; s = nx + 1; }
}
static void game_free(GameE *g) { free(g->buf); memset(g, 0, sizeof *g); }
static WCHAR *game_join(const WCHAR *name, const WCHAR *icon, const WCHAR *gs, WCHAR *const *p, int np) {
    size_t n = lstrlenW(name) + 8 + (icon ? lstrlenW(icon) : 0) + (gs ? lstrlenW(gs) : 0); for (int i = 0; i < np; i++) n += lstrlenW(p[i]) + 2; WCHAR *o = (WCHAR *)malloc(n * sizeof(WCHAR)); lstrcpyW(o, name);
    if (icon && icon[0]) { lstrcatW(o, L"|*"); lstrcatW(o, icon); } if (gs && gs[0]) { lstrcatW(o, L"|@"); lstrcatW(o, gs); } for (int i = 0; i < np; i++) { lstrcatW(o, L"|"); lstrcatW(o, p[i]); } return o;
}
static void game_set(int idx, const WCHAR *name, const WCHAR *icon, const WCHAR *gs, WCHAR *const *p, int np) { WCHAR *s = game_join(name, icon, gs, p, np); if (idx >= 0 && idx < C.games.n) { free(C.games.v[idx]); C.games.v[idx] = s; } else { sl_add(&C.games, s); free(s); } }
static int game_find(const WCHAR *name) { for (int k = 0; k < C.games.n; k++) { GameE g; game_parse(C.games.v[k], &g); int same = !lstrcmpiW(g.name, name); game_free(&g); if (same) return k; } return -1; }
static void game_clean_name(WCHAR *n) { for (WCHAR *c = n; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '_'; int l = lstrlenW(n); while (l && (n[l - 1] == ' ' || n[l - 1] == '.')) n[--l] = 0; }
static int game_icon_of(int idx, WCHAR *out) {   /* used by the icon painter */
    out[0] = 0; if (idx < 0 || idx >= C.games.n) return 0; GameE g; game_parse(C.games.v[idx], &g); if (g.icon && g.icon[0]) scpy(out, MAX_PATH, g.icon); game_free(&g); return out[0] != 0;
}
static void game_stamp(WCHAR *o, int cap) { SYSTEMTIME st; GetLocalTime(&st); wfmt(o, cap, L"%04d%02d%02d_%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute); }
static int game_pick_sel(int *idx, int max) {
    Tab *t = curtab(); int n = 0; if (wcscmp(t->path, L"::games")) return 0;
    for (int i = 0; i < t->n && n < max; i++) if (t->it[i].sel) idx[n++] = t->it[i].ord;
    if (!n) { Item *f = focus_item(t); if (f) idx[n++] = f->ord; } return n;
}
static void read_games(Tab *t) {
    scan_backups(0);
    for (int k = 0; k < C.games.n; k++) {
        GameE g; game_parse(C.games.v[k], &g); WIN32_FILE_ATTRIBUTE_DATA d; int ok = 0; Item *i = tab_add(t); scpy(i->name, 256, g.name); i->ord = k;
        if (g.np) { ok = GetFileAttributesExW(g.p[0], GetFileExInfoStandard, &d) != 0; scpy(i->path, MAX_PATH, g.p[0]); } else if (g.gs) { ok = GetFileAttributesExW(g.gs, GetFileExInfoStandard, &d) != 0; scpy(i->path, MAX_PATH, g.gs); }
        i->dir = ok && g.np && (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (ok) { i->mt = d.ftLastWriteTime; i->size = i->dir ? 0 : (((u64)d.nFileSizeHigh << 32) | d.nFileSizeLow); }
        wfmt(i->type, 64, L"Game - %d save location%ls%ls%ls", g.np, g.np == 1 ? L"" : L"s", (g.gs && path_exists(g.gs)) ? L", .gs ready" : L"", (g.np && !ok) ? L" (missing)" : L""); game_free(&g);
    }
}
static int game_folder_dialog(const WCHAR *title, WCHAR *out) { return fm_shell_pick(g_dlg_top ? g_dlg_top : S.hwnd, title, out, 1); }
static int game_has(WCHAR *const *p, int np, const WCHAR *x) { for (int i = 0; i < np; i++) if (!lstrcmpiW(p[i], x)) return 1; return 0; }

/* three-way choice window */
static const WCHAR *g_ch_msg;
static void ch_build(Dlg *d) { dlg_note(d, g_ch_msg); }
static int ch_act(Dlg *d, Row *r, int id) { (void)d; (void)r; return id; }
static int fm_choice3(const WCHAR *title, const WCHAR *msg, const WCHAR *b1, const WCHAR *b2, const WCHAR *b3) {
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, title); g_ch_msg = msg; HDC dc = GetDC(NULL); HGDIOBJ of = SelectObject(dc, S.font ? S.font : GetStockObject(DEFAULT_GUI_FONT)); RECT q = { 0, 0, px(500), 0 }; DrawTextW(dc, msg, -1, &q, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX); SelectObject(dc, of); ReleaseDC(NULL, dc);
    d.w = px(660); d.h = q.bottom + px(34 + 54 + 50); if (d.h < px(200)) d.h = px(200); d.build = ch_build; d.act = ch_act; dlg_foot(&d, 1, b1, 1); dlg_foot(&d, 2, b2, 0); dlg_foot(&d, 3, b3, 0); int r = dlg_run(&d); return r >= 1 && r <= 3 ? r : 3;
}

/* ---- default folder for .gs files (D:\Games\Backups\, falls back if that drive does not exist) ---- */
static void gs_folder(WCHAR *out) {
    WCHAR d[MAX_PATH]; scpy(d, MAX_PATH, C.gs_dir[0] ? C.gs_dir : L"D:\\Games\\Backups\\"); int l = lstrlenW(d); while (l > 3 && (d[l - 1] == '\\' || d[l - 1] == '/')) d[--l] = 0;
    if (!dir_exists(d)) SHCreateDirectoryExW(NULL, d, NULL);
    if (!dir_exists(d)) { WCHAR h[MAX_PATH]; home_dir(h); path_join(d, MAX_PATH, h, L"Games\\Backups"); SHCreateDirectoryExW(NULL, d, NULL); }
    scpy(out, MAX_PATH, d);
}

static void gs_entname(int i, const WCHAR *path, WCHAR *out, int cap) {   /* "p0_Name": letters, digits and . _ - only, so no tool or code page can garble it */
    const WCHAR *b = base_name(path); int n = 0; WCHAR t[80]; for (const WCHAR *c = b; *c && n < 60; c++) t[n++] = (WCHAR)((*c < 128 && (iswalnum(*c) || *c == '.' || *c == '-' || *c == '_')) ? *c : '_'); t[n] = 0; wfmt(out, cap, L"p%d_%ls", i, n ? t : L"root");
}
/* ---- write a .gs ---- */
static int gs_write(const GameE *g, const WCHAR *out) {   /* 1 ok, 0 failed. Written beside the target first, so a failure never destroys an old .gs */
    WCHAR mf[MAX_PATH], tmp[MAX_PATH]; path_join(mf, MAX_PATH, CONFIG_DIR, L"_gamesave.txt"); wfmt(tmp, MAX_PATH, L"%ls.tmp", out);
    WCHAR *tx = (WCHAR *)malloc((800 + 16 * (2 * MAX_PATH + 60)) * sizeof(WCHAR)); wfmt(tx, 400, L"FilesGameSave=1\nname=%ls\n", g->name);
    WCHAR iconent[40] = L""; if (g->icon && g->icon[0]) { WCHAR l[MAX_PATH + 20]; wfmt(l, MAX_PATH + 20, L"icon=%ls\n", g->icon); lstrcatW(tx, l);
        const WCHAR *ex = PathFindExtensionW(g->icon); WIN32_FILE_ATTRIBUTE_DATA ad; if (ext_in(ex, L".png.jpg.jpeg.bmp.gif.ico.webp.tif.tiff.jfif.") && GetFileAttributesExW(g->icon, GetFileExInfoStandard, &ad) && ad.nFileSizeHigh == 0 && ad.nFileSizeLow < (4u << 20)) { wfmt(iconent, 40, L"icon%ls", ex); wfmt(l, 80, L"iconfile=%ls\n", iconent); lstrcatW(tx, l); } }
    for (int i = 0; i < g->np; i++) { if (!path_exists(g->p[i])) continue; WCHAR en0[100]; gs_entname(i, g->p[i], en0, 100); WCHAR line[2 * MAX_PATH + 140]; wfmt(line, 2 * MAX_PATH + 140, L"path=%ls|%ls\n", g->p[i], en0); lstrcatW(tx, line); }
    int bl = WideCharToMultiByte(CP_UTF8, 0, tx, -1, NULL, 0, NULL, NULL); char *ub = (char *)malloc(bl + 1); WideCharToMultiByte(CP_UTF8, 0, tx, -1, ub, bl, NULL, NULL); free(tx);
    HANDLE mh = CreateFileW(mf, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (mh == INVALID_HANDLE_VALUE) { free(ub); return 0; } DWORD w = 0; WriteFile(mh, ub, bl > 0 ? bl - 1 : 0, &w, NULL); CloseHandle(mh); free(ub);
    WCHAR par[MAX_PATH + 2]; parent_of(out, par); if (par[0] && !dir_exists(par)) SHCreateDirectoryExW(NULL, par, NULL);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) { DeleteFileW(mf); return 0; }
    int pgs; { u64 kb = 0, cnt = 0; for (int i = 0; i < g->np; i++) if (path_exists(g->p[i])) tree_scan(g->p[i], 0, &kb, &cnt, 0); pgs = pg_begin_sync(L"Backing up game save", (LONG)(kb ? kb : 1)); }
    CompCtx c; memset(&c, 0, sizeof c); ZW z; Sink sk = { fsink_write, h }; zw_init(&z, sk); z.level = 1; c.z = &z; c.mode = 0; comp_add(&c, mf, "_gamesave.txt", 0, 0);
    if (iconent[0]) { char rel[80]; WideCharToMultiByte(CP_UTF8, 0, iconent, -1, rel, 80, NULL, NULL); comp_add(&c, g->icon, rel, 0, 0); }
    for (int i = 0; i < g->np; i++) { if (!path_exists(g->p[i])) continue; WCHAR en[300]; gs_entname(i, g->p[i], en, 300); char rel[700]; WideCharToMultiByte(CP_UTF8, 0, en, -1, rel, 700, NULL, NULL); comp_add(&c, g->p[i], rel, dir_exists(g->p[i]), 0); }
    int ok = zw_finish(&z) == 0; CloseHandle(h); DeleteFileW(mf);
    if (ok) ok = MoveFileExW(tmp, out, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0; if (!ok) DeleteFileW(tmp);
    if (pgs) pg_sync_end(c.skipped ? L"Game save backup finished" : NULL); return ok;
}

/* ---- Add game window ---- */
static struct { WCHAR icon[MAX_PATH], name[128], dir[MAX_PATH]; WCHAR *p[16]; int np; } g_ga;
static void ga_build(Dlg *d) {
    WCHAR b[MAX_PATH + 120]; dlg_head(d, L"New game");
    wfmt(b, MAX_PATH + 120, L"Icon (.exe or an image, optional):  %ls", g_ga.icon[0] ? g_ga.icon : L"(none) - click to choose"); dlg_btn(d, 1, b);
    wfmt(b, MAX_PATH + 120, L"Game name:  %ls", g_ga.name[0] ? g_ga.name : L"(click to type)"); dlg_btn(d, 2, b);
    dlg_head(d, L"Game save / progress (optional)"); dlg_btn(d, 3, L"Choose save folder..."); dlg_btn(d, 4, L"Choose save file(s)...");
    for (int i = 0; i < g_ga.np; i++) dlg_item(d, 300 + i, base_name(g_ga.p[i]), g_ga.p[i], 0); if (g_ga.np) dlg_note(d, L"Click an entry to remove it.");
    dlg_head(d, L".gs file"); wfmt(b, MAX_PATH + 120, L"Save the .gs file in:  %ls   (click to change)", g_ga.dir); dlg_btn(d, 6, b);
}
static void ga_defaults(void) {
    if (!g_ga.name[0]) { if (g_ga.icon[0] && ext_in(PathFindExtensionW(g_ga.icon), L".exe.")) { scpy(g_ga.name, 128, base_name(g_ga.icon)); WCHAR *e = PathFindExtensionW(g_ga.name); if (*e) *e = 0; }
        else if (g_ga.np) { const WCHAR *b = base_name(g_ga.p[0]); if (dir_exists(g_ga.p[0])) scpy(g_ga.name, 128, b); else { WCHAR par[MAX_PATH]; parent_of(g_ga.p[0], par); scpy(g_ga.name, 128, base_name(par)); } } }
}
static int ga_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id; HWND ow = g_dlg_top ? g_dlg_top : S.hwnd;
    if (id == 1) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = ow; o.lpstrFilter = L"Game icon (exe or image)\0*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp;*.tif;*.tiff;*.jfif;*.exe;*.dll;*.icl\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the game's icon (.exe or image)"; if (fm_getopen_icon(&o)) { scpy(g_ga.icon, MAX_PATH, f); ga_defaults(); } }
    else if (id == 2) { WCHAR n[128]; scpy(n, 128, g_ga.name); if (fm_input(L"Game name", L"Name of the game:", n, 128) && n[0]) { game_clean_name(n); scpy(g_ga.name, 128, n); } }
    else if (id == 3) { WCHAR f[MAX_PATH]; if (game_folder_dialog(L"Choose the game's save / progress folder", f) && g_ga.np < 16 && !game_has(g_ga.p, g_ga.np, f)) { g_ga.p[g_ga.np++] = wdup(f); ga_defaults(); } }
    else if (id == 4) { WCHAR *buf = (WCHAR *)calloc(32768, sizeof(WCHAR)); OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = ow; o.lpstrFilter = L"All files\0*.*\0"; o.lpstrFile = buf; o.nMaxFile = 32768; o.Flags = OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the game's save file(s)";
        if (fm_getopen(&o)) { WCHAR *first = buf; size_t l1 = lstrlenW(first); if (first[l1 + 1] == 0) { if (g_ga.np < 16 && !game_has(g_ga.p, g_ga.np, first)) g_ga.p[g_ga.np++] = wdup(first); }
            else { WCHAR *nm = first + l1 + 1; while (*nm && g_ga.np < 16) { WCHAR full[MAX_PATH]; path_join(full, MAX_PATH, first, nm); if (!game_has(g_ga.p, g_ga.np, full)) g_ga.p[g_ga.np++] = wdup(full); nm += lstrlenW(nm) + 1; } } ga_defaults(); } free(buf); }
    else if (id >= 300 && id < 316) { int i = id - 300; if (i < g_ga.np) { free(g_ga.p[i]); for (int k = i; k < g_ga.np - 1; k++) g_ga.p[k] = g_ga.p[k + 1]; g_ga.np--; } }
    else if (id == 6) { WCHAR f[MAX_PATH]; if (game_folder_dialog(L"Folder for the .gs files", f)) scpy(g_ga.dir, MAX_PATH, f); }
    return 0;
}
static void game_add(void) {
    memset(&g_ga, 0, sizeof g_ga); gs_folder(g_ga.dir);
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Add game"); d.w = px(700); d.h = px(560); d.build = ga_build; d.act = ga_act; dlg_foot(&d, 90, L"OK", 1); dlg_foot(&d, 91, L"Cancel", 0); int rc = dlg_run(&d);
    if (rc == 90) {
        ga_defaults(); if (!g_ga.name[0]) scpy(g_ga.name, 128, L"Game"); game_clean_name(g_ga.name); WCHAR base[128]; scpy(base, 128, g_ga.name); for (int k = 2; game_find(g_ga.name) >= 0 && k < 200; k++) wfmt(g_ga.name, 128, L"%ls (%d)", base, k);
        WCHAR fn[160], out[MAX_PATH]; wfmt(fn, 160, L"%ls.gs", g_ga.name); path_join(out, MAX_PATH, g_ga.dir, fn); int go = 1;
        if (path_exists(out)) { WCHAR io[200], in[200]; file_info_str(out, io, 200); scpy(in, 200, L"New game card"); int ap = 0; int r = conflict_dialog(fn, io, in, 0, &ap); if (r == 1) DeleteFileW(out); else if (r == 2) unique_new(g_ga.dir, g_ga.name, L".gs", out, MAX_PATH); else go = 0; }
        if (go) {
            GameE g; memset(&g, 0, sizeof g); g.name = g_ga.name; g.icon = g_ga.icon[0] ? g_ga.icon : NULL; g.np = g_ga.np; for (int i = 0; i < g_ga.np; i++) g.p[i] = g_ga.p[i];
            HCURSOR oc = SetCursor(LoadCursor(NULL, IDC_WAIT)); int ok = gs_write(&g, out); SetCursor(oc);
            if (ok) { game_set(-1, g_ga.name, g_ga.icon, out, g_ga.p, g_ga.np); scpy(C.gs_dir, MAX_PATH, g_ga.dir); cfg_save(); cicons_flush(); if (!wcscmp(curtab()->path, L"::games")) reload(0); WCHAR m[MAX_PATH + 60]; wfmt(m, MAX_PATH + 60, L"Saved %ls", out); toast(m); }
            else fm_msgbox(L"The .gs file could not be written. Check the folder and free space.", L"Add game", MB_OK | MB_ICONWARNING);
        }
    }
    for (int i = 0; i < g_ga.np; i++) free(g_ga.p[i]); memset(&g_ga, 0, sizeof g_ga);
}

/* add more save folders / files to an existing game */
static void game_add_paths(int idx) {
    if (idx < 0 || idx >= C.games.n) return; int r = fm_msgbox(L"What should be added?\n\nYes = a save folder\nNo = one or more save files\nCancel = stop", L"Add save location", MB_YESNOCANCEL | MB_ICONQUESTION); if (r == IDCANCEL) return;
    WCHAR *np_[16]; int nn = 0;
    if (r == IDYES) { WCHAR f[MAX_PATH]; if (!game_folder_dialog(L"Choose the game's save folder", f)) return; np_[nn++] = wdup(f); }
    else { WCHAR *buf = (WCHAR *)calloc(32768, sizeof(WCHAR)); OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"All files\0*.*\0"; o.lpstrFile = buf; o.nMaxFile = 32768; o.Flags = OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!fm_getopen(&o)) { free(buf); return; } WCHAR *first = buf; size_t l1 = lstrlenW(first); if (first[l1 + 1] == 0) np_[nn++] = wdup(first); else { WCHAR *nm = first + l1 + 1; while (*nm && nn < 16) { WCHAR full[MAX_PATH]; path_join(full, MAX_PATH, first, nm); np_[nn++] = wdup(full); nm += lstrlenW(nm) + 1; } } free(buf); }
    GameE g; game_parse(C.games.v[idx], &g); WCHAR *all[16]; int na = 0; for (int i = 0; i < g.np; i++) all[na++] = g.p[i]; for (int i = 0; i < nn && na < 16; i++) if (!game_has(all, na, np_[i])) all[na++] = np_[i];
    WCHAR nm[128]; scpy(nm, 128, g.name); game_set(idx, nm, g.icon, g.gs, all, na); game_free(&g); for (int i = 0; i < nn; i++) free(np_[i]); cfg_save(); reload(0); toast(L"Save location added - use Backup saves to update the .gs file");
}
static void game_rename(int idx, const WCHAR *nn) {
    if (idx < 0 || idx >= C.games.n) return; WCHAR nm[128]; scpy(nm, 128, nn); game_clean_name(nm); if (!nm[0]) return; int o = game_find(nm); if (o >= 0 && o != idx) { toast(L"A game with that name already exists"); return; }
    GameE g; game_parse(C.games.v[idx], &g); game_set(idx, nm, g.icon, g.gs, g.p, g.np); game_free(&g); cfg_save(); reload(0);
}
static void game_set_icon(int idx) {
    if (idx < 0 || idx >= C.games.n) return; WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Game icon (exe or image)\0*.exe;*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp;*.tif;*.tiff;*.jfif\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the game's icon";
    if (!fm_getopen_icon(&o)) return; GameE g; game_parse(C.games.v[idx], &g); WCHAR nm[128]; scpy(nm, 128, g.name); game_set(idx, nm, f, g.gs, g.p, g.np); game_free(&g); cfg_save(); cicons_flush(); reload(0);
}
static void game_remove(void) {
    int idx[256]; int n = game_pick_sel(idx, 256); if (!n) { toast(L"Select a game first"); return; }
    if (C.confirm_ops) { WCHAR m[200]; wfmt(m, 200, n == 1 ? L"Remove this game from the list?\nSave files and .gs files are not deleted." : L"Remove %d games from the list?\nSave files and .gs files are not deleted.", n); if (fm_msgbox(m, L"Remove game", MB_YESNO | MB_ICONQUESTION) != IDYES) return; }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (idx[j] > idx[i]) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    for (int i = 0; i < n; i++) if (idx[i] >= 0 && idx[i] < C.games.n) sl_del(&C.games, idx[i]); cfg_save(); reload(0); toast(L"Removed from the list");
}

/* ---- backup a new save into a .gs (New file or replace the Old one) ---- */
static int gs_backup_one(const GameE *g, int idx, int choice /* 0 ask, 1 new, 2 old */, WCHAR *outp) {
    WCHAR out[MAX_PATH]; int have_old = g->gs && g->gs[0] && path_exists(g->gs);
    if (choice == 0 && have_old) { WCHAR m[MAX_PATH + 240]; wfmt(m, MAX_PATH + 240, L"Back up the new save of \"%ls\".\n\nNew = create another .gs file\nOld = replace the opened/previous .gs:\n%ls", g->name, g->gs); choice = fm_choice3(L"Backup new save", m, L"New .gs", L"Old (replace)", L"Cancel"); if (choice == 3) return -1; }
    if (!have_old && choice != 1) choice = 1;
    if (choice == 2) scpy(out, MAX_PATH, g->gs);
    else { WCHAR dir[MAX_PATH], st[32], nm[128], fn[200]; if (g->gs && g->gs[0]) parent_of(g->gs, dir); else gs_folder(dir); if (!dir[0] || !dir_exists(dir)) gs_folder(dir); game_stamp(st, 32); scpy(nm, 128, g->name); game_clean_name(nm); wfmt(fn, 200, L"%ls_%ls.gs", nm, st);
        OPENFILENAMEW o; WCHAR f[MAX_PATH]; path_join(f, MAX_PATH, dir, fn); memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"Game save (*.gs)\0*.gs\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.lpstrDefExt = L"gs"; o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Save the new .gs file as"; o.lpstrInitialDir = dir;
        if (!fm_getsave(&o)) return -1; scpy(out, MAX_PATH, f); }
    HCURSOR oc = SetCursor(LoadCursor(NULL, IDC_WAIT)); int ok = gs_write(g, out); SetCursor(oc); if (!ok) return 0; if (outp) scpy(outp, MAX_PATH, out);
    if (idx >= 0 && idx < C.games.n) { WCHAR nm[128]; scpy(nm, 128, g->name); game_set(idx, nm, g->icon, out, (WCHAR *const *)g->p, g->np); cfg_save(); } return 1;
}
static void game_backup(int all) {
    int idx[256]; int n = 0; if (all) { for (int k = 0; k < C.games.n && n < 256; k++) idx[n++] = k; } else n = game_pick_sel(idx, 256);
    if (!n) { toast(all ? L"No games yet - use Add game" : L"Select a game first"); return; }
    int choice = 0; if (n > 1) { int anyold = 0; for (int i = 0; i < n; i++) { GameE g; game_parse(C.games.v[idx[i]], &g); if (g.gs && path_exists(g.gs)) anyold = 1; game_free(&g); }
        if (anyold) { int r = fm_choice3(L"Backup all saves", L"Back up the saves of the selected games.\n\nNew = create a new .gs file for each game (in the .gs folder)\nOld = replace each game's existing .gs file", L"New .gs files", L"Old (replace)", L"Cancel"); if (r == 3) return; choice = r; } else choice = 1; }
    int good = 0, bad = 0;
    for (int i = 0; i < n; i++) {
        if (idx[i] < 0 || idx[i] >= C.games.n) continue; GameE g; game_parse(C.games.v[idx[i]], &g); int has = 0; for (int k = 0; k < g.np; k++) if (path_exists(g.p[k])) has = 1;
        if (!has) { bad++; game_free(&g); continue; }
        int r; if (n > 1) { WCHAR dir[MAX_PATH], st[32], nm[128], fn[200], out[MAX_PATH]; int old = choice == 2 && g.gs && path_exists(g.gs); if (old) scpy(out, MAX_PATH, g.gs); else { if (g.gs && g.gs[0]) parent_of(g.gs, dir); else gs_folder(dir); if (!dir_exists(dir)) gs_folder(dir); game_stamp(st, 32); scpy(nm, 128, g.name); game_clean_name(nm); wfmt(fn, 200, L"%ls_%ls.gs", nm, st); path_join(out, MAX_PATH, dir, fn); }
            r = gs_write(&g, out); if (r) { WCHAR nn[128]; scpy(nn, 128, g.name); game_set(idx[i], nn, g.icon, out, g.p, g.np); } }
        else r = gs_backup_one(&g, idx[i], 0, NULL);
        if (r > 0) good++; else if (r == 0) bad++; game_free(&g);
    }
    cfg_save(); if (!wcscmp(curtab()->path, L"::games")) reload(0); WCHAR m[200];
    if (bad) { wfmt(m, 200, L"%d backup(s) saved, %d skipped or failed (save location missing or not writable).", good, bad); fm_msgbox(m, L"Game backup", MB_OK | MB_ICONWARNING); } else if (good) { wfmt(m, 200, good == 1 ? L".gs saved" : L"%d .gs files saved", good); toast(m); }
}

/* ---- open a .gs: Backup New Save / Restore Save / Cancel ---- */
typedef struct { WCHAR name[128], icon[MAX_PATH], iconfile[64]; WCHAR orig[16][MAX_PATH], ent[16][300]; int np; } GsMan;
static int gs_manifest(const WCHAR *stage, GsMan *m) {
    memset(m, 0, sizeof *m); WCHAR mf[MAX_PATH]; path_join(mf, MAX_PATH, stage, L"_gamesave.txt"); HANDLE h = CreateFileW(mf, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0; char *b = (char *)calloc(1, 131073); ReadFile(h, b, 131072, &got, NULL); CloseHandle(h); int wl = MultiByteToWideChar(CP_UTF8, 0, b, -1, NULL, 0); WCHAR *w = (WCHAR *)calloc(wl + 2, sizeof(WCHAR)); MultiByteToWideChar(CP_UTF8, 0, b, -1, w, wl); free(b); int ok = 0;
    if (wcsstr(w, L"FilesGameSave=1")) { ok = 1; WCHAR *ln = w; while (ln && *ln) { WCHAR *nl = wcschr(ln, '\n'); if (nl) *nl = 0; int l = lstrlenW(ln); if (l && ln[l - 1] == '\r') ln[l - 1] = 0;
            if (!wcsncmp(ln, L"name=", 5)) scpy(m->name, 128, ln + 5); else if (!wcsncmp(ln, L"icon=", 5)) scpy(m->icon, MAX_PATH, ln + 5); else if (!wcsncmp(ln, L"iconfile=", 9)) scpy(m->iconfile, 64, ln + 9);
            else if (!wcsncmp(ln, L"path=", 5) && m->np < 16) { WCHAR *bar = wcsrchr(ln + 5, '|'); if (bar) { *bar = 0; scpy(m->orig[m->np], MAX_PATH, ln + 5); scpy(m->ent[m->np], 300, bar + 1); m->np++; } } ln = nl ? nl + 1 : NULL; } }
    free(w); return ok;
}
static int gs_force_copy(const WCHAR *src, const WCHAR *dst) {   /* overwrite everything, including read-only files; folders are merged */
    DWORD a = GetFileAttributesW(src); if (a == INVALID_FILE_ATTRIBUTES) return 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY) { if (!CreateDirectoryW(dst, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0; WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, src, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); int ok = 1; if (h == INVALID_HANDLE_VALUE) return 1;
        do { if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; WCHAR s2[MAX_PATH], d2[MAX_PATH]; path_join(s2, MAX_PATH, src, fd.cFileName); path_join(d2, MAX_PATH, dst, fd.cFileName); if (!gs_force_copy(s2, d2)) ok = 0; } while (FindNextFileW(h, &fd)); FindClose(h); return ok; }
    return copy_tree(src, dst);   /* replaces files (read-only too), shows progress and reports errors */
}
static struct { WCHAR name[128], file[MAX_PATH]; int np; WCHAR first[MAX_PATH]; } g_go;
static void go_build(Dlg *d) {
    WCHAR b[MAX_PATH + 60], t[64]; dlg_head(d, L"Game save file"); dlg_kv(d, L"Game", g_go.name[0] ? g_go.name : L"(unnamed)"); dlg_kv(d, L"File", base_name(g_go.file));
    WIN32_FILE_ATTRIBUTE_DATA ad; if (GetFileAttributesExW(g_go.file, GetFileExInfoStandard, &ad)) { fmt_date(&ad.ftLastWriteTime, t, 64); dlg_kv(d, L"Saved on", t); }
    wfmt(b, MAX_PATH + 60, L"%d save location%ls%ls%ls", g_go.np, g_go.np == 1 ? L"" : L"s", g_go.np ? L":  " : L"", g_go.first); dlg_kv(d, L"Contains", b);
    dlg_note(d, L"Restore Save puts the saved progress back into its original folder (existing files are replaced). Backup New Save stores your current progress in a new or in this .gs file.");
}
static int go_act(Dlg *d, Row *r, int id) { (void)d; if (r) return 0; return id; }
static void gs_open(const WCHAR *file) {
    if (!path_exists(file)) { toast(L"The .gs file was not found"); return; }
    WCHAR stage[MAX_PATH]; path_join(stage, MAX_PATH, CONFIG_DIR, L"game_stage"); delete_tree(stage); CreateDirectoryW(stage, NULL); HCURSOR oc = SetCursor(LoadCursor(NULL, IDC_WAIT));
    WCHAR msg[200] = L""; int exok = ex_own(file, stage, L"Reading game save", msg); SetCursor(oc);
    GsMan *m = (GsMan *)calloc(1, sizeof *m);
    if (!gs_manifest(stage, m)) { WCHAR q[400]; if (!exok) wfmt(q, 400, L"The game save could not be read:\n%ls\n\n%ls", msg[0] ? msg : L"unknown error", file); else scpy(q, 400, L"This is not a valid Files .gs game save (the list of saved locations is missing)."); fm_msgbox(q, L"Game save", MB_OK | MB_ICONWARNING); free(m); delete_tree(stage); return; }
    if (!m->name[0]) { scpy(m->name, 128, base_name(file)); WCHAR *e = PathFindExtensionW(m->name); if (*e) *e = 0; }
    /* an icon that only exists inside the .gs is unpacked next to the settings */
    if (m->iconfile[0] && (!m->icon[0] || !path_exists(m->icon))) { WCHAR src[MAX_PATH], dd[MAX_PATH], dst[MAX_PATH]; path_join(src, MAX_PATH, stage, m->iconfile); path_join(dd, MAX_PATH, CONFIG_DIR, L"game_icons"); CreateDirectoryW(dd, NULL); WCHAR nm[160]; scpy(nm, 160, m->name); game_clean_name(nm); WCHAR fn[260]; wfmt(fn, 260, L"%ls%ls", nm, PathFindExtensionW(m->iconfile)); path_join(dst, MAX_PATH, dd, fn); if (CopyFileW(src, dst, FALSE)) scpy(m->icon, MAX_PATH, dst); }
    scpy(g_go.name, 128, m->name); scpy(g_go.file, MAX_PATH, file); g_go.np = m->np; scpy(g_go.first, MAX_PATH, m->np ? m->orig[0] : L"");
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Game save"); d.w = px(680); d.h = px(420); d.build = go_build; d.act = go_act; dlg_foot(&d, 1, L"Backup New Save", 0); dlg_foot(&d, 2, L"Restore Save", 1); dlg_foot(&d, 3, L"Cancel", 0); int rc = dlg_run(&d);
    if (rc == 2) {   /* restore */
        if (!m->np) { fm_msgbox(L"This .gs file has no saved progress to restore (it only holds the game's name and icon).", L"Restore Save", MB_OK | MB_ICONINFORMATION); goto done; }
        int go = 1; if (C.gs_confirm) { WCHAR q[MAX_PATH + 300]; wfmt(q, MAX_PATH + 300, L"Restore the saved progress of \"%ls\"?\n\nIt will be copied into:\n%ls%ls\n\nExisting files there will be REPLACED.", m->name, m->orig[0], m->np > 1 ? L"\n(and the other saved locations)" : L""); go = fm_msgbox(q, L"Restore Save", MB_OKCANCEL | MB_ICONWARNING) == IDOK; }
        if (go) {
            int ok = 0, bad = 0; oc = SetCursor(LoadCursor(NULL, IDC_WAIT)); int pgs; { u64 kb = 0, cnt = 0; for (int i = 0; i < m->np; i++) { WCHAR s0[MAX_PATH]; path_join(s0, MAX_PATH, stage, m->ent[i]); tree_scan(s0, 0, &kb, &cnt, 0); } pgs = pg_begin_sync(L"Restoring game save", (LONG)(kb ? kb : 1)); }
            for (int i = 0; i < m->np; i++) { WCHAR src[MAX_PATH], t[MAX_PATH + 4]; path_join(src, MAX_PATH, stage, m->ent[i]); if (!path_exists(src)) { bad++; continue; } int isd = dir_exists(src); if (isd) { wfmt(t, MAX_PATH + 4, L"%ls\\", m->orig[i]); ensure_dirs(t); } else { scpy(t, MAX_PATH + 4, m->orig[i]); ensure_dirs(t); }
                if (gs_force_copy(src, m->orig[i])) ok++; else bad++; }
            SetCursor(oc); int rep = 0; if (pgs) { pg_end(); if (g_pg.errs > 0) { pg_report(L"Game save restore: some files could not be written"); rep = 1; } }
            { int gi = game_find(m->name); WCHAR *ps[16]; for (int i = 0; i < m->np; i++) ps[i] = m->orig[i]; WCHAR nn[128]; scpy(nn, 128, m->name); if (gi >= 0) { GameE g; game_parse(C.games.v[gi], &g); game_set(gi, nn, m->icon[0] ? m->icon : g.icon, file, g.np ? g.p : ps, g.np ? g.np : m->np); game_free(&g); } else game_set(-1, nn, m->icon, file, ps, m->np); cfg_save(); cicons_flush(); if (!wcscmp(curtab()->path, L"::games")) reload(0); }
            if (bad && rep) {} else if (bad) { WCHAR q[260]; wfmt(q, 260, ok ? L"%d location(s) restored, %d could not be restored (missing in the .gs, or not writable - is the game running or the drive missing?)." : L"Nothing was restored: %d location(s) could not be written (is the game running or the drive missing?) or are missing in the .gs.", ok ? ok : bad, bad); fm_msgbox(q, L"Restore Save", MB_OK | MB_ICONWARNING); } else toast(L"Game save restored");
        }
    } else if (rc == 1) {   /* backup a new save */
        GameE g; memset(&g, 0, sizeof g); g.name = m->name; g.icon = m->icon[0] ? m->icon : NULL; g.gs = (WCHAR *)file; g.np = 0; int has = 0; for (int i = 0; i < m->np; i++) { g.p[g.np++] = m->orig[i]; if (path_exists(m->orig[i])) has = 1; }
        if (!has) fm_msgbox(L"None of this game's save locations exist on this PC right now, so there is nothing new to back up.", L"Backup New Save", MB_OK | MB_ICONWARNING);
        else { int gi = game_find(m->name); WCHAR outp[MAX_PATH] = L""; int r = gs_backup_one(&g, gi, 0, outp); if (r > 0) { if (gi < 0) { WCHAR nn[128]; scpy(nn, 128, m->name); game_set(-1, nn, m->icon, outp, g.p, g.np); cfg_save(); } cicons_flush(); if (!wcscmp(curtab()->path, L"::games")) reload(0); toast(L"New save backed up"); } else if (r == 0) fm_msgbox(L"The .gs file could not be written.", L"Backup New Save", MB_OK | MB_ICONWARNING); }
    }
done:
    free(m); delete_tree(stage);
}
static void game_restore(void) {   /* menu: choose a .gs (or older .zip) and open it */
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Game save (*.gs;*.zip)\0*.gs;*.zip\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose a .gs game save";
    WCHAR sd[MAX_PATH]; gs_folder(sd); o.lpstrInitialDir = sd; if (fm_getopen(&o)) gs_open(f);
}
static void game_open_gs(void) {   /* the selected game's own .gs */
    int gi[2]; if (game_pick_sel(gi, 2) < 1) { toast(L"Select a game first"); return; } GameE g; game_parse(C.games.v[gi[0]], &g); WCHAR f[MAX_PATH] = L""; if (g.gs) scpy(f, MAX_PATH, g.gs); game_free(&g);
    if (f[0] && path_exists(f)) gs_open(f); else { toast(L"No .gs yet - creating one with Backup"); game_backup(0); }
}
static int gs_assoc_ok(void) {   /* is .gs already registered to THIS exe? */
    WCHAR exe[MAX_PATH], want[MAX_PATH + 20], got[MAX_PATH + 40] = L""; GetModuleFileNameW(NULL, exe, MAX_PATH); wfmt(want, MAX_PATH + 20, L"\"%ls\" \"%%1\"", exe); DWORD n = sizeof got - 2; HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\FilesGameSave\\shell\\open\\command", 0, KEY_READ, &k) != ERROR_SUCCESS) return 0; RegQueryValueExW(k, NULL, NULL, NULL, (BYTE *)got, &n); RegCloseKey(k); if (lstrcmpiW(got, want)) return 0;
    got[0] = 0; n = sizeof got - 2; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\FilesWinlatorBackup\\shell\\open\\command", 0, KEY_READ, &k) != ERROR_SUCCESS) return 0; RegQueryValueExW(k, NULL, NULL, NULL, (BYTE *)got, &n); RegCloseKey(k); if (lstrcmpiW(got, want)) return 0;
    got[0] = 0; n = sizeof got - 2; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\FilesAppBackup\\shell\\open\\command", 0, KEY_READ, &k) != ERROR_SUCCESS) return 0; RegQueryValueExW(k, NULL, NULL, NULL, (BYTE *)got, &n); RegCloseKey(k); return !lstrcmpiW(got, want);
}
static int gs_associate_quiet(void);
static void gs_associate(void) { if (gs_associate_quiet()) toast(L".gs, .wcb and .fmb files now open with Files"); else toast(L"Could not register .gs files"); }
static int gs_associate_quiet(void) {   /* double-clicking a .gs in Windows/Wine opens it with this program */
    WCHAR exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH); HKEY k; WCHAR cmd[MAX_PATH + 20]; wfmt(cmd, MAX_PATH + 20, L"\"%ls\" \"%%1\"", exe); int ok = 1;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.gs", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) { RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)L"FilesGameSave", 28); RegCloseKey(k); } else ok = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\FilesGameSave\\shell\\open\\command", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) { RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)cmd, (lstrlenW(cmd) + 1) * 2); RegCloseKey(k); } else ok = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.wcb", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) { RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)L"FilesWinlatorBackup", 40); RegCloseKey(k); } else ok = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\FilesWinlatorBackup\\shell\\open\\command", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) { RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)cmd, (lstrlenW(cmd) + 1) * 2); RegCloseKey(k); } else ok = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.fmb", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) { RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)L"FilesAppBackup", 30); RegCloseKey(k); } else ok = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\FilesAppBackup\\shell\\open\\command", 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) { RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)cmd, (lstrlenW(cmd) + 1) * 2); RegCloseKey(k); } else ok = 0;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL); return ok;
}
static void game_open_idx(int idx) {   /* Games tab: opening a game opens its .gs (Backup / Restore) */
    if (idx < 0 || idx >= C.games.n) return; GameE g; game_parse(C.games.v[idx], &g); WCHAR f[MAX_PATH] = L"", sv[MAX_PATH] = L""; if (g.gs) scpy(f, MAX_PATH, g.gs); if (g.np) scpy(sv, MAX_PATH, g.p[0]); game_free(&g);
    if (f[0] && path_exists(f)) { gs_open(f); return; }
    if (sv[0] && dir_exists(sv)) { toast(L"No .gs file yet - use Backup New Save"); navigate(sv, 1); return; } toast(L"No .gs file for this game - use Backup New Save");
}

/* ========================================================================== */
/* WINLATOR BACKUP: containers (Z:\home\xuser-N) <-> .wcb files (zip container)   */
/*   C.wlbs entry: "Name|*icon|@file.wcb|version"                                  */
/* ========================================================================== */
typedef struct { int num; WCHAR dir[MAX_PATH]; } WlbC;
static WlbC g_wc[40]; static int g_nwc;
static void wlb_scan(void) {   /* only containers that really have a .wine folder (the running one does not) */
    g_nwc = 0; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(L"Z:\\home\\xuser-*", &fd); if (h == INVALID_HANDLE_VALUE) return;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || wcsncmp(fd.cFileName, L"xuser-", 6)) continue; const WCHAR *d = fd.cFileName + 6; if (!*d) continue; int dig = 1; for (const WCHAR *c = d; *c; c++) if (*c < '0' || *c > '9') dig = 0; if (!dig) continue;
        WCHAR dir[MAX_PATH], w[MAX_PATH]; path_join(dir, MAX_PATH, L"Z:\\home", fd.cFileName); path_join(w, MAX_PATH, dir, L".wine"); if (!dir_exists(w)) continue; if (g_nwc < 40) { g_wc[g_nwc].num = _wtoi(d); scpy(g_wc[g_nwc].dir, MAX_PATH, dir); g_nwc++; } } while (FindNextFileW(h, &fd)); FindClose(h);
    for (int i = 0; i < g_nwc; i++) for (int j = i + 1; j < g_nwc; j++) if (g_wc[j].num < g_wc[i].num) { WlbC t = g_wc[i]; g_wc[i] = g_wc[j]; g_wc[j] = t; }
}
static void wlb_label(int num, WCHAR *o, int cap) { wfmt(o, cap, L"Container %d  (xuser-%d)", num, num); }

/* ---- list entries ---- */
typedef struct { WCHAR *buf, *name, *icon, *file, *ver; } WlbE;
static void wlbe_parse(const WCHAR *e, WlbE *g) {
    memset(g, 0, sizeof *g); g->buf = wdup(e); g->name = g->buf; WCHAR *s = g->buf, *b = wcschr(s, '|'); if (!b) return; *b = 0; s = b + 1;
    while (*s) { WCHAR *nx = wcschr(s, '|'); if (nx) *nx = 0; if (*s == '*') g->icon = s + 1; else if (*s == '@') g->file = s + 1; else if (*s == 'v') g->ver = s + 1; if (!nx) break; s = nx + 1; }
}
static void wlbe_free(WlbE *g) { free(g->buf); memset(g, 0, sizeof *g); }
static int wlb_find_file(const WCHAR *file) { for (int k = 0; k < C.wlbs.n; k++) { WlbE g; wlbe_parse(C.wlbs.v[k], &g); int same = g.file && !lstrcmpiW(g.file, file); wlbe_free(&g); if (same) return k; } return -1; }
static void wlb_set(int idx, const WCHAR *name, const WCHAR *icon, const WCHAR *file, const WCHAR *ver) {
    size_t n = lstrlenW(name) + lstrlenW(icon ? icon : L"") + lstrlenW(file) + lstrlenW(ver ? ver : L"") + 16; WCHAR *s = (WCHAR *)malloc(n * sizeof(WCHAR)); lstrcpyW(s, name);
    if (icon && icon[0]) { lstrcatW(s, L"|*"); lstrcatW(s, icon); } lstrcatW(s, L"|@"); lstrcatW(s, file); if (ver && ver[0]) { lstrcatW(s, L"|v"); lstrcatW(s, ver); }
    if (idx >= 0 && idx < C.wlbs.n) { free(C.wlbs.v[idx]); C.wlbs.v[idx] = s; } else { sl_add(&C.wlbs, s); free(s); }
}
static int wlb_icon_of(int idx, WCHAR *out) { out[0] = 0; if (idx < 0 || idx >= C.wlbs.n) return 0; WlbE g; wlbe_parse(C.wlbs.v[idx], &g); if (g.icon && g.icon[0]) scpy(out, MAX_PATH, g.icon); wlbe_free(&g); return out[0] != 0; }
static void read_wlbs(Tab *t) {
    scan_backups(0);
    for (int k = 0; k < C.wlbs.n; k++) {
        WlbE g; wlbe_parse(C.wlbs.v[k], &g); WIN32_FILE_ATTRIBUTE_DATA d; int ok = g.file && GetFileAttributesExW(g.file, GetFileExInfoStandard, &d); Item *i = tab_add(t); scpy(i->name, 256, g.name); i->ord = k; if (g.file) scpy(i->path, MAX_PATH, g.file);
        if (ok) { i->mt = d.ftLastWriteTime; i->size = ((u64)d.nFileSizeHigh << 32) | d.nFileSizeLow; }
        wfmt(i->type, 64, L"Winlator backup%ls%ls%ls", g.ver ? L" - " : L"", g.ver ? g.ver : L"", ok ? L"" : L" (file missing)"); wlbe_free(&g);
    }
}
static int wlb_pick_sel(int *idx, int max) { Tab *t = curtab(); int n = 0; if (wcscmp(t->path, L"::winlator")) return 0; for (int i = 0; i < t->n && n < max; i++) if (t->it[i].sel) idx[n++] = t->it[i].ord; if (!n) { Item *f = focus_item(t); if (f) idx[n++] = f->ord; } return n; }
static void wlb_remove(void) {
    int idx[256]; int n = wlb_pick_sel(idx, 256); if (!n) { toast(L"Select a backup first"); return; }
    if (C.confirm_ops && fm_msgbox(L"Remove from the list?\nThe .wcb files are not deleted.", L"Winlator backup", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (idx[j] > idx[i]) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    for (int i = 0; i < n; i++) if (idx[i] >= 0 && idx[i] < C.wlbs.n) sl_del(&C.wlbs, idx[i]); cfg_save(); reload(0);
}
static void wlb_rename(int idx, const WCHAR *nn) { if (idx < 0 || idx >= C.wlbs.n) return; WlbE g; wlbe_parse(C.wlbs.v[idx], &g); WCHAR nm[96]; scpy(nm, 96, nn); for (WCHAR *c = nm; *c; c++) if (*c == '|') *c = ' '; wlb_set(idx, nm, g.icon, g.file ? g.file : L"", g.ver); wlbe_free(&g); cfg_save(); reload(0); }
static void wlb_set_icon(int idx) {
    if (idx < 0 || idx >= C.wlbs.n) return; WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Icon (exe or image)\0*.exe;*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp;*.tif;*.tiff;*.jfif\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the backup's icon";
    if (!fm_getopen_icon(&o)) return; WlbE g; wlbe_parse(C.wlbs.v[idx], &g); WCHAR nm[96]; scpy(nm, 96, g.name); wlb_set(idx, nm, f, g.file ? g.file : L"", g.ver); wlbe_free(&g); cfg_save(); cicons_flush(); reload(0);
}

/* ---- manifest ---- */
typedef struct { WCHAR name[96], version[48], icon[MAX_PATH], iconfile[64], date[40]; int nc, cn[40]; u64 files; } WlbMan;
static int wlb_read_man(const WCHAR *file, WlbMan *m) {
    memset(m, 0, sizeof *m); Rd r; FRd f; if (frd_open(&r, &f, file)) return 0; FArc a; if (zip_open(&a, &r)) { CloseHandle(f.h); return 0; } int ok = 0;
    for (int i = 0; i < a.n; i++) if (!_stricmp(a.e[i].name, "_winlator_backup.txt")) { u8 *d = NULL; size_t n = 0; if (!zip_read_entry(&a, i, &d, &n, 1 << 20) && d) { char *b = (char *)calloc(1, n + 2); memcpy(b, d, n); int wl = MultiByteToWideChar(CP_UTF8, 0, b, -1, NULL, 0); WCHAR *w = (WCHAR *)calloc(wl + 2, sizeof(WCHAR)); MultiByteToWideChar(CP_UTF8, 0, b, -1, w, wl); free(b);
            if (wcsstr(w, L"FilesWinlatorBackup=1")) { ok = 1; WCHAR *ln = w; while (ln && *ln) { WCHAR *nl = wcschr(ln, '\n'); if (nl) *nl = 0; int l = lstrlenW(ln); if (l && ln[l - 1] == '\r') ln[l - 1] = 0;
                    if (!wcsncmp(ln, L"name=", 5)) scpy(m->name, 96, ln + 5); else if (!wcsncmp(ln, L"version=", 8)) scpy(m->version, 48, ln + 8); else if (!wcsncmp(ln, L"icon=", 5)) scpy(m->icon, MAX_PATH, ln + 5); else if (!wcsncmp(ln, L"iconfile=", 9)) scpy(m->iconfile, 64, ln + 9); else if (!wcsncmp(ln, L"date=", 5)) scpy(m->date, 40, ln + 5); else if (!wcsncmp(ln, L"container=", 10) && m->nc < 40) m->cn[m->nc++] = _wtoi(ln + 10);
                    ln = nl ? nl + 1 : NULL; } } free(w); free(d); } break; }
    if (ok) { for (int i = 0; i < a.n; i++) if (!a.e[i].isdir && !strncmp(a.e[i].name, "xuser-", 6)) m->files++; } arc_free(&a); CloseHandle(f.h); return ok;
}

/* ---- backup ---- */
static struct { WCHAR name[96], icon[MAX_PATH], file[MAX_PATH], ver[48]; } g_wlb_pend; static volatile LONG g_wlb_running;   /* one Winlator backup / restore at a time (they share a work file and the pending list entry) */
static void wlb_commit_pending(void) {   /* called on the UI thread when a background operation ends */
    if (!g_wlb_pend.file[0]) return; if (path_exists(g_wlb_pend.file)) { int k = wlb_find_file(g_wlb_pend.file); wlb_set(k, g_wlb_pend.name, g_wlb_pend.icon, g_wlb_pend.file, g_wlb_pend.ver); cfg_save(); cicons_flush(); } memset(&g_wlb_pend, 0, sizeof g_wlb_pend);
}
typedef struct { HWND hwnd; WCHAR out[MAX_PATH], name[96], version[48], icon[MAX_PATH]; int n, num[40]; WCHAR dir[40][MAX_PATH]; } WlbJob;
static DWORD WINAPI wlb_thread(LPVOID p) {
    WlbJob *j = (WlbJob *)p; WCHAR msg[200] = L"", mf[MAX_PATH], tmp[MAX_PATH]; int ok = 0; pg_begin(L"Backing up containers", 0); path_join(mf, MAX_PATH, CONFIG_DIR, L"_winlator_backup.txt"); wfmt(tmp, MAX_PATH, L"%ls.tmp", j->out);
    WCHAR *tx = (WCHAR *)malloc((600 + 2 * MAX_PATH + 40 * 20) * sizeof(WCHAR)); SYSTEMTIME st; GetLocalTime(&st); wfmt(tx, 600, L"FilesWinlatorBackup=1\nname=%ls\nversion=%ls\ndate=%04d-%02d-%02d %02d:%02d\n", j->name, j->version, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    WCHAR iconent[40] = L""; if (j->icon[0]) { WCHAR l[MAX_PATH + 20]; wfmt(l, MAX_PATH + 20, L"icon=%ls\n", j->icon); lstrcatW(tx, l); const WCHAR *ex = PathFindExtensionW(j->icon); WIN32_FILE_ATTRIBUTE_DATA ad; if (ext_in(ex, L".png.jpg.jpeg.bmp.gif.ico.webp.tif.tiff.jfif.") && GetFileAttributesExW(j->icon, GetFileExInfoStandard, &ad) && ad.nFileSizeHigh == 0 && ad.nFileSizeLow < (4u << 20)) { wfmt(iconent, 40, L"icon%ls", ex); wfmt(l, 80, L"iconfile=%ls\n", iconent); lstrcatW(tx, l); } }
    for (int i = 0; i < j->n; i++) { WCHAR l[40]; wfmt(l, 40, L"container=%d\n", j->num[i]); lstrcatW(tx, l); }
    int bl = WideCharToMultiByte(CP_UTF8, 0, tx, -1, NULL, 0, NULL, NULL); char *ub = (char *)malloc(bl + 1); WideCharToMultiByte(CP_UTF8, 0, tx, -1, ub, bl, NULL, NULL); free(tx);
    HANDLE mh = CreateFileW(mf, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (mh == INVALID_HANDLE_VALUE) { free(ub); scpy(msg, 200, L"Backup failed: settings folder is not writable"); goto done; } DWORD w = 0; WriteFile(mh, ub, bl > 0 ? bl - 1 : 0, &w, NULL); CloseHandle(mh); free(ub);
    { WCHAR par[MAX_PATH]; parent_of(j->out, par); if (par[0] && !dir_exists(par)) SHCreateDirectoryExW(NULL, par, NULL); }
    { HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) { scpy(msg, 200, L"Backup failed: cannot create the .wcb file"); DeleteFileW(mf); goto done; }
      CompCtx c; memset(&c, 0, sizeof c); ZW z; Sink sk = { fsink_write, h }; zw_init(&z, sk); z.level = 1; c.z = &z; c.mode = 0; c.skip_dosdev = 1; { u64 kb = 0, cnt = 0; for (int i = 0; i < j->n; i++) tree_scan(j->dir[i], 1, &kb, &cnt, 0); pg_total((LONG)(kb ? kb : 1)); }   /* maximum compression */ comp_add(&c, mf, "_winlator_backup.txt", 0, 0);
      if (iconent[0]) { char rel[80]; WideCharToMultiByte(CP_UTF8, 0, iconent, -1, rel, 80, NULL, NULL); comp_add(&c, j->icon, rel, 0, 0); }
      for (int i = 0; i < j->n; i++) { char rel[40]; snprintf(rel, sizeof rel, "xuser-%d", j->num[i]); comp_add(&c, j->dir[i], rel, 1, 0); }
      ok = zw_finish(&z) == 0; CloseHandle(h); DeleteFileW(mf); if (g_pg.cancel) ok = 0;
      if (ok) ok = MoveFileExW(tmp, j->out, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0; if (!ok) DeleteFileW(tmp);
      if (ok) wfmt(msg, 200, L"Created %ls (%d files%ls)", base_name(j->out), c.count, c.skipped ? L", some locked files skipped" : L""); else if (g_pg.cancel) scpy(msg, 200, L"Backup cancelled - no .wcb was created"); else { scpy(msg, 200, L"Backup failed - check the folder and free space"); pg_err(L"Backup failed", j->out, GetLastError()); } }
done:
    { HWND hw = j->hwnd; free(j); g_wlb_running = 0; job_finish(hw, 0, msg); } return 0;
}
static struct { WCHAR name[96], icon[MAX_PATH], dir[MAX_PATH], ver[48]; int sel[40]; } g_wb;
static void wb_build(Dlg *d) {
    WCHAR b[MAX_PATH + 120]; dlg_head(d, L"1. Available containers");
    if (!g_nwc) dlg_note(d, L"No container found. Only containers that have a .wine folder (Z:\\home\\xuser-N\\.wine) are listed - the container that is running now is not.");
    for (int i = 0; i < g_nwc; i++) { WCHAR l[80]; wlb_label(g_wc[i].num, l, 80); dlg_check(d, 10 + i, l, &g_wb.sel[i]); } if (g_nwc) dlg_btn(d, 5, L"Select all / none");
    wfmt(b, MAX_PATH + 120, L"2. .wcb name:  %ls", g_wb.name[0] ? g_wb.name : L"(click to type)"); dlg_btn(d, 1, b);
    wfmt(b, MAX_PATH + 120, L"3. Icon (optional):  %ls", g_wb.icon[0] ? g_wb.icon : L"(none - click to choose)"); dlg_btn(d, 2, b);
    wfmt(b, MAX_PATH + 120, L"4. Save the .wcb file in:  %ls   (click to change)", g_wb.dir); dlg_btn(d, 3, b);
    wfmt(b, MAX_PATH + 120, L"5. Winlator version:  %ls", g_wb.ver[0] ? g_wb.ver : L"(click to type, e.g. Winlator 10.1)"); dlg_btn(d, 4, b);
}
static int wb_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id; HWND ow = g_dlg_top ? g_dlg_top : S.hwnd;
    if (id == 1) { WCHAR n[96]; scpy(n, 96, g_wb.name); if (fm_input(L".wcb name", L"Name of the backup:", n, 96) && n[0]) { game_clean_name(n); scpy(g_wb.name, 96, n); } }
    else if (id == 2) { WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = ow; o.lpstrFilter = L"Icon (exe or image)\0*.exe;*.ico;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp;*.tif;*.tiff;*.jfif;*.exe;*.dll;*.icl\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose the backup's icon (optional)"; if (fm_getopen_icon(&o)) scpy(g_wb.icon, MAX_PATH, f); }
    else if (id == 3) { WCHAR f[MAX_PATH]; if (fm_shell_pick(ow, L"Folder for the .wcb file", f, 1)) scpy(g_wb.dir, MAX_PATH, f); }
    else if (id == 4) { WCHAR n[48]; scpy(n, 48, g_wb.ver); if (fm_input(L"Winlator version", L"Winlator version (text and number):", n, 48)) scpy(g_wb.ver, 48, n); }
    else if (id == 5) { int all = 1; for (int i = 0; i < g_nwc; i++) if (!g_wb.sel[i]) all = 0; for (int i = 0; i < g_nwc; i++) g_wb.sel[i] = !all; }
    else if (id >= 10 && id < 50) { }
    return 0;
}
static void wlb_backup(void) {
    wlb_scan(); memset(&g_wb, 0, sizeof g_wb); scpy(g_wb.name, 96, L"Winlator_Backup"); scpy(g_wb.dir, MAX_PATH, L"D:\\Games\\"); if (!dir_exists(L"D:\\Games")) { WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(L"D:\\*", &fd); if (h == INVALID_HANDLE_VALUE) { WCHAR hd[MAX_PATH]; home_dir(hd); path_join(g_wb.dir, MAX_PATH, hd, L"Games"); } else FindClose(h); }
    if (C.wlb_dir[0]) scpy(g_wb.dir, MAX_PATH, C.wlb_dir);
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Winlator container backup"); d.w = px(720); d.h = px(620); d.build = wb_build; d.act = wb_act; dlg_foot(&d, 90, L"OK", 1); dlg_foot(&d, 91, L"Cancel", 0);
    if (dlg_run(&d) != 90) return; int n = 0; for (int i = 0; i < g_nwc; i++) if (g_wb.sel[i]) n++;
    if (!n) { fm_msgbox(L"Select at least one container.", L"Winlator backup", MB_OK | MB_ICONINFORMATION); return; } if (!g_wb.name[0]) scpy(g_wb.name, 96, L"Winlator_Backup");
    if (fm_msgbox(L"You Can't back-up current running container\n\nNote:-if you want to backup current running container create other new container ", L"Attention", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    if (fm_msgbox(L"are you sure your selected container is not the current running container", L"Attention", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    WCHAR fn[160], out[MAX_PATH]; wfmt(fn, 160, L"%ls.wcb", g_wb.name); path_join(out, MAX_PATH, g_wb.dir, fn);
    if (path_exists(out)) { WCHAR io[200], in[200]; file_info_str(out, io, 200); scpy(in, 200, L"New backup"); int ap = 0; int r = conflict_dialog(fn, io, in, 0, &ap); if (r == 1) DeleteFileW(out); else if (r == 2) unique_new(g_wb.dir, g_wb.name, L".wcb", out, MAX_PATH); else return; }
    if (g_wlb_running) { toast(L"A Winlator backup or restore is already running"); return; } if (!job_acquire()) { return; } g_wlb_running = 1;
    WlbJob *j = (WlbJob *)calloc(1, sizeof *j); j->hwnd = S.hwnd; scpy(j->out, MAX_PATH, out); scpy(j->name, 96, g_wb.name); scpy(j->version, 48, g_wb.ver); scpy(j->icon, MAX_PATH, g_wb.icon);
    for (int i = 0; i < g_nwc && j->n < 40; i++) if (g_wb.sel[i]) { j->num[j->n] = g_wc[i].num; scpy(j->dir[j->n], MAX_PATH, g_wc[i].dir); j->n++; }
    scpy(C.wlb_dir, MAX_PATH, g_wb.dir); cfg_save(); scpy(g_wlb_pend.name, 96, g_wb.name); scpy(g_wlb_pend.icon, MAX_PATH, g_wb.icon); scpy(g_wlb_pend.file, MAX_PATH, out); scpy(g_wlb_pend.ver, 48, g_wb.ver);   /* listed once the .wcb really exists */
    scpy(S.status_msg, 160, L"Backing up containers..."); redraw(); HANDLE h = CreateThread(NULL, 0, wlb_thread, j, 0, NULL); if (h) CloseHandle(h); else { g_wlb_running = 0; job_release(); free(j); }
}

/* ---- restore ---- */
static struct { const WCHAR *note; WCHAR lab[40][120]; int n, sel; } g_pk;
static void pk_build(Dlg *d) { dlg_note(d, g_pk.note); for (int i = 0; i < g_pk.n; i++) dlg_item(d, 100 + i, g_pk.lab[i], g_pk.sel == i ? L"selected" : L"", g_pk.sel == i); }
static int pk_act(Dlg *d, Row *r, int id) { (void)d; if (!r) { if (id == 90 && g_pk.sel < 0) return 0; return id; } if (id >= 100 && id < 140) g_pk.sel = id - 100; return 0; }
static int wlb_pick(const WCHAR *title, const WCHAR *note) {   /* uses g_pk.lab / g_pk.n; returns index or -1 */
    g_pk.note = note; g_pk.sel = g_pk.n == 1 ? 0 : -1; Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, title); d.w = px(620); d.h = px(150 + 40 * (g_pk.n < 8 ? g_pk.n : 8) + 80); d.build = pk_build; d.act = pk_act; dlg_foot(&d, 90, L"OK", 1); dlg_foot(&d, 91, L"Cancel", 0); return dlg_run(&d) == 90 ? g_pk.sel : -1;
}
typedef struct { HWND hwnd; WCHAR file[MAX_PATH], dest[MAX_PATH]; char prefix[24]; } WlbRJob;
static DWORD WINAPI wlb_restore_thread(LPVOID p) {
    WlbRJob *j = (WlbRJob *)p; WCHAR msg[200] = L""; Rd r; FRd f; FArc a; int good = 0, bad = 0, big = 0; size_t pl = strlen(j->prefix); pg_begin(L"Restoring container", 0);
    if (frd_open(&r, &f, j->file)) { scpy(msg, 200, L"Restore failed: cannot open the .wcb file"); pg_err(L"Cannot open", j->file, GetLastError()); goto done; }
    if (zip_open(&a, &r)) { CloseHandle(f.h); scpy(msg, 200, L"Restore failed: the .wcb file is damaged or not a zip"); pg_err(L"Damaged backup", j->file, 0); goto done; }
    { u64 capv = sizeof(void *) > 4 ? 6000000000ull : (700ull << 20); size_t cap = (size_t)capv;
      { u64 tk = 0; for (int i = 0; i < a.n; i++) if (!strncmp(a.e[i].name, j->prefix, pl) && a.e[i].name[pl] == '/') tk += pg_kb(a.e[i].size) + 1; pg_total((LONG)(tk ? tk : 1)); }
      for (int i = 0; i < a.n; i++) {
        if (g_pg.cancel) break; const char *nm = a.e[i].name; if (strncmp(nm, j->prefix, pl) || nm[pl] != '/') continue; const char *rel = nm + pl + 1; if (!*rel || !safe_rel(rel)) continue; if (!_strnicmp(rel, ".wine/dosdevices", 16)) continue;
        int wl = MultiByteToWideChar(CP_UTF8, 0, rel, -1, NULL, 0); WCHAR *wr = (WCHAR *)malloc((wl + 2) * sizeof(WCHAR)); MultiByteToWideChar(CP_UTF8, 0, rel, -1, wr, wl); for (WCHAR *c = wr; *c; c++) if (*c == '/') *c = '\\';
        WCHAR full[MAX_PATH + 8]; path_join(full, MAX_PATH, j->dest, wr); free(wr);
        if (a.e[i].isdir) { WCHAR t[MAX_PATH + 8]; wfmt(t, MAX_PATH + 8, L"%ls\\", full); ensure_dirs(t); CreateDirectoryW(full, NULL); continue; }
        pg_item(base_name(full)); pg_addb(a.e[i].size); pg_add(1);
        if (a.e[i].size > cap) { big++; pg_err(L"Too large to restore in memory (skipped)", full, 0); continue; }
        u8 *d = NULL; size_t n = 0; if (zip_read_entry(&a, i, &d, &n, cap) || (!d && n)) { bad++; free(d); pg_err(L"Cannot read from the backup", full, 0); continue; }
        ensure_dirs(full); if (path_exists(full)) clear_ro(full); if (write_file_w(full, d, n) == 0) good++; else { bad++; pg_err(L"Cannot write", full, GetLastError()); } free(d);
      } }
    arc_free(&a); CloseHandle(f.h);
    if (g_pg.cancel) wfmt(msg, 200, L"Restore cancelled after %d files", good); else if (big || bad) wfmt(msg, 200, L"Restored %d files, %d failed, %d too large for memory (skipped)", good, bad, big); else wfmt(msg, 200, L"Restore finished: %d files into the container", good);
done:
    { HWND hw = j->hwnd; free(j); g_wlb_running = 0; job_finish(hw, 0, msg); } return 0;
}
static struct { WlbMan m; WCHAR file[MAX_PATH]; u64 size; } g_wo;
static void wo_build(Dlg *d) {
    WCHAR b[200]; dlg_head(d, L"Winlator container backup"); dlg_kv(d, L"Name", g_wo.m.name[0] ? g_wo.m.name : base_name(g_wo.file)); dlg_kv(d, L"File", base_name(g_wo.file));
    dlg_kv(d, L"Winlator version", g_wo.m.version[0] ? g_wo.m.version : L"(not given)"); if (g_wo.m.date[0]) dlg_kv(d, L"Backed up on", g_wo.m.date);
    WCHAR cl[200] = L""; for (int i = 0; i < g_wo.m.nc; i++) { WCHAR t[24]; wfmt(t, 24, L"%ls%d", i ? L", " : L"", g_wo.m.cn[i]); lstrcatW(cl, t); } dlg_kv(d, L"Containers inside", cl[0] ? cl : L"?");
    wfmt(b, 200, L"%I64u files, %I64u MB", (unsigned long long)g_wo.m.files, (unsigned long long)(g_wo.size >> 20)); dlg_kv(d, L"Contents", b);
    dlg_note(d, L"Create container before restore: the files are restored INTO an existing container (existing files are replaced). Create a new container in Winlator first, then choose it in the next step.");
}
static int wo_act(Dlg *d, Row *r, int id) { (void)d; if (r) return 0; return id; }
static void wlb_open(const WCHAR *file) {
    if (!path_exists(file)) { toast(L"The .wcb file was not found"); return; }
    scpy(g_wo.file, MAX_PATH, file); HCURSOR oc = SetCursor(LoadCursor(NULL, IDC_WAIT)); int ok = wlb_read_man(file, &g_wo.m); SetCursor(oc);
    if (!ok) { fm_msgbox(L"This is not a valid Files Winlator backup (.wcb).", L"Winlator backup", MB_OK | MB_ICONWARNING); return; }
    WIN32_FILE_ATTRIBUTE_DATA ad; g_wo.size = 0; if (GetFileAttributesExW(file, GetFileExInfoStandard, &ad)) g_wo.size = ((u64)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
    { int k = wlb_find_file(file); if (k < 0) { WCHAR ic[MAX_PATH] = L""; if (g_wo.m.iconfile[0]) { /* icon packed in the .wcb is unpacked next to the settings */ Rd r; FRd f; FArc a; if (!frd_open(&r, &f, file)) { if (!zip_open(&a, &r)) { for (int i = 0; i < a.n; i++) if (!_stricmp(a.e[i].name, "") ) {} for (int i = 0; i < a.n; i++) { WCHAR wn[64]; MultiByteToWideChar(CP_UTF8, 0, a.e[i].name, -1, wn, 64); if (!lstrcmpiW(wn, g_wo.m.iconfile)) { u8 *d = NULL; size_t n = 0; if (!zip_read_entry(&a, i, &d, &n, 4 << 20) && d) { WCHAR dd[MAX_PATH], nm[160]; path_join(dd, MAX_PATH, CONFIG_DIR, L"game_icons"); CreateDirectoryW(dd, NULL); WCHAR cn[96]; scpy(cn, 96, g_wo.m.name); game_clean_name(cn); wfmt(nm, 160, L"wcb_%ls%ls", cn, PathFindExtensionW(wn)); path_join(ic, MAX_PATH, dd, nm); if (write_file_w(ic, d, n) != 0) ic[0] = 0; } free(d); break; } } arc_free(&a); } CloseHandle(f.h); } }
          if (!ic[0] && g_wo.m.icon[0] && path_exists(g_wo.m.icon)) scpy(ic, MAX_PATH, g_wo.m.icon); WCHAR nm[96]; scpy(nm, 96, g_wo.m.name[0] ? g_wo.m.name : base_name(file)); wlb_set(-1, nm, ic, file, g_wo.m.version); cfg_save(); cicons_flush(); if (!wcscmp(curtab()->path, L"::winlator")) reload(0); } }
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Restore Winlator backup"); d.w = px(700); d.h = px(520); d.build = wo_build; d.act = wo_act; dlg_foot(&d, 1, L"Restore", 1); dlg_foot(&d, 2, L"Cancel", 0); if (dlg_run(&d) != 1) return;
    /* which backed-up container (when the file holds several) */
    int srcn = g_wo.m.nc > 0 ? g_wo.m.cn[0] : 0; if (g_wo.m.nc > 1) { g_pk.n = 0; for (int i = 0; i < g_wo.m.nc && i < 40; i++) wlb_label(g_wo.m.cn[i], g_pk.lab[g_pk.n++], 120); int s = wlb_pick(L"Backed-up container", L"This backup holds several containers. Choose the one to restore."); if (s < 0) return; srcn = g_wo.m.cn[s]; }
    if (srcn <= 0) { fm_msgbox(L"The backup does not say which container it holds.", L"Winlator backup", MB_OK | MB_ICONWARNING); return; }
    wlb_scan(); if (!g_nwc) { fm_msgbox(L"No container was found (Z:\\home\\xuser-N\\.wine). Create a container in Winlator first, then restore again.", L"Winlator backup", MB_OK | MB_ICONINFORMATION); return; }
    g_pk.n = 0; for (int i = 0; i < g_nwc; i++) wlb_label(g_wc[i].num, g_pk.lab[g_pk.n++], 120); int s = wlb_pick(L"Restore into which container?", L"Select the container to restore into. All files of the backup replace the files of this container."); if (s < 0) return;
    if (g_wlb_running) { toast(L"A Winlator backup or restore is already running"); return; } if (!job_acquire()) { return; } g_wlb_running = 1;
    WlbRJob *j = (WlbRJob *)calloc(1, sizeof *j); j->hwnd = S.hwnd; scpy(j->file, MAX_PATH, file); scpy(j->dest, MAX_PATH, g_wc[s].dir); snprintf(j->prefix, sizeof j->prefix, "xuser-%d", srcn);
    scpy(S.status_msg, 160, L"Restoring container..."); redraw(); HANDLE h = CreateThread(NULL, 0, wlb_restore_thread, j, 0, NULL); if (h) CloseHandle(h); else { g_wlb_running = 0; job_release(); free(j); }
}
static void wlb_open_idx(int idx) {
    if (idx < 0 || idx >= C.wlbs.n) return; WlbE g; wlbe_parse(C.wlbs.v[idx], &g); WCHAR f[MAX_PATH] = L""; if (g.file) scpy(f, MAX_PATH, g.file); wlbe_free(&g);
    if (f[0] && path_exists(f)) wlb_open(f); else toast(L"The .wcb file is missing");
}
static void wlb_browse(void) {
    WCHAR f[MAX_PATH] = L""; OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = S.hwnd; o.lpstrFilter = L"Winlator backup (*.wcb)\0*.wcb\0All files\0*.*\0"; o.lpstrFile = f; o.nMaxFile = MAX_PATH; o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Choose a .wcb backup"; WCHAR sd[MAX_PATH]; scpy(sd, MAX_PATH, C.wlb_dir[0] ? C.wlb_dir : L"D:\\Games\\"); o.lpstrInitialDir = sd;
    if (fm_getopen(&o)) wlb_open(f);
}

/* ---- open any path given by a shortcut / command line / second instance ---- */
static void reveal_file(const WCHAR *file) {   /* shows the file's folder in Files with the file selected */
    WCHAR par[MAX_PATH]; parent_of(file, par); if (!par[0]) return; Tab *t = curtab(); if (!wieq(t->path, par)) { if (S.ntabs > 0 && t->path[0] == 0 && S.ntabs == 1 && 0) {} navigate(par, 1); t = curtab(); }
    const WCHAR *bn = base_name(file); for (int i = 0; i < t->nv; i++) if (!lstrcmpiW(t->it[t->view[i]].name, bn)) { sel_view(i, 0, 0); ensure_visible(i); break; }
    redraw();
}
static struct { WCHAR file[MAX_PATH]; int icons, shortcuts, settings; u64 size; WCHAR date[40]; } g_fb;
static void fb_build(Dlg *d) {
    WCHAR b[120]; dlg_head(d, L"Files backup"); dlg_kv(d, L"File", base_name(g_fb.file)); if (g_fb.date[0]) dlg_kv(d, L"Saved on", g_fb.date);
    wfmt(b, 120, L"%I64u KB", (unsigned long long)(g_fb.size >> 10)); dlg_kv(d, L"Size", b); dlg_kv(d, L"Settings", g_fb.settings ? L"included" : L"missing");
    wfmt(b, 120, L"%d", g_fb.icons); dlg_kv(d, L"Custom icons / fonts", b); wfmt(b, 120, L"%d", g_fb.shortcuts); dlg_kv(d, L"Shortcuts", b);
    dlg_note(d, L"Restore replaces your current settings, icons, fonts and shortcuts with the ones in this backup. Backup again saves your current settings, icons and shortcuts into a backup file (this file's name is suggested).");
}
static int fb_act(Dlg *d, Row *r, int id) { (void)d; if (r) return 0; return id; }
static void fmb_open(const WCHAR *file) {
    if (!path_exists(file)) { toast(L"The backup file was not found"); return; }
    memset(&g_fb, 0, sizeof g_fb); scpy(g_fb.file, MAX_PATH, file); WIN32_FILE_ATTRIBUTE_DATA ad; if (GetFileAttributesExW(file, GetFileExInfoStandard, &ad)) { g_fb.size = ((u64)ad.nFileSizeHigh << 32) | ad.nFileSizeLow; SYSTEMTIME st; FILETIME lf; FileTimeToLocalFileTime(&ad.ftLastWriteTime, &lf); FileTimeToSystemTime(&lf, &st); wfmt(g_fb.date, 40, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute); }
    { Rd r; FRd f; FArc a; if (!frd_open(&r, &f, file)) { if (!zip_open(&a, &r)) { for (int i = 0; i < a.n; i++) { const char *n = a.e[i].name; if (a.e[i].isdir) continue; if (!_stricmp(n, "settings.json")) g_fb.settings = 1; else if (!_strnicmp(n, "icons/", 6) || !_strnicmp(n, "fonts/", 6) || !_strnicmp(n, "btnicons/", 9)) g_fb.icons++; else if (!_strnicmp(n, "shortcuts/", 10)) g_fb.shortcuts++; } arc_free(&a); } CloseHandle(f.h); } }
    if (!g_fb.settings) { fm_msgbox(L"This is not a Files backup (.fmb): it has no settings.", L"Files backup", MB_OK | MB_ICONWARNING); return; }
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Files backup"); d.w = px(680); d.h = px(460); d.build = fb_build; d.act = fb_act; dlg_foot(&d, 1, L"Restore", 1); dlg_foot(&d, 2, L"Backup again", 0); dlg_foot(&d, 3, L"Cancel", 0);
    int rc = dlg_run(&d); if (rc == 1) backup_full(1, file); else if (rc == 2) backup_full(0, file);
}
static void pkg_open(const WCHAR *file) {
    if (ext_in(file, L".fmb.")) { fmb_open(file); return; }
    if (ext_in(file, L".gs.")) { gs_open(file); return; }
    if (ext_in(file, L".wcb.")) { wlb_open(file); return; }
    if (dir_exists(file)) { new_tab(file); return; }
    reveal_file(file);
}

/* ========================================================================== */
/* AUTO-SCAN for existing backups: .gs (Games) and .wcb (Winlator Backup)       */
/* A background thread looks in the usual folders and the drives; only files    */
/* that carry this program's manifest are listed. Runs when a tab opens.        */
/* ========================================================================== */
typedef struct ScanRec { struct ScanRec *next; int kind; WCHAR file[MAX_PATH], name[128], icon[MAX_PATH], ver[48]; int np; WCHAR orig[16][MAX_PATH]; } ScanRec;
typedef struct { WCHAR dir[24][MAX_PATH]; int nd; HWND hwnd; } ScanJob;
static volatile LONG g_scan_busy; static DWORD g_scan_last;
static int scan_skip_dir(const WCHAR *n) {
    static const WCHAR *sk[] = { L"windows", L"$recycle.bin", L"system volume information", L"program files", L"program files (x86)", L"programdata", L"proc", L"sys", L"dev", L"node_modules", L".git", L"android", L"winsxs", L"appdata", L"lost+found", NULL };
    for (int i = 0; sk[i]; i++) if (!lstrcmpiW(n, sk[i])) return 1; return 0;
}
static void scan_text(char *b, ScanRec *r) {   /* manifest text -> record fields */
    int wl = MultiByteToWideChar(CP_UTF8, 0, b, -1, NULL, 0); WCHAR *w = (WCHAR *)calloc(wl + 2, sizeof(WCHAR)); MultiByteToWideChar(CP_UTF8, 0, b, -1, w, wl); WCHAR *ln = w;
    while (ln && *ln) { WCHAR *nl = wcschr(ln, '\n'); if (nl) *nl = 0; int l = lstrlenW(ln); if (l && ln[l - 1] == '\r') ln[l - 1] = 0;
        if (!wcsncmp(ln, L"name=", 5)) scpy(r->name, 128, ln + 5); else if (!wcsncmp(ln, L"icon=", 5)) scpy(r->icon, MAX_PATH, ln + 5); else if (!wcsncmp(ln, L"version=", 8)) scpy(r->ver, 48, ln + 8);
        else if (r->kind == 1 && !wcsncmp(ln, L"path=", 5) && r->np < 16) { WCHAR *bar = wcsrchr(ln + 5, '|'); if (bar) { *bar = 0; scpy(r->orig[r->np++], MAX_PATH, ln + 5); } }
        ln = nl ? nl + 1 : NULL; }
    free(w);
}
static ScanRec *scan_probe(const WCHAR *file, int kind) {   /* reads only the manifest entry of the zip */
    Rd r; FRd f; if (frd_open(&r, &f, file)) return NULL; FArc a; if (zip_open(&a, &r)) { CloseHandle(f.h); return NULL; } ScanRec *rec = NULL; const char *want = kind == 1 ? "_gamesave.txt" : "_winlator_backup.txt";
    for (int i = 0; i < a.n; i++) if (!_stricmp(a.e[i].name, want)) { u8 *d = NULL; size_t n = 0;
        if (!zip_read_entry(&a, i, &d, &n, 1 << 20) && d) { char *b = (char *)calloc(1, n + 2); memcpy(b, d, n); if (strstr(b, kind == 1 ? "FilesGameSave=1" : "FilesWinlatorBackup=1")) { rec = (ScanRec *)calloc(1, sizeof *rec); rec->kind = kind; scpy(rec->file, MAX_PATH, file); scan_text(b, rec); } free(b); free(d); } break; }
    arc_free(&a); CloseHandle(f.h); return rec;
}
static void scan_dir(const WCHAR *dir, int depth, ScanRec **head, int *budget, DWORD tend) {
    if (depth < 0 || *budget <= 0 || (int)(GetTickCount() - tend) > 0) return; WCHAR pat[MAX_PATH]; path_join(pat, MAX_PATH, dir, L"*"); WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd); if (h == INVALID_HANDLE_VALUE) return;
    do { if (--(*budget) <= 0) break; if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue; WCHAR c[MAX_PATH]; if (lstrlenW(dir) + lstrlenW(fd.cFileName) + 2 >= MAX_PATH) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || scan_skip_dir(fd.cFileName)) continue; path_join(c, MAX_PATH, dir, fd.cFileName); scan_dir(c, depth - 1, head, budget, tend); }
        else { const WCHAR *e = PathFindExtensionW(fd.cFileName); int kind = !lstrcmpiW(e, L".gs") ? 1 : !lstrcmpiW(e, L".wcb") ? 2 : 0; if (!kind || (!fd.nFileSizeHigh && fd.nFileSizeLow < 200)) continue;
            path_join(c, MAX_PATH, dir, fd.cFileName); ScanRec *r = scan_probe(c, kind); if (r) { r->next = *head; *head = r; } }
    } while (FindNextFileW(h, &fd)); FindClose(h);
}
static DWORD WINAPI scan_thread(LPVOID p) {
    ScanJob *j = (ScanJob *)p; ScanRec *head = NULL; int budget = 60000; DWORD tend = GetTickCount() + 8000;
    for (int i = 0; i < j->nd; i++) scan_dir(j->dir[i], i < j->nd - 1 && j->dir[i][3] ? 4 : 3, &head, &budget, tend);   /* the known backup folders go deeper than the drive roots */
    PostMessageW(j->hwnd, WM_APP_SCANDONE, 0, (LPARAM)head); free(j); return 0;
}
static void scan_add_dir(ScanJob *j, const WCHAR *d) {
    if (!d || !d[0] || j->nd >= 22) return; WCHAR x[MAX_PATH]; scpy(x, MAX_PATH, d); int l = lstrlenW(x); while (l > 3 && (x[l - 1] == '\\' || x[l - 1] == '/')) x[--l] = 0; if (!dir_exists(x)) return;
    for (int i = 0; i < j->nd; i++) if (!lstrcmpiW(j->dir[i], x)) return; scpy(j->dir[j->nd++], MAX_PATH, x);
}
static void scan_backups(int force) {   /* starts the background scan (once per 40 s unless forced) */
    if (!C.auto_scan && !force) return; if (g_scan_busy || (!force && g_scan_last && GetTickCount() - g_scan_last < 40000)) return;
    ScanJob *j = (ScanJob *)calloc(1, sizeof *j); if (!j) return; j->hwnd = S.hwnd;
    scan_add_dir(j, C.gs_dir[0] ? C.gs_dir : L"D:\\Games\\Backups"); scan_add_dir(j, C.wlb_dir); scan_add_dir(j, L"D:\\Games");
    for (int k = 0; k < C.games.n && j->nd < 18; k++) { GameE g; game_parse(C.games.v[k], &g); if (g.gs) { WCHAR p[MAX_PATH]; parent_of(g.gs, p); scan_add_dir(j, p); } game_free(&g); }
    for (int k = 0; k < C.wlbs.n && j->nd < 18; k++) { WlbE g; wlbe_parse(C.wlbs.v[k], &g); if (g.file) { WCHAR p[MAX_PATH]; parent_of(g.file, p); scan_add_dir(j, p); } wlbe_free(&g); }
    DWORD dr = GetLogicalDrives(); for (int i = 2; i < 25 && j->nd < 22; i++) if (dr & (1u << i)) { WCHAR rt[8]; wfmt(rt, 8, L"%c:\\", 'A' + i); UINT ty = GetDriveTypeW(rt); if (ty == DRIVE_FIXED || ty == DRIVE_REMOVABLE || ty == DRIVE_REMOTE) { WCHAR x[MAX_PATH]; scpy(x, MAX_PATH, rt); if (dir_exists(x)) { int dup = 0; for (int q = 0; q < j->nd; q++) if (!lstrcmpiW(j->dir[q], x)) dup = 1; if (!dup) scpy(j->dir[j->nd++], MAX_PATH, x); } } }   /* Z: (the whole Linux root) is not walked */
    g_scan_busy = 1; g_scan_last = GetTickCount(); HANDLE h = CreateThread(NULL, 0, scan_thread, j, 0, NULL); if (h) CloseHandle(h); else { g_scan_busy = 0; free(j); }
}
static int scan_merge(ScanRec *head) {   /* on the UI thread: adds what is not listed yet; returns how many were added */
    int added = 0;
    for (ScanRec *r = head; r; r = r->next) {
        WCHAR nm[128]; scpy(nm, 128, r->name); for (WCHAR *c = nm; *c; c++) if (*c == '|') *c = ' '; if (!nm[0]) { scpy(nm, 128, base_name(r->file)); WCHAR *x = PathFindExtensionW(nm); if (*x) *x = 0; }
        if (r->kind == 1) {
            int known = 0; for (int k = 0; k < C.games.n && !known; k++) { GameE g; game_parse(C.games.v[k], &g); if (g.gs && !lstrcmpiW(g.gs, r->file)) known = 1; game_free(&g); } if (known) continue;
            int k = game_find(nm);
            if (k >= 0) { GameE g; game_parse(C.games.v[k], &g); if (!g.gs || !path_exists(g.gs)) { game_set(k, g.name, g.icon, r->file, g.p, g.np); added++; } game_free(&g); }
            else { WCHAR *pp[16]; for (int i = 0; i < r->np; i++) pp[i] = r->orig[i]; game_set(-1, nm, r->icon[0] && path_exists(r->icon) ? r->icon : NULL, r->file, pp, r->np); added++; }
        } else {
            if (wlb_find_file(r->file) >= 0) continue; wlb_set(-1, nm, r->icon[0] && path_exists(r->icon) ? r->icon : L"", r->file, r->ver); added++;
        }
    }
    return added;
}

/* ========================================================================== */
/* EXTRACT / COMPRESS WINDOWS (WinRAR style): folder, format, overwrite mode,   */
/* tick the files to extract, add/remove files to compress                      */
/* ========================================================================== */
static int xd_list(const WCHAR *path, FArc *a) {   /* entry names of any supported archive; 0 = ok */
    int k = arc_kind_of(path); memset(a, 0, sizeof *a); Rd r; FRd f;
    if (k == ARC_ZIP || k == ARC_ISO) { if (frd_open(&r, &f, path)) return -1; int rc = k == ARC_ZIP ? zip_open(a, &r) : iso_open(a, &r); CloseHandle(f.h); return rc; }
    if (k == ARC_TAR || k == ARC_TGZ) { size_t n; u8 *b = read_whole(path, &n, 400u << 20); if (!b) return -1; u8 *t = b; size_t tn = n; if (k != ARC_TAR) { if (gzip_unpack(b, n, &t, &tn, 600u << 20)) { free(b); return -1; } free(b); b = t; } tar_scan(a, t, tn); free(b); return 0; }
    if (k == ARC_EXT) return ext_list(path, a); return -1;
}
typedef struct { WCHAR src[MAX_PATH], dest[MAX_PATH]; int newfolder, mode; FArc a; int have, n; int *chk; } XDlg;
static XDlg g_xd;
static void xd_stem(const WCHAR *src, WCHAR *stem) { scpy(stem, MAX_PATH, base_name(src)); int l = lstrlenW(stem); if (l > 7 && !_wcsicmp(stem + l - 7, L".tar.gz")) stem[l - 7] = 0; else { WCHAR *e = PathFindExtensionW(stem); if (*e) *e = 0; } }
static void xd_build(Dlg *d) {
    static const WCHAR *const md[4] = { L"Ask me for each file", L"Replace existing files", L"Skip existing files", L"Rename the new files" }; WCHAR b[MAX_PATH + 80], st[MAX_PATH];
    dlg_head(d, L"Extract"); dlg_kv(d, L"Archive", base_name(g_xd.src)); wfmt(b, MAX_PATH + 80, L"Destination folder:  %ls   (click to change)", g_xd.dest); dlg_btn(d, 1, b);
    xd_stem(g_xd.src, st); wfmt(b, MAX_PATH + 80, L"Extract into a new folder named \"%ls\"", st); dlg_check(d, 2, b, &g_xd.newfolder); dlg_choice(d, 3, L"If a file already exists", &g_xd.mode, md, 4);
    if (g_xd.have && g_xd.n > 0) { WCHAR h[80]; wfmt(h, 80, L"Files to extract (%d entries) - tick what you want", g_xd.n); dlg_head(d, h); dlg_btn(d, 4, L"Select all"); dlg_btn(d, 5, L"Select none");
        for (int i = 0; i < g_xd.n && i < 400; i++) { WCHAR nm[400]; MultiByteToWideChar(CP_UTF8, 0, g_xd.a.e[i].name, -1, nm, 400); dlg_check(d, 100 + i, nm, &g_xd.chk[i]); }
        if (g_xd.n > 400) dlg_note(d, L"Only the first 400 entries are listed; the rest are extracted when 'Select all' is on."); }
    else dlg_note(d, L"All files in the archive will be extracted.");
}
static int xd_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id;
    if (id == 1) { WCHAR f[MAX_PATH]; if (fm_shell_pick(g_dlg_top ? g_dlg_top : S.hwnd, L"Extract to folder", f, 1)) scpy(g_xd.dest, MAX_PATH, f); }
    else if (id == 4) for (int i = 0; i < g_xd.n; i++) g_xd.chk[i] = 1; else if (id == 5) for (int i = 0; i < g_xd.n; i++) g_xd.chk[i] = 0;
    return 0;
}
/* preset: 0 here, 1 new folder next to the archive, 2 ask for the folder first */
static void extract_window(const WCHAR *archive, int preset) {
    memset(&g_xd, 0, sizeof g_xd); scpy(g_xd.src, MAX_PATH, archive); parent_of(archive, g_xd.dest); g_xd.newfolder = preset == 1; g_xd.mode = 0;
    if (preset == 2) { WCHAR f[MAX_PATH]; if (!fm_shell_pick(S.hwnd, L"Extract to folder", f, 1)) return; scpy(g_xd.dest, MAX_PATH, f); }
    g_xd.have = xd_list(archive, &g_xd.a) == 0; g_xd.n = g_xd.have ? g_xd.a.n : 0; g_xd.chk = (int *)calloc(g_xd.n + 1, sizeof(int)); for (int i = 0; i < g_xd.n; i++) g_xd.chk[i] = 1;
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Extract archive"); d.w = px(680); d.h = px(640); d.build = xd_build; d.act = xd_act; dlg_foot(&d, 90, L"Extract", 1); dlg_foot(&d, 91, L"Cancel", 0);
    int rc = dlg_run(&d);
    if (rc == 90) {
        WCHAR dest[MAX_PATH]; scpy(dest, MAX_PATH, g_xd.dest); if (g_xd.newfolder) { WCHAR st[MAX_PATH]; xd_stem(archive, st); unique_name(g_xd.dest, st, 1, dest, MAX_PATH); }
        int all = 1; for (int i = 0; i < g_xd.n; i++) if (!g_xd.chk[i]) all = 0; char *sel = NULL; SL names; memset(&names, 0, sizeof names);
        if (!all) { int ncheck = 0; sel = (char *)calloc(g_xd.n + 1, 1); for (int i = 0; i < g_xd.n; i++) { sel[i] = (char)(g_xd.chk[i] != 0); if (sel[i]) { ncheck++; if (!g_xd.a.e[i].isdir) { WCHAR nm[600]; MultiByteToWideChar(CP_UTF8, 0, g_xd.a.e[i].name, -1, nm, 600); sl_add(&names, nm); } } }
            if (!ncheck) { toast(L"Nothing ticked - nothing extracted"); free(sel); sel = NULL; } }
        if (all || sel) start_extract_ex(archive, dest, g_xd.mode, sel, g_xd.n, &names); sl_clear(&names); free(names.v);
    }
    if (g_xd.have) arc_free(&g_xd.a); free(g_xd.chk); memset(&g_xd, 0, sizeof g_xd);
}

/* ---- compress window ---- */
static struct { WCHAR name[MAX_PATH], dir[MAX_PATH]; int fmt; SL srcs; } g_cd;
static const WCHAR *const CD_FMT[5] = { L"zip", L"tar", L"tgz", L"7z", L"rar" };
static void cd_build(Dlg *d) {
    static const WCHAR *const fn[5] = { L"ZIP (.zip)", L"TAR (.tar)", L"TAR.GZ (.tar.gz)", L"7z (.7z) - needs 7-Zip", L"RAR (.rar) - needs WinRAR" }; WCHAR b[MAX_PATH + 80];
    dlg_head(d, L"Create archive"); wfmt(b, MAX_PATH + 80, L"Archive name:  %ls   (click to change)", g_cd.name); dlg_btn(d, 1, b); wfmt(b, MAX_PATH + 80, L"Save in:  %ls   (click to change)", g_cd.dir); dlg_btn(d, 2, b); dlg_choice(d, 3, L"Archive format", &g_cd.fmt, fn, 5);
    dlg_head(d, L"Files and folders to add"); dlg_btn(d, 4, L"Add files..."); dlg_btn(d, 5, L"Add a folder..."); for (int i = 0; i < g_cd.srcs.n && i < 200; i++) dlg_item(d, 200 + i, base_name(g_cd.srcs.v[i]), g_cd.srcs.v[i], 0);
    if (g_cd.srcs.n) dlg_note(d, L"Click an entry to remove it from the list.");
}
static int cd_act(Dlg *d, Row *r, int id) {
    (void)d; if (!r) return id;
    if (id == 1) { WCHAR n[MAX_PATH]; scpy(n, MAX_PATH, g_cd.name); if (fm_input(L"Archive name", L"Name of the archive (without extension):", n, MAX_PATH) && n[0]) { for (WCHAR *c = n; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '_'; scpy(g_cd.name, MAX_PATH, n); } }
    else if (id == 2) { WCHAR f[MAX_PATH]; if (fm_shell_pick(g_dlg_top ? g_dlg_top : S.hwnd, L"Save the archive in", f, 1)) scpy(g_cd.dir, MAX_PATH, f); }
    else if (id == 4) { WCHAR *buf = (WCHAR *)calloc(32768, sizeof(WCHAR)); OPENFILENAMEW o; memset(&o, 0, sizeof o); o.lStructSize = sizeof o; o.hwndOwner = g_dlg_top ? g_dlg_top : S.hwnd; o.lpstrFilter = L"All files\0*.*\0"; o.lpstrFile = buf; o.nMaxFile = 32768; o.Flags = OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; o.lpstrTitle = L"Add files to the archive";
        if (fm_getopen(&o)) { WCHAR *first = buf; size_t l1 = lstrlenW(first); if (first[l1 + 1] == 0) { if (sl_find(&g_cd.srcs, first) < 0) sl_add(&g_cd.srcs, first); } else { WCHAR *nm = first + l1 + 1; while (*nm) { WCHAR full[MAX_PATH]; path_join(full, MAX_PATH, first, nm); if (sl_find(&g_cd.srcs, full) < 0) sl_add(&g_cd.srcs, full); nm += lstrlenW(nm) + 1; } } } free(buf); }
    else if (id == 5) { WCHAR f[MAX_PATH]; if (fm_shell_pick(g_dlg_top ? g_dlg_top : S.hwnd, L"Add a folder to the archive", f, 1) && sl_find(&g_cd.srcs, f) < 0) sl_add(&g_cd.srcs, f); }
    else if (id >= 200 && id < 400) { if (id - 200 < g_cd.srcs.n) sl_del(&g_cd.srcs, id - 200); }
    return 0;
}
static void compress_window(const WCHAR *fmt) {
    Tab *t = curtab(); memset(&g_cd, 0, sizeof g_cd); collect_sel(t, &g_cd.srcs); for (int i = 0; i < 5; i++) if (!wcscmp(CD_FMT[i], fmt)) g_cd.fmt = i;
    if (!g_cd.srcs.n) { toast(L"Select files or folders first"); free(g_cd.srcs.v); return; }
    WCHAR dir[MAX_PATH]; parent_of(g_cd.srcs.v[0], dir); if (!dir[0]) scpy(dir, MAX_PATH, t->path); scpy(g_cd.dir, MAX_PATH, dir);
    if (g_cd.srcs.n == 1) { scpy(g_cd.name, MAX_PATH, base_name(g_cd.srcs.v[0])); if (!dir_exists(g_cd.srcs.v[0])) { WCHAR *e = PathFindExtensionW(g_cd.name); if (*e) *e = 0; } } else { const WCHAR *dn = base_name(dir); scpy(g_cd.name, MAX_PATH, *dn ? dn : L"Archive"); }
    Dlg d; memset(&d, 0, sizeof d); scpy(d.title, 96, L"Compress"); d.w = px(680); d.h = px(620); d.build = cd_build; d.act = cd_act; dlg_foot(&d, 90, L"Create", 1); dlg_foot(&d, 91, L"Cancel", 0);
    int rc = dlg_run(&d);
    if (rc == 90 && g_cd.srcs.n) {
        WCHAR ext[16], out[MAX_PATH]; wfmt(ext, 16, L".%ls", !wcscmp(CD_FMT[g_cd.fmt], L"tgz") ? L"tar.gz" : CD_FMT[g_cd.fmt]); WCHAR fn[MAX_PATH + 16]; wfmt(fn, MAX_PATH + 16, L"%ls%ls", g_cd.name, ext); path_join(out, MAX_PATH, g_cd.dir, fn);
        int go = 1; if (path_exists(out)) { WCHAR io[200], in[200]; file_info_str(out, io, 200); wfmt(in, 200, L"New archive with %d item(s)", g_cd.srcs.n); int ap = 0; int r = conflict_dialog(fn, io, in, 0, &ap); if (r == 1) DeleteFileW(out); else if (r == 2) unique_new(g_cd.dir, g_cd.name, ext, out, MAX_PATH); else go = 0; }
        if (go) { SL s = g_cd.srcs; memset(&g_cd.srcs, 0, sizeof g_cd.srcs); start_compress_job(&s, CD_FMT[g_cd.fmt], out); return; }
    }
    sl_clear(&g_cd.srcs); free(g_cd.srcs.v); memset(&g_cd.srcs, 0, sizeof g_cd.srcs);
}
static void start_compress(const WCHAR *fmt) { if (C.arc_dialogs) compress_window(fmt); else start_compress_quick(fmt); }

/* ========================================================================== */
/* ARCHIVE VIEW: an archive shown like a folder - every folder and file in it   */
/* path = "::arc:<archive file>*<folder inside, with / separators>"             */
/* ========================================================================== */
#define AV_PRE L"::arc:"
static int av_is(const WCHAR *p) { return !wcsncmp(p, AV_PRE, 5); }
static int av_split(const WCHAR *p, WCHAR *arc, WCHAR *inner) {
    arc[0] = inner[0] = 0; if (!av_is(p)) return 0; const WCHAR *s = p + 5, *star = wcschr(s, '*');
    if (!star) { scpy(arc, MAX_PATH, s); return 1; } int l = (int)(star - s); if (l >= MAX_PATH) l = MAX_PATH - 1; memcpy(arc, s, l * sizeof(WCHAR)); arc[l] = 0; scpy(inner, MAX_PATH, star + 1); return 1;
}
static void av_make(WCHAR *out, const WCHAR *arc, const WCHAR *inner) { wfmt(out, MAX_PATH, L"%ls%ls*%ls", AV_PRE, arc, inner); }
static struct { WCHAR arc[MAX_PATH]; FArc a; int ok, ready; u64 size; FILETIME mt; } g_av;
static int av_load(const WCHAR *arc) {   /* list the archive once (cached while the file is unchanged: 7z / rar listing starts a program) */
    WIN32_FILE_ATTRIBUTE_DATA ad; memset(&ad, 0, sizeof ad); GetFileAttributesExW(arc, GetFileExInfoStandard, &ad); u64 sz = ((u64)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
    if (g_av.ready && !wcscmp(g_av.arc, arc) && g_av.size == sz && !CompareFileTime(&g_av.mt, &ad.ftLastWriteTime)) return g_av.ok;
    if (g_av.ready) arc_free(&g_av.a); memset(&g_av, 0, sizeof g_av); scpy(g_av.arc, MAX_PATH, arc); g_av.ready = 1; g_av.size = sz; g_av.mt = ad.ftLastWriteTime; g_av.ok = xd_list(arc, &g_av.a) == 0; return g_av.ok;
}
static void av_wname(int i, WCHAR *w, int cap, int *isdir) {   /* entry name as wide text with '/' separators, no trailing slash */
    MultiByteToWideChar(CP_UTF8, 0, g_av.a.e[i].name, -1, w, cap); for (WCHAR *c = w; *c; c++) if (*c == '\\') *c = '/';
    int l = lstrlenW(w), d = g_av.a.e[i].isdir; while (l > 0 && w[l - 1] == '/') { w[--l] = 0; d = 1; } while (w[0] == '/') memmove(w, w + 1, (lstrlenW(w)) * sizeof(WCHAR)); if (isdir) *isdir = d;
}
static unsigned av_hash(const WCHAR *s) { unsigned h = 5381; for (; *s; s++) h = h * 33 + (WCHAR)towlower(*s); return h; }
static void av_ftime(u32 dt, FILETIME *ft) { FILETIME lt; if (DosDateTimeToFileTime((WORD)(dt >> 16), (WORD)(dt & 0xFFFF), &lt)) LocalFileTimeToFileTime(&lt, ft); else memset(ft, 0, sizeof *ft); }
static void av_read(Tab *t) {   /* the items of one folder inside the archive */
    WCHAR arc[MAX_PATH], inner[MAX_PATH], pre[MAX_PATH]; av_split(t->path, arc, inner); HCURSOR oc = SetCursor(LoadCursor(NULL, IDC_WAIT));
    if (!av_load(arc)) { SetCursor(oc); scpy(S.status_msg, 160, L"Cannot read this archive (7z / rar need 7-Zip or WinRAR)"); return; }
    pre[0] = 0; if (inner[0]) wfmt(pre, MAX_PATH, L"%ls/", inner); int pl = lstrlenW(pre), n = g_av.a.n, cap = 64; while (cap < 2 * (n + 1)) cap <<= 1;
    WCHAR **set = (WCHAR **)calloc(cap, sizeof(WCHAR *));
    for (int i = 0; i < n; i++) {
        WCHAR w[700]; int isd = 0; av_wname(i, w, 700, &isd); int l = lstrlenW(w); if (l <= pl || (pl && _wcsnicmp(w, pre, pl))) continue;
        const WCHAR *rest = w + pl, *sl = wcschr(rest, '/'); int dir = sl != NULL || isd; WCHAR nm[260]; int nl = sl ? (int)(sl - rest) : lstrlenW(rest); if (nl <= 0) continue; if (nl > 255) nl = 255; memcpy(nm, rest, nl * sizeof(WCHAR)); nm[nl] = 0;
        if (dir) { unsigned h = av_hash(nm) & (cap - 1); int dup = 0; while (set[h]) { if (!_wcsicmp(set[h], nm)) { dup = 1; break; } h = (h + 1) & (cap - 1); } if (dup) continue; set[h] = wdup(nm); }
        Item *it = tab_add(t); scpy(it->name, 256, nm); it->dir = dir; it->ord = dir ? -1 : i; WCHAR sub[MAX_PATH]; if (pl) wfmt(sub, MAX_PATH, L"%ls/%ls", inner, nm); else scpy(sub, MAX_PATH, nm); av_make(it->path, arc, sub);
        if (!dir) { it->size = g_av.a.e[i].size; av_ftime(g_av.a.e[i].dostime, &it->mt); } else if (!sl) av_ftime(g_av.a.e[i].dostime, &it->mt);
        type_name(nm, dir, it->type, 64);
    }
    for (int i = 0; i < cap; i++) free(set[i]); free(set); SetCursor(oc);
}
static void av_enter(const WCHAR *archive) { WCHAR p[MAX_PATH]; av_make(p, archive, L""); navigate(p, 1); }
static void av_up(void) {
    Tab *t = curtab(); WCHAR arc[MAX_PATH], inner[MAX_PATH], p[MAX_PATH]; av_split(t->path, arc, inner);
    if (!inner[0]) { parent_of(arc, p); navigate(p, 1); return; }   /* leave the archive: back to the folder that holds it */
    WCHAR *sl = wcsrchr(inner, '/'); if (sl) *sl = 0; else inner[0] = 0; av_make(p, arc, inner); navigate(p, 1);
}
static int av_crumbs(const WCHAR *path, WCHAR segs[][MAX_PATH], WCHAR tg[][MAX_PATH]) {
    WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(path, arc, inner); int n = 0; scpy(segs[0], MAX_PATH, base_name(arc)); av_make(tg[0], arc, L""); n = 1;
    WCHAR cum[MAX_PATH] = L""; const WCHAR *sp = inner; while (*sp && n < 39) { const WCHAR *e = sp; while (*e && *e != '/') e++; int l = (int)(e - sp); if (l > 0) { if (l >= MAX_PATH) l = MAX_PATH - 1; memcpy(segs[n], sp, l * sizeof(WCHAR)); segs[n][l] = 0; if (cum[0]) scat(cum, MAX_PATH, L"/"); scat(cum, MAX_PATH, segs[n]); av_make(tg[n], arc, cum); n++; } sp = *e ? e + 1 : e; }
    return n;
}
static const WCHAR *av_label(const WCHAR *p) { static WCHAR lb[MAX_PATH]; WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(p, arc, inner); const WCHAR *in = wcsrchr(inner, '/'); in = in ? in + 1 : inner; if (*in) wfmt(lb, MAX_PATH, L"%ls \\ %ls", base_name(arc), in); else scpy(lb, MAX_PATH, base_name(arc)); return lb; }

/* ---- getting a file out of the archive (to a temp folder) ---- */
static void av_tmp_root(WCHAR *out) {
    WCHAR t[MAX_PATH]; GetTempPathW(MAX_PATH, t); unsigned h = av_hash(g_av.arc) ^ (g_av.mt.dwLowDateTime * 2654435761u); WCHAR n[40]; wfmt(n, 40, L"FilesArc\\%08x", h); path_join(out, MAX_PATH, t, n);
}
static void av_tmp_file(int idx, WCHAR *out) {
    WCHAR root[MAX_PATH], w[700]; av_tmp_root(root); av_wname(idx, w, 700, NULL); for (WCHAR *c = w; *c; c++) if (*c == '/') *c = '\\'; for (WCHAR *c = w; *c; c++) if (wcschr(L":*?\"<>|", *c)) *c = '_'; path_join(out, MAX_PATH, root, w);
}
static int av_sync_zip(int idx, const WCHAR *outp) {
    if (arc_kind_of(g_av.arc) != ARC_ZIP) return 0; Rd r; FRd f; if (frd_open(&r, &f, g_av.arc)) return 0; Rd *old = g_av.a.rd; g_av.a.rd = &r; u8 *d = NULL; size_t n = 0; int rc = zip_read_entry(&g_av.a, idx, &d, &n, 160u << 20); g_av.a.rd = old; CloseHandle(f.h);
    if (rc) { free(d); return 0; } WCHAR o[MAX_PATH]; scpy(o, MAX_PATH, outp); ensure_dirs(o); int ok = write_file_w(outp, d ? d : (const u8 *)"", d ? n : 0) == 0; free(d); return ok;
}
static void av_collect(Tab *t, char *sel, SL *names) {   /* every selected file, and everything inside every selected folder */
    for (int k = 0; k < t->n; k++) { Item *it = &t->it[k]; if (!it->sel) continue; WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(it->path, arc, inner);
        if (!it->dir) { if (it->ord >= 0 && it->ord < g_av.a.n) { sel[it->ord] = 1; WCHAR w[700]; av_wname(it->ord, w, 700, NULL); sl_add(names, w); } continue; }
        WCHAR pre[MAX_PATH]; wfmt(pre, MAX_PATH, L"%ls/", inner); int pl = lstrlenW(pre);
        for (int i = 0; i < g_av.a.n; i++) { WCHAR w[700]; int isd = 0; av_wname(i, w, 700, &isd); if (!_wcsnicmp(w, pre, pl) || !_wcsicmp(w, inner)) { sel[i] = 1; if (!isd) sl_add(names, w); } } }
}
static void av_extract_selected(void) {
    Tab *t = curtab(); WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(t->path, arc, inner); if (!g_av.ready || wcscmp(g_av.arc, arc)) av_load(arc); if (!g_av.ok) { toast(L"Cannot read this archive"); return; }
    if (!sel_count(t, NULL)) { toast(L"Select files or folders in the archive first"); return; }
    WCHAR dest[MAX_PATH]; if (!fm_shell_pick(S.hwnd, L"Extract the selected items to folder", dest, 1)) return;
    char *sel = (char *)calloc(g_av.a.n + 1, 1); SL names; memset(&names, 0, sizeof names); av_collect(t, sel, &names); start_extract_ex(arc, dest, 0, sel, g_av.a.n, &names); sl_clear(&names); free(names.v);
}
static void av_open_item(Item *it) {
    if (!it) return; if (it->dir) { navigate(it->path, 1); return; }
    WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(it->path, arc, inner); if (!g_av.ready || wcscmp(g_av.arc, arc)) av_load(arc); if (!g_av.ok || it->ord < 0 || it->ord >= g_av.a.n) { toast(L"Cannot read this archive"); return; }
    WCHAR out[MAX_PATH]; av_tmp_file(it->ord, out); WIN32_FILE_ATTRIBUTE_DATA ad; int have = GetFileAttributesExW(out, GetFileExInfoStandard, &ad) && (((u64)ad.nFileSizeHigh << 32) | ad.nFileSizeLow) == g_av.a.e[it->ord].size;
    if (have || (g_av.a.e[it->ord].size < (96u << 20) && av_sync_zip(it->ord, out))) { open_file_path(out); return; }
    WCHAR root[MAX_PATH]; av_tmp_root(root); CreateDirectoryW(root, NULL); char *sel = (char *)calloc(g_av.a.n + 1, 1); sel[it->ord] = 1; SL names; memset(&names, 0, sizeof names); WCHAR w[700]; av_wname(it->ord, w, 700, NULL); sl_add(&names, w);
    scpy(g_av_open_after, MAX_PATH, out); start_extract_ex(arc, root, 1, sel, g_av.a.n, &names); sl_clear(&names); free(names.v);
}
static int av_prepare_preview(const Item *it, Item *out) {   /* a file inside an archive: unpack it to the temp folder so the normal preview can show it */
    if (it->dir || it->ord < 0) return 0; WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(it->path, arc, inner); if (!g_av.ready || wcscmp(g_av.arc, arc)) av_load(arc); if (!g_av.ok || it->ord >= g_av.a.n) return 0;
    if (g_av.a.e[it->ord].size > ((u64)C.pv_limit_mb << 20) || g_av.a.e[it->ord].size > (96u << 20)) return 0;
    WCHAR p[MAX_PATH]; av_tmp_file(it->ord, p); WIN32_FILE_ATTRIBUTE_DATA ad; int have = GetFileAttributesExW(p, GetFileExInfoStandard, &ad) && (((u64)ad.nFileSizeHigh << 32) | ad.nFileSizeLow) == g_av.a.e[it->ord].size;
    if (!have && !av_sync_zip(it->ord, p)) return 0; *out = *it; scpy(out->path, MAX_PATH, p); return 1;
}
static void av_item_menu(int x, int y) {
    Tab *t = curtab(); Item *f = focus_item(t); if (!f) return; PMenu *m = pm_new(); int ns = sel_count(t, NULL);
    pm_add(m, CMD_AV_OPEN, f->dir ? L"Open folder" : L"Open (extract to a temporary folder)", 0, 1); pm_sep(m); pm_add(m, CMD_AV_EXTRACT_SEL, L"Extract selected to...", 0, ns >= 1); pm_add(m, CMD_AV_EXTRACT_ALL, L"Extract the whole archive...", 0, 1); pm_sep(m); pm_add(m, CMD_AV_EXIT, L"Leave the archive (go to its folder)", 0, 1);
    popup_at(m, x, y); pm_free(m);
}
static void av_blank_menu(int x, int y) {
    PMenu *m = pm_new(); pm_add(m, CMD_AV_EXTRACT_SEL, L"Extract selected to...", 0, sel_count(curtab(), NULL) >= 1); pm_add(m, CMD_AV_EXTRACT_ALL, L"Extract the whole archive...", 0, 1); pm_sep(m); pm_add(m, CMD_AV_UP, L"Up one folder", 0, 1); pm_add(m, CMD_AV_EXIT, L"Leave the archive (go to its folder)", 0, 1); popup_at(m, x, y); pm_free(m);
}
static void av_cmd(int id) {
    Tab *t = curtab(); WCHAR arc[MAX_PATH], inner[MAX_PATH]; av_split(t->path, arc, inner);
    if (id == CMD_AV_OPEN) { Item *f = focus_item(t); av_open_item(f); } else if (id == CMD_AV_EXTRACT_SEL) av_extract_selected(); else if (id == CMD_AV_EXTRACT_ALL) extract_window(arc, 0);
    else if (id == CMD_AV_EXIT) { WCHAR p[MAX_PATH]; parent_of(arc, p); navigate(p, 1); } else if (id == CMD_AV_UP) av_up();
}
static int av_cmd_blocked(int id) {   /* commands that would act on real files: not available inside an archive */
    switch (id) { case CMD_CUT: case CMD_COPY: case CMD_PASTE: case CMD_DELETE: case CMD_DELETE_PERM: case CMD_RENAME: case CMD_NEWFOLDER: case CMD_NEWFILE: case CMD_COPYPATH: case CMD_PROPS: case CMD_OPENWITH: case CMD_ADMIN: case CMD_SHORTCUT: case CMD_SHORTCUT_HERE:
    case CMD_EXTRACT_HERE: case CMD_EXTRACT_NAME: case CMD_EXTRACT_TO: case CMD_EXTRACT_MENU: case CMD_COMPRESS_ZIP: case CMD_COMPRESS_TAR: case CMD_COMPRESS_TGZ: case CMD_COMPRESS_7Z: case CMD_COMPRESS_RAR: case CMD_FOLDERCOLOR: case CMD_SETICON: case CMD_CLEARICON:
    case CMD_SETICON_EXT: case CMD_PIN: case CMD_FAVTOGGLE: case CMD_QUICKTOGGLE: case CMD_OPEN_VIEWER: return 1; } return 0;
}

/* ========================================================================== */
/* MENUS (themed popups) + COMMAND DISPATCH                                    */
/* ========================================================================== */
#define mi(m, id, s, c, e) pm_add(m, id, s, c, e)
static const WCHAR *EXT_GROUPS[] = { L"", L".png.jpg.jpeg.gif.bmp.webp.ico.tif.tiff.", L".doc.docx.xls.xlsx.ppt.pptx.pdf.txt.rtf.odt.", L".mp4.avi.mkv.mov.wmv.webm.", L".mp3.wav.flac.ogg.m4a.wma.", L".zip.rar.7z.tar.gz.iso.", L".c.h.cpp.py.js.ts.html.css.json.xml.", L".exe.bat.cmd.msi.lnk." };
static const WCHAR *EXT_NAMES[] = { L"All files", L"Images", L"Documents", L"Video", L"Audio", L"Archives", L"Code / text", L"Programs" };
static void add_sort_menu(PMenu *s) {
    mi(s, CMD_SORT_NAME, L"Name", !wcscmp(C.sort, L"name"), 1); mi(s, CMD_SORT_DATE, L"Date modified", !wcscmp(C.sort, L"date"), 1); mi(s, CMD_SORT_TYPE, L"Type", !wcscmp(C.sort, L"type"), 1); mi(s, CMD_SORT_SIZE, L"Size", !wcscmp(C.sort, L"size"), 1);
    pm_sep(s); mi(s, CMD_ASC, L"Ascending", C.asc, 1); pm_sep(s); mi(s, CMD_DIRS_FIRST, L"Folders first", !wcscmp(C.sort_dirs, L"first"), 1); mi(s, CMD_DIRS_LAST, L"Folders last", !wcscmp(C.sort_dirs, L"last"), 1); mi(s, CMD_DIRS_MIXED, L"Mixed", !wcscmp(C.sort_dirs, L"mixed"), 1);
}
static void add_accent_menu(PMenu *ac) { for (int i = 0; i < 8; i++) { WCHAR l[16]; scpy(l, 16, FM_ACCENTS[i]); pm_swatch(ac, CMD_ACCENT0 + i, l, hex_color(FM_ACCENTS[i], 0), wieq(is_win10() ? C.accent : C.style_accent, FM_ACCENTS[i])); } if (!is_win10()) { pm_sep(ac); mi(ac, CMD_RESET_ACCENT, L"Look default", C.style_accent[0] == 0, 1); } }
static void add_compress_menu(PMenu *m) { mi(m, CMD_COMPRESS_ZIP, L"ZIP archive (.zip)", 0, 1); mi(m, CMD_COMPRESS_TAR, L"TAR archive (.tar)", 0, 1); mi(m, CMD_COMPRESS_TGZ, L"TAR.GZ archive (.tar.gz)", 0, 1); mi(m, CMD_COMPRESS_7Z, L"7z archive (needs 7-Zip)", 0, 1); mi(m, CMD_COMPRESS_RAR, L"RAR archive (needs WinRAR)", 0, 1); }
static void add_extract_menu(PMenu *m, int en) { mi(m, CMD_EXTRACT_HERE, L"Extract here", 0, en); mi(m, CMD_EXTRACT_NAME, L"Extract to \"<archive name>\\\"", 0, en); mi(m, CMD_EXTRACT_TO, L"Extract to folder...", 0, en); }
static PMenu *build_menu(int w) {
    PMenu *m = pm_new(); Tab *t = curtab(); int real = t->path[0] && !is_special(t->path); int ns = sel_count(t, NULL);
    if (w == 0) { mi(m, CMD_NEWTAB, L"New tab\tCtrl+T", 0, 1); mi(m, CMD_NEWFOLDER, L"New folder\tCtrl+Shift+N", 0, real); mi(m, CMD_NEWFILE, L"New text file", 0, real); pm_sep(m); mi(m, CMD_CMD, L"Open CMD here", 0, 1); mi(m, CMD_PROPS, L"Properties\tAlt+Enter", 0, ns == 1); mi(m, CMD_SETTINGS, L"Settings...", 0, 1); pm_sep(m); mi(m, CMD_EXIT, L"Exit", 0, 1); }
    else if (w == 6) { mi(m, CMD_APPS, L"Open", 0, 1); pm_sep(m); mi(m, CMD_APP_ADD, L"Add application...", 0, 1); mi(m, CMD_APP_UP, L"Move up", 0, 1); mi(m, CMD_APP_DOWN, L"Move down", 0, 1); mi(m, CMD_APP_TOP, L"Move to top", 0, 1); mi(m, CMD_APP_REMOVE, L"Remove from list", 0, 1); pm_sep(m); mi(m, CMD_APP_RESET, L"Reset the list", 0, 1); mi(m, CMD_SETTINGS, L"Rename this tab in Settings...", 0, 1); }
    else if (w == 9) { mi(m, CMD_ICO_ITEM, L"Custom icon for this item...", 0, ns == 1); mi(m, CMD_CLEARICON, L"Remove the custom icon of this item", 0, ns == 1); pm_sep(m);
        mi(m, CMD_ICO_EXTWIN, L"Change the icon of a file extension (all files of this type)...", 0, 1); mi(m, CMD_ICO_EXTREMOVE, L"Remove the icon of this file type", 0, ns == 1); pm_sep(m);
        mi(m, CMD_SETICON_DIR, L"Change the icon of all folders...", 0, 1); mi(m, CMD_ICO_FOLDERRESET, L"Remove the icon of all folders (normal folder icon)", 0, 1); mi(m, CMD_FOLDERCOLOR, L"Folder colour...", 0, ns > 0); pm_sep(m);
        mi(m, CMD_ICO_LIB, L"Icons from Windows libraries (shell32.dll, imageres.dll)...", 0, ns == 1); pm_sep(m);
        mi(m, CMD_DESK_SHORTCUT, L"Create a desktop shortcut (section, file or folder, with your icon)...", 0, 1); }
    else if (w == 8) { mi(m, CMD_WLB, L"Open Winlator Backup", 0, 1); mi(m, CMD_SCAN_BACKUPS, L"Scan for existing .wcb backups", 0, 1); pm_sep(m); mi(m, CMD_WLB_BACKUP, L"Backup containers...", 0, 1); mi(m, CMD_WLB_OPEN, L"Open / restore selected backup", 0, 1); mi(m, CMD_WLB_BROWSE, L"Browse for a .wcb file...", 0, 1); pm_sep(m); mi(m, CMD_WLB_ICON, L"Change backup icon...", 0, 1); mi(m, CMD_WLB_REMOVE, L"Remove from list", 0, C.wlbs.n > 0); pm_sep(m); mi(m, CMD_GS_ASSOC, L"Open .gs / .wcb files with Files", 0, 1); }
    else if (w == 7) { mi(m, CMD_GAMES, L"Open Games", 0, 1); mi(m, CMD_SCAN_BACKUPS, L"Scan for existing .gs backups", 0, 1); pm_sep(m); mi(m, CMD_GAME_ADD, L"Add game...", 0, 1); mi(m, CMD_GAME_OPENGS, L"Open .gs (Backup / Restore)", 0, 1); mi(m, CMD_GAME_RESTORE, L"Open a .gs file...", 0, 1); pm_sep(m); mi(m, CMD_GAME_BACKUP, L"Backup New Save...", 0, 1); mi(m, CMD_GAME_BACKUP_ALL, L"Backup all games", 0, C.games.n > 0); pm_sep(m); mi(m, CMD_GAME_ICON, L"Change game icon...", 0, 1); mi(m, CMD_GAME_ADDPATH, L"Add save folder/files...", 0, 1); mi(m, CMD_GAME_REMOVE, L"Remove from list", 0, 1); pm_sep(m); mi(m, CMD_GS_ASSOC, L"Open .gs files with Files", 0, 1); }
    else if (w == 1) { mi(m, CMD_CUT, L"Cut\tCtrl+X", 0, ns > 0); mi(m, CMD_COPY, L"Copy\tCtrl+C", 0, ns > 0); mi(m, CMD_PASTE, L"Paste\tCtrl+V", 0, S.clip.n > 0 && real); pm_sep(m); mi(m, CMD_SELALL, L"Select all\tCtrl+A", 0, 1); mi(m, CMD_SELNONE, L"Select none", 0, 1); mi(m, CMD_INVERT, L"Invert selection", 0, 1);
        pm_sep(m); mi(m, CMD_RENAME, L"Rename\tF2", 0, ns == 1); mi(m, CMD_DELETE, C.recycle ? L"Delete (to Recycle Bin)\tDel" : L"Delete\tDel", 0, ns > 0); mi(m, CMD_DELETE_PERM, L"Delete permanently\tShift+Del", 0, ns > 0); mi(m, CMD_COPYPATH, L"Copy path", 0, ns == 1); mi(m, CMD_SHORTCUT, L"Create shortcut on Desktop", 0, ns > 0); mi(m, CMD_SHORTCUT_HERE, L"Create shortcut here", 0, ns > 0 && real); mi(m, CMD_DESK_SHORTCUT, L"Desktop shortcut to anything (with icon)...", 0, 1); }
    else if (w == 2) { int vm = view_mode(); mi(m, CMD_VDET, L"Details", vm == 0, 1); mi(m, CMD_VICON, L"Icons", vm == 1, 1); mi(m, CMD_VTILE, L"Tiles", vm == 2, 1); pm_sep(m); add_sort_menu(pm_sub(m, L"Sort by")); pm_sep(m);
        mi(m, CMD_PREVIEW, L"Preview pane", C.show_preview, 1); mi(m, CMD_TREE, L"Tree view", C.show_tree, 1); mi(m, CMD_CHECKS, L"Selection tick boxes", C.checkboxes, 1); mi(m, CMD_HIDDEN, L"Show hidden files", C.show_hidden, 1); mi(m, CMD_THUMBS, L"Thumbnails", C.thumbnails, 1); mi(m, CMD_COUNTS, L"Counts in status bar", C.show_counts, 1); pm_sep(m); mi(m, CMD_VIEW_LOCK, L"Lock this folder's view (view, sort, icon size)", vl_find(t->path) >= 0, real); mi(m, CMD_VIEW_LOCKUPD, L"Update the locked view to the current one", 0, real && vl_find(t->path) >= 0);
        pm_sep(m); mi(m, CMD_ICON_PLUS, L"Larger icons", 0, 1); mi(m, CMD_ICON_MINUS, L"Smaller icons", 0, 1); mi(m, CMD_ZOOM_IN, L"Zoom interface in\tCtrl+=", 0, 1); mi(m, CMD_ZOOM_OUT, L"Zoom interface out\tCtrl+-", 0, 1); mi(m, CMD_PREVW, L"Cycle preview width", 0, C.show_preview); mi(m, CMD_RIBBON, L"Command strip", C.ribbon_open, 1); pm_sep(m); mi(m, CMD_REFRESH, L"Refresh\tF5", 0, 1); }
    else if (w == 3) { mi(m, CMD_BACK, L"Back\tAlt+Left", 0, t->hidx > 0); mi(m, CMD_FWD, L"Forward\tAlt+Right", 0, t->hidx < t->hist.n - 1); mi(m, CMD_UP, L"Up\tBackspace", 0, t->path[0] != 0); pm_sep(m); mi(m, CMD_HOME, cur_style()->sec[0], 0, 1); mi(m, CMD_RECENT, cur_style()->sec[1], 0, 1); mi(m, CMD_FAV, cur_style()->sec[2], 0, 1); mi(m, CMD_PC, cur_style()->sec[3], 0, 1); mi(m, CMD_APPS, C.apps_title[0] ? C.apps_title : L"Computer", 0, 1); mi(m, CMD_GAMES, L"Games", 0, 1); mi(m, CMD_TRASH, L"Recycle Bin", 0, 1); }
    else if (w == 4) { mi(m, CMD_LAYOUT_NAVSIDE, L"Navigation pane on the right", C.nav_right, 1); pm_sep(m); mi(m, CMD_STYLES, L"Styles dialog...", 0, 1); mi(m, CMD_OSNEXT, L"Switch to next OS theme", 0, 1); pm_sep(m);
        PMenu *sm = pm_sub(m, L"Quick look picker"); for (int i = 0; i < (int)NSTYLES; i++) mi(sm, CMD_STYLE0 + STYLE_ORDER[i], OS_STYLES[STYLE_ORDER[i]].label, STYLE_ORDER[i] == style_index(C.os_style), 1);
        if (is_win10()) { PMenu *th = pm_sub(m, L"Theme"); for (int i = 0; i < (int)NTHEMES; i++) mi(th, CMD_THEME0 + i, FM_THEMES[i].name, wieq(C.theme, FM_THEMES[i].name), 1); } else mi(m, CMD_DARK, L"Dark variant", C.style_dark, cur_style()->has_dark);
        add_accent_menu(pm_sub(m, L"Accent colour")); mi(m, CMD_STYLEFONTS, L"Use the look's fonts", C.style_fonts, 1); }
    else { PMenu *a = pm_sub(m, L"Autostart"); mi(a, CMD_AUTO_EN, L"Run chosen apps when Files starts", C.autostart_enabled, 1); mi(a, CMD_AUTO_ADD, L"Add program or file...", 0, 1); pm_sep(a);
        for (int i = 0; i < C.autostart_apps.n && i < 40; i++) { WCHAR l[MAX_PATH + 16]; wfmt(l, MAX_PATH + 16, L"Remove: %ls", base_name(C.autostart_apps.v[i])); mi(a, CMD_AUTOREM0 + i, l, 0, 1); } if (C.autostart_apps.n) pm_sep(a); mi(a, CMD_AUTO_RUN, L"Run now", 0, C.autostart_apps.n > 0); mi(a, CMD_AUTO_LOGIN, L"Start with Windows (Run key)", run_at_login_enabled(), 1);
        pm_sep(m); mi(m, CMD_SUBFOLDERS, L"Search inside subfolders", C.search_subfolders, 1); mi(m, CMD_RESTORE, L"Restore tabs on start", C.restore_session, 1); mi(m, CMD_FONT_PLUS, L"Larger font", 0, 1); mi(m, CMD_FONT_MINUS, L"Smaller font", 0, 1); pm_sep(m); mi(m, CMD_BACKUP_FULL, L"Full backup (settings, icons, shortcuts)...", 0, 1); mi(m, CMD_RESTORE_FULL, L"Full restore...", 0, 1); mi(m, CMD_BACKUP, L"Back up settings only...", 0, 1); mi(m, CMD_RESTORE_CFG, L"Restore settings only...", 0, 1); pm_sep(m); app_probe(); { WCHAR l1[80]; wfmt(l1, 80, L"Open 7-Zip%ls", g_app7 ? L"  (installed)" : L"  (not installed)"); mi(m, CMD_APP_7ZIP, l1, 0, g_app7); wfmt(l1, 80, L"Open WinRAR%ls", g_appr ? L"  (installed)" : L"  (not installed)"); mi(m, CMD_APP_WINRAR, l1, 0, g_appr); } pm_sep(m); mi(m, CMD_SETTINGS, L"Settings...", 0, 1); mi(m, CMD_ABOUT, L"About", 0, 1); }
    return m;
}
static void main_menu(void) { PMenu *m = pm_new(); static const WCHAR *n[10] = { L"File", L"Edit", L"View", L"Go", L"Style", L"Tools", L"Computer", L"Games", L"Winlator Backup", L"Icons and Shortcuts" }; for (int i = 0; i < 10; i++) { PMenu *s = pm_sub(m, i == 6 && C.apps_title[0] ? C.apps_title : n[i]); PMenu *b = build_menu(i); for (int k = 0; k < b->n; k++) { PMItem *d = pm_push(s); *d = b->it[k]; } free(b->it); free(b); }
    popup_at(m, LY.menu.left, LY.menu.bottom); pm_free(m); }
static void add_ow_submenu(PMenu *m) { ow_collect(); PMenu *s = pm_sub(m, L"Open with"); for (int i = 0; i < g_now && i < 300; i++) mi(s, CMD_OW0 + i, g_ow[i].name, 0, 1); pm_sep(s); mi(s, CMD_OW_MORE, L"Choose another app...", 0, 1); }
static void item_menu(int x, int y) {
    Tab *t = curtab(); Item *f = focus_item(t); if (!f) return; if (av_is(t->path)) { av_item_menu(x, y); return; } PMenu *m = pm_new(); int ns = sel_count(t, NULL); int real = f->kind != 1;
    if (!wcscmp(t->path, L"::trash")) { pm_add(m, CMD_RESTORE_TRASH, L"Restore", 0, 1); pm_add(m, CMD_DELETE_PERM, L"Delete permanently", 0, 1); pm_sep(m); pm_add(m, CMD_EMPTY_TRASH, L"Empty Recycle Bin", 0, 1); pm_add(m, CMD_PROPS, L"Properties", 0, ns == 1); popup_at(m, x, y); pm_free(m); return; }
    if (!wcscmp(t->path, L"::winlator")) { pm_add(m, CMD_WLB_OPEN, L"Open / Restore backup", 0, ns == 1); pm_sep(m); pm_add(m, CMD_WLB_BACKUP, L"Backup containers...", 0, 1); pm_add(m, CMD_WLB_BROWSE, L"Browse for a .wcb file...", 0, 1); pm_sep(m); pm_add(m, CMD_WLB_ICON, L"Change backup icon...", 0, ns == 1); pm_add(m, CMD_RENAME, L"Rename", 0, ns == 1); pm_add(m, CMD_WLB_REMOVE, L"Remove from list", 0, 1); pm_sep(m); pm_add(m, CMD_PROPS, L"Properties", 0, ns == 1); popup_at(m, x, y); pm_free(m); return; }
    if (!wcscmp(t->path, L"::games")) { pm_add(m, CMD_GAME_OPENGS, L"Open .gs (Backup / Restore)", 0, ns == 1); pm_add(m, CMD_OPEN, L"Open save folder", 0, 1); pm_sep(m); pm_add(m, CMD_GAME_BACKUP, L"Backup New Save...", 0, 1); pm_add(m, CMD_GAME_RESTORE, L"Open a .gs file...", 0, 1); pm_sep(m); pm_add(m, CMD_GAME_ICON, L"Change game icon...", 0, ns == 1); pm_add(m, CMD_GAME_ADDPATH, L"Add save folder/files...", 0, ns == 1); pm_add(m, CMD_RENAME, L"Rename", 0, ns == 1); pm_add(m, CMD_GAME_REMOVE, L"Remove from list", 0, 1); pm_sep(m); pm_add(m, CMD_GAME_ADD, L"Add game...", 0, 1); pm_add(m, CMD_PROPS, L"Properties", 0, ns == 1); popup_at(m, x, y); pm_free(m); return; }
    if (!wcscmp(t->path, L"::apps")) { pm_add(m, CMD_OPEN, L"Open", 0, 1); if (C.admin_menu) pm_add(m, CMD_ADMIN, L"Run as administrator", 0, 1); pm_sep(m); pm_add(m, CMD_APP_UP, L"Move up", 0, 1); pm_add(m, CMD_APP_DOWN, L"Move down", 0, 1); pm_add(m, CMD_APP_TOP, L"Move to top", 0, 1); pm_sep(m); pm_add(m, CMD_APP_REMOVE, L"Remove from this list", 0, 1);
        pm_add(m, CMD_SHORTCUT, L"Create shortcut on Desktop", 0, 1); pm_add(m, CMD_PROPS, L"Properties", 0, ns == 1); pm_sep(m); pm_add(m, CMD_APP_ADD, L"Add application...", 0, 1); pm_add(m, CMD_APP_RESET, L"Reset the list", 0, 1); popup_at(m, x, y); pm_free(m); return; } int arc = !f->dir && arc_kind_of(f->path) != ARC_NONE && !ext_in(f->path, L".docx.xlsx.pptx.");
    mi(m, CMD_OPEN, L"Open", 0, 1); if (!f->dir) add_ow_submenu(m); if (C.admin_menu && !f->dir && ext_in(f->path, L".exe.bat.cmd.msi.lnk.com.")) mi(m, CMD_ADMIN, L"Run as administrator", 0, 1); pm_sep(m);
    if (real) {
        if (arc) { add_extract_menu(pm_sub(m, L"Extract"), 1); mi(m, CMD_BROWSE_ARC, L"Open as folder (browse the archive)", 0, 1); }
        add_compress_menu(pm_sub(m, L"Compress to")); pm_sep(m); mi(m, CMD_CUT, L"Cut", 0, 1); mi(m, CMD_COPY, L"Copy", 0, 1); mi(m, CMD_COPYPATH, L"Copy path", 0, ns == 1); pm_sep(m);
        mi(m, CMD_RENAME, L"Rename", 0, ns == 1); mi(m, CMD_DELETE, C.recycle ? L"Delete (to Recycle Bin)" : L"Delete", 0, 1); if (C.recycle) mi(m, CMD_DELETE_PERM, L"Delete permanently", 0, 1); pm_sep(m); mi(m, CMD_PIN, is_pinned(f) ? L"Unpin from top" : L"Pin to top", 0, 1);
        if (f->dir) { mi(m, CMD_QUICKTOGGLE, sl_find(&C.quick, f->path) >= 0 ? L"Unpin from Quick access" : L"Pin to Quick access", 0, 1); mi(m, CMD_FAVTOGGLE, sl_find(&C.favorites, f->path) >= 0 ? L"Remove from Favorites" : L"Add to Favorites", 0, 1); PMenu *c = pm_sub(m, L"Folder colour"); for (int i = 0; i < 12; i++) pm_swatch(c, CMD_COLOR0 + i, FOLDER_PAL_NAMES[i], RGB((FOLDER_PALETTE[i] >> 16) & 255, (FOLDER_PALETTE[i] >> 8) & 255, FOLDER_PALETTE[i] & 255), 0); pm_sep(c); mi(c, CMD_FOLDERCOLOR_CLEAR, L"Default colour", 0, 1); }
        PMenu *ic = pm_sub(m, L"Custom icon"); mi(ic, CMD_SETICON, L"For this item...", 0, 1); mi(ic, CMD_SETICON_EXT, L"For all files of this type...", 0, !f->dir); mi(ic, CMD_SETICON_DIR, L"For all folders...", 0, 1); pm_sep(ic); mi(ic, CMD_CLEARICON, L"Remove icon of this item", 0, 1); mi(ic, CMD_ICO_EXTREMOVE, L"Remove icon of all files of this type", 0, !f->dir); mi(ic, CMD_ICO_FOLDERRESET, L"Remove icon of all folders", 0, 1);
        pm_sep(m); mi(m, CMD_SHORTCUT, L"Create shortcut on Desktop", 0, 1); mi(m, CMD_SHORTCUT_HERE, L"Create shortcut here", 0, 1); pm_sep(m); mi(m, CMD_PROPS, L"Properties", 0, ns == 1);
    }
    ctx_apply(m); popup_at(m, x, y); pm_free(m);
}
static void blank_menu(int x, int y) {
    if (av_is(curtab()->path)) { av_blank_menu(x, y); return; }
    Tab *t = curtab(); int real = t->path[0] && !is_special(t->path); PMenu *m = pm_new(); int vm = view_mode();
    if (!wcscmp(t->path, L"::trash")) { pm_add(m, CMD_RESTORE_TRASH, L"Restore all items", 0, t->nv > 0); pm_add(m, CMD_EMPTY_TRASH, L"Empty Recycle Bin", 0, t->nv > 0); pm_sep(m); pm_add(m, CMD_REFRESH, L"Refresh", 0, 1); popup_at(m, x, y); pm_free(m); return; }
    if (!wcscmp(t->path, L"::winlator")) { pm_add(m, CMD_WLB_BACKUP, L"Backup containers...", 0, 1); pm_add(m, CMD_WLB_BROWSE, L"Browse for a .wcb file...", 0, 1); pm_add(m, CMD_GS_ASSOC, L"Open .gs / .wcb files with Files", 0, 1); pm_sep(m); pm_add(m, CMD_REFRESH, L"Refresh", 0, 1); popup_at(m, x, y); pm_free(m); return; }
    if (!wcscmp(t->path, L"::games")) { pm_add(m, CMD_GAME_ADD, L"Add game...", 0, 1); pm_add(m, CMD_GAME_BACKUP_ALL, L"Backup all games", 0, t->n > 0); pm_add(m, CMD_GAME_RESTORE, L"Open a .gs file...", 0, 1); pm_add(m, CMD_GS_ASSOC, L"Open .gs files with Files", 0, 1); pm_sep(m); pm_add(m, CMD_REFRESH, L"Refresh", 0, 1); popup_at(m, x, y); pm_free(m); return; }
    if (!wcscmp(t->path, L"::apps")) { pm_add(m, CMD_APP_ADD, L"Add application...", 0, 1); pm_add(m, CMD_APP_RESET, L"Reset the list", 0, 1); pm_sep(m); pm_add(m, CMD_REFRESH, L"Refresh", 0, 1); popup_at(m, x, y); pm_free(m); return; }
    PMenu *v = pm_sub(m, L"View"); mi(v, CMD_VDET, L"Details", vm == 0, 1); mi(v, CMD_VICON, L"Icons", vm == 1, 1); mi(v, CMD_VTILE, L"Tiles", vm == 2, 1); add_sort_menu(pm_sub(m, L"Sort by")); mi(v, CMD_VIEW_LOCK, L"Lock this folder's view", vl_find(t->path) >= 0, real); pm_sep(m);
    PMenu *nw = pm_sub(m, L"New"); mi(nw, CMD_NEWFOLDER, L"Folder", 0, real); mi(nw, CMD_NEWFILE, L"Text document", 0, real); mi(m, CMD_PASTE, L"Paste", 0, real && S.clip.n); mi(m, CMD_SELALL, L"Select all", 0, 1); pm_sep(m);
    mi(m, CMD_REFRESH, L"Refresh", 0, 1); mi(m, CMD_CMD, L"Open CMD here", 0, 1); mi(m, CMD_STYLES, L"Styles...", 0, 1); mi(m, CMD_SETTINGS, L"Settings...", 0, 1); popup_at(m, x, y); pm_free(m);
}
static WCHAR g_nav_unpin[MAX_PATH];
static void nav_menu(int x, int y) {
    int ni = nav_hit(x, y); PMenu *m = pm_new(); nav_order_full(); g_nav_ctx = ni >= 0 ? S.nav[ni].blk : -1;
    if (g_nav_ctx >= 0 && g_nav_ctx < g_nav_nk) { WCHAR l[MAX_PATH + 24]; pm_head(m, nav_key_label(g_nav_keys[g_nav_ctx])); mi(m, CMD_NAV_SHORTCUT, L"Create desktop shortcut...", 0, 1); pm_sep(m); mi(m, CMD_NAV_UP, L"Move section up", 0, g_nav_ctx > 0); mi(m, CMD_NAV_DOWN, L"Move section down", 0, g_nav_ctx < g_nav_nk - 1); mi(m, CMD_NAV_TOP, L"Move section to top", 0, g_nav_ctx > 0); mi(m, CMD_NAV_HIDE, L"Hide this section", 0, 1);
        if (g_nav_keys[g_nav_ctx][0] == '+') mi(m, CMD_NAV_REMOVE, L"Remove from the pane", 0, 1); (void)l; pm_sep(m); }
    g_nav_unpin[0] = 0; if (ni >= 0 && !S.nav[ni].root && S.nav[ni].sect == 0 && sl_find(&C.quick, S.nav[ni].path) >= 0) { scpy(g_nav_unpin, MAX_PATH, S.nav[ni].path); mi(m, CMD_NAV_UNPIN, L"Unpin this folder from Quick access", 0, 1); pm_sep(m); }
    mi(m, CMD_NAV_ADD, L"Add a folder to the pane...", 0, 1);
    int nh = 0; for (int i = 0; i < C.nav_hide.n; i++) if (nav_key_index(C.nav_hide.v[i]) >= 0) nh++;
    if (nh) { PMenu *s = pm_sub(m, L"Show hidden section"); for (int i = 0; i < C.nav_hide.n && i < 16; i++) if (nav_key_index(C.nav_hide.v[i]) >= 0) mi(s, CMD_NAV_SHOW0 + i, nav_key_label(C.nav_hide.v[i]), 0, 1); }
    mi(m, CMD_NAV_RESET, L"Reset the pane (order and hidden)", 0, 1); popup_at(m, x, y); pm_free(m);
}
static void nav_cmd(int id) {
    nav_order_full(); int c = g_nav_ctx;
    if (id >= CMD_NAV_SHOW0 && id < CMD_NAV_SHOW0 + 16) { int i = id - CMD_NAV_SHOW0; if (i < C.nav_hide.n) sl_del(&C.nav_hide, i); }
    else if (id == CMD_NAV_UP) nav_move_block(c, c - 1); else if (id == CMD_NAV_DOWN) nav_move_block(c, c + 1); else if (id == CMD_NAV_TOP) nav_move_block(c, 0);
    else if (id == CMD_NAV_HIDE) { if (c >= 0 && c < g_nav_nk && sl_find(&C.nav_hide, g_nav_keys[c]) < 0) sl_add(&C.nav_hide, g_nav_keys[c]); }
    else if (id == CMD_NAV_ADD) { WCHAR f[MAX_PATH]; if (fm_shell_pick(g_dlg_top ? g_dlg_top : S.hwnd, L"Folder to add to the navigation pane", f, 1)) { WCHAR k[MAX_PATH + 2]; int l = lstrlenW(f); while (l > 3 && f[l - 1] == '\\') f[--l] = 0; wfmt(k, MAX_PATH + 2, L"+%ls", f); if (nav_key_index(k) < 0 && g_nav_nk < 48) { scpy(g_nav_keys[g_nav_nk++], MAX_PATH, k); nav_order_store(); } } }
    else if (id == CMD_NAV_REMOVE) { if (c >= 0 && c < g_nav_nk) { for (int i = c; i < g_nav_nk - 1; i++) scpy(g_nav_keys[i], MAX_PATH, g_nav_keys[i + 1]); g_nav_nk--; nav_order_store(); } }
    else if (id == CMD_NAV_RESET) { sl_clear(&C.nav_order); sl_clear(&C.nav_hide); }
    cfg_save(); g_nav_dirty = 1; redraw();
}
static void tab_menu(int idx, int x, int y) { g_tab_ctx = idx; PMenu *m = pm_new(); Tab *t = &S.tabs[idx]; mi(m, CMD_TABDUP, L"Duplicate tab", 0, 1); mi(m, CMD_TABPIN, t->pinned ? L"Unpin tab" : L"Pin tab", 0, 1); pm_sep(m); mi(m, CMD_TABCLOSE, L"Close tab", 0, !t->pinned); mi(m, CMD_TABOTHERS, L"Close other tabs", 0, S.ntabs > 1); popup_at(m, x, y); pm_free(m); }
static void search_menu(void) {
    PMenu *m = pm_new(); if (C.search_hist.n) { pm_head(m, L"Recent searches"); for (int i = 0; i < C.search_hist.n && i < 10; i++) mi(m, CMD_SRCH_HIST0 + i, C.search_hist.v[i], 0, 1); }
    if (C.search_pins.n) { pm_sep(m); pm_head(m, L"Pinned searches"); for (int i = 0; i < C.search_pins.n && i < 30; i++) { WCHAR l[300]; wfmt(l, 300, L"\x2605 %ls", C.search_pins.v[i]); mi(m, CMD_SRCH_PIN0 + i, l, 0, 1); } }
    pm_sep(m); PMenu *f = pm_sub(m, L"Filter by extension"); for (int i = 0; i < 8; i++) pm_radio(f, CMD_SRCH_EXT0 + i, EXT_NAMES[i], !wcscmp(C.search_ext, EXT_GROUPS[i]), 1);
    pm_sep(m); WCHAR cur[256]; GetWindowTextW(S.e_search, cur, 256); mi(m, CMD_SRCH_PINCUR, L"Pin current search", 0, cur[0] != 0 && sl_find(&C.search_pins, cur) < 0);
    if (C.search_pins.n) { PMenu *u = pm_sub(m, L"Unpin"); for (int i = 0; i < C.search_pins.n && i < 30; i++) mi(u, CMD_SRCH_UNPIN0 + i, C.search_pins.v[i], 0, 1); } mi(m, CMD_SRCH_CLEAR, L"Clear history", 0, C.search_hist.n > 0); mi(m, CMD_SUBFOLDERS, L"Search inside subfolders", C.search_subfolders, 1);
    popup_at(m, LY.search.left, LY.search.bottom); pm_free(m);
}
static void apply_search_text(void);
static void do_search_text(const WCHAR *q) { set_search_text(q); apply_search_text(); }
static void extract_dest(int mode) {
    Tab *t = curtab(); Item *f = focus_item(t); if (!f || f->dir || arc_kind_of(f->path) == ARC_NONE) { toast(L"Select an archive first"); return; } WCHAR dest[MAX_PATH], par[MAX_PATH]; parent_of(f->path, par);
    if (C.arc_dialogs) { extract_window(f->path, mode); return; }
    if (mode == 0) scpy(dest, MAX_PATH, par); else if (mode == 1) { WCHAR stem[MAX_PATH]; scpy(stem, MAX_PATH, base_name(f->path)); int l = lstrlenW(stem); if (l > 7 && !_wcsicmp(stem + l - 7, L".tar.gz")) stem[l - 7] = 0; else { WCHAR *e = PathFindExtensionW(stem); if (*e) *e = 0; } unique_name(par, stem, 1, dest, MAX_PATH); }
    else { BROWSEINFOW bi; memset(&bi, 0, sizeof bi); bi.hwndOwner = S.hwnd; bi.lpszTitle = L"Extract to folder"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE; LPITEMIDLIST pl = SHBrowseForFolderW(&bi); if (!pl) return; BOOL ok = SHGetPathFromIDListW(pl, dest); CoTaskMemFree(pl); if (!ok) return; }
    start_extract(f->path, dest);
}
static void do_cmd(int id) {
    Tab *t = curtab(); Item *f = focus_item(t);
    if (av_is(t->path)) { if (id >= CMD_AV_OPEN && id <= CMD_AV_UP) { av_cmd(id); return; } if (av_cmd_blocked(id)) { toast(L"Archives are read-only here - use Extract (right-click)"); return; } }
    if (id == CMD_BROWSE_ARC) { if (f && !f->dir && !is_special(t->path) && arc_kind_of(f->path) != ARC_NONE) av_enter(f->path); else toast(L"Select an archive file first"); return; }
    if (id >= CMD_STYLE0 && id < CMD_STYLE0 + (int)NSTYLES) { scpy(C.os_style, 16, OS_STYLES[id - CMD_STYLE0].key); style_changed(); return; }
    if (id >= CMD_THEME0 && id < CMD_THEME0 + (int)NTHEMES) { scpy(C.theme, 16, FM_THEMES[id - CMD_THEME0].name); style_changed(); return; }
    if (id >= CMD_ACCENT0 && id < CMD_ACCENT0 + 8) { if (is_win10()) scpy(C.accent, 16, FM_ACCENTS[id - CMD_ACCENT0]); else scpy(C.style_accent, 16, FM_ACCENTS[id - CMD_ACCENT0]); style_changed(); return; }
    if (id >= CMD_AUTOREM0 && id < CMD_AUTOREM0 + 40) { int i = id - CMD_AUTOREM0; if (i < C.autostart_apps.n) { sl_del(&C.autostart_apps, i); cfg_save(); } return; }
    if (id >= CMD_COLOR0 && id < CMD_COLOR0 + 12) { apply_folder_color(id - CMD_COLOR0); return; }
    if (id == CMD_NAV_SHORTCUT) { /* handled below */ } else if ((id >= CMD_NAV_UP && id <= CMD_NAV_RESET) || (id >= CMD_NAV_SHOW0 && id < CMD_NAV_SHOW0 + 16)) { nav_cmd(id); return; }
    if (id >= CMD_OW0 && id < CMD_OW0 + 300) { if (f && id - CMD_OW0 < g_now) launch_with(g_ow[id - CMD_OW0].path, f->path); return; }
    if (id >= CMD_SRCH_HIST0 && id < CMD_SRCH_HIST0 + 10) { if (id - CMD_SRCH_HIST0 < C.search_hist.n) { WCHAR q[256]; scpy(q, 256, C.search_hist.v[id - CMD_SRCH_HIST0]); do_search_text(q); } return; }
    if (id >= CMD_SRCH_PIN0 && id < CMD_SRCH_PIN0 + 30) { if (id - CMD_SRCH_PIN0 < C.search_pins.n) { WCHAR q[256]; scpy(q, 256, C.search_pins.v[id - CMD_SRCH_PIN0]); do_search_text(q); } return; }
    if (id >= CMD_SRCH_EXT0 && id < CMD_SRCH_EXT0 + 8) { scpy(C.search_ext, 64, EXT_GROUPS[id - CMD_SRCH_EXT0]); cfg_save(); rebuild_view(t); redraw(); return; }
    if (id >= CMD_SRCH_UNPIN0 && id < CMD_SRCH_UNPIN0 + 30) { if (id - CMD_SRCH_UNPIN0 < C.search_pins.n) { sl_del(&C.search_pins, id - CMD_SRCH_UNPIN0); cfg_save(); } return; }
    if (id >= CMD_TAB0 && id < CMD_TAB0 + RIB_N) { if (C.ribbon_tab == id - CMD_TAB0 && C.ribbon_open) C.ribbon_open = 0; else { C.ribbon_tab = id - CMD_TAB0; C.ribbon_open = 1; } cfg_save(); place_edits(); redraw(); return; }
    id &= 0x3FFF;
    switch (id) {
    case CMD_NEWTAB: new_tab(NULL); break; case CMD_NEWWIN: new_tab(t->path); break; case CMD_NEWFOLDER: new_item(1); break; case CMD_NEWFILE: new_item(0); break; case CMD_CMD: open_cmd(); break;
    case CMD_PV_ASSOC: { const WCHAR *e = PathFindExtensionW(S.prev.path); if (*e) { WCHAR e2[40]; scpy(e2, 40, e); CharLowerW(e2); assoc_prev_pick(e2); } redraw(); break; }
    case CMD_PV_UNASSOC: { const WCHAR *e = PathFindExtensionW(S.prev.path); int el = lstrlenW(e); for (int i = 0; i < C.assoc_prev.n; i++) { const WCHAR *b = wcschr(C.assoc_prev.v[i], '|'); if (b && (int)(b - C.assoc_prev.v[i]) == el && !_wcsnicmp(C.assoc_prev.v[i], e, el)) { sl_del(&C.assoc_prev, i); break; } } cfg_save(); preview_update(); redraw(); break; }
    case CMD_VIEW_LOCK: case CMD_VIEW_LOCKUPD: { if (!t->path[0] || is_special(t->path)) { toast(L"Open a real folder to lock its view"); break; }
        if (id == CMD_VIEW_LOCK && vl_find(t->path) >= 0) { vl_unlock(t->path); set_pref_redraw(); toast(L"View unlocked - this folder uses the normal view again"); }
        else { vl_lock(t->path); cfg_save(); redraw(); toast(id == CMD_VIEW_LOCKUPD ? L"Locked view updated for this folder" : L"View locked for this folder (view, sort, icon size)"); } break; }
    case CMD_APP_7ZIP: case CMD_APP_WINRAR: { g_appt = 0; app_probe(); const WCHAR *ex = id == CMD_APP_7ZIP ? g_app7p : g_apprp; if (!(id == CMD_APP_7ZIP ? g_app7 : g_appr)) { toast(id == CMD_APP_7ZIP ? L"7-Zip is not installed" : L"WinRAR is not installed"); break; } WCHAR ar[MAX_PATH + 4] = L""; if (t->path[0] && !is_special(t->path)) wfmt(ar, MAX_PATH + 4, L"\"%ls\"", t->path); ShellExecuteW(S.hwnd, L"open", ex, ar[0] ? ar : NULL, t->path[0] && !is_special(t->path) ? t->path : NULL, SW_SHOWNORMAL); break; } case CMD_EXIT: PostMessageW(S.hwnd, WM_CLOSE, 0, 0); break;
    case CMD_CUT: do_copy(1); break; case CMD_COPY: do_copy(0); break; case CMD_PASTE: do_paste(); break; case CMD_SELALL: select_all(); break; case CMD_INVERT: invert_sel(); break; case CMD_SELNONE: sel_clear(t); preview_update(); redraw(); break;
    case CMD_RENAME: begin_rename(); break; case CMD_DELETE: do_delete(0); break; case CMD_DELETE_PERM: do_delete(1); break;
    case CMD_RESTORE_TRASH: do_restore_trash(); break; case CMD_EMPTY_TRASH: do_empty_trash(); break; case CMD_TRASH: navigate(L"::trash", 1); break; case CMD_APPS: navigate(L"::apps", 1); break;
    case CMD_OPEN_VIEWER: toast(L"The viewer is not part of this edition"); break;
    case CMD_WLB: navigate(L"::winlator", 1); break; case CMD_WLB_BACKUP: wlb_backup(); break; case CMD_WLB_BROWSE: wlb_browse(); break;
    case CMD_WLB_OPEN: { int gi[2]; if (wlb_pick_sel(gi, 2) >= 1) wlb_open_idx(gi[0]); else wlb_browse(); break; }
    case CMD_WLB_ICON: { int gi[2]; if (wlb_pick_sel(gi, 2) == 1) wlb_set_icon(gi[0]); else toast(L"Select one backup first"); break; }
    case CMD_WLB_REMOVE: wlb_remove(); break;
    case CMD_GAMES: navigate(L"::games", 1); break; case CMD_GAME_ADD: game_add(); break; case CMD_GAME_BACKUP: game_backup(0); break; case CMD_GAME_BACKUP_ALL: game_backup(1); break; case CMD_GAME_RESTORE: game_restore(); break; case CMD_GAME_REMOVE: game_remove(); break; case CMD_GAME_OPENGS: game_open_gs(); break; case CMD_DESK_SHORTCUT: desktop_shortcut_window(NULL, NULL); break; case CMD_NAV_SHORTCUT: { nav_order_full(); const WCHAR *k = g_nav_ctx >= 0 && g_nav_ctx < g_nav_nk ? g_nav_keys[g_nav_ctx] : L""; static const WCHAR *kk[8] = { L"apps", L"games", L"trash", L"quick", L"recent", L"fav", L"pc", L"winlator" }, *aa[8] = { L"::apps", L"::games", L"::trash", L"::quick", L"::recent", L"::fav", L"::pc", L"::winlator" }; int f = -1; for (int i = 0; i < 8; i++) if (!wcscmp(k, kk[i])) f = i; if (f >= 0) desktop_shortcut_window(aa[f], nav_key_label(k)); else if (k[0] == '+') desktop_shortcut_window(NULL, NULL); else desktop_shortcut_window(NULL, NULL); break; } case CMD_GAME_ICON: { int gi[2]; if (game_pick_sel(gi, 2) == 1) game_set_icon(gi[0]); else toast(L"Select one game first"); break; } case CMD_GS_ASSOC: gs_associate(); break;
    case CMD_GAME_ADDPATH: { int gi[2]; if (game_pick_sel(gi, 2) == 1) game_add_paths(gi[0]); else toast(L"Select one game first"); break; }
    case CMD_APP_ADD: apps_add_dialog(); break; case CMD_APP_UP: apps_move(-1); break; case CMD_APP_DOWN: apps_move(1); break; case CMD_APP_TOP: apps_move(2); break; case CMD_APP_RESET: apps_reset(); break;
    case CMD_APP_REMOVE: do_delete(0); break;
    case CMD_LAYOUT_EDIT: case CMD_LAYOUT_OPTS: case CMD_LAYOUT_DRAG: case CMD_LAYOUT_SAVE: case CMD_LAYOUT_RESET: toast(L"The layout editor is not part of this edition"); break; case CMD_LAYOUT_NAVSIDE: C.nav_right = !C.nav_right; lay_commit(); break;
    case CMD_FIT_PAGE: pv_fit_ex(&g_pc_panel, 1); redraw(); break; case CMD_BACKUP_FULL: backup_full(0, NULL); break; case CMD_RESTORE_FULL: backup_full(1, NULL); break;
    case CMD_LOADBIG: if (fm_msgbox(L"Loading a very large file can be slow and use a lot of memory.\nLoad the preview anyway?", L"Large file", MB_YESNO | MB_ICONQUESTION) == IDYES) { g_force_big = 1; preview_update(); g_force_big = 0; redraw(); } break; case CMD_COPYPATH: copy_path_text(f); break; case CMD_PROPS: show_properties(f); break;
    case CMD_OPEN: if (sel_count(t, NULL) > 1) { for (int i = 0; i < t->nv; i++) { Item *x = &t->it[t->view[i]]; if (x->sel && !x->dir) open_item(x); } } else open_item(f); break;
    case CMD_OPENWITH: if (f && !f->dir) { open_with(f); } break; case CMD_OW_MORE: open_with(f); break; case CMD_ADMIN: run_as_admin(f); break;
    case CMD_REFRESH: nav_cache_flush(); g_nav_dirty = 1; reload(1); break;
    case CMD_VDET: scpy(C.view, 16, L"details"); set_pref_redraw(); break; case CMD_VICON: scpy(C.view, 16, L"icons"); set_pref_redraw(); break; case CMD_VTILE: scpy(C.view, 16, L"tiles"); set_pref_redraw(); break;
    case CMD_PREVIEW: C.show_preview = !C.show_preview; if (C.show_preview) preview_update(); else preview_free(); set_pref_redraw(); break;
    case CMD_PREVW: C.preview_width = C.preview_width >= 700 ? 280 : C.preview_width + 140; g_pv_override = 1; set_pref_redraw(); break;
    case CMD_TREE: C.show_tree = !C.show_tree; g_nav_dirty = 1; set_pref_redraw(); break; case CMD_CHECKS: C.checkboxes = !C.checkboxes; set_pref_redraw(); break; case CMD_COUNTS: C.show_counts = !C.show_counts; set_pref_redraw(); break;
    case CMD_RIBBON: C.ribbon_open = !C.ribbon_open; set_pref_redraw(); break;
    case CMD_HIDDEN: C.show_hidden = !C.show_hidden; cfg_save(); reload(1); break; case CMD_THUMBS: C.thumbnails = !C.thumbnails; set_pref_redraw(); break;
    case CMD_SORT_NAME: if (id == (int)CMD_SORT_NAME && 0) break; sort_by(L"name"); break; case CMD_SORT_DATE: sort_by(L"date"); break; case CMD_SORT_TYPE: sort_by(L"type"); break; case CMD_SORT_SIZE: sort_by(L"size"); break;
    case CMD_ASC: C.asc = !C.asc; set_pref_redraw(); break; case CMD_DIRS_FIRST: scpy(C.sort_dirs, 8, L"first"); set_pref_redraw(); break; case CMD_DIRS_LAST: scpy(C.sort_dirs, 8, L"last"); set_pref_redraw(); break; case CMD_DIRS_MIXED: scpy(C.sort_dirs, 8, L"mixed"); set_pref_redraw(); break;
    case CMD_ICON_PLUS: C.icon_size = C.icon_size + 16 > 160 ? 160 : C.icon_size + 16; set_pref_redraw(); break; case CMD_ICON_MINUS: C.icon_size = C.icon_size - 16 < 32 ? 32 : C.icon_size - 16; set_pref_redraw(); break;
    case CMD_ZOOM_IN: C.scale = C.scale + 0.1 > 2.5 ? 2.5 : C.scale + 0.1; style_changed(); break; case CMD_ZOOM_OUT: C.scale = C.scale - 0.1 < 0.6 ? 0.6 : C.scale - 0.1; style_changed(); break;
    case CMD_FONT_PLUS: C.font_size = C.font_size + 1 > 28 ? 28 : C.font_size + 1; style_changed(); break; case CMD_FONT_MINUS: C.font_size = C.font_size - 1 < 9 ? 9 : C.font_size - 1; style_changed(); break;
    case CMD_BACK: go_back(); break; case CMD_FWD: go_fwd(); break; case CMD_UP: go_up(); break; case CMD_HOME: navigate(L"::quick", 1); break; case CMD_PC: navigate(L"", 1); break; case CMD_FAV: navigate(L"::fav", 1); break; case CMD_RECENT: navigate(L"::recent", 1); break;
    case CMD_DARK: C.style_dark = !C.style_dark; style_changed(); break; case CMD_RESET_ACCENT: C.style_accent[0] = 0; style_changed(); break; case CMD_STYLEFONTS: C.style_fonts = !C.style_fonts; style_changed(); break;
    case CMD_STYLES: show_styles(); break; case CMD_SETTINGS: show_settings(); break; case CMD_ABOUT: show_about(); break;
    case CMD_OSNEXT: { int i = style_index(C.os_style); int k = 0; for (int q = 0; q < (int)NSTYLES; q++) if (STYLE_ORDER[q] == i) k = q; scpy(C.os_style, 16, OS_STYLES[STYLE_ORDER[(k + 1) % NSTYLES]].key); style_changed(); WCHAR m[80]; wfmt(m, 80, L"Look: %ls", cur_style()->label); toast(m); break; }
    case CMD_ACCENT0: { PMenu *ac = pm_new(); add_accent_menu(ac); popup_at(ac, g_rb[0].left, LY.strip.bottom); pm_free(ac); break; }
    case CMD_SUBFOLDERS: C.search_subfolders = !C.search_subfolders; cfg_save(); if (t->filter[0]) { t->filter[0] = 0; apply_search_text(); } redraw(); break;
    case CMD_RESTORE: C.restore_session = !C.restore_session; cfg_save(); break; case CMD_BACKUP: backup_settings(0); break; case CMD_RESTORE_CFG: backup_settings(1); break;
    case CMD_AUTO_EN: C.autostart_enabled = !C.autostart_enabled; cfg_save(); break; case CMD_AUTO_ADD: add_autostart(); break; case CMD_AUTO_RUN: run_autostart(1); break; case CMD_AUTO_LOGIN: set_run_at_login(!run_at_login_enabled()); cfg_save(); break;
    case CMD_PIN: if (f) { int k = sl_find(&C.pins, f->path); if (k >= 0) sl_del(&C.pins, k); else sl_add(&C.pins, f->path); cfg_save(); rebuild_view(t); redraw(); } break;
    case CMD_QUICKTOGGLE: if (f && f->dir) { int k = sl_find(&C.quick, f->path); if (k >= 0) sl_del(&C.quick, k); else sl_add(&C.quick, f->path); cfg_save(); g_nav_dirty = 1; if (!wcscmp(t->path, L"::quick")) reload(1); redraw(); } break;
    case CMD_NAV_UNPIN: { int k = g_nav_unpin[0] ? sl_find(&C.quick, g_nav_unpin) : -1; if (k >= 0) { sl_del(&C.quick, k); cfg_save(); g_nav_dirty = 1; if (!wcscmp(curtab()->path, L"::quick")) reload(1); redraw(); } } break;
    case CMD_ICO_ITEM: pick_icon(0); break; case CMD_ICO_EXTWIN: ext_icon_window(); break;
    case CMD_ICO_FOLDERRESET: set_map(&C.icon_map, L"::folder", NULL); cicons_flush(); cfg_save(); reload(1); toast(L"Folders use the normal icon again"); break;
    case CMD_ICO_BTN: toast(L"Button icons belong to the layout editor, which is not part of this edition"); break; case CMD_ICO_SETTINGS: g_st_tab0 = 6; show_settings(); break;
    case CMD_SCAN_BACKUPS: scan_backups(1); toast(L"Scanning for .gs / .wcb backup files..."); break;
    case CMD_FAVTOGGLE: if (f) { int k = sl_find(&C.favorites, f->path); if (k >= 0) sl_del(&C.favorites, k); else sl_add(&C.favorites, f->path); cfg_save(); g_nav_dirty = 1; redraw(); } break;
    case CMD_TABCLOSE: close_tab(g_tab_ctx); break; case CMD_TABPIN: if (g_tab_ctx < S.ntabs) { S.tabs[g_tab_ctx].pinned = !S.tabs[g_tab_ctx].pinned; redraw(); } break; case CMD_TABDUP: if (g_tab_ctx < S.ntabs) new_tab(S.tabs[g_tab_ctx].path); break;
    case CMD_TABOTHERS: for (int i = S.ntabs - 1; i >= 0; i--) if (i != g_tab_ctx && !S.tabs[i].pinned) { if (i < g_tab_ctx) g_tab_ctx--; close_tab(i); } break;
    case CMD_SHORTCUT: create_shortcuts(1); break; case CMD_SHORTCUT_HERE: create_shortcuts(0); break;
    case CMD_FOLDERCOLOR: { Item *fi = f; if (fi && fi->dir) { PMenu *c = pm_new(); for (int i = 0; i < 12; i++) pm_swatch(c, CMD_COLOR0 + i, FOLDER_PAL_NAMES[i], RGB((FOLDER_PALETTE[i] >> 16) & 255, (FOLDER_PALETTE[i] >> 8) & 255, FOLDER_PALETTE[i] & 255), 0); pm_sep(c); mi(c, CMD_FOLDERCOLOR_CLEAR, L"Default colour", 0, 1); POINT pt; GetCursorPos(&pt); int r = pm_track(c, pt.x, pt.y); pm_free(c); if (r) PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(r, 0), 0); } else toast(L"Select a folder first"); break; }
    case CMD_FOLDERCOLOR_CLEAR: apply_folder_color(-1); break;
    case CMD_SETICON: pick_icon(0); break; case CMD_SETICON_EXT: pick_icon(1); break; case CMD_SETICON_DIR: pick_icon(2); break; case CMD_ICO_LIB: { Item *f = focus_item(t); if (!f) { toast(L"Select a file or folder first"); break; } WCHAR ic[MAX_PATH]; if (icon_lib_window(ic, NULL)) { set_map(&C.icon_map, f->path, ic); cicons_flush(); cfg_save(); reload(1); toast(L"Custom icon set"); } break; }
    case CMD_CLEARICON: clear_icon(); break; case CMD_ICO_EXTREMOVE: clear_ext_icon(); break;
    case CMD_EXTRACT_HERE: extract_dest(0); break; case CMD_EXTRACT_NAME: extract_dest(1); break; case CMD_EXTRACT_TO: extract_dest(2); break;
    case CMD_EXTRACT_MENU: { PMenu *m = pm_new(); add_extract_menu(m, 1); POINT pt; GetCursorPos(&pt); int r = pm_track(m, pt.x, pt.y); pm_free(m); if (r) do_cmd(r); break; }
    case CMD_COMPRESS_ZIP: start_compress(L"zip"); break; case CMD_COMPRESS_TAR: start_compress(L"tar"); break; case CMD_COMPRESS_TGZ: start_compress(L"tgz"); break; case CMD_COMPRESS_7Z: start_compress(L"7z"); break; case CMD_COMPRESS_RAR: start_compress(L"rar"); break;
    case CMD_SRCH_PINCUR: { WCHAR q[256]; GetWindowTextW(S.e_search, q, 256); if (q[0] && sl_find(&C.search_pins, q) < 0) { sl_add(&C.search_pins, q); cfg_save(); toast(L"Search pinned"); } break; }
    case CMD_SRCH_CLEAR: sl_clear(&C.search_hist); cfg_save(); break;
    case CMD_PVFULL: pv_open_full(); break; case CMD_PVCLOSE: pv_close_full(); break;
    }
}

/* ========================================================================== */
/* EDIT CONTROLS, INPUT, WINDOW PROCEDURE, MAIN                               */
/* ========================================================================== */
static void place_edits(void) {
    if (!S.hwnd || !S.e_search || !S.ntabs) return; RECT rc; GetClientRect(S.hwnd, &rc); do_layout(rc.right, rc.bottom); int eh = px(C.font_size) + px(6); RECT s = LY.search, a = LY.addr; int ix = s.left + px(6) + (s.bottom - s.top);
    MoveWindow(S.e_search, ix, (s.top + s.bottom) / 2 - eh / 2, LY.sub.left - px(10) - ix, eh, TRUE); MoveWindow(S.e_addr, a.left + px(6), (a.top + a.bottom) / 2 - eh / 2, a.right - a.left - px(12), eh, TRUE);
}
static void show_addr(void) { Tab *t = curtab(); S.addr_edit = 1; SetWindowTextW(S.e_addr, (!t->path[0] || is_special(t->path)) ? L"" : t->path); place_edits(); ShowWindow(S.e_addr, SW_SHOW); SetFocus(S.e_addr); SendMessageW(S.e_addr, EM_SETSEL, 0, -1); redraw(); }
static void hide_addr(void) { S.addr_edit = 0; ShowWindow(S.e_addr, SW_HIDE); redraw(); }
static void begin_rename(void) {
    AV_BLOCK();
    Tab *t = curtab(); Item *it = focus_item(t); if (!it || it->kind == 1 || sel_count(t, NULL) != 1) return; ensure_visible(t->focus); RECT r = item_rect(t->focus); int m = view_mode(), eh = px(C.font_size) + px(6); RECT e;
    if (m == 0) { int c[5]; col_x(LY.body.right - LY.body.left, c); e = (RECT){ r.left + px(10) + gutter() + px(26), r.top + (r.bottom - r.top - eh) / 2, r.left + c[1] - px(6), 0 }; } else if (m == 1) e = (RECT){ r.left + px(2), r.bottom - eh - px(4), r.right - px(2), 0 }; else e = (RECT){ r.left + px(56), r.top + px(6), r.right - px(6), 0 };
    S.rename_item = t->view[t->focus]; SetWindowTextW(S.e_rename, it->name); MoveWindow(S.e_rename, e.left, e.top, e.right - e.left, eh, TRUE); ShowWindow(S.e_rename, SW_SHOW); SetFocus(S.e_rename);
    int len = lstrlenW(it->name); const WCHAR *dot = wcsrchr(it->name, '.'); int stop = (!it->dir && dot && dot != it->name) ? (int)(dot - it->name) : len; SendMessageW(S.e_rename, EM_SETSEL, 0, stop);
}
static void rename_end(int commit) {
    if (S.rename_item == -2) { WCHAR nn[64]; GetWindowTextW(S.e_rename, nn, 64); ShowWindow(S.e_rename, SW_HIDE); S.rename_item = -1; SetFocus(S.hwnd); int l = lstrlenW(nn); while (l && nn[l - 1] == ' ') nn[--l] = 0; if (commit && nn[0]) lay_save_named(nn); return; }
    if (S.rename_item < 0) return; Tab *t = curtab(); int idx = S.rename_item; S.rename_item = -1; WCHAR nn[256]; GetWindowTextW(S.e_rename, nn, 256); ShowWindow(S.e_rename, SW_HIDE); SetFocus(S.hwnd); if (!commit || idx >= t->n) return;
    Item *it = &t->it[idx]; int l = lstrlenW(nn); while (l && nn[l - 1] == ' ') nn[--l] = 0; if (!nn[0] || !wcscmp(nn, it->name)) return; if (wcspbrk(nn, L"\\/:*?\"<>|")) { toast(L"A name cannot contain \\ / : * ? \" < > |"); return; }
    if (!wcscmp(t->path, L"::games")) { game_rename(it->ord, nn); return; }
    if (!wcscmp(t->path, L"::winlator")) { wlb_rename(it->ord, nn); return; }
    WCHAR par[MAX_PATH], np[MAX_PATH]; parent_of(it->path, par); path_join(np, MAX_PATH, par, nn); if (path_exists(np) && !wieq(np, it->path)) { toast(L"An item with that name already exists"); return; } if (!MoveFileW(it->path, np)) { toast(L"Rename failed"); return; }
    int pk = sl_find(&C.pins, it->path); if (pk >= 0) { free(C.pins.v[pk]); C.pins.v[pk] = wdup(np); } reload(0); for (int i = 0; i < t->nv; i++) if (wieq(t->it[t->view[i]].path, np)) { sel_view(i, 0, 0); ensure_visible(i); break; }
}
static LRESULT CALLBACK edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_ESCAPE)) { PostMessageW(S.hwnd, WM_APP_EDITKEY, (WPARAM)h, wp == VK_RETURN); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_DOWN && h == S.e_search) { search_menu(); return 0; } if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    if (msg == WM_KILLFOCUS) PostMessageW(S.hwnd, WM_APP_EDITKEY, (WPARAM)h, 2); return CallWindowProcW(S.edit_old, h, msg, wp, lp);
}
static void apply_search_text(void) {
    Tab *t = curtab(); WCHAR q[256]; GetWindowTextW(S.e_search, q, 256); if (!wcscmp(q, t->filter)) return; scpy(t->filter, 256, q); t->scroll = 0;
    if (!q[0]) { cancel_search(); t->searching = 0; reload(0); } else if (t->path[0] && !is_special(t->path) && C.search_subfolders) start_search(q); else { cancel_search(); t->searching = 0; rebuild_view(t); redraw(); }
}
static void on_editkey(HWND h, int act) {
    if (h == S.e_rename) { if (act == 1) rename_end(1); else if (act == 0) rename_end(0); else if (IsWindowVisible(h)) rename_end(1); }
    else if (h == S.e_addr) { if (!S.addr_edit) return; if (act == 1) { WCHAR p[MAX_PATH]; GetWindowTextW(h, p, MAX_PATH); hide_addr(); SetFocus(S.hwnd); navigate(p[0] ? p : L"", 1); } else { hide_addr(); if (act == 0) SetFocus(S.hwnd); } }
    else if (h == S.e_search) { if (act == 0) { set_search_text(L""); apply_search_text(); SetFocus(S.hwnd); } else if (act == 1) { apply_search_text(); WCHAR q[256]; GetWindowTextW(S.e_search, q, 256); if (q[0]) { sl_front(&C.search_hist, q, 20); cfg_save(); } SetFocus(S.hwnd); } }
}
/* ---- hit regions for hover redraw keys ---- */
static int region_at(int x, int y) {
    const RECT *rs[] = { &LY.back, &LY.fwd, &LY.up, &LY.refresh, &LY.menu, &LY.setb, &LY.cmdb, &LY.osb, &LY.sub, &LY.sdrop, &LY.ribcol, &LY.views[0], &LY.views[1], &LY.views[2], &LY.split };
    for (int i = 0; i < 15; i++) if (in_rect(rs[i], x, y)) return i + 1; for (int i = 0; i < 3; i++) if (in_rect(&LY.capbtn[i], x, y)) return 20 + i; for (int i = 0; i < RIB_N; i++) if (in_rect(&LY.ribtab[i], x, y)) return 30 + i;
    for (int i = 0; i < g_nrb; i++) if (in_rect(&g_rb[i], x, y)) return 40 + i; if (TABS_ON()) { for (int i = 0; i < S.ntabs; i++) if (in_rect(&g_tabr[i], x, y)) return 70 + i; if (in_rect(&g_tabplus, x, y)) return 100; }
    for (int i = 0; i < S.ncrumbs; i++) if (in_rect(&S.crumbs[i].r, x, y)) return 110 + i; return 0;
}
static void scroll_by(int d) { Tab *t = curtab(); t->scroll += d; clamp_scroll(); redraw(); }
static void sb_drag_to(int y) { Tab *t = curtab(); int th = total_h(), vh = LY.sb.bottom - LY.sb.top; if (th <= vh) return; int tl = vh * vh / th; if (tl < px(24)) tl = px(24); int rng = vh - tl, mx = th - vh; if (rng <= 0) return; int ty = y - S.sb_off - LY.sb.top; if (ty < 0) ty = 0; if (ty > rng) ty = rng; t->scroll = (int)((double)ty / rng * mx); redraw(); }
static void click_header(int x) { int c[5]; col_x(LY.body.right - LY.body.left, c); static const WCHAR *k[4] = { L"name", L"date", L"type", L"size" }; int rx = x - LY.hdr.left; for (int i = 0; i < 4; i++) if (rx >= c[i] && rx < c[i + 1]) { sort_by(k[i]); return; } }
static int g_splitdrag, g_defer_vi = -1, g_pvcap;
static unsigned char *g_rbbase;
static void cap_action(int i) {
    int a = LY.capkind == 1 ? (i == 0 ? 2 : i == 1 ? 0 : 1) : i;   /* 0 min 1 max 2 close */
    if (a == 0) ShowWindow(S.hwnd, SW_MINIMIZE); else if (a == 1) ShowWindow(S.hwnd, IsZoomed(S.hwnd) ? SW_RESTORE : SW_MAXIMIZE); else PostMessageW(S.hwnd, WM_CLOSE, 0, 0);
}
static void rubber_update(int x, int y, int ctrl) {
    Tab *t = curtab(); g_in.rb_x1 = x - LY.body.left; g_in.rb_y1 = y - LY.body.top + t->scroll; if (y < LY.body.top) { t->scroll -= px(18); } else if (y > LY.body.bottom) { t->scroll += px(18); } clamp_scroll();
    int y0 = g_in.rb_y0 - t->scroll + LY.body.top, y1 = g_in.rb_y1 - t->scroll + LY.body.top; RECT q = { (g_in.rb_x0 < g_in.rb_x1 ? g_in.rb_x0 : g_in.rb_x1) + LY.body.left, y0 < y1 ? y0 : y1, (g_in.rb_x0 < g_in.rb_x1 ? g_in.rb_x1 : g_in.rb_x0) + LY.body.left, y0 < y1 ? y1 : y0 };
    for (int i = 0; i < t->nv; i++) { RECT r = item_rect(i); RECT in = r; if (view_mode() == 0 && C.list_drag) { in.left += px(6); in.right = in.left + px(260); } int hit = !(r.bottom < q.top || r.top > q.bottom) && !(in.right < q.left || in.left > q.right); Item *it = &t->it[t->view[i]]; if (it->kind == 1) continue; it->sel = (ctrl && g_rbbase && g_rbbase[i]) ? !hit || 1 : hit; if (ctrl && g_rbbase && g_rbbase[i]) it->sel = 1; }
    redraw();
}
static void do_drop(int ctrl) {
    AV_BLOCK();
    Tab *t = curtab(); WCHAR dest[MAX_PATH] = L""; if (g_in.drop_item >= 0 && g_in.drop_item < t->nv) { Item *d = &t->it[t->view[g_in.drop_item]]; if (d->dir && !d->sel && d->kind != 1) scpy(dest, MAX_PATH, d->path); }
    else if (g_in.drop_nav >= 0 && g_in.drop_nav < S.nnav) { NavEnt *e = &S.nav[g_in.drop_nav]; if (e->path[0] && !is_special(e->path) && dir_exists(e->path)) scpy(dest, MAX_PATH, e->path); }
    if (!dest[0]) return; SL s = { 0 }; collect_sel(t, &s); int ok = s.n > 0; for (int i = 0; i < s.n; i++) if (under_path(dest, s.v[i])) ok = 0; if (ok) { WCHAR par[MAX_PATH]; parent_of(s.v[0], par); if (!ctrl && wieq(par, dest)) ok = 0; }
    if (ok && C.confirm_ops) { WCHAR m[MAX_PATH + 120]; wfmt(m, MAX_PATH + 120, L"%ls %d item(s) to:\n%ls ?", ctrl ? L"Copy" : L"Move", s.n, dest); if (fm_msgbox(m, ctrl ? L"Confirm copy" : L"Confirm move", MB_YESNO | MB_ICONQUESTION) != IDYES) ok = 0; }
    if (ok) start_transfer(dest, &s, !ctrl); else toast(L"Cancelled / cannot drop here"); sl_clear(&s); free(s.v);
}
static void ribbon_click(int i) {
    int id = g_rb_id[i]; if (!id) return; if (id == CMD_SORT_NAME + 0x4000) { PMenu *m = pm_new(); add_sort_menu(m); popup_at(m, g_rb[i].left, g_rb[i].bottom); pm_free(m); return; }
    if (id == CMD_ACCENT0 + 0x4000) { PMenu *m = pm_new(); add_accent_menu(m); popup_at(m, g_rb[i].left, g_rb[i].bottom); pm_free(m); return; }
    if (id == CMD_EXTRACT_MENU) { PMenu *m = pm_new(); add_extract_menu(m, 1); popup_at(m, g_rb[i].left, g_rb[i].bottom); pm_free(m); return; }
    if (id == CMD_FOLDERCOLOR) { Item *f = focus_item(curtab()); if (!f || !f->dir) { toast(L"Select a folder first"); return; } PMenu *c = pm_new(); for (int k = 0; k < 12; k++) pm_swatch(c, CMD_COLOR0 + k, FOLDER_PAL_NAMES[k], RGB((FOLDER_PALETTE[k] >> 16) & 255, (FOLDER_PALETTE[k] >> 8) & 255, FOLDER_PALETTE[k] & 255), 0); pm_sep(c); mi(c, CMD_FOLDERCOLOR_CLEAR, L"Default colour", 0, 1); popup_at(c, g_rb[i].left, g_rb[i].bottom); pm_free(c); return; }
    if (id == CMD_SETICON) { Item *f = focus_item(curtab()); PMenu *ic = pm_new(); mi(ic, CMD_SETICON, L"For this item...", 0, f != NULL); mi(ic, CMD_SETICON_EXT, L"For all files of this type...", 0, f && !f->dir); mi(ic, CMD_SETICON_DIR, L"For all folders...", 0, 1); pm_sep(ic); mi(ic, CMD_CLEARICON, L"Remove icon of this item", 0, f != NULL); mi(ic, CMD_ICO_EXTREMOVE, L"Remove icon of all files of this type", 0, f && !f->dir); mi(ic, CMD_ICO_FOLDERRESET, L"Remove icon of all folders", 0, 1); popup_at(ic, g_rb[i].left, g_rb[i].bottom); pm_free(ic); return; }
    if (id == CMD_OPENWITH) { Item *f = focus_item(curtab()); if (f && !f->dir) { PMenu *m = pm_new(); ow_collect(); for (int k = 0; k < g_now; k++) mi(m, CMD_OW0 + k, g_ow[k].name, 0, 1); pm_sep(m); mi(m, CMD_OW_MORE, L"Choose another app...", 0, 1); popup_at(m, g_rb[i].left, g_rb[i].bottom); pm_free(m); } return; }
    PostMessageW(S.hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
}
static void on_lbutton(int x, int y, WPARAM wp) {
    Tab *t = curtab(); SetFocus(S.hwnd); int ctrl = (wp & MK_CONTROL) != 0, shift = (wp & MK_SHIFT) != 0; g_defer_vi = -1;
    if (g_ed) { lay_down(x, y); SetCapture(S.hwnd); return; }
    for (int sl = 0; sl < MAXPG; sl++) if (g_pgs[sl].active && g_pg_cancel[sl].right > g_pg_cancel[sl].left && in_rect(&g_pg_cancel[sl], x, y)) { g_pgs[sl].cancel = 1; redraw(); return; }
    for (int k = 0; k < g_nlr; k++) if (in_rect(&g_lrect[k], x, y)) { WCHAR id[4]; wfmt(id, 4, L"L%d", k); LOv *o = lay_find(id, 0); if (o && !wcsncmp(o->path, L"cmd:", 4)) { g_rb[63] = g_lrect[k]; g_rb_id[63] = _wtoi(o->path + 4); ribbon_click(63); return; } if (o && o->path[0]) { Item tmp; memset(&tmp, 0, sizeof tmp); scpy(tmp.path, MAX_PATH, o->path); scpy(tmp.name, 256, base_name(o->path)); tmp.dir = dir_exists(o->path); open_item(&tmp); return; } }
    for (int i = 0; i < 3; i++) if (in_rect(&LY.capbtn[i], x, y)) { cap_action(i); return; }
    for (int i = 0; i < RIB_N; i++) if (in_rect(&LY.ribtab[i], x, y)) { g_tdk = 2; g_tdp = i; g_td = 0; g_tdx = x; g_tdto = -1; SetCapture(S.hwnd); return; }   /* a click opens the tab on release; a drag moves it */
     if (in_rect(&LY.ribcol, x, y)) { do_cmd(CMD_RIBBON); return; }
    if (LY.has_strip && in_rect(&LY.strip, x, y)) { for (int i = 0; i < g_nrb; i++) if (in_rect(&g_rb[i], x, y)) { ribbon_click(i); return; } return; }
    if (in_rect(&LY.back, x, y)) { go_back(); return; } if (in_rect(&LY.fwd, x, y)) { go_fwd(); return; } if (in_rect(&LY.up, x, y)) { go_up(); return; } if (in_rect(&LY.refresh, x, y)) { nav_cache_flush(); g_nav_dirty = 1; reload(1); return; }
    if (in_rect(&LY.menu, x, y)) { main_menu(); return; } if (in_rect(&LY.setb, x, y)) { do_cmd(CMD_SETTINGS); return; } if (in_rect(&LY.cmdb, x, y)) { open_cmd(); return; } if (in_rect(&LY.osb, x, y)) { do_cmd(CMD_OSNEXT); return; }
    if (in_rect(&LY.sub, x, y)) { do_cmd(CMD_SUBFOLDERS); return; } if (in_rect(&LY.sdrop, x, y)) { search_menu(); return; } if (in_rect(&LY.search, x, y)) { SetFocus(S.e_search); return; }
    if (in_rect(&LY.addr, x, y)) { for (int i = 0; i < S.ncrumbs; i++) if (in_rect(&S.crumbs[i].r, x, y)) { navigate(S.crumbs[i].path, 1); return; } show_addr(); return; }
    if (TABS_ON() && y >= LY.tabs.top && y < LY.tabs.bottom) { for (int i = 0; i < S.ntabs; i++) if (in_rect(&g_tabr[i], x, y)) { if (S.ntabs > 1 && !S.tabs[i].pinned && x > g_tabr[i].right - px(24)) { close_tab(i); return; } if (i != S.cur) switch_tab(i); g_tdk = 1; g_tdp = i; g_td = 0; g_tdx = x; g_tdto = -1; SetCapture(S.hwnd); return; } if (in_rect(&g_tabplus, x, y)) new_tab(NULL); return; }
    for (int i = 0; i < 3; i++) if (in_rect(&LY.views[i], x, y)) { do_cmd(CMD_VDET + i); return; }
    if (LY.split.right > LY.split.left && in_rect(&LY.split, x, y)) { g_splitdrag = 1; SetCapture(S.hwnd); return; }
    if (in_rect(&LY.nav, x, y)) { int i = nav_hit(x, y); if (i < 0) return; NavEnt *e = &S.nav[i];
        if (e->root && x < LY.nav.left + px(22) && e->sect < 4) { C.nav_col ^= 1 << e->sect; cfg_save(); nav_rebuild(); redraw(); return; }
        if (!e->root && e->exp >= 0 && nav_arrow_hit(e, x)) { nav_toggle(i); return; }
        if (e->root || e->sect == 7) { g_navd_pend = i; g_navd_x = x; g_navd_y = y; SetCapture(S.hwnd); return; }
        WCHAR p[MAX_PATH]; scpy(p, MAX_PATH, e->path); navigate(p, 1); return; }
    if (LY.preview.right > LY.preview.left && in_rect(&LY.preview, x, y)) { POINT pt = { x, y }; ClientToScreen(S.hwnd, &pt); if (pv_click(&g_pc_panel, x, y, pt.x, pt.y + px(20))) { if (g_pc_panel.selecting || g_pc_panel.dragv || g_pc_panel.dragh) { g_pvcap = 1; SetCapture(S.hwnd); } redraw(); } return; }
    if (view_mode() == 0 && in_rect(&LY.hdr, x, y)) { click_header(x); return; }
    if (in_rect(&LY.sb, x, y)) { int th = total_h(), vh = LY.sb.bottom - LY.sb.top; if (th <= vh) return; int tl = vh * vh / th; if (tl < px(24)) tl = px(24); int rng = vh - tl, mx = th - vh, ty = LY.sb.top + (int)((double)t->scroll / mx * rng);
        if (y >= ty && y < ty + tl) { S.dragsb = 1; S.sb_off = y - ty; SetCapture(S.hwnd); } else scroll_by(y < ty ? -(vh - px(20)) : (vh - px(20))); return; }
    if (in_rect(&LY.body, x, y)) { int vi = hit_item(x, y);
        if (vi >= 0) { Item *it = &t->it[t->view[vi]]; if (C.checkboxes && it->kind != 1) { RECT cb = check_rect(vi); if (in_rect(&cb, x, y)) { sel_view(vi, 1, 0); return; } }
            if (it->sel && !ctrl && !shift && sel_count(t, NULL) > 1) { g_defer_vi = vi; t->focus = vi; } else sel_view(vi, ctrl, shift);
            if (C.drag_drop && it->kind != 1 && !av_is(t->path) && (view_mode() != 0 || C.list_drag)) { g_in.drag_pend = 1; g_in.drag_x0 = x; g_in.drag_y0 = y; SetCapture(S.hwnd); }
            else if (view_mode() == 0 && !C.list_drag && C.rubber && it->kind != 1) {   /* list view: dragging over files / folders selects them */
                free(g_rbbase); g_rbbase = (unsigned char *)calloc(t->nv + 1, 1); for (int i = 0; i < t->nv; i++) g_rbbase[i] = (ctrl || shift) ? t->it[t->view[i]].sel : 0; g_in.rb_on = 1; g_in.rb_x0 = x - LY.body.left; g_in.rb_y0 = y - LY.body.top + t->scroll; g_in.rb_x1 = g_in.rb_x0; g_in.rb_y1 = g_in.rb_y0; SetCapture(S.hwnd); } }
        else if (C.rubber) { if (!ctrl && !shift) { sel_clear(t); } free(g_rbbase); g_rbbase = (unsigned char *)calloc(t->nv + 1, 1); for (int i = 0; i < t->nv; i++) g_rbbase[i] = t->it[t->view[i]].sel; g_in.rb_on = 1; g_in.rb_x0 = x - LY.body.left; g_in.rb_y0 = y - LY.body.top + t->scroll; g_in.rb_x1 = g_in.rb_x0; g_in.rb_y1 = g_in.rb_y0; SetCapture(S.hwnd); }
        else if (!ctrl && !shift) { sel_clear(t); preview_update(); redraw(); } }
}
static void on_lbuttonup(int x, int y) {
    Tab *t = curtab(); int was = 0; if (g_ed) { lay_up(); ReleaseCapture(); return; }
    if (g_tdp >= 0) {
        int p = g_tdp, k = g_tdk, dr = g_td, to = g_tdto; g_tdp = -1; g_td = 0; g_tdto = -1; ReleaseCapture();
        if (dr && to >= 0) { if (k == 1) tab_move(p, to); else { rib_move(p, to); cfg_save(); } place_edits(); } else if (k == 2) do_cmd(CMD_TAB0 + p);
        redraw(); return;
    }
    if (S.dragsb) { S.dragsb = 0; was = 1; } if (g_splitdrag) { g_splitdrag = 0; cfg_save(); was = 1; }
    if (g_pvcap) { g_pvcap = 0; pv_up(&g_pc_panel); was = 1; }
    if (g_navd_pend >= 0 || g_navd) { int pend = g_navd_pend, dragged = g_navd, drop = g_navd_drop, after = g_navd_after; g_navd_pend = -1; g_navd = 0; g_navd_drop = -1; ReleaseCapture();
        if (dragged) { if (pend >= 0 && pend < S.nnav && drop >= 0) { int from = S.nav[pend].blk; int to = after ? (drop > from ? drop : drop + 1) : (drop > from ? drop - 1 : drop); if (to < 0) to = 0; if (to >= g_nav_nk) to = g_nav_nk - 1; nav_move_block(from, to); } nav_rebuild(); redraw(); return; }
        if (pend >= 0 && pend < S.nnav) { WCHAR p[MAX_PATH]; scpy(p, MAX_PATH, S.nav[pend].path); navigate(p, 1); } return; }
    if (g_in.rb_on) { if (g_defer_vi >= 0 && g_in.rb_x1 == g_in.rb_x0 && g_in.rb_y1 == g_in.rb_y0) sel_view(g_defer_vi, 0, 0); g_in.rb_on = 0; free(g_rbbase); g_rbbase = NULL; was = 1; int f = -1; for (int i = 0; i < t->nv; i++) if (t->it[t->view[i]].sel) { f = i; break; } t->focus = f; t->anchor = f; preview_update(); }
    if (g_in.dragging) { g_in.dragging = 0; was = 1; do_drop(GetKeyState(VK_CONTROL) < 0); g_in.drop_item = g_in.drop_nav = -1; }
    else if (g_in.drag_pend) { g_in.drag_pend = 0; was = 1; if (g_defer_vi >= 0) sel_view(g_defer_vi, 0, 0); }
    g_defer_vi = -1; (void)x; (void)y; if (was) { ReleaseCapture(); redraw(); }
}
static void on_mousemove(int x, int y, WPARAM wp) {
    Tab *t = curtab(); if (g_ed) { lay_move(x, y); return; }
    if (g_tdp >= 0) {
        if (!(wp & MK_LBUTTON)) { g_tdp = -1; g_td = 0; g_tdto = -1; ReleaseCapture(); redraw(); return; }
        if (!g_td && abs(x - g_tdx) > px(6)) g_td = 1;
        if (g_td) { int to = -1; if (g_tdk == 1) { for (int k = 0; k < S.ntabs; k++) if (x < g_tabr[k].right) { to = k; break; } if (to < 0) to = S.ntabs - 1; }
            else { for (int q = 0; q < RIB_N; q++) if (x < LY.ribtab[rib_id_at(q)].right) { to = q; break; } if (to < 0) to = RIB_N - 1; } g_tdto = to; }
        redraw(); return;
    }
    if (g_navd_pend >= 0) { if (!g_navd && (abs(x - g_navd_x) > px(6) || abs(y - g_navd_y) > px(6))) g_navd = 1;
        if (g_navd) { int ni = nav_hit(x, y); g_navd_drop = -1; if (ni >= 0) { NavEnt *e = &S.nav[ni]; int rh = px(cur_style()->nav_row); int ry = LY.nav.top + px(4) - S.nav_scroll + ni * rh; g_navd_drop = e->blk; g_navd_after = y > ry + rh / 2 && (ni == S.nnav - 1 || S.nav[ni + 1].blk != e->blk); if (!g_navd_after && ni > 0 && S.nav[ni - 1].blk == e->blk) g_navd_drop = e->blk; if (g_navd_drop == S.nav[g_navd_pend].blk) g_navd_drop = -1; } redraw(); } return; }
    if (g_splitdrag) { int W = C.nav_right ? LY.nav.left : LY.status.right; int dv = C.pv_dock == 2 ? (int)((LY.preview.bottom - y)) : C.pv_dock == 1 ? (int)(x - LY.preview.left) : (int)(W - x); C.preview_width = (int)(dv / C.scale); if (C.preview_width < 160) C.preview_width = 160; g_pv_override = 1; place_edits(); redraw(); return; }
    if (g_pvcap) { pv_move(&g_pc_panel, x, y); return; } if (S.dragsb) { sb_drag_to(y); return; }
    if (g_in.rb_on) { rubber_update(x, y, (wp & MK_CONTROL) != 0); return; }
    if (g_in.drag_pend && (wp & MK_LBUTTON)) { if (!g_in.dragging && (abs(x - g_in.drag_x0) > px(6) || abs(y - g_in.drag_y0) > px(6))) { g_in.dragging = 1; g_defer_vi = -1; } }
    if (g_in.dragging) { g_in.drop_item = -1; g_in.drop_nav = -1; int vi = hit_item(x, y); if (vi >= 0) { Item *d = &t->it[t->view[vi]]; if (d->dir && !d->sel && d->kind != 1) g_in.drop_item = vi; } else if (in_rect(&LY.nav, x, y)) { int ni = nav_hit(x, y); if (ni >= 0 && !S.nav[ni].root) g_in.drop_nav = ni; } redraw(); }
}
static void on_key(WPARAM vk) {
    Tab *t = curtab(); int ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0; int m = view_mode(), cw = 1, ch = 1, per = 1; if (m) cell_geom(&cw, &ch, &per);
    int vis = (LY.body.bottom - LY.body.top) / (m == 0 ? px(cur_style()->row_h) : ch) * (m == 0 ? 1 : per); if (vis < 1) vis = 1; int nf = t->focus, step = 0;
    if (g_ed) { if (vk == VK_ESCAPE) lay_set_ed(0); return; }
    if (alt && vk == VK_LEFT) { go_back(); return; } if (alt && vk == VK_RIGHT) { go_fwd(); return; } if (alt && vk == VK_RETURN) { show_properties(focus_item(t)); return; }
    switch (vk) {
    case VK_UP: step = m ? -per : -1; break; case VK_DOWN: step = m ? per : 1; break; case VK_LEFT: if (m) step = -1; break; case VK_RIGHT: if (m) step = 1; break; case VK_PRIOR: step = -vis; break; case VK_NEXT: step = vis; break;
    case VK_HOME: nf = 0; break; case VK_END: nf = t->nv - 1; break; case VK_RETURN: if (ctrl) return; open_item(focus_item(t)); return;
    case VK_BACK: go_up(); return; case VK_F2: begin_rename(); return; case VK_F5: do_cmd(CMD_REFRESH); return; case VK_F11: if (g_pv.kind >= PK_TEXT) pv_open_full(); return; case VK_DELETE: do_delete(shift ? 1 : 0); return; case VK_F4: if (ctrl) close_tab(S.cur); return;
    case VK_TAB: if (ctrl && S.ntabs > 1) switch_tab((S.cur + (shift ? S.ntabs - 1 : 1)) % S.ntabs); return;
    case VK_ESCAPE: if (g_fullwnd) { pv_close_full(); return; } if (t->filter[0]) { set_search_text(L""); apply_search_text(); } else { sel_clear(t); preview_update(); redraw(); } return;
    case 'A': if (ctrl) select_all(); return; case 'C': if (ctrl) { if (g_pv.havesel) pv_copy(0); else do_copy(0); } return; case 'X': if (ctrl) do_copy(1); return; case 'V': if (ctrl) do_paste(); return; case 'T': if (ctrl) new_tab(NULL); return; case 'W': if (ctrl) close_tab(S.cur); return;
    case 'N': if (ctrl && shift) new_item(1); return; case 'L': if (ctrl) show_addr(); return; case 'F': if (ctrl) { SetFocus(S.e_search); SendMessageW(S.e_search, EM_SETSEL, 0, -1); } return;
    case VK_SPACE: if (g_pv.kind == PK_MEDIA) { vid_toggle(); redraw(); } return;
    case VK_OEM_PLUS: case VK_ADD: if (ctrl) do_cmd(CMD_ZOOM_IN); return; case VK_OEM_MINUS: case VK_SUBTRACT: if (ctrl) do_cmd(CMD_ZOOM_OUT); return; default: return; }
    if (!t->nv) return; if (step) nf = (t->focus < 0 ? (step > 0 ? -1 : t->nv) : t->focus) + step; if (nf < 0) nf = 0; if (nf >= t->nv) nf = t->nv - 1; sel_view(nf, 0, shift); ensure_visible(nf); redraw();
}
static void on_char(WCHAR c) {
    if (c < 32 || GetKeyState(VK_CONTROL) < 0) return; Tab *t = curtab(); DWORD now = GetTickCount(); if (now - S.type_t > 1000) S.typebuf[0] = 0; S.type_t = now; int l = lstrlenW(S.typebuf); if (l < 30) { S.typebuf[l] = c; S.typebuf[l + 1] = 0; }
    for (int i = 0; i < t->nv; i++) if (!_wcsnicmp(t->it[t->view[i]].name, S.typebuf, lstrlenW(S.typebuf))) { sel_view(i, 0, 0); ensure_visible(i); redraw(); return; }
}
static void save_session(void) {
    sl_clear(&C.session_tabs); sl_clear(&C.pinned_tabs); for (int i = 0; i < S.ntabs; i++) { sl_add(&C.session_tabs, S.tabs[i].path); if (S.tabs[i].pinned) sl_add(&C.pinned_tabs, S.tabs[i].path); } C.session_cur = S.cur;
    WINDOWPLACEMENT wp; wp.length = sizeof wp; if (GetWindowPlacement(S.hwnd, &wp)) { C.window_w = wp.rcNormalPosition.right - wp.rcNormalPosition.left; C.window_h = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top; C.window_x = wp.rcNormalPosition.left; C.window_y = wp.rcNormalPosition.top; } cfg_save();
}
/* ---- back buffer ---- */
static HDC g_bdc; static HBITMAP g_bbm, g_bold; static int g_bw, g_bh;
static void bb_free(void) { if (g_bdc) { SelectObject(g_bdc, g_bold); DeleteObject(g_bbm); DeleteDC(g_bdc); g_bdc = NULL; g_bbm = NULL; } g_bw = g_bh = 0; }
static void mfv_on_frame(MFV *v) {   /* a new video picture: paint just the video rectangle into the back buffer (no full redraw) */
    if (!v || v != g_mfv) return; v->pending = 0; int busy = pg_any_active() || (S.toast[0] && GetTickCount() - S.toast_t < 3500);
    if (!v->have || !g_bdc) { redraw(); return; }
    if (!g_vid_painted || g_vid_area_wnd != S.hwnd || g_vid_area.right <= g_vid_area.left) { if (++g_vid_miss > 3) { v->paused = 1; return; } redraw(); return; }   /* the panel is not showing the video (hidden): do not keep playing behind it */
    g_vid_miss = 0; if (g_dirty || busy) { redraw(); return; }
    RECT a = g_vid_area; mfv_paint(g_bdc, &a); InvalidateRect(S.hwnd, &a, FALSE);
}
static void bb_ensure(HDC ref, int w, int h) { if (g_bdc && g_bw == w && g_bh == h) return; bb_free(); g_bdc = CreateCompatibleDC(ref); g_bbm = CreateCompatibleBitmap(ref, w, h); g_bold = (HBITMAP)SelectObject(g_bdc, g_bbm); g_bw = w; g_bh = h; g_dirty = 1; }
static LRESULT hit_test(int sx, int sy) {
    RECT wr; GetWindowRect(S.hwnd, &wr); int x = sx - wr.left, y = sy - wr.top, W = wr.right - wr.left, H = wr.bottom - wr.top; int b = px(6);
    if (!g_maxed && !IsZoomed(S.hwnd)) { int l = x < b, r = x >= W - b, tp = y < b, bt = y >= H - b; if (tp && l) return HTTOPLEFT; if (tp && r) return HTTOPRIGHT; if (bt && l) return HTBOTTOMLEFT; if (bt && r) return HTBOTTOMRIGHT; if (l) return HTLEFT; if (r) return HTRIGHT; if (tp) return HTTOP; if (bt) return HTBOTTOM; }
    for (int i = 0; i < 3; i++) if (in_rect(&LY.capbtn[i], x, y)) return HTCLIENT; if (y < LY.caption.bottom) return HTCAPTION;
    if (y >= LY.ribtabs.top && y < LY.ribtabs.bottom) { int hit = 0; for (int i = 0; i < RIB_N; i++) if (in_rect(&LY.ribtab[i], x, y)) hit = 1; if (in_rect(&LY.ribcol, x, y)) hit = 1; if (!hit) return HTCAPTION; }   /* empty ribbon-tab strip drags the window */
    if (TABS_ON() && y >= LY.tabs.top && y < LY.tabs.bottom && x > g_tabplus.right + px(12)) return HTCAPTION;
    return HTCLIENT;
}
static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CREATE) { S.hwnd = h; S.rename_item = -1; S.hover_nav = -1; g_in.drop_item = g_in.drop_nav = -1;
        S.e_addr = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, h, NULL, NULL, NULL); S.e_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, h, NULL, NULL, NULL);
        S.e_rename = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, h, NULL, NULL, NULL); HWND es[3] = { S.e_addr, S.e_search, S.e_rename };
        for (int i = 0; i < 3; i++) { WNDPROC o = (WNDPROC)SetWindowLongPtrW(es[i], GWLP_WNDPROC, (LONG_PTR)edit_proc); if (!S.edit_old) S.edit_old = o; } return 0; }
    if (msg == WM_NCCALCSIZE) return 0; if (!S.ntabs) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_NCHITTEST: return hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); case WM_NCACTIVATE: redraw(); return TRUE; case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc); if (rc.right > 0 && rc.bottom > 0) { bb_ensure(dc, rc.right, rc.bottom); if (g_dirty) { g_dirty = 0; draw_client(g_bdc, rc.right, rc.bottom); }
            BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top, g_bdc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY); } EndPaint(h, &ps); return 0; }
    case WM_SIZE: if (wp == SIZE_MINIMIZED) return 0; g_maxed = wp == SIZE_MAXIMIZED; place_edits(); clamp_scroll(); g_dirty = 1; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_WINDOWPOSCHANGED: { WINDOWPOS *wpos = (WINDOWPOS *)lp; if (!(wpos->flags & SWP_NOSIZE) && !IsIconic(h)) { g_dirty = 1; } break; }
    case WM_GETMINMAXINFO: { MINMAXINFO *mm = (MINMAXINFO *)lp; MONITORINFO mi_; memset(&mi_, 0, sizeof mi_); mi_.cbSize = sizeof mi_; if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi_)) { fm_clip_taskbar(&mi_.rcWork); mm->ptMaxPosition.x = mi_.rcWork.left - mi_.rcMonitor.left; mm->ptMaxPosition.y = mi_.rcWork.top - mi_.rcMonitor.top; mm->ptMaxSize.x = mi_.rcWork.right - mi_.rcWork.left; mm->ptMaxSize.y = mi_.rcWork.bottom - mi_.rcWork.top; }
        mm->ptMinTrackSize.x = 640; mm->ptMinTrackSize.y = 420; return 0; }
    case WM_SYSCOMMAND: if ((wp & 0xFFF0) == SC_RESTORE || (wp & 0xFFF0) == SC_MAXIMIZE) g_dirty = 1; break;
    case WM_CTLCOLOREDIT: SetTextColor((HDC)wp, S.pal.text); SetBkColor((HDC)wp, S.pal.input); return (LRESULT)S.br_input;
    case WM_COMMAND: if ((HWND)lp == S.e_search && HIWORD(wp) == EN_CHANGE) { if (!S.noevent) SetTimer(h, TIMER_SEARCH, 400, NULL); return 0; } if (!lp) { int id = LOWORD(wp); if (id == PB_PLAY + 5000) { vid_toggle(); redraw(); } else do_cmd(id); } return 0;
    case WM_APP_EDITKEY: on_editkey((HWND)wp, (int)lp); return 0; case WM_APP_REFRESH: redraw(); return 0; case WM_APP_ASK: { AskReq *a = (AskReq *)lp; if (a->kind == 1) a->result = conflict_dialog(a->text, a->o, a->n, a->remaining, &a->apply); else a->result = fm_msgbox(a->text, a->title, a->flags); return 0; }
    case WM_APP_SCANDONE: { g_scan_busy = 0; ScanRec *hd = (ScanRec *)lp; int n = scan_merge(hd); while (hd) { ScanRec *nx = hd->next; free(hd); hd = nx; }
            if (n) { cfg_save(); cicons_flush(); WCHAR m[96]; wfmt(m, 96, n == 1 ? L"Found 1 existing backup file" : L"Found %d existing backup files", n); toast(m); const WCHAR *tp = curtab()->path; if (!wcscmp(tp, L"::games") || !wcscmp(tp, L"::winlator")) reload(0); }
            return 0; }
        case WM_APP_VFRAME: mfv_on_frame((MFV *)lp); return 0;
        case WM_APP_OPENFILE: { WCHAR *op = (WCHAR *)lp; if (op) { if (path_exists(op)) open_file_path(op); free(op); } return 0; }
        case WM_APP_TASKDONE: { JobRes *jr = (JobRes *)lp; job_release(); wlb_commit_pending(); reload(1); if (jr) toast(jr->msg); if (GetForegroundWindow() != h) FlashWindow(h, TRUE);
        if (jr && jr->errs > 0) pg_report_raw(jr->msg, jr->errs, jr->nerr, jr->errlog); else if (jr && !jr->cancelled && jr->msg[0]) MessageBeep(MB_OK); free(jr); return 0; }
    case WM_APP + 9: show_about(); return 0;
    case WM_TIMER:
        if (wp == TIMER_SEARCH) { KillTimer(h, TIMER_SEARCH); apply_search_text(); }
        else if (wp == TIMER_UI) { poll_search(); pv_app_poll(); if (S.toast[0] && GetTickCount() - S.toast_t > 2900 && GetTickCount() - S.toast_t < 3500) redraw(); if (g_thumb_more) redraw(); if (pg_any_active()) redraw(); }
        else if (wp == TIMER_MORE) { KillTimer(h, TIMER_MORE); redraw(); }
        else if (wp == TIMER_NAV) { static DWORD lastmask; DWORD m = GetLogicalDrives(); if (m != lastmask) { lastmask = m; g_nav_dirty = 1; redraw(); } }
        else if (wp == TIMER_VID) { vid_poll(); if (g_fullwnd) InvalidateRect(g_fullwnd, NULL, FALSE); else if (g_pv.kind == PK_MEDIA) redraw(); }
        return 0;
    case WM_LBUTTONDOWN: on_lbutton(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), wp); return 0;
    case WM_LBUTTONUP: on_lbuttonup(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0;
    case WM_CAPTURECHANGED: if ((HWND)lp != h && (g_in.rb_on || g_in.dragging || g_in.drag_pend || g_navd_pend >= 0)) { g_in.rb_on = g_in.dragging = g_in.drag_pend = 0; g_navd_pend = -1; g_navd = 0; g_navd_drop = -1; redraw(); } return 0;
    case WM_LBUTTONDBLCLK: { int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp); if (in_rect(&LY.caption, x, y) || g_ed) return 0; int vi = hit_item(x, y); if (in_rect(&LY.nav, x, y)) { int ni = nav_hit(x, y); if (ni >= 0 && S.nav[ni].exp >= 0 && !S.nav[ni].root) nav_toggle(ni); return 0; } if (vi >= 0) { sel_view(vi, 0, 0); open_item(focus_item(curtab())); } else if (C.dbl_up && in_rect(&LY.body, x, y) && g_pv.kind != PK_NONE + 99) { go_up(); } else if (view_mode() == 0 && in_rect(&LY.hdr, x, y)) click_header(x); else if (in_rect(&LY.preview, x, y) && g_pv.kind >= PK_TEXT && !in_rect(&g_pc_panel.hdr, x, y)) pv_open_full(); return 0; }
    case WM_RBUTTONDOWN: { int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp); SetFocus(h); if (g_ed) { lay_context(x, y); return 0; } int vi = hit_item(x, y); if (vi >= 0 && !curtab()->it[curtab()->view[vi]].sel) sel_view(vi, 0, 0); else if (vi >= 0) curtab()->focus = vi;
        if (TABS_ON() && y >= LY.tabs.top && y < LY.tabs.bottom) { for (int i = 0; i < S.ntabs; i++) if (in_rect(&g_tabr[i], x, y)) { tab_menu(i, x, y); return 0; } }
        else if (in_rect(&LY.ribtabs, x, y) || in_rect(&LY.strip, x, y)) { PMenu *m = pm_new(); mi(m, CMD_RIBBON, L"Show command strip", C.ribbon_open, 1); popup_at(m, x, y); pm_free(m); }
        else if (in_rect(&LY.nav, x, y)) { nav_menu(x, y); }
        else if (vi >= 0) item_menu(x, y); else if (in_rect(&LY.body, x, y)) { sel_clear(curtab()); preview_update(); redraw(); blank_menu(x, y); } return 0; }
    case WM_MBUTTONUP: { int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp); if (TABS_ON() && y >= LY.tabs.top && y < LY.tabs.bottom) for (int i = 0; i < S.ntabs; i++) if (in_rect(&g_tabr[i], x, y)) { close_tab(i); break; } return 0; }
    case WM_MOUSEMOVE: { static unsigned hk; int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp); g_mx = x; g_my = y; TRACKMOUSEEVENT te = { sizeof te, TME_LEAVE, h, 0 }; TrackMouseEvent(&te);
        if (g_navd_pend >= 0 || g_splitdrag || g_pvcap || S.dragsb || g_in.rb_on || g_in.drag_pend || g_in.dragging) { on_mousemove(x, y, wp); return 0; }
        int ni = nav_hit(x, y); if (!in_rect(&LY.nav, x, y)) ni = -1; S.hover_nav = ni; unsigned k = (unsigned)region_at(x, y) * 1000003u + (unsigned)(hit_item(x, y) + 1) * 131u + (unsigned)(ni + 1);
        if (in_rect(&LY.preview, x, y) && g_pv.kind != PK_NONE) { for (int i = 0; i < g_pc_panel.nb; i++) if (in_rect(&g_pc_panel.b[i].r, x, y)) k = k * 31 + i + 1; }
        if (g_pv.kind == PK_MEDIA && in_rect(&g_pc_panel.mc, x, y)) k = k * 7 + (unsigned)(x / px(12)); if (C.checkboxes) { int vi = hit_item(x, y); if (vi >= 0) { RECT cb = check_rect(vi); if (in_rect(&cb, x, y)) k ^= 0x5bd1e995u; } }
        if (k != hk) { hk = k; redraw(); } return 0; }
    case WM_MOUSELEAVE: g_mx = g_my = -1; S.hover_nav = -1; redraw(); return 0;
    case WM_MOUSEWHEEL: { short d = GET_WHEEL_DELTA_WPARAM(wp); POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt);
        if (LY.has_strip && in_rect(&LY.strip, pt.x, pt.y)) { g_strip_off -= d * px(60) / 120; if (g_strip_off < 0) g_strip_off = 0; redraw(); return 0; }
        if (in_rect(&LY.nav, pt.x, pt.y)) { int tot = S.nnav * px(cur_style()->nav_row), vh = LY.nav.bottom - LY.nav.top; S.nav_scroll -= d * px(cur_style()->nav_row) * 3 / 120; if (S.nav_scroll > tot - vh + px(8)) S.nav_scroll = tot - vh + px(8); if (S.nav_scroll < 0) S.nav_scroll = 0; redraw(); return 0; }
        if (LY.preview.right - LY.preview.left > 2 && pt.x >= LY.preview.left && pt.y >= LY.preview.top) { if (pv_wheel(&g_pc_panel, d, GetKeyState(VK_CONTROL) < 0, pt.x, pt.y)) return 0; }
        if (GetKeyState(VK_CONTROL) < 0 && view_mode() == 1) { do_cmd(d > 0 ? CMD_ICON_PLUS : CMD_ICON_MINUS); return 0; } if (GetKeyState(VK_CONTROL) < 0) { do_cmd(d > 0 ? CMD_ZOOM_IN : CMD_ZOOM_OUT); return 0; } scroll_by(-d * px(cur_style()->row_h) * 3 / 120); return 0; }
    case WM_KEYDOWN: if (g_ed && g_ed_sel >= 0 && !g_ed_op && (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN)) { int st = (GetKeyState(VK_SHIFT) & 0x8000) ? 10 : 1, dxk = wp == VK_LEFT ? -st : wp == VK_RIGHT ? st : 0, dyk = wp == VK_UP ? -st : wp == VK_DOWN ? st : 0; if (GetKeyState(VK_CONTROL) & 0x8000) lay_nudge(0, 0, dxk, dyk); else lay_nudge(dxk, dyk, 0, 0); return 0; }
        if (LY.preview.right > LY.preview.left && in_rect(&LY.preview, g_mx, g_my) && g_pv.npg && (wp == VK_OEM_PLUS || wp == VK_OEM_MINUS)) { pv_key(&g_pc_panel, wp); return 0; } on_key(wp); return 0;
    case WM_SYSKEYDOWN: if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_RETURN) { on_key(wp); return 0; } break; case WM_CHAR: on_char((WCHAR)wp); return 0; case WM_SETFOCUS: return 0;
    case WM_COPYDATA: { COPYDATASTRUCT *cd = (COPYDATASTRUCT *)lp; if (cd && cd->lpData && cd->cbData >= 2) { const WCHAR *cp = (const WCHAR *)cd->lpData; if (!wcsncmp(cp, L"::select:", 9)) { WCHAR sp[MAX_PATH], sd[MAX_PATH]; scpy(sp, MAX_PATH, cp + 9); parent_of(sp, sd); if (sd[0]) new_tab(sd); reveal_file(sp); } else if (cp[0] != ':' && !dir_exists(cp) && path_exists(cp)) { scpy(g_gs_pending, MAX_PATH, cp); PostMessageW(h, WM_APP + 31, 0, 0); } else new_tab(!wcscmp(cp, L"::pc") ? L"" : cp); } if (IsIconic(h)) ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); return TRUE; }
    case WM_APP + 31: if (g_gs_pending[0]) { WCHAR gp[MAX_PATH]; scpy(gp, MAX_PATH, g_gs_pending); g_gs_pending[0] = 0; pkg_open(gp); } return 0;
    case WM_CLOSE: if (g_njobs > 0 && !g_viewer) {   /* an operation is still running: stop it cleanly instead of leaving half-written files */
            if (fm_msgbox(L"Operations (copy, move, compress, extract, backup ...) are still running.\n\nStop them and close Files?", L"Files", MB_YESNO | MB_ICONWARNING) != IDYES) return 0;
            pg_cancel_all(); for (int w = 0; w < 60 && g_njobs > 0; w++) { MSG m2; while (PeekMessageW(&m2, NULL, WM_APP_TASKDONE, WM_APP_TASKDONE, PM_REMOVE)) { free((void *)m2.lParam); job_release(); } Sleep(50); } }
        pv_close_full(); vid_close(); save_session(); DestroyWindow(h); return 0;
    case WM_DESTROY: cancel_search(); bb_free(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, LPWSTR cmd, int show) {
    (void)hp; (void)cmd; log_init(); detect_wine(); fm_log("Files (C) starting - Wine=%d", ON_WINE); CoInitialize(NULL);
    int argc = 0; WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc); WCHAR open_path[MAX_PATH] = L"", gs_start[MAX_PATH] = L"", sel_path[MAX_PATH] = L""; int pc_start = 0;
    for (int i = 1; i < argc; i++) { if (!wcscmp(argv[i], L"--open") && i + 1 < argc) scpy(open_path, MAX_PATH, argv[++i]); else if (!wcscmp(argv[i], L"--select") && i + 1 < argc) { scpy(sel_path, MAX_PATH, argv[++i]); parent_of(sel_path, open_path); } else if (argv[i][0] != '-' && !open_path[0]) scpy(open_path, MAX_PATH, argv[i]); }
    for (int i = 1; i < argc; i++) if (!wcscmp(argv[i], L"--safe")) g_safe = 1;
#ifdef VIEWER_EXE
    g_viewer = 1;
#endif
    if (g_viewer) { if (!viewer_pick(open_path)) return 0; scpy(g_vfile, MAX_PATH, open_path); parent_of(g_vfile, open_path); }
    SetUnhandledExceptionFilter(crash_filter); SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    HANDLE mtx = g_viewer ? NULL : CreateMutexW(NULL, FALSE, FM_MUTEX); g_mtx = mtx;
    if (!g_viewer && GetLastError() == ERROR_ALREADY_EXISTS) { HWND w = FindWindowW(FM_CLASS, NULL); if (w) { if (sel_path[0]) { WCHAR sm[MAX_PATH + 16]; wfmt(sm, MAX_PATH + 16, L"::select:%ls", sel_path); COPYDATASTRUCT cs = { 0, (lstrlenW(sm) + 1) * sizeof(WCHAR), sm }; SendMessageW(w, WM_COPYDATA, 0, (LPARAM)&cs); } else if (open_path[0]) { COPYDATASTRUCT cd = { 0, (lstrlenW(open_path) + 1) * sizeof(WCHAR), open_path }; SendMessageW(w, WM_COPYDATA, 0, (LPARAM)&cd); } if (IsIconic(w)) ShowWindow(w, SW_RESTORE); SetForegroundWindow(w); } return 0; }
    cfg_init_paths(); cfg_load(); lay_load_cur(); gdip_start(); doc_fonts_load(); pm_register();
    WNDCLASSEXW wc; memset(&wc, 0, sizeof wc); wc.cbSize = sizeof wc; wc.style = CS_DBLCLKS; wc.lpfnWndProc = wndproc; wc.hInstance = hi; wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.lpszClassName = g_viewer ? L"WinShellFM.ViewerHost" : FM_CLASS;
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE); if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, IDI_APPLICATION); wc.hIconSm = wc.hIcon; RegisterClassExW(&wc);
    if (!g_viewer && !wcscmp(open_path, L"::pc")) { pc_start = 1; open_path[0] = 0; }
    if (!g_viewer && open_path[0] && open_path[0] != ':' && !dir_exists(open_path) && path_exists(open_path)) { scpy(gs_start, MAX_PATH, open_path); open_path[0] = 0; }
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT; if (C.window_x != CFG_UNSET && C.window_y != CFG_UNSET) { int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN); if (C.window_x > -C.window_w + 100 && C.window_x < sw - 100 && C.window_y > -20 && C.window_y < sh - 100) { x = C.window_x; y = C.window_y; } }
    HWND w = CreateWindowExW(WS_EX_APPWINDOW, g_viewer ? L"WinShellFM.ViewerHost" : FM_CLASS, L"Files(Winlator/Wine)", WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN, x, y, C.window_w, C.window_h, NULL, NULL, hi, NULL);
    if (!w) { fm_log("CreateWindow failed %lu", GetLastError()); return 1; } update_pal(); apply_fonts(); int restored = 0;
    if (!open_path[0] && C.restore_session && C.session_tabs.n) { for (int i = 0; i < C.session_tabs.n && S.ntabs < FM_MAXTABS; i++) { const WCHAR *p = C.session_tabs.v[i]; if (p[0] && !is_special(p) && !dir_exists(p)) continue; tab_init(&S.tabs[S.ntabs], p); S.tabs[S.ntabs].pinned = sl_find(&C.pinned_tabs, p) >= 0; S.ntabs++; } if (S.ntabs) { restored = 1; S.cur = C.session_cur >= 0 && C.session_cur < S.ntabs ? C.session_cur : 0; } }
    if (!restored) { WCHAR p[MAX_PATH]; scpy(p, MAX_PATH, open_path[0] ? open_path : C.last_dir); if (p[0] && !is_special(p)) norm_path(p); if (p[0] && !is_special(p) && !dir_exists(p)) p[0] = 0; if (pc_start) p[0] = 0; else if (!p[0]) scpy(p, MAX_PATH, L"::quick"); tab_init(&S.tabs[0], p); S.ntabs = 1; S.cur = 0; } else if (open_path[0]) new_tab(open_path); else if (pc_start) new_tab(L"");
    vl_apply(curtab()->path); set_search_text(curtab()->filter); reload(0); if (sel_path[0]) reveal_file(sel_path); set_title(); place_edits(); if (!g_viewer) { SetTimer(w, TIMER_UI, 250, NULL); SetTimer(w, TIMER_NAV, 2000, NULL); }
    if (g_viewer) viewer_start(); else { if (!g_viewer && C.gs_auto && !gs_assoc_ok()) gs_associate_quiet();
    ShowWindow(w, show); UpdateWindow(w); run_autostart(0); if (gs_start[0]) { scpy(g_gs_pending, MAX_PATH, gs_start); PostMessageW(w, WM_APP + 31, 0, 0); } }
    if (!g_viewer) { int td = today_days(); if (C.about_day <= 0 || td - C.about_day >= 15) { C.about_day = td; cfg_save(); PostMessageW(w, WM_APP + 9, 0, 0); } }
    fm_log("Files ready"); MSG m; while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); } CloseHandle(mtx); return (int)m.wParam;
}
