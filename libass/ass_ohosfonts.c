/*
 * Copyright (C) 2026
 * AI participated
 *
 * This file is part of libass.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "config.h"
#include "ass_compat.h"

#ifdef CONFIG_OHOS

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_IDS_H

#include <native_drawing/drawing_font_mgr.h>
#include <native_drawing/drawing_text_font_descriptor.h>
#include <native_drawing/drawing_text_typography.h>
#include <native_drawing/drawing_typeface.h>
#include <native_drawing/drawing_types.h>

#include "ass_ohosfonts.h"
#include "ass_face.h"
#include "ass_fontselect.h"
#include "ass_library.h"
#include "ass_string.h"
#include "ass_utils.h"

/* Min / compile SDK is API 12. Guard only newer Drawing APIs with __builtin_available. */

#define MAX_FULLNAME 100
#define MAX_PATHS    4096

#define OHOS_DEFAULT_FAMILY    "HarmonyOS Sans"
#define OHOS_CJK_FAMILY        "HarmonyOS Sans SC"

static const ASS_FontMapping font_substitutions[] = {
    {"sans-serif", "HarmonyOS Sans"},
    {"serif", "HarmonyOS Sans"},
    {"monospace", "HarmonyOS Sans"},
    {"helvetica", "HarmonyOS Sans"},
    {"arial", "HarmonyOS Sans"},
    {"times new roman", "HarmonyOS Sans"},
    {"courier new", "HarmonyOS Sans"},
    {"verdana", "HarmonyOS Sans"},
    {"georgia", "HarmonyOS Sans"},
    {"tahoma", "HarmonyOS Sans"},
    {"trebuchet ms", "HarmonyOS Sans"},
    {"comic sans ms", "HarmonyOS Sans"},
    {"segoe ui", "HarmonyOS Sans"},
    {"microsoft yahei", "HarmonyOS Sans SC"},
    {"微软雅黑", "HarmonyOS Sans SC"},
};

typedef struct {
    OH_Drawing_FontMgr *font_mgr;
    ASS_Library *library;
    ASS_FontMapping *substitutions;
    int n_substitutions;
    size_t n_faces_added;
    size_t n_skip_non_scalable;
    size_t n_open_fail;
    size_t n_add_fail;
} ProviderPrivate;

typedef struct {
    ASS_Face *face;
} FontDataFT;

static bool check_postscript_ft(void *data)
{
    FontDataFT *fd = data;
    return ass_face_is_postscript(fd->face);
}

static bool check_glyph_ft(void *data, uint32_t codepoint)
{
    FontDataFT *fd = data;
    uint32_t index;

    if (!codepoint)
        return true;

    index = ass_face_index_magic(fd->face, codepoint);
    index = ass_face_get_char_index(fd->face, index);
    return !!index;
}

static void destroy_font_ft(void *data)
{
    FontDataFT *fd = data;
    ass_face_done(fd->face);
    free(fd);
}

static int find_substitution(ProviderPrivate *oh, const char *from)
{
    int i;

    if (!oh || !from)
        return -1;

    for (i = 0; i < oh->n_substitutions; i++) {
        if (ass_strcasecmp(oh->substitutions[i].from, from) == 0)
            return i;
    }
    return -1;
}

/*
 * Add or update a from→to alias.
 * Returns 1 if the table changed, 0 if skipped, -1 on OOM.
 * If replace is false and from already exists, keep the existing mapping
 * (used when seeding static ASS aliases after system config).
 */
static int add_alias_mapping(ProviderPrivate *oh, const char *from,
                             const char *to, bool replace)
{
    ASS_FontMapping *new_maps;
    char *from_copy;
    char *to_copy;
    int idx;

    if (!oh || !from || !*from || !to || !*to)
        return 0;
    if (ass_strcasecmp(from, to) == 0)
        return 0;

    idx = find_substitution(oh, from);
    if (idx >= 0) {
        if (!replace)
            return 0;
        if (ass_strcasecmp(oh->substitutions[idx].to, to) == 0)
            return 0;
        to_copy = strdup(to);
        if (!to_copy)
            return -1;
        free((void *) oh->substitutions[idx].to);
        oh->substitutions[idx].to = to_copy;
        return 1;
    }

    from_copy = strdup(from);
    to_copy = strdup(to);
    if (!from_copy || !to_copy) {
        free(from_copy);
        free(to_copy);
        return -1;
    }

    new_maps = realloc(oh->substitutions,
                       (size_t) (oh->n_substitutions + 1) * sizeof(*new_maps));
    if (!new_maps) {
        free(from_copy);
        free(to_copy);
        return -1;
    }

    oh->substitutions = new_maps;
    oh->substitutions[oh->n_substitutions].from = from_copy;
    oh->substitutions[oh->n_substitutions].to = to_copy;
    oh->n_substitutions++;
    return 1;
}

static void seed_static_substitutions(ProviderPrivate *oh)
{
    int n = sizeof(font_substitutions) / sizeof(font_substitutions[0]);
    int i;

    for (i = 0; i < n; i++) {
        /* System FontConfigInfo wins on name clashes. */
        add_alias_mapping(oh, font_substitutions[i].from,
                          font_substitutions[i].to, false);
    }
}

static void load_system_font_config(ProviderPrivate *oh)
{
    OH_Drawing_FontConfigInfo *config = NULL;
    OH_Drawing_FontConfigInfoErrorCode err = ERROR_FONT_CONFIG_INFO_UNKNOWN;
    size_t n_alias = 0;
    size_t n_fb_alias = 0;
    size_t i;
    size_t j;

    if (!oh)
        return;

    config = OH_Drawing_GetSystemFontConfigInfo(&err);
    if (!config || err != SUCCESS_FONT_CONFIG_INFO) {
        if (oh->library) {
            ass_msg(oh->library, MSGL_V,
                    "ohosfonts: GetSystemFontConfigInfo failed (err=%d)",
                    (int) err);
        }
        if (config)
            OH_Drawing_DestroySystemFontConfigInfo(config);
        return;
    }

    if (config->fontGenericInfoSet) {
        for (i = 0; i < config->fontGenericInfoSize; i++) {
            const OH_Drawing_FontGenericInfo *generic =
                &config->fontGenericInfoSet[i];
            const char *family = generic->familyName;

            if (!family || !*family || !generic->aliasInfoSet)
                continue;

            for (j = 0; j < generic->aliasInfoSize; j++) {
                const OH_Drawing_FontAliasInfo *alias =
                    &generic->aliasInfoSet[j];
                /* weight>0 restricts to one face; ASS aliases are name-only. */
                if (add_alias_mapping(oh, alias->familyName, family, true) > 0)
                    n_alias++;
            }
        }
    }

    if (config->fallbackGroupSet) {
        for (i = 0; i < config->fallbackGroupSize; i++) {
            const OH_Drawing_FontFallbackGroup *group =
                &config->fallbackGroupSet[i];
            const char *target;

            /* Null/empty groupName is the default fallback chain, not an alias. */
            if (!group->groupName || !*group->groupName)
                continue;
            if (!group->fallbackInfoSet || !group->fallbackInfoSize)
                continue;

            target = group->fallbackInfoSet[0].familyName;
            if (add_alias_mapping(oh, group->groupName, target, true) > 0)
                n_fb_alias++;
        }
    }

    if (oh->library) {
        ass_msg(oh->library, MSGL_INFO,
                "ohosfonts: FontConfigInfo: %zu generics, %zu fallback groups, "
                "%zu alias + %zu named-fallback maps",
                config->fontGenericInfoSize, config->fallbackGroupSize,
                n_alias, n_fb_alias);
    }

    OH_Drawing_DestroySystemFontConfigInfo(config);
}

static void get_substitutions(void *priv, const char *name,
                              ASS_FontProviderMetaData *meta)
{
    ProviderPrivate *oh = priv;

    if (!oh)
        return;

    ass_map_font(oh->substitutions, oh->n_substitutions, name, meta);
    if (meta->n_fullname && meta->fullnames && meta->fullnames[0] &&
        oh->library) {
        ass_msg(oh->library, MSGL_V, "ohosfonts: substitute '%s' -> '%s'",
                name ? name : "(null)", meta->fullnames[0]);
    }
}

/*
 * Static Unicode → family map used when FontMgr reverse lookup fails.
 * Family names follow OpenType / Drawing registration for fonts in
 * /system/fonts (see ohfonts.txt). Prefer HarmonyOS where present.
 */
typedef struct {
    uint32_t first;
    uint32_t last;
    const char *family;
} ScriptFallbackRange;

static const ScriptFallbackRange script_fallback_ranges[] = {
    /* Armenian */
    { 0x0530, 0x058F, "Noto Sans Armenian" },
    /* Hebrew */
    { 0x0590, 0x05FF, "Noto Sans Hebrew" },
    /* Arabic (+ supplements used with Naskh) */
    { 0x0600, 0x06FF, "HarmonyOS Sans Naskh Arabic" },
    { 0x0750, 0x077F, "HarmonyOS Sans Naskh Arabic" },
    { 0x08A0, 0x08FF, "HarmonyOS Sans Naskh Arabic" },
    /* Syriac */
    { 0x0700, 0x074F, "Noto Sans Syriac Eastern" },
    /* Thaana */
    { 0x0780, 0x07BF, "Noto Sans Thaana" },
    /* NKo */
    { 0x07C0, 0x07FF, "Noto Sans NKo" },
    /* Devanagari */
    { 0x0900, 0x097F, "Noto Sans Devanagari" },
    { 0xA8E0, 0xA8FF, "Noto Sans Devanagari" },
    /* Bengali */
    { 0x0980, 0x09FF, "Noto Sans Bengali" },
    /* Gurmukhi */
    { 0x0A00, 0x0A7F, "Noto Sans Gurmukhi" },
    /* Gujarati */
    { 0x0A80, 0x0AFF, "Noto Sans Gujarati" },
    /* Oriya */
    { 0x0B00, 0x0B7F, "Noto Sans Oriya" },
    /* Tamil */
    { 0x0B80, 0x0BFF, "Noto Sans Tamil" },
    /* Telugu */
    { 0x0C00, 0x0C7F, "Noto Sans Telugu" },
    /* Kannada */
    { 0x0C80, 0x0CFF, "Noto Sans Kannada" },
    /* Malayalam */
    { 0x0D00, 0x0D7F, "Noto Sans Malayalam" },
    /* Sinhala */
    { 0x0D80, 0x0DFF, "Noto Sans Sinhala" },
    /* Thai */
    { 0x0E00, 0x0E7F, "Noto Sans Thai" },
    /* Lao */
    { 0x0E80, 0x0EFF, "Noto Sans Lao" },
    /* Tibetan */
    { 0x0F00, 0x0FFF, "Noto Serif Tibetan" },
    /* Myanmar */
    { 0x1000, 0x109F, "Noto Sans Myanmar" },
    { 0xA9E0, 0xA9FF, "Noto Sans Myanmar" },
    { 0xAA60, 0xAA7F, "Noto Sans Myanmar" },
    /* Georgian */
    { 0x10A0, 0x10FF, "Noto Sans Georgian" },
    { 0x1C90, 0x1CBF, "Noto Sans Georgian" },
    { 0x2D00, 0x2D2F, "Noto Sans Georgian" },
    /* Hangul Jamo */
    { 0x1100, 0x11FF, "Noto Sans CJK KR" },
    { 0xA960, 0xA97F, "Noto Sans CJK KR" },
    { 0xD7B0, 0xD7FF, "Noto Sans CJK KR" },
    /* Ethiopic */
    { 0x1200, 0x137F, "Noto Sans Ethiopic" },
    { 0x1380, 0x139F, "Noto Sans Ethiopic" },
    { 0x2D80, 0x2DDF, "Noto Sans Ethiopic" },
    { 0xAB00, 0xAB2F, "Noto Sans Ethiopic" },
    /* Cherokee */
    { 0x13A0, 0x13FF, "Noto Sans Cherokee" },
    { 0xAB70, 0xABBF, "Noto Sans Cherokee" },
    /* Canadian Aboriginal */
    { 0x1400, 0x167F, "Noto Sans Canadian Aboriginal" },
    /* Runic (no Ogham on typical OHOS images) */
    { 0x16A0, 0x16FF, "Noto Sans Runic" },
    /* Tagalog / Hanunoo / Buhid / Tagbanwa */
    { 0x1700, 0x171F, "Noto Sans Tagalog" },
    { 0x1720, 0x173F, "Noto Sans Hanunoo" },
    { 0x1740, 0x175F, "Noto Sans Buhid" },
    { 0x1760, 0x177F, "Noto Sans Tagbanwa" },
    /* Khmer */
    { 0x1780, 0x17FF, "Noto Sans Khmer" },
    { 0x19E0, 0x19FF, "Noto Sans Khmer" },
    /* Mongolian */
    { 0x1800, 0x18AF, "Noto Sans Mongolian" },
    /* Limbu / Tai Le / New Tai Lue */
    { 0x1900, 0x194F, "Noto Sans Limbu" },
    { 0x1950, 0x197F, "Noto Sans Tai Le" },
    { 0x1980, 0x19DF, "Noto Sans New Tai Lue" },
    /* Buginese / Tai Tham / Balinese / Sundanese / Batak / Lepcha / Ol Chiki */
    { 0x1A00, 0x1A1F, "Noto Sans Buginese" },
    { 0x1A20, 0x1AAF, "Noto Sans Tai Tham" },
    { 0x1B00, 0x1B7F, "Noto Sans Balinese" },
    { 0x1B80, 0x1BBF, "Noto Sans Sundanese" },
    { 0x1BC0, 0x1BFF, "Noto Sans Batak" },
    { 0x1C00, 0x1C4F, "Noto Sans Lepcha" },
    { 0x1C50, 0x1C7F, "Noto Sans Ol Chiki" },
    /* Vedic Extensions → Devanagari stack */
    { 0x1CD0, 0x1CFF, "Noto Sans Devanagari" },
    /* Arrows / Misc Symbols */
    { 0x2190, 0x21FF, "Noto Sans Symbols" },
    { 0x2300, 0x23FF, "Noto Sans Symbols" },
    { 0x2400, 0x243F, "Noto Sans Symbols" },
    { 0x2440, 0x245F, "Noto Sans Symbols" },
    { 0x25A0, 0x25FF, "Noto Sans Symbols" },
    { 0x2600, 0x26FF, "Noto Sans Symbols 2" },
    { 0x2700, 0x27BF, "Noto Sans Symbols 2" },
    /* Braille */
    { 0x2800, 0x28FF, "Noto Sans Symbols" },
    /* CJK Radicals / Kangxi / Ideographic Description */
    { 0x2E80, 0x2EFF, OHOS_CJK_FAMILY },
    { 0x2F00, 0x2FDF, OHOS_CJK_FAMILY },
    { 0x2FF0, 0x2FFF, OHOS_CJK_FAMILY },
    /* Hiragana / Katakana */
    { 0x3040, 0x309F, "Noto Sans CJK JP" },
    { 0x30A0, 0x30FF, "Noto Sans CJK JP" },
    { 0x31F0, 0x31FF, "Noto Sans CJK JP" },
    /* Bopomofo */
    { 0x3100, 0x312F, OHOS_CJK_FAMILY },
    { 0x31A0, 0x31BF, OHOS_CJK_FAMILY },
    /* Hangul Compatibility Jamo */
    { 0x3130, 0x318F, "Noto Sans CJK KR" },
    /* Kanbun / CJK Strokes / Enclosed CJK */
    { 0x3190, 0x319F, OHOS_CJK_FAMILY },
    { 0x31C0, 0x31EF, OHOS_CJK_FAMILY },
    { 0x3200, 0x32FF, OHOS_CJK_FAMILY },
    /* CJK Compatibility / Unified Ideographs Extension A */
    { 0x3300, 0x33FF, OHOS_CJK_FAMILY },
    { 0x3400, 0x4DBF, OHOS_CJK_FAMILY },
    /* CJK Unified Ideographs */
    { 0x4E00, 0x9FFF, OHOS_CJK_FAMILY },
    /* Yi */
    { 0xA000, 0xA48F, "Noto Sans Yi" },
    { 0xA490, 0xA4CF, "Noto Sans Yi" },
    /* Vai */
    { 0xA500, 0xA63F, "Noto Sans Vai" },
    /* Hangul Syllables */
    { 0xAC00, 0xD7AF, "Noto Sans CJK KR" },
    /* CJK Compatibility Ideographs */
    { 0xF900, 0xFAFF, OHOS_CJK_FAMILY },
    /* Arabic Presentation Forms */
    { 0xFB50, 0xFDFF, "HarmonyOS Sans Naskh Arabic" },
    { 0xFE70, 0xFEFF, "HarmonyOS Sans Naskh Arabic" },
    /* Halfwidth Katakana */
    { 0xFF65, 0xFF9F, "Noto Sans CJK JP" },
    /* Musical / Mathematical Alphanumeric */
    { 0x1D000, 0x1D1FF, "Noto Sans Symbols 2" },
    { 0x1D400, 0x1D7FF, "Noto Sans Math" },
    /* Emoticons / Misc Symbols and Pictographs / Supplemental Symbols */
    { 0x1F000, 0x1F02F, "Noto Sans Symbols 2" },
    { 0x1F0A0, 0x1F0FF, "Noto Sans Symbols 2" },
    { 0x1F100, 0x1F1FF, "HMOS Color Emoji" },
    { 0x1F200, 0x1F2FF, OHOS_CJK_FAMILY },
    { 0x1F300, 0x1F5FF, "HMOS Color Emoji" },
    { 0x1F600, 0x1F64F, "HMOS Color Emoji" },
    { 0x1F680, 0x1F6FF, "HMOS Color Emoji" },
    { 0x1F700, 0x1F77F, "Noto Sans Symbols 2" },
    { 0x1F780, 0x1F7FF, "Noto Sans Symbols 2" },
    { 0x1F800, 0x1F8FF, "Noto Sans Symbols 2" },
    { 0x1F900, 0x1F9FF, "HMOS Color Emoji" },
    { 0x1FA00, 0x1FAFF, "HMOS Color Emoji" },
    /* CJK Extension B–F (SIP) */
    { 0x20000, 0x2A6DF, OHOS_CJK_FAMILY },
    { 0x2A700, 0x2B73F, OHOS_CJK_FAMILY },
    { 0x2B740, 0x2B81F, OHOS_CJK_FAMILY },
    { 0x2B820, 0x2CEAF, OHOS_CJK_FAMILY },
    /* CJK Compatibility Ideographs Supplement */
    { 0x2F800, 0x2FA1F, OHOS_CJK_FAMILY },
};

static const char *fallback_family_for_codepoint(uint32_t codepoint)
{
    size_t i;
    size_t n = sizeof(script_fallback_ranges) / sizeof(script_fallback_ranges[0]);

    for (i = 0; i < n; i++) {
        if (codepoint >= script_fallback_ranges[i].first &&
            codepoint <= script_fallback_ranges[i].last)
            return script_fallback_ranges[i].family;
    }
    return OHOS_DEFAULT_FAMILY;
}

static char *fallback_family_static(uint32_t codepoint)
{
    return strdup(fallback_family_for_codepoint(codepoint));
}

static OH_Drawing_FontStyleStruct default_font_style(void)
{
    OH_Drawing_FontStyleStruct style = {
        .weight = FONT_WEIGHT_400,
        .width = FONT_WIDTH_NORMAL,
        .slant = FONT_STYLE_NORMAL,
    };
    return style;
}

/*
 * NDK exposes MatchFamilyStyleCharacter but not TypefaceGetFamilyName.
 * Resolve the matched typeface back to a family via FontMgr enumeration and
 * typeface pointer identity (Skia caches typefaces). Fall back to a static map.
 * *used_static is set when the static map is used.
 */
static char *family_name_for_typeface(OH_Drawing_FontMgr *mgr,
                                      OH_Drawing_Typeface *matched,
                                      uint32_t codepoint, bool *used_static)
{
    OH_Drawing_FontStyleStruct style = default_font_style();
    char *result = NULL;
    int count;
    int i;

    if (used_static)
        *used_static = false;

    if (!mgr || !matched) {
        if (used_static)
            *used_static = true;
        return fallback_family_static(codepoint);
    }

    count = OH_Drawing_FontMgrGetFamilyCount(mgr);
    for (i = 0; i < count; i++) {
        char *name = OH_Drawing_FontMgrGetFamilyName(mgr, i);
        OH_Drawing_Typeface *from_family = NULL;
        OH_Drawing_Typeface *for_char = NULL;

        if (!name)
            continue;

        from_family = OH_Drawing_FontMgrMatchFamilyStyle(mgr, name, style);
        for_char = OH_Drawing_FontMgrMatchFamilyStyleCharacter(
                mgr, name, style, NULL, 0, (int32_t) codepoint);

        /*
         * Family contains the glyph when matching by style alone yields the
         * same typeface as matching by character with this family preferred.
         * Prefer the family that also matches the globally chosen typeface.
         */
        if (from_family && for_char && from_family == for_char &&
            for_char == matched) {
            result = strdup(name);
        }

        if (from_family && from_family != matched)
            OH_Drawing_TypefaceDestroy(from_family);
        if (for_char && for_char != matched && for_char != from_family)
            OH_Drawing_TypefaceDestroy(for_char);
        OH_Drawing_FontMgrDestroyFamilyName(name);

        if (result)
            break;
    }

    if (!result) {
        if (used_static)
            *used_static = true;
        result = fallback_family_static(codepoint);
    }
    return result;
}

static char *get_fallback(void *priv, ASS_Library *lib,
                          const char *family, uint32_t codepoint)
{
    ProviderPrivate *oh = priv;
    OH_Drawing_FontStyleStruct style;
    OH_Drawing_Typeface *matched = NULL;
    char *result;
    const char *search_family = family;
    bool used_static = false;
    const char *via;

    if (!codepoint) {
        ass_msg(lib, MSGL_V,
                "ohosfonts: fallback U+%X (%s) -> %s (default family)",
                codepoint, family && family[0] ? family : "(none)",
                OHOS_DEFAULT_FAMILY);
        return strdup(OHOS_DEFAULT_FAMILY);
    }

    if (!oh || !oh->font_mgr) {
        result = fallback_family_static(codepoint);
        ass_msg(lib, MSGL_V,
                "ohosfonts: fallback U+%X (%s) -> %s (static, no FontMgr)",
                codepoint, family && family[0] ? family : "(none)",
                result ? result : "(null)");
        return result;
    }

    if (!search_family || !search_family[0])
        search_family = OHOS_DEFAULT_FAMILY;

    style = default_font_style();
    matched = OH_Drawing_FontMgrMatchFamilyStyleCharacter(
            oh->font_mgr, search_family, style, NULL, 0, (int32_t) codepoint);
    if (!matched) {
        result = fallback_family_static(codepoint);
        ass_msg(lib, MSGL_V,
                "ohosfonts: fallback U+%X (%s) -> %s "
                "(static, MatchFamilyStyleCharacter miss)",
                codepoint, search_family, result ? result : "(null)");
        return result;
    }

    result = family_name_for_typeface(oh->font_mgr, matched, codepoint,
                                      &used_static);
    OH_Drawing_TypefaceDestroy(matched);

    via = used_static ? "FontMgr+static" : "FontMgr";
    ass_msg(lib, MSGL_V, "ohosfonts: fallback U+%X (%s) -> %s (%s)",
            codepoint, search_family, result ? result : "(null)", via);
    return result;
}

static void destroy_provider(void *priv)
{
    ProviderPrivate *oh = priv;
    int i;

    if (!oh)
        return;
    if (oh->font_mgr)
        OH_Drawing_FontMgrDestroy(oh->font_mgr);
    for (i = 0; i < oh->n_substitutions; i++) {
        free((void *) oh->substitutions[i].from);
        free((void *) oh->substitutions[i].to);
    }
    free(oh->substitutions);
    free(oh);
}

static bool get_extra_font_info(FT_Face face, ASS_FontProviderMetaData *info)
{
    int i;
    int num_fullname = 0;
    int num_names = FT_Get_Sfnt_Name_Count(face);
    char *fullnames[MAX_FULLNAME];
    const char *postscript_name;

    if (!(face->face_flags & FT_FACE_FLAG_SCALABLE))
        return false;

    for (i = 0; i < num_names && num_fullname < MAX_FULLNAME; i++) {
        FT_SfntName name;

        if (FT_Get_Sfnt_Name(face, i, &name))
            continue;

        if (name.platform_id == TT_PLATFORM_MICROSOFT &&
            name.name_id == TT_NAME_ID_FULL_NAME) {
            char buf[1024];
            ass_utf16be_to_utf8(buf, sizeof(buf), (uint8_t *) name.string,
                                name.string_len);
            fullnames[num_fullname] = strdup(buf);
            if (!fullnames[num_fullname])
                goto error;
            num_fullname++;
        }
    }

    postscript_name = FT_Get_Postscript_Name(face);
    if (postscript_name) {
        info->postscript_name = strdup(postscript_name);
        if (!info->postscript_name)
            goto error;
    }

    if (num_fullname) {
        info->fullnames = calloc(num_fullname, sizeof(char *));
        if (!info->fullnames)
            goto error;
        memcpy(info->fullnames, fullnames, sizeof(char *) * num_fullname);
        info->n_fullname = num_fullname;
    }

    return true;

error:
    for (i = 0; i < num_fullname; i++)
        free(fullnames[i]);
    free(info->postscript_name);
    info->postscript_name = NULL;
    free(info->fullnames);
    info->fullnames = NULL;
    info->n_fullname = 0;
    return false;
}

static void free_extra_font_info(ASS_FontProviderMetaData *meta)
{
    int i;

    free(meta->postscript_name);
    meta->postscript_name = NULL;
    for (i = 0; i < meta->n_fullname; i++)
        free(meta->fullnames[i]);
    free(meta->fullnames);
    meta->fullnames = NULL;
    meta->n_fullname = 0;
}

static void add_face(ASS_Library *lib, ASS_FontProvider *provider,
                     ProviderPrivate *oh, FT_Library ftlibrary,
                     const char *path, int index,
                     const char *family_hint, int weight_hint, int italic_hint)
{
    FT_Face face = NULL;
    FontDataFT *ft = NULL;
    ASS_Face *aface = NULL;
    ASS_FontProviderMetaData meta = {0};

    if (FT_New_Face(ftlibrary, path, index, &face)) {
        ass_msg(lib, MSGL_WARN, "ohosfonts: cannot open '%s' index %d",
                path, index);
        if (oh)
            oh->n_open_fail++;
        return;
    }

    if (!(face->face_flags & FT_FACE_FLAG_SCALABLE)) {
        ass_msg(lib, MSGL_V, "ohosfonts: skip non-scalable '%s' #%d",
                path, index);
        if (oh)
            oh->n_skip_non_scalable++;
        FT_Done_Face(face);
        return;
    }

    meta.n_family = 1;
    meta.families = calloc(1, sizeof(char *));
    if (!meta.families) {
        FT_Done_Face(face);
        return;
    }

    if (family_hint && family_hint[0])
        meta.families[0] = strdup(family_hint);
    else if (face->family_name)
        meta.families[0] = strdup(face->family_name);
    else
        meta.families[0] = strdup("Unknown");

    if (!meta.families[0]) {
        free(meta.families);
        FT_Done_Face(face);
        return;
    }

    /* Used by get_fallback results (match_extended_family). */
    meta.extended_family = meta.families[0];

    if (!get_extra_font_info(face, &meta)) {
        ass_msg(lib, MSGL_V,
                "ohosfonts: skip (no scalable name tables) '%s' #%d",
                path, index);
        if (oh)
            oh->n_open_fail++;
        free(meta.families[0]);
        free(meta.families);
        FT_Done_Face(face);
        return;
    }

    if (weight_hint > 0)
        meta.weight = weight_hint;
    else
        meta.weight = 400;

    meta.style_flags = 0;
    if (italic_hint || (face->style_flags & FT_STYLE_FLAG_ITALIC))
        meta.style_flags |= ASS_STYLE_FLAG_ITALIC;
    if (face->style_flags & FT_STYLE_FLAG_BOLD)
        meta.style_flags |= ASS_STYLE_FLAG_BOLD;

    FT_Done_Face(face);
    face = NULL;

    aface = ass_face_ft_open(lib, ftlibrary, path, NULL, index);
    if (!aface) {
        ass_msg(lib, MSGL_WARN, "ohosfonts: ASS_Face open failed for '%s' #%d",
                path, index);
        if (oh)
            oh->n_open_fail++;
        free_extra_font_info(&meta);
        free(meta.families[0]);
        free(meta.families);
        return;
    }

    ft = calloc(1, sizeof(*ft));
    if (!ft) {
        free_extra_font_info(&meta);
        free(meta.families[0]);
        free(meta.families);
        ass_face_done(aface);
        return;
    }
    ft->face = aface;

    if (!ass_font_provider_add_font(provider, &meta, path, index, ft)) {
        ass_msg(lib, MSGL_WARN, "ohosfonts: failed to add '%s' #%d", path, index);
        if (oh)
            oh->n_add_fail++;
        destroy_font_ft(ft);
    } else {
        if (oh)
            oh->n_faces_added++;
        ass_msg(lib, MSGL_DBG2,
                "ohosfonts: add '%s' #%d family='%s' weight=%d%s%s",
                path, index, meta.families[0], meta.weight,
                (meta.style_flags & ASS_STYLE_FLAG_BOLD) ? " bold" : "",
                (meta.style_flags & ASS_STYLE_FLAG_ITALIC) ? " italic" : "");
    }

    free_extra_font_info(&meta);
    free(meta.families[0]);
    free(meta.families);
}

static void add_path_faces(ASS_Library *lib, ASS_FontProvider *provider,
                           ProviderPrivate *oh, FT_Library ftlibrary,
                           const char *path, const char *family_hint,
                           int weight_hint, int italic_hint)
{
    FT_Face probe = NULL;
    FT_Long num_faces = 1;
    FT_Long i;

    if (!path || !path[0])
        return;

    if (FT_New_Face(ftlibrary, path, 0, &probe)) {
        ass_msg(lib, MSGL_WARN, "ohosfonts: cannot open '%s'", path);
        if (oh)
            oh->n_open_fail++;
        return;
    }
    num_faces = probe->num_faces > 0 ? probe->num_faces : 1;
    FT_Done_Face(probe);

    for (i = 0; i < num_faces; i++)
        add_face(lib, provider, oh, ftlibrary, path, (int) i,
                 i == 0 ? family_hint : NULL, weight_hint, italic_hint);
}

static bool path_seen(char **paths, size_t n, const char *path)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (strcmp(paths[i], path) == 0)
            return true;
    }
    return false;
}

/* API 18+: MatchFontDescriptors */
static size_t scan_via_match_descriptors(ASS_Library *lib,
                                         ASS_FontProvider *provider,
                                         ProviderPrivate *oh,
                                         FT_Library ftlibrary)
{
    size_t n_paths = 0;

    if (__builtin_available(ohos 18.0.0, *)) {
        OH_Drawing_FontDescriptor *query = NULL;
        OH_Drawing_FontDescriptor *descs = NULL;
        size_t num = 0;
        size_t i;
        char *paths[MAX_PATHS];

        query = OH_Drawing_CreateFontDescriptor();
        if (!query)
            return 0;

        descs = OH_Drawing_MatchFontDescriptors(query, &num);
        OH_Drawing_DestroyFontDescriptor(query);
        if (!descs || num == 0)
            return 0;

        for (i = 0; i < num; i++) {
            const char *path = descs[i].path;
            char *copy;
            if (!path || !path[0])
                continue;
            if (path_seen(paths, n_paths, path))
                continue;
            if (n_paths >= MAX_PATHS)
                break;
            copy = strdup(path);
            if (!copy)
                continue;
            paths[n_paths++] = copy;
            add_path_faces(lib, provider, oh, ftlibrary, path,
                           descs[i].fontFamily, descs[i].weight,
                           descs[i].italic);
        }

        OH_Drawing_DestroyFontDescriptors(descs, num);

        for (i = 0; i < n_paths; i++)
            free(paths[i]);

        if (n_paths)
            ass_msg(lib, MSGL_INFO,
                    "ohosfonts: registered fonts from %zu paths (API 18+ match)",
                    n_paths);
    }

    return n_paths;
}

/* API 14+: system font full names + descriptor */
static size_t scan_via_full_names(ASS_Library *lib, ASS_FontProvider *provider,
                                  ProviderPrivate *oh, FT_Library ftlibrary)
{
    size_t n_paths = 0;

    if (__builtin_available(ohos 14.0.0, *)) {
        OH_Drawing_Array *names = NULL;
        size_t count;
        size_t i;
        char *paths[MAX_PATHS];

        names = OH_Drawing_GetSystemFontFullNamesByType(ALL);
        if (!names)
            return 0;

        count = OH_Drawing_GetDrawingArraySize(names);
        for (i = 0; i < count; i++) {
            const OH_Drawing_String *full = NULL;
            OH_Drawing_FontDescriptor *desc = NULL;
            const char *path;
            char *copy;

            full = OH_Drawing_GetSystemFontFullNameByIndex(names, i);
            if (!full)
                continue;

            desc = OH_Drawing_GetFontDescriptorByFullName(full, ALL);
            if (!desc)
                continue;

            path = desc->path;
            if (path && path[0] && !path_seen(paths, n_paths, path) &&
                n_paths < MAX_PATHS) {
                copy = strdup(path);
                if (copy) {
                    paths[n_paths++] = copy;
                    add_path_faces(lib, provider, oh, ftlibrary, path,
                                   desc->fontFamily, desc->weight,
                                   desc->italic);
                }
            }

            OH_Drawing_DestroyFontDescriptor(desc);
        }

        OH_Drawing_DestroySystemFontFullNames(names);

        for (i = 0; i < n_paths; i++)
            free(paths[i]);

        if (n_paths)
            ass_msg(lib, MSGL_INFO,
                    "ohosfonts: registered fonts from %zu paths (API 14+ full-name)",
                    n_paths);
    }

    return n_paths;
}

/* API 12 baseline: FontParser system font list (always available at min SDK). */
static size_t scan_via_font_parser(ASS_Library *lib, ASS_FontProvider *provider,
                                   ProviderPrivate *oh, FT_Library ftlibrary)
{
    size_t n_paths = 0;
    OH_Drawing_FontParser *parser = NULL;
    char **names = NULL;
    size_t num = 0;
    size_t i;
    char *paths[MAX_PATHS];

    parser = OH_Drawing_CreateFontParser();
    if (!parser)
        return 0;

    names = OH_Drawing_FontParserGetSystemFontList(parser, &num);
    if (!names || num == 0) {
        OH_Drawing_DestroyFontParser(parser);
        return 0;
    }

    for (i = 0; i < num; i++) {
        OH_Drawing_FontDescriptor *desc = NULL;
        const char *path;
        char *copy;

        if (!names[i])
            continue;

        desc = OH_Drawing_FontParserGetFontByName(parser, names[i]);
        if (!desc)
            continue;

        path = desc->path;
        if (path && path[0] && !path_seen(paths, n_paths, path) &&
            n_paths < MAX_PATHS) {
            copy = strdup(path);
            if (copy) {
                paths[n_paths++] = copy;
                add_path_faces(lib, provider, oh, ftlibrary, path,
                               desc->fontFamily, desc->weight,
                               desc->italic);
            }
        }

        OH_Drawing_DestroyFontDescriptor(desc);
    }

    OH_Drawing_DestroySystemFontList(names, num);
    OH_Drawing_DestroyFontParser(parser);

    for (i = 0; i < n_paths; i++)
        free(paths[i]);

    if (n_paths)
        ass_msg(lib, MSGL_INFO,
                "ohosfonts: registered fonts from %zu paths (API 12 FontParser)",
                n_paths);

    return n_paths;
}

static void scan_fonts(ASS_Library *lib, ASS_FontProvider *provider,
                       ProviderPrivate *oh, FT_Library ftlibrary)
{
    size_t n_paths = 0;

    /* Prefer newer APIs when the running OS supports them. */
    n_paths = scan_via_match_descriptors(lib, provider, oh, ftlibrary);
    if (!n_paths)
        n_paths = scan_via_full_names(lib, provider, oh, ftlibrary);
    if (!n_paths)
        n_paths = scan_via_font_parser(lib, provider, oh, ftlibrary);

    if (!n_paths) {
        ass_msg(lib, MSGL_WARN,
                "ohosfonts: no usable font enumeration API "
                "(need OHOS API >= 12.0.0)");
        return;
    }

    ass_msg(lib, MSGL_INFO,
            "ohosfonts: scan summary: %zu paths, %zu faces added, "
            "%zu non-scalable skipped, %zu open/meta fails, %zu add fails",
            n_paths,
            oh ? oh->n_faces_added : 0,
            oh ? oh->n_skip_non_scalable : 0,
            oh ? oh->n_open_fail : 0,
            oh ? oh->n_add_fail : 0);
}

static ASS_FontProviderFuncs ohosfonts_callbacks = {
    .check_postscript  = check_postscript_ft,
    .check_glyph       = check_glyph_ft,
    .destroy_font      = destroy_font_ft,
    .get_substitutions = get_substitutions,
    .get_fallback      = get_fallback,
    .destroy_provider  = destroy_provider,
};

ASS_FontProvider *
ass_ohosfonts_add_provider(ASS_Library *lib, ASS_FontSelector *selector,
                           const char *config, void *ftlib)
{
    ASS_FontProvider *provider;
    ProviderPrivate *oh;

    (void) config;

    oh = calloc(1, sizeof(*oh));
    if (!oh)
        return NULL;

    oh->library = lib;
    oh->font_mgr = OH_Drawing_FontMgrCreate();
    if (!oh->font_mgr) {
        ass_msg(lib, MSGL_WARN,
                "ohosfonts: FontMgrCreate failed, using static glyph fallback");
    } else {
        ass_msg(lib, MSGL_V, "ohosfonts: FontMgr ready (%d families)",
                OH_Drawing_FontMgrGetFamilyCount(oh->font_mgr));
    }

    /* System aliases first; static ASS/CSS maps fill gaps only. */
    load_system_font_config(oh);
    seed_static_substitutions(oh);
    ass_msg(lib, MSGL_V, "ohosfonts: %d substitution mappings ready",
            oh->n_substitutions);

    provider = ass_font_provider_new(selector, &ohosfonts_callbacks, oh);
    if (!provider) {
        destroy_provider(oh);
        return NULL;
    }

    scan_fonts(lib, provider, oh, ftlib);
    return provider;
}

#endif /* CONFIG_OHOS */
