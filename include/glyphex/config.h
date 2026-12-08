/*
 * GlyphexOS - /etc/glyphex.conf ("key = value" lines, '#' comments).
 */
#ifndef GLYPHEX_CONFIG_H
#define GLYPHEX_CONFIG_H

#include <stdbool.h>

#define CONFIG_PATH "/etc/glyphex.conf"

int         config_load(const char *path);
const char *config_get(const char *key, const char *def);
int         config_get_int(const char *key, int def);
bool        config_get_bool(const char *key, bool def);
int         config_set(const char *key, const char *value);
int         config_save(const char *path);
void        config_log(void);

#endif
