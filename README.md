# coffer

**Homepage:** <https://chest.so/coffer/>

A standalone virtual terminal engine in C — parser, grid, scrollback, reflow,
charsets, kitty keyboard protocol, sixel, iTerm2 inline, kitty graphics, and
Lottie graphics, ambiguous-width rendering — with no external libraries.
Extracted from [portty](https://github.com/chestso/portty),
where it replaces libvterm.

coffer handles terminal emulation (parsing, grid management, scrollback,
graphics state). The host application (e.g. portty) is responsible for
rendering — font shaping, glyph rasterization, texture upload, and
compositing. See the portty README for renderer-side details.

## What it does

- **VT100 / VT220 / xterm parser** — CSI / OSC / DCS / ESC dispatch, DEC
  modes, scrolling regions, charsets (incl. DEC special graphics line
  drawing), origin mode, tab-stop manipulation (TBC) and tab navigation
  (HT, CHT, CBT).
- **UTF-8 decoding** — malformed and aborted byte sequences are replaced per
  Unicode's substitution of maximal subparts: one U+FFFD per maximal
  ill-formed subsequence, including prefixes aborted by printable ASCII, C0
  controls, DEL, ESC or a new lead byte, so bytes never stitch across a
  control boundary; valid sequences are unchanged.
- **UAX-aware grid** — Unicode #11 East Asian Width and #29 grapheme
  cluster widths computed at insertion time and stored on each cell.
  ZWJ sequences, regional indicators, skin-tone modifiers, and VS16
  emoji presentation all carry the right cell width without
  per-renderer peek-ahead (when a cluster carries both VS16 and VS15,
  the last selector decides). A VS15 (text presentation) request takes
  one cell whenever UTS #51 defines a text glyph for the base — that is
  what the selector is for — and otherwise keeps the base's East Asian
  width (CJK, SMP emoji). An optional `ambiguous_wide` flag renders
  East Asian Ambiguous codepoints (Greek, Cyrillic, box-drawing, etc.)
  as 2 cells for CJK-locale compatibility.
- **Grapheme arena** — full clusters are interned; cells reference them
  by id, so there is no hardcoded codepoint cap (libvterm caps at 6).
  Grapheme breaks follow UAX #29 with UCD-generated tables (EXTEND,
  SPACING_MARK, PREPEND, EXT_PICT); the GB11 ZWJ rule only merges when
  the following codepoint is Extended_Pictographic, so ZWJ sequences no
  longer over-merge and corrupt screens (e.g. mutt's fill pattern).
- **Scrollback** — paged ring buffer; default 1000 lines, configurable.
- **Reflow** — recomputes wrap on resize; preserves cursor row. A logical
  line that straddles the scrollback/grid boundary is rewrapped whole.
- **Synchronized output** — DECSET 2026. While the application is
  mid-frame the damage flush holds the union and reports nothing, so the
  host paints each frame once instead of showing intermediate states.
- **Sixel graphics** — DCS sixel images (`DCS q … ST`) are decoded and
  stored in the engine, anchored to an absolute grid line so they scroll,
  enter scrollback, and clear with the text they sit on. Decode covers
  RLE, RGB and DEC HLS color, P2 transparency, and raster attributes;
  capability is advertised via DA1 (`4`), DECSET 80/1070/8452, and
  XTSMGRAPHICS. The host declares the device cell size with
  `cfr_set_cell_pixels()` and fetches images to draw with
  `cfr_get_images()`. Every client-facing pixel quantity is a device
  pixel — the cell-size and geometry reports carry the physical cell and
  a client's raster is drawn 1:1 — so a canvas sized from the cell-size
  report stays sharp on a scaled display. `cfr_set_content_scale()` feeds
  the one report in iTerm2's points + scale unit,
  `OSC 1337 ; ReportCellSize`.
- **iTerm2 inline images (OSC 1337)** — `OSC 1337 ; File=… ST` sequences
  are parsed and decoded (base64 PNG via stb_image, auto-fetched at
  configure time) and stored through the shared image store with full 8-bit
  alpha. `MultipartFile=` / `FilePart=` / `FileEnd=` chunked transfer
  handles large images through tmux; `width=`/`height=` scaling supports
  cells, pixels, and auto with aspect-ratio preservation. The
  `Capabilities` and `ReportCellSize` queries are answered. An uncompressed
  TIFF fallback decode handles chafa's `-f iterm2` output, which packs
  pixels as TIFF rather than PNG.
- **Kitty graphics protocol** — APC sequences (`ESC _ G … ST`) are routed
  by first byte: `G` → kitty graphics, anything else → Lottie. The core
  actions are implemented: query (`a=q`), transmit (`a=t`/`a=T` in RGBA,
  RGB, and PNG formats), place (`a=p`), and delete (`a=d`, the full
  delete table plus image numbers via `I=`). Chunked and zlib-compressed
  transfers, relative/virtual placements, and animation are supported:
  `a=f` stores frames (rect compose, gaps), `a=a` controls playback
  (current frame, stop/loading/run, loops), and the host advances the
  clock with `cfr_kitty_tick()` / `cfr_kitty_present()` and decides
  pacing from `cfr_kitty_playing_count()`. Placements are exposed to
  the host via
  `cfr_get_image_placements()` / `cfr_get_image_placements_for()`.
- **Shared image store** — sixel, iTerm2, kitty, and Lottie all delegate
  storage to one `image_store.c`: dense record array with swap-remove
  deletion, a spare-buffer pool that recycles same-size frames, and a
  global live-byte budget that evicts the oldest image first. Each
  `CfrImage` carries a `source` field (`IMG_SRC_SIXEL`, `IMG_SRC_LOTTIE`,
  `IMG_SRC_ITERM`, `IMG_SRC_KITTY`) so the renderer can distinguish image
  origins without changing the render path. Pixel buffer dimensions
  (`buf_w`/`buf_h`) are separated from display dimensions, and
  logical-to-physical conversion is centralized in one place, so the
  renderer receives physical pixels with zero per-protocol conversions.
- **Lottie graphics** — APC sequences (`ESC _ … ST`) with base64-encoded JSON
  payloads load, place, and control Lottie animations on the grid. Eight
  commands (load, load-chunk, place, play, pause, stop, seek, delete) manage
  definitions, playback state, and placement tracking. Animations scroll with
  text and are culled by the shared graphics store. The host reads vector
  definitions through `cfr_get_lotties()`, matches generic placements by
  handle, and advances frames with `cfr_lottie_present()`; the frame is a pure
  function of presentation time. `cfr_lottie_active_count()` and
  `cfr_lottie_playing_count()` provide allocation-free counts for adaptive
  scheduling. Rasterization and pixel caches belong to the host, so coffer has
  no vector-graphics dependency and remains useful in headless hosts. A Python
  TUI player ([plotty](https://github.com/chestso/portty/tree/master/contrib/plotty))
  provides interactive playback with keyboard controls for pause, seek,
  speed, opacity, and layer toggling.
- **Dynamic colors (OSC 10/11/12)** — set, query (`?`) and reset
  (`OSC 110/111/112`) for the default foreground, the default background
  and the cursor color, per xterm. `OSC 11 ; ? ST` responds with the
  terminal background as `rgb:RRRR/GGGG/BBBB`, and successive parameters
  chain through the color list (`OSC 10 ; fg ; bg ; cursor`). Image
  viewers such as chafa and viu query the background color before
  encoding to sixel so they can alpha-composite semi-transparent pixels
  against it; without a response, partial transparency was lost. The
  colors are seeded from `CfrConfig` (`.fg_color` / `.bg_color` /
  `.cursor_color`) and read back with `cfr_get_dynamic_color()`.
- **Palette overrides (OSC 4/104)** — set, query (`?`) and reset indexed
  palette entries (0–255) per xterm. Set and query accept the XParseColor
  `rgb:R/G/B` and `#RGB`/`#RRGGBB`/`#RRRRGGGGBBBB` forms and may carry
  several index/spec pairs in one sequence; `OSC 104` resets listed entries
  or, with no parameters, the whole palette. A style stores the palette
  index the application requested, so an override recolors already-written
  text and scrollback on the next repaint; renderers resolve it through
  `cfr_palette_rgb()` or the `cfr_style_fg_rgb()` / `_bg_` / `_ul_`
  helpers. Overrides are global across the alternate screen and reset on
  RIS. `cfr_default_palette_rgb()` still reports the built-in values.
- **Clipboard reads (OSC 5522)** — the read side of kitty's clipboard
  protocol. `DECSET ?5522` enables paste events; `cfr_clipboard_paste_event()`
  sends the app the available type list plus a one-time password instead of
  pasting, and the app fetches one type with an OSC 5522 read request.
  Requests are answered synchronously from four host callbacks
  (`clipboard_read_allowed`, `clipboard_mimes`, `clipboard_data`,
  `clipboard_free`) that own the clipboard data and consent policy; replies
  are `OK`/`DATA`/`DONE` (or `EPERM`/`ENOSYS`), with DATA chunked at 4096
  raw bytes. The feature exists only when all four callbacks are installed;
  otherwise DECRQM `?5522` answers `0` and requests fall through to the
  generic `osc` callback. See [`docs/clipboard-protocol.md`](docs/clipboard-protocol.md).
- **Cursor style (DECSCUSR)** — `CSI Ps SP q` sets the cursor shape
  (block / underline / bar) and its blinking per xterm's Ps table,
  tracked in `CfrCursor.shape` / `.blink`; Ps = 7 restores the initial
  `CfrConfig` style. `CSI ? 12 h/l` (AT&T 610 blink) shares the same
  blink state.
- **Window-size queries (XTWINOPS)** — `CSI 14 t`, `CSI 16 t`, and
  `CSI 18 t` report the text area in pixels, cell size in pixels, and text
  area in character cells respectively, matching xterm responses.
- **Device and mode queries** — `CSI c`, `CSI > c` and `CSI = c` answer
  primary, secondary and tertiary DA (the last with xterm's
  `DCS ! | 00000000 ST` unit-ID reply, not a primary one). `CSI Ps $ p` /
  `CSI ? Ps $ p` (DECRQM) report a mode's state as `CSI Ps ; Pm $ y`:
  1 set, 2 reset, 3 permanently set, 4 permanently reset, 0 unrecognized.
  Modes the engine implements report their live state; KAM/SRM/LNM are
  permanently reset, unconditional grapheme clustering (`?2027`) and
  sixel private color registers (`?1070`) permanently set, and the
  accepted-but-unenforced `?69`/`?1034` permanently reset so a probe does
  not rely on them.
- **Windows ConPTY note:** The system `conhost.exe` VtEngine recognises
  CSI, OSC, and DCS but _not_ APC (`ESC _`), so APC sequences are silently
  dropped and sixel/DCS may be re-serialised (Windows Terminal issue #8389).
  The `coffer` CLI therefore loads the pinned
  `Microsoft.Windows.Console.ConPTY` bundle (`conpty.dll` +
  `OpenConsole.exe`) when it is available. OpenConsole's VtEngine passes
  DCS, APC and unknown OSC through unmodified. OSC 4 and OSC 104 are among
  the sequences that survive: both the bundle and system conhost hand
  palette overrides to coffer untouched, in stream order, and keep indexed
  SGR as an index rather than baking it to RGB, so palette overrides behave
  behind ConPTY exactly as they do on the POSIX path (`test_cfr_palette`
  covers the engine side, `test_conpty_palette` the PTY round trip).
  `PSEUDOCONSOLE_PASSTHROUGH_MODE`
  (`0x8`) is no longer the mechanism: in the 1.25 package that bit means
  `PSEUDOCONSOLE_GLYPH_WIDTH_GRAPHEMES`; passthrough is the default with
  OpenConsole. When the bundle is absent the CLI falls back to system
  conhost and **OSC 5555** (`ESC ] 5555 ; \<payload\> BEL`) remains the
  portable carrier. coffer routes OSC code 5555 to `cfr_apc_dispatch()`,
  which dispatches by first byte (`G` → kitty graphics, else → Lottie), so
  the payload is processed identically regardless of carrier. This mirrors
  how iTerm2's image protocol works on Windows (OSC 1337) — encode image
  data in OSC instead of APC. See `data/conpty/README.md` for the pinned
  version and update procedure.
- **Ambiguous-width rendering** — `CfrConfig.ambiguous_wide` (or
  `cfr_set_ambiguous_wide()` at runtime) treats UAX #11 East Asian
  Ambiguous codepoints as 2 cells wide. The full Ambiguous range table
  is generated from official UCD data via
  `src/scripts/gen_unicode_tables.py`. Default is off; existing
  behavior is unchanged.
- **Damage tracking** — the changed region is accumulated as input is
  parsed; the consumer calls `cfr_damage_flush()` at a controlled time
  (typically once per frame, before rendering) to receive it via the
  `damage` callback and repaint only what changed. A cursor-only move
  (which dirties no grid cell) is folded in — flush damages the old and
  new cursor cells. Grid-content damage and image/overlay damage (sixel,
  kitty, iTerm2, Lottie placements) accumulate on **two separate channels**:
  `damage` carries the grid rect, `image_damage` carries the placement rect.
  A host can thus re-composite an animated image without re-rendering the
  text grid drawn over it.
- **Kitty keyboard protocol** — all five progressive enhancements are
  implemented: 0x1 (Disambiguate), 0x2 (Report event types), 0x4 (Report
  alternate keys), 0x8 (Report all keys as escape codes) and 0x10
  (Report associated text). The flag stack supports push, pop, set
  (`CSI = flags ; mode u`) and query, keeps an independent stack per
  screen, and evicts the oldest entry when a push finds it full.
  `cfr_send_key_event()` carries the event type, so a repeat is `:2` and
  a release `:3` in the modifiers field; without 0x2 a repeat is an
  ordinary press and a release is dropped. `cfr_send_key_code_event()`
  sends a printable key by its unshifted codepoint plus the shifted
  form: the shifted form folds Shift into the legacy byte — under Ctrl
  as well, for any key that is not a lowercase letter, so
  Ctrl+Shift+minus is the 0x1f byte — rides as the
  CSI-u alternate under 0x4, and becomes the associated text under
  0x10 (`CSI 49;2;33u` for Shift+1). 0x8 reports text keys and the
  modifier keys as key events. Disambiguate pulls only the ambiguous
  Ctrl/Alt combinations into CSI-u — a Shift-only text key keeps its
  character — and Report event types moves the modified C0 keys and the
  SS3 arrows/F1-F4 to CSI so the type can ride along; bare Enter, Tab
  and Backspace keep their legacy bytes without 0x8, so a shell stays
  typable after a program dies without popping. The base-layout
  alternate (the third key sub-field) needs a physical-layout keysym
  the host does not yet supply; see FOLLOWUPS.md.
- **Hyperlinks (OSC 8)** — the host retrieves the URI via
  `cfr_cell_get_hyperlink(vt, row, col, …)` and compares links across
  cells with `cfr_cell_hyperlink_key(vt, row, col)`, a stable 64-bit
  identity (the cell's own `hyperlink_id` is page-scoped and only
  meaningful through the accessors). The OSC 8 `id=` parameter is part
  of the identity: per the spec it connects cells only when their URIs
  also match, and an empty id is the same as no id. Ids are capped at
  256 bytes, matching kitty.
- **Zero external dependencies** — libc only (stb_image is a single-file
  header auto-fetched at configure time).
- **Diagnostic logging** — the engine emits warnings for unimplemented
  or malformed sequences via an optional `log` callback at three levels
  (`CFR_LOG_DEBUG`, `CFR_LOG_INFO`, `CFR_LOG_WARN`). Pass `NULL` to
  silence.
- **Script engine** — `include/coffer/script.h` (in `libcoffer.a`, no
  extra dependency) is a line-oriented automation script parser +
  executor (`wait-for`, `send`/`emit`, `assert-*`, `render`, ...).
  Event-loop hosts drive it with `cfr_script_step()`; batch hosts with
  `cfr_script_run_blocking()`. Hosts register UI-specific commands as
  extensions. The `coffer` CLI and portty's `-S` mode share it.
- **UTF-8 display width** — `cfr_utf8_display_width()` computes the
  cell width of a UTF-8 string without a `CfrTerm*`, useful for
  pre-measuring output before writing to the terminal.

For the project status — what is byte-identical to libvterm, accepted
divergences, and the deferred items — see [`FOLLOWUPS.md`](FOLLOWUPS.md).
Design notes for specific features are in [`docs/`](docs/):

- [`docs/lottie-spec.md`](docs/lottie-spec.md) — Lottie APC wire format,
  command vocabulary, state machine, and memory model
- [`docs/ambiguous-width-design.md`](docs/ambiguous-width-design.md) —
  ambiguous-width rendering design
- [`docs/clipboard-protocol.md`](docs/clipboard-protocol.md) — OSC 5522
  clipboard reads: mode, request/reply format, callbacks, paste events

## Memory model

Bounded allocation and a zero-allocation steady-state hot path are explicit
design goals. Concretely:

- **Pluggable allocator.** All heap traffic goes through a `CfrAllocator`
  (malloc/realloc/free function pointers) supplied at `cfr_new()` time.
  Callers can route everything to an arena, a pool, or a tracked allocator
  without patching the library. Pass `NULL` to use libc.
- **Paged grids.** Each `CfrPage` owns a contiguous cell buffer plus a
  per-row flag byte. A terminal has at most two pages live at once (the
  primary grid and, while in altscreen, the alternate). Page allocation
  happens on `cfr_new`, on resize, and on altscreen entry — never from
  `cfr_input_write`.
- **Paged scrollback.** History is a ring of row records over pages of 64
  rows (one width per page), default 1000 lines. Any row is a direct index —
  no walking, no per-reader state — and eviction is row-exact: the ring holds
  at most the configured count and byte budget (default 64 MiB of cell
  storage), and a page is freed when its last row leaves. Allocations happen
  only when a page fills or the ring doubles, so scrollback cell storage is
  bounded by the line count and the byte budget regardless of input; page
  overhead and intern tables sit outside the budget. Lowering the capacity
  evicts immediately.
- **Bounded work.** An operation costs the grid plus a named constant, or
  something linear in what the caller asked for — never the amount of
  history or the length of a line. Reflow pulls back at most 1024 history
  rows of the line straddling the grid boundary (older rows of a longer
  line keep their width and still join), and a double-click scans at most
  4096 cells each way, so a multi-megabyte line in a huge scrollback costs
  the same to resize or select in as a short one. Reads are O(1): a row is
  a direct index, and `const` accessors only read.
- **Per-page interning.** A style intern table keyed by SGR pen and a
  grapheme arena keyed by codepoint sequence both live on the page.
  Cells store a 32-bit `style_id` and 32-bit `grapheme_id`, so repeated
  styles and clusters cost one slot regardless of how many cells use them.
  Single-codepoint clusters use `cp` directly with `grapheme_id == 0` and
  hit the arena zero times. Unlike libvterm's hard-coded 6-codepoint cell
  cap, clusters here are arbitrary length.
- **Hot path.** `cfr_input_write` does no allocation in steady state —
  all hot-path structures (parser scratch, OSC accumulator up to 4 KiB,
  cursor cluster buffer up to 16 codepoints) are inline in `CfrTerm`.
  The OSC/APC accumulators grow on demand (up to a 256 MB sanity cap)
  when a payload exceeds the inline buffer, so large iTerm2 inline image
  sequences (~1 MB from chafa) are no longer silently truncated. The
  intern tables grow geometrically and amortize to zero; the grapheme
  arena reuses existing entries on hash hit.
- **Shared image store.** Decoded images (sixel, iTerm2, kitty, Lottie)
  live in a dense record array (swap-remove deletion, no fragmentation)
  with their pixel buffers drawn from a small best-fit free-list pool, so
  animation that streams same-size frames recycles one buffer instead of
  churning the heap. A global live-byte budget evicts the oldest image
  first (the same order they scroll off), and a per-dimension clamp
  bounds any single image. The store is allocated lazily on the first
  image and freed by `cfr_free`.
- **Lifecycle.** `cfr_new` / `cfr_free` is the only ownership pair the
  consumer manages. `cfr_free` releases every page, intern table, arena,
  tab-stop bitmap, and the shared image store through the same allocator
  that produced them.

`CfrTerm` itself is not internally synchronized; callers own all locking.

## Build and install

Standard GNU autotools workflow:

```sh
./autogen.sh                                # writes ./version, runs autoreconf -fi
./configure --prefix=$HOME/.local
make
make check
make install
```

`configure` auto-fetches the single-file `stb_image.h` header (pinned
commit) into `third_party/stb/` when missing, via `scripts/fetch-stb.sh` —
needed for PNG/JPEG decoding of iTerm2 inline images and kitty graphics.
Requires network access on first configure; the fetched header is
gitignored.

On Windows, use MSYS2 UCRT64 with MinGW-w64 GCC.

### Test suite

`make check` runs a custom test framework (no external test library). Tests
live in `tests/` and link against `libcoffer.a`. Individual tests can be run
selectively:

```sh
make check TESTS='test_cfr_parser test_cfr_keys test_cfr_sixel test_cfr_osc_1337'
```

| Binary                 | Scope                                                                                                                      |
| ---------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| `test_cfr_parser`      | CSI/OSC/ESC/DCS dispatch, cursor, scroll, charsets, DEC modes, DECSC/DECRC, tabs (TBC), OSC 8 hyperlinks, ambiguous-width  |
| `test_cfr_palette`     | OSC 4/104 palette overrides, query replies, damage on change, indexed-style repaint                                        |
| `test_cfr_clipboard`   | OSC 5522 read side: mode/DECRQM, request parsing, OK/DATA/DONE/EPERM/ENOSYS replies, chunking, paste events                |
| `test_cfr_keys`        | Kitty keyboard protocol (all five flags), push/pop/set/query, legacy tables                                                |
| `test_cfr_pty`         | Integration: spawns child on real PTY, pipes output through engine                                                         |
| `test_cfr_sixel`       | Sixel decode, color registers, RLE, placement, scrolling                                                                   |
| `test_cfr_lottie`      | Lottie APC command parsing (load/place/play/pause/stop/seek/delete)                                                        |
| `test_cfr_osc_1337`    | iTerm2 inline images: File= parsing, base64 PNG decode, multipart, scaling, TIFF fallback, Capabilities/ReportCellSize     |
| `test_cfr_image_store` | Shared image store: record lifecycle, buffer pool, eviction, scroll/clear, source enum                                     |
| `test_cfr_graphics`    | Kitty graphics protocol: APC routing, query, transmit (RGBA/RGB/PNG), place, delete, zlib/chunked, animation               |
| `test_cfr_altscreen`   | Altscreen enter/exit, cursor save/restore, content isolation                                                               |
| `test_cfr_sgr`         | SGR styling: bold, italic, underline variants, SGR 21, overline, truecolor, indexed                                        |
| `test_cfr_sync_output` | Synchronized output (2026): damage hold, coalesced frame, cursor fold, cancel/reset escapes                                |
| `test_cfr_wrap_fuzz`   | Differential fuzz for soft wraps: random ops (regions, alt screen, resize/reflow, selector clusters) vs. a naive row model |

`test_cfr_pty` runs on every platform — `forkpty` on POSIX, ConPTY on
Windows — and the ConPTY-only probes inside it print a skip on POSIX. The
Windows jobs also re-run it against system conhost. All tests run on every
push via GitHub Actions. Tags matching `v*` trigger a release job that
builds a dist tarball and publishes it via
`softprops/action-gh-release`.

### Prerequisites

Install [MSYS2](https://www.msys2.org/), then in a UCRT64 shell (`msys2_shell.cmd -ucrt64`):

```sh
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-autotools

# One of these is needed to unpack the pinned Microsoft.Windows.Console.ConPTY
# bundle; configure also accepts python3 if none of the archivers are present.
pacman -S unzip        # or: libarchive (bsdtar)
```

### Building

The recommended way is the helper script, which can be launched from any shell
(git-bash, cmd, PowerShell, or an MSYS2 shell) and re-execs into a real MSYS2
UCRT64 shell so `/ucrt64` is mounted and `$MINGW_PREFIX` resolves correctly.
It assumes the [prerequisites](#prerequisites) above are already installed —
the script never runs `pacman` itself:

```sh
./scripts/build-ucrt64.sh            # autogen + configure + make + check
./scripts/build-ucrt64.sh --install  # build, then make install
./scripts/build-ucrt64.sh --no-check # build only, skip make check (faster iteration)
```

Extra args are forwarded to `configure`:

```sh
./scripts/build-ucrt64.sh --enable-release
```

The same script builds Windows arm64 in an MSYS2 CLANGARM64 shell; set the
environment selector and it re-execs into the right one:

```sh
COFFER_MSYS2_ENV=CLANGARM64 ./scripts/build-ucrt64.sh
```

To build manually inside an MSYS2 UCRT64 shell:

```sh
./autogen.sh
mkdir build && cd build
../configure --prefix="$MINGW_PREFIX"
make -j$(nproc)
make check                                  # PTY tests use the bundled ConPTY
make install
```

Configure fetches `data/conpty/<arch>/` automatically when the pinned
`conpty.dll` + `OpenConsole.exe` bundle is missing; `make fetch-conpty`
does the same explicitly. `--with-conpty=system` builds without the bundle,
and `--with-conpty=bundled` makes a missing bundle a hard error.
`make verify-conpty` checks the fetched bundle for the host architecture
(PE machine type, `SHA256SUMS`, pinned version); `make dist` runs the same
check for x64, arm64 and x86 before packaging.

> Note: building from outside an MSYS2 UCRT64 shell (e.g. plain git-bash) with
> `--prefix="$MINGW_PREFIX"` fails because `/ucrt64` is not mounted and
> `$MINGW_PREFIX` is empty, which makes autotools reject the backslash-bearing
> Windows path as an "unsafe srcdir". Use `./scripts/build-ucrt64.sh`, which
> re-execs into the correct shell first.

### `autoreconf` fails on scoop-installed MSYS2 (sh workaround)

On some MSYS2 installs (notably scoop-managed), `/usr/bin/sh` and
`/usr/bin/bash` are the same binary. When bash is invoked as `sh` — as
`libtoolize` does via `#!/usr/bin/env sh` — its POSIX-mode `test -d` builtin
intermittently fails to see `/ucrt64` paths (a mount-table visibility race),
aborting `autoreconf` with:

```
libtoolize: error: $pkgauxdir is not a directory: '/ucrt64/share/libtool/build-aux'
```

`build-ucrt64.sh` applies the workaround automatically (shadowing `sh` with a
bash copy earlier on `PATH`). It also sanitizes `ACLOCAL_PATH` — which arrives
as a Windows-style value (backslashes, `;` separators) when the script is
re-execed from a Windows parent — converting it to POSIX paths so `aclocal`
can stat them. Both fixes happen before `autogen.sh` runs.

To do the `sh` workaround manually before running `autogen.sh`:

```sh
FIXSH=$(mktemp -d /tmp/coffer-fixsh.XXXXXX)
cp /usr/bin/bash "$FIXSH/sh"
export PATH="$FIXSH:$PATH"
./autogen.sh          # now succeeds
rm -rf "$FIXSH"
```

Build mode flags for `./configure` (all platforms):

| Flag               | Effect                                                                |
| ------------------ | --------------------------------------------------------------------- |
| _(default)_        | ASan + UBSan on POSIX; unsanitized debug (`-O1 -g3`) on Windows/MinGW |
| `--enable-debug`   | Unsanitized debug (`-O0 -g3`)                                         |
| `--enable-release` | Optimized (`-O3 -DNDEBUG`)                                            |

Every mode adds `-Wconversion -Wsign-conversion` with the matching
`-Werror=` flags, so an implicit narrowing or sign conversion fails the
build (and therefore `make check`). The vendored
`third_party/stb/stb_image.h` is included with `-isystem` and is exempt.

Optional targets:

```sh
make format       # clang-format on src/, include/, tests/; dprint on *.md
make bear         # produce compile_commands.json for clangd
make distcheck    # build, test, and verify the dist tarball is self-contained
```

### Regenerating Unicode tables

The width and grapheme-break interval tables are UCD-derived and live in
the generated `src/unicode_tables.h`. To regenerate and commit them when
the target Unicode version moves:

```sh
python3 src/scripts/gen_unicode_tables.py --out src/unicode_tables.h
```

The script downloads the required UCD files (EastAsianWidth.txt,
GraphemeBreakProperty.txt, emoji-data.txt, DerivedCoreProperties.txt)
automatically from `www.unicode.org` into memory. To use a local UCD
directory instead:

```sh
python3 src/scripts/gen_unicode_tables.py --ucd /path/to/UCD --out src/unicode_tables.h
```

The header is data-only — sorted `{lo, hi}` ranges plus a `<NAME>_LEN`
macro per table, nothing but `<stdint.h>` — and carries a provenance
banner: the Unicode version and SHA-256 of every UCD file, the SHA-256 of
the generator, and the exact command that produced it. All the width and
grapheme logic stays in `src/width.c`, which includes the header; the
`--prefix`/`--type` flags let another project vendor the same tables under
its own names (nacre keeps such a copy so it stays free of any dependency
on coffer). Never hand-edit the generated header.

### Regenerating the emoji ZWJ sequence fixture

`tests/zwj_sequences.h` holds every `RGI_Emoji_ZWJ_Sequence` from
`emoji-zwj-sequences.txt`; `tests/test_cfr_zwj.c` walks all of them and
asserts each one clusters into a single 2-cell cell. To regenerate and
commit the fixture when the target Emoji version moves:

```sh
python3 src/scripts/gen_zwj_sequences.py --out tests/zwj_sequences.h
```

The script downloads the file from `www.unicode.org` into memory. To use a
local copy instead:

```sh
python3 src/scripts/gen_zwj_sequences.py --ucd /path/to/emoji --out tests/zwj_sequences.h
```

The header is data-only — one sequence per line, space-separated, with ZWJ
and the variation selectors escaped as `\uXXXX` so the joiners stay visible
— and carries the same provenance banner as `unicode_tables.h`: the Emoji
version, the SHA-256 of the data file and of the generator, and the exact
command that produced it. Never hand-edit it.

## coffer (CLI)

A headless PTY inspector built alongside the library (`src/coffer.c`) that
spawns a child process on a real PTY, pipes its output through the coffer
engine, and renders the resulting grid as text. Useful for testing how
coffer interprets real-world terminal output without a renderer.

Features include script-driven testing (`-f`/`--script FILE` with `wait`,
`wait-for`, `send`/`sendln`, `raw`, `emit`/`emit-raw`, `assert-contains`,
`assert-not-contains`, `await-exit`/`assert-exit`, `resize`, `render`,
`cursor`, `dump-sixel`, `dump-kbd`, `quit` commands), replay of a capture
with no child (`--feed FILE`), raw PTY capture (`-o`/`--output FILE`),
cell data inspection (`-d`/`--cell-data`), kitty keyboard protocol
introspection (`-k`/`--kbd-data`), specific row dumping
(`-s`/`--show-row`), and a machine-readable flag listing (`--help-spec`).
A man page (`src/coffer.1`) is installed with `make install`.
Cross-platform: ConPTY on Windows, `forkpty` on POSIX.

See [`docs/coffer-cli.md`](docs/coffer-cli.md) for full usage details.

## Linking

```sh
cc app.c $(pkg-config --cflags --libs coffer)
```

`coffer.pc` installs to `${libdir}/pkgconfig/`.

## Minimal usage

```c
#include <coffer/coffer.h>
#include <stdio.h>

int main(void)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 24;
    cfg.cols = 80;
    cfg.cell_w_px = 8;
    cfg.cell_h_px = 16;
    CfrTerm *vt = cfr_new(&cfg);

    const char *bytes = "hello\033[31m world\033[0m\n";
    cfr_input_write(vt, (const uint8_t *)bytes, strlen(bytes));

    int rows, cols;
    cfr_get_dimensions(vt, &rows, &cols);
    for (int c = 0; c < cols; c++) {
        const CfrCell *cell = cfr_get_cell(vt, 0, c);
        if (!cell || cell->width == 0) continue;
        putchar(cell->cp ? (int)cell->cp : ' ');
    }
    putchar('\n');

    cfr_free(vt);
    return 0;
}
```

The full API is in [`include/coffer/coffer.h`](include/coffer/coffer.h).

## Attribution

The default 16-color ANSI palette is [Dracula](https://draculatheme.com) (per the [official spec](https://draculatheme.com/spec)). The default terminal background is pitch-black (`#000000`), separate from the palette's AnsiBlack. An application can override any entry at run time with OSC 4; `cfr_default_palette_rgb()` keeps reporting these built-in values.

Embedded third-party code:

- [stb](https://github.com/nothings/stb) — Sean Barrett's single-header
  `stb_image.h` (auto-fetched at configure time), used for PNG/JPEG
  decoding of iTerm2 inline images and kitty graphics.
- Bjoern Hoehrmann's table-driven
  [UTF-8 decoder](https://bjoern.hoehrmann.de/utf-8/decoder/dfa/),
  used for decoding printable bytes in the GROUND state.

## License

MIT. See [`COPYING`](COPYING).
