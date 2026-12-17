/*
 * Host side of the gray converter test (gray_test.py drives it and checks the
 * results with Pillow and zipfile):
 *   gray_test file SRC DST [max_w max_h quality contrast]
 *   gray_test book SRC DST [max_w max_h quality contrast]
 */
#include <glyphex/grayscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int g_log_errors;

/* gfx.c's neighbours that a converter never reaches */
void fb_blend(int x, int y, uint8_t g, uint8_t a) {}
void fb_poke(int x, int y, uint8_t g) {}
uint8_t fb_peek(int x, int y) { return 255; }
void fb_damage(int x, int y, int w, int h) {}
void fb_fill_rect(int x, int y, int w, int h, uint8_t g) {}
void fb_rect(void) {}
void ttf_ascent(void) {} void ttf_draw(void) {} void ttf_face_load(void) {} void ttf_face_unref(void) {}
void ttf_fit(void) {} void shape_needed(void) {} void gxf_text_ellipsis(void) {} void gxf_text_wrap(void) {}
void ttf_font(void) {} void ttf_has_any(void) {} void ttf_width(void) {}
const void *pfont_table;
void doc_set(char *d, size_t n, const char *s) { snprintf(d, n, "%s", s); }
int doc_natcmp(const char *a, const char *b) { return strcasecmp(a, b); }
bool doc_is_image_name(const char *n)
{
    const char *e = strrchr(n, '.');
    return e && (!strcasecmp(e, ".jpg") || !strcasecmp(e, ".png") || !strcasecmp(e, ".webp"));
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    struct gray_opts o = { 0 };
    if (argc > 5) { o.max_w = atoi(argv[4]); o.max_h = atoi(argv[5]); }
    if (argc > 6) o.quality = atoi(argv[6]);
    if (argc > 7) o.contrast = atoi(argv[7]);
    char err[200] = "";
    if (!strcmp(argv[1], "file")) {
        struct gray_info in;
        char real[320] = "";
        int r = gray_convert_file(argv[2], argv[3], &o, &in, real, sizeof(real), err, sizeof(err));
        printf("%d %d %d %s %s\n", r, in.w, in.h, real, err);
        return r < 0;
    }
    struct gray_book *b = gray_book_open(argv[2], argv[3], &o, err, sizeof(err));
    if (!b) { printf("-1 %s\n", err); return 1; }
    struct gray_book_progress p;
    int r;
    while ((r = gray_book_step(b, &p, err, sizeof(err))) > 0) {}
    gray_book_close(b);
    printf("%d %d %d %d %d %s\n", r, p.total, p.converted, p.already, p.kept, err);
    return r < 0;
}
