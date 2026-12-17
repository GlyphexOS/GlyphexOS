/*
 * GlyphexOS - simple key/value configuration file.
 *
 * Saving rewrites the file in place, keeping comments and the order of
 * existing lines, updating changed values and appending new keys.
 */
#define LOG_TAG "config"
#include <glyphex/config.h>
#include <glyphex/vfs.h>
#include <glyphex/klog.h>
#include <glyphex/kernel.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <strings.h>

#define MAX_KEYS 256
#define MAX_FILE 131072

struct kv { char key[48]; char val[640]; bool dirty; };

static struct kv kvs[MAX_KEYS];
static int n_kv;

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static struct kv *find(const char *key)
{
    for (int i = 0; i < n_kv; i++)
        if (!strcmp(kvs[i].key, key)) return &kvs[i];
    return NULL;
}

int config_load(const char *path)
{
    char *buf = malloc(MAX_FILE);
    if (!buf) return -1;
    ssize_t n = vfs_read_file(path, buf, MAX_FILE - 1);
    if (n < 0) {
        LOGW("%s not found (%d), using defaults", path, (int)n);
        free(buf);
        return (int)n;
    }
    buf[n] = '\0';
    n_kv = 0;
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        char *l = trim(line);
        if (!*l || *l == '#') continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(l), *v = trim(eq + 1);
        if (n_kv < MAX_KEYS) {
            strncpy(kvs[n_kv].key, k, sizeof(kvs[n_kv].key) - 1);
            strncpy(kvs[n_kv].val, v, sizeof(kvs[n_kv].val) - 1);
            kvs[n_kv].dirty = false;
            n_kv++;
        }
    }
    free(buf);
    LOGI("loaded %d setting(s) from %s", n_kv, path);
    return 0;
}

const char *config_get(const char *key, const char *def)
{
    struct kv *e = find(key);
    return e ? e->val : def;
}

int config_get_int(const char *key, int def)
{
    const char *v = config_get(key, NULL);
    return v ? (int)strtol(v, NULL, 0) : def;
}

bool config_get_bool(const char *key, bool def)
{
    const char *v = config_get(key, NULL);
    if (!v) return def;
    return !strcasecmp(v, "1") || !strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcasecmp(v, "on");
}

int config_set(const char *key, const char *value)
{
    struct kv *e = find(key);
    if (!e) {
        if (n_kv >= MAX_KEYS) return -1;
        e = &kvs[n_kv++];
        strncpy(e->key, key, sizeof(e->key) - 1);
    }
    strncpy(e->val, value, sizeof(e->val) - 1);
    e->val[sizeof(e->val) - 1] = '\0';
    e->dirty = true;
    return 0;
}

int config_save(const char *path)
{
    char *old = malloc(MAX_FILE), *out = malloc(MAX_FILE * 2);
    if (!old || !out) { free(old); free(out); return -1; }
    ssize_t n = vfs_read_file(path, old, MAX_FILE - 1);
    if (n < 0) n = 0;
    old[n] = '\0';
    size_t pos = 0;
    bool written[MAX_KEYS] = { false };
    char *save = NULL;
    for (char *line = strtok_r(old, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char tmp[720];
        strncpy(tmp, line, sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = '\0';
        char *l = trim(tmp);
        char *eq = (*l && *l != '#') ? strchr(l, '=') : NULL;
        if (eq) {
            *eq = '\0';
            struct kv *e = find(trim(l));
            if (e) {
                pos += (size_t)snprintf(out + pos, MAX_FILE * 2 - pos, "%s = %s\n", e->key, e->val);
                written[e - kvs] = true;
                continue;
            }
        }
        pos += (size_t)snprintf(out + pos, MAX_FILE * 2 - pos, "%s\n", line);
    }
    for (int i = 0; i < n_kv; i++)
        if (!written[i])
            pos += (size_t)snprintf(out + pos, MAX_FILE * 2 - pos, "%s = %s\n", kvs[i].key, kvs[i].val);
    int r = vfs_write_file(path, out, pos, false);
    free(old);
    free(out);
    if (r < 0) LOGE("cannot write %s (%d)", path, r);
    else LOGI("saved %s", path);
    return r;
}

void config_log(void)
{
    for (int i = 0; i < n_kv; i++)
        LOGI("  %s = %s", kvs[i].key, kvs[i].val);
}
