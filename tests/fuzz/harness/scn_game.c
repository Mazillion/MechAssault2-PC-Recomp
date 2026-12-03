/* The game's .ma2map reader (kit/source/game/src/scenario/ma2_scenario.c): archive (plain or block-compressed MGF
 * with its inflate), scenario.ini, the world id remap, and the archive the index build writes back from the
 * scenario's own files (read again here, as the engine would mount it). */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ctype.h>
#include <time.h>
#include "fuzz_common.h"

static const uint8_t *g_in; static size_t g_inlen;
static uint8_t *g_written; static size_t g_written_n;

static void xbox_log_redact(char *text, size_t size) { (void)text; (void)size; }
/* the file reads of the shipped code, served from the fuzz input */
static uint8_t *read_file_w(const wchar_t *path, uint32_t *size)
{
    (void)path;
    if (!g_inlen || g_inlen >= (512u << 20)) return NULL;
    uint8_t *d = (uint8_t *)malloc(g_inlen + 1);
    memcpy(d, g_in, g_inlen); d[g_inlen] = 0; *size = (uint32_t)g_inlen;
    return d;
}
static int write_file_w(const wchar_t *path, const void *data, size_t size)
{
    (void)path;
    free(g_written); g_written = (uint8_t *)malloc(size ? size : 1); memcpy(g_written, data, size); g_written_n = size;
    return 1;
}
static FILETIME file_time(const wchar_t *path) { FILETIME t = {0, 0}; (void)path; return t; }
static void skipped(const wchar_t *path, const wchar_t *why) { (void)path; (void)why; }

#include "slice0.inc"

static int fuzz_one(const uint8_t *data, size_t size)
{
    g_in = data; g_inlen = size;
    Scn *s = load_scenario(L"fuzz.ma2map");
    if (!s) return 0;
    s->slot = 7; s->text_base = 0x100;
    remap_world(s, s->world, s->world_size);
    /* build_index: the scenario's own files go into the index archive at their own paths */
    Writer w = {0};
    for (int f = 0; f < s->mgf.n; f++) {
        const MgfEntry *e = &s->mgf.e[f];
        if (!_stricmp(e->path, "scenario.ini") || !_stricmp(e->path, "world.wdf") || istarts(e->path, "editor/") ||
            istarts(e->path, "audio/")) continue;
        w_add(&w, e->path, s->mgf.raw + e->offset, e->size);
    }
    w_add(&w, "Multiplay/x.wdf", s->world, s->world_size);
    if (w.n && w_write(&w, L"index.mgf")) {
        /* what was written must read back with every file in place */
        Mgf back;
        uint8_t *copy = (uint8_t *)malloc(g_written_n + 1);
        memcpy(copy, g_written, g_written_n); copy[g_written_n] = 0;
        if (!mgf_load(&back, copy, (uint32_t)g_written_n)) { fprintf(stderr, "written index does not load\n"); abort(); }
        for (int i = 0; i < w.n; i++) {
            const MgfEntry *e = mgf_find(&back, w.e[i].path);
            if (!e || e->size != w.e[i].size || (e->size && memcmp(back.raw + e->offset, w.e[i].data, e->size))) {
                fprintf(stderr, "written index lost %s\n", w.e[i].path); abort();
            }
        }
        mgf_free(&back);
    }
    free(w.e);
    for (int i = 0; i < s->nstrings; i++) free(s->strings[i].text);
    free(s->strings); free(s->assets); free(s->world);
    mgf_free(&s->mgf);
    free(s);
    return 0;
}
