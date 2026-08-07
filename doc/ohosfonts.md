# OpenHarmony / HarmonyOS system fonts (ohosfonts)

[中文版 / Chinese](ohosfonts.cn.md)

This document explains how [`libass/ass_ohosfonts.c`](../libass/ass_ohosfonts.c) in this fork wires **OpenHarmony / HarmonyOS (OHOS)** system fonts into libass: architecture, font-selection strategy, design rationale, limitations, and roadmap.

Target API level: **12** (`OH_Drawing_FontMgr` / `MatchFamilyStyleCharacter` / FontParser are min-SDK and are **not** wrapped in `__builtin_available`). Only newer enumeration APIs (14 / 18) use `__builtin_available`.

---

## 1. Background: how libass selects fonts

When rendering ASS/SSA, libass does **not** paint a whole system text run. It:

1. Resolves a **font family** from Style / `\fn` (e.g. `Arial`, `Verdana`)
2. Asks a **font provider** to match a system or embedded face
3. Opens the path with FreeType, shapes with HarfBuzz, then strokes/rasters in libass

Providers by platform (same idea, different OS APIs):

| Platform | Provider | Typical capabilities |
|----------|----------|----------------------|
| Linux | Fontconfig | Aliases + **per-glyph fallback** |
| Windows | DirectWrite | Aliases + **per-glyph fallback** |
| Apple | CoreText | Aliases + **per-glyph fallback** |
| Android | androidfonts | Aliases from `fonts.xml` |
| **OHOS** | **ohosfonts** | Drawing enumeration + aliases + **per-glyph fallback** |

The hub is `ass_font_select()` in [`ass_fontselect.c`](../libass/ass_fontselect.c): if same-family match fails or a glyph is missing, it tries `default_family`, the provider’s **`get_fallback`**, then `default_font` path.

```mermaid
flowchart TD
  req["Request: family + bold/italic + codepoint"] --> sub["get_substitutions<br/>name aliases"]
  sub --> find["find_font<br/>family match + check_glyph"]
  find -->|hit| ok["Return path / face"]
  find -->|miss| def["default_family"]
  def -->|still miss| fb["get_fallback cross-family"]
  fb --> find2["find_font again<br/>match_extended_family"]
  find2 -->|hit| ok
  find2 -->|miss| path["path_default"]
  path -->|still none| fail["fontselect failed"]
```

**Takeaway:** Registering system font files is not enough. Without `get_fallback`, a Latin face such as `HarmonyOS Sans` **cannot switch** to `HarmonyOS Sans SC` / CJK for Han characters. See [§4](#4-selection-aliases-and-cross-family-fallback) for how aliases and fallback work, and [§5](#5-design-rationale-and-log-examples) for why and how to verify in logs.

---

## 2. Why OHOS needs its own provider

OHOS has **no** Fontconfig / DirectWrite / CoreText. System fonts live under `/system/fonts` and are queried via **Native Drawing** (`libnative_drawing.so`):

- Lists / descriptors: `FontParser`, `MatchFontDescriptors`, `GetSystemFontFullNamesByType`, …
- Character → typeface: `OH_Drawing_FontMgrMatchFamilyStyleCharacter` (API 12)

ohosfonts responsibilities:

1. **Enumerate** scalable system fonts into libass’s font list  
2. **Alias** common ASS Windows/CSS names onto HarmonyOS families  
3. **Cross-family fallback** when a glyph is missing  
4. Still open outlines with **FreeType** from disk paths (unlike the CoreText “system outline” backend)

```mermaid
flowchart LR
  subgraph app [Player / app]
    setFonts["ass_set_fonts<br/>ASS_FONTPROVIDER_AUTO or OHOSFONTS"]
  end

  subgraph libass [libass]
    select["ass_font_select"]
    provider["ass_ohosfonts"]
    ft["ASS_Face / FreeType"]
    render["Stroke / raster"]
  end

  subgraph ohos [OHOS Native Drawing]
    enumApi["Enumeration APIs<br/>12 / 14 / 18"]
    fontMgr["FontMgr<br/>MatchFamilyStyleCharacter"]
    disk["/system/fonts/*.ttf|ttc"]
  end

  setFonts --> select
  select --> provider
  provider --> enumApi
  provider --> fontMgr
  enumApi --> disk
  provider -->|"path + index"| ft
  ft --> disk
  ft --> render
```

---

## 3. Module structure and lifecycle

### 3.1 Entry and callbacks

`ass_ohosfonts_add_provider()` is registered as `ASS_FONTPROVIDER_OHOSFONTS` (short name `ohosfonts`) during fontselect init.

| Callback | Role |
|----------|------|
| `check_glyph` / `check_postscript` / `destroy_font` | Against opened `ASS_Face` (FreeType) |
| `get_substitutions` | Dynamic table: `GetSystemFontConfigInfo` + static ASS/CSS backup |
| `get_fallback` | FontMgr by character + static Unicode backup |
| `destroy_provider` | Destroy `OH_Drawing_FontMgr` and free substitutions |

Private state:

```c
typedef struct {
    OH_Drawing_FontMgr *font_mgr;  /* API 12, for get_fallback */
    ASS_FontMapping *substitutions;
    int n_substitutions;
} ProviderPrivate;
```

Substitution load order at provider create:

1. `OH_Drawing_GetSystemFontConfigInfo` — `fontGenericInfoSet[].aliasInfoSet` → family; named `fallbackGroupSet` (`groupName` non-empty) → first fallback family  
2. Seed static `font_substitutions[]` only for names not already mapped (system wins)  
3. Empty/`NULL` `groupName` fallback chains are **not** treated as aliases (they are for glyph fallback, still handled by `get_fallback`)

### 3.2 Font enumeration (runtime API fallback)

```mermaid
flowchart TD
  start["scan_fonts()"] --> a18{"ohos 18+ ?<br/>MatchFontDescriptors"}
  a18 -->|success, paths>0| done["Registration done"]
  a18 -->|else| a14{"ohos 14+ ?<br/>FullNames + Descriptor"}
  a14 -->|success| done
  a14 -->|else| a12["API 12 FontParser<br/>(min SDK, no available guard)"]
  a12 -->|success| done
  a12 -->|fail| warn["WARN: enumeration failed"]
```

For each font file:

1. `FT_New_Face` to probe `num_faces` (TTC supported)  
2. `add_face`: set `families`, `fullnames`, `weight`, `style_flags`, and **`extended_family`**  
3. `ass_face_ft_open` + `ass_font_provider_add_font`

`extended_family` is required: names returned by `get_fallback` are matched with `select_font(..., match_extended_family=true)`.

### 3.3 System font layout (sketch)

On OHOS, Latin and CJK are **split across files** (unlike a single global Arial):

```text
/system/fonts/
├── HarmonyOS_Sans.ttf          ← Latin / generic sans (hundreds of KB)
├── HarmonyOS_Sans_Italic.ttf
├── HarmonyOS_Sans_SC.ttf       ← Simplified Chinese (tens of MB)
├── HarmonyOS_Sans_TC.ttf       ← Traditional Chinese
├── NotoSansCJK-Regular.ttc     ← CJK coverage
├── NotoSans[wdth,wght].ttf     ← multi-script Noto
├── HMSymbolVF.ttf              ← HM Symbol variable font
├── hm_symbol_config.json       ← HM Symbol layer/animation config (legacy)
├── hm_symbol_config_next.json  ← same (newer, much larger)
├── visibility_list.json        ← partial font visibility list
└── …                           ← many script-specific fonts / emoji, …
```

So `Arial → HarmonyOS Sans` only covers Latin; Chinese still needs **fallback to SC/CJK**.

JSON files in the same directory are **not** OpenType fonts and are **not** used by libass selection:

| File | Role | vs ohosfonts |
|------|------|----------------|
| `hm_symbol_config.json` / `hm_symbol_config_next.json` | HarmonyOS **HM Symbol** layer grouping / animation metadata (with `HMSymbolVF.ttf`) | **Not read**; ASS uses outlines/glyphs, not the Symbol animation pipeline |
| `visibility_list.json` | System-side visibility / enable list for some fonts (e.g. a few extra TTFs) | **Not read**; enumeration uses Drawing APIs, not this list |

---

## 4. Selection: aliases and cross-family fallback

Beyond enumeration, ohosfonts aligns with other platforms via **`get_substitutions` + `get_fallback` + `extended_family`**. Implementation: [`ass_ohosfonts.c`](../libass/ass_ohosfonts.c).

### 4.1 Aliases (`get_substitutions`)

Common ASS/CSS names (`Arial`, `Verdana`, `sans-serif`, …) usually have no same-named files on OHOS, so they must map to system families. At provider create, a dynamic `substitutions` table is built (load order in [§3.1](#31-entry-and-callbacks)):

| Source | Behavior |
|--------|----------|
| System `FontConfigInfo` generic aliases | `alias → generic.familyName` |
| System named fallback groups | Non-empty `groupName` → first family in the group |
| Static `font_substitutions[]` | Fill ASS/CSS names not already mapped (e.g. verdana, Microsoft YaHei → SC) |

Empty / `NULL` `groupName` default fallback chains are **not** aliases; missing glyphs still go through `get_fallback`.

```text
Source                         Example
────────────────────────────────────────────────────────────
System generic alias           device-defined → HarmonyOS Sans / …
System named fallback group    groupName → first fallback family
Static ASS/CSS (if absent)     sans-serif, arial, verdana, …
                               microsoft yahei / 微软雅黑 → SC
```

### 4.2 Cross-family fallback (`get_fallback`)

When a glyph is missing, `ass_font_select` calls `get_fallback(family, codepoint)` and expects **another family name** that covers the character (then `find_font` + `match_extended_family` against registered faces).

```mermaid
flowchart TD
  in["get_fallback(family, codepoint)"] --> z{"codepoint == 0?"}
  z -->|yes| def["Return HarmonyOS Sans<br/>default family"]
  z -->|no| mgr{"FontMgr available?"}
  mgr -->|no| st1["Static table script_fallback_ranges"]
  mgr -->|yes| match["MatchFamilyStyleCharacter"]
  match -->|NULL| st2["Static table<br/>Match miss"]
  match -->|typeface| rev["Walk FontMgr families<br/>pointer identity reverse lookup"]
  rev -->|hit| ok["Return system family<br/>via=FontMgr"]
  rev -->|miss| st3["Static table<br/>via=FontMgr+static"]
```

- `codepoint == 0`: family itself could not be selected → return default `HarmonyOS Sans`.
- Otherwise prefer `OH_Drawing_FontMgrMatchFamilyStyleCharacter` (API 12).
- NDK has **no** `TypefaceGetFamilyName`, so reverse-resolve the matched typeface: walk `FontMgrGetFamilyName`, rematch with `MatchFamilyStyle` / `MatchFamilyStyleCharacter`, accept the family when the typeface pointer **equals** the match (Skia cache). On failure, use static `script_fallback_ranges[]` (Unicode range → HarmonyOS / Noto); if none match, `"HarmonyOS Sans"`.

### 4.3 `extended_family` and diagnostics

Each registered face stores its Drawing / OpenType family in **`extended_family`** (usually same as `families[0]`). Names from `get_fallback` are matched via `select_font(..., match_extended_family=true)`; without that field, cross-family hits fail.

Useful log prefixes (`MSGL_V` / `INFO` / `DBG2`):

| Prefix | Meaning |
|--------|---------|
| `FontMgr ready` | FontMgr created; family count |
| `FontConfigInfo:` / `substitution mappings ready` | System alias load summary |
| `registered fonts` / `scan summary` | Enumeration result and face counts |
| `substitute 'X' -> 'Y'` | Alias hit |
| `fallback U+…` | Cross-family path (`FontMgr` / `FontMgr+static` / `static` / `default family`) |
| `skip non-scalable` / `add …` | Bitmap skip / per-face register (latter mostly DBG2) |

---

## 5. Design rationale and log examples

### 5.1 Typical failures without these capabilities

With enumeration alone—but no aliases or `get_fallback`—even ~142 font paths on device still produce two failure patterns:

| Kind | Example | Log signature |
|------|---------|---------------|
| A. Unknown family | Style=`Verdana` / `Georgia` | `failed to find any fallback with glyph 0x0 for font: (Verdana, …)` |
| B. Missing CJK glyph | Style=`Arial`, Han text | Hit `HarmonyOS_Sans.ttf`, then `Glyph 0x5927 not found`, then fallback failed |

### 5.2 Mapping to system design constraints

```mermaid
flowchart LR
  subgraph constraints [OHOS constraints]
    enumOk["Enumerate system fonts"]
    needAlias["ASS/CSS names ≠ system families"]
    splitFace["Latin and CJK in separate files"]
  end

  enumOk --> needAlias
  needAlias --> needSub["Need get_substitutions"]
  enumOk --> splitFace
  splitFace --> needFb["Need get_fallback"]
  needFb --> needExt["Need extended_family"]
```

1. **Enumeration is not enough:** common ASS Windows/CSS names often have no on-disk peer → substitutions required (system `FontConfigInfo` + static seed).
2. **Latin and CJK are split:** `HarmonyOS Sans` has no Han → missing glyphs must jump to `HarmonyOS Sans SC` / CJK (same role as `get_fallback` on CoreText / DirectWrite / Fontconfig).
3. **Fallback names must match registered faces:** via `extended_family` + `match_extended_family`.

> Note: `hm_symbol_config*.json` and `visibility_list.json` under `/system/fonts` are HM Symbol configs — **unrelated to ASS font selection**.

### 5.3 Expected behavior and log shape

| Case | Expected behavior |
|------|-------------------|
| Verdana / Georgia | Map to HarmonyOS Sans (incl. Italic); no `glyph 0x0` failure |
| Arial + Han | Latin `HarmonyOS_Sans.ttf`, then fallback to `HarmonyOS_Sans_SC.ttf` |
| Unknown Latin face (e.g. Gandhi Sans) | `get_fallback(0)` → default family; embedded fonts still win first |
| `GetSystemFontConfigInfo` | Load system aliases; static seed fills gaps (counts vary by device) |
| Global | No `failed to find any fallback` |

Verbose / info log examples:

```text
ohosfonts: FontMgr ready (N families)
ohosfonts: FontConfigInfo: G generics, F fallback groups, A alias + N named-fallback maps
ohosfonts: N substitution mappings ready
ohosfonts: registered fonts from 142 paths (API 18+ match)
ohosfonts: scan summary: 142 paths, 180 faces added, 2 non-scalable skipped, 0 open/meta fails, 0 add fails
ohosfonts: substitute 'Arial' -> 'HarmonyOS Sans'
ohosfonts: fallback U+5927 (Arial) -> HarmonyOS Sans SC (FontMgr)
ohosfonts: fallback U+5927 (Arial) -> HarmonyOS Sans SC (FontMgr+static)
ohosfonts: fallback U+0 (Gandhi Sans) -> HarmonyOS Sans (default family)
ohosfonts: skip non-scalable '/system/fonts/Foo.ttf' #0
```

---

## 6. App-side recommendations

| API | Advice |
|-----|--------|
| `ass_set_fonts(..., default_family, …)` | Optional last resort: `"HarmonyOS Sans"` or `"HarmonyOS Sans SC"` |
| `ass_set_fonts_dir` | **Do not** point at app cache; bad paths yield `Loading font file '.../blobShader' / Is a directory` noise |
| `ass_set_message_cb` | Watch `[ass] ohosfonts:` / `fontselect:` lines |

ohosfonts does **not** read HM Symbol JSON and does **not** need an app font directory for system-face rendering (embedded fonts still follow normal libass paths).

---

## 7. Current limitations

1. **Family reverse lookup relies on typeface pointer identity**  
   No official typeface→family NDK API. If each `Match*` returns a fresh wrapper, reverse lookup fails and only the static table remains.

2. **Static Unicode table / residual alias seed may not match every device family name**  
   `script_fallback_ranges[]` still hard-codes typical HarmonyOS / Noto names for glyph fallback when FontMgr reverse lookup fails. Name aliases prefer `GetSystemFontConfigInfo`; the static ASS/CSS seed only fills gaps. Rare historic scripts may still fall through to default `HarmonyOS Sans`. Named fallback groups map only to the **first** family (language tags in `FontFallbackInfo` are unused).

3. **`get_fallback` ignores requested bold/italic**  
   Uses fixed `FONT_WEIGHT_400` + `FONT_STYLE_NORMAL`. `find_font` scoring can still prefer a better face, but suboptimal files are possible.

4. **Heavy enumeration**  
   Opens many TTF/TTC faces at `ass_set_fonts` time; first call can be slow on mid/low devices. No lazy `match_fonts` and no `get_fallback` result cache.

5. **Still FreeType-on-files**  
   If the OS later ships private tables like Apple `hvgl` that only Drawing can render, this design breaks until a native outline `ASS_Face` backend exists.

---

## 8. Future improvements

```mermaid
mindmap
  root((ohosfonts roadmap))
    Selection quality
      Real weight/slant into fallback
      Locale-aware fallback groups
    API and performance
      Native TypefaceGetFamilyName
      Lazy match_fonts
      Cache codepoint→family
    Architecture
      Optional Drawing outline backend
      Share alias strategy with androidfonts
    Observability
      Reverse-lookup hit rate
      Fallback cache hit rate
```

### Suggested priority

| Priority | Item | Notes | Feasibility |
|----------|------|-------|-------------|
| High | Cache `get_fallback` | `(family, codepoint)` → family name; avoid full FontMgr scans | **High**: in-provider hash/LRU only; no fontselect API change; clear win when reverse lookup is expensive |
| Medium | Pass real style into fallback | Map bold/italic into `OH_Drawing_FontStyleStruct` | **Medium–low**: `GetFallbackFunc` is `family + codepoint` only—no style; needs a fontselect signature change or fragile “last requested style” state in the provider. `find_font` scoring already mitigates somewhat |
| Medium | Locale-aware fallback groups | Use `FontFallbackInfo.language` when picking among named/default groups | **Medium**: `FontConfigInfo` already exposes `language`; hard parts are a reliable locale for ASS events, and consuming empty-`groupName` default chains inside `get_fallback` (not only as aliases) |
| Medium | If NDK adds `TypefaceGetFamilyName` | Drop pointer reverse lookup | **External dependency**: trivial to adopt once Huawei/OH ships the API; until then keep pointer reverse lookup + static table |
| Low | Implement `match_fonts` | Defer rare faces; faster startup | **Medium–high**: provider hook already exists; work is correctly delaying `FT_New_Face` while staying consistent with meta / `get_fallback` (larger regression surface) |
| Low | Native Drawing `ASS_Face` | Only if FreeType cannot open system faces | **Low today**: `FontGetPathForGlyph` needs **API 18+**; clean PathIterator needs **API 23+**; public NDK has **no** SFNT `GetTable` for HarfBuzz. Unrealistic at target API 12; revisit only if devices hit hvgl-like “select OK, open face fail” |

---

## 9. Related files

| Path | Role |
|------|------|
| [`libass/ass_ohosfonts.c`](../libass/ass_ohosfonts.c) | OHOS font provider |
| [`libass/ass_ohosfonts.h`](../libass/ass_ohosfonts.h) | `ass_ohosfonts_add_provider` |
| [`libass/ass_fontselect.c`](../libass/ass_fontselect.c) | Selection state machine; registers `ohosfonts` |
| [`libass/ass_fontselect.h`](../libass/ass_fontselect.h) | Provider callbacks / `extended_family` |
| [`doc/system-fonts-without-freetype.md`](system-fonts-without-freetype.md) | Apple “system outlines without FreeType” counterpart |
| [`doc/ohosfonts.cn.md`](ohosfonts.cn.md) | Chinese version of this document |

---

## 10. Summary

ohosfonts lets libass use OHOS system fonts **without Fontconfig**: Native Drawing **enumerates** faces, FreeType **renders** them, and **`get_substitutions` + `get_fallback`** (plus `extended_family`) align with other platforms—name aliases prefer system `FontConfigInfo`, and missing glyphs cross-family to SC/CJK and friends.

The strategy is usable on API 12 devices. Remaining debt is mainly **fragile family reverse lookup**, **script fallback table maintenance**, and optional **lazy loading / native outline backends**.
