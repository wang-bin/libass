/*
 * Copyright (C) 2006 Evgeniy Stepanov <eugeni.stepanov@gmail.com>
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

#ifndef LIBASS_FONT_H
#define LIBASS_FONT_H

#include <stdint.h>
#include <stdbool.h>

#ifdef CONFIG_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

typedef struct ass_font ASS_Font;

#include "ass.h"
#include "ass_types.h"
#include "ass_face.h"
#include "ass_fontselect.h"
#include "ass_cache.h"
#include "ass_outline.h"

#define VERTICAL_LOWER_BOUND 0x02f1

#define ASS_FONT_MAX_FACES 10

struct ass_font {
    ASS_FontDesc desc;
    ASS_Library *library;
#ifdef CONFIG_FREETYPE
    FT_Library ftlibrary;
#else
    void *ftlibrary;
#endif
    int faces_uid[ASS_FONT_MAX_FACES];
    ASS_Face *faces[ASS_FONT_MAX_FACES];
    struct hb_font_t *hb_fonts[ASS_FONT_MAX_FACES];
    int n_faces;
};

ASS_Font *ass_font_new(ASS_Renderer *render_priv, ASS_FontDesc *desc);
void ass_font_get_asc_desc(ASS_Font *font, int face_index,
                           int *asc, int *desc);
int ass_font_get_index(ASS_FontSelector *fontsel, ASS_Font *font,
                       uint32_t symbol, int *face_index, int *glyph_index);
void ass_font_clear(ASS_Font *font);

/* Compatibility wrappers used by fontselect metadata helpers */
int ass_face_get_weight_compat(ASS_Face *face);
int ass_face_get_style_flags_compat(ASS_Face *face);
bool ass_face_is_postscript_compat(ASS_Face *face);

#endif                          /* LIBASS_FONT_H */
