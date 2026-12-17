#define _POSIX_C_SOURCE 200809L
#include "wind_tui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

extern int wind_main(void);

static struct termios g_orig_term;
static int g_raw_on = 0;
static char g_frame[262144];
static size_t g_flen = 0;

static void buf_str(const char *s) {
    size_t n = strlen(s);
    if (g_flen + n < sizeof g_frame) {
        memcpy(g_frame + g_flen, s, n);
        g_flen += n;
    }
}

static void buf_fmt(const char *s, size_t n) {
    if (g_flen + n < sizeof g_frame) {
        memcpy(g_frame + g_flen, s, n);
        g_flen += n;
    }
}

void wtui_init(void) {
    if (!g_raw_on && isatty(STDIN_FILENO)) {
        tcgetattr(STDIN_FILENO, &g_orig_term);
        struct termios raw = g_orig_term;
        raw.c_lflag &= ~(ECHO | ICANON);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        g_raw_on = 1;
    }
    const char *enter = "\x1b[?1049h\x1b[?25l";
    (void)write(STDOUT_FILENO, enter, strlen(enter));
}

void wtui_shutdown(void) {
    const char *leave = "\x1b[0m\x1b[?25h\x1b[?1049l";
    (void)write(STDOUT_FILENO, leave, strlen(leave));
    if (g_raw_on) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_term);
        g_raw_on = 0;
    }
}

int wtui_width(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return ws.ws_col;
    return 80;
}

int wtui_height(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) return ws.ws_row;
    return 24;
}

int wtui_key(void) {
    unsigned char c = 0;
    if (read(STDIN_FILENO, &c, 1) <= 0) return WTUI_KEY_NONE;
    if (c == 27) {
        unsigned char seq[2] = {0, 0};
        if (read(STDIN_FILENO, &seq[0], 1) <= 0) return WTUI_KEY_ESC;
        if (read(STDIN_FILENO, &seq[1], 1) <= 0) return WTUI_KEY_NONE;
        if (seq[0] == '[' || seq[0] == 'O') {
            if (seq[1] == 'A') return WTUI_KEY_UP;
            if (seq[1] == 'B') return WTUI_KEY_DOWN;
            if (seq[1] == 'C') return WTUI_KEY_RIGHT;
            if (seq[1] == 'D') return WTUI_KEY_LEFT;
        }
        unsigned char dump = 0;
        while (read(STDIN_FILENO, &dump, 1) > 0) {}
        return WTUI_KEY_NONE;
    }
    if (c == '\n' || c == '\r') return WTUI_KEY_ENTER;
    return (int)c;
}

void wtui_clear(void) {
    g_flen = 0;
    buf_str("\x1b[2J\x1b[H");
}

void wtui_color(int fg, int bg) {
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, "\x1b[38;5;%dm\x1b[48;5;%dm", fg, bg);
    if (n > 0) buf_fmt(tmp, (size_t)n);
}

void wtui_fg(int fg) {
    char tmp[24];
    int n = snprintf(tmp, sizeof tmp, "\x1b[38;5;%dm", fg);
    if (n > 0) buf_fmt(tmp, (size_t)n);
}

void wtui_bold(void)  { buf_str("\x1b[1m"); }
void wtui_dim(void)       { buf_str("\x1b[2m"); }
void wtui_underline(void) { buf_str("\x1b[4m"); }
void wtui_reverse(void)   { buf_str("\x1b[7m"); }
void wtui_reset(void)     { buf_str("\x1b[0m"); }

void wtui_text(int x, int y, const char *s) {
    if (!s) return;
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, "\x1b[%d;%dH", y + 1, x + 1);
    if (n > 0) buf_fmt(tmp, (size_t)n);
    buf_str(s);
}

void wtui_rect(int x, int y, int w, int h, const char *ch) {
    const char *c = (ch && ch[0]) ? ch : " ";
    for (int j = 0; j < h; j++) {
        wtui_text(x, y + j, "");
        for (int i = 0; i < w; i++) buf_str(c);
    }
}

void wtui_hline(int x, int y, int w) {
    wtui_text(x, y, "");
    for (int i = 0; i < w; i++) buf_str("─");
}

void wtui_vline(int x, int y, int h) {
    for (int j = 0; j < h; j++) wtui_text(x, y + j, "│");
}

void wtui_box(int x, int y, int w, int h, const char *title) {
    if (w < 2 || h < 2) return;
    wtui_text(x, y, "┌");
    for (int i = 1; i < w - 1; i++) buf_str("─");
    buf_str("┐");
    if (title && title[0] && w > 4) {
        wtui_text(x + 2, y, title);
    }
    for (int j = 1; j < h - 1; j++) {
        wtui_text(x, y + j, "│");
        wtui_text(x + w - 1, y + j, "│");
    }
    wtui_text(x, y + h - 1, "└");
    for (int i = 1; i < w - 1; i++) buf_str("─");
    buf_str("┘");
}

void wtui_bar(int x, int y, int w, int pct) {
    if (w < 2) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int fill = (w * pct) / 100;
    wtui_text(x, y, "");
    for (int i = 0; i < w; i++) buf_str(i < fill ? "█" : "░");
}

void wtui_progress_label(int x, int y, int w, int pct, const char *label) {
    wtui_bar(x, y, w, pct);
    if (label && label[0]) wtui_text(x + w + 1, y, label);
}

void wtui_menuitem(int x, int y, int w, const char *text, int selected) {
    if (selected) wtui_color(15, 25);
    else wtui_color(250, 235);
    wtui_text(x, y, selected ? "> " : "  ");
    buf_str(text ? text : "");
    int len = text ? (int)strlen(text) + 2 : 2;
    for (int i = len; i < w; i++) buf_str(" ");
    wtui_reset();
}

void wtui_present(void) {
    if (g_flen > 0) {
        (void)write(STDOUT_FILENO, g_frame, g_flen);
        g_flen = 0;
    }
}

int main(void) {
    return wind_main();
}
