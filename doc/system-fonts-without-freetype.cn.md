# 系统字体绕过 FreeType（CoreText / PingFang）

本 fork 可在 **不经过 FreeType 打开字体文件** 的情况下渲染 **Apple 系统字体**（含 macOS 15+ PingFang / `hvgl`）。轮廓由 Core Text 取得；描边与栅格化仍走 libass 自有管线。

## 问题背景

- macOS 15 / iOS 18 自带的 `PingFangUI.ttc` 使用私有 **`hvgl`** 字形表。
- 标准 FreeType **无法打开**（见 [libass#828](https://github.com/libass/libass/issues/828)、[FreeType#1281](https://gitlab.freedesktop.org/freetype/freetype/-/issues/1281)）。
- 上游 libass 的 Core Text **provider** 只解析出 **文件路径**，真正开 face 仍是 `FT_New_Face`，因此「选字成功、开字失败」。

Apple 建议通过 Core Text API 使用系统字，而不是解析私有字体包。`CTFontCreatePathForGlyph` / `CTFontCopyTable` 能拿到系统可渲染的轮廓与表数据，而无需理解 `hvgl`。

## 目标与非目标

| 场景 | 是否依赖 FreeType |
|------|-------------------|
| macOS / iOS **系统字体**（含 PingFang `hvgl`） | **可不依赖** — CoreText `ASS_Face` |
| 字幕嵌入字体 / 用户提供的可移植 TTF、OTF | **通常仍要 FreeType** |
| Linux | 保留 FreeType（本改造未提供等价系统取轮廓 API） |

**明确不做：**

- 用系统 `DrawText` 整段画字替代 ASS 管线
- 追求与 VSFilter / GDI 像素级描边一致
- 以「全平台去掉 FreeType」为成功标准

## 架构

```text
CoreText 选字体  →  保留 CTFontDescriptor
                 →  open_face → ASS_Face（CoreText）
                 →  CTFontCreatePathForGlyph / CTFontCopyTable
                 →  ASS_Outline → 现有描边 / 栅格
```

### `ASS_Face`

渲染、塑形（HarfBuzz）不再直接持有 `FT_Face`，而是通过不透明 `ASS_Face`：

- 打开：路径 / 内存流 / **平台原生句柄**（如 `CTFontDescriptor`）
- `set_size`、metrics、字重 / 样式、`char_index`
- `get_glyph_outline` → `ASS_Outline` + advance
- `get_table` / `reference_table` → 供 HarfBuzz 的表 blob

后端：

| 后端 | 源文件 | 作用 |
|------|--------|------|
| FreeType | `ass_face_ft.c` | 默认；嵌入与可移植字体文件 |
| CoreText | `ass_face_coretext.c` | Apple 系统字体；**禁止**对该 face 再 `FT_New_Face` |

### CoreText provider

`ass_coretext.c` 在注册字体时保留 `CTFontDescriptor`（及 charset），并实现 `open_face`；fontselect 优先走原生打开，而不是把路径交给 FreeType。

## 构建选项

### Meson

```bash
# Darwin 默认：有 FreeType 则链上，并启用 Core Text
meson setup build -Dtest=enabled

# 仅 Apple：系统字走 CoreText，不链 FreeType
meson setup build-noft -Dfreetype=disabled -Dtest=enabled
```

非 Darwin 仍必须提供 FreeType。Darwin 上 FreeType 与 CoreText 至少其一可用。

### Autotools

```bash
./configure
./configure --disable-freetype   # 仅 Darwin + Core Text
```

### CMake（`projects/libass`）

- 默认开启 FreeType（`CONFIG_FREETYPE`）。
- Apple：`LIBASS_WITHOUT_FREETYPE=ON` 可去掉 FreeType face 后端（仅 CoreText）。

## 测试

| 程序 | 后端 | 说明 |
|------|------|------|
| `test/pingfang_ct` | CoreText provider | PingFang SC + Helvetica；无需字体路径参数 |
| `test/pingfang_ft` | FreeType 文件路径 | `pingfang_ft /path/to/PingFang*.ttc` |

Meson（`-Dtest=enabled`）：

```bash
meson compile -C build
./build/test/pingfang_ct
./build/test/pingfang_ft /path/to/font.ttc   # 需要 CONFIG_FREETYPE
meson test -C build pingfang_coretext
```

CMake 在启用 CoreText / FreeType 时分别生成 `pingfang_ct`、`pingfang_ft`。可用 `ctest -R pingfang_coretext` 跑 CoreText 冒烟测试。

**预期：** Sequoia+ 上有 PingFang 时，CoreText 测试应 **PASS**。对 `hvgl` 的 PingFangUI，FreeType 测试常 **FAIL** — 用于对照，属预期行为。

## 限制与风险

- Hinting / 字距可能与 FreeType autohint 有像素差；产品侧可说明「系统字体走平台后端」。
- 若经 CoreText 仍缺部分 OpenType 表，复杂脚本需实测；常见中日韩字幕一般可用。
- 这是针对 #828 类问题的 **fork / 产品侧** 方案；上游可能仍视其为 FreeType / Apple 格式问题。

## 关键源文件

- `libass/ass_face.h`、`ass_face_priv.h`、`ass_face.c` — 抽象与分发
- `libass/ass_face_ft.c` — FreeType 后端
- `libass/ass_face_coretext.c` — CoreText 后端
- `libass/ass_coretext.c` — provider 与 `open_face`
- `libass/ass_font.c`、`ass_fontselect.c`、`ass_shaper.c`、`ass_render.c` — 调用方
- `test/pingfang_ct.c`、`test/pingfang_ft.c` — 冒烟测试

英文版见 [system-fonts-without-freetype.md](system-fonts-without-freetype.md)。
