/**
 * cmd.h -- 向 Go 下发的命令
 */
#ifndef WAC_CMD_H
#define WAC_CMD_H

#include "wac.h"

/* 按键调音量的步长（触摸拖是连续的，这个只管方向键/调节态里的逐步调） */
#define CMD_VOL_STEP 5

void cmd_play_pause(void);
void cmd_next(void);
void cmd_prev(void);
void cmd_stop(void);
void cmd_vol(int delta);

/* 音量键的方向出口：dir>0 = 用户想"加"，dir<0 = "减"。
   设置页的"反转音量方向"在这里统一生效，所有键位调用点共用一份逻辑。 */
void cmd_vol_step(int dir);

void cmd_one_key(void);

/* 开机延迟同步保存的音量：Go（重新）启动约 12 秒后把 wac_ui.conf 里的
   音量推给 Go，晚于 Go 自己的 10 秒默认音量，由 250ms 状态定时器调用。 */
void cmd_vol_restore_tick(void);

/* 唤醒 AI：向 Go 发一行 "ai"，由 Go 侧起语音会话。
 * 时钟页点一下屏幕 / 设置里勾了"时钟确认唤醒AI"后按确认，都走这里。 */
void cmd_ai_wake(void);

/* 关机 / 重启：直接在本进程里跑系统命令（不走 Go，Go 没有这两条命令）。
   命令扔后台执行，立即返回；返回 0 表示命令已经起来了。
   默认按 busybox 的常见布局挨个试，可用环境变量
   WAC_POWEROFF_CMD / WAC_REBOOT_CMD 覆盖（换了板子不用重编）。 */
int cmd_power_off(void);
int cmd_reboot(void);

#endif /* WAC_CMD_H */
