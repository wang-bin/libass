/*
 * Copyright (C) 2013 Stefano Pigozzi <stefano.pigozzi@gmail.com>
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

#include <AvailabilityMacros.h>
#include <CoreFoundation/CoreFoundation.h>
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include <CoreText/CoreText.h>
#else
#include <ApplicationServices/ApplicationServices.h>
#endif

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ass_coretext.h"
#include "ass_face.h"
#include "ass_utils.h"

#if __has_builtin(__builtin_available)
#define CHECK_AVAILABLE(sym, ...) __builtin_available(__VA_ARGS__)
#else
#define CHECK_AVAILABLE(sym, ...) (!!(intptr_t) &sym)
#endif

#define SAFE_CFRelease(x) do { if (x) CFRelease(x); } while (0)

static const ASS_FontMapping font_substitutions[] = {
    {"sans-serif", "Helvetica"},
    {"serif", "Times"},
    {"monospace", "Courier"}
};

typedef struct {
    CFCharacterSetRef charset;
    CTFontDescriptorRef descriptor;
} CoreTextFontPriv;

static char *cfstr2buf(CFStringRef string)
{
    if (!string)
        return NULL;
    const int encoding = kCFStringEncodingUTF8;
    const char *buf_ptr = CFStringGetCStringPtr(string, encoding);
    if (buf_ptr) {
        return strdup(buf_ptr);
    } else {
        size_t len = CFStringGetLength(string);
        CFIndex buf_len = CFStringGetMaximumSizeForEncoding(len, encoding);
        char *buf = malloc(buf_len);
        if (buf)
            CFStringGetCString(string, buf, buf_len, encoding);
        return buf;
    }
}

static void destroy_font(void *priv)
{
    CoreTextFontPriv *p = priv;
    if (!p)
        return;
    SAFE_CFRelease(p->charset);
    SAFE_CFRelease(p->descriptor);
    free(p);
}

static bool check_glyph(void *priv, uint32_t code)
{
    if (code == 0)
        return true;

    CoreTextFontPriv *p = priv;
    if (!p || !p->charset)
        return true;

    return CFCharacterSetIsLongCharacterMember(p->charset, code);
}

static char *get_font_file(CTFontDescriptorRef fontd)
{
    CFURLRef url = NULL;
    if (false) {}
#ifdef MAC_OS_X_VERSION_10_6
    else if (CHECK_AVAILABLE(kCTFontURLAttribute, macOS 10.6, *)) {
        url = CTFontDescriptorCopyAttribute(fontd, kCTFontURLAttribute);
    }
#endif
#if !TARGET_OS_IPHONE && MAC_OS_X_VERSION_MIN_REQUIRED < 1060
    else {
        CTFontRef font = CTFontCreateWithFontDescriptor(fontd, 0, NULL);
        if (!font)
            return NULL;
        ATSFontRef ats_font = CTFontGetPlatformFont(font, NULL);
        FSRef fs_ref;
        if (ATSFontGetFileReference(ats_font, &fs_ref) == noErr)
            url = CFURLCreateFromFSRef(NULL, &fs_ref);
        CFRelease(font);
    }
#endif
    if (!url)
        return NULL;
    CFStringRef path = CFURLCopyFileSystemPath(url, kCFURLPOSIXPathStyle);
    CFRelease(url);
    if (!path)
        return NULL;
    char *buffer = cfstr2buf(path);
    CFRelease(path);
    return buffer;
}

static char *get_name(CTFontDescriptorRef fontd, CFStringRef attr)
{
    char *ret = NULL;
    CFStringRef name = CTFontDescriptorCopyAttribute(fontd, attr);
    if (name) {
        ret = cfstr2buf(name);
        CFRelease(name);
    }
    return ret;
}

static int weight_from_descriptor(CTFontDescriptorRef fontd)
{
    CTFontRef font = CTFontCreateWithFontDescriptor(fontd, 0, NULL);
    if (!font)
        return 400;
    CFDictionaryRef traits = CTFontCopyTraits(font);
    CFRelease(font);
    if (!traits)
        return 400;
    CFNumberRef wnum = CFDictionaryGetValue(traits, kCTFontWeightTrait);
    CGFloat w = 0;
    if (wnum)
        CFNumberGetValue(wnum, kCFNumberCGFloatType, &w);
    CFRelease(traits);
    int tw = (int) lround((w + 1.0) * 400.0 + 100.0);
    if (tw < 100) tw = 100;
    if (tw > 900) tw = 900;
    return tw;
}

static int style_from_descriptor(CTFontDescriptorRef fontd)
{
    CTFontRef font = CTFontCreateWithFontDescriptor(fontd, 0, NULL);
    if (!font)
        return 0;
    CTFontSymbolicTraits tr = CTFontGetSymbolicTraits(font);
    CFRelease(font);
    int flags = 0;
    if (tr & kCTFontTraitItalic)
        flags |= ASS_STYLE_FLAG_ITALIC;
    if (tr & kCTFontTraitBold)
        flags |= ASS_STYLE_FLAG_BOLD;
    return flags;
}

static bool fill_meta_from_descriptor(CTFontDescriptorRef fontd,
                                      ASS_FontProviderMetaData *info)
{
    char *ps_name = get_name(fontd, kCTFontNameAttribute);
    info->postscript_name = ps_name;
    if (!ps_name)
        return false;

    char *family_name = get_name(fontd, kCTFontFamilyNameAttribute);
    if (!family_name) {
        free(ps_name);
        info->postscript_name = NULL;
        return false;
    }

    char *display_name = get_name(fontd, kCTFontDisplayNameAttribute);

    info->extended_family = strdup(family_name);
    info->n_family = 1;
    info->families = calloc(1, sizeof(char *));
    if (!info->families || !info->extended_family) {
        free(family_name);
        free(display_name);
        free(info->extended_family);
        free(info->families);
        free(ps_name);
        info->postscript_name = NULL;
        return false;
    }
    info->families[0] = family_name;

    if (display_name) {
        info->n_fullname = 1;
        info->fullnames = calloc(1, sizeof(char *));
        if (!info->fullnames) {
            free(display_name);
            /* keep family; fullnames optional */
            info->n_fullname = 0;
        } else {
            info->fullnames[0] = display_name;
        }
    }

    info->weight = weight_from_descriptor(fontd);
    info->style_flags = style_from_descriptor(fontd);
    info->is_postscript = false;
    return true;
}

static ASS_Face *open_face_coretext(void *font_priv, ASS_Library *lib, void *ftlib)
{
    (void) ftlib;
    CoreTextFontPriv *p = font_priv;
    if (!p || !p->descriptor)
        return NULL;
    return ass_face_coretext_open(lib, (void *) p->descriptor,
                                  NULL);
}

static void process_descriptors(ASS_FontProvider *provider, CFArrayRef fontsd)
{
    if (!fontsd)
        return;

    for (int i = 0; i < CFArrayGetCount(fontsd); i++) {
        ASS_FontProviderMetaData meta = {0};
        CTFontDescriptorRef fontd = CFArrayGetValueAtIndex(fontsd, i);
        int index = -1;

        char *path = get_font_file(fontd);
        if (!fill_meta_from_descriptor(fontd, &meta)) {
            free(path);
            continue;
        }

        CoreTextFontPriv *priv = calloc(1, sizeof(*priv));
        if (!priv) {
            free(path);
            goto free_meta;
        }
        priv->charset =
            CTFontDescriptorCopyAttribute(fontd, kCTFontCharacterSetAttribute);
        priv->descriptor = CFRetain(fontd);

        /*
         * Pass path for logging/compat, but open_face is used for actual
         * face creation so hvgl / PingFangUI never goes through FreeType.
         */
        if (!ass_font_provider_add_font(provider, &meta, path, index, priv)) {
            /* destroy_font already called on failure */
            free(path);
            goto free_meta;
        }
        free(path);

free_meta:
        free(meta.postscript_name);
        free(meta.extended_family);
        if (meta.families) {
            for (int j = 0; j < meta.n_family; j++)
                free(meta.families[j]);
            free(meta.families);
        }
        if (meta.fullnames) {
            for (int j = 0; j < meta.n_fullname; j++)
                free(meta.fullnames[j]);
            free(meta.fullnames);
        }
    }
}

static void match_fonts(void *priv, ASS_Library *lib, ASS_FontProvider *provider,
                        char *name)
{
    CFStringRef cfname =
        CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
    if (!cfname)
        return;

    enum { attributes_n = 3 };
    CTFontDescriptorRef ctdescrs[attributes_n] = {0};
    CFStringRef attributes[attributes_n] = {
        kCTFontFamilyNameAttribute,
        kCTFontDisplayNameAttribute,
        kCTFontNameAttribute,
    };

    CFArrayRef descriptors = NULL;
    CTFontCollectionRef ctcoll = NULL;
    CFArrayRef fontsd = NULL;

    for (int i = 0; i < attributes_n; i++) {
        CFDictionaryRef cfattrs =
            CFDictionaryCreate(NULL,
                (const void **)&attributes[i],
                (const void **)&cfname,
                1, NULL, NULL);
        if (!cfattrs)
            goto cleanup;
        ctdescrs[i] = CTFontDescriptorCreateWithAttributes(cfattrs);
        CFRelease(cfattrs);
        if (!ctdescrs[i])
            goto cleanup;
    }

    descriptors =
        CFArrayCreate(NULL, (const void **)&ctdescrs, attributes_n, NULL);
    if (!descriptors)
        goto cleanup;

    const int nonzero = 1;
    CFNumberRef cfnonzero = CFNumberCreate(NULL, kCFNumberIntType, &nonzero);
    if (!cfnonzero)
        goto cleanup;
    CFDictionaryRef options =
        CFDictionaryCreate(NULL,
            (const void **)&kCTFontCollectionRemoveDuplicatesOption,
            (const void **)&cfnonzero,
            1, NULL, NULL);
    CFRelease(cfnonzero);
    if (!options)
        goto cleanup;

    ctcoll = CTFontCollectionCreateWithFontDescriptors(descriptors, options);
    CFRelease(options);
    if (!ctcoll)
        goto cleanup;

    fontsd = CTFontCollectionCreateMatchingFontDescriptors(ctcoll);
    if (!fontsd)
        goto cleanup;

    process_descriptors(provider, fontsd);

cleanup:
    SAFE_CFRelease(fontsd);
    SAFE_CFRelease(ctcoll);

    for (int i = 0; i < attributes_n; i++)
        SAFE_CFRelease(ctdescrs[i]);

    SAFE_CFRelease(descriptors);
    CFRelease(cfname);
}

static char *get_fallback(void *priv, ASS_Library *lib,
                          const char *family, uint32_t codepoint)
{
    CFStringRef name = CFStringCreateWithBytes(
        0, (UInt8 *)family, strlen(family), kCFStringEncodingUTF8, false);
    if (!name)
        return NULL;

    CTFontRef font = CTFontCreateWithName(name, 0, NULL);
    CFRelease(name);
    if (!font)
        return NULL;

    uint32_t codepointle = OSSwapHostToLittleInt32(codepoint);

    CFStringRef r = CFStringCreateWithBytes(
        0, (UInt8*)&codepointle, sizeof(codepointle),
        kCFStringEncodingUTF32LE, false);
    if (!r) {
        CFRelease(font);
        return NULL;
    }

    CTFontRef fb = CTFontCreateForString(font, r, CFRangeMake(0, 1));
    CFRelease(font);
    CFRelease(r);
    if (!fb)
        return NULL;

    CFStringRef cffamily = CTFontCopyFamilyName(fb);
    CFRelease(fb);
    if (!cffamily)
        return NULL;

    char *res_family = cfstr2buf(cffamily);
    CFRelease(cffamily);

    return res_family;
}

static void get_substitutions(void *priv, const char *name,
                              ASS_FontProviderMetaData *meta)
{
    const int n = sizeof(font_substitutions) / sizeof(font_substitutions[0]);
    ass_map_font(font_substitutions, n, name, meta);
}

static ASS_FontProviderFuncs coretext_callbacks = {
    .check_glyph        = check_glyph,
    .destroy_font       = destroy_font,
    .match_fonts        = match_fonts,
    .get_substitutions  = get_substitutions,
    .get_fallback       = get_fallback,
    .open_face          = open_face_coretext,
};

ASS_FontProvider *
ass_coretext_add_provider(ASS_Library *lib, ASS_FontSelector *selector,
                          const char *config, void *ftlib)
{
    (void) lib;
    (void) config;
    (void) ftlib;
    return ass_font_provider_new(selector, &coretext_callbacks, NULL);
}
