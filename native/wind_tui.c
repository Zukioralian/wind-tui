#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "wind_tui.h"
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

extern int wind_main(void);

/* ---- current drawing attributes ---------------------------------------- */

#define ATTR_BOLD      1u
#define ATTR_DIM       2u
#define ATTR_UNDERLINE 4u
#define ATTR_REVERSE   8u

static int      g_cur_fg   = -1;
static int      g_cur_bg   = -1;
static unsigned g_cur_attr = 0;

/* ---- output buffer ------------------------------------------------------ */

static char  *g_frame = NULL;
static size_t g_flen  = 0;
static size_t g_fcap  = 0;

static void buf_need(size_t extra) {
    size_t want = g_flen + extra + 1;
    if (want <= g_fcap) return;
    size_t cap = g_fcap ? g_fcap : 65536;
    while (cap < want) cap *= 2;
    char *p = realloc(g_frame, cap);
    if (!p) return;
    g_frame = p;
    g_fcap  = cap;
}

static void buf_str(const char *s) {
    size_t n = strlen(s);
    buf_need(n);
    if (g_flen + n + 1 > g_fcap) return;
    memcpy(g_frame + g_flen, s, n);
    g_flen += n;
}

static void buf_fmt(const char *s, size_t n) {
    buf_need(n);
    if (g_flen + n + 1 > g_fcap) return;
    memcpy(g_frame + g_flen, s, n);
    g_flen += n;
}

/* ---- terminal size, SIGWINCH ------------------------------------------- */

static volatile sig_atomic_t g_winch_flag = 0;
static int g_resized_flag = 0;
static int g_have_size    = 0;
static int g_cols         = 80;
static int g_rows         = 24;

static struct termios   g_orig_term;
static int              g_raw_on = 0;
static struct sigaction g_old_winch;
static int              g_winch_installed = 0;

static void winch_handler(int sig) {
    (void)sig;
    g_winch_flag = 1;
}

static void update_size(void) {
    struct winsize ws;
    int cols = 80, rows = 24;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
        if (ws.ws_col > 0) cols = ws.ws_col;
        if (ws.ws_row > 0) rows = ws.ws_row;
    }
    g_winch_flag = 0;
    if (!g_have_size) {
        g_cols = cols;
        g_rows = rows;
        g_have_size = 1;
        return;
    }
    if (cols != g_cols || rows != g_rows) {
        g_cols = cols;
        g_rows = rows;
        g_resized_flag = 1;
    }
}

int wtui_width(void) {
    if (g_winch_flag || !g_have_size) update_size();
    return g_cols;
}

int wtui_height(void) {
    if (g_winch_flag || !g_have_size) update_size();
    return g_rows;
}

int wtui_resized(void) {
    update_size();
    int r = g_resized_flag;
    g_resized_flag = 0;
    return r;
}

/* ---- UTF-8 and display width ------------------------------------------- */

/* Decode one UTF-8 sequence. Returns byte length, writes codepoint to *cp.
   Invalid bytes are reported as a one-byte glyph with cp 0xFFFD. */
static int utf8_decode(const unsigned char *s, unsigned int *cp) {
    unsigned char c = s[0];
    int n;
    unsigned int v;

    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0) {
        n = 1;
        v = c & 0x1Fu;
    } else if ((c & 0xF0) == 0xE0) {
        n = 2;
        v = c & 0x0Fu;
    } else if ((c & 0xF8) == 0xF0) {
        n = 3;
        v = c & 0x07u;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    for (int i = 1; i <= n; i++) {
        if (s[i] == 0 || (s[i] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        v = (v << 6) | (unsigned int)(s[i] & 0x3Fu);
    }
    *cp = v;
    return n + 1;
}

static int cp_width(unsigned int cp) {
    int w = wcwidth((wchar_t)cp);
    return w < 1 ? 1 : w;
}

static int g_locale_ready = 0;

static void ensure_locale(void) {
    if (!g_locale_ready) {
        (void)setlocale(LC_CTYPE, "");
        g_locale_ready = 1;
    }
}

int wtui_strwidth(const char *s) {
    ensure_locale();
    if (!s) return 0;
    const unsigned char *p = (const unsigned char *)s;
    int total = 0;
    while (*p) {
        unsigned int cp;
        int n = utf8_decode(p, &cp);
        total += cp_width(cp);
        p += n;
    }
    return total;
}

/* ---- cell grid --------------------------------------------------------- */

typedef struct {
    unsigned char  g[5];  /* glyph bytes, NUL terminated; empty = blank */
    unsigned char  gw;    /* display width 1 or 2; 0 for blank/continuation */
    unsigned char  cont;  /* second column of a wide glyph */
    unsigned char  attr;
    unsigned short fg;    /* palette index + 1; 0 = terminal default */
    unsigned short bg;    /* palette index + 1; 0 = terminal default */
} Cell;

static Cell *g_grid = NULL;   /* frame being drawn */
static Cell *g_prev = NULL;   /* last presented frame */
static int   g_grid_w = 0;
static int   g_grid_h = 0;
static int   g_need_clear = 1;

/* actual terminal state tracked for the emitter */
static int g_emit_fg   = -1;
static int g_emit_bg   = -1;
static unsigned g_emit_attr = 0;

static int g_cursor_x = -1;
static int g_cursor_y = -1;
static int g_cursor_shown = 0;
static int g_cursor_emit_x = -1;
static int g_cursor_emit_y = -1;

static void ensure_grid(void) {
    int w = wtui_width();
    int h = wtui_height();
    if (w <= 0 || h <= 0) return;
    if (g_grid && w == g_grid_w && h == g_grid_h) return;
    size_t n = (size_t)w * (size_t)h;
    if (n / (size_t)h != (size_t)w) return;
    Cell *grid = calloc(n, sizeof(Cell));
    Cell *prev = calloc(n, sizeof(Cell));
    if (!grid || !prev) {
        free(grid);
        free(prev);
        return;
    }
    free(g_grid);
    free(g_prev);
    g_grid     = grid;
    g_prev     = prev;
    g_grid_w   = w;
    g_grid_h   = h;
    g_need_clear = 1;
}

/* If a wide glyph covers this cell from either side, blank out the other
   half so the grid stays consistent after a partial overwrite. */
static void detach_cell(int x, int y) {
    Cell *c = &g_grid[(size_t)y * (size_t)g_grid_w + x];
    if (c->cont && x > 0) {
        Cell *left = c - 1;
        if (left->gw == 2) memset(left, 0, sizeof *left);
    }
    if (c->gw == 2 && x + 1 < g_grid_w && c[1].cont) {
        memset(&c[1], 0, sizeof(Cell));
    }
}

static void put_cell(int x, int y, const unsigned char *bytes, int n, int w) {
    if (y < 0 || y >= g_grid_h) return;
    if (x < 0 || x + w > g_grid_w) return;
    for (int i = 0; i < w; i++) detach_cell(x + i, y);
    Cell *c = &g_grid[(size_t)y * (size_t)g_grid_w + x];
    memset(c, 0, sizeof *c);
    if (n > 4) n = 4;
    memcpy(c->g, bytes, (size_t)n);
    c->gw   = (unsigned char)w;
    c->cont = 0;
    c->attr = (unsigned char)g_cur_attr;
    c->fg   = (unsigned short)(g_cur_fg < 0 ? 0 : g_cur_fg + 1);
    c->bg   = (unsigned short)(g_cur_bg < 0 ? 0 : g_cur_bg + 1);
    if (w == 2) {
        Cell *c2 = c + 1;
        memset(c2, 0, sizeof *c2);
        c2->cont = 1;
        c2->attr = c->attr;
        c2->fg   = c->fg;
        c2->bg   = c->bg;
    }
}

/* Draw text, stopping before exceeding maxw columns (maxw < 0: no limit).
   Returns the number of columns consumed. */
static int draw_text(int x, int y, const char *s, int maxw) {
    if (!s || !g_grid) return 0;
    const unsigned char *p = (const unsigned char *)s;
    int cols = 0;
    while (*p) {
        unsigned int cp;
        int n = utf8_decode(p, &cp);
        int w = cp_width(cp);
        if (maxw >= 0 && cols + w > maxw) break;
        put_cell(x + cols, y, p, n, w);
        cols += w;
        p += n;
    }
    return cols;
}

static void fill_cols(int x, int y, int w, const char *s) {
    if (!s || !s[0] || w <= 0) return;
    const unsigned char *p = (const unsigned char *)s;
    unsigned int cp;
    int n = utf8_decode(p, &cp);
    int gw = cp_width(cp);
    for (int i = 0; i + gw <= w; i += gw) {
        put_cell(x + i, y, p, n, gw);
    }
}

/* ---- static buffer for wtui_text_clip ---------------------------------- */

static char  *g_clip = NULL;
static size_t g_clip_cap = 0;

/* ---- lifecycle --------------------------------------------------------- */

void wtui_init(void) {
    ensure_locale();

    if (!g_winch_installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = winch_handler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        if (sigaction(SIGWINCH, &sa, &g_old_winch) == 0) g_winch_installed = 1;
    }

    if (!g_raw_on && isatty(STDIN_FILENO)) {
        tcgetattr(STDIN_FILENO, &g_orig_term);
        struct termios raw = g_orig_term;
        raw.c_lflag &= ~(ECHO | ICANON);
        raw.c_cc[VMIN]  = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        g_raw_on = 1;
    }

    g_cur_fg   = -1;
    g_cur_bg   = -1;
    g_cur_attr = 0;
    g_need_clear    = 1;
    g_resized_flag  = 0;
    g_cursor_x      = -1;
    g_cursor_y      = -1;
    g_cursor_shown  = 0;
    update_size();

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
    if (g_winch_installed) {
        sigaction(SIGWINCH, &g_old_winch, NULL);
        g_winch_installed = 0;
    }

    free(g_grid);
    free(g_prev);
    g_grid = NULL;
    g_prev = NULL;
    g_grid_w = 0;
    g_grid_h = 0;
    g_need_clear = 1;
    g_cursor_x = -1;
    g_cursor_y = -1;
    g_cursor_shown = 1;
    g_cursor_emit_x = -1;
    g_cursor_emit_y = -1;
    g_emit_fg = -1;
    g_emit_bg = -1;
    g_emit_attr = 0;
    g_flen = 0;
}

/* ---- input ------------------------------------------------------------- */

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

/* ---- drawing state ----------------------------------------------------- */

void wtui_color(int fg, int bg) {
    g_cur_fg = fg;
    g_cur_bg = bg;
}

void wtui_fg(int fg) {
    g_cur_fg = fg;
}

void wtui_bold(void)      { g_cur_attr |= ATTR_BOLD; }
void wtui_dim(void)       { g_cur_attr |= ATTR_DIM; }
void wtui_underline(void) { g_cur_attr |= ATTR_UNDERLINE; }
void wtui_reverse(void)   { g_cur_attr |= ATTR_REVERSE; }

void wtui_reset(void) {
    g_cur_fg   = -1;
    g_cur_bg   = -1;
    g_cur_attr = 0;
}

void wtui_clear(void) {
    ensure_grid();
    if (g_grid && g_grid_w > 0 && g_grid_h > 0) {
        memset(g_grid, 0, (size_t)g_grid_w * (size_t)g_grid_h * sizeof(Cell));
    }
    g_need_clear = 1;
}

void wtui_cursor(int x, int y) {
    if (x < 0 || y < 0) {
        g_cursor_x = -1;
        g_cursor_y = -1;
    } else {
        g_cursor_x = x;
        g_cursor_y = y;
    }
}

void wtui_text(int x, int y, const char *s) {
    ensure_grid();
    draw_text(x, y, s, -1);
}

const char *wtui_text_clip(int x, int y, int maxw, const char *s) {
    ensure_grid();
    if (maxw < 0) maxw = 0;

    /* A glyph is at most 4 bytes, so 4 * maxw + 1 always fits. */
    size_t need = (size_t)maxw * 4u + 1u;
    if (g_clip_cap < need) {
        char *p = realloc(g_clip, need);
        if (p) {
            g_clip = p;
            g_clip_cap = need;
        }
    }

    int cols = g_grid ? draw_text(x, y, s, maxw) : 0;
    if (g_grid && cols < maxw) {
        for (int i = cols; i < maxw; i++) put_cell(x + i, y, (const unsigned char *)" ", 1, 1);
    }

    if (!g_clip) return "";
    size_t out = 0;
    if (s) {
        const unsigned char *p = (const unsigned char *)s;
        int used = 0;
        while (*p) {
            unsigned int cp;
            int n = utf8_decode(p, &cp);
            int w = cp_width(cp);
            if (used + w > maxw) break;
            if (out + (size_t)n + 1 > g_clip_cap) break;
            memcpy(g_clip + out, p, (size_t)n);
            out += (size_t)n;
            used += w;
            p += n;
        }
    }
    g_clip[out] = '\0';
    return g_clip;
}

void wtui_rect(int x, int y, int w, int h, const char *ch) {
    ensure_grid();
    const char *c = (ch && ch[0]) ? ch : " ";
    for (int j = 0; j < h; j++) fill_cols(x, y + j, w, c);
}

void wtui_hline(int x, int y, int w) {
    ensure_grid();
    fill_cols(x, y, w, "─");
}

void wtui_vline(int x, int y, int h) {
    ensure_grid();
    for (int j = 0; j < h; j++) put_cell(x, y + j, (const unsigned char *)"│", 3, 1);
}

void wtui_box(int x, int y, int w, int h, const char *title) {
    ensure_grid();
    if (w < 2 || h < 2) return;

    put_cell(x, y, (const unsigned char *)"┌", 3, 1);
    fill_cols(x + 1, y, w - 2, "─");
    put_cell(x + w - 1, y, (const unsigned char *)"┐", 3, 1);

    if (title && title[0] && w > 4) draw_text(x + 2, y, title, w - 4);

    for (int j = 1; j < h - 1; j++) {
        put_cell(x, y + j, (const unsigned char *)"│", 3, 1);
        put_cell(x + w - 1, y + j, (const unsigned char *)"│", 3, 1);
    }

    put_cell(x, y + h - 1, (const unsigned char *)"└", 3, 1);
    fill_cols(x + 1, y + h - 1, w - 2, "─");
    put_cell(x + w - 1, y + h - 1, (const unsigned char *)"┘", 3, 1);
}

void wtui_bar(int x, int y, int w, int pct) {
    ensure_grid();
    if (w < 2) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int fill = (w * pct) / 100;
    for (int i = 0; i < w; i++) {
        put_cell(x + i, y, (const unsigned char *)(i < fill ? "█" : "░"), 3, 1);
    }
}

void wtui_progress_label(int x, int y, int w, int pct, const char *label) {
    wtui_bar(x, y, w, pct);
    if (label && label[0]) wtui_text(x + w + 1, y, label);
}

void wtui_menuitem(int x, int y, int w, const char *text, int selected) {
    if (selected) wtui_color(15, 25);
    else wtui_color(250, 235);
    ensure_grid();
    fill_cols(x, y, w, " ");
    draw_text(x, y, selected ? "> " : "  ", w < 0 ? -1 : w);
    if (text && w > 2) draw_text(x + 2, y, text, w - 2);
    wtui_reset();
}

/* ---- presentation ------------------------------------------------------ */

static int cell_eq(const Cell *a, const Cell *b) {
    return a->gw == b->gw &&
           a->cont == b->cont &&
           a->attr == b->attr &&
           a->fg == b->fg &&
           a->bg == b->bg &&
           memcmp(a->g, b->g, sizeof a->g) == 0;
}

static void emit_attrs(int fg, int bg, unsigned attr) {
    if (fg == g_emit_fg && bg == g_emit_bg && attr == g_emit_attr) return;
    buf_str("\x1b[0m");
    if (attr & ATTR_BOLD)      buf_str("\x1b[1m");
    if (attr & ATTR_DIM)       buf_str("\x1b[2m");
    if (attr & ATTR_UNDERLINE) buf_str("\x1b[4m");
    if (attr & ATTR_REVERSE)   buf_str("\x1b[7m");
    char tmp[32];
    int n;
    if (fg >= 0) {
        n = snprintf(tmp, sizeof tmp, "\x1b[38;5;%dm", fg);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    }
    if (bg >= 0) {
        n = snprintf(tmp, sizeof tmp, "\x1b[48;5;%dm", bg);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    }
    g_emit_fg   = fg;
    g_emit_bg   = bg;
    g_emit_attr = attr;
}

void wtui_present(void) {
    ensure_grid();
    if (!g_grid || !g_prev || g_grid_w <= 0 || g_grid_h <= 0) return;

    g_flen = 0;

    if (g_need_clear) {
        buf_str("\x1b[0m\x1b[2J");
        g_emit_fg   = -1;
        g_emit_bg   = -1;
        g_emit_attr = 0;
        memset(g_prev, 0, (size_t)g_grid_w * (size_t)g_grid_h * sizeof(Cell));
        g_need_clear = 0;
    }

    const int W = g_grid_w;
    const int H = g_grid_h;
    char tmp[32];
    int drew = g_need_clear;

    for (int y = 0; y < H; y++) {
        int x = 0;
        size_t row = (size_t)y * (size_t)W;
        while (x < W) {
            if (cell_eq(&g_grid[row + (size_t)x], &g_prev[row + (size_t)x])) {
                x++;
                continue;
            }
            int sx = x;
            if (g_grid[row + (size_t)x].cont && sx > 0) sx--;
            int ex = x + 1;
            while (ex < W && !cell_eq(&g_grid[row + (size_t)ex], &g_prev[row + (size_t)ex])) {
                ex++;
            }

            int n = snprintf(tmp, sizeof tmp, "\x1b[%d;%dH", y + 1, sx + 1);
            if (n > 0) buf_fmt(tmp, (size_t)n);
            drew = 1;

            for (int i = sx; i < ex; i++) {
                Cell *c = &g_grid[row + (size_t)i];
                if (c->cont) continue;
                emit_attrs(c->fg ? (int)c->fg - 1 : -1,
                           c->bg ? (int)c->bg - 1 : -1,
                           c->attr);
                if (c->gw == 0 || c->g[0] == 0) {
                    buf_str(" ");
                } else {
                    buf_str((const char *)c->g);
                }
            }

            memcpy(&g_prev[row + (size_t)sx], &g_grid[row + (size_t)sx],
                   (size_t)(ex - sx) * sizeof(Cell));
            x = ex;
        }
    }

    if (g_cursor_x >= 0 && g_cursor_y >= 0 &&
        g_cursor_x < W && g_cursor_y < H) {
        char ctmp[32];
        if (drew) {
            g_cursor_emit_x = -1;
            g_cursor_emit_y = -1;
        }
        if (g_cursor_emit_x != g_cursor_x || g_cursor_emit_y != g_cursor_y) {
            int n = snprintf(ctmp, sizeof ctmp, "\x1b[%d;%dH", g_cursor_y + 1, g_cursor_x + 1);
            if (n > 0) buf_fmt(ctmp, (size_t)n);
            g_cursor_emit_x = g_cursor_x;
            g_cursor_emit_y = g_cursor_y;
        }
        if (!g_cursor_shown) {
            buf_str("\x1b[?25h");
            g_cursor_shown = 1;
        }
    } else if (g_cursor_shown) {
        buf_str("\x1b[?25l");
        g_cursor_shown = 0;
        g_cursor_emit_x = -1;
        g_cursor_emit_y = -1;
    }

    if (g_flen > 0) (void)write(STDOUT_FILENO, g_frame, g_flen);
    g_flen = 0;
}

int main(void) {
    return wind_main();
}
