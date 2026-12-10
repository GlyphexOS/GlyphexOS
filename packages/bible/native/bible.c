/*
 * Bible for GlyphexOS - the native part (lib/biblecore.so, require("biblecore")).
 *
 *   downloads    HTTP(S) to a file in a background thread (translations from
 *                eBible.org, study data), with progress
 *   import       eBible's VPL zip ("GEN 1:1 text" lines), USFM zips (keeps
 *                Strong's numbers, added words, words of Jesus), the
 *                openbible.info cross references, Open Scriptures' Strong's
 *                dictionaries -> compact files of our own
 *   reading      a translation is loaded once (a few MB) with an index of
 *                every verse: books, chapters, verses
 *   search       all words / exact phrase / any word, whole words or not,
 *                any range of books; a Strong's number ("H7225") finds every
 *                word translated from it
 *   study        cross references by votes, Strong's entries
 *
 * Text format of an imported translation (<id>.txt): one verse per line,
 * "GEN 1:1 text". In the text: [added words], ¶ paragraph, word{H7225}
 * Strong's numbers, \x03...\x04 words of Jesus.
 *
 * Uses the connection code of the Downloads engine (dl_sys.c) for HTTPS.
 */
#define _GNU_SOURCE 1          /* memmem, strcasestr */
#include "dl.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "lua.h"
#include "lauxlib.h"
#include <glyphex/native.h>
#include <glyphex/zip.h>

#define SETS(k, v) (lua_pushstring(L, (v)), lua_setfield(L, -2, (k)))
#define SETI(k, v) (lua_pushinteger(L, (lua_Integer)(v)), lua_setfield(L, -2, (k)))
#define SETB(k, v) (lua_pushboolean(L, (v)), lua_setfield(L, -2, (k)))

/* ------------------------------------------------------------ books */

struct book { const char *code, *osis, *name; char t; };        /* t: O, N, D */
static const struct book BOOKS[] = {
    { "GEN", "Gen", "Genesis", 'O' }, { "EXO", "Exod", "Exodus", 'O' }, { "LEV", "Lev", "Leviticus", 'O' },
    { "NUM", "Num", "Numbers", 'O' }, { "DEU", "Deut", "Deuteronomy", 'O' }, { "JOS", "Josh", "Joshua", 'O' },
    { "JDG", "Judg", "Judges", 'O' }, { "RUT", "Ruth", "Ruth", 'O' }, { "1SA", "1Sam", "1 Samuel", 'O' },
    { "2SA", "2Sam", "2 Samuel", 'O' }, { "1KI", "1Kgs", "1 Kings", 'O' }, { "2KI", "2Kgs", "2 Kings", 'O' },
    { "1CH", "1Chr", "1 Chronicles", 'O' }, { "2CH", "2Chr", "2 Chronicles", 'O' }, { "EZR", "Ezra", "Ezra", 'O' },
    { "NEH", "Neh", "Nehemiah", 'O' }, { "EST", "Esth", "Esther", 'O' }, { "JOB", "Job", "Job", 'O' },
    { "PSA", "Ps", "Psalms", 'O' }, { "PRO", "Prov", "Proverbs", 'O' }, { "ECC", "Eccl", "Ecclesiastes", 'O' },
    { "SNG", "Song", "Song of Songs", 'O' }, { "ISA", "Isa", "Isaiah", 'O' }, { "JER", "Jer", "Jeremiah", 'O' },
    { "LAM", "Lam", "Lamentations", 'O' }, { "EZK", "Ezek", "Ezekiel", 'O' }, { "DAN", "Dan", "Daniel", 'O' },
    { "HOS", "Hos", "Hosea", 'O' }, { "JOL", "Joel", "Joel", 'O' }, { "AMO", "Amos", "Amos", 'O' },
    { "OBA", "Obad", "Obadiah", 'O' }, { "JON", "Jonah", "Jonah", 'O' }, { "MIC", "Mic", "Micah", 'O' },
    { "NAM", "Nah", "Nahum", 'O' }, { "HAB", "Hab", "Habakkuk", 'O' }, { "ZEP", "Zeph", "Zephaniah", 'O' },
    { "HAG", "Hag", "Haggai", 'O' }, { "ZEC", "Zech", "Zechariah", 'O' }, { "MAL", "Mal", "Malachi", 'O' },
    { "TOB", "Tob", "Tobit", 'D' }, { "JDT", "Jdt", "Judith", 'D' }, { "ESG", "AddEsth", "Esther (Greek)", 'D' },
    { "WIS", "Wis", "Wisdom", 'D' }, { "SIR", "Sir", "Sirach", 'D' }, { "BAR", "Bar", "Baruch", 'D' },
    { "LJE", "EpJer", "Letter of Jeremiah", 'D' }, { "S3Y", "PrAzar", "Prayer of Azariah", 'D' },
    { "SUS", "Sus", "Susanna", 'D' }, { "BEL", "Bel", "Bel and the Dragon", 'D' }, { "1MA", "1Macc", "1 Maccabees", 'D' },
    { "2MA", "2Macc", "2 Maccabees", 'D' }, { "3MA", "3Macc", "3 Maccabees", 'D' }, { "4MA", "4Macc", "4 Maccabees", 'D' },
    { "1ES", "1Esd", "1 Esdras", 'D' }, { "2ES", "2Esd", "2 Esdras", 'D' }, { "MAN", "PrMan", "Prayer of Manasseh", 'D' },
    { "PS2", "AddPs", "Psalm 151", 'D' }, { "DAG", "DanGr", "Daniel (Greek)", 'D' }, { "ODA", "Odes", "Odes", 'D' },
    { "MAT", "Matt", "Matthew", 'N' }, { "MRK", "Mark", "Mark", 'N' }, { "LUK", "Luke", "Luke", 'N' },
    { "JHN", "John", "John", 'N' }, { "ACT", "Acts", "Acts", 'N' }, { "ROM", "Rom", "Romans", 'N' },
    { "1CO", "1Cor", "1 Corinthians", 'N' }, { "2CO", "2Cor", "2 Corinthians", 'N' }, { "GAL", "Gal", "Galatians", 'N' },
    { "EPH", "Eph", "Ephesians", 'N' }, { "PHP", "Phil", "Philippians", 'N' }, { "COL", "Col", "Colossians", 'N' },
    { "1TH", "1Thess", "1 Thessalonians", 'N' }, { "2TH", "2Thess", "2 Thessalonians", 'N' },
    { "1TI", "1Tim", "1 Timothy", 'N' }, { "2TI", "2Tim", "2 Timothy", 'N' }, { "TIT", "Titus", "Titus", 'N' },
    { "PHM", "Phlm", "Philemon", 'N' }, { "HEB", "Heb", "Hebrews", 'N' }, { "JAS", "Jas", "James", 'N' },
    { "1PE", "1Pet", "1 Peter", 'N' }, { "2PE", "2Pet", "2 Peter", 'N' }, { "1JN", "1John", "1 John", 'N' },
    { "2JN", "2John", "2 John", 'N' }, { "3JN", "3John", "3 John", 'N' }, { "JUD", "Jude", "Jude", 'N' },
    { "REV", "Rev", "Revelation", 'N' },
};
#define NBOOKS ((int)(sizeof(BOOKS) / sizeof(BOOKS[0])))

/* eBible's VPL (BibleWorks) codes that differ from USFM */
static const char *const ALIAS[][2] = {
    { "SOL", "SNG" }, { "EZE", "EZK" }, { "JOE", "JOL" }, { "NAH", "NAM" }, { "MAR", "MRK" }, { "JOH", "JHN" },
    { "PHI", "PHP" }, { "JAM", "JAS" }, { "1JO", "1JN" }, { "2JO", "2JN" }, { "3JO", "3JN" }, { "PRA", "S3Y" },
    { "PRM", "MAN" }, { "4ES", "2ES" }, { "EPJ", "LJE" }, { "ODE", "ODA" }, { "PSS", "PS2" }, { "ESTG", "ESG" },
    { "SIRP", "SIR" }, { "DNG", "DAG" }, { "JUDI", "JDT" },
};

static int book_index(const char *code)
{
    for (size_t a = 0; a < sizeof(ALIAS) / sizeof(ALIAS[0]); a++) if (!strcmp(code, ALIAS[a][0])) { code = ALIAS[a][1]; break; }
    for (int i = 0; i < NBOOKS; i++) if (!strcmp(BOOKS[i].code, code)) return i;
    return -1;
}

static int book_by_osis(const char *o, size_t n)
{
    for (int i = 0; i < NBOOKS; i++) if (strlen(BOOKS[i].osis) == n && !strncmp(BOOKS[i].osis, o, n)) return i;
    return -1;
}

/* ------------------------------------------------------------ translations in memory */

struct verse { uint8_t book, pad; uint16_t ch, v, len; uint32_t off; };

struct bible {
    char id[64];
    char *text;            /* the whole file */
    size_t tlen;
    struct verse *vs;
    int nv;
    int first[NBOOKS], last[NBOOKS];      /* verse index range of each book (-1 none) */
    uint16_t chapters[NBOOKS];
    bool strongs;
    struct bible *next;
};

static struct bible *loaded;
static char data_dir[256] = "/home/reader/.local/share/org.glyphex.bible";

/* "GEN 1:2 text": the book code, chapter and verse of a line, and where the
 * text starts (*k). Not sscanf: newlib's sscanf takes strlen() of its whole
 * input on every call, and the input here is the rest of a 7 MB file - one
 * sscanf per verse made opening a Bible take many minutes on the device
 * (0.6.1 "not responding"). Returns false if the line is not a verse. */
static bool verse_ref(const char *line, const char *end, char code[8], int *c, int *v, int *k)
{
    const char *p = line;
    int n = 0;
    while (p < end && *p != ' ' && *p != '\t' && *p != '\n' && n < 7) code[n++] = *p++;
    code[n] = 0;
    if (!n || p >= end || (*p != ' ' && *p != '\t')) return false;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    if (p >= end || !isdigit((unsigned char)*p)) return false;
    int cv = 0;
    while (p < end && isdigit((unsigned char)*p)) cv = cv * 10 + (*p++ - '0');
    if (p >= end || *p != ':') return false;
    p++;
    if (p >= end || !isdigit((unsigned char)*p)) return false;
    int vv = 0;
    while (p < end && isdigit((unsigned char)*p)) vv = vv * 10 + (*p++ - '0');
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    *c = cv; *v = vv; *k = (int)(p - line);
    return true;
}

static struct bible *bible_load(const char *id, char *err, size_t errlen)
{
    for (struct bible *b = loaded; b; b = b->next) if (!strcmp(b->id, id)) return b;
    char path[400];
    snprintf(path, sizeof(path), "%s/bibles/%s.txt", data_dir, id);
    size_t n;
    char *t = dl_read_file(path, &n, 64 << 20);
    if (!t) { snprintf(err, errlen, "%s is not installed", id); return NULL; }
    struct bible *b = calloc(1, sizeof(*b));
    if (!b) { free(t); snprintf(err, errlen, "out of memory"); return NULL; }
    snprintf(b->id, sizeof(b->id), "%s", id);
    b->text = t;
    b->tlen = n;
    int cap = 0;
    for (size_t i = 0; i < n; i++) if (t[i] == '\n') cap++;
    b->vs = malloc(sizeof(struct verse) * (size_t)(cap + 1));
    if (!b->vs) { free(t); free(b); snprintf(err, errlen, "out of memory"); return NULL; }
    for (int i = 0; i < NBOOKS; i++) b->first[i] = b->last[i] = -1;
    for (char *line = t, *nl; line < t + n; line = nl + 1) {
        nl = memchr(line, '\n', (size_t)(t + n - line));
        if (!nl) nl = t + n;
        char code[8];
        int c, v, k = 0;
        if (!verse_ref(line, nl, code, &c, &v, &k)) continue;
        int bi = book_index(code);
        if (bi < 0 || c <= 0 || v < 0) continue;
        struct verse *x = &b->vs[b->nv];
        x->book = (uint8_t)bi;
        x->ch = (uint16_t)c;
        x->v = (uint16_t)v;
        x->off = (uint32_t)(line + k - t);
        x->len = (uint16_t)((nl - (line + k)) > 65535 ? 65535 : (nl - (line + k)));
        if (b->first[bi] < 0) b->first[bi] = b->nv;
        b->last[bi] = b->nv;
        if (c > b->chapters[bi]) b->chapters[bi] = (uint16_t)c;
        b->nv++;
    }
    b->strongs = strstr(t, "{H") || strstr(t, "{G");
    b->next = loaded;
    loaded = b;
    return b;
}

static void bible_unload(const char *id)
{
    for (struct bible **pp = &loaded; *pp; pp = &(*pp)->next)
        if (!strcmp((*pp)->id, id)) {
            struct bible *b = *pp;
            *pp = b->next;
            free(b->text); free(b->vs); free(b);
            return;
        }
}

/* ------------------------------------------------------------ Lua: reading */

#define BIBLE_MT "biblecore.bible"

static struct bible *check(lua_State *L)
{
    const char *id = (const char *)luaL_checkudata(L, 1, BIBLE_MT);
    char err[160];
    struct bible *b = bible_load(id, err, sizeof(err));
    if (!b) luaL_error(L, "%s", err);
    return b;
}

static int l_open(lua_State *L)
{
    const char *id = luaL_checkstring(L, 1);
    char err[160];
    struct bible *b = bible_load(id, err, sizeof(err));
    if (!b) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    char *u = lua_newuserdatauv(L, 64, 0);       /* the id: the text may be reloaded behind it */
    snprintf(u, 64, "%s", b->id);
    luaL_setmetatable(L, BIBLE_MT);
    return 1;
}

static int l_close(lua_State *L) { bible_unload(luaL_checkstring(L, 1)); return 0; }

/* b:books() -> { {code, name, testament, chapters}, ... } in canonical order */
static int b_books(lua_State *L)
{
    struct bible *b = check(L);
    lua_newtable(L);
    int k = 0;
    for (int i = 0; i < NBOOKS; i++) {
        if (b->first[i] < 0) continue;
        lua_createtable(L, 0, 4);
        SETS("code", BOOKS[i].code);
        SETS("name", BOOKS[i].name);
        char t[2] = { BOOKS[i].t, 0 };
        SETS("testament", t);
        SETI("chapters", b->chapters[i]);
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

static void push_verse(lua_State *L, struct bible *b, int i)
{
    struct verse *x = &b->vs[i];
    lua_createtable(L, 0, 4);
    SETS("book", BOOKS[x->book].code);
    SETI("ch", x->ch);
    SETI("v", x->v);
    lua_pushlstring(L, b->text + x->off, x->len);
    lua_setfield(L, -2, "text");
}

/* b:chapter(code, ch) -> { {v, text}, ... } */
static int b_chapter(lua_State *L)
{
    struct bible *b = check(L);
    int bi = book_index(luaL_checkstring(L, 2));
    int ch = (int)luaL_checkinteger(L, 3);
    lua_newtable(L);
    if (bi < 0 || b->first[bi] < 0) return 1;
    int k = 0;
    for (int i = b->first[bi]; i <= b->last[bi]; i++) {
        if (b->vs[i].book != bi || b->vs[i].ch != ch) continue;
        lua_createtable(L, 0, 2);
        SETI("v", b->vs[i].v);
        lua_pushlstring(L, b->text + b->vs[i].off, b->vs[i].len);
        lua_setfield(L, -2, "text");
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

/* b:verses(code, ch, v1, v2) -> text of a range (joined), or nil */
static int b_verses(lua_State *L)
{
    struct bible *b = check(L);
    int bi = book_index(luaL_checkstring(L, 2));
    int ch = (int)luaL_checkinteger(L, 3);
    int v1 = (int)luaL_checkinteger(L, 4);
    int v2 = (int)luaL_optinteger(L, 5, v1);
    if (bi < 0 || b->first[bi] < 0) return 0;
    luaL_Buffer buf;
    luaL_buffinit(L, &buf);
    int found = 0;
    for (int i = b->first[bi]; i <= b->last[bi]; i++) {
        struct verse *x = &b->vs[i];
        if (x->ch != ch || x->v < v1 || x->v > v2) continue;
        if (found++) luaL_addchar(&buf, ' ');
        luaL_addlstring(&buf, b->text + x->off, x->len);
    }
    if (!found) return 0;
    luaL_pushresult(&buf);
    return 1;
}

static int b_info(lua_State *L)
{
    struct bible *b = check(L);
    lua_createtable(L, 0, 4);
    SETS("id", b->id);
    SETI("verses", b->nv);
    SETB("strongs", b->strongs);
    int books = 0;
    for (int i = 0; i < NBOOKS; i++) if (b->first[i] >= 0) books++;
    SETI("books", books);
    return 1;
}

/* ------------------------------------------------------------ search */

/* the plain words of a verse, lower case, without markup ({H123}, [ ], ¶, \x03 \x04) */
static size_t plain(const char *s, size_t n, char *out, size_t on, bool keep_case, bool keep_strongs)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < on; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '{' && !keep_strongs) { while (i < n && s[i] != '}') i++; continue; }
        if (c == '[' || c == ']' || c == 3 || c == 4) continue;
        if (c == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] == 0xB6) { i++; continue; }      /* ¶ */
        out[k++] = keep_case ? (char)c : (char)tolower(c);
    }
    out[k] = 0;
    return k;
}

static bool word_char(unsigned char c) { return isalnum(c) || c >= 0x80 || c == '\''; }

static const char *find_word(const char *hay, const char *needle, bool whole)
{
    size_t nl = strlen(needle);
    for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle)) {
        if (!whole) return p;
        bool l = p == hay || !word_char((unsigned char)p[-1]);
        bool r = !word_char((unsigned char)p[nl]);
        if (l && r) return p;
    }
    return NULL;
}

/* b:search(query, {mode="all"|"phrase"|"any", whole=true, case=false, books={code=true,...}, max=500})
   -> results { {book, ch, v, text}, ... }, total, per_book { code = n } */
static int b_search(lua_State *L)
{
    struct bible *b = check(L);
    const char *q = luaL_checkstring(L, 2);
    const char *mode = "all";
    bool whole = true, keep_case = false;
    int max = 500;
    bool book_filter = false, want_book[NBOOKS];
    memset(want_book, 0, sizeof(want_book));
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "mode"); if (lua_isstring(L, -1)) mode = lua_tostring(L, -1); lua_pop(L, 1);
        lua_getfield(L, 3, "whole"); if (!lua_isnil(L, -1)) whole = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, 3, "case"); keep_case = lua_toboolean(L, -1); lua_pop(L, 1);
        lua_getfield(L, 3, "max"); if (lua_isnumber(L, -1)) max = (int)lua_tointeger(L, -1); lua_pop(L, 1);
        lua_getfield(L, 3, "books");
        if (lua_istable(L, -1)) {
            book_filter = true;
            for (int i = 0; i < NBOOKS; i++) {
                lua_getfield(L, -1, BOOKS[i].code);
                want_book[i] = lua_toboolean(L, -1);
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    /* Strong's numbers: "H7225", "G3056" (with or without zeros) */
    bool strongs = false;
    char sq[16];
    if ((q[0] == 'H' || q[0] == 'G' || q[0] == 'h' || q[0] == 'g') && isdigit((unsigned char)q[1])) {
        int num = atoi(q + 1);
        snprintf(sq, sizeof(sq), "%c%d", toupper((unsigned char)q[0]), num);
        strongs = true;
    }
    /* the terms */
    char terms[16][64];
    int nt = 0;
    char qq[256];
    snprintf(qq, sizeof(qq), "%s", q);
    if (!keep_case) for (char *p = qq; *p; p++) *p = (char)tolower((unsigned char)*p);
    bool phrase = !strcmp(mode, "phrase");
    if (!strongs) {
        if (phrase) { snprintf(terms[0], sizeof(terms[0]), "%s", qq); nt = 1; }
        else for (char *w = strtok(qq, " \t,;"); w && nt < 16; w = strtok(NULL, " \t,;")) snprintf(terms[nt++], 64, "%s", w);
        if (nt == 0) { lua_newtable(L); lua_pushinteger(L, 0); lua_newtable(L); return 3; }
    }
    bool any = !strcmp(mode, "any");
    char *buf = malloc(70000);
    if (!buf) return luaL_error(L, "out of memory");
    int per[NBOOKS];
    memset(per, 0, sizeof(per));
    lua_newtable(L);
    int total = 0, shown = 0;
    for (int i = 0; i < b->nv; i++) {
        struct verse *x = &b->vs[i];
        if (book_filter && !want_book[x->book]) continue;
        bool ok;
        if (strongs) {
            /* {H7225} or {H07225,...}: compare numbers */
            ok = false;
            const char *s = b->text + x->off, *e = s + x->len;
            for (const char *p = s; p < e && !ok; p++) {
                if (*p != '{') continue;
                for (const char *t = p + 1; t < e && *t != '}'; ) {
                    if ((*t == 'H' || *t == 'G') && *t == sq[0]) {
                        if (atoi(t + 1) == atoi(sq + 1)) { ok = true; break; }
                    }
                    while (t < e && *t != ',' && *t != '}') t++;
                    if (t < e && *t == ',') t++;
                }
            }
        } else {
            plain(b->text + x->off, x->len, buf, 70000, keep_case, false);
            ok = !any;
            for (int k = 0; k < nt; k++) {
                bool has = find_word(buf, terms[k], whole) != NULL;
                if (any && has) { ok = true; break; }
                if (!any && !has) { ok = false; break; }
            }
        }
        if (!ok) continue;
        total++;
        per[x->book]++;
        if (shown < max) { push_verse(L, b, i); lua_rawseti(L, -2, ++shown); }
    }
    free(buf);
    lua_pushinteger(L, total);
    lua_newtable(L);
    for (int i = 0; i < NBOOKS; i++) if (per[i]) { lua_pushinteger(L, per[i]); lua_setfield(L, -2, BOOKS[i].code); }
    return 3;
}

/* b:words(code [, ch]) -> the most used words of a book or chapter: { {word, n}, ... } (word study) */
static int b_words(lua_State *L)
{
    struct bible *b = check(L);
    int bi = book_index(luaL_checkstring(L, 2));
    int ch = (int)luaL_optinteger(L, 3, 0);
    lua_newtable(L);
    if (bi < 0 || b->first[bi] < 0) return 1;
    /* a small open hash of words */
    enum { HN = 8192 };
    struct { char w[32]; int n; } *h = calloc(HN, sizeof(*h));
    char *buf = malloc(70000);
    if (!h || !buf) { free(h); free(buf); return 1; }
    static const char *stop = " the and of to in that he i his a for unto is it was they be with not him them shall all which my thou me her their have from but as by thee this ye are will were when on had there so you your we our us thy out who what then an or if no up now at she its into one did these may let do been would has made upon also even more than came come said say any those hath doth should could over yea o nor ";
    for (int i = b->first[bi]; i <= b->last[bi]; i++) {
        if (ch && b->vs[i].ch != ch) continue;
        plain(b->text + b->vs[i].off, b->vs[i].len, buf, 70000, false, false);
        for (char *p = buf; *p; ) {
            while (*p && !word_char((unsigned char)*p)) p++;
            char *s = p;
            while (*p && word_char((unsigned char)*p)) p++;
            size_t n = (size_t)(p - s);
            if (n < 3 || n > 30) continue;
            char w[34];
            w[0] = ' ';
            memcpy(w + 1, s, n);
            w[n + 1] = ' ';
            w[n + 2] = 0;
            if (strstr(stop, w)) continue;
            w[n + 1] = 0;
            uint32_t hv = 2166136261u;
            for (size_t k = 1; k <= n; k++) hv = (hv ^ (uint8_t)w[k]) * 16777619u;
            for (uint32_t k = hv % HN, tries = 0; tries < HN; k = (k + 1) % HN, tries++) {
                if (!h[k].n) { memcpy(h[k].w, w + 1, n + 1); h[k].n = 1; break; }
                if (!strcmp(h[k].w, w + 1)) { h[k].n++; break; }
            }
        }
    }
    /* the top 40 */
    int out = 0;
    for (int r = 0; r < 40; r++) {
        int best = -1;
        for (int k = 0; k < HN; k++) if (h[k].n > 0 && (best < 0 || h[k].n > h[best].n)) best = k;
        if (best < 0) break;
        lua_createtable(L, 0, 2);
        SETS("word", h[best].w);
        SETI("n", h[best].n);
        lua_rawseti(L, -2, ++out);
        h[best].n = -h[best].n;
    }
    free(h);
    free(buf);
    return 1;
}

/* ------------------------------------------------------------ cross references */

struct xref { uint8_t fb, tb, tb2, pad; uint16_t fc, fv, tc, tv, tc2, tv2; int16_t votes; };
static struct xref *xr;
static int nxr;
static volatile bool reload_study;       /* set by an import thread: drop xr / sg on the Lua thread */

static int xr_cmp(const void *a, const void *b)
{
    const struct xref *x = a, *y = b;
    if (x->fb != y->fb) return x->fb - y->fb;
    if (x->fc != y->fc) return x->fc - y->fc;
    if (x->fv != y->fv) return x->fv - y->fv;
    return y->votes - x->votes;
}

/* "Gen.1.1" -> book, ch, v */
static bool parse_osis(const char *s, size_t n, int *b, int *c, int *v)
{
    const char *d1 = memchr(s, '.', n);
    if (!d1) return false;
    *b = book_by_osis(s, (size_t)(d1 - s));
    if (*b < 0) return false;
    *c = atoi(d1 + 1);
    const char *d2 = memchr(d1 + 1, '.', (size_t)(s + n - d1 - 1));
    *v = d2 ? atoi(d2 + 1) : 1;
    return *c > 0;
}

static int xrefs_load(void)
{
    if (xr) return 0;
    char path[400];
    snprintf(path, sizeof(path), "%s/study/xrefs.bin", data_dir);
    size_t n;
    char *d = dl_read_file(path, &n, 32 << 20);
    if (!d) return -1;
    xr = (struct xref *)d;
    nxr = (int)(n / sizeof(struct xref));
    return 0;
}

/* convert openbible.info's cross_references.txt (in a zip) into xrefs.bin */
static int import_xrefs(const char *zip_path, char *err, size_t errlen)
{
    struct zip *z = zip_open(zip_path, err, errlen);
    if (!z) return -1;
    size_t n;
    char *t = zip_read_name(z, "cross_references.txt", &n);
    zip_close(z);
    if (!t) { snprintf(err, errlen, "cross_references.txt is missing"); return -1; }
    int cap = 0;
    for (size_t i = 0; i < n; i++) if (t[i] == '\n') cap++;
    struct xref *a = malloc(sizeof(*a) * (size_t)(cap + 1));
    if (!a) { free(t); snprintf(err, errlen, "out of memory"); return -1; }
    int k = 0;
    for (char *line = t, *nl; line < t + n; line = nl + 1) {
        nl = memchr(line, '\n', (size_t)(t + n - line));
        if (!nl) nl = t + n;
        char *tab1 = memchr(line, '\t', (size_t)(nl - line));
        if (!tab1) continue;
        char *tab2 = memchr(tab1 + 1, '\t', (size_t)(nl - tab1 - 1));
        if (!tab2) continue;
        int fb, fc, fv, tb, tc, tv, tb2, tc2, tv2;
        if (!parse_osis(line, (size_t)(tab1 - line), &fb, &fc, &fv)) continue;
        char *to = tab1 + 1;
        char *dash = memchr(to, '-', (size_t)(tab2 - to));
        if (!parse_osis(to, (size_t)((dash ? dash : tab2) - to), &tb, &tc, &tv)) continue;
        if (dash && parse_osis(dash + 1, (size_t)(tab2 - dash - 1), &tb2, &tc2, &tv2)) {} else { tb2 = tb; tc2 = tc; tv2 = tv; }
        int votes = atoi(tab2 + 1);
        a[k++] = (struct xref){ (uint8_t)fb, (uint8_t)tb, (uint8_t)tb2, 0, (uint16_t)fc, (uint16_t)fv, (uint16_t)tc,
                                (uint16_t)tv, (uint16_t)tc2, (uint16_t)tv2, (int16_t)(votes > 32767 ? 32767 : votes < -32767 ? -32767 : votes) };
    }
    free(t);
    qsort(a, (size_t)k, sizeof(*a), xr_cmp);
    char dir[400], path[420];
    snprintf(dir, sizeof(dir), "%s/study", data_dir);
    dl_mkdirs(dir);
    snprintf(path, sizeof(path), "%s/xrefs.bin", dir);
    int r = dl_write_file(path, a, sizeof(*a) * (size_t)k);
    free(a);
    reload_study = true;                 /* the Lua thread drops the old table (l_status) */
    if (r < 0) { snprintf(err, errlen, "cannot write the cross references"); return -1; }
    return k;
}

/* xrefs(code, ch, v [, min_votes]) -> { {book, ch, v, book2, ch2, v2, votes}, ... } best first */
static int l_xrefs(lua_State *L)
{
    int bi = book_index(luaL_checkstring(L, 1));
    int ch = (int)luaL_checkinteger(L, 2), v = (int)luaL_checkinteger(L, 3);
    int minv = (int)luaL_optinteger(L, 4, -1000);
    if (xrefs_load() < 0) { lua_pushnil(L); lua_pushstring(L, "not installed"); return 2; }
    lua_newtable(L);
    if (bi < 0) return 1;
    struct xref key = { (uint8_t)bi, 0, 0, 0, (uint16_t)ch, (uint16_t)v, 0, 0, 0, 0, 32767 };
    int lo = 0, hi = nxr;
    while (lo < hi) { int mid = (lo + hi) / 2; if (xr_cmp(&xr[mid], &key) < 0) lo = mid + 1; else hi = mid; }
    int k = 0;
    for (int i = lo; i < nxr && xr[i].fb == bi && xr[i].fc == ch && xr[i].fv == v; i++) {
        if (xr[i].votes < minv) continue;
        lua_createtable(L, 0, 7);
        SETS("book", BOOKS[xr[i].tb].code);
        SETI("ch", xr[i].tc);
        SETI("v", xr[i].tv);
        SETS("book2", BOOKS[xr[i].tb2].code);
        SETI("ch2", xr[i].tc2);
        SETI("v2", xr[i].tv2);
        SETI("votes", xr[i].votes);
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

/* ------------------------------------------------------------ Strong's */

struct strong { char key[8]; uint32_t off; uint32_t len; };
static char *sg_text;
static struct strong *sg;
static int nsg;

static int sg_cmp(const void *a, const void *b) { return strcmp(((const struct strong *)a)->key, ((const struct strong *)b)->key); }

/* a JSON string value at p (after the opening quote) -> appended to out, returns the end */
static const char *json_str(const char *p, const char *end, struct dlbuf *out)
{
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
            p++;
            if (*p == 'n') dlb_add(out, " ", 1);
            else if (*p == 'u' && p + 4 < end) {
                unsigned cp = (unsigned)strtoul((char[5]){ p[1], p[2], p[3], p[4], 0 }, NULL, 16);
                char u[4];
                int k = 0;
                if (cp < 0x80) u[k++] = (char)cp;
                else if (cp < 0x800) { u[k++] = (char)(0xC0 | cp >> 6); u[k++] = (char)(0x80 | (cp & 63)); }
                else { u[k++] = (char)(0xE0 | cp >> 12); u[k++] = (char)(0x80 | ((cp >> 6) & 63)); u[k++] = (char)(0x80 | (cp & 63)); }
                dlb_add(out, u, (size_t)k);
                p += 4;
            } else dlb_add(out, p, 1);
            p++;
            continue;
        }
        if (*p == '\t' || *p == '\n') dlb_add(out, " ", 1); else dlb_add(out, p, 1);
        p++;
    }
    return p < end ? p + 1 : p;
}

/* strongs-*-dictionary.js -> lines "H7225\tlemma\txlit\tpron\tderivation\tstrongs_def\tkjv_def" */
static int import_strongs_js(const char *js, size_t n, struct dlbuf *out)
{
    const char *p = memchr(js, '{', n), *end = js + n;
    int count = 0;
    if (!p) return 0;
    p++;
    static const char *fields[] = { "lemma", "xlit", "pron", "derivation", "strongs_def", "kjv_def" };
    while (p < end) {
        while (p < end && *p != '"' && *p != '}') p++;
        if (p >= end || *p == '}') break;
        struct dlbuf key = { 0 };
        p = json_str(p + 1, end, &key);
        while (p < end && *p != '{') p++;
        if (p >= end) { dlb_free(&key); break; }
        p++;
        struct dlbuf val[6] = { { 0 } };
        while (p < end && *p != '}') {
            if (*p != '"') { p++; continue; }
            struct dlbuf f = { 0 }, v = { 0 };
            p = json_str(p + 1, end, &f);
            while (p < end && *p != '"') p++;
            p = json_str(p + 1, end, &v);
            const char *fname = f.p ? (const char *)f.p : "";
            if (!strcmp(fname, "translit")) fname = "xlit";
            for (int i = 0; i < 6; i++) if (!strcmp(fname, fields[i])) { val[i] = v; v.p = NULL; break; }
            dlb_free(&f); dlb_free(&v);
        }
        if (p < end) p++;
        if (key.p && (key.p[0] == 'H' || key.p[0] == 'G')) {
            char k[12];
            snprintf(k, sizeof(k), "%c%d", key.p[0], atoi((char *)key.p + 1));
            dlb_str(out, k);
            for (int i = 0; i < 6; i++) { dlb_str(out, "\t"); if (val[i].p) dlb_add(out, val[i].p, val[i].len); }
            dlb_str(out, "\n");
            count++;
        }
        for (int i = 0; i < 6; i++) dlb_free(&val[i]);
        dlb_free(&key);
    }
    return count;
}

static int strongs_load(void)
{
    if (sg) return 0;
    char path[400];
    snprintf(path, sizeof(path), "%s/study/strongs.tsv", data_dir);
    size_t n;
    char *t = dl_read_file(path, &n, 32 << 20);
    if (!t) return -1;
    int cap = 0;
    for (size_t i = 0; i < n; i++) if (t[i] == '\n') cap++;
    sg = malloc(sizeof(*sg) * (size_t)(cap + 1));
    if (!sg) { free(t); return -1; }
    for (char *line = t, *nl; line < t + n; line = nl + 1) {
        nl = memchr(line, '\n', (size_t)(t + n - line));
        if (!nl) nl = t + n;
        char *tab = memchr(line, '\t', (size_t)(nl - line));
        if (!tab || tab - line >= 8) continue;
        struct strong *s = &sg[nsg++];
        memcpy(s->key, line, (size_t)(tab - line));
        s->key[tab - line] = 0;
        s->off = (uint32_t)(tab + 1 - t);
        s->len = (uint32_t)(nl - tab - 1);
    }
    sg_text = t;
    qsort(sg, (size_t)nsg, sizeof(*sg), sg_cmp);
    return 0;
}

/* strongs("H7225") -> {key, lemma, xlit, pron, derivation, def, kjv} or nil */
static int l_strongs(lua_State *L)
{
    const char *q = luaL_checkstring(L, 1);
    if (strongs_load() < 0) { lua_pushnil(L); lua_pushstring(L, "not installed"); return 2; }
    struct strong key;
    snprintf(key.key, sizeof(key.key), "%c%d", toupper((unsigned char)q[0]), atoi(q + 1));
    struct strong *s = bsearch(&key, sg, (size_t)nsg, sizeof(*sg), sg_cmp);
    if (!s) return 0;
    static const char *names[] = { "lemma", "xlit", "pron", "derivation", "def", "kjv" };
    lua_createtable(L, 0, 7);
    SETS("key", s->key);
    const char *p = sg_text + s->off, *e = p + s->len;
    for (int i = 0; i < 6 && p <= e; i++) {
        const char *tab = memchr(p, '\t', (size_t)(e - p));
        const char *fe = tab ? tab : e;
        const char *a = p;
        while (a < fe && *a == ' ') a++;
        lua_pushlstring(L, a, (size_t)(fe - a));
        lua_setfield(L, -2, names[i]);
        p = fe + 1;
    }
    return 1;
}

/* ------------------------------------------------------------ importing translations */

static void mkdir_of(const char *path)
{
    char d[400];
    snprintf(d, sizeof(d), "%s", path);
    char *sl = strrchr(d, '/');
    if (sl) { *sl = 0; dl_mkdirs(d); }
}

/* VPL: "GEN 1:1 text" lines (eBible) -> our file, book codes normalised */
static int import_vpl(const char *zip_path, const char *out_path, char *err, size_t errlen)
{
    struct zip *z = zip_open(zip_path, err, errlen);
    if (!z) return -1;
    int idx = -1;
    for (int i = 0; i < zip_count(z); i++) {
        const char *nm = zip_name(z, i);
        size_t l = strlen(nm);
        if (l > 8 && !strcmp(nm + l - 8, "_vpl.txt")) { idx = i; break; }
    }
    if (idx < 0) { zip_close(z); snprintf(err, errlen, "no verse text in the download"); return -1; }
    size_t n;
    char *t = zip_read(z, idx, &n);
    zip_close(z);
    if (!t) { snprintf(err, errlen, "cannot unpack the download"); return -1; }
    struct dlbuf out = { 0 };
    int verses = 0;
    for (char *line = t, *nl; line < t + n; line = nl + 1) {
        nl = memchr(line, '\n', (size_t)(t + n - line));
        if (!nl) nl = t + n;
        char *e = nl;
        while (e > line && (e[-1] == '\r' || e[-1] == ' ')) e--;
        char code[8];
        int c, v, k = 0;
        if (!verse_ref(line, nl, code, &c, &v, &k)) continue;
        int bi = book_index(code);
        if (bi < 0) continue;
        if (line + k >= e) continue;                         /* empty verse */
        dlb_fmt(&out, "%s %d:%d ", BOOKS[bi].code, c, v);
        dlb_add(&out, line + k, (size_t)(e - line - k));
        dlb_str(&out, "\n");
        verses++;
    }
    free(t);
    if (verses < 10) { dlb_free(&out); snprintf(err, errlen, "the download has no verses"); return -1; }
    mkdir_of(out_path);
    int r = dl_write_file(out_path, out.p, out.len);
    dlb_free(&out);
    if (r < 0) { snprintf(err, errlen, "cannot write to the card (full?)"); return -1; }
    return verses;
}

/* USFM -> our lines; keeps \w word|strong="H123"\w*, \add \add* -> [ ], \wj -> \x03 \x04, ¶ at \p */
static void usfm_book(const char *s, size_t n, struct dlbuf *out, int *verses)
{
    int bi = -1, ch = 0, v = -1;
    bool para = false;
    struct dlbuf cur = { 0 };
    int skip = 0;                                       /* inside \f ... \f* or \x ... \x* */
    #define FLUSH() do { if (bi >= 0 && v >= 0 && cur.len) { \
            while (cur.len && cur.p[cur.len - 1] == ' ') cur.len--; \
            if (cur.len) { dlb_fmt(out, "%s %d:%d ", BOOKS[bi].code, ch, v); dlb_add(out, cur.p, cur.len); dlb_str(out, "\n"); (*verses)++; } } \
            cur.len = 0; } while (0)
    for (size_t i = 0; i < n; ) {
        if (s[i] == '\\') {
            size_t j = i + 1;
            while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '*' || s[j] == '+')) j++;
            char m[16];
            size_t ml = j - i - 1 < 15 ? j - i - 1 : 15;
            memcpy(m, s + i + 1, ml);
            m[ml] = 0;
            /* one space after an opening marker separates it from its text; after a closing one (\add*) it is text */
            if (j < n && s[j] == ' ' && (ml == 0 || m[ml - 1] != '*')) j++;
            const char *mm = m[0] == '+' ? m + 1 : m;
            if (!strcmp(mm, "id")) {
                char code[4] = { 0 };
                memcpy(code, s + j, j + 3 <= n ? 3 : 0);
                bi = book_index(code);
                while (j < n && s[j] != '\n') j++;
            } else if (!strcmp(mm, "c")) {
                FLUSH();
                ch = atoi(s + j);
                v = -1;
                while (j < n && isdigit((unsigned char)s[j])) j++;
            } else if (!strcmp(mm, "v")) {
                FLUSH();
                v = atoi(s + j);
                while (j < n && s[j] != ' ' && s[j] != '\n') j++;
                if (j < n && s[j] == ' ') j++;
                if (para) { dlb_str(&cur, "\xC2\xB6 "); para = false; }
            } else if (!strcmp(mm, "f") || !strcmp(mm, "x") || !strcmp(mm, "fe")) skip++;
            else if (!strcmp(mm, "f*") || !strcmp(mm, "x*") || !strcmp(mm, "fe*")) { if (skip) skip--; }
            else if (skip) {}
            else if (!strcmp(mm, "p") || !strcmp(mm, "m") || !strcmp(mm, "pi") || !strcmp(mm, "pi1")) para = true;
            else if (!strcmp(mm, "add")) dlb_str(&cur, "[");
            else if (!strcmp(mm, "add*")) dlb_str(&cur, "]");
            else if (!strcmp(mm, "wj")) dlb_add(&cur, "\x03", 1);
            else if (!strcmp(mm, "wj*")) dlb_add(&cur, "\x04", 1);
            else if (!strcmp(mm, "w")) {
                /* \w word|strong="H123 H456" x-morph="..."\w* */
                size_t e = j;
                while (e + 2 < n && !(s[e] == '\\' && s[e + 1] == 'w' && (s[e + 2] == '*' || s[e + 2] == ' '))) {
                    if (s[e] == '\\' && s[e + 1] == '+' && s[e + 2] == 'w') break;
                    e++;
                }
                const char *bar = memchr(s + j, '|', e - j);
                const char *wend = bar ? bar : s + e;
                dlb_add(&cur, s + j, (size_t)(wend - (s + j)));
                if (bar) {
                    const char *st = strstr(bar, "strong=\"");
                    if (st && st < s + e) {
                        st += 8;
                        const char *q2 = memchr(st, '"', (size_t)(s + e - st));
                        if (q2) {
                            dlb_str(&cur, "{");
                            bool first = true;
                            for (const char *p = st; p < q2; ) {
                                while (p < q2 && *p == ' ') p++;
                                if (p >= q2) break;
                                char letter = *p;
                                int num = atoi(p + 1);
                                if ((letter == 'H' || letter == 'G') && num > 0) {
                                    dlb_fmt(&cur, "%s%c%d", first ? "" : ",", letter, num);
                                    first = false;
                                }
                                while (p < q2 && *p != ' ') p++;
                            }
                            dlb_str(&cur, "}");
                        }
                    }
                }
                j = e;
                if (j + 2 < n && s[j] == '\\' && s[j + 1] == 'w' && s[j + 2] == '*') j += 3;
            } else if (!strcmp(mm, "s") || !strcmp(mm, "s1") || !strcmp(mm, "s2") || !strcmp(mm, "h") || !strcmp(mm, "toc1") ||
                       !strcmp(mm, "toc2") || !strcmp(mm, "toc3") || !strcmp(mm, "mt") || !strcmp(mm, "mt1") || !strcmp(mm, "mt2") ||
                       !strcmp(mm, "ide") || !strcmp(mm, "rem") || !strcmp(mm, "ms") || !strcmp(mm, "ms1") || !strcmp(mm, "r") ||
                       !strcmp(mm, "cl") || !strcmp(mm, "cp")) {
                while (j < n && s[j] != '\n') j++;          /* headings and metadata: not verse text */
            }
            i = j;
            continue;
        }
        if (skip) { i++; continue; }
        char c = s[i];
        if (c == '\n' || c == '\r') c = ' ';
        if (v >= 0 && !(c == ' ' && cur.len && cur.p[cur.len - 1] == ' ') && !(c == ' ' && cur.len == 0)) dlb_add(&cur, &c, 1);
        i++;
    }
    FLUSH();
    dlb_free(&cur);
    #undef FLUSH
}

static int import_usfm(const char *zip_path, const char *out_path, char *err, size_t errlen)
{
    struct zip *z = zip_open(zip_path, err, errlen);
    if (!z) return -1;
    /* books in canonical order */
    int order[256], no = 0;
    for (int i = 0; i < zip_count(z) && no < 256; i++) {
        const char *nm = zip_name(z, i);
        size_t l = strlen(nm);
        if (l > 5 && !strcasecmp(nm + l - 5, ".usfm")) order[no++] = i;
    }
    struct dlbuf out = { 0 };
    int verses = 0;
    for (int b = 0; b < NBOOKS; b++)
        for (int k = 0; k < no; k++) {
            const char *nm = zip_name(z, order[k]);
            /* "43-JHNeng-kjv2006.usfm": the code follows the number */
            const char *d = strchr(nm, '-');
            if (!d || strncmp(d + 1, BOOKS[b].code, 3)) continue;
            size_t n;
            char *t = zip_read(z, order[k], &n);
            if (t) { usfm_book(t, n, &out, &verses); free(t); }
        }
    zip_close(z);
    if (verses < 10) { dlb_free(&out); snprintf(err, errlen, "no verses found in the USFM files"); return -1; }
    mkdir_of(out_path);                  /* the caller forgets the old text (C.forget) */
    int r = dl_write_file(out_path, out.p, out.len);
    dlb_free(&out);
    if (r < 0) { snprintf(err, errlen, "cannot write to the card (full?)"); return -1; }
    return verses;
}

/* ------------------------------------------------------------ downloads */

struct job {
    int id;
    char url[600], path[400];
    volatile int state;          /* 0 running, 1 done, 2 failed */
    volatile int64_t done, size;
    char err[160];
    struct job *next;
};
static struct job *jobs;
static int next_job = 1;

static void drop_study_tables(void);

static int get_to_file(struct job *j)
{
    char url[1200];
    snprintf(url, sizeof(url), "%s", j->url);
    for (int hop = 0; hop < 8; hop++) {
        char host[256];
        int port;
        bool tls;
        const char *path;
        const char *p = strstr(url, "://");
        if (!p) { snprintf(j->err, sizeof(j->err), "bad link"); return -1; }
        tls = !strncasecmp(url, "https", 5);
        port = tls ? 443 : 80;
        p += 3;
        size_t hl = strcspn(p, ":/?");
        if (!hl || hl >= sizeof(host)) { snprintf(j->err, sizeof(j->err), "bad link"); return -1; }
        memcpy(host, p, hl);
        host[hl] = 0;
        if (p[hl] == ':') port = atoi(p + hl + 1);
        path = p + strcspn(p, "/");
        if (!*path) path = "/";
        struct dl_conn *c = dl_conn_open(host, port, tls, 30000, j->err, sizeof(j->err));
        if (!c) return -1;
        struct dlbuf rq = { 0 };
        dlb_fmt(&rq, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: GlyphexOS-Bible/1.0\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n", path, host);
        if (dl_conn_write(c, rq.p, rq.len) < 0) { dlb_free(&rq); dl_conn_close(c); snprintf(j->err, sizeof(j->err), "connection lost"); return -1; }
        dlb_free(&rq);
        /* the head */
        char *buf = malloc(32768);
        if (!buf) { dl_conn_close(c); return -1; }
        size_t have = 0;
        char *body = NULL;
        while (have < 32767) {
            int r = dl_conn_read(c, buf + have, 32767 - have);
            if (r <= 0) break;
            have += (size_t)r;
            buf[have] = 0;
            if ((body = strstr(buf, "\r\n\r\n"))) { body += 4; break; }
        }
        if (!body) { free(buf); dl_conn_close(c); snprintf(j->err, sizeof(j->err), "no answer from %s", host); return -1; }
        int status = atoi(strchr(buf, ' ') ? strchr(buf, ' ') + 1 : "0");
        int64_t len = -1;
        bool chunked = false;
        char loc[1000] = "";
        for (char *h = strstr(buf, "\r\n"); h && h < body; h = strstr(h + 2, "\r\n")) {
            char *ln = h + 2;
            if (!strncasecmp(ln, "content-length:", 15)) len = strtoll(ln + 15, NULL, 10);
            else if (!strncasecmp(ln, "transfer-encoding:", 18) && strcasestr(ln, "chunked") && strcasestr(ln, "chunked") < strstr(ln, "\r\n")) chunked = true;
            else if (!strncasecmp(ln, "location:", 9)) {
                char *v = ln + 9;
                while (*v == ' ') v++;
                size_t ll = strcspn(v, "\r\n");
                snprintf(loc, sizeof(loc), "%.*s", (int)(ll < sizeof(loc) - 1 ? ll : sizeof(loc) - 1), v);
            }
        }
        if (status >= 300 && status < 400 && loc[0]) {
            free(buf);
            dl_conn_close(c);
            if (loc[0] == '/') { char base[400]; snprintf(base, sizeof(base), "%s://%s", tls ? "https" : "http", host); snprintf(url, sizeof(url), "%s%s", base, loc); }
            else snprintf(url, sizeof(url), "%s", loc);
            continue;
        }
        if (status != 200) { free(buf); dl_conn_close(c); snprintf(j->err, sizeof(j->err), "the server answered %d", status); return -1; }
        j->size = len;
        char tmp[420];
        snprintf(tmp, sizeof(tmp), "%s.part", j->path);
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) { free(buf); dl_conn_close(c); snprintf(j->err, sizeof(j->err), "cannot write to the card"); return -1; }
        /* the body (chunked bodies are rare for files; handled simply) */
        size_t pend = have - (size_t)(body - buf);
        memmove(buf, body, pend);
        int64_t got = 0, chunk = -1;
        int ok = 0;
        for (;;) {
            if (chunked) {
                while (chunk <= 0) {
                    char *crlf;
                    while (!(crlf = memmem(buf, pend, "\r\n", 2)) || (chunk == 0 && crlf == buf && pend < 2)) {
                        int r = dl_conn_read(c, buf + pend, 32767 - pend);
                        if (r <= 0) { ok = -1; break; }
                        pend += (size_t)r;
                    }
                    if (ok) break;
                    if (crlf == buf) { memmove(buf, buf + 2, pend - 2); pend -= 2; continue; }
                    chunk = strtoll(buf, NULL, 16);
                    size_t used = (size_t)(crlf + 2 - buf);
                    memmove(buf, buf + used, pend - used);
                    pend -= used;
                    if (chunk == 0) break;
                }
                if (ok || chunk == 0) break;
            }
            if (pend == 0) {
                if (len >= 0 && got >= len) break;
                int r = dl_conn_read(c, buf, 32768);
                if (r <= 0) { if (len < 0 && !chunked) break; ok = -1; break; }
                pend = (size_t)r;
            }
            size_t take = pend;
            if (chunked && (int64_t)take > chunk) take = (size_t)chunk;
            if (len >= 0 && (int64_t)take > len - got) take = (size_t)(len - got);
            if (write(fd, buf, take) != (ssize_t)take) { ok = -2; break; }
            got += (int64_t)take;
            if (chunked) chunk -= (int64_t)take;
            memmove(buf, buf + take, pend - take);
            pend -= take;
            j->done = got;
            if (len >= 0 && got >= len) break;
        }
        close(fd);
        free(buf);
        dl_conn_close(c);
        if (ok == -2) { snprintf(j->err, sizeof(j->err), "cannot write to the card (full?)"); unlink(tmp); return -1; }
        if (ok < 0 || (len >= 0 && got < len)) { snprintf(j->err, sizeof(j->err), "the connection was lost"); unlink(tmp); return -1; }
        unlink(j->path);
        if (rename(tmp, j->path) < 0) { snprintf(j->err, sizeof(j->err), "cannot rename the file"); return -1; }
        return 0;
    }
    snprintf(j->err, sizeof(j->err), "too many redirects");
    return -1;
}

static void job_thread(void *arg)
{
    struct job *j = arg;
    int r = get_to_file(j);
    j->state = r == 0 ? 1 : 2;
}

static int l_download(lua_State *L)
{
    const char *url = luaL_checkstring(L, 1), *path = luaL_checkstring(L, 2);
    struct job *j = calloc(1, sizeof(*j));
    if (!j) return 0;
    j->id = next_job++;
    snprintf(j->url, sizeof(j->url), "%s", url);
    snprintf(j->path, sizeof(j->path), "%s", path);
    j->size = -1;
    char dir[400];
    snprintf(dir, sizeof(dir), "%s", path);
    char *sl = strrchr(dir, '/');
    if (sl) { *sl = 0; dl_mkdirs(dir); }
    j->next = jobs;
    jobs = j;
    if (dl_thread(job_thread, "bible-dl", 12288, j) < 0) { j->state = 2; snprintf(j->err, sizeof(j->err), "no thread"); }
    lua_pushinteger(L, j->id);
    return 1;
}

/* status(id) -> state ("running"|"done"|"failed"), done, size, err */
static int l_status(lua_State *L)
{
    int id = (int)luaL_checkinteger(L, 1);
    drop_study_tables();
    for (struct job *j = jobs; j; j = j->next)
        if (j->id == id) {
            lua_pushstring(L, j->state == 0 ? "running" : j->state == 1 ? "done" : "failed");
            lua_pushinteger(L, (lua_Integer)j->done);
            lua_pushinteger(L, (lua_Integer)j->size);
            lua_pushstring(L, j->err);
            return 4;
        }
    return 0;
}

/* The imports: kind = "vpl" | "usfm" | "xrefs" | "strongs". Returns the
 * number of verses / entries, or -1 with err. Runs on a worker thread
 * (import_start), so it must not touch the tables the Lua thread reads:
 * loaded Bibles are forgotten by the caller, study tables via reload_study. */
static int do_import(const char *kind, const char *src, const char *out, char *err, size_t errlen)
{
    int r = -1;
    if (!strcmp(kind, "vpl")) r = import_vpl(src, out, err, errlen);
    else if (!strcmp(kind, "usfm")) r = import_usfm(src, out, err, errlen);
    else if (!strcmp(kind, "xrefs")) r = import_xrefs(src, err, errlen);
    else if (!strcmp(kind, "strongs")) {
        /* src: two .js files separated by '|' */
        char a[400], b2[400];
        const char *bar = strchr(src, '|');
        if (!bar) { snprintf(err, errlen, "two files needed"); return -1; }
        snprintf(a, sizeof(a), "%.*s", (int)(bar - src), src);
        snprintf(b2, sizeof(b2), "%s", bar + 1);
        struct dlbuf o = { 0 };
        r = 0;
        for (int k = 0; k < 2; k++) {
            size_t n;
            char *js = dl_read_file(k ? b2 : a, &n, 16 << 20);
            if (!js) { snprintf(err, errlen, "cannot read %s", k ? b2 : a); r = -1; break; }
            r += import_strongs_js(js, n, &o);
            free(js);
        }
        if (r > 0) {
            char dir[400], path[420];
            snprintf(dir, sizeof(dir), "%s/study", data_dir);
            dl_mkdirs(dir);
            snprintf(path, sizeof(path), "%s/strongs.tsv", dir);
            if (dl_write_file(path, o.p, o.len) < 0) { r = -1; snprintf(err, errlen, "cannot write to the card"); }
            reload_study = true;
        } else if (r == 0) { r = -1; snprintf(err, errlen, "no entries found"); }
        dlb_free(&o);
    } else snprintf(err, errlen, "unknown import '%s'", kind);
    if (r < 0 && !err[0]) snprintf(err, errlen, "import failed");
    return r;
}

static void drop_study_tables(void)
{
    if (!reload_study) return;
    reload_study = false;
    free(xr); xr = NULL; nxr = 0;
    free(sg); free(sg_text); sg = NULL; sg_text = NULL; nsg = 0;
}

/* import(kind, src, out) -> count | nil, err  (blocking: small files only) */
static int l_import(lua_State *L)
{
    char err[160] = "";
    int r = do_import(luaL_checkstring(L, 1), luaL_checkstring(L, 2), luaL_optstring(L, 3, ""), err, sizeof(err));
    drop_study_tables();
    if (r < 0) { lua_pushnil(L); lua_pushstring(L, err); return 2; }
    lua_pushinteger(L, r);
    return 1;
}

/* import_start(kind, src, out) -> job id; then status(id): "running" |
 * "done" (done = count) | "failed" (err). A whole Bible takes many seconds
 * on the device: on the Lua thread it was stopped as "not responding". */
struct import_job { struct job *j; char kind[16], src[820], out[400]; };

static void import_thread(void *arg)
{
    struct import_job *ij = arg;
    char err[160] = "";
    int r = do_import(ij->kind, ij->src, ij->out, err, sizeof(err));
    snprintf(ij->j->err, sizeof(ij->j->err), "%s", err);
    ij->j->done = r;
    ij->j->state = r < 0 ? 2 : 1;
    free(ij);
}

static int l_import_start(lua_State *L)
{
    struct job *j = calloc(1, sizeof(*j));
    struct import_job *ij = calloc(1, sizeof(*ij));
    if (!j || !ij) { free(j); free(ij); return luaL_error(L, "out of memory"); }
    j->id = next_job++;
    j->size = -1;
    ij->j = j;
    snprintf(ij->kind, sizeof(ij->kind), "%s", luaL_checkstring(L, 1));
    snprintf(ij->src, sizeof(ij->src), "%s", luaL_checkstring(L, 2));
    snprintf(ij->out, sizeof(ij->out), "%s", luaL_optstring(L, 3, ""));
    j->next = jobs;
    jobs = j;
    if (dl_thread(import_thread, "bible-import", 24576, ij) < 0) {
        j->state = 2; snprintf(j->err, sizeof(j->err), "no thread"); free(ij);
    }
    lua_pushinteger(L, j->id);
    return 1;
}

static int l_book_names(lua_State *L)
{
    lua_newtable(L);
    for (int i = 0; i < NBOOKS; i++) {
        lua_createtable(L, 0, 3);
        SETS("code", BOOKS[i].code);
        SETS("name", BOOKS[i].name);
        char t[2] = { BOOKS[i].t, 0 };
        SETS("testament", t);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

#ifndef GLYPHEX_SIM
GX_NATIVE_LIBRARY;
#endif

GX_EXPORT int luaopen_biblecore(lua_State *L)
{
    static const luaL_Reg bm[] = {
        { "books", b_books }, { "chapter", b_chapter }, { "verses", b_verses }, { "search", b_search },
        { "words", b_words }, { "info", b_info }, { NULL, NULL } };
    if (luaL_newmetatable(L, BIBLE_MT)) {
        luaL_newlib(L, bm);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
    static const luaL_Reg f[] = {
        { "open", l_open }, { "close", l_close }, { "xrefs", l_xrefs }, { "strongs", l_strongs },
        { "download", l_download }, { "status", l_status }, { "import", l_import }, { "import_start", l_import_start }, { "book_names", l_book_names },
        { NULL, NULL } };
    luaL_newlib(L, f);
    return 1;
}
