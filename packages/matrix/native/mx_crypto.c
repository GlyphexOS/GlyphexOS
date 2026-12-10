/*
 * Matrix client: end-to-end encryption primitives for Lua.
 *
 * libolm (third_party/olm, Apache-2.0) does the Matrix protocols: Olm
 * (device-to-device double ratchet), Megolm (room messages), SAS (emoji
 * verification), PK encryption (key backup) and PK signing (cross-signing).
 * mbedTLS does AES-CTR, HMAC-SHA-256, HKDF and PBKDF2 for secret storage and
 * encrypted attachments. Many libolm functions destroy their input buffer
 * (base64 decoded in place): every such input is copied first.
 *
 * Objects are Lua userdata with __gc; pickles are encrypted with a key the app
 * keeps in its private data folder.
 */
#include "mx.h"
#include "lauxlib.h"
#include "olm/olm.h"
#include "olm/sas.h"
#include "olm/pk.h"
#include "olm/inbound_group_session.h"
#include "olm/outbound_group_session.h"

#include "mbedtls/aes.h"
#include "mbedtls/md.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/pkcs5.h"

#include <stdlib.h>
#include <string.h>

static int fail(lua_State *L, const char *msg) { lua_pushnil(L); lua_pushstring(L, msg); return 2; }

/* scratch buffers */
static void *xmalloc(lua_State *L, size_t n) { void *p = malloc(n ? n : 1); if (!p) luaL_error(L, "out of memory"); return p; }

static char *copy_arg(lua_State *L, int i, size_t *len)
{
    const char *s = luaL_checklstring(L, i, len);
    char *c = xmalloc(L, *len + 1);
    memcpy(c, s, *len + 1);
    return c;
}

static void *random_bytes(lua_State *L, size_t n)
{
    void *b = xmalloc(L, n);
    if (n && mx_random(b, n) < 0) { free(b); luaL_error(L, "no random generator"); }
    return b;
}

/* ------------------------------------------------------------ object helper */

struct obj { void *mem; void *o; int kind; };
enum { K_ACCOUNT, K_SESSION, K_OGS, K_IGS, K_SAS, K_PKD, K_PKS, K_UTIL };
static const char *const MT[] = { "mx.account", "mx.session", "mx.ogs", "mx.igs", "mx.sas", "mx.pkd", "mx.pks", "mx.util" };

static struct obj *newobj(lua_State *L, int kind, size_t size)
{
    struct obj *u = lua_newuserdatauv(L, sizeof(*u), 0);
    u->mem = xmalloc(L, size);
    memset(u->mem, 0, size);
    u->kind = kind;
    switch (kind) {
    case K_ACCOUNT: u->o = olm_account(u->mem); break;
    case K_SESSION: u->o = olm_session(u->mem); break;
    case K_OGS: u->o = olm_outbound_group_session(u->mem); break;
    case K_IGS: u->o = olm_inbound_group_session(u->mem); break;
    case K_SAS: u->o = olm_sas(u->mem); break;
    case K_PKD: u->o = olm_pk_decryption(u->mem); break;
    case K_PKS: u->o = olm_pk_signing(u->mem); break;
    case K_UTIL: u->o = olm_utility(u->mem); break;
    }
    luaL_setmetatable(L, MT[kind]);
    return u;
}

static void *get(lua_State *L, int i, int kind)
{
    struct obj *u = luaL_checkudata(L, i, MT[kind]);
    if (!u->o) luaL_error(L, "%s: already freed", MT[kind]);
    return u->o;
}

static int o_gc(lua_State *L)
{
    struct obj *u = lua_touserdata(L, 1);
    if (!u || !u->o) return 0;
    switch (u->kind) {
    case K_ACCOUNT: olm_clear_account(u->o); break;
    case K_SESSION: olm_clear_session(u->o); break;
    case K_OGS: olm_clear_outbound_group_session(u->o); break;
    case K_IGS: olm_clear_inbound_group_session(u->o); break;
    case K_SAS: olm_clear_sas(u->o); break;
    case K_PKD: olm_clear_pk_decryption(u->o); break;
    case K_PKS: olm_clear_pk_signing(u->o); break;
    case K_UTIL: olm_clear_utility(u->o); break;
    }
    free(u->mem);
    u->mem = u->o = NULL;
    return 0;
}

#define CHECK(L, r, errfn, obj) do { if ((r) == olm_error()) return fail(L, errfn(obj)); } while (0)

/* ------------------------------------------------------------ Account */

static int account_new(lua_State *L)
{
    struct obj *u = newobj(L, K_ACCOUNT, olm_account_size());
    size_t rl = olm_create_account_random_length(u->o);
    void *r = random_bytes(L, rl);
    size_t res = olm_create_account(u->o, r, rl);
    free(r);
    if (res == olm_error()) return fail(L, olm_account_last_error(u->o));
    return 1;
}

static int account_unpickle(lua_State *L)
{
    size_t kl, pl;
    const char *key = luaL_checklstring(L, 1, &kl);
    char *p = copy_arg(L, 2, &pl);
    struct obj *u = newobj(L, K_ACCOUNT, olm_account_size());
    size_t r = olm_unpickle_account(u->o, key, kl, p, pl);
    free(p);
    if (r == olm_error()) return fail(L, olm_account_last_error(u->o));
    return 1;
}

static int account_pickle(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t kl;
    const char *key = luaL_checklstring(L, 2, &kl);
    size_t n = olm_pickle_account_length(a);
    char *b = xmalloc(L, n);
    size_t r = olm_pickle_account(a, key, kl, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_account_last_error(a)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int account_identity_keys(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t n = olm_account_identity_keys_length(a);
    char *b = xmalloc(L, n);
    size_t r = olm_account_identity_keys(a, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_account_last_error(a)); }
    int ret = mx_json_decode(L, b, r);
    free(b);
    return ret;
}

static int account_sign(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t ml;
    const char *m = luaL_checklstring(L, 2, &ml);
    size_t n = olm_account_signature_length(a);
    char *b = xmalloc(L, n);
    size_t r = olm_account_sign(a, m, ml, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_account_last_error(a)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int account_generate_otks(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t count = (size_t)luaL_checkinteger(L, 2);
    size_t rl = olm_account_generate_one_time_keys_random_length(a, count);
    void *r = random_bytes(L, rl);
    size_t res = olm_account_generate_one_time_keys(a, count, r, rl);
    free(r);
    if (res == olm_error()) return fail(L, olm_account_last_error(a));
    lua_pushboolean(L, 1);
    return 1;
}

static int account_otks(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t n = olm_account_one_time_keys_length(a);
    char *b = xmalloc(L, n);
    size_t r = olm_account_one_time_keys(a, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_account_last_error(a)); }
    int ret = mx_json_decode(L, b, r);
    free(b);
    return ret;
}

static int account_mark_published(lua_State *L) { olm_account_mark_keys_as_published(get(L, 1, K_ACCOUNT)); return 0; }
static int account_max_otks(lua_State *L) { lua_pushinteger(L, (lua_Integer)olm_account_max_number_of_one_time_keys(get(L, 1, K_ACCOUNT))); return 1; }

static int account_generate_fallback(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t rl = olm_account_generate_fallback_key_random_length(a);
    void *r = random_bytes(L, rl);
    size_t res = olm_account_generate_fallback_key(a, r, rl);
    free(r);
    if (res == olm_error()) return fail(L, olm_account_last_error(a));
    lua_pushboolean(L, 1);
    return 1;
}

static int account_fallback(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t n = olm_account_unpublished_fallback_key_length(a);
    char *b = xmalloc(L, n);
    size_t r = olm_account_unpublished_fallback_key(a, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_account_last_error(a)); }
    int ret = mx_json_decode(L, b, r);
    free(b);
    return ret;
}

static int account_remove_otks(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    OlmSession *s = get(L, 2, K_SESSION);
    lua_pushboolean(L, olm_remove_one_time_keys(a, s) != olm_error());
    return 1;
}

/* ------------------------------------------------------------ Olm sessions */

static int session_outbound(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t il, ol;
    const char *ik = luaL_checklstring(L, 2, &il), *ok = luaL_checklstring(L, 3, &ol);
    struct obj *u = newobj(L, K_SESSION, olm_session_size());
    size_t rl = olm_create_outbound_session_random_length(u->o);
    void *r = random_bytes(L, rl);
    size_t res = olm_create_outbound_session(u->o, a, ik, il, ok, ol, r, rl);
    free(r);
    if (res == olm_error()) return fail(L, olm_session_last_error(u->o));
    return 1;
}

static int session_inbound(lua_State *L)
{
    OlmAccount *a = get(L, 1, K_ACCOUNT);
    size_t ml;
    char *m = copy_arg(L, 2, &ml);
    size_t il = 0;
    const char *ik = lua_isstring(L, 3) ? lua_tolstring(L, 3, &il) : NULL;
    struct obj *u = newobj(L, K_SESSION, olm_session_size());
    size_t res = ik ? olm_create_inbound_session_from(u->o, a, ik, il, m, ml) : olm_create_inbound_session(u->o, a, m, ml);
    free(m);
    if (res == olm_error()) return fail(L, olm_session_last_error(u->o));
    return 1;
}

static int session_unpickle(lua_State *L)
{
    size_t kl, pl;
    const char *key = luaL_checklstring(L, 1, &kl);
    char *p = copy_arg(L, 2, &pl);
    struct obj *u = newobj(L, K_SESSION, olm_session_size());
    size_t r = olm_unpickle_session(u->o, key, kl, p, pl);
    free(p);
    if (r == olm_error()) return fail(L, olm_session_last_error(u->o));
    return 1;
}

static int session_pickle(lua_State *L)
{
    OlmSession *s = get(L, 1, K_SESSION);
    size_t kl;
    const char *key = luaL_checklstring(L, 2, &kl);
    size_t n = olm_pickle_session_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_pickle_session(s, key, kl, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_session_last_error(s)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int session_id(lua_State *L)
{
    OlmSession *s = get(L, 1, K_SESSION);
    size_t n = olm_session_id_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_session_id(s, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_session_last_error(s)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int session_matches(lua_State *L)
{
    OlmSession *s = get(L, 1, K_SESSION);
    size_t ml;
    char *m = copy_arg(L, 2, &ml);
    size_t il = 0;
    const char *ik = lua_isstring(L, 3) ? lua_tolstring(L, 3, &il) : NULL;
    size_t r = ik ? olm_matches_inbound_session_from(s, ik, il, m, ml) : olm_matches_inbound_session(s, m, ml);
    free(m);
    lua_pushboolean(L, r == 1);
    return 1;
}

static int session_encrypt(lua_State *L)
{
    OlmSession *s = get(L, 1, K_SESSION);
    size_t pl;
    const char *pt = luaL_checklstring(L, 2, &pl);
    size_t type = olm_encrypt_message_type(s);
    size_t rl = olm_encrypt_random_length(s);
    void *r = random_bytes(L, rl);
    size_t ml = olm_encrypt_message_length(s, pl);
    char *m = xmalloc(L, ml);
    size_t res = olm_encrypt(s, pt, pl, r, rl, m, ml);
    free(r);
    if (res == olm_error()) { free(m); return fail(L, olm_session_last_error(s)); }
    lua_pushinteger(L, (lua_Integer)type);
    lua_pushlstring(L, m, res);
    free(m);
    return 2;
}

static int session_decrypt(lua_State *L)
{
    OlmSession *s = get(L, 1, K_SESSION);
    size_t type = (size_t)luaL_checkinteger(L, 2);
    size_t ml;
    char *m = copy_arg(L, 3, &ml);
    size_t max = olm_decrypt_max_plaintext_length(s, type, m, ml);
    free(m);
    if (max == olm_error()) return fail(L, olm_session_last_error(s));
    m = copy_arg(L, 3, &ml);
    char *pt = xmalloc(L, max + 1);
    size_t r = olm_decrypt(s, type, m, ml, pt, max);
    free(m);
    if (r == olm_error()) { free(pt); return fail(L, olm_session_last_error(s)); }
    lua_pushlstring(L, pt, r);
    free(pt);
    return 1;
}

/* ------------------------------------------------------------ Megolm */

static int ogs_new(lua_State *L)
{
    struct obj *u = newobj(L, K_OGS, olm_outbound_group_session_size());
    size_t rl = olm_init_outbound_group_session_random_length(u->o);
    void *r = random_bytes(L, rl);
    size_t res = olm_init_outbound_group_session(u->o, r, rl);
    free(r);
    if (res == olm_error()) return fail(L, olm_outbound_group_session_last_error(u->o));
    return 1;
}

static int ogs_unpickle(lua_State *L)
{
    size_t kl, pl;
    const char *key = luaL_checklstring(L, 1, &kl);
    char *p = copy_arg(L, 2, &pl);
    struct obj *u = newobj(L, K_OGS, olm_outbound_group_session_size());
    size_t r = olm_unpickle_outbound_group_session(u->o, key, kl, p, pl);
    free(p);
    if (r == olm_error()) return fail(L, olm_outbound_group_session_last_error(u->o));
    return 1;
}

static int ogs_pickle(lua_State *L)
{
    OlmOutboundGroupSession *s = get(L, 1, K_OGS);
    size_t kl;
    const char *key = luaL_checklstring(L, 2, &kl);
    size_t n = olm_pickle_outbound_group_session_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_pickle_outbound_group_session(s, key, kl, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_outbound_group_session_last_error(s)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int ogs_id(lua_State *L)
{
    OlmOutboundGroupSession *s = get(L, 1, K_OGS);
    size_t n = olm_outbound_group_session_id_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_outbound_group_session_id(s, (uint8_t *)b, n);
    lua_pushlstring(L, b, r == olm_error() ? 0 : r);
    free(b);
    return 1;
}

static int ogs_key(lua_State *L)
{
    OlmOutboundGroupSession *s = get(L, 1, K_OGS);
    size_t n = olm_outbound_group_session_key_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_outbound_group_session_key(s, (uint8_t *)b, n);
    lua_pushlstring(L, b, r == olm_error() ? 0 : r);
    free(b);
    return 1;
}

static int ogs_index(lua_State *L) { lua_pushinteger(L, olm_outbound_group_session_message_index(get(L, 1, K_OGS))); return 1; }

static int ogs_encrypt(lua_State *L)
{
    OlmOutboundGroupSession *s = get(L, 1, K_OGS);
    size_t pl;
    const char *pt = luaL_checklstring(L, 2, &pl);
    size_t n = olm_group_encrypt_message_length(s, pl);
    char *b = xmalloc(L, n);
    size_t r = olm_group_encrypt(s, (const uint8_t *)pt, pl, (uint8_t *)b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_outbound_group_session_last_error(s)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int igs_new(lua_State *L)
{
    size_t kl;
    char *k = copy_arg(L, 1, &kl);
    bool import = lua_toboolean(L, 2);
    struct obj *u = newobj(L, K_IGS, olm_inbound_group_session_size());
    size_t r = import ? olm_import_inbound_group_session(u->o, (const uint8_t *)k, kl)
                      : olm_init_inbound_group_session(u->o, (const uint8_t *)k, kl);
    free(k);
    if (r == olm_error()) return fail(L, olm_inbound_group_session_last_error(u->o));
    return 1;
}

static int igs_unpickle(lua_State *L)
{
    size_t kl, pl;
    const char *key = luaL_checklstring(L, 1, &kl);
    char *p = copy_arg(L, 2, &pl);
    struct obj *u = newobj(L, K_IGS, olm_inbound_group_session_size());
    size_t r = olm_unpickle_inbound_group_session(u->o, key, kl, p, pl);
    free(p);
    if (r == olm_error()) return fail(L, olm_inbound_group_session_last_error(u->o));
    return 1;
}

static int igs_pickle(lua_State *L)
{
    OlmInboundGroupSession *s = get(L, 1, K_IGS);
    size_t kl;
    const char *key = luaL_checklstring(L, 2, &kl);
    size_t n = olm_pickle_inbound_group_session_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_pickle_inbound_group_session(s, key, kl, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_inbound_group_session_last_error(s)); }
    lua_pushlstring(L, b, r);
    free(b);
    return 1;
}

static int igs_id(lua_State *L)
{
    OlmInboundGroupSession *s = get(L, 1, K_IGS);
    size_t n = olm_inbound_group_session_id_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_inbound_group_session_id(s, (uint8_t *)b, n);
    lua_pushlstring(L, b, r == olm_error() ? 0 : r);
    free(b);
    return 1;
}

static int igs_first_index(lua_State *L) { lua_pushinteger(L, olm_inbound_group_session_first_known_index(get(L, 1, K_IGS))); return 1; }

static int igs_decrypt(lua_State *L)
{
    OlmInboundGroupSession *s = get(L, 1, K_IGS);
    size_t ml;
    char *m = copy_arg(L, 2, &ml);
    size_t max = olm_group_decrypt_max_plaintext_length(s, (uint8_t *)m, ml);
    free(m);
    if (max == olm_error()) return fail(L, olm_inbound_group_session_last_error(s));
    m = copy_arg(L, 2, &ml);
    uint8_t *pt = xmalloc(L, max + 1);
    uint32_t idx = 0;
    size_t r = olm_group_decrypt(s, (uint8_t *)m, ml, pt, max, &idx);
    free(m);
    if (r == olm_error()) { free(pt); return fail(L, olm_inbound_group_session_last_error(s)); }
    lua_pushlstring(L, (const char *)pt, r);
    lua_pushinteger(L, idx);
    free(pt);
    return 2;
}

static int igs_export(lua_State *L)
{
    OlmInboundGroupSession *s = get(L, 1, K_IGS);
    uint32_t idx = (uint32_t)luaL_optinteger(L, 2, olm_inbound_group_session_first_known_index(s));
    size_t n = olm_export_inbound_group_session_length(s);
    uint8_t *b = xmalloc(L, n);
    size_t r = olm_export_inbound_group_session(s, b, n, idx);
    if (r == olm_error()) { free(b); return fail(L, olm_inbound_group_session_last_error(s)); }
    lua_pushlstring(L, (const char *)b, r);
    free(b);
    return 1;
}

/* ------------------------------------------------------------ SAS */

static int sas_new(lua_State *L)
{
    struct obj *u = newobj(L, K_SAS, olm_sas_size());
    size_t rl = olm_create_sas_random_length(u->o);
    void *r = random_bytes(L, rl);
    size_t res = olm_create_sas(u->o, r, rl);
    free(r);
    if (res == olm_error()) return fail(L, olm_sas_last_error(u->o));
    return 1;
}

static int sas_pubkey(lua_State *L)
{
    OlmSAS *s = get(L, 1, K_SAS);
    size_t n = olm_sas_pubkey_length(s);
    char *b = xmalloc(L, n);
    size_t r = olm_sas_get_pubkey(s, b, n);
    lua_pushlstring(L, b, r == olm_error() ? 0 : n);
    free(b);
    return 1;
}

static int sas_set_their_key(lua_State *L)
{
    OlmSAS *s = get(L, 1, K_SAS);
    size_t kl;
    char *k = copy_arg(L, 2, &kl);
    size_t r = olm_sas_set_their_key(s, k, kl);
    free(k);
    if (r == olm_error()) return fail(L, olm_sas_last_error(s));
    lua_pushboolean(L, 1);
    return 1;
}

static int sas_bytes(lua_State *L)
{
    OlmSAS *s = get(L, 1, K_SAS);
    size_t il;
    const char *info = luaL_checklstring(L, 2, &il);
    size_t n = (size_t)luaL_checkinteger(L, 3);
    uint8_t *b = xmalloc(L, n);
    size_t r = olm_sas_generate_bytes(s, info, il, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_sas_last_error(s)); }
    lua_pushlstring(L, (const char *)b, n);
    free(b);
    return 1;
}

static int sas_mac(lua_State *L)
{
    OlmSAS *s = get(L, 1, K_SAS);
    size_t il, nl;
    const char *in = luaL_checklstring(L, 2, &il), *info = luaL_checklstring(L, 3, &nl);
    bool legacy = lua_toboolean(L, 4);
    size_t n = olm_sas_mac_length(s);
    char *b = xmalloc(L, n);
    size_t r = legacy ? olm_sas_calculate_mac(s, in, il, info, nl, b, n)
                      : olm_sas_calculate_mac_fixed_base64(s, in, il, info, nl, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_sas_last_error(s)); }
    lua_pushlstring(L, b, n);
    free(b);
    return 1;
}

/* ------------------------------------------------------------ PK (backup, cross-signing) */

static int pkd_new(lua_State *L)
{
    size_t kl;
    const char *priv = luaL_checklstring(L, 1, &kl);
    if (kl != olm_pk_private_key_length()) return fail(L, "wrong private key length");
    struct obj *u = newobj(L, K_PKD, olm_pk_decryption_size());
    size_t pl = olm_pk_key_length();
    char *pub = xmalloc(L, pl + 1);
    size_t r = olm_pk_key_from_private(u->o, pub, pl, priv, kl);
    if (r == olm_error()) { free(pub); return fail(L, olm_pk_decryption_last_error(u->o)); }
    lua_pushlstring(L, pub, pl);
    free(pub);
    return 2;
}

static int pkd_decrypt(lua_State *L)
{
    OlmPkDecryption *d = get(L, 1, K_PKD);
    size_t el, ml, cl;
    const char *eph = luaL_checklstring(L, 2, &el), *mac = luaL_checklstring(L, 3, &ml);
    char *ct = copy_arg(L, 4, &cl);
    size_t max = olm_pk_max_plaintext_length(d, cl);
    char *pt = xmalloc(L, max + 1);
    size_t r = olm_pk_decrypt(d, eph, el, mac, ml, ct, cl, pt, max);
    free(ct);
    if (r == olm_error()) { free(pt); return fail(L, olm_pk_decryption_last_error(d)); }
    lua_pushlstring(L, pt, r);
    free(pt);
    return 1;
}

static int pks_new(lua_State *L)
{
    size_t sl;
    const char *seed = luaL_checklstring(L, 1, &sl);
    if (sl != olm_pk_signing_seed_length()) return fail(L, "wrong seed length");
    struct obj *u = newobj(L, K_PKS, olm_pk_signing_size());
    size_t pl = olm_pk_signing_public_key_length();
    char *pub = xmalloc(L, pl + 1);
    size_t r = olm_pk_signing_key_from_seed(u->o, pub, pl, seed, sl);
    if (r == olm_error()) { free(pub); return fail(L, olm_pk_signing_last_error(u->o)); }
    lua_pushlstring(L, pub, pl);
    free(pub);
    return 2;
}

static int pks_sign(lua_State *L)
{
    OlmPkSigning *s = get(L, 1, K_PKS);
    size_t ml;
    const char *m = luaL_checklstring(L, 2, &ml);
    size_t n = olm_pk_signature_length();
    uint8_t *b = xmalloc(L, n);
    size_t r = olm_pk_sign(s, (const uint8_t *)m, ml, b, n);
    if (r == olm_error()) { free(b); return fail(L, olm_pk_signing_last_error(s)); }
    lua_pushlstring(L, (const char *)b, n);
    free(b);
    return 1;
}

/* ------------------------------------------------------------ utility */

static int ed25519_verify(lua_State *L)
{
    size_t kl, ml, sl;
    const char *k = luaL_checklstring(L, 1, &kl), *m = luaL_checklstring(L, 2, &ml);
    char *sig = copy_arg(L, 3, &sl);
    size_t usz = olm_utility_size();
    void *mem = xmalloc(L, usz);
    OlmUtility *u = olm_utility(mem);
    size_t r = olm_ed25519_verify(u, k, kl, m, ml, sig, sl);
    olm_clear_utility(u);
    free(mem);
    free(sig);
    lua_pushboolean(L, r != olm_error());
    return 1;
}

static int l_random(lua_State *L)
{
    size_t n = (size_t)luaL_checkinteger(L, 1);
    void *b = random_bytes(L, n);
    lua_pushlstring(L, b, n);
    free(b);
    return 1;
}

static int l_sha256(lua_State *L)
{
    size_t n;
    const char *d = luaL_checklstring(L, 1, &n);
    uint8_t out[32];
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)d, n, out);
    lua_pushlstring(L, (const char *)out, 32);
    return 1;
}

static int l_hmac(lua_State *L)
{
    size_t kl, dl;
    const char *k = luaL_checklstring(L, 1, &kl), *d = luaL_checklstring(L, 2, &dl);
    uint8_t out[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)k, kl, (const uint8_t *)d, dl, out);
    lua_pushlstring(L, (const char *)out, 32);
    return 1;
}

/* hkdf_sha256(ikm, salt, info, length) */
static int l_hkdf(lua_State *L)
{
    size_t il, sl, nl;
    const char *ikm = luaL_checklstring(L, 1, &il), *salt = luaL_checklstring(L, 2, &sl), *info = luaL_checklstring(L, 3, &nl);
    size_t len = (size_t)luaL_checkinteger(L, 4);
    uint8_t *out = xmalloc(L, len);
    int r = mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)salt, sl, (const uint8_t *)ikm, il,
                         (const uint8_t *)info, nl, out, len);
    if (r) { free(out); return fail(L, "HKDF failed"); }
    lua_pushlstring(L, (const char *)out, len);
    free(out);
    return 1;
}

/* pbkdf2(password, salt, iterations, length [, "sha512" | "sha256"]) */
static int l_pbkdf2(lua_State *L)
{
    size_t pl, sl;
    const char *pw = luaL_checklstring(L, 1, &pl), *salt = luaL_checklstring(L, 2, &sl);
    unsigned it = (unsigned)luaL_checkinteger(L, 3);
    size_t len = (size_t)luaL_checkinteger(L, 4);
    const char *alg = luaL_optstring(L, 5, "sha512");
    uint8_t *out = xmalloc(L, len);
    int r = mbedtls_pkcs5_pbkdf2_hmac_ext(!strcmp(alg, "sha256") ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_SHA512,
                                          (const uint8_t *)pw, pl, (const uint8_t *)salt, sl, it, (uint32_t)len, out);
    if (r) { free(out); return fail(L, "PBKDF2 failed"); }
    lua_pushlstring(L, (const char *)out, len);
    free(out);
    return 1;
}

/* aes_ctr(key32, iv16, data) - encrypt and decrypt are the same */
static int l_aes_ctr(lua_State *L)
{
    size_t kl, il, dl;
    const char *k = luaL_checklstring(L, 1, &kl), *iv = luaL_checklstring(L, 2, &il), *d = luaL_checklstring(L, 3, &dl);
    if (kl != 32 || il != 16) return fail(L, "aes_ctr: key 32 and iv 16 bytes");
    mbedtls_aes_context c;
    mbedtls_aes_init(&c);
    mbedtls_aes_setkey_enc(&c, (const uint8_t *)k, 256);
    uint8_t nonce[16], stream[16];
    memcpy(nonce, iv, 16);
    size_t off = 0;
    uint8_t *out = xmalloc(L, dl);
    int r = mbedtls_aes_crypt_ctr(&c, dl, &off, nonce, stream, (const uint8_t *)d, out);
    mbedtls_aes_free(&c);
    if (r) { free(out); return fail(L, "AES failed"); }
    lua_pushlstring(L, (const char *)out, dl);
    free(out);
    return 1;
}

/* base64: b64(data [, padded=false, urlsafe=false]); unb64(text) accepts all forms */
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int l_b64(lua_State *L)
{
    size_t n;
    const uint8_t *d = (const uint8_t *)luaL_checklstring(L, 1, &n);
    bool pad = lua_toboolean(L, 2), url = lua_toboolean(L, 3);
    char *o = xmalloc(L, (n + 2) / 3 * 4 + 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        o[k++] = B64[v >> 18 & 63];
        o[k++] = B64[v >> 12 & 63];
        if (i + 1 < n) o[k++] = B64[v >> 6 & 63]; else if (pad) o[k++] = '=';
        if (i + 2 < n) o[k++] = B64[v & 63]; else if (pad) o[k++] = '=';
    }
    if (url) for (size_t i = 0; i < k; i++) o[i] = o[i] == '+' ? '-' : o[i] == '/' ? '_' : o[i];
    lua_pushlstring(L, o, k);
    free(o);
    return 1;
}

static int l_unb64(lua_State *L)
{
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    uint8_t *o = xmalloc(L, n * 3 / 4 + 3);
    size_t k = 0;
    uint32_t buf = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=' || c == ' ' || c == '\n' || c == '\r') continue;
        else { free(o); return fail(L, "not base64"); }
        buf = buf << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; o[k++] = (uint8_t)(buf >> bits); }
    }
    lua_pushlstring(L, (const char *)o, k);
    free(o);
    return 1;
}

/* base58 (Bitcoin alphabet) decoding: Matrix recovery keys */
static int l_b58(lua_State *L)
{
    static const char A[] = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    uint8_t *num = xmalloc(L, n + 1);
    size_t len = 0;
    size_t zeros = 0;
    bool lead = true;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == ' ' || s[i] == '\n' || s[i] == '-') continue;
        const char *p = strchr(A, s[i]);
        if (!p || !s[i]) { free(num); return fail(L, "not a recovery key (bad character)"); }
        int carry = (int)(p - A);
        if (lead && carry == 0) { zeros++; continue; }
        lead = false;
        for (size_t j = 0; j < len; j++) { carry += num[j] * 58; num[j] = (uint8_t)(carry & 255); carry >>= 8; }
        while (carry) { num[len++] = (uint8_t)(carry & 255); carry >>= 8; }
    }
    uint8_t *out = xmalloc(L, zeros + len + 1);
    memset(out, 0, zeros);
    for (size_t j = 0; j < len; j++) out[zeros + j] = num[len - 1 - j];
    lua_pushlstring(L, (const char *)out, zeros + len);
    free(out);
    free(num);
    return 1;
}

/* ------------------------------------------------------------ registration */

static void methods(lua_State *L, int kind, const luaL_Reg *m)
{
    luaL_newmetatable(L, MT[kind]);
    lua_newtable(L);
    luaL_setfuncs(L, m, 0);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, o_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
}

void mx_crypto_open(lua_State *L)
{
    methods(L, K_ACCOUNT, (const luaL_Reg[]){ { "pickle", account_pickle }, { "identity_keys", account_identity_keys },
        { "sign", account_sign }, { "generate_one_time_keys", account_generate_otks }, { "one_time_keys", account_otks },
        { "mark_keys_as_published", account_mark_published }, { "max_one_time_keys", account_max_otks },
        { "generate_fallback_key", account_generate_fallback }, { "unpublished_fallback_key", account_fallback },
        { "remove_one_time_keys", account_remove_otks }, { "free", o_gc }, { NULL, NULL } });
    methods(L, K_SESSION, (const luaL_Reg[]){ { "pickle", session_pickle }, { "id", session_id },
        { "matches_inbound", session_matches }, { "encrypt", session_encrypt }, { "decrypt", session_decrypt },
        { "free", o_gc }, { NULL, NULL } });
    methods(L, K_OGS, (const luaL_Reg[]){ { "pickle", ogs_pickle }, { "id", ogs_id }, { "session_key", ogs_key },
        { "message_index", ogs_index }, { "encrypt", ogs_encrypt }, { "free", o_gc }, { NULL, NULL } });
    methods(L, K_IGS, (const luaL_Reg[]){ { "pickle", igs_pickle }, { "id", igs_id }, { "first_known_index", igs_first_index },
        { "decrypt", igs_decrypt }, { "export", igs_export }, { "free", o_gc }, { NULL, NULL } });
    methods(L, K_SAS, (const luaL_Reg[]){ { "pubkey", sas_pubkey }, { "set_their_key", sas_set_their_key },
        { "bytes", sas_bytes }, { "mac", sas_mac }, { "free", o_gc }, { NULL, NULL } });
    methods(L, K_PKD, (const luaL_Reg[]){ { "decrypt", pkd_decrypt }, { "free", o_gc }, { NULL, NULL } });
    methods(L, K_PKS, (const luaL_Reg[]){ { "sign", pks_sign }, { "free", o_gc }, { NULL, NULL } });
    methods(L, K_UTIL, (const luaL_Reg[]){ { "free", o_gc }, { NULL, NULL } });
    static const luaL_Reg f[] = {
        { "account_new", account_new }, { "account_unpickle", account_unpickle },
        { "session_outbound", session_outbound }, { "session_inbound", session_inbound }, { "session_unpickle", session_unpickle },
        { "ogs_new", ogs_new }, { "ogs_unpickle", ogs_unpickle }, { "igs_new", igs_new }, { "igs_unpickle", igs_unpickle },
        { "sas_new", sas_new }, { "pk_decryption", pkd_new }, { "pk_signing", pks_new }, { "ed25519_verify", ed25519_verify },
        { "random", l_random }, { "sha256", l_sha256 }, { "hmac_sha256", l_hmac }, { "hkdf_sha256", l_hkdf },
        { "pbkdf2", l_pbkdf2 }, { "aes_ctr", l_aes_ctr }, { "b64", l_b64 }, { "unb64", l_unb64 }, { "b58", l_b58 },
        { NULL, NULL } };
    luaL_setfuncs(L, f, 0);
}
