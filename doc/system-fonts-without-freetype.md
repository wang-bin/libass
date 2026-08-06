# System fonts without FreeType (CoreText / PingFang)

This fork can render **Apple system fonts** (including macOS 15+ PingFang / `hvgl`) **without opening the font file in FreeType**. Outline acquisition uses Core Text; stroke and rasterization stay in libass.

## Problem

- On macOS 15 / iOS 18, `PingFangUI.ttc` uses Apple’s private **`hvgl`** glyph tables.
- Stock FreeType cannot open these faces ([libass#828](https://github.com/libass/libass/issues/828), [FreeType#1281](https://gitlab.freedesktop.org/freetype/freetype/-/issues/1281)).
- Upstream libass’s Core Text **provider** only resolves a **file path**; the face is still opened with `FT_New_Face`, so selection succeeds and open fails.

Apple’s guidance is to use Core Text APIs rather than parsing private font files. `CTFontCreatePathForGlyph` and `CTFontCopyTable` expose what the system can render without understanding `hvgl`.

## Goal and non-goals

| Scenario | FreeType dependency |
|----------|---------------------|
| macOS / iOS **system** fonts (including PingFang `hvgl`) | **Not required** — CoreText `ASS_Face` |
| Embedded / portable TTF / OTF dropped by the user | Usually **still FreeType** |
| Linux | Keep FreeType (no equivalent system outline API in this work) |

**Not** done here:

- Replacing the ASS pipeline with system `DrawText`
- Pixel-perfect VSFilter / GDI stroke matching
- Removing FreeType on every platform

## Architecture

```text
CoreText match  →  keep CTFontDescriptor
                →  open_face → ASS_Face (CoreText)
                →  CTFontCreatePathForGlyph / CTFontCopyTable
                →  ASS_Outline → existing stroke / raster
```

### `ASS_Face`

Opaque face backend used by font, shaper, and render paths instead of raw `FT_Face`:

- open (path / memory stream / **native handle**, e.g. `CTFontDescriptor`)
- `set_size`, metrics, weight / style, `char_index`
- `get_glyph_outline` → `ASS_Outline` + advance
- `get_table` / `reference_table` → blobs for HarfBuzz (`hb_face_create_for_tables`)

Backends:

| Backend | Sources | Role |
|---------|---------|------|
| FreeType | `ass_face_ft.c` | Default; embedded and portable files |
| CoreText | `ass_face_coretext.c` | Apple system fonts; never calls `FT_New_Face` on the matched face |

### CoreText provider

`ass_coretext.c` keeps a `CTFontDescriptor` (and charset) on each registered font and implements `open_face` so fontselect prefers the native face over a FreeType file open.

## Build options

### Meson

```bash
# Default on Darwin: FreeType if available + Core Text
meson setup build -Dtest=enabled

# Apple only: system fonts via Core Text, no FreeType link
meson setup build-noft -Dfreetype=disabled -Dtest=enabled
```

On non-Darwin hosts, FreeType remains required. On Darwin, either FreeType or Core Text must be present.

### Autotools

```bash
./configure                 # FreeType when found
./configure --disable-freetype   # Darwin + Core Text only
```

### CMake (`projects/libass`)

- FreeType on by default (`CONFIG_FREETYPE`).
- On Apple: `LIBASS_WITHOUT_FREETYPE=ON` drops the FreeType face backend (CoreText only).

## Tests

| Program | Backend | Notes |
|---------|---------|--------|
| `test/pingfang_ct` | CoreText provider | PingFang SC + Helvetica; no font path argument |
| `test/pingfang_ft` | FreeType file path | `pingfang_ft /path/to/PingFang*.ttc` |

Meson (with `-Dtest=enabled`):

```bash
meson compile -C build
./build/test/pingfang_ct
./build/test/pingfang_ft /path/to/font.ttc   # needs CONFIG_FREETYPE
meson test -C build pingfang_coretext
```

CMake builds the same executables when CoreText / FreeType are enabled (`pingfang_ct`, `pingfang_ft`). `ctest -R pingfang_coretext` runs the CoreText smoke test.

**Expectation:** CoreText test should **PASS** on Sequoia+ with PingFang available. FreeType test often **FAIL**s on `hvgl` PingFangUI — that contrast is intentional.

## Limitations

- Hinting / spacing can differ from FreeType autohint; document “system fonts use the platform backend” for product UX.
- If CoreText omits some OpenType tables, complex scripts need extra testing; typical CJK ASS still works.
- This is a **product / fork** fix for #828-class failures; upstream may keep treating it as a FreeType / Apple format issue.

## Key source files

- `libass/ass_face.h`, `ass_face_priv.h`, `ass_face.c` — API and dispatch
- `libass/ass_face_ft.c` — FreeType backend
- `libass/ass_face_coretext.c` — CoreText backend
- `libass/ass_coretext.c` — provider + `open_face`
- `libass/ass_font.c`, `ass_fontselect.c`, `ass_shaper.c`, `ass_render.c` — consumers
- `test/pingfang_ct.c`, `test/pingfang_ft.c` — smoke tests

Chinese version: [system-fonts-without-freetype.cn.md](system-fonts-without-freetype.cn.md).
