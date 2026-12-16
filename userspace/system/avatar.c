/*
 * GlyphexOS - users' pictures (0.11).
 *
 * One PNG per user in /etc/glyphex/avatars/<name>.png, 256 x 256 gray. It is
 * kept outside the user's home on purpose: an encrypted home is closed until
 * the lock screen is passed, and the lock screen is where the picture shows
 * first (then the user list, the top bar's user button and Settings > Users).
 *
 * users_avatar_set() takes any picture the system can decode (PNG, JPEG,
 * BMP, GIF, PGM), crops the middle square, flattens transparency onto white
 * and scales it down; NULL removes the picture (the initial is shown again).
 */
#define LOG_TAG "users"
#include <glyphex/users.h>
#include <glyphex/paths.h>
#include <glyphex/gfx.h>
#include <glyphex/fb.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define AVATAR_DIR  "/etc/glyphex/avatars"
#define AVATAR_SIZE 256

unsigned char *png_encode_gray(const unsigned char *pix, int w, int h, int stride, int comp, int *out_len);

int users_avatar_path(const char *name, char *out, size_t n)
{
    if (!gx_valid_user_name(name)) return -EINVAL;
    ksnprintf(out, n, AVATAR_DIR "/%s.png", name);
    struct stat st;
    return vfs_stat(out, &st) == 0 && st.st_size > 0 ? 0 : -ENOENT;
}

int users_avatar_set(const char *name, const char *src, char *err, size_t errlen)
{
    char path[96];
    if (!gx_valid_user_name(name)) { ksnprintf(err, errlen, "No such user"); return -EINVAL; }
    ksnprintf(path, sizeof(path), AVATAR_DIR "/%s.png", name);
    if (!src || !*src) {
        vfs_unlink(path);
        LOGI("picture of %s removed", name);
        return 0;
    }
    char e[96] = "";
    struct gfx_image *img = gfx_image_load(src, e, sizeof(e));
    if (!img) { ksnprintf(err, errlen, "Cannot open that picture%s%s", e[0] ? ": " : "", e); return -EINVAL; }
    /* the middle square, transparency on white */
    int side = img->w < img->h ? img->w : img->h;
    int ox = (img->w - side) / 2, oy = (img->h - side) / 3;       /* a little above the middle: faces */
    struct gfx_image *sq = calloc(1, sizeof(*sq));
    if (sq) sq->gray = malloc((size_t)side * (size_t)side);
    if (!sq || !sq->gray) { gfx_image_free(sq); gfx_image_free(img); ksnprintf(err, errlen, "Out of memory"); return -ENOMEM; }
    sq->w = sq->h = side;
    for (int y = 0; y < side; y++)
        for (int x = 0; x < side; x++) {
            size_t i = (size_t)(oy + y) * (size_t)img->w + (size_t)(ox + x);
            int g = img->gray[i];
            if (img->alpha) g = 255 - (255 - g) * img->alpha[i] / 255;
            sq->gray[(size_t)y * (size_t)side + (size_t)x] = (uint8_t)g;
        }
    LOGI("picture of %s from %s (%dx%d, square %d)", name, src, img->w, img->h, side);
    gfx_image_free(img);
    struct gfx_image *small = side > AVATAR_SIZE ? gfx_image_scale(sq, AVATAR_SIZE, AVATAR_SIZE) : NULL;
    const struct gfx_image *out = small ? small : sq;
    int len = 0;
    unsigned char *png = png_encode_gray(out->gray, out->w, out->h, out->w, 1, &len);
    gfx_image_free(small);
    gfx_image_free(sq);
    if (!png || len <= 0) { free(png); ksnprintf(err, errlen, "Could not save the picture"); return -EIO; }
    vfs_mkdir_p(AVATAR_DIR, 0755);
    int r = vfs_write_file(path, png, (size_t)len, false);
    free(png);
    if (r < 0) { ksnprintf(err, errlen, "Could not save the picture (%d)", r); LOGE("cannot write %s: %d", path, r); return r; }
    return 0;
}

struct gfx_image *users_avatar_load(const char *name, int size)
{
    char path[96];
    if (users_avatar_path(name, path, sizeof(path)) < 0) return NULL;
    struct gfx_image *img = gfx_image_load(path, NULL, 0);
    if (!img || (img->w == size && img->h == size)) return img;
    struct gfx_image *s = gfx_image_scale(img, size, size);
    gfx_image_free(img);
    return s;
}

/* Draw a picture as a disc of radius r around (cx, cy), with a ring. */
void users_avatar_draw(const struct gfx_image *img, int cx, int cy, int r, int ring)
{
    int d = 2 * r;
    for (int y = 0; y < d && y < img->h; y++)
        for (int x = 0; x < d && x < img->w; x++) {
            int dx = 2 * x + 1 - d, dy = 2 * y + 1 - d;
            if (dx * dx + dy * dy > d * d) continue;
            fb_poke(cx - r + x, cy - r + y, img->gray[(size_t)y * (size_t)img->w + (size_t)x]);
        }
    if (ring > 0) fb_circle(cx, cy, r, ring, GRAY_BLACK);
    fb_damage(cx - r - 2, cy - r - 2, d + 4, d + 4);
}
