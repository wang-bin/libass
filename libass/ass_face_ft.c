/*
 * Copyright (C) 2006 Evgeniy Stepanov <eugeni.stepanov@gmail.com>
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

#ifdef CONFIG_FREETYPE

#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H
#include FT_TRUETYPE_IDS_H
#include FT_TYPE1_TABLES_H

#include <hb.h>

#include "ass_face_priv.h"
#include "ass_library.h"
#include "ass_utils.h"
#include "ass_fontselect.h"
#include "ass_arabic_charmap.h"

#if FREETYPE_MAJOR == 2 && FREETYPE_MINOR < 6
#define FT_SFNT_OS2 ft_sfnt_os2
#endif

typedef struct {
    ASS_Face base;
    FT_Face ft;
} ASS_FaceFT;

static inline ASS_FaceFT *ft_cast(ASS_Face *face)
{
    return (ASS_FaceFT *) face;
}

static inline uint32_t pack_mbcs_bytes(const char *bytes, size_t length)
{
    uint32_t ret = 0;
    for (size_t i = 0; i < length; ++i) {
        ret <<= 8;
        ret |= (uint8_t) bytes[i];
    }
    return ret;
}

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static uint32_t convert_unicode_to_mb(FT_Encoding encoding, uint32_t codepoint)
{
    UINT codepage;
    switch (encoding) {
    case FT_ENCODING_MS_SJIS:    codepage = 932; break;
    case FT_ENCODING_MS_GB2312:  codepage = 936; break;
    case FT_ENCODING_MS_BIG5:    codepage = 950; break;
    case FT_ENCODING_MS_WANSUNG: codepage = 949; break;
    case FT_ENCODING_MS_JOHAB:   codepage = 1361; break;
    default: return 0;
    }

    WCHAR input_buffer[2];
    size_t inbuf_size;
    if (codepoint >= 0x10000) {
        inbuf_size = 2;
        input_buffer[0] = 0xD7C0 + (codepoint >> 10);
        input_buffer[1] = 0xDC00 + (codepoint & 0x3FF);
    } else {
        inbuf_size = 1;
        input_buffer[0] = codepoint;
    }

    char output_buffer[2];
    BOOL conversion_fail;
    int output_length = WideCharToMultiByte(codepage, WC_NO_BEST_FIT_CHARS,
            input_buffer, inbuf_size, output_buffer, sizeof(output_buffer),
            NULL, &conversion_fail);
    if (output_length == 0 || conversion_fail)
        return 0;
    return pack_mbcs_bytes(output_buffer, output_length);
}
#elif defined(CONFIG_ICONV)
#include <iconv.h>

static uint32_t convert_unicode_to_mb(FT_Encoding encoding, uint32_t codepoint)
{
    typedef struct { const char *names[5]; } EncodingList;
    EncodingList encoding_list;
    switch (encoding) {
    case FT_ENCODING_MS_SJIS:
        encoding_list = (EncodingList) {{"CP932", "SHIFT_JIS", NULL}};
        break;
    case FT_ENCODING_MS_GB2312:
        encoding_list = (EncodingList) {{"CP936", "GBK", "GB18030", "GB2312", NULL}};
        break;
    case FT_ENCODING_MS_BIG5:
        encoding_list = (EncodingList) {{"CP950", "BIG5", NULL}};
        break;
    case FT_ENCODING_MS_WANSUNG:
        encoding_list = (EncodingList) {{"CP949", "EUC-KR", NULL}};
        break;
    case FT_ENCODING_MS_JOHAB:
        encoding_list = (EncodingList) {{"CP1361", "JOHAB", NULL}};
        break;
    default:
        return 0;
    }

    const char **encoding_str = encoding_list.names;
    iconv_t cd = (iconv_t) -1;
    while (*encoding_str) {
        cd = iconv_open(*encoding_str, "UTF-32LE");
        if (cd != (iconv_t) -1)
            break;
        ++encoding_str;
    }
    if (cd == (iconv_t) -1)
        return 0;

    char input_buffer[4];
    char output_buffer[2];
    uint32_t result = codepoint;
    for (int i = 0; i < 4; ++i) {
        input_buffer[i] = result & 0xFF;
        result >>= 8;
    }

    size_t inbuf_size = sizeof(input_buffer);
    size_t outbuf_size = sizeof(output_buffer);
    char *inbuf = input_buffer;
    char *outbuf = output_buffer;
    if (iconv(cd, &inbuf, &inbuf_size, &outbuf, &outbuf_size)) {
        iconv_close(cd);
        return 0;
    }
    size_t output_length = sizeof(output_buffer) - outbuf_size;
    result = pack_mbcs_bytes(output_buffer, output_length);
    iconv_close(cd);
    return result;
}
#else
static uint32_t convert_unicode_to_mb(FT_Encoding encoding, uint32_t codepoint)
{
    (void) encoding;
    (void) codepoint;
    return 0;
}
#endif

static void charmap_magic(ASS_Library *library, FT_Face face)
{
    int ms_cmap = -1, ms_unicode_cmap = -1;

    for (int i = 0; i < face->num_charmaps; ++i) {
        FT_CharMap cmap = face->charmaps[i];
        unsigned pid = cmap->platform_id;
        unsigned eid = cmap->encoding_id;
        if (pid == TT_PLATFORM_MICROSOFT) {
            switch (eid) {
            case TT_MS_ID_UCS_4:
                FT_Set_Charmap(face, cmap);
                return;
            case TT_MS_ID_UNICODE_CS:
                if (ms_unicode_cmap < 0)
                    ms_unicode_cmap = ms_cmap = i;
                break;
            default:
                if (ms_cmap < 0)
                    ms_cmap = i;
            }
        }
    }

    if (ms_cmap >= 0) {
        FT_Set_Charmap(face, face->charmaps[ms_cmap]);
        return;
    }

    if (!face->charmap) {
        if (face->num_charmaps == 0) {
            ass_msg(library, MSGL_WARN, "Font face with no charmaps");
            return;
        }
        ass_msg(library, MSGL_WARN,
                "No charmap autodetected, trying the first one");
        FT_Set_Charmap(face, face->charmaps[0]);
    }
}

static void set_font_metrics(FT_Face face)
{
    /* Mimicking GDI's behavior for asc/desc/height (same as legacy ass_font.c). */
    TT_OS2 *os2 = FT_Get_Sfnt_Table(face, FT_SFNT_OS2);
    if (os2 && ((short) os2->usWinAscent + (short) os2->usWinDescent != 0)) {
        face->ascender  =  (short) os2->usWinAscent;
        face->descender = -(short) os2->usWinDescent;
        face->height    = face->ascender - face->descender;
    }

    if (face->ascender - face->descender == 0 || face->height == 0) {
        if (os2 && (os2->sTypoAscender - os2->sTypoDescender) != 0) {
            face->ascender = os2->sTypoAscender;
            face->descender = os2->sTypoDescender;
            face->height = face->ascender - face->descender;
        } else {
            face->ascender = face->bbox.yMax;
            face->descender = face->bbox.yMin;
            face->height = face->ascender - face->descender;
        }
    }
}

static FT_Long fsSelection_to_style_flags(uint16_t fsSelection)
{
    FT_Long ret = 0;
    if (fsSelection & 1)
        ret |= ASS_STYLE_FLAG_ITALIC;
    if (fsSelection & (1 << 5))
        ret |= ASS_STYLE_FLAG_BOLD;
    return ret;
}

static unsigned long
read_stream_font(FT_Stream stream, unsigned long offset, unsigned char *buffer,
                 unsigned long count)
{
    ASS_FaceStream *fs = stream->descriptor.pointer;
    fs->func(fs->priv, buffer, offset, count);
    return count;
}

static void close_stream_font(FT_Stream stream)
{
    free(stream->descriptor.pointer);
    free(stream);
}

static ASS_FaceFT *face_ft_new(ASS_Library *lib, FT_Face ft)
{
    ASS_FaceFT *face = calloc(1, sizeof(*face));
    if (!face) {
        FT_Done_Face(ft);
        return NULL;
    }
    face->base.library = lib;
    face->ft = ft;
    charmap_magic(lib, ft);
    set_font_metrics(ft);
    return face;
}

/* ---- class methods ---- */

static void ft_done(ASS_Face *face)
{
    ASS_FaceFT *f = ft_cast(face);
    if (f->ft)
        FT_Done_Face(f->ft);
    free(f);
}

static void ft_set_size(ASS_Face *face, double size)
{
    FT_Face ft = ft_cast(face)->ft;
    FT_Size_RequestRec rq;
    memset(&rq, 0, sizeof(rq));
    rq.type = FT_SIZE_REQUEST_TYPE_REAL_DIM;
    rq.width = 0;
    rq.height = double_to_d6(size);
    rq.horiResolution = rq.vertResolution = 0;
    FT_Request_Size(ft, &rq);
}

static void ft_get_size_metrics(ASS_Face *face, ASS_SizeMetrics *out)
{
    FT_Size_Metrics *m = &ft_cast(face)->ft->size->metrics;
    out->x_ppem = m->x_ppem;
    out->y_ppem = m->y_ppem;
    out->x_scale = m->x_scale;
    out->y_scale = m->y_scale;
    out->ascender = m->ascender;
    out->descender = m->descender;
    out->height = m->height;
    out->max_advance = m->max_advance;
}

static int ft_get_units_per_em(ASS_Face *face)
{
    return ft_cast(face)->ft->units_per_EM;
}

static int ft_get_index(ASS_Face *face)
{
    return (int) ft_cast(face)->ft->face_index;
}

static bool ft_is_postscript(ASS_Face *face)
{
    PS_FontInfoRec postscript_info;
    return !FT_Get_PS_Font_Info(ft_cast(face)->ft, &postscript_info);
}

static int ft_get_weight(ASS_Face *face)
{
    FT_Face ft = ft_cast(face)->ft;
    TT_OS2 *os2 = FT_Get_Sfnt_Table(ft, FT_SFNT_OS2);
    FT_UShort os2Weight = os2 ? os2->usWeightClass : 0;
    switch (os2Weight) {
    case 0:
        return 300 * !!(ft->style_flags & FT_STYLE_FLAG_BOLD) + 400;
    case 1: return 100;
    case 2: return 200;
    case 3: return 300;
    case 4: return 350;
    case 5: return 400;
    case 6: return 600;
    case 7: return 700;
    case 8: return 800;
    case 9: return 900;
    default:
        return os2Weight;
    }
}

static int ft_get_style_flags(ASS_Face *face)
{
    FT_Face ft = ft_cast(face)->ft;
    TT_OS2 *os2 = FT_Get_Sfnt_Table(ft, FT_SFNT_OS2);
    if (os2)
        return (int) fsSelection_to_style_flags(os2->fsSelection);
    int ret = 0;
    if (ft->style_flags & FT_STYLE_FLAG_ITALIC)
        ret |= ASS_STYLE_FLAG_ITALIC;
    if (ft->style_flags & FT_STYLE_FLAG_BOLD)
        ret |= ASS_STYLE_FLAG_BOLD;
    return ret;
}

static void ft_get_asc_desc(ASS_Face *face, int *asc, int *desc)
{
    FT_Face ft = ft_cast(face)->ft;
    int y_scale = ft->size->metrics.y_scale;
    *asc  = FT_MulFix(ft->ascender, y_scale);
    *desc = FT_MulFix(-ft->descender, y_scale);
}

static uint32_t ft_index_magic(ASS_Face *face, uint32_t symbol)
{
    FT_Face ft = ft_cast(face)->ft;
    if (!ft->charmap)
        return symbol;

    if (ft->charmap->platform_id == TT_PLATFORM_MICROSOFT) {
        switch (ft->charmap->encoding) {
        case FT_ENCODING_MS_SYMBOL: {
            TT_OS2 *os2 = FT_Get_Sfnt_Table(ft, FT_SFNT_OS2);
            if (os2) {
                int ARABIC_CHARSET_SIMPLIFIED  = 178;
                int ARABIC_CHARSET_TRADITIONAL = 179;
                uint8_t charset = (os2->fsSelection >> 8) & 0xFF;
                if (charset == ARABIC_CHARSET_SIMPLIFIED)
                    return ass_font_charmap_arabic_simplified(symbol);
                if (charset == ARABIC_CHARSET_TRADITIONAL)
                    return ass_font_charmap_arabic_traditional(symbol);
            }
            return 0xF000 | symbol;
        }
        case FT_ENCODING_MS_SJIS:
        case FT_ENCODING_MS_GB2312:
        case FT_ENCODING_MS_BIG5:
        case FT_ENCODING_MS_WANSUNG:
        case FT_ENCODING_MS_JOHAB:
            return convert_unicode_to_mb(ft->charmap->encoding, symbol);
        default:
            return symbol;
        }
    }
    return symbol;
}

static uint32_t ft_get_char_index(ASS_Face *face, uint32_t symbol)
{
    return FT_Get_Char_Index(ft_cast(face)->ft, symbol);
}

static uint32_t ft_get_char_variant_index(ASS_Face *face, uint32_t symbol,
                                          uint32_t variation)
{
    return FT_Face_GetCharVariantIndex(ft_cast(face)->ft, symbol, variation);
}

static bool ft_get_glyph_metrics(ASS_Face *face, int glyph_index,
                                 ASS_GlyphMetrics *out)
{
    FT_Face ft = ft_cast(face)->ft;
    int load_flags = FT_LOAD_DEFAULT | FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH
            | FT_LOAD_IGNORE_TRANSFORM;
    if (FT_Load_Glyph(ft, glyph_index, load_flags))
        return false;
    out->width = ft->glyph->metrics.width;
    out->height = ft->glyph->metrics.height;
    out->horiBearingX = ft->glyph->metrics.horiBearingX;
    out->horiBearingY = ft->glyph->metrics.horiBearingY;
    out->horiAdvance = ft->glyph->metrics.horiAdvance;
    out->vertBearingX = ft->glyph->metrics.vertBearingX;
    out->vertBearingY = ft->glyph->metrics.vertBearingY;
    out->vertAdvance = ft->glyph->metrics.vertAdvance;
    return true;
}

static bool ft_get_kerning(ASS_Face *face, uint32_t first, uint32_t second,
                           int32_t *x)
{
    FT_Vector kern;
    if (FT_Get_Kerning(ft_cast(face)->ft, first, second, FT_KERNING_DEFAULT, &kern))
        return false;
    *x = kern.x;
    return true;
}

static bool ft_get_contour_point(ASS_Face *face, int glyph_index,
                                 unsigned point_index, int32_t *x, int32_t *y)
{
    FT_Face ft = ft_cast(face)->ft;
    int load_flags = FT_LOAD_DEFAULT | FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH
            | FT_LOAD_IGNORE_TRANSFORM;
    if (FT_Load_Glyph(ft, glyph_index, load_flags))
        return false;
    if (point_index >= (unsigned) ft->glyph->outline.n_points)
        return false;
    *x = ft->glyph->outline.points[point_index].x;
    *y = ft->glyph->outline.points[point_index].y;
    return true;
}

static hb_blob_t *ft_reference_table(ASS_Face *face, uint32_t tag)
{
    FT_Face ft = ft_cast(face)->ft;
    FT_ULong len = 0;
    if (FT_Load_Sfnt_Table(ft, tag, 0, NULL, &len) != FT_Err_Ok)
        return NULL;
    char *buf = malloc(len);
    if (!buf)
        return NULL;
    if (FT_Load_Sfnt_Table(ft, tag, 0, (FT_Byte *) buf, &len) != FT_Err_Ok) {
        free(buf);
        return NULL;
    }
    hb_blob_t *blob = hb_blob_create(buf, len, HB_MEMORY_MODE_WRITABLE, buf, free);
    if (len > 0 && hb_blob_is_immutable(blob))
        free(buf);
    return blob;
}

static void glyph_embolden(FT_GlyphSlot slot)
{
    if (slot->format != FT_GLYPH_FORMAT_OUTLINE)
        return;
    int str = FT_MulFix(slot->face->units_per_EM,
                        slot->face->size->metrics.y_scale) / 64;
    FT_Outline_Embolden(&slot->outline, str);
}

static void glyph_italicize(FT_Face ft, bool postscript)
{
    FT_Matrix xfrm = {
        .xx = 0x10000L,
        .yx = 0x00000L,
        .xy = postscript ? 0x02d24L : 0x05700L,
        .yy = 0x10000L,
    };
    FT_Outline_Transform(&ft->glyph->outline, &xfrm);
}

static bool ft_get_glyph_outline(ASS_Face *face, int glyph_index,
                                 ASS_Hinting hinting,
                                 unsigned want_bold, unsigned want_italic,
                                 unsigned deco_flags,
                                 ASS_Outline *outline, int32_t *advance)
{
    FT_Face ft = ft_cast(face)->ft;
    FT_Int32 flags = FT_LOAD_NO_BITMAP | FT_LOAD_IGNORE_GLOBAL_ADVANCE_WIDTH
            | FT_LOAD_IGNORE_TRANSFORM;
    switch (hinting) {
    case ASS_HINTING_NONE:
        flags |= FT_LOAD_NO_HINTING;
        break;
    case ASS_HINTING_LIGHT:
        flags |= FT_LOAD_FORCE_AUTOHINT | FT_LOAD_TARGET_LIGHT;
        break;
    case ASS_HINTING_NORMAL:
        flags |= FT_LOAD_FORCE_AUTOHINT;
        break;
    case ASS_HINTING_NATIVE:
        break;
    }

    if (FT_Load_Glyph(ft, glyph_index, flags)) {
        ass_msg(face->library, MSGL_WARN, "Error loading glyph, index %d",
                glyph_index);
        return false;
    }

    int style_flags = ft_get_style_flags(face);
    if (!(style_flags & ASS_STYLE_FLAG_ITALIC) && want_italic > 55)
        glyph_italicize(ft, ft_is_postscript(face));
    if (!(style_flags & ASS_STYLE_FLAG_BOLD) &&
        want_bold > (unsigned) ft_get_weight(face) + 150)
        glyph_embolden(ft->glyph);

    int32_t y_scale = ft->size->metrics.y_scale;
    int32_t adv = ft->glyph->advance.x;
    if (deco_flags & DECO_ROTATE)
        adv = d16_to_d6(ft->glyph->linearVertAdvance);
    *advance = adv;

    int n_lines = 0;
    int32_t line_y[2][2];
    if (adv > 0 && (deco_flags & DECO_UNDERLINE)) {
        TT_Postscript *ps = FT_Get_Sfnt_Table(ft, ft_sfnt_post);
        if (ps && ps->underlinePosition <= 0 && ps->underlineThickness > 0) {
            int64_t pos  = ((int64_t) ps->underlinePosition  * y_scale + 0x8000) >> 16;
            int64_t size = ((int64_t) ps->underlineThickness * y_scale + 0x8000) >> 16;
            pos = -pos - (size >> 1);
            if (pos >= -OUTLINE_MAX && pos + size <= OUTLINE_MAX) {
                line_y[n_lines][0] = pos;
                line_y[n_lines][1] = pos + size;
                n_lines++;
            }
        }
    }
    if (adv > 0 && (deco_flags & DECO_STRIKETHROUGH)) {
        TT_OS2 *os2 = FT_Get_Sfnt_Table(ft, FT_SFNT_OS2);
        if (os2 && os2->yStrikeoutPosition >= 0 && os2->yStrikeoutSize > 0) {
            int64_t pos  = ((int64_t) os2->yStrikeoutPosition * y_scale + 0x8000) >> 16;
            int64_t size = ((int64_t) os2->yStrikeoutSize     * y_scale + 0x8000) >> 16;
            pos = -pos - (size >> 1);
            if (pos >= -OUTLINE_MAX && pos + size <= OUTLINE_MAX) {
                line_y[n_lines][0] = pos;
                line_y[n_lines][1] = pos + size;
                n_lines++;
            }
        }
    }

    assert(ft->glyph->format == FT_GLYPH_FORMAT_OUTLINE);
    FT_Outline *source = &ft->glyph->outline;
    if (!source->n_points && !n_lines) {
        ass_outline_clear(outline);
        return true;
    }

    size_t max_points = 2 * source->n_points + 4 * n_lines;
    size_t max_segments = source->n_points + 4 * n_lines;
    if (!ass_outline_alloc(outline, max_points, max_segments))
        return false;

    if (!ass_outline_convert(outline, source))
        goto fail;

    if (deco_flags & DECO_ROTATE) {
        TT_OS2 *os2 = FT_Get_Sfnt_Table(ft, FT_SFNT_OS2);
        int64_t desc = 0;
        if (os2) {
            desc = ((int64_t) os2->sTypoDescender * y_scale + 0x8000) >> 16;
            if (llabs(desc) > 2 * OUTLINE_MAX)
                goto fail;
        }
        int64_t dv = ft->glyph->metrics.vertAdvance + desc;
        if (llabs(dv) > 2 * OUTLINE_MAX)
            goto fail;
        ASS_Vector offs = { dv, -desc };
        if (!ass_outline_rotate_90(outline, offs))
            goto fail;
    }

    if (!n_lines)
        return true;
    FT_Orientation dir = FT_Outline_Get_Orientation(source);
    int iy = (dir == FT_ORIENTATION_TRUETYPE ? 0 : 1);
    for (int i = 0; i < n_lines; i++)
        ass_outline_add_rect(outline, 0, line_y[i][iy], adv, line_y[i][iy ^ 1]);
    return true;

fail:
    ass_outline_free(outline);
    return false;
}

static const ASS_FaceClass ft_class = {
    .done = ft_done,
    .set_size = ft_set_size,
    .get_size_metrics = ft_get_size_metrics,
    .get_units_per_em = ft_get_units_per_em,
    .get_index = ft_get_index,
    .get_weight = ft_get_weight,
    .get_style_flags = ft_get_style_flags,
    .is_postscript = ft_is_postscript,
    .get_asc_desc = ft_get_asc_desc,
    .index_magic = ft_index_magic,
    .get_char_index = ft_get_char_index,
    .get_char_variant_index = ft_get_char_variant_index,
    .get_glyph_metrics = ft_get_glyph_metrics,
    .get_kerning = ft_get_kerning,
    .get_contour_point = ft_get_contour_point,
    .reference_table = ft_reference_table,
    .get_glyph_outline = ft_get_glyph_outline,
};

ASS_Face *ass_face_ft_open(ASS_Library *lib, void *ftlib, const char *path,
                           const char *postscript_name, int index)
{
    FT_Library ft_lib = ftlib;
    FT_Face face;
    int error = FT_New_Face(ft_lib, path, index, &face);
    if (error) {
        ass_msg(lib, MSGL_WARN, "Error opening font: '%s', %d", path, index);
        return NULL;
    }

    if (index < 0) {
        bool found = false;
        for (int i = 0; i < face->num_faces; i++) {
            FT_Done_Face(face);
            error = FT_New_Face(ft_lib, path, i, &face);
            if (error) {
                ass_msg(lib, MSGL_WARN, "Error opening font: '%s', %d", path, i);
                return NULL;
            }
            if (!i && face->num_faces == 1) {
                found = true;
                break;
            }
            if (!postscript_name) {
                FT_Done_Face(face);
                return NULL;
            }
            const char *face_psname = FT_Get_Postscript_Name(face);
            if (face_psname != NULL &&
                strcmp(face_psname, postscript_name) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            FT_Done_Face(face);
            ass_msg(lib, MSGL_WARN, "Failed to find font '%s' in file: '%s'",
                    postscript_name, path);
            return NULL;
        }
    }

    ASS_FaceFT *out = face_ft_new(lib, face);
    if (!out)
        return NULL;
    out->base.klass = &ft_class;
    return &out->base;
}

ASS_Face *ass_face_ft_stream(ASS_Library *lib, void *ftlib, const char *name,
                             const ASS_FaceStream *stream, int index)
{
    FT_Library ft_lib = ftlib;
    ASS_FaceStream *fs = calloc(1, sizeof(*fs));
    if (!fs)
        return NULL;
    *fs = *stream;

    FT_Stream ftstream = calloc(1, sizeof(*ftstream));
    if (!ftstream) {
        free(fs);
        return NULL;
    }
    ftstream->size  = stream->func(stream->priv, NULL, 0, 0);
    ftstream->read  = read_stream_font;
    ftstream->close = close_stream_font;
    ftstream->descriptor.pointer = fs;

    FT_Open_Args args = {
        .flags  = FT_OPEN_STREAM,
        .stream = ftstream,
    };

    FT_Face face;
    int error = FT_Open_Face(ft_lib, &args, index, &face);
    if (error) {
        if (name)
            ass_msg(lib, MSGL_WARN, "Error opening memory font: '%s'", name);
        else
            ass_msg(lib, MSGL_WARN, "Error opening memory font");
        return NULL;
    }

    ASS_FaceFT *out = face_ft_new(lib, face);
    if (!out)
        return NULL;
    out->base.klass = &ft_class;
    return &out->base;
}

#endif /* CONFIG_FREETYPE */
