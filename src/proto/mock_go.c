/**
 * mock_go.c -- 模拟器下的假 Go 后端
 *
 * 目标：整个 UI 能在 Windows 上做完，不用等板子、不用真跑 Go。
 * 它响应和真实 Go 一样的一套命令，并把状态变化回灌进 g_state。
 * 启动即进入播放态（这样时钟页底部播放条直接可见），时长未知 → 进度条走不确定态。
 *
 * 待播放列表也按真实协议回 qlist/qjump（异步：回复行先入队，定时器再喂给解析器，
 * 模拟真实 Go 的延迟/异步，也避免在命令调用栈里重入状态机）。
 */
#include "wac.h"
#include "go_proc.h"
#include "event_parse.h"

#ifdef WAC_SIM

static const char *TITLES[] = {
    "晴天 - 周杰伦",
    "夜空中最亮的星 - 逃跑计划",
    "Happy - Pharrell Williams",
};
static int s_song;

/* ---------------- 假待播放列表 ---------------- */
#define MOCK_PL_TOTAL 37
#define MOCK_QMAX     48
#define MOCK_QLINE    520

static int  s_pl_rev   = 1;
static int  s_pl_first = 0;
static int  s_pl_total = MOCK_PL_TOTAL;

static char s_q[MOCK_QMAX][MOCK_QLINE];
static int  s_qh, s_qt;

static void mock_pos_reset(void);

static void mock_pl_name(int idx, char *buf, size_t cap)
{
    snprintf(buf, cap, "%s #%d", TITLES[idx % 3], idx + 1);
}

static void mock_queue_line(const char *s)
{
    int next = (s_qt + 1) % MOCK_QMAX;
    if (next == s_qh) {
        WAC_LOG("mock: reply queue full, drop '%s'", s);
        return;
    }
    snprintf(s_q[s_qt], sizeof(s_q[s_qt]), "%s", s);
    s_qt = next;
}

static void mock_flush_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    while (s_qh != s_qt) {
        char buf[MOCK_QLINE];
        snprintf(buf, sizeof(buf), "%s", s_q[s_qh]);
        s_qh = (s_qh + 1) % MOCK_QMAX;
        event_handle_line(buf);
    }
}

static void mock_qlist(int rev, int start)
{
    WAC_LOG("mock: qlist rev=%d start=%d (cur rev=%d first=%d total=%d)", rev, start, s_pl_rev,
            s_pl_first, s_pl_total);

    if (rev != 0 && rev != s_pl_rev) start = s_pl_first; /* Go：版本不一致回最新第一页 */
    if (start < s_pl_first) start = s_pl_first;
    if (start < 0) start = s_pl_first;

    int end = start + 15;
    if (end > s_pl_total) end = s_pl_total;

    char line[MOCK_QLINE];
    snprintf(line, sizeof(line), "QLIST %d %d %d", s_pl_rev, s_pl_first, s_pl_total);
    mock_queue_line(line);

    for (int i = start; i < end; i++) {
        char nm[400];
        mock_pl_name(i, nm, sizeof(nm));
        snprintf(line, sizeof(line), "QITEM %d %s", i, nm);
        mock_queue_line(line);
    }

    snprintf(line, sizeof(line), "QEND %d", s_pl_rev);
    mock_queue_line(line);
}

static void mock_qjump(int rev, int idx)
{
    bool ok = (rev == s_pl_rev) && (idx >= s_pl_first) && (idx < s_pl_total);

    if (ok && idx != s_pl_first) {
        char nm[400], ev[480];
        s_pl_first = idx;
        mock_pl_name(idx, nm, sizeof(nm));
        snprintf(ev, sizeof(ev), "ECHO %s", nm);
        mock_queue_line(ev); /* Go 的 Next() 先发 ECHO，再回 QJUMP */
        snprintf(g_state.title, sizeof(g_state.title), "%s", nm);
        g_state.state = WAC_ST_PLAYING;
        mock_pos_reset();
    }

    char line[128];
    snprintf(line, sizeof(line), "QJUMP %s %d %d %d", ok ? "OK" : "FAIL", s_pl_rev, s_pl_first,
             s_pl_total);
    mock_queue_line(line);
    WAC_LOG("mock: qjump rev=%d idx=%d -> %s", rev, idx, ok ? "OK" : "FAIL");
}

/* 模拟"新的一曲"：位置归零，总时长假一个 3:30（真机上是 Go 解析 mp3 头得到的） */
static void mock_pos_reset(void)
{
    g_state.start_unix  = (int64_t)time(NULL);
    g_state.progress_ms = 0;
    g_state.pos_base_ms = 0;
    g_state.pos_at_ms   = wac_millis();
    g_state.pos_valid   = true;
    g_state.duration_ms = 210000;
}

static void set_status_line(void)
{
    WAC_LOG("mock status: %s / %s / vol=%d",
            g_state.state == WAC_ST_PLAYING ? "playing"
                                            : (g_state.state == WAC_ST_PAUSED ? "paused" : "stopped"),
            g_state.title, g_state.volume);
}

void wac_go_write(const char *line)
{
    WAC_LOG("cmd> %s", line);

    if (strcmp(line, "play") == 0) {
        g_state.state = WAC_ST_PLAYING;
        mock_pos_reset();
    }
    else if (strcmp(line, "pause") == 0) {
        g_state.state = WAC_ST_PAUSED;
    }
    else if (strcmp(line, "resume") == 0) {
        g_state.state = WAC_ST_PLAYING;
    }
    else if (strcmp(line, "stop") == 0) {
        g_state.state = WAC_ST_STOP;
        g_state.progress_ms = 0;
        g_state.pos_valid   = false;
        g_state.duration_ms = 0;
    }
    else if (strcmp(line, "next") == 0 || strcmp(line, "prev") == 0) {
        s_song = (s_song + 1) % 3;
        if (strcmp(line, "next") == 0) {
            if (s_pl_first + 1 < s_pl_total) s_pl_first++;
        }
        else {
            if (s_pl_first > 0) s_pl_first--;
        }
        snprintf(g_state.title, sizeof(g_state.title), "%s", TITLES[s_song]);
        g_state.state = WAC_ST_PLAYING;
        mock_pos_reset();
        WAC_LOG("mock: ECHO %s", g_state.title);

        char ev[200];
        snprintf(ev, sizeof(ev), "ECHO %s", g_state.title);
        event_handle_line(ev);
    }
    else if (strncmp(line, "qlist ", 6) == 0) {
        int rev = 0, start = 0;
        sscanf(line + 6, "%d %d", &rev, &start);
        mock_qlist(rev, start);
    }
    else if (strncmp(line, "qjump ", 6) == 0) {
        int rev = 0, idx = 0;
        if (sscanf(line + 6, "%d %d", &rev, &idx) == 2) mock_qjump(rev, idx);
    }
    else if (strncmp(line, "vol ", 4) == 0) {
        int v = atoi(line + 4);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        g_state.volume = (uint8_t)v;
        g_state.volume_known = true;
    }
    else if (strcmp(line, "1key") == 0) {
        WAC_LOG("mock: 1key (一键听歌)");
    }
    set_status_line();
}

/* 模拟 lvgl 后端：每秒把位置推进一秒，等价于 Go 发来的 POS */
static void mock_timer(lv_timer_t *t)
{
    LV_UNUSED(t);
    if (g_state.state != WAC_ST_PLAYING) return;

    uint32_t p = g_state.progress_ms + 1000;
    if (g_state.duration_ms > 0 && p > (uint32_t)g_state.duration_ms) {
        p = (uint32_t)g_state.duration_ms;
    }
    g_state.pos_base_ms = p;
    g_state.pos_at_ms   = wac_millis();
    g_state.progress_ms = p;
}

/* 模拟器没有真实管道：进度由 mock_timer 驱动，这里什么都不用做。
   真机版见 go_proc.c（那边要读 stdout，投屏时也必须继续跑）。 */
void wac_go_poll(void) {}

void mock_go_init(void)
{
    snprintf(g_state.weather, sizeof(g_state.weather), "%s", "晴 22℃");
    g_state.weather_ok   = true;
    g_state.volume       = 42;
    g_state.volume_known = true;
    g_state.go_alive     = true;
    g_state.go_pid       = 1234;

    g_state.state = WAC_ST_PLAYING;
    snprintf(g_state.title, sizeof(g_state.title), "%s", TITLES[0]);
    mock_pos_reset();

    s_pl_rev   = 1;
    s_pl_first = 0;
    s_pl_total = MOCK_PL_TOTAL;
    s_qh = s_qt = 0;

    lv_timer_create(mock_timer, 1000, NULL);
    lv_timer_create(mock_flush_cb, 20, NULL);
    WAC_LOG("mock backend ready: 启动即播放，Enter/Up/Down/Esc = 确认/上/下/返回");
}

#endif /* WAC_SIM */
