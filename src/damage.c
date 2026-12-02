/*
 * coffer — damage rectangle accumulator.
 *
 * The VT layer tracks two rectangular unions since the last flush: grid
 * content (`damage`) and image/overlay placement pixels (`image_damage`).
 * Keeping them separate lets a host re-composite an animated image without
 * re-rendering the text grid drawn over it. Backends call cfr_damage_flush()
 * (typically just before rendering) to drain both via the callbacks.
 */

#include "coffer_internal.h"

static void union_rect(CfrRect *acc, CfrRect r)
{
    if (r.start_row < acc->start_row)
        acc->start_row = r.start_row;
    if (r.start_col < acc->start_col)
        acc->start_col = r.start_col;
    if (r.end_row > acc->end_row)
        acc->end_row = r.end_row;
    if (r.end_col > acc->end_col)
        acc->end_col = r.end_col;
}

static void damage_span(CfrRect *acc, bool *dirty, int start_row,
                        int start_col, int end_row, int end_col)
{
    CfrRect r = { start_row, start_col, end_row, end_col };
    if (!*dirty) {
        *acc = r;
        *dirty = true;
    } else {
        union_rect(acc, r);
    }
}

void cfr_damage_span(CfrTerm *vt, int start_row, int start_col, int end_row,
                     int end_col)
{
    damage_span(&vt->damage, &vt->damage_dirty, start_row, start_col, end_row,
                end_col);
}

void cfr_damage_cell(CfrTerm *vt, int row, int col)
{
    cfr_damage_span(vt, row, col, row, col);
}

void cfr_damage_row(CfrTerm *vt, int row)
{
    cfr_damage_span(vt, row, 0, row, vt->cols - 1);
}

void cfr_damage_all(CfrTerm *vt)
{
    CfrRect r = { 0, 0, vt->rows - 1, vt->cols - 1 };
    vt->damage = r;
    vt->damage_dirty = true;
}

void cfr_damage_image_span(CfrTerm *vt, int start_row, int start_col,
                           int end_row, int end_col)
{
    damage_span(&vt->image_damage, &vt->image_damage_dirty, start_row,
                start_col, end_row, end_col);
}

void cfr_damage_image_row(CfrTerm *vt, int row)
{
    cfr_damage_image_span(vt, row, 0, row, vt->cols - 1);
}

/* The cursor's physical column — the logical column can be `cols`
 * (the deferred-wrap phantom), which must stay out of the damage rect. */
static int cursor_col_clamped(const CfrTerm *vt)
{
    return vt->cursor.col >= vt->cols ? vt->cols - 1 : vt->cursor.col;
}

void cfr_damage_cursor(CfrTerm *vt)
{
    cfr_damage_cell(vt, vt->cursor.row, cursor_col_clamped(vt));
}

void cfr_damage_flush(CfrTerm *vt)
{
    /* Synchronized output (mode 2026): the application is mid-frame.
     * Report nothing and keep accumulating — one callback covers the
     * whole frame, delivered after the end marker (or after the host
     * times out and calls cfr_sync_output_cancel()). The cursor snapshot
     * below is deliberately skipped too: a move made inside the frame
     * folds into the union at delivery instead of being reported (and
     * lost) halfway through. */
    if (vt->modes[CFR_MODE_SYNC_OUTPUT])
        return;

    /* A cursor-only move (CUP, arrows) changes no grid cell and emits no
     * damage. Fold it in by dirtying the old and new cursor cells so the
     * consumer repaints both — matching how Alacritty damages the cursor at
     * flush time. The cursor lives in the grid layer, so this is content
     * damage, not image damage. */
    int cur_col = cursor_col_clamped(vt);
    if (vt->cursor.row != vt->dmg_cursor_row ||
        cur_col != vt->dmg_cursor_col ||
        vt->cursor.visible != vt->dmg_cursor_visible) {
        cfr_damage_cell(vt, vt->dmg_cursor_row, vt->dmg_cursor_col);
        cfr_damage_cell(vt, vt->cursor.row, cur_col);
        vt->dmg_cursor_row = vt->cursor.row;
        vt->dmg_cursor_col = cur_col;
        vt->dmg_cursor_visible = vt->cursor.visible;
    }

    if (vt->damage_dirty) {
        if (vt->callbacks.damage)
            vt->callbacks.damage(vt->damage, vt->callback_user);
        vt->damage_dirty = false;
    }
    if (vt->image_damage_dirty) {
        if (vt->callbacks.image_damage)
            vt->callbacks.image_damage(vt->image_damage, vt->callback_user);
        vt->image_damage_dirty = false;
    }
}
