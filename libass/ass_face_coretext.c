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

#ifdef CONFIG_CORETEXT

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include <CoreText/CoreText.h>
#include <CoreGraphics/CoreGraphics.h>
#else
#include <ApplicationServices/ApplicationServices.h>
#endif

#include "ass_face_priv.h"
#include "ass_library.h"
#include "ass_utils.h"

#include <hb.h>

typedef struct {
    ASS_Face base;
    CTFontDescriptorRef desc;
    CTFontRef font;       /* sized font */
    double size;          /* current size in points */
    int units_per_em;
    int style_flags;
    int weight;
    bool is_postscript;
} ASS_FaceCT;

typedef struct {
    ASS_Outline *outline;
    bool ok;
    ASS_Vector contour_start;
    ASS_Vector current;
    bool in_contour;
} PathConvertCtx;

static inline ASS_FaceCT *ct_cast(ASS_Face *face)
{
    return (ASS_FaceCT *) face;
}

static ASS_Vector cg_to_ass(CGPoint p)
{
    return (ASS_Vector) {
        .x = double_to_d6(p.x),
        .y = double_to_d6(-p.y),
    };
}

static void path_applier(void *info, const CGPathElement *el)
{
    PathConvertCtx *ctx = info;
    if (!ctx->ok)
        return;

    /*
     * ASS_Outline: each segment owns `order` points and uses the first point
     * of the next segment (or the contour start) as its endpoint.  Therefore
     * MoveTo only records the contour start; subsequent elements emit the
     * previous current point as owned point(s).
     */
    switch (el->type) {
    case kCGPathElementMoveToPoint:
        ctx->contour_start = cg_to_ass(el->points[0]);
        ctx->current = ctx->contour_start;
        ctx->in_contour = true;
        break;
    case kCGPathElementAddLineToPoint: {
        if (!ctx->in_contour) {
            ctx->ok = false;
            return;
        }
        ASS_Vector next = cg_to_ass(el->points[0]);
        if (!ass_outline_add_point(ctx->outline, ctx->current,
                                   OUTLINE_LINE_SEGMENT)) {
            ctx->ok = false;
            return;
        }
        ctx->current = next;
        break;
    }
    case kCGPathElementAddQuadCurveToPoint: {
        if (!ctx->in_contour) {
            ctx->ok = false;
            return;
        }
        ASS_Vector ctrl = cg_to_ass(el->points[0]);
        ASS_Vector next = cg_to_ass(el->points[1]);
        if (!ass_outline_add_point(ctx->outline, ctx->current, 0) ||
            !ass_outline_add_point(ctx->outline, ctrl, OUTLINE_QUADRATIC_SPLINE)) {
            ctx->ok = false;
            return;
        }
        ctx->current = next;
        break;
    }
    case kCGPathElementAddCurveToPoint: {
        if (!ctx->in_contour) {
            ctx->ok = false;
            return;
        }
        ASS_Vector c1 = cg_to_ass(el->points[0]);
        ASS_Vector c2 = cg_to_ass(el->points[1]);
        ASS_Vector next = cg_to_ass(el->points[2]);
        if (!ass_outline_add_point(ctx->outline, ctx->current, 0) ||
            !ass_outline_add_point(ctx->outline, c1, 0) ||
            !ass_outline_add_point(ctx->outline, c2, OUTLINE_CUBIC_SPLINE)) {
            ctx->ok = false;
            return;
        }
        ctx->current = next;
        break;
    }
    case kCGPathElementCloseSubpath:
        if (!ctx->in_contour || !ctx->outline->n_segments) {
            ctx->in_contour = false;
            break;
        }
        /* Close with an explicit line if not already at contour start */
        if (ctx->current.x != ctx->contour_start.x ||
            ctx->current.y != ctx->contour_start.y) {
            if (!ass_outline_add_point(ctx->outline, ctx->current,
                                       OUTLINE_LINE_SEGMENT)) {
                ctx->ok = false;
                return;
            }
        }
        ass_outline_close_contour(ctx->outline);
        ctx->in_contour = false;
        break;
    }
}

static void ct_recreate_font(ASS_FaceCT *f, double size)
{
    if (f->font)
        CFRelease(f->font);
    f->size = size;
    f->font = CTFontCreateWithFontDescriptor(f->desc, size, NULL);
}

static int ct_weight_from_traits(CTFontRef font)
{
    CFDictionaryRef traits = CTFontCopyTraits(font);
    if (!traits)
        return 400;
    CFNumberRef wnum = CFDictionaryGetValue(traits, kCTFontWeightTrait);
    CGFloat w = 0;
    if (wnum)
        CFNumberGetValue(wnum, kCFNumberCGFloatType, &w);
    CFRelease(traits);
    /* Map Core Text weight [-1,1] to TT scale [100,900] */
    int tw = (int) lround((w + 1.0) * 400.0 + 100.0);
    if (tw < 100)
        tw = 100;
    if (tw > 900)
        tw = 900;
    return tw;
}

static int ct_style_from_font(CTFontRef font)
{
    CTFontSymbolicTraits tr = CTFontGetSymbolicTraits(font);
    int flags = 0;
    if (tr & kCTFontTraitItalic)
        flags |= ASS_STYLE_FLAG_ITALIC;
    if (tr & kCTFontTraitBold)
        flags |= ASS_STYLE_FLAG_BOLD;
    return flags;
}

static void ct_done(ASS_Face *face)
{
    ASS_FaceCT *f = ct_cast(face);
    if (f->font)
        CFRelease(f->font);
    if (f->desc)
        CFRelease(f->desc);
    free(f);
}

static void ct_set_size(ASS_Face *face, double size)
{
    ASS_FaceCT *f = ct_cast(face);
    if (fabs(f->size - size) < 1e-6 && f->font)
        return;
    ct_recreate_font(f, size);
}

static void ct_get_size_metrics(ASS_Face *face, ASS_SizeMetrics *out)
{
    ASS_FaceCT *f = ct_cast(face);
    if (!f->font)
        ct_recreate_font(f, f->size > 0 ? f->size : 1.0);

    CGFloat ascent = CTFontGetAscent(f->font);
    CGFloat descent = CTFontGetDescent(f->font);
    CGFloat leading = CTFontGetLeading(f->font);
    int upem = (int) CTFontGetUnitsPerEm(f->font);
    if (upem <= 0)
        upem = 1000;

    /* Convert points to 26.6; scale 16.16 maps design units to 26.6 */
    double size = f->size > 0 ? f->size : 1.0;
    out->x_ppem = out->y_ppem = (uint16_t) lround(size);
    out->x_scale = out->y_scale = (int32_t) lround((size * 64.0 * 65536.0) / upem);
    out->ascender = double_to_d6(ascent);
    out->descender = -double_to_d6(descent);
    out->height = double_to_d6(ascent + descent + leading);
    out->max_advance = double_to_d6(CTFontGetBoundingBox(f->font).size.width);
}

static int ct_get_units_per_em(ASS_Face *face)
{
    return ct_cast(face)->units_per_em;
}

static int ct_get_index(ASS_Face *face)
{
    (void) face;
    return 0;
}

static int ct_get_weight(ASS_Face *face)
{
    return ct_cast(face)->weight;
}

static int ct_get_style_flags(ASS_Face *face)
{
    return ct_cast(face)->style_flags;
}

static bool ct_is_postscript(ASS_Face *face)
{
    return ct_cast(face)->is_postscript;
}

static void ct_get_asc_desc(ASS_Face *face, int *asc, int *desc)
{
    ASS_SizeMetrics m;
    ct_get_size_metrics(face, &m);
    *asc = m.ascender;
    *desc = -m.descender;
}

static uint32_t ct_index_magic(ASS_Face *face, uint32_t symbol)
{
    (void) face;
    return symbol;
}

static uint32_t ct_get_char_index(ASS_Face *face, uint32_t symbol)
{
    ASS_FaceCT *f = ct_cast(face);
    if (!f->font)
        ct_recreate_font(f, f->size > 0 ? f->size : 1.0);

    UniChar chars[2];
    CFIndex n = 0;
    if (symbol >= 0x10000) {
        chars[0] = (UniChar) (0xD800 + ((symbol - 0x10000) >> 10));
        chars[1] = (UniChar) (0xDC00 + ((symbol - 0x10000) & 0x3FF));
        n = 2;
    } else {
        chars[0] = (UniChar) symbol;
        n = 1;
    }
    CGGlyph glyphs[2] = {0};
    if (!CTFontGetGlyphsForCharacters(f->font, chars, glyphs, n))
        return 0;
    return glyphs[0];
}

static uint32_t ct_get_char_variant_index(ASS_Face *face, uint32_t symbol,
                                          uint32_t variation)
{
    (void) variation;
    return ct_get_char_index(face, symbol);
}

static bool ct_get_glyph_metrics(ASS_Face *face, int glyph_index,
                                 ASS_GlyphMetrics *out)
{
    ASS_FaceCT *f = ct_cast(face);
    if (!f->font)
        ct_recreate_font(f, f->size > 0 ? f->size : 1.0);

    CGGlyph g = (CGGlyph) glyph_index;
    CGSize advances;
    CTFontGetAdvancesForGlyphs(f->font, kCTFontOrientationDefault, &g, &advances, 1);
    CGRect bbox = CTFontGetBoundingRectsForGlyphs(f->font, kCTFontOrientationDefault,
                                                    &g, NULL, 1);

    out->width = double_to_d6(bbox.size.width);
    out->height = double_to_d6(bbox.size.height);
    out->horiBearingX = double_to_d6(bbox.origin.x);
    out->horiBearingY = double_to_d6(bbox.origin.y + bbox.size.height);
    out->horiAdvance = double_to_d6(advances.width);
    out->vertBearingX = double_to_d6(bbox.origin.x);
    out->vertBearingY = double_to_d6(-bbox.origin.y);
    out->vertAdvance = double_to_d6(advances.height != 0 ? advances.height
                                                         : CTFontGetAscent(f->font) +
                                                           CTFontGetDescent(f->font));
    return true;
}

static bool ct_get_kerning(ASS_Face *face, uint32_t first, uint32_t second,
                           int32_t *x)
{
    (void) face;
    (void) first;
    (void) second;
    *x = 0;
    return false;
}

static bool ct_get_contour_point(ASS_Face *face, int glyph_index,
                                 unsigned point_index, int32_t *x, int32_t *y)
{
    (void) face;
    (void) glyph_index;
    (void) point_index;
    (void) x;
    (void) y;
    return false;
}

static hb_blob_t *ct_reference_table(ASS_Face *face, uint32_t tag)
{
    ASS_FaceCT *f = ct_cast(face);
    if (!f->font)
        ct_recreate_font(f, f->size > 0 ? f->size : 1.0);

    CFDataRef data = CTFontCopyTable(f->font, tag, kCTFontTableOptionNoOptions);
    if (!data)
        return NULL;
    CFIndex len = CFDataGetLength(data);
    char *buf = malloc(len);
    if (!buf) {
        CFRelease(data);
        return NULL;
    }
    memcpy(buf, CFDataGetBytePtr(data), len);
    CFRelease(data);
    hb_blob_t *blob = hb_blob_create(buf, len, HB_MEMORY_MODE_WRITABLE, buf, free);
    if (len > 0 && hb_blob_is_immutable(blob))
        free(buf);
    return blob;
}

static void outline_embolden(ASS_Outline *ol, int str)
{
    /* Simple expand along normals is expensive; approximate by scaling from center. */
    if (ol->n_points == 0 || str == 0)
        return;
    int64_t cx = 0, cy = 0;
    for (size_t i = 0; i < ol->n_points; i++) {
        cx += ol->points[i].x;
        cy += ol->points[i].y;
    }
    cx /= (int64_t) ol->n_points;
    cy /= (int64_t) ol->n_points;
    double scale = 1.0 + (str / 64.0) / 100.0;
    for (size_t i = 0; i < ol->n_points; i++) {
        ol->points[i].x = (int32_t) lround(cx + (ol->points[i].x - cx) * scale);
        ol->points[i].y = (int32_t) lround(cy + (ol->points[i].y - cy) * scale);
    }
}

static void outline_italicize(ASS_Outline *ol, bool postscript)
{
    double shear = postscript ? (0x02d24 / (double) 0x10000)
                              : (0x05700 / (double) 0x10000);
    for (size_t i = 0; i < ol->n_points; i++)
        ol->points[i].x += (int32_t) lround(ol->points[i].y * shear);
}

static bool ct_get_glyph_outline(ASS_Face *face, int glyph_index,
                                 ASS_Hinting hinting,
                                 unsigned want_bold, unsigned want_italic,
                                 unsigned deco_flags,
                                 ASS_Outline *outline, int32_t *advance)
{
    (void) hinting;
    ASS_FaceCT *f = ct_cast(face);
    if (!f->font)
        ct_recreate_font(f, f->size > 0 ? f->size : 1.0);

    CGGlyph g = (CGGlyph) glyph_index;
    CGSize adv;
    CTFontGetAdvancesForGlyphs(f->font, kCTFontOrientationDefault, &g, &adv, 1);
    int32_t adv_d6 = double_to_d6(adv.width);
    if (deco_flags & DECO_ROTATE)
        adv_d6 = double_to_d6(adv.height != 0 ? adv.height
                             : CTFontGetAscent(f->font) + CTFontGetDescent(f->font));
    *advance = adv_d6;

    CGPathRef path = CTFontCreatePathForGlyph(f->font, g, NULL);
    if (!path) {
        ass_outline_clear(outline);
        return true;
    }

    /* Preallocate generously from path element count estimate */
    if (!ass_outline_alloc(outline, 256, 256)) {
        CGPathRelease(path);
        return false;
    }

    PathConvertCtx ctx = {
        .outline = outline,
        .ok = true,
        .in_contour = false,
    };
    CGPathApply(path, &ctx, path_applier);
    CGPathRelease(path);
    if (ctx.ok && ctx.in_contour && outline->n_segments) {
        /* Font paths should CloseSubpath; close defensively if not */
        if (ctx.current.x != ctx.contour_start.x ||
            ctx.current.y != ctx.contour_start.y) {
            if (!ass_outline_add_point(outline, ctx.current, OUTLINE_LINE_SEGMENT))
                ctx.ok = false;
        }
        if (ctx.ok)
            ass_outline_close_contour(outline);
    }
    if (!ctx.ok) {
        ass_outline_free(outline);
        return false;
    }

    if (!(f->style_flags & ASS_STYLE_FLAG_ITALIC) && want_italic > 55)
        outline_italicize(outline, f->is_postscript);
    if (!(f->style_flags & ASS_STYLE_FLAG_BOLD) &&
        want_bold > (unsigned) f->weight + 150)
        outline_embolden(outline, (int) (f->size * 64 / 64));

    if (deco_flags & DECO_ROTATE) {
        ASS_Vector offs = { adv_d6, double_to_d6(CTFontGetDescent(f->font)) };
        if (!ass_outline_rotate_90(outline, offs)) {
            ass_outline_free(outline);
            return false;
        }
    }

    if (adv_d6 > 0 && (deco_flags & (DECO_UNDERLINE | DECO_STRIKETHROUGH))) {
        CGFloat u_pos = CTFontGetUnderlinePosition(f->font);
        CGFloat u_thick = CTFontGetUnderlineThickness(f->font);
        if ((deco_flags & DECO_UNDERLINE) && u_thick > 0) {
            int32_t pos = -double_to_d6(u_pos) - double_to_d6(u_thick) / 2;
            int32_t size = double_to_d6(u_thick);
            ass_outline_add_rect(outline, 0, pos, adv_d6, pos + size);
        }
        if (deco_flags & DECO_STRIKETHROUGH) {
            int32_t mid = double_to_d6(CTFontGetXHeight(f->font) * 0.5);
            int32_t size = FFMAX(double_to_d6(u_thick > 0 ? u_thick : f->size * 0.05), 64);
            ass_outline_add_rect(outline, 0, mid - size / 2, adv_d6, mid + size / 2);
        }
    }

    return true;
}

static const ASS_FaceClass ct_class = {
    .done = ct_done,
    .set_size = ct_set_size,
    .get_size_metrics = ct_get_size_metrics,
    .get_units_per_em = ct_get_units_per_em,
    .get_index = ct_get_index,
    .get_weight = ct_get_weight,
    .get_style_flags = ct_get_style_flags,
    .is_postscript = ct_is_postscript,
    .get_asc_desc = ct_get_asc_desc,
    .index_magic = ct_index_magic,
    .get_char_index = ct_get_char_index,
    .get_char_variant_index = ct_get_char_variant_index,
    .get_glyph_metrics = ct_get_glyph_metrics,
    .get_kerning = ct_get_kerning,
    .get_contour_point = ct_get_contour_point,
    .reference_table = ct_reference_table,
    .get_glyph_outline = ct_get_glyph_outline,
};

ASS_Face *ass_face_coretext_open(ASS_Library *lib, void *ct_font_descriptor,
                                 const char *postscript_name)
{
    CTFontDescriptorRef desc = (CTFontDescriptorRef) ct_font_descriptor;
    if (!desc)
        return NULL;

    ASS_FaceCT *face = calloc(1, sizeof(*face));
    if (!face)
        return NULL;

    face->base.klass = &ct_class;
    face->base.library = lib;
    face->desc = CFRetain(desc);
    face->size = 0;
    face->font = CTFontCreateWithFontDescriptor(desc, 0, NULL);
    if (!face->font) {
        CFRelease(face->desc);
        free(face);
        return NULL;
    }

    face->units_per_em = (int) CTFontGetUnitsPerEm(face->font);
    if (face->units_per_em <= 0)
        face->units_per_em = 1000;
    face->weight = ct_weight_from_traits(face->font);
    face->style_flags = ct_style_from_font(face->font);

    CFStringRef format = CTFontCopyAttribute(face->font, kCTFontFormatAttribute);
    /* PostScript formats: Type1 / Type3 / CFF-ish — approximate via name */
    face->is_postscript = false;
    if (postscript_name && strstr(postscript_name, "CFF"))
        face->is_postscript = true;
    if (format)
        CFRelease(format);

    (void) postscript_name;
    return &face->base;
}

#endif /* CONFIG_CORETEXT */
