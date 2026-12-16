/*
 * coffer — clipboard reads (OSC 5522, read side).
 *
 * The host owns the clipboard data and the consent policy; coffer only
 * parses requests and formats replies. The feature is installed when all
 * four clipboard callbacks are present on the terminal.
 */

#include "coffer_internal.h"

bool cfr_clipboard_installed(const CfrTerm *vt)
{
    return vt && vt->callbacks.clipboard_read_allowed &&
           vt->callbacks.clipboard_mimes && vt->callbacks.clipboard_data &&
           vt->callbacks.clipboard_free;
}
