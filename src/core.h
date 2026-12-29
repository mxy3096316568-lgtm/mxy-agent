/*
 * core.h —— 主循环
 *
 * 一次对话：拼提示词 → 加用户消息 → 调模型 → 有工具调用就执行 →
 * 结果塞回 → 再调 → 直到模型不再要工具 → 保存会话。
 */
#ifndef MXY_CORE_H
#define MXY_CORE_H

#include "session.h"

/* ---------- 生命周期钩子与状态文件（8.4.19） ---------- */

/* 交互模式自动置 1；mxy -p 默认关，MXY_HOOKS=1 显式打开（防套娃） */
extern int g_hooks_enabled;

/* 调钩子（不存在则静默跳过）；超时由内核计时并强杀整个进程组 */
void hooks_run(const char *事件, const Session *s,
               const char *reply, const char *error,
               const char *tool_name, const char *tool_args);

/* 界面循环定期调用：回收钩子、执行超时强杀、处理退出码 99 */
void hooks_poll(void);

/* 非交互模式收尾：等所有钩子结束（有上限） */
void hooks_wait(void);

/* 取一条「钩子请求自动续」的输入；0 = 没有 */
int  hooks_take_retry(char *out, size_t n);

/* 用户发了新消息：重置自动续配额（每条用户消息最多自动续 1 次） */
void hooks_reset_retry(void);

/* 写 ~/.mxy/state（BUSY/SESSION/TITLE/TURN/MODEL/PID） */
void hooks_state(const Session *s, int busy);

/* 取某个钩子的完整路径；cfg->hooks_dir 为空时用 ~/.termux/hooks */
void hooks_path(const Config *cfg, char *out, size_t n, const char *事件);

/* 更新交接文档，返回 0 成功 */
int  handoff_update(Session *s);

#endif
