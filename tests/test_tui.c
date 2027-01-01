#define _POSIX_C_SOURCE 200809L
#include "wind_tui.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static void present_only(void) {
    wtui_present();
}

int main(void) {
    CHECK(wtui_strwidth("hello") == 5);
    CHECK(wtui_strwidth(NULL) == 0);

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

    wtui_shutdown();
    if (fails) {
        fprintf(stderr, "%d checks failed\n", fails);
        return 1;
    }
    printf("all tui checks passed\n");
    return 0;
}
