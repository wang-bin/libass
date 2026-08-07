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

#ifdef CONFIG_OHOS

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_IDS_H

#include <native_drawing/drawing_text_font_descriptor.h>
#include <native_drawing/drawing_text_typography.h>
#include <native_drawing/drawing_types.h>

#include "ass_ohosfonts.h"
#include "ass_face.h"
#include "ass_fontselect.h"
#include "ass_library.h"
#include "ass_utils.h"

/* Target / min API is 12.0; guard newer drawing APIs with __builtin_available. */

#define MAX_FULLNAME 100
#define MAX_PATHS    4096

static const ASS_FontMapping font_substitutions[] = {
    {"sans-serif", "HarmonyOS Sans"},
    {"serif", "HarmonyOS Sans"},
    {"monospace", "HarmonyOS Sans"},
    {"helvetica", "HarmonyOS Sans"},
    {"arial", "HarmonyOS Sans"},
    {"times new roman", "HarmonyOS Sans"},
    {"courier new", "HarmonyOS Sans"},
};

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

static void get_substitutions(void *priv, const char *name,
                              ASS_FontProviderMetaData *meta)
{
    (void) priv;
    int n = sizeof(font_substitutions) / sizeof(font_substitutions[0]);
    ass_map_font(font_substitutions, n, name, meta);
}

static void destroy_provider(void *priv)
{
    (void) priv;
}

static bool get_extra_font_info(FT_Face face, ASS_FontProviderMetaData *info)
{
    int i;
    int num_fullname = 0;
    int num_names = FT_Get_Sfnt_Name_Count(face);
    char *fullnames[MAX_FULLNAME];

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

    info->postscript_name = (char *) FT_Get_Postscript_Name(face);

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
    free(info->fullnames);
    info->fullnames = NULL;
    info->n_fullname = 0;
    return false;
}

static void free_extra_font_info(ASS_FontProviderMetaData *meta)
{
    int i;
    for (i = 0; i < meta->n_fullname; i++)
        free(meta->fullnames[i]);
    free(meta->fullnames);
    meta->fullnames = NULL;
    meta->n_fullname = 0;
}

static void add_face(ASS_Library *lib, ASS_FontProvider *provider,
                     FT_Library ftlibrary, const char *path, int index,
                     const char *family_hint, int weight_hint, int italic_hint)
{
    FT_Face face = NULL;
    FontDataFT *ft = NULL;
    ASS_Face *aface = NULL;
    ASS_FontProviderMetaData meta = {0};

    if (FT_New_Face(ftlibrary, path, index, &face)) {
        ass_msg(lib, MSGL_WARN, "ohosfonts: cannot open '%s' index %d",
                path, index);
        return;
    }

    if (!(face->face_flags & FT_FACE_FLAG_SCALABLE)) {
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

    if (!get_extra_font_info(face, &meta)) {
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
        destroy_font_ft(ft);
    }

    free_extra_font_info(&meta);
    free(meta.families[0]);
    free(meta.families);
}

static void add_path_faces(ASS_Library *lib, ASS_FontProvider *provider,
                           FT_Library ftlibrary, const char *path,
                           const char *family_hint, int weight_hint,
                           int italic_hint)
{
    FT_Face probe = NULL;
    FT_Long num_faces = 1;
    FT_Long i;

    if (!path || !path[0])
        return;

    if (FT_New_Face(ftlibrary, path, 0, &probe)) {
        ass_msg(lib, MSGL_WARN, "ohosfonts: cannot open '%s'", path);
        return;
    }
    num_faces = probe->num_faces > 0 ? probe->num_faces : 1;
    FT_Done_Face(probe);

    for (i = 0; i < num_faces; i++)
        add_face(lib, provider, ftlibrary, path, (int) i,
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
            add_path_faces(lib, provider, ftlibrary, path,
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
                                  FT_Library ftlibrary)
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
                    add_path_faces(lib, provider, ftlibrary, path,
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

/* API 12: FontParser system font list (baseline for this provider) */
static size_t scan_via_font_parser(ASS_Library *lib, ASS_FontProvider *provider,
                                   FT_Library ftlibrary)
{
    size_t n_paths = 0;

    if (__builtin_available(ohos 12.0.0, *)) {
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
                    add_path_faces(lib, provider, ftlibrary, path,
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
    }

    return n_paths;
}

static void scan_fonts(ASS_Library *lib, ASS_FontProvider *provider,
                       FT_Library ftlibrary)
{
    /* Prefer newer APIs when the running OS supports them. */
    if (scan_via_match_descriptors(lib, provider, ftlibrary) > 0)
        return;
    if (scan_via_full_names(lib, provider, ftlibrary) > 0)
        return;
    if (scan_via_font_parser(lib, provider, ftlibrary) > 0)
        return;

    ass_msg(lib, MSGL_WARN,
            "ohosfonts: no usable font enumeration API "
            "(need OHOS API >= 12.0.0)");
}

static ASS_FontProviderFuncs ohosfonts_callbacks = {
    .check_postscript  = check_postscript_ft,
    .check_glyph       = check_glyph_ft,
    .destroy_font      = destroy_font_ft,
    .get_substitutions = get_substitutions,
    .destroy_provider  = destroy_provider,
};

ASS_FontProvider *
ass_ohosfonts_add_provider(ASS_Library *lib, ASS_FontSelector *selector,
                           const char *config, void *ftlib)
{
    ASS_FontProvider *provider;

    (void) config;

    provider = ass_font_provider_new(selector, &ohosfonts_callbacks, NULL);
    if (!provider)
        return NULL;

    scan_fonts(lib, provider, ftlib);
    return provider;
}

#endif /* CONFIG_OHOS */
