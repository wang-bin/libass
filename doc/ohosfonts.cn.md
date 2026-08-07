# OpenHarmony / HarmonyOS 系统字体（ohosfonts）

[English](ohosfonts.md)

本文说明本 fork 中 [`libass/ass_ohosfonts.c`](../libass/ass_ohosfonts.c) 如何在 **OpenHarmony / HarmonyOS（OHOS）** 上接入系统字体：架构、选字策略、设计依据、局限与演进方向。

目标 API level：**12**（`OH_Drawing_FontMgr` / `MatchFamilyStyleCharacter` / FontParser 为 min SDK，**不做** `__builtin_available`）。仅对更高版本枚举 API（14 / 18）使用 `__builtin_available`。

---

## 1. 背景：libass 如何选字体

libass 渲染 ASS/SSA 时，不直接「画一整段系统文字」，而是：

1. 按 Style / `\fn` 解析出 **字体族名**（如 `Arial`、`Verdana`）
2. 通过 **Font Provider** 在系统/嵌入字体中匹配文件
3. 用 FreeType 打开路径，HarfBuzz 塑形，再走自有描边与栅格

各平台有不同的 provider（逻辑对标）：

| 平台 | Provider | 典型能力 |
|------|-----------|----------|
| Linux | Fontconfig | 别名 + **按字符 fallback** |
| Windows | DirectWrite | 别名 + **按字符 fallback** |
| Apple | CoreText | 别名 + **按字符 fallback** |
| Android | androidfonts | 解析 `fonts.xml` 别名 |
| **OHOS** | **ohosfonts** | Drawing 枚举 + 别名 + **按字符 fallback** |

核心入口在 `ass_font_select()`（[`ass_fontselect.c`](../libass/ass_fontselect.c)）：同族匹配失败或缺字形时，会依次尝试 `default_family`、provider 的 **`get_fallback`**、再 `default_font` 路径。

```mermaid
flowchart TD
  req["请求: family + bold/italic + codepoint"] --> sub["get_substitutions<br/>别名映射"]
  sub --> find["find_font<br/>同族名匹配 + check_glyph"]
  find -->|命中| ok["返回字体路径 / face"]
  find -->|未命中| def["default_family"]
  def -->|仍失败| fb["get_fallback 跨族"]
  fb --> find2["再 find_font<br/>match_extended_family"]
  find2 -->|命中| ok
  find2 -->|失败| path["path_default"]
  path -->|仍无| fail["fontselect failed"]
```

**要点：** 仅注册系统字体文件不够。若缺少 `get_fallback`，拉丁主字体（如 `HarmonyOS Sans`）在遇到汉字时 **无法自动切到** `HarmonyOS Sans SC` / CJK。别名与 fallback 的实现见 [§4](#4-选字实现别名与跨族-fallback)，动机与日志形态见 [§5](#5-设计依据与日志验证示例)。

---

## 2. OHOS 上为什么需要独立 provider

OHOS **没有** Fontconfig / DirectWrite / CoreText。系统字体在 `/system/fonts`，通过 **Native Drawing**（`libnative_drawing.so`）查询：

- 字体列表 / 描述符：`FontParser`、`MatchFontDescriptors`、`GetSystemFontFullNamesByType` 等
- 按字符匹配字型：`OH_Drawing_FontMgrMatchFamilyStyleCharacter`（API 12）

ohosfonts 的职责：

1. **枚举** 系统可缩放字体，注册进 libass 的 font list
2. **别名** 把 ASS 常见 Windows/CSS 字体名映射到 HarmonyOS 族名
3. **跨族 fallback** 在缺字形时返回含该字符的族名
4. 实际轮廓仍由 **FreeType** 打开磁盘路径（与 CoreText「系统轮廓」方案不同）

```mermaid
flowchart LR
  subgraph app [播放器 / 应用]
    setFonts["ass_set_fonts<br/>ASS_FONTPROVIDER_AUTO 或 OHOSFONTS"]
  end

  subgraph libass [libass]
    select["ass_font_select"]
    provider["ass_ohosfonts"]
    ft["ASS_Face / FreeType"]
    render["描边 / 栅格"]
  end

  subgraph ohos [OHOS Native Drawing]
    enumApi["字体枚举 API<br/>12 / 14 / 18"]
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

## 3. 模块结构与生命周期

### 3.1 入口与回调

`ass_ohosfonts_add_provider()` 在 fontselect 初始化时被注册为 `ASS_FONTPROVIDER_OHOSFONTS`（短名 `ohosfonts`）。

| 回调 | 作用 |
|------|------|
| `check_glyph` / `check_postscript` / `destroy_font` | 基于已打开的 `ASS_Face`（FreeType） |
| `get_substitutions` | 动态表：`GetSystemFontConfigInfo` + 静态 ASS/CSS 兜底 |
| `get_fallback` | FontMgr 按字符找族 + 静态 Unicode 备选 |
| `destroy_provider` | 销毁 `OH_Drawing_FontMgr` 并释放 substitutions |

私有数据：

```c
typedef struct {
    OH_Drawing_FontMgr *font_mgr;  /* API 12，供 get_fallback */
    ASS_FontMapping *substitutions;
    int n_substitutions;
} ProviderPrivate;
```

创建 provider 时别名加载顺序：

1. `OH_Drawing_GetSystemFontConfigInfo` — `fontGenericInfoSet[].aliasInfoSet` → 族名；有 `groupName` 的 `fallbackGroupSet` → 组内第一个 fallback 族
2. 仅对尚未存在的名字补入静态 `font_substitutions[]`（系统优先）
3. `groupName` 为空/`NULL` 的默认 fallback 链 **不当别名**（缺字仍走 `get_fallback`）

### 3.2 字体枚举（按运行时 API 降级）

```mermaid
flowchart TD
  start["scan_fonts()"] --> a18{"ohos 18+ ?<br/>MatchFontDescriptors"}
  a18 -->|成功且 path>0| done["注册完成"]
  a18 -->|否则| a14{"ohos 14+ ?<br/>FullNames + Descriptor"}
  a14 -->|成功| done
  a14 -->|否则| a12["API 12 FontParser<br/>（min SDK，无 available 守卫）"]
  a12 -->|成功| done
  a12 -->|失败| warn["WARN: 枚举失败"]
```

每条路径对每个字体文件：

1. `FT_New_Face` 探测 `num_faces`（支持 TTC）
2. `add_face`：写入 `families`、`fullnames`、`weight`、`style_flags`、**`extended_family`**
3. `ass_face_ft_open` + `ass_font_provider_add_font`

`extended_family` 必须设置：`get_fallback` 返回的族名在 `select_font(..., match_extended_family=true)` 时会匹配该字段。

### 3.3 系统字体布局（示意）

OHOS 上拉丁与 CJK **拆成不同文件**（与「一个 Arial 含全球字形」不同）：

```text
/system/fonts/
├── HarmonyOS_Sans.ttf          ← 拉丁 / 通用无衬线（约数百 KB）
├── HarmonyOS_Sans_Italic.ttf
├── HarmonyOS_Sans_SC.ttf       ← 简体中文（约数十 MB）
├── HarmonyOS_Sans_TC.ttf       ← 繁体
├── NotoSansCJK-Regular.ttc     ← CJK 补充
├── NotoSans[wdth,wght].ttf     ← 多文种 Noto
├── HMSymbolVF.ttf              ← HM Symbol 可变字体
├── hm_symbol_config.json       ← HM Symbol 图层/动画配置（旧）
├── hm_symbol_config_next.json  ← 同上（新版，体积更大）
├── visibility_list.json        ← 部分字体可见性名单
└── …                           ← 大量脚本专用字体 / emoji 等
```

因此「Arial → HarmonyOS Sans」只能解决西文；中文必须再 **fallback 到 SC/CJK**。

同目录下的 JSON **不是**普通 OpenType，也不参与 libass 选字：

| 文件 | 作用 | 与 ohosfonts |
|------|------|----------------|
| `hm_symbol_config.json` / `hm_symbol_config_next.json` | HarmonyOS **HM Symbol** 的图层分组、动画曲线等渲染元数据（配合 `HMSymbolVF.ttf`） | **不读取**；ASS 用轮廓/字形，不走 Symbol 动画管线 |
| `visibility_list.json` | 系统侧「可见/启用」字体名单（如列出少量额外 TTF） | **不读取**；枚举走 Drawing API，不解析该名单 |

---

## 4. 选字实现：别名与跨族 fallback

ohosfonts 在枚举之外，通过 **`get_substitutions` + `get_fallback` + `extended_family`** 对齐其它平台的选字能力。细节实现见 [`ass_ohosfonts.c`](../libass/ass_ohosfonts.c)。

### 4.1 别名（`get_substitutions`）

ASS / CSS 常见名（`Arial`、`Verdana`、`sans-serif` 等）在 OHOS 上通常没有同名文件，需要映射到系统族名。创建 provider 时构建一张动态 `substitutions` 表（加载顺序见 [§3.1](#31-入口与回调)）：

| 来源 | 行为 |
|------|------|
| 系统 `FontConfigInfo` generic alias | `alias → generic.familyName` |
| 系统命名 fallback 组 | 非空 `groupName` → 组内第一个 fallback 族 |
| 静态 `font_substitutions[]` | 仅补尚未覆盖的 ASS/CSS 名（如 verdana、微软雅黑 → SC） |

空 / `NULL` `groupName` 的默认 fallback 链 **不当别名**；缺字仍由 `get_fallback` 处理。

```text
来源                           示例
────────────────────────────────────────────────────────────
系统 generic alias             设备定义 → HarmonyOS Sans / …
系统命名 fallback 组           groupName → 组内第一个族
静态 ASS/CSS（仅未覆盖时）     sans-serif, arial, verdana, …
                               microsoft yahei / 微软雅黑 → SC
```

### 4.2 跨族 fallback（`get_fallback`）

缺字形时，`ass_font_select` 调用 `get_fallback(family, codepoint)`，期望返回含该字符的 **另一族名**（再经 `find_font` + `match_extended_family` 命中已注册 face）。

```mermaid
flowchart TD
  in["get_fallback(family, codepoint)"] --> z{"codepoint == 0?"}
  z -->|是| def["返回 HarmonyOS Sans<br/>default family"]
  z -->|否| mgr{"FontMgr 可用?"}
  mgr -->|否| st1["静态表 script_fallback_ranges"]
  mgr -->|是| match["MatchFamilyStyleCharacter"]
  match -->|NULL| st2["静态表<br/>Match miss"]
  match -->|typeface| rev["遍历 FontMgr 族名<br/>指针比对反查族名"]
  rev -->|命中| ok["返回系统族名<br/>via=FontMgr"]
  rev -->|失败| st3["静态表<br/>via=FontMgr+static"]
```

- `codepoint == 0`：表示「族名本身选不中」，返回默认族 `HarmonyOS Sans`。
- 有码点时优先 `OH_Drawing_FontMgrMatchFamilyStyleCharacter`（API 12）。
- NDK **没有** `TypefaceGetFamilyName`，故对匹配到的 typeface 做族名反查：枚举 `FontMgrGetFamilyName`，再 `MatchFamilyStyle` / `MatchFamilyStyleCharacter`，以 typeface **指针相等**（依赖 Skia 缓存）认定族名；失败则查静态 `script_fallback_ranges[]`（Unicode 区间 → HarmonyOS / Noto），未命中则 `"HarmonyOS Sans"`。

### 4.3 `extended_family` 与诊断

注册每个 face 时把 Drawing / OpenType 族名写入 **`extended_family`**（通常与 `families[0]` 一致）。`get_fallback` 返回的名字在 `select_font(..., match_extended_family=true)` 时依赖该字段，否则跨族命中会失败。

常用日志前缀（`MSGL_V` / `INFO` / `DBG2`）：

| 前缀 | 含义 |
|------|------|
| `FontMgr ready` | FontMgr 创建成功及族数量 |
| `FontConfigInfo:` / `substitution mappings ready` | 系统别名加载摘要 |
| `registered fonts` / `scan summary` | 枚举结果与 face 计数 |
| `substitute 'X' -> 'Y'` | 别名命中 |
| `fallback U+…` | 跨族路径（`FontMgr` / `FontMgr+static` / `static` / `default family`） |
| `skip non-scalable` / `add …` | 跳过 bitmap / 注册单 face（后者多为 DBG2） |

---

## 5. 设计依据与日志验证示例

### 5.1 缺少能力时的典型失败

仅完成枚举、却没有别名或 `get_fallback` 时，即使设备上有约 142 个字体路径，仍会出现两类典型失败：

| 类型 | 样例 | 日志特征 |
|------|------|----------|
| A. 族名不存在 | Style=`Verdana` / `Georgia` | `failed to find any fallback with glyph 0x0 for font: (Verdana, …)` |
| B. 缺 CJK 字形 | Style=`Arial`，文案含汉字 | 先命中 `HarmonyOS_Sans.ttf`，再 `Glyph 0x5927 not found`，随后 fallback 失败 |

### 5.2 与系统设计的对应关系

```mermaid
flowchart LR
  subgraph constraints [OHOS 约束]
    enumOk["枚举系统字体"]
    needAlias["ASS/CSS 名与系统族名不同"]
    splitFace["拉丁与 CJK 分文件"]
  end

  enumOk --> needAlias
  needAlias --> needSub["需要 get_substitutions"]
  enumOk --> splitFace
  splitFace --> needFb["需要 get_fallback"]
  needFb --> needExt["需要 extended_family"]
```

1. **仅枚举不够**：ASS 常用 Windows/CSS 名在磁盘上往往不存在 → 必须有 substitutions（系统 `FontConfigInfo` + 静态补缺）。
2. **拉丁与 CJK 分族**：`HarmonyOS Sans` 不含汉字 → 缺字形时必须跨到 `HarmonyOS Sans SC` / CJK（与 CoreText / DirectWrite / Fontconfig 的 `get_fallback` 对齐）。
3. **fallback 名要能匹配已注册 face**：靠 `extended_family` + `match_extended_family`。

> 说明：`/system/fonts` 下的 `hm_symbol_config*.json`、`visibility_list.json` 是 HM Symbol 配置，**与 ASS 选字无关**。

### 5.3 期望行为与日志形态

| 用例 | 期望行为 |
|------|----------|
| Verdana / Georgia | 映射到 HarmonyOS Sans（及 Italic 变体），无 `glyph 0x0` 失败 |
| Arial + 汉字 | 先 Latin `HarmonyOS_Sans.ttf`，再 fallback 到 `HarmonyOS_Sans_SC.ttf` |
| 无同名的西文字体（如 Gandhi Sans） | `get_fallback(0)` 落到默认族；内嵌字体仍优先 |
| `GetSystemFontConfigInfo` | 加载系统 alias，静态仅补缺（generics / alias 数量因机型而异） |
| 全局 | 无 `failed to find any fallback` |

verbose / info 日志示例：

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

## 6. 与应用侧的配合

| API | 建议 |
|-----|------|
| `ass_set_fonts(..., default_family, …)` | 可设 `"HarmonyOS Sans"` 或 `"HarmonyOS Sans SC"` 作最后兜底 |
| `ass_set_fonts_dir` | **不要**指到应用 cache；错误配置会产生 `Loading font file '.../blobShader' / Is a directory` 噪声 |
| `ass_set_message_cb` | 关注 `[ass] ohosfonts:` / `fontselect:` 行便于排查 |

ohosfonts **不**读取 HM Symbol JSON，也 **不**依赖应用私有字体目录即可完成系统字渲染（嵌入字体仍按 libass 常规路径处理）。

---

## 7. 当前缺点

1. **族名反查依赖 typeface 指针相等**
   NDK 无官方「typeface → family」API。若运行时每次 `Match*` 返回新包装对象，反查会失败，只能走静态表。

2. **静态 Unicode 表 / 残余别名种子与机型族名可能不完全一致**
   缺字时的 `script_fallback_ranges[]` 仍硬编码常见 HarmonyOS / Noto 名（FontMgr 反查失败时用）。名称别名已优先 `GetSystemFontConfigInfo`，静态 ASS/CSS 仅补缺。冷门古文字体仍可能落到默认 `HarmonyOS Sans`。命名 fallback 组目前只取 **第一个** 族（未用 `FontFallbackInfo.language`）。

3. **`get_fallback` 未使用请求的粗斜体**
   内部固定 `FONT_WEIGHT_400` + `FONT_STYLE_NORMAL`，可能与 Style 的 Bold/Italic 不完全一致（最终仍由 `find_font` 的属性打分纠偏，但可能选到次优文件）。

4. **枚举可能很重**
   启动时打开大量 TTF/TTC 建 face；中低端设备上首次 `ass_set_fonts` 可能偏慢。未做按需 `match_fonts`，也未缓存 `get_fallback` 结果。

5. **仍依赖 FreeType 读文件**
   若未来系统出现类似 Apple `hvgl` 的私有表，仅 Drawing 可渲染、FreeType 打不开时，当前架构会失效（需类似 CoreText `open_face` 的原生轮廓后端）。

---

## 8. 后续可改进方向

```mermaid
mindmap
  root((ohosfonts 演进))
    选字质量
      fallback 传入真实 weight/slant
      按语言选 fallback 组
    API 与性能
      原生 TypefaceGetFamilyName
      按需 match_fonts
      缓存 codepoint→family
    架构
      Drawing 轮廓后端可选
      与 androidfonts 共享别名策略
    可观测性
      统计反查命中率
      fallback 缓存命中率
```

### 建议优先级

| 优先级 | 项 | 说明 | 可行性 |
|--------|----|------|--------|
| 高 | 缓存 `get_fallback` 结果 | `(family, codepoint)` → 族名，避免每次扫全部 FontMgr 族 | **高**：纯 provider 内哈希/LRU，不改 fontselect API；收益直接（反查贵时尤其明显） |
| 中 | fallback 使用真实样式 | 把 bold/italic 映射进 `OH_Drawing_FontStyleStruct` | **中偏低**：`GetFallbackFunc` 目前只有 `family + codepoint`，无样式参数；要么改 fontselect 回调签名，要么在 provider 侧另存「最近请求样式」（易错）。`find_font` 打分已能部分纠偏 |
| 中 | 按语言使用 fallback 组 | 利用 `FontFallbackInfo.language` 在命名/默认组中选型 | **中**：`FontConfigInfo` 已提供 language 字段；难点是 ASS 事件未必有可靠 locale，且空 `groupName` 默认链需改在 `get_fallback` 路径消费，而不仅当别名 |
| 中 | 若 NDK 增加 `TypefaceGetFamilyName` | 去掉指针反查，简化并提高正确率 | **外部依赖**：实现本身简单，但依赖华为/OH 补 API；在此之前只能维持指针反查 + 静态表 |
| 低 | 实现 `match_fonts` | 延迟打开罕见字体，缩短启动 | **中高**：provider 回调已有挂钩；工作量在正确延迟 `FT_New_Face`、与已注册 meta/`get_fallback` 一致，回归面较大 |
| 低 | 原生 Drawing `ASS_Face` 后端 | 仅当出现 FreeType 无法打开的系统字时再做 | **当前低**：`FontGetPathForGlyph` 需 **API 18+**，干净 PathIterator 需 **API 23+**；公开 NDK **无** SFNT `GetTable` 喂 HarfBuzz。目标 API 12 下不现实；仅当真机出现 hvgl 类「选字成功、开 face 失败」再评估 |

---

## 9. 相关文件

| 路径 | 说明 |
|------|------|
| [`libass/ass_ohosfonts.c`](../libass/ass_ohosfonts.c) | OHOS Font Provider 实现 |
| [`libass/ass_ohosfonts.h`](../libass/ass_ohosfonts.h) | 声明 `ass_ohosfonts_add_provider` |
| [`libass/ass_fontselect.c`](../libass/ass_fontselect.c) | 选字状态机；注册 `ohosfonts` |
| [`libass/ass_fontselect.h`](../libass/ass_fontselect.h) | Provider 回调与 `extended_family` 语义 |
| [`doc/system-fonts-without-freetype.cn.md`](system-fonts-without-freetype.cn.md) | Apple 侧「系统轮廓绕过 FreeType」对照文档 |
| [`doc/ohosfonts.md`](ohosfonts.md) | 本文英文版 |

---

## 10. 小结

ohosfonts 让 libass 在 **无 Fontconfig** 的 OHOS 上，用 Native Drawing **枚举系统字 + FreeType 渲染**，并以 **`get_substitutions` + `get_fallback`**（及 `extended_family`）对齐其它平台：名称别名优先系统 `FontConfigInfo`，缺字形时跨族到 SC/CJK 等。

API 12 真机上该策略已可用；主要技术债是 **族名反查脆弱**、**缺字静态表维护成本**，以及未来可能需要的 **按需加载与原生轮廓后端**。
