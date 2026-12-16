/*
 * test_cfr_clipboard — kitty clipboard protocol (OSC 5522), read side.
 *
 * Covers the DECSET ?5522 paste-event mode, its DECRQM answer (0 when the
 * host did not install the clipboard callbacks), the set_mode reporting,
 * and the recovery resets (cfr_reset_input_state and RIS).
 */

#include "test_helpers.h"

#include <coffer/coffer.h>
#include <string.h>

typedef struct
{
    char out[512];
    size_t out_len;
    int out_calls;

    int set_mode_calls;
    int clip_mode_calls;
    bool last_clip_on;
} Capture;

static void cb_output(const uint8_t *bytes, size_t len, void *user)
{
    Capture *cap = user;
    cap->out_calls++;
    size_t room = sizeof(cap->out) - cap->out_len - 1;
    if (len > room)
        len = room;
    memcpy(cap->out + cap->out_len, bytes, len);
    cap->out_len += len;
    cap->out[cap->out_len] = '\0';
}

static void cb_set_mode(CfrMode mode, bool on, void *user)
{
    Capture *cap = user;
    cap->set_mode_calls++;
    if (mode == CFR_MODE_CLIPBOARD_EVENTS) {
        cap->clip_mode_calls++;
        cap->last_clip_on = on;
    }
}

static bool stub_allowed(const CfrClipboardRead *req, void *user)
{
    (void)req;
    (void)user;
    return false;
}

static char *stub_mimes(bool primary, void *user)
{
    (void)primary;
    (void)user;
    return NULL;
}

static void *stub_data(const char *mime, bool primary, size_t *len, void *user)
{
    (void)mime;
    (void)primary;
    (void)len;
    (void)user;
    return NULL;
}

static void stub_free(void *p, void *user)
{
    (void)p;
    (void)user;
}

/* n_callbacks = 4 installs the feature; anything less leaves it out. */
static CfrTerm *make_captured_term(Capture *cap, int n_callbacks)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 4;
    cfg.cols = 10;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);

    CfrCallbacks cb = { 0 };
    cb.output = cb_output;
    cb.set_mode = cb_set_mode;
    if (n_callbacks >= 1)
        cb.clipboard_read_allowed = stub_allowed;
    if (n_callbacks >= 2)
        cb.clipboard_mimes = stub_mimes;
    if (n_callbacks >= 3)
        cb.clipboard_data = stub_data;
    if (n_callbacks >= 4)
        cb.clipboard_free = stub_free;
    cfr_set_callbacks(vt, &cb, cap);
    return vt;
}

static void feed(CfrTerm *vt, const char *s)
{
    cfr_input_write(vt, (const uint8_t *)s, strlen(s));
}

static void reset_output(Capture *cap)
{
    cap->out_len = 0;
    cap->out[0] = '\0';
    cap->out_calls = 0;
}

/* Without the four callbacks the mode does not exist: DECRQM answers 0 and
 * DECSET is ignored without a set_mode report. */
static void test_not_installed(void)
{
    Capture cap = { 0 };
    CfrTerm *vt = make_captured_term(&cap, 0);

    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(cap.out, "\x1b[?5522;0$y");

    reset_output(&cap);
    feed(vt, "\x1b[?5522h");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.set_mode_calls, 0);
    ASSERT_STR_EQ(cap.out, "");

    feed(vt, "\x1b[?5522l");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.set_mode_calls, 0);
    cfr_free(vt);
}

/* A partial set of callbacks is not installed either. */
static void test_partial_callbacks_not_installed(void)
{
    for (int n = 1; n < 4; n++) {
        Capture cap = { 0 };
        CfrTerm *vt = make_captured_term(&cap, n);
        feed(vt, "\x1b[?5522$p");
        ASSERT_STR_EQ(cap.out, "\x1b[?5522;0$y");
        feed(vt, "\x1b[?5522h");
        ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
        ASSERT_EQ(cap.set_mode_calls, 0);
        cfr_free(vt);
    }
}

/* With the four callbacks: DECRQM answers 2 (reset), DECSET/DECRST toggle
 * the mode and report each change exactly once, and DECRQM answers 1 once
 * set. */
static void test_mode_toggle(void)
{
    Capture cap = { 0 };
    CfrTerm *vt = make_captured_term(&cap, 4);

    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(cap.out, "\x1b[?5522;2$y");

    reset_output(&cap);
    feed(vt, "\x1b[?5522h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.set_mode_calls, 1);
    ASSERT_EQ(cap.clip_mode_calls, 1);
    ASSERT_TRUE(cap.last_clip_on);

    /* A repeated set is not a second report. */
    feed(vt, "\x1b[?5522h");
    ASSERT_EQ(cap.set_mode_calls, 1);

    reset_output(&cap);
    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(cap.out, "\x1b[?5522;1$y");

    feed(vt, "\x1b[?5522l");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.set_mode_calls, 2);
    ASSERT_EQ(cap.clip_mode_calls, 2);
    ASSERT_FALSE(cap.last_clip_on);

    reset_output(&cap);
    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(cap.out, "\x1b[?5522;2$y");
    cfr_free(vt);
}

/* cfr_reset_input_state clears the mode and tells the host. */
static void test_input_reset_clears_mode(void)
{
    Capture cap = { 0 };
    CfrTerm *vt = make_captured_term(&cap, 4);

    feed(vt, "\x1b[?5522h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.clip_mode_calls, 1);

    cfr_reset_input_state(vt);
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.clip_mode_calls, 2);
    ASSERT_FALSE(cap.last_clip_on);

    /* Already off: no second report. */
    cfr_reset_input_state(vt);
    ASSERT_EQ(cap.clip_mode_calls, 2);
    cfr_free(vt);
}

/* RIS clears the mode and tells the host. */
static void test_ris_clears_mode(void)
{
    Capture cap = { 0 };
    CfrTerm *vt = make_captured_term(&cap, 4);

    feed(vt, "\x1b[?5522h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.clip_mode_calls, 1);

    feed(vt, "\x1b"
             "c");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(cap.clip_mode_calls, 2);
    ASSERT_FALSE(cap.last_clip_on);
    cfr_free(vt);
}

int main(int argc, char **argv)
{
    test_parse_args(argc, argv);

    RUN_TEST(test_not_installed);
    RUN_TEST(test_partial_callbacks_not_installed);
    RUN_TEST(test_mode_toggle);
    RUN_TEST(test_input_reset_clears_mode);
    RUN_TEST(test_ris_clears_mode);

    TEST_SUMMARY();
}
