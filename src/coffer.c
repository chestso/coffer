/*
 * coffer — headless PTY inspector for the coffer VT engine.
 *
 * Spawns a child process on a PTY (forkpty on POSIX, ConPTY on
 * Windows), pipes its output through coffer, and renders the
 * resulting grid as plain text. Optional features:
 *   - Scripted input with timing via -f script file
 *   - Save raw PTY output for offline replay
 *   - Dump individual rows or raw cell data
 *   - Assert grid contents for CI
 *
 * The coffer output callback is wired back to the PTY so that
 * terminal queries (DA, DSR, kitty keyboard) receive proper replies.
 * This allows interactive TUI applications (helix, mudlark,
 * etc.) to render correctly without a real terminal emulator.
 */

#define _GNU_SOURCE
#include "config.h"
#include <coffer/coffer.h>
#include <coffer/script.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pty_internal.h"

#define CLIP_MAX_ENTRIES 16
#define CLIP_MAX_BYTES   ((size_t)16 * 1024u * 1024u)

#ifdef _WIN32
#include <wchar.h>
#include <windows.h>
#else
#include <poll.h>
#include <time.h>
#include <unistd.h>
#endif

/* ================================================================ */
/* Flag system                                                      */
/* ================================================================ */

typedef struct
{
    const char *name;  /* e.g. "--rows" or "-r" */
    const char *alias; /* short alias, may be NULL */
    int takes_value;   /* 1 if flag takes a value, 0 if boolean */
    const char *param; /* value placeholder for help (e.g. "ROWS"), NULL if boolean */
    const char *desc;  /* help description */
} FlagDef;

static const FlagDef OPTIONS[] = {
    { "--rows", "-r", 1, "ROWS", "Terminal rows (default: 24)" },
    { "--cols", "-c", 1, "COLS", "Terminal columns (default: 80)" },
    { "--wait", "-w", 1, "SEC", "Initial wait before script (default: 3)" },
    { "--script", "-f", 1, "FILE", "Script file to execute" },
    { "--output", "-o", 1, "FILE", "Save raw PTY output to file" },
    { "--show-row", "-s", 1, "ROW", "Dump specific row (repeatable)" },
    { "--cell-data", "-d", 0, NULL, "Dump raw cell data alongside text" },
    { "--style-data", "-S", 0, NULL, "Dump style info (underline, colors)" },
    { "--quiet", "-q", 0, NULL, "Only dump specified rows" },
    { "--kbd-data", "-k", 0, NULL,
      "Dump the kitty keyboard protocol state with the final dump" },
    { "--feed", NULL, 1, "FILE",
      "Feed FILE's bytes into the VT as terminal output before the "
      "script (no child is spawned unless a command follows --)" },
    { "--env", NULL, 1, "KEY=VAL",
      "Set a child env var (repeatable; applied after the built-ins; "
      "an empty value unsets it)" },
    { "--clipboard", NULL, 1, "MIME=FILE",
      "Serve MIME from FILE as the clipboard (repeatable, up to 16)" },
    { "--clipboard-primary", NULL, 1, "MIME=FILE",
      "Serve MIME from FILE as the primary selection (repeatable, up to 16)" },
    { "--conpty", NULL, 1, "MODE",
      "Windows ConPTY backend: auto (default), bundled, or system" },
    { "--conpty-dir", NULL, 1, "DIR",
      "Directory containing conpty.dll and OpenConsole.exe" },
    { "--conpty-info", NULL, 0, NULL,
      "Print the selected ConPTY backend and exit" },
    { "--verbose", "-v", 0, NULL,
      "Log the PTY backend, child command and other diagnostics" },
    { "--version", "-V", 0, NULL, "Show the version and exit" },
    { "--help", "-h", 0, NULL, "Show this help" },
    { "--help-spec", NULL, 0, NULL,
      "Emit a machine-readable flag + command listing and exit" },
    { NULL, NULL, 0, NULL, NULL }
};

/* Script vocabulary comes from the engine's registry
 * (cfr_script_commands) — --help-spec prints it as machine-readable
 * CMD lines, --help as the human listing. A driver that needs
 * `wait-for` greps the spec for "CMD\twait-for" instead of guessing
 * from a version number. */

/* Host extension commands the CLI registers with the script engine;
 * listed alongside the core vocabulary by --help and --help-spec. */
static const CfrScriptCmdDef CLI_EXT_COMMANDS[] = {
    { "paste-event", "[primary]",
      "Send an OSC 5522 clipboard paste event (primary: primary selection)" },
    { NULL, NULL, NULL }
};
static const char *const CLI_EXT_NAMES[] = { "paste-event", NULL };

static int matches_flag(const char *arg, const FlagDef *def)
{
    return (strcmp(arg, def->name) == 0) ||
           (def->alias && strcmp(arg, def->alias) == 0);
}

static int find_flag(const char *arg)
{
    for (int i = 0; OPTIONS[i].name; i++) {
        if (matches_flag(arg, &OPTIONS[i]))
            return i;
    }
    return -1;
}

/* ================================================================ */
/* Help system                                                      */
/* ================================================================ */

static void print_help(void)
{
    printf("coffer — headless PTY inspector for the coffer VT engine\n\n");
    printf("Usage: coffer [options] [-- command args...]\n\n");
    printf("Spawn a child process on a pseudo-terminal, pipe its output\n"
           "through coffer, and render the resulting grid as plain text.\n\n");
    printf("Options:\n");
    for (int i = 0; OPTIONS[i].name; i++) {
        char label[64];
        if (OPTIONS[i].alias && OPTIONS[i].param)
            snprintf(label, sizeof(label), "%s, %s %s",
                     OPTIONS[i].name, OPTIONS[i].alias, OPTIONS[i].param);
        else if (OPTIONS[i].alias)
            snprintf(label, sizeof(label), "%s, %s",
                     OPTIONS[i].name, OPTIONS[i].alias);
        else if (OPTIONS[i].param)
            snprintf(label, sizeof(label), "%s %s",
                     OPTIONS[i].name, OPTIONS[i].param);
        else
            snprintf(label, sizeof(label), "%s",
                     OPTIONS[i].name);
        printf("  %-22s  %s\n", label, OPTIONS[i].desc);
    }
    printf("\nScript file commands (via --script):\n");
    size_t n_cmds = 0;
    const CfrScriptCmdDef *cmds = cfr_script_commands(&n_cmds);
    for (size_t i = 0; i < n_cmds; i++) {
        char label[80];
        if (cmds[i].args)
            snprintf(label, sizeof(label), "%s %s", cmds[i].name,
                     cmds[i].args);
        else
            snprintf(label, sizeof(label), "%s", cmds[i].name);
        printf("  %-30s  %s\n", label, cmds[i].desc);
    }
    for (size_t i = 0; CLI_EXT_COMMANDS[i].name; i++) {
        char label[80];
        if (CLI_EXT_COMMANDS[i].args)
            snprintf(label, sizeof(label), "%s %s", CLI_EXT_COMMANDS[i].name,
                     CLI_EXT_COMMANDS[i].args);
        else
            snprintf(label, sizeof(label), "%s", CLI_EXT_COMMANDS[i].name);
        printf("  %-30s  %s\n", label, CLI_EXT_COMMANDS[i].desc);
    }
    printf("\n  send/raw write to the PTY INPUT (the child's stdin), never to\n"
           "  coffer's parser. To emit escape sequences the terminal processes,\n"
           "  have the child print them (e.g. printf '\\033[?12l').\n"
           "  assert-* and wait-for search the UNIFIED buffer: scrollback\n"
           "  (oldest first) then the visible rows.\n");
    printf("\nExamples:\n");
    printf("  coffer -- bash -l\n");
    printf("  coffer -c 68 -r 20 -w 5 -- htop\n");
    printf("  coffer -r 24 -c 80 -f test.script -- mudlark carrionfields.net 4449\n");
    printf("\nRun 'coffer --help-spec' for machine-readable flag listing.\n");
}

/* One line, `name version`, so `coffer --version | awk '{print $2}'`
 * works without parsing a banner. PACKAGE_VERSION is the recomputed
 * version configure wrote into config.h (see configure.ac). */
static void print_version(void)
{
    printf("coffer %s\n", PACKAGE_VERSION);
}

static void print_help_spec(void)
{
    for (int i = 0; OPTIONS[i].name; i++) {
        const char *alias = OPTIONS[i].alias ? OPTIONS[i].alias : "-";
        const char *param = OPTIONS[i].param ? OPTIONS[i].param : "-";
        printf("FLAG\t%s\t%s\t%d\t%s\t%s\n",
               OPTIONS[i].name, alias, OPTIONS[i].takes_value,
               param, OPTIONS[i].desc);
    }
    size_t n_cmds = 0;
    const CfrScriptCmdDef *cmds = cfr_script_commands(&n_cmds);
    for (size_t i = 0; i < n_cmds; i++) {
        const char *args = cmds[i].args ? cmds[i].args : "-";
        printf("CMD\t%s\t%s\t%s\n", cmds[i].name, args, cmds[i].desc);
    }
    for (size_t i = 0; CLI_EXT_COMMANDS[i].name; i++) {
        const char *args =
            CLI_EXT_COMMANDS[i].args ? CLI_EXT_COMMANDS[i].args : "-";
        printf("CMD\t%s\t%s\t%s\n", CLI_EXT_COMMANDS[i].name, args,
               CLI_EXT_COMMANDS[i].desc);
    }
}

/* ================================================================ */
/* ConPTY backend selection (Windows)                               */
/* ================================================================ */

static int setup_conpty(const char *mode_name, const char *dir, int verbose)
{
    if (strcmp(mode_name, "auto") != 0 &&
        strcmp(mode_name, "bundled") != 0 &&
        strcmp(mode_name, "system") != 0) {
        fprintf(stderr, "Error: --conpty must be auto, bundled or system\n");
        return -1;
    }

#ifdef _WIN32
    CfrConptyMode mode = CFR_CONPTY_AUTO;
    if (strcmp(mode_name, "bundled") == 0)
        mode = CFR_CONPTY_BUNDLED;
    else if (strcmp(mode_name, "system") == 0)
        mode = CFR_CONPTY_SYSTEM;

    pty_set_verbose(verbose);
    if (pty_set_conpty(mode, dir) != 0) {
        fprintf(stderr, "Error: %s\n", pty_conpty_error());
        return -1;
    }
    if (verbose) {
        if (strcmp(pty_conpty_backend(), "bundled") == 0) {
            fprintf(stderr, "coffer: ConPTY backend: bundled %s\n",
                    pty_conpty_version() ? pty_conpty_version() : "");
            fprintf(stderr, "coffer: conpty.dll: %s (%s)\n",
                    pty_conpty_dll_path() ? pty_conpty_dll_path() : "?",
                    pty_conpty_dll_version() ? pty_conpty_dll_version() : "?");
            fprintf(stderr, "coffer: OpenConsole.exe: %s (%s)\n",
                    pty_conpty_host_path() ? pty_conpty_host_path() : "?",
                    pty_conpty_host_version() ? pty_conpty_host_version()
                                              : "?");
        } else {
            fprintf(stderr,
                    "coffer: ConPTY backend: system conhost.exe"
                    " (DCS/APC may be stripped)\n");
        }
    }
#else
    (void)dir;
    (void)verbose;
#endif
    return 0;
}

static void print_conpty_info(void)
{
#ifdef _WIN32
    printf("backend=%s\n", pty_conpty_backend());
    printf("version=%s\n", pty_conpty_version() ? pty_conpty_version() : "?");
    printf("dll=%s\n", pty_conpty_dll_path() ? pty_conpty_dll_path() : "");
    printf("dll_version=%s\n",
           pty_conpty_dll_version() ? pty_conpty_dll_version() : "");
    printf("openconsole=%s\n",
           pty_conpty_host_path() ? pty_conpty_host_path() : "");
    printf("openconsole_version=%s\n",
           pty_conpty_host_version() ? pty_conpty_host_version() : "");
    printf("passthrough=%s\n", pty_conpty_has_openconsole() ? "yes" : "no");
#else
    printf("backend=system\n");
    printf("version=forkpty\n");
    printf("passthrough=no\n");
#endif
}

/* ================================================================ */
/* Time                                                             */
/* ================================================================ */

static double now_sec(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq;
    static int initialized;
    if (!initialized) {
        QueryPerformanceFrequency(&freq);
        initialized = 1;
    }
    LARGE_INTEGER count;
    QueryPerformanceCounter(&count);
    return (double)count.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

/* ================================================================ */
/* Drain PTY into coffer                                            */
/* ================================================================ */

static PtyCtx *g_pty;
static FILE *g_raw_out;

static void cb_output(const uint8_t *bytes, size_t len, void *user)
{
    (void)user;
    if (g_pty)
        pty_write(g_pty, (const char *)bytes, len);
}

static void drain(CfrTerm *vt, PtyCtx *pty, double timeout_sec)
{
    char buf[65536];
    double deadline = now_sec() + timeout_sec;

    while (now_sec() < deadline) {
        double remaining = deadline - now_sec();
        if (remaining <= 0)
            break;

#ifdef _WIN32
        HANDLE data_ev = (HANDLE)pty_get_data_event(pty);
        if (!data_ev || data_ev == INVALID_HANDLE_VALUE)
            break;

        DWORD wait_ms = (DWORD)(remaining * 1000);
        DWORD r = WaitForSingleObject(data_ev, wait_ms);

        if (r == WAIT_FAILED || r == WAIT_TIMEOUT)
            break;

        /* Reader thread signaled — drain all available data */
        ssize_t n;
        while ((n = pty_read(pty, buf, sizeof(buf))) > 0) {
            if (g_raw_out) {
                fwrite(buf, 1, (size_t)n, g_raw_out);
                fflush(g_raw_out);
            }
            cfr_input_write(vt, (const uint8_t *)buf, (size_t)n);
        }

        if (pty_is_eof(pty))
            break;
#else
        int fd = pty_get_fd(pty);
        if (fd < 0)
            break;

        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int wait_ms = (int)(remaining * 1000);
        if (wait_ms <= 0)
            wait_ms = 1;
        int r = poll(&pfd, 1, wait_ms);
        if (r <= 0)
            break;
        if (pfd.revents & POLLIN) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0)
                break;
            if (g_raw_out) {
                fwrite(buf, 1, (size_t)n, g_raw_out);
                fflush(g_raw_out);
            }
            cfr_input_write(vt, (const uint8_t *)buf, (size_t)n);
        }
        if (pfd.revents & (POLLHUP | POLLERR))
            break;
#endif
    }
}

/* ================================================================ */
/* Script engine host hooks                                           */
/* ================================================================ */

typedef struct
{
    char *mime;
    uint8_t *data;
    size_t len;
} ClipEntry;

typedef struct
{
    CfrTerm *vt;
    PtyCtx *pty;

    ClipEntry clip[CLIP_MAX_ENTRIES];
    int n_clip;
    ClipEntry clip_primary[CLIP_MAX_ENTRIES];
    int n_clip_primary;

    /* One-time password for the last `paste-event` command. A
     * counter-derived string, not a secret: this is a test tool. */
    int otp_counter;
    int otp_valid;
    char otp[64];
} HostCtx;

static void host_pty_write(void *ud, const char *data, size_t len)
{
    HostCtx *hc = ud;
    pty_write(hc->pty, data, len);
}

static void host_emit(void *ud, const char *data, size_t len)
{
    HostCtx *hc = ud;
    cfr_input_write(hc->vt, (const uint8_t *)data, len);
}

static int host_poll_exit(void *ud, int *status)
{
    HostCtx *hc = ud;
    return pty_poll_exit(hc->pty, status);
}

static int host_resize(void *ud, int cols, int rows)
{
    HostCtx *hc = ud;
    if (!hc->pty)
        return -1;
    /* TIOCSWINSZ on the slave (SIGWINCHes the child), then the grid. */
    if (pty_resize(hc->pty, rows, cols) != 0)
        return -1;
    cfr_resize(hc->vt, rows, cols);
    return 0;
}

/* Blocking pump: drain the PTY into coffer for up to max_ms. With no
 * child (a --feed run) there is nothing to drain: the wait is the
 * clock's alone. */
static void host_pump(void *ud, uint32_t max_ms)
{
    HostCtx *hc = ud;
    if (!hc->pty) {
#ifdef _WIN32
        Sleep(max_ms);
#else
        struct timespec ts = { (time_t)(max_ms / 1000),
                               (long)(max_ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
#endif
        return;
    }
    drain(hc->vt, hc->pty, max_ms / 1000.0);
}

/* Read `path` whole and feed it into the VT parser as terminal output.
 * The replay is byte-exact and chunked, so a capture of a live session
 * reaches the parser in the same order (its state machine is
 * incremental either way). Returns 0 on success. */
static int feed_file(CfrTerm *vt, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return -1;
    }
    uint8_t buf[65536];
    size_t n;
    int rc = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        cfr_input_write(vt, buf, n);
    if (ferror(f)) {
        perror(path);
        rc = -1;
    }
    fclose(f);
    return rc;
}

/* ================================================================ */
/* Clipboard host (OSC 5522 read side)                                */
/* ================================================================ */

/* Load one `MIME=FILE` clipboard entry. Returns 0 on success; on failure
 * prints a diagnostic and leaves the entry empty. */
static int load_clip_entry(ClipEntry *e, const char *spec, const char *flag)
{
    memset(e, 0, sizeof(*e));
    const char *eq = strchr(spec, '=');
    if (!eq || eq == spec || eq[1] == '\0') {
        fprintf(stderr, "Error: %s expects MIME=FILE\n", flag);
        return -1;
    }
    size_t mlen = (size_t)(eq - spec);
    e->mime = malloc(mlen + 1);
    if (!e->mime) {
        fprintf(stderr, "Error: out of memory\n");
        return -1;
    }
    memcpy(e->mime, spec, mlen);
    e->mime[mlen] = '\0';

    FILE *f = fopen(eq + 1, "rb");
    if (!f) {
        fprintf(stderr, "Error: %s: cannot read '%s': %s\n", flag, eq + 1,
                strerror(errno));
        free(e->mime);
        e->mime = NULL;
        return -1;
    }

    uint8_t buf[65536];
    size_t cap = 0;
    size_t n;
    int failed = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (n > CLIP_MAX_BYTES - e->len) {
            fprintf(stderr, "Error: %s: '%s' exceeds 16 MiB\n", flag, eq + 1);
            failed = 1;
            break;
        }
        if (e->len + n > cap) {
            size_t ncap = cap ? cap : 65536;
            while (ncap < e->len + n)
                ncap *= 2;
            if (ncap > CLIP_MAX_BYTES)
                ncap = CLIP_MAX_BYTES;
            uint8_t *nd = realloc(e->data, ncap);
            if (!nd) {
                fprintf(stderr, "Error: out of memory\n");
                failed = 1;
                break;
            }
            e->data = nd;
            cap = ncap;
        }
        memcpy(e->data + e->len, buf, n);
        e->len += n;
    }
    if (!failed && ferror(f)) {
        fprintf(stderr, "Error: %s: cannot read '%s': %s\n", flag, eq + 1,
                strerror(errno));
        failed = 1;
    }
    fclose(f);
    if (failed) {
        free(e->data);
        free(e->mime);
        memset(e, 0, sizeof(*e));
        return -1;
    }
    return 0;
}

static void free_clip_entries(HostCtx *hc)
{
    for (int i = 0; i < hc->n_clip; i++) {
        free(hc->clip[i].mime);
        free(hc->clip[i].data);
    }
    hc->n_clip = 0;
    for (int i = 0; i < hc->n_clip_primary; i++) {
        free(hc->clip_primary[i].mime);
        free(hc->clip_primary[i].data);
    }
    hc->n_clip_primary = 0;
}

static ClipEntry *clip_entries(HostCtx *hc, bool primary, int *count)
{
    if (primary) {
        *count = hc->n_clip_primary;
        return hc->clip_primary;
    }
    *count = hc->n_clip;
    return hc->clip;
}

static bool host_clipboard_allowed(const CfrClipboardRead *req, void *user)
{
    HostCtx *hc = user;
    /* List requests are always answered. A data request needs the
     * one-time password issued by `paste-event`, and consumes it. The
     * password is a counter-derived string, not a secret: the CLI is a
     * test tool. */
    if (req->list_only)
        return true;
    if (req->password[0] == '\0' || !hc->otp_valid ||
        strcmp(req->password, hc->otp) != 0)
        return false;
    hc->otp_valid = 0;
    hc->otp[0] = '\0';
    return true;
}

static char *host_clipboard_mimes(bool primary, void *user)
{
    HostCtx *hc = user;
    int n = 0;
    ClipEntry *entries = clip_entries(hc, primary, &n);
    if (n == 0)
        return NULL;
    size_t total = 0;
    for (int i = 0; i < n; i++)
        total += strlen(entries[i].mime) + (i ? 1 : 0);
    char *out = malloc(total + 1);
    if (!out)
        return NULL;
    size_t p = 0;
    for (int i = 0; i < n; i++) {
        if (i)
            out[p++] = ' ';
        size_t l = strlen(entries[i].mime);
        memcpy(out + p, entries[i].mime, l);
        p += l;
    }
    out[p] = '\0';
    return out;
}

static void *host_clipboard_data(const char *mime, bool primary, size_t *len,
                                 void *user)
{
    HostCtx *hc = user;
    int n = 0;
    ClipEntry *entries = clip_entries(hc, primary, &n);
    for (int i = 0; i < n; i++) {
        if (strcmp(entries[i].mime, mime) != 0)
            continue;
        void *copy = malloc(entries[i].len ? entries[i].len : 1);
        if (!copy)
            return NULL;
        if (entries[i].len)
            memcpy(copy, entries[i].data, entries[i].len);
        *len = entries[i].len;
        return copy;
    }
    return NULL;
}

static void host_clipboard_free(void *p, void *user)
{
    (void)user;
    free(p);
}

/* `paste-event [primary]`: issue a one-time password and ask the engine
 * to emit an OSC 5522 paste event. */
static bool host_exec_ext(void *ud, const char *name, const char *args,
                          int line, bool *fatal)
{
    HostCtx *hc = ud;
    *fatal = false;
    if (strcmp(name, "paste-event") != 0) {
        fprintf(stderr, "line %d: unknown extension command '%s'\n", line,
                name);
        *fatal = true;
        return false;
    }
    while (*args == ' ' || *args == '\t')
        args++;
    size_t alen = strlen(args);
    while (alen > 0 &&
           (args[alen - 1] == ' ' || args[alen - 1] == '\t' ||
            args[alen - 1] == '\r'))
        alen--;
    bool primary = false;
    if (alen > 0) {
        if (alen == 7 && strncmp(args, "primary", 7) == 0) {
            primary = true;
        } else {
            fprintf(stderr, "line %d: paste-event takes only 'primary'\n",
                    line);
            *fatal = true;
            return false;
        }
    }
    snprintf(hc->otp, sizeof(hc->otp), "cli-otp-%d", ++hc->otp_counter);
    hc->otp_valid = 1;
    if (!cfr_clipboard_paste_event(hc->vt, primary, hc->otp)) {
        hc->otp_valid = 0;
        fprintf(stderr,
                "line %d: paste-event: not answered (mode off or no "
                "clipboard)\n",
                line);
        *fatal = true;
        return false;
    }
    return true;
}

static int run_script(HostCtx *hc, const char *script_path)
{
    char err[512];
    CfrScript *script = cfr_script_load(script_path, err, sizeof(err),
                                        CLI_EXT_NAMES);
    if (!script) {
        fprintf(stderr, "%s: %s\n", script_path, err);
        return 1;
    }

    CfrScriptHost host = {
        .term = hc->vt,
        /* No child, no PTY side: send/raw warn and skip, await-exit has
         * nothing to await, resize fails. A --feed run is the VT's. */
        .pty_write = hc->pty ? host_pty_write : NULL,
        .emit = host_emit,
        .poll_exit = hc->pty ? host_poll_exit : NULL,
        .resize = hc->pty ? host_resize : NULL,
        .exec_ext = host_exec_ext,
        .ud = hc,
    };
    CfrScriptRun *run = cfr_script_run_new(script, &host);
    if (!run) {
        cfr_script_free(script);
        return 1;
    }
    CfrScriptStatus st = cfr_script_run_blocking(run, host_pump, hc);
    cfr_script_run_free(run);
    cfr_script_free(script);
    return st == CFR_SCRIPT_FAILED ? 1 : 0;
}

/* ================================================================ */
/* Final dump (CLI -s/-d/-S/-q flags)                                 */
/* ================================================================ */

static void dump_one_row_text(CfrTerm *vt, int row)
{
    /* Sized by the row's own width: history can be wider than the grid. */
    size_t cap = cfr_row_text_size(vt, row);
    if (cap == 0)
        cap = 1; /* no such row: prints an empty line */
    char *buf = malloc(cap);
    if (!buf)
        return;
    cfr_row_text(vt, row, buf, cap);
    printf("%2d|%s\n", row, buf);
    free(buf);
}

static void dump_one_row_detail(CfrTerm *vt, int row, int show_cells,
                                int show_styles)
{
    if (show_cells)
        cfr_script_dump(vt, stdout, CFR_SCRIPT_DUMP_CELLS, row, 0, -1);
    if (show_styles)
        cfr_script_dump(vt, stdout, CFR_SCRIPT_DUMP_STYLES, row, 0, 0);
}

static void final_dump(CfrTerm *vt, const int *show_rows, int n_show,
                       int show_cells, int show_styles, int show_kbd,
                       int quiet)
{
    int rows = 0, cols = 0;
    cfr_get_dimensions(vt, &rows, &cols);
    if (show_kbd)
        cfr_script_dump(vt, stdout, CFR_SCRIPT_DUMP_KBD, 0, 0, 0);

    if (quiet && n_show > 0) {
        /* Only the requested rows. */
        for (int i = 0; i < n_show; i++) {
            dump_one_row_text(vt, show_rows[i]);
            dump_one_row_detail(vt, show_rows[i], show_cells, show_styles);
        }
        return;
    }

    cfr_script_dump(vt, stdout, CFR_SCRIPT_DUMP_VISIBLE, 0, 0, 0);
    if (!show_cells && !show_styles)
        return;
    /* Detail for the whole screen, or only for the rows named with
     * --show-row. Those are unified rows, so a negative one addresses
     * the scrollback just as it does in a script. */
    if (n_show > 0) {
        for (int i = 0; i < n_show; i++)
            dump_one_row_detail(vt, show_rows[i], show_cells, show_styles);
        return;
    }
    for (int r = 0; r < rows; r++)
        dump_one_row_detail(vt, r, show_cells, show_styles);
}

/* ================================================================ */
/* Main                                                             */
/* ================================================================ */

int main(int argc, char *argv[])
{
    int rows = 24, cols = 80;
    double initial_wait = 3.0;
    const char *script_path = NULL;
    const char *outfile = NULL;
    const char *feed_path = NULL;
    int show_rows[64];
    int n_show = 0;
    int show_cells = 0, show_styles = 0, show_kbd = 0, quiet = 0;
    const char *envs[64];
    int n_env = 0;
    const char *clip_specs[CLIP_MAX_ENTRIES];
    int n_clip_specs = 0;
    const char *clip_primary_specs[CLIP_MAX_ENTRIES];
    int n_clip_primary_specs = 0;
    const char *conpty_mode = "auto";
    const char *conpty_dir = NULL;
    int conpty_info = 0;
    int verbose = 0;

    int cmd_start = argc;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) {
            cmd_start = i + 1;
            break;
        }
        const char *arg = argv[i];
        int fi = find_flag(arg);

        if (fi < 0) {
            fprintf(stderr, "Unknown option: %s\n", arg);
            fprintf(stderr, "Try 'coffer --help' for more information.\n");
            return 1;
        }

        const FlagDef *f = &OPTIONS[fi];

        if (strcmp(f->name, "--version") == 0) {
            print_version();
            return 0;
        }

        if (strcmp(f->name, "--help") == 0) {
            print_help();
            return 0;
        }

        if (strcmp(f->name, "--help-spec") == 0) {
            print_help_spec();
            return 0;
        }

        if (f->takes_value) {
            if (i + 1 >= cmd_start) {
                fprintf(stderr, "Error: %s requires a value\n", arg);
                return 1;
            }
            const char *val = argv[++i];

            if (strcmp(f->name, "--rows") == 0)
                rows = atoi(val);
            else if (strcmp(f->name, "--cols") == 0)
                cols = atoi(val);
            else if (strcmp(f->name, "--wait") == 0)
                initial_wait = atof(val);
            else if (strcmp(f->name, "--script") == 0)
                script_path = val;
            else if (strcmp(f->name, "--output") == 0)
                outfile = val;
            else if (strcmp(f->name, "--feed") == 0)
                feed_path = val;
            else if (strcmp(f->name, "--show-row") == 0 && n_show < 64)
                show_rows[n_show++] = atoi(val);
            else if (strcmp(f->name, "--env") == 0) {
                if (n_env < 64)
                    envs[n_env++] = val;
                else
                    fprintf(stderr, "Too many --env overrides (max 64)\n");
            } else if (strcmp(f->name, "--clipboard") == 0) {
                if (n_clip_specs < CLIP_MAX_ENTRIES)
                    clip_specs[n_clip_specs++] = val;
                else
                    fprintf(stderr,
                            "Too many --clipboard entries (max 16)\n");
            } else if (strcmp(f->name, "--clipboard-primary") == 0) {
                if (n_clip_primary_specs < CLIP_MAX_ENTRIES)
                    clip_primary_specs[n_clip_primary_specs++] = val;
                else
                    fprintf(stderr,
                            "Too many --clipboard-primary entries (max 16)\n");
            } else if (strcmp(f->name, "--conpty") == 0)
                conpty_mode = val;
            else if (strcmp(f->name, "--conpty-dir") == 0)
                conpty_dir = val;
        } else {
            if (strcmp(f->name, "--cell-data") == 0)
                show_cells = 1;
            else if (strcmp(f->name, "--style-data") == 0)
                show_styles = 1;
            else if (strcmp(f->name, "--kbd-data") == 0)
                show_kbd = 1;
            else if (strcmp(f->name, "--quiet") == 0)
                quiet = 1;
            else if (strcmp(f->name, "--conpty-info") == 0)
                conpty_info = 1;
            else if (strcmp(f->name, "--verbose") == 0)
                verbose = 1;
        }
    }

    if (setup_conpty(conpty_mode, conpty_dir, verbose) != 0)
        return 1;
    if (conpty_info) {
        print_conpty_info();
        return 0;
    }

    HostCtx hc = { 0 };
    for (int i = 0; i < n_clip_specs; i++) {
        if (load_clip_entry(&hc.clip[hc.n_clip], clip_specs[i],
                            "--clipboard") != 0) {
            free_clip_entries(&hc);
            return 2;
        }
        hc.n_clip++;
    }
    for (int i = 0; i < n_clip_primary_specs; i++) {
        if (load_clip_entry(&hc.clip_primary[hc.n_clip_primary],
                            clip_primary_specs[i],
                            "--clipboard-primary") != 0) {
            free_clip_entries(&hc);
            return 2;
        }
        hc.n_clip_primary++;
    }

    char *const *cmd_argv =
        (cmd_start < argc) ? &argv[cmd_start] : NULL;

    if (outfile) {
        g_raw_out = fopen(outfile, "wb");
        if (!g_raw_out)
            perror("fopen");
    }

    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = rows;
    cfg.cols = cols;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    if (!vt) {
        fprintf(stderr, "cfr_new failed\n");
        free_clip_entries(&hc);
        return 1;
    }

    /* A --feed run is a replay: the parser gets the file's bytes and no
     * child is spawned unless the command line asks for one. */
    int spawn = !feed_path || cmd_argv != NULL;

    PtyCtx *pty = NULL;
    if (spawn) {
        pty = pty_spawn(rows, cols, cmd_argv, (char *const *)envs, n_env);
        if (!pty) {
            cfr_free(vt);
            free_clip_entries(&hc);
            return 1;
        }
        g_pty = pty;
    }

    hc.vt = vt;
    hc.pty = pty;

    CfrCallbacks cb = { .output = cb_output };
    if (hc.n_clip > 0 || hc.n_clip_primary > 0) {
        cb.clipboard_read_allowed = host_clipboard_allowed;
        cb.clipboard_mimes = host_clipboard_mimes;
        cb.clipboard_data = host_clipboard_data;
        cb.clipboard_free = host_clipboard_free;
    }
    cfr_set_callbacks(vt, &cb, &hc);

    int rc = 0;
    if (feed_path && feed_file(vt, feed_path) != 0) {
        rc = 1;
    } else if (spawn) {
        fprintf(stderr, "Waiting %.1fs for startup...\n", initial_wait);
        drain(vt, pty, initial_wait);
    }

    if (rc == 0 && script_path)
        rc = run_script(&hc, script_path);

    /* Final dump if no script ran, or the script passed */
    if (rc == 0)
        final_dump(vt, show_rows, n_show, show_cells, show_styles, show_kbd,
                   quiet);

    if (outfile) {
        fclose(g_raw_out);
        fprintf(stderr, "Raw output saved to %s\n", outfile);
    }

    g_pty = NULL;
    if (pty)
        pty_kill(pty);
    cfr_free(vt);
    free_clip_entries(&hc);
    return rc;
}
