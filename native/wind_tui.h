#ifndef WIND_TUI_H
#define WIND_TUI_H

enum {
    WTUI_KEY_NONE  = 0,
    WTUI_KEY_TAB   = 9,
    WTUI_KEY_ENTER = 13,
    WTUI_KEY_ESC   = 27,
    WTUI_KEY_BS    = 127,
    WTUI_KEY_UP    = 1001,
    WTUI_KEY_DOWN  = 1002,
    WTUI_KEY_RIGHT = 1003,
    WTUI_KEY_LEFT  = 1004
};

void wtui_init(void);
void wtui_shutdown(void);
int  wtui_width(void);
int  wtui_height(void);
int  wtui_resized(void);
int  wtui_key(void);

int  wtui_strwidth(const char *s);

void wtui_clear(void);
void wtui_color(int fg, int bg);
void wtui_fg(int fg);
void wtui_bold(void);
void wtui_dim(void);
void wtui_underline(void);
void wtui_reverse(void);
void wtui_reset(void);
void wtui_text(int x, int y, const char *s);
const char *wtui_text_clip(int x, int y, int maxw, const char *s);
void wtui_rect(int x, int y, int w, int h, const char *ch);
void wtui_hline(int x, int y, int w);
void wtui_vline(int x, int y, int h);
void wtui_box(int x, int y, int w, int h, const char *title);
void wtui_bar(int x, int y, int w, int pct);
void wtui_progress_label(int x, int y, int w, int pct, const char *label);
void wtui_menuitem(int x, int y, int w, const char *text, int selected);
void wtui_cursor(int x, int y);
void wtui_present(void);

#endif
