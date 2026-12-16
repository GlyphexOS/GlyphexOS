/*
 * GlyphexOS - the user's own sleep, power-off, restart and lock screens (0.11).
 *
 * Settings > Customize lets the user give each of these screens a picture
 * and a text of their own:
 *
 *   sleep     the screen while the reader sleeps (power.sleep_screen "logo"
 *             and "blank"; "Keep the current page" stays as it is)
 *   off       the last image after powering off (E Ink keeps it)
 *   restart   while restarting
 *   lock      the lock screen: the picture behind it, faded so the PIN pad
 *             stays readable, and the text under the date ("If found: ...")
 *
 * Pictures are copied (scaled to the screen, gray) to
 * /etc/glyphex/screens/<name>.png: the root file system, readable before any
 * encrypted home is open. Texts are settings: screens.<name>.text.
 */
#define LOG_TAG "screens"
#include <glyphex/screens.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/vfs.h>
#include <glyphex/settings.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DIR_SCREENS "/etc/glyphex/screens"

unsigned char *png_encode_gray(const unsigned char *pix, int w, int h, int stride, int comp, int *out_len);

static bool valid(const char *which)
{
    return which && (!strcmp(which, "sleep") || !strcmp(which, "off") || !strcmp(which, "restart") ||
                     !strcmp(which, "lock"));
}

int screens_image_path(const char *which, char *out, size_t n)
{
    if (!valid(which)) return -EINVAL;
    ksnprintf(out, n, DIR_SCREENS "/%s.png", which);
    struct stat st;
    return vfs_stat(out, &st) == 0 && st.st_size > 0 ? 0 : -ENOENT;
}

void screens_text(const char *which, char *out, size_t n)
{
    char key[40];
    out[0] = 0;
    if (!valid(which)) return;
    ksnprintf(key, sizeof(key), "screens.%s.text", which);
    settings_get(key, out, n);
}

/* The picture scaled to fill w x h (the middle kept), transparency on white. */
struct gfx_image *gfx_image_cover(const struct gfx_image *src, int w, int h)
{
    if (!src || w <= 0 || h <= 0 || src->w <= 0 || src->h <= 0) return NULL;
    int cw = src->w, ch = (int)((int64_t)src->w * h / w);
    if (ch > src->h) { ch = src->h; cw = (int)((int64_t)src->h * w / h); }
    int ox = (src->w - cw) / 2, oy = (src->h - ch) / 2;
    struct gfx_image *part = calloc(1, sizeof(*part));
    if (part) part->gray = malloc((size_t)cw * (size_t)ch);
    if (!part || !part->gray) { gfx_image_free(part); return NULL; }
    part->w = cw; part->h = ch;
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            size_t i = (size_t)(oy + y) * (size_t)src->w + (size_t)(ox + x);
            int g = src->gray[i];
            if (src->alpha) g = 255 - (255 - g) * src->alpha[i] / 255;
            part->gray[(size_t)y * (size_t)cw + (size_t)x] = (uint8_t)g;
        }
    if (cw == w && ch == h) return part;
    struct gfx_image *out = gfx_image_scale(part, w, h);
    gfx_image_free(part);
    return out;
}

int screens_set_image(const char *which, const char *src, char *err, size_t errlen)
{
    char path[80];
    if (!valid(which)) { ksnprintf(err, errlen, "Unknown screen"); return -EINVAL; }
    ksnprintf(path, sizeof(path), DIR_SCREENS "/%s.png", which);
    if (!src || !*src) { vfs_unlink(path); LOGI("%s screen: picture removed", which); return 0; }
    char e[96] = "";
    struct gfx_image *img = gfx_image_load(src, e, sizeof(e));
    if (!img) { ksnprintf(err, errlen, "Cannot open that picture%s%s", e[0] ? ": " : "", e); return -EINVAL; }
    struct gfx_image *full = gfx_image_cover(img, fb_width(), fb_height());
    gfx_image_free(img);
    if (!full) { ksnprintf(err, errlen, "Out of memory"); return -ENOMEM; }
    int len = 0;
    unsigned char *png = png_encode_gray(full->gray, full->w, full->h, full->w, 1, &len);
    gfx_image_free(full);
    if (!png || len <= 0) { free(png); ksnprintf(err, errlen, "Could not save the picture"); return -EIO; }
    vfs_mkdir_p(DIR_SCREENS, 0755);
    int r = vfs_write_file(path, png, (size_t)len, false);
    free(png);
    if (r < 0) { ksnprintf(err, errlen, "Could not save the picture (%d)", r); return r; }
    LOGI("%s screen: picture from %s (%d bytes)", which, src, len);
    return 0;
}

/* the picture over the whole screen, lightened by fade % (0 = as it is) */
bool screens_draw_picture(const char *which, int fade)
{
    char path[80];
    if (screens_image_path(which, path, sizeof(path)) < 0) return false;
    struct gfx_image *img = gfx_image_load(path, NULL, 0);
    if (!img) { LOGW("%s screen: cannot read %s", which, path); return false; }
    int w = fb_width(), h = fb_height();
    if (img->w != w || img->h != h) {
        struct gfx_image *s = gfx_image_cover(img, w, h);
        gfx_image_free(img);
        img = s;
        if (!img) return false;
    }
    if (fade > 0)
        for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
            img->gray[i] = (uint8_t)(img->gray[i] + (255 - img->gray[i]) * fade / 100);
    gfx_image_draw(img, 0, 0);
    gfx_image_free(img);
    return true;
}

/* A white card with the text near the bottom (over a picture), or the text
 * centred on white. */
static void text_card(const char *title, const char *text, bool over_picture)
{
    int w = fb_width(), h = fb_height();
    const struct pfont *ft = gfx_font("sans", 48, true), *fb = gfx_font("sans", 32, false);
    int tw = w - 160;
    int lines = text && *text ? gfx_text_wrap(0, 0, fb, text, tw, 6, 6, 0, false) : 0;
    int lh = gfx_line_height(fb) + 6;
    int ch = (title && *title ? gfx_line_height(ft) + 20 : 0) + lines * lh;
    int y = over_picture ? h - ch - 140 : (h - ch) / 2;
    if (over_picture) {
        gfx_fill_rrect(40, y - 40, w - 80, ch + 80, 28, GRAY_WHITE);
        gfx_rrect(40, y - 40, w - 80, ch + 80, 28, 4, GRAY_BLACK);
    }
    if (title && *title) {
        gfx_text((w - gfx_text_width(ft, title)) / 2, y, ft, title, GRAY_BLACK);
        y += gfx_line_height(ft) + 20;
    }
    if (lines) {
        /* centred line by line */
        const char *s = text;
        for (int i = 0; i < lines && *s; i++) {
            while (*s == ' ') s++;
            size_t fit = gfx_text_fit(fb, s, tw), len = strlen(s), take = fit;
            if (fit < len) { size_t sp = fit; while (sp > 0 && s[sp] != ' ') sp--; if (sp > 0) take = sp; }
            int lw = gfx_text_width_n(fb, s, take);
            gfx_text_n((w - lw) / 2, y + i * lh, fb, s, take, GRAY_BLACK);
            s += take;
        }
    }
}

bool screens_custom(const char *which)
{
    char path[80], text[160];
    screens_text(which, text, sizeof(text));
    return screens_image_path(which, path, sizeof(path)) == 0 || text[0];
}

/* The whole screen for sleep / off / restart when the user made one: the
 * picture, the text (or def_title if there is no text and no picture).
 * Returns false when there is nothing of the user's (the caller draws its own). */
bool screens_draw(const char *which, const char *def_title)
{
    if (!screens_custom(which)) return false;
    char text[160];
    screens_text(which, text, sizeof(text));
    fb_clear(GRAY_WHITE);
    bool pic = screens_draw_picture(which, 0);
    if (text[0]) text_card(pic ? NULL : def_title, text, pic);
    else if (!pic) text_card(def_title, NULL, false);
    LOGI("%s screen: the user's own (%s%s)", which, pic ? "picture" : "", text[0] ? (pic ? " and text" : "text") : "");
    return true;
}
