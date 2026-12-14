WIND ?= $(if $(wildcard ../bin/wind),../bin/wind,wind)
CFLAGS ?= -O2 -Wall -Wextra

.PHONY: all check clean
all: tui-demo

check:
	$(WIND) check app.wnd

tui-demo: $(wildcard *.wnd bindings/*.windbind native/*.h) .build/libwind_tui.a
	cd .build && CPATH="$(CURDIR)/native" LIBRARY_PATH="$(CURDIR)/.build" $(if $(findstring /,$(WIND)),$(abspath $(WIND)),$(WIND)) build --cc ../link.sh ../app.wnd
	mv .build/app $@

.build/libwind_tui.a: .build/wind_tui.o
	$(AR) rcs $@ $^

.build/wind_tui.o: native/wind_tui.c native/wind_tui.h
	@mkdir -p .build
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf .build tui-demo
