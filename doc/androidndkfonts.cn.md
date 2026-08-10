# Android NDK 系统字体 Provider（androidndkfonts）

[English](androidndkfonts.md)

本文说明本 fork 中 [`libass/ass_androidndkfonts.c`](../libass/ass_androidndkfonts.c) 的实现原理，以及它与 [`ass_androidfonts.c`](../libass/ass_androidfonts.c)（`fonts.xml` provider）的差异、优缺点和后续改进方向。

该 provider 面向 **Android API 29+** 的 NDK Font API：

- [`ASystemFontIterator`](https://developer.android.com/ndk/reference/group/font#asystemfontiterator)
- [`AFontMatcher`](https://developer.android.com/ndk/reference/group/font#afontmatcher)
- [`AFont`](https://developer.android.com/ndk/reference/group/font#afont)

API 29 以下不会调用这些函数。构造器返回 `NULL` 后，`AUTODETECT` 会继续尝试旧的 XML provider。

---

## 1. 先看结论

`androidndkfonts` 把 Android 的系统字体配置接入 libass，但仍然沿用 libass 现有的 FreeType 渲染后端：

1. 用 `ASystemFontIterator` 枚举系统字体。
2. 从 `AFont` 读取路径、TTC/OTC collection index、weight 和 italic。
3. 用 FreeType 读取 family、fullname、PostScript name，并创建 `ASS_Face`。
4. 将字体注册到 `ASS_FontProvider`。
5. 缺少字形时，用 `AFontMatcher_match()` 按字符寻找另一套字体。
6. 把 matcher 返回的 `path + index` 反查成已注册的 family，再交给 libass 重新选择具体粗斜体 face。

```mermaid
flowchart LR
    app["播放器 / 应用"] --> select["libass<br/>ass_font_select"]
    select --> provider["androidndkfonts<br/>ASS_FontProvider"]

    subgraph android["Android NDK API 29+"]
        iterator["ASystemFontIterator<br/>枚举字体"]
        matcher["AFontMatcher<br/>按 family + 字符匹配"]
        afont["AFont<br/>path / index / weight / italic"]
    end

    subgraph libass["libass 内部"]
        map["path + collection index<br/>→ family + ASS_Face"]
        ft["FreeType / ASS_Face"]
        render["HarfBuzz 塑形<br/>描边与栅格"]
    end

    provider --> iterator
    iterator --> afont
    provider --> matcher
    afont --> map
    map --> ft
    matcher --> afont
    ft --> render
```

**核心差异：** XML provider 主要解决“系统有哪些字体、别名指向谁”，而 NDK provider 还可以解决“当前字符应该切到哪一套字体”。

---

## 2. libass 中的选字位置

libass 并不是把一整段字符串交给 Android 绘制，而是对每个字体请求进行匹配：

1. 从 ASS Style 或 `\fn` 得到 family、bold、italic。
2. 在已注册字体中按 family/fullname/PostScript name 查找。
3. `check_glyph` 验证候选 face 是否真的含有目标 codepoint。
4. 同族匹配失败后调用 provider 的 `get_fallback`。
5. 用 fallback 返回的 `extended_family` 再次走正常的属性匹配。

```mermaid
flowchart TD
    request["family + bold/italic + codepoint"]
      --> substitutions["get_substitutions<br/>解析未知 family / generic alias"]
    substitutions --> find["find_font<br/>family match + check_glyph"]
    find -->|命中| result["返回 path / index / ASS_Face"]
    find -->|未命中| default["default_family"]
    default -->|仍失败| fallback["get_fallback<br/>跨 family 按字符匹配"]
    fallback --> extended["match_extended_family<br/>使用 extended_family"]
    extended -->|命中| result
    extended -->|失败| default_path["path_default"]
    default_path -->|仍失败| failed["fontselect failed"]
```

因此，provider 只完成枚举而没有 `get_fallback` 时，Latin 字体即使已经注册，也不一定能渲染 CJK、emoji 或其他稀有文字。

---

## 3. 实现原理

### 3.1 注册入口和优先级

公开枚举 `ASS_DefaultFontProvider` 在原有值之后追加：

```c
ASS_FONTPROVIDER_ANDROIDFONTS,
ASS_FONTPROVIDER_OHOSFONTS,
ASS_FONTPROVIDER_ANDROIDNDKFONTS,
```

追加而不是插入中间，保证旧应用看到的 Android XML/OHOS 枚举数值不变。

但是自动检测顺序由 `font_constructors[]` 单独控制：

```text
androidndkfonts → androidfonts
```

所以：

- API 29+：优先使用 NDK provider。
- API 28 及以下：NDK provider 构造失败，自动落到 XML provider。
- 显式强制 `ASS_FONTPROVIDER_ANDROIDNDKFONTS`：低版本保持“不可用”，不会偷偷改成 XML。

相关代码在 [`ass_fontselect.c`](../libass/ass_fontselect.c) 和 [`ass.h`](../libass/ass.h)。

### 3.2 系统字体枚举

provider 创建后，在 API 29 可用分支中执行：

```mermaid
flowchart TD
    start["ass_androidndkfonts_add_provider"] --> available{"__builtin_available<br/>android 29?"}
    available -->|否| unavailable["return NULL<br/>AUTODETECT 继续 XML"]
    available -->|是| open["ASystemFontIterator_open"]
    open -->|失败| no_provider["释放 provider<br/>return NULL"]
    open -->|成功| next["ASystemFontIterator_next"]
    next -->|AFont| read["读取 path / collection index<br/>weight / italic"]
    read --> add["FT_New_Face + ass_face_ft_open<br/>注册一个 face"]
    add --> next
    next -->|NULL| close["ASystemFontIterator_close"]
    close --> count{"至少注册一个 face?"}
    count -->|否| no_provider
    count -->|是| ready["androidndkfonts ready"]
```

每个 `AFont` 的处理顺序是：

1. 读取 `AFont_getFontFilePath()`。
2. 读取 `AFont_getCollectionIndex()`，支持 TTC/OTC 中的具体 face。
3. 读取 `AFont_getWeight()` 和 `AFont_isItalic()`。
4. 使用 `path + collection index` 去重。
5. `FT_New_Face()` 探测是否是可缩放字体。
6. 从 FreeType 读取 family、fullname、PostScript name。
7. 用 `ass_face_ft_open()` 创建 libass 的 `ASS_Face`。
8. 通过 `ass_font_provider_add_font()` 写入 font database。

bitmap-only 字体会跳过，因为当前渲染链需要 FreeType outline。每个 `FontRecord` 保存：

```c
path + collection index
        ├── family
        └── ASS_Face
```

这个映射是 fallback 反查的关键：Android matcher 返回 `AFont`，而 libass 的 fallback 回调需要返回 family name。

### 3.3 元数据和 `extended_family`

Android `AFont` API 没有直接提供完整 family name，因此实现用 FreeType 读取：

- `face->family_name` → `families[0]`
- TrueType `FULL_NAME` → `fullnames`
- `FT_Get_Postscript_Name()` → `postscript_name`
- `AFont_getWeight()` → `weight`
- `AFont_isItalic()` 或 FreeType style flags → `style_flags`

同时设置：

```c
meta.extended_family = meta.families[0];
```

`get_fallback()` 返回的 family 会在 `find_font(..., match_extended_family=true)` 中和 `extended_family` 比较。遗漏这个字段会导致 matcher 已经找到了正确字体，但 libass 第二次匹配仍然失败。

### 3.4 别名和未知 family：`get_substitutions`

NDK Font API 没有像 XML 那样直接公开一张 alias 表，但 `AFontMatcher` 能理解 Android generic family 和设备上的字体别名。

当请求的名字不是已经枚举到的 family 时，provider：

1. 创建 `AFontMatcher`。
2. 固定使用一个空格作为非空匹配文本。
3. 用请求的 family 调用 `AFontMatcher_match()`。
4. 通过返回的 `path + index` 找到 `FontRecord`。
5. 将真实的 FreeType family 写入 `meta.fullnames`。

例如：

```text
"sans-serif" / "Arial" / 未知 family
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

这样 libass 可以先把未知名字转换成设备实际存在的 family；如果这个 family 对目标字符仍然缺字，后续仍会进入 `get_fallback()`。

### 3.5 字符级 fallback：`get_fallback`

这是 NDK provider 相对 XML provider 最重要的新增能力。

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
    alt 尚未枚举到
        P->>FT: FT_New_Face + ass_face_ft_open
        P->>R: add new FontRecord
    end
    P->>FT: check glyph for codepoint
    alt 有真实 glyph
        P-->>FS: return family name
        FS->>FS: match_extended_family + style scoring
    else matcher 返回 tofu / 无 glyph
        P-->>FS: return NULL
    end
```

具体策略：

- `codepoint == 0`：使用空格作为匹配文本，用于解决“请求 family 不存在”的情况；不做 glyph 校验。
- BMP codepoint：转换成一个 UTF-16 code unit。
- Supplementary Plane codepoint：转换成 UTF-16 surrogate pair。
- 非零 codepoint：matcher 返回字体后，再用 FreeType 的 `ASS_Face` 检查真实 glyph。
- matcher 即使找不到合适字体也会返回 tofu 字体；FreeType 校验会把这种结果排除。bitmap-only 或 FreeType 无法打开的彩色字体同样会被当前 provider 跳过。
- 返回的不是路径，而是 `FontRecord.family`，让 libass 继续按照请求的 bold/italic 选择合适 face。

当前 matcher 固定：

```text
weight = AFONT_WEIGHT_NORMAL
italic = false
locale = 未设置
variation axes = 未应用
```

原因是当前 `GetFallbackFunc` 回调只接收 `family + codepoint`，没有 style、locale 或 variation 参数。最终的粗斜体选择仍由 libass 的 `find_font()` 完成。

### 3.6 回调和资源生命周期

回调表包括：

- `check_glyph`：通过 `ASS_Face` 查询字符索引。
- `check_postscript`：查询当前 face 是否为 PostScript outline。
- `destroy_font`：释放 `ASS_Face` 和 `FontDataFT`。
- `get_substitutions`：用 matcher 把未知 family 映射到已注册 family。
- `get_fallback`：按字符查找跨 family 字体。
- `destroy_provider`：释放 path/index 映射和 provider 私有状态。

provider 释放时，libass 先释放每个字体的 `ASS_Face`，再调用 `destroy_provider()` 释放映射数组，因此 `FontRecord.face` 只在 provider 活跃期间使用。

### 3.7 API 29、weak symbol 和链接

所有 Android NDK Font API 声明都在 `__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__` 定义之后包含。直接调用 API 29 函数的内部 helper 标注 Android 29 availability，并由正向的 `__builtin_available(android 29, *)` 分支保护。

源文件使用：

```c
#pragma comment(lib, "android")
```

Clang/LLD 会将它记录为 ELF `.deplibs`。当前工程的 Android 链接启用了 `--as-needed`，而 API 29 函数全部是 weak symbol；如果只有 weak 引用，`libandroid.so` 可能被链接器丢弃。因此实现额外引用 API 9 的 `AConfiguration_getSdkVersion` 作为稳定 link anchor：

- 不调用该函数，只保留一个 volatile function pointer。
- API 9 起可用，兼容当前 Android min SDK。
- 确保最终共享库包含 `DT_NEEDED: libandroid.so`。
- API 29 Font API 仍然保持 `WEAK UND`，低版本由动态链接器解析为空指针。

这样低版本的实际路径是：

```mermaid
flowchart TD
    so["libass.so<br/>依赖 libandroid.so"] --> loader["Android dynamic loader"]
    loader --> old{"系统 API < 29?"}
    old -->|是| weak_null["AFont* / ASystemFont* weak symbol = NULL"]
    weak_null --> builtin_false["__builtin_available = false"]
    builtin_false --> xml["AUTODETECT 继续 androidfonts<br/>解析 fonts.xml"]
    old -->|否| weak_real["Font API symbols resolved"]
    weak_real --> ndk["使用 androidndkfonts"]
```

---

## 4. 与 XML provider 的对比

旧实现见 [`ass_androidfonts.c`](../libass/ass_androidfonts.c)，核心常量是：

```c
#define FONTS_XML  "/system/etc/fonts.xml"
#define FONTS_PATH "/system/fonts"
```

### 4.1 XML provider 的工作方式

XML provider：

1. 打开固定路径 `/system/etc/fonts.xml`。
2. 解析 `<family>`、`<font>`、`weight`、`style`、`index`。
3. 将 `/system/fonts` 下的路径注册到 libass。
4. 解析 `<alias name="..." to="...">`，通过 `get_substitutions()` 映射名字。
5. 不实现 `get_fallback()`，因此不能主动按照缺失字符切换到另一 family。

XML alias 中的 `weight` 当前只被读取，没有参与实际映射权重计算，源码中也保留了对应 TODO。

### 4.2 能力差异

**字体发现**

- XML：依赖系统私有 XML 文件、固定路径和具体 XML 格式。
- NDK：使用 Android 稳定 NDK Font API，由系统返回可用路径和 collection index。

**别名**

- XML：显式读取 alias 表，行为比较直观、可调试。
- NDK：让 `AFontMatcher` 解析 generic/设备 alias，再将 matcher 结果反查为 FreeType family。

**缺字 fallback**

- XML：没有 provider `get_fallback`，只能在同 family 的已注册 face 中尝试。
- NDK：将 codepoint 转成 UTF-16，调用 `AFontMatcher_match()`，支持 Latin、CJK、emoji 和其他脚本的系统级 fallback；最终能否渲染仍取决于字体是否有 FreeType 可用的 scalable outline。

**版本兼容**

- XML：通常可覆盖 API 29 以下设备，但依赖 `/system/etc/fonts.xml` 的存在和格式。
- NDK：API 29+ 才有匹配能力；通过 weak symbol 和 `__builtin_available` 在较低 API 上安全降级到 XML。

**样式和变体**

- XML：直接读取 XML 中声明的 weight/style/index。
- NDK：读取 `AFont` 的 weight/italic，但当前不应用 axis variation，也无法从 fallback 回调取得完整请求样式。

**维护成本**

- XML：需要维护私有文件格式、路径和不同厂商 XML 差异。
- NDK：接口更稳定，但要处理 API availability、weak symbol、FreeType 反查和启动期开销。

```mermaid
flowchart LR
    subgraph xml["androidfonts / XML"]
        xfile["/system/etc/fonts.xml"]
        xpath["固定 /system/fonts 路径"]
        xalias["显式 alias"]
        xreg["枚举 + 注册"]
        xfile --> xpath --> xreg
        xfile --> xalias --> xreg
        xreg -. "无 get_fallback" .-> xfail["缺字时不能跨 family"]
    end

    subgraph ndk["androidndkfonts / NDK"]
        niter["ASystemFontIterator"]
        nmatch["AFontMatcher_match"]
        nmap["path + index map"]
        nreg["枚举 + 注册"]
        niter --> nmap --> nreg
        nmatch --> nmap
        nreg --> nfb["get_fallback<br/>按字符跨 family"]
    end
```

### 4.3 为什么保留 XML provider

NDK provider 并不是 XML provider 的完全替代：

- API 28 及以下仍需要 XML provider。
- 某些厂商可能没有完整实现 NDK Font API，构造器需要允许自动检测继续降级。
- XML 的显式 alias 在特定设备上可能比通用 matcher 更可预测。
- XML provider 的实现路径简单，适合作为低版本和异常设备的兜底。

---

## 5. 优点

### 5.1 系统级字符 fallback

Android matcher 直接参与选择，可以处理：

- Latin 主字体缺少汉字。
- 简体、繁体、日文或韩文需要不同 CJK 字体。
- 稀有 Unicode 脚本。
- 系统 emoji 字体和其他特殊字体的候选选择（前提是字体提供 FreeType 可用的 scalable outline）。

最终仍由 FreeType 验证 glyph，避免把 matcher 的 tofu 结果当作真实字体。

### 5.2 更少依赖私有 XML

不再直接依赖 `/system/etc/fonts.xml` 的解析细节，路径、TTC index 和系统匹配由 NDK API 提供。

### 5.3 与现有 libass 架构兼容

provider 没有改变渲染后端：

```text
Android NDK → path + index → FreeType → ASS_Face → HarfBuzz → libass rasterizer
```

因此不会引入 Android 专用的绘制结果，也不会绕过 libass 对嵌入字体、粗斜体和 glyph 检查的既有逻辑。

### 5.4 可以安全部署到低 minSdk 构建

API 29 函数是 weak symbol，构造器有运行时 availability 检查；Android API 21 的构建已经验证可以链接，低版本运行时会回到 XML provider。

---

## 6. 当前缺点和边界

1. **API 29+ 才能获得 NDK matcher**
   - API 28 及以下只能使用 XML provider。
   - 设备厂商的 API 实现仍可能存在差异。

2. **启动时枚举和打开字体较重**
   - `ASystemFontIterator` 返回的系统字体会在 provider 创建时批量探测。
   - 每个 face 都需要 FreeType metadata 和 `ASS_Face`。
   - 低端设备上的首次 `ass_set_fonts()` 可能变慢。

3. **fallback 每次创建 matcher**
   - 当前为了避免 `AFontMatcher` 的线程安全问题，每次 fallback 调用都创建并销毁 matcher。
   - 高频 CJK/emoji 文本可能产生额外开销。

4. **fallback 没有真实 style 和 locale**
   - 回调没有 weight、italic、locale 参数。
   - 当前固定 normal style，也没有调用 `AFontMatcher_setLocales()`。

5. **variation axes 被忽略**
   - `AFont_getAxisCount()`、`AFont_getAxisTag()` 和 `AFont_getAxisValue()` 尚未应用。
   - 同一个 variable font 的不同实例可能按 `path + index` 去重。

6. **family 反查依赖 path + index**
   - NDK `AFont` 没有直接的 family getter。
   - 如果 matcher 返回的路径与枚举结果不一致，provider 会尝试动态注册；注册失败时 fallback 只能返回 `NULL`。

7. **稳定 link anchor 是工程兼容措施**
   - `AConfiguration_getSdkVersion` 不是字体功能，只是为了在 `--as-needed` 下保留 `libandroid.so`。
   - 如果未来构建系统能可靠地保留 `.deplibs` 依赖，可以重新评估是否移除该 anchor。

8. **当前没有设备级自动化测试**
   - 应在 API 28、29 或更高版本设备/模拟器上验证真实系统字体、TTC、CJK、emoji 和未知 family。

---

## 7. 后续改进方向

```mermaid
mindmap
  root((androidndkfonts 演进))
    性能
      缓存 family + codepoint
      复用线程本地 AFontMatcher
      match_fonts 按需注册
    选字质量
      fallback 传递 weight/italic
      传递 locale
      应用 variable font axes
    元数据
      使用 Android family metadata
      保留 localized names
      更精确的 path/index/axis key
    架构
      与 XML alias 共享策略
      抽象 Android fallback cache
      评估 native ASS_Face
    测试
      API 28 fallback
      API 29 NDK path
      API 34 emoji/CJK/TTC
```

### 7.1 评估口径

- **可行性**：高表示现有 provider 接口和 Android API 基本已经具备条件；中表示需要较明显的接口或架构调整；低表示依赖尚未提供的系统能力或新的渲染后端。
- **复杂度**：低表示局部改动即可完成；中表示涉及缓存、线程或多个模块；高表示需要修改 fontselect 数据流、FreeType 集成或增加新的系统后端。

### 7.2 性能

- **缓存 `(family, codepoint)` 的 fallback 结果**  
  **可行性：高；复杂度：中。** 只需在 provider 私有状态中增加有界 hash/LRU，并缓存成功的 family 和失败结果。需要处理并发访问、设备字体配置变化以及缓存的内存上限；这是收益和风险最平衡的第一项优化。

- **复用线程本地 `AFontMatcher`**  
  **可行性：中；复杂度：中高。** 可以减少 matcher 的创建销毁，但必须确认 NDK matcher 的线程安全边界，并处理线程数量增长、线程退出和 provider 销毁后的悬挂状态。只有在 fallback cache 仍不足时才值得实施。

- **通过 `match_fonts` 延迟注册字体**  
  **可行性：中；复杂度：高。** 能明显降低启动时的 FreeType 开销，但 `get_fallback`、family 反查、重复注册和多线程加载必须保持一致；需要重新验证 fontselect 的 metadata 生命周期，不能只把当前的批量枚举改成简单按需打开。

### 7.3 选字质量

- **把真实 weight/italic 传给 fallback**  
  **可行性：中；复杂度：高。** 当前 `GetFallbackFunc` 只有 `family + codepoint`，需要扩展内部回调上下文并检查所有 provider 和调用点，再把样式传给 `AFontMatcher_setStyle()`。收益明确，但影响面大于 provider 单文件。

- **把 locale 传给 fallback**  
  **可行性：中低；复杂度：高。** Android matcher 支持 locale，但 ASS 事件未必携带可靠语言信息，且现有回调没有 locale 参数。需要定义 locale 来源、默认值和脚本/语言标签的优先级，否则可能让中日韩 fallback 变得不稳定。

- **应用 variable-font axes**  
  **可行性：中低；复杂度：高。** 需要读取 `AFont_getAxisCount()` / `AFont_getAxisTag()` / `AFont_getAxisValue()`，转换为 FreeType variation coordinates，并让 `ASS_Face` 保存实例状态；同时 `path + index` 去重 key 也必须扩展为包含 axis 值。

### 7.4 元数据

- **使用更多 Android family metadata**  
  **可行性：中；复杂度：中。** 可以先利用 NDK 暴露的 locale、weight 和 style 信息补充当前 FreeType 元数据，但 `AFont` 没有完整 family getter，仍需保留 FreeType 反查和失败兜底。

- **保留 localized names**  
  **可行性：中低；复杂度：中高。** FreeType 已能读取部分 SFNT fullname，难点在于把 platform/language ID 与 Android locale 对齐，并避免将多个本地化名称错误地当成不同 family。

- **使用更精确的 `path/index/axis` key**  
  **可行性：高（不含 axis 时）；复杂度：低到中。** 当前 `path + collection index` 已能覆盖普通 TTC/OTC；若纳入 variable font，则需要规范化 axis 顺序、精度和默认值，复杂度随之升高。

### 7.5 架构和兼容性

- **与 XML provider 共享 alias 策略**  
  **可行性：高；复杂度：中。** 可以抽取通用 alias 规范化、日志和冲突处理逻辑，但必须保留 XML provider 对旧 Android 的兼容，且不能让 NDK matcher 的设备行为被静态 XML 规则覆盖。

- **抽象 Android fallback cache**  
  **可行性：中；复杂度：中高。** 共享缓存可以减少 XML/NDK provider 的重复工作，但需要统一 key、失效策略、线程安全和 provider 生命周期；应先验证 NDK provider 的缓存需求，再决定是否值得抽象。

- **实现 native `ASS_Face` 后端**  
  **可行性：低；复杂度：很高。** 需要把 Android 原生轮廓、SFNT 表、HarfBuzz 所需数据和 libass 的 face 接口完整衔接，当前公开 NDK API 也有限。只有在 FreeType 无法打开但系统仍能绘制的字体成为实际阻塞时才应启动。

### 7.6 验证项

- **API 28 fallback 到 XML**  
  **可行性：高；复杂度：低。** 可用 API 28 设备或模拟器验证 `AUTODETECT → androidfonts`、API 29 weak symbol 和无崩溃降级。

- **API 29 NDK 主路径**  
  **可行性：高；复杂度：低。** 验证 `ASystemFontIterator` 枚举、`AFontMatcher` 别名、TTC index 和 `Using font provider androidndkfonts` 日志即可。

- **API 29+ 的 CJK、emoji、补充平面和 TTC/OTC**  
  **可行性：高；复杂度：中。** 测试素材容易准备，但需要区分 scalable outline 与 color/bitmap-only emoji；还要确认同一字符在主字体缺字时确实触发跨 family fallback，而不是仅由主字体覆盖。

### 7.7 建议实施顺序

1. **先做 fallback cache**：高可行性、复杂度中，能直接降低 matcher 和 FreeType 反查开销。
2. **补齐 API 28/29+ 设备测试**：高可行性、复杂度低到中，为后续优化建立回归基线。
3. **再评估 style/locale/variation 上下文**：可行性中低、复杂度高，应作为成组的 fontselect 接口设计。
4. **最后考虑 lazy loading、共享抽象和 native `ASS_Face`**：它们的复杂度和回归面最大，应由性能数据或真实兼容性问题驱动。

---

## 8. 构建与验证

### 8.1 非 Android 构建

`projects/libass/CMakeLists.txt` 会在非 Android 平台显式排除 `ass_androidndkfonts.c`，因此不会要求 Android NDK headers。

### 8.2 Android minSdk 构建

关键点是使用较低 deployment target 验证 weak API：

```text
ANDROID_ABI=arm64-v8a
ANDROID_PLATFORM=android-21
```

源文件只对 NDK provider 启用：

```text
-Werror=unguarded-availability
```

这可以防止新增的 API 29 调用遗漏 availability guard。

如果工具链默认使用 `c++_static` 并在链接阶段报 `-lgcc` 找不到，可改用
`ANDROID_STL=c++_shared`。这是 Android 工具链的 C++ runtime 配置，不是
NDK provider 的运行时要求。

### 8.3 ELF 检查

使用 NDK `llvm-readelf` 检查生成的共享库：

```text
llvm-readelf -Ws libass.so
```

预期：

- `AFontMatcher_*`、`ASystemFontIterator_*`、`AFont_*` 是 `WEAK UND`。
- 动态依赖包含 `libandroid.so`。
- API 21 构建可以完成编译和链接。

### 8.4 设备日志

建议关注：

```text
androidndkfonts: scanned ... system font entries
androidndkfonts: fallback U+.... (family) -> ...
androidndkfonts: no fallback for U+.... (family)
fontselect: (...) -> ...
```

API 28 的预期是看不到 NDK provider 的 ready 日志，并看到 XML provider 被选中；API 29+ 则应看到 `androidndkfonts`。

---

## 9. 相关文件

- [`libass/ass_androidndkfonts.c`](../libass/ass_androidndkfonts.c)：Android NDK provider 实现。
- [`libass/ass_androidndkfonts.h`](../libass/ass_androidndkfonts.h)：provider 构造器声明。
- [`libass/ass_androidfonts.c`](../libass/ass_androidfonts.c)：旧的 XML provider。
- [`libass/ass_fontselect.c`](../libass/ass_fontselect.c)：provider 注册、选择和 fallback 状态机。
- [`libass/ass_fontselect.h`](../libass/ass_fontselect.h)：provider 回调与 `extended_family` 语义。
- [`libass/ass.h`](../libass/ass.h)：`ASS_DefaultFontProvider` 公共枚举。
- [`../../../projects/libass/CMakeLists.txt`](../../../projects/libass/CMakeLists.txt)：Android 条件编译和 availability warning。

---

## 10. 小结

`androidndkfonts` 让 libass 在 Android API 29+ 上使用系统 NDK Font API 枚举字体，并利用 `AFontMatcher` 完成字符级 fallback；实际轮廓仍由 FreeType 打开，避免改变 libass 的渲染模型。

与 XML provider 相比，它的主要收益是更可靠的系统匹配和跨 family 缺字 fallback；主要代价是 API 29 依赖、启动枚举成本、matcher/locale/style/variation 仍未充分缓存或传递。

在 API 29+ 设备上完成真实字体覆盖测试、增加 fallback cache，并扩展 fallback 回调上下文，是后续最有价值的工作。
