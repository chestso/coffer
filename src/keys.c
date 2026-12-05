/*
 * coffer — keyboard, text, mouse, and paste emit.
 *
 * All emit paths run through cfr_emit_bytes which forwards to the
 * registered output callback (the embedder writes those bytes to the
 * PTY).
 *
 * Key encoding follows the kitty keyboard protocol:
 *
 *   - the legacy encoder (no flags active) sends text keys as UTF-8, the
 *     C0 keys as their bytes, arrows/Home/End/F1-F4 in SS3 form under
 *     DECCKM, and the rest as the xterm CSI sequences.
 *   - Disambiguate (0b1) pulls Escape and modified text keys into CSI-u.
 *   - Report event types (0b10) tags repeats `:2` and releases `:3` in the
 *     modifiers field; without it a repeat is a press and a release is
 *     dropped.
 *   - Report alternate keys (0b100) adds the shifted form as a sub-field
 *     of the key parameter while Shift is held.
 *   - Report all keys as escape codes (0b1000) turns text keys and
 *     modifier keys into CSI-u key events.
 *   - Report associated text (0b10000), an enhancement to Report all
 *     keys, appends the character the key would insert as a third
 *     parameter of the CSI-u form.
 *
 * Mouse encoding emits SGR (1006) form when that mode is active,
 * X10/normal (1000) otherwise. Wheel events use button codes 64/65
 * per xterm.
 */

#include "coffer_internal.h"

#include <stdio.h>
#include <string.h>

void cfr_emit_bytes(CfrTerm *vt, const uint8_t *bytes, size_t len)
{
    if (!vt || !bytes || len == 0)
        return;
    if (vt->callbacks.output)
        vt->callbacks.output(bytes, len, vt->callback_user);
}

static void emit_str(CfrTerm *vt, const char *s)
{
    cfr_emit_bytes(vt, (const uint8_t *)s, strlen(s));
}

/* Kitty keyboard protocol flag bits we honour. */
#define KITTY_FLAG_DISAMBIGUATE      0x1u
#define KITTY_FLAG_REPORT_TYPES      0x2u
#define KITTY_FLAG_REPORT_ALTERNATES 0x4u
#define KITTY_FLAG_REPORT_ALL        0x8u
#define KITTY_FLAG_REPORT_TEXT       0x10u

/* The modifier bits of the kitty protocol's modifiers field. */
#define KITTY_MOD_SHIFT     1u
#define KITTY_MOD_ALT       2u
#define KITTY_MOD_CTRL      4u
#define KITTY_MOD_SUPER     8u
#define KITTY_MOD_HYPER     16u
#define KITTY_MOD_META      32u
#define KITTY_MOD_CAPS_LOCK 64u
#define KITTY_MOD_NUM_LOCK  128u
#define KITTY_MOD_LOCKS     (KITTY_MOD_CAPS_LOCK | KITTY_MOD_NUM_LOCK)

static bool kitty_active(CfrTerm *vt, uint32_t bit)
{
    return (vt->kitty_kb_stack[vt->kitty_kb_depth] & bit) != 0;
}

static uint32_t kitty_flags(const CfrTerm *vt)
{
    return vt->kitty_kb_stack[vt->kitty_kb_depth];
}

/* The modifiers field value is 1 + the bit set. The legacy mode has no
 * encoding for the lock modifiers; a program that has asked for any
 * enhancement gets them. */
static unsigned kitty_mods(CfrTerm *vt, CfrMods m)
{
    unsigned v = 0;
    if (m & CFR_MOD_SHIFT)
        v |= KITTY_MOD_SHIFT;
    if (m & CFR_MOD_ALT)
        v |= KITTY_MOD_ALT;
    if (m & CFR_MOD_CTRL)
        v |= KITTY_MOD_CTRL;
    if (m & CFR_MOD_SUPER)
        v |= KITTY_MOD_SUPER;
    if (m & CFR_MOD_HYPER)
        v |= KITTY_MOD_HYPER;
    if (m & CFR_MOD_META)
        v |= KITTY_MOD_META;
    if (m & CFR_MOD_CAPS_LOCK)
        v |= KITTY_MOD_CAPS_LOCK;
    if (m & CFR_MOD_NUM_LOCK)
        v |= KITTY_MOD_NUM_LOCK;
    if (kitty_flags(vt) == 0)
        v &= ~KITTY_MOD_LOCKS;
    return v;
}

/* A release without `Report event types` has no encoding at all. */
static bool event_silent(CfrTerm *vt, CfrKeyEvent event)
{
    return event == CFR_KEY_RELEASE &&
           !kitty_active(vt, KITTY_FLAG_REPORT_TYPES);
}

/* Without `Report event types` a repeat is just another press. */
static CfrKeyEvent event_action(CfrTerm *vt, CfrKeyEvent event)
{
    if (event == CFR_KEY_REPEAT &&
        !kitty_active(vt, KITTY_FLAG_REPORT_TYPES))
        return CFR_KEY_PRESS;
    return event;
}

void cfr_kitty_kb_screen_switch(CfrTerm *vt)
{
    if (!vt)
        return;
    uint32_t stack[16];
    memcpy(stack, vt->kitty_kb_stack, sizeof(stack));
    memcpy(vt->kitty_kb_stack, vt->kitty_kb_saved_stack, sizeof(stack));
    memcpy(vt->kitty_kb_saved_stack, stack, sizeof(stack));
    uint8_t depth = vt->kitty_kb_depth;
    vt->kitty_kb_depth = vt->kitty_kb_saved_depth;
    vt->kitty_kb_saved_depth = depth;
}

void cfr_kitty_kb_reset_all(CfrTerm *vt)
{
    if (!vt)
        return;
    memset(vt->kitty_kb_stack, 0, sizeof(vt->kitty_kb_stack));
    memset(vt->kitty_kb_saved_stack, 0, sizeof(vt->kitty_kb_saved_stack));
    vt->kitty_kb_depth = 0;
    vt->kitty_kb_saved_depth = 0;
}

void cfr_kitty_kb_pop(CfrTerm *vt, int levels)
{
    if (!vt)
        return;

    /* A count of zero or less pops the whole stack. */
    if (levels <= 0)
        levels = vt->kitty_kb_depth;

    /* Never pop below the baseline: index 0 stays zero, which is the
     * legacy (protocol off) behaviour. */
    while (levels-- > 0 && vt->kitty_kb_depth > 0) {
        vt->kitty_kb_stack[vt->kitty_kb_depth] = 0;
        vt->kitty_kb_depth--;
    }
}

uint32_t cfr_get_kitty_kb_flags(const CfrTerm *vt)
{
    if (!vt)
        return 0;
    return vt->kitty_kb_stack[vt->kitty_kb_depth];
}

int cfr_get_kitty_kb_state(const CfrTerm *vt, uint32_t *flags, int *depth)
{
    if (!vt)
        return 0;
    if (flags)
        *flags = vt->kitty_kb_stack[vt->kitty_kb_depth];
    if (depth)
        *depth = (int)vt->kitty_kb_depth;
    return 1;
}

/* Emit `CSI <key>[:<shifted>] ; <mods>[:<event>] [;<text>] <trailer>`.
 * The key number is omitted when it is the protocol's default 1 and no
 * parameter follows; the modifier value is omitted when it is the
 * default 1 and the event is a press. A key number of 1 is written when
 * either parameter follows, since the parameters are positional — and
 * the text parameter keeps an empty modifiers field in front of it for
 * the same reason. `shifted` and `text` are 0 when absent. */
static void emit_csi_key_full(CfrTerm *vt, uint32_t key, char trailer,
                              unsigned mods, CfrKeyEvent action,
                              uint32_t shifted, uint32_t text)
{
    bool mods_field = mods != 0 || action != CFR_KEY_PRESS;
    bool second = mods_field || text != 0;
    char buf[64];
    int n = 0;
    n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\x1b[");
    if (key != 1 || shifted || second)
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "%u", key);
    if (shifted)
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, ":%u", shifted);
    if (second) {
        if (mods_field) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";%u", mods + 1);
            if (action != CFR_KEY_PRESS)
                n += snprintf(buf + n, sizeof(buf) - (size_t)n, ":%d",
                              (int)action);
        } else {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";");
        }
    }
    if (text)
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";%u", text);
    snprintf(buf + n, sizeof(buf) - (size_t)n, "%c", trailer);
    emit_str(vt, buf);
}

static void emit_csi_key(CfrTerm *vt, uint32_t key, char trailer, unsigned mods,
                         CfrKeyEvent action)
{
    emit_csi_key_full(vt, key, trailer, mods, action, 0, 0);
}

/* Emit the xterm modifyOtherKeys tilde form `CSI 27 ; <mod> ; <code> ~`
 * for a modified key. Code 27 is xterm's reserved "modified non-function
 * key" slot. modifyOtherKeys is a different protocol: it has no event
 * types, so a repeat is the sequence again and a release emits nothing. */
static void emit_modify_other(CfrTerm *vt, uint32_t code, unsigned mods,
                              CfrKeyEvent event)
{
    if (event == CFR_KEY_RELEASE)
        return;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "\x1b[27;%u;%u~", mods + 1, code);
    cfr_emit_bytes(vt, (const uint8_t *)buf, (size_t)n);
}

/* Ctrl+<key> mapped to its C0 byte, per the protocol's legacy ctrl table.
 * An ASCII key not in the table is left untouched by Ctrl. */
static uint32_t ctrl_mapped(uint32_t c)
{
    switch (c) {
    case ' ':
    case '@':
    case '2':
        return 0;
    case '/':
    case '7':
    case '_':
        return 31;
    case '0':
        return 48;
    case '1':
        return 49;
    case '3':
    case '[':
        return 27;
    case '4':
    case '\\':
        return 28;
    case '5':
    case ']':
        return 29;
    case '6':
    case '^':
    case '~':
        return 30;
    case '8':
    case '?':
        return 127;
    case '9':
        return 57;
    default:
        if (c >= 'a' && c <= 'z')
            return c - 'a' + 1;
        return c;
    }
}

/* ASCII keys the legacy encoding has a printable form for. */
static bool legacy_ascii(uint32_t c)
{
    return c >= 0x20 && c < 0x7f;
}

static void emit_byte(CfrTerm *vt, uint8_t b)
{
    cfr_emit_bytes(vt, &b, 1);
}

/* The C0 keys with special-cased legacy encodings (Enter, Escape,
 * Backspace, Tab) under modifiers, per the protocol's table: Alt prefixes
 * ESC, Ctrl+Backspace is 0x08, Shift+Tab is `CSI Z`. */
static void emit_legacy_c0(CfrTerm *vt, CfrKey key, unsigned mods)
{
    bool alt = (mods & KITTY_MOD_ALT) != 0;
    bool ctrl = (mods & KITTY_MOD_CTRL) != 0;
    bool shift = (mods & KITTY_MOD_SHIFT) != 0;
    switch (key) {
    case CFR_KEY_ENTER:
        if (alt)
            emit_byte(vt, 0x1b);
        emit_byte(vt, '\r');
        break;
    case CFR_KEY_ESCAPE:
        if (alt)
            emit_byte(vt, 0x1b);
        emit_byte(vt, 0x1b);
        break;
    case CFR_KEY_BACKSPACE:
        if (alt)
            emit_byte(vt, 0x1b);
        emit_byte(vt, ctrl ? 0x08 : 0x7f);
        break;
    case CFR_KEY_TAB:
        if (shift) {
            if (alt)
                emit_byte(vt, 0x1b);
            emit_str(vt, "\x1b[Z");
        } else {
            if (alt)
                emit_byte(vt, 0x1b);
            emit_byte(vt, '\t');
        }
        break;
    default:
        break;
    }
}

/* The C0 keys the protocol exempts from event types under Report event
 * types alone: they keep their legacy bytes and get no release. */
static bool legacy_c0_key(CfrKey key)
{
    return key == CFR_KEY_ENTER || key == CFR_KEY_TAB ||
           key == CFR_KEY_BACKSPACE;
}

static bool modifier_key(CfrKey key)
{
    switch (key) {
    case CFR_KEY_LEFT_SHIFT:
    case CFR_KEY_LEFT_CONTROL:
    case CFR_KEY_LEFT_ALT:
    case CFR_KEY_LEFT_SUPER:
    case CFR_KEY_LEFT_HYPER:
    case CFR_KEY_LEFT_META:
    case CFR_KEY_RIGHT_SHIFT:
    case CFR_KEY_RIGHT_CONTROL:
    case CFR_KEY_RIGHT_ALT:
    case CFR_KEY_RIGHT_SUPER:
    case CFR_KEY_RIGHT_HYPER:
    case CFR_KEY_RIGHT_META:
    case CFR_KEY_ISO_LEVEL3_SHIFT:
    case CFR_KEY_ISO_LEVEL5_SHIFT:
    case CFR_KEY_CAPS_LOCK:
    case CFR_KEY_SCROLL_LOCK:
    case CFR_KEY_NUM_LOCK:
        return true;
    default:
        return false;
    }
}

/* Keypad keys are reported as their non-keypad equivalents in the legacy
 * encoding; the functional numbers below are only used once an enhancement
 * asks for key events. */
static CfrKey kp_to_normal(CfrKey key)
{
    if (key == CFR_KEY_KP_ENTER)
        return CFR_KEY_ENTER;
    return CFR_KEY_NONE;
}

/* A keypad key with a printable legacy form becomes that key code. Returns
 * 0 when the key has no printable equivalent. */
static uint32_t kp_to_printable(CfrKey key)
{
    switch (key) {
    case CFR_KEY_KP_0:
    case CFR_KEY_KP_1:
    case CFR_KEY_KP_2:
    case CFR_KEY_KP_3:
    case CFR_KEY_KP_4:
    case CFR_KEY_KP_5:
    case CFR_KEY_KP_6:
    case CFR_KEY_KP_7:
    case CFR_KEY_KP_8:
    case CFR_KEY_KP_9:
        return (uint32_t)('0' + ((int)key - (int)CFR_KEY_KP_0));
    case CFR_KEY_KP_PERIOD:
        return '.';
    case CFR_KEY_KP_DIVIDE:
        return '/';
    case CFR_KEY_KP_MULTIPLY:
        return '*';
    case CFR_KEY_KP_MINUS:
        return '-';
    case CFR_KEY_KP_PLUS:
        return '+';
    case CFR_KEY_KP_COMMA:
        return ',';
    case CFR_KEY_KP_EQUAL:
        return '=';
    default:
        return 0;
    }
}

static void encode_key_code_event(CfrTerm *vt, uint32_t key, uint32_t shifted,
                                  CfrMods mods, CfrKeyEvent event);

/* Functional keys: the C0 keys, arrows, editing keys, F1-F12, keypad and
 * the keys that only exist as CSI-u numbers. */
static void encode_function_key(CfrTerm *vt, CfrKey key, CfrMods cmods,
                                CfrKeyEvent raw)
{
    if (!vt || event_silent(vt, raw))
        return;
    CfrKeyEvent action = event_action(vt, raw);
    unsigned mods = kitty_mods(vt, cmods);
    bool report_all = kitty_active(vt, KITTY_FLAG_REPORT_ALL);
    bool disambiguate = kitty_active(vt, KITTY_FLAG_DISAMBIGUATE);
    bool report_types = kitty_active(vt, KITTY_FLAG_REPORT_TYPES);
    /* The legacy functional encodings — SS3 arrows and F1-F4, the
     * modified C0 bytes — only apply when no enhancement that needs the
     * CSI form is on: Report event types tags repeats and releases,
     * which the legacy bytes cannot carry. */
    bool legacy = !report_all && !disambiguate && !report_types;
    /* modifyOtherKeys and the keypad's legacy equivalents are their own
     * protocol decisions: they survive Report event types (which has no
     * encoding for them) but yield to Disambiguate and Report all. */
    bool mok_legacy = !report_all && !disambiguate;

    if (key == CFR_KEY_NONE)
        return;

    /* xterm modifyOtherKeys: a different protocol with no event types.
     * Kitty wins when one of its own encodings is in effect. */
    if (mok_legacy && vt->modify_other_keys && (mods & ~KITTY_MOD_LOCKS)) {
        switch (key) {
        case CFR_KEY_ENTER:
            emit_modify_other(vt, 13, mods, action);
            return;
        case CFR_KEY_TAB:
            emit_modify_other(vt, 9, mods, action);
            return;
        case CFR_KEY_BACKSPACE:
            emit_modify_other(vt, 127, mods, action);
            return;
        case CFR_KEY_ESCAPE:
            emit_modify_other(vt, 27, mods, action);
            return;
        default:
            break;
        }
    }

    /* Keypad keys are their normal equivalents in the legacy encoding,
     * for every event type: the printable path carries the repeat and
     * release tags. */
    if (mok_legacy) {
        uint32_t printable = kp_to_printable(key);
        if (printable) {
            encode_key_code_event(vt, printable, 0, cmods, action);
            return;
        }
        CfrKey normal = kp_to_normal(key);
        if (normal != CFR_KEY_NONE) {
            encode_function_key(vt, normal, cmods, action);
            return;
        }
    }

    bool c0 = legacy_c0_key(key);

    /* The C0 keys keep their legacy bytes whenever nothing but a lock
     * modifier is set and Report all keys is off — under Disambiguate
     * and Report event types alike — so a shell stays typable after a
     * program dies without popping. No release without Report all. */
    if (!report_all && c0 && (mods & ~KITTY_MOD_LOCKS) == 0) {
        if (action == CFR_KEY_RELEASE)
            return;
        emit_legacy_c0(vt, key, mods);
        return;
    }

    /* Bare Escape keeps its byte unless Disambiguate or Report all keys
     * pulls it into CSI-u. */
    if (!report_all && !disambiguate && mods == 0 && key == CFR_KEY_ESCAPE) {
        emit_byte(vt, 0x1b);
        return;
    }

    if (legacy) {
        if (c0) {
            /* No release without `Report all keys as escape codes`. */
            if (action == CFR_KEY_RELEASE)
                return;
            emit_legacy_c0(vt, key, mods);
            return;
        }
        if (mods == 0) {
            switch (key) {
            case CFR_KEY_UP:
                emit_str(vt, vt->decckm ? "\x1bOA" : "\x1b[A");
                return;
            case CFR_KEY_DOWN:
                emit_str(vt, vt->decckm ? "\x1bOB" : "\x1b[B");
                return;
            case CFR_KEY_RIGHT:
                emit_str(vt, vt->decckm ? "\x1bOC" : "\x1b[C");
                return;
            case CFR_KEY_LEFT:
                emit_str(vt, vt->decckm ? "\x1bOD" : "\x1b[D");
                return;
            case CFR_KEY_HOME:
                emit_str(vt, vt->decckm ? "\x1bOH" : "\x1b[H");
                return;
            case CFR_KEY_END:
                emit_str(vt, vt->decckm ? "\x1bOF" : "\x1b[F");
                return;
            case CFR_KEY_F1:
                emit_str(vt, "\x1bOP");
                return;
            case CFR_KEY_F2:
                emit_str(vt, "\x1bOQ");
                return;
            case CFR_KEY_F3:
                emit_str(vt, "\x1bOR");
                return;
            case CFR_KEY_F4:
                emit_str(vt, "\x1bOS");
                return;
            default:
                break;
            }
        } else if (key == CFR_KEY_ESCAPE) {
            emit_legacy_c0(vt, key, mods);
            return;
        }
    }

    /* Modifier keys are only reported under `Report all keys as escape
     * codes`. */
    if (modifier_key(key) && !report_all)
        return;

    switch (key) {
    case CFR_KEY_ESCAPE:
        emit_csi_key(vt, 27, 'u', mods, action);
        break;
    case CFR_KEY_ENTER:
        emit_csi_key(vt, 13, 'u', mods, action);
        break;
    case CFR_KEY_TAB:
        emit_csi_key(vt, 9, 'u', mods, action);
        break;
    case CFR_KEY_BACKSPACE:
        emit_csi_key(vt, 127, 'u', mods, action);
        break;
    case CFR_KEY_INS:
        emit_csi_key(vt, 2, '~', mods, action);
        break;
    case CFR_KEY_DEL:
        emit_csi_key(vt, 3, '~', mods, action);
        break;
    case CFR_KEY_LEFT:
        emit_csi_key(vt, 1, 'D', mods, action);
        break;
    case CFR_KEY_RIGHT:
        emit_csi_key(vt, 1, 'C', mods, action);
        break;
    case CFR_KEY_UP:
        emit_csi_key(vt, 1, 'A', mods, action);
        break;
    case CFR_KEY_DOWN:
        emit_csi_key(vt, 1, 'B', mods, action);
        break;
    case CFR_KEY_PAGEUP:
        emit_csi_key(vt, 5, '~', mods, action);
        break;
    case CFR_KEY_PAGEDOWN:
        emit_csi_key(vt, 6, '~', mods, action);
        break;
    case CFR_KEY_HOME:
        emit_csi_key(vt, 1, 'H', mods, action);
        break;
    case CFR_KEY_END:
        emit_csi_key(vt, 1, 'F', mods, action);
        break;
    case CFR_KEY_F1:
        emit_csi_key(vt, 1, 'P', mods, action);
        break;
    case CFR_KEY_F2:
        emit_csi_key(vt, 1, 'Q', mods, action);
        break;
    case CFR_KEY_F3:
        /* F3 has no `CSI 1;mods R` form: `CSI R` clashes with the cursor
         * position report, so the protocol encodes it as a tilde key. */
        emit_csi_key(vt, 13, '~', mods, action);
        break;
    case CFR_KEY_F4:
        emit_csi_key(vt, 1, 'S', mods, action);
        break;
    case CFR_KEY_F5:
        emit_csi_key(vt, 15, '~', mods, action);
        break;
    case CFR_KEY_F6:
        emit_csi_key(vt, 17, '~', mods, action);
        break;
    case CFR_KEY_F7:
        emit_csi_key(vt, 18, '~', mods, action);
        break;
    case CFR_KEY_F8:
        emit_csi_key(vt, 19, '~', mods, action);
        break;
    case CFR_KEY_F9:
        emit_csi_key(vt, 20, '~', mods, action);
        break;
    case CFR_KEY_F10:
        emit_csi_key(vt, 21, '~', mods, action);
        break;
    case CFR_KEY_F11:
        emit_csi_key(vt, 23, '~', mods, action);
        break;
    case CFR_KEY_F12:
        emit_csi_key(vt, 24, '~', mods, action);
        break;
    case CFR_KEY_MENU:
        /* Menu has an xterm legacy form (F16) and a CSI-u number. */
        if (legacy)
            emit_csi_key(vt, 29, '~', mods, action);
        else
            emit_csi_key(vt, 57363, 'u', mods, action);
        break;
    case CFR_KEY_CAPS_LOCK:
        emit_csi_key(vt, 57358, 'u', mods, action);
        break;
    case CFR_KEY_SCROLL_LOCK:
        emit_csi_key(vt, 57359, 'u', mods, action);
        break;
    case CFR_KEY_NUM_LOCK:
        emit_csi_key(vt, 57360, 'u', mods, action);
        break;
    case CFR_KEY_PRINT_SCREEN:
        emit_csi_key(vt, 57361, 'u', mods, action);
        break;
    case CFR_KEY_PAUSE:
        emit_csi_key(vt, 57362, 'u', mods, action);
        break;
    case CFR_KEY_KP_0:
    case CFR_KEY_KP_1:
    case CFR_KEY_KP_2:
    case CFR_KEY_KP_3:
    case CFR_KEY_KP_4:
    case CFR_KEY_KP_5:
    case CFR_KEY_KP_6:
    case CFR_KEY_KP_7:
    case CFR_KEY_KP_8:
    case CFR_KEY_KP_9:
        emit_csi_key(vt, 57399 + ((uint32_t)key - (uint32_t)CFR_KEY_KP_0),
                     'u', mods, action);
        break;
    case CFR_KEY_KP_PERIOD:
        emit_csi_key(vt, 57409, 'u', mods, action);
        break;
    case CFR_KEY_KP_DIVIDE:
        emit_csi_key(vt, 57410, 'u', mods, action);
        break;
    case CFR_KEY_KP_MULTIPLY:
        emit_csi_key(vt, 57411, 'u', mods, action);
        break;
    case CFR_KEY_KP_MINUS:
        emit_csi_key(vt, 57412, 'u', mods, action);
        break;
    case CFR_KEY_KP_PLUS:
        emit_csi_key(vt, 57413, 'u', mods, action);
        break;
    case CFR_KEY_KP_ENTER:
        emit_csi_key(vt, 57414, 'u', mods, action);
        break;
    case CFR_KEY_KP_EQUAL:
        emit_csi_key(vt, 57415, 'u', mods, action);
        break;
    case CFR_KEY_KP_COMMA:
        emit_csi_key(vt, 57416, 'u', mods, action);
        break;
    case CFR_KEY_LEFT_SHIFT:
        emit_csi_key(vt, 57441, 'u', mods, action);
        break;
    case CFR_KEY_LEFT_CONTROL:
        emit_csi_key(vt, 57442, 'u', mods, action);
        break;
    case CFR_KEY_LEFT_ALT:
        emit_csi_key(vt, 57443, 'u', mods, action);
        break;
    case CFR_KEY_LEFT_SUPER:
        emit_csi_key(vt, 57444, 'u', mods, action);
        break;
    case CFR_KEY_LEFT_HYPER:
        emit_csi_key(vt, 57445, 'u', mods, action);
        break;
    case CFR_KEY_LEFT_META:
        emit_csi_key(vt, 57446, 'u', mods, action);
        break;
    case CFR_KEY_RIGHT_SHIFT:
        emit_csi_key(vt, 57447, 'u', mods, action);
        break;
    case CFR_KEY_RIGHT_CONTROL:
        emit_csi_key(vt, 57448, 'u', mods, action);
        break;
    case CFR_KEY_RIGHT_ALT:
        emit_csi_key(vt, 57449, 'u', mods, action);
        break;
    case CFR_KEY_RIGHT_SUPER:
        emit_csi_key(vt, 57450, 'u', mods, action);
        break;
    case CFR_KEY_RIGHT_HYPER:
        emit_csi_key(vt, 57451, 'u', mods, action);
        break;
    case CFR_KEY_RIGHT_META:
        emit_csi_key(vt, 57452, 'u', mods, action);
        break;
    case CFR_KEY_ISO_LEVEL3_SHIFT:
        emit_csi_key(vt, 57453, 'u', mods, action);
        break;
    case CFR_KEY_ISO_LEVEL5_SHIFT:
        emit_csi_key(vt, 57454, 'u', mods, action);
        break;
    default:
        break;
    }
}

/* The bytes the legacy encoding sends for a printable key under one
 * modifier combination, per kitty's reference encoder
 * (encode_printable_ascii_key_legacy). The shifted form folds into the
 * key while Shift is held — for every key when Ctrl is absent, and for
 * any key that is not a lowercase letter when Ctrl is present — and the
 * folded key then takes the plain Shift/Alt/Ctrl/Ctrl+Alt encodings:
 * Ctrl+Shift+minus maps the folded '_' through the ctrl table, which is
 * the 0x1f byte readline binds as undo, while a letter under Ctrl+Shift
 * keeps the CSI-u form so both modifier bits survive. The protocol's
 * example table says CSI-u for every Ctrl+Shift key; the encoder folds,
 * and the encoder is the reference. Returns false when the combination
 * has no legacy form. */
static bool legacy_printable(uint32_t key, uint32_t shifted, unsigned mods,
                             uint32_t *out, bool *esc_prefix)
{
    *esc_prefix = false;

    /* Space keeps its traditional Ctrl+Space = NUL even with Shift, and
     * Alt+Shift+Space is the Alt-prefixed space. */
    if (key == ' ' && mods == (KITTY_MOD_CTRL | KITTY_MOD_SHIFT)) {
        *out = 0;
        return true;
    }
    if (key == ' ' && mods == (KITTY_MOD_ALT | KITTY_MOD_SHIFT)) {
        *out = ' ';
        *esc_prefix = true;
        return true;
    }

    unsigned orig = mods;
    if ((mods & KITTY_MOD_SHIFT) && shifted && shifted != key &&
        (!(mods & KITTY_MOD_CTRL) || key < 'a' || key > 'z')) {
        key = shifted;
        mods &= ~KITTY_MOD_SHIFT;
    }

    /* The Shift-only case reads the pre-fold value: a folded key has no
     * Shift bit left, but the key it folded into is the output. */
    if (orig == KITTY_MOD_SHIFT) {
        *out = key;
        return true;
    }
    if (mods == KITTY_MOD_ALT) {
        *out = key;
        *esc_prefix = true;
        return true;
    }
    if (mods == KITTY_MOD_CTRL) {
        *out = ctrl_mapped(key);
        return true;
    }
    if (mods == (KITTY_MOD_CTRL | KITTY_MOD_ALT)) {
        *out = ctrl_mapped(key);
        *esc_prefix = true;
        return true;
    }
    return false;
}

/* Printable keys, identified by their unshifted codepoint. */
static void encode_key_code_event(CfrTerm *vt, uint32_t key, uint32_t shifted,
                                  CfrMods cmods, CfrKeyEvent event)
{
    if (!vt || event_silent(vt, event))
        return;
    CfrKeyEvent action = event_action(vt, event);
    unsigned mods = kitty_mods(vt, cmods);
    bool report_all = kitty_active(vt, KITTY_FLAG_REPORT_ALL);
    bool disambiguate = kitty_active(vt, KITTY_FLAG_DISAMBIGUATE);
    bool legacy = !report_all && !disambiguate;

    /* Report alternate keys: the shifted form rides in the key
     * parameter, but only alongside the Shift modifier and only when it
     * differs from the key — the protocol's rule for the sub-field. */
    uint32_t alternate = 0;
    if (kitty_active(vt, KITTY_FLAG_REPORT_ALTERNATES) &&
        (mods & KITTY_MOD_SHIFT) && shifted && shifted != key)
        alternate = shifted;

    /* Report associated text: the character the key would insert — the
     * shifted form under Shift, the key itself otherwise. It enhances
     * Report all keys only, never rides a release, and stays away when
     * Ctrl/Alt/Super/Hyper/Meta consume the key or the character is a
     * control code (the protocol forbids those in the text field). */
    uint32_t text = 0;
    if (report_all && kitty_active(vt, KITTY_FLAG_REPORT_TEXT) &&
        action != CFR_KEY_RELEASE &&
        !(mods & (KITTY_MOD_CTRL | KITTY_MOD_ALT | KITTY_MOD_SUPER |
                  KITTY_MOD_HYPER | KITTY_MOD_META))) {
        uint32_t t = (mods & KITTY_MOD_SHIFT) ? shifted : key;
        if (!t)
            t = key;
        if (t >= 0x20 && t != 0x7f && !(t >= 0x80 && t <= 0x9f))
            text = t;
    }

    /* A press or repeat with nothing but Shift and/or the lock modifiers
     * produces text: the character is the key's to send (Shift folds
     * into it, the locks into what the layout produced), so there is no
     * key event without Report all keys — Disambiguate only pulls the
     * ambiguous Ctrl/Alt combinations into CSI-u. A release has no text
     * and keeps its CSI-u form, lock bits included. */
    if (!report_all && action != CFR_KEY_RELEASE &&
        (mods & ~(KITTY_MOD_LOCKS | KITTY_MOD_SHIFT)) == 0) {
        if (mods != 0 && (legacy_ascii(key) || legacy_ascii(shifted))) {
            uint32_t byte = 0;
            bool esc_prefix = false;
            if (legacy_printable(key, shifted, mods & ~KITTY_MOD_LOCKS,
                                 &byte, &esc_prefix)) {
                if (esc_prefix)
                    emit_byte(vt, 0x1b);
                emit_byte(vt, (uint8_t)byte);
            }
        }
        return;
    }

    if (mods == 0) {
        /* An unmodified release: no text to send, so the CSI-u form
         * carries the event type. Presses and repeats returned above
         * unless Report all keys asked for the key event. */
        emit_csi_key_full(vt, key, 'u', mods, action, alternate, text);
        return;
    }

    /* The legacy byte forms only apply when nothing forces the CSI-u
     * form: an event type to tag (Report event types on a repeat or
     * release), an alternate to carry, or text to embed. */
    bool simple = !alternate && !text &&
                  !(kitty_active(vt, KITTY_FLAG_REPORT_TYPES) &&
                    action != CFR_KEY_PRESS);
    if (legacy && simple && (legacy_ascii(key) || legacy_ascii(shifted))) {
        uint32_t byte = 0;
        bool esc_prefix = false;
        if (legacy_printable(key, shifted, mods, &byte, &esc_prefix)) {
            /* A text key has no release form: a release emits neither
             * text nor a control byte. */
            if (action == CFR_KEY_RELEASE)
                return;
            if (esc_prefix)
                emit_byte(vt, 0x1b);
            emit_byte(vt, (uint8_t)byte);
            return;
        }
        /* Any other combination has no legacy encoding, but does have a
         * CSI-u form that can carry the event type. */
    }

    emit_csi_key_full(vt, key, 'u', mods, action, alternate, text);
}

void cfr_send_key_event(CfrTerm *vt, CfrKey key, CfrMods mods,
                        CfrKeyEvent event)
{
    encode_function_key(vt, key, mods, event);
}

void cfr_send_key(CfrTerm *vt, CfrKey key, CfrMods mods)
{
    cfr_send_key_event(vt, key, mods, CFR_KEY_PRESS);
}

void cfr_send_key_code_event(CfrTerm *vt, uint32_t key_code, uint32_t shifted,
                             CfrMods mods, CfrKeyEvent event)
{
    encode_key_code_event(vt, key_code, shifted, mods, event);
}

void cfr_send_key_code(CfrTerm *vt, uint32_t key_code, uint32_t shifted,
                       CfrMods mods)
{
    cfr_send_key_code_event(vt, key_code, shifted, mods, CFR_KEY_PRESS);
}

void cfr_send_text_event(CfrTerm *vt, const char *utf8, size_t len,
                         CfrMods mods, CfrKeyEvent event)
{
    if (!vt || !utf8 || len == 0)
        return;
    if (event_silent(vt, event))
        return;

    /* A single ASCII byte with Ctrl or Alt is a key, not text: encode it
     * with the key path so the legacy ctrl table and CSI-u both apply.
     * The shifted form is unknown to a text caller, so the key is taken
     * as given (already folded by the host). */
    if (len == 1 && (mods & (CFR_MOD_CTRL | CFR_MOD_ALT))) {
        uint8_t b = (uint8_t)utf8[0];
        uint32_t cp = (b >= 'A' && b <= 'Z') ? (uint32_t)(b + 0x20)
                                             : (uint32_t)b;
        encode_key_code_event(vt, cp, 0, mods, event);
        return;
    }

    /* Text input. It has no event type, and `Report all keys as escape
     * codes` cannot turn it into one without the key code: the host sends
     * cfr_send_key_code_event() for that. A repeat is the text again; a
     * release produces nothing. */
    if (event == CFR_KEY_RELEASE)
        return;
    if (mods & CFR_MOD_ALT)
        emit_byte(vt, 0x1b);
    cfr_emit_bytes(vt, (const uint8_t *)utf8, len);
}

void cfr_send_text(CfrTerm *vt, const char *utf8, size_t len, CfrMods mods)
{
    cfr_send_text_event(vt, utf8, len, mods, CFR_KEY_PRESS);
}

/* ------------------------------------------------------------------ */
/* Mouse                                                               */
/* ------------------------------------------------------------------ */

static int mouse_button_code(CfrMouseButton b, bool pressed, CfrMods mods,
                             bool motion)
{
    int code;
    switch (b) {
    case CFR_MOUSE_LEFT:
        code = 0;
        break;
    case CFR_MOUSE_MIDDLE:
        code = 1;
        break;
    case CFR_MOUSE_RIGHT:
        code = 2;
        break;
    case CFR_MOUSE_WHEEL_UP:
        code = 64;
        break;
    case CFR_MOUSE_WHEEL_DOWN:
        code = 65;
        break;
    default:
        code = 3;
        break; /* release for X10 */
    }
    if (motion)
        code |= 32;
    if (mods & CFR_MOD_SHIFT)
        code |= 4;
    if (mods & CFR_MOD_ALT)
        code |= 8;
    if (mods & CFR_MOD_CTRL)
        code |= 16;
    /* In X10 mode, button release uses code 3. SGR mode keeps the
     * button code and signals release with `m` instead of `M`. */
    (void)pressed;
    return code;
}

void cfr_send_mouse(CfrTerm *vt, int row, int col, CfrMouseButton b,
                    bool pressed, CfrMods mods)
{
    if (!vt)
        return;

    bool any_mode =
        vt->modes[CFR_MODE_MOUSE_BTN_EVENT] ||
        vt->modes[CFR_MODE_MOUSE_DRAG] ||
        vt->modes[CFR_MODE_MOUSE_ANY_EVENT] ||
        vt->modes[CFR_MODE_MOUSE_X10];
    if (!any_mode)
        return;

    bool sgr = vt->modes[CFR_MODE_MOUSE_SGR];
    bool motion = (b == CFR_MOUSE_NONE);
    int code = mouse_button_code(b, pressed, mods, motion);

    char buf[32];
    int n;
    if (sgr) {
        n = snprintf(buf, sizeof(buf), "\x1b[<%d;%d;%d%c",
                     code, col + 1, row + 1, pressed ? 'M' : 'm');
    } else {
        /* X10: ESC [ M Cb Cx Cy with values offset by 32. Coordinates
         * cap at 223. */
        int cx = col + 1, cy = row + 1;
        if (cx > 223)
            cx = 223;
        if (cy > 223)
            cy = 223;
        int byte_code = (pressed ? code : 3) + 32;
        if (byte_code > 255)
            byte_code = 255;
        n = snprintf(buf, sizeof(buf), "\x1b[M%c%c%c",
                     (char)byte_code, (char)(cx + 32), (char)(cy + 32));
    }
    cfr_emit_bytes(vt, (const uint8_t *)buf, (size_t)n);
}

/* ------------------------------------------------------------------ */
/* Bracketed paste                                                     */
/* ------------------------------------------------------------------ */

void cfr_paste_begin(CfrTerm *vt)
{
    if (!vt)
        return;
    if (!vt->modes[CFR_MODE_BRACKETED_PASTE])
        return;
    emit_str(vt, "\x1b[200~");
}
void cfr_paste_end(CfrTerm *vt)
{
    if (!vt)
        return;
    if (!vt->modes[CFR_MODE_BRACKETED_PASTE])
        return;
    emit_str(vt, "\x1b[201~");
}
