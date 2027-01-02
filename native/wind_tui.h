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
    WTUI_KEY_LEFT  = 1004,
    WTUI_KEY_HOME  = 1005,
    WTUI_KEY_END   = 1006,
    WTUI_KEY_PGUP  = 1007,
    WTUI_KEY_PGDN  = 1008,
    WTUI_KEY_DEL   = 1009,
    WTUI_KEY_INS   = 1010,
    WTUI_KEY_F1    = 1011,
    WTUI_KEY_F2    = 1012,
    WTUI_KEY_F3    = 1013,
    WTUI_KEY_F4    = 1014,
    WTUI_KEY_F5    = 1015,
    WTUI_KEY_F6    = 1016,
    WTUI_KEY_F7    = 1017,
    WTUI_KEY_F8    = 1018,
    WTUI_KEY_F9    = 1019,
    WTUI_KEY_F10   = 1020,
    WTUI_KEY_F11   = 1021,
    WTUI_KEY_F12   = 1022,
    WTUI_KEY_SHIFT_TAB = 1023,
    WTUI_KEY_MOUSE = 1100,
    WTUI_KEY_PASTE = 1101,
    WTUI_KEY_ALT_BASE  = 2000, /* Alt+key arrives as WTUI_KEY_ALT_BASE + byte */
    WTUI_KEY_KITTY_BASE = 100000 /* kitty functional keys: base + codepoint */
};

void wtui_init(void);
void wtui_shutdown(void);
int  wtui_width(void);
int  wtui_height(void);
int  wtui_resized(void);
int  wtui_key(void);
void wtui_set_mouse(int on);
int  wtui_mouse_x(void);
int  wtui_mouse_y(void);
int  wtui_mouse_button(void);
int  wtui_mouse_pressed(void);
void wtui_set_bracketed_paste(int on);
void wtui_set_kitty_keyboard(int on);
int  wtui_key_modifiers(void);
int  wtui_key_codepoint(void);
const char *wtui_paste_text(void);
int  wtui_paste_truncated(void);

int  wtui_strwidth(const char *s);

void wtui_clear(void);
void wtui_color(int fg, int bg);
void wtui_fg(int fg);
void wtui_fg_rgb(int r, int g, int b);
void wtui_bg_rgb(int r, int g, int b);
void wtui_color_rgb(int fr, int fg, int fb, int br, int bg, int bb);
void wtui_bold(void);
void wtui_dim(void);
void wtui_underline(void);
void wtui_underline_style(int style); /* 0 none 1 straight 2 double 3 wave 4 dotted 5 dashed */
void wtui_underline_wave(void);
void wtui_underline_color(int idx);
void wtui_underline_color_rgb(int r, int g, int b);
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

/* Flex layout: fixed, percent and weighted segments for rows/columns */
void wtui_layout_clear(void);
int  wtui_layout_count(void);
int  wtui_layout_fixed(int cells);
int  wtui_layout_percent(int pct);
int  wtui_layout_flex(int weight);
int  wtui_layout_flex_minmax(int weight, int min, int max);
int  wtui_layout_percent_minmax(int pct, int min, int max);
int  wtui_percent(int total, int pct);
int  wtui_layout_compute(int total);
int  wtui_layout_offset(int index);
int  wtui_layout_size(int index);

/* Widgets */
int  wtui_scroll_offset(int selected, int offset, int height, int count);
void wtui_list_clear(void);
int  wtui_list_count(void);
int  wtui_list_add(const char *text);
int  wtui_list_draw(int x, int y, int w, int height, int selected, int offset);
void wtui_input_clear(void);
void wtui_input_set(const char *text);
const char *wtui_input_text(void);
int  wtui_input_cursor(void);
int  wtui_input_key(int key);
void wtui_input_draw(int x, int y, int w, int focused);
void wtui_table_clear(void);
int  wtui_table_add_row(void);
int  wtui_table_add_cell(const char *text);
int  wtui_table_rows(void);
int  wtui_table_draw(int x, int y, int w, int height, int selected, int offset);
void wtui_tree_clear(void);
int  wtui_tree_add(int depth, const char *text, int expanded, int has_children);
int  wtui_tree_visible_count(void);
int  wtui_tree_toggle(int visible_idx);
int  wtui_tree_draw(int x, int y, int w, int height, int selected, int offset);
void wtui_progress(int x, int y, int w, int value, int max);
void wtui_progress_text(int x, int y, int w, int value, int max);
void wtui_spinner(int x, int y, int frame);

int  wtui_image_kitty(int x, int y, int cols, int rows, const char *png_path);
int  wtui_image_sixel(int x, int y, const char *pnm_path);

#endif
