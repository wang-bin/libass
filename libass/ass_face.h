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

#ifndef LIBASS_FACE_H
#define LIBASS_FACE_H

#include <stdbool.h>
#include <stdint.h>
#include <hb.h>

#include "ass.h"
#include "ass_types.h"
#include "ass_outline.h"

typedef struct ass_face ASS_Face;

/* Match FT_STYLE_FLAG_* values used in metadata matching */
#define ASS_STYLE_FLAG_ITALIC  (1 << 0)
#define ASS_STYLE_FLAG_BOLD    (1 << 1)

#define DECO_UNDERLINE     1
#define DECO_STRIKETHROUGH 2
#define DECO_ROTATE        4

typedef struct ass_face_stream {
    size_t (*func)(void *font_priv, unsigned char *data,
                   size_t offset, size_t len);
    void *priv;
} ASS_FaceStream;

/**
 * Size metrics in FreeType-compatible 26.6 / 16.16 units.
 * Layout mirrors FT_Size_Metrics for drop-in cache use.
 */
typedef struct {
    uint16_t x_ppem;
    uint16_t y_ppem;
    int32_t x_scale;       /* 16.16 */
    int32_t y_scale;       /* 16.16 */
    int32_t ascender;      /* 26.6 */
    int32_t descender;     /* 26.6 */
    int32_t height;        /* 26.6 */
    int32_t max_advance;   /* 26.6 */
} ASS_SizeMetrics;

/**
 * Glyph metrics in 26.6 units. Layout mirrors FT_Glyph_Metrics.
 */
typedef struct {
    int32_t width;
    int32_t height;
    int32_t horiBearingX;
    int32_t horiBearingY;
    int32_t horiAdvance;
    int32_t vertBearingX;
    int32_t vertBearingY;
    int32_t vertAdvance;
} ASS_GlyphMetrics;

void ass_face_done(ASS_Face *face);

void ass_face_set_size(ASS_Face *face, double size);
void ass_face_get_size_metrics(ASS_Face *face, ASS_SizeMetrics *out);
int ass_face_get_units_per_em(ASS_Face *face);
int ass_face_get_index(ASS_Face *face);

int ass_face_get_weight(ASS_Face *face);
int ass_face_get_style_flags(ASS_Face *face);
bool ass_face_is_postscript(ASS_Face *face);

void ass_face_get_asc_desc(ASS_Face *face, int *asc, int *desc);

uint32_t ass_face_index_magic(ASS_Face *face, uint32_t symbol);
uint32_t ass_face_get_char_index(ASS_Face *face, uint32_t symbol);
uint32_t ass_face_get_char_variant_index(ASS_Face *face, uint32_t symbol,
                                         uint32_t variation);

bool ass_face_get_glyph_metrics(ASS_Face *face, int glyph_index,
                                ASS_GlyphMetrics *out);
bool ass_face_get_kerning(ASS_Face *face, uint32_t first, uint32_t second,
                          int32_t *x);
bool ass_face_get_contour_point(ASS_Face *face, int glyph_index,
                                unsigned point_index, int32_t *x, int32_t *y);

hb_blob_t *ass_face_reference_table(ASS_Face *face, uint32_t tag);

/**
 * Load glyph, apply fake bold/italic if needed, convert to ASS_Outline
 * with optional underline/strikeout/vertical rotation decorations.
 */
bool ass_face_get_glyph_outline(ASS_Face *face, int glyph_index,
                                ASS_Hinting hinting,
                                unsigned want_bold, unsigned want_italic,
                                unsigned deco_flags,
                                ASS_Outline *outline, int32_t *advance);

#ifdef CONFIG_FREETYPE
ASS_Face *ass_face_ft_open(ASS_Library *lib, void *ftlib, const char *path,
                           const char *postscript_name, int index);
ASS_Face *ass_face_ft_stream(ASS_Library *lib, void *ftlib, const char *name,
                             const ASS_FaceStream *stream, int index);
#endif

#ifdef CONFIG_CORETEXT
ASS_Face *ass_face_coretext_open(ASS_Library *lib, void *ct_font_descriptor,
                                 const char *postscript_name);
#endif

#endif /* LIBASS_FACE_H */
