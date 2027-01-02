WIND ?= $(if $(wildcard ../bin/wind),../bin/wind,wind)
WNDPKG ?= $(if $(wildcard ../bin/wndpkg),../bin/wndpkg,wndpkg)
CFLAGS ?= -O2 -Wall -Wextra

.PHONY: all package check clean test-native
all: tui-demo

package: .build/package/wind.toml

.build/package/wind.toml: bindings/wind.toml.in .build/libwind_tui.a native/wind_tui.h
	mkdir -p .build/package/include .build/package/lib
	cp native/wind_tui.h .build/package/include/
	cp .build/libwind_tui.a .build/package/lib/
	sed "s/@SHA256@/$$(sha256sum .build/libwind_tui.a | cut -d' ' -f1)/" $< > $@

wind.lock: .build/package/wind.toml
	@mkdir -p .build/env
	# Keep wndpkg from resolving the previous lock in the parent project.
	@touch .build/env/wind.toml
	@rm -f .build/env/wind.lock
	cd .build/env && $(if $(findstring /,$(WNDPKG)),$(abspath $(WNDPKG)),$(WNDPKG)) install --offline --local ../package
	mv .build/env/wind.lock $@

check: wind.lock
	$(WIND) check app.wnd
	for f in examples/*.wnd; do $(WIND) check $$f || exit 1; done

tui-demo: $(wildcard *.wnd) wind.lock
	cd .build && $(if $(findstring /,$(WIND)),$(abspath $(WIND)),$(WIND)) build ../app.wnd
	mv .build/app $@

.build/libwind_tui.a: .build/wind_tui.o
	$(AR) rcs $@ $^

.build/wind_tui.o: native/wind_tui.c native/wind_tui.h
	@mkdir -p .build
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf .build wind.lock wind.lock.guard tui-demo

# Native tests only: no Wind toolchain, no real terminal needed.
.build/test_tui: tests/test_tui.c .build/libwind_tui.a
	$(CC) $(CFLAGS) -Inative $< .build/libwind_tui.a -o $@

.build/signal_client: tests/signal_client.c .build/libwind_tui.a
	$(CC) $(CFLAGS) -Inative $< .build/libwind_tui.a -o $@

test-native: .build/test_tui .build/signal_client
	./.build/test_tui
	python3 tests/test_signals.py ./.build/signal_client
