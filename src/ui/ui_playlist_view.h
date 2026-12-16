/**
 * ui_playlist_view.h -- 可复用的待播放列表视图
 *
 * 一组固定数量的行控件（PL_MAX 行）常驻在竖向滚动容器里，按状态机的
 * 窗口 [lo,hi) 重新绑定文字/显隐；不动态增删控件，加载下一页时滚动位置
 * 不会跳。中屏内联区、大屏右侧、独立全屏列表三处共用。
 */
#ifndef WAC_UI_PLAYLIST_VIEW_H
#define WAC_UI_PLAYLIST_VIEW_H

#include "wac.h"
#include "playlist.h"

typedef void (*pl_view_click_fn)(int abs_index);

typedef struct {
    int32_t          x, y, w, h;
    int32_t          row_h;
    int32_t          gap;
    int32_t          font_px;
    int32_t          pad_lr;
    bool             box_focus_style; /* 容器本身作为焦点项时的外框（中屏/大屏） */
    pl_view_click_fn on_click;
} pl_view_cfg_t;

typedef struct {
    lv_obj_t *box;
    lv_obj_t *rows[PL_MAX];
    lv_obj_t *labels[PL_MAX];
    lv_obj_t *loading;

    int32_t row_h;
    int32_t gap;
    int32_t stride;
    bool    syncing;
    pl_view_click_fn on_click;

    /* 上一次同步后的状态（页面处理焦点/滚动用） */
    int  last_version;
    int  last_reset;
    int  last_lo;
    int  last_hi;
    bool last_valid;
    int  shift; /* 本次同步 new_lo - old_lo（正=丢掉头部，负=头部补入） */
} pl_view_t;

void pl_view_init(pl_view_t *v, lv_obj_t *parent, const pl_view_cfg_t *cfg);
void pl_view_sync(pl_view_t *v);

#endif /* WAC_UI_PLAYLIST_VIEW_H */
