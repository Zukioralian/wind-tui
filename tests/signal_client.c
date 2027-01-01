#include "wind_tui.h"
#include <stdio.h>
#include <unistd.h>

/* Driven by tests/test_signals.py under a pty: enter the TUI, draw one
   frame, then wait to be killed. */
int main(void) {
    wtui_init();
    wtui_text(0, 0, "ready");
    wtui_present();
    fprintf(stderr, "READY\n");
    fflush(stderr);
    for (;;) pause();
    return 0;
}
