[Русский](README.md)

# wind-tui

A TUI library for Wind on raw ANSI and `termios`. A frame is built into a grid of cells and sent to the terminal in one `write()`, and only the cells that differ from the previous frame go out.

## Dependencies

Builds for Linux x86_64 with glibc:

- Wind 4.0.0 (`wind`, `wndpkg`), `bubblewrap`, `binutils`
- `gcc`, `make`

## Build and run

```sh
make check
make
./tui-demo
```

`tui-demo` shows a menu, a progress bar, Cyrillic text, clipping strings to width and redrawing after the window is resized.

## API

### Init and size

| Function | What it does |
| --- | --- |
| `wtui_init()` | Raw mode on, alt screen on, cursor hidden, `SIGWINCH` handler installed |
| `wtui_shutdown()` | Puts the terminal back the way it was |
| `wtui_width()`, `wtui_height()` | Terminal size in columns and rows |
| `wtui_resized()` | Returns `1` if the size changed since the last call, then clears the flag |
| `wtui_key()` | Reads a key, arrows come back as `WTUI_KEY_UP` and friends |

`wtui_width()` and `wtui_height()` cache the value and ask again after `SIGWINCH`. The `wtui_resized()` flag is set on an actual size change, not on every signal.

### Text width

| Function | What it does |
| --- | --- |
| `wtui_strwidth(s)` | Width of a string in columns, by `wcwidth` |
| `wtui_text_clip(x, y, maxw, s)` | Draws `s` clipped to `maxw` columns and padded with spaces |

`wtui_text()` and the other drawing functions walk UTF-8 sequences, not bytes. Cyrillic takes one column, CJK takes two, so borders and columns stay lined up. `wtui_text_clip()` never cuts a multibyte sequence in half: a wide character that does not fit in what is left of the line is dropped whole. The return value is the clipped string without padding.

```wind
wind_tui.wtui_text_clip(2, 10, 32, "Терминал: ${w}x${h}")
int.n = wind_tui.wtui_strwidth("Настройки") // 9
```

### Drawing

`wtui_clear()`, `wtui_color(fg, bg)`, `wtui_fg(fg)`, `wtui_bold()`, `wtui_dim()`, `wtui_underline()`, `wtui_reverse()`, `wtui_reset()`, `wtui_text(x, y, s)`, `wtui_rect(x, y, w, h, ch)`, `wtui_hline(x, y, w)`, `wtui_vline(x, y, h)`, `wtui_box(x, y, w, h, title)`, `wtui_bar(x, y, w, pct)`, `wtui_progress_label(x, y, w, pct, label)`, `wtui_menuitem(x, y, w, text, selected)`.

Colors are indexes into the 256 color palette, `-1` means the terminal default. Attributes and colors are applied to cells when they are drawn, so call order no longer affects text that is already on the grid.

`wtui_clear()` zeroes the frame grid and the shadow buffer: the next `wtui_present()` redraws the whole screen. Without `wtui_clear()` the previous frame stays and the new one is drawn over it.

### Cursor and presenting a frame

| Function | What it does |
| --- | --- |
| `wtui_cursor(x, y)` | Puts the visible cursor at `x, y` |
| `wtui_cursor(-1, -1)` | Hides the cursor |
| `wtui_present()` | Compares the frame with the previous one and sends the changed cells in one `write()` |

The cursor position only goes into the output when the coordinates change. After `wtui_shutdown()` the cursor is visible again.

## How the output works

The grid stores, for each cell, the glyph bytes, the width (1 or 2 columns), colors and attributes. On `wtui_present()` the library walks the rows, finds runs of changed cells, moves the cursor to the start of a run and prints just that run. The second column of a wide character is marked as a continuation and is not printed on its own. If the frame did not change, `wtui_present()` writes nothing to the terminal.

> [!NOTE]
> Experimental project. It may not work reliably.
