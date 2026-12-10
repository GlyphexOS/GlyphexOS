/*
 * Matrix client for GlyphexOS - the native part (lib/matrix.so).
 *
 *   mx_http.c    HTTPS requests in background tasks (long-poll /sync on its
 *                own worker so sending never waits for it); the app gets an
 *                "async" event when one finishes
 *   mx_json.c    JSON <-> Lua tables (canonical JSON for signatures)
 *   mx_crypto.c  libolm (Olm, Megolm, SAS, PK) and mbedTLS (AES-CTR, HMAC,
 *                HKDF, PBKDF2, SHA-256), base64 and base58
 *   lapi_matrix.c  require("matrix")
 */
#ifndef GLYPHEX_MX_H
#define GLYPHEX_MX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lua.h"

/* http */
void mx_http_init(void);
int  mx_http_submit(const char *method, const char *url, const char *headers, const char *body, size_t blen,
                    const char *tag, uint32_t timeout_ms, bool long_poll);
/* result of a finished request; returns false while it runs. Frees it. */
bool mx_http_take(int id, int *status, char **body, size_t *blen, char **headers, char *err, size_t errlen);
void mx_http_cancel(int id);
int  mx_random(void *buf, size_t n);

/* json */
int  mx_json_decode(lua_State *L, const char *s, size_t n);      /* pushes the value or nil, err */
int  mx_json_encode(lua_State *L, int idx, bool canonical);       /* pushes the string */

/* crypto */
void mx_crypto_open(lua_State *L);                                /* adds functions to the table on top */

#endif
