/* tests/test_cfr_keys.c — kitty keyboard protocol coverage */

#include "coffer_internal.h"
#include "test_helpers.h"
#include <coffer/coffer.h>

#include <stdio.h>
#include <string.h>

static char g_output_buf[1024];
static size_t g_output_len = 0;

static void on_output(const uint8_t *bytes, size_t len, void *u)
{
    (void)u;
    if (g_output_len + len >= sizeof(g_output_buf))
        return;
    memcpy(g_output_buf + g_output_len, bytes, len);
    g_output_len += len;
    g_output_buf[g_output_len] = '\0';
}

static CfrTerm *make_term(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cfr_set_callbacks(vt, &cb, NULL);
    g_output_len = 0;
    g_output_buf[0] = '\0';
    return vt;
}

static void feed(CfrTerm *vt, const char *s)
{
    cfr_input_write(vt, (const uint8_t *)s, strlen(s));
}

static void clear_output(void)
{
    g_output_len = 0;
    g_output_buf[0] = '\0';
}

/* Without the kitty protocol pushed, Shift+Enter still produces a bare
 * \r — preserving the legacy behaviour every other terminal had until
 * kitty-style progressive enhancement landed. */
static void test_default_shift_enter_is_cr(void)
{
    CfrTerm *vt = make_term();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* After CSI > 1 u (push Disambiguate), Shift+Enter should encode as
 * the kitty CSI-u form so the application can tell it apart from a
 * plain Enter — this is the original TUI regression. */
static void test_disambiguate_shift_enter(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13;2u");
    cfr_free(vt);
}

/* Bare Enter under Disambiguate still emits \r — flag 0x1's whole
 * point is to only kick in when there is something to disambiguate. */
static void test_disambiguate_bare_enter_unchanged(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, 0);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* Disambiguate covers Tab, Backspace and Escape too. */
static void test_disambiguate_special_keys(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[9;5u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[127;3u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ESCAPE, CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;2u");

    cfr_free(vt);
}

/* Ctrl+letter through cfr_send_text: legacy behaviour transforms 'a'
 * to 0x01; with Disambiguate active it goes through CSI-u with the
 * codepoint lowercased and Ctrl encoded as mod=5. */
static void test_disambiguate_ctrl_letter(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    clear_output();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5u");
    cfr_free(vt);
}

/* Ctrl+Shift+letter — codepoint stays lowercased, mod = 1 + shift
 * (1) + ctrl (4) = 6, so the encoded mod parameter is 6. */
static void test_disambiguate_ctrl_shift_letter(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    clear_output();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;6u");
    cfr_free(vt);
}

/* Without kitty active, Ctrl+A must keep producing the literal control
 * byte 0x01 — anything else would break shell signal handling. */
static void test_default_ctrl_letter_is_control_byte(void)
{
    CfrTerm *vt = make_term();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x01u);
    cfr_free(vt);
}

/* Push two distinct flag sets, pop one, confirm the lower set is
 * restored as the active baseline by observing key-emit behaviour. */
static void test_push_pop_restores_flags(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u"); /* push flags=1 (disambiguate) */
    feed(vt, "\x1b[>9u"); /* push flags=9 (disambig + report-all) */
    feed(vt, "\x1b[<u");  /* pop one — back to flags=1 */
    clear_output();
    /* Bare Tab under flags=1 alone should NOT use CSI-u (no mods,
     * report-all is off again). */
    cfr_send_key(vt, CFR_KEY_TAB, 0);
    ASSERT_STR_EQ(g_output_buf, "\t");

    /* Shift+Enter still encodes (disambiguate is still on). */
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13;2u");
    cfr_free(vt);
}

/* Popping when the stack is at depth 0 must be a no-op, never crash,
 * and must not push the depth into negative territory. */
static void test_pop_past_empty(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[<u");
    feed(vt, "\x1b[<u");
    feed(vt, "\x1b[<u");
    ASSERT_EQ((int)vt->kitty_kb_depth, 0);
    ASSERT_EQ(vt->kitty_kb_stack[0], 0u);
    cfr_free(vt);
}

/* Pushing past the 16-deep stack must clamp at depth 15 with the
 * latest flag mask present at the top — matches kitty's own behaviour. */
static void test_push_past_capacity(void)
{
    CfrTerm *vt = make_term();
    for (int i = 0; i < 20; ++i)
        feed(vt, "\x1b[>1u");
    feed(vt, "\x1b[>5u"); /* final push with flags=5 */
    ASSERT_EQ((int)vt->kitty_kb_depth, 15);
    ASSERT_EQ(vt->kitty_kb_stack[15], 5u);
    cfr_free(vt);
}

/* CSI ? u must reply with the active flag mask in CSI-? <flags> u
 * form so applications can probe without pushing/popping. */
static void test_query_active_flags(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>9u");
    clear_output();
    feed(vt, "\x1b[?u");
    ASSERT_STR_EQ(g_output_buf, "\x1b[?9u");
    cfr_free(vt);
}

/* CSI = flags ; mode u: per the kitty keyboard protocol, mode 1
 * (default) is reset-all-then-set, mode 2 is OR in, mode 3 is AND-NOT.
 * A TUI's exit cleanup uses the mode-1 form `CSI = 0 ; 1 u` to wipe the
 * flag set; if mode 1 is mis-implemented as OR, the cleanup is a no-op
 * and the disambiguate flag stays set, which causes ctrl-letters to
 * keep arriving as CSI-u sequences after the program exits. */
static void test_set_clear_replace(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u"); /* depth=1, flags=1 */

    feed(vt, "\x1b[=8;2u"); /* mode 2 = set/OR in 0x8 → 0x9 */
    ASSERT_EQ(vt->kitty_kb_stack[vt->kitty_kb_depth], 9u);

    feed(vt, "\x1b[=1;3u"); /* mode 3 = reset bit 0x1 → 0x8 */
    ASSERT_EQ(vt->kitty_kb_stack[vt->kitty_kb_depth], 8u);

    feed(vt, "\x1b[=4;1u"); /* mode 1 = reset all + set 0x4 → 0x4 */
    ASSERT_EQ(vt->kitty_kb_stack[vt->kitty_kb_depth], 4u);

    /* The TUI exit form: `CSI = 0 ; 1 u` clears every flag. */
    feed(vt, "\x1b[=0;1u");
    ASSERT_EQ(vt->kitty_kb_stack[vt->kitty_kb_depth], 0u);

    /* Default mode is 1; bare `CSI = N u` is reset-and-set. */
    feed(vt, "\x1b[=2u");
    ASSERT_EQ(vt->kitty_kb_stack[vt->kitty_kb_depth], 2u);
    cfr_free(vt);
}

/* Report-all (flag 0x8) makes even an unmodified Tab go through
 * CSI-u. Useful for TUIs that want unambiguous key reporting. */
static void test_report_all_bare_tab(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>9u"); /* disambig + report-all */
    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, 0);
    ASSERT_STR_EQ(g_output_buf, "\x1b[9u");
    cfr_free(vt);
}

/* xterm modifyOtherKeys (CSI > 4 ; m) — level 1. coffer honours this
 * so apps that request it (Emacs's term/xterm.el sends `CSI > 4 ; 1 m`
 * via modifyOtherKeys) receive the xterm tilde form for modified keys
 * that have no traditional control encoding. Level 1 leaves Ctrl+ASCII
 * alone (Ctrl+C stays 0x03 so SIGINT still works). */

/* Ctrl+Enter under modifyOtherKeys=1 → xterm tilde form. */
static void test_modify_other_keys_ctrl_enter(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;5;13~");
    cfr_free(vt);
}

/* Ctrl+Tab under modifyOtherKeys=1 → tilde form. */
static void test_modify_other_keys_ctrl_tab(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;5;9~");
    cfr_free(vt);
}

/* Shift+Enter under modifyOtherKeys=1 → tilde form with mod=2. */
static void test_modify_other_keys_shift_enter(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;2;13~");
    cfr_free(vt);
}

/* Bare Enter under modifyOtherKeys=1 is still a plain \r. */
static void test_modify_other_keys_bare_enter_unchanged(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, 0);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* Ctrl+letter under modifyOtherKeys=1 stays the control byte — level 1
 * must not touch keys with a traditional control mapping, or Ctrl+C
 * stops producing SIGINT. */
static void test_modify_other_keys_ctrl_letter_unchanged(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    clear_output();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x01u);
    cfr_free(vt);
}

/* CSI > 4 ; 0 m turns modifyOtherKeys back off. */
static void test_modify_other_keys_off(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    feed(vt, "\x1b[>4;0m");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* RIS clears modifyOtherKeys along with the kitty stack. */
static void test_modify_other_keys_ris_resets(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    feed(vt, "\x1b"
             "c"); /* RIS */
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* The kitty protocol still wins when both are active: Disambiguate
 * routes modified Enter through CSI-u, not the tilde form. */
static void test_modify_other_keys_kitty_still_wins(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    feed(vt, "\x1b[>1u"); /* kitty disambiguate */
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13;5u");
    cfr_free(vt);
}

/* CSI > 4 ; 2 m is xterm's modifyOtherKeys; the same params interpreted
 * as SGR mean "underline; faint". Modern TUIs
 * emit this on startup right next to their kitty-stack push, so if we
 * route it through SGR every subsequent character renders underlined.
 * The intermediate must be honoured. */
static void test_modify_other_keys_is_not_sgr(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;2m"); /* must NOT touch the SGR pen */
    feed(vt, "X");
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->cp, (uint32_t)'X');
    /* Default style — no underline, no faint set. The simplest
     * post-condition is that the style id matches the default
     * (0) since no SGR has been applied. */
    ASSERT_EQ(c->style_id, 0u);
    cfr_free(vt);
}

/* RIS (ESC c) — what `reset(1)` sends — must pop every kitty keyboard
 * flag. Without this, a TUI that pushed `CSI > 1 u` and crashed before
 * popping leaves Ctrl+letter routed through CSI-u, breaking the shell:
 * Ctrl+C arrives as `ESC[99;5u` instead of 0x03, so SIGINT never fires
 * and `reset` doesn't fix it. The regression this test guards. */
static void test_ris_clears_kitty_stack(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u"); /* push disambiguate */
    feed(vt, "\x1b[>9u"); /* push disambig + report-all */
    ASSERT_EQ((int)vt->kitty_kb_depth, 2);

    feed(vt, "\x1b"
             "c"); /* RIS */
    ASSERT_EQ((int)vt->kitty_kb_depth, 0);
    ASSERT_EQ(vt->kitty_kb_stack[0], 0u);

    /* The behavioural assertion: Ctrl+a is back to 0x01, not CSI-u. */
    clear_output();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x01u);
    cfr_free(vt);
}

/* RIS clears DEC private modes (mouse, bracketed paste, DECCKM, ...).
 * Without this, an app that left mouse tracking on or arrows in
 * application mode would persist through `reset`. */
static void test_ris_clears_modes(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?1000h"); /* mouse btn-event */
    feed(vt, "\x1b[?2004h"); /* bracketed paste */
    feed(vt, "\x1b[?1h");    /* DECCKM */
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_MOUSE_BTN_EVENT));
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_BRACKETED_PASTE));
    ASSERT_TRUE(vt->decckm);

    feed(vt, "\x1b"
             "c"); /* RIS */
    ASSERT_TRUE(!cfr_get_mode(vt, CFR_MODE_MOUSE_BTN_EVENT));
    ASSERT_TRUE(!cfr_get_mode(vt, CFR_MODE_BRACKETED_PASTE));
    ASSERT_TRUE(!vt->decckm);

    /* Cursor visible/blink defaults are restored, not zeroed. */
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CURSOR_VISIBLE));
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CURSOR_BLINK));

    /* Behavioural: arrow keys are back in normal mode (ESC[A, not ESCOA). */
    clear_output();
    cfr_send_key(vt, CFR_KEY_UP, 0);
    ASSERT_STR_EQ(g_output_buf, "\x1b[A");
    cfr_free(vt);
}

/* RIS must fire set_mode for every mode that flips off so the host
 * tears down mouse capture, paste handling, etc. */
static int g_set_mode_calls;
static CfrMode g_set_mode_last_mode;
static bool g_set_mode_last_on;
static bool g_set_mode_saw_mouse_off;
static bool g_set_mode_saw_paste_off;
static void on_set_mode(CfrMode m, bool on, void *u)
{
    (void)u;
    g_set_mode_calls++;
    g_set_mode_last_mode = m;
    g_set_mode_last_on = on;
    if (m == CFR_MODE_MOUSE_BTN_EVENT && !on)
        g_set_mode_saw_mouse_off = true;
    if (m == CFR_MODE_BRACKETED_PASTE && !on)
        g_set_mode_saw_paste_off = true;
}

static void test_ris_fires_set_mode_callback(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cb.set_mode = on_set_mode;
    cfr_set_callbacks(vt, &cb, NULL);
    g_output_len = 0;

    feed(vt, "\x1b[?1000h"); /* mouse on — host gets set_mode(..., true) */
    feed(vt, "\x1b[?2004h"); /* paste on */

    g_set_mode_calls = 0;
    g_set_mode_saw_mouse_off = false;
    g_set_mode_saw_paste_off = false;

    feed(vt, "\x1b"
             "c"); /* RIS */

    ASSERT_TRUE(g_set_mode_saw_mouse_off);
    ASSERT_TRUE(g_set_mode_saw_paste_off);
    cfr_free(vt);
}

/* Bare CSI u (no intermediate) must still behave as ANSI restore-
 * cursor — not regressing the pre-kitty behaviour everything else
 * already relies on. */
static void test_bare_csi_u_still_restores(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[5;5H\x1b[s"); /* save (4,4) */
    feed(vt, "\x1b[10;10H");     /* move to (9,9) */
    feed(vt, "\x1b[u");          /* bare restore */
    CfrCursor c = cfr_get_cursor(vt);
    ASSERT_EQ(c.row, 4);
    ASSERT_EQ(c.col, 4);
    cfr_free(vt);
}

/* XTVERSION (CSI > Ps q) — reply with DCS > | <name> ST.
 * Emacs uses this to auto-enable xterm-mouse-mode on known terminals. */
static void test_xtversion_default_name(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>0q");
    ASSERT_STR_EQ(g_output_buf, "\x1bP>|coffer\x1b\\");
    cfr_free(vt);
}

static void test_xtversion_custom_name(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    cfg.terminal_name = "portty";
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cfr_set_callbacks(vt, &cb, NULL);
    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b[>0q");
    ASSERT_STR_EQ(g_output_buf, "\x1bP>|portty\x1b\\");
    cfr_free(vt);
}

/* `CSI ? Ps q` is NOT the xterm DECSCUSR form (that is `CSI Ps SP q`):
 * the private variant is unknown here and must stay completely silent
 * — no XTVERSION reply, no cursor change. */
static void test_private_q_stays_silent(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?3q");
    ASSERT_EQ(g_output_len, 0);
    ASSERT_EQ(cfr_get_cursor(vt).shape, CFR_CURSOR_BLOCK);
    cfr_free(vt);
}

/* DECSCUSR (CSI Ps SP q), xterm's Ps table: 0/1 blinking block,
 * 2 steady block, 3 blinking underline, 4 steady underline,
 * 5 blinking bar, 6 steady bar. */
static void test_decscusr_style_table(void)
{
    static const struct
    {
        int ps;
        CfrCursorShape shape;
        bool blink;
    } cases[] = {
        { 0, CFR_CURSOR_BLOCK, true },
        { 1, CFR_CURSOR_BLOCK, true },
        { 2, CFR_CURSOR_BLOCK, false },
        { 3, CFR_CURSOR_UNDERLINE, true },
        { 4, CFR_CURSOR_UNDERLINE, false },
        { 5, CFR_CURSOR_BAR, true },
        { 6, CFR_CURSOR_BAR, false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CfrTerm *vt = make_term();
        char buf[16];
        snprintf(buf, sizeof(buf), "\x1b[%d q", cases[i].ps);
        feed(vt, buf);
        CfrCursor c = cfr_get_cursor(vt);
        ASSERT_EQ(c.shape, cases[i].shape);
        ASSERT_TRUE(c.blink == cases[i].blink);
        cfr_free(vt);
    }

    /* A missing Ps behaves like 0. */
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[2 q");
    feed(vt, "\x1b[ q");
    CfrCursor c = cfr_get_cursor(vt);
    ASSERT_EQ(c.shape, CFR_CURSOR_BLOCK);
    ASSERT_TRUE(c.blink);
    cfr_free(vt);
}

/* Ps = 7 restores the initial (CfrConfig) style — xterm's
 * "initial resources". Out-of-range Ps is ignored. */
static void test_decscusr_initial_and_invalid(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    cfg.cursor_shape = CFR_CURSOR_BAR;
    cfg.cursor_blink = 0; /* steady */
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cfr_set_callbacks(vt, &cb, NULL);

    feed(vt, "\x1b[3 q"); /* blinking underline */
    ASSERT_EQ(cfr_get_cursor(vt).shape, CFR_CURSOR_UNDERLINE);
    ASSERT_TRUE(cfr_get_cursor(vt).blink);

    feed(vt, "\x1b[7 q");
    ASSERT_EQ(cfr_get_cursor(vt).shape, CFR_CURSOR_BAR);
    ASSERT_FALSE(cfr_get_cursor(vt).blink);

    feed(vt, "\x1b[8 q"); /* out of range: ignored */
    ASSERT_EQ(cfr_get_cursor(vt).shape, CFR_CURSOR_BAR);
    ASSERT_FALSE(cfr_get_cursor(vt).blink);
    cfr_free(vt);
}

/* DECSCUSR and the AT&T blink mode (?12) share one blink state —
 * mirrored into CFR_MODE_CURSOR_BLINK, with set_mode on real changes
 * only. Modes 13/14 are user-preference in xterm and ignored there. */
static void test_blink_state_is_shared(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cb.set_mode = on_set_mode;
    cfr_set_callbacks(vt, &cb, NULL);
    g_set_mode_calls = 0;

    feed(vt, "\x1b[2 q"); /* steady block */
    ASSERT_FALSE(cfr_get_cursor(vt).blink);
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CURSOR_BLINK));
    ASSERT_EQ(g_set_mode_calls, 1);

    /* Redundant set: the state is unchanged, so no callback. */
    feed(vt, "\x1b[?12l");
    ASSERT_EQ(g_set_mode_calls, 1);

    feed(vt, "\x1b[?12h"); /* start blinking again */
    ASSERT_TRUE(cfr_get_cursor(vt).blink);
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CURSOR_BLINK));
    ASSERT_EQ(g_set_mode_calls, 2);

    feed(vt, "\x1b[?13l");
    feed(vt, "\x1b[?14h");
    ASSERT_TRUE(cfr_get_cursor(vt).blink);
    ASSERT_EQ(g_set_mode_calls, 2);
    cfr_free(vt);
}

static int g_movecursor_calls;
static int g_damage_calls;
static CfrRect g_damage_rect;

static void on_movecursor(CfrCursor cur, void *u)
{
    (void)cur;
    (void)u;
    g_movecursor_calls++;
}
static void on_damage(CfrRect rect, void *u)
{
    (void)u;
    g_damage_calls++;
    g_damage_rect = rect;
}

/* A style change repaints the cursor cell (the damage flush watches
 * only row/col/visibility) and re-reports the cursor. */
static void test_style_change_damages_cursor_cell(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cb.movecursor = on_movecursor;
    cb.damage = on_damage;
    cfr_set_callbacks(vt, &cb, NULL);

    feed(vt, "\x1b[5;10H"); /* row 4, col 9 */
    cfr_damage_flush(vt);   /* settle the move's fold-in damage */
    g_damage_calls = 0;
    g_movecursor_calls = 0;

    feed(vt, "\x1b[5 q"); /* blinking bar */
    ASSERT_EQ(g_movecursor_calls, 1);
    cfr_damage_flush(vt);
    ASSERT_EQ(g_damage_calls, 1);
    ASSERT_EQ(g_damage_rect.start_row, 4);
    ASSERT_EQ(g_damage_rect.end_row, 4);
    ASSERT_EQ(g_damage_rect.start_col, 9);
    ASSERT_EQ(g_damage_rect.end_col, 9);
    cfr_free(vt);
}

/* RIS restores the configured cursor style and dynamic colors. */
static void test_ris_restores_style_and_colors(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    cfg.cursor_shape = CFR_CURSOR_UNDERLINE;
    cfg.cursor_blink = 0; /* steady */
    cfg.fg_color = (CfrColorValue){ true, 0x112233 };
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cfr_set_callbacks(vt, &cb, NULL);

    feed(vt, "\x1b[5 q");
    feed(vt, "\x1b]10;#ffffff\x1b\\");
    feed(vt, "\x1b]12;#ff00ff\x1b\\");
    feed(vt, "\x1b"
             "c"); /* RIS */

    ASSERT_EQ(cfr_get_cursor(vt).shape, CFR_CURSOR_UNDERLINE);
    ASSERT_FALSE(cfr_get_cursor(vt).blink);
    uint32_t rgb = 0;
    bool set = false;
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 10, &rgb, &set));
    ASSERT_EQ(rgb, 0x112233u);
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_FALSE(set);
    cfr_free(vt);
}

/* A program that pushed the kitty keyboard flags and died leaves them
 * set: every Ctrl+key is then routed through CSI-u and the shell stops
 * understanding them. cfr_reset_input_state() pops the stack. */
static void test_reset_input_state_clears_kitty_stack(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>5u"); /* push disambiguate + report-all */
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 5);

    clear_output();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5u");

    cfr_reset_input_state(vt);
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0);

    clear_output();
    cfr_send_text(vt, "a", 1, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x01");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, 0);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* The input-state reset leaves the screen and the scrollback alone —
 * only the key encodings change. */
static void test_reset_input_state_keeps_screen(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "hello");
    cfr_reset_input_state(vt);
    char buf[64] = { 0 };
    cfr_row_text(vt, 0, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "hello");
    cfr_free(vt);
}

/* Application cursor keys (DECCKM) left on by a dead program make the
 * arrows send SS3 sequences the shell does not understand. */
static void test_reset_input_state_clears_decckm(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?1h");
    clear_output();
    cfr_send_key(vt, CFR_KEY_UP, 0);
    ASSERT_STR_EQ(g_output_buf, "\x1bOA");

    cfr_reset_input_state(vt);
    clear_output();
    cfr_send_key(vt, CFR_KEY_UP, 0);
    ASSERT_STR_EQ(g_output_buf, "\x1b[A");
    cfr_free(vt);
}

/* xterm modifyOtherKeys (CSI > 4 ; 1 m) left on by a dead program turns
 * Ctrl+key into CSI 27;<mod>;<code>~, which readline ignores. */
static void test_reset_input_state_clears_modify_other_keys(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;5;13~");

    cfr_reset_input_state(vt);
    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* Mouse reporting left on by a dead program steals every click, so the
 * user can no longer select text. */
static void test_reset_input_state_clears_mouse_reporting(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?1000h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_MOUSE_BTN_EVENT));
    cfr_reset_input_state(vt);
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_MOUSE_BTN_EVENT));
    cfr_free(vt);
}

/* Bracketed paste belongs to the shell (bash enables it at startup), so
 * the input-state reset leaves it alone. */
static void test_reset_input_state_keeps_bracketed_paste(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?2004h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_BRACKETED_PASTE));
    cfr_reset_input_state(vt);
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_BRACKETED_PASTE));
    cfr_free(vt);
}

/* The full reset (RIS) clears the screen and the scrollback too — it
 * is what the shell command `reset` does. */
static void test_reset_clears_screen(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "hello\r\nworld\r\n");
    feed(vt, "\x1b[>5u");
    cfr_reset(vt);

    char buf[64] = { 0 };
    cfr_row_text(vt, 0, buf, sizeof(buf));
    ASSERT_STR_EQ(buf, "");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0);
    cfr_free(vt);
}

/* Popping the whole stack restores the legacy encoding. */
static void test_kitty_kb_pop_all(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    feed(vt, "\x1b[>8u");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 8);
    cfr_kitty_kb_pop(vt, 0);
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0);
    cfr_free(vt);
}

/* ------------------------------------------------------------------ */
/* Report event types (flag 0b10)                                      */
/* ------------------------------------------------------------------ */

/* A release exists only when the program asked for event types: the flag
 * is what tells the terminal to spend bytes on it. */
static void test_event_release_needs_the_flag(void)
{
    CfrTerm *vt = make_term();
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_EQ(g_output_len, 0);
    cfr_free(vt);
}

/* The other half of the rule: a release has no encoding without the flag,
 * but a repeat does. The legacy protocol reports autorepeat as a press, so a
 * held arrow or Backspace keeps working in a shell that never pushed
 * `CSI > 2 u`; only the event sub-field needs the flag. */
static void test_event_repeat_without_the_flag_is_a_press(void)
{
    CfrTerm *vt = make_term();

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[D");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_F5, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[15~");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_F2, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1bOQ");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_UP, CFR_MOD_CTRL, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;5A");
    cfr_free(vt);
}

/* DECCKM changes the bare form of a repeat exactly as it changes a press. */
static void test_event_repeat_follows_decckm(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?1h");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1bOD");
    cfr_free(vt);
}

/* Enter, Tab and Backspace keep their legacy byte under the flag, so their
 * repeat is that byte again: the spec's exception withholds the release, not
 * the autorepeat. */
static void test_event_repeat_legacy_special_keys(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\r");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_TAB, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\t");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_TAB, CFR_MOD_SHIFT, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[9;2:2u");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_BACKSPACE, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x7f");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ESCAPE, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b");
    cfr_free(vt);
}

/* Report event types pulls a modified control key into CSI-u so the
 * repeat carries its type: Ctrl+W held is `CSI 119;5:2u`, not the bare
 * 0x17 byte (which cannot tag a repeat). The bare C0 keys keep their
 * bytes — see test_event_repeat_legacy_special_keys. */
static void test_event_repeat_control_byte_is_csi_u(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_text_event(vt, "w", 1, CFR_MOD_CTRL, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[119;5:2u");
    cfr_free(vt);
}

/* Text repeats as text: `Report event types` alone does not turn a letter
 * into an escape code, and a release of that letter produces nothing. */
static void test_event_repeat_text_is_a_press(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");

    clear_output();
    cfr_send_text_event(vt, "a", 1, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "a");

    clear_output();
    cfr_send_text_event(vt, "ä", 2, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "ä");
    cfr_free(vt);
}

/* modifyOtherKeys has no event types either: a repeat is the same sequence
 * again. */
static void test_event_repeat_modify_other_keys(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_CTRL, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;5;13~");
    cfr_free(vt);
}

/* A press is byte-for-byte the legacy sequence, flag or no flag: event
 * type 1 is the default and is never written out. */
static void test_event_press_is_unchanged(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[D");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;1:2D");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;1:3D");
    cfr_free(vt);
}

/* The event sub-field rides inside the modifiers parameter, so a modified
 * key keeps its modifier value. */
static void test_event_carries_modifiers(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_UP, CFR_MOD_CTRL, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;5:3A");
    cfr_free(vt);
}

/* Tilde-form keys carry the type in the same sub-field. */
static void test_event_tilde_key(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_DEL, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[3;1:3~");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_PAGEUP, CFR_MOD_SHIFT, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[5;2:2~");
    cfr_free(vt);
}

/* Under Report event types even a bare F1-F4 press uses the CSI form:
 * the SS3 spelling cannot carry a repeat/release tag, so the protocol
 * drops it once events are requested. F3 has no `CSI 1;mods R` form —
 * `CSI R` clashes with the cursor position report — so it is `CSI 13~`. */
static void test_event_ss3_key_keeps_its_letter(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_F2, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[Q");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_F2, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;1:3Q");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_F3, CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13;2~");
    cfr_free(vt);
}

/* An application that pushed Disambiguate gets CSI-u keys; the event type
 * is a sub-field of their modifier parameter. */
static void test_event_csi_u_key(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>3u"); /* disambiguate + report event types */
    clear_output();
    cfr_send_text_event(vt, "a", 1, CFR_MOD_CTRL, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5u");

    clear_output();
    cfr_send_text_event(vt, "a", 1, CFR_MOD_CTRL, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5:2u");

    clear_output();
    cfr_send_text_event(vt, "a", 1, CFR_MOD_CTRL, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5:3u");
    cfr_free(vt);
}

/* Text is not an event: without Report all keys as escape codes a letter
 * stays a letter, and a release produces nothing. */
static void test_event_text_has_no_release(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_text_event(vt, "a", 1, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "a");

    clear_output();
    cfr_send_text_event(vt, "a", 1, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_EQ(g_output_len, 0);
    cfr_free(vt);
}

/* Ctrl+C is the 0x03 byte on press, but its release is a CSI-u key so
 * the event type has somewhere to live: `CSI 99;5:3u`. */
static void test_event_control_byte_release_is_csi_u(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_text_event(vt, "c", 1, CFR_MOD_CTRL, CFR_KEY_PRESS);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x03u);

    clear_output();
    cfr_send_text_event(vt, "c", 1, CFR_MOD_CTRL, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[99;5:3u");
    cfr_free(vt);
}

/* Enter/Tab/Backspace keep the spec's exception: no release unless the
 * program also asked for Report all keys as escape codes, so `reset` stays
 * typable at a shell prompt. */
static void test_event_enter_tab_backspace_have_no_release(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_NONE, CFR_KEY_RELEASE);
    cfr_send_key_event(vt, CFR_KEY_TAB, CFR_MOD_NONE, CFR_KEY_RELEASE);
    cfr_send_key_event(vt, CFR_KEY_BACKSPACE, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_EQ(g_output_len, 0);

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* ...but with Report all keys as escape codes they are CSI-u keys, and a
 * release then has somewhere to go. */
static void test_event_enter_with_report_all(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>10u"); /* report types + report all */
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13;1:3u");
    cfr_free(vt);
}

/* Popping the flag turns event reporting back off. */
static void test_event_after_pop(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");
    feed(vt, "\x1b[<u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_EQ(g_output_len, 0);
    cfr_free(vt);
}

/* modifyOtherKeys is a different protocol: it has no event types, so a
 * release emits nothing even while the kitty flag is on. */
static void test_event_modify_other_keys_has_no_release(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>4;1m");
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_CTRL, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27;5;13~");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_ENTER, CFR_MOD_CTRL, CFR_KEY_RELEASE);
    ASSERT_EQ(g_output_len, 0);
    cfr_free(vt);
}

/* DECCKM's SS3 spelling is a legacy form: Report event types drops it
 * for the CSI form even on a bare press, and a release tags its type. */
static void test_event_ignores_decckm(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?1h");
    feed(vt, "\x1b[>2u");
    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[D");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;1:3D");
    cfr_free(vt);
}

/* ------------------------------------------------------------------ */
/* Legacy encoding tables                                              */
/* ------------------------------------------------------------------ */

/* The C0 keys keep the protocol's legacy bytes under modifiers: Alt
 * prefixes ESC, Ctrl+Backspace is 0x08 (the word-erase byte), and
 * Alt+Shift+Tab is ESC ESC [Z. */
static void test_legacy_c0_modifiers(void)
{
    CfrTerm *vt = make_term();

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\r");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL | CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\r");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ESCAPE, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\x1b");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x08");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\x7f");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_CTRL | CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\x08");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\t");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\t");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_SHIFT | CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\x1b[Z");
    cfr_free(vt);
}

/* The legacy ctrl table: the digits and punctuation that map to a C0
 * byte, and the keys it leaves untouched. */
static void test_legacy_ctrl_mapping(void)
{
    static const struct
    {
        uint32_t key;
        uint8_t byte;
    } mapped[] = {
        { '2', 0x00 },
        { '3', 0x1b },
        { '4', 0x1c },
        { '5', 0x1d },
        { '6', 0x1e },
        { '7', 0x1f },
        { '8', 0x7f },
        { '/', 0x1f },
        { '[', 0x1b },
        { '\\', 0x1c },
        { ']', 0x1d },
        { '^', 0x1e },
        { '_', 0x1f },
        { '~', 0x1e },
        { 'a', 0x01 },
        { 'z', 0x1a },
        { ' ', 0x00 },
        { '@', 0x00 },
        { '?', 0x7f },
    };
    for (size_t i = 0; i < sizeof(mapped) / sizeof(mapped[0]); i++) {
        CfrTerm *vt = make_term();
        clear_output();
        cfr_send_key_code(vt, mapped[i].key, 0, CFR_MOD_CTRL);
        ASSERT_EQ(g_output_len, (size_t)1);
        ASSERT_EQ((unsigned char)g_output_buf[0], mapped[i].byte);
        cfr_free(vt);
    }

    /* Keys the table leaves untouched by ctrl. */
    static const uint32_t untouched[] = { '0', '1', '9', ';', ',' };
    for (size_t i = 0; i < sizeof(untouched) / sizeof(untouched[0]); i++) {
        CfrTerm *vt = make_term();
        clear_output();
        cfr_send_key_code(vt, untouched[i], 0, CFR_MOD_CTRL);
        ASSERT_EQ(g_output_len, (size_t)1);
        ASSERT_EQ((unsigned char)g_output_buf[0], (unsigned char)untouched[i]);
        cfr_free(vt);
    }
}

/* Shift folds into the key before the ctrl table unless the key is a
 * lowercase letter: Ctrl+Shift+minus is the Ctrl+_ byte 0x1f (readline's
 * undo) and Ctrl+Shift+1 is '!', while a letter keeps the CSI-u form so
 * both modifier bits survive. Kitty's reference encoder folds the same
 * way; its spec's example table says CSI-u for every Ctrl+Shift key, but
 * the encoder is the reference. */
static void test_legacy_ctrl_shift_text(void)
{
    CfrTerm *vt = make_term();

    clear_output();
    cfr_send_key_code(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;6u");

    clear_output();
    cfr_send_key_code(vt, '1', '!', CFR_MOD_CTRL | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "!");

    clear_output();
    cfr_send_key_code(vt, '1', '!', CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "1");

    clear_output();
    cfr_send_key_code(vt, '1', '!', CFR_MOD_ALT | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b!");

    clear_output();
    cfr_send_key_code(vt, ' ', 0, CFR_MOD_CTRL | CFR_MOD_SHIFT);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x00u);

    /* Ctrl+Shift+minus folds '_' into the key and maps it through the
     * ctrl table: the 0x1f byte readline binds as undo. */
    clear_output();
    cfr_send_key_code(vt, '-', '_', CFR_MOD_CTRL | CFR_MOD_SHIFT);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x1fu);

    /* Alt rides the folded form as the ESC prefix. */
    clear_output();
    cfr_send_key_code(vt, '-', '_', CFR_MOD_CTRL | CFR_MOD_ALT | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b\x1f");

    /* A shifted form with no ctrl mapping passes through untouched. */
    clear_output();
    cfr_send_key_code(vt, ';', ':', CFR_MOD_CTRL | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, ":");

    /* A letter never folds under Ctrl, so Ctrl+Alt+Shift keeps the
     * CSI-u form that carries every modifier bit. */
    clear_output();
    cfr_send_key_code(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_ALT | CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;8u");
    cfr_free(vt);
}

/* The lock modifiers are not part of the legacy encoding, and are
 * reported once the application asks for an enhancement. */
static void test_legacy_masks_lock_modifiers(void)
{
    CfrTerm *vt = make_term();
    clear_output();
    cfr_send_key_code(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_CAPS_LOCK);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x01u);

    feed(vt, "\x1b[>8u"); /* report all keys as escape codes */
    clear_output();
    cfr_send_key_code(vt, 'a', 'A', CFR_MOD_CAPS_LOCK | CFR_MOD_NUM_LOCK);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;193u");
    cfr_free(vt);
}

/* ------------------------------------------------------------------ */
/* Disambiguate and Report all                                         */
/* ------------------------------------------------------------------ */

/* Disambiguate exists to separate Escape from the start of an escape
 * code, so the bare key becomes CSI 27u. Enter, Tab and Backspace keep
 * their legacy bytes. */
static void test_disambiguate_bare_keys(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ESCAPE, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[27u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\r");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\t");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x7f");
    cfr_free(vt);
}

/* DECCKM is a legacy-mode form: under an enhancement the arrows use the
 * canonical CSI form, and bare F1/F2/F4 lose the SS3 spelling. */
static void test_disambiguate_cursor_and_function_keys(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[?1h"); /* DECCKM */
    feed(vt, "\x1b[>1u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_UP, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[A");

    clear_output();
    cfr_send_key(vt, CFR_KEY_HOME, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[H");

    clear_output();
    cfr_send_key(vt, CFR_KEY_F1, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[P");

    clear_output();
    cfr_send_key(vt, CFR_KEY_F2, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[Q");

    clear_output();
    cfr_send_key(vt, CFR_KEY_F4, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[S");
    cfr_free(vt);
}

/* Report all keys as escape codes turns a text key into a CSI-u key
 * event, with the unshifted codepoint and the modifiers as given. */
static void test_report_all_text_key(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>10u"); /* report all + report event types */

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2:2u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2:3u");

    /* A key with no text, and a non-ASCII key, use the same form. */
    clear_output();
    cfr_send_key_code_event(vt, 0x00e9, 0x00c9, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[233u");
    cfr_free(vt);
}

/* Modifier keys exist only under Report all keys as escape codes, and
 * carry their own bit on the press and its absence on the release. */
static void test_report_all_modifier_keys(void)
{
    CfrTerm *vt = make_term();

    clear_output();
    cfr_send_key(vt, CFR_KEY_LEFT_SHIFT, CFR_MOD_SHIFT);
    ASSERT_EQ(g_output_len, (size_t)0);

    feed(vt, "\x1b[>10u");
    clear_output();
    cfr_send_key(vt, CFR_KEY_LEFT_CONTROL, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[57442;5u");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_LEFT_CONTROL, CFR_MOD_NONE,
                       CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[57442;1:3u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_CAPS_LOCK, CFR_MOD_CAPS_LOCK);
    ASSERT_STR_EQ(g_output_buf, "\x1b[57358;65u");
    cfr_free(vt);
}

/* Keypad keys are their normal equivalents in the legacy encoding and
 * dedicated functional numbers under an enhancement. */
static void test_keypad_keys(void)
{
    CfrTerm *vt = make_term();

    clear_output();
    cfr_send_key(vt, CFR_KEY_KP_ENTER, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\r");

    clear_output();
    cfr_send_key(vt, CFR_KEY_KP_5, CFR_MOD_CTRL);
    ASSERT_EQ(g_output_len, (size_t)1);
    ASSERT_EQ((unsigned char)g_output_buf[0], 0x1dU);

    feed(vt, "\x1b[>1u");
    clear_output();
    cfr_send_key(vt, CFR_KEY_KP_5, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[57404u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_KP_ENTER, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[57414u");
    cfr_free(vt);
}

/* Report associated text (0x10) appends the character the key would
 * insert as a third parameter: Shift+1 is `CSI 49;2;33u`, so an
 * application reading the text field inserts `!`, not the base key `1`.
 * An unmodified key carries its own codepoint as the text. */
static void test_report_text_shifted_key(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>25u"); /* disambig + report-all + report-text */

    clear_output();
    cfr_send_key_code_event(vt, '1', '!', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[49;2;33u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2;65u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;;97u");

    clear_output();
    cfr_send_key_code_event(vt, '1', '!', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[49;;49u");

    clear_output();
    cfr_send_key_code_event(vt, ' ', ' ', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[32;;32u");

    /* A non-ASCII key reports its own codepoints the same way. */
    clear_output();
    cfr_send_key_code_event(vt, 0x00e9, 0x00c9, CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[233;;233u");

    clear_output();
    cfr_send_key_code_event(vt, 0x00e9, 0x00c9, CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[233;2;201u");
    cfr_free(vt);
}

/* The text rides press and repeat only, and never appears when a
 * modifier consumes the key: a release has no text, and Ctrl/Alt/Super
 * produce control bytes or nothing, not characters. Enter, Tab and
 * Backspace would only carry control codes, so they stay textless. */
static void test_report_text_events_and_modifiers(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>27u"); /* 25 + report event types */

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2:2;65u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2:3u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CTRL, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_SHIFT,
                            CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;6u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_ALT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;3u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SUPER, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;9u");

    feed(vt, "\x1b[<u");
    feed(vt, "\x1b[>25u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[9u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[127u");
    cfr_free(vt);
}

/* Report associated text is an enhancement to Report all keys and is
 * undefined without it: the text flag alone changes nothing. */
static void test_report_text_needs_report_all(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>17u"); /* disambig + report-text, no report-all */

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_SHIFT,
                            CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;6u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_EQ(g_output_len, (size_t)0);
    cfr_free(vt);
}

/* Report alternate keys (0x4) adds the shifted form as a sub-field of
 * the key parameter, but only while Shift is in the modifiers and the
 * shifted form differs from the key. It enhances the escape-code form
 * only: a legacy text key keeps its byte. */
static void test_report_alternates_shifted_key(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>5u"); /* disambig + alternates */

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_SHIFT,
                            CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97:65;6u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "A");

    feed(vt, "\x1b[<u");
    feed(vt, "\x1b[>12u"); /* report-all + alternates */

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97:65;2u");

    clear_output();
    cfr_send_key_code_event(vt, '1', '!', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[49:33;2u");

    /* No Shift, no alternate — even when the host knows the shifted
     * form; and no redundant sub-field when the forms are equal. */
    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CTRL, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;5u");

    clear_output();
    cfr_send_key_code_event(vt, '1', '1', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[49;2u");

    /* Both enhancements together: the alternate and the text. */
    feed(vt, "\x1b[<u");
    feed(vt, "\x1b[>29u"); /* 25 + alternates */

    clear_output();
    cfr_send_key_code_event(vt, '1', '!', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[49:33;2;33u");
    cfr_free(vt);
}

/* Disambiguate only pulls the ambiguous Ctrl/Alt combinations into
 * CSI-u: a Shift-only text key still produces its character, exactly as
 * the legacy encoding and kitty's text path do. */
static void test_disambiguate_shift_text_stays_text(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "A");

    clear_output();
    cfr_send_key_code_event(vt, '1', '!', CFR_MOD_SHIFT, CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "!");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CTRL | CFR_MOD_SHIFT,
                            CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;6u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_ALT | CFR_MOD_SHIFT,
                            CFR_KEY_PRESS);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;4u");
    cfr_free(vt);
}

/* A printable key with no effective modifier is text on press/repeat
 * (the host sends the character, locks included) but a CSI-u key on
 * release, where there is no text and the event type needs a home. */
static void test_printable_release_under_event_types(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>3u"); /* disambig + event types */

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_NONE, CFR_KEY_PRESS);
    ASSERT_EQ(g_output_len, (size_t)0);

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;1:3u");

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_SHIFT, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;2:3u");

    /* Caps Lock alone is text on press; the release keeps the lock bit. */
    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CAPS_LOCK, CFR_KEY_PRESS);
    ASSERT_EQ(g_output_len, (size_t)0);

    clear_output();
    cfr_send_key_code_event(vt, 'a', 'A', CFR_MOD_CAPS_LOCK, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[97;65:3u");
    cfr_free(vt);
}

/* The keypad's legacy equivalents apply to every event type: a release
 * of KP_5 is the printable key's CSI-u form, while KP_ENTER keeps the
 * C0 rule (no release without Report all keys). */
static void test_keypad_events_under_event_types(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_KP_5, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[53;1:3u");

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_KP_ENTER, CFR_MOD_NONE, CFR_KEY_RELEASE);
    ASSERT_EQ(g_output_len, (size_t)0);

    clear_output();
    cfr_send_key_event(vt, CFR_KEY_KP_ENTER, CFR_MOD_NONE, CFR_KEY_REPEAT);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* Report event types pulls the modified C0 keys into CSI-u so the type
 * can ride along; only their unmodified bytes survive. */
static void test_modified_c0_under_event_types(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>2u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[13;5u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_BACKSPACE, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[127;3u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_TAB, CFR_MOD_SHIFT);
    ASSERT_STR_EQ(g_output_buf, "\x1b[9;2u");

    clear_output();
    cfr_send_key(vt, CFR_KEY_ENTER, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\r");
    cfr_free(vt);
}

/* ------------------------------------------------------------------ */
/* Stack lifetime                                                      */
/* ------------------------------------------------------------------ */

/* The main and alternate screens own independent flag stacks. */
static void test_kitty_stack_per_screen(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 1u);

    feed(vt, "\x1b[?1049h"); /* enter the alternate screen */
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0u);

    feed(vt, "\x1b[>8u");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 8u);

    feed(vt, "\x1b[?1049l"); /* back to the main screen */
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 1u);

    feed(vt, "\x1b[?1049h"); /* the alt stack is preserved */
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 8u);

    feed(vt, "\x1b[?1049l");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 1u);
    cfr_free(vt);
}

/* A push into a full stack evicts the oldest entry, never the newest. */
static void test_kitty_stack_evicts_oldest(void)
{
    CfrTerm *vt = make_term();
    for (int i = 1; i <= 15; ++i) {
        char seq[16];
        snprintf(seq, sizeof(seq), "\x1b[>%du", i);
        feed(vt, seq);
    }
    ASSERT_EQ((int)vt->kitty_kb_depth, 15);
    ASSERT_EQ(vt->kitty_kb_stack[1], 1u);
    ASSERT_EQ(vt->kitty_kb_stack[15], 15u);

    feed(vt, "\x1b[>7u");
    ASSERT_EQ((int)vt->kitty_kb_depth, 15);
    ASSERT_EQ(vt->kitty_kb_stack[1], 2u); /* the first push is gone */
    ASSERT_EQ(vt->kitty_kb_stack[14], 15u);
    ASSERT_EQ(vt->kitty_kb_stack[15], 7u);
    cfr_free(vt);
}

/* The input-state recovery clears both screens' stacks. */
static void test_reset_input_state_clears_both_screens(void)
{
    CfrTerm *vt = make_term();
    feed(vt, "\x1b[>1u");
    feed(vt, "\x1b[?1049h");
    feed(vt, "\x1b[>8u");

    cfr_reset_input_state(vt);
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0u);

    feed(vt, "\x1b[?1049l");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0u);
    feed(vt, "\x1b[?1049h");
    ASSERT_EQ(cfr_get_kitty_kb_flags(vt), 0u);
    cfr_free(vt);
}

int main(int argc, char **argv)
{
    test_parse_args(argc, argv);
    RUN_TEST(test_default_shift_enter_is_cr);
    RUN_TEST(test_disambiguate_shift_enter);
    RUN_TEST(test_disambiguate_bare_enter_unchanged);
    RUN_TEST(test_disambiguate_special_keys);
    RUN_TEST(test_disambiguate_ctrl_letter);
    RUN_TEST(test_disambiguate_ctrl_shift_letter);
    RUN_TEST(test_default_ctrl_letter_is_control_byte);
    RUN_TEST(test_push_pop_restores_flags);
    RUN_TEST(test_pop_past_empty);
    RUN_TEST(test_push_past_capacity);
    RUN_TEST(test_query_active_flags);
    RUN_TEST(test_set_clear_replace);
    RUN_TEST(test_report_all_bare_tab);
    RUN_TEST(test_modify_other_keys_ctrl_enter);
    RUN_TEST(test_modify_other_keys_ctrl_tab);
    RUN_TEST(test_modify_other_keys_shift_enter);
    RUN_TEST(test_modify_other_keys_bare_enter_unchanged);
    RUN_TEST(test_modify_other_keys_ctrl_letter_unchanged);
    RUN_TEST(test_modify_other_keys_off);
    RUN_TEST(test_modify_other_keys_ris_resets);
    RUN_TEST(test_modify_other_keys_kitty_still_wins);
    RUN_TEST(test_modify_other_keys_is_not_sgr);
    RUN_TEST(test_ris_clears_kitty_stack);
    RUN_TEST(test_ris_clears_modes);
    RUN_TEST(test_ris_fires_set_mode_callback);
    RUN_TEST(test_bare_csi_u_still_restores);
    RUN_TEST(test_xtversion_default_name);
    RUN_TEST(test_xtversion_custom_name);
    RUN_TEST(test_private_q_stays_silent);
    RUN_TEST(test_decscusr_style_table);
    RUN_TEST(test_decscusr_initial_and_invalid);
    RUN_TEST(test_blink_state_is_shared);
    RUN_TEST(test_style_change_damages_cursor_cell);
    RUN_TEST(test_ris_restores_style_and_colors);
    RUN_TEST(test_reset_input_state_clears_kitty_stack);
    RUN_TEST(test_reset_input_state_keeps_screen);
    RUN_TEST(test_reset_input_state_clears_decckm);
    RUN_TEST(test_reset_input_state_clears_modify_other_keys);
    RUN_TEST(test_reset_input_state_clears_mouse_reporting);
    RUN_TEST(test_reset_input_state_keeps_bracketed_paste);
    RUN_TEST(test_reset_clears_screen);
    RUN_TEST(test_kitty_kb_pop_all);
    RUN_TEST(test_event_release_needs_the_flag);
    RUN_TEST(test_event_repeat_without_the_flag_is_a_press);
    RUN_TEST(test_event_repeat_follows_decckm);
    RUN_TEST(test_event_repeat_legacy_special_keys);
    RUN_TEST(test_event_repeat_control_byte_is_csi_u);
    RUN_TEST(test_event_repeat_text_is_a_press);
    RUN_TEST(test_event_repeat_modify_other_keys);
    RUN_TEST(test_event_press_is_unchanged);
    RUN_TEST(test_event_carries_modifiers);
    RUN_TEST(test_event_tilde_key);
    RUN_TEST(test_event_ss3_key_keeps_its_letter);
    RUN_TEST(test_event_csi_u_key);
    RUN_TEST(test_event_text_has_no_release);
    RUN_TEST(test_event_control_byte_release_is_csi_u);
    RUN_TEST(test_event_enter_tab_backspace_have_no_release);
    RUN_TEST(test_event_enter_with_report_all);
    RUN_TEST(test_event_after_pop);
    RUN_TEST(test_event_modify_other_keys_has_no_release);
    RUN_TEST(test_event_ignores_decckm);
    RUN_TEST(test_legacy_c0_modifiers);
    RUN_TEST(test_legacy_ctrl_mapping);
    RUN_TEST(test_legacy_ctrl_shift_text);
    RUN_TEST(test_legacy_masks_lock_modifiers);
    RUN_TEST(test_disambiguate_bare_keys);
    RUN_TEST(test_disambiguate_cursor_and_function_keys);
    RUN_TEST(test_report_all_text_key);
    RUN_TEST(test_report_all_modifier_keys);
    RUN_TEST(test_keypad_keys);
    RUN_TEST(test_report_text_shifted_key);
    RUN_TEST(test_report_text_events_and_modifiers);
    RUN_TEST(test_report_text_needs_report_all);
    RUN_TEST(test_report_alternates_shifted_key);
    RUN_TEST(test_disambiguate_shift_text_stays_text);
    RUN_TEST(test_printable_release_under_event_types);
    RUN_TEST(test_keypad_events_under_event_types);
    RUN_TEST(test_modified_c0_under_event_types);
    RUN_TEST(test_kitty_stack_per_screen);
    RUN_TEST(test_kitty_stack_evicts_oldest);
    RUN_TEST(test_reset_input_state_clears_both_screens);
    TEST_SUMMARY();
}
