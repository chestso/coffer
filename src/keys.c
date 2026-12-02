/*
 * coffer — keyboard, text, mouse, and paste emit.
 *
 * All emit paths run through cfr_emit_bytes which forwards to the
 * registered output callback (the embedder writes those bytes to the
 * PTY).
 *
 * Modifier encoding follows xterm's convention:
 *   mod_value = 1 + shift + (alt<<1) + (ctrl<<2)
 * Arrow keys with modifiers emit "ESC [ 1 ; <mod> <X>", tilde keys
 * emit "ESC [ <code> ; <mod> ~". Bare keys honor DECCKM for arrows
 * (ESC O <X> when set, ESC [ <X> otherwise).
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

static int mod_value(CfrMods m)
{
    int v = 0;
    if (m & CFR_MOD_SHIFT)
        v |= 1;
    if (m & CFR_MOD_ALT)
        v |= 2;
    if (m & CFR_MOD_CTRL)
        v |= 4;
    return v;
}

/* Kitty keyboard protocol flag bits we honour. */
#define KITTY_FLAG_DISAMBIGUATE 0x1u
#define KITTY_FLAG_REPORT_TYPES 0x2u
#define KITTY_FLAG_REPORT_ALL   0x8u

static bool kitty_active(CfrTerm *vt, uint32_t bit)
{
    return (vt->kitty_kb_stack[vt->kitty_kb_depth] & bit) != 0;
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

/* The event-type sub-field of the kitty key encodings. A press is the default
 * and never carries one; repeat and release exist only while the program has
 * asked for them with `CSI > 2 u`. NULL means the event has no encoding at
 * all — a legacy key byte cannot express "released". */
static const char *kitty_event_suffix(CfrTerm *vt, CfrKeyEvent event)
{
    switch (event) {
    case CFR_KEY_PRESS:
        return "";
    case CFR_KEY_REPEAT:
        return kitty_active(vt, KITTY_FLAG_REPORT_TYPES) ? ":2" : NULL;
    case CFR_KEY_RELEASE:
        return kitty_active(vt, KITTY_FLAG_REPORT_TYPES) ? ":3" : NULL;
    }
    return NULL;
}

/* The `;<mods>` parameter, with the event sub-field appended when the caller
 * has one. An event sub-field requires the explicit modifier value (1 means
 * none), so a repeat or release never collapses to the bare key form. */
static void mods_param(char *out, size_t cap, CfrMods mods,
                       const char *suffix)
{
    int mv = mod_value(mods) + 1;
    if (mv == 1 && suffix[0] == '\0')
        out[0] = '\0';
    else
        snprintf(out, cap, ";%d%s", mv, suffix);
}

/* Emit a kitty `CSI <code>;<mod>[:<event>]u` sequence. The modifier
 * parameter is omitted when no modifier is held and the event is a press
 * (`CSI <code>u`), matching the kitty spec. */
static void emit_csi_u(CfrTerm *vt, uint32_t code, CfrMods mods,
                       CfrKeyEvent event)
{
    const char *suffix = kitty_event_suffix(vt, event);
    if (!suffix)
        return;
    char param[16];
    char buf[48];
    mods_param(param, sizeof(param), mods, suffix);
    snprintf(buf, sizeof(buf), "\x1b[%u%su", code, param);
    emit_str(vt, buf);
}

/* Emit the xterm modifyOtherKeys tilde form `CSI 27 ; <mod> ; <code> ~`
 * for a modified key. Code 27 is xterm's reserved "modified non-function
 * key" slot. modifyOtherKeys is a different protocol: it has no event
 * types, so anything but a press emits nothing. */
static void emit_modify_other(CfrTerm *vt, uint32_t code, CfrMods mods,
                              CfrKeyEvent event)
{
    if (event != CFR_KEY_PRESS)
        return;
    int mv = mod_value(mods);
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "\x1b[27;%d;%u~", mv + 1, code);
    cfr_emit_bytes(vt, (const uint8_t *)buf, (size_t)n);
}

/* Decide whether ENTER / TAB / BACKSPACE / ESCAPE should be emitted in
 * kitty CSI-u form. Disambiguate (0x1) only kicks in when modifiers
 * are present (its purpose is to distinguish e.g. Shift+Enter from
 * Enter); Report-all (0x8) sends CSI-u even for the bare key. */
static bool kitty_route_special(CfrTerm *vt, CfrMods mods)
{
    if (kitty_active(vt, KITTY_FLAG_REPORT_ALL))
        return true;
    if (kitty_active(vt, KITTY_FLAG_DISAMBIGUATE) && mod_value(mods) != 0)
        return true;
    return false;
}

/* Arrow / cursor keys. A bare press keeps the legacy form, DECCKM included;
 * a key that carries a parameter (a modifier, or an event type) uses the
 * `CSI 1 ; <mods>[:<event>] <letter>` form. */
static void emit_cursor_key(CfrTerm *vt, char letter, CfrMods mods,
                            CfrKeyEvent event)
{
    const char *suffix = kitty_event_suffix(vt, event);
    if (!suffix)
        return;
    char param[16];
    char buf[24];
    mods_param(param, sizeof(param), mods, suffix);
    if (param[0] == '\0') {
        if (vt->decckm)
            snprintf(buf, sizeof(buf), "\x1bO%c", letter);
        else
            snprintf(buf, sizeof(buf), "\x1b[%c", letter);
    } else {
        snprintf(buf, sizeof(buf), "\x1b[1%s%c", param, letter);
    }
    emit_str(vt, buf);
}

/* Tilde-form keys: PageUp/Down, Home/End (alternative form), F5+, etc. */
static void emit_tilde_key(CfrTerm *vt, int code, CfrMods mods,
                           CfrKeyEvent event)
{
    const char *suffix = kitty_event_suffix(vt, event);
    if (!suffix)
        return;
    char param[16];
    char buf[24];
    mods_param(param, sizeof(param), mods, suffix);
    if (param[0] == '\0')
        snprintf(buf, sizeof(buf), "\x1b[%d~", code);
    else
        snprintf(buf, sizeof(buf), "\x1b[%d%s~", code, param);
    emit_str(vt, buf);
}

/* SS3-form function keys (F1-F4 and PF1-PF4). A bare press is `ESC O <letter>`;
 * a modifier or an event type uses the xterm `CSI 1 ; <mods> <letter>` form,
 * which keeps the key's own letter. */
static void emit_ss3_key(CfrTerm *vt, char letter, CfrMods mods,
                         CfrKeyEvent event)
{
    const char *suffix = kitty_event_suffix(vt, event);
    if (!suffix)
        return;
    char param[16];
    char buf[24];
    mods_param(param, sizeof(param), mods, suffix);
    if (param[0] == '\0')
        snprintf(buf, sizeof(buf), "\x1bO%c", letter);
    else
        snprintf(buf, sizeof(buf), "\x1b[1%s%c", param, letter);
    emit_str(vt, buf);
}

void cfr_send_key_event(CfrTerm *vt, CfrKey key, CfrMods mods,
                        CfrKeyEvent event)
{
    if (!vt)
        return;

    /* A legacy key byte carries no event type: only a press has one, and the
     * port is free to express nothing at all for the rest. */
    bool press = (event == CFR_KEY_PRESS);

    switch (key) {
    case CFR_KEY_NONE:
        return;
    case CFR_KEY_ENTER:
        if (kitty_route_special(vt, mods))
            emit_csi_u(vt, 13, mods, event);
        else if (vt->modify_other_keys && mod_value(mods) != 0)
            emit_modify_other(vt, 13, mods, event);
        else if (press)
            cfr_emit_bytes(vt, (const uint8_t *)"\r", 1);
        break;
    case CFR_KEY_TAB:
        if (kitty_route_special(vt, mods))
            emit_csi_u(vt, 9, mods, event);
        else if (vt->modify_other_keys && mod_value(mods) != 0)
            emit_modify_other(vt, 9, mods, event);
        else if (press && (mods & CFR_MOD_SHIFT))
            emit_str(vt, "\x1b[Z");
        else if (press)
            cfr_emit_bytes(vt, (const uint8_t *)"\t", 1);
        break;
    case CFR_KEY_BACKSPACE:
        if (kitty_route_special(vt, mods))
            emit_csi_u(vt, 127, mods, event);
        else if (vt->modify_other_keys && mod_value(mods) != 0)
            emit_modify_other(vt, 127, mods, event);
        else if (press)
            cfr_emit_bytes(vt, (const uint8_t *)"\x7f", 1);
        break;
    case CFR_KEY_ESCAPE:
        if (kitty_route_special(vt, mods))
            emit_csi_u(vt, 27, mods, event);
        else if (vt->modify_other_keys && mod_value(mods) != 0)
            emit_modify_other(vt, 27, mods, event);
        else if (press)
            cfr_emit_bytes(vt, (const uint8_t *)"\x1b", 1);
        break;
    case CFR_KEY_UP:
        emit_cursor_key(vt, 'A', mods, event);
        break;
    case CFR_KEY_DOWN:
        emit_cursor_key(vt, 'B', mods, event);
        break;
    case CFR_KEY_RIGHT:
        emit_cursor_key(vt, 'C', mods, event);
        break;
    case CFR_KEY_LEFT:
        emit_cursor_key(vt, 'D', mods, event);
        break;
    case CFR_KEY_HOME:
        emit_cursor_key(vt, 'H', mods, event);
        break;
    case CFR_KEY_END:
        emit_cursor_key(vt, 'F', mods, event);
        break;
    case CFR_KEY_INS:
        emit_tilde_key(vt, 2, mods, event);
        break;
    case CFR_KEY_DEL:
        emit_tilde_key(vt, 3, mods, event);
        break;
    case CFR_KEY_PAGEUP:
        emit_tilde_key(vt, 5, mods, event);
        break;
    case CFR_KEY_PAGEDOWN:
        emit_tilde_key(vt, 6, mods, event);
        break;
    case CFR_KEY_F1:
        emit_ss3_key(vt, 'P', mods, event);
        break;
    case CFR_KEY_F2:
        emit_ss3_key(vt, 'Q', mods, event);
        break;
    case CFR_KEY_F3:
        emit_ss3_key(vt, 'R', mods, event);
        break;
    case CFR_KEY_F4:
        emit_ss3_key(vt, 'S', mods, event);
        break;
    case CFR_KEY_F5:
        emit_tilde_key(vt, 15, mods, event);
        break;
    case CFR_KEY_F6:
        emit_tilde_key(vt, 17, mods, event);
        break;
    case CFR_KEY_F7:
        emit_tilde_key(vt, 18, mods, event);
        break;
    case CFR_KEY_F8:
        emit_tilde_key(vt, 19, mods, event);
        break;
    case CFR_KEY_F9:
        emit_tilde_key(vt, 20, mods, event);
        break;
    case CFR_KEY_F10:
        emit_tilde_key(vt, 21, mods, event);
        break;
    case CFR_KEY_F11:
        emit_tilde_key(vt, 23, mods, event);
        break;
    case CFR_KEY_F12:
        emit_tilde_key(vt, 24, mods, event);
        break;
    /* Keypad: not yet differentiated from text. */
    default:
        break;
    }
}

void cfr_send_key(CfrTerm *vt, CfrKey key, CfrMods mods)
{
    cfr_send_key_event(vt, key, mods, CFR_KEY_PRESS);
}

void cfr_send_text_event(CfrTerm *vt, const char *utf8, size_t len,
                         CfrMods mods, CfrKeyEvent event)
{
    if (!vt || !utf8 || len == 0)
        return;

    bool press = (event == CFR_KEY_PRESS);

    /* Kitty Disambiguate / Report-all: when active, route Ctrl+ASCII (and
     * Alt+ASCII) through CSI-u so the application can tell e.g. Ctrl+A
     * apart from a literal 0x01 byte and recover the Shift modifier. The
     * codepoint is lowercased per the kitty spec — Shift travels in the
     * modifier bitmask, not in the codepoint. Take this branch before
     * emitting the legacy meta-sends-esc prefix so Alt is encoded in the
     * mod parameter, not as a stray ESC. */
    if (len == 1 && (mods & (CFR_MOD_CTRL | CFR_MOD_ALT)) &&
        (kitty_active(vt, KITTY_FLAG_DISAMBIGUATE) ||
         kitty_active(vt, KITTY_FLAG_REPORT_ALL))) {
        uint8_t b = (uint8_t)utf8[0];
        uint32_t cp = (b >= 'A' && b <= 'Z') ? (uint32_t)(b + 0x20)
                                             : (uint32_t)b;
        emit_csi_u(vt, cp, mods, event);
        return;
    }

    /* Ctrl+<key>: transform single-byte ASCII to its control code so the
     * PTY's line discipline produces SIGINT for Ctrl+C, NUL for Ctrl+Space
     * etc. Multi-byte input is passed through unchanged. For keys without
     * a traditional Ctrl mapping, emit CSI-u to preserve the modifier state. */
    if ((mods & CFR_MOD_CTRL) && len == 1) {
        uint8_t b = (uint8_t)utf8[0];
        uint8_t out = b;
        bool mapped = true;
        if (b == ' ' || b == '@')
            out = 0x00;
        else if (b == '?')
            out = 0x7F;
        else if (b >= 'A' && b <= 'Z')
            out = (uint8_t)(b - 0x40);
        else if (b >= 'a' && b <= 'z')
            out = (uint8_t)(b - 0x60);
        else if (b >= '[' && b <= '_')
            out = (uint8_t)(b - 0x40);
        else
            mapped = false;

        if (mapped) {
            /* A control byte has no event type: only the press is sent. */
            if (!press)
                return;
            /* Traditional Ctrl mapping exists - emit Alt prefix first if Alt is held */
            if (mods & CFR_MOD_ALT)
                cfr_emit_bytes(vt, (const uint8_t *)"\x1b", 1);
            cfr_emit_bytes(vt, &out, 1);
            return;
        }

        /* No traditional Ctrl mapping - emit CSI-u to preserve modifiers.
         * The Alt modifier is included in the CSI-u sequence, so we don't
         * emit a separate ESC prefix. This matches the kitty protocol behavior. */
        uint32_t cp = (b >= 'A' && b <= 'Z') ? (uint32_t)(b + 0x20) : (uint32_t)b;
        emit_csi_u(vt, cp, mods, event);
        return;
    }

    /* Text has no event type: the kitty protocol reports keys that produce
     * text as text, and only `Report all keys as escape codes` (0b1000) turns
     * them into key events. Nothing is sent for a repeat or a release. */
    if (!press)
        return;

    /* Alt-prefix: emit ESC, then the bytes. Standard xterm meta-sends-esc.
     * Only emit this for non-Ctrl combinations, since Ctrl combos are
     * handled above. */
    if (mods & CFR_MOD_ALT)
        cfr_emit_bytes(vt, (const uint8_t *)"\x1b", 1);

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
