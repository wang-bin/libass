# Android NDK system-font provider (`androidndkfonts`)

[中文版 / Chinese](androidndkfonts.cn.md)

This document describes how [`libass/ass_androidndkfonts.c`](../libass/ass_androidndkfonts.c) connects Android system fonts to libass, and compares it with [`ass_androidfonts.c`](../libass/ass_androidfonts.c), the legacy `fonts.xml` provider. It covers the implementation, trade-offs, current limitations, and possible improvements.

The provider targets the **Android API 29+** NDK Font APIs:

- [`ASystemFontIterator`](https://developer.android.com/ndk/reference/group/font#asystemfontiterator)
- [`AFontMatcher`](https://developer.android.com/ndk/reference/group/font#afontmatcher)
- [`AFont`](https://developer.android.com/ndk/reference/group/font#afont)

The API 29 functions are never called below API 29. The constructor returns `NULL`, allowing `AUTODETECT` to continue with the legacy XML provider.

---

## 1. Executive summary

`androidndkfonts` connects Android’s system-font configuration to libass while keeping libass’s existing FreeType rendering backend:

1. Enumerate system fonts with `ASystemFontIterator`.
2. Read the path, TTC/OTC collection index, weight, and italic flag from `AFont`.
3. Read family, fullname, and PostScript metadata with FreeType and create an `ASS_Face`.
4. Register the face in `ASS_FontProvider`.
5. When a glyph is missing, use `AFontMatcher_match()` to find a font for the character.
6. Reverse-map the matcher’s `path + index` to a registered family and let libass select the requested bold/italic face.

```mermaid
flowchart LR
    app["Player / app"] --> select["libass<br/>ass_font_select"]
    select --> provider["androidndkfonts<br/>ASS_FontProvider"]

    subgraph android["Android NDK API 29+"]
        iterator["ASystemFontIterator<br/>enumerate fonts"]
        matcher["AFontMatcher<br/>match family + character"]
        afont["AFont<br/>path / index / weight / italic"]
    end

    subgraph libass["libass internals"]
        map["path + collection index<br/>→ family + ASS_Face"]
        ft["FreeType / ASS_Face"]
        render["HarfBuzz shaping<br/>stroke and raster"]
    end

    provider --> iterator
    iterator --> afont
    provider --> matcher
    afont --> map
    map --> ft
    matcher --> afont
    ft --> render
```

**The key difference:** the XML provider mainly answers “which fonts exist and which aliases point where,” while the NDK provider can also answer “which font should render this particular character.”

---

## 2. Where this fits in libass font selection

libass does not hand an entire subtitle string to Android for drawing. It matches each font request:

1. Resolve family, bold, and italic from the ASS style or `\fn`.
2. Search registered fonts by family, fullname, or PostScript name.
3. Use `check_glyph` to verify that the candidate face contains the requested codepoint.
4. If same-family matching fails, call the provider’s `get_fallback`.
5. Match the fallback’s `extended_family` through the normal style-selection path.

```mermaid
flowchart TD
    request["family + bold/italic + codepoint"]
      --> substitutions["get_substitutions<br/>resolve unknown family / generic alias"]
    substitutions --> find["find_font<br/>family match + check_glyph"]
    find -->|hit| result["Return path / index / ASS_Face"]
    find -->|miss| default["default_family"]
    default -->|still fails| fallback["get_fallback<br/>character-level cross-family match"]
    fallback --> extended["match_extended_family"]
    extended -->|hit| result
    extended -->|fail| default_path["path_default"]
    default_path -->|still none| failed["fontselect failed"]
```

Therefore, a provider that only enumerates fonts but has no `get_fallback` cannot necessarily render CJK, emoji, or rare scripts even when system fonts are registered.

---

## 3. Implementation

### 3.1 Registration and priority

`ASS_DefaultFontProvider` appends the new value after the existing values:

```c
ASS_FONTPROVIDER_ANDROIDFONTS,
ASS_FONTPROVIDER_OHOSFONTS,
ASS_FONTPROVIDER_ANDROIDNDKFONTS,
```

Appending rather than inserting preserves the numeric values seen by existing Android XML and OHOS callers.

Automatic-detection priority is controlled independently by `font_constructors[]`:

```text
androidndkfonts → androidfonts
```

Thus:

- API 29+: the NDK provider is attempted first.
- API 28 and below: the NDK constructor returns `NULL`, then XML is attempted.
- Explicit `ASS_FONTPROVIDER_ANDROIDNDKFONTS` remains unavailable below API 29 rather than silently changing to XML.

See [`ass_fontselect.c`](../libass/ass_fontselect.c) and [`ass.h`](../libass/ass.h).

### 3.2 System-font enumeration

After provider creation, enumeration runs only on the API 29 availability path:

```mermaid
flowchart TD
    start["ass_androidndkfonts_add_provider"] --> available{"__builtin_available<br/>android 29?"}
    available -->|no| unavailable["return NULL<br/>AUTODETECT continues to XML"]
    available -->|yes| open["ASystemFontIterator_open"]
    open -->|fail| no_provider["destroy provider<br/>return NULL"]
    open -->|success| next["ASystemFontIterator_next"]
    next -->|AFont| read["Read path / collection index<br/>weight / italic"]
    read --> add["FT_New_Face + ass_face_ft_open<br/>register one face"]
    add --> next
    next -->|NULL| close["ASystemFontIterator_close"]
    close --> count{"At least one face registered?"}
    count -->|no| no_provider
    count -->|yes| ready["androidndkfonts ready"]
```

Each `AFont` is processed as follows:

1. Read `AFont_getFontFilePath()`.
2. Read `AFont_getCollectionIndex()` to support a particular face inside a TTC/OTC.
3. Read `AFont_getWeight()` and `AFont_isItalic()`.
4. Deduplicate by `path + collection index`.
5. Probe with `FT_New_Face()` and skip bitmap-only fonts.
6. Read family, fullname, and PostScript metadata from FreeType.
7. Create libass’s `ASS_Face` with `ass_face_ft_open()`.
8. Add it through `ass_font_provider_add_font()`.

Each `FontRecord` keeps the reverse lookup needed by fallback:

```text
path + collection index
        ├── family
        └── ASS_Face
```

The mapping is essential because Android returns an `AFont`, while libass’s fallback callback must return a family name.

### 3.3 Metadata and `extended_family`

`AFont` does not expose a complete family-name accessor, so the provider uses FreeType:

- `face->family_name` → `families[0]`
- TrueType `FULL_NAME` → `fullnames`
- `FT_Get_Postscript_Name()` → `postscript_name`
- `AFont_getWeight()` → `weight`
- `AFont_isItalic()` or FreeType style flags → `style_flags`

It also sets:

```c
meta.extended_family = meta.families[0];
```

The family returned by `get_fallback()` is matched against `extended_family` during `find_font(..., match_extended_family=true)`. Without this field, the provider can find the correct system font but libass’s second selection pass can still fail.

### 3.4 Unknown families and aliases: `get_substitutions`

The NDK Font API does not expose an XML-style alias table, but `AFontMatcher` understands Android generic families and device-defined aliases.

When a requested name is not an already-enumerated family, the provider:

1. Creates an `AFontMatcher`.
2. Uses a space as a guaranteed non-empty match string.
3. Calls `AFontMatcher_match()` with the requested family.
4. Finds the returned `path + index` in the `FontRecord` map.
5. Writes the actual FreeType family into `meta.fullnames`.

For example:

```text
"sans-serif" / "Arial" / unknown family
              │
              ▼
      AFontMatcher_match()
              │
              ▼
       /system/fonts/Roboto.ttf#0
              │
              ▼
          "Roboto"
```

This lets libass convert an unknown name into a family that exists on the device. If that family still lacks the requested glyph, selection continues to `get_fallback()`.

### 3.5 Character-level fallback: `get_fallback`

This is the most important capability added over the XML provider.

```mermaid
sequenceDiagram
    participant FS as ass_font_select
    participant P as androidndkfonts
    participant M as AFontMatcher
    participant R as path/index map
    participant FT as FreeType ASS_Face

    FS->>P: get_fallback(family, codepoint)
    P->>P: codepoint → UTF-16
    P->>M: match(family, UTF-16 text)
    M-->>P: AFont(path, collection index)
    P->>R: lookup(path, index)
    alt Not enumerated yet
        P->>FT: FT_New_Face + ass_face_ft_open
        P->>R: add new FontRecord
    end
    P->>FT: check glyph for codepoint
    alt Real glyph exists
        P-->>FS: return family name
        FS->>FS: match_extended_family + style scoring
    else Tofu / missing glyph
        P-->>FS: return NULL
    end
```

The current rules are:

- `codepoint == 0`: use a space as the matcher text to resolve a missing family name; do not perform glyph validation.
- BMP codepoints: convert to one UTF-16 code unit.
- Supplementary-plane codepoints: convert to a UTF-16 surrogate pair.
- Non-zero codepoints: validate the matched face with FreeType.
- Android may return a tofu font even when no font supports the character; FreeType validation excludes it. Bitmap-only or color fonts that FreeType cannot open are also skipped by the current provider.
- Return a family name rather than a path, so libass can still select the requested bold/italic face.

The matcher currently uses:

```text
weight = AFONT_WEIGHT_NORMAL
italic = false
locale = not set
variation axes = not applied
```

The reason is that the current `GetFallbackFunc` callback receives only `family + codepoint`; it has no style, locale, or variation parameters. Final bold/italic selection is still performed by libass’s `find_font()`.

### 3.6 Callbacks and lifetime

The provider callbacks are:

- `check_glyph`: query the character index through `ASS_Face`.
- `check_postscript`: query whether the face has PostScript outlines.
- `destroy_font`: release `ASS_Face` and `FontDataFT`.
- `get_substitutions`: resolve unknown names through the matcher.
- `get_fallback`: find a cross-family face for a codepoint.
- `destroy_provider`: release the path/index map and private state.

When the provider is freed, libass releases every font’s `ASS_Face` before calling `destroy_provider()`. The `FontRecord.face` pointers are therefore used only while the provider is alive.

### 3.7 API 29, weak symbols, and linking

The source defines `__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__` before including Android headers. Helpers that directly call API 29 functions are marked with Android 29 availability and are called only inside positive `__builtin_available(android 29, *)` branches.

The source contains:

```c
#pragma comment(lib, "android")
```

Clang/LLD records this as an ELF `.deplibs` entry. This project’s Android link enables `--as-needed`, while every API 29 Font function is weak; a library referenced only by weak symbols can therefore be discarded. The implementation also references API 9’s `AConfiguration_getSdkVersion` through a stable link anchor:

- The function is never called; only a volatile function pointer is retained.
- API 9 is available on every supported Android release.
- The final shared library keeps `DT_NEEDED: libandroid.so`.
- The API 29 Font functions remain `WEAK UND`; on older releases the dynamic linker resolves them to null pointers.

The resulting low-version path is:

```mermaid
flowchart TD
    so["libass.so<br/>depends on libandroid.so"] --> loader["Android dynamic loader"]
    loader --> old{"System API < 29?"}
    old -->|yes| weak_null["AFont* / ASystemFont* weak symbols = NULL"]
    weak_null --> builtin_false["__builtin_available = false"]
    builtin_false --> xml["AUTODETECT continues with androidfonts<br/>fonts.xml parsing"]
    old -->|no| weak_real["Font API symbols resolve"]
    weak_real --> ndk["Use androidndkfonts"]
```

---

## 4. Comparison with the XML provider

The legacy implementation is [`ass_androidfonts.c`](../libass/ass_androidfonts.c). Its central constants are:

```c
#define FONTS_XML  "/system/etc/fonts.xml"
#define FONTS_PATH "/system/fonts"
```

### 4.1 How the XML provider works

The XML provider:

1. Opens the fixed `/system/etc/fonts.xml` path.
2. Parses `<family>`, `<font>`, `weight`, `style`, and `index`.
3. Registers paths under `/system/fonts`.
4. Parses `<alias name="..." to="...">` into `get_substitutions()`.
5. Does not implement `get_fallback()`, so it cannot proactively switch to another family for a missing character.

The XML alias `weight` is read but is not currently applied to the actual substitution weighting; the source retains a corresponding TODO.

### 4.2 Capability differences

**Font discovery**

- XML: depends on a private system XML file, a fixed path, and a particular XML layout.
- NDK: uses stable NDK Font APIs; the system returns paths and collection indices.

**Aliases**

- XML: reads an explicit alias table, which is straightforward and deterministic.
- NDK: lets `AFontMatcher` resolve generic/device aliases, then reverse-maps the result to the FreeType family.

**Missing-glyph fallback**

- XML: has no provider `get_fallback`; it can only try registered faces in the same family.
- NDK: converts the codepoint to UTF-16 and calls `AFontMatcher_match()`, enabling system-level fallback for Latin, CJK, emoji, and other scripts; actual rendering still requires a FreeType-readable scalable outline.

**Version compatibility**

- XML: can normally cover API 29 and older devices, as long as `/system/etc/fonts.xml` exists with the expected format.
- NDK: requires API 29 for matching, but weak symbols and `__builtin_available` make lower-API builds fall back safely to XML.

**Styles and variations**

- XML: directly reads weight/style/index declarations from XML.
- NDK: reads `AFont` weight/italic, but currently does not apply variation axes and cannot receive the full requested style through the fallback callback.

**Maintenance**

- XML: must track private file formats, paths, and vendor XML differences.
- NDK: uses a more stable API, but must handle availability, weak linking, FreeType reverse lookup, and startup cost.

```mermaid
flowchart LR
    subgraph xml["androidfonts / XML"]
        xfile["/system/etc/fonts.xml"]
        xpath["Fixed /system/fonts paths"]
        xalias["Explicit aliases"]
        xreg["Enumerate + register"]
        xfile --> xpath --> xreg
        xfile --> xalias --> xreg
        xreg -. "No get_fallback" .-> xfail["No cross-family fallback"]
    end

    subgraph ndk["androidndkfonts / NDK"]
        niter["ASystemFontIterator"]
        nmatch["AFontMatcher_match"]
        nmap["path + index map"]
        nreg["Enumerate + register"]
        niter --> nmap --> nreg
        nmatch --> nmap
        nreg --> nfb["get_fallback<br/>character-level cross-family"]
    end
```

### 4.3 Why the XML provider remains

The NDK provider is not a complete replacement:

- API 28 and below still need XML.
- Some vendor builds may have incomplete NDK Font behavior; the constructor must allow autodetection to fall back.
- Explicit XML aliases can be more predictable on a particular device.
- The XML implementation is a simple fallback for old and exceptional devices.

---

## 5. Advantages

### 5.1 System-level character fallback

The Android matcher participates directly in selection and can handle:

- Latin faces that lack Han characters.
- Different CJK families for Simplified Chinese, Traditional Chinese, Japanese, or Korean.
- Rare Unicode scripts.
- System emoji and other special-font candidates, provided they expose a FreeType-readable scalable outline.

FreeType still validates the glyph, preventing a matcher tofu result from being treated as a real match.

### 5.2 Less dependence on private XML

The provider no longer parses `/system/etc/fonts.xml` for its primary enumeration and matching path. The system supplies paths, collection indices, and matching results through NDK APIs.

### 5.3 Fits the existing libass architecture

The provider does not replace the renderer:

```text
Android NDK → path + index → FreeType → ASS_Face → HarfBuzz → libass rasterizer
```

It therefore preserves libass’s existing handling of embedded fonts, style scoring, and glyph checks.

### 5.4 Safe low-minSdk deployment

API 29 functions are weak, and the constructor has a runtime availability guard. An Android API 21 build can link; on older devices the provider returns `NULL` and XML remains available.

---

## 6. Current limitations

1. **The NDK matcher starts at API 29**
   - API 28 and below use XML.
   - Vendor implementations can still differ.

2. **Startup enumeration is expensive**
   - System entries are probed when the provider is created.
   - Every face needs FreeType metadata and an `ASS_Face`.
   - The first `ass_set_fonts()` can be slower on low-end devices.

3. **A matcher is created for each fallback**
   - This avoids sharing the non-thread-safe `AFontMatcher`.
   - Frequent CJK/emoji fallback can pay extra allocation and matching cost.

4. **Fallback has no real style or locale**
   - The callback has no weight, italic, or locale argument.
   - It uses normal style and does not call `AFontMatcher_setLocales()`.

5. **Variation axes are ignored**
   - `AFont_getAxisCount()`, `AFont_getAxisTag()`, and `AFont_getAxisValue()` are not applied.
   - Different instances of one variable font may collapse under `path + index` deduplication.

6. **Family reverse lookup depends on path + index**
   - `AFont` has no direct family getter.
   - If the matcher returns a path/index not seen during enumeration, the provider tries dynamic registration; if that fails, fallback returns `NULL`.

7. **The stable link anchor is a build-compatibility measure**
   - `AConfiguration_getSdkVersion` is not a font feature; it keeps `libandroid.so` under `--as-needed`.
   - If future build systems reliably retain `.deplibs`, the anchor can be reconsidered.

8. **No device-level automated test is currently included**
   - API 28, API 29+, CJK, emoji, TTC, and unknown-family behavior still need device/emulator coverage.

---

## 7. Future improvements

```mermaid
mindmap
  root((androidndkfonts roadmap))
    Performance
      Cache family + codepoint
      Reuse thread-local AFontMatcher
      Lazy match_fonts registration
    Selection quality
      Pass weight/italic to fallback
      Pass locale
      Apply variable-font axes
    Metadata
      Use Android family metadata
      Preserve localized names
      More precise path/index/axis key
    Architecture
      Share XML alias strategy
      Abstract Android fallback cache
      Evaluate native ASS_Face
    Testing
      API 28 fallback
      API 29 NDK path
      API 34 emoji/CJK/TTC
```

### 7.1 Evaluation criteria

- **Feasibility:** High means the current provider interfaces and Android APIs already provide most prerequisites; Medium means a noticeable interface or architecture change is needed; Low means the work depends on unavailable system capabilities or a new rendering backend.
- **Complexity:** Low means a localized change; Medium means multiple modules, caching, or threading are involved; High means changes to the fontselect data flow, FreeType integration, or a new system backend.

### 7.2 Performance

- **Cache fallback results by `(family, codepoint)`**  
  **Feasibility: High; complexity: Medium.** Add a bounded hash/LRU to provider-private state and cache both successful families and failures. Concurrency, device font-configuration changes, and memory limits still need explicit handling. This has the best balance of impact and risk.

- **Reuse a thread-local `AFontMatcher`**  
  **Feasibility: Medium; complexity: Medium–high.** It can reduce matcher construction and destruction, but the NDK matcher’s thread-safety boundary must be confirmed. Thread growth, thread exit, and provider destruction also need safe lifecycle rules. Consider it only if the fallback cache is insufficient.

- **Register fonts lazily through `match_fonts`**  
  **Feasibility: Medium; complexity: High.** This could reduce startup FreeType work, but fallback lookup, family reverse lookup, duplicate registration, and concurrent loading must remain consistent. It requires a careful review of fontselect metadata lifetime rather than a simple replacement of batch enumeration.

### 7.3 Selection quality

- **Pass the real weight and italic state to fallback**  
  **Feasibility: Medium; complexity: High.** `GetFallbackFunc` currently receives only `family + codepoint`; the internal callback context and every provider/call site would need review before passing style to `AFontMatcher_setStyle()`. The benefit is clear, but the change is broader than this provider.

- **Pass locale to fallback**  
  **Feasibility: Medium–low; complexity: High.** Android’s matcher accepts locales, but ASS events do not necessarily carry reliable language information and the current callback has no locale parameter. The source, default, and precedence of locale/script tags must be defined first, otherwise CJK fallback could become less predictable.

- **Apply variable-font axes**  
  **Feasibility: Medium–low; complexity: High.** Read `AFont_getAxisCount()` / `AFont_getAxisTag()` / `AFont_getAxisValue()`, convert them to FreeType variation coordinates, and preserve instance state in `ASS_Face`. The `path + index` deduplication key must also include normalized axis values.

### 7.4 Metadata

- **Use more Android family metadata**  
  **Feasibility: Medium; complexity: Medium.** NDK-exposed locale, weight, and style information can supplement the current FreeType metadata, but `AFont` still has no complete family getter. FreeType reverse lookup and a fallback path therefore remain necessary.

- **Preserve localized names**  
  **Feasibility: Medium–low; complexity: Medium–high.** FreeType already exposes some SFNT fullnames; the difficult part is matching platform/language IDs to Android locales without treating localized names as unrelated families.

- **Use a more precise `path/index/axis` key**  
  **Feasibility: High without axes; complexity: Low–medium.** The current `path + collection index` covers ordinary TTC/OTC faces. Once variable-font instances are included, axis ordering, precision, and default values must be canonicalized, increasing complexity.

### 7.5 Architecture and compatibility

- **Share alias handling with the XML provider**  
  **Feasibility: High; complexity: Medium.** Common name normalization, logging, and conflict handling can be extracted, but XML compatibility on old Android releases must remain intact and device-specific NDK matcher behavior must not be overridden by static XML rules.

- **Abstract a shared Android fallback cache**  
  **Feasibility: Medium; complexity: Medium–high.** A shared cache could reduce duplication between XML and NDK providers, but it needs a common key, invalidation policy, thread-safety model, and lifetime ownership. Measure the NDK provider first before introducing this abstraction.

- **Implement a native `ASS_Face` backend**  
  **Feasibility: Low; complexity: Very high.** Android outlines, SFNT data needed by HarfBuzz, and libass’s face interface would all need to be integrated, while the public NDK surface is limited. Start this only if FreeType failures on system fonts become a real compatibility blocker.

### 7.6 Verification items

- **API 28 fallback to XML**  
  **Feasibility: High; complexity: Low.** An API 28 device or emulator can verify `AUTODETECT → androidfonts`, weak API 29 symbols, and safe non-crashing fallback.

- **API 29 NDK primary path**  
  **Feasibility: High; complexity: Low.** Verify iterator enumeration, matcher aliases, TTC indices, and the `Using font provider androidndkfonts` log.

- **API 29+ CJK, emoji, supplementary-plane, and TTC/OTC coverage**  
  **Feasibility: High; complexity: Medium.** Test assets are easy to prepare, but scalable outlines must be distinguished from color/bitmap-only emoji. The test must also prove that a missing glyph actually triggers cross-family fallback instead of being covered by the primary face.

### 7.7 Recommended order

1. **Implement the fallback cache first:** high feasibility and medium complexity, with a direct reduction in matcher and FreeType reverse-lookup cost.
2. **Add API 28 and API 29+ device coverage:** high feasibility and low-to-medium complexity, establishing a regression baseline.
3. **Then design style/locale/variation context together:** medium-to-low feasibility and high complexity; treat it as a fontselect interface change.
4. **Leave lazy loading, shared abstractions, and native `ASS_Face` for last:** they have the largest complexity and regression surface and should be driven by measurements or real compatibility failures.

---

## 8. Build and verification

### 8.1 Non-Android builds

`projects/libass/CMakeLists.txt` explicitly excludes `ass_androidndkfonts.c` on non-Android platforms, so ordinary builds do not require Android NDK headers.

### 8.2 Android minSdk build

Use a low deployment target to verify weak API behavior:

```text
ANDROID_ABI=arm64-v8a
ANDROID_PLATFORM=android-21
```

The provider source is compiled with:

```text
-Werror=unguarded-availability
```

This catches any new API 29 call that is missing an availability guard.

If the toolchain defaults to `c++_static` and the link fails because `-lgcc`
cannot be found, use `ANDROID_STL=c++_shared`. This is an Android toolchain
C++ runtime setting, not a runtime requirement of the NDK provider.

### 8.3 ELF inspection

Use the NDK `llvm-readelf` on the generated shared library:

```text
llvm-readelf -Ws libass.so
```

Expected:

- `AFontMatcher_*`, `ASystemFontIterator_*`, and `AFont_*` are `WEAK UND`.
- Dynamic dependencies include `libandroid.so`.
- An API 21 build compiles and links.

### 8.4 Device logs

Useful log prefixes include:

```text
androidndkfonts: scanned ... system font entries
androidndkfonts: fallback U+.... (family) -> ...
androidndkfonts: no fallback for U+.... (family)
fontselect: (...) -> ...
```

On API 28, expect no NDK-provider-ready message and expect XML to be selected. On API 29+, expect `androidndkfonts`.

---

## 9. Related files

- [`libass/ass_androidndkfonts.c`](../libass/ass_androidndkfonts.c): Android NDK provider implementation.
- [`libass/ass_androidndkfonts.h`](../libass/ass_androidndkfonts.h): provider constructor declaration.
- [`libass/ass_androidfonts.c`](../libass/ass_androidfonts.c): legacy XML provider.
- [`libass/ass_fontselect.c`](../libass/ass_fontselect.c): provider registration, selection, and fallback state machine.
- [`libass/ass_fontselect.h`](../libass/ass_fontselect.h): provider callbacks and `extended_family` semantics.
- [`libass/ass.h`](../libass/ass.h): public `ASS_DefaultFontProvider` enum.
- [`../../../projects/libass/CMakeLists.txt`](../../../projects/libass/CMakeLists.txt): Android conditional compilation and availability warning.

---

## 10. Summary

On Android API 29+, `androidndkfonts` lets libass enumerate system fonts through the NDK Font API and perform character-level fallback through `AFontMatcher`; actual outlines are still opened by FreeType, so the rendering model remains unchanged.

Compared with the XML provider, the main benefits are more robust system matching and cross-family missing-glyph fallback. The main costs are the API 29 dependency, startup enumeration, and the fact that matcher results, locale, style, and variation data are not yet fully cached or propagated.

The most valuable next steps are real API 28/29+ device coverage, a fallback cache, and a richer fallback callback context.
