/*
 * clinews - CLI NEWS: a tiny terminal RSS/Atom reader with search.
 * ANSI C (C89) + POSIX. Needs only libc. Feeds are downloaded by an
 * external tool (curl, fetch, wget or ftp). Terminal handling uses plain
 * VT100/ANSI escape sequences, so no curses is required.
 *
 * Copyright (C) 2026 Tálison de C. <https://github.com/talisondec>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <https://www.gnu.org/licenses/>.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#define VERSION     "0.8"
#define MAX_FEED    (8UL * 1024UL * 1024UL)
#define TITLE_MAX   512
#define LINK_MAX    2048
#define PBUF        1024
#define MAX_LINE    (LINK_MAX * 2 + TITLE_MAX + 64)  /* longest cache line */
#ifndef FETCH_DEADLINE
#define FETCH_DEADLINE 60   /* seconds allowed for one whole download     */
#endif
#define TITLE_LINES 2       /* max screen lines used by a headline */
#define LINK_LINES  4       /* max screen lines used by a link     */

#define KEY_EOF    (-1)
#define KEY_NONE   1000
#define KEY_UP     1001
#define KEY_DOWN   1002
#define KEY_RESIZE 1003
#define KEY_RIGHT  1004
#define KEY_LEFT   1005
#define NO_ITEM    ((size_t)-1)
#define KEY_HOME   1006
#define KEY_END    1007

#define NO_MATCH   ((size_t)-1)
#define HIT_ATTR   "\033[0;30;43m"       /* search match: black on yellow */
#define CUR_ATTR   "\033[0;1;4;37;41m"   /* current match: bold white on red */

#ifdef _POSIX_VDISABLE
#define NOCHAR _POSIX_VDISABLE
#else
#define NOCHAR 0
#endif

/* ------------------------------------------------------------------ */
/* Data types and globals                                             */
/* ------------------------------------------------------------------ */

/*
 * One cached news item. feed_idx (index into the feed URL pool) and lhash
 * (hash of the link, used to find known links quickly) are 32-bit so that
 * together they take the 8 bytes feed_idx alone used to take: no extra RAM.
 */
struct Item { char *title; char *link; unsigned int feed_idx; unsigned int lhash; };
struct List { struct Item *v; size_t n, cap; };
struct Buf  { char *p; size_t len, cap; };
struct Out  { char *p; size_t n, sz; };
struct Hit  { int d, f, k; };         /* item (display index), field, nth */

static struct List all;               /* every known item, oldest first */

/* Interned pool of feed URLs referenced by items via Item.feed_idx */
static char **feed_pool;
static size_t npool, cappool;

/* Active display view: indices into 'all' (no string duplication) */
static size_t *view_idx;
static size_t view_n, view_cap;

static int filtered;                  /* 1 when view is filtered by feed */
static char filter_feed[LINK_MAX];    /* active feed URL when filtered */

static char **feeds;
static size_t nfeeds, capfeeds;

static char cache_path[PBUF], feeds_path[PBUF], config_path[PBUF];
static char cfg_browser[256], cfg_fetch[256];
static int  cfg_term = -1;            /* -1 auto, 0 no, 1 yes */
static int  cfg_ask_del_feed = 1;     /* 1 prompt Y/N (default), 0 no prompt */

static char *fetch_argv[24];
static int   fetch_argc;

static int  sel, top;                 /* selected / first visible item */
static int  last_rows, last_cols;     /* size seen by the last redraw  */
static char status_msg[256];

static char   query[256];             /* current search text            */
static size_t qlen;                   /* its length in bytes            */
static int    searching;              /* search mode on/off             */
static struct Hit hit;                /* the match the cursor is on     */
static int    stat_ok;                /* cached search counter is valid */
static int    stat_pos, stat_total;   /* ... "pos/total" of that counter */
static char obuf[65536];              /* stdout buffer: one write/redraw */

static struct termios orig_tio;
static volatile sig_atomic_t raw_on = 0;
static int have_orig_tio;             /* orig_tio holds the user settings */
static int cache_dirty;               /* feed tags changed: rewrite the cache */

struct Tool { const char *name; char *args[10]; };
static struct Tool tools[] = {
    { "curl",  { "curl", "-g", "-fsSL", "--max-time", "30", "-A",
                 "clinews/" VERSION, NULL } },
    { "fetch", { "fetch", "-q", "-T", "30", "-o", "-", NULL } },
    { "wget",  { "wget", "-q", "-T", "30", "-O", "-", NULL } },
    { "ftp",   { "ftp", "-V", "-o", "-", NULL } }
};

static const char *const browsers[] = {
    "w3m", "lynx", "links", "elinks", "xdg-open",
    "firefox", "chromium", "chromium-browser", NULL
};

static void term_restore(void);
static int read_key(void);
static void get_size(int *rows, int *cols);
static int u8len(const char *s);
static int put_fit(const char *s, int width);
static void pad(int n);
static void mv(int r, int c);
static void draw(void);
static void rebuild_view(int keep_pos);

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n);
    if (!p) {
        term_restore();
        fputs("clinews: out of memory\n", stderr);
        exit(1);
    }
    return p;
}

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = xrealloc(NULL, n);
    memcpy(d, s, n);
    return d;
}

static void set_msg(const char *s)
{
    strncpy(status_msg, s, sizeof status_msg - 1);
    status_msg[sizeof status_msg - 1] = '\0';
}

static char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static int is_http(const char *s)
{
    return strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0;
}

static void host_of(const char *url, char *out, size_t outsz)
{
    const char *s = strstr(url, "://");
    size_t i = 0;
    s = s ? s + 3 : url;
    while (*s && *s != '/' && *s != '?' && *s != '#' && i + 1 < outsz)
        out[i++] = *s++;
    out[i] = '\0';
}

/*
 * Normalize a feed URL for comparison: drop the scheme (http and https are
 * the same feed), lowercase the host, strip a leading "www." and ignore
 * trailing '/' characters of the path.
 */
static void norm_url(const char *url, char *out, size_t outsz)
{
    const char *host_start, *path_start, *p;
    char host[256];
    size_t hlen = 0, plen, pos = 0;

    if (outsz == 0) return;
    out[0] = '\0';
    if (!url || !*url) return;

    host_start = strstr(url, "://");
    host_start = host_start ? host_start + 3 : url;
    path_start = host_start;
    while (*path_start && *path_start != '/' && *path_start != '?' &&
           *path_start != '#')
        path_start++;

    while (host_start + hlen < path_start && hlen + 1 < sizeof host) {
        host[hlen] = (char)tolower((unsigned char)host_start[hlen]);
        hlen++;
    }
    host[hlen] = '\0';
    p = host;
    if (strncmp(host, "www.", 4) == 0 && hlen > 4) p = host + 4;

    while (*p && pos + 1 < outsz) out[pos++] = *p++;

    plen = strlen(path_start);
    while (plen > 0 && path_start[plen - 1] == '/') plen--;
    for (p = path_start; p < path_start + plen && pos + 1 < outsz; p++)
        out[pos++] = *p;
    out[pos] = '\0';
}

/* Do two feed URLs name the same feed? */
static int feed_matches(const char *item_feed, const char *target_feed)
{
    char na[LINK_MAX], nb[LINK_MAX];

    if (!item_feed || !*item_feed || !target_feed || !*target_feed)
        return 0;
    if (strcmp(item_feed, target_feed) == 0)
        return 1;
    norm_url(item_feed, na, sizeof na);
    norm_url(target_feed, nb, sizeof nb);
    return na[0] && strcmp(na, nb) == 0;
}

/* Lowercase host of a URL, without user info, port or leading "www.". */
static void host_key(const char *url, char *out, size_t outsz)
{
    const char *s, *e, *at;
    size_t i = 0;

    if (outsz == 0) return;
    s = strstr(url, "://");
    s = s ? s + 3 : url;
    e = s;
    while (*e && *e != '/' && *e != '?' && *e != '#') e++;
    for (at = s; at < e; at++)
        if (*at == '@') s = at + 1;
    while (s < e && *s != ':' && i + 1 < outsz)
        out[i++] = (char)tolower((unsigned char)*s++);
    out[i] = '\0';
    if (i > 4 && strncmp(out, "www.", 4) == 0)
        memmove(out, out + 4, i - 4 + 1);
}

/* Same site, or one is a sub-domain of the other (feeds.x.com / x.com). */
static int hosts_related(const char *a, const char *b)
{
    const char *sh, *lg;
    size_t la = strlen(a), lb = strlen(b), ls, ll;

    if (la == 0 || lb == 0) return 0;
    if (la <= lb) { sh = a; ls = la; lg = b; ll = lb; }
    else          { sh = b; ls = lb; lg = a; ll = la; }
    if (ls == ll) return strcmp(sh, lg) == 0;
    return strchr(sh, '.') != NULL && lg[ll - ls - 1] == '.' &&
           strcmp(lg + (ll - ls), sh) == 0;
}

static int split_words(char *s, char **argv, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (isspace((unsigned char)*s)) s++;
        if (!*s) break;
        argv[n++] = s;
        while (*s && !isspace((unsigned char)*s)) s++;
        if (*s) *s++ = '\0';
    }
    return n;
}

static int in_path(const char *name)
{
    const char *path, *p, *q;
    char buf[PBUF];
    size_t n;

    if (strchr(name, '/')) return access(name, X_OK) == 0;
    path = getenv("PATH");
    if (!path) path = "/usr/bin:/bin";
    p = path;
    for (;;) {
        q = strchr(p, ':');
        n = q ? (size_t)(q - p) : strlen(p);
        if (n > 0 && n + strlen(name) + 2 < sizeof buf) {
            memcpy(buf, p, n);
            buf[n] = '/';
            strcpy(buf + n + 1, name);
            if (access(buf, X_OK) == 0) return 1;
        }
        if (!q) break;
        p = q + 1;
    }
    return 0;
}

static void make_path(char *out, const char *name)
{
    const char *home = getenv("HOME");
    if (home && *home && strlen(home) + strlen(name) + 2 < PBUF) {
        strcpy(out, home);
        strcat(out, "/");
        strcat(out, name);
    } else {
        strcpy(out, name);
    }
}

/* Open a file for appending; if its last line lacks a newline, add one. */
static FILE *open_append(const char *path)
{
    FILE *f = fopen(path, "a+");
    int c;

    if (!f) return NULL;
    if (fseek(f, 0L, SEEK_END) == 0 && ftell(f) > 0L &&
        fseek(f, -1L, SEEK_END) == 0) {
        c = getc(f);
        fseek(f, 0L, SEEK_END);
        if (c != '\n') putc('\n', f);
    }
    return f;
}

static int append_line(const char *path, const char *line)
{
    FILE *f = open_append(path);
    if (!f) return -1;
    fprintf(f, "%s\n", line);
    return fclose(f) == 0 ? 0 : -1;
}

/*
 * Read one line of any length from f into a dynamic buffer. At most
 * MAX_LINE bytes are kept, so a corrupt file cannot use up all the memory;
 * *toolong tells the caller that the line was longer (it must be skipped).
 * Returns 0 at end of file.
 */
static int read_full_line(FILE *f, char **buf, size_t *cap, int *toolong)
{
    size_t len = 0;
    int c;

    *toolong = 0;
    if (!*buf || *cap == 0) {
        *cap = 1024;
        *buf = xrealloc(*buf, *cap);
    }
    for (;;) {
        c = getc(f);
        if (c == EOF) {
            if (len == 0 && !*toolong) return 0;
            break;
        }
        if (c == '\n') break;
        if (len >= MAX_LINE) { *toolong = 1; continue; }
        if (len + 2 > *cap) {
            *cap *= 2;
            *buf = xrealloc(*buf, *cap);
        }
        (*buf)[len++] = (char)c;
    }
    (*buf)[len] = '\0';
    return 1;
}

/* ------------------------------------------------------------------ */
/* Interned feed URL pool                                             */
/* ------------------------------------------------------------------ */

/* djb2 string hash, reduced to 32 bits. */
static unsigned int hash_str(const char *s)
{
    unsigned long h = 5381UL;

    while (*s) h = h * 33UL + (unsigned char)*s++;
    return (unsigned int)(h & 0xFFFFFFFFUL);
}

static size_t pool_intern(const char *url)
{
    size_t i;
    if (!url || !*url) return NO_ITEM;
    if (npool >= 0xFFFFFFF0UL) return NO_ITEM;       /* index must fit 32 bits */
    for (i = 0; i < npool; i++)
        if (strcmp(feed_pool[i], url) == 0) return i;
    if (npool == cappool) {
        cappool = cappool ? cappool * 2 : 16;
        feed_pool = xrealloc(feed_pool, cappool * sizeof *feed_pool);
    }
    feed_pool[npool] = dupstr(url);
    return npool++;
}

static const char *item_feed_str(const struct Item *it)
{
    return ((size_t)it->feed_idx < npool) ? feed_pool[it->feed_idx] : NULL;
}

static void pool_free(void)
{
    size_t i;
    for (i = 0; i < npool; i++) free(feed_pool[i]);
    free(feed_pool);
    feed_pool = NULL;
    npool = cappool = 0;
}

/* ------------------------------------------------------------------ */
/* Lists and buffers                                                  */
/* ------------------------------------------------------------------ */

static void list_push(struct List *l, const char *title, const char *link,
                      const char *feed)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = xrealloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n].title = dupstr(title);
    l->v[l->n].link = dupstr(link);
    l->v[l->n].feed_idx = (unsigned int)pool_intern(feed);
    l->v[l->n].lhash = hash_str(link);
    l->n++;
}

static void list_free(struct List *l)
{
    size_t i;
    for (i = 0; i < l->n; i++) {
        free(l->v[i].title);
        free(l->v[i].link);
    }
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static void feed_add(const char *u)
{
    if (nfeeds == capfeeds) {
        capfeeds = capfeeds ? capfeeds * 2 : 8;
        feeds = xrealloc(feeds, capfeeds * sizeof *feeds);
    }
    feeds[nfeeds++] = dupstr(u);
}

static int feed_exists(const char *u)
{
    size_t i;
    for (i = 0; i < nfeeds; i++)
        if (strcmp(feeds[i], u) == 0) return 1;
    for (i = 0; i < nfeeds; i++)
        if (feed_matches(feeds[i], u)) return 1;
    return 0;
}

/* Remove feed at index idx from 'feeds' array. */
static void feed_remove_at(size_t idx)
{
    size_t i;
    if (idx >= nfeeds) return;
    free(feeds[idx]);
    for (i = idx + 1; i < nfeeds; i++)
        feeds[i - 1] = feeds[i];
    nfeeds--;
}

/*
 * Does an item belong to the feed 'target'? Items remember the feed they
 * were fetched from. Entries saved by older versions carry no feed, and
 * entries of a feed whose URL was edited later point at a URL that is no
 * longer configured. For both, compare the web site of the article (or of
 * the old feed URL) with the web site of the target feed, so that older
 * news are still found when filtering.
 */
static int item_in_feed(const char *item_feed, const char *item_link,
                        const char *target)
{
    char a[256], b[256];

    if (item_feed && *item_feed) {
        if (feed_matches(item_feed, target)) return 1;
        if (feed_exists(item_feed)) return 0;    /* belongs to another feed */
        host_key(item_feed, a, sizeof a);
    } else {
        host_key(item_link, a, sizeof a);
    }
    host_key(target, b, sizeof b);
    return hosts_related(a, b);
}

static void buf_add(struct Buf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t need = b->len + n + 1, nc = b->cap ? b->cap : 16384;
        while (nc < need) nc *= 2;
        /* doubling must not reserve twice the 8 MB download limit */
        if (nc > MAX_FEED + 1 && need <= MAX_FEED + 1) nc = MAX_FEED + 1;
        b->p = xrealloc(b->p, nc);
        b->cap = nc;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

static void view_push(size_t idx)
{
    if (view_n == view_cap) {
        view_cap = view_cap ? view_cap * 2 : 64;
        view_idx = xrealloc(view_idx, view_cap * sizeof *view_idx);
    }
    view_idx[view_n++] = idx;
}

static const struct Item *view_item(size_t i)
{
    return &all.v[view_idx[i]];
}

/* Rebuild active display index array 'view_idx' from 'all'. */
static void rebuild_view(int keep_pos)
{
    int old_sel = sel, old_top = top;
    size_t i;

    stat_ok = 0;                 /* search counter must be recounted */
    view_n = 0;
    if (!filtered) {
        for (i = 0; i < all.n; i++)
            view_push(i);
    } else {
        for (i = 0; i < all.n; i++) {
            if (item_in_feed(item_feed_str(&all.v[i]), all.v[i].link,
                             filter_feed))
                view_push(i);
        }
    }

    if (keep_pos) {
        sel = old_sel;
        top = old_top;
    } else {
        sel = 0;
        top = 0;
    }
    if (view_n == 0) {
        sel = 0;
        top = 0;
    } else if (sel >= (int)view_n) {
        sel = (int)view_n - 1;
    }
}

/* ------------------------------------------------------------------ */
/* Text cleaning, entities, UTF-8                                     */
/* ------------------------------------------------------------------ */

static int ci_prefix(const char *s, const char *pre)
{
    while (*pre) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*pre))
            return 0;
        s++;
        pre++;
    }
    return 1;
}

/* Emit a char; control chars (incl. ESC) become spaces, spaces collapse. */
static void out_ch(struct Out *o, int c)
{
    unsigned char u = (unsigned char)c;
    if (u <= ' ' || u == 0x7f) {
        if (o->n == 0 || o->p[o->n - 1] == ' ') return;
        c = ' ';
    }
    if (o->n + 1 < o->sz) o->p[o->n++] = (char)c;
}

static int utf8_enc(unsigned long cp, char *o)
{
    if (cp >= 0xD800UL && cp <= 0xDFFFUL) return 0;
    if (cp < 0x80UL) { o[0] = (char)cp; return 1; }
    if (cp < 0x800UL) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000UL) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp < 0x110000UL) {
        o[0] = (char)(0xF0 | (cp >> 18));
        o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

/*
 * Make s[0..n) valid UTF-8, in place (the result is never longer):
 * invalid bytes become '?', C1 control characters (U+0080..U+009F, which
 * some terminals treat as escape sequences) are dropped, and a multibyte
 * sequence cut off at the end (buffer truncation) is dropped.
 */
static size_t fix_utf8(char *s, size_t n)
{
    size_t i = 0, o = 0, len, k;
    unsigned char c, c1;
    int bad, cut;

    while (i < n) {
        c = (unsigned char)s[i];
        if (c < 0x80) {
            s[o++] = (char)c;
            i++;
            continue;
        }
        if (c >= 0xC2 && c <= 0xDF) len = 2;
        else if (c >= 0xE0 && c <= 0xEF) len = 3;
        else if (c >= 0xF0 && c <= 0xF4) len = 4;
        else {
            s[o++] = '?';
            i++;
            continue;
        }
        bad = cut = 0;
        for (k = 1; k < len; k++) {
            if (i + k >= n) { cut = 1; break; }
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) { bad = 1; break; }
        }
        if (bad) {
            s[o++] = '?';
            i++;
            continue;
        }
        if (cut) break;
        c1 = (unsigned char)s[i + 1];
        if (c == 0xC2 && c1 < 0xA0) {         /* C1 control: drop it */
            i += 2;
            continue;
        }
        if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 > 0x9F) ||
            (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 > 0x8F)) {
            s[o++] = '?';                     /* overlong / surrogate / range */
            i++;
            continue;
        }
        for (k = 0; k < len; k++) s[o++] = s[i + k];
        i += len;
    }
    return o;
}

/* s points at '&'. On success stores code point and consumed length. */
static int decode_entity(const char *s, size_t n, unsigned long *cp,
                         size_t *used)
{
    static const struct { const char *name; unsigned long cp; } tab[] = {
        { "amp", 38 }, { "lt", 60 }, { "gt", 62 }, { "quot", 34 },
        { "apos", 39 }, { "nbsp", 32 }, { "hellip", 0x2026UL },
        { "ndash", 0x2013UL }, { "mdash", 0x2014UL },
        { "lsquo", 0x2018UL }, { "rsquo", 0x2019UL },
        { "ldquo", 0x201CUL }, { "rdquo", 0x201DUL }
    };
    size_t j, k, nl;
    unsigned long v;
    int base;

    for (j = 1; j < n && j < 12 && s[j] != ';'; j++)
        ; /* find the terminating ';' */
    if (j >= n || j >= 12 || s[j] != ';' || j < 2) return 0;

    if (s[1] == '#') {
        k = 2;
        base = 10;
        if (s[k] == 'x' || s[k] == 'X') { base = 16; k++; }
        if (k >= j) return 0;
        v = 0;
        for (; k < j; k++) {
            int d;
            if (!isxdigit((unsigned char)s[k])) return 0;
            d = isdigit((unsigned char)s[k]) ? s[k] - '0'
                : tolower((unsigned char)s[k]) - 'a' + 10;
            if (d >= base) return 0;
            v = v * (unsigned long)base + (unsigned long)d;
        }
        *cp = v;
        *used = j + 1;
        return 1;
    }
    for (k = 0; k < sizeof tab / sizeof tab[0]; k++) {
        nl = strlen(tab[k].name);
        if (nl == j - 1 && strncmp(s + 1, tab[k].name, nl) == 0) {
            *cp = tab[k].cp;
            *used = j + 1;
            return 1;
        }
    }
    return 0;
}

/* Decode entities and CDATA, strip control chars, collapse whitespace. */
static void clean_text(const char *s, size_t n, char *dst, size_t dstsz)
{
    struct Out o;
    size_t i = 0, used;
    unsigned long cp;
    char enc[4];
    int k, j;

    o.p = dst;
    o.n = 0;
    o.sz = dstsz;
    while (i < n) {
        if (s[i] == '<' && n - i >= 9 && strncmp(s + i, "<![CDATA[", 9) == 0) {
            i += 9;
            while (i < n && !(n - i >= 3 && strncmp(s + i, "]]>", 3) == 0))
                out_ch(&o, s[i++]);
            if (i + 3 <= n) i += 3;
        } else if (s[i] == '&' && decode_entity(s + i, n - i, &cp, &used)) {
            i += used;
            if (cp < 0xA0UL) {
                out_ch(&o, cp < 0x80UL ? (int)cp : ' ');
            } else {
                k = utf8_enc(cp, enc);
                for (j = 0; j < k; j++) out_ch(&o, enc[j]);
            }
        } else {
            out_ch(&o, s[i++]);
        }
    }
    o.n = fix_utf8(o.p, o.n);
    while (o.n > 0 && o.p[o.n - 1] == ' ') o.n--;
    o.p[o.n] = '\0';
}

/* ------------------------------------------------------------------ */
/* Forgiving RSS / Atom parser                                        */
/* ------------------------------------------------------------------ */

static const char *tag_end(const char *p)
{
    char q = 0;
    for (p++; *p; p++) {
        if (q) {
            if (*p == q) q = 0;
        } else if (*p == '"' || *p == '\'') {
            q = *p;
        } else if (*p == '>') {
            return p;
        }
    }
    return NULL;
}

static int get_attr(const char *tag, const char *tend, const char *name,
                    char *out, size_t outsz)
{
    size_t nl = strlen(name), i;
    const char *p, *q;
    char quote;

    for (p = tag + 1; p < tend; p++) {
        if (!isspace((unsigned char)p[-1]) || !ci_prefix(p, name)) continue;
        q = p + nl;
        while (q < tend && isspace((unsigned char)*q)) q++;
        if (q >= tend || *q != '=') continue;
        q++;
        while (q < tend && isspace((unsigned char)*q)) q++;
        if (q >= tend) return 0;
        quote = 0;
        if (*q == '"' || *q == '\'') quote = *q++;
        i = 0;
        while (q < tend &&
               (quote ? *q != quote : !isspace((unsigned char)*q))) {
            if (i + 1 < outsz) out[i++] = *q;
            q++;
        }
        out[i] = '\0';
        return 1;
    }
    return 0;
}

static const char *find_close(const char *p, const char *name)
{
    size_t nl = strlen(name);
    while ((p = strstr(p, "</")) != NULL) {
        if (ci_prefix(p + 2, name) &&
            (p[2 + nl] == '>' || isspace((unsigned char)p[2 + nl])))
            return p;
        p += 2;
    }
    return NULL;
}

static int name_is(const char *name, size_t nl, const char *lit)
{
    return strlen(lit) == nl && ci_prefix(name, lit);
}

static void parse_feed(const char *xml, const char *feed_url,
                       struct List *out)
{
    const char *p = xml, *q, *tag, *te, *name, *close;
    size_t nl;
    int closing, selfc, in_item = 0;
    char title[TITLE_MAX], link[LINK_MAX], tmp[LINK_MAX], guid[LINK_MAX];
    char rel[32];
    /*
     * If no closing tag of some kind exists after this point, none exists
     * later either. Remember that, so a broken feed full of unclosed tags
     * costs one scan instead of one scan per tag (quadratic time).
     */
    int no_title = 0, no_guid = 0, no_link = 0, no_source = 0;

    title[0] = link[0] = guid[0] = '\0';
    while ((p = strchr(p, '<')) != NULL) {
        if (strncmp(p, "<!--", 4) == 0) {
            q = strstr(p + 4, "-->");
            if (!q) break;
            p = q + 3;
            continue;
        }
        if (strncmp(p, "<![CDATA[", 9) == 0) {
            q = strstr(p + 9, "]]>");
            if (!q) break;
            p = q + 3;
            continue;
        }
        if (p[1] == '?' || p[1] == '!') {
            q = strchr(p, '>');
            if (!q) break;
            p = q + 1;
            continue;
        }
        tag = p;
        te = tag_end(tag);
        if (!te) break;
        closing = (tag[1] == '/');
        name = tag + 1 + closing;
        nl = 0;
        while (name[nl] && !isspace((unsigned char)name[nl]) &&
               name[nl] != '>' && name[nl] != '/')
            nl++;
        selfc = (te[-1] == '/');
        p = te + 1;

        if (name_is(name, nl, "item") || name_is(name, nl, "entry")) {
            if (closing) {
                /* RSS items without <link> often carry the URL in <guid> */
                if (in_item && !link[0] && is_http(guid))
                    strcpy(link, guid);
                if (in_item && link[0] && is_http(link))
                    list_push(out, title[0] ? title : link, link, feed_url);
                in_item = 0;
            } else if (!selfc) {
                in_item = 1;
                title[0] = link[0] = guid[0] = '\0';
            }
        } else if (in_item && !closing && !selfc &&
                   name_is(name, nl, "source")) {
            close = no_source ? NULL : find_close(p, "source");
            if (close) p = close;              /* skip nested feed info */
            else no_source = 1;
        } else if (in_item && !closing && !selfc &&
                   name_is(name, nl, "title")) {
            close = no_title ? NULL : find_close(p, "title");
            if (!close) { no_title = 1; continue; }
            clean_text(p, (size_t)(close - p), title, sizeof title);
            p = close;
        } else if (in_item && !closing && !selfc &&
                   name_is(name, nl, "guid")) {
            close = no_guid ? NULL : find_close(p, "guid");
            if (!close) { no_guid = 1; continue; }
            clean_text(p, (size_t)(close - p), guid, sizeof guid);
            p = close;
        } else if (in_item && !closing && name_is(name, nl, "link")) {
            if (get_attr(tag, te, "href", tmp, sizeof tmp)) {
                /* Atom style: <link rel="alternate" href="..."/> */
                if (!link[0] &&
                    (!get_attr(tag, te, "rel", rel, sizeof rel) ||
                     strcmp(rel, "alternate") == 0))
                    clean_text(tmp, strlen(tmp), link, sizeof link);
            } else if (!selfc) {
                /* RSS style: <link>http://...</link> */
                close = no_link ? NULL : find_close(p, "link");
                if (!close) { no_link = 1; continue; }
                clean_text(p, (size_t)(close - p), link, sizeof link);
                p = close;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Child processes: download feeds, launch browsers                   */
/* ------------------------------------------------------------------ */

static int run_capture(char **argv, struct Buf *b)
{
    int fd[2], st = 0, dn, ok = 1, n;
    pid_t pid, w;
    char tmp[8192];
    ssize_t r;
    time_t t_end, left;
    fd_set rf;
    struct timeval tv;

    if (pipe(fd) < 0) return -1;
    pid = fork();
    if (pid < 0) {
        close(fd[0]);
        close(fd[1]);
        return -1;
    }
    if (pid == 0) {
        close(fd[0]);
        dup2(fd[1], STDOUT_FILENO);
        if (fd[1] != STDOUT_FILENO) close(fd[1]);
        dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    /*
     * wget, fetch and ftp only time out per read, so a server that trickles
     * data could block the program for ever: give the whole download a
     * deadline and stop the downloader when it passes.
     */
    t_end = time(NULL) + FETCH_DEADLINE;
    for (;;) {
        left = t_end - time(NULL);
        if (left <= 0) { ok = 0; kill(pid, SIGKILL); break; }
        FD_ZERO(&rf);
        FD_SET(fd[0], &rf);
        tv.tv_sec = left;
        tv.tv_usec = 0;
        n = select(fd[0] + 1, &rf, NULL, NULL, &tv);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            kill(pid, SIGKILL);
            break;
        }
        if (n == 0) continue;                    /* re-check the deadline */
        r = read(fd[0], tmp, sizeof tmp);
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            kill(pid, SIGKILL);
            break;
        }
        if (b->len + (size_t)r > MAX_FEED) {
            ok = 0;
            kill(pid, SIGKILL);
            break;
        }
        buf_add(b, tmp, (size_t)r);
    }
    close(fd[0]);
    for (;;) {
        w = waitpid(pid, &st, 0);
        if (w >= 0) break;
        if (errno != EINTR) { ok = 0; break; }
    }
    if (ok && (!WIFEXITED(st) || WEXITSTATUS(st) != 0)) ok = 0;
    return ok ? 0 : -1;
}

static int run_foreground(char **argv)
{
    pid_t pid;
    int st;
    void (*old)(int);

    old = signal(SIGINT, SIG_IGN);
    pid = fork();
    if (pid < 0) {
        signal(SIGINT, old);
        return -1;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    signal(SIGINT, old);
    return 0;
}

/* Double fork so the GUI browser is detached and leaves no zombie. */
static int run_detached(char **argv)
{
    pid_t pid, pid2;
    int st, dn;

    pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        pid2 = fork();
        if (pid2 != 0) _exit(pid2 < 0 ? 1 : 0);
        setsid();
        dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
            if (dn > 2) close(dn);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Terminal handling                                                  */
/* ------------------------------------------------------------------ */

static void term_restore(void)
{
    static const char seq[] = "\033[0m\033[?25h\033[?1049l";
    ssize_t w;
    if (!raw_on) return;
    raw_on = 0;
    w = write(STDOUT_FILENO, seq, sizeof seq - 1);
    (void)w;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_tio);
}

static void term_raw(void)
{
    struct termios t;
    if (!have_orig_tio) {            /* not again after a browser returns */
        if (tcgetattr(STDIN_FILENO, &orig_tio) < 0) return;
        have_orig_tio = 1;
    }
    t = orig_tio;
    t.c_iflag &= ~(tcflag_t)IXON;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | IEXTEN);
#ifdef VSUSP
    t.c_cc[VSUSP] = NOCHAR;     /* Ctrl-Z would leave the tty in raw mode */
#endif
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &t);
    fputs("\033[?1049h\033[?25l", stdout);
    fflush(stdout);
    raw_on = 1;
}

static void on_term(int sig)
{
    (void)sig;
    term_restore();
    _exit(1);
}

#ifdef SIGWINCH
static void on_winch(int sig)
{
    (void)sig;   /* only purpose: interrupt select() so we redraw */
}
#endif

static void install_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_term;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
#ifdef SIGWINCH
    sa.sa_handler = on_winch;
    sa.sa_flags = 0;
    sigaction(SIGWINCH, &sa, NULL);
#endif
}

static void get_size(int *rows, int *cols)
{
    const char *e;
    int r = 0, c = 0;
#ifdef TIOCGWINSZ
    struct winsize ws;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
        r = ws.ws_row;
        c = ws.ws_col;
    }
#endif
    if (r <= 0) {
        e = getenv("LINES");
        r = e ? atoi(e) : 0;
        if (r <= 0) r = 24;
    }
    if (c <= 0) {
        e = getenv("COLUMNS");
        c = e ? atoi(e) : 0;
        if (c <= 0) c = 80;
    }
    *rows = r < 5 ? 5 : r;
    *cols = c < 20 ? 20 : c;
}

static int byte_ready(void)
{
    fd_set fds;
    struct timeval tv;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    tv.tv_sec = 0;
    tv.tv_usec = 150000;
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}

/*
 * Wait for a key. The window size is polled twice a second, so a resize
 * is noticed even where SIGWINCH is not available (strict ANSI/POSIX
 * headers on some systems hide it).
 */
static int read_key(void)
{
    unsigned char c, d, seq[16];
    ssize_t r;
    fd_set fds;
    struct timeval tv;
    int n, rr, cc;
    size_t slen = 0;

    for (;;) {
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        tv.tv_sec = 0;
        tv.tv_usec = 500000;
        n = select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv);
        if (n > 0) break;
        if (n < 0)
            return (errno == EINTR) ? KEY_RESIZE : KEY_EOF;
        get_size(&rr, &cc);
        if (rr != last_rows || cc != last_cols) {
            last_rows = rr;
            last_cols = cc;
            return KEY_RESIZE;
        }
    }

    r = read(STDIN_FILENO, &c, 1);
    if (r < 0) return (errno == EINTR) ? KEY_RESIZE : KEY_EOF;
    if (r == 0) return KEY_EOF;
    if (c != 27) return c;
    if (!byte_ready()) return 27;                 /* lone ESC */
    if (read(STDIN_FILENO, &d, 1) != 1) return KEY_NONE;
    if (d != '[' && d != 'O') return KEY_NONE;
    for (;;) {
        if (!byte_ready() || read(STDIN_FILENO, &d, 1) != 1)
            return KEY_NONE;
        if (slen < sizeof seq - 1) seq[slen++] = d;
        if (d >= 0x40 && d <= 0x7e) break;
    }
    seq[slen] = '\0';
    if (d == 'A') return KEY_UP;
    if (d == 'B') return KEY_DOWN;
    if (d == 'C') return KEY_RIGHT;
    if (d == 'D') return KEY_LEFT;
    if (d == 'H') return KEY_HOME;
    if (d == 'F') return KEY_END;
    if (d == '~') {
        if (strcmp((char *)seq, "1~") == 0 ||
            strcmp((char *)seq, "7~") == 0)
            return KEY_HOME;
        if (strcmp((char *)seq, "4~") == 0 ||
            strcmp((char *)seq, "8~") == 0)
            return KEY_END;
    }
    return KEY_NONE;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                            */
/* ------------------------------------------------------------------ */

static int u8len(const char *s)
{
    int n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

/* Print at most n characters of s; returns the rest of the string. */
static const char *put_n(const char *s, int n)
{
    while (*s) {
        if (((unsigned char)*s & 0xC0) != 0x80) {
            if (n <= 0) break;
            n--;
        }
        putchar(*s++);
    }
    return s;
}

/* Print s truncated to width columns; returns columns used. */
static int put_fit(const char *s, int width)
{
    int n = u8len(s), cut = n > width;

    if (width < 1) return 0;
    if (cut) {
        put_n(s, width - 3);
        fputs("...", stdout);
        return width;
    }
    put_n(s, width);
    return n;
}

static void pad(int n)
{
    while (n-- > 0) putchar(' ');
}

static void mv(int r, int c)
{
    printf("\033[%d;%dH", r, c);
}

/* Byte length of the first n characters of s. */
static size_t chars_len(const char *s, int n)
{
    size_t i = 0;
    for (; s[i]; i++) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            if (n <= 0) break;
            n--;
        }
    }
    return i;
}

/*
 * Lower-case one byte for matching. ASCII letters fold as usual; common
 * 2-byte UTF-8 accented Latin letters fold to their lower-case form
 * (C3 80..9E -> C3 A0..BE, plus Latin Extended-A pairs in C4/C5) so that
 * "ação" finds "AÇÃO". 'prev' is the byte before c.
 */
static int fold(int prev, int c)
{
    if (prev == 0xC3 && c >= 0x80 && c <= 0x9E && c != 0x97) return c + 0x20;
    if (prev == 0xC4 && c >= 0x80 && c <= 0xAE && (c & 1) == 0) return c + 1;
    if (prev == 0xC5 && c >= 0x8A && c <= 0xB6 && (c & 1) == 0) return c + 1;
    if (prev == 0xC5 && c == 0xB9) return 0xBA;
    if (prev == 0xC5 && c == 0xBB) return 0xBC;
    if (prev == 0xC5 && c == 0xBD) return 0xBE;
    return tolower(c);
}

/*
 * Next occurrence of the search text in s at or after byte offset 'from'
 * (case-insensitive), or NO_MATCH. Matches never start in the middle of a
 * UTF-8 character; callers continue from match + qlen, so matches never
 * overlap.
 */
static size_t find_match(const char *s, size_t from)
{
    size_t i, j;

    if (!searching || qlen == 0) return NO_MATCH;
    for (i = from; s[i]; i++) {
        if (((unsigned char)s[i] & 0xC0) == 0x80) continue;
        for (j = 0; j < qlen; j++)
            if (fold(j ? (unsigned char)s[i + j - 1] : 0,
                     (unsigned char)s[i + j]) !=
                fold(j ? (unsigned char)query[j - 1] : 0,
                     (unsigned char)query[j]))
                break;
        if (j == qlen) return i;
    }
    return NO_MATCH;
}

/*
 * Print bytes [a,b) of s, painting search matches. Occurrence number curk
 * is drawn as the current match (-1: none). 'base' restores the line's
 * normal attributes after each match.
 */
static void put_hl(const char *s, size_t a, size_t b, int curk,
                   const char *base)
{
    size_t m, i = a, e;
    int k = 0;

    m = find_match(s, 0);
    while (m != NO_MATCH && m + qlen <= a) {      /* skip earlier matches */
        k++;
        m = find_match(s, m + qlen);
    }
    while (i < b) {
        if (m != NO_MATCH && i >= m) {             /* inside a match */
            e = m + qlen;
            if (e > b) e = b;
            fputs(k == curk ? CUR_ATTR : HIT_ATTR, stdout);
            fwrite(s + i, 1, e - i, stdout);
            fputs(base, stdout);
            i = e;
            if (i >= m + qlen) {
                k++;
                m = find_match(s, m + qlen);
            }
        } else {
            e = (m == NO_MATCH || m > b) ? b : m;
            fwrite(s + i, 1, e - i, stdout);
            i = e;
        }
    }
}

/*
 * Length in bytes of the next wrapped line of s (at most width characters).
 * *skip receives how many bytes to advance to reach the following line.
 * Breaks at a space when possible, otherwise in the middle of a word
 * (long URLs have no spaces).
 */
static size_t line_len(const char *s, int width, size_t *skip)
{
    size_t i = 0, lastsp = 0;
    int cnt = 0;

    while (s[i]) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            if (cnt == width) break;
            if (s[i] == ' ') lastsp = i;
            cnt++;
        }
        i++;
    }
    if (!s[i]) { *skip = i; return i; }          /* the rest fits */
    if (s[i] == ' ') { *skip = i + 1; return i; }
    if (lastsp > 0) { *skip = lastsp + 1; return lastsp; }
    *skip = i;
    return i;
}

/* Number of screen lines s needs at this width (1..maxl). */
static int wrap_lines(const char *s, int width, int maxl)
{
    int l = 1;
    size_t sk;

    if (width < 1) width = 1;
    while (l < maxl) {
        line_len(s, width, &sk);
        s += sk;
        if (!*s) break;
        l++;
    }
    return l;
}

/*
 * Print s wrapped over up to maxl lines starting at (row, col). Only an
 * overflowing last line is cut with "...". Lines below maxrow are skipped.
 * Search matches are painted; see put_hl for curk and base.
 */
static void put_wrapped(const char *s, int width, int maxl, int row,
                        int col, int maxrow, int curk, const char *base)
{
    int nl = wrap_lines(s, width, maxl), l;
    size_t len, sk, off = 0;

    if (width < 1) width = 1;
    for (l = 0; l < nl && row + l <= maxrow; l++) {
        mv(row + l, col);
        if (l == nl - 1) {                 /* last line: cut if too long */
            if (u8len(s + off) > width) {
                put_hl(s, off, off + chars_len(s + off, width - 3), curk,
                       base);
                fputs("...", stdout);
            } else {
                put_hl(s, off, off + strlen(s + off), curk, base);
            }
            break;
        }
        len = line_len(s + off, width, &sk);
        put_hl(s, off, off + len, curk, base);
        off += sk;
    }
}

/* Screen lines used by an item: headline, site, link and a blank line. */
static int item_h(int idx, int cols)
{
    const struct Item *it = view_item((size_t)idx);
    return wrap_lines(it->title, cols - 3, TITLE_LINES) + 1 +
           wrap_lines(it->link, cols - 10, LINK_LINES) + 1;
}

/* Last display index that is fully visible when 'first' is on top. */
static int last_visible(int first, int rows, int cols)
{
    int n = (int)view_n, d, h, used = 0, last = first, avail = rows - 2;

    for (d = first; d < n; d++) {
        h = item_h(n - 1 - d, cols);
        if (used + h - 1 > avail) break;
        last = d;
        used += h;
    }
    return last;
}

/* Highest 'top' that still fills the screen (no scrolling into void). */
static int max_top(int rows, int cols)
{
    int n = (int)view_n, d, h, used = 0, t = n - 1, avail = rows - 2;

    if (n == 0) return 0;
    for (d = n - 1; d >= 0; d--) {
        h = item_h(n - 1 - d, cols);
        if (used + h - 1 > avail) break;
        used += h;
        t = d;
    }
    return t;
}

static void fix_view(void)
{
    int n = (int)view_n, rows, cols, mt;

    get_size(&rows, &cols);
    if (n == 0) { sel = top = 0; return; }
    if (sel >= n) sel = n - 1;
    if (sel < 0) sel = 0;
    mt = max_top(rows, cols);
    if (top > mt) top = mt;
    if (top < 0) top = 0;
    if (sel < top) top = sel;
    while (top < sel && last_visible(top, rows, cols) < sel) top++;
}

/* Text of field f (0 title, 1 site, 2 link) of display item d. */
static const char *field_text(int d, int f, char *hb, size_t hbsz)
{
    const struct Item *it = view_item((size_t)((int)view_n - 1 - d));

    if (f == 0) return it->title;
    if (f == 2) return it->link;
    host_of(it->link, hb, hbsz);
    return hb;
}

static int count_field(const char *s)
{
    int c = 0;
    size_t m = find_match(s, 0);

    while (m != NO_MATCH) {
        c++;
        m = find_match(s, m + qlen);
    }
    return c;
}

/* First match at or after field slot 'start' (slot = item * 3 + field). */
static int hit_from(struct Hit *h, size_t start)
{
    char hb[256];
    size_t slots = view_n * 3, s, t;

    if (slots == 0) return 0;
    for (s = 0; s < slots; s++) {
        t = (start + s) % slots;
        if (count_field(field_text((int)(t / 3), (int)(t % 3), hb,
                                   sizeof hb)) > 0) {
            h->d = (int)(t / 3);
            h->f = (int)(t % 3);
            h->k = 0;
            return 1;
        }
    }
    return 0;
}

/* Next match, wrapping from the last one to the first. */
static int hit_next(struct Hit *h)
{
    char hb[256];
    size_t n = view_n, slots = n * 3, slot, s, t;
    int c;

    if (n == 0) return 0;
    if (h->d < 0 || (size_t)h->d >= n) return hit_from(h, 0);
    c = count_field(field_text(h->d, h->f, hb, sizeof hb));
    if (h->k + 1 < c) { h->k++; return 1; }
    slot = (size_t)h->d * 3 + (size_t)h->f;
    for (s = 1; s <= slots; s++) {
        t = (slot + s) % slots;
        c = count_field(field_text((int)(t / 3), (int)(t % 3), hb,
                                   sizeof hb));
        if (c > 0) {
            h->d = (int)(t / 3);
            h->f = (int)(t % 3);
            h->k = 0;
            return 1;
        }
    }
    return 0;
}

/* Previous match, wrapping from the first one to the last. */
static int hit_prev(struct Hit *h)
{
    char hb[256];
    size_t n = view_n, slots = n * 3, slot, s, t;
    int c;

    if (n == 0) return 0;
    if (h->d < 0 || (size_t)h->d >= n) return hit_from(h, 0);
    if (h->k > 0) { h->k--; return 1; }
    slot = (size_t)h->d * 3 + (size_t)h->f;
    for (s = 1; s <= slots; s++) {
        t = (slot + slots - (s % slots)) % slots;
        c = count_field(field_text((int)(t / 3), (int)(t % 3), hb,
                                   sizeof hb));
        if (c > 0) {
            h->d = (int)(t / 3);
            h->f = (int)(t % 3);
            h->k = c - 1;
            return 1;
        }
    }
    return 0;
}

/*
 * Position of the current match and the total number of matches. Counting
 * walks the whole list, so the result is kept (stat_ok) and only recomputed
 * after the list, the search text or the cursor jumps; moving to the next
 * or previous match just adds or subtracts one (stat_step).
 */
static void hit_stats(int *pos, int *total)
{
    char hb[256];
    int n = (int)view_n, d, f, c, t = 0, p = 0;

    if (!stat_ok) {
        for (d = 0; d < n; d++) {
            for (f = 0; f < 3; f++) {
                c = count_field(field_text(d, f, hb, sizeof hb));
                if (d == hit.d && f == hit.f) p = t + hit.k + 1;
                t += c;
            }
        }
        stat_pos = p;
        stat_total = t;
        stat_ok = 1;
    }
    *pos = stat_pos;
    *total = stat_total;
}

/* The cursor moved one match forward (dir > 0) or back (dir < 0). */
static void stat_step(int dir)
{
    if (!stat_ok || stat_total <= 0) {
        stat_ok = 0;
        return;
    }
    if (dir > 0)
        stat_pos = (stat_pos >= stat_total) ? 1 : stat_pos + 1;
    else
        stat_pos = (stat_pos <= 1) ? stat_total : stat_pos - 1;
}

/* Occurrence to paint as "current" in field f of display item d, or -1. */
static int cur_k(int d, int f)
{
    return (searching && hit.d == d && hit.f == f) ? hit.k : -1;
}

/* Copy at most max bytes of src, never splitting a UTF-8 character. */
static void copy_cut(char *dst, const char *src, size_t max)
{
    size_t n = strlen(src);

    if (n > max) {
        n = max;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void draw(void)
{
    static const char help[] =
        " N/P scroll | Home/End | Up/Dn select | Enter open | F filter"
        " | A add | S search | C clear | R refresh | Q quit";
    static const char shelp[] =
        " Down/Right next | Up/Left prev | Enter open | Esc/Q ends search";
    int rows, cols, n, d, r, idx, h, tl, w, hp = 0, ht = 0;
    char hdr[256], host[256], qshow[64], fshow[64];
    const char *msg;

    get_size(&rows, &cols);
    last_rows = rows;
    last_cols = cols;
    n = (int)view_n;

    fputs("\033[H\033[2J", stdout);

    sprintf(hdr, " CLI NEWS %s | %d %s | %d %s", VERSION, n,
            n == 1 ? "item" : "items", (int)nfeeds,
            nfeeds == 1 ? "feed" : "feeds");
    if (filtered) {
        copy_cut(fshow, filter_feed, 32);
        sprintf(hdr + strlen(hdr), " | Filter: %s", fshow);
    }
    if (searching) {
        hit_stats(&hp, &ht);
        copy_cut(qshow, query, 24);
        sprintf(hdr + strlen(hdr), " | Search \"%s\" %d/%d", qshow, hp, ht);
    }
    fputs("\033[7m", stdout);
    w = put_fit(hdr, cols - 1);
    pad(cols - 1 - w);
    fputs("\033[0m", stdout);

    if (n == 0) {
        mv(3, 2);
        if (filtered)
            fputs("No cached items for this feed. Press F to select ALL.",
                  stdout);
        else
            fputs("No news yet. Press A to add a feed URL, or R to refresh.",
                  stdout);
    }

    r = 2;
    for (d = top; d < n && r <= rows - 1; d++) {
        const struct Item *it;
        idx = n - 1 - d;                    /* newest first */
        it = view_item((size_t)idx);
        h = item_h(idx, cols);
        tl = wrap_lines(it->title, cols - 3, TITLE_LINES);
        host_of(it->link, host, sizeof host);

        fputs(d == sel ? "\033[7m" : "\033[1m", stdout);
        mv(r, 1);
        fputs(d == sel ? "> " : "  ", stdout);
        put_wrapped(it->title, cols - 3, TITLE_LINES, r, 3,
                    rows - 1, cur_k(d, 0),
                    d == sel ? "\033[0m\033[7m" : "\033[0m\033[1m");
        fputs("\033[0m", stdout);

        if (r + tl <= rows - 1) {
            mv(r + tl, 1);
            fputs("   Site: ", stdout);
            put_wrapped(host, cols - 10, 1, r + tl, 10, rows - 1,
                        cur_k(d, 1), "\033[0m");
        }
        if (r + tl + 1 <= rows - 1) {
            mv(r + tl + 1, 1);
            fputs("   Link: ", stdout);
            put_wrapped(it->link, cols - 10, LINK_LINES,
                        r + tl + 1, 10, rows - 1, cur_k(d, 2), "\033[0m");
        }
        r += h;
    }

    if (status_msg[0]) msg = status_msg;
    else msg = searching ? shelp : help;
    mv(rows, 1);
    fputs("\033[7m", stdout);
    w = put_fit(msg, cols - 1);
    pad(cols - 1 - w);
    fputs("\033[0m", stdout);
    fflush(stdout);
}

/* Single-line input on the bottom row. Returns 1 on Enter, 0 on cancel. */
static int prompt_line(const char *prompt, char *buf, size_t sz)
{
    size_t len = 0;
    int rows, cols, k, avail;

    buf[0] = '\0';
    for (;;) {
        get_size(&rows, &cols);
        mv(rows, 1);
        fputs("\033[0m\033[2K", stdout);
        fputs(prompt, stdout);
        avail = cols - u8len(prompt) - 2;
        if (avail < 1) avail = 1;
        fputs((int)len > avail ? buf + len - (size_t)avail : buf, stdout);
        fputs("\033[?25h", stdout);
        fflush(stdout);

        k = read_key();
        fputs("\033[?25l", stdout);
        if (k == '\n' || k == '\r') return 1;
        if (k == 27 || k == KEY_EOF) return 0;
        if (k == 127 || k == 8) {
            while (len > 0) {                 /* delete one whole character */
                len--;
                if (((unsigned char)buf[len] & 0xC0) != 0x80) break;
            }
            buf[len] = '\0';
        } else if (k == 21) {                       /* Ctrl-U */
            len = 0;
            buf[0] = '\0';
        } else if (k >= 32 && k < 256 && k != 127 && len + 1 < sz) {
            buf[len++] = (char)k;
            buf[len] = '\0';
        }
    }
}

/* Ask Y/N confirmation on the bottom row. Returns 1 for Y, 0 for N/cancel. */
static int confirm_yn(const char *prompt)
{
    int rows, cols, k, w;

    for (;;) {
        get_size(&rows, &cols);
        mv(rows, 1);
        fputs("\033[0m\033[2K\033[7m", stdout);
        w = put_fit(prompt, cols - 1);
        pad(cols - 1 - w);
        fputs("\033[0m", stdout);
        fflush(stdout);

        k = read_key();
        if (k == 'y' || k == 'Y') return 1;
        if (k == 'n' || k == 'N' || k == 27 || k == KEY_EOF) return 0;
    }
}

/* ------------------------------------------------------------------ */
/* Config, feeds, cache                                               */
/* ------------------------------------------------------------------ */

static void ensure_config(void)
{
    FILE *f = fopen(config_path, "r");
    if (f) { fclose(f); return; }
    f = fopen(config_path, "w");
    if (!f) return;
    fputs("# CLI NEWS configuration\n"
          "#\n"
          "# Program used to open links (arguments allowed, no quoting).\n"
          "# Terminal browsers (lynx, w3m, links, elinks) take over the\n"
          "# screen; anything else is started in the background.\n"
          "#browser=w3m\n"
          "#browser=firefox\n", f);
    fputs("#\n"
          "# Force terminal handling on or off: yes / no (default: auto)\n"
          "#browser_terminal=no\n"
          "#\n", f);
    fputs("# Ask Y/N confirmation before deleting a feed source: y / n\n"
          "ask_del_feed=y\n"
          "#\n", f);
    fputs("# Command used to download a feed; the URL is appended.\n"
          "# Default: first of curl, fetch, wget, ftp found in PATH.\n"
          "#fetch=curl -fsSL --max-time 30\n", f);
    fclose(f);
}

static void load_config(void)
{
    FILE *f;
    char line[512], *k, *v, *eq;
    int has_ask_del_feed = 0;

    ensure_config();
    f = fopen(config_path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (!strchr(line, '\n') && !feof(f)) {   /* over-long line: skip it */
            int ch;                                /* whole, not its tail     */
            while ((ch = getc(f)) != EOF && ch != '\n')
                ;
            continue;
        }
        k = trim(line);
        if (*k == '\0') continue;
        if (*k == '#') {
            if (strstr(k + 1, "ask_del_feed=") != NULL)
                has_ask_del_feed = 1;
            continue;
        }
        eq = strchr(k, '=');
        if (!eq) continue;
        *eq = '\0';
        v = trim(eq + 1);
        k = trim(k);
        if (strcmp(k, "browser") == 0 && strlen(v) < sizeof cfg_browser)
            strcpy(cfg_browser, v);
        else if (strcmp(k, "fetch") == 0 && strlen(v) < sizeof cfg_fetch)
            strcpy(cfg_fetch, v);
        else if (strcmp(k, "browser_terminal") == 0)
            cfg_term = (strcmp(v, "yes") == 0 || strcmp(v, "1") == 0 ||
                        strcmp(v, "true") == 0);
        else if (strcmp(k, "ask_del_feed") == 0) {
            has_ask_del_feed = 1;
            if (tolower((unsigned char)v[0]) == 'n' || strcmp(v, "0") == 0 ||
                ci_prefix(v, "false") || ci_prefix(v, "no"))
                cfg_ask_del_feed = 0;
            else if (tolower((unsigned char)v[0]) == 'y' || strcmp(v, "1") == 0 ||
                     ci_prefix(v, "true") || ci_prefix(v, "yes"))
                cfg_ask_del_feed = 1;
        }
    }
    fclose(f);

    if (!has_ask_del_feed) {
        f = open_append(config_path);
        if (f) {
            fputs("\n# Ask Y/N confirmation before deleting a feed source: y / n\n"
                  "ask_del_feed=y\n", f);
            fclose(f);
        }
        cfg_ask_del_feed = 1;
    }
}

static void setup_fetch(void)
{
    size_t i;
    int j;

    fetch_argc = 0;
    if (cfg_fetch[0])
        fetch_argc = split_words(cfg_fetch, fetch_argv, 20);
    if (fetch_argc == 0) {
        for (i = 0; i < sizeof tools / sizeof tools[0]; i++) {
            if (in_path(tools[i].name)) {
                for (j = 0; tools[i].args[j]; j++)
                    fetch_argv[fetch_argc++] = tools[i].args[j];
                break;
            }
        }
    }
}

static void load_feeds(void)
{
    FILE *f = fopen(feeds_path, "r");
    char *line = NULL, *u;
    size_t cap = 0;
    int toolong;

    if (!f) return;
    while (read_full_line(f, &line, &cap, &toolong)) {
        if (toolong) continue;
        u = trim(line);
        if (*u == '\0' || *u == '#') continue;
        /* a space or tab would break the tab-separated cache format */
        if (is_http(u) && !strpbrk(u, " \t") && strlen(u) < LINK_MAX &&
            !feed_exists(u))
            feed_add(u);
    }
    free(line);
    fclose(f);
}

/*
 * Remove the line(s) naming feed 'url' from feeds_path. Every other line
 * (comments, notes, disabled entries) is copied unchanged, so deleting a
 * feed never destroys what the user wrote in the file. Long lines are
 * copied through in chunks without being parsed.
 */
static int remove_feed_from_file(const char *url)
{
    char tmp[PBUF + 16], line[4096], copy[4096], *t;
    FILE *in, *out;
    int cont = 0, complete, drop;
    size_t len;

    if (strlen(feeds_path) + 5 >= sizeof tmp) return -1;
    in = fopen(feeds_path, "r");
    if (!in) return 0;                        /* no file: nothing to remove */
    strcpy(tmp, feeds_path);
    strcat(tmp, ".tmp");
    out = fopen(tmp, "w");
    if (!out) {
        fclose(in);
        return -1;
    }
    while (fgets(line, sizeof line, in)) {
        len = strlen(line);
        complete = (len > 0 && line[len - 1] == '\n') || feof(in);
        drop = 0;
        if (!cont && complete) {
            memcpy(copy, line, len + 1);
            t = trim(copy);
            drop = is_http(t) && (strcmp(t, url) == 0 || feed_matches(t, url));
        }
        cont = !complete;                     /* line continues in next chunk */
        if (drop) continue;
        if (fputs(line, out) == EOF) {
            fclose(in);
            fclose(out);
            remove(tmp);
            return -1;
        }
    }
    fclose(in);
    if (fclose(out) != 0) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, feeds_path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

static void load_cache(void)
{
    FILE *f = fopen(cache_path, "r");
    char *line = NULL, *tab1, *tab2;
    size_t cap = 0;
    int toolong;

    if (!f) return;
    while (read_full_line(f, &line, &cap, &toolong)) {
        if (toolong) continue;
        tab1 = strchr(line, '\t');
        if (!tab1) continue;
        *tab1 = '\0';
        tab2 = strchr(tab1 + 1, '\t');
        if (tab2) {
            *tab2 = '\0';
            if (is_http(tab1 + 1))
                list_push(&all, line, tab1 + 1, trim(tab2 + 1));
        } else {
            if (is_http(tab1 + 1))
                list_push(&all, line, tab1 + 1, NULL);
        }
    }
    free(line);
    fclose(f);
}

/* Rewrite cache_path from the remaining items in 'all'. */
static int save_cache(void)
{
    char tmp[PBUF + 16];
    FILE *f;
    size_t i;

    if (strlen(cache_path) + 5 >= sizeof tmp) return -1;
    strcpy(tmp, cache_path);
    strcat(tmp, ".tmp");

    f = fopen(tmp, "w");
    if (!f) return -1;
    for (i = 0; i < all.n; i++) {
        const char *fd = item_feed_str(&all.v[i]);
        int rc;
        if (fd && fd[0])
            rc = fprintf(f, "%s\t%s\t%s\n", all.v[i].title, all.v[i].link, fd);
        else
            rc = fprintf(f, "%s\t%s\n", all.v[i].title, all.v[i].link);
        if (rc < 0) {
            fclose(f);
            remove(tmp);
            return -1;
        }
    }
    if (fclose(f) != 0) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, cache_path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

/*
 * New items are appended oldest-first so the newest ends up last. Items that
 * are already cached (for example entries written by older versions, which
 * have no feed) learn which feed serves them; the cache is then rewritten
 * once so that the information is kept.
 *
 * To know which incoming links are already cached, the incoming links go
 * into a small temporary hash table and the cache is read once; looking
 * every link up with its own scan of the whole cache cost
 * (incoming x cached) string comparisons per refresh.
 */
static int merge_items(struct List *fresh)
{
    FILE *cf = NULL;
    size_t nf = fresh->n, k, i, at, tsz, slot, *tab, *found;
    unsigned int *fh, h;
    unsigned char *dup;
    int added = 0, dirty = 0;
    const char *fd, *cur;

    if (nf == 0) return 0;
    for (tsz = 16; tsz < nf * 2; tsz *= 2)
        ;
    tab = xrealloc(NULL, tsz * sizeof *tab);       /* stores k + 1; 0 = empty */
    memset(tab, 0, tsz * sizeof *tab);
    found = xrealloc(NULL, nf * sizeof *found);
    fh = xrealloc(NULL, nf * sizeof *fh);
    dup = xrealloc(NULL, nf);
    memset(dup, 0, nf);

    /* Index in processing order (oldest first). A link repeated inside the
     * feed is handled once, by the first one processed. */
    for (k = nf; k-- > 0; ) {
        found[k] = NO_ITEM;
        fh[k] = fresh->v[k].lhash;
        for (slot = fh[k] & (tsz - 1); tab[slot];
             slot = (slot + 1) & (tsz - 1)) {
            if (fh[tab[slot] - 1] == fh[k] &&
                strcmp(fresh->v[tab[slot] - 1].link, fresh->v[k].link) == 0) {
                dup[k] = 1;
                break;
            }
        }
        if (!dup[k]) tab[slot] = k + 1;
    }

    /* One pass over the cache: which incoming links does it already hold?
     * Every cached item carries the hash of its link, so only items whose
     * hash is in the table cost a string comparison. */
    for (i = 0; i < all.n; i++) {
        h = all.v[i].lhash;
        for (slot = h & (tsz - 1); tab[slot]; slot = (slot + 1) & (tsz - 1)) {
            k = tab[slot] - 1;
            if (fh[k] == h && found[k] == NO_ITEM &&
                strcmp(fresh->v[k].link, all.v[i].link) == 0) {
                found[k] = i;
                break;
            }
        }
    }

    for (k = nf; k-- > 0; ) {
        if (dup[k]) continue;
        at = found[k];
        if (at != NO_ITEM) {
            fd = item_feed_str(&fresh->v[k]);
            if (fd && *fd) {
                cur = item_feed_str(&all.v[at]);
                if (!cur || !*cur ||
                    (strcmp(cur, fd) != 0 && !feed_exists(cur))) {
                    all.v[at].feed_idx = (unsigned int)pool_intern(fd);
                    dirty = 1;
                }
            }
            continue;
        }
        if (!cf) cf = open_append(cache_path);
        fd = item_feed_str(&fresh->v[k]);
        list_push(&all, fresh->v[k].title, fresh->v[k].link, fd);
        if (cf) {
            if (fd && fd[0])
                fprintf(cf, "%s\t%s\t%s\n", fresh->v[k].title,
                        fresh->v[k].link, fd);
            else
                fprintf(cf, "%s\t%s\n", fresh->v[k].title,
                        fresh->v[k].link);
        }
        added++;
    }
    free(tab);
    free(found);
    free(fh);
    free(dup);
    if (cf) fclose(cf);
    if (dirty) cache_dirty = 1;      /* rewritten once, by flush_cache() */
    return added;
}

/* Rewrite the cache if feed tags changed (once per refresh, not per feed). */
static void flush_cache(void)
{
    if (!cache_dirty) return;
    cache_dirty = 0;
    if (save_cache() != 0)
        set_msg("Warning: failed to update feed tags in ~/.clinews_cache.");
}

static int fetch_feed(const char *url, int *added)
{
    struct Buf b;
    struct List fresh;
    char *argv[24];
    int i, rc;

    if (fetch_argc == 0) return -1;
    for (i = 0; i < fetch_argc; i++) argv[i] = fetch_argv[i];
    argv[i++] = (char *)url;
    argv[i] = NULL;

    b.p = NULL;
    b.len = b.cap = 0;
    rc = run_capture(argv, &b);
    if (rc != 0 || !b.p) {
        free(b.p);
        return -1;
    }
    if (b.cap > b.len + 1)                 /* return the unused slack */
        b.p = xrealloc(b.p, b.len + 1);
    fresh.v = NULL;
    fresh.n = fresh.cap = 0;
    parse_feed(b.p, url, &fresh);
    free(b.p);
    *added += merge_items(&fresh);
    list_free(&fresh);
    return 0;
}

static void refresh_all(void)
{
    size_t i;
    int added = 0, failed = 0;

    if (fetch_argc == 0) {
        set_msg("No downloader found: install curl, fetch or wget.");
        return;
    }
    for (i = 0; i < nfeeds; i++) {
        sprintf(status_msg, "Fetching %d/%d: %.120s",
                (int)i + 1, (int)nfeeds, feeds[i]);
        draw();
        if (fetch_feed(feeds[i], &added) != 0) failed++;
    }
    sprintf(status_msg, "Done: %d new item(s), %d feed(s) failed.",
            added, failed);
    flush_cache();
    rebuild_view(added > 0 ? 0 : 1);
}

/* Add a feed URL. Returns 1 if added to 'feeds', 0 otherwise. */
static int add_feed_core(int *added_items_out)
{
    char url[1024], *u;
    int added = 0;

    if (added_items_out) *added_items_out = 0;
    if (!prompt_line("New feed URL (Esc cancels): ", url, sizeof url))
        return 0;
    u = trim(url);
    if (*u == '\0') return 0;
    if (!is_http(u) || strpbrk(u, " \t")) {
        set_msg("Invalid URL: it must start with http:// or https://");
        return 0;
    }
    if (feed_exists(u)) {
        set_msg("That feed is already configured.");
        return 0;
    }
    if (append_line(feeds_path, u) != 0) {
        set_msg("Could not write the feeds file.");
        return 0;
    }
    feed_add(u);
    sprintf(status_msg, "Fetching %.150s ...", u);
    draw();
    if (fetch_feed(u, &added) != 0) {
        sprintf(status_msg, "Feed saved, but download failed: %.120s", u);
    } else {
        sprintf(status_msg, "Feed added: %d new item(s).", added);
        flush_cache();
        rebuild_view(added > 0 ? 0 : 1);
    }
    if (added_items_out) *added_items_out = added;
    return 1;
}

static void add_feed_ui(void)
{
    add_feed_core(NULL);
}

static void clear_cache_ui(void)
{
    char in[64], *endp;
    unsigned long val;
    size_t i, count, rem;

    if (all.n == 0) {
        set_msg("Cache is already empty.");
        return;
    }
    if (!prompt_line("Delete oldest N items (Esc cancels): ", in, sizeof in))
        return;
    {
        char *t = trim(in);
        memmove(in, t, strlen(t) + 1);
    }
    if (in[0] == '\0') {
        set_msg("Invalid number: digits only.");
        return;
    }
    for (i = 0; in[i]; i++) {
        if (!isdigit((unsigned char)in[i])) {
            set_msg("Invalid input: positive integers only.");
            return;
        }
    }
    errno = 0;
    val = strtoul(in, &endp, 10);
    if (errno == ERANGE || *endp != '\0' || val == 0UL) {
        set_msg("Invalid number: must be between 1 and cache size.");
        return;
    }
    if (val > (unsigned long)all.n) {
        sprintf(status_msg, "Too large: only %lu item(s) in cache.",
                (unsigned long)all.n);
        return;
    }

    count = (size_t)val;
    for (i = 0; i < count; i++) {
        free(all.v[i].title);
        free(all.v[i].link);
    }
    rem = all.n - count;
    if (rem > 0)
        memmove(all.v, all.v + count, rem * sizeof *all.v);
    all.n = rem;

    rebuild_view(1);

    if (save_cache() != 0)
        sprintf(status_msg, "Removed %lu item(s), but failed to rewrite cache.",
                (unsigned long)count);
    else
        sprintf(status_msg, "Deleted %lu oldest item(s).",
                (unsigned long)count);
}

/* ------------------------------------------------------------------ */
/* RSS source filter selector                                         */
/* ------------------------------------------------------------------ */

static int filter_option_count(void)
{
    return 1 + (int)nfeeds;               /* index 0 is always ALL */
}

static const char *filter_option_url(int opt)
{
    if (opt > 0 && opt - 1 < (int)nfeeds)
        return feeds[opt - 1];
    return "";
}

static void draw_filter_menu(int cur, int ftop)
{
    static const char fhelp[] =
        " Up/Dn choose | Enter apply | A add | D delete | Esc/Q cancel";
    int rows, cols, total, r, i, w;
    char hdr[160], lbl[LINK_MAX + 32];

    get_size(&rows, &cols);
    last_rows = rows;
    last_cols = cols;
    total = filter_option_count();

    fputs("\033[H\033[2J", stdout);

    sprintf(hdr, " CLI NEWS %s | Filter by RSS Source (%d %s)",
            VERSION, (int)nfeeds, nfeeds == 1 ? "source" : "sources");
    fputs("\033[7m", stdout);
    w = put_fit(hdr, cols - 1);
    pad(cols - 1 - w);
    fputs("\033[0m", stdout);

    r = 2;
    for (i = ftop; i < total && r <= rows - 1; i++, r++) {
        mv(r, 1);
        fputs(i == cur ? "\033[7m" : "\033[1m", stdout);
        fputs(i == cur ? "> " : "  ", stdout);
        if (i == 0) {
            strcpy(lbl, "ALL (no filter)");
        } else {
            char hb[128];
            host_of(feeds[i - 1], hb, sizeof hb);
            if (hb[0]) {
                size_t hn = strlen(hb), un = strlen(feeds[i - 1]);
                if (hn + un + 4 < sizeof lbl) {
                    memcpy(lbl, hb, hn);
                    memcpy(lbl + hn, " - ", 3);
                    memcpy(lbl + hn + 3, feeds[i - 1], un + 1);
                } else {
                    copy_cut(lbl, feeds[i - 1], sizeof lbl - 1);
                }
            } else {
                copy_cut(lbl, feeds[i - 1], sizeof lbl - 1);
            }
        }
        w = put_fit(lbl, cols - 3);
        pad(cols - 3 - w);
        fputs("\033[0m", stdout);
    }

    mv(rows, 1);
    fputs("\033[7m", stdout);
    w = put_fit(status_msg[0] ? status_msg : fhelp, cols - 1);
    pad(cols - 1 - w);
    fputs("\033[0m", stdout);
    fflush(stdout);
}

/* Returns 1 when the deleted feed was the active filter (view reset). */
static int delete_selected_feed(int *cur)
{
    size_t fidx;
    char ask[256], del_url[LINK_MAX];
    int reset = 0;

    if (*cur <= 0 || (size_t)(*cur - 1) >= nfeeds) {
        set_msg("Select a feed source first (cannot delete ALL).");
        return 0;
    }
    fidx = (size_t)(*cur - 1);
    if (cfg_ask_del_feed) {
        char qurl[96];
        copy_cut(qurl, feeds[fidx], 80);
        sprintf(ask, " Delete feed \"%s\"? (Y/N): ", qurl);
        if (!confirm_yn(ask)) {
            set_msg("Feed deletion cancelled.");
            return 0;
        }
    }

    strncpy(del_url, feeds[fidx], sizeof del_url - 1);
    del_url[sizeof del_url - 1] = '\0';

    feed_remove_at(fidx);
    if (remove_feed_from_file(del_url) != 0)
        set_msg("Removed from list, but failed to update ~/.clinews_feeds.");
    else
        sprintf(status_msg, "Deleted feed: %.120s", del_url);

    if (filtered && feed_matches(del_url, filter_feed)) {
        filtered = 0;
        filter_feed[0] = '\0';
        rebuild_view(0);
        reset = 1;
    } else if (filtered) {
        rebuild_view(1);       /* which items count as "this feed" can change */
    }

    if (*cur > (int)nfeeds) *cur = (int)nfeeds;
    if (*cur < 0) *cur = 0;
    return reset;
}

static void filter_feed_ui(void)
{
    int cur = 0, ftop = 0, rows, cols, avail, total, k, reset = 0;

    total = filter_option_count();
    if (filtered) {
        int i;
        for (i = 0; i < (int)nfeeds; i++) {
            if (feed_matches(feeds[i], filter_feed)) {
                cur = i + 1;
                break;
            }
        }
    }

    for (;;) {
        total = filter_option_count();
        get_size(&rows, &cols);
        avail = rows - 2;
        if (avail < 1) avail = 1;
        if (cur < 0) cur = 0;
        if (cur >= total) cur = total - 1;
        if (cur < ftop) ftop = cur;
        if (cur >= ftop + avail) ftop = cur - avail + 1;
        if (ftop < 0) ftop = 0;

        draw_filter_menu(cur, ftop);
        k = read_key();
        status_msg[0] = '\0';        /* a message lasts until the next key */

        if (k == 27 || k == 'q' || k == 'Q' || k == KEY_EOF) {
            set_msg(reset ? "Feed deleted; showing ALL news."
                          : "Filter unchanged.");
            return;
        }
        if (k == KEY_UP || k == 'p' || k == 'P') {
            if (cur > 0) cur--;
        } else if (k == KEY_DOWN || k == 'n' || k == 'N') {
            if (cur < total - 1) cur++;
        } else if (k == KEY_HOME) {
            cur = 0;
        } else if (k == KEY_END) {
            cur = total - 1;
        } else if (k == 'a' || k == 'A') {
            if (add_feed_core(NULL)) {
                cur = (int)nfeeds;     /* highlight newly added feed */
            }
        } else if (k == 'd' || k == 'D') {
            if (delete_selected_feed(&cur)) reset = 1;
        } else if (k == '\n' || k == '\r') {
            if (cur == 0) {
                filtered = 0;
                filter_feed[0] = '\0';
                rebuild_view(0);
                set_msg("Showing ALL news.");
            } else {
                const char *src = filter_option_url(cur);
                filtered = 1;
                strncpy(filter_feed, src, sizeof filter_feed - 1);
                filter_feed[sizeof filter_feed - 1] = '\0';
                rebuild_view(0);
                sprintf(status_msg, "Filtered by: %.120s (%d items)",
                        filter_feed, (int)view_n);
            }
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Search                                                             */
/* ------------------------------------------------------------------ */

static void search_end(void)
{
    stat_ok = 0;
    searching = 0;
    qlen = 0;
    query[0] = '\0';
    set_msg("Search ended.");
}

/* After the list changed (refresh, filter, new feed): move to a valid match. */
static void search_anchor(void)
{
    size_t start = (sel >= 0 && (size_t)sel < view_n) ? (size_t)sel * 3 : 0;

    stat_ok = 0;
    if (!hit_from(&hit, start))
        search_end();
    else
        sel = hit.d;
}

static void search_ui(void)
{
    char in[256], oldq[256], shown[64], *t;
    size_t oldlen, start;
    int olds;
    struct Hit oldh;

    if (!prompt_line("Search (Esc cancels): ", in, sizeof in)) return;
    t = trim(in);
    if (*t == '\0') return;

    strcpy(oldq, query);                    /* keep the old search if the */
    oldlen = qlen;                          /* new one finds nothing      */
    olds = searching;
    oldh = hit;

    strcpy(query, t);
    qlen = strlen(query);
    searching = 1;
    start = (sel >= 0 && (size_t)sel < view_n) ? (size_t)sel * 3 : 0;
    if (!hit_from(&hit, start)) {
        strcpy(query, oldq);
        qlen = oldlen;
        searching = olds;
        hit = oldh;
        copy_cut(shown, t, 60);
        sprintf(status_msg, "No match for \"%s\"", shown);
        return;
    }
    stat_ok = 0;
    sel = hit.d;
}

/* ------------------------------------------------------------------ */
/* Opening links                                                      */
/* ------------------------------------------------------------------ */

static int browser_is_terminal(const char *prog)
{
    static const char *const names[] = {
        "lynx", "w3m", "links", "links2", "elinks", "browsh", NULL
    };
    const char *b = strrchr(prog, '/');
    int i;
    b = b ? b + 1 : prog;
    for (i = 0; names[i]; i++)
        if (strcmp(b, names[i]) == 0) return 1;
    return 0;
}

static void open_url(const char *url)
{
    char cmd[512], *argv[20];
    int n, term, i;

    cmd[0] = '\0';
    if (cfg_browser[0]) {
        strcpy(cmd, cfg_browser);
    } else {
        for (i = 0; browsers[i]; i++) {
            if (in_path(browsers[i])) {
                strcpy(cmd, browsers[i]);
                break;
            }
        }
    }
    if (!cmd[0]) {
        set_msg("No browser found. Set browser= in ~/.clinews_config");
        return;
    }
    n = split_words(cmd, argv, 16);
    if (n == 0) {
        set_msg("Empty browser setting in ~/.clinews_config");
        return;
    }
    if (!in_path(argv[0])) {
        sprintf(status_msg, "Browser not found: %.100s", argv[0]);
        return;
    }
    argv[n++] = (char *)url;
    argv[n] = NULL;

    term = (cfg_term >= 0) ? cfg_term : browser_is_terminal(argv[0]);
    if (term) {
        fflush(stdout);
        term_restore();
        run_foreground(argv);
        term_raw();
    } else {
        run_detached(argv);
        sprintf(status_msg, "Opened in %.100s", argv[0]);
    }
}

/* ------------------------------------------------------------------ */
/* Main                                                               */
/* ------------------------------------------------------------------ */

int main(void)
{
    int running = 1, k, n, rows, cols, lv, idx;

    make_path(cache_path, ".clinews_cache");
    make_path(feeds_path, ".clinews_feeds");
    make_path(config_path, ".clinews_config");

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("clinews: this program needs an interactive terminal\n",
              stderr);
        return 1;
    }

    load_config();
    setup_fetch();
    load_feeds();
    load_cache();
    rebuild_view(0);

    setvbuf(stdout, obuf, _IOFBF, sizeof obuf);
    install_signals();
    term_raw();
    atexit(term_restore);

    if (nfeeds == 0) set_msg("No feeds yet. Press A to add one.");
    else set_msg("Press R to refresh feeds.");

    while (running) {
        fix_view();
        draw();
        k = read_key();
        status_msg[0] = '\0';
        n = (int)view_n;
        get_size(&rows, &cols);

        switch (k) {
        case 'q': case 'Q':                     /* ends search, or quits */
            if (searching) search_end();
            else running = 0;
            break;
        case KEY_EOF:
            running = 0;
            break;
        case 27:                                /* Esc ends a search */
            if (searching) search_end();
            break;
        case 'n': case 'N': case 14:            /* N or Ctrl-N */
            if (top < max_top(rows, cols)) top++;
            if (sel < top) sel = top;
            break;
        case 'p': case 'P': case 16:            /* P or Ctrl-P */
            if (top > 0) top--;
            lv = last_visible(top, rows, cols);
            if (sel > lv) sel = lv;
            break;
        case KEY_HOME:
            if (!searching && n > 0) {
                sel = 0;
                top = 0;
            }
            break;
        case KEY_END:
            if (!searching && n > 0) {
                sel = n - 1;
                top = max_top(rows, cols);
            }
            break;
        case KEY_DOWN: case KEY_RIGHT:
            if (searching) {
                if (hit_next(&hit)) {
                    sel = hit.d;
                    stat_step(1);
                }
            } else if (k == KEY_DOWN && sel < n - 1) {
                sel++;
            }
            break;
        case KEY_UP: case KEY_LEFT:
            if (searching) {
                if (hit_prev(&hit)) {
                    sel = hit.d;
                    stat_step(-1);
                }
            } else if (k == KEY_UP && sel > 0) {
                sel--;
            }
            break;
        case 's': case 'S':
            search_ui();
            break;
        case 'c': case 'C':
            clear_cache_ui();
            if (searching) search_anchor();
            break;
        case '\n': case '\r':
            if (n > 0) {
                idx = n - 1 - sel;
                open_url(view_item((size_t)idx)->link);
            }
            break;
        case 'f': case 'F':
            filter_feed_ui();
            if (searching) search_anchor();
            break;
        case 'a': case 'A':
            add_feed_ui();
            if (searching) search_anchor();
            break;
        case 'r': case 'R':
            refresh_all();
            if (searching) search_anchor();
            break;
        default:
            break;
        }
    }
    free(view_idx);
    list_free(&all);
    pool_free();
    fflush(stdout);
    return 0;
}
