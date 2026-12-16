/**
 * playlist.h -- 待播放列表的状态机（协议侧）
 *
 * 与 Go 通过管道同步（见 docs/protocol.md）：
 *   发：qlist <rev> <start> / qjump <rev> <index>
 *   收：QLIST <rev> <first> <total> / QITEM <index> <name> / QEND <rev> /
 *       QJUMP OK|FAIL <rev> <first> <total>
 *
 * 这里只维护数据，不碰任何 LVGL 控件；UI 由页面自己的定时器按 version
 * 决定是否重新绑定行。所有下标都是当前 rev 版本内的绝对下标。
 */
#ifndef WAC_PLAYLIST_H
#define WAC_PLAYLIST_H

#include "wac.h"

#define PL_PAGE 15 /* 每页固定 15 条（与 Go 的 QueuePageSize 一致） */
#define PL_MAX  30 /* 本地最多保留 2 页，滚动时滑动窗口（固定数组，不动态分配） */

/* 清空状态（上电） */
void playlist_init(void);

/* 页面可见性：只在有列表可见时请求（进入/离开成对调用） */
void playlist_view_enter(void);
void playlist_view_leave(void);

/* 每 200ms 左右由 UI 定时器调一次：防抖重拉、Go 重启后恢复 */
void playlist_tick(void);

/* 请求动作（都非阻塞；单飞：已有 qlist 在途时排队一次） */
void playlist_request_append(void);  /* 展开时下拉到剩余不足 / 自动补一页 */
void playlist_request_prepend(void); /* 窗口已滑走、滚回顶部时补上一页 */

/* 点了绝对下标为 index 的一行 */
void playlist_jump(int index);

/* stdout 收到的行 */
void playlist_on_qlist(int rev, int first, int total);
void playlist_on_qitem(int index, const char *name);
void playlist_on_qend(int rev);
void playlist_on_qjump(bool ok, int rev, int first, int total);

/* 媒体事件（ECHO/PLAY/SONGID/STOP）：列表可见时防抖重拉一次 */
void playlist_mark_stale(void);

/* Go 子进程退出/重启：丢掉在途请求与窗口，等新进程起来再重拉 */
void playlist_on_go_reset(void);

/* ---- 给 UI 读的状态 ---- */
int         playlist_version(void); /* 数据一改就 +1 */
int         playlist_reset_seq(void); /* 窗口被清空/重置时 +1（视图回顶部） */
int         playlist_rev(void);
int         playlist_first(void);
int         playlist_total(void);
int         playlist_lo(void);  /* 当前窗口起始绝对下标 */
int         playlist_hi(void);  /* 当前窗口结束（不含） */
int         playlist_count(void); /* hi - lo */
const char *playlist_name(int abs_index); /* 不在窗口内返回 "" */
bool        playlist_loading(void); /* 有 qlist 在途（count==0 时 UI 显示加载中） */

#endif /* WAC_PLAYLIST_H */
