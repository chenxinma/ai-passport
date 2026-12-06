<p align="right">
  <strong>简体中文</strong> · <a href="README.md">English</a>
</p>

# 应用字库

伴读语音应用（`feature/bandu-ws-voice`）的 LVGL 点阵字库生成物。两个字库均覆盖
可打印 ASCII（`U+0020-U+007E`）以及 `main/app_ui.c` 界面文案实际使用的全部
简体中文字符。

| 文件 | 尺寸 / 位深 | 用途 | 来源与许可 |
| --- | --- | --- | --- |
| `app_font_24.c` | 24 px，4 bpp，未压缩 | 标题与相位文案（`main/app_ui.c`） | 由 `DroidSans.ttf`（拉丁）+ `DroidSansFallback.ttf`（CJK）生成，均为 Android 开源项目，Apache License 2.0 |
| `app_font_16.c` | 16 px，4 bpp，未压缩 | 状态、按键提示、气泡、轮次/电量（`main/app_ui.c`） | 同上 |

两个源字库缺一不可：`DroidSansFallback.ttf` 只含汉字、**不含数字与拉丁字母**，
单用它生成会静默丢掉整个 `--range` 请求，界面上 ASCII 全部变成占位框。
`tests/test_app_font_coverage.py` 把该回归锁死。

## 字符清单（51 个非 ASCII 码位）

清单同时固化在 [`app_font_symbols.txt`](app_font_symbols.txt)：

```text
一中了伴倾克再出取后听启回在失完已开思按接断新未次正没消清确端第答考认试说请读败跳轮过连重错静音风麦，
```

另含可打印 ASCII。清单即 `main/app_ui.c` 中所有展示文案的非 ASCII 字符全集；
界面文案变化后需重新生成两个字库。`./tools/validate.sh --static` 会运行
`tools/check_glyphs.py`，强制 `main/` 中每个非 ASCII 字符串字面量都被覆盖。

## 转换命令

`lv_font_conv` 1.5.2（`npm install lv_font_conv@1.5.2`），在仓库根目录执行，
`<SYMBOLS>` 替换为上文清单：

```bash
lv_font_conv \
  --font /path/to/DroidSans.ttf --range 0x20-0x7E \
  --font /path/to/DroidSansFallback.ttf --symbols <SYMBOLS> \
  --size 24 --bpp 4 --format lvgl --no-compress \
  --lv-include lvgl.h \
  --output assets/fonts/app_font_24.c
# 同样参数改 --size 16 与 --output assets/fonts/app_font_16.c
```

每份生成文件的头部注释里也保留了当次实际执行的完整命令。

## 集成方式

`main/CMakeLists.txt` 通过 `target_sources()` 编译两份字源；`main/app_ui.c`
用 `LV_FONT_DECLARE(app_font_16)` / `LV_FONT_DECLARE(app_font_24)` 声明并在各
控件上显式选择，无需任何 Kconfig 字库选项。

## 来源说明

源字体取自构建机的 Android SDK 平台字体
（`platforms/android-*/data/fonts/DroidSans.ttf` 与 `DroidSansFallback.ttf`），
AOSP 以 Apache 2.0 发布，允许再分发生成的衍生点阵。若所在环境没有这两个
字体，可换用任何覆盖 ASCII 与上述清单的合规 TTF 组合，重跑上述命令即可。
