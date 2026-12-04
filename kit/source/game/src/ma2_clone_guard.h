/* 1.2.4 CloneGuard: an entity set never copies a member list whose end lies before its begin (soak 1.2.4, Finding 3).
 *
 * MoeEntitySet_CloneProps (sub_000B7000, vtable 0x004643D0 slot 0x40; thiscall this, src, flag) copies the source set's
 * member list (a vector of entity pointers: begin at +0x64, end at +0x68) into this set with PtrVec_AssignRange
 * (sub_002B32C0) when flag is 0. On Rush Hour in Base War, when frames are long (20-57 fps: 12 bots, or a busy PC) the
 * source's list is not a list: the copy asked HeapAlloc for end - begin = -5064384 bytes, Memory.cpp's Verify failed and
 * the game froze for good (3 of 3 slow runs; 0 of 3 fast ones).
 *
 * The guard runs before the copy. It reads the source's begin and end and, when they cannot be a list of entity pointers
 * (end before begin, a length that is not whole pointers, more than MA2_CG_MAX_BYTES, or outside guest memory), the
 * copy is skipped: this set keeps the members it had, and the rest of CloneProps runs as before. A good list is copied
 * by the game's own code, unchanged. RECOMP_CLONE_GUARD=0 = up to 1.2.3.
 *
 * Pure logic over a small memory interface (recomp_manual.c gives it the guest memory; tests/game/clone_guard_test.c
 * gives it a fake one). */
#ifndef MA2_CLONE_GUARD_H
#define MA2_CLONE_GUARD_H
#include <stdint.h>

#define MA2_CG_BEGIN 0x64u                 /* the member list in a MoeEntitySet: begin, end (, capacity) */
#define MA2_CG_END 0x68u
#define MA2_CG_MAX_BYTES 0x400000u         /* 1 M members: far beyond any level (a whole map has a few thousand entities) */

typedef struct ma2_cg_mem {
    void *ctx;
    int (*ok)(void *ctx, uint32_t va, uint32_t len);       /* a readable guest range */
    uint32_t (*rd)(void *ctx, uint32_t va);
} ma2_cg_mem;

enum { MA2_CG_COPY = 0, MA2_CG_NO_SOURCE, MA2_CG_REVERSED, MA2_CG_RAGGED, MA2_CG_HUGE, MA2_CG_OUTSIDE };

/* What to do with CloneProps(this, src, 0): MA2_CG_COPY (the list is good: let the game copy it) or why it is skipped. */
static int ma2_clone_guard_check(const ma2_cg_mem *m, uint32_t src, uint32_t *begin, uint32_t *end)
{
    uint32_t b, e;
    *begin = *end = 0;
    if (!m->ok(m->ctx, src + MA2_CG_BEGIN, 8)) return MA2_CG_NO_SOURCE;
    b = m->rd(m->ctx, src + MA2_CG_BEGIN);
    e = m->rd(m->ctx, src + MA2_CG_END);
    *begin = b; *end = e;
    if (e < b) return MA2_CG_REVERSED;
    if ((e - b) & 3u) return MA2_CG_RAGGED;
    if (e - b > MA2_CG_MAX_BYTES) return MA2_CG_HUGE;
    if (e != b && !m->ok(m->ctx, b, e - b)) return MA2_CG_OUTSIDE;
    return MA2_CG_COPY;
}

static const char *ma2_clone_guard_why(int why)
{
    switch (why) {
    case MA2_CG_NO_SOURCE: return "no source set";
    case MA2_CG_REVERSED: return "end before begin";
    case MA2_CG_RAGGED: return "not whole pointers";
    case MA2_CG_HUGE: return "too long";
    case MA2_CG_OUTSIDE: return "outside guest memory";
    default: return "ok";
    }
}
#endif
