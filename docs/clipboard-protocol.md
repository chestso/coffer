# Clipboard protocol (OSC 5522, read side)

This document specifies the subset of kitty's clipboard protocol that coffer
implements: the app asks the terminal to read its clipboard, the terminal
answers in-band through the OSC 5522 channel. The write side (`type=write`,
`wdata`, `walias`) and OSC 52 reads are out of scope; those payloads stay with
the generic `osc` callback.

coffer owns the protocol (mode, request parsing, reply formatting, paste
events); the host owns the clipboard data and the consent policy through four
synchronous callbacks.

## Mode and capability

- `CSI ? 5522 h` / `CSI ? 5522 l` turn paste events on and off
  (`CFR_MODE_CLIPBOARD_EVENTS`, reported through `set_mode`).
- DECRQM `CSI ? 5522 $ p` answers `CSI ? 5522 ; Ps $ y`: `1` set, `2` reset
  when the feature is installed, `0` when it is not.

The feature is **installed** only when the host sets all four clipboard
callbacks on `CfrCallbacks`:

```c
bool  (*clipboard_read_allowed)(const CfrClipboardRead *req, void *user);
char *(*clipboard_mimes)(bool primary, void *user);
void *(*clipboard_data)(const char *mime, bool primary, size_t *len, void *user);
void  (*clipboard_free)(void *p, void *user);
```

Without all four, DECRQM `?5522` answers `0`, DECSET `?5522` is ignored, and a
`type=read` request is passed to the generic `osc` callback untouched.
`cfr_reset_input_state()` and RIS clear the mode and report it to the host: a
program that enabled paste events and died must not leave the terminal sending
events to the shell.

## Read request

An app sends, with `ST` (`ESC \`) or `BEL` as terminator:

```
ESC ] 5522 ; type=read[:id=ID][:loc=primary][:pw=<b64>][:name=<b64>] ; <b64 mimes> ST
```

The body after `5522;` is `metadata ; payload`.

- Metadata is `:`-separated `key=value` tokens; a token without `=` is
  ignored, an unknown key is ignored, and a duplicate key's last value wins.
  `type` must be exactly `read`, otherwise the body goes to the generic `osc`
  callback.
- `id` is plain text; only `[A-Za-z0-9-_+.]` is kept, up to 64 characters, and
  it is echoed in every reply packet.
- `loc=primary` selects the primary selection. Other values are ignored.
- `pw` and `name` are base64 (UTF-8 text, decoded length at most 256 bytes
  each). A request with invalid base64 in `pw` or `name` is ignored.
- The payload is strict RFC 4648 base64 of a space-separated MIME list: the
  standard alphabet with required padding, no whitespace, length a multiple
  of 4. Decoded text must be 1..2048 bytes of printable ASCII `0x21..0x7e`
  and single spaces (no leading, trailing or double space) and at most 16
  words of at most 255 bytes each. A payload of exactly `.` is a list-only
  request. An empty or invalid payload, metadata over 1024 bytes, or a
  payload over 8192 bytes is ignored with no reply (a read has no error
  status).

## Replies

Every packet is `ESC ] 5522 ; type=read:... ST` in metadata order `status`,
`loc` (OK only), `id`, `mime`, `pw`:

```
ESC ] 5522 ; type=read:status=OK[:loc=primary][:id=ID][:pw=<b64>] ST
ESC ] 5522 ; type=read:status=DATA[:id=ID]:mime=<b64 type>[:pw=<b64>] ; <b64 chunk> ST
ESC ] 5522 ; type=read:status=DONE[:id=ID][:pw=<b64>] ST
```

- The request's `pw`, when present, is echoed base64-encoded in every packet.
- `OK`, then the DATA packets, then `DONE`.
- DATA chunks carry at most 4096 raw bytes each; a zero-length type emits no
  DATA. Types the host lacks (or answers with a zero-length buffer) are
  skipped.
- A list-only request answers one type named `.` (`mime=Lg==`) whose data is
  the host's space-separated list plus a trailing `\n`; an empty list sends
  the DATA packet with no `;payload` part.
- Errors replace `OK` with a single packet and no `DONE`: `EPERM` when
  `clipboard_read_allowed` returns false, `ENOSYS` when `clipboard_mimes`
  returns `NULL`. Error packets carry `id` and `pw` like the others.

Each packet is built in one buffer and sent with one `output` callback call,
so a host may write each call atomically. Allocation failure drops the
packet and stops the reply; the app times out.

## Paste events

While the mode is on, the host asks coffer to send a paste event instead of
performing its own paste:

```c
bool cfr_clipboard_paste_event(CfrTerm *vt, bool primary, const char *password);
```

It returns false and emits nothing when the feature is not installed, the
mode is off, `password` is NULL or empty, or `clipboard_mimes` returns NULL.
Otherwise it emits the list reply above as unsolicited packets (no `id`),
with the event's one-time password in all three packets and `loc=primary` on
`OK` when the paste is of the primary selection. The host generates the
password and recognises it in `clipboard_read_allowed` when the app presents
it in its data request.

## Synchronous answer

A read is answered synchronously from the host callbacks: a slow
`clipboard_read_allowed`, `clipboard_mimes` or `clipboard_data` stalls the
parser. All host buffers handed to coffer are released through
`clipboard_free`; the pointers returned by `clipboard_mimes` and
`clipboard_data` are owned by the host until then.
