/*
 * coffer — DEC ANSI state machine parser.
 *
 * Implements Paul Williams' state machine for VT500 series escape
 * sequences (https://vt100.net/emu/dec_ansi_parser) plus Bjoern
 * Hoehrmann's table-driven UTF-8 decoder for printable bytes in the
 * GROUND state. Ill-formed and aborted UTF-8 sequences are replaced per
 * Unicode's substitution of maximal subparts: one U+FFFD per maximal
 * ill-formed subsequence, and a byte that cannot continue a pending
 * sequence is processed afresh after the replacement.
 *
 * The state machine is implemented as a per-state switch. Anywhere
 * transitions (0x18, 0x1A, 0x1B, ESC variants, 0x80-0x9F C1 controls)
 * are checked first on every byte. UTF-8 decoding only runs on bytes
 * that GROUND would have printed; all other bytes flow through the
 * state machine in their raw 8-bit form, matching xterm/foot behavior.
 */

#include "coffer_internal.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Hoehrmann UTF-8 decoder                                             */
/* ------------------------------------------------------------------ */

#define UTF8_ACCEPT 0
#define UTF8_REJECT 12

static const uint8_t utf8d[] = {
    /* The first part of the table maps bytes to character classes. */
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    9,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    7,
    8,
    8,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    2,
    10,
    3,
    3,
    3,
    3,
    3,
    3,
    3,
    3,
    3,
    3,
    3,
    3,
    4,
    3,
    3,
    11,
    6,
    6,
    6,
    5,
    8,
    8,
    8,
    8,
    8,
    8,
    8,
    8,
    8,
    8,
    8,
    /* The second part maps a state and class to a new state. */
    0,
    12,
    24,
    36,
    60,
    96,
    84,
    12,
    12,
    12,
    48,
    72,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    0,
    12,
    12,
    12,
    12,
    12,
    0,
    12,
    0,
    12,
    12,
    12,
    24,
    12,
    12,
    12,
    12,
    12,
    24,
    12,
    24,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    24,
    12,
    12,
    12,
    12,
    12,
    24,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    24,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    36,
    12,
    36,
    12,
    12,
    12,
    36,
    12,
    12,
    12,
    12,
    12,
    36,
    12,
    36,
    12,
    12,
    12,
    36,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
    12,
};

/* Returns the new state. UTF8_ACCEPT means a full codepoint is now in
 * `*codep`. UTF8_REJECT means the byte sequence is invalid. */
static uint32_t utf8_decode(uint32_t *state, uint32_t *codep, uint8_t byte)
{
    uint32_t type = utf8d[byte];
    *codep = (*state != UTF8_ACCEPT)
                 ? (byte & 0x3fu) | (*codep << 6)
                 : (0xffu >> type) & byte;
    *state = utf8d[256 + *state + type];
    return *state;
}

/* ------------------------------------------------------------------ */
/* Action helpers                                                      */
/* ------------------------------------------------------------------ */

static void clear_seq(CfrParser *p)
{
    p->param_count = 0;
    p->param_present = false;
    p->params[0] = 0;
    p->param_is_subparam = 0;
    p->intermediate_count = 0;
}

static void param_digit(CfrParser *p, uint8_t b)
{
    if (p->param_count == 0) {
        p->param_count = 1;
        p->params[0] = 0;
    }
    uint32_t *slot = &p->params[p->param_count - 1];
    /* Cap at 65535 like xterm. */
    if (*slot < 65535) {
        *slot = (*slot * 10u) + (uint32_t)(b - '0');
        if (*slot > 65535)
            *slot = 65535;
    }
    p->param_present = true;
}

static void param_separator(CfrParser *p, bool is_colon)
{
    if (p->param_count < CFR_CSI_PARAM_MAX) {
        p->param_count = (p->param_count == 0) ? 2 : p->param_count + 1;
        p->params[p->param_count - 1] = 0;
        uint8_t idx = (uint8_t)(p->param_count - 1);
        if (is_colon) {
            p->param_is_subparam |= (uint32_t)1u << idx;
        } else {
            p->param_is_subparam &= ~((uint32_t)1u << idx);
        }
    }
    p->param_present = false;
}

static void collect_intermediate(CfrParser *p, uint8_t b)
{
    if (p->intermediate_count < CFR_INTERMEDIATE_MAX) {
        p->intermediates[p->intermediate_count++] = b;
    }
}

static void str_start(CfrParser *p)
{
    p->str_len = 0;
    p->str_truncated = false;
}

static void str_append(CfrParser *p, const uint8_t *block, size_t n)
{
    if (p->str_truncated || n == 0)
        return;
    if (n > CFR_OSC_BUF_MAX || p->str_len > CFR_OSC_BUF_MAX - (uint32_t)n) {
        p->str_truncated = true;
        return;
    }
    uint32_t need = p->str_len + (uint32_t)n;
    if (need > p->str_cap) {
        uint32_t ncap = p->str_cap ? p->str_cap : CFR_OSC_BUF_INIT;
        while (ncap < need)
            ncap *= 2u;
        uint8_t *nb = p->alloc.realloc(p->str_buf, ncap, p->alloc.user);
        if (!nb) {
            p->str_truncated = true;
            return;
        }
        p->str_buf = nb;
        p->str_cap = ncap;
    }
    memcpy(p->str_buf + p->str_len, block, n);
    p->str_len = need;
}

/* ------------------------------------------------------------------ */
/* DCS streaming                                                       */
/* ------------------------------------------------------------------ */

static void dcs_finish(CfrTerm *vt)
{
    /* Sixel (final byte 'q') is finalized internally, not surfaced to the
     * host dcs callback. */
    if (vt->parser.dcs_is_sixel) {
        cfr_sixel_finish(vt);
        vt->parser.dcs_is_sixel = false;
        vt->parser.dcs_initial_sent = false;
        vt->parser.dcs_intro_len = 0;
        return;
    }
    /* Final empty chunk to signal end of DCS to the consumer. */
    if (vt->parser.dcs_initial_sent && vt->callbacks.dcs) {
        vt->callbacks.dcs((const char *)vt->parser.dcs_intro,
                          NULL, 0, true, vt->callback_user);
    }
    vt->parser.dcs_initial_sent = false;
    vt->parser.dcs_intro_len = 0;
}

/* ------------------------------------------------------------------ */
/* State machine                                                       */
/* ------------------------------------------------------------------ */

static bool is_intermediate(uint8_t b) { return b >= 0x20 && b <= 0x2f; }
static bool is_final(uint8_t b) { return b >= 0x40 && b <= 0x7e; }

/*
 * "Anywhere" transitions per the Williams diagram. Returns true if the
 * byte was handled and no further state-specific processing is needed.
 *
 * In UTF-8 mode (the only mode coffer supports) bare 0x80-0x9F bytes
 * are NOT treated as C1 controls in GROUND — they are continuation
 * bytes for multi-byte UTF-8. C1 semantics are only reachable via the
 * 7-bit "ESC X" forms. This matches xterm's UTF-8 behavior.
 *
 * Inside escape/CSI/DCS states we never see 0x80-0x9F as a C1 because
 * the parser only consumes 7-bit-clean control bytes in those paths;
 * payload bytes in OSC/DCS pass through their state handlers directly.
 */
static bool anywhere_transition(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;

    /* CAN, SUB → cancel current sequence and return to ground */
    if (b == 0x18 || b == 0x1a) {
        if (p->state == CFR_STATE_DCS_PASSTHROUGH)
            dcs_finish(vt);
        if (b == 0x1a)
            cfr_execute_c0(vt, b);
        p->state = CFR_STATE_GROUND;
        clear_seq(p);
        return true;
    }
    /* ESC: enter ESCAPE state regardless. */
    if (b == 0x1b) {
        if (p->state == CFR_STATE_DCS_PASSTHROUGH)
            dcs_finish(vt);
        p->state = CFR_STATE_ESCAPE;
        clear_seq(p);
        p->utf8_state = UTF8_ACCEPT;
        return true;
    }
    return false;
}

/* The pending prefix is a maximal ill-formed subsequence: print one U+FFFD
 * for it and reset the decoder. */
static void utf8_replace_partial(CfrTerm *vt)
{
    CfrParser *p = &vt->parser;
    p->utf8_state = UTF8_ACCEPT;
    p->utf8_codepoint = 0;
    cfr_print_codepoint(vt, 0xFFFDu);
}

/* Decode one byte in GROUND per Unicode's substitution of maximal subparts:
 * a byte that cannot continue the pending sequence ends it with one U+FFFD
 * and is then processed from the accept state. A continuation byte rejected
 * in context ends the consumed prefix with one U+FFFD and is retried from
 * accept, so E1 E1 80 80 yields U+FFFD followed by U+1000 rather than
 * swallowing the second lead. */
static void utf8_feed_ground(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (p->utf8_state != UTF8_ACCEPT && (b & 0xC0u) != 0x80u)
        utf8_replace_partial(vt);

    for (;;) {
        uint32_t before = p->utf8_state;
        uint32_t st = utf8_decode(&p->utf8_state, &p->utf8_codepoint, b);
        if (st == UTF8_ACCEPT) {
            cfr_print_codepoint(vt, p->utf8_codepoint);
            return;
        }
        if (st != UTF8_REJECT)
            return; /* waiting for continuation bytes */
        if (before == UTF8_ACCEPT) {
            /* A stray continuation byte or invalid lead on its own. */
            utf8_replace_partial(vt);
            return;
        }
        utf8_replace_partial(vt);
    }
}

static void state_ground(CfrTerm *vt, uint8_t b)
{
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (b == 0x7f) {
        /* DEL ignored in ground per the diagram. */
        return;
    }
    /* UTF-8 decode for 0x20..0x7e ASCII and 0xC0+ multibyte leads. */
    if (b < 0x80) {
        cfr_print_codepoint(vt, (uint32_t)b);
        return;
    }
    utf8_feed_ground(vt, b);
}

static void state_escape(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        p->state = CFR_STATE_ESCAPE_INTERMEDIATE;
        return;
    }
    /* Final byte. */
    switch (b) {
    case 0x5b:
        p->state = CFR_STATE_CSI_ENTRY;
        clear_seq(p);
        return; /* [ */
    case 0x5d:
        p->state = CFR_STATE_OSC_STRING;
        str_start(p);
        return; /* ] */
    case 0x50:
        p->state = CFR_STATE_DCS_ENTRY;
        clear_seq(p);
        return; /* P */
    case 0x58:
    case 0x5e:
        p->state = CFR_STATE_SOS_PM_STRING;
        return; /* X ^ */
    case 0x5f:
        p->state = CFR_STATE_APC_STRING;
        str_start(p);
        return; /* _ */
    default:
        cfr_esc_dispatch(vt, b);
        p->state = CFR_STATE_GROUND;
        return;
    }
}

static void state_escape_intermediate(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        return;
    }
    /* Final */
    cfr_esc_dispatch(vt, b);
    p->state = CFR_STATE_GROUND;
}

static void state_csi_entry(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (b >= '0' && b <= '9') {
        param_digit(p, b);
        p->state = CFR_STATE_CSI_PARAM;
        return;
    }
    if (b == ';' || b == ':') {
        param_separator(p, b == ':');
        p->state = CFR_STATE_CSI_PARAM;
        return;
    }
    if (b >= '<' && b <= '?') { /* private markers: < = > ? */
        collect_intermediate(p, b);
        p->state = CFR_STATE_CSI_PARAM;
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        p->state = CFR_STATE_CSI_INTERMEDIATE;
        return;
    }
    if (is_final(b)) {
        cfr_csi_dispatch(vt, b);
        p->state = CFR_STATE_GROUND;
        return;
    }
    p->state = CFR_STATE_CSI_IGNORE;
}

static void state_csi_param(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (b >= '0' && b <= '9') {
        param_digit(p, b);
        return;
    }
    if (b == ';' || b == ':') {
        param_separator(p, b == ':');
        return;
    }
    if (b >= '<' && b <= '?') {
        /* Mid-parameter private markers are ignored after CSI_ENTRY. */
        p->state = CFR_STATE_CSI_IGNORE;
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        p->state = CFR_STATE_CSI_INTERMEDIATE;
        return;
    }
    if (is_final(b)) {
        cfr_csi_dispatch(vt, b);
        p->state = CFR_STATE_GROUND;
        return;
    }
    p->state = CFR_STATE_CSI_IGNORE;
}

static void state_csi_intermediate(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        return;
    }
    if (b >= 0x30 && b <= 0x3f) {
        p->state = CFR_STATE_CSI_IGNORE;
        return;
    }
    if (is_final(b)) {
        cfr_csi_dispatch(vt, b);
        p->state = CFR_STATE_GROUND;
        return;
    }
    p->state = CFR_STATE_CSI_IGNORE;
}

static void state_csi_ignore(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20) {
        cfr_execute_c0(vt, b);
        return;
    }
    if (is_final(b)) {
        p->state = CFR_STATE_GROUND;
        return;
    }
    /* swallow */
}

static void state_dcs_entry(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20)
        return; /* ignore */
    if (b >= '0' && b <= '9') {
        param_digit(p, b);
        p->state = CFR_STATE_DCS_PARAM;
        return;
    }
    if (b == ';' || b == ':') {
        param_separator(p, b == ':');
        p->state = CFR_STATE_DCS_PARAM;
        return;
    }
    if (b >= '<' && b <= '?') {
        collect_intermediate(p, b);
        p->state = CFR_STATE_DCS_PARAM;
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        p->state = CFR_STATE_DCS_INTERMEDIATE;
        return;
    }
    if (is_final(b)) {
        cfr_dcs_hook(vt, b);
        p->state = CFR_STATE_DCS_PASSTHROUGH;
        return;
    }
    p->state = CFR_STATE_DCS_IGNORE;
}

static void state_dcs_param(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20)
        return;
    if (b >= '0' && b <= '9') {
        param_digit(p, b);
        return;
    }
    if (b == ';' || b == ':') {
        param_separator(p, b == ':');
        return;
    }
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        p->state = CFR_STATE_DCS_INTERMEDIATE;
        return;
    }
    if (is_final(b)) {
        cfr_dcs_hook(vt, b);
        p->state = CFR_STATE_DCS_PASSTHROUGH;
        return;
    }
    if (b >= '<' && b <= '?') {
        p->state = CFR_STATE_DCS_IGNORE;
        return;
    }
    p->state = CFR_STATE_DCS_IGNORE;
}

static void state_dcs_intermediate(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    if (b < 0x20)
        return;
    if (is_intermediate(b)) {
        collect_intermediate(p, b);
        return;
    }
    if (is_final(b)) {
        cfr_dcs_hook(vt, b);
        p->state = CFR_STATE_DCS_PASSTHROUGH;
        return;
    }
    if (b >= 0x30 && b <= 0x3f) {
        p->state = CFR_STATE_DCS_IGNORE;
        return;
    }
    p->state = CFR_STATE_DCS_IGNORE;
}

static void state_dcs_passthrough(CfrTerm *vt, uint8_t b)
{
    /* ESC and 0x9C terminate; both are handled by anywhere_transition. */
    cfr_dcs_put(vt, b);
}

static void state_dcs_ignore(CfrTerm *vt, uint8_t b)
{
    (void)vt;
    (void)b;
    /* Swallow until ST (handled by anywhere_transition). */
}

static void state_osc_string(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    /* BEL terminates per xterm extension. ST (ESC \ or 0x9C) handled
     * by anywhere_transition / state_escape. */
    if (b == 0x07) {
        if (!p->str_truncated)
            cfr_osc_dispatch(vt, p->str_buf, p->str_len);
        p->state = CFR_STATE_GROUND;
        return;
    }
    if (b < 0x20) {
        /* xterm tolerates CR/LF in OSC; otherwise the C0 control aborts. */
        if (b == 0x0a || b == 0x0d)
            return;
        p->state = CFR_STATE_GROUND;
        return;
    }
    str_append(p, &b, 1);
}

static void state_sos_pm(CfrTerm *vt, uint8_t b)
{
    (void)vt;
    (void)b;
    /* Swallow until terminated by ESC \ / 0x9C / 0x18 / 0x1A. */
}

static void state_apc_string(CfrTerm *vt, uint8_t b)
{
    CfrParser *p = &vt->parser;
    /* BEL terminates per xterm extension. ST (ESC \ or 0x9C) handled
     * by anywhere_transition / state_escape. */
    if (b == 0x07) {
        if (!p->str_truncated)
            cfr_apc_dispatch(vt, p->str_buf, p->str_len);
        p->state = CFR_STATE_GROUND;
        return;
    }
    if (b < 0x20) {
        /* C0 controls other than BEL abort the APC string. */
        p->state = CFR_STATE_GROUND;
        return;
    }
    str_append(p, &b, 1);
}

/* Special: ESCAPE state on 0x5C (\) terminates strings (ST). */
static void escape_st_check(CfrTerm *vt, uint8_t b, bool *handled)
{
    CfrParser *p = &vt->parser;
    if (p->state != CFR_STATE_ESCAPE || b != 0x5c) {
        *handled = false;
        return;
    }
    /* ESC \ is the 7-bit ST. Terminate any active string. */
    *handled = true;
    /* Look at where we came from: the parser doesn't record that
     * directly, so we infer from any open string state at ESC entry. */
    /* In practice: ESC fires anywhere_transition which clears DCS,
     * so the only string state surviving ESC is OSC, which we handle
     * here. */
    (void)vt;
    p->state = CFR_STATE_GROUND;
}

/* ------------------------------------------------------------------ */
/* Entry points                                                        */
/* ------------------------------------------------------------------ */

void cfr_parser_init(CfrParser *p)
{
    memset(p, 0, sizeof(*p));
    p->state = CFR_STATE_GROUND;
    p->utf8_state = UTF8_ACCEPT;
}

void cfr_parser_feed(CfrTerm *vt, const uint8_t *bytes, size_t len)
{
    CfrParser *p = &vt->parser;
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = bytes[i];

        /* Long strings carry base64 and image payloads. Take every run of
         * ordinary bytes (>= 0x20, so 0x80+ is content and not a C1
         * terminator) in one append; control bytes stay with the per-byte
         * state handlers below. */
        if ((p->state == CFR_STATE_OSC_STRING ||
             p->state == CFR_STATE_APC_STRING) &&
            b >= 0x20) {
            size_t run = 1;
            while (i + run < len && bytes[i + run] >= 0x20)
                run++;
            str_append(p, bytes + i, run);
            i += run - 1; /* the loop increment adds the last one */
            continue;
        }

        /* OSC accepts 8-bit bytes through ST/BEL termination, so the
         * anywhere check for ESC is the only one that should fire
         * inside an OSC string. */
        if (p->state == CFR_STATE_OSC_STRING) {
            if (b == 0x1b) {
                /* ESC \ pending — finish OSC, then go to ESCAPE. */
                if (!p->str_truncated)
                    cfr_osc_dispatch(vt, p->str_buf, p->str_len);
                p->state = CFR_STATE_ESCAPE;
                clear_seq(p);
                p->utf8_state = UTF8_ACCEPT;
                continue;
            }
            /* Note: in UTF-8 mode (always, for cfr) we do NOT treat bare
             * 0x9C as the C1 ST. Many UTF-8 codepoints encode 0x9C as
             * their trailing continuation byte (e.g. U+201C "left double
             * quotation mark" is 0xE2 0x80 0x9C); aborting the OSC there
             * would emit a partial codepoint and break consumers like
             * GTK/Pango that validate UTF-8 strictly. Only ESC \ and BEL
             * terminate. */
            state_osc_string(vt, b);
            continue;
        }

        /* APC follows the same pattern as OSC. */
        if (p->state == CFR_STATE_APC_STRING) {
            if (b == 0x1b) {
                /* ESC \ pending — finish APC, then go to ESCAPE. */
                if (!p->str_truncated)
                    cfr_apc_dispatch(vt, p->str_buf, p->str_len);
                p->state = CFR_STATE_ESCAPE;
                clear_seq(p);
                p->utf8_state = UTF8_ACCEPT;
                continue;
            }
            state_apc_string(vt, b);
            continue;
        }

        /* A pending UTF-8 prefix only lives in GROUND. Any byte that cannot
         * continue it ends the maximal ill-formed prefix with one U+FFFD
         * before that byte is handled (it may be a control, ESC, a new
         * lead or printable ASCII). */
        if (p->state == CFR_STATE_GROUND && p->utf8_state != UTF8_ACCEPT &&
            (b & 0xC0u) != 0x80u)
            utf8_replace_partial(vt);

        if (anywhere_transition(vt, b))
            continue;

        /* ESC then 0x5C → ST. Handled before state dispatch so we
         * don't try to esc_dispatch a backslash. */
        if (p->state == CFR_STATE_ESCAPE && b == 0x5c) {
            p->state = CFR_STATE_GROUND;
            continue;
        }

        switch (p->state) {
        case CFR_STATE_GROUND:
            if (b >= 0x20u && b <= 0x7Eu) {
                /* A printable ASCII byte cannot be an ESC/CAN/SUB (the
                 * anywhere check above already ran for it, and the rest
                 * of the run is ASCII too), and outside the DEC graphics
                 * charset and IRM it prints as one width-1 cell: take
                 * the whole run in one grid pass. A 0 return means a
                 * precondition failed and the byte goes per-codepoint. */
                size_t run = cfr_print_ascii_run(vt, bytes + i, len - i);
                if (run > 0) {
                    i += run - 1; /* the loop increment adds the last one */
                    break;
                }
            }
            state_ground(vt, b);
            break;
        case CFR_STATE_ESCAPE:
            state_escape(vt, b);
            break;
        case CFR_STATE_ESCAPE_INTERMEDIATE:
            state_escape_intermediate(vt, b);
            break;
        case CFR_STATE_CSI_ENTRY:
            state_csi_entry(vt, b);
            break;
        case CFR_STATE_CSI_PARAM:
            state_csi_param(vt, b);
            break;
        case CFR_STATE_CSI_INTERMEDIATE:
            state_csi_intermediate(vt, b);
            break;
        case CFR_STATE_CSI_IGNORE:
            state_csi_ignore(vt, b);
            break;
        case CFR_STATE_DCS_ENTRY:
            state_dcs_entry(vt, b);
            break;
        case CFR_STATE_DCS_PARAM:
            state_dcs_param(vt, b);
            break;
        case CFR_STATE_DCS_INTERMEDIATE:
            state_dcs_intermediate(vt, b);
            break;
        case CFR_STATE_DCS_PASSTHROUGH:
            state_dcs_passthrough(vt, b);
            break;
        case CFR_STATE_DCS_IGNORE:
            state_dcs_ignore(vt, b);
            break;
        case CFR_STATE_OSC_STRING: /* handled above */
            break;
        case CFR_STATE_SOS_PM_STRING:
            state_sos_pm(vt, b);
            break;
        case CFR_STATE_APC_STRING:
            state_apc_string(vt, b);
            break;
        }
    }
    /* Suppress unused warning for the helper kept for documentation. */
    (void)escape_st_check;
}
