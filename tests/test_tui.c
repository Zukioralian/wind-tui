#include "wind_tui.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void) {
    CHECK(wtui_strwidth("hello") == 5);
    CHECK(wtui_strwidth(NULL) == 0);
    if (fails) {
        fprintf(stderr, "%d checks failed\n", fails);
        return 1;
    }
    printf("all tui checks passed\n");
    return 0;
}
