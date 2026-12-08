/*
 * GlyphexOS - book library: finds EPUB files under ~/Books and reads their
 * metadata (title, author, cover) from META-INF/container.xml and the OPF
 * package document. Metadata is cached in ~/.cache/glyphex/library.tsv and
 * cover thumbnails in ~/.cache/glyphex/covers/, so opening the library does
 * not have to unpack every book again.
 */
#define LOG_TAG "books"
#include <glyphex/books.h>
#include <glyphex/paths.h>
#include <glyphex/zip.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/time.h>
#include <glyphex/kernel.h>

#include <ctype.h>
#include <stdio.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#define MAX_BOOKS   2000
#define CACHE_DIR   GX_CACHE_DIR "/glyphex"
#define INDEX_FILE  CACHE_DIR "/library.tsv"
#define COVER_DIR   CACHE_DIR "/covers"

static struct book *books;
static int nbooks, cap;
static kmutex_t lock;

int books_count(void) { return nbooks; }
const struct book *books_at(int i) { return (i >= 0 && i < nbooks) ? &books[i] : NULL; }

const struct book *books_find(const char *path)
{
    for (int i = 0; i < nbooks; i++)
        if (!strcmp(books[i].path, path)) return &books[i];
    return NULL;
}

static void copy(char *dst, size_t n, const char *src) { size_t l = strlen(src); if (l >= n) l = n - 1; memmove(dst, src, l); dst[l] = 0; }

/* ------------------------------------------------------------ tiny XML helpers */

static void put_utf8(char **o, char *end, uint32_t c)
{
    char *p = *o;
    if (c < 0x80) { if (p < end) *p++ = (char)c; }
    else if (c < 0x800) { if (p + 1 < end) { *p++ = (char)(0xC0 | c >> 6); *p++ = (char)(0x80 | (c & 0x3F)); } }
    else if (c < 0x10000) {
        if (p + 2 < end) { *p++ = (char)(0xE0 | c >> 12); *p++ = (char)(0x80 | ((c >> 6) & 0x3F));
                           *p++ = (char)(0x80 | (c & 0x3F)); } }
    *o = p;
}

/* Copy XML text, decoding entities and collapsing white space. */
static void xml_text(char *dst, size_t n, const char *s, const char *e)
{
    char *o = dst, *end = dst + n - 1;
    bool space = false;
    while (s < e && o < end) {
        if (*s == '<') {                               /* nested markup: skip */
            while (s < e && *s != '>') s++;
            s++;
            continue;
        }
        if (isspace((unsigned char)*s)) { space = o > dst; s++; continue; }
        if (space) { *o++ = ' '; space = false; if (o >= end) break; }
        if (*s == '&') {
            const char *semi = memchr(s, ';', (size_t)(e - s));
            if (semi && semi - s < 10) {
                uint32_t c = 0;
                if (s[1] == '#') c = (s[2] == 'x' || s[2] == 'X') ? strtoul(s + 3, NULL, 16) : strtoul(s + 2, NULL, 10);
                else if (!strncmp(s, "&amp;", 5)) c = '&';
                else if (!strncmp(s, "&lt;", 4)) c = '<';
                else if (!strncmp(s, "&gt;", 4)) c = '>';
                else if (!strncmp(s, "&quot;", 6)) c = '"';
                else if (!strncmp(s, "&apos;", 6)) c = '\'';
                if (c) { put_utf8(&o, end, c); s = semi + 1; continue; }
            }
        }
        *o++ = *s++;
    }
    *o = '\0';
}

/* Text of the first element named 'name' (any namespace prefix). */
static bool xml_element(const char *xml, const char *name, char *out, size_t n)
{
    size_t nl = strlen(name);
    for (const char *p = strchr(xml, '<'); p; p = strchr(p + 1, '<')) {
        const char *q = p + 1;
        if (*q == '/' || *q == '?' || *q == '!') continue;
        const char *colon = q;
        while (*colon && *colon != ':' && *colon != '>' && !isspace((unsigned char)*colon)) colon++;
        if (*colon == ':') q = colon + 1;
        if (strncmp(q, name, nl) || (q[nl] != '>' && !isspace((unsigned char)q[nl]))) continue;
        const char *start = strchr(q, '>');
        if (!start || start[-1] == '/') continue;
        start++;
        const char *end = strstr(start, "</");
        if (!end) return false;
        xml_text(out, n, start, end);
        return out[0] != '\0';
    }
    return false;
}

/* Value of attribute 'attr' inside the tag starting at 'tag'. */
static bool xml_attr(const char *tag, const char *attr, char *out, size_t n)
{
    const char *end = strchr(tag, '>');
    size_t al = strlen(attr);
    for (const char *p = tag; p && p < end; p++) {
        if (!strncmp(p, attr, al) && (p == tag || isspace((unsigned char)p[-1]))) {
            const char *q = p + al;
            while (isspace((unsigned char)*q)) q++;
            if (*q != '=') continue;
            q++;
            while (isspace((unsigned char)*q)) q++;
            char quote = *q;
            if (quote != '"' && quote != '\'') continue;
            const char *v = q + 1, *ve = strchr(v, quote);
            if (!ve || ve > end) return false;
            xml_text(out, n, v, ve);
            return true;
        }
    }
    return false;
}

/* Find a tag <...name ...> whose attribute attr == value. */
static const char *xml_find_tag(const char *xml, const char *name, const char *attr, const char *value)
{
    size_t nl = strlen(name);
    for (const char *p = strchr(xml, '<'); p; p = strchr(p + 1, '<')) {
        const char *q = p + 1, *colon = q;
        while (*colon && *colon != ':' && *colon != '>' && !isspace((unsigned char)*colon)) colon++;
        if (*colon == ':') q = colon + 1;
        if (strncmp(q, name, nl) || !isspace((unsigned char)q[nl])) continue;
        char v[160];
        if (!attr) return p;
        if (xml_attr(p, attr, v, sizeof(v))) {
            if (!strcmp(attr, "properties") ? strstr(v, value) != NULL : !strcmp(v, value))
                return p;
        }
    }
    return NULL;
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = '\0';
}

/* ------------------------------------------------------------ EPUB metadata */

static void title_from_filename(struct book *b)
{
    const char *base = strrchr(b->path, '/');
    base = base ? base + 1 : b->path;
    copy(b->title, sizeof(b->title), base);
    char *dot = strrchr(b->title, '.');
    if (dot) *dot = '\0';
    for (char *p = b->title; *p; p++) if (*p == '_') *p = ' ';
}

static void read_epub(struct book *b)
{
    char err[64];
    struct zip *z = zip_open(b->path, err, sizeof(err));
    if (!z) { LOGW("%s: %s", b->path, err); return; }
    char *container = zip_read_name(z, "META-INF/container.xml", NULL);
    char opf_path[160] = "";
    if (container) {
        const char *rf = xml_find_tag(container, "rootfile", NULL, NULL);
        if (rf) xml_attr(rf, "full-path", opf_path, sizeof(opf_path));
        free(container);
    }
    char *opf = opf_path[0] ? zip_read_name(z, opf_path, NULL) : NULL;
    if (!opf) {
        LOGW("%s: no OPF package document (%s)", b->path, opf_path[0] ? opf_path : "no container.xml");
        zip_close(z);
        return;
    }
    char t[160];
    if (xml_element(opf, "title", t, sizeof(t))) copy(b->title, sizeof(b->title), t);
    if (xml_element(opf, "creator", t, sizeof(t))) copy(b->author, sizeof(b->author), t);

    /* Cover: EPUB 3 properties="cover-image", EPUB 2 <meta name="cover">. */
    char href[160] = "";
    const char *item = xml_find_tag(opf, "item", "properties", "cover-image");
    if (!item) {
        const char *meta = xml_find_tag(opf, "meta", "name", "cover");
        char id[96];
        if (meta && xml_attr(meta, "content", id, sizeof(id)))
            item = xml_find_tag(opf, "item", "id", id);
    }
    if (!item) item = xml_find_tag(opf, "item", "id", "cover-image");
    if (!item) item = xml_find_tag(opf, "item", "id", "cover");
    if (item && xml_attr(item, "href", href, sizeof(href))) {
        url_decode(href);
        char full[160];
        const char *slash = strrchr(opf_path, '/');
        if (slash) ksnprintf(full, sizeof(full), "%.*s/%s", (int)(slash - opf_path), opf_path, href);
        else copy(full, sizeof(full), href);
        if (zip_find(z, full) >= 0) {
            copy(b->cover_href, sizeof(b->cover_href), full);
            b->has_cover = true;
        }
    }
    free(opf);
    zip_close(z);
}

/* ------------------------------------------------------------ index cache */

struct cached { char *line; };

static char *index_data;

static const char *cache_lookup(const char *path, uint32_t size, uint64_t mtime)
{
    if (!index_data) return NULL;
    size_t pl = strlen(path);
    for (const char *l = index_data; *l; ) {
        const char *nl = strchr(l, '\n');
        if (!strncmp(l, path, pl) && l[pl] == '\t') {
            unsigned long s = 0; unsigned long long m = 0;
            if (sscanf(l + pl + 1, "%lu\t%llu", &s, &m) == 2 && s == size && m == mtime) return l;
        }
        if (!nl) break;
        l = nl + 1;
    }
    return NULL;
}

static void from_cache(struct book *b, const char *line)
{
    /* path \t size \t mtime \t title \t author \t cover_href */
    const char *f[6];
    int n = 0;
    f[n++] = line;
    for (const char *p = line; *p && *p != '\n' && n < 6; p++)
        if (*p == '\t') f[n++] = p + 1;
    if (n < 6) return;
    #define FIELD(i, dst) do { const char *e = strpbrk(f[i], "\t\n");                     \
        size_t l = e ? (size_t)(e - f[i]) : strlen(f[i]);                                   \
        if (l >= sizeof(dst)) l = sizeof(dst) - 1;                                          \
        memcpy(dst, f[i], l); dst[l] = '\0'; } while (0)
    FIELD(3, b->title);
    FIELD(4, b->author);
    FIELD(5, b->cover_href);
    #undef FIELD
    b->has_cover = b->cover_href[0] != '\0';
}

static void save_index(void)
{
    vfs_mkdir_p(CACHE_DIR, 0755);
    int fd = open(INDEX_FILE ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    for (int i = 0; i < nbooks; i++) {
        char line[700];
        int l = ksnprintf(line, sizeof(line), "%s\t%lu\t%llu\t%s\t%s\t%s\n", books[i].path,
                          (unsigned long)books[i].size, (unsigned long long)books[i].mtime, books[i].title,
                          books[i].author, books[i].cover_href);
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
        char path[224];
        ksnprintf(path, sizeof(path), "%s/%s", dir, de.name);
        if (de.type == DT_DIR) {
            if (depth < 4) scan(path, depth + 1);
            continue;
        }
        size_t l = strlen(de.name);
        if (l < 6 || strcasecmp(de.name + l - 5, ".epub")) continue;
        struct stat st;
        if (stat(path, &st) < 0) continue;
        if (nbooks == cap) {
            int nc = cap ? cap * 2 : 64;
            struct book *nb = realloc(books, (size_t)nc * sizeof(*nb));
            if (!nb) break;
            books = nb;
            cap = nc;
        }
        struct book *b = &books[nbooks];
        memset(b, 0, sizeof(*b));
        copy(b->path, sizeof(b->path), path);
        strcpy(b->format, "epub");
        b->size = (uint32_t)st.st_size;
        b->mtime = (uint64_t)st.st_mtime;
        title_from_filename(b);
        const char *c = cache_lookup(path, b->size, b->mtime);
        if (c) {
            from_cache(b, c);
        } else {
            read_epub(b);
            parsed++;
        }
        nbooks++;
    }
    vfs_closedir(d);
}

static int by_title(const void *a, const void *b)
{
    return strcasecmp(((const struct book *)a)->title, ((const struct book *)b)->title);
}

int books_scan(void)
{
    kmutex_lock(&lock);
    uint64_t t0 = uptime_us();
    vfs_mkdir_p(GX_BOOKS_DIR, 0755);
    index_data = malloc(512 * 1024);
    if (index_data) {
        ssize_t n = vfs_read_file(INDEX_FILE, index_data, 512 * 1024 - 1);
        index_data[n > 0 ? n : 0] = '\0';
    }
    nbooks = 0;
    parsed = 0;
    scan(GX_BOOKS_DIR, 0);
    free(index_data);
    index_data = NULL;
    qsort(books, (size_t)nbooks, sizeof(*books), by_title);
    if (parsed) save_index();
    LOGI("%d books in %s (%d read, %d from cache) in %lu ms", nbooks, GX_BOOKS_DIR, parsed, nbooks - parsed,
         (unsigned long)((uptime_us() - t0) / 1000));
    kmutex_unlock(&lock);
    return nbooks;
}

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
    struct zip *z = zip_open(path, NULL, 0);
    size_t len;
    void *data = z ? zip_read_name(z, b->cover_href, &len) : NULL;
    zip_close(z);
    if (!data) return NULL;
    char err[64];
    struct gfx_image *full = gfx_image_decode(data, len, err, sizeof(err));
    free(data);
    if (!full) {
        LOGW("%s: cover %s: %s", path, b->cover_href, err);
        return NULL;
    }
    img = gfx_image_fit(full, w, h);
    gfx_image_free(full);
    if (img) {
        vfs_mkdir_p(COVER_DIR, 0755);
        if (gfx_image_save_pgm(img, cpath) < 0) LOGD("could not cache %s", cpath);
    }
    return img;
}
