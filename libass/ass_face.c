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

#include "ass_face_priv.h"

void ass_face_done(ASS_Face *face)
{
    if (face)
        face->klass->done(face);
}

void ass_face_set_size(ASS_Face *face, double size)
{
    face->klass->set_size(face, size);
}

void ass_face_get_size_metrics(ASS_Face *face, ASS_SizeMetrics *out)
{
    face->klass->get_size_metrics(face, out);
}

int ass_face_get_units_per_em(ASS_Face *face)
{
    return face->klass->get_units_per_em(face);
}

int ass_face_get_index(ASS_Face *face)
{
    return face->klass->get_index(face);
}

int ass_face_get_weight(ASS_Face *face)
{
    return face->klass->get_weight(face);
}

int ass_face_get_style_flags(ASS_Face *face)
{
    return face->klass->get_style_flags(face);
}

bool ass_face_is_postscript(ASS_Face *face)
{
    return face->klass->is_postscript(face);
}

void ass_face_get_asc_desc(ASS_Face *face, int *asc, int *desc)
{
    face->klass->get_asc_desc(face, asc, desc);
}

uint32_t ass_face_index_magic(ASS_Face *face, uint32_t symbol)
{
    return face->klass->index_magic(face, symbol);
}

uint32_t ass_face_get_char_index(ASS_Face *face, uint32_t symbol)
{
    return face->klass->get_char_index(face, symbol);
}

uint32_t ass_face_get_char_variant_index(ASS_Face *face, uint32_t symbol,
                                         uint32_t variation)
{
    return face->klass->get_char_variant_index(face, symbol, variation);
}

bool ass_face_get_glyph_metrics(ASS_Face *face, int glyph_index,
                                ASS_GlyphMetrics *out)
{
    return face->klass->get_glyph_metrics(face, glyph_index, out);
}

bool ass_face_get_kerning(ASS_Face *face, uint32_t first, uint32_t second,
                          int32_t *x)
{
    return face->klass->get_kerning(face, first, second, x);
}

bool ass_face_get_contour_point(ASS_Face *face, int glyph_index,
                                unsigned point_index, int32_t *x, int32_t *y)
{
    return face->klass->get_contour_point(face, glyph_index, point_index, x, y);
}

hb_blob_t *ass_face_reference_table(ASS_Face *face, uint32_t tag)
{
    return face->klass->reference_table(face, tag);
}

bool ass_face_get_glyph_outline(ASS_Face *face, int glyph_index,
                                ASS_Hinting hinting,
                                unsigned want_bold, unsigned want_italic,
                                unsigned deco_flags,
                                ASS_Outline *outline, int32_t *advance)
{
    return face->klass->get_glyph_outline(face, glyph_index, hinting,
                                          want_bold, want_italic,
                                          deco_flags, outline, advance);
}
