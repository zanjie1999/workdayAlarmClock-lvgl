/**
 * playlist.c -- 待播放列表状态机（管道侧，不碰 LVGL 控件）
 *
 * 语义与 Android 侧 PlayQueueStore 对齐：
 *   - 按绝对下标保存已加载的行（固定窗口，最多 PL_MAX 条）；
 *   - QLIST 头只更新 rev/first/total 并剪掉 index < first 的行，不整表覆盖；
 *   - QITEM 按 index upsert（同一下标覆盖，已加载的其它行保留）；
 *   - QEND 解除单飞 loading，按需补下一页；
 *   - QJUMP 只按回执头校正状态并剪掉 < first，不重拉、不清空；
 *   - 只有 rev 变化（换歌单/搜索/清空）才清空重来。
 */
#include "playlist.h"

#include <stdlib.h>

#define PL_NAME 120 /* 单条歌名上限（UTF-8 字节，按字符边界截断） */

enum {
    REQ_REFRESH = 0, /* 从 first 重拉第一页（不清已有行，upsert） */
    REQ_APPEND,      /* 从 hi 往后补一页 */
    REQ_PREPEND,     /* 从 lo 往前补一页 */
};

typedef struct {
    int rev;
    int first;
    int total;

    int lo, hi; /* 已加载窗口 [lo, hi)，最多 PL_MAX 条；不要求 lo == first */

    bool ever;    /* 拿到过权威状态 */
    bool stale;   /* 媒体事件后需要重拉 */
    int  visible; /* 当前可见的列表视图数 */

    /* 在途 qlist（单飞） */
    bool awaiting;
    bool drop_reply; /* 被 qjump 抢先，丢弃这次回复直到 QEND */
    bool pending_refresh;
    int  req_mode;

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

/* 剪掉 index < first 的行（QLIST 头每次都会调，与 Android pruneLocked 一致） */
static void prune_first(void)
{
    int cnt = s.hi - s.lo;

    if (cnt <= 0) {
        if (s.lo != s.first) s.lo = s.hi = s.first;
        return;
    }

    if (s.first <= s.lo) {
        /* 窗口整段都在当前播放之后（用户已经翻到下面），全部有效 */
        return;
    }

    if (s.first >= s.hi) {
        /* 旧窗口全在当前播放之前 */
        s.lo = s.hi = s.first;
        bump();
        return;
    }

    int drop = s.first - s.lo;
    memmove(s.names[0], s.names[drop], (size_t)(cnt - drop) * PL_NAME);
    s.lo = s.first;
    bump();
}

static void send_qlist(int mode, int start)
{
    /* 先置位再发命令：模拟器里 mock 可能同步回灌，顺序反了会被覆盖 */
    s.awaiting        = true;
    s.drop_reply      = false;
    s.pending_refresh = false;
    s.h_got           = false;
    s.pg_n            = 0;
    s.req_mode        = mode;

    if (mode == REQ_REFRESH) s.stale = false;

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
        /* 已加载行数（含当前行）不足 10 条且后面还有：后台补一页 */
        if (s.ever && s.hi < s.total && (s.hi - s.lo) < 10) {
            playlist_request_append();
        }
    }
}

/* 把本次回复的页按绝对下标并入已有窗口；不整表覆盖 */
static void merge_page(int mode)
{
    int old_lo = s.lo;
    int old_hi = s.hi;
    int n      = 0;

    /* 现有窗口 */
    for (int i = 0; i < old_hi - old_lo; i++) {
        int idx = old_lo + i;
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

    if (n == 0) {
        if (s.lo != s.first || s.hi != s.first) {
            s.lo = s.hi = s.first;
            bump();
        }
        return;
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

    int run_lo = 0;

    for (int i = 1; i < n; i++) {
        if (s_midx[i] == s_midx[i - 1] + 1) continue;

        /* 不连续（典型：用户翻到很下面时来了第一页刷新，中间没加载）：
           保留与已有窗口重叠最多的那一段；没有旧窗口时优先包含 first 的一段。
           绝不能把旧窗口整段丢掉。 */
        WAC_LOG("playlist: non-contiguous page (gap %d..%d)", s_midx[i - 1], s_midx[i]);

        int best_s     = 0;
        int best_n     = 0;
        long best_score = -1;
        int cur_s      = 0;
        for (int k = 1; k <= n; k++) {
            if (k == n || s_midx[k] != s_midx[k - 1] + 1) {
                int  len     = k - cur_s;
                int  overlap = 0;
                for (int j = cur_s; j < k; j++) {
                    if (s_midx[j] >= old_lo && s_midx[j] < old_hi) overlap++;
                }
                bool has_first = (s.first >= s_midx[cur_s] && s.first < s_midx[k - 1] + 1);
                long score     = (long)overlap * 10000L + (has_first ? 100L : 0L) + len;
                if (score > best_score) {
                    best_score = score;
                    best_s     = cur_s;
                    best_n     = len;
                }
                cur_s = k;
            }
        }
        run_lo = best_s;
        n      = best_n;
        break;
    }

    if (n <= 0) return;

    int src   = run_lo;
    int cnt   = n;
    int old_cnt = old_hi - old_lo;
    if (cnt > PL_MAX) {
        if (mode == REQ_APPEND) {
            /* 往后翻页：留最新 30 条 */
            src = run_lo + (cnt - PL_MAX);
        }
        else if (mode == REQ_REFRESH && old_cnt > 0) {
            /* 刷新（切歌等）：如果旧窗口已经是满的，尽量保持旧窗口不动，
               新页里超出窗口的部分等用户滚过去再补，不能把正在看的内容顶掉 */
            int best_k  = 0;
            int best_ov = -1;
            for (int k = 0; k <= cnt - PL_MAX; k++) {
                int a  = s_midx[run_lo + k];
                int b  = a + PL_MAX;
                int ov = (b < old_hi ? b : old_hi) - (a > old_lo ? a : old_lo);
                if (ov < 0) ov = 0;
                if (ov > best_ov) {
                    best_ov = ov;
                    best_k  = k;
                }
            }
            src = run_lo + best_k;
        }
        else {
            /* 往前补页 / 空窗口刷新：留最早 30 条 */
            src = run_lo;
        }
        cnt = PL_MAX;
    }

    for (int i = 0; i < cnt; i++) {
        memcpy(s.names[i], s_mnames[src + i], PL_NAME);
    }
    s.lo = s_midx[src];
    s.hi = s_midx[src + cnt - 1] + 1;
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
            /* 请求已在途（例如先从播放页内联视图进来）：等它回来即可 */
        }
        else if (!s.ever || s.stale || s.pending_refresh) {
            if (g_state.go_alive) {
                s.stale           = false;
                s.pending_refresh = false;
                send_qlist(REQ_REFRESH, 0);
            }
        }
        else if (s.ever && s.hi < s.total && (s.hi - s.lo) < 10) {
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
        if (s.hi < s.total && (s.hi - s.lo) < 10) playlist_request_append();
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

    const int mode    = s.req_mode;
    const int h_rev   = s.h_rev;
    const int h_first = s.h_first;
    const int h_total = s.h_total;
    s.h_got           = false;

    if (h_rev != s.rev) {
        /* 只有换版本才清表重来（与 Android 一致） */
        s.rev = h_rev;
        window_clear(h_first);
    }

    s.first = h_first;
    s.total = h_total;
    s.ever  = true;

    prune_first();
    merge_page(mode);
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

    bool rev_changed = (rev != s.rev);
    if (rev_changed) {
        s.rev = rev;
        window_clear(first);
    }

    s.first = first;
    s.total = total;
    s.ever  = true;
    s.stale = false;
    s.refresh_due = 0;

    prune_first();
    bump();

    if (s.awaiting) {
        /* 途中的 qlist 回复可能基于旧状态：丢掉它，QEND 后再按需补页 */
        s.drop_reply      = true;
        s.pending_refresh = false;
    }
    else if (s.visible > 0) {
        if (rev_changed && g_state.go_alive) {
            send_qlist(REQ_REFRESH, 0);
        }
        else if (s.ever && s.hi < s.total && (s.hi - s.lo) < 10) {
            playlist_request_append();
        }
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
