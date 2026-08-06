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

#ifndef LIBASS_FACE_PRIV_H
#define LIBASS_FACE_PRIV_H

#include "ass_face.h"
#include "ass_library.h"

typedef struct ass_face_class ASS_FaceClass;

struct ass_face {
    const ASS_FaceClass *klass;
    ASS_Library *library;
};

struct ass_face_class {
    void (*done)(ASS_Face *face);
    void (*set_size)(ASS_Face *face, double size);
    void (*get_size_metrics)(ASS_Face *face, ASS_SizeMetrics *out);
    int (*get_units_per_em)(ASS_Face *face);
    int (*get_index)(ASS_Face *face);
    int (*get_weight)(ASS_Face *face);
    int (*get_style_flags)(ASS_Face *face);
    bool (*is_postscript)(ASS_Face *face);
    void (*get_asc_desc)(ASS_Face *face, int *asc, int *desc);
    uint32_t (*index_magic)(ASS_Face *face, uint32_t symbol);
    uint32_t (*get_char_index)(ASS_Face *face, uint32_t symbol);
    uint32_t (*get_char_variant_index)(ASS_Face *face, uint32_t symbol,
                                       uint32_t variation);
    bool (*get_glyph_metrics)(ASS_Face *face, int glyph_index,
                              ASS_GlyphMetrics *out);
    bool (*get_kerning)(ASS_Face *face, uint32_t first, uint32_t second,
                        int32_t *x);
    bool (*get_contour_point)(ASS_Face *face, int glyph_index,
                              unsigned point_index, int32_t *x, int32_t *y);
    hb_blob_t *(*reference_table)(ASS_Face *face, uint32_t tag);
    bool (*get_glyph_outline)(ASS_Face *face, int glyph_index,
                              ASS_Hinting hinting,
                              unsigned want_bold, unsigned want_italic,
                              unsigned deco_flags,
                              ASS_Outline *outline, int32_t *advance);
};

#endif /* LIBASS_FACE_PRIV_H */
