#define _POSIX_C_SOURCE 200809L
#include "wind_tui.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

/* Run fn with stdout redirected to a temp file, return its contents. */
static char *capture(void (*fn)(void)) {
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    FILE *tmp = tmpfile();
    dup2(fileno(tmp), STDOUT_FILENO);
    fn();
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    long size = ftell(tmp);
    rewind(tmp);
    char *buf = malloc((size_t)size + 1);
    size_t got = fread(buf, 1, (size_t)size, tmp);
    buf[got] = '\0';
    fclose(tmp);
    return buf;
}

static void draw_evil(void) {
    wtui_clear();
    wtui_text(0, 0, "a\x1b[31mred\x1b]8;;http://x\a link\x07\x9b\xc3\x28");
    wtui_present();
}

static void draw_plain(void) {
    wtui_text(0, 1, "hello");
    wtui_present();
}

static void draw_cluster(void) {
    wtui_clear();
    wtui_fg_rgb(10, 20, 30);
    wtui_text(0, 0, "e\xcc\x81\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9x");
    wtui_reset();
    wtui_fg(999);
    wtui_text(0, 1, "clamp");
    wtui_reset();
    wtui_present();
}

static void draw_wave(void) {
    wtui_clear();
    wtui_underline_wave();
    wtui_underline_color_rgb(255, 0, 0);
    wtui_text(0, 0, "typo");
    wtui_reset();
    wtui_present();
}

static void draw_widgets(void) {
    wtui_clear();
    wtui_list_draw(0, 0, 12, 3, 9, 0);
    wtui_table_draw(0, 4, 20, 4, 0, 0);
    wtui_tree_draw(0, 9, 20, 3, 0, 0);
    wtui_progress_text(0, 13, 14, 1, 2);
    wtui_spinner(0, 14, 3);
    wtui_input_set("hello");
    wtui_input_draw(0, 15, 10, 1);
    wtui_present();
}

static int g_img_rc = -1;
static void draw_images(void) {
    FILE *f = fopen("/tmp/wtui_test.ppm", "wb");
    fputs("P6\n2 2\n255\n", f);
    unsigned char px[12] = {255,0,0, 0,255,0, 0,0,255, 255,255,255};
    fwrite(px, 1, 12, f);
    fclose(f);
    f = fopen("/tmp/wtui_test.png", "wb");
    fwrite("\x89PNG\r\n\x1a\n12345678", 1, 16, f);
    fclose(f);
    g_img_rc = wtui_image_sixel(0, 0, "/tmp/wtui_test.ppm");
    g_img_rc += wtui_image_kitty(0, 3, 10, 5, "/tmp/wtui_test.png") * 10;
    g_img_rc += wtui_image_sixel(0, 0, "/tmp/wtui_missing.ppm") * 100;
}

static void present_only(void) {
    wtui_present();
}

int main(void) {
    CHECK(wtui_strwidth("hello") == 5);
    CHECK(wtui_strwidth(NULL) == 0);
    /* Grapheme clusters occupy one cell. */
    CHECK(wtui_strwidth("e\xcc\x81") == 1);                          /* e + combining acute */
    CHECK(wtui_strwidth("\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9") == 2); /* ZWJ pair */
    CHECK(wtui_strwidth("\xf0\x9f\x87\xba\xf0\x9f\x87\xa6") == 2);             /* flag */
    CHECK(wtui_strwidth("\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd") == 2);             /* skin tone */
    CHECK(wtui_strwidth("\xe2\x9d\xa4\xef\xb8\x8f") == 2);                       /* heart + VS16 */
    CHECK(wtui_strwidth("1\xef\xb8\x8f\xe2\x83\xa3") == 2);                      /* keycap */

    /* Flex layout: fixed + percent + weighted shares add up. */
    CHECK(wtui_percent(80, 25) == 20);
    wtui_layout_clear();
    wtui_layout_fixed(10);
    wtui_layout_percent(25);
    wtui_layout_flex(1);
    wtui_layout_flex(2);
    CHECK(wtui_layout_compute(100) == 4);
    CHECK(wtui_layout_size(0) == 10);
    CHECK(wtui_layout_size(1) == 25);
    CHECK(wtui_layout_size(2) + wtui_layout_size(3) == 65);
    CHECK(wtui_layout_size(3) > wtui_layout_size(2));
    CHECK(wtui_layout_offset(3) == 10 + 25 + wtui_layout_size(2));
    wtui_layout_clear();
    wtui_layout_flex_minmax(1, 5, 8);
    wtui_layout_flex(1);
    wtui_layout_compute(100);
    CHECK(wtui_layout_size(0) == 8);
    CHECK(wtui_layout_size(1) == 92);

    /* Widgets: scroll math, input editing, tree visibility. */
    CHECK(wtui_scroll_offset(0, 0, 5, 20) == 0);
    CHECK(wtui_scroll_offset(7, 0, 5, 20) == 3);
    CHECK(wtui_scroll_offset(19, 0, 5, 20) == 15);
    CHECK(wtui_scroll_offset(2, 10, 5, 20) == 2);
    wtui_input_clear();
    CHECK(wtui_input_key('h') == 1);
    CHECK(wtui_input_key('i') == 1);
    CHECK(strcmp(wtui_input_text(), "hi") == 0);
    CHECK(wtui_input_key(WTUI_KEY_LEFT) == 1);
    CHECK(wtui_input_key('!') == 1);
    CHECK(strcmp(wtui_input_text(), "h!i") == 0);
    CHECK(wtui_input_key(WTUI_KEY_BS) == 1);
    CHECK(strcmp(wtui_input_text(), "hi") == 0);
    CHECK(wtui_input_key(WTUI_KEY_ENTER) == 2);
    wtui_input_set("a\xd0\xb1" "c"); /* a + cyrillic be + c */
    CHECK(wtui_input_key(WTUI_KEY_BS) == 1);
    CHECK(wtui_input_key(WTUI_KEY_BS) == 1);
    CHECK(strcmp(wtui_input_text(), "a") == 0);
    wtui_tree_clear();
    wtui_tree_add(0, "root", 0, 1);
    wtui_tree_add(1, "child", 0, 0);
    wtui_tree_add(0, "other", 0, 0);
    CHECK(wtui_tree_visible_count() == 2);
    CHECK(wtui_tree_toggle(0) == 1);
    CHECK(wtui_tree_visible_count() == 3);
    wtui_list_clear();
    for (int i = 0; i < 10; i++) wtui_list_add("item");
    CHECK(wtui_list_count() == 10);
    wtui_table_clear();
    wtui_table_add_cell("name");
    wtui_table_add_cell("size");
    wtui_table_add_row();
    wtui_table_add_cell("a.txt");
    wtui_table_add_cell("12");
    CHECK(wtui_table_rows() == 2);

    wtui_init();
    char *frame = capture(draw_evil);
    /* The ESC bytes from the text must not reach the terminal: the
       sequence shows up as literal replacement chars plus "[31m". */
    CHECK(strstr(frame, "\x1b[31m") == NULL);
    CHECK(strstr(frame, "\x1b]8") == NULL);
    CHECK(strstr(frame, "\xef\xbf\xbd[31mred") != NULL);
    CHECK(strchr(frame, '\a') == NULL);
    free(frame);

    /* A failed present (stdout is /dev/full) must not mark the frame
       as shown: the next present clears and redraws everything. */
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    int full = open("/dev/full", O_WRONLY);
    CHECK(full >= 0);
    dup2(full, STDOUT_FILENO);
    draw_plain();
    dup2(saved, STDOUT_FILENO);
    close(saved);
    close(full);
    frame = capture(present_only);
    CHECK(strstr(frame, "\x1b[2J") != NULL);
    CHECK(strstr(frame, "hello") != NULL);
    free(frame);

    /* And once it landed, an unchanged frame writes nothing. */
    frame = capture(present_only);
    CHECK(frame[0] == '\0');
    free(frame);

    /* Input: sequences split across reads stay whole. */
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    int saved_in = dup(STDIN_FILENO);
    dup2(pipefd[0], STDIN_FILENO);
    close(pipefd[0]);
    int wfd = pipefd[1];

    CHECK(write(wfd, "\x1b[A", strlen("\x1b[A")) == (ssize_t)strlen("\x1b[A"));
    CHECK(wtui_key() == WTUI_KEY_UP);
    CHECK(write(wfd, "\x1b[5~\x1b[H\x1b[Z\x1b[15~", strlen("\x1b[5~\x1b[H\x1b[Z\x1b[15~")) == (ssize_t)strlen("\x1b[5~\x1b[H\x1b[Z\x1b[15~"));
    CHECK(wtui_key() == WTUI_KEY_PGUP);
    CHECK(wtui_key() == WTUI_KEY_HOME);
    CHECK(wtui_key() == WTUI_KEY_SHIFT_TAB);
    CHECK(wtui_key() == WTUI_KEY_F5);
    CHECK(write(wfd, "\x1bx", strlen("\x1bx")) == (ssize_t)strlen("\x1bx"));
    CHECK(wtui_key() == WTUI_KEY_ALT_BASE + 'x');
    /* Unknown sequence is consumed, the next key still works. */
    CHECK(write(wfd, "\x1b[999~q", strlen("\x1b[999~q")) == (ssize_t)strlen("\x1b[999~q"));
    CHECK(wtui_key() == WTUI_KEY_NONE);
    CHECK(wtui_key() == 'q');
    /* Arrow split in two writes a few ms apart: not Escape. */
    CHECK(write(wfd, "\x1b", strlen("\x1b")) == (ssize_t)strlen("\x1b"));
    pid_t pid = fork();
    if (pid == 0) {
        struct timespec ts = {0, 5000000}; nanosleep(&ts, NULL);
        if (write(wfd, "[B", 2) != 2) _exit(1);
        _exit(0);
    }
    CHECK(wtui_key() == WTUI_KEY_DOWN);
    int status = 0;
    waitpid(pid, &status, 0);
    /* Incomplete sequence: NONE for now, completes on the next call. */
    CHECK(write(wfd, "\x1b[", strlen("\x1b[")) == (ssize_t)strlen("\x1b["));
    CHECK(wtui_key() == WTUI_KEY_NONE);
    CHECK(write(wfd, "C", strlen("C")) == (ssize_t)strlen("C"));
    CHECK(wtui_key() == WTUI_KEY_RIGHT);
    /* Mouse (SGR) and bracketed paste, paste split across writes. */
    const char *mouse = "\x1b[<0;11;6M\x1b[<0;11;6m";
    CHECK(write(wfd, mouse, strlen(mouse)) == (ssize_t)strlen(mouse));
    CHECK(wtui_key() == WTUI_KEY_MOUSE);
    CHECK(wtui_mouse_button() == 0 && wtui_mouse_pressed() == 1);
    CHECK(wtui_mouse_x() == 10 && wtui_mouse_y() == 5);
    CHECK(wtui_key() == WTUI_KEY_MOUSE);
    CHECK(wtui_mouse_pressed() == 0);
    const char *paste1 = "\x1b[200~hello \x1b[31m not a key";
    CHECK(write(wfd, paste1, strlen(paste1)) == (ssize_t)strlen(paste1));
    CHECK(wtui_key() == WTUI_KEY_NONE);
    const char *paste2 = " tail\x1b[201~z";
    CHECK(write(wfd, paste2, strlen(paste2)) == (ssize_t)strlen(paste2));
    CHECK(wtui_key() == WTUI_KEY_PASTE);
    CHECK(strcmp(wtui_paste_text(), "hello \x1b[31m not a key tail") == 0);
    CHECK(wtui_paste_truncated() == 0);
    CHECK(wtui_key() == 'z');
    /* Kitty keyboard sequences and modified arrows. */
    const char *kitty = "\x1b[105;5u\x1b[1;5A\x1b[27u\x1b[57364u";
    CHECK(write(wfd, kitty, strlen(kitty)) == (ssize_t)strlen(kitty));
    CHECK(wtui_key() == 'i');
    CHECK(wtui_key_modifiers() == 4);
    CHECK(wtui_key_codepoint() == 105);
    CHECK(wtui_key() == WTUI_KEY_UP);
    CHECK(wtui_key_modifiers() == 4);
    CHECK(wtui_key() == WTUI_KEY_ESC);
    CHECK(wtui_key() == WTUI_KEY_KITTY_BASE + 57364);
    /* Lone Escape. */
    CHECK(write(wfd, "\x1b", strlen("\x1b")) == (ssize_t)strlen("\x1b"));
    CHECK(wtui_key() == WTUI_KEY_ESC);
    CHECK(wtui_key() == WTUI_KEY_NONE);

    dup2(saved_in, STDIN_FILENO);
    close(saved_in);
    close(wfd);

    frame = capture(draw_cluster);
    CHECK(strstr(frame, "\x1b[38;2;10;20;30m") != NULL);
    CHECK(strstr(frame, "e\xcc\x81\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9x") != NULL);
    CHECK(strstr(frame, "\x1b[38;5;255m") != NULL);
    CHECK(strstr(frame, "38;5;999") == NULL);
    free(frame);

    frame = capture(draw_widgets);
    CHECK(strstr(frame, "item") != NULL);
    CHECK(strstr(frame, "name") != NULL);
    CHECK(strstr(frame, "root") != NULL);
    CHECK(strstr(frame, "50%") != NULL);
    free(frame);

    frame = capture(draw_wave);
    CHECK(strstr(frame, "\x1b[4:3m") != NULL);
    CHECK(strstr(frame, "\x1b[58;2;255;0;0m") != NULL);
    free(frame);

    frame = capture(draw_images);
    CHECK(g_img_rc == 11);
    CHECK(strstr(frame, "\x1bPq") != NULL);
    CHECK(strstr(frame, "#215;2;100;100;100") != NULL);
    CHECK(strstr(frame, "\x1b_Ga=T,f=100,c=10,r=5,m=0;") != NULL);
    free(frame);

    wtui_shutdown();
    if (fails) {
        fprintf(stderr, "%d checks failed\n", fails);
        return 1;
    }
    printf("all tui checks passed\n");
    return 0;
}
