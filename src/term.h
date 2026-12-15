/*
 * term.h —— 终端控制
 *
 * 不走 ncurses（避免依赖），直接用 termios + ANSI 转义。
 * 提供：raw 模式、尺寸查询、光标定位、清屏、颜色。
 */
#ifndef MXY_TERM_H
#define MXY_TERM_H

#include <stddef.h>

/* 进入 raw 模式（关掉行缓冲和回显）。返回 0 成功 */
int  term_raw_on(void);
/* 恢复原样 */
void term_raw_off(void);

/* 查询尺寸 */
void term_size(int *rows, int *cols);

/* 光标控制 */
void term_goto(int row, int col);      /* 0 基 */
void term_clear(void);
void term_clear_line(void);
void term_hide_cursor(void);
void term_show_cursor(void);

/* 备用屏幕 */
void term_alt_on(void);
void term_paste_on(void);
void term_paste_off(void);
void term_alt_off(void);
/* 从正常退出路径调用，可重复执行。 */
void term_restore_now(void);

/* 颜色 */
#define TC_RESET  "\033[0m"
#define TC_BOLD   "\033[1m"
#define TC_DIM    "\033[2m"
#define TC_RED    "\033[31m"
#define TC_GREEN  "\033[32m"
#define TC_YELLOW "\033[33m"
#define TC_BLUE   "\033[34m"
#define TC_CYAN   "\033[36m"
#define TC_WHITE  "\033[37m"
#define TC_BG_BAR "\033[48;5;236m"

/* 把字符串按显示宽度截断到 max_width 列（不切断 UTF-8） */
void term_fit(const char *s, int max_width, char *out, size_t out_size);

/* 在指定行打印，左边距，自动截断到列宽 */
void term_puts_at(int row, int col, int max_width, const char *s);

#endif
