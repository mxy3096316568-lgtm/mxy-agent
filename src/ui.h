/*
 * ui.h —— 界面
 *
 * 对应项目表第六章。
 *
 * 这一版是行式界面：消息正常滚动，底部有状态行和输入提示。
 * 固定布局（对话区/思考区/状态行/输入框/指标栏）在后续版本升级。
 */
#ifndef MXY_UI_H
#define MXY_UI_H

#include <signal.h>
#include "config.h"
#include "core.h"

typedef struct {
    Config  *cfg;
    Session *sess;
    void    *tui;             /* 内部 TUI 状态 */
} UI;

void ui_init(UI *ui, Config *cfg, Session *sess);
int  ui_run(UI *ui);
void ui_cleanup(UI *ui);

/* 供 core 的回调 */
void ui_on_text(const char *who, const char *text, void *ud);
void ui_on_content(const char *frag, void *ud);
/* 心跳：处理窗口变化、刷新“执行中 Ns”计时 */
void ui_tick(void);
extern volatile sig_atomic_t ui_exit_signal;
int ui_install_exit_signals(void);

/* 请求进行中读一个按键单元；返回 0 = 要中断（单独 ESC / Ctrl+C） */
int ui_key_during_request(void);

/* 请求进行中的普通按键：用来编辑插话 */
void ui_feed_key(unsigned char k);

/* 取一条排队中的插话，没有返回 NULL（malloc） */
char *ui_take_interjection(void *ud);
void ui_on_thinking(const char *frag, void *ud);
void ui_on_thinking_done(void *ud);
void ui_on_tool(const char *name, const char *summary, void *ud);
void ui_on_tool_result(const char *name, const char *result, void *ud);
int  ui_confirm(const char *name, const char *detail, void *ud);

/* 画指标栏 */
void ui_draw_status(UI *ui, const char *state);

#endif
