/* tests/test_cfr_parser.c — coffer parser smoke tests */

#include "coffer_internal.h"
#include "test_helpers.h"
#include <coffer/coffer.h>

#include <stdio.h>
#include <string.h>

static const char *g_title = NULL;
static int g_bell_count = 0;
static char g_output_buf[1024];
static size_t g_output_len = 0;
static int g_moverect_calls = 0;
static CfrRect g_mr_dst;
static CfrRect g_mr_src;

static void on_title(const char *s, void *u)
{
    (void)u;
    g_title = s;
}
static void on_bell(void *u)
{
    (void)u;
    g_bell_count++;
}
static void on_moverect(CfrRect dst, CfrRect src, void *u)
{
    (void)u;
    g_moverect_calls++;
    g_mr_dst = dst;
    g_mr_src = src;
}
static void on_output(const uint8_t *bytes, size_t len, void *u)
{
    (void)u;
    if (g_output_len + len >= sizeof(g_output_buf))
        return;
    memcpy(g_output_buf + g_output_len, bytes, len);
    g_output_len += len;
    g_output_buf[g_output_len] = '\0';
}

static CfrTerm *make_term(int rows, int cols)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = rows;
    cfg.cols = cols;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.set_title = on_title;
    cb.bell = on_bell;
    cb.output = on_output;
    cb.moverect = on_moverect;
    cfr_set_callbacks(vt, &cb, NULL);
    g_output_len = 0;
    g_output_buf[0] = '\0';
    g_moverect_calls = 0;
    return vt;
}

static void feed(CfrTerm *vt, const char *s)
{
    cfr_input_write(vt, (const uint8_t *)s, strlen(s));
}

/* Serialize the observable state a string test cares about: the title,
 * emitted replies, bell count and the first rows of cells. */
static void snap_str(char *out, size_t cap, size_t *off, const char *s)
{
    size_t n = strlen(s);
    if (n + 1 > cap - *off)
        n = cap - *off - 1;
    memcpy(out + *off, s, n);
    *off += n;
    out[*off] = '\0';
}

static void snap_num(char *out, size_t cap, size_t *off, const char *fmt, int v)
{
    char tmp[32];
    snprintf(tmp, sizeof(tmp), fmt, v);
    snap_str(out, cap, off, tmp);
}

static void snapshot_term(CfrTerm *vt, char *out, size_t cap)
{
    size_t off = 0;
    out[0] = '\0';
    snap_str(out, cap, &off, "title=");
    snap_str(out, cap, &off, g_title ? g_title : "(null)");
    snap_str(out, cap, &off, "\nout=");
    snap_str(out, cap, &off, g_output_buf);
    snap_num(out, cap, &off, "\nbell=%d\n", g_bell_count);
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 40; c++) {
            const CfrCell *cell = cfr_get_cell(vt, r, c);
            snap_num(out, cap, &off, "%x,", cell ? (int)cell->cp : 0);
        }
        snap_str(out, cap, &off, "\n");
    }
}

/* Feed a sequence in one write or split in two at `split`, and snapshot the
 * resulting terminal state. */
static void run_split(const uint8_t *seq, size_t len, size_t split,
                      char *out, size_t cap)
{
    CfrTerm *vt = make_term(4, 40);
    g_title = NULL;
    g_bell_count = 0;
    g_output_len = 0;
    g_output_buf[0] = '\0';
    if (split > len)
        split = len;
    if (split > 0)
        cfr_input_write(vt, seq, split);
    if (split < len)
        cfr_input_write(vt, seq + split, len - split);
    snapshot_term(vt, out, cap);
    cfr_free(vt);
}

/* A split at any byte boundary must decode to the same state as one write. */
static void check_split_everywhere(const uint8_t *seq, size_t len,
                                   char *unsplit_out, size_t cap)
{
    char split[8192];
    run_split(seq, len, len, unsplit_out, cap);
    for (size_t i = 1; i < len; i++) {
        run_split(seq, len, i, split, sizeof(split));
        if (strcmp(unsplit_out, split) != 0) {
            fprintf(stderr, "split at %zu differs from unsplit:\n", i);
            fprintf(stderr, "unsplit: %s\nsplit:   %s\n", unsplit_out, split);
            ASSERT_STR_EQ(split, unsplit_out);
        }
    }
}

static void test_osc_title_split_every_position_bel(void)
{
    static const char seq[] =
        "\x1b]0;hello \xc3\xbc\xe2\x80\x9c world\x07";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "title=hello \xc3\xbc\xe2\x80\x9c world\n"));
}

static void test_osc_title_split_every_position_st(void)
{
    static const char seq[] = "\x1b]2;st-form\x1b\\";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "title=st-form\n"));
}

static void test_osc_title_line_feed_inside(void)
{
    static const char seq[] =
        "\x1b]2;abc\ndef\rghi \xe2\x80\x9c\x07";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "title=abcdefghi \xe2\x80\x9c\n"));
}

static void test_apc_image_split_every_position_bel(void)
{
    static const char seq[] =
        "\x1b_Ga=t,f=32,s=1,v=1,i=7;AAAA/w==\x07";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "i=7;OK"));
}

static void test_apc_image_split_every_position_st(void)
{
    static const char seq[] =
        "\x1b_Ga=t,f=32,s=1,v=1,i=7;AAAA/w==\x1b\\";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "i=7;OK"));
}

static void test_apc_high_bytes_split_every_position(void)
{
    static const char seq[] =
        "\x1b_Ga=q,x=\xc3\xbc\xe2\x80\x9c,i=7\x1b\\";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "i=7;OK"));
}

static void test_apc_line_feed_inside(void)
{
    static const char seq[] = "\x1b_Ga=q,i=1\nZZ\x07";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    /* The line feed aborts the APC string; the rest prints in GROUND. */
    ASSERT_NOT_NULL(strstr(unsplit, "bell=1"));
    ASSERT_NOT_NULL(strstr(unsplit, "5a,5a,"));
}

static void test_apc_after_osc_split_every_position(void)
{
    static const char seq[] =
        "\x1b]2;hello\x07\x1b_Ga=t,f=32,s=1,v=1,i=7;AAAA/w==\x1b\\";
    char unsplit[8192];
    check_split_everywhere((const uint8_t *)seq, sizeof(seq) - 1,
                           unsplit, sizeof(unsplit));
    ASSERT_NOT_NULL(strstr(unsplit, "title=hello\n"));
    ASSERT_NOT_NULL(strstr(unsplit, "i=7;OK"));
}

/* ------------------------------------------------------------------ */

static void test_print_ascii(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "Hello");

    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->cp, (uint32_t)'H');
    ASSERT_EQ(c->width, 1);

    c = cfr_get_cell(vt, 0, 4);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->cp, (uint32_t)'o');

    CfrCursor cur = cfr_get_cursor(vt);
    ASSERT_EQ(cur.row, 0);
    ASSERT_EQ(cur.col, 5);
    cfr_free(vt);
}

static void test_lf_cr(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "ab\r\ncd");

    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(a->cp, (uint32_t)'a');
    const CfrCell *c = cfr_get_cell(vt, 1, 0);
    ASSERT_EQ(c->cp, (uint32_t)'c');
    const CfrCell *d = cfr_get_cell(vt, 1, 1);
    ASSERT_EQ(d->cp, (uint32_t)'d');

    CfrCursor cur = cfr_get_cursor(vt);
    ASSERT_EQ(cur.row, 1);
    ASSERT_EQ(cur.col, 2);
    cfr_free(vt);
}

static void test_csi_cup(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[5;10HX");
    const CfrCell *c = cfr_get_cell(vt, 4, 9);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->cp, (uint32_t)'X');
    cfr_free(vt);
}

static void test_csi_erase_line(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "abcde\x1b[3G\x1b[K");
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(a->cp, (uint32_t)'a');
    const CfrCell *b = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(b->cp, (uint32_t)'b');
    const CfrCell *c = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(c->cp, 0x20u); /* erased — BCE blank (space) */
    const CfrCell *d = cfr_get_cell(vt, 0, 3);
    ASSERT_EQ(d->cp, 0x20u);
    cfr_free(vt);
}

static void test_osc_title_bel(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_title = NULL;
    feed(vt, "\x1b]0;hello world\x07");
    ASSERT_NOT_NULL(g_title);
    ASSERT_STR_EQ(g_title, "hello world");
    cfr_free(vt);
}

static void test_osc_title_st(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_title = NULL;
    feed(vt, "\x1b]2;st-form\x1b\\");
    ASSERT_NOT_NULL(g_title);
    ASSERT_STR_EQ(g_title, "st-form");
    cfr_free(vt);
}

static void test_osc11_bg_query(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_output_len = 0;
    feed(vt, "\x1b]11;?\x1b\\");
    /* Default bg is pitch-black (#000000) */
    ASSERT_STR_EQ(g_output_buf, "\x1b]11;rgb:0000/0000/0000\x1b\\");
    cfr_free(vt);
}

static void test_osc10_fg_query(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_output_len = 0;
    feed(vt, "\x1b]10;?\x1b\\");
    /* Default fg is Dracula #F8F8F2 */
    ASSERT_STR_EQ(g_output_buf, "\x1b]10;rgb:f8f8/f8f8/f2f2\x1b\\");
    cfr_free(vt);
}

static void test_osc11_query_bel(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_output_len = 0;
    feed(vt, "\x1b]11;?\x07");
    ASSERT_STR_EQ(g_output_buf, "\x1b]11;rgb:0000/0000/0000\x1b\\");
    cfr_free(vt);
}

/* Dynamic colors (xterm OSC 10/11/12): set, query, reset. The set form
 * replies nothing — only "?" queries do. */
static void test_osc11_bg_set_and_query(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]11;rgb:ff/00/00\x1b\\");
    ASSERT_EQ(g_output_len, (size_t)0);

    feed(vt, "\x1b]11;?\x1b\\");
    ASSERT_STR_EQ(g_output_buf, "\x1b]11;rgb:ffff/0000/0000\x1b\\");
    cfr_free(vt);
}

/* All the XParseColor RGB forms land on the same value. */
static void test_osc10_spec_forms(void)
{
    static const char *const specs[] = {
        "rgb:f/0/0",
        "rgb:ff/0/0",
        "#f00",
        "#ff0000",
        "#ffff00000000",
    };
    for (size_t i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        CfrTerm *vt = make_term(24, 80);
        char buf[64];
        snprintf(buf, sizeof(buf), "\x1b]10;%s\x1b\\", specs[i]);
        feed(vt, buf);
        g_output_len = 0;
        g_output_buf[0] = '\0';
        feed(vt, "\x1b]10;?\x1b\\");
        ASSERT_STR_EQ(g_output_buf, "\x1b]10;rgb:ffff/0000/0000\x1b\\");
        cfr_free(vt);
    }
}

/* XParseColor scaling: a 1-digit component covers 0..15 and is scaled
 * up — rgb:8 is #88, not #08. */
static void test_osc10_component_scaling(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]10;rgb:8/8/8\x1b\\");
    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b]10;?\x1b\\");
    ASSERT_STR_EQ(g_output_buf, "\x1b]10;rgb:8888/8888/8888\x1b\\");
    cfr_free(vt);
}

/* xterm chaining: each successive parameter advances to the next
 * color in the list, so OSC 10 ; fg ; bg ; cursor sets all three. */
static void test_osc_color_chain(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]10;rgb:11/22/33;rgb:44/55/66;rgb:77/88/99\x1b\\");

    uint32_t rgb = 0;
    bool set = false;
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 10, &rgb, &set));
    ASSERT_EQ(rgb, 0x112233u);
    ASSERT_TRUE(set);
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 11, &rgb, &set));
    ASSERT_EQ(rgb, 0x445566u);
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_EQ(rgb, 0x778899u);
    ASSERT_TRUE(set);
    cfr_free(vt);
}

static void test_osc12_cursor_color(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Unset: *out_set is false (reverse-video default) and the query
     * reports the foreground — xterm's cursorColor default is
     * XtDefaultForeground. */
    uint32_t rgb = 0;
    bool set = true;
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_FALSE(set);
    ASSERT_EQ(rgb, cfr_default_fg_rgb());
    feed(vt, "\x1b]12;?\x1b\\");
    ASSERT_STR_EQ(g_output_buf, "\x1b]12;rgb:f8f8/f8f8/f2f2\x1b\\");

    feed(vt, "\x1b]12;#00ff00\x1b\\");
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_EQ(rgb, 0x00ff00u);
    ASSERT_TRUE(set);

    /* OSC 112 resets to the reverse-video default. */
    feed(vt, "\x1b]112\x1b\\");
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_FALSE(set);
    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b]12;?\x1b\\");
    ASSERT_STR_EQ(g_output_buf, "\x1b]12;rgb:f8f8/f8f8/f2f2\x1b\\");
    cfr_free(vt);
}

/* OSC 110/111/112 reset to the CfrConfig seeds, not to the built-in
 * defaults. */
static void test_osc110_111_reset_to_config(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    cfg.fg_color = (CfrColorValue){ true, 0x123456 };
    cfg.cursor_color = (CfrColorValue){ true, 0xabcdef };
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cfr_set_callbacks(vt, &cb, NULL);

    uint32_t rgb = 0;
    bool set = false;
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 10, &rgb, &set));
    ASSERT_EQ(rgb, 0x123456u);

    feed(vt, "\x1b]10;#ffffff\x1b\\");
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 10, &rgb, NULL));
    ASSERT_EQ(rgb, 0xffffffu);

    feed(vt, "\x1b]110\x1b\\");
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 10, &rgb, NULL));
    ASSERT_EQ(rgb, 0x123456u);

    /* The cursor seed is an explicit color: OSC 112 returns to it. */
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_EQ(rgb, 0xabcdefu);
    ASSERT_TRUE(set);
    feed(vt, "\x1b]12;#000000\x1b\\");
    feed(vt, "\x1b]112\x1b\\");
    ASSERT_TRUE(cfr_get_dynamic_color(vt, 12, &rgb, &set));
    ASSERT_EQ(rgb, 0xabcdefu);
    ASSERT_TRUE(set);
    cfr_free(vt);
}

/* Unparseable specs (X color names, malformed rgb:) are ignored, not
 * fatal, and leave the color alone. */
static void test_osc_color_bad_spec_ignored(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]11;DarkSlateGray\x1b\\");
    feed(vt, "\x1b]11;rgb:zz/00/00\x1b\\");
    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b]11;?\x1b\\");
    ASSERT_STR_EQ(g_output_buf, "\x1b]11;rgb:0000/0000/0000\x1b\\");
    cfr_free(vt);
}

static int g_color_calls;
static int g_color_last_code;
static uint32_t g_color_last_rgb;
static bool g_color_last_set;

static void on_set_color(int code, uint32_t rgb, bool set, void *u)
{
    (void)u;
    g_color_calls++;
    g_color_last_code = code;
    g_color_last_rgb = rgb;
    g_color_last_set = set;
}

/* The host hears about every dynamic color change — once per real
 * change. */
static void test_set_color_callback(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cb.set_color = on_set_color;
    cfr_set_callbacks(vt, &cb, NULL);
    g_color_calls = 0;

    feed(vt, "\x1b]11;rgb:ff/00/00\x1b\\");
    ASSERT_EQ(g_color_calls, 1);
    ASSERT_EQ(g_color_last_code, 11);
    ASSERT_EQ(g_color_last_rgb, 0xff0000u);
    ASSERT_TRUE(g_color_last_set);

    /* Same value again: no change, no callback. */
    feed(vt, "\x1b]11;rgb:ff/00/00\x1b\\");
    ASSERT_EQ(g_color_calls, 1);

    /* Reset reports the seed with `set` per the seed. */
    feed(vt, "\x1b]111\x1b\\");
    ASSERT_EQ(g_color_calls, 2);
    ASSERT_EQ(g_color_last_rgb, cfr_default_bg_rgb());
    ASSERT_FALSE(g_color_last_set);
    cfr_free(vt);
}

static void test_osc8_marks_cell(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://example.com\x07X");
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->cp, (uint32_t)'X');
    ASSERT_NEQ(c->hyperlink_id, 0);
    cfr_free(vt);
}

static void test_osc8_empty_uri_unlinks(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* Hex escapes greedily consume hex digits — break with adjacent
     * string literals so \x07 stays a single byte. An id on the closing
     * sequence must not keep the link open. */
    feed(vt, "\x1b]8;;http://example.com\x07"
             "A\x1b]8;id=foo;\x07"
             "B");
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    const CfrCell *b = cfr_get_cell(vt, 0, 1);
    ASSERT_NOT_NULL(a);
    ASSERT_NOT_NULL(b);
    ASSERT_NEQ(a->hyperlink_id, 0);
    ASSERT_EQ(b->hyperlink_id, 0u);
    cfr_free(vt);
}

static void test_osc8_uri_roundtrip(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://example.com\x07X");
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_NOT_NULL(c);
    ASSERT_NEQ(c->hyperlink_id, 0);
    uint8_t uri[64];
    size_t n = cfr_cell_get_hyperlink(vt, 0, 0, uri, sizeof(uri));
    ASSERT_EQ(n, (size_t)18);
    uri[n] = '\0';
    ASSERT_STR_EQ((const char *)uri, "http://example.com");
    cfr_free(vt);
}

static void test_osc8_dedup(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* Link, print A, unlink, link to same URL, print B. Both cells
     * should share the same interned id (dedup gives renderers free
     * run-continuity). */
    feed(vt, "\x1b]8;;http://a\x07"
             "A\x1b]8;;\x07"
             "\x1b]8;;http://a\x07"
             "B");
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    const CfrCell *b = cfr_get_cell(vt, 0, 1);
    ASSERT_NOT_NULL(a);
    ASSERT_NOT_NULL(b);
    ASSERT_NEQ(a->hyperlink_id, 0);
    ASSERT_EQ(a->hyperlink_id, b->hyperlink_id);
    cfr_free(vt);
}

static void test_osc8_id_cap(void)
{
    /* Spot-check the overflow-safe behaviour: feed a few hundred
     * distinct URIs and confirm intern keeps returning monotonic ids
     * with no crash. (Exhausting all 65k ids would balloon the test
     * runtime — the unit test exists to lock the no-crash contract;
     * the cap-enforcement code lives in hyperlink.c.) */
    CfrTerm *vt = make_term(24, 80);
    char osc[64];
    for (int i = 0; i < 256; ++i) {
        int n = snprintf(osc, sizeof(osc),
                         "\x1b]8;;http://h%d\x07X", i);
        cfr_input_write(vt, (const uint8_t *)osc, (size_t)n);
    }
    /* The most recent cell should still resolve to a valid URI. */
    CfrCursor cur = cfr_get_cursor(vt);
    /* At col 0 of cur.row-1 worst case (we may have wrapped). Walk back
     * one column on the same row. */
    int col = cur.col - 1;
    int row = cur.row;
    if (col < 0) {
        col = 79;
        row -= 1;
    }
    const CfrCell *c = cfr_get_cell(vt, row, col);
    ASSERT_NOT_NULL(c);
    ASSERT_NEQ(c->hyperlink_id, 0);
    cfr_free(vt);
}

static void test_osc8_id_param_uri_extraction(void)
{
    /* The OSC 8 `id=` parameter must not disturb URI extraction: the URI
     * is still the bytes after the FIRST ';'. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;id=foo;http://x\x07Y");
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_NOT_NULL(c);
    ASSERT_NEQ(c->hyperlink_id, 0);
    uint8_t uri[64];
    size_t n = cfr_cell_get_hyperlink(vt, 0, 0, uri, sizeof(uri));
    ASSERT_EQ(n, (size_t)8);
    uri[n] = '\0';
    ASSERT_STR_EQ((const char *)uri, "http://x");
    cfr_free(vt);
}

static void test_osc8_id_identity(void)
{
    /* The id is part of link identity, but per the spec it only connects
     * cells whose URIs also match. Same URI + different id and same id +
     * different URI are both distinct links; an explicit id is also
     * distinct from the same URI with no id. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;id=one;http://a\x07"
             "A\x1b]8;;\x07"
             "\x1b]8;id=one;http://a\x07"
             "B\x1b]8;;\x07"
             "\x1b]8;id=two;http://a\x07"
             "C\x1b]8;;\x07"
             "\x1b]8;id=one;http://b\x07"
             "D\x1b]8;;\x07"
             "\x1b]8;;http://a\x07"
             "E\x1b]8;;\x07"
             "\x1b]8;;http://b\x07"
             "F");
    uint64_t ka = cfr_cell_hyperlink_key(vt, 0, 0);
    uint64_t kb = cfr_cell_hyperlink_key(vt, 0, 1);
    uint64_t kc = cfr_cell_hyperlink_key(vt, 0, 2);
    uint64_t kd = cfr_cell_hyperlink_key(vt, 0, 3);
    uint64_t ke = cfr_cell_hyperlink_key(vt, 0, 4);
    uint64_t kf = cfr_cell_hyperlink_key(vt, 0, 5);
    ASSERT_TRUE(ka != 0);
    ASSERT_TRUE(ka == kb); /* same URI + id → one link */
    ASSERT_TRUE(ka != kc); /* same URI, different id → distinct */
    ASSERT_TRUE(ka != kd); /* same id, different URI → distinct */
    ASSERT_TRUE(ke != ka); /* no id vs explicit id → distinct */
    ASSERT_TRUE(kf != kd); /* no id vs explicit id, URI b */
    ASSERT_TRUE(ke != kf);
    /* Distinct identities must be distinct page entries, not just keys. */
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    const CfrCell *c = cfr_get_cell(vt, 0, 2);
    ASSERT_NOT_NULL(a);
    ASSERT_NOT_NULL(c);
    ASSERT_NEQ(a->hyperlink_id, c->hyperlink_id);
    cfr_free(vt);

    /* Identity is deterministic across terminals. */
    CfrTerm *other = make_term(5, 20);
    feed(other, "\x1b]8;id=one;http://a\x07X");
    ASSERT_EQ(cfr_cell_hyperlink_key(other, 0, 0), ka);
    cfr_free(other);
}

static void test_osc8_id_param_rules(void)
{
    /* Params are ':'-separated tokens; the first whole `id=` token with a
     * nonempty value wins (kitty's parse_osc_8). Unknown keys, `xid=`,
     * and later ids must not affect identity; an id value may contain
     * '='. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;foo=bar:id=one:z=9;http://a\x07"
             "A\x1b]8;;\x07"
             "\x1b]8;id=one;http://a\x07"
             "B\x1b]8;;\x07"
             "\x1b]8;id=two:id=one;http://a\x07"
             "C\x1b]8;;\x07"
             "\x1b]8;id=two;http://a\x07"
             "D\x1b]8;;\x07"
             "\x1b]8;xid=one;http://a\x07"
             "E\x1b]8;;\x07"
             "\x1b]8;id=a=b;http://a\x07"
             "F\x1b]8;;\x07"
             "\x1b]8;id=a=b;http://a\x07"
             "G\x1b]8;;\x07"
             "\x1b]8;;http://a\x07"
             "H");
    uint64_t ka = cfr_cell_hyperlink_key(vt, 0, 0);
    uint64_t kc = cfr_cell_hyperlink_key(vt, 0, 2);
    uint64_t kf = cfr_cell_hyperlink_key(vt, 0, 5);
    ASSERT_TRUE(ka != 0);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 1), ka);
    ASSERT_TRUE(ka != kc);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 3), kc);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 4),
              cfr_cell_hyperlink_key(vt, 0, 7)); /* xid= ignored → no id */
    ASSERT_TRUE(kf != ka);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 6), kf);
    cfr_free(vt);
}

static void test_osc8_id_empty_is_no_id(void)
{
    /* Per the spec an empty id and no id are interchangeable. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://a\x07"
             "A\x1b]8;;\x07"
             "\x1b]8;id=;http://a\x07"
             "B\x1b]8;;\x07"
             "\x1b]8;id=:;http://a\x07"
             "C\x1b]8;;\x07"
             "\x1b]8;:;http://a\x07"
             "D");
    uint64_t ka = cfr_cell_hyperlink_key(vt, 0, 0);
    ASSERT_TRUE(ka != 0);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 1), ka);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 2), ka);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 3), ka);
    cfr_free(vt);
}

static void test_osc8_id_truncated(void)
{
    /* kitty caps the id at CFR_OSC8_ID_MAX bytes for identity, so
     * ids that differ only past the cap are the same link. */
    enum
    {
        N = CFR_OSC8_ID_MAX + 8
    };
    char id1[N + 1], id2[N + 1];
    char seq[2 * N + 64];
    memset(id1, 'a', (size_t)N);
    id1[N] = '\0';
    memcpy(id2, id1, (size_t)N + 1);
    id2[N - 1] = 'b';

    int n = snprintf(seq, sizeof(seq),
                     "\x1b]8;id=%s;http://x\x07"
                     "1\x1b]8;;\x07"
                     "\x1b]8;id=%s;http://x\x07"
                     "2",
                     id1, id2);
    ASSERT_TRUE(n > 0 && (size_t)n < sizeof(seq));
    CfrTerm *vt = make_term(24, 80);
    feed(vt, seq);
    ASSERT_TRUE(cfr_cell_hyperlink_key(vt, 0, 0) != 0);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 0),
              cfr_cell_hyperlink_key(vt, 0, 1));
    cfr_free(vt);
}

static void test_osc8_id_no_uri_alias(void)
{
    /* Identity is `[id]:URI`, so the id field is always a real field.
     * Hashing the bare URI when there is no id would make a no-id link
     * whose URI is `<id>:<uri>` alias the id-bearing link (`id`, `<uri>`)
     * — and URIs routinely contain ':'. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;id=http;x\x07"
             "A\x1b]8;;\x07"
             "\x1b]8;;http:x\x07"
             "B");
    uint64_t ka = cfr_cell_hyperlink_key(vt, 0, 0);
    uint64_t kb = cfr_cell_hyperlink_key(vt, 0, 1);
    ASSERT_TRUE(ka != 0);
    ASSERT_TRUE(kb != 0);
    ASSERT_TRUE(ka != kb);
    cfr_free(vt);
}

static void test_osc8_malformed_ignored(void)
{
    /* A body with no params/URI separator is malformed; kitty ignores it
     * rather than closing the active link. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://a\x07"
             "A\x1b]8\x07"
             "B");
    uint64_t ka = cfr_cell_hyperlink_key(vt, 0, 0);
    ASSERT_TRUE(ka != 0);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 1), ka);
    cfr_free(vt);
}

static void test_osc8_id_survives_scrollback(void)
{
    /* Scrolling a linked row into scrollback re-interns it into another
     * page; the id-bearing identity must survive the transfer. */
    CfrTerm *vt = make_term(3, 80);
    feed(vt, "\x1b]8;id=one;http://a\x07"
             "Link\x1b]8;;\x07\n\n\n\n");
    int sb = cfr_get_scrollback_lines(vt);
    ASSERT_NEQ(sb, 0);
    int l_row = 0;
    for (int i = 0; i < sb && l_row == 0; ++i) {
        const CfrCell *cell = cfr_get_cell(vt, -(i + 1), 0);
        if (cell && cell->cp == (uint32_t)'L')
            l_row = -(i + 1);
    }
    ASSERT_NEQ(l_row, 0);
    uint64_t ksb = cfr_cell_hyperlink_key(vt, l_row, 0);
    ASSERT_TRUE(ksb != 0);

    CfrCursor before = cfr_get_cursor(vt);
    feed(vt, "\x1b]8;id=one;http://a\x07N");
    ASSERT_TRUE(cfr_cell_hyperlink_key(vt, before.row, before.col) == ksb);
    cfr_free(vt);
}

static void test_osc8_cjk_continuation(void)
{
    /* The width-0 continuation cell of a CJK ideograph must carry the
     * same hyperlink id as the leading width-2 cell, so a renderer
     * doesn't need peek-ahead logic to underline a wide glyph. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://example.com\x07\xe4\xbd\xa0"); /* 你 */
    const CfrCell *lead = cfr_get_cell(vt, 0, 0);
    const CfrCell *cont = cfr_get_cell(vt, 0, 1);
    ASSERT_NOT_NULL(lead);
    ASSERT_NOT_NULL(cont);
    ASSERT_EQ(lead->width, (uint8_t)2);
    ASSERT_EQ(cont->width, (uint8_t)0);
    ASSERT_NEQ(lead->hyperlink_id, 0);
    ASSERT_EQ(lead->hyperlink_id, cont->hyperlink_id);
    cfr_free(vt);
}

static void test_osc8_scrollback_reintern(void)
{
    /* Linked text scrolled into scrollback must keep its URI accessible
     * through the new owning page's intern table. */
    CfrTerm *vt = make_term(3, 80);
    feed(vt, "\x1b]8;;http://example.com\x07Link\x1b]8;;\x07\n\n\n\n");
    /* Verify at least one row is in scrollback. */
    int sb = cfr_get_scrollback_lines(vt);
    ASSERT_NEQ(sb, 0);
    /* Find the row with 'L' in scrollback (the first scrolled-out row). */
    int l_row = 0;
    for (int i = 0; i < sb && l_row == 0; ++i) {
        const CfrCell *cell = cfr_get_cell(vt, -(i + 1), 0);
        if (cell && cell->cp == (uint32_t)'L')
            l_row = -(i + 1);
    }
    ASSERT_NEQ(l_row, 0);
    ASSERT_NEQ(cfr_get_cell(vt, l_row, 0)->hyperlink_id, 0);
    uint8_t uri[64];
    size_t n = cfr_cell_get_hyperlink(vt, l_row, 0, uri, sizeof(uri));
    ASSERT_EQ(n, (size_t)18);
    uri[n] = '\0';
    ASSERT_STR_EQ((const char *)uri, "http://example.com");
    cfr_free(vt);
}

static void test_osc8_st_terminator(void)
{
    /* Spec says ST (ESC \) is the standard terminator and is preferred
     * over BEL. Verify both are accepted. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://example.com\x1b\\X");
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_NOT_NULL(c);
    ASSERT_NEQ(c->hyperlink_id, 0);
    uint8_t uri[64];
    size_t n = cfr_cell_get_hyperlink(vt, 0, 0, uri, sizeof(uri));
    ASSERT_EQ(n, (size_t)18);
    cfr_free(vt);
}

static void test_osc8_distinct_uris(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://a\x07"
             "A\x1b]8;;http://b\x07"
             "B");
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    const CfrCell *b = cfr_get_cell(vt, 0, 1);
    ASSERT_NEQ(a->hyperlink_id, 0);
    ASSERT_NEQ(b->hyperlink_id, 0);
    ASSERT_NEQ(a->hyperlink_id, b->hyperlink_id);
    cfr_free(vt);
}

/* The key is the cross-cell link identity: 0 without a link or a cell,
 * equal for equal URIs, different for different ones, and the same on a
 * wide glyph's continuation cell. */
static void test_osc8_hyperlink_key(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "N\x1b]8;;http://a\x07"
             "A\x1b]8;;\x07"
             "\x1b]8;;http://a\x07"
             "B\x1b]8;;http://b\x07"
             "C\x1b]8;;\x07"
             "\xe4\xbd\xa0"); /* unlinked 你 */
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 0), 0u);
    uint64_t ka = cfr_cell_hyperlink_key(vt, 0, 1);
    uint64_t kb = cfr_cell_hyperlink_key(vt, 0, 2);
    uint64_t kc = cfr_cell_hyperlink_key(vt, 0, 3);
    ASSERT_TRUE(ka != 0);
    ASSERT_TRUE(kc != 0);
    ASSERT_TRUE(ka == kb);
    ASSERT_TRUE(ka != kc);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 4), 0u); /* wide, unlinked */
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 70), 0u);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 80), 0u); /* off the row */
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 99, 0), 0u); /* off the grid */
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, -1, 0), 0u); /* no scrollback */
    cfr_free(vt);

    vt = make_term(24, 80);
    feed(vt, "\x1b]8;;http://example.com\x07\xe4\xbd\xa0");
    uint64_t kl = cfr_cell_hyperlink_key(vt, 0, 0);
    ASSERT_TRUE(kl != 0);
    ASSERT_TRUE(kl == cfr_cell_hyperlink_key(vt, 0, 1)); /* continuation */
    cfr_free(vt);

    /* Two terminals: without an id, the key depends on the URI alone. */
    CfrTerm *other = make_term(5, 20);
    feed(other, "\x1b]8;;http://zzz\x07z\x1b]8;;http://example.com\x07y");
    ASSERT_TRUE(cfr_cell_hyperlink_key(other, 0, 1) == kl);
    ASSERT_TRUE(cfr_cell_hyperlink_key(other, 0, 0) != kl);
    cfr_free(other);
}

/* An open link must survive the active page changing under it. The pen's
 * link is only an id into the page it was interned on, so a resize (new
 * grid) or an altscreen switch (other grid) must not leave it dangling:
 * the next print still carries the URI that was opened. The first link is
 * printed so the page's table has a different entry at the id the open
 * link would otherwise reuse. */
static void expect_cell_uri(CfrTerm *vt, int row, int col, const char *want)
{
    uint8_t uri[64];
    size_t n = cfr_cell_get_hyperlink(vt, row, col, uri, sizeof(uri) - 1);
    uri[n] = '\0';
    ASSERT_STR_EQ((const char *)uri, want);
}

static void test_osc8_open_link_survives_resize(void)
{
    CfrTerm *vt = make_term(6, 20);
    feed(vt, "\x1b]8;;http://first\x07"
             "F\x1b]8;;http://second\x07");
    cfr_resize(vt, 6, 10);
    feed(vt, "S");
    expect_cell_uri(vt, 0, 1, "http://second");
    cfr_free(vt);
}

static void test_osc8_open_link_survives_altscreen(void)
{
    CfrTerm *vt = make_term(6, 20);
    feed(vt, "\x1b]8;;http://first\x07"
             "F\x1b]8;;http://second\x07");
    feed(vt, "\x1b[?1049hZ"); /* the alt page has its own table */
    expect_cell_uri(vt, 0, 0, "http://second");
    feed(vt, "\x1b[?1049l");
    feed(vt, "M"); /* and back on the main page */
    expect_cell_uri(vt, 0, 1, "http://second");
    cfr_free(vt);
}

static void test_osc8_saved_cursor_link_survives_resize(void)
{
    CfrTerm *vt = make_term(6, 20);
    feed(vt, "\x1b]8;;http://first\x07"
             "F\x1b]8;;http://second\x07\x1b"
             "7\x1b]8;;\x07");
    cfr_resize(vt, 6, 10);
    feed(vt, "\x1b"
             "8S"); /* DECRC brings the second link back */
    expect_cell_uri(vt, 0, 1, "http://second");
    cfr_free(vt);
}

/* RIS drops the open link and both saved registers (ASan would flag a
 * leaked reference), and a print after it carries no link. */
static void test_osc8_reset_drops_open_link(void)
{
    CfrTerm *vt = make_term(6, 20);
    feed(vt, "\x1b]8;;http://a\x07\x1b"
             "7\x1b[?1049h\x1b]8;;http://b\x07\x1b"
             "7");
    cfr_reset(vt);
    feed(vt, "X\x1b"
             "8Y");
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 0), 0u);
    ASSERT_EQ(cfr_cell_hyperlink_key(vt, 0, 1), 0u);
    cfr_free(vt);
}

static void test_utf8_basic(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* "héllo" — é is U+00E9 → 0xc3 0xa9 */
    feed(vt, "h\xc3\xa9llo");
    const CfrCell *c = cfr_get_cell(vt, 0, 1);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->cp, 0x00E9u);
    /* The 'l' that follows should be at col 2, not 3 — UTF-8 multi-byte
     * collapses to one cell. */
    c = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(c->cp, (uint32_t)'l');
    cfr_free(vt);
}

static void test_utf8_replacement(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* Bare 0x80 is invalid UTF-8 → should produce U+FFFD. */
    feed(vt, "\x80x");
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(c->cp, 0xFFFDu);
    c = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(c->cp, (uint32_t)'x');
    cfr_free(vt);
}

static void test_utf8_aborted_by_ascii(void)
{
    CfrTerm *vt = make_term(24, 80);
    static const uint8_t bytes[] = { 0xE1, 0x80, 'A' };
    cfr_input_write(vt, bytes, sizeof(bytes));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'A');
    cfr_free(vt);
}

static void test_utf8_aborted_by_controls(void)
{
    CfrTerm *vt = make_term(4, 80);
    /* CR/LF inside a partial aborts it; the trailing byte is a new error. */
    static const uint8_t crlf[] = { 0xE1, 0x80, '\r', '\n', 0x80 };
    cfr_input_write(vt, crlf, sizeof(crlf));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, 0xFFFDu);
    cfr_free(vt);

    /* TAB ends the prefix before moving the cursor; no sequence stitches. */
    vt = make_term(2, 20);
    static const uint8_t tab[] = { 0xE1, 0x80, '\t', 0x80 };
    cfr_input_write(vt, tab, sizeof(tab));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 8)->cp, 0xFFFDu);
    cfr_free(vt);

    /* BEL fires after the replacement; DEL is ignored, CAN cancels. */
    vt = make_term(2, 20);
    g_bell_count = 0;
    static const uint8_t bel[] = { 0xE1, 0x80, 0x07, 'A' };
    cfr_input_write(vt, bel, sizeof(bel));
    ASSERT_EQ(g_bell_count, 1);
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'A');
    cfr_free(vt);

    vt = make_term(2, 20);
    static const uint8_t del[] = { 0xE1, 0x80, 0x7F, 'A' };
    cfr_input_write(vt, del, sizeof(del));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'A');
    cfr_free(vt);

    vt = make_term(2, 20);
    static const uint8_t can[] = { 0xE1, 0x80, 0x18, 'A' };
    cfr_input_write(vt, can, sizeof(can));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'A');
    cfr_free(vt);
}

static void test_utf8_aborted_by_escape(void)
{
    CfrTerm *vt = make_term(2, 20);
    static const uint8_t bytes[] = { 0xE1, 0x80, 0x1B, '[', '1', 'm', 'X' };
    cfr_input_write(vt, bytes, sizeof(bytes));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'X');
    const CfrStyle *s = cfr_cell_style(vt, 0, 1);
    ASSERT_NOT_NULL(s);
    ASSERT_TRUE((s->attrs & CFR_ATTR_BOLD) != 0);
    cfr_free(vt);
}

static void test_utf8_invalid_continuation_restarts(void)
{
    CfrTerm *vt = make_term(4, 80);
    /* The second E1 starts afresh: U+FFFD then U+1000. */
    static const uint8_t reprocess[] = { 0xE1, 0xE1, 0x80, 0x80 };
    cfr_input_write(vt, reprocess, sizeof(reprocess));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, 0x1000u);
    cfr_free(vt);

    /* A new lead after a broken prefix is decoded, not swallowed. */
    vt = make_term(4, 80);
    static const uint8_t newlead[] = { 0xE1, 0x80, 0xC3, 0xA9 };
    cfr_input_write(vt, newlead, sizeof(newlead));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, 0x00E9u);
    cfr_free(vt);

    /* E0 80 80: E0 is its own maximal subpart; each 80 follows. */
    vt = make_term(4, 80);
    static const uint8_t context[] = { 0xE0, 0x80, 0x80, 'A' };
    cfr_input_write(vt, context, sizeof(context));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, (uint32_t)'A');
    cfr_free(vt);

    /* C0 is never a valid lead: the C0 and the stray continuation both
     * become replacements. */
    vt = make_term(4, 80);
    static const uint8_t overlong[] = { 0xC0, 0x80, 'A' };
    cfr_input_write(vt, overlong, sizeof(overlong));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, (uint32_t)'A');
    cfr_free(vt);
}

static void test_utf8_split_across_writes(void)
{
    CfrTerm *vt = make_term(4, 80);
    static const uint8_t prefix[] = { 0xE1, 0x80 };
    static const uint8_t rest[] = { 0x80, 'A' };
    cfr_input_write(vt, prefix, sizeof(prefix));
    cfr_input_write(vt, rest, sizeof(rest));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0x1000u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'A');
    cfr_free(vt);

    vt = make_term(4, 80);
    static const uint8_t letter[] = { 'A' };
    cfr_input_write(vt, prefix, sizeof(prefix));
    cfr_input_write(vt, letter, sizeof(letter));
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0xFFFDu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'A');
    cfr_free(vt);
}

static void test_csi_sgr_reset(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[1mX\x1b[0mY");
    /* Both cells should exist; once SGR is fully wired we'll assert
     * pen attrs. For now: cells render, parser doesn't crash. */
    ASSERT_NOT_NULL(cfr_get_cell(vt, 0, 0));
    ASSERT_NOT_NULL(cfr_get_cell(vt, 0, 1));
    cfr_free(vt);
}

static void test_bel(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_bell_count = 0;
    feed(vt, "\x07\x07X");
    ASSERT_EQ(g_bell_count, 2);
    const CfrCell *c = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(c->cp, (uint32_t)'X');
    cfr_free(vt);
}

static void test_style_intern_dedup(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* Two identical bold runs should share a style id. Then a non-bold
     * "Y" picks up the default. */
    feed(vt, "\x1b[1mA\x1b[0mB\x1b[1mC");

    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    const CfrCell *b = cfr_get_cell(vt, 0, 1);
    const CfrCell *c = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(a->cp, (uint32_t)'A');
    ASSERT_EQ(b->cp, (uint32_t)'B');
    ASSERT_EQ(c->cp, (uint32_t)'C');

    /* A and C share a style id (both bold). */
    ASSERT_EQ(a->style_id, c->style_id);
    /* A and B differ (bold vs default). */
    ASSERT_NEQ(a->style_id, b->style_id);
    /* B is the default style → id 0. */
    ASSERT_EQ(b->style_id, 0u);

    const CfrStyle *as = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(as);
    ASSERT_TRUE((as->attrs & CFR_ATTR_BOLD) != 0);
    cfr_free(vt);
}

/* Many similar truecolor styles must keep distinct ids, and lookups after
 * the entries and index arrays have grown must find the existing ids
 * instead of inserting duplicates. */
static void test_style_intern_many_similar_colors(void)
{
    enum
    {
        COLS = 80,
        STYLES = 300
    };
    CfrTerm *vt = make_term(24, 80);
    uint32_t ids[STYLES];
    uint32_t rgb[STYLES];
    uint8_t seen[STYLES + 1] = { 0 };

    for (int i = 0; i < STYLES; i++) {
        unsigned r = 1u + (unsigned)(i & 7);
        unsigned g = 1u + (unsigned)((i >> 3) & 7);
        unsigned b = 1u + (unsigned)((i >> 6) & 7);
        char seq[64];
        snprintf(seq, sizeof(seq), "\x1b[38;2;%u;%u;%umAB", r, g, b);
        feed(vt, seq);

        int row = (i * 2) / COLS;
        int col = (i * 2) % COLS;
        const CfrCell *c0 = cfr_get_cell(vt, row, col);
        const CfrCell *c1 = cfr_get_cell(vt, row, col + 1);
        ASSERT_NOT_NULL(c0);
        ASSERT_NOT_NULL(c1);
        ids[i] = c0->style_id;
        rgb[i] = (r << 16) | (g << 8) | b;
        ASSERT_NEQ(ids[i], 0u);
        ASSERT_EQ(c1->style_id, ids[i]);
        ASSERT_TRUE(ids[i] <= STYLES);
        ASSERT_FALSE(seen[ids[i]]);
        seen[ids[i]] = 1;

        const CfrStyle *s = cfr_cell_style(vt, row, col);
        ASSERT_NOT_NULL(s);
        ASSERT_EQ(s->fg.kind, CFR_COLOR_KIND_RGB);
        ASSERT_EQ(s->fg.rgb, rgb[i]);
    }
    ASSERT_EQ(vt->grid->styles.count, (uint32_t)(STYLES + 1));

    /* Every style in the grown table still resolves to its own colors. */
    for (int i = 0; i < STYLES; i++) {
        int row = (i * 2) / COLS;
        int col = (i * 2) % COLS;
        const CfrStyle *s = cfr_cell_style(vt, row, col);
        ASSERT_NOT_NULL(s);
        ASSERT_EQ(s->fg.rgb, rgb[i]);
    }

    /* Re-interning a style after its last-id slot moved finds the original
     * id; the last style is a last-id hit, the second-to-last a hash lookup
     * after that cache miss. */
    uint32_t count = vt->grid->styles.count;
    char seq[64];
    snprintf(seq, sizeof(seq), "\x1b[38;2;1;1;1mA");
    feed(vt, seq);
    const CfrCell *c = cfr_get_cell(vt, (unsigned)(STYLES * 2) / COLS,
                                    (unsigned)(STYLES * 2) % COLS);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->style_id, ids[0]);
    ASSERT_EQ(vt->grid->styles.count, count);

    unsigned lr = 1u + (unsigned)((STYLES - 1) & 7);
    unsigned lg = 1u + (unsigned)(((STYLES - 1) >> 3) & 7);
    unsigned lb = 1u + (unsigned)(((STYLES - 1) >> 6) & 7);
    snprintf(seq, sizeof(seq), "\x1b[38;2;%u;%u;%umA", lr, lg, lb);
    feed(vt, seq);
    c = cfr_get_cell(vt, (unsigned)(STYLES * 2 + 1) / COLS,
                     (unsigned)(STYLES * 2 + 1) % COLS);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->style_id, ids[STYLES - 1]);
    ASSERT_EQ(vt->grid->styles.count, count);

    int prev = STYLES - 2;
    unsigned pr = 1u + (unsigned)(prev & 7);
    unsigned pg = 1u + (unsigned)((prev >> 3) & 7);
    unsigned pb = 1u + (unsigned)((prev >> 6) & 7);
    snprintf(seq, sizeof(seq), "\x1b[38;2;%u;%u;%umA", pr, pg, pb);
    feed(vt, seq);
    c = cfr_get_cell(vt, (unsigned)(STYLES * 2 + 2) / COLS,
                     (unsigned)(STYLES * 2 + 2) % COLS);
    ASSERT_NOT_NULL(c);
    ASSERT_EQ(c->style_id, ids[prev]);
    ASSERT_EQ(vt->grid->styles.count, count);

    cfr_free(vt);
}

static void test_grapheme_arena_dedup(void)
{
    /* Direct-call the arena rather than going through the parser —
     * proper grapheme assembly arrives once UAX #29 tables ship. */
    CfrTerm *vt = make_term(24, 80);
    /* Force grid creation by writing one char, then poke the arena
     * directly via the internal header. */
    feed(vt, "x");
    CfrPage *page = vt->grid;
    ASSERT_NOT_NULL(page);

    uint32_t flag[] = { 0x1F1E9, 0x1F1F0 }; /* DK flag */
    uint32_t id1 = 0, id2 = 0;
    ASSERT_TRUE(cfr_grapheme_intern(vt, page, flag, 2, &id1));
    ASSERT_TRUE(cfr_grapheme_intern(vt, page, flag, 2, &id2));
    ASSERT_NEQ(id1, 0u);
    ASSERT_EQ(id1, id2);

    uint32_t fam[] = { 0x1F468, 0x200D, 0x1F469, 0x200D, 0x1F467, 0x200D, 0x1F466 };
    uint32_t id3 = 0;
    ASSERT_TRUE(cfr_grapheme_intern(vt, page, fam, 7, &id3));
    ASSERT_NEQ(id3, 0u);
    ASSERT_NEQ(id1, id3);

    uint32_t out[8] = { 0 };
    size_t n = cfr_grapheme_read(page, id3, out, 8);
    ASSERT_EQ(n, 7u);
    ASSERT_EQ(out[0], 0x1F468u);
    ASSERT_EQ(out[2], 0x1F469u);
    ASSERT_EQ(out[6], 0x1F466u);

    cfr_free(vt);
}

static void test_width_cjk(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* "あ" (U+3042) is UAX #11 Wide → width 2 */
    feed(vt, "\xE3\x81\x82"
             "x");
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(a->cp, 0x3042u);
    ASSERT_EQ(a->width, 2);
    /* Continuation cell at col 1 has width 0. */
    const CfrCell *cont = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(cont->width, 0);
    /* The 'x' lands at col 2, not col 1. */
    const CfrCell *x = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(x->cp, (uint32_t)'x');
    cfr_free(vt);
}

static void test_width_emoji(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* "🎉" U+1F389 — emoji presentation, width 2. */
    feed(vt, "\xF0\x9F\x8E\x89"
             "y");
    const CfrCell *e = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(e->cp, 0x1F389u);
    ASSERT_EQ(e->width, 2);
    const CfrCell *y = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(y->cp, (uint32_t)'y');
    cfr_free(vt);
}

static void test_vs16_widens_ambiguous(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* Warning sign: U+26A0 alone is width 1 (Ambiguous, default narrow);
     * U+26A0 + U+FE0F (VS16) becomes width 2 — this is the bug
     * libvterm cannot solve without our shift hack. */
    feed(vt, "\xE2\x9A\xA0"
             "x");
    const CfrCell *plain = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(plain->cp, 0x26A0u);
    ASSERT_EQ(plain->width, 1);
    const CfrCell *next = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(next->cp, (uint32_t)'x');

    /* Reset and try with VS16. */
    cfr_free(vt);
    vt = make_term(24, 80);
    feed(vt, "\xE2\x9A\xA0\xEF\xB8\x8F"
             "x"); /* ⚠ + VS16 + x */
    const CfrCell *vs = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(vs->cp, 0x26A0u);
    ASSERT_EQ(vs->width, 2);         /* widened */
    ASSERT_NEQ(vs->grapheme_id, 0u); /* multi-cp cluster */
    const CfrCell *cont = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(cont->width, 0); /* continuation */
    const CfrCell *xc = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(xc->cp, (uint32_t)'x');
    /* Verify the cluster stored both codepoints. */
    uint32_t cps[8] = { 0 };
    size_t n = cfr_cell_get_grapheme(vt, 0, 0, cps, 8);
    ASSERT_EQ(n, 2u);
    ASSERT_EQ(cps[0], 0x26A0u);
    ASSERT_EQ(cps[1], 0xFE0Fu);
    cfr_free(vt);
}

static void test_ambiguous_wide(void)
{
    /* U+00A1 INVERTED EXCLAMATION MARK is an East Asian Ambiguous codepoint.
     * With ambiguous_wide off (default): width 1.
     * With ambiguous_wide on: width 2 + continuation cell. */
    CfrTerm *vt = make_term(24, 80);
    cfr_set_ambiguous_wide(vt, true);
    feed(vt, "\xC2\xA1"
             "x"); /* ¡ + x */
    const CfrCell *check = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(check->cp, 0x00A1u);
    ASSERT_EQ(check->width, 2);
    const CfrCell *cont = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(cont->width, 0);
    const CfrCell *xc = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(xc->cp, (uint32_t)'x');
    cfr_free(vt);

    /* Default: ambiguous chars are width 1. */
    vt = make_term(24, 80);
    feed(vt, "\xC2\xA1"
             "x");
    const CfrCell *narrow = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(narrow->cp, 0x00A1u);
    ASSERT_EQ(narrow->width, 1);
    const CfrCell *next = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(next->cp, (uint32_t)'x');
    cfr_free(vt);
}

static void test_combining_mark(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* "é" as e + combining acute (U+0301) → one cell, width 1, with
     * cluster of 2 codepoints. */
    feed(vt, "e\xCC\x81"
             "f");
    const CfrCell *eacute = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(eacute->cp, (uint32_t)'e');
    ASSERT_EQ(eacute->width, 1);
    ASSERT_NEQ(eacute->grapheme_id, 0u);
    /* 'f' lands at col 1 (combining marks don't advance the cursor). */
    const CfrCell *f = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(f->cp, (uint32_t)'f');

    uint32_t cps[4] = { 0 };
    size_t n = cfr_cell_get_grapheme(vt, 0, 0, cps, 4);
    ASSERT_EQ(n, 2u);
    ASSERT_EQ(cps[0], (uint32_t)'e');
    ASSERT_EQ(cps[1], 0x0301u);
    cfr_free(vt);
}

static void test_regional_indicator_pair(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* 🇩🇰 = U+1F1E9 + U+1F1F0 — Danish flag, width 2. */
    feed(vt, "\xF0\x9F\x87\xA9\xF0\x9F\x87\xB0"
             "z");
    const CfrCell *flag = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(flag->cp, 0x1F1E9u);
    ASSERT_EQ(flag->width, 2);
    ASSERT_NEQ(flag->grapheme_id, 0u);
    const CfrCell *cont = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(cont->width, 0);
    const CfrCell *z = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(z->cp, (uint32_t)'z');
    cfr_free(vt);
}

static void test_zwj_family(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* 👨‍👩‍👧‍👦 — man + ZWJ + woman + ZWJ + girl + ZWJ + boy. Single
     * grapheme cluster of 7 codepoints, width 2. This is the case
     * libvterm can't represent: chars[6] caps at 6 codepoints. */
    feed(vt, "\xF0\x9F\x91\xA8"
             "\xE2\x80\x8D"
             "\xF0\x9F\x91\xA9"
             "\xE2\x80\x8D"
             "\xF0\x9F\x91\xA7"
             "\xE2\x80\x8D"
             "\xF0\x9F\x91\xA6"
             "Q");
    const CfrCell *fam = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(fam->cp, 0x1F468u);
    ASSERT_EQ(fam->width, 2);
    uint32_t cps[16] = { 0 };
    size_t n = cfr_cell_get_grapheme(vt, 0, 0, cps, 16);
    ASSERT_EQ(n, 7u);
    ASSERT_EQ(cps[0], 0x1F468u);
    ASSERT_EQ(cps[1], 0x200Du);
    ASSERT_EQ(cps[6], 0x1F466u);
    /* 'Q' lands at col 2. */
    const CfrCell *q = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(q->cp, (uint32_t)'Q');
    cfr_free(vt);
}

static void test_zwj_does_not_overmerge(void)
{
    /* Regression: mutt fills blank lines with NBSP+SPACE+ZWJ triples.
     * The old GB11 approximation (prev == ZWJ → no break) caused the
     * NBSP after ZWJ to be absorbed into the cluster, making each
     * triple consume only 1 cell instead of 2. This left old content
     * on the row, producing visible artifacts when switching messages. */
    CfrTerm *vt = make_term(1, 80);
    /* NBSP U+00A0, SPACE U+0020, ZWJ U+200D, repeated 3 times, then 'Q' */
    feed(vt, "\xC2\xA0\x20\xE2\x80\x8D"
             "\xC2\xA0\x20\xE2\x80\x8D"
             "\xC2\xA0\x20\xE2\x80\x8D"
             "Q");
    /* Each triple = 2 cells (NBSP=1, SPACE+ZWJ=1). 3 triples = 6 cells.
     * Q lands at col 6. */
    const CfrCell *c0 = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(c0->cp, 0x00A0u);
    const CfrCell *c1 = cfr_get_cell(vt, 0, 1);
    ASSERT_EQ(c1->cp, 0x20u);
    const CfrCell *c2 = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(c2->cp, 0x00A0u);
    const CfrCell *c3 = cfr_get_cell(vt, 0, 3);
    ASSERT_EQ(c3->cp, 0x20u);
    const CfrCell *c4 = cfr_get_cell(vt, 0, 4);
    ASSERT_EQ(c4->cp, 0x00A0u);
    const CfrCell *c5 = cfr_get_cell(vt, 0, 5);
    ASSERT_EQ(c5->cp, 0x20u);
    const CfrCell *q = cfr_get_cell(vt, 0, 6);
    ASSERT_EQ(q->cp, (uint32_t)'Q');
    cfr_free(vt);
}

static void test_skin_tone(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* 👋🏽 = waving hand + medium skin tone modifier. */
    feed(vt, "\xF0\x9F\x91\x8B"
             "\xF0\x9F\x8F\xBD"
             "k");
    const CfrCell *wave = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(wave->cp, 0x1F44Bu);
    ASSERT_EQ(wave->width, 2);
    uint32_t cps[4] = { 0 };
    size_t n = cfr_cell_get_grapheme(vt, 0, 0, cps, 4);
    ASSERT_EQ(n, 2u);
    ASSERT_EQ(cps[1], 0x1F3FDu);
    const CfrCell *k = cfr_get_cell(vt, 0, 2);
    ASSERT_EQ(k->cp, (uint32_t)'k');
    cfr_free(vt);
}

static void test_scrollback_push_read(void)
{
    CfrTerm *vt = make_term(3, 5);
    /* Fill 3 rows then scroll one more line — the top line should
     * land in scrollback. */
    feed(vt, "AAAAA\r\nBBBBB\r\nCCCCC\r\nDDDDD");
    /* "DDDDD" pushed off "AAAAA" via LF on the third '\n'. */
    int sb = cfr_get_scrollback_lines(vt);
    ASSERT_EQ(sb, 1);

    const CfrCell *first = cfr_get_cell(vt, -1, 0);
    ASSERT_NOT_NULL(first);
    ASSERT_EQ(first->cp, (uint32_t)'A');
    const CfrCell *fifth = cfr_get_cell(vt, -1, 4);
    ASSERT_EQ(fifth->cp, (uint32_t)'A');

    /* Active grid row 0 is now BBBBB, row 1 is CCCCC, row 2 is DDDDD. */
    const CfrCell *row0 = cfr_get_cell(vt, 0, 0);
    const CfrCell *row1 = cfr_get_cell(vt, 1, 0);
    const CfrCell *row2 = cfr_get_cell(vt, 2, 0);
    ASSERT_EQ(row0->cp, (uint32_t)'B');
    ASSERT_EQ(row1->cp, (uint32_t)'C');
    ASSERT_EQ(row2->cp, (uint32_t)'D');
    cfr_free(vt);
}

/* Regression: bash's `reset` (tput reset → RIS, ESC c) must purge
 * scrollback — a reset terminal is a fresh terminal, unlike `clear`
 * which only erases the visible grid. */
static void test_ris_clears_scrollback(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "AAAAA\r\nBBBBB\r\nCCCCC\r\nDDDDD");
    ASSERT_EQ(cfr_get_scrollback_lines(vt), 1);

    feed(vt, "\x1b"
             "c"); /* RIS */

    ASSERT_EQ(cfr_get_scrollback_lines(vt), 0);
    ASSERT_NULL(cfr_get_cell(vt, -1, 0));
    /* Grid is cleared too. */
    const CfrCell *cell = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(cell->cp, 0u);
    cfr_free(vt);
}

/* Regression: CSI 3 J (E3, "Erase Saved Lines" — the E3 cap) must purge
 * scrollback. Modes 0-2 leave scrollback alone; only mode 3 clears it. */
static void test_ed3_clears_scrollback(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "AAAAA\r\nBBBBB\r\nCCCCC\r\nDDDDD");
    ASSERT_EQ(cfr_get_scrollback_lines(vt), 1);

    /* ED 2 clears the visible grid but keeps scrollback. */
    feed(vt, "\x1b[2J");
    ASSERT_EQ(cfr_get_scrollback_lines(vt), 1);

    /* ED 3 purges scrollback as well. */
    feed(vt, "\x1b[3J");
    ASSERT_EQ(cfr_get_scrollback_lines(vt), 0);
    ASSERT_NULL(cfr_get_cell(vt, -1, 0));
    cfr_free(vt);
}

static void test_scrollback_grapheme_reintern(void)
{
    /* When a row containing a multi-codepoint cluster scrolls off,
     * the cluster must be re-interned into the scrollback page so
     * the cell continues to resolve correctly even after the active
     * grid's arena evolves. */
    CfrTerm *vt = make_term(2, 5);
    feed(vt, "\xF0\x9F\x91\xA8"
             "\xE2\x80\x8D"
             "\xF0\x9F\x91\xA9");
    /* Row 0: family man+ZWJ+woman cluster. */
    feed(vt, "\r\nXXXXX\r\nYYYYY"); /* scroll the family off */
    int sb = cfr_get_scrollback_lines(vt);
    ASSERT_EQ(sb, 1);

    const CfrCell *fam = cfr_get_cell(vt, -1, 0);
    ASSERT_NOT_NULL(fam);
    ASSERT_EQ(fam->cp, 0x1F468u);
    ASSERT_EQ(fam->width, 2);
    ASSERT_NEQ(fam->grapheme_id, 0u);

    uint32_t cps[8] = { 0 };
    size_t n = cfr_cell_get_grapheme(vt, -1, 0, cps, 8);
    ASSERT_EQ(n, 3u);
    ASSERT_EQ(cps[0], 0x1F468u);
    ASSERT_EQ(cps[1], 0x200Du);
    ASSERT_EQ(cps[2], 0x1F469u);
    cfr_free(vt);
}

static void test_send_key_arrow(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_output_len = 0;
    cfr_send_key(vt, CFR_KEY_UP, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1b[A");
    g_output_len = 0;
    g_output_buf[0] = '\0';
    cfr_send_key(vt, CFR_KEY_LEFT, CFR_MOD_CTRL);
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;5D");
    cfr_free(vt);
}

static void test_decckm_arrow(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* DECSET 1 enables cursor key application mode. */
    feed(vt, "\x1b[?1h");
    g_output_len = 0;
    cfr_send_key(vt, CFR_KEY_UP, CFR_MOD_NONE);
    ASSERT_STR_EQ(g_output_buf, "\x1bOA");
    cfr_free(vt);
}

static void test_send_text_alt(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_output_len = 0;
    cfr_send_text(vt, "x", 1, CFR_MOD_ALT);
    ASSERT_STR_EQ(g_output_buf, "\x1b"
                                "x");
    cfr_free(vt);
}

static void test_send_text_ctrl(void)
{
    /* Ctrl+letter must produce the corresponding control byte so the PTY
     * line discipline can deliver SIGINT for Ctrl+C, etc. */
    CfrTerm *vt = make_term(24, 80);
    struct
    {
        char in;
        uint8_t out;
    } cases[] = {
        { 'c', 0x03 },
        { 'C', 0x03 },
        { 'a', 0x01 },
        { 'z', 0x1A },
        { '@', 0x00 },
        { ' ', 0x00 }, /* Ctrl+Space */
        { '?', 0x7F }, /* Ctrl+?  → DEL */
        { '[', 0x1B }, /* Ctrl+[  → ESC */
        { '\\', 0x1C },
        { ']', 0x1D },
        { '^', 0x1E },
        { '_', 0x1F },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        g_output_len = 0;
        char in = cases[i].in;
        cfr_send_text(vt, &in, 1, CFR_MOD_CTRL);
        ASSERT_EQ((int)g_output_len, 1);
        ASSERT_EQ((int)(uint8_t)g_output_buf[0], (int)cases[i].out);
    }
    /* Ctrl+Alt+C → ESC then 0x03 */
    g_output_len = 0;
    cfr_send_text(vt, "c", 1, CFR_MOD_CTRL | CFR_MOD_ALT);
    ASSERT_EQ((int)g_output_len, 2);
    ASSERT_EQ((int)(uint8_t)g_output_buf[0], 0x1B);
    ASSERT_EQ((int)(uint8_t)g_output_buf[1], 0x03);
    cfr_free(vt);
}

static void test_dsr_cpr(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[5;7H");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[5;7R");
    cfr_free(vt);
}

/* DECOM origin mode: CUP coordinates are relative to the scroll region. */
static void test_decom_cup(void)
{
    CfrTerm *vt = make_term(40, 80);
    feed(vt, "\x1b[17;39r"); /* scroll region rows 17..39 (1-indexed) */
    /* Origin mode off — CUP 1;1 → absolute (0,0) */
    feed(vt, "\x1b[1;1H");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;1R");
    /* Origin mode on — CUP 1;1 → (16,0) (top of scroll region) */
    feed(vt, "\x1b[?6h");
    feed(vt, "\x1b[1;1H");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[17;1R");
    /* CUP 7;1 in origin mode → (16+6, 0) = (22, 0) → "\x1b[23;1R" */
    feed(vt, "\x1b[7;1H");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[23;1R");
    /* Origin mode off resets cursor to home (per spec) */
    feed(vt, "\x1b[?6l");
    feed(vt, "\x1b[1;1H");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[1;1R");
    cfr_free(vt);
}

/* DECSTBM with invalid margins (top >= bottom) must be rejected. */
static void test_decstbm_invalid_rejected(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* Set a real scroll region first. */
    feed(vt, "\x1b[5;15r");
    feed(vt, "\x1b[10;1H");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[10;1R");
    /* Try CSI 1;1 r — invalid (top == bottom). Must NOT change anything. */
    feed(vt, "\x1b[1;1r");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    /* Cursor should stay at row 10 — the rejected DECSTBM must not home it. */
    ASSERT_STR_EQ(g_output_buf, "\x1b[10;1R");
    cfr_free(vt);
}

/* Faithful replay of the bytes cf sends (captured from the integration
 * test). After processing, the cursor must land at scroll_top, not at
 * (0,0), so that subsequent menu drawing lands at the right place. */
static void test_cf_byte_replay(void)
{
    CfrTerm *vt = make_term(40, 120);
    /* 16 prompts as if printed by the shell. */
    for (int i = 0; i < 16; ++i) {
        char line[32];
        snprintf(line, sizeof line, "prompt %d\r\n", i + 1);
        feed(vt, line);
    }
    /* cf sends DSR + DECSTBM + DECOM + CUP. After this, cursor should be
     * at the top of the scroll region (row 16 0-indexed, 17 1-indexed). */
    feed(vt, "\x1b[6n");
    g_output_len = 0;
    feed(vt, "\x1b[17;39r"); /* DECSTBM 17;39 → top=16, bot=38 */
    feed(vt, "\x1b[?6h");    /* DECOM on */
    feed(vt, "\x1b[?25l");   /* hide cursor */
    feed(vt, "\x1b[1;1H");   /* CUP 1;1 — origin mode → (16, 0) */
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[17;1R");
    cfr_free(vt);
}

/* Reproduces the cf-launcher (brick) inline-render setup:
 * 1. Print 16 lines (cursor advances to row 16)
 * 2. DSR 6 → expect row 17 (1-indexed)
 * 3. Print 16 \r\n (brick reserves vertical space)
 * 4. DECSTBM with full scroll region, then scroll-region narrow
 * 5. Cursor positioning to draw menu at original row
 *
 * If this passes but the cf integration test fails, the bug is in how
 * we handle a sequence we have not yet covered with a unit test. */
static void test_brick_inline_setup(void)
{
    CfrTerm *vt = make_term(40, 120);
    /* Fill 16 lines, cursor should land at row 16 col 0. */
    for (int i = 0; i < 16; ++i) {
        char line[32];
        snprintf(line, sizeof line, "prompt %d\r\n", i + 1);
        feed(vt, line);
    }
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    ASSERT_STR_EQ(g_output_buf, "\x1b[17;1R");

    /* Brick now prints \r\n × N and DECSTBM. The cursor row after the
     * setup determines where it starts drawing. After 17 \r\n's from
     * row 16, the cursor would land at row 33 (still on screen). */
    for (int i = 0; i < 17; ++i)
        feed(vt, "\r\n");
    g_output_len = 0;
    feed(vt, "\x1b[6n");
    /* Expected: row 34 (16 + 17 + 1 1-indexed). */
    ASSERT_STR_EQ(g_output_buf, "\x1b[34;1R");

    /* Step through brick's setup in isolation. After each emission,
     * dump the current cursor row+col so we can see exactly which
     * sequence shifts the cursor away from row 33. */
    struct
    {
        const char *seq;
        const char *desc;
    } steps[] = {
        { "\x1b[0;0r", "DECSTBM default" },
        { "\x1b[?6h", "origin mode on" },
        { "\x1b[?25l", "hide cursor" },
        { "\x1b[?1049l", "exit altscreen" },
        { "\x1b[23;0;0t", "XTWINOPS restore" },
        { "\x1b[?12l", "blink off" },
        { "\x1b[?25h", "show cursor" },
        { "\x1b(B", "G0 = ASCII" },
        { "\x1b[m", "SGR reset" },
        { "\x1b[?12l", "blink off" },
        { "\x1b[?25h", "show cursor" },
        { "\x1b[?6l", "origin mode off" },
        { "\x1b[1;1r", "DECSTBM 1;1" },
        { "\x1b[0;1H", "CUP 0;1" },
        { "\r\n", "CR LF" },
    };
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        feed(vt, steps[i].seq);
        g_output_len = 0;
        feed(vt, "\x1b[6n");
        fprintf(stderr, "  after [%s]: DSR=%s\n", steps[i].desc, g_output_buf);
    }

    cfr_free(vt);
}

static void test_da1(void)
{
    CfrTerm *vt = make_term(24, 80);
    g_output_len = 0;
    feed(vt, "\x1b[c");
    /* VT220 (62), sixel graphics (4), ANSI colors (22). */
    ASSERT_STR_EQ(g_output_buf, "\x1b[?62;4;22c");
    cfr_free(vt);
}

/* Feed one query and compare everything the terminal emitted with
 * `want`. */
static void expect_reply(CfrTerm *vt, const char *seq, const char *want)
{
    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, seq);
    ASSERT_STR_EQ(g_output_buf, want);
}

static void test_da2_secondary(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[>c", "\x1b[>1;0;0c");
    cfr_free(vt);
}

/* DA3 (`CSI = c`) asks for a unit-ID DCS, not a primary DA. Answering it
 * with the DA1 reply tells a client the wrong thing about which query it
 * sent. */
static void test_da3_tertiary(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[=c", "\x1bP!|00000000\x1b\\");
    cfr_free(vt);
}

/* An intermediate that names no DA form makes the sequence unknown; it
 * must not be answered as DA1. */
static void test_da_unknown_intermediate_ignored(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[!c", "");
    cfr_free(vt);
}

/* DECRQM — `CSI Ps $ p` asks about an ANSI mode, `CSI ? Ps $ p` about a
 * DEC private one; the reply is `CSI Ps ; Pm $ y`, with Pm 0
 * unrecognized, 1 set, 2 reset, 3 permanently set, 4 permanently
 * reset. */
static void test_decrqm_ansi_modes(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[4$p", "\x1b[4;2$y"); /* IRM, reset */
    feed(vt, "\x1b[4h");
    expect_reply(vt, "\x1b[4$p", "\x1b[4;1$y");
    feed(vt, "\x1b[4l");
    expect_reply(vt, "\x1b[4$p", "\x1b[4;2$y");
    /* Fixed dispositions: no keyboard lock, no local echo, and LF never
     * implies CR. */
    expect_reply(vt, "\x1b[2$p", "\x1b[2;4$y");   /* KAM */
    expect_reply(vt, "\x1b[12$p", "\x1b[12;4$y"); /* SRM */
    expect_reply(vt, "\x1b[20$p", "\x1b[20;4$y"); /* LNM */
    /* An unknown ANSI mode, and a bare query (Ps = 0). */
    expect_reply(vt, "\x1b[999$p", "\x1b[999;0$y");
    expect_reply(vt, "\x1b[$p", "\x1b[0;0$y");
    cfr_free(vt);
}

static void test_decrqm_dec_modes(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[?7$p", "\x1b[?7;1$y"); /* DECAWM on by default */
    feed(vt, "\x1b[?7l");
    expect_reply(vt, "\x1b[?7$p", "\x1b[?7;2$y");
    expect_reply(vt, "\x1b[?25$p", "\x1b[?25;1$y");
    feed(vt, "\x1b[?25l");
    expect_reply(vt, "\x1b[?25$p", "\x1b[?25;2$y");
    expect_reply(vt, "\x1b[?1$p", "\x1b[?1;2$y");
    feed(vt, "\x1b[?1h\x1b[?6h");
    expect_reply(vt, "\x1b[?1$p", "\x1b[?1;1$y");
    expect_reply(vt, "\x1b[?6$p", "\x1b[?6;1$y");
    expect_reply(vt, "\x1b[?1006$p", "\x1b[?1006;2$y");
    feed(vt, "\x1b[?1006h\x1b[?2004h\x1b[?2026h");
    expect_reply(vt, "\x1b[?1006$p", "\x1b[?1006;1$y");
    expect_reply(vt, "\x1b[?2004$p", "\x1b[?2004;1$y");
    expect_reply(vt, "\x1b[?2026$p", "\x1b[?2026;1$y");
    feed(vt, "\x1b[?2026l");
    cfr_free(vt);
}

/* Modes whose behaviour is fixed, and modes coffer accepts without
 * enforcing. ?2027 (grapheme clustering) and ?1070 (private sixel color
 * registers) are permanently set because the behaviour is unconditional;
 * ?69 (DECSLRM) and ?1034 (meta) are permanently reset because setting
 * them changes nothing. */
static void test_decrqm_dec_fixed_modes(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[?2027$p", "\x1b[?2027;3$y");
    expect_reply(vt, "\x1b[?1070$p", "\x1b[?1070;3$y");
    expect_reply(vt, "\x1b[?69$p", "\x1b[?69;4$y");
    feed(vt, "\x1b[?69h");
    expect_reply(vt, "\x1b[?69$p", "\x1b[?69;4$y");
    expect_reply(vt, "\x1b[?1034$p", "\x1b[?1034;4$y");
    expect_reply(vt, "\x1b[?9999$p", "\x1b[?9999;0$y");
    cfr_free(vt);
}

/* All three alt-screen entry points share the one screen state. */
static void test_decrqm_altscreen(void)
{
    CfrTerm *vt = make_term(24, 80);
    expect_reply(vt, "\x1b[?1049$p", "\x1b[?1049;2$y");
    feed(vt, "\x1b[?1049h");
    expect_reply(vt, "\x1b[?1049$p", "\x1b[?1049;1$y");
    feed(vt, "\x1b[?1049l");
    expect_reply(vt, "\x1b[?1049$p", "\x1b[?1049;2$y");
    feed(vt, "\x1b[?47h");
    expect_reply(vt, "\x1b[?47$p", "\x1b[?47;1$y");
    feed(vt, "\x1b[?47l");
    expect_reply(vt, "\x1b[?47$p", "\x1b[?47;2$y");
    cfr_free(vt);
}

/* XTWINOPS pixel reports are DEVICE pixels — the physical cell size,
 * the unit the placement box and a client's canvas use (the
 * kitty/foot/wezterm convention). A client that sizes its raster from
 * these reports lands sharp on a scaled display: its pixels are drawn
 * 1:1, never scaled a second time. */
static void test_xtwinops_device_pixels(void)
{
    CfrTerm *vt = make_term(24, 80); /* cell 10x6, unscaled */
    g_output_len = 0;
    feed(vt, "\x1b[16t");
    ASSERT_STR_EQ(g_output_buf, "\x1b[6;6;10t");

    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b[14t");
    ASSERT_STR_EQ(g_output_buf, "\x1b[4;144;800t"); /* 24*6, 80*10 */

    /* On a 2x display the cell is 20x12 physical: the reports carry
     * the physical figures, not the 10x6 logical cell. */
    cfr_set_content_scale(vt, 2.0f);
    cfr_set_cell_pixels(vt, 20, 12);
    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b[16t");
    ASSERT_STR_EQ(g_output_buf, "\x1b[6;12;20t");

    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b[14t");
    ASSERT_STR_EQ(g_output_buf, "\x1b[4;288;1600t"); /* 24*12, 80*20 */

    cfr_free(vt);
}

/* The two cell-size oracles agree: CSI 16 t reports device pixels, OSC
 * 1337 ReportCellSize reports iTerm2's points + scale, and the physical
 * cell == points x scale. A client can size its canvas from either and
 * land on the same device extent. */
static void test_cell_size_reports_agree(void)
{
    CfrTerm *vt = make_term(24, 80);
    cfr_set_cell_pixels(vt, 20, 12);
    cfr_set_content_scale(vt, 2.0f);

    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b[16t");
    int dev_h = 0, dev_w = 0;
    ASSERT_EQ(sscanf(g_output_buf, "\x1b[6;%d;%dt", &dev_h, &dev_w), 2);

    g_output_len = 0;
    g_output_buf[0] = '\0';
    feed(vt, "\x1b]1337;ReportCellSize\x07");
    int pt_h = 0, pt_w = 0;
    float scale = 0.0f;
    ASSERT_EQ(sscanf(g_output_buf, "\x1b]1337;ReportCellSize=%d;%d;%f",
                     &pt_h, &pt_w, &scale),
              3);
    ASSERT_EQ(dev_h, (int)((float)pt_h * scale));
    ASSERT_EQ(dev_w, (int)((float)pt_w * scale));

    cfr_free(vt);
}

/* Device pixels -> the points ReportCellSize reports; the one conversion
 * left in client-facing pixel figures. */
static void test_cfr_px_logical(void)
{
    ASSERT_EQ(cfr_px_logical(10, 1.0f), 10); /* unscaled: identity */
    ASSERT_EQ(cfr_px_logical(20, 2.0f), 10); /* scaled: halve */
    ASSERT_EQ(cfr_px_logical(13, 1.5f), 9);  /* round half-up: 8.67 -> 9 */
    ASSERT_EQ(cfr_px_logical(10, 0.0f), 10); /* unset scale == 1.0 */
    ASSERT_EQ(cfr_px_logical(1, 3.0f), 1);   /* never below 1 */
    ASSERT_EQ(cfr_px_logical(0, 2.0f), 1);
}

static void test_altscreen_save_restore(void)
{
    CfrTerm *vt = make_term(5, 5);
    feed(vt, "AAAAA\r\nBBBBB"); /* row 0 = AAAAA, row 1 = BBBBB */
    feed(vt, "\x1b[?1049h");    /* enter altscreen */
    ASSERT_TRUE(cfr_is_altscreen(vt));
    /* Alt grid is fresh — row 0 should be empty. */
    const CfrCell *alt = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(alt->cp, 0u);
    feed(vt, "ZZZZZ");       /* write to altscreen */
    feed(vt, "\x1b[?1049l"); /* exit altscreen */
    ASSERT_FALSE(cfr_is_altscreen(vt));
    /* Original screen restored. */
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    ASSERT_EQ(a->cp, (uint32_t)'A');
    const CfrCell *b = cfr_get_cell(vt, 1, 0);
    ASSERT_EQ(b->cp, (uint32_t)'B');
    cfr_free(vt);
}

/* Regression: a DECSC/DECRC issued inside the alternate screen must not clobber
 * the cursor that altscreen 1049 saved for the normal screen. ncurses apps
 * (ncdu, etc.) scroll a sub-region with the idiom DECSC / DECSTBM / DECRC / LF /
 * DECSTBM. Before the per-screen saved-cursor split, that DECSC overwrote 1049's
 * single saved slot, so on exit the cursor was restored to an alt row (the bug's
 * "last line"). The split keeps position correct.
 *
 * Separately: cursor visibility (DECTCEM, ?25) is NOT part of the DECSC/DECRC
 * save register, matching xterm — so 1049l must not restore an old visibility,
 * and must leave the app's own cnorm (\E[?12l\E[?25h, sent before \E[?1049l by
 * ncurses' endwin and by nacre) intact. Clobbering it left the shell prompt
 * with a hidden cursor (the "stopped blinking" symptom).
 *
 * Write bare ESC 7 / ESC 8 as the concatenated literal "\x1b" "7" — a naive
 * "\x1b7" is a compile error because \x greedily eats every hex digit (becomes
 * 0x1b7, out of char range). */
static void test_altscreen_decsc_does_not_clobber_1049(void)
{
    CfrTerm *vt = make_term(10, 80);
    feed(vt, "\x1b[5;3H");   /* main-screen cursor at row 4, col 2 (0-based) */
    feed(vt, "\x1b[?1049h"); /* enter altscreen — saves main cursor + visibility */
    feed(vt, "\x1b[?25l");   /* ncdu hides its cursor on the alt screen */

    /* DECSC/DECRC inside the alt screen must use the ALT register (slot[1]). */
    feed(vt, "\x1b[4;6H"); /* alt cursor at row 3, col 5 */
    feed(vt, "\x1b"
             "7");         /* DECSC → alt register */
    feed(vt, "\x1b[8;1H"); /* move away to row 7, col 0 */
    feed(vt, "\x1b"
             "8"); /* DECRC → must restore the alt save (3,5) */
    CfrCursor mid = cfr_get_cursor(vt);
    ASSERT_EQ(mid.row, 3); /* fails if DECRC wrongly reads the normal/1049 slot */
    ASSERT_EQ(mid.col, 5);

    /* ncdu's exact captured scroll idiom. */
    feed(vt, "\x1b"
             "7\x1b[3;9r\x1b"
             "8\n\x1b[1;10r\x1b[8;1H");

    /* Real exit: ncurses' endwin (and nacre's stop) re-shows the cursor
     * with cnorm, then leaves the alt screen. The ?25h must survive 1049l. */
    feed(vt, "\x1b[?12l\x1b[?25h"); /* cnorm: steady + visible */
    feed(vt, "\x1b[?1049l");        /* exit altscreen — restores MAIN register (slot[0]) */
    CfrCursor c = cfr_get_cursor(vt);
    ASSERT_EQ(c.row, 4); /* back where the shell left it, NOT an alt row */
    ASSERT_EQ(c.col, 2);
    ASSERT_TRUE(c.visible); /* app's cnorm ?25h not clobbered — the "stopped blinking" half */
    cfr_free(vt);
}

static void test_ich_dch(void)
{
    CfrTerm *vt = make_term(2, 6);
    feed(vt, "ABCDEF\r"); /* row 0 = ABCDEF, cursor col 0 */
    feed(vt, "\x1b[3C");  /* CUF 3 → col 3 */
    feed(vt, "\x1b[2@");  /* ICH 2 → insert 2 blanks at col 3 */
    /* Now: A B C _ _ D — last char shifted off. */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, (uint32_t)'C');
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, 0x20u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, 0x20u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 5)->cp, (uint32_t)'D');
    /* Now DCH 2 at col 3 → cells D shift left, last 2 are blank. */
    feed(vt, "\x1b[2P");
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, (uint32_t)'D');
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, 0x20u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 5)->cp, 0x20u);
    cfr_free(vt);
}

static void test_il_dl(void)
{
    CfrTerm *vt = make_term(4, 3);
    feed(vt, "AAA\r\nBBB\r\nCCC\r\nDDD");
    feed(vt, "\x1b[2;1H"); /* CUP row 2 */
    feed(vt, "\x1b[L");    /* IL 1 — insert blank line at row 2 */
    /* Result: AAA, _, BBB, CCC. (DDD shifted off bottom.) */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, 0x20u);
    ASSERT_EQ(cfr_get_cell(vt, 2, 0)->cp, (uint32_t)'B');
    ASSERT_EQ(cfr_get_cell(vt, 3, 0)->cp, (uint32_t)'C');
    /* DL 1 at row 2 (the blank) — undo. */
    feed(vt, "\x1b[M");
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'B');
    ASSERT_EQ(cfr_get_cell(vt, 2, 0)->cp, (uint32_t)'C');
    cfr_free(vt);
}

static void test_sgr_truecolor(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* SGR 38;2;255;128;0 — RGB orange foreground. */
    feed(vt, "\x1b[38;2;255;128;0mX");
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ(s->fg.rgb, 0xFF8000u);
    ASSERT_EQ(s->fg.kind, CFR_COLOR_KIND_RGB);
    cfr_free(vt);
}

static void test_sgr_truecolor_colon_form(void)
{
    /* CSI 38:2:R:G:B — ITU form, no empty colourspace slot. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[38:2:255:128:0mX");
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ(s->fg.rgb, 0xFF8000u);
    ASSERT_EQ(s->fg.kind, CFR_COLOR_KIND_RGB);
    cfr_free(vt);
}

static void test_sgr_truecolor_colon_form_empty_slot(void)
{
    /* CSI 38:2::R:G:B — ITU form WITH the empty colourspace slot.
     * Pre-fix bug: empty slot was read as R=0, shifting RGB by one and
     * leaking the trailing param into the SGR loop as a stray code. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[38:2::255:128:0mX");
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ(s->fg.rgb, 0xFF8000u);
    /* Bg must remain default — no leak from the trailing param. */
    ASSERT_EQ(s->bg.kind, CFR_COLOR_KIND_DEFAULT);
    cfr_free(vt);
}

static void test_sgr_underline_color_itu(void)
{
    /* SGR 4 + 58:2::R:G:B (the form used by examples/basic/attributes.sh). */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[4;58:2::255:100:100mR");
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ(s->ul.rgb, 0xFF6464u);
    ASSERT_EQ(s->ul.kind, CFR_COLOR_KIND_RGB);
    ASSERT_EQ(s->underline, CFR_UL_SINGLE);
    /* No bg leak. */
    ASSERT_EQ(s->bg.kind, CFR_COLOR_KIND_DEFAULT);
    cfr_free(vt);
}

static void test_sgr_underline_color_curly_orange(void)
{
    /* 4:3 (curly) followed by 58:2::255:200:50 (orange). */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[4:3;58:2::255:200:50mO");
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ(s->underline, CFR_UL_CURLY);
    ASSERT_EQ(s->ul.rgb, 0xFFC832u);
    ASSERT_EQ(s->bg.kind, CFR_COLOR_KIND_DEFAULT);
    cfr_free(vt);
}

static void test_sgr_underline_style_subparam_only(void)
{
    /* 4:3 → curly underline (subparam). 4;3 → underline + italic
     * (two separate SGR codes); the 3 must NOT be consumed as an
     * underline style. */
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[4:3mC");
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ(s->underline, CFR_UL_CURLY);
    ASSERT_TRUE((s->attrs & CFR_ATTR_ITALIC) == 0);
    cfr_free(vt);

    CfrTerm *vt2 = make_term(24, 80);
    feed(vt2, "\x1b[4;3mI");
    const CfrStyle *s2 = cfr_cell_style(vt2, 0, 0);
    ASSERT_NOT_NULL(s2);
    ASSERT_EQ(s2->underline, CFR_UL_SINGLE);
    ASSERT_TRUE((s2->attrs & CFR_ATTR_ITALIC) != 0);
    cfr_free(vt2);
}

/* `CSI ? Pm m` is a DEC-private form (some TUIs probe for an xterm extension
 * with `\e[?4m` on startup). It must NOT be interpreted as SGR — the
 * parallel sibling test_modify_other_keys_is_not_sgr covers `CSI > 4;2 m`;
 * this one covers the `?` private marker that previously slipped through. */
static void test_private_csi_m_is_not_sgr(void)
{
    const char *seqs[] = {
        "\x1b[<4mX",
        "\x1b[=4mX",
        "\x1b[>4mX",
        "\x1b[?4mX",
    };
    for (size_t k = 0; k < sizeof(seqs) / sizeof(seqs[0]); ++k) {
        CfrTerm *vt = make_term(24, 80);
        feed(vt, seqs[k]);
        const CfrCell *c = cfr_get_cell(vt, 0, 0);
        ASSERT_NOT_NULL(c);
        ASSERT_EQ(c->cp, (uint32_t)'X');
        /* Default style id 0 — no SGR was applied. */
        ASSERT_EQ(c->style_id, 0u);
        cfr_free(vt);
    }
}

static void test_sgr_indexed(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[31mY"); /* red 30+1 */
    const CfrStyle *s = cfr_cell_style(vt, 0, 0);
    ASSERT_NOT_NULL(s);
    /* The style records the palette index; resolution is live. */
    ASSERT_EQ(s->fg.kind, CFR_COLOR_KIND_INDEXED);
    ASSERT_EQ(s->fg.index, 1u);
    /* Dracula red (SGR 31) is 0xFF5555 per palette.c. */
    ASSERT_EQ(cfr_style_fg_rgb(vt, s), 0xFF5555u);
    cfr_free(vt);
}

static void test_reflow_grow(void)
{
    CfrTerm *vt = make_term(2, 5);
    cfr_set_reflow(vt, true);
    /* "abcdef" wraps at col 5: row 0 "abcde" wraps into row 1 "f". */
    feed(vt, "abcdef");
    ASSERT_TRUE(cfr_row_is_continuation(vt, 1));
    /* Grow to 10 cols: should unwrap to a single row "abcdef". */
    cfr_resize(vt, 2, 10);
    int rows, cols;
    cfr_get_dimensions(vt, &rows, &cols);
    ASSERT_EQ(rows, 2);
    ASSERT_EQ(cols, 10);
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'a');
    ASSERT_EQ(cfr_get_cell(vt, 0, 5)->cp, (uint32_t)'f');
    ASSERT_FALSE(cfr_row_is_continuation(vt, 1));
    cfr_free(vt);
}

static void test_reflow_shrink(void)
{
    CfrTerm *vt = make_term(2, 10);
    cfr_set_reflow(vt, true);
    feed(vt, "abcdefghij");
    /* Shrink to 5 cols: "abcde" wraps into row 1 "fghij". */
    cfr_resize(vt, 2, 5);
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'a');
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'e');
    ASSERT_TRUE(cfr_row_is_continuation(vt, 1));
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'f');
    ASSERT_EQ(cfr_get_cell(vt, 1, 4)->cp, (uint32_t)'j');
    cfr_free(vt);
}

static void test_reflow_overflow_to_scrollback(void)
{
    CfrTerm *vt = make_term(2, 10);
    cfr_set_reflow(vt, true);
    feed(vt, "abcdefghij"); /* fills row 0, wrapping into row 1 */
    feed(vt, "klmnopqrst"); /* fills row 1 (a separate logical line because we wrote 10 chars then wrapped from row 0 to row 1) */
    /* Actually after writing 10 chars, the cursor is at col 9 with
     * pending phantom. Then writing more wraps. Let's just verify the
     * shrink behavior. */
    cfr_resize(vt, 2, 5);
    /* The first logical line "abcdefghij…klmnopqrst" if all wrapped,
     * or just "abcdefghij" then "klmnopqrst" as two logical lines.
     * Either way, after shrinking the older content goes to scrollback. */
    ASSERT_TRUE(cfr_get_scrollback_lines(vt) >= 1);
    cfr_free(vt);
}

static void test_reflow_preserves_styles(void)
{
    CfrTerm *vt = make_term(2, 5);
    cfr_set_reflow(vt, true);
    feed(vt, "\x1b[31mAAAAA\x1b[0mBBBBB"); /* row 0 red, row 1 default */
    cfr_resize(vt, 2, 10);
    /* After reflow, "AAAAABBBBB" might be one row. Verify A is red,
     * B is default. */
    const CfrCell *a = cfr_get_cell(vt, 0, 0);
    const CfrCell *b = cfr_get_cell(vt, 0, 5);
    ASSERT_EQ(a->cp, (uint32_t)'A');
    ASSERT_EQ(b->cp, (uint32_t)'B');
    const CfrStyle *as = cfr_cell_style(vt, 0, 0);
    const CfrStyle *bs = cfr_cell_style(vt, 0, 5);
    ASSERT_NOT_NULL(as);
    ASSERT_NOT_NULL(bs);
    ASSERT_EQ(as->fg.kind, CFR_COLOR_KIND_INDEXED);
    ASSERT_EQ(as->fg.index, 1u);
    ASSERT_EQ(cfr_style_fg_rgb(vt, as), 0xFF5555u); /* red */
    ASSERT_EQ(bs->fg.kind, CFR_COLOR_KIND_DEFAULT);
    cfr_free(vt);
}

static void test_reflow_disabled(void)
{
    CfrTerm *vt = make_term(2, 5);
    /* reflow disabled: clamp behavior, content stays put. */
    feed(vt, "abcdef"); /* "abcde" + wrap to "f" */
    cfr_resize(vt, 2, 10);
    /* After clamp resize content should still occupy its original cells
     * (now in a wider grid). Row 0 still has "abcde" at cols 0-4; the
     * 'f' from row 1 stays at row 1 col 0. */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'a');
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'e');
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'f');
    cfr_free(vt);
}

/* DEC special graphics charset — `tput smacs` / `\033(0` selects a line-
 * drawing alphabet on G0. Apps like tmux and ncurses rely on it for
 * borders. While selected, ASCII bytes 0x5F..0x7E translate to box-
 * drawing codepoints. SI/SO toggle between G0 and G1. */
/* Regression: OSC titles with UTF-8 codepoints whose trailing continuation
 * byte is 0x9C (e.g. U+201C "left double quote" = E2 80 9C) used to abort
 * the OSC because 0x9C was treated as a bare C1 ST. In UTF-8 mode the
 * only OSC terminators are ESC\ and BEL. */
/* Regression: `CSI < u` is the Kitty keyboard-protocol "pop stack"
 * sequence, not ANSI "restore cursor". TUIs emit it on exit; if we
 * treat it as bare `CSI u` we restore the cursor to the saved position
 * from the startup DECSC, jumping it back over the whole
 * UI so the next shell prompt overprints its first line.
 *
 * Bare CSI u still restores; only the form with an intermediate is
 * ignored. */
static void test_csi_u_with_intermediate_ignored(void)
{
    CfrTerm *vt = make_term(10, 20);
    feed(vt, "\x1b[5;5H"); /* CUP to (4, 4) */
    feed(vt, "\x1b[s");    /* save cursor */
    feed(vt, "\x1b[8;8H"); /* CUP to (7, 7) */
    feed(vt, "\x1b[<u");   /* kitty pop — must NOT restore */
    CfrCursor c = cfr_get_cursor(vt);
    ASSERT_EQ(c.row, 7);
    ASSERT_EQ(c.col, 7);
    feed(vt, "\x1b[u"); /* bare restore — should jump back */
    c = cfr_get_cursor(vt);
    ASSERT_EQ(c.row, 4);
    ASSERT_EQ(c.col, 4);
    cfr_free(vt);
}

/* DECSC across LF: save (0,1), LF moves to (1,1), B printed there,
 * DECRC restores to (0,1), C overwrites the saved position. The
 * cursor's column must not drift through LF — the saved position is
 * the one captured at DECSC. */
static void test_decsc_across_lf(void)
{
    CfrTerm *vt = make_term(3, 10);
    feed(vt, "A\x1b[s\nB\x1b[uC");
    /* Row 0: A C ........ */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'C');
    /* Row 1: . B ........ */
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)0);
    ASSERT_EQ(cfr_get_cell(vt, 1, 1)->cp, (uint32_t)'B');
    CfrCursor c = cfr_get_cursor(vt);
    ASSERT_EQ(c.row, 0);
    ASSERT_EQ(c.col, 2);
    cfr_free(vt);
}

/* TBC (CSI g): `CSI 3 g` clears all tab stops; bare HT then advances
 * the cursor to the last column instead of the next 8-column boundary
 * (xterm/foot/alacritty behavior). Without TBC implemented, `\033[3g`
 * is silently dropped and HT lands on the next default stop. */
static void test_tbc_clear_all_then_ht(void)
{
    CfrTerm *vt = make_term(3, 30);
    /* Default stops at 0, 8, 16, 24. */
    feed(vt, "A\tB\tC"); /* A@0, B@8, C@16, cursor at 17 */
    feed(vt, "\x1b[3g"); /* clear all stops */
    feed(vt, "\rX\tY");  /* X@0, HT must go to col 29 */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'X');
    ASSERT_EQ(cfr_get_cell(vt, 0, 8)->cp, (uint32_t)'B');  /* untouched */
    ASSERT_EQ(cfr_get_cell(vt, 0, 16)->cp, (uint32_t)'C'); /* untouched */
    ASSERT_EQ(cfr_get_cell(vt, 0, 29)->cp, (uint32_t)'Y');
    cfr_free(vt);
}

/* Bare `CSI g` (or `CSI 0 g`) clears only the stop at the current
 * column. */
static void test_tbc_clear_at_cursor(void)
{
    CfrTerm *vt = make_term(3, 30);
    feed(vt, "\t");     /* cursor → col 8 (a default stop) */
    feed(vt, "\x1b[g"); /* clear stop at col 8 */
    feed(vt, "\rA\tB"); /* A@0, HT skips col-8 (cleared), lands at col 16 */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 0, 8)->cp, (uint32_t)0);
    ASSERT_EQ(cfr_get_cell(vt, 0, 16)->cp, (uint32_t)'B');
    cfr_free(vt);
}

/* CBT (CSI Z): cursor backward tabulation, one stop per repetition, and
 * never left of column 0. mutt erases a character with `CBT SP CBT`
 * instead of `BS SP BS` at some columns, so a dropped CBT leaves the
 * character on screen. */
static void test_cbt_backward_tab(void)
{
    CfrTerm *vt = make_term(3, 30);
    /* Column 29 is not a stop; the first stop behind it is 24. */
    feed(vt, "\x1b[1;30H\x1b[ZX");
    ASSERT_EQ(cfr_get_cell(vt, 0, 24)->cp, (uint32_t)'X');
    /* Two stops back from 29: 16. */
    feed(vt, "\x1b[2;30H\x1b[2ZX");
    ASSERT_EQ(cfr_get_cell(vt, 1, 16)->cp, (uint32_t)'X');
    /* A bare CBT (and a 0 param) means one stop: 24. */
    feed(vt, "\x1b[3;30H\x1b[0ZX");
    ASSERT_EQ(cfr_get_cell(vt, 2, 24)->cp, (uint32_t)'X');
    /* No stop to the left stops on the left margin, as does an absurd
     * repeat count. */
    feed(vt, "\x1b[1;3H\x1b[ZX");
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'X');
    feed(vt, "\x1b[2;30H\x1b[1000ZX");
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'X');
    cfr_free(vt);
}

/* CBT honors cleared tab stops: with every stop gone it goes to column 0
 * from anywhere, which is what the erase sequence relies on. */
static void test_cbt_without_stops(void)
{
    CfrTerm *vt = make_term(2, 30);
    feed(vt, "\x1b[3g");
    feed(vt, "\x1b[1;30H\x1b[ZX");
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'X');
    cfr_free(vt);
}

/* CHT (CSI Pn I): cursor forward tabulation, the mirror of CBT, and what
 * HT is a one-stop special case of. */
static void test_cht_forward_tab(void)
{
    CfrTerm *vt = make_term(3, 30);
    feed(vt, "\x1b[1;1H\x1b[2IX");
    ASSERT_EQ(cfr_get_cell(vt, 0, 16)->cp, (uint32_t)'X');
    feed(vt, "\x1b[2;1H\x1b[0IX");
    ASSERT_EQ(cfr_get_cell(vt, 1, 8)->cp, (uint32_t)'X');
    /* Past the last stop the walk parks on the final column. */
    feed(vt, "\x1b[3;25H\x1b[IX");
    ASSERT_EQ(cfr_get_cell(vt, 2, 29)->cp, (uint32_t)'X');
    cfr_free(vt);
}

/* The byte stream mutt 2.4.3 emits when four of the six characters of
 * "foobar" are erased at a tabstop-aligned column: three `BS SP BS`
 * groups, then `CBT SP CBT`, then two more BS groups. Captured from a
 * real xterm-256color session; xterm and tmux both leave the prompt
 * empty. coffer used to drop CSI Z, so the erase fell two columns short
 * and left "fo" on screen. */
static void test_mutt_erase_uses_cbt(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b[24;13H:\x1b[K foobar"
             "\x08 \x08\x08 \x08\x08 \x08\x1b[Z \x1b[Z\x08 \x08\x08 \x08");
    ASSERT_EQ(cfr_get_cell(vt, 23, 12)->cp, (uint32_t)':');
    /* Every erased cell is a space (the erase writes one, and EL blanked
     * the rest). The bug left 'f' at 14 and 'o' at 15. */
    for (int col = 13; col <= 20; col++)
        ASSERT_EQ(cfr_get_cell(vt, 23, col)->cp, (uint32_t)' ');
    cfr_free(vt);
}

static void test_osc_title_utf8_with_9c_byte(void)
{
    CfrTerm *vt = make_term(2, 10);
    g_title = NULL;
    /* OSC 2 ; "Sample" U+201C "x" BEL — note the U+201C byte sequence
     * E2 80 9C lives inside the title body. The parser must not split
     * on the 9C and ship a partial codepoint. */
    feed(vt, "\x1b]2;Sample\xe2\x80\x9cx\x07");
    /* The title we kept should be the full sequence — a fully-formed
     * UTF-8 string. Validate by walking it through a small decoder. */
    ASSERT_NOT_NULL(g_title);
    ASSERT_STR_EQ(g_title, "Sample\xe2\x80\x9cx");
    cfr_free(vt);
}

static void test_dec_graphics_g0(void)
{
    CfrTerm *vt = make_term(2, 10);
    feed(vt, "\x1b(0lqk\x1b(B");
    /* l→┌ (0x250C), q→─ (0x2500), k→┐ (0x2510). */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, 0x250Cu);
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, 0x2500u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, 0x2510u);
    cfr_free(vt);
}
static void test_dec_graphics_si_so(void)
{
    CfrTerm *vt = make_term(2, 10);
    /* Designate G1 as DEC graphics, then SO (0x0E) shifts G1 into GL. */
    feed(vt, "\x1b)0Aa\x0e"
             "ax\x0f"
             "Z");
    /* G0 stays ASCII: 'A','a' pass through. After SO: 'a' → ▒
     * (0x2592), 'x' → │ (0x2502). After SI: 'Z' is plain ASCII. */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 0, 1)->cp, (uint32_t)'a');
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, 0x2592u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, 0x2502u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'Z');
    cfr_free(vt);
}

static void test_wrap(void)
{
    CfrTerm *vt = make_term(2, 5);
    feed(vt, "abcdef"); /* 6 chars in 5-col grid → wrap */
    const CfrCell *c0 = cfr_get_cell(vt, 0, 0);
    const CfrCell *c4 = cfr_get_cell(vt, 0, 4);
    const CfrCell *c5 = cfr_get_cell(vt, 1, 0);
    ASSERT_EQ(c0->cp, (uint32_t)'a');
    ASSERT_EQ(c4->cp, (uint32_t)'e');
    ASSERT_EQ(c5->cp, (uint32_t)'f');
    /* Row 0 wraps into row 1. */
    ASSERT_TRUE(cfr_row_is_continuation(vt, 1));
    ASSERT_FALSE(cfr_row_is_continuation(vt, 2));
    cfr_free(vt);
}

/* Regression: DECAWM (DECSET ?7 / DECRST ?7) — auto-wrap mode.
 *
 * Bubble Tea v2's renderer disables auto-wrap (DECRST ?7) before
 * writing to the bottom-right cell, then re-enables it (DECSET ?7).
 * Without DECAWM support, coffer always wrapped, causing the
 * bottom row to scroll up and corrupt the info bar. */

/* DECAWM is on by default — writing past the right margin sets
 * phantom and the next print wraps to the next line. */
static void test_decawm_default_on(void)
{
    CfrTerm *vt = make_term(3, 5);
    ASSERT_TRUE(vt->modes[CFR_MODE_DECAWM]);
    feed(vt, "abcde"); /* fill row 0 exactly — phantom set */
    ASSERT_TRUE(PENDING_WRAP(vt));
    feed(vt, "f"); /* deferred wrap resolves: 'f' lands on row 1 */
    ASSERT_FALSE(PENDING_WRAP(vt));
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'f');
    cfr_free(vt);
}

/* DECRST ?7 disables auto-wrap — writing past the right margin
 * does NOT set the phantom; the cursor stays at the last column
 * and subsequent prints overwrite that cell. */
static void test_decawm_off_no_wrap(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "\x1b[?7l"); /* DECAWM off */
    ASSERT_FALSE(vt->modes[CFR_MODE_DECAWM]);
    feed(vt, "abcde"); /* fills row 0, cursor at col 4 */
    ASSERT_FALSE(PENDING_WRAP(vt));
    CfrCursor cur = cfr_get_cursor(vt);
    ASSERT_EQ(cur.col, 4); /* stays at last column */
    feed(vt, "X");         /* overwrites col 4 instead of wrapping */
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'X');
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, 0u); /* row 1 untouched */
    cfr_free(vt);
}

/* DECSET ?7 re-enables auto-wrap after it was disabled. */
static void test_decawm_reenable(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "\x1b[?7l"); /* off */
    feed(vt, "\x1b[?7h"); /* on again */
    ASSERT_TRUE(vt->modes[CFR_MODE_DECAWM]);
    feed(vt, "abcde"); /* fill row, phantom set */
    ASSERT_TRUE(PENDING_WRAP(vt));
    feed(vt, "f"); /* wraps to next line */
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'f');
    cfr_free(vt);
}

/* The critical scenario: writing to the bottom-right cell with
 * DECAWM off must NOT scroll the screen. This is the exact
 * sequence Bubble Tea v2 uses (DECRST 7, write, DECSET 7). */
static void test_decawm_bottom_right_no_scroll(void)
{
    CfrTerm *vt = make_term(3, 5);
    /* Write identifiable content on each row. */
    feed(vt, "AAAAA\r\nBBBBB\r\nCCCCC");
    /* Verify initial state. */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'B');
    ASSERT_EQ(cfr_get_cell(vt, 2, 0)->cp, (uint32_t)'C');
    /* Cursor is at bottom-right (row 2, col 4) with the phantom. */
    ASSERT_TRUE(PENDING_WRAP(vt));

    /* Bubble Tea's putCellLR sequence: disable autowrap, reposition,
     * write the cell, re-enable autowrap. */
    feed(vt, "\x1b[?7l");           /* DECAWM off */
    ASSERT_FALSE(PENDING_WRAP(vt)); /* phantom killed by DECRST */
    feed(vt, "\x1b[3;5H");          /* CUP to bottom-right (row 2, col 4) */
    feed(vt, "X");                  /* overwrites col 4 — NO scroll */
    ASSERT_EQ(cfr_get_cell(vt, 2, 4)->cp, (uint32_t)'X');
    /* Row 0 must still be 'A' — the screen did NOT scroll. */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, (uint32_t)'B');
    feed(vt, "\x1b[?7h"); /* DECAWM back on */
    ASSERT_TRUE(vt->modes[CFR_MODE_DECAWM]);
    cfr_free(vt);
}

/* Erase-in-line (ESC[K) must clear the phantom, matching xterm. */
static void test_erase_in_line_clears_phantom(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "abcde"); /* fill row, phantom set */
    ASSERT_TRUE(PENDING_WRAP(vt));
    feed(vt, "\x1b[K"); /* erase to end of line */
    ASSERT_FALSE(PENDING_WRAP(vt));
    cfr_free(vt);
}

/* Wide character at right margin with DECAWM off does not wrap. */
static void test_decawm_off_wide_at_margin(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "\x1b[?7l");
    feed(vt, "\x1b[1;4H"); /* CUP to col 3 (0-indexed col 3) */
    /* Writing a width-2 char at col 3 in a 5-col grid: col 3 + width 2
     * = col 5 >= cols. With DECAWM off, it overwrites at col 3. */
    feed(vt, "\xE3\x81\x82"); /* あ — width 2 */
    /* The wide char should be written at col 3, not wrapped. */
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, 0x3042u);
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->width, 2);
    /* Row 1 should be untouched — no wrap occurred. */
    ASSERT_EQ(cfr_get_cell(vt, 1, 0)->cp, 0u);
    cfr_free(vt);
}

static void test_irm_insert_char(void)
{
    /* IRM on: printing a character inserts it, shifting existing cells
     * right — equivalent to ICH 1 before each print. */
    CfrTerm *vt = make_term(2, 6);
    feed(vt, "ABCDEF\r"); /* row 0 = ABCDEF */
    feed(vt, "\x1b[3C");  /* CUF 3 → col 3 */
    feed(vt, "\x1b[4h");  /* IRM on */
    feed(vt, "X");        /* insert X at col 3, shift DEF right */
    /* A B C X D E (F shifted off) */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, (uint32_t)'C');
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, (uint32_t)'X');
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'D');
    ASSERT_EQ(cfr_get_cell(vt, 0, 5)->cp, (uint32_t)'E');
    cfr_free(vt);
}

static void test_irm_off_restores_replace(void)
{
    /* IRM on then off: printing returns to replace mode. */
    CfrTerm *vt = make_term(2, 6);
    feed(vt, "ABCDEF\r"); /* row 0 = ABCDEF */
    feed(vt, "\x1b[3C");  /* CUF 3 → col 3 */
    feed(vt, "\x1b[4h");  /* IRM on */
    feed(vt, "X");        /* insert X at col 3 */
    feed(vt, "\x1b[4l");  /* IRM off */
    feed(vt, "Y");        /* replace mode: overwrite col 4 */
    /* A B C X Y E (D was overwritten) */
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, (uint32_t)'X');
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'Y');
    ASSERT_EQ(cfr_get_cell(vt, 0, 5)->cp, (uint32_t)'E');
    cfr_free(vt);
}

static void test_irm_insert_into_text(void)
{
    /* A TUI uses IRM to insert a character into existing text.
     * Write "command", move cursor back to col 4, IRM on, insert 's'
     * at col 4 → existing text shifts right. */
    CfrTerm *vt = make_term(2, 20);
    feed(vt, "command"); /* cursor at col 7 */
    feed(vt, "\x1b[4G"); /* CUP col 4 (0-based col 3) */
    feed(vt, "\x1b[4h"); /* IRM on */
    feed(vt, "s");       /* insert 's' at col 3, shift 'mand' right */
    feed(vt, "\x1b[4l"); /* IRM off */
    /* c o m s m a n d ... */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'c');
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, (uint32_t)'m');
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, (uint32_t)'s');
    ASSERT_EQ(cfr_get_cell(vt, 0, 4)->cp, (uint32_t)'m');
    ASSERT_EQ(cfr_get_cell(vt, 0, 7)->cp, (uint32_t)'d');
    cfr_free(vt);
}

static void test_irm_at_right_margin(void)
{
    /* IRM insert at right margin: rightmost cell is shifted off. */
    CfrTerm *vt = make_term(2, 4);
    feed(vt, "ABCD\r");  /* row 0 = ABCD */
    feed(vt, "\x1b[2C"); /* CUF 2 → col 2 */
    feed(vt, "\x1b[4h"); /* IRM on */
    feed(vt, "X");       /* insert X at col 2, D shifted off */
    /* A B X C (D lost) */
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'A');
    ASSERT_EQ(cfr_get_cell(vt, 0, 2)->cp, (uint32_t)'X');
    ASSERT_EQ(cfr_get_cell(vt, 0, 3)->cp, (uint32_t)'C');
    cfr_free(vt);
}

/* Every whole-row move reports a full-width moverect: scrolls (LF at
 * the bottom, RI), IL and DL. A host can blit `src` onto `dst` and only
 * repaint the vacated rows. */
static void test_moverect_scroll(void)
{
    CfrTerm *vt = make_term(3, 5);
    feed(vt, "aaa\r\nbbb\r\nccc");

    g_moverect_calls = 0;
    feed(vt, "\n"); /* LF at the bottom scrolls the whole screen up 1 */
    ASSERT_EQ(g_moverect_calls, 1);
    ASSERT_EQ(g_mr_dst.start_row, 0);
    ASSERT_EQ(g_mr_dst.end_row, 1);
    ASSERT_EQ(g_mr_dst.start_col, 0);
    ASSERT_EQ(g_mr_dst.end_col, 4);
    ASSERT_EQ(g_mr_src.start_row, 1);
    ASSERT_EQ(g_mr_src.end_row, 2);
    ASSERT_EQ(g_mr_src.start_col, 0);
    ASSERT_EQ(g_mr_src.end_col, 4);
    ASSERT_EQ(cfr_get_cell(vt, 0, 0)->cp, (uint32_t)'b');

    /* RI at the top scrolls the other way. */
    feed(vt, "\x1b[1;1H");
    g_moverect_calls = 0;
    feed(vt, "\x1bM");
    ASSERT_EQ(g_moverect_calls, 1);
    ASSERT_EQ(g_mr_dst.start_row, 1);
    ASSERT_EQ(g_mr_dst.end_row, 2);
    ASSERT_EQ(g_mr_src.start_row, 0);
    ASSERT_EQ(g_mr_src.end_row, 1);

    cfr_free(vt);
}

static void test_moverect_il_dl(void)
{
    CfrTerm *vt = make_term(4, 3);
    feed(vt, "AAA\r\nBBB\r\nCCC\r\nDDD");
    feed(vt, "\x1b[2;1H"); /* cursor row 1 */

    g_moverect_calls = 0;
    feed(vt, "\x1b[L"); /* IL 1: rows 1..2 move down to 2..3 */
    ASSERT_EQ(g_moverect_calls, 1);
    ASSERT_EQ(g_mr_dst.start_row, 2);
    ASSERT_EQ(g_mr_dst.end_row, 3);
    ASSERT_EQ(g_mr_src.start_row, 1);
    ASSERT_EQ(g_mr_src.end_row, 2);
    ASSERT_EQ(g_mr_dst.end_col, 2); /* full width */

    feed(vt, "\x1b[2;1H");
    g_moverect_calls = 0;
    feed(vt, "\x1b[M"); /* DL 1: rows 2..3 move up to 1..2 */
    ASSERT_EQ(g_moverect_calls, 1);
    ASSERT_EQ(g_mr_dst.start_row, 1);
    ASSERT_EQ(g_mr_dst.end_row, 2);
    ASSERT_EQ(g_mr_src.start_row, 2);
    ASSERT_EQ(g_mr_src.end_row, 3);

    cfr_free(vt);
}

int main(int argc, char *argv[])
{
    test_parse_args(argc, argv);
    printf("Running coffer parser tests:\n");
    RUN_TEST(test_print_ascii);
    RUN_TEST(test_lf_cr);
    RUN_TEST(test_csi_cup);
    RUN_TEST(test_csi_erase_line);
    RUN_TEST(test_osc_title_bel);
    RUN_TEST(test_osc_title_st);
    RUN_TEST(test_osc_title_split_every_position_bel);
    RUN_TEST(test_osc_title_split_every_position_st);
    RUN_TEST(test_osc_title_line_feed_inside);
    RUN_TEST(test_apc_image_split_every_position_bel);
    RUN_TEST(test_apc_image_split_every_position_st);
    RUN_TEST(test_apc_high_bytes_split_every_position);
    RUN_TEST(test_apc_line_feed_inside);
    RUN_TEST(test_apc_after_osc_split_every_position);
    RUN_TEST(test_osc11_bg_query);
    RUN_TEST(test_osc10_fg_query);
    RUN_TEST(test_osc11_query_bel);
    RUN_TEST(test_osc11_bg_set_and_query);
    RUN_TEST(test_osc10_spec_forms);
    RUN_TEST(test_osc10_component_scaling);
    RUN_TEST(test_osc_color_chain);
    RUN_TEST(test_osc12_cursor_color);
    RUN_TEST(test_osc110_111_reset_to_config);
    RUN_TEST(test_osc_color_bad_spec_ignored);
    RUN_TEST(test_set_color_callback);
    RUN_TEST(test_utf8_basic);
    RUN_TEST(test_utf8_replacement);
    RUN_TEST(test_utf8_aborted_by_ascii);
    RUN_TEST(test_utf8_aborted_by_controls);
    RUN_TEST(test_utf8_aborted_by_escape);
    RUN_TEST(test_utf8_invalid_continuation_restarts);
    RUN_TEST(test_utf8_split_across_writes);
    RUN_TEST(test_osc8_marks_cell);
    RUN_TEST(test_osc8_empty_uri_unlinks);
    RUN_TEST(test_osc8_uri_roundtrip);
    RUN_TEST(test_osc8_dedup);
    RUN_TEST(test_osc8_distinct_uris);
    RUN_TEST(test_osc8_st_terminator);
    RUN_TEST(test_osc8_scrollback_reintern);
    RUN_TEST(test_osc8_cjk_continuation);
    RUN_TEST(test_osc8_id_param_uri_extraction);
    RUN_TEST(test_osc8_id_identity);
    RUN_TEST(test_osc8_id_param_rules);
    RUN_TEST(test_osc8_id_empty_is_no_id);
    RUN_TEST(test_osc8_id_truncated);
    RUN_TEST(test_osc8_id_no_uri_alias);
    RUN_TEST(test_osc8_malformed_ignored);
    RUN_TEST(test_osc8_id_survives_scrollback);
    RUN_TEST(test_osc8_id_cap);
    RUN_TEST(test_osc8_hyperlink_key);
    RUN_TEST(test_osc8_open_link_survives_resize);
    RUN_TEST(test_osc8_open_link_survives_altscreen);
    RUN_TEST(test_osc8_saved_cursor_link_survives_resize);
    RUN_TEST(test_osc8_reset_drops_open_link);
    RUN_TEST(test_csi_sgr_reset);
    RUN_TEST(test_bel);
    RUN_TEST(test_style_intern_dedup);
    RUN_TEST(test_style_intern_many_similar_colors);
    RUN_TEST(test_grapheme_arena_dedup);
    RUN_TEST(test_width_cjk);
    RUN_TEST(test_width_emoji);
    RUN_TEST(test_vs16_widens_ambiguous);
    RUN_TEST(test_combining_mark);
    RUN_TEST(test_regional_indicator_pair);
    RUN_TEST(test_zwj_family);
    RUN_TEST(test_zwj_does_not_overmerge);
    RUN_TEST(test_skin_tone);
    RUN_TEST(test_scrollback_push_read);
    RUN_TEST(test_ris_clears_scrollback);
    RUN_TEST(test_ed3_clears_scrollback);
    RUN_TEST(test_scrollback_grapheme_reintern);
    RUN_TEST(test_send_key_arrow);
    RUN_TEST(test_decckm_arrow);
    RUN_TEST(test_send_text_alt);
    RUN_TEST(test_send_text_ctrl);
    RUN_TEST(test_dsr_cpr);
    RUN_TEST(test_decom_cup);
    RUN_TEST(test_decstbm_invalid_rejected);
    RUN_TEST(test_csi_u_with_intermediate_ignored);
    RUN_TEST(test_decsc_across_lf);
    RUN_TEST(test_tbc_clear_all_then_ht);
    RUN_TEST(test_tbc_clear_at_cursor);
    RUN_TEST(test_cbt_backward_tab);
    RUN_TEST(test_cbt_without_stops);
    RUN_TEST(test_cht_forward_tab);
    RUN_TEST(test_mutt_erase_uses_cbt);
    RUN_TEST(test_osc_title_utf8_with_9c_byte);
    RUN_TEST(test_dec_graphics_g0);
    RUN_TEST(test_dec_graphics_si_so);
    RUN_TEST(test_cf_byte_replay);
    RUN_TEST(test_brick_inline_setup);
    RUN_TEST(test_da1);
    RUN_TEST(test_da2_secondary);
    RUN_TEST(test_da3_tertiary);
    RUN_TEST(test_da_unknown_intermediate_ignored);
    RUN_TEST(test_decrqm_ansi_modes);
    RUN_TEST(test_decrqm_dec_modes);
    RUN_TEST(test_decrqm_dec_fixed_modes);
    RUN_TEST(test_decrqm_altscreen);
    RUN_TEST(test_xtwinops_device_pixels);
    RUN_TEST(test_cell_size_reports_agree);
    RUN_TEST(test_cfr_px_logical);
    RUN_TEST(test_altscreen_save_restore);
    RUN_TEST(test_altscreen_decsc_does_not_clobber_1049);
    RUN_TEST(test_ich_dch);
    RUN_TEST(test_il_dl);
    RUN_TEST(test_sgr_truecolor);
    RUN_TEST(test_sgr_truecolor_colon_form);
    RUN_TEST(test_sgr_truecolor_colon_form_empty_slot);
    RUN_TEST(test_sgr_underline_color_itu);
    RUN_TEST(test_sgr_underline_color_curly_orange);
    RUN_TEST(test_sgr_underline_style_subparam_only);
    RUN_TEST(test_private_csi_m_is_not_sgr);
    RUN_TEST(test_sgr_indexed);
    RUN_TEST(test_reflow_grow);
    RUN_TEST(test_reflow_shrink);
    RUN_TEST(test_reflow_overflow_to_scrollback);
    RUN_TEST(test_reflow_preserves_styles);
    RUN_TEST(test_reflow_disabled);
    RUN_TEST(test_wrap);
    RUN_TEST(test_decawm_default_on);
    RUN_TEST(test_decawm_off_no_wrap);
    RUN_TEST(test_decawm_reenable);
    RUN_TEST(test_decawm_bottom_right_no_scroll);
    RUN_TEST(test_erase_in_line_clears_phantom);
    RUN_TEST(test_decawm_off_wide_at_margin);
    RUN_TEST(test_irm_insert_char);
    RUN_TEST(test_irm_off_restores_replace);
    RUN_TEST(test_irm_insert_into_text);
    RUN_TEST(test_ambiguous_wide);
    RUN_TEST(test_irm_at_right_margin);
    RUN_TEST(test_moverect_scroll);
    RUN_TEST(test_moverect_il_dl);
    TEST_SUMMARY();
}
