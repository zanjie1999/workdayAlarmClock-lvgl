/**
 * page_playlist.c -- 独立的全屏待播放列表页
 *
 * 顶部返回按钮（触摸），下面是可滚动的列表；按键用 BACK 返回本页上一级。
 * 点一行 / 确认键：发 qjump 并退回播放页（不在这里等回复，状态由回复校正）。
 */
#include "page.h"
#include "theme.h"
#include "ui_font.h"
#include "ui_playlist_view.h"
#include "focus.h"
#include "swipe.h"

static pl_view_t   s_view;
static focus_list_t s_focus;
static lv_obj_t   *s_back;

static void back_clicked(lv_event_t *e)
{
    LV_UNUSED(e);
    if (swipe_blocks_click()) return;
    nav_back();
}

static void on_view_click(int abs_index)
{
    playlist_jump(abs_index);
    nav_back();
}

static void page_activate(lv_obj_t *obj)
{
    LV_UNUSED(obj);
    int n = playlist_count();
    if (n <= 0) return;
    int slot = focus_index();
    if (slot < 0 || slot >= n) return;
    playlist_jump(playlist_lo() + slot);
    nav_back();
}

static void sync_view(void)
{
    int old_lo  = s_view.last_valid ? s_view.last_lo : 0;
    int old_n   = s_view.last_valid ? (s_view.last_hi - s_view.last_lo) : 0;
    int old_idx = focus_index();
    int old_abs = old_lo + old_idx;

    pl_view_sync(&s_view);

    if (page_current() != WAC_PAGE_PLAYLIST) return;

    int n  = playlist_count();
    int lo = playlist_lo();
    if (n <= 0) return;

    int slot;
    if (old_n <= 0) {
        slot = 0;
    }
    else {
        slot = old_abs - lo;
        if (slot < 0) slot = 0;
        if (slot >= n) slot = n - 1;
    }
    if (slot != focus_index() || old_n <= 0) focus_set_index(slot);
}

static void timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    playlist_tick();
    sync_view();

    int n = playlist_count();
    if (n > 0 && page_current() == WAC_PAGE_PLAYLIST) {
        int idx = focus_index();
        if (idx >= n - 3) playlist_request_append();
        if (idx <= 2 && playlist_lo() > playlist_first()) playlist_request_prepend();
    }
}

static void on_show(void)
{
    focus_use(&s_focus);
    focus_set_activate(page_activate);
    playlist_view_enter();
    sync_view();
}

static void on_hide(void)
{
    playlist_view_leave();
}

static bool lock_cb(void)
{
    return true;
}

static void build(lv_obj_t *root)
{
    const int32_t W  = WAC_SCR_W;
    const int32_t H  = WAC_SCR_H;
    const int32_t pad = g_tk.pad;

    const int32_t hb = tk_pick(22, 30, 36, 40);
    const int32_t wb = tk_pick(44, 62, 80, 94);

    s_back = lv_obj_create(root);
    lv_obj_remove_style_all(s_back);
    lv_obj_set_pos(s_back, pad, pad);
    lv_obj_set_size(s_back, wb, hb);
    lv_obj_set_style_bg_color(s_back, COL_CARD, 0);
    lv_obj_set_style_bg_opa(s_back, LV_OPA_40, 0);
    lv_obj_set_style_radius(s_back, hb / 4, 0);
    lv_obj_remove_flag(s_back, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_back, back_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *bl = lv_label_create(s_back);
    lv_obj_set_style_text_font(bl, ui_font_cjk(tk_pick(13, 16, 16, 22)), 0);
    lv_obj_set_style_text_color(bl, COL_TEXT, 0);
    lv_label_set_text(bl, "返回");
    lv_obj_center(bl);

    const int32_t row_h = tk_pick(24, 36, 44, 50);
    const int32_t gap   = tk_pick(1, 2, 4, 4);
    const int32_t top   = pad + hb + tk_pick(2, 4, 6, 6);
    int32_t       lh    = H - pad - top;
    if (lh < row_h) lh = row_h;

    pl_view_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.x             = pad;
    cfg.y             = top;
    cfg.w             = W - pad * 2;
    cfg.h             = lh;
    cfg.row_h         = row_h;
    cfg.gap           = gap;
    cfg.font_px       = tk_pick(13, 16, 20, 24);
    cfg.pad_lr        = pad + 2;
    cfg.box_focus_style = false;
    cfg.on_click      = on_view_click;
    pl_view_init(&s_view, root, &cfg);

    focus_list_init(&s_focus);
    for (int i = 0; i < PL_MAX; i++) focus_list_add(&s_focus, s_view.rows[i]);

    page_set_hide(WAC_PAGE_PLAYLIST, on_hide);
    page_set_lock(WAC_PAGE_PLAYLIST, lock_cb);

    lv_timer_create(timer_cb, 200, NULL);
}

void page_playlist_register(void)
{
    page_register(WAC_PAGE_PLAYLIST, build, on_show);
}
