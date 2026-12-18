/*
 * GlyphexOS - the library (see include/glyphex/books.h).
 *
 * Every file under ~/Books that a document engine understands is a library
 * entry. Metadata comes from the engines (doc_probe) and is cached in
 * ~/.cache/glyphex/library.tsv; cover thumbnails in ~/.cache/glyphex/covers.
 * Series and numbering are worked out after every scan from folders, file
 * names and metadata.
 */
#define LOG_TAG "books"
#include <glyphex/books.h>
#include <glyphex/doc.h>
#include <glyphex/paths.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>
#include <glyphex/runtime.h>

#include <ctype.h>
#include <stdio.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#define MAX_BOOKS   8000
#define CACHE_DIR   GX_CACHE_DIR "/glyphex"
#define INDEX_FILE  CACHE_DIR "/library.tsv"
#define INDEX_VER   "#glyphex-library 2"
#define COVER_DIR   CACHE_DIR "/covers"

static struct book *books;
static int nbooks, cap;
static struct series *series;
static int nseries;
static kmutex_t lock;

int books_count(void) { return nbooks; }
const struct book *books_at(int i) { return (i >= 0 && i < nbooks) ? &books[i] : NULL; }

int books_index_of(const char *path)
{
    for (int i = 0; i < nbooks; i++)
        if (!strcmp(books[i].path, path)) return i;
    return -1;
}

const struct book *books_find(const char *path)
{
    int i = books_index_of(path);
    return i >= 0 ? &books[i] : NULL;
}

static void copy(char *dst, size_t n, const char *src) { doc_set(dst, n, src); }

/* ------------------------------------------------------------ file names */

static const char *ci_find(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) if (!strncasecmp(h, n, l)) return h;
    return NULL;
}

/* "04.5" -> 4, 5;  "120" -> 120, -1. Returns chars consumed (0 = no number). */
static int parse_number(const char *s, int32_t *major, int32_t *minor)
{
    const char *p = s;
    if (!isdigit((unsigned char)*p)) return 0;
    long a = 0;
    while (isdigit((unsigned char)*p) && a < 1000000) a = a * 10 + (*p++ - '0');
    long b = -1;
    if ((*p == '.' || *p == ',') && isdigit((unsigned char)p[1])) {
        p++;
        b = 0;
        while (isdigit((unsigned char)*p) && b < 100000) b = b * 10 + (*p++ - '0');
    }
    *major = (int32_t)a;
    *minor = (int32_t)b;
    return (int)(p - s);
}

static bool word_start(const char *stem, const char *at)
{
    return at == stem || !isalnum((unsigned char)at[-1]);
}

/* File names from everywhere (0.14): full-width digits and brackets of
 * Chinese and Japanese names become plain ones, a spaced en or em dash
 * ("Title – Author") is read like " - ", 【】 like [], the ideographic space
 * like a space. In place; the result is never longer. */
static void normalize_name(char *s)
{
    char *o = s;
    for (const char *p = s; *p; ) {
        const unsigned char *u = (const unsigned char *)p;
        if (u[0] == 0xEF && u[1] == 0xBC && u[2] >= 0x90 && u[2] <= 0x99) { *o++ = (char)('0' + u[2] - 0x90); p += 3; continue; }
        if (u[0] == 0xEF && u[1] == 0xBC && (u[2] == 0x88 || u[2] == 0x89)) { *o++ = u[2] == 0x88 ? '(' : ')'; p += 3; continue; }
        if (u[0] == 0xEF && u[1] == 0xBC && u[2] == 0x8D) { *o++ = '-'; p += 3; continue; }            /* full-width hyphen */
        if (u[0] == 0xE3 && u[1] == 0x80 && u[2] == 0x80) { *o++ = ' '; p += 3; continue; }            /* ideographic space */
        if (u[0] == 0xE3 && u[1] == 0x80 && (u[2] == 0x90 || u[2] == 0x91)) { *o++ = u[2] == 0x90 ? '[' : ']'; p += 3; continue; }
        if (u[0] == 0xE2 && u[1] == 0x80 && (u[2] == 0x93 || u[2] == 0x94) && o > s && o[-1] == ' ' && u[3] == ' ') {
            *o++ = '-'; p += 3; continue;                                                            /* " – " / " — " */
        }
        *o++ = *p++;
    }
    *o = 0;
}

/* Does the name on a book's own metadata belong to this person? "Tolstoy,
 * Leo" and "Leo Tolstoy" do; case and punctuation do not matter (ASCII). */
static bool same_person(const char *a, const char *b)
{
    char wa[8][40], wb[8][40];
    int na = 0, nb = 0;
    for (int pass = 0; pass < 2; pass++) {
        const char *s = pass ? b : a;
        char (*w)[40] = pass ? wb : wa;
        int *n = pass ? &nb : &na;
        while (*s && *n < 8) {
            while (*s && (*s == ' ' || *s == ',' || *s == '.' || *s == '-' || *s == '&')) s++;
            if (!*s) break;
            size_t k = 0;
            while (*s && *s != ' ' && *s != ',' && *s != '.' && *s != '&') {
                if (k < 39) w[*n][k++] = (char)tolower((unsigned char)*s);
                s++;
            }
            w[*n][k] = 0;
            if (k > 1) (*n)++;                     /* initials do not count */
        }
    }
    if (!na || !nb) return false;
    int found = 0;
    for (int i = 0; i < na; i++) for (int j = 0; j < nb; j++) if (!strcmp(wa[i], wb[j])) { found++; break; }
    return found == (na < nb ? na : nb);
}

/* "Number N" in the words of other languages, and 第3巻 / 3권 forms. */
static uint8_t number_cjk(const char *stem, int32_t *major, int32_t *minor)
{
    static const struct { const char *u; uint8_t unit; } after[] = {
        { "\xE5\xB7\xBB", SU_VOLUME }, { "\xE5\x8D\xB7", SU_VOLUME }, { "\xE5\x86\x8A", SU_VOLUME }, { "\xE5\x86\x8C", SU_VOLUME },  /* 巻 卷 冊 册 */
        { "\xE8\xA9\xB1", SU_CHAPTER }, { "\xE8\xAF\x9D", SU_CHAPTER }, { "\xE7\xAB\xA0", SU_CHAPTER }, { "\xE5\x9B\x9E", SU_CHAPTER },  /* 話 话 章 回 */
        { "\xE9\x83\xA8", SU_PART }, { "\xE9\x9B\x86", SU_VOLUME },                                                                  /* 部 集 */
        { "\xEA\xB6\x8C", SU_VOLUME }, { "\xED\x99\x94", SU_CHAPTER }, { "\xEB\xB6\x80", SU_PART },                                  /* 권 화 부 */
    };
    for (const char *p = stem; *p; p++) {
        if (!isdigit((unsigned char)*p) || (p > stem && isdigit((unsigned char)p[-1]))) continue;
        int32_t a, b;
        int n = parse_number(p, &a, &b);
        const char *q = p + n;
        while (*q == ' ') q++;
        for (unsigned k = 0; k < ARRAY_SIZE(after); k++)
            if (!strncmp(q, after[k].u, strlen(after[k].u))) { *major = a; *minor = b; return after[k].unit; }
    }
    return SU_NONE;
}

/* Number of a book from its file name stem. */
static uint8_t number_from_name(const char *stem, int32_t *major, int32_t *minor)
{
    static const struct { const char *word; uint8_t unit; } words[] = {
        { "chapter", SU_CHAPTER }, { "chap", SU_CHAPTER }, { "ch.", SU_CHAPTER }, { "ch", SU_CHAPTER },
        { "volume", SU_VOLUME }, { "vol.", SU_VOLUME }, { "vol", SU_VOLUME },
        { "book", SU_BOOK }, { "part", SU_PART }, { "issue", SU_ISSUE }, { "episode", SU_CHAPTER },
        /* 0.14: the same words in other languages */
        { "tome", SU_VOLUME }, { "tomo", SU_VOLUME }, { "tom", SU_VOLUME }, { "band", SU_VOLUME }, { "bd.", SU_VOLUME },
        { "volumen", SU_VOLUME }, { "deel", SU_VOLUME }, { "libro", SU_BOOK }, { "livre", SU_BOOK }, { "buch", SU_BOOK },
        { "teil", SU_PART }, { "parte", SU_PART }, { "partie", SU_PART }, { "kapitel", SU_CHAPTER }, { "chapitre", SU_CHAPTER },
        { "capitulo", SU_CHAPTER }, { "cap\xC3\xADtulo", SU_CHAPTER }, { "hoofdstuk", SU_CHAPTER }, { "rozdzia\xC5\x82", SU_CHAPTER },
        { "cilt", SU_VOLUME }, { "b\xC3\xB6l\xC3\xBCm", SU_CHAPTER }, { "t\xE1\xBA\xADp", SU_VOLUME }, { "jilid", SU_VOLUME },
        { "\xD1\x82\xD0\xBE\xD0\xBC", SU_VOLUME }, { "\xD0\xA2\xD0\xBE\xD0\xBC", SU_VOLUME },                      /* том Том */
        { "\xD0\xB3\xD0\xBB\xD0\xB0\xD0\xB2\xD0\xB0", SU_CHAPTER }, { "\xD0\x93\xD0\xBB\xD0\xB0\xD0\xB2\xD0\xB0", SU_CHAPTER },   /* глава Глава */
        { "\xD1\x87\xD0\xB0\xD1\x81\xD1\x82\xD1\x8C", SU_PART }, { "\xD0\xA7\xD0\xB0\xD1\x81\xD1\x82\xD1\x8C", SU_PART },         /* часть Часть */
        { "\xD0\xBA\xD0\xBD\xD0\xB8\xD0\xB3\xD0\xB0", SU_BOOK }, { "\xD0\x9A\xD0\xBD\xD0\xB8\xD0\xB3\xD0\xB0", SU_BOOK },           /* книга Книга */
        { "\xE0\xB9\x80\xE0\xB8\xA5\xE0\xB9\x88\xE0\xB8\xA1", SU_VOLUME },                                       /* เล่ม */
    };
    uint8_t cjk = number_cjk(stem, major, minor);
    if (cjk != SU_NONE) return cjk;
    for (unsigned k = 0; k < ARRAY_SIZE(words); k++) {
        const char *s = stem;
        const char *at;
        while ((at = ci_find(s, words[k].word)) != NULL) {
            s = at + 1;
            if (!word_start(stem, at)) continue;
            const char *p = at + strlen(words[k].word);
            while (*p == ' ' || *p == '-' || *p == '_' || *p == '.' || *p == '#') p++;
            if (parse_number(p, major, minor)) return words[k].unit;
        }
    }
    /* "v03" (volume) / "c012" (chapter) in scanlation names */
    for (const char *p = stem; *p; p++) {
        if ((*p == 'v' || *p == 'V' || *p == 'c' || *p == 'C') && word_start(stem, p) && isdigit((unsigned char)p[1])) {
            int n = parse_number(p + 1, major, minor);
            if (n && !isalpha((unsigned char)p[1 + n])) return (*p == 'v' || *p == 'V') ? SU_VOLUME : SU_CHAPTER;
        }
    }
    /* leading "01 - ", "0.5 - ", "12. " */
    int n = parse_number(stem, major, minor);
    if (n) {
        const char *p = stem + n;
        while (*p == ' ') p++;
        if (*p == '-' || *p == '_' || *p == ')' || (unsigned char)*p == 0xE2 || (*p == '.' && p[1] == ' ') || !*p)
            return SU_BOOK;
    }
    /* "#4" */
    const char *h = strchr(stem, '#');
    if (h && parse_number(h + 1, major, minor)) return SU_ISSUE;
    /* trailing number: "Naruto 012" */
    size_t l = strlen(stem);
    size_t e = l;
    while (e > 0 && (isdigit((unsigned char)stem[e - 1]) || stem[e - 1] == '.')) e--;
    if (e < l && e > 0 && stem[e - 1] == ' ' && parse_number(stem + e, major, minor)) return SU_BOOK;
    *major = *minor = -1;
    return SU_NONE;
}

/* Title / author / year from names like
 *   "Title - Author (Year)", "01 - Title - Author (Year)",
 *   "Title -- Author -- year -- publisher -- hash -- Anna's Archive". */
static bool meta_from_name(const char *stem, char *title, size_t tn, char *author, size_t an, int16_t *year)
{
    char s[320];
    copy(s, sizeof(s), stem);
    for (char *p = s; *p; p++) if (*p == '_') *p = ' ';
    if (strstr(s, " -- ")) {
        char *a = strstr(s, " -- ");
        *a = 0;
        copy(title, tn, s);
        char *b = a + 4, *c = strstr(b, " -- ");
        if (c) *c = 0;
        char *br = strchr(b, '[');
        if (br) *br = 0;
        size_t l = strlen(b);
        while (l && b[l - 1] == ' ') b[--l] = 0;
        copy(author, an, b);
        if (c) { int y = atoi(c + 4); if (y > 1000 && y < 2200) *year = (int16_t)y; }
        return false;
    }
    char *p = s;
    int32_t a, b;
    int n = parse_number(p, &a, &b);
    if (n && (p[n] == ' ' || p[n] == '-')) {
        p += n;
        while (*p == ' ' || *p == '-' || *p == '.') p++;
    }
    /* "(1945)" or trailing " 2015" */
    bool has_year = false;
    char *paren = strrchr(p, '(');
    if (paren && isdigit((unsigned char)paren[1])) {
        int y = atoi(paren + 1);
        if (y > 1000 && y < 2200) { *year = (int16_t)y; *paren = 0; has_year = true; }
    } else {
        size_t l = strlen(p);
        if (l > 5 && isdigit((unsigned char)p[l - 1]) && p[l - 5] == ' ') {
            int y = atoi(p + l - 4);
            if (y > 1000 && y < 2200) { *year = (int16_t)y; p[l - 5] = 0; has_year = true; }
        }
    }
    size_t l = strlen(p);
    while (l && (p[l - 1] == ' ' || p[l - 1] == '-')) p[--l] = 0;
    char *dash = strstr(p, " - ");
    char *last = NULL;
    for (char *q = dash; q; q = strstr(q + 3, " - ")) last = q;
    if (last) {
        *last = 0;
        copy(title, tn, p);
        copy(author, an, last + 3);
        return has_year;
    }
    copy(title, tn, p);
    return false;
}

void books_number_label(const struct book *b, char *out, size_t n)
{
    if (b->idx_major < 0) { if (n) out[0] = 0; return; }
    static const char *const names[] = { "", "Book", "Volume", "Chapter", "Part", "#" };
    const char *w = names[b->unit < ARRAY_SIZE(names) ? b->unit : 0];
    if (!*w) w = "Book";
    const char *sep = b->unit == SU_ISSUE ? "" : " ";
    if (b->idx_minor >= 0) ksnprintf(out, n, "%s%s%ld.%ld", w, sep, (long)b->idx_major, (long)b->idx_minor);
    else ksnprintf(out, n, "%s%s%ld", w, sep, (long)b->idx_major);
}

/* ------------------------------------------------------------ metadata */

static void probe(struct book *b)
{
    char err[96];
    struct doc *d = doc_probe(b->path, err, sizeof(err));
    if (!d) { LOGW("%s: %s", b->path, err); return; }
    const struct doc_meta *m = doc_meta(d);
    /* a title equal to the file name is not metadata */
    const char *base = strrchr(b->path, '/');
    base = base ? base + 1 : b->path;
    /* A file named "[NN - ]Title - Author (Year)" was named by the user on
     * purpose: its title and author win over the (often messy) metadata. */
    if (!b->curated) {
        if (m->title[0] && strncmp(m->title, base, strlen(m->title))) copy(b->title, sizeof(b->title), m->title);
        if (m->author[0]) copy(b->author, sizeof(b->author), m->author);
    } else if (!b->author[0] && m->author[0]) {
        copy(b->author, sizeof(b->author), m->author);
    } else if (m->author[0] && b->author[0] && same_person(m->author, b->title) && !same_person(m->author, b->author)) {
        /* "Author - Title" (0.14): many names outside English put the
         * author first; the book's own metadata tells which side is who */
        char t[sizeof(b->title)];
        copy(t, sizeof(t), b->author);
        copy(b->author, sizeof(b->author), b->title);
        copy(b->title, sizeof(b->title), t);
    }
    copy(b->language, sizeof(b->language), m->language);
    copy(b->meta_series, sizeof(b->meta_series), m->series);
    copy(b->meta_index, sizeof(b->meta_index), m->series_index);
    if (m->date[0] && isdigit((unsigned char)m->date[0])) {
        int y = atoi(m->date);
        if (y > 1000 && y < 2200 && !b->year) b->year = (int16_t)y;
    }
    b->rtl = m->rtl;
    b->manga = m->manga;
    if (doc_cover_href(d)) {
        copy(b->cover_href, sizeof(b->cover_href), doc_cover_href(d));
        b->has_cover = true;
    } else if (doc_kind(d) == DOC_FIXED) {
        b->has_cover = true;                   /* page 1 */
    }
    doc_close(d);
}

/* ------------------------------------------------------------ index cache */

static char *index_data;

static const char *cache_lookup(const char *path, uint32_t size, uint64_t mtime)
{
    if (!index_data) return NULL;
    size_t pl = strlen(path);
    for (const char *l = index_data; *l;) {
        const char *nl = strchr(l, '\n');
        if (!strncmp(l, path, pl) && l[pl] == '\t') {
            /* strtoul, not sscanf: newlib's sscanf takes strlen() of the
             * whole rest of the index on every call (O(n^2) over a library) */
            char *e1, *e2;
            unsigned long s = strtoul(l + pl + 1, &e1, 10);
            unsigned long long m = (*e1 == '\t') ? strtoull(e1 + 1, &e2, 10) : 0;
            if (*e1 == '\t' && s == size && m == mtime) return l;
        }
        if (!nl) break;
        l = nl + 1;
    }
    return NULL;
}

enum { F_PATH, F_SIZE, F_MTIME, F_TITLE, F_AUTHOR, F_COVER, F_HASCOVER, F_LANG, F_MSERIES, F_MINDEX, F_YEAR,
       F_RTL, F_MANGA, F_COUNT };

static void from_cache(struct book *b, const char *line)
{
    const char *f[F_COUNT];
    int n = 0;
    f[n++] = line;
    for (const char *p = line; *p && *p != '\n' && n < F_COUNT; p++)
        if (*p == '\t') f[n++] = p + 1;
    if (n < F_COUNT) return;
#define FIELD(i, dst) do { const char *e = strpbrk(f[i], "\t\n");             \
        size_t l = e ? (size_t)(e - f[i]) : strlen(f[i]);                       \
        if (l >= sizeof(dst)) l = sizeof(dst) - 1;                              \
        memcpy(dst, f[i], l); dst[l] = '\0'; } while (0)
    FIELD(F_TITLE, b->title);
    FIELD(F_AUTHOR, b->author);
    FIELD(F_COVER, b->cover_href);
    FIELD(F_LANG, b->language);
    FIELD(F_MSERIES, b->meta_series);
    FIELD(F_MINDEX, b->meta_index);
#undef FIELD
    b->has_cover = f[F_HASCOVER][0] == '1';
    int y = atoi(f[F_YEAR]);
    if (y) b->year = (int16_t)y;
    b->rtl = f[F_RTL][0] == '1';
    b->manga = f[F_MANGA][0] == '1';
}

static void clean(char *dst, size_t n, const char *s)
{
    size_t o = 0;
    for (; *s && o + 1 < n; s++) dst[o++] = (*s == '\t' || *s == '\n' || *s == '\r') ? ' ' : *s;
    dst[o] = 0;
}

static void save_index(void)
{
    vfs_mkdir_p(CACHE_DIR, 0755);
    int fd = open(INDEX_FILE ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    write(fd, INDEX_VER "\n", sizeof(INDEX_VER));
    for (int i = 0; i < nbooks; i++) {
        const struct book *b = &books[i];
        char t[160], a[96], s[96];
        clean(t, sizeof(t), b->title);
        clean(a, sizeof(a), b->author);
        clean(s, sizeof(s), b->meta_series);
        char line[1200];
        int l = ksnprintf(line, sizeof(line), "%s\t%lu\t%llu\t%s\t%s\t%s\t%d\t%s\t%s\t%s\t%d\t%d\t%d\n", b->path,
                          (unsigned long)b->size, (unsigned long long)b->mtime, t, a, b->cover_href, b->has_cover,
                          b->language, s, b->meta_index, b->year, b->rtl, b->manga);
        if (l > 0 && l < (int)sizeof(line)) write(fd, line, (size_t)l);
    }
    close(fd);
    rename(INDEX_FILE ".tmp", INDEX_FILE);
}

/* ------------------------------------------------------------ scanning */

static int parsed;

static void scan(const char *dir, int depth)
{
    vfs_dir_t *d;
    if (vfs_opendir(dir, &d) < 0) return;
    struct vfs_dirent de;
    while (vfs_readdir(d, &de) > 0 && nbooks < MAX_BOOKS) {
        if (de.name[0] == '.') continue;
        char path[320];
        if (ksnprintf(path, sizeof(path), "%s/%s", dir, de.name) >= (int)sizeof(path)) {
            LOGW("path too long, skipped: %s/%s", dir, de.name);
            continue;
        }
        if (de.type == DT_DIR) {
            if (depth < 6) scan(path, depth + 1);
            continue;
        }
        const char *fmt = doc_format_of(path);
        if (!fmt) continue;
        struct stat st;
        if (stat(path, &st) < 0) continue;
        if (nbooks == cap) {
            int nc = cap ? cap * 2 : 128;
            struct book *nb = realloc(books, (size_t)nc * sizeof(*nb));
            if (!nb) break;
            books = nb;
            cap = nc;
        }
        struct book *b = &books[nbooks];
        memset(b, 0, sizeof(*b));
        copy(b->path, sizeof(b->path), path);
        copy(b->format, sizeof(b->format), fmt);
        copy(b->kind, sizeof(b->kind), doc_format_kind(fmt));
        b->size = (uint32_t)st.st_size;
        b->mtime = (uint64_t)st.st_mtime;
        b->idx_major = b->idx_minor = -1;
        /* folder relative to ~/Books */
        const char *rel = path + strlen(gx_books_dir());
        if (*rel == '/') rel++;
        const char *slash = strrchr(rel, '/');
        if (slash) {
            const char *prev = slash;
            while (prev > rel && prev[-1] != '/') prev--;
            ksnprintf(b->folder, sizeof(b->folder), "%.*s", (int)(slash - prev), prev);
        }
        /* defaults from the file name; metadata overrides */
        char stem[320];
        copy(stem, sizeof(stem), slash ? slash + 1 : rel);
        char *dot = strrchr(stem, '.');
        if (dot && dot != stem) *dot = 0;
        if (!strcasecmp(fmt, "kepub")) { dot = strrchr(stem, '.'); if (dot) *dot = 0; }
        normalize_name(stem);
        b->curated = meta_from_name(stem, b->title, sizeof(b->title), b->author, sizeof(b->author), &b->year);
        const char *c = cache_lookup(path, b->size, b->mtime);
        if (c) {
            from_cache(b, c);
            if (b->curated) {             /* the file name still wins */
                char t[160], a[96];
                int16_t y = 0;
                meta_from_name(stem, t, sizeof(t), a, sizeof(a), &y);
                if (a[0] && same_person(b->author, t) && !same_person(b->author, a)) {
                    /* "Author - Title": the order of many non-English names (seen before) */
                    copy(b->title, sizeof(b->title), a);
                    copy(b->author, sizeof(b->author), t);
                } else {
                    copy(b->title, sizeof(b->title), t);
                    if (a[0]) copy(b->author, sizeof(b->author), a);
                }
                if (y) b->year = y;
            }
        } else {
            probe(b);
            parsed++;
            runtime_keepalive();
            if (parsed % 25 == 0) LOGI("indexing: %d new files read...", parsed);
        }
        if (!strcmp(b->kind, "comic")) {
            /* comics keep their file name as the title: "Chapter 04.5 Extra" */
            const char *base = slash ? slash + 1 : rel;
            if (!b->title[0] || !strcmp(b->title, stem) || b->folder[0]) {
                copy(b->title, sizeof(b->title), base);
                char *e = strrchr(b->title, '.');
                if (e && e != b->title) *e = 0;
            }
        }
        b->unit = number_from_name(stem, &b->idx_major, &b->idx_minor);
        nbooks++;
    }
    vfs_closedir(d);
}

/* ------------------------------------------------------------ series */

static int cmp_number(const struct book *x, const struct book *y)
{
    bool nx = x->idx_major >= 0, ny = y->idx_major >= 0;
    if (nx != ny) return nx ? -1 : 1;                  /* numbered first */
    if (nx) {
        if (x->idx_major != y->idx_major) return x->idx_major < y->idx_major ? -1 : 1;
        if (x->idx_minor != y->idx_minor) return x->idx_minor < y->idx_minor ? -1 : 1;
    }
    return doc_natcmp(x->title, y->title);
}

static const struct series *g_sort_series;
static int by_series_order(const void *a, const void *b)
{
    (void)g_sort_series;
    return cmp_number(&books[*(const int *)a], &books[*(const int *)b]);
}

static int by_series_name(const void *a, const void *b)
{
    const char *x = ((const struct series *)a)->name, *y = ((const struct series *)b)->name;
    if (!strncasecmp(x, "the ", 4)) x += 4;
    if (!strncasecmp(y, "the ", 4)) y += 4;
    return doc_natcmp(x, y);
}

static void free_series(void)
{
    for (int i = 0; i < nseries; i++) free(series[i].books);
    free(series);
    series = NULL;
    nseries = 0;
}

static struct series *series_get(const char *name)
{
    for (int i = 0; i < nseries; i++)
        if (!strcasecmp(series[i].name, name)) return &series[i];
    struct series *ns = realloc(series, sizeof(*ns) * (size_t)(nseries + 1));
    if (!ns) return NULL;
    series = ns;
    struct series *s = &series[nseries++];
    memset(s, 0, sizeof(*s));
    copy(s->name, sizeof(s->name), name);
    return s;
}

static void build_series(void)
{
    free_series();
    /* 1. Folders whose files are mostly numbered are series. */
    for (int i = 0; i < nbooks; i++) { books[i].series[0] = 0; books[i].folder_series = false; }
    for (int i = 0; i < nbooks; i++) {
        struct book *b = &books[i];
        if (!b->folder[0] || b->series[0]) continue;
        int total = 0, numbered = 0;
        for (int k = 0; k < nbooks; k++) {
            /* same parent directory */
            const char *s1 = strrchr(b->path, '/'), *s2 = strrchr(books[k].path, '/');
            if (s1 - b->path != s2 - books[k].path || strncmp(b->path, books[k].path, (size_t)(s1 - b->path))) continue;
            total++;
            if (books[k].idx_major >= 0 || books[k].meta_series[0]) numbered++;
        }
        bool is_series = numbered * 2 >= total && numbered > 0;
        for (int k = 0; k < nbooks; k++) {
            const char *s1 = strrchr(b->path, '/'), *s2 = strrchr(books[k].path, '/');
            if (s1 - b->path != s2 - books[k].path || strncmp(b->path, books[k].path, (size_t)(s1 - b->path))) continue;
            if (is_series) { copy(books[k].series, sizeof(books[k].series), b->folder); books[k].folder_series = true; }
            else books[k].series[0] = 1;              /* visited, not a series (cleared below) */
        }
    }
    for (int i = 0; i < nbooks; i++) {
        struct book *b = &books[i];
        if (b->series[0] == 1) b->series[0] = 0;
        /* 2. Metadata series for books not organised in a series folder. */
        if (!b->series[0] && b->meta_series[0]) {
            copy(b->series, sizeof(b->series), b->meta_series);
            if (b->idx_major < 0 && b->meta_index[0]) {
                int32_t a, c;
                if (parse_number(b->meta_index, &a, &c)) {
                    b->idx_major = a;
                    /* calibre writes "2.0" for book 2 */
                    b->idx_minor = c == 0 ? -1 : c;
                    b->unit = !strcmp(b->kind, "comic") ? SU_ISSUE : SU_BOOK;
                }
            }
        }
        /* inside a series folder, a book without a number in its name may
         * still have one in its metadata */
        if (b->series[0] && b->idx_major < 0 && b->meta_index[0] && !strcasecmp(b->meta_series, b->series)) {
            int32_t a, c;
            if (parse_number(b->meta_index, &a, &c)) { b->idx_major = a; b->idx_minor = c == 0 ? -1 : c; b->unit = SU_BOOK; }
        }
        if (!b->series[0]) continue;
        struct series *s = series_get(b->series);
        if (!s) continue;
        int *nb = realloc(s->books, sizeof(int) * (size_t)(s->count + 1));
        if (!nb) continue;
        s->books = nb;
        s->books[s->count++] = i;
    }
    /* A series known only from one book's metadata (often a publisher's
     * imprint, "S.F. Masterworks") is not shown as a series. */
    for (int i = 0; i < nseries; i++) {
        struct series *s = &series[i];
        if (s->count == 1 && strcasecmp(books[s->books[0]].folder, s->name) &&
            !books[s->books[0]].folder_series) {
            books[s->books[0]].series[0] = 0;
            free(s->books);
            series[i] = series[--nseries];
            i--;
        }
    }
    for (int i = 0; i < nseries; i++) {
        struct series *s = &series[i];
        qsort(s->books, (size_t)s->count, sizeof(int), by_series_order);
        int comics = 0;
        for (int k = 0; k < s->count; k++) if (!strcmp(books[s->books[k]].kind, "comic")) comics++;
        copy(s->kind, sizeof(s->kind), comics * 2 > s->count ? "comic" : books[s->books[0]].kind);
    }
    qsort(series, (size_t)nseries, sizeof(*series), by_series_name);
}

int books_series_count(void) { return nseries; }
const struct series *books_series_at(int i) { return i >= 0 && i < nseries ? &series[i] : NULL; }

const struct series *books_series_of(const char *path)
{
    const struct book *b = books_find(path);
    if (!b || !b->series[0]) return NULL;
    for (int i = 0; i < nseries; i++)
        if (!strcasecmp(series[i].name, b->series)) return &series[i];
    return NULL;
}

const struct book *books_series_next(const char *path, int dir)
{
    const struct series *s = books_series_of(path);
    if (!s) return NULL;
    for (int k = 0; k < s->count; k++) {
        if (strcmp(books[s->books[k]].path, path)) continue;
        int j = k + (dir < 0 ? -1 : 1);
        return j >= 0 && j < s->count ? &books[s->books[j]] : NULL;
    }
    return NULL;
}

/* ------------------------------------------------------------ scan entry */

static int by_title(const void *a, const void *b)
{
    const char *x = ((const struct book *)a)->title, *y = ((const struct book *)b)->title;
    if (!strncasecmp(x, "the ", 4)) x += 4;
    if (!strncasecmp(y, "the ", 4)) y += 4;
    return doc_natcmp(x, y);
}

void books_notify(const char *what)
{
    struct gx_event ev = { .type = GXE_LIBRARY, .time = uptime_ms() };
    ksnprintf(ev.key, sizeof(ev.key), "%s", what);
    LOGI("library changed (%s): telling the packages", what);
    session_broadcast(&ev);
}

int books_scan(void)
{
    kmutex_lock(&lock);
    uint64_t t0 = uptime_us();
    vfs_mkdir_p(gx_books_dir(), 0755);
    index_data = malloc(2 * 1024 * 1024);
    if (index_data) {
        ssize_t n = vfs_read_file(INDEX_FILE, index_data, 2 * 1024 * 1024 - 1);
        index_data[n > 0 ? n : 0] = '\0';
        if (strncmp(index_data, INDEX_VER, strlen(INDEX_VER))) index_data[0] = 0;   /* old format */
    }
    nbooks = 0;
    parsed = 0;
    scan(gx_books_dir(), 0);
    free(index_data);
    index_data = NULL;
    qsort(books, (size_t)nbooks, sizeof(*books), by_title);
    build_series();
    if (parsed) save_index();
    int kinds[3] = { 0 };
    for (int i = 0; i < nbooks; i++)
        kinds[!strcmp(books[i].kind, "book") ? 0 : !strcmp(books[i].kind, "comic") ? 1 : 2]++;
    LOGI("%d files in %s (%d books, %d comics, %d documents; %d series), %d read, %d from cache, in %lu ms",
         nbooks, gx_books_dir(), kinds[0], kinds[1], kinds[2], nseries, parsed, nbooks - parsed,
         (unsigned long)((uptime_us() - t0) / 1000));
    kmutex_unlock(&lock);
    return nbooks;
}

/* ------------------------------------------------------------ covers */

static uint32_t hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

struct gfx_image *books_cover(const char *path, int w, int h)
{
    const struct book *b = books_find(path);
    if (!b || !b->has_cover || w <= 0 || h <= 0) return NULL;
    char cpath[160];
    ksnprintf(cpath, sizeof(cpath), COVER_DIR "/%08lx-%lu-%dx%d.pgm", (unsigned long)hash(path),
              (unsigned long)b->mtime, w, h);
    struct gfx_image *img = gfx_image_load(cpath, NULL, 0);
    if (img) return img;
    char err[96];
    struct doc *d = doc_probe(path, err, sizeof(err));
    if (!d) { LOGW("%s: cover: %s", path, err); return NULL; }
    runtime_keepalive();
    img = doc_cover(d, w, h);
    doc_close(d);
    if (img) {
        vfs_mkdir_p(COVER_DIR, 0755);
        if (gfx_image_save_pgm(img, cpath) < 0) LOGD("could not cache %s", cpath);
    }
    return img;
}
