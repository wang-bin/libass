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
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE
 * FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "config.h"

#ifndef __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__
#define __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__
#endif

#include "ass_compat.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include FT_TRUETYPE_IDS_H

#include <android/configuration.h>
#include <android/font.h>
#include <android/font_matcher.h>
#include <android/system_fonts.h>

#pragma comment(lib, "android")

#include "ass_androidndkfonts.h"
#include "ass_face.h"
#include "ass_fontselect.h"
#include "ass_library.h"
#include "ass_string.h"
#include "ass_utils.h"

#define MAX_FULLNAME 100
#define DEFAULT_MATCH_FAMILY "sans-serif"
#define DEFAULT_MATCH_CODEPOINT 0x20

/*
 * LLVM records #pragma comment(lib) as a dependent library. When the final
 * link enables --as-needed, a library referenced only by weak API 29 symbols
 * can still be discarded. Keep libandroid.so as a real dependency through
 * this API 9 symbol, which is available on every supported Android release;
 * the function is never called.
 */
static int32_t (*volatile android_link_anchor)(AConfiguration *) =
    AConfiguration_getSdkVersion;

static void android_link_anchor_keepalive(void)
{
    (void) android_link_anchor;
}

typedef struct font_data_ft {
    ASS_Face *face;
} FontDataFT;

typedef struct font_record {
    char *path;
    char *family;
    int index;
    ASS_Face *face;
} FontRecord;

typedef struct {
    ASS_Library *library;
    ASS_FontProvider *provider;
    FT_Library ftlib;

    FontRecord *fonts;
    size_t n_fonts;
    size_t n_faces_added;
    size_t n_skip_non_scalable;
    size_t n_open_fail;
    size_t n_add_fail;
} ProviderPrivate;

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

static void free_font_metadata(ASS_FontProviderMetaData *meta)
{
    free(meta->postscript_name);

    if (meta->fullnames) {
        for (int i = 0; i < meta->n_fullname; i++)
            free(meta->fullnames[i]);
        free(meta->fullnames);
    }

    if (meta->families) {
        for (int i = 0; i < meta->n_family; i++)
            free(meta->families[i]);
        free(meta->families);
    }
}

static bool get_extra_font_info(FT_Face face,
                                ASS_FontProviderMetaData *info)
{
    char *fullnames[MAX_FULLNAME];
    int num_fullname = 0;
    int num_names = FT_Get_Sfnt_Name_Count(face);

    if (!(face->face_flags & FT_FACE_FLAG_SCALABLE))
        return false;

    for (int i = 0; i < num_names && num_fullname < MAX_FULLNAME; i++) {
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

    if (FT_Get_Postscript_Name(face)) {
        info->postscript_name = strdup(FT_Get_Postscript_Name(face));
        if (!info->postscript_name)
            goto error;
    }

    if (num_fullname) {
        info->fullnames = calloc(num_fullname, sizeof(char *));
        if (!info->fullnames)
            goto error;
        memcpy(info->fullnames, fullnames,
               sizeof(char *) * num_fullname);
        info->n_fullname = num_fullname;
    }

    return true;

error:
    for (int i = 0; i < num_fullname; i++)
        free(fullnames[i]);
    free(info->postscript_name);
    info->postscript_name = NULL;
    free(info->fullnames);
    info->fullnames = NULL;
    info->n_fullname = 0;
    return false;
}

static int normalize_weight(uint16_t weight)
{
    if (weight < 100)
        return weight ? 100 : 400;
    if (weight > 900)
        return 900;
    return weight;
}

static FontRecord *find_font_record(ProviderPrivate *af,
                                    const char *path, int index)
{
    for (size_t i = 0; i < af->n_fonts; i++) {
        FontRecord *record = &af->fonts[i];
        if (record->index == index && !strcmp(record->path, path))
            return record;
    }
    return NULL;
}

static bool has_family(ProviderPrivate *af, const char *family)
{
    for (size_t i = 0; i < af->n_fonts; i++) {
        if (ass_strcasecmp(af->fonts[i].family, family) == 0)
            return true;
    }
    return false;
}

static bool face_has_glyph(FontRecord *record, uint32_t codepoint)
{
    uint32_t index;

    if (!codepoint)
        return true;

    index = ass_face_index_magic(record->face, codepoint);
    index = ass_face_get_char_index(record->face, index);
    return !!index;
}

static FontRecord *add_face(ProviderPrivate *af, const char *path, int index,
                            uint16_t weight_hint, bool italic_hint)
{
    ASS_FontProviderMetaData meta = {0};
    ASS_Face *aface = NULL;
    FontDataFT *ft = NULL;
    FT_Face face = NULL;
    FontRecord *new_fonts;
    char *record_path = NULL;
    char *record_family = NULL;

    FontRecord *existing = find_font_record(af, path, index);
    if (existing)
        return existing;

    if (FT_New_Face(af->ftlib, path, index, &face)) {
        ass_msg(af->library, MSGL_WARN,
                "androidndkfonts: cannot open '%s' #%d", path, index);
        af->n_open_fail++;
        return NULL;
    }

    if (!(face->face_flags & FT_FACE_FLAG_SCALABLE)) {
        ass_msg(af->library, MSGL_V,
                "androidndkfonts: skip non-scalable '%s' #%d",
                path, index);
        af->n_skip_non_scalable++;
        FT_Done_Face(face);
        return NULL;
    }

    if (!face->family_name || !face->family_name[0]) {
        ass_msg(af->library, MSGL_V,
                "androidndkfonts: skip unnamed font '%s' #%d",
                path, index);
        af->n_open_fail++;
        FT_Done_Face(face);
        return NULL;
    }

    meta.families = calloc(1, sizeof(char *));
    if (!meta.families) {
        FT_Done_Face(face);
        return NULL;
    }
    meta.n_family = 1;
    meta.families[0] = strdup(face->family_name);
    if (!meta.families[0])
        goto error;

    /*
     * Names returned by get_fallback are matched with extended_family.
     * Android's AFont does not expose a family name, so use the FreeType
     * family name for both fields.
     */
    meta.extended_family = meta.families[0];

    if (!get_extra_font_info(face, &meta))
        goto error;

    meta.weight = normalize_weight(weight_hint);
    meta.style_flags = 0;
    if (italic_hint || (face->style_flags & FT_STYLE_FLAG_ITALIC))
        meta.style_flags |= ASS_STYLE_FLAG_ITALIC;
    if (face->style_flags & FT_STYLE_FLAG_BOLD)
        meta.style_flags |= ASS_STYLE_FLAG_BOLD;

    FT_Done_Face(face);
    face = NULL;

    record_path = strdup(path);
    record_family = strdup(meta.families[0]);
    if (!record_path || !record_family)
        goto error;

    /*
     * Reserve the mapping before registering the font. If registration
     * fails, the provider owns and destroys ft, while this unused capacity
     * remains harmless and is released by destroy_provider.
     */
    new_fonts = realloc(af->fonts,
                        (af->n_fonts + 1) * sizeof(*af->fonts));
    if (!new_fonts)
        goto error;
    af->fonts = new_fonts;

    aface = ass_face_ft_open(af->library, af->ftlib, path, NULL, index);
    if (!aface)
        goto error;

    ft = calloc(1, sizeof(*ft));
    if (!ft) {
        ass_face_done(aface);
        goto error;
    }
    ft->face = aface;

    if (!ass_font_provider_add_font(af->provider, &meta, path, index, ft)) {
        /*
         * ass_font_provider_add_font() invokes destroy_font on failure.
         */
        af->n_add_fail++;
        ft = NULL;
        goto error;
    }
    ft = NULL;

    af->fonts[af->n_fonts++] = (FontRecord) {
        .path = record_path,
        .family = record_family,
        .index = index,
        .face = aface,
    };
    af->n_faces_added++;

    free_font_metadata(&meta);
    return &af->fonts[af->n_fonts - 1];

error:
    free(record_path);
    free(record_family);
    if (ft)
        destroy_font_ft(ft);
    free_font_metadata(&meta);
    if (face)
        FT_Done_Face(face);
    return NULL;
}

static uint32_t codepoint_to_utf16(uint32_t codepoint, uint16_t text[2])
{
    if (codepoint <= 0xFFFF) {
        text[0] = (uint16_t) codepoint;
        return 1;
    }

    if (codepoint > 0x10FFFF)
        return 0;

    codepoint -= 0x10000;
    text[0] = (uint16_t) (0xD800 + (codepoint >> 10));
    text[1] = (uint16_t) (0xDC00 + (codepoint & 0x3FF));
    return 2;
}

static FontRecord *match_font_api29(ProviderPrivate *af,
                                    const char *family,
                                    uint32_t codepoint) __INTRODUCED_IN(29);
static FontRecord *match_font_api29(ProviderPrivate *af,
                                    const char *family,
                                    uint32_t codepoint)
{
    AFontMatcher *matcher = NULL;
    AFont *font = NULL;
    FontRecord *record = NULL;
    uint16_t text[2];
    uint32_t text_length;
    const char *path;
    size_t collection_index;

    if (!codepoint)
        text_length = codepoint_to_utf16(DEFAULT_MATCH_CODEPOINT, text);
    else
        text_length = codepoint_to_utf16(codepoint, text);
    if (!text_length)
        return NULL;

    matcher = AFontMatcher_create();
    if (!matcher)
        return NULL;

    AFontMatcher_setStyle(matcher, AFONT_WEIGHT_NORMAL, false);
    font = AFontMatcher_match(matcher,
                              family && family[0] ? family :
                              DEFAULT_MATCH_FAMILY,
                              text, text_length, NULL);
    if (!font)
        goto end;

    path = AFont_getFontFilePath(font);
    collection_index = AFont_getCollectionIndex(font);
    if (path && collection_index <= INT_MAX) {
        record = add_face(af, path, (int) collection_index,
                          AFont_getWeight(font), AFont_isItalic(font));
        if (record && codepoint && !face_has_glyph(record, codepoint))
            record = NULL;
    }

end:
    AFont_close(font);
    AFontMatcher_destroy(matcher);
    return record;
}

static void get_substitutions(void *priv, const char *name,
                              ASS_FontProviderMetaData *meta)
{
    ProviderPrivate *af = priv;
    FontRecord *record;

    if (!af || !name || !name[0] || has_family(af, name))
        return;

    /*
     * AFontMatcher knows Android generic families and device aliases, but
     * AFont has no family-name accessor. Resolve the result back through the
     * path/index record and let fontselect match the actual family.
     */
    if (__builtin_available(android 29, *)) {
        record = match_font_api29(af, name, 0);
        if (!record)
            return;

        meta->fullnames = calloc(1, sizeof(char *));
        if (!meta->fullnames)
            return;
        meta->fullnames[0] = strdup(record->family);
        if (!meta->fullnames[0]) {
            free(meta->fullnames);
            meta->fullnames = NULL;
            return;
        }
        meta->n_fullname = 1;
    }
}

static char *get_fallback(void *priv, ASS_Library *lib,
                          const char *family, uint32_t codepoint)
{
    ProviderPrivate *af = priv;
    FontRecord *record;

    if (!af)
        return NULL;

    if (__builtin_available(android 29, *)) {
        record = match_font_api29(af, family, codepoint);
        if (!record) {
            ass_msg(lib, MSGL_V,
                    "androidndkfonts: no fallback for U+%X (%s)",
                    codepoint, family && family[0] ? family : "(none)");
            return NULL;
        }

        ass_msg(lib, MSGL_V,
                "androidndkfonts: fallback U+%X (%s) -> %s",
                codepoint, family && family[0] ? family : "(none)",
                record->family);
        return strdup(record->family);
    }

    return NULL;
}

static bool scan_fonts_api29(ProviderPrivate *af) __INTRODUCED_IN(29);
static bool scan_fonts_api29(ProviderPrivate *af)
{
    ASystemFontIterator *iterator;
    AFont *font;
    size_t scanned = 0;

    iterator = ASystemFontIterator_open();
    if (!iterator)
        return false;

    while ((font = ASystemFontIterator_next(iterator))) {
        const char *path = AFont_getFontFilePath(font);
        size_t collection_index = AFont_getCollectionIndex(font);

        if (path && collection_index <= INT_MAX) {
            add_face(af, path, (int) collection_index,
                     AFont_getWeight(font), AFont_isItalic(font));
            scanned++;
        }
        AFont_close(font);
    }

    ASystemFontIterator_close(iterator);

    ass_msg(af->library, MSGL_INFO,
            "androidndkfonts: scanned %zu system font entries, "
            "registered %zu faces, skipped %zu non-scalable",
            scanned, af->n_faces_added, af->n_skip_non_scalable);
    return af->n_faces_added != 0;
}

static bool scan_fonts(ProviderPrivate *af)
{
    if (__builtin_available(android 29, *))
        return scan_fonts_api29(af);
    return false;
}

static void destroy_provider(void *priv)
{
    ProviderPrivate *af = priv;

    if (!af)
        return;

    for (size_t i = 0; i < af->n_fonts; i++) {
        free(af->fonts[i].path);
        free(af->fonts[i].family);
    }
    free(af->fonts);
    free(af);
}

static ASS_FontProviderFuncs androidndkfonts_callbacks = {
    .check_postscript   = check_postscript_ft,
    .check_glyph        = check_glyph_ft,
    .destroy_font       = destroy_font_ft,
    .destroy_provider   = destroy_provider,
    .get_substitutions  = get_substitutions,
    .get_fallback       = get_fallback,
};

ASS_FontProvider *
ass_androidndkfonts_add_provider(ASS_Library *lib, ASS_FontSelector *selector,
                                  const char *config, void *ftlib)
{
    ProviderPrivate *af;
    ASS_FontProvider *provider;

    (void) config;

    if (!ftlib)
        return NULL;
    android_link_anchor_keepalive();
    if (!__builtin_available(android 29, *))
        return NULL;

    af = calloc(1, sizeof(*af));
    if (!af)
        return NULL;

    af->library = lib;
    af->ftlib = (FT_Library) ftlib;

    provider = ass_font_provider_new(selector, &androidndkfonts_callbacks, af);
    if (!provider) {
        free(af);
        return NULL;
    }
    af->provider = provider;

    if (!scan_fonts(af)) {
        ass_msg(lib, MSGL_WARN,
                "androidndkfonts: API 29 font enumeration unavailable");
        ass_font_provider_free(provider);
        return NULL;
    }

    return provider;
}
