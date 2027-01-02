#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "wind_tui.h"
#include <errno.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>


/* ---- current drawing attributes ---------------------------------------- */

#define ATTR_BOLD      1u
#define ATTR_DIM       2u
#define ATTR_UNDERLINE 4u
#define ATTR_REVERSE   8u
/* Underline style lives in bits 4..6: 1 straight, 2 double, 3 curly,
   4 dotted, 5 dashed. 0 means the plain ATTR_UNDERLINE bit decides. */
#define ATTR_UL_SHIFT  4
#define ATTR_UL_MASK   (7u << ATTR_UL_SHIFT)

static int      g_cur_fg   = 0;
static int      g_cur_bg   = 0;
static int      g_cur_ul   = 0; /* underline color, same encoding as fg */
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

/* Write the whole buffer, retrying short writes and EINTR. Returns 0 on
   a hard error, in which case the caller must assume the terminal state
   is unknown and redraw from scratch next time. */
static int write_all(const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = write(STDOUT_FILENO, data + sent, len - sent);
        if (w > 0) { sent += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = {STDOUT_FILENO, POLLOUT, 0};
            int r;
            do { r = poll(&pfd, 1, -1); } while (r < 0 && errno == EINTR);
            if (r > 0) continue;
        }
        return 0;
    }
    return 1;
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
    /* Reject overlong forms, surrogates and values past U+10FFFF. */
    static const unsigned int min_cp[] = {0x80, 0x800, 0x10000};
    if (v < min_cp[n - 1] || v > 0x10FFFF ||
        (v >= 0xD800 && v <= 0xDFFF)) {
        *cp = 0xFFFD;
        return 1;
    }
    *cp = v;
    return n + 1;
}

static int cp_width(unsigned int cp) {
    /* Emoji and flags are two cells even where wcwidth says one. */
    if ((cp >= 0x1F300 && cp <= 0x1FAFF) ||
        (cp >= 0x1F1E6 && cp <= 0x1F1FF) ||
        (cp >= 0x2600 && cp <= 0x27BF && cp != 0x2764))
        return 2;
    int w = wcwidth((wchar_t)cp);
    return w < 1 ? 1 : w;
}

/* Text is data, never terminal commands. Control characters and invalid
   UTF-8 become U+FFFD (tab becomes a space), so a string containing ESC
   cannot inject escape sequences into the frame. Returns byte length. */
static int sanitize_glyph(unsigned int cp, const unsigned char *bytes, int n,
                          unsigned char out[4]) {
    if (cp == '\t') {
        out[0] = ' ';
        return 1;
    }
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) ||
        (cp == 0xFFFD && !(n == 3 && bytes[0] == 0xEF &&
                           bytes[1] == 0xBF && bytes[2] == 0xBD))) {
        out[0] = 0xEF; out[1] = 0xBF; out[2] = 0xBD;
        return 3;
    }
    memcpy(out, bytes, (size_t)n);
    return n;
}

static int cp_is_combining(unsigned int cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x0483 && cp <= 0x0489) ||
           (cp >= 0x0591 && cp <= 0x05BD) || cp == 0x05BF ||
           (cp >= 0x05C1 && cp <= 0x05C2) || (cp >= 0x05C4 && cp <= 0x05C7) ||
           (cp >= 0x0610 && cp <= 0x061A) || (cp >= 0x064B && cp <= 0x065F) ||
           cp == 0x0670 || (cp >= 0x06D6 && cp <= 0x06DC) ||
           (cp >= 0x0E31 && cp <= 0x0E3A) || (cp >= 0x0E47 && cp <= 0x0E4E) ||
           (cp >= 0x1AB0 && cp <= 0x1AFF) || (cp >= 0x1DC0 && cp <= 0x1DFF) ||
           (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
           (cp >= 0xFE20 && cp <= 0xFE2F) || (cp >= 0xE0100 && cp <= 0xE01EF) ||
           (cp >= 0xE0020 && cp <= 0xE007F) ||
           (cp >= 0x1F3FB && cp <= 0x1F3FF);
}

static int cp_is_regional(unsigned int cp) {
    return cp >= 0x1F1E6 && cp <= 0x1F1FF;
}

/* Scan one grapheme cluster: a base plus its combining marks, variation
   selectors and skin tones, ZWJ-joined sequences and flag pairs count
   as one cell. Sanitized bytes go to out (32 bytes max), the return
   value is bytes consumed from the input, *width the cell width. */
static int scan_cluster(const unsigned char *p, unsigned char out[33],
                        int *width) {
    unsigned int cp;
    int n = utf8_decode(p, &cp);
    int total = n;
    int out_len = sanitize_glyph(cp, p, n, out);
    int w = cp_is_combining(cp) ? 1 : cp_width(cp);
    int regional = cp_is_regional(cp);
    for (;;) {
        const unsigned char *next = p + total;
        if (!*next) break;
        unsigned int ncp;
        int nn = utf8_decode(next, &ncp);
        if (regional && cp_is_regional(ncp)) {
            regional = 0;
            w = 2;
        } else if (cp_is_combining(ncp)) {
            if (ncp == 0xFE0F && w < 2) w = 2;       /* emoji presentation */
            if (ncp == 0xFE0E) w = 1;                /* text presentation */
            if (ncp == 0x20E3) w = 2;                /* keycap */
        } else if (ncp == 0x200D) {
            /* ZWJ: join the following base into the same cell. */
            unsigned char zwj[4];
            int zn = sanitize_glyph(ncp, next, nn, zwj);
            if (out_len + zn <= 32) {
                memcpy(out + out_len, zwj, (size_t)zn);
                out_len += zn;
            }
            total += nn;
            next = p + total;
            if (!*next) break;
            nn = utf8_decode(next, &ncp);
            if (cp_width(ncp) > w) w = cp_width(ncp);
            regional = cp_is_regional(ncp);
        } else {
            break;
        }
        unsigned char glyph[4];
        int gn = sanitize_glyph(ncp, next, nn, glyph);
        if (out_len + gn <= 32) {
            memcpy(out + out_len, glyph, (size_t)gn);
            out_len += gn;
        }
        total += nn;
    }
    out[out_len] = '\0';
    *width = w < 1 ? 1 : (w > 2 ? 2 : w);
    return total;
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
        unsigned char glyph[33];
        int w;
        int n = scan_cluster(p, glyph, &w);
        total += w;
        p += n;
    }
    return total;
}

/* ---- cell grid --------------------------------------------------------- */

typedef struct {
    unsigned char  g[33]; /* cluster bytes, NUL terminated; empty = blank */
    unsigned char  gw;    /* display width 1 or 2; 0 for blank/continuation */
    unsigned char  cont;  /* second column of a wide glyph */
    unsigned char  attr;
    int fg;               /* 0 = default, 1..256 = palette+1, else 0x1000000|rgb */
    int bg;
    int ul;               /* underline color, same encoding */
} Cell;

static Cell *g_grid = NULL;   /* frame being drawn */
static Cell *g_prev = NULL;   /* last presented frame */
static int   g_grid_w = 0;
static int   g_grid_h = 0;
static int   g_need_clear = 1;

/* actual terminal state tracked for the emitter */
static int g_emit_fg   = 0;
static int g_emit_bg   = 0;
static int g_emit_ul   = 0;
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
    if (n > 32) n = 32;
    memcpy(c->g, bytes, (size_t)n);
    c->gw   = (unsigned char)w;
    c->cont = 0;
    c->attr = (unsigned char)g_cur_attr;
    c->fg   = g_cur_fg;
    c->bg   = g_cur_bg;
    c->ul   = g_cur_ul;
    if (w == 2) {
        Cell *c2 = c + 1;
        memset(c2, 0, sizeof *c2);
        c2->cont = 1;
        c2->attr = c->attr;
        c2->fg   = c->fg;
        c2->bg   = c->bg;
        c2->ul   = c->ul;
    }
}

/* Draw text, stopping before exceeding maxw columns (maxw < 0: no limit).
   Returns the number of columns consumed. */
static int draw_text(int x, int y, const char *s, int maxw) {
    if (!s || !g_grid) return 0;
    const unsigned char *p = (const unsigned char *)s;
    int cols = 0;
    while (*p) {
        unsigned char glyph[33];
        int w;
        int n = scan_cluster(p, glyph, &w);
        if (maxw >= 0 && cols + w > maxw) break;
        put_cell(x + cols, y, glyph, (int)strlen((const char *)glyph), w);
        cols += w;
        p += n;
    }
    return cols;
}

static void fill_cols(int x, int y, int w, const char *s) {
    if (!s || !s[0] || w <= 0) return;
    const unsigned char *p = (const unsigned char *)s;
    unsigned char glyph[33];
    int gw;
    scan_cluster(p, glyph, &gw);
    int gn = (int)strlen((const char *)glyph);
    for (int i = 0; i + gw <= w; i += gw) {
        put_cell(x + i, y, glyph, gn, gw);
    }
}

/* ---- static buffer for wtui_text_clip ---------------------------------- */

static char  *g_clip = NULL;
static size_t g_clip_cap = 0;

/* ---- signal-safe terminal restore -------------------------------------- */

#define WTUI_ENTER "\x1b[?1049h\x1b[?25l"
#define WTUI_LEAVE "\x1b[0m\x1b[?25h\x1b[?1049l"

static volatile sig_atomic_t g_active = 0;
static volatile sig_atomic_t g_mouse_on = 0;
static volatile sig_atomic_t g_paste_on = 0;
static volatile sig_atomic_t g_kitty_on = 0;
static struct sigaction g_old_sig[32];
static int g_sig_installed[32];

static void restore_terminal_raw(void) {
    /* Only async-signal-safe calls: write and tcsetattr. */
    if (g_mouse_on) {
        const char off[] = "\x1b[?1006l\x1b[?1000l";
        ssize_t w = write(STDOUT_FILENO, off, sizeof off - 1);
        (void)w;
    }
    if (g_paste_on) {
        const char off[] = "\x1b[?2004l";
        ssize_t w = write(STDOUT_FILENO, off, sizeof off - 1);
        (void)w;
    }
    if (g_kitty_on) {
        const char off[] = "\x1b[<u";
        ssize_t w = write(STDOUT_FILENO, off, sizeof off - 1);
        (void)w;
    }
    const char leave[] = WTUI_LEAVE;
    ssize_t w = write(STDOUT_FILENO, leave, sizeof leave - 1);
    (void)w;
    if (g_raw_on) tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_term);
}

static void fatal_signal_handler(int sig) {
    if (g_active) restore_terminal_raw();
    struct sigaction dfl;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, NULL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, sig);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    raise(sig);
    _exit(128 + sig);
}

static void tstp_handler(int sig) {
    (void)sig;
    if (g_active) restore_terminal_raw();
    struct sigaction dfl;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGTSTP, &dfl, NULL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTSTP);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    raise(SIGTSTP);
    /* Resumed by SIGCONT: reinstall and take the terminal back. The
       caller redraws because g_need_clear is set and wtui_resized()
       reports a change. */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = tstp_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTSTP, &sa, NULL);
    if (g_active) {
        if (g_raw_on) {
            struct termios raw = g_orig_term;
            raw.c_lflag &= ~(ECHO | ICANON);
            raw.c_cc[VMIN] = 0;
            raw.c_cc[VTIME] = 0;
            tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
        const char enter[] = WTUI_ENTER;
        ssize_t w = write(STDOUT_FILENO, enter, sizeof enter - 1);
        (void)w;
        if (g_mouse_on) {
            const char on[] = "\x1b[?1000h\x1b[?1006h";
            w = write(STDOUT_FILENO, on, sizeof on - 1);
            (void)w;
        }
        if (g_paste_on) {
            const char on[] = "\x1b[?2004h";
            w = write(STDOUT_FILENO, on, sizeof on - 1);
            (void)w;
        }
        if (g_kitty_on) {
            const char on[] = "\x1b[>1u";
            w = write(STDOUT_FILENO, on, sizeof on - 1);
            (void)w;
        }
        g_winch_flag = 1;
        g_resized_flag = 1;
    }
}

static void atexit_restore(void) {
    if (g_active) {
        restore_terminal_raw();
        g_active = 0;
    }
}

static void install_signal_handlers(void) {
    static const int fatal[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT};
    for (size_t i = 0; i < sizeof fatal / sizeof fatal[0]; i++) {
        int sig = fatal[i];
        if (g_sig_installed[sig]) continue;
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = fatal_signal_handler;
        sigemptyset(&sa.sa_mask);
        if (sigaction(sig, &sa, &g_old_sig[sig]) == 0)
            g_sig_installed[sig] = 1;
    }
    if (!g_sig_installed[SIGTSTP]) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = tstp_handler;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGTSTP, &sa, &g_old_sig[SIGTSTP]) == 0)
            g_sig_installed[SIGTSTP] = 1;
    }
    static int atexit_done = 0;
    if (!atexit_done) {
        atexit(atexit_restore);
        atexit_done = 1;
    }
}

static void remove_signal_handlers(void) {
    static const int sigs[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGTSTP};
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) {
        int sig = sigs[i];
        if (!g_sig_installed[sig]) continue;
        struct sigaction cur;
        if (sigaction(sig, NULL, &cur) == 0 &&
            (cur.sa_handler == fatal_signal_handler ||
             cur.sa_handler == tstp_handler))
            sigaction(sig, &g_old_sig[sig], NULL);
        g_sig_installed[sig] = 0;
    }
}

/* ---- lifecycle --------------------------------------------------------- */

void wtui_init(void) {
    ensure_locale();
    install_signal_handlers();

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

    g_cur_fg   = 0;
    g_cur_bg   = 0;
    g_cur_ul   = 0;
    g_cur_attr = 0;
    g_need_clear    = 1;
    g_resized_flag  = 0;
    g_cursor_x      = -1;
    g_cursor_y      = -1;
    g_cursor_shown  = 0;
    update_size();

    g_active = 1;
    (void)write_all(WTUI_ENTER, sizeof WTUI_ENTER - 1);
    if (g_mouse_on) (void)write_all("\x1b[?1000h\x1b[?1006h", 16);
    if (g_paste_on) (void)write_all("\x1b[?2004h", 8);
    if (g_kitty_on) (void)write_all("\x1b[>1u", 5);
}

void wtui_shutdown(void) {
    if (!g_active) return;
    g_active = 0;
    if (g_mouse_on) (void)write_all("\x1b[?1006l\x1b[?1000l", 16);
    if (g_paste_on) (void)write_all("\x1b[?2004l", 8);
    if (g_kitty_on) (void)write_all("\x1b[<u", 4);
    (void)write_all(WTUI_LEAVE, sizeof WTUI_LEAVE - 1);
    remove_signal_handlers();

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
    g_emit_fg = 0;
    g_emit_bg = 0;
    g_emit_ul = 0;
    g_emit_attr = 0;
    g_flen = 0;
}

/* ---- mouse and bracketed paste ----------------------------------------- */

static int g_mouse_x = -1, g_mouse_y = -1;
static int g_mouse_button = -1, g_mouse_pressed = 0;

void wtui_set_mouse(int on) {
    on = on ? 1 : 0;
    if (on == g_mouse_on) return;
    g_mouse_on = on;
    if (g_active)
        (void)write_all(on ? "\x1b[?1000h\x1b[?1006h" : "\x1b[?1006l\x1b[?1000l", 16);
}

int wtui_mouse_x(void)       { return g_mouse_x; }
int wtui_mouse_y(void)       { return g_mouse_y; }
int wtui_mouse_button(void)  { return g_mouse_button; }
int wtui_mouse_pressed(void) { return g_mouse_pressed; }

static char *g_paste = NULL;
static size_t g_paste_len = 0, g_paste_cap = 0;
static int g_paste_truncated = 0;
static int g_in_paste = 0;

void wtui_set_bracketed_paste(int on) {
    on = on ? 1 : 0;
    if (on == g_paste_on) return;
    g_paste_on = on;
    if (g_active)
        (void)write_all(on ? "\x1b[?2004h" : "\x1b[?2004l", 8);
}

const char *wtui_paste_text(void) { return g_paste ? g_paste : ""; }
int wtui_paste_truncated(void)    { return g_paste_truncated; }

/* Kitty keyboard protocol, disambiguate flag only: Ctrl+I stops looking
   like Tab, modified keys arrive as CSI codepoint;modifiers u.
   wtui_key_modifiers() returns the modifier bits of the last key:
   1 shift, 2 alt, 4 ctrl, 8 super, 16 hyper, 32 meta, 64 caps, 128 num.
   wtui_key_codepoint() is the Unicode codepoint for CSI u keys. */
static int g_key_modifiers = 0;
static int g_key_codepoint = 0;

void wtui_set_kitty_keyboard(int on) {
    on = on ? 1 : 0;
    if (on == g_kitty_on) return;
    g_kitty_on = on;
    if (g_active)
        (void)write_all(on ? "\x1b[>1u" : "\x1b[<u", on ? 5 : 4);
}

int wtui_key_modifiers(void) { return g_key_modifiers; }
int wtui_key_codepoint(void) { return g_key_codepoint; }

static void paste_append(const unsigned char *data, size_t n) {
    if (g_paste_len + n + 1 > g_paste_cap) {
        size_t cap = g_paste_cap ? g_paste_cap : 4096;
        while (cap < g_paste_len + n + 1) cap *= 2;
        if (cap > 1024 * 1024) cap = 1024 * 1024;
        if (cap <= g_paste_cap) { g_paste_truncated = 1; return; }
        char *q = realloc(g_paste, cap);
        if (!q) { g_paste_truncated = 1; return; }
        g_paste = q;
        g_paste_cap = cap;
    }
    size_t room = g_paste_cap - 1 - g_paste_len;
    if (n > room) { n = room; g_paste_truncated = 1; }
    memcpy(g_paste + g_paste_len, data, n);
    g_paste_len += n;
    g_paste[g_paste_len] = '\0';
}

/* ---- input ------------------------------------------------------------- */

/* ---- input ---------------------------------------------------------------
   Bytes are buffered and escape sequences are parsed as a whole, so an
   arrow key split across two reads still arrives as one key. A lone ESC
   is only reported after a short wait for a possible continuation, and
   an incomplete sequence stays buffered instead of decaying into ESC. */

static unsigned char g_inbuf[4096];
static size_t g_in_pos = 0, g_in_len = 0;

/* Append whatever is available. Waits up to timeout_ms for the first byte. */
static int fill_input(int timeout_ms) {
    if (g_in_pos > 0) {
        memmove(g_inbuf, g_inbuf + g_in_pos, g_in_len - g_in_pos);
        g_in_len -= g_in_pos;
        g_in_pos = 0;
    }
    if (g_in_len >= sizeof g_inbuf) return 1;
    struct pollfd pfd = {STDIN_FILENO, POLLIN, 0};
    int r;
    do { r = poll(&pfd, 1, timeout_ms); } while (r < 0 && errno == EINTR);
    if (r <= 0 || !(pfd.revents & (POLLIN | POLLHUP))) return g_in_len > 0;
    ssize_t n = read(STDIN_FILENO, g_inbuf + g_in_len,
                     sizeof g_inbuf - g_in_len);
    if (n > 0) g_in_len += (size_t)n;
    return g_in_len > 0;
}

static int csi_tilde_key(int code) {
    switch (code) {
        case 1: case 7: return WTUI_KEY_HOME;
        case 2: return WTUI_KEY_INS;
        case 3: return WTUI_KEY_DEL;
        case 4: case 8: return WTUI_KEY_END;
        case 5: return WTUI_KEY_PGUP;
        case 6: return WTUI_KEY_PGDN;
        case 11: return WTUI_KEY_F1;
        case 12: return WTUI_KEY_F2;
        case 13: return WTUI_KEY_F3;
        case 14: return WTUI_KEY_F4;
        case 15: return WTUI_KEY_F5;
        case 17: return WTUI_KEY_F6;
        case 18: return WTUI_KEY_F7;
        case 19: return WTUI_KEY_F8;
        case 20: return WTUI_KEY_F9;
        case 21: return WTUI_KEY_F10;
        case 23: return WTUI_KEY_F11;
        case 24: return WTUI_KEY_F12;
        default: return WTUI_KEY_NONE;
    }
}

static int csi_final_key(unsigned char final, int first_param) {
    switch (final) {
        case 'A': return WTUI_KEY_UP;
        case 'B': return WTUI_KEY_DOWN;
        case 'C': return WTUI_KEY_RIGHT;
        case 'D': return WTUI_KEY_LEFT;
        case 'H': return WTUI_KEY_HOME;
        case 'F': return WTUI_KEY_END;
        case 'Z': return WTUI_KEY_SHIFT_TAB;
        case 'P': return WTUI_KEY_F1;
        case 'Q': return WTUI_KEY_F2;
        case 'R': return WTUI_KEY_F3;
        case 'S': return WTUI_KEY_F4;
        case '~': return csi_tilde_key(first_param);
        default: return WTUI_KEY_NONE;
    }
}

/* Parse the sequence at g_in_pos (starting with ESC). Returns a key and
   consumes it, WTUI_KEY_NONE for a complete but unknown sequence, or
   -1 when more bytes are needed. */
static int parse_escape(void) {
    size_t avail = g_in_len - g_in_pos;
    if (avail < 2) return -1;
    unsigned char kind = g_inbuf[g_in_pos + 1];
    if (kind == 'O') {
        if (avail < 3) return -1;
        int key = csi_final_key(g_inbuf[g_in_pos + 2], 0);
        g_in_pos += 3;
        return key;
    }
    if (kind != '[') {
        /* Alt+key, or ESC ESC for a plain Escape. */
        g_in_pos += 2;
        if (kind == 27) return WTUI_KEY_ESC;
        g_key_modifiers = 2;
        g_key_codepoint = kind;
        return WTUI_KEY_ALT_BASE + kind;
    }
    size_t i = g_in_pos + 2;
    if (i < g_in_len && g_inbuf[i] == '<') {
        /* SGR mouse: ESC [ < button ; x ; y M/m */
        size_t j = i + 1;
        int vals[3] = {0, 0, 0}, vi = 0;
        while (j < g_in_len && g_inbuf[j] != 'M' && g_inbuf[j] != 'm') {
            unsigned char ch = g_inbuf[j];
            if (ch >= '0' && ch <= '9') {
                if (vi < 3) vals[vi] = vals[vi] * 10 + (ch - '0');
            } else if (ch == ';') {
                vi++;
            } else {
                g_in_pos = j + 1;
                return WTUI_KEY_NONE;
            }
            j++;
        }
        if (j >= g_in_len) return avail > 64 ? (g_in_pos = g_in_len, WTUI_KEY_NONE) : -1;
        g_mouse_button = vals[0];
        g_mouse_x = vals[1] - 1;
        g_mouse_y = vals[2] - 1;
        g_mouse_pressed = g_inbuf[j] == 'M';
        g_in_pos = j + 1;
        return WTUI_KEY_MOUSE;
    }
    int params[4] = {0, 0, 0, 0};
    int param_idx = 0;
    while (i < g_in_len && g_inbuf[i] >= 0x30 && g_inbuf[i] <= 0x3F) {
        unsigned char ch = g_inbuf[i];
        if (ch >= '0' && ch <= '9') {
            if (param_idx < 4 && params[param_idx] < 100000000)
                params[param_idx] = params[param_idx] * 10 + (ch - '0');
        } else if (ch == ';' || ch == ':') {
            if (param_idx < 4) param_idx++;
        }
        i++;
    }
    int first_param = params[0];
    while (i < g_in_len && g_inbuf[i] >= 0x20 && g_inbuf[i] <= 0x2F) i++;
    if (i >= g_in_len) {
        /* Incomplete. Give up only if it is absurdly long. */
        if (avail > 64) { g_in_pos = g_in_len; return WTUI_KEY_NONE; }
        return -1;
    }
    unsigned char final = g_inbuf[i];
    if (final < 0x40 || final > 0x7E) {
        g_in_pos = i + 1;
        return WTUI_KEY_NONE;
    }
    g_in_pos = i + 1;
    if (final == 'u') {
        /* Kitty keyboard: CSI codepoint ; modifiers [: event] u */
        int cp = params[0];
        g_key_codepoint = cp;
        g_key_modifiers = params[1] > 0 ? params[1] - 1 : 0;
        if (cp == 27) return WTUI_KEY_ESC;
        if (cp == 13) return WTUI_KEY_ENTER;
        if (cp == 9) return WTUI_KEY_TAB;
        if (cp == 127) return WTUI_KEY_BS;
        /* Functional keys live in the private use area 57344..63743. */
        if (cp >= 57344 && cp <= 63743) return WTUI_KEY_KITTY_BASE + cp;
        if (cp >= 32 && cp < 0x110000) return cp;
        return WTUI_KEY_KITTY_BASE + cp;
    }
    if (params[1] > 0) g_key_modifiers = params[1] - 1;
    int key = csi_final_key(final, first_param);
    if (final == '~' && first_param == 200) {
        g_in_paste = 1;
        g_paste_len = 0;
        g_paste_truncated = 0;
        if (g_paste) g_paste[0] = '\0';
        return -2; /* paste started, keep reading */
    }
    return key;
}

/* Consume paste bytes until ESC [ 201 ~. Returns WTUI_KEY_PASTE when
   the paste is complete, WTUI_KEY_NONE when more input is needed. */
static int read_paste(void) {
    static const char term[] = "\x1b[201~";
    for (;;) {
        size_t avail = g_in_len - g_in_pos;
        if (avail >= sizeof term - 1) {
            for (size_t i = 0; i + sizeof term - 1 <= avail; i++) {
                if (memcmp(g_inbuf + g_in_pos + i, term, sizeof term - 1) == 0) {
                    paste_append(g_inbuf + g_in_pos, i);
                    g_in_pos += i + sizeof term - 1;
                    g_in_paste = 0;
                    return WTUI_KEY_PASTE;
                }
            }
            /* Keep a tail that could be a split terminator. */
            size_t keep = sizeof term - 2;
            paste_append(g_inbuf + g_in_pos, avail - keep);
            g_in_pos = g_in_len - keep;
            avail = keep;
        }
        if (!fill_input(0) || g_in_len - g_in_pos == avail)
            return WTUI_KEY_NONE;
    }
}

int wtui_key(void) {
    for (;;) {
        if (g_in_paste) {
            if (g_in_pos >= g_in_len && !fill_input(0)) return WTUI_KEY_NONE;
            return read_paste();
        }
        if (g_in_pos >= g_in_len && !fill_input(0)) return WTUI_KEY_NONE;
        unsigned char c = g_inbuf[g_in_pos];
        if (c != 27) {
            g_key_modifiers = 0;
            g_key_codepoint = c;
            g_in_pos++;
            if (c == '\n' || c == '\r') return WTUI_KEY_ENTER;
            return (int)c;
        }
        /* ESC: wait briefly for the rest of a sequence before deciding
           this was the Escape key on its own. */
        if (g_in_len - g_in_pos < 2) fill_input(25);
        if (g_in_len - g_in_pos < 2) {
            g_in_pos++;
            return WTUI_KEY_ESC;
        }
        int key = parse_escape();
        if (key == -2) continue; /* bracketed paste started */
        if (key >= 0) return key;
        fill_input(25);
        key = parse_escape();
        if (key == -2) continue;
        if (key >= 0) return key;
        return WTUI_KEY_NONE; /* incomplete sequence stays buffered */
    }
}

/* ---- drawing state ----------------------------------------------------- */

static int encode_palette(int idx) {
    if (idx < 0) return 0;
    if (idx > 255) idx = 255;
    return idx + 1;
}

static int encode_rgb(int r, int g, int b) {
    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);
    return 0x1000000 | (r << 16) | (g << 8) | b;
}

void wtui_color(int fg, int bg) {
    g_cur_fg = encode_palette(fg);
    g_cur_bg = encode_palette(bg);
}

void wtui_fg(int fg) {
    g_cur_fg = encode_palette(fg);
}

void wtui_fg_rgb(int r, int g, int b) {
    g_cur_fg = encode_rgb(r, g, b);
}

void wtui_bg_rgb(int r, int g, int b) {
    g_cur_bg = encode_rgb(r, g, b);
}

void wtui_color_rgb(int fr, int fg, int fb, int br, int bg, int bb) {
    g_cur_fg = encode_rgb(fr, fg, fb);
    g_cur_bg = encode_rgb(br, bg, bb);
}

void wtui_bold(void)      { g_cur_attr |= ATTR_BOLD; }
void wtui_dim(void)       { g_cur_attr |= ATTR_DIM; }
void wtui_underline(void) {
    g_cur_attr |= ATTR_UNDERLINE;
    g_cur_attr &= ~ATTR_UL_MASK;
}

/* style: 0 none, 1 straight, 2 double, 3 curly (wave), 4 dotted, 5 dashed.
   Terminals without styled underlines fall back to a plain one. */
void wtui_underline_style(int style) {
    if (style <= 0) {
        g_cur_attr &= ~(ATTR_UNDERLINE | ATTR_UL_MASK);
        return;
    }
    if (style > 5) style = 5;
    g_cur_attr |= ATTR_UNDERLINE;
    g_cur_attr = (g_cur_attr & ~ATTR_UL_MASK) |
                 ((unsigned)style << ATTR_UL_SHIFT);
}

void wtui_underline_wave(void) { wtui_underline_style(3); }
void wtui_underline_color(int idx) { g_cur_ul = encode_palette(idx); }
void wtui_underline_color_rgb(int r, int g, int b) {
    g_cur_ul = encode_rgb(r, g, b);
}
void wtui_reverse(void)   { g_cur_attr |= ATTR_REVERSE; }

void wtui_reset(void) {
    g_cur_fg   = 0;
    g_cur_bg   = 0;
    g_cur_ul   = 0;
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

    /* A cluster is at most 32 bytes, so 32 * maxw + 1 always fits. */
    size_t need = (size_t)maxw * 32u + 1u;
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
            unsigned char glyph[33];
            int w;
            int n = scan_cluster(p, glyph, &w);
            if (used + w > maxw) break;
            size_t gn = strlen((const char *)glyph);
            if (out + gn + 1 > g_clip_cap) break;
            memcpy(g_clip + out, glyph, gn);
            out += gn;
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
           a->ul == b->ul &&
           memcmp(a->g, b->g, sizeof a->g) == 0;
}

static void emit_attrs(int fg, int bg, int ul, unsigned attr) {
    if (fg == g_emit_fg && bg == g_emit_bg && ul == g_emit_ul &&
        attr == g_emit_attr) return;
    buf_str("\x1b[0m");
    if (attr & ATTR_BOLD)      buf_str("\x1b[1m");
    if (attr & ATTR_DIM)       buf_str("\x1b[2m");
    if (attr & ATTR_UNDERLINE) {
        unsigned style = (attr & ATTR_UL_MASK) >> ATTR_UL_SHIFT;
        if (style >= 1 && style <= 5) {
            char tmp[16];
            int n = snprintf(tmp, sizeof tmp, "\x1b[4:%um", style);
            if (n > 0) buf_fmt(tmp, (size_t)n);
        } else {
            buf_str("\x1b[4m");
        }
        char tmp[48];
        int n = 0;
        if (ul >= 0x1000000)
            n = snprintf(tmp, sizeof tmp, "\x1b[58;2;%d;%d;%dm",
                         (ul >> 16) & 0xFF, (ul >> 8) & 0xFF, ul & 0xFF);
        else if (ul > 0)
            n = snprintf(tmp, sizeof tmp, "\x1b[58;5;%dm", ul - 1);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    }
    if (attr & ATTR_REVERSE)   buf_str("\x1b[7m");
    char tmp[48];
    int n;
    if (fg >= 0x1000000) {
        n = snprintf(tmp, sizeof tmp, "\x1b[38;2;%d;%d;%dm",
                     (fg >> 16) & 0xFF, (fg >> 8) & 0xFF, fg & 0xFF);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    } else if (fg > 0) {
        n = snprintf(tmp, sizeof tmp, "\x1b[38;5;%dm", fg - 1);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    }
    if (bg >= 0x1000000) {
        n = snprintf(tmp, sizeof tmp, "\x1b[48;2;%d;%d;%dm",
                     (bg >> 16) & 0xFF, (bg >> 8) & 0xFF, bg & 0xFF);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    } else if (bg > 0) {
        n = snprintf(tmp, sizeof tmp, "\x1b[48;5;%dm", bg - 1);
        if (n > 0) buf_fmt(tmp, (size_t)n);
    }
    g_emit_fg   = fg;
    g_emit_bg   = bg;
    g_emit_ul   = ul;
    g_emit_attr = attr;
}

void wtui_present(void) {
    ensure_grid();
    if (!g_grid || !g_prev || g_grid_w <= 0 || g_grid_h <= 0) return;

    g_flen = 0;

    int clearing = g_need_clear;
    if (clearing) {
        buf_str("\x1b[0m\x1b[2J");
        g_emit_fg   = 0;
        g_emit_bg   = 0;
        g_emit_ul   = 0;
        g_emit_attr = 0;
        memset(g_prev, 0, (size_t)g_grid_w * (size_t)g_grid_h * sizeof(Cell));
    }

    const int W = g_grid_w;
    const int H = g_grid_h;
    char tmp[32];
    int drew = clearing;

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
                emit_attrs(c->fg, c->bg, c->ul, c->attr);
                if (c->gw == 0 || c->g[0] == 0) {
                    buf_str(" ");
                } else {
                    buf_str((const char *)c->g);
                }
            }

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

    if (g_flen == 0) {
        g_need_clear = 0;
        return;
    }
    if (write_all(g_frame, g_flen)) {
        /* The frame reached the terminal whole: it is the new baseline
           for the diff. */
        memcpy(g_prev, g_grid,
               (size_t)g_grid_w * (size_t)g_grid_h * sizeof(Cell));
        g_need_clear = 0;
    } else {
        /* Partial or failed write: terminal state is unknown. Forget
           the baseline so the next frame clears and redraws fully. */
        g_need_clear = 1;
        g_emit_fg = -1;
        g_emit_bg = -1;
        g_emit_ul = -1;
        g_emit_attr = 0;
        g_cursor_shown = 0;
        g_cursor_emit_x = -1;
        g_cursor_emit_y = -1;
    }
    g_flen = 0;
}

/* ---- flex layout ---------------------------------------------------------
   Build a row or column from segments, then read back offsets and
   sizes for a total length. A segment is either a fixed size, a
   percent of the total, or a flex weight sharing what is left.
   min/max clamp every segment. The same builder serves rows and
   columns: the caller applies offsets to x or y. */

#define WTUI_LAYOUT_MAX 32
typedef struct {
    int kind;    /* 0 fixed, 1 percent, 2 flex */
    int value;   /* cells, percent, or weight */
    int min;
    int max;     /* 0: no max */
    int size;
    int offset;
} LayoutSeg;
static LayoutSeg g_layout[WTUI_LAYOUT_MAX];
static int g_layout_len = 0;

void wtui_layout_clear(void) { g_layout_len = 0; }
int wtui_layout_count(void) { return g_layout_len; }

static int layout_add(int kind, int value, int min, int max) {
    if (g_layout_len >= WTUI_LAYOUT_MAX || value < 0) return 0;
    LayoutSeg *seg = &g_layout[g_layout_len++];
    seg->kind = kind;
    seg->value = value;
    seg->min = min > 0 ? min : 0;
    seg->max = max > 0 ? max : 0;
    seg->size = 0;
    seg->offset = 0;
    return 1;
}

int wtui_layout_fixed(int cells) { return layout_add(0, cells, 0, 0); }
int wtui_layout_percent(int pct) { return layout_add(1, pct, 0, 0); }
int wtui_layout_flex(int weight) { return layout_add(2, weight > 0 ? weight : 1, 0, 0); }
int wtui_layout_flex_minmax(int weight, int min, int max) {
    return layout_add(2, weight > 0 ? weight : 1, min, max);
}
int wtui_layout_percent_minmax(int pct, int min, int max) {
    return layout_add(1, pct, min, max);
}

static int clamp_seg(const LayoutSeg *seg, int size) {
    if (size < seg->min) size = seg->min;
    if (seg->max > 0 && size > seg->max) size = seg->max;
    return size;
}

/* Percent of a total, rounded to the nearest cell. */
int wtui_percent(int total, int pct) {
    if (total <= 0 || pct <= 0) return 0;
    if (pct > 100) pct = 100;
    return (total * pct + 50) / 100;
}

/* Distribute total cells over the segments. Returns the segment count.
   Fixed and percent segments are sized first, flex segments share the
   rest by weight with the rounding remainder going to the largest
   fractional parts, so sizes always add up to the total when flex
   segments can absorb it. */
int wtui_layout_compute(int total) {
    if (total < 0) total = 0;
    int used = 0;
    long weight_sum = 0;
    for (int i = 0; i < g_layout_len; i++) {
        LayoutSeg *seg = &g_layout[i];
        if (seg->kind == 0) seg->size = clamp_seg(seg, seg->value);
        else if (seg->kind == 1) seg->size = clamp_seg(seg, wtui_percent(total, seg->value));
        else {
            seg->size = 0;
            weight_sum += seg->value;
            continue;
        }
        used += seg->size;
    }
    int rest = total - used;
    if (rest < 0) rest = 0;
    if (weight_sum > 0) {
        int given = 0;
        for (int i = 0; i < g_layout_len; i++) {
            LayoutSeg *seg = &g_layout[i];
            if (seg->kind != 2) continue;
            seg->size = clamp_seg(seg, (int)((long)rest * seg->value / weight_sum));
            given += seg->size;
        }
        /* Hand out leftover cells one by one to flex segments that are
           still under their max, largest weight first each round. */
        int leftover = rest - given;
        while (leftover > 0) {
            int best = -1;
            for (int i = 0; i < g_layout_len; i++) {
                LayoutSeg *seg = &g_layout[i];
                if (seg->kind != 2) continue;
                if (seg->max > 0 && seg->size >= seg->max) continue;
                if (best < 0 || seg->value > g_layout[best].value) best = i;
            }
            if (best < 0) break;
            g_layout[best].size++;
            leftover--;
        }
    }
    int offset = 0;
    for (int i = 0; i < g_layout_len; i++) {
        g_layout[i].offset = offset;
        offset += g_layout[i].size;
    }
    return g_layout_len;
}

int wtui_layout_offset(int index) {
    if (index < 0 || index >= g_layout_len) return 0;
    return g_layout[index].offset;
}

int wtui_layout_size(int index) {
    if (index < 0 || index >= g_layout_len) return 0;
    return g_layout[index].size;
}

/* ---- widgets -------------------------------------------------------------
   Builders keep their items in the library, the caller keeps the
   selection. Draw calls only write cells; wtui_present() stays the
   single place that talks to the terminal. */

static char *xstrdup(const char *s) {
    size_t n = strlen(s ? s : "") + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s ? s : "", n);
    return p;
}

/* Scroll offset that keeps selected inside a window of height rows. */
int wtui_scroll_offset(int selected, int offset, int height, int count) {
    if (height <= 0 || count <= 0) return 0;
    if (selected < 0) selected = 0;
    if (selected >= count) selected = count - 1;
    if (offset < 0) offset = 0;
    if (selected < offset) offset = selected;
    if (selected >= offset + height) offset = selected - height + 1;
    if (offset > count - height) offset = count - height;
    if (offset < 0) offset = 0;
    return offset;
}

/* List with scrolling and a scrollbar on the right edge. */
#define WTUI_LIST_MAX 512
static char *g_list[WTUI_LIST_MAX];
static int g_list_len = 0;

void wtui_list_clear(void) {
    for (int i = 0; i < g_list_len; i++) free(g_list[i]);
    g_list_len = 0;
}

int wtui_list_count(void) { return g_list_len; }

int wtui_list_add(const char *text) {
    if (g_list_len >= WTUI_LIST_MAX) return 0;
    g_list[g_list_len] = xstrdup(text);
    if (!g_list[g_list_len]) return 0;
    g_list_len++;
    return 1;
}

/* Draws height rows starting at the adjusted offset, returns that
   offset so the caller can keep it for the next frame. */
int wtui_list_draw(int x, int y, int w, int height, int selected, int offset) {
    ensure_grid();
    if (w <= 0 || height <= 0) return 0;
    offset = wtui_scroll_offset(selected, offset, height, g_list_len);
    int bar = g_list_len > height && w > 2;
    int text_w = bar ? w - 1 : w;
    for (int row = 0; row < height; row++) {
        int idx = offset + row;
        if (idx < g_list_len)
            wtui_menuitem(x, y + row, text_w, g_list[idx], idx == selected);
        else {
            wtui_color(250, 235);
            fill_cols(x, y + row, text_w, " ");
            wtui_reset();
        }
    }
    if (bar) {
        int thumb = height * height / g_list_len;
        if (thumb < 1) thumb = 1;
        int top = (height - thumb) * offset / (g_list_len - height);
        for (int row = 0; row < height; row++) {
            wtui_fg(row >= top && row < top + thumb ? 250 : 238);
            put_cell(x + w - 1, y + row,
                     (const unsigned char *)(row >= top && row < top + thumb
                                                 ? "█" : "░"), 3, 1);
        }
        wtui_reset();
    }
    return offset;
}

/* Single-line text input. Feed it wtui_key() values; it edits a UTF-8
   buffer, so Backspace removes a whole character and the cursor moves
   by characters. Returns 1 when the text or cursor changed, 2 on
   Enter, 0 for keys it does not use. */
#define WTUI_INPUT_MAX 1024
static char g_input[WTUI_INPUT_MAX] = {0};
static int g_input_len = 0;    /* bytes */
static int g_input_cursor = 0; /* byte offset, on a character boundary */

void wtui_input_clear(void) {
    g_input[0] = '\0';
    g_input_len = 0;
    g_input_cursor = 0;
}

void wtui_input_set(const char *text) {
    wtui_input_clear();
    if (!text) return;
    size_t n = strlen(text);
    if (n >= sizeof g_input) n = sizeof g_input - 1;
    memcpy(g_input, text, n);
    g_input[n] = '\0';
    g_input_len = (int)n;
    g_input_cursor = (int)n;
}

const char *wtui_input_text(void) { return g_input; }
int wtui_input_cursor(void) { return g_input_cursor; }

static int input_prev_boundary(int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && (g_input[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

static int input_next_boundary(int pos) {
    if (pos >= g_input_len) return g_input_len;
    pos++;
    while (pos < g_input_len && (g_input[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

static int input_insert(const char *bytes, int n) {
    if (g_input_len + n >= WTUI_INPUT_MAX) return 0;
    memmove(g_input + g_input_cursor + n, g_input + g_input_cursor,
            (size_t)(g_input_len - g_input_cursor) + 1);
    memcpy(g_input + g_input_cursor, bytes, (size_t)n);
    g_input_len += n;
    g_input_cursor += n;
    return 1;
}

int wtui_input_key(int key) {
    switch (key) {
        case WTUI_KEY_ENTER: return 2;
        case WTUI_KEY_BS: {
            if (g_input_cursor == 0) return 0;
            int prev = input_prev_boundary(g_input_cursor);
            memmove(g_input + prev, g_input + g_input_cursor,
                    (size_t)(g_input_len - g_input_cursor) + 1);
            g_input_len -= g_input_cursor - prev;
            g_input_cursor = prev;
            return 1;
        }
        case WTUI_KEY_DEL: {
            if (g_input_cursor >= g_input_len) return 0;
            int next = input_next_boundary(g_input_cursor);
            memmove(g_input + g_input_cursor, g_input + next,
                    (size_t)(g_input_len - next) + 1);
            g_input_len -= next - g_input_cursor;
            return 1;
        }
        case WTUI_KEY_LEFT:
            if (g_input_cursor == 0) return 0;
            g_input_cursor = input_prev_boundary(g_input_cursor);
            return 1;
        case WTUI_KEY_RIGHT:
            if (g_input_cursor >= g_input_len) return 0;
            g_input_cursor = input_next_boundary(g_input_cursor);
            return 1;
        case WTUI_KEY_HOME:
            if (g_input_cursor == 0) return 0;
            g_input_cursor = 0;
            return 1;
        case WTUI_KEY_END:
            if (g_input_cursor == g_input_len) return 0;
            g_input_cursor = g_input_len;
            return 1;
        case 21: /* Ctrl+U: clear the line */
            if (!g_input_len) return 0;
            wtui_input_clear();
            return 1;
        case 23: { /* Ctrl+W: delete the word before the cursor */
            if (g_input_cursor == 0) return 0;
            int pos = g_input_cursor;
            while (pos > 0 && g_input[pos - 1] == ' ') pos--;
            while (pos > 0 && g_input[pos - 1] != ' ') pos--;
            memmove(g_input + pos, g_input + g_input_cursor,
                    (size_t)(g_input_len - g_input_cursor) + 1);
            g_input_len -= g_input_cursor - pos;
            g_input_cursor = pos;
            return 1;
        }
        case WTUI_KEY_PASTE: {
            /* Paste inserts printable text, newlines become spaces. */
            const char *paste = wtui_paste_text();
            int changed = 0;
            for (const char *p = paste; *p; p++) {
                char c = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
                if ((unsigned char)c < 0x20) continue;
                changed |= input_insert(&c, 1);
            }
            return changed;
        }
        default:
            break;
    }
    if (key >= 32 && key < 0x110000 && !(key >= 57344 && key <= 63743)) {
        /* A codepoint from kitty input, or one byte of a UTF-8 sequence
           from plain input: bytes >= 0x80 accumulate until the character
           is whole because each byte is inserted as it arrives. */
        char bytes[4];
        int n = 0;
        if (key < 0x80) {
            bytes[n++] = (char)key;
        } else if (key < 0x800 && g_key_codepoint == key && key > 0xFF) {
            bytes[n++] = (char)(0xC0 | (key >> 6));
            bytes[n++] = (char)(0x80 | (key & 0x3F));
        } else if (key <= 0xFF) {
            bytes[n++] = (char)key; /* raw UTF-8 byte */
        } else if (key < 0x10000) {
            bytes[n++] = (char)(0xE0 | (key >> 12));
            bytes[n++] = (char)(0x80 | ((key >> 6) & 0x3F));
            bytes[n++] = (char)(0x80 | (key & 0x3F));
        } else {
            bytes[n++] = (char)(0xF0 | (key >> 18));
            bytes[n++] = (char)(0x80 | ((key >> 12) & 0x3F));
            bytes[n++] = (char)(0x80 | ((key >> 6) & 0x3F));
            bytes[n++] = (char)(0x80 | (key & 0x3F));
        }
        if (g_key_modifiers & 6) return 0; /* alt/ctrl combos are not text */
        return input_insert(bytes, n);
    }
    return 0;
}

/* Draw the field in w cells, scrolling so the cursor stays visible.
   A focused field also places the terminal cursor. */
void wtui_input_draw(int x, int y, int w, int focused) {
    ensure_grid();
    if (w <= 0) return;
    if (focused) wtui_color(15, 25);
    else wtui_color(250, 235);
    fill_cols(x, y, w, " ");
    /* Column of the cursor and the first visible byte. */
    char before[WTUI_INPUT_MAX];
    memcpy(before, g_input, (size_t)g_input_cursor);
    before[g_input_cursor] = '\0';
    int cursor_col = wtui_strwidth(before);
    int start_col = 0;
    int start_byte = 0;
    if (cursor_col >= w) {
        start_col = cursor_col - w + 1;
        int col = 0;
        while (start_byte < g_input_len && col < start_col) {
            int next = input_next_boundary(start_byte);
            char ch[8];
            int n = next - start_byte;
            if (n > 7) n = 7;
            memcpy(ch, g_input + start_byte, (size_t)n);
            ch[n] = '\0';
            col += wtui_strwidth(ch);
            start_byte = next;
        }
        start_col = col;
    }
    draw_text(x, y, g_input + start_byte, w);
    wtui_reset();
    if (focused) wtui_cursor(x + cursor_col - start_col, y);
}

/* Table: rows of cells, column widths follow the widest cell and
   shrink proportionally when the table is wider than w. */
#define WTUI_TABLE_ROWS 256
#define WTUI_TABLE_COLS 16
static char *g_table[WTUI_TABLE_ROWS][WTUI_TABLE_COLS];
static int g_table_rows = 0;
static int g_table_cols = 0;

void wtui_table_clear(void) {
    for (int r = 0; r < g_table_rows; r++)
        for (int c = 0; c < WTUI_TABLE_COLS; c++) {
            free(g_table[r][c]);
            g_table[r][c] = NULL;
        }
    g_table_rows = 0;
    g_table_cols = 0;
}

int wtui_table_add_row(void) {
    if (g_table_rows >= WTUI_TABLE_ROWS) return 0;
    g_table_rows++;
    return 1;
}

/* Append a cell to the last row. The first row is the header. */
int wtui_table_add_cell(const char *text) {
    if (g_table_rows == 0 && !wtui_table_add_row()) return 0;
    int r = g_table_rows - 1;
    int c = 0;
    while (c < WTUI_TABLE_COLS && g_table[r][c]) c++;
    if (c >= WTUI_TABLE_COLS) return 0;
    g_table[r][c] = xstrdup(text);
    if (!g_table[r][c]) return 0;
    if (c + 1 > g_table_cols) g_table_cols = c + 1;
    return 1;
}

int wtui_table_rows(void) { return g_table_rows; }

/* Draw header, a rule, then body rows with scrolling. Returns the
   adjusted scroll offset for the body. */
int wtui_table_draw(int x, int y, int w, int height, int selected, int offset) {
    ensure_grid();
    if (w <= 0 || height < 2 || g_table_rows == 0 || g_table_cols == 0)
        return 0;
    int widths[WTUI_TABLE_COLS] = {0};
    int total = 0;
    for (int c = 0; c < g_table_cols; c++) {
        for (int r = 0; r < g_table_rows; r++) {
            if (!g_table[r][c]) continue;
            int cw = wtui_strwidth(g_table[r][c]);
            if (cw > widths[c]) widths[c] = cw;
        }
        if (widths[c] < 1) widths[c] = 1;
        total += widths[c] + (c ? 2 : 0);
    }
    if (total > w) {
        int avail = w - 2 * (g_table_cols - 1);
        if (avail < g_table_cols) avail = g_table_cols;
        int content = total - 2 * (g_table_cols - 1);
        int used = 0;
        for (int c = 0; c < g_table_cols; c++) {
            widths[c] = widths[c] * avail / content;
            if (widths[c] < 1) widths[c] = 1;
            used += widths[c];
        }
        for (int c = 0; used > avail && c < g_table_cols; c++) {
            int cut = used - avail;
            if (cut > widths[c] - 1) cut = widths[c] - 1;
            widths[c] -= cut;
            used -= cut;
        }
    }
    for (int r = 0; r < g_table_rows; r++) {
        int row_y;
        if (r == 0) row_y = y;
        else {
            int body_h = height - 2;
            offset = wtui_scroll_offset(selected, offset, body_h,
                                        g_table_rows - 1);
            int idx = r - 1 - offset;
            if (idx < 0 || idx >= body_h) continue;
            row_y = y + 2 + idx;
        }
        int sel = r > 0 && r - 1 == selected;
        if (sel) wtui_color(15, 25);
        else if (r == 0) { wtui_reset(); wtui_bold(); }
        else wtui_color(250, 235);
        fill_cols(x, row_y, w, " ");
        int cx = x;
        for (int c = 0; c < g_table_cols && cx < x + w; c++) {
            if (g_table[r][c])
                draw_text(cx, row_y, g_table[r][c],
                          widths[c] < x + w - cx ? widths[c] : x + w - cx);
            cx += widths[c] + 2;
        }
        wtui_reset();
    }
    wtui_fg(244);
    wtui_hline(x, y + 1, w);
    wtui_reset();
    return offset;
}

/* Tree: nodes carry a depth; collapsed nodes hide their subtree.
   Selection counts visible rows. */
#define WTUI_TREE_MAX 512
typedef struct {
    char *text;
    int depth;
    int expanded;
    int has_children;
} TreeNode;
static TreeNode g_tree[WTUI_TREE_MAX];
static int g_tree_len = 0;

void wtui_tree_clear(void) {
    for (int i = 0; i < g_tree_len; i++) free(g_tree[i].text);
    g_tree_len = 0;
}

int wtui_tree_add(int depth, const char *text, int expanded, int has_children) {
    if (g_tree_len >= WTUI_TREE_MAX || depth < 0) return 0;
    TreeNode *node = &g_tree[g_tree_len];
    node->text = xstrdup(text);
    if (!node->text) return 0;
    node->depth = depth;
    node->expanded = expanded ? 1 : 0;
    node->has_children = has_children ? 1 : 0;
    g_tree_len++;
    return 1;
}

/* Index of the visible_idx-th visible node, or -1. */
static int tree_visible_index(int visible_idx) {
    int visible = 0;
    int hide_depth = -1;
    for (int i = 0; i < g_tree_len; i++) {
        if (hide_depth >= 0 && g_tree[i].depth > hide_depth) continue;
        hide_depth = -1;
        if (visible == visible_idx) return i;
        visible++;
        if (g_tree[i].has_children && !g_tree[i].expanded)
            hide_depth = g_tree[i].depth;
    }
    return -1;
}

int wtui_tree_visible_count(void) {
    int visible = 0;
    int hide_depth = -1;
    for (int i = 0; i < g_tree_len; i++) {
        if (hide_depth >= 0 && g_tree[i].depth > hide_depth) continue;
        hide_depth = -1;
        visible++;
        if (g_tree[i].has_children && !g_tree[i].expanded)
            hide_depth = g_tree[i].depth;
    }
    return visible;
}

/* Toggle expansion of a visible row. Returns 1 when it had children. */
int wtui_tree_toggle(int visible_idx) {
    int i = tree_visible_index(visible_idx);
    if (i < 0 || !g_tree[i].has_children) return 0;
    g_tree[i].expanded = !g_tree[i].expanded;
    return 1;
}

int wtui_tree_draw(int x, int y, int w, int height, int selected, int offset) {
    ensure_grid();
    if (w <= 0 || height <= 0) return 0;
    int count = wtui_tree_visible_count();
    offset = wtui_scroll_offset(selected, offset, height, count);
    for (int row = 0; row < height; row++) {
        int idx = tree_visible_index(offset + row);
        if (idx < 0) {
            wtui_color(250, 235);
            fill_cols(x, y + row, w, " ");
            wtui_reset();
            continue;
        }
        TreeNode *node = &g_tree[idx];
        char prefix[128];
        int pos = 0;
        for (int d = 0; d < node->depth && pos < 100; d++)
            pos += snprintf(prefix + pos, sizeof prefix - (size_t)pos, "  ");
        snprintf(prefix + pos, sizeof prefix - (size_t)pos, "%s ",
                 node->has_children ? (node->expanded ? "▾" : "▸") : "·");
        int sel = offset + row == selected;
        if (sel) wtui_color(15, 25);
        else wtui_color(250, 235);
        fill_cols(x, y + row, w, " ");
        int used = draw_text(x, y + row, prefix, w);
        if (used < w) draw_text(x + used, y + row, node->text, w - used);
        wtui_reset();
    }
    return offset;
}

/* Progress with fractional blocks: value of max, plus a percent label
   after the bar when label_w leaves room. */
void wtui_progress(int x, int y, int w, int value, int max) {
    ensure_grid();
    if (w <= 0) return;
    if (max <= 0) max = 1;
    if (value < 0) value = 0;
    if (value > max) value = max;
    static const char *parts[] = {" ", "▏", "▎", "▍", "▌", "▋", "▊", "▉"};
    long eighths = (long)w * 8 * value / max;
    for (int i = 0; i < w; i++) {
        long cell = eighths - (long)i * 8;
        const char *glyph = cell >= 8 ? "█" : cell > 0 ? parts[cell] : "░";
        put_cell(x + i, y, (const unsigned char *)glyph, 3, 1);
    }
}

void wtui_progress_text(int x, int y, int w, int value, int max) {
    if (w < 6) {
        wtui_progress(x, y, w, value, max);
        return;
    }
    wtui_progress(x, y, w - 5, value, max);
    char label[16];
    int pct = max > 0 ? (int)((long)value * 100 / max) : 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(label, sizeof label, "%3d%%", pct);
    wtui_text(x + w - 4, y, label);
}

void wtui_spinner(int x, int y, int frame) {
    static const char *frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    ensure_grid();
    int i = ((frame % 10) + 10) % 10;
    put_cell(x, y, (const unsigned char *)frames[i], 3, 1);
}

/* ---- terminal graphics ---------------------------------------------------
   Images are written straight to the terminal, outside the cell grid:
   call after wtui_present(), leave the covered cells blank in the
   frame, and redraw the image when the frame under it changes.
   Kitty graphics takes a PNG file. Sixel takes a PNM image (P6 binary
   or P3 text, maxval 255) and quantizes it to a 216-color cube plus
   grays. Both return 0 when the file cannot be read or parsed; a
   terminal without support simply ignores the sequences. */

static unsigned char *read_whole_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 65536, n = 0;
    unsigned char *buf = malloc(cap);
    if (!buf) { fclose(f); return NULL; }
    for (;;) {
        if (n == cap) {
            cap *= 2;
            unsigned char *q = realloc(buf, cap);
            if (!q) { free(buf); fclose(f); return NULL; }
            buf = q;
        }
        size_t rd = fread(buf + n, 1, cap - n, f);
        n += rd;
        if (rd == 0) break;
    }
    fclose(f);
    *len = n;
    return buf;
}

static int write_at(int x, int y, const char *data, size_t len) {
    char pos[32];
    int n = snprintf(pos, sizeof pos, "\x1b[%d;%dH", y + 1, x + 1);
    if (n <= 0 || !write_all(pos, (size_t)n)) return 0;
    return write_all(data, len);
}

int wtui_image_kitty(int x, int y, int cols, int rows, const char *png_path) {
    if (!png_path || cols <= 0 || rows <= 0) return 0;
    size_t len = 0;
    unsigned char *data = read_whole_file(png_path, &len);
    if (!data || len < 8 || memcmp(data, "\x89PNG\r\n\x1a\n", 8) != 0) {
        free(data);
        return 0;
    }
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t cap = (len + 2) / 3 * 4;
    char *enc = malloc(cap + 1);
    if (!enc) { free(data); return 0; }
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned)data[i] << 16;
        int rem = (int)(len - i);
        if (rem > 1) v |= (unsigned)data[i + 1] << 8;
        if (rem > 2) v |= data[i + 2];
        enc[j++] = b64[(v >> 18) & 63];
        enc[j++] = b64[(v >> 12) & 63];
        enc[j++] = rem > 1 ? b64[(v >> 6) & 63] : '=';
        enc[j++] = rem > 2 ? b64[v & 63] : '=';
    }
    enc[j] = '\0';
    free(data);

    char pos[32];
    int n = snprintf(pos, sizeof pos, "\x1b[%d;%dH", y + 1, x + 1);
    int ok = n > 0 && write_all(pos, (size_t)n);
    size_t sent = 0;
    int first = 1;
    while (ok && sent < j) {
        size_t chunk = j - sent > 4096 ? 4096 : j - sent;
        int more = sent + chunk < j;
        char head[96];
        if (first)
            n = snprintf(head, sizeof head,
                         "\x1b_Ga=T,f=100,c=%d,r=%d,m=%d;", cols, rows, more);
        else
            n = snprintf(head, sizeof head, "\x1b_Gm=%d;", more);
        ok = n > 0 && write_all(head, (size_t)n) &&
             write_all(enc + sent, chunk) && write_all("\x1b\\", 2);
        sent += chunk;
        first = 0;
    }
    free(enc);
    return ok;
}

/* Next PNM token, skipping whitespace and comments. */
static const unsigned char *pnm_token(const unsigned char *p,
                                      const unsigned char *end,
                                      char *out, size_t out_sz) {
    for (;;) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
        if (p < end && *p == '#') {
            while (p < end && *p != '\n') p++;
            continue;
        }
        break;
    }
    size_t j = 0;
    while (p < end && *p > ' ' && *p != '#') {
        if (j + 1 < out_sz) out[j++] = (char)*p;
        p++;
    }
    out[j] = '\0';
    return p;
}

int wtui_image_sixel(int x, int y, const char *pnm_path) {
    if (!pnm_path) return 0;
    size_t len = 0;
    unsigned char *data = read_whole_file(pnm_path, &len);
    if (!data) return 0;
    const unsigned char *end = data + len;
    char tok[64];
    const unsigned char *p = pnm_token(data, end, tok, sizeof tok);
    int binary;
    if (strcmp(tok, "P6") == 0) binary = 1;
    else if (strcmp(tok, "P3") == 0) binary = 0;
    else { free(data); return 0; }
    p = pnm_token(p, end, tok, sizeof tok);
    int w = atoi(tok);
    p = pnm_token(p, end, tok, sizeof tok);
    int h = atoi(tok);
    p = pnm_token(p, end, tok, sizeof tok);
    int maxval = atoi(tok);
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || maxval != 255) {
        free(data);
        return 0;
    }
    unsigned char *rgb = malloc((size_t)w * (size_t)h * 3);
    if (!rgb) { free(data); return 0; }
    if (binary) {
        if (p < end && (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t'))
            p++; /* single whitespace after maxval */
        if ((size_t)(end - p) < (size_t)w * (size_t)h * 3) {
            free(rgb);
            free(data);
            return 0;
        }
        memcpy(rgb, p, (size_t)w * (size_t)h * 3);
    } else {
        for (size_t i = 0; i < (size_t)w * (size_t)h * 3; i++) {
            p = pnm_token(p, end, tok, sizeof tok);
            if (!tok[0]) { free(rgb); free(data); return 0; }
            rgb[i] = (unsigned char)atoi(tok);
        }
    }
    free(data);

    /* Palette: 6x6x6 cube, index = r*36+g*6+b with levels 0,51,..,255. */
    size_t cap = (size_t)w * (size_t)h + 8192;
    char *out = malloc(cap);
    if (!out) { free(rgb); return 0; }
    size_t j = 0;
#define SIXEL_NEED(extra) do { \
        if (j + (extra) + 64 > cap) { \
            size_t ncap = cap * 2; \
            while (j + (extra) + 64 > ncap) ncap *= 2; \
            char *q = realloc(out, ncap); \
            if (!q) { free(out); free(rgb); return 0; } \
            out = q; cap = ncap; \
        } \
    } while (0)
    j += (size_t)snprintf(out + j, cap - j, "\x1bPq\"1;1;%d;%d", w, h);
    for (int r = 0; r < 6; r++)
        for (int g = 0; g < 6; g++)
            for (int b = 0; b < 6; b++)
                j += (size_t)snprintf(out + j, cap - j, "#%d;2;%d;%d;%d",
                                      r * 36 + g * 6 + b,
                                      r * 20, g * 20, b * 20);
    for (int band = 0; band * 6 < h; band++) {
        SIXEL_NEED((size_t)w * 216 + 4096);
        int rows = h - band * 6 > 6 ? 6 : h - band * 6;
        for (int color = 0; color < 216; color++) {
            int started = 0;
            int run_char = -1, run_len = 0;
            for (int cx = 0; cx <= w; cx++) {
                int bits = 0;
                if (cx < w) {
                    for (int row = 0; row < rows; row++) {
                        size_t at = ((size_t)(band * 6 + row) * (size_t)w +
                                     (size_t)cx) * 3;
                        int idx = (rgb[at] * 5 / 255) * 36 +
                                  (rgb[at + 1] * 5 / 255) * 6 +
                                  (rgb[at + 2] * 5 / 255);
                        if (idx == color) bits |= 1 << row;
                    }
                }
                int ch = 63 + bits;
                if (cx < w && ch == run_char) {
                    run_len++;
                    continue;
                }
                if (run_len > 0 && (started || run_char != 63)) {
                    if (!started) {
                        j += (size_t)snprintf(out + j, cap - j, "#%d", color);
                        started = 1;
                    }
                    if (run_len > 3)
                        j += (size_t)snprintf(out + j, cap - j, "!%d", run_len);
                    else
                        for (int k = 1; k < run_len; k++) out[j++] = (char)run_char;
                    out[j++] = (char)run_char;
                } else if (run_len > 0 && started) {
                    out[j++] = (char)run_char;
                }
                run_char = ch;
                run_len = 1;
            }
            if (started) out[j++] = '$';
        }
        out[j++] = '-';
    }
    SIXEL_NEED(64);
    j += (size_t)snprintf(out + j, cap - j, "\x1b\\");
#undef SIXEL_NEED
    free(rgb);
    int ok = write_at(x, y, out, j);
    free(out);
    return ok;
}
