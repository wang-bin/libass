# OpenHarmony / HarmonyOS 系统字体（ohosfonts）

[English](ohosfonts.md)

本文说明本 fork 中 [`libass/ass_ohosfonts.c`](../libass/ass_ohosfonts.c) 如何在 **OpenHarmony / HarmonyOS（OHOS）** 上接入系统字体，以及近期为修复「大量字幕无法渲染」所做改动的原理、局限与后续改进方向。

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

**要点：** 仅注册系统字体文件不够。若缺少 `get_fallback`，拉丁主字体（如 `HarmonyOS Sans`）在遇到汉字时 **无法自动切到** `HarmonyOS Sans SC` / CJK，表现为缺字或整行空白。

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
└── …                           ← 大量脚本专用字体
```

因此「Arial → HarmonyOS Sans」只能解决西文；中文必须再 **fallback 到 SC/CJK**。

---

## 4. 本次改动：问题、根因与修复

### 4.1 现象（改前）

设备上已枚举约 142 个字体路径，但仍大量失败。日志中两类典型错误：

| 类型 | 样例 | 日志特征 |
|------|------|----------|
| A. 族名不存在 | Style=`Verdana` / `Georgia` | `failed to find any fallback with glyph 0x0 for font: (Verdana, …)` |
| B. 缺 CJK 字形 | Style=`Arial`，文案含「大家…」 | 先命中 `HarmonyOS_Sans.ttf`，再 `Glyph 0x5927 not found`，随后 fallback 失败 |

### 4.2 根因

```mermaid
flowchart LR
  subgraph before [改前 ohosfonts]
    enumOk["枚举系统字体 OK"]
    subNarrow["substitutions 过窄<br/>无 Verdana/Georgia"]
    noFb["未实现 get_fallback"]
  end

  enumOk --> subNarrow
  subNarrow --> missA["类型 A: 完全选不中"]
  enumOk --> noFb
  noFb --> missB["类型 B: 拉丁命中但汉字死路"]
```

1. **`get_substitutions` 不全**：只映射了 arial/helvetica 等，ASS 常用的 Verdana/Georgia 等未映射。
2. **未实现 `get_fallback`**：与 CoreText/DirectWrite/Fontconfig 不对齐；缺字形时无法跨到 `HarmonyOS Sans SC`。
3. **未设置 `extended_family`**：即便将来返回 fallback 族名，扩展族匹配也可能失败。

> 说明：`/system/fonts` 下的 `hm_symbol_config*.json`、`visibility_list.json` 是 HM Symbol 配置，**与 ASS 选字无关**。

### 4.3 修复内容

| 改动 | 说明 |
|------|------|
| 实现 `get_fallback` | API 12：`MatchFamilyStyleCharacter` → 族名反查 → 失败则静态表 |
| 扩展 `font_substitutions` | Verdana/Georgia/Tahoma/…；微软雅黑 → SC |
| 接入 `GetSystemFontConfigInfo` | 系统 generic/alias（及命名 fallback 组）生成动态 substitutions；静态表仅补缺 |
| 设置 `extended_family` | 与 `families[0]` / Drawing 的 `fontFamily` 一致 |
| 诊断日志（`MSGL_V` / `INFO` / `DBG2`） | substitute 命中、fallback 路径、非 scalable 跳过、scan summary、FontConfigInfo 摘要；单 face 在 DBG2 |

#### `get_fallback` 流程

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

**为何需要「反查」：** NDK 的 `drawing_typeface.h` **没有** `TypefaceGetFamilyName`。只能：

1. 用 `MatchFamilyStyleCharacter` 得到系统选中的 typeface
2. 枚举 `FontMgrGetFamilyName`，对各族再 `MatchFamilyStyle` / `MatchFamilyStyleCharacter`
3. 若得到的 typeface 与步骤 1 **指针相同**（依赖 Skia 缓存），则认定该族名
4. 否则查 `script_fallback_ranges[]`（按 Unicode 区间映射到 HarmonyOS / Noto 族名），未命中则 `"HarmonyOS Sans"`

#### 别名表

优先设备 `FontConfigInfo` 的 generic/alias；静态表只补缺：

```text
来源                           示例
────────────────────────────────────────────────────────────
系统 generic alias             设备定义 → HarmonyOS Sans / …
系统命名 fallback 组           groupName → 组内第一个族
静态 ASS/CSS（仅未覆盖时）     sans-serif, arial, verdana, …
                               microsoft yahei / 微软雅黑 → SC
```

### 4.4 改后验证（与日志对照）

| 用例 | 期望 | 实测 |
|------|------|------|
| Verdana / Georgia | 映射到 HarmonyOS Sans（及 Italic 变体） | `→ HarmonyOS_Sans*.ttf`，无 `glyph 0x0` 失败 |
| Arial + 汉字 | Latin 后再选 SC | `HarmonyOS_Sans.ttf` → `Glyph 0x5927` → `HarmonyOS_Sans_SC.ttf` |
| 无同名的西文字体（如 Gandhi Sans） | `get_fallback(0)` 落到默认族 | 可落到系统 Sans；内嵌字体仍优先 |
| `GetSystemFontConfigInfo` | 加载系统 alias，静态仅补缺 | `6 generics, …, 10 alias + 0 named-fallback maps`；`23 substitution mappings ready`（数值因机型而异） |
| 全局 | 无 `failed to find any fallback` | 计数为 **0** |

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

## 5. 与应用侧的配合

| API | 建议 |
|-----|------|
| `ass_set_fonts(..., default_family, …)` | 可设 `"HarmonyOS Sans"` 或 `"HarmonyOS Sans SC"` 作最后兜底 |
| `ass_set_fonts_dir` | **不要**指到应用 cache；错误配置会产生 `Loading font file '.../blobShader' / Is a directory` 噪声 |
| `ass_set_message_cb` | 关注 `[ass] ohosfonts:` / `fontselect:` 行便于排查 |

ohosfonts **不**读取 HM Symbol JSON，也 **不**依赖应用私有字体目录即可完成系统字渲染（嵌入字体仍按 libass 常规路径处理）。

---

## 6. 当前缺点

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

## 7. 后续可改进方向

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

| 优先级 | 项 | 说明 |
|--------|----|------|
| 高 | 缓存 `get_fallback` 结果 | `(family, codepoint)` → 族名，避免每次扫全部 FontMgr 族 |
| 中 | fallback 使用真实样式 | 把 bold/italic 映射进 `OH_Drawing_FontStyleStruct`（需扩展 fontselect 回调或在 provider 内另存样式） |
| 中 | 按语言使用 fallback 组 | 利用 `FontFallbackInfo.language` 在命名/默认组中选型 |
| 中 | 若 NDK 增加 `TypefaceGetFamilyName` | 去掉指针反查，简化并提高正确率 |
| 低 | 实现 `match_fonts` | 延迟打开罕见字体，缩短启动 |
| 低 | 原生 Drawing `ASS_Face` 后端 | 仅当出现 FreeType 无法打开的系统字时再做 |

---

## 8. 相关文件

| 路径 | 说明 |
|------|------|
| [`libass/ass_ohosfonts.c`](../libass/ass_ohosfonts.c) | OHOS Font Provider 实现 |
| [`libass/ass_ohosfonts.h`](../libass/ass_ohosfonts.h) | 声明 `ass_ohosfonts_add_provider` |
| [`libass/ass_fontselect.c`](../libass/ass_fontselect.c) | 选字状态机；注册 `ohosfonts` |
| [`libass/ass_fontselect.h`](../libass/ass_fontselect.h) | Provider 回调与 `extended_family` 语义 |
| [`doc/system-fonts-without-freetype.cn.md`](system-fonts-without-freetype.cn.md) | Apple 侧「系统轮廓绕过 FreeType」对照文档 |
| [`doc/ohosfonts.md`](ohosfonts.md) | 本文英文版 |

---

## 9. 小结

ohosfonts 让 libass 在 **无 Fontconfig** 的 OHOS 上，用 Native Drawing **枚举系统字 + FreeType 渲染**，并通过对齐其它平台的 **`get_substitutions` + `get_fallback`**，解决「西文族名找不到」和「拉丁字体无汉字」两类主因。

当前方案在 API 12 真机上已验证可用；主要技术债是 **族名反查脆弱**、**缺字静态表维护成本**，以及未来可能需要的 **按需加载与原生轮廓后端**。名称别名已走系统 `FontConfigInfo`。
