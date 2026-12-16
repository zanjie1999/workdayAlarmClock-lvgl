/**
 * playlist.c -- 待播放列表状态机（管道侧，不碰 LVGL 控件）
 */
#include "playlist.h"

#include <stdlib.h>

#define PL_NAME 120 /* 单条歌名上限（UTF-8 字节，按字符边界截断） */

enum {
    REQ_REFRESH = 0, /* 清表重拉第一页 */
    REQ_APPEND,      /* 从 hi 往后补一页 */
    REQ_PREPEND,     /* 从 lo 往前补一页 */
};

typedef struct {
    int rev;
    int first;
    int total;

    int lo, hi; /* 窗口 [lo, hi)，最多 PL_MAX 条 */

    bool ever;    /* 拿到过权威状态 */
    bool stale;   /* 媒体事件后需要重拉 */
    int  visible; /* 当前可见的列表视图数 */

    /* 在途 qlist（单飞） */
    bool awaiting;
    bool drop_reply; /* 被 qjump 抢先，丢弃这次回复直到 QEND */
    bool pending_refresh;
    int  req_mode;
    int  req_old_rev;
    int  req_start;

    /* 本次回复的头与页 */
    bool h_got;
    int  h_rev, h_first, h_total;
    int  pg_n;
    int  pg_idx[PL_PAGE];
    char pg_name[PL_PAGE][PL_NAME];

    uint32_t refresh_due;
    uint32_t ignore_events_until;

    int version;
    int reset_seq;

    char names[PL_MAX][PL_NAME];
} pl_state_t;

static pl_state_t s;

/* 合并窗口时的临时区（避免大栈帧）：最多 PL_MAX + 一页 */
static int  s_midx[PL_MAX + PL_PAGE];
static char s_mnames[PL_MAX + PL_PAGE][PL_NAME];

static void bump(void)
{
    s.version++;
}

static void copy_name(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) src = "";

    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1;
        /* 别切在多字节字符中间：回退到 UTF-8 起始字节 */
        while (len > 0 && (((unsigned char)src[len]) & 0xC0) == 0x80) len--;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void window_clear(int first)
{
    s.lo = s.hi = first;
    s.reset_seq++;
    bump();
}

static void send_qlist(int mode, int start)
{
    /* 先置位再发命令：模拟器里 mock 可能同步回灌，顺序反了会被覆盖 */
    s.awaiting      = true;
    s.drop_reply    = false;
    s.pending_refresh = false;
    s.h_got         = false;
    s.pg_n          = 0;
    s.req_mode      = mode;
    s.req_start     = start;
    s.req_old_rev   = s.rev;

    if (mode == REQ_REFRESH) {
        s.stale = false;
        window_clear(s.first);
    }

    wac_cmd("qlist %d %d", s.rev, start);
}

static void finish_qend(void)
{
    bool need = s.pending_refresh || s.stale;
    s.pending_refresh = false;

    if (need) {
        s.stale = true;
        if (s.visible <= 0) return; /* 留着 stale，下次展开再拉 */
        if (!g_state.go_alive) return;
        s.stale = false;
        send_qlist(REQ_REFRESH, 0);
        return;
    }

    if (s.visible > 0 && !s.awaiting) {
        /* 当前播放 + 剩余已加载不足 10 条且还有后文：后台补一页 */
        if (s.ever && s.hi < s.total && (s.hi - s.first) < 10) {
            playlist_request_append();
        }
    }
}

/* 把本次回复的页并入窗口（固定数组，超容量时按请求方向裁掉另一头） */
static void merge_page(int mode)
{
    int n = 0;

    /* 现有窗口 */
    for (int i = 0; i < s.hi - s.lo; i++) {
        int idx = s.lo + i;
        if (idx < s.first || (s.ever && idx >= s.total)) continue;
        if (n >= PL_MAX + PL_PAGE) break;
        s_midx[n] = idx;
        copy_name(s_mnames[n], PL_NAME, s.names[i]);
        n++;
    }

    /* 新页：同名下标覆盖，不重复 */
    for (int k = 0; k < s.pg_n; k++) {
        int idx = s.pg_idx[k];
        if (idx < s.first || idx >= s.total) continue;

        int found = -1;
        for (int i = 0; i < n; i++) {
            if (s_midx[i] == idx) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            copy_name(s_mnames[found], PL_NAME, s.pg_name[k]);
        }
        else if (n < PL_MAX + PL_PAGE) {
            s_midx[n] = idx;
            copy_name(s_mnames[n], PL_NAME, s.pg_name[k]);
            n++;
        }
    }

    /* 按绝对下标排序（插入排序，n 很小） */
    for (int i = 1; i < n; i++) {
        int  ti = s_midx[i];
        char tn[PL_NAME];
        memcpy(tn, s_mnames[i], PL_NAME);
        int j = i - 1;
        while (j >= 0 && s_midx[j] > ti) {
            s_midx[j + 1] = s_midx[j];
            memcpy(s_mnames[j + 1], s_mnames[j], PL_NAME);
            j--;
        }
        s_midx[j + 1] = ti;
        memcpy(s_mnames[j + 1], tn, PL_NAME);
    }

    if (n > 0) {
        for (int i = 1; i < n; i++) {
            if (s_midx[i] != s_midx[i - 1] + 1) {
                WAC_LOG("playlist: window gap %d..%d (%d items), refetch", s_midx[i - 1],
                        s_midx[i], n);
                s.pending_refresh = true;
                return;
            }
        }
    }

    int src = 0;
    int cnt = n;
    if (cnt > PL_MAX) {
        int drop = cnt - PL_MAX;
        /* 往前补页时留前 30 条，往后翻页时留最新 30 条 */
        src = (mode == REQ_PREPEND) ? 0 : drop;
        cnt = PL_MAX;
    }

    for (int i = 0; i < cnt; i++) {
        memcpy(s.names[i], s_mnames[src + i], PL_NAME);
    }
    if (cnt > 0) {
        s.lo = s_midx[src];
        s.hi = s_midx[src + cnt - 1] + 1;
    }
    else {
        s.lo = s.hi = s.first;
    }
    bump();
}

/* ------------------------------------------------------------------ API */

void playlist_init(void)
{
    memset(&s, 0, sizeof(s));
}

void playlist_view_enter(void)
{
    s.visible++;

    if (s.visible == 1) {
        s.refresh_due = 0;
        if (s.awaiting) {
            /* 请求已在途（例如先从播放页内联视图进来）：等它回来即可，别再排一次 */
        }
        else if (!s.ever || s.stale || s.pending_refresh) {
            if (g_state.go_alive) {
                s.stale = false;
                s.pending_refresh = false;
                send_qlist(REQ_REFRESH, 0);
            }
        }
        else if (s.hi < s.total && (s.hi - s.first) < 10) {
            playlist_request_append();
        }
    }
}

void playlist_view_leave(void)
{
    if (s.visible > 0) s.visible--;
}

void playlist_request_append(void)
{
    if (s.visible <= 0 || s.awaiting || s.stale || s.pending_refresh) return;
    if (!s.ever) return;
    if (s.hi >= s.total) return;

    /* 窗口是空的但还有内容（例如上次清理后）：退回整页重拉 */
    if (s.hi == s.lo) {
        if (s.lo < s.first) s.lo = s.hi = s.first;
        if (s.hi < s.total) {
            /* 从当前窗口尾部起拉也算 append，起始位就是 first */
        }
    }
    send_qlist(REQ_APPEND, s.hi);
}

void playlist_request_prepend(void)
{
    if (s.visible <= 0 || s.awaiting || s.stale || s.pending_refresh) return;
    if (!s.ever) return;
    if (s.lo <= s.first) return;

    int start = s.lo - PL_PAGE;
    if (start < s.first) start = s.first;
    send_qlist(REQ_PREPEND, start);
}

void playlist_jump(int index)
{
    if (index < 0) return;
    wac_cmd("qjump %d %d", s.rev, index);
}

void playlist_tick(void)
{
    uint32_t now = wac_millis();

    if (s.visible > 0 && !s.awaiting && g_state.go_alive) {
        if ((s.stale || !s.ever) && s.refresh_due == 0) s.refresh_due = now + 20;
    }

    if (s.refresh_due && (int32_t)(now - s.refresh_due) >= 0) {
        s.refresh_due = 0;
        if (s.visible > 0) {
            if (s.awaiting) {
                s.pending_refresh = true;
            }
            else if (g_state.go_alive && (s.stale || s.pending_refresh || !s.ever)) {
                s.stale           = false;
                s.pending_refresh = false;
                send_qlist(REQ_REFRESH, 0);
            }
        }
    }

    if (s.visible > 0 && !s.awaiting && !s.pending_refresh && !s.stale && s.ever) {
        if (s.hi < s.total && (s.hi - s.first) < 10) playlist_request_append();
    }
}

void playlist_mark_stale(void)
{
    uint32_t now = wac_millis();
    if (s.ignore_events_until && (int32_t)(now - s.ignore_events_until) < 0) return;

    s.stale = true;
    if (s.visible > 0) {
        /* 切歌会连续来 ECHO/RESUME/SONGID，防抖合并成一次 */
        s.refresh_due = now + 120;
    }
}

void playlist_on_go_reset(void)
{
    s.awaiting        = false;
    s.drop_reply      = false;
    s.pending_refresh = false;
    s.h_got           = false;
    s.pg_n            = 0;
    s.ever            = false;
    s.stale           = true;
    s.rev             = 0;
    s.first           = 0;
    s.total           = 0;
    s.refresh_due     = 0;
    s.lo = s.hi       = 0;
    s.reset_seq++;
    bump();
}

/* ------------------------------------------------------------ stdout 事件 */

void playlist_on_qlist(int rev, int first, int total)
{
    if (!s.awaiting || s.drop_reply) return;

    s.h_got   = true;
    s.h_rev   = rev;
    if (first < 0) first = 0;
    s.h_first = first;
    s.h_total = (total < 0) ? 0 : total;
}

void playlist_on_qitem(int index, const char *name)
{
    if (!s.awaiting || s.drop_reply || !s.h_got) return;
    if (s.pg_n >= PL_PAGE) return;
    if (index < 0) return;

    s.pg_idx[s.pg_n] = index;
    copy_name(s.pg_name[s.pg_n], PL_NAME, name ? name : "");
    s.pg_n++;
}

void playlist_on_qend(int rev)
{
    LV_UNUSED(rev);
    if (!s.awaiting) return;

    s.awaiting = false;

    if (s.drop_reply) {
        s.drop_reply = false;
        s.h_got      = false;
        s.pg_n       = 0;
        finish_qend();
        return;
    }

    if (!s.h_got) {
        s.pg_n = 0;
        finish_qend();
        return;
    }

    const int mode          = s.req_mode;
    const int h_rev   = s.h_rev;
    const int h_first = s.h_first;
    const int h_total = s.h_total;
    s.h_got           = false;

    bool rev_changed   = (h_rev != s.rev);
    bool first_changed = (h_first != s.first);

    if (mode == REQ_APPEND || mode == REQ_PREPEND) {
        if (rev_changed || first_changed) {
            /* 翻页途中换了歌单/切了歌：这次页不能直接拼，按新头重置后重拉 */
            WAC_LOG("playlist: head changed during page (rev %d->%d first %d->%d), refetch",
                    s.rev, h_rev, s.first, h_first);
            s.rev   = h_rev;
            s.first = h_first;
            s.total = h_total;
            s.ever  = true;
            window_clear(h_first);
            if (s.visible > 0) {
                s.pending_refresh = true;
            }
            else {
                s.stale = true;
            }
            s.pg_n = 0;
            finish_qend();
            return;
        }

        s.total = h_total;
        merge_page(mode);
        s.pg_n = 0;
        finish_qend();
        return;
    }

    /* 整页重拉：头是权威状态 */
    s.rev   = h_rev;
    s.first = h_first;
    s.total = h_total;
    s.ever  = true;
    if (s.lo != h_first || s.hi != h_first) s.lo = s.hi = h_first;
    merge_page(REQ_REFRESH);
    s.pg_n = 0;
    finish_qend();
}

void playlist_on_qjump(bool ok, int rev, int first, int total)
{
    uint32_t now = wac_millis();

    /* 跳转后 Go 会补发 ECHO/RESUME，别把它们又当成一次新切歌触发重拉 */
    s.ignore_events_until = now + 600;

    if (first < 0) first = 0;
    if (total < 0) total = 0;

    bool changed = (!ok) || rev != s.rev || first != s.first || total != s.total;
    if (!changed) return; /* 点的就是当前行，状态没变 */

    s.rev   = rev;
    s.first = first;
    s.total = total;
    s.ever  = true;
    window_clear(first);
    s.stale = false;
    s.refresh_due = 0;

    if (s.awaiting) {
        /* 和途中的 qlist 回复可能交错：丢掉它，QEND 后再重拉 */
        s.drop_reply      = true;
        s.pending_refresh = true;
    }
    else if (s.visible > 0) {
        if (g_state.go_alive) {
            send_qlist(REQ_REFRESH, 0);
        }
        else {
            s.stale = true;
        }
    }
    else {
        s.stale = true;
    }
}

/* ------------------------------------------------------------ UI 读取 */

int playlist_version(void) { return s.version; }
int playlist_reset_seq(void) { return s.reset_seq; }
int playlist_rev(void) { return s.rev; }
int playlist_first(void) { return s.first; }
int playlist_total(void) { return s.total; }
int playlist_lo(void) { return s.lo; }
int playlist_hi(void) { return s.hi; }
int playlist_count(void) { return s.hi - s.lo; }

const char *playlist_name(int abs_index)
{
    if (abs_index < s.lo || abs_index >= s.hi) return "";
    return s.names[abs_index - s.lo];
}

bool playlist_loading(void) { return s.awaiting; }
