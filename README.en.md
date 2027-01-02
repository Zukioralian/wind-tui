[Русский](README.md)

# wind-tui

A TUI library for Wind on raw ANSI and `termios`. A frame is built into a grid of cells and only the difference from the previous frame goes to the terminal. Short writes are completed, and if a write fails the next frame redraws the whole screen instead of carrying on from the middle.

## Dependencies

Builds for Linux x86_64 with glibc:

- Wind 4.1.0 (`wind`, `wndpkg`), `bubblewrap`, `binutils`
- `gcc`, `make`

## Build and run

```sh
make check
make
./tui-demo
```

`tui-demo` shows a menu, a progress bar, Cyrillic text, clipping strings to width and redrawing after the window is resized.

Native tests without the Wind toolchain and without a real terminal: `make test-native`.

## API

### Init and size

| Function | What it does |
| --- | --- |
| `wtui_init()` | Raw mode on, alt screen on, cursor hidden, `SIGWINCH` handler installed |
| `wtui_shutdown()` | Puts the terminal back the way it was |
| `wtui_width()`, `wtui_height()` | Terminal size in columns and rows |
| `wtui_resized()` | Returns `1` if the size changed since the last call, then clears the flag |
| `wtui_key()` | Reads a key, arrows come back as `WTUI_KEY_UP` and friends |
| `wtui_set_mouse(on)` | Turns on SGR mouse reporting. Events come back as `WTUI_KEY_MOUSE`, details in `wtui_mouse_x/y/button/pressed()` |
| `wtui_set_bracketed_paste(on)` | Turns on bracketed paste. A paste comes back as `WTUI_KEY_PASTE`, text in `wtui_paste_text()` |
| `wtui_set_kitty_keyboard(on)` | Turns on the kitty keyboard protocol. Modifiers of the last key are in `wtui_key_modifiers()`, the codepoint in `wtui_key_codepoint()` |

`wtui_width()` and `wtui_height()` cache the value and ask again after `SIGWINCH`. The `wtui_resized()` flag is set on an actual size change, not on every signal.

The terminal is put back not only by `wtui_shutdown()`: handlers for `SIGINT`, `SIGTERM`, `SIGHUP` and `SIGQUIT` restore the modes and the alt screen, then the process dies by the same signal. `Ctrl-Z` suspends with the terminal restored, and after `fg` the library takes the terminal back and asks for a full redraw.

`wtui_key()` parses escape sequences whole, even when they arrive in two reads: an arrow never falls apart into `Esc` plus a tail. A lone `Esc` is reported after a short wait, and an incomplete sequence stays buffered for its continuation. Beyond arrows there are `WTUI_KEY_HOME/END/PGUP/PGDN/DEL/INS`, `WTUI_KEY_F1` to `WTUI_KEY_F12`, `WTUI_KEY_SHIFT_TAB`, and `Alt+key` as `WTUI_KEY_ALT_BASE + byte`. Mouse reporting and bracketed paste are off by default, so terminal text selection keeps working until the app asks.

### Text width

| Function | What it does |
| --- | --- |
| `wtui_strwidth(s)` | Width of a string in columns, by `wcwidth` |
| `wtui_text_clip(x, y, maxw, s)` | Draws `s` clipped to `maxw` columns and padded with spaces |

`wtui_text()` and the other drawing functions walk grapheme clusters, not bytes and not codepoints: a letter with a combining accent, an emoji with a skin tone, ZWJ sequences and flags each take one cell. Cyrillic takes one column, CJK and emoji take two, so borders and columns stay lined up. Control characters and broken UTF-8 in text become U+FFFD and tab becomes a space, so a string with `ESC` inside cannot inject its own escape sequence into the frame. `wtui_text_clip()` never cuts a multibyte sequence in half: a wide character that does not fit in what is left of the line is dropped whole. The return value is the clipped string without padding.

```wind
wind_tui.wtui_text_clip(2, 10, 32, "Терминал: ${w}x${h}")
int.n = wind_tui.wtui_strwidth("Настройки") // 9
```

### Drawing

`wtui_clear()`, `wtui_color(fg, bg)`, `wtui_fg(fg)`, `wtui_bold()`, `wtui_dim()`, `wtui_underline()`, `wtui_reverse()`, `wtui_reset()`, `wtui_text(x, y, s)`, `wtui_rect(x, y, w, h, ch)`, `wtui_hline(x, y, w)`, `wtui_vline(x, y, h)`, `wtui_box(x, y, w, h, title)`, `wtui_bar(x, y, w, pct)`, `wtui_progress_label(x, y, w, pct, label)`, `wtui_menuitem(x, y, w, text, selected)`.

Colors are indexes into the 256 color palette, `-1` means the terminal default, and values outside 0..255 are clamped. Truecolor is `wtui_fg_rgb(r, g, b)`, `wtui_bg_rgb(r, g, b)` and `wtui_color_rgb(...)`. Attributes and colors are applied to cells when they are drawn, so call order no longer affects text that is already on the grid.

`wtui_clear()` zeroes the frame grid and the shadow buffer: the next `wtui_present()` redraws the whole screen. Without `wtui_clear()` the previous frame stays and the new one is drawn over it.

### Cursor and presenting a frame

| Function | What it does |
| --- | --- |
| `wtui_cursor(x, y)` | Puts the visible cursor at `x, y` |
| `wtui_cursor(-1, -1)` | Hides the cursor |
| `wtui_present()` | Compares the frame with the previous one and sends the changed cells, completing short writes |

The cursor position only goes into the output when the coordinates change. After `wtui_shutdown()` the cursor is visible again.

## How the output works

The grid stores, for each cell, the glyph bytes, the width (1 or 2 columns), colors and attributes. On `wtui_present()` the library walks the rows, finds runs of changed cells, moves the cursor to the start of a run and prints just that run. The second column of a wide character is marked as a continuation and is not printed on its own. If the frame did not change, `wtui_present()` writes nothing to the terminal.


### Widgets, layout and graphics

A scrolling list with a scrollbar: `wtui_list_clear()`, `wtui_list_add(text)`, `wtui_list_draw(x, y, w, h, selected, offset)`. The scroll offset comes back as the return value, keep it between frames. The same math on its own: `wtui_scroll_offset(selected, offset, h, count)`.

A text input: `wtui_input_set(text)`, feed `wtui_input_key(key)` with `wtui_key()` values, read `wtui_input_text()`, draw with `wtui_input_draw(x, y, w, focused)`. The cursor moves by characters, Backspace deletes a whole UTF-8 character, Ctrl+U and Ctrl+W work, bracketed paste inserts. A return of `2` means Enter.

A table: `wtui_table_clear()`, `wtui_table_add_cell(text)`, `wtui_table_add_row()`, `wtui_table_draw(x, y, w, h, selected, offset)`. The first row is the header, column widths follow the widest cell and shrink proportionally when space runs out.

A tree: `wtui_tree_add(depth, text, expanded, has_children)`, `wtui_tree_toggle(visible_idx)`, `wtui_tree_visible_count()`, `wtui_tree_draw(x, y, w, h, selected, offset)`. Selection counts visible rows, a collapsed node hides its subtree.

Progress: `wtui_progress(x, y, w, value, max)` with fractional blocks, `wtui_progress_text(...)` adds a percent label, `wtui_spinner(x, y, frame)` spins by frame number.

Layout: `wtui_layout_clear()`, then segments from `wtui_layout_fixed(cells)`, `wtui_layout_percent(pct)`, `wtui_layout_flex(weight)` and the min/max variants. `wtui_layout_compute(total)` hands out cells: fixed and percent segments first, the rest split by weight. Offsets and sizes come from `wtui_layout_offset(i)` and `wtui_layout_size(i)`. The same builder serves rows and columns.

Underlines: `wtui_underline_style(style)` with 1 straight, 2 double, 3 curly wave, 4 dotted, 5 dashed. `wtui_underline_wave()` is the short form, `wtui_underline_color(idx)` and `wtui_underline_color_rgb(r, g, b)` set the color. A terminal without styled underlines shows a plain one.

Graphics: `wtui_image_kitty(x, y, cols, rows, png_path)` sends a PNG through the kitty graphics protocol, `wtui_image_sixel(x, y, pnm_path)` draws a PNM image (P6 or P3) as sixel with a 6x6x6 palette. Images go straight to the terminal, outside the cell grid: call after `wtui_present()`, keep the covered cells blank, and redraw the image when the frame under it changes. A terminal without support ignores the sequences.

Every function in the bindings is declared `main_only`: there is one terminal, call the library from the main thread. An example with all the widgets is in `examples/widgets.wnd`, and `make check` checks it too.

> [!NOTE]
> Experimental project. It may not work reliably.
