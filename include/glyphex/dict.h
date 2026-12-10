/*
 * GlyphexOS - dictionaries (StarDict), see userspace/lib/dict.c and
 * docs/dictionaries.md.
 */
#ifndef GLYPHEX_DICT_H
#define GLYPHEX_DICT_H

#include <stdbool.h>
#include <stdint.h>

struct dict_info {
    char     id[64];           /* file name without extension */
    char     name[96];         /* bookname from the .ifo */
    char     description[160];
    char     path[200];        /* without extension */
    uint32_t words;
    bool     user;             /* in ~/Dictionaries (not bundled) */
};

struct dict_result {
    int   dict;                /* index for dict_at() */
    char  word[64];            /* the headword found */
    char  looked_up[64];       /* the inflected form asked for, if a base form was used */
    char *text;                /* definition as plain text (malloc'd, caller frees) */
};

int  dict_scan(void);
int  dict_count(void);
const struct dict_info *dict_at(int i);
/* which = -1: all dictionaries. Returns the number of results. */
int  dict_lookup(const char *word, int which, struct dict_result *res, int max);
int  dict_prefix(int which, const char *prefix, char words[][64], int max);
/* one dictionary (which < 0: the first): headwords from `from` on, alphabetically */
int  dict_browse(int which, const char *from, char words[][64], int max);
/* the headword chosen by `seed` (word of the day: the day number) */
int  dict_word_at_seed(int which, uint32_t seed, char word[64]);

#endif
