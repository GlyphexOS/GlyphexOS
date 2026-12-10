/*
 * GlyphexOS - native library loader (include/glyphex/native.h).
 *
 * Loads an ARM ELF32 shared object (ET_DYN, built with -fPIC -shared
 * -nostdlib) from memory:
 *   1. checks the header (ARM, little endian, ELF32, shared object);
 *   2. copies the PT_LOAD segments into one page-aligned block of RAM
 *      (DRAM is mapped write-back and executable, kernel/arch/mmu.c) and
 *      zero-fills .bss;
 *   3. walks PT_DYNAMIC: symbol / string tables, DT_REL and DT_JMPREL
 *      relocations (R_ARM_RELATIVE, ABS32, GLOB_DAT, JUMP_SLOT - all a
 *      -fPIC library produces), resolving undefined symbols against the
 *      kernel's export table g_ksyms (sorted, binary search);
 *   4. cleans the data cache and invalidates the instruction cache over the
 *      block, checks the library's ABI stamp, runs DT_INIT / DT_INIT_ARRAY.
 * Every missing symbol is logged before the load fails, so the log says at
 * once what a library expects that this kernel does not export.
 *
 * Libraries stay loaded until restart and are shared between processes
 * (their tasks, e.g. the Browser's page loaders, may outlive a process).
 */
#define LOG_TAG "native"
#include <glyphex/native.h>
#include <glyphex/arch.h>
#include <glyphex/klog.h>
#include <glyphex/kprintf.h>
#include <glyphex/kernel.h>

#include <stdlib.h>
#include <string.h>

/* ---- ELF32 (only what is needed) */
#define EI_NIDENT 16
typedef struct { uint8_t e_ident[EI_NIDENT]; uint16_t e_type, e_machine; uint32_t e_version, e_entry, e_phoff, e_shoff,
                 e_flags; uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx; } Elf32_Ehdr;
typedef struct { uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align; } Elf32_Phdr;
typedef struct { int32_t d_tag; uint32_t d_val; } Elf32_Dyn;
typedef struct { uint32_t st_name, st_value, st_size; uint8_t st_info, st_other; uint16_t st_shndx; } Elf32_Sym;
typedef struct { uint32_t r_offset, r_info; } Elf32_Rel;

#define ET_DYN 3
#define EM_ARM 40
#define PT_LOAD 1
#define PT_DYNAMIC 2
#define DT_NULL 0
#define DT_PLTRELSZ 2
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_INIT 12
#define DT_REL 17
#define DT_RELSZ 18
#define DT_JMPREL 23
#define DT_INIT_ARRAY 25
#define DT_INIT_ARRAYSZ 27
#define R_ARM_NONE 0
#define R_ARM_ABS32 2
#define R_ARM_GLOB_DAT 21
#define R_ARM_JUMP_SLOT 22
#define R_ARM_RELATIVE 23

struct native_lib {
    char owner[64], name[48];
    size_t len;                   /* image size (identifies the file version) */
    uint8_t *raw, *base;
    size_t size;
    const Elf32_Sym *symtab;
    const char *strtab;
    uint32_t nsyms;
    struct native_lib *next;
};

static struct native_lib *libs;
static kmutex_t lock;
static bool lock_init;

const void *ksym_find(const char *name)
{
    int lo = 0, hi = g_nksyms - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        int c = strcmp(g_ksyms[m].name, name);
        if (!c) return g_ksyms[m].addr;
        if (c < 0) lo = m + 1; else hi = m - 1;
    }
    return NULL;
}

/* Fatal C library calls in a package's native code stop that package (or
 * the library's own thread), never the whole system: 0.6.1 panicked when
 * QuickJS's leak check (an assert) failed while the Browser closed a page. */
void runtime_native_fault(const char *what) __attribute__((noreturn));
static void native_abort(void) { runtime_native_fault("abort() called"); }
static void native_exit(int status)
{
    char b[48];
    ksnprintf(b, sizeof(b), "exit(%d) called", status);
    runtime_native_fault(b);
}
static void native_assert(const char *file, int line, const char *func, const char *expr)
{
    char b[256];
    ksnprintf(b, sizeof(b), "assertion \"%s\" failed: %s:%d%s%s", expr ? expr : "?", file ? file : "?", line,
              func ? " in " : "", func ? func : "");
    runtime_native_fault(b);
}
static const struct { const char *name; const void *addr; } overrides[] = {
    { "__assert_func", (const void *)native_assert }, { "abort", (const void *)native_abort },
    { "exit", (const void *)native_exit }, { "_exit", (const void *)native_exit },
};

static const void *native_resolve(const char *name)
{
    for (unsigned i = 0; i < sizeof(overrides) / sizeof(overrides[0]); i++)
        if (!strcmp(overrides[i].name, name)) return overrides[i].addr;
    return ksym_find(name);
}

static const Elf32_Sym *lib_find(const struct native_lib *l, const char *name)
{
    for (uint32_t i = 1; i < l->nsyms; i++) {
        const Elf32_Sym *s = &l->symtab[i];
        if (s->st_shndx && s->st_name && ((s->st_other & 3) == 0) && !strcmp(l->strtab + s->st_name, name))
            return s;
    }
    return NULL;
}

void *native_sym(struct native_lib *l, const char *name)
{
    const Elf32_Sym *s = lib_find(l, name);
    return s ? l->base + s->st_value : NULL;
}

#define FAIL(...) do { ksnprintf(err, errlen, __VA_ARGS__); LOGE("%s: %s", name, err); goto fail; } while (0)

static int relocate(struct native_lib *l, const Elf32_Rel *rel, size_t n, int *missing, char *first_missing, size_t fm)
{
    for (size_t i = 0; i < n; i++) {
        uint32_t type = rel[i].r_info & 0xFF, si = rel[i].r_info >> 8;
        if (rel[i].r_offset + 4 > l->size) return -1;
        uint32_t *where = (uint32_t *)(void *)(l->base + rel[i].r_offset);
        uint32_t S = 0;
        if (si) {
            if (si >= l->nsyms) return -1;
            const Elf32_Sym *s = &l->symtab[si];
            const char *sname = l->strtab + s->st_name;
            if (s->st_shndx) S = (uint32_t)(uintptr_t)l->base + s->st_value;      /* defined in the library */
            else {
                const void *k = native_resolve(sname);
                if (!k) {
                    if ((s->st_info >> 4) == 2) { S = 0; }                       /* weak: may stay 0 */
                    else {
                        if (!*missing) ksnprintf(first_missing, fm, "%s", sname);
                        if (*missing < 20) LOGE("%s: needs '%s', which this system does not export", l->name, sname);
                        (*missing)++;
                        continue;
                    }
                } else S = (uint32_t)(uintptr_t)k;
            }
        }
        switch (type) {
        case R_ARM_NONE: break;
        case R_ARM_RELATIVE: *where += (uint32_t)(uintptr_t)l->base; break;
        case R_ARM_ABS32: *where += S; break;
        case R_ARM_GLOB_DAT: case R_ARM_JUMP_SLOT: *where = S; break;
        default: LOGE("%s: relocation type %lu not supported", l->name, (unsigned long)type); return -1;
        }
    }
    return 0;
}

struct native_lib *native_load(const char *owner, const char *name, const void *elf, size_t len, char *err, size_t errlen)
{
    if (!lock_init) { kmutex_init(&lock); lock_init = true; }
    kmutex_lock(&lock);
    for (struct native_lib *l = libs; l; l = l->next)
        if (!strcmp(l->owner, owner) && !strcmp(l->name, name)) {
            kmutex_unlock(&lock);
            if (l->len != len) LOGW("%s of %s changed on the card; the loaded copy stays in use until restart", name, owner);
            return l;
        }
    struct native_lib *l = calloc(1, sizeof(*l));
    const uint8_t *img = elf;
    const Elf32_Ehdr *eh = elf;
    if (!l) FAIL("out of memory");
    ksnprintf(l->owner, sizeof(l->owner), "%s", owner);
    ksnprintf(l->name, sizeof(l->name), "%s", name);
    l->len = len;
    if (len < sizeof(*eh) || memcmp(eh->e_ident, "\x7f" "ELF", 4)) FAIL("not an ELF file");
    if (eh->e_ident[4] != 1 || eh->e_ident[5] != 1) FAIL("not a 32-bit little-endian ELF file");
    if (eh->e_machine != EM_ARM) FAIL("not built for ARM (machine %u)", eh->e_machine);
    if (eh->e_type != ET_DYN) FAIL("not a shared library (build with -fPIC -shared)");
    if (eh->e_phoff + (size_t)eh->e_phnum * sizeof(Elf32_Phdr) > len) FAIL("truncated program headers");
    const Elf32_Phdr *ph = (const Elf32_Phdr *)(const void *)(img + eh->e_phoff);
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    const Elf32_Phdr *dynph = NULL;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD) {
            if (ph[i].p_offset + ph[i].p_filesz > len) FAIL("segment %d beyond the end of the file", i);
            if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr;
            if (ph[i].p_vaddr + ph[i].p_memsz > hi) hi = ph[i].p_vaddr + ph[i].p_memsz;
        } else if (ph[i].p_type == PT_DYNAMIC) dynph = &ph[i];
    }
    if (lo != 0 || hi == 0 || hi > 64u << 20) FAIL("unexpected memory layout (%08lx..%08lx)", (unsigned long)lo, (unsigned long)hi);
    if (!dynph) FAIL("no dynamic section");
    l->size = hi;
    l->raw = malloc(l->size + 4096);
    if (!l->raw) FAIL("not enough memory for %lu KB of code", (unsigned long)(l->size / 1024));
    l->base = (uint8_t *)(((uintptr_t)l->raw + 4095) & ~(uintptr_t)4095);
    memset(l->base, 0, l->size);
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD) memcpy(l->base + ph[i].p_vaddr, img + ph[i].p_offset, ph[i].p_filesz);
    /* dynamic section */
    const Elf32_Dyn *dyn = (const Elf32_Dyn *)(void *)(l->base + dynph->p_vaddr);
    uint32_t rel = 0, relsz = 0, jmprel = 0, pltrelsz = 0, hash = 0, init = 0, init_arr = 0, init_arrsz = 0;
    for (const Elf32_Dyn *d = dyn; d->d_tag != DT_NULL && (const uint8_t *)d < l->base + l->size; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB: l->symtab = (const Elf32_Sym *)(void *)(l->base + d->d_val); break;
        case DT_STRTAB: l->strtab = (const char *)(l->base + d->d_val); break;
        case DT_HASH: hash = d->d_val; break;
        case DT_REL: rel = d->d_val; break;
        case DT_RELSZ: relsz = d->d_val; break;
        case DT_JMPREL: jmprel = d->d_val; break;
        case DT_PLTRELSZ: pltrelsz = d->d_val; break;
        case DT_INIT: init = d->d_val; break;
        case DT_INIT_ARRAY: init_arr = d->d_val; break;
        case DT_INIT_ARRAYSZ: init_arrsz = d->d_val; break;
        default: break;
        }
    }
    if (!l->symtab || !l->strtab || !hash) FAIL("no symbol table (link with --hash-style=sysv)");
    l->nsyms = ((const uint32_t *)(void *)(l->base + hash))[1];      /* nchain = number of symbols */
    int missing = 0;
    char first[64] = "";
    if ((rel && relocate(l, (const Elf32_Rel *)(void *)(l->base + rel), relsz / sizeof(Elf32_Rel), &missing, first, sizeof(first)) < 0) ||
        (jmprel && relocate(l, (const Elf32_Rel *)(void *)(l->base + jmprel), pltrelsz / sizeof(Elf32_Rel), &missing, first, sizeof(first)) < 0))
        FAIL("bad relocation table");
    if (missing) FAIL("needs %d function(s) this system does not have (first: %s); it was built for another GlyphexOS version",
                      missing, first);
    const int *abi = native_sym(l, "glyphex_native_abi");
    if (!abi) FAIL("not a GlyphexOS library (no glyphex_native_abi)");
    if (*abi != GX_NATIVE_ABI) FAIL("built for native ABI %d, this system has %d: update the package", *abi, GX_NATIVE_ABI);
    /* the code was written through the data cache */
    dcache_clean_range(l->base, l->size);
    icache_invalidate_all();
    if (init) ((void (*)(void))(void *)(l->base + init))();
    for (uint32_t i = 0; init_arr && i < init_arrsz / 4; i++) {
        void (*fn)(void) = ((void (**)(void))(void *)(l->base + init_arr))[i];
        if (fn && (uintptr_t)fn != 0xFFFFFFFFu) fn();
    }
    l->next = libs;
    libs = l;
    kmutex_unlock(&lock);
    LOGI("loaded %s of %s: %lu KB at %p (%lu relocations)", name, owner, (unsigned long)(l->size / 1024), (void *)l->base,
         (unsigned long)(relsz / sizeof(Elf32_Rel) + pltrelsz / sizeof(Elf32_Rel)));
    return l;
fail:
    if (l) free(l->raw);
    free(l);
    kmutex_unlock(&lock);
    return NULL;
}

int native_list(char *buf, size_t n)
{
    size_t k = 0;
    buf[0] = 0;
    for (struct native_lib *l = libs; l && k < n; l = l->next)
        k += (size_t)ksnprintf(buf + k, n - k, "%s (%s) %lu KB at %p\n", l->name, l->owner, (unsigned long)(l->size / 1024),
                               (void *)l->base);
    return (int)k;
}

const char *native_owner_of(uintptr_t addr, uintptr_t *offset)
{
    for (struct native_lib *l = libs; l; l = l->next)
        if (addr >= (uintptr_t)l->base && addr < (uintptr_t)l->base + l->size) {
            if (offset) *offset = addr - (uintptr_t)l->base;
            return l->name;
        }
    return NULL;
}
