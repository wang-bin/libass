/*
 * Copyright (C) 2026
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

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <ft2build.h>
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_IDS_H
#include FT_TYPE1_TABLES_H

#include <native_drawing/drawing_text_typography.h>

#include "ass_ohfonts.h"
#include "ass_fontselect.h"
#include "ass_utils.h"

#define MAX_FULLNAME 100

typedef struct oh_private {
    int n_substitutions;
    ASS_FontMapping *substitutions;
} ProviderPrivate;

typedef struct font_data_ft {
    FT_Face face;
} FontDataFT;

static bool check_postscript_ft(void *data)
{
    FontDataFT *fd = (FontDataFT *)data;
    PS_FontInfoRec postscript_info;
    return !FT_Get_PS_Font_Info(fd->face, &postscript_info);
}

static bool check_glyph_ft(void *data, uint32_t codepoint)
{
    FontDataFT *fd = (FontDataFT *)data;

    if (!codepoint)
        return true;

    return !!FT_Get_Char_Index(fd->face, codepoint);
}

static void destroy_font_ft(void *data)
{
    FontDataFT *fd = (FontDataFT *)data;

    FT_Done_Face(fd->face);
    free(fd);
}

static void get_substitutions(void *priv, const char *name,
                              ASS_FontProviderMetaData *meta)
{
    ProviderPrivate *oh = (ProviderPrivate *)priv;
    ass_map_font(oh->substitutions, oh->n_substitutions, name, meta);
}

static void destroy_provider(void *priv)
{
    ProviderPrivate *oh = (ProviderPrivate *)priv;

    for (int n = 0; n < oh->n_substitutions; n++) {
        ASS_FontMapping *map = &oh->substitutions[n];
        free((void *)map->from);
        free((void *)map->to);
    }

    free(oh->substitutions);
    free(oh);
}

static bool get_extra_font_info(FT_Library lib, FT_Face face,
                                ASS_FontProviderMetaData *info)
{
    int num_fullname = 0;
    int num_names = FT_Get_Sfnt_Name_Count(face);
    char *fullnames[MAX_FULLNAME];

    if (!(face->face_flags & FT_FACE_FLAG_SCALABLE))
        return false;

    for (int i = 0; i < num_names; i++) {
        FT_SfntName name;

        if (FT_Get_Sfnt_Name(face, i, &name))
            continue;

        if (name.platform_id == TT_PLATFORM_MICROSOFT &&
            (name.name_id == TT_NAME_ID_FULL_NAME ||
             name.name_id == TT_NAME_ID_FONT_FAMILY)) {
            char buf[1024];
            ass_utf16be_to_utf8(buf, sizeof(buf), (uint8_t *) name.string,
                                name.string_len);

            if (name.name_id == TT_NAME_ID_FULL_NAME) {
                if (num_fullname == MAX_FULLNAME)
                    break;
                fullnames[num_fullname] = strdup(buf);
                if (fullnames[num_fullname] == NULL)
                    goto error;
                num_fullname++;
            }
        }
    }

    info->postscript_name = (char *) FT_Get_Postscript_Name(face);

    if (num_fullname) {
        info->fullnames = calloc(sizeof(char *), num_fullname);
        if (info->fullnames == NULL)
            goto error;
        memcpy(info->fullnames, &fullnames, sizeof(char *) * num_fullname);
        info->n_fullname = num_fullname;
    }

    return true;

error:
    for (int i = 0; i < num_fullname; i++)
        free(fullnames[i]);

    free(info->fullnames);
    return false;
}

static void free_extra_font_info(ASS_FontProviderMetaData *meta)
{
    for (int i = 0; i < meta->n_fullname; i++)
        free(meta->fullnames[i]);

    free(meta->fullnames);
}

static void add_font(ASS_FontProvider *provider, ASS_FontProviderMetaData *meta,
                     const char *path, FT_Library ftlibrary)
{
    int rc;
    FT_Face face;
    FontDataFT *ft;

    if (!meta->families || !meta->families[0] || !path || !*path)
        return;

    rc = FT_New_Face(ftlibrary, path, 0, &face);
    if (rc)
        return;

    ass_charmap_magic(NULL, face);

    if (!get_extra_font_info(ftlibrary, face, meta)) {
        FT_Done_Face(face);
        return;
    }

    ft = calloc(1, sizeof(FontDataFT));
    if (ft == NULL) {
        free_extra_font_info(meta);
        FT_Done_Face(face);
        return;
    }

    ft->face = face;

    if (!ass_font_provider_add_font(provider, meta, path, 0, ft)) {
        free_extra_font_info(meta);
        destroy_font_ft(ft);
        return;
    }

    free_extra_font_info(meta);
}

static char *dup_string(const char *value)
{
    if (!value)
        return NULL;
    return strdup(value);
}

static int weight_from_ohos(int weight)
{
    if (weight <= 0)
        return 400;
    if (weight < 100)
        return 100;
    if (weight > 900)
        return 900;
    return weight;
}

static FT_Long style_from_ohos(int italic)
{
    return italic ? FT_STYLE_FLAG_ITALIC : 0;
}

static bool add_alias_mapping(ProviderPrivate *oh, const char *from, const char *to)
{
    ASS_FontMapping *new_maps;
    char *from_copy;
    char *to_copy;

    if (!from || !*from || !to || !*to)
        return true;

    from_copy = strdup(from);
    to_copy = strdup(to);
    if (!from_copy || !to_copy) {
        free(from_copy);
        free(to_copy);
        return false;
    }

    new_maps = realloc(oh->substitutions,
                       (oh->n_substitutions + 1) * sizeof(*oh->substitutions));
    if (!new_maps) {
        free(from_copy);
        free(to_copy);
        return false;
    }

    oh->substitutions = new_maps;
    oh->substitutions[oh->n_substitutions].from = from_copy;
    oh->substitutions[oh->n_substitutions].to = to_copy;
    oh->n_substitutions++;
    return true;
}

static void add_generic_aliases(ProviderPrivate *oh,
                                const OH_Drawing_FontConfigInfo *config)
{
    if (!config || !config->fontGenericInfoSet)
        return;

    for (size_t i = 0; i < config->fontGenericInfoSize; i++) {
        const OH_Drawing_FontGenericInfo *generic = &config->fontGenericInfoSet[i];
        const char *family = generic->familyName;

        if (family && *family)
            add_alias_mapping(oh, family, family);

        for (size_t j = 0; j < generic->aliasInfoSize; j++) {
            const OH_Drawing_FontAliasInfo *alias = &generic->aliasInfoSet[j];
            add_alias_mapping(oh, alias->familyName, family);
        }
    }
}

static void add_fallback_aliases(ProviderPrivate *oh,
                                 const OH_Drawing_FontConfigInfo *config)
{
    if (!config || !config->fallbackGroupSet)
        return;

    for (size_t i = 0; i < config->fallbackGroupSize; i++) {
        const OH_Drawing_FontFallbackGroup *group = &config->fallbackGroupSet[i];
        const char *target = group->fallbackInfoSize && group->fallbackInfoSet ?
                             group->fallbackInfoSet[0].familyName : NULL;

        if (group->groupName && *group->groupName && target && *target)
            add_alias_mapping(oh, group->groupName, target);
    }
}

static void scan_fonts(ASS_FontProvider *provider, ProviderPrivate *oh,
                       FT_Library ftlib)
{
    OH_Drawing_FontParser *parser = NULL;
    OH_Drawing_FontConfigInfo *config = NULL;
    OH_Drawing_FontConfigInfoErrorCode error_code = ERROR_FONT_CONFIG_INFO_UNKNOWN;
    char **font_list = NULL;
    size_t font_count = 0;

    config = OH_Drawing_GetSystemFontConfigInfo(&error_code);
    parser = OH_Drawing_CreateFontParser();
    if (!parser)
        goto end;

    font_list = OH_Drawing_FontParserGetSystemFontList(parser, &font_count);
    if (!font_list)
        goto end;

    add_generic_aliases(oh, config);
    add_fallback_aliases(oh, config);

    for (size_t i = 0; i < font_count; i++) {
        OH_Drawing_FontDescriptor *descriptor;
        ASS_FontProviderMetaData meta = {0};
        char *families[1] = { NULL };
        const char *family_name;
        const char *path;

        if (!font_list[i] || !*font_list[i])
            continue;

        descriptor = OH_Drawing_FontParserGetFontByName(parser, font_list[i]);
        if (!descriptor)
            continue;

        family_name = descriptor->fontFamily && *descriptor->fontFamily ?
                      descriptor->fontFamily : descriptor->fullName;
        path = descriptor->path;

        if (!family_name || !*family_name || !path || !*path) {
            OH_Drawing_DestroyFontDescriptor(descriptor);
            continue;
        }

        families[0] = dup_string(family_name);
        if (!families[0]) {
            OH_Drawing_DestroyFontDescriptor(descriptor);
            continue;
        }

        meta.families = families;
        meta.n_family = 1;
        meta.weight = weight_from_ohos(descriptor->weight);
        meta.style_flags = style_from_ohos(descriptor->italic);
        meta.extended_family = descriptor->fontFamily;

        add_font(provider, &meta, path, ftlib);

        free(families[0]);
        OH_Drawing_DestroyFontDescriptor(descriptor);
    }

end:
    if (font_list)
        OH_Drawing_DestroySystemFontList(font_list, font_count);
    if (parser)
        OH_Drawing_DestroyFontParser(parser);
    if (config)
        OH_Drawing_DestroySystemFontConfigInfo(config);
}

static ASS_FontProviderFuncs ohfonts_callbacks = {
    .check_postscript   = check_postscript_ft,
    .check_glyph        = check_glyph_ft,
    .destroy_font       = destroy_font_ft,
    .get_substitutions  = get_substitutions,
    .destroy_provider   = destroy_provider,
};

ASS_FontProvider *
ass_ohfonts_add_provider(ASS_Library *lib, ASS_FontSelector *selector,
                         const char *config, FT_Library ftlib)
{
    ProviderPrivate *oh = NULL;
    ASS_FontProvider *provider = NULL;

    oh = calloc(1, sizeof(ProviderPrivate));
    if (oh == NULL)
        return NULL;

    provider = ass_font_provider_new(selector, &ohfonts_callbacks, oh);
    if (!provider) {
        free(oh);
        return NULL;
    }

    scan_fonts(provider, oh, ftlib);
    return provider;
}
