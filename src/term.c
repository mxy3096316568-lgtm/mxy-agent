/*
 * term.c —— 终端控制实现
 * 本文件主要函数：
 *   term_raw_on   进原始模式
 *   term_fit      按窗口大小布局
 *   term_puts_at  在指定位置写一段
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "term.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static struct termios g_orig;
static int g_raw = 0;
static int g_alt = 0;

int term_raw_on(void) {
    if (g_raw) return 0;
    if (tcgetattr(STDIN_FILENO, &g_orig) != 0) return -1;

    struct termios t = g_orig;
    /* 关掉行缓冲、回显、信号键 */
    t.c_lflag &= (tcflag_t)~(ICANON | ECHO | ISIG | IEXTEN);
    t.c_iflag &= (tcflag_t)~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &t) != 0) return -1;
    g_raw = 1;
    return 0;
}

void term_raw_off(void) {
    if (!g_raw) return;
    /* 退出时用 TCSANOW：把用户退出前敲的字留在缓冲里，
       这是终端程序的惯例（TCSAFLUSH 会悄悄吞掉） */
    int rc;
    do { rc = tcsetattr(STDIN_FILENO, TCSANOW, &g_orig); } while (rc < 0 && errno == EINTR);
    if (rc == 0) g_raw = 0;
}

void term_size(int *rows, int *cols) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row && ws.ws_col) {
        *rows = ws.ws_row > 500 ? 500 : ws.ws_row;
        *cols = ws.ws_col > 500 ? 500 : ws.ws_col;
    } else {
        *rows = 24;
        *cols = 80;
    }
}

void term_goto(int row, int col) {
    if (row < 0) row = 0;
    if (col < 0) col = 0;
    printf("\033[%d;%dH", row + 1, col + 1);
}

void term_clear(void) {
    printf("\033[2J\033[H");
}

void term_clear_line(void) {
    printf("\033[2K");
}

void term_hide_cursor(void) { printf("\033[?25l"); }
void term_show_cursor(void) { printf("\033[?25h"); }

void term_alt_on(void)  { g_alt = 1; printf("\033[?1049h"); }
/* 括号粘贴：退出时一定要关，否则某些终端会把后续输入也当粘贴 */
void term_paste_on(void)  { printf("\033[?2004h"); fflush(stdout); }
void term_paste_off(void) { printf("\033[?2004l"); fflush(stdout); }
void term_alt_off(void) { g_alt = 0; printf("\033[?1049l"); }

void term_restore_now(void) {
    term_paste_off();
    term_raw_off();
    if (g_alt) {
        term_show_cursor();
        term_alt_off();
        fflush(stdout);
    }
}

/* ============================================================
 * 宽度处理
 * ============================================================ */

/*
 * 把 s 截断到 max_width 列。
 * UTF-8 多字节字符不切断；中文按 2 列算。
 * 截断后补空格填满 max_width。
 */
void term_fit(const char *s, int max_width, char *out, size_t out_size) {
    int w = 0;
    size_t oi = 0;
    if (!s) s = "";

    const unsigned char *p = (const unsigned char *)s;
    while (*p && oi + 8 < out_size) {
        int n = utf8_next(p);
        int cw = (n >= 3) ? 2 : 1;

        /* 制表符/框线（U+2500–U+257F）占 1 列，按 2 列算会把整行裁短 */
        if (n == 3) {
            unsigned cp = ((unsigned)p[0] & 0x0F) << 12 |
                          ((unsigned)p[1] & 0x3F) << 6 | (p[2] & 0x3F);
            if (cp >= 0x2500 && cp <= 0x257F) cw = 1;
        }

        if (w + cw > max_width) break;
        if (oi + (size_t)n + 1 > out_size) break;

        memcpy(out + oi, p, (size_t)n);
        oi += (size_t)n;
        w += cw;
        p += n;
    }
    /* 补空格 */
    while (w < max_width && oi + 1 < out_size) {
        out[oi++] = ' ';
        w++;
    }
    out[oi] = '\0';
}

void term_puts_at(int row, int col, int max_width, const char *s) {
    char buf[4096];
    term_fit(s, max_width, buf, sizeof(buf));
    term_goto(row, col);
    fputs(buf, stdout);
}
