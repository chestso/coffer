/*
 * coffer — per-page style intern table.
 *
 * Layout:
 *   page->styles.entries[]: dense array of CfrStyle, indexed by style id.
 *   page->styles.index[]:   open-addressed hash table mapping
 *                           (slot = hash & (index_capacity-1)) -> entry id.
 *
 * Slot value `UINT32_MAX` means empty. Style id 0 is reserved for the
 * page's default style and is never inserted via the hash path; we
 * special-case it with a memcmp so cells initialized via memset (id = 0)
 * resolve correctly.
 *
 * Growth: entries doubles when count == capacity. Index doubles (and
 * is rebuilt) when load factor exceeds 70%. Both events are rare in
 * a typical session.
 */

#include "coffer_internal.h"

#include <string.h>

#define STYLE_INDEX_EMPTY UINT32_MAX

/* Style id 0 is reserved for the page's default style. Zeroed style
 * colors are defaults (CFR_COLOR_KIND_DEFAULT == 0), so { 0 } is the
 * whole default style. */
static const CfrStyle DEFAULT_STYLE = { 0 };

/* The intern table hashes and compares raw bytes, so these structs must
 * have no implicit padding. If a member is added or reordered, update
 * the expected sizes (and CfrStyleColor's explicit `reserved` field). */
typedef char cfr_style_color_no_padding[sizeof(CfrStyleColor) == 8 ? 1 : -1];
typedef char cfr_style_no_padding[sizeof(CfrStyle) == 28 ? 1 : -1];

/* Mix the seven 32-bit words of a style. The final xor-shift feeds the
 * high bits back into the low bits, which the open-addressed index uses. */
static uint32_t style_hash(const CfrStyle *style)
{
    uint32_t words[7];
    memcpy(words, style, sizeof(words));
    uint32_t h = 0x9e3779b9u;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        h ^= words[i];
        h *= 0x85ebca6bu;
        h ^= h >> 15;
    }
    return h;
}

static bool ensure_init(CfrTerm *vt, CfrPage *page)
{
    if (page->styles.entries)
        return true;
    page->styles.capacity = CFR_STYLES_INIT;
    page->styles.entries = cfr_alloc(vt, page->styles.capacity * sizeof(CfrStyle));
    if (!page->styles.entries) {
        page->styles.capacity = 0;
        return false;
    }
    /* Slot 0 = default style. */
    page->styles.entries[0] = DEFAULT_STYLE;
    page->styles.count = 1;

    /* Index sized 2x so open addressing has headroom from the start. */
    page->styles.index_capacity = CFR_STYLES_INIT * 2;
    page->styles.index = cfr_alloc(
        vt, page->styles.index_capacity * sizeof(uint32_t));
    if (!page->styles.index) {
        cfr_dealloc(vt, page->styles.entries);
        page->styles.entries = NULL;
        page->styles.capacity = 0;
        page->styles.count = 0;
        page->styles.index_capacity = 0;
        return false;
    }
    for (uint32_t i = 0; i < page->styles.index_capacity; ++i)
        page->styles.index[i] = STYLE_INDEX_EMPTY;
    return true;
}

static bool grow_index(CfrTerm *vt, CfrPage *page)
{
    uint32_t new_cap = page->styles.index_capacity * 2;
    uint32_t *new_index = cfr_alloc(vt, new_cap * sizeof(uint32_t));
    if (!new_index)
        return false;
    for (uint32_t i = 0; i < new_cap; ++i)
        new_index[i] = STYLE_INDEX_EMPTY;
    /* Re-insert each non-default entry. */
    uint32_t mask = new_cap - 1;
    for (uint32_t e = 1; e < page->styles.count; ++e) {
        uint32_t h = style_hash(&page->styles.entries[e]);
        uint32_t slot = h & mask;
        while (new_index[slot] != STYLE_INDEX_EMPTY)
            slot = (slot + 1) & mask;
        new_index[slot] = e;
    }
    cfr_dealloc(vt, page->styles.index);
    page->styles.index = new_index;
    page->styles.index_capacity = new_cap;
    return true;
}

static bool grow_entries(CfrTerm *vt, CfrPage *page)
{
    uint32_t new_cap = page->styles.capacity * 2;
    CfrStyle *ne = cfr_realloc(
        vt, page->styles.entries, new_cap * sizeof(CfrStyle));
    if (!ne)
        return false;
    page->styles.entries = ne;
    page->styles.capacity = new_cap;
    return true;
}

bool cfr_style_intern(CfrTerm *vt, CfrPage *page, const CfrStyle *style,
                      uint32_t *out_id)
{
    if (!page) {
        *out_id = 0;
        return true;
    }
    /* Default style → reserved id 0, no allocation. */
    if (memcmp(style, &DEFAULT_STYLE, sizeof(*style)) == 0) {
        *out_id = 0;
        return true;
    }

    if (!ensure_init(vt, page))
        return false;

    uint32_t last_id = page->styles.last_id;
    if (memcmp(&page->styles.entries[last_id], style, sizeof(*style)) == 0) {
        *out_id = last_id;
        return true;
    }

    uint32_t hash = style_hash(style);
    uint32_t mask = page->styles.index_capacity - 1;
    uint32_t slot = hash & mask;

    /* Probe for either a match or an empty slot. */
    for (;;) {
        uint32_t entry_idx = page->styles.index[slot];
        if (entry_idx == STYLE_INDEX_EMPTY) {
            /* Insert. */
            if (page->styles.count >= page->styles.capacity) {
                if (!grow_entries(vt, page))
                    return false;
            }
            uint32_t new_id = page->styles.count++;
            page->styles.entries[new_id] = *style;
            page->styles.index[slot] = new_id;
            page->styles.last_id = new_id;

            /* Invariant: a freshly stored entry must reflect the source
             * style. If grow_entries returned a stale or corrupted
             * pointer, this catches it before downstream cells reference
             * the bogus id. */
            CFR_BUG_CHECK(
                memcmp(&page->styles.entries[new_id], style, sizeof(*style)) == 0,
                "style intern wrote id=%u but readback differs (count=%u cap=%u)",
                new_id, page->styles.count, page->styles.capacity);

            /* Maintain load factor < 70%. Rebuild rehashes; the just-
             * placed entry's slot may move, which is fine. A failed
             * rebuild leaves a valid, merely dense, index — the entry is
             * still findable, so it is not an intern failure. */
            if (page->styles.count * 10 > page->styles.index_capacity * 7) {
                grow_index(vt, page);
            }
            *out_id = new_id;
            return true;
        }
        if (memcmp(&page->styles.entries[entry_idx], style, sizeof(*style)) == 0) {
            page->styles.last_id = entry_idx;
            *out_id = entry_idx;
            return true;
        }
        slot = (slot + 1) & mask;
    }
}

const CfrStyle *cfr_style_lookup(const CfrPage *page, uint32_t id)
{
    if (id == 0) {
        /* If the page has been initialized, entries[0] holds the
         * default; otherwise return the static default. Both yield
         * stable pointers within a single page lifetime, which is what
         * callers need. */
        if (page && page->styles.entries)
            return &page->styles.entries[0];
        return &DEFAULT_STYLE;
    }
    if (!page || id >= page->styles.count)
        return NULL;
    return &page->styles.entries[id];
}
