/**
 * ui_playlist_view.c -- 待播放列表视图（固定行池 + 状态机窗口重绑定）
 */
#include "ui_playlist_view.h"
#include "theme.h"
#include "ui_font.h"
#include "swipe.h"

static void row_click_cb(lv_event_t *e)
{
    if (swipe_blocks_click()) return;

    pl_view_t *v   = (pl_view_t *)lv_event_get_user_data(e);
    lv_obj_t  *row = lv_event_get_current_target(e);
    if (!v || !v->on_click) return;

    int slot = (int)(intptr_t)lv_obj_get_user_data(row);
    int n    = playlist_count();
    if (slot < 0 || slot >= n) return;

    v->on_click(playlist_lo() + slot);
}

static void box_scroll_cb(lv_event_t *e)
{
    pl_view_t *v = (pl_view_t *)lv_event_get_user_data(e);
    if (!v || v->syncing || playlist_count() <= 0) return;

    if (lv_obj_get_scroll_bottom(v->box) <= v->stride * 2) playlist_request_append();
    if (lv_obj_get_scroll_y(v->box) <= v->stride * 2 && playlist_lo() > playlist_first()) {
        playlist_request_prepend();
    }
}

void pl_view_init(pl_view_t *v, lv_obj_t *parent, const pl_view_cfg_t *cfg)
{
    memset(v, 0, sizeof(*v));
    v->row_h    = cfg->row_h;
    v->gap      = cfg->gap;
    v->stride   = cfg->row_h + cfg->gap;
    v->on_click = cfg->on_click;
    v->last_lo  = -1;

    lv_obj_t *box = lv_obj_create(parent);
    v->box        = box;
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, cfg->x, cfg->y);
    lv_obj_set_size(box, cfg->w, cfg->h);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_pad_row(box, cfg->gap, 0);
    lv_obj_set_scroll_dir(box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLL_ELASTIC);
    if (cfg->box_focus_style) {
        lv_obj_set_style_radius(box, 4, 0);
        theme_focus_style(box);
    }
    lv_obj_add_event_cb(box, box_scroll_cb, LV_EVENT_SCROLL, v);

    const lv_font_t *font = ui_font_cjk(cfg->font_px);
    const int32_t    lh   = lv_font_get_line_height(font);

    for (int i = 0; i < PL_MAX; i++) {
        lv_obj_t *row = lv_obj_create(box);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, cfg->row_h);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_left(row, cfg->pad_lr, 0);
        lv_obj_set_style_pad_right(row, cfg->pad_lr, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        theme_focus_style(row);
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, row_click_cb, LV_EVENT_CLICKED, v);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, font, 0);
        lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
        lv_obj_set_flex_grow(lbl, 1);
        lv_obj_set_height(lbl, lh);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(lbl, "");
        ui_font_vcenter(lbl);

        v->rows[i]   = row;
        v->labels[i] = lbl;
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    }

    /* 加载中：盖在盒子中间（不改盒子的 flex 布局） */
    lv_obj_t *ld = lv_label_create(parent);
    v->loading   = ld;
    lv_obj_set_style_text_font(ld, font, 0);
    lv_obj_set_style_text_color(ld, COL_DIM, 0);
    lv_obj_set_style_text_align(ld, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(ld, cfg->w);
    lv_label_set_text(ld, "加载中...");
    lv_obj_set_pos(ld, cfg->x, cfg->y + (cfg->h - lh) / 2);
    lv_obj_remove_flag(ld, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ld, LV_OBJ_FLAG_HIDDEN);
}

void pl_view_sync(pl_view_t *v)
{
    int ver = playlist_version();
    if (v->last_valid && ver == v->last_version) return;

    v->syncing = true;

    const int n     = playlist_count();
    const int lo    = playlist_lo();
    const int hi    = playlist_hi();
    const int first = playlist_first();

    const int     old_lo     = v->last_lo;
    const int     old_hi     = v->last_hi;
    const int     reset_seq  = playlist_reset_seq();
    const bool    reset      = !v->last_valid || (reset_seq != v->last_reset);
    const bool    n_changed  = !v->last_valid || ((old_hi - old_lo) != n);
    const int32_t cur_scroll = lv_obj_get_scroll_y(v->box);

    for (int i = 0; i < PL_MAX; i++) {
        lv_obj_t *row = v->rows[i];
        lv_obj_t *lbl = v->labels[i];
        if (i < n) {
            int         abs = lo + i;
            const char *nm  = playlist_name(abs);
            const char *old = lv_label_get_text(lbl);
            if (!old || strcmp(old, nm) != 0) lv_label_set_text(lbl, nm);

            lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
            if (abs == first) {
                lv_obj_set_style_bg_color(row, COL_FOCUS, 0);
                lv_obj_set_style_bg_opa(row, LV_OPA_20, 0);
            }
            else {
                lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
            }
        }
        else {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
        }
    }

    const bool show_load = (n == 0 && playlist_loading());
    if (show_load) lv_obj_remove_flag(v->loading, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(v->loading, LV_OBJ_FLAG_HIDDEN);

    if (n_changed || reset) lv_obj_update_layout(v->box);

    if (reset) {
        lv_obj_scroll_to_y(v->box, 0, LV_ANIM_OFF);
    }
    else if (v->last_valid && lo != old_lo) {
        int32_t target;
        if (lo < old_lo) {
            /* 头部补入了更早的行：本来就在顶部就直接显示新顶部，不要又把它顶下去 */
            if (cur_scroll <= v->stride * 2) {
                target = 0;
            }
            else {
                target = cur_scroll + (int32_t)(old_lo - lo) * v->stride;
            }
        }
        else {
            target = cur_scroll - (int32_t)(lo - old_lo) * v->stride;
        }
        if (target < 0) target = 0;
        lv_obj_scroll_to_y(v->box, target, LV_ANIM_OFF);
    }

    v->shift        = v->last_valid ? (lo - old_lo) : 0;
    v->last_lo      = lo;
    v->last_hi      = hi;
    v->last_version = ver;
    v->last_reset   = reset_seq;
    v->last_valid   = true;
    v->syncing      = false;
}
