/*
 * Smoke test: render Chinese with PingFang via CoreText ASS_Face
 * (no FreeType open of PingFangUI.ttc / hvgl).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "../libass/ass.h"

static void msg_callback(int level, const char *fmt, va_list va, void *data)
{
    (void) data;
    if (level > 5)
        return;
    fprintf(stderr, "libass: ");
    vfprintf(stderr, fmt, va);
    fprintf(stderr, "\n");
}

static const char *script =
    "[Script Info]\n"
    "ScriptType: v4.00+\n"
    "PlayResX: 1280\n"
    "PlayResY: 720\n"
    "\n"
    "[V4+ Styles]\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, "
    "OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, "
    "ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, "
    "Alignment, MarginL, MarginR, MarginV, Encoding\n"
    "Style: Default,PingFang SC,48,&H00FFFFFF,&H000000FF,&H00000000,"
    "&H00000000,0,0,0,0,100,100,0,0,1,2,0,2,10,10,10,1\n"
    "Style: Latin,Helvetica,48,&H00FFFFFF,&H000000FF,&H00000000,"
    "&H00000000,0,0,0,0,100,100,0,0,1,2,0,2,10,10,10,1\n"
    "\n"
    "[Events]\n"
    "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
    "Effect, Text\n"
    "Dialogue: 0,0:00:00.00,0:00:05.00,Default,,0,0,0,,中文测试 PingFang\n"
    "Dialogue: 0,0:00:00.00,0:00:05.00,Latin,,0,0,0,,{\\pos(640,200)}Hello Helvetica\n";

static int render_ink(ASS_Renderer *ren, ASS_Track *track)
{
    int detect = 0;
    ASS_Image *img = ass_render_frame(ren, track, 0, &detect);
    int glyphs = 0;
    size_t ink = 0;
    for (ASS_Image *p = img; p; p = p->next) {
        glyphs++;
        if (p->bitmap && p->w > 0 && p->h > 0) {
            for (int y = 0; y < p->h; y++)
                for (int x = 0; x < p->w; x++)
                    ink += p->bitmap[y * p->stride + x];
        }
    }
    printf("pingfang_ct: images=%d ink=%zu\n", glyphs, ink);
    return (glyphs > 0 && ink > 0) ? 0 : 2;
}

int main(void)
{
    ASS_Library *lib = ass_library_init();
    if (!lib) {
        fprintf(stderr, "ass_library_init failed\n");
        return 1;
    }
    ass_set_message_cb(lib, msg_callback, NULL);

    ASS_Renderer *ren = ass_renderer_init(lib);
    if (!ren) {
        fprintf(stderr, "ass_renderer_init failed\n");
        return 1;
    }
    ass_set_frame_size(ren, 1280, 720);
    ass_set_fonts(ren, NULL, "sans-serif", ASS_FONTPROVIDER_CORETEXT, NULL, 1);

    ASS_Track *track = ass_read_memory(lib, (char *) script, strlen(script), NULL);
    if (!track) {
        fprintf(stderr, "ass_read_memory failed\n");
        return 1;
    }

    int rc = render_ink(ren, track);
    if (rc)
        fprintf(stderr, "FAIL: expected rendered glyphs via CoreText "
                        "(PingFang Chinese + Helvetica Latin)\n");
    else
        printf("PASS\n");

    ass_free_track(track);
    ass_renderer_done(ren);
    ass_library_done(lib);
    return rc;
}
