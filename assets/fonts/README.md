<p align="right">
  <a href="README.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Application Fonts

Generated LVGL bitmap fonts for the bandu voice companion application
(`feature/bandu-ws-voice`). Both fonts cover printable ASCII (`U+0020-U+007E`)
plus the exact Simplified Chinese inventory used by the application's UI
strings in `main/app_ui.c`.

| File | Size / bpp | Used by | Source and license |
| --- | --- | --- | --- |
| `app_font_24.c` | 24 px, 4 bpp, uncompressed | Title and phase text (`main/app_ui.c`) | Generated from `DroidSans.ttf` (Latin) + `DroidSansFallback.ttf` (CJK), Android Open Source Project, Apache License 2.0 |
| `app_font_16.c` | 16 px, 4 bpp, uncompressed | Status, hints, toasts, turn/battery labels (`main/app_ui.c`) | Same as above |

Both source fonts are required: `DroidSansFallback.ttf` carries the CJK
ideographs but **no digits or Latin letters** — generating from it alone
silently drops the whole `--range` request and the UI shows placeholder boxes
for ASCII. `tests/test_app_font_coverage.py` locks this down.

## Character inventory (51 non-ASCII code points)

The exact inventory lives in [`app_font_symbols.txt`](app_font_symbols.txt) —
the 51 non-ASCII characters used by the application's UI strings — plus
printable ASCII. The inventory is derived from the display string literals of
`main/app_ui.c`; regenerate both fonts whenever UI text changes.
`tools/check_glyphs.py` (run by `./tools/validate.sh --static`) enforces that
every non-ASCII string literal in `main/` is covered.

## Conversion command

`lv_font_conv` 1.5.2 (`npm install lv_font_conv@1.5.2`), run from the
repository root with `<SYMBOLS>` replaced by the inventory above:

```bash
lv_font_conv \
  --font /path/to/DroidSans.ttf --range 0x20-0x7E \
  --font /path/to/DroidSansFallback.ttf --symbols <SYMBOLS> \
  --size 24 --bpp 4 --format lvgl --no-compress \
  --lv-include lvgl.h \
  --output assets/fonts/app_font_24.c
# repeat with --size 16 and --output assets/fonts/app_font_16.c
```

The exact command is also embedded in the header of each generated file.

## Integration

`main/CMakeLists.txt` compiles both sources via `target_sources()`; `main/app_ui.c`
declares them with `LV_FONT_DECLARE(app_font_16)` / `LV_FONT_DECLARE(app_font_24)`
and selects them per widget. No Kconfig font options are required.

## Source note

The source fonts are taken from the Android SDK platform fonts shipped on the
build machine (`platforms/android-*/data/fonts/DroidSans.ttf` and
`DroidSansFallback.ttf`); AOSP publishes them under Apache 2.0, which permits
redistribution of the generated derivative. If your environment lacks them,
any licensed TTF pair covering the inventory plus ASCII can be substituted by
rerunning the commands above.
