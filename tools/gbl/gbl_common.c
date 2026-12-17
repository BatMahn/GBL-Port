#include "development.h"
/*
 * gbl_common - the GBL shell's shared helpers: the frame buffer and DATABASE.MW2 access, the shell fonts and the text
 * layer (queued glyphs drawn at the display's resolution when windowed), backgrounds, Smacker clips and the full-screen
 * videos' look, the simulation's command line, mission records, the Mech Lab's mass table and design editor (CUSTOMIZE),
 * the Cockpit Controls editor and the base dialog. GBL's shell (MW2SHELL.EXE of Ghost Bear's Legacy) is a modified copy
 * of the base game's shell, and these pieces are the ones it kept unchanged. Included by tools/gblshell.c (one
 * translation unit with the screens in tools/gbl/); addresses cited as "base" are the base game's MW2SHELL.EXE.
 */
#include "sdlcompat.h"   /* SDL3 (SDL2 in the legacy build: SDL=2) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#ifndef _WIN32
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif

#include "lance.h"
#include "mek.h"
#include "shp.h"
#include "bwd.h"
#include "cockpitcfg.h"
#include "portcfg.h"
#include "datapath.h"
#include "ttext.h"
#include "prj.h"
#include "sfx.h"
#include "shelldb.h"
#include "smk.h"
#include "vidfx.h"

#define W 640
#define H 480
/* the 640x480 menus through the renderer's logical presentation: whole-number scaling (MW2_TEXT_SMOOTH: letterboxed,
 * any scale) - SDL2's SDL_RenderSetLogicalSize + SDL_RenderSetIntegerScale; off (0) for a full-screen video */
/* the 640 x 480 screen as large as the window allows at 4:3, centred (it was scaled by whole numbers only, which left
 * black bars on all four sides wherever the height is not a multiple of 480 - 1920 x 1080: 1280 x 960); sharp through
 * GBL_SHELL_SCALEMODE */
static void gbl_logical(SDL_Renderer *rd, int on)
{
    SDL_SetRenderLogicalPresentation(rd, on ? W : 0, on ? H : 0, !on ? SDL_LOGICAL_PRESENTATION_DISABLED : SDL_LOGICAL_PRESENTATION_LETTERBOX);
}
/* the output pixels per logical pixel (what SDL2's SDL_RenderGetScale gave with a logical size); 1, 1 without one */
static void gbl_render_scale(SDL_Renderer *rd, float *sx, float *sy)
{
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation m = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_FRect r;
    *sx = *sy = 1.0f;
    if (SDL_GetRenderLogicalPresentation(rd, &lw, &lh, &m) && m != SDL_LOGICAL_PRESENTATION_DISABLED && lw > 0 && lh > 0
        && SDL_GetRenderLogicalPresentationRect(rd, &r)) { *sx = r.w / (float)lw; *sy = r.h / (float)lh; }
}

static uint8_t g_fb[W * H * 3];
static shelldb g_db;
/* the base DATABASE numbers the kept code asks for, renumbered for GBL (gblshell.c gbl_db_remap) */
static int gbl_db_remap(int e);
static long shdb(const shelldb *db, int entry, uint8_t **out) { return shelldb_entry(db, gbl_db_remap(entry), out); }
static sfx *g_sfx;
static char g_dir[512];
static portcfg g_cfg;          /* the per-user configuration (paths, display) */
static char    g_exe_dir[1024];
static char    g_exe_path[1100];   /* this executable: the shell runs it again with --sim */
/* a game file for reading: the install folder first, then the disc (datapath roots); else <install>/name */
static const char *gpath(const char *name)
{
    static char out[4][1100];
    static int k;
    if (g_cfg.models[0] && !strcasecmp(name, "MW2.PRJ")) return g_cfg.models;
    char *o = out[k = (k + 1) & 3];
    if (dp_resolve(name, o, sizeof out[0]) != 0) snprintf(o, sizeof out[0], "%s/%s", g_dir, name);
    return o;
}

/* ---- fonts ("1." format: glyph count, height, transparent index, offsets; glyph = u32 width + w*h)
 * entry 27 (16 px, getter index 0x1c): hotspot labels; entry 25 (8 px, index 0x1a): lists.
 * remap1 >= 0 draws glyph colour 1 as that palette index (Instant Action uses 0x22). */
typedef struct { uint8_t *d; long len; } font;
static font g_flabel, g_flist, g_fthin, g_fhead, g_fbig, g_f26, g_f28;   /* + 29: white large capitals (roster) */   /* DATABASE fonts 27, 25, 31 (thin), 30 (grey capitals) */
static int text_width(const font *fo, const char *t)
{
    int w = 0;
    if (!fo->d) return 0;
    for (; *t; t++) {
        int c = (unsigned char)*t & 127;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        w += (o + 4 <= (uint32_t)fo->len) ? (fo->d[o] | fo->d[o + 1] << 8) : 4;
    }
    return w;
}
static int font_height(const font *fo) { return fo->d && fo->len > 12 ? (fo->d[8] | fo->d[9] << 8) : 16; }   /* header: "1." , glyph count, height, transparent index */
/* ---- text. The original shell fonts, but not rasterised into the 640x480 frame: with a renderer, each call is queued
 * and drawn after the frame as glyph textures at the display's resolution - the glyph upscaled 3x with Scale3x (edge-
 * aware, keeps the letterforms) and linearly filtered - so text stays crisp in native fullscreen. Headless captures
 * still rasterise into the frame. The queue is cleared when a frame starts (draw_bg / text_layer_clear). */
static int g_text_hires;   /* set once a renderer exists */
typedef struct { const font *fo; int x, y, remap1, bitmap; char t[96]; const uint8_t (*pal)[3]; uint32_t palsum; } text_item;
static text_item g_text[256];
static int g_ntext;
static void text_layer_clear(void) { g_ntext = 0; }
static void text_layer_cull(int x0, int y0, int x1, int y1)   /* a dimmed / covered area hides the text under it */
{
    int i, n = 0;
    for (i = 0; i < g_ntext; i++) {
        const text_item *it = &g_text[i];
        int fh = it->fo->d ? it->fo->d[8] : 10;
        if (it->x < x1 && it->x + 400 > x0 && it->y < y1 && it->y + fh > y0 && it->x >= x0 && it->y >= y0 && it->y + fh <= y1) continue;
        g_text[n++] = g_text[i];
    }
    g_ntext = n;
}
static void raster_text(const font *fo, int x, int y, const char *t, const uint8_t (*pal)[3], int remap1)
{
    int fh, key;
    if (!fo->d) return;
    fh = fo->d[8]; key = fo->d[12];
    for (; *t; t++) {
        int c = (unsigned char)*t & 127, gx, gy, gw;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        if (o + 4 > (uint32_t)fo->len) { x += 4; continue; }
        gw = fo->d[o] | fo->d[o + 1] << 8;
        for (gy = 0; gy < fh; gy++)
            for (gx = 0; gx < gw; gx++) {
                size_t si = o + 4 + (size_t)gy * (size_t)gw + (size_t)gx;
                int px = x + gx, py = y + gy;
                uint8_t v;
                if (si >= (size_t)fo->len || px < 0 || py < 0 || px >= W || py >= H) continue;
                v = fo->d[si];
                if (v == key) continue;
                if (remap1 >= 0 && v == 1) v = (uint8_t)remap1;
                memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, pal[v], 3);
            }
        x += gw;
    }
}
static void draw_text(const font *fo, int x, int y, const char *t, const uint8_t (*pal)[3], int remap1)
{
    if (!g_text_hires) { raster_text(fo, x, y, t, pal, remap1); return; }
    if (g_ntext < 256 && fo->d) {
        text_item *it = &g_text[g_ntext++];
        int k;
        it->fo = fo; it->x = x; it->y = y; it->remap1 = remap1; it->pal = pal; it->bitmap = 0;
        snprintf(it->t, sizeof it->t, "%s", t);
        it->palsum = 0;
        for (k = 0; k < 256; k++) it->palsum = it->palsum * 31u + (uint32_t)(pal[k][0] | pal[k][1] << 8 | pal[k][2] << 16);
    }
}

/* Scale3x of an RGBA image (pixels compared exactly) */
static void scale3x(const uint32_t *in, int w, int h, uint32_t *out)
{
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
#define P(xx, yy) in[((yy) < 0 ? 0 : (yy) >= h ? h - 1 : (yy)) * w + ((xx) < 0 ? 0 : (xx) >= w ? w - 1 : (xx))]
            uint32_t A = P(x - 1, y - 1), B = P(x, y - 1), C = P(x + 1, y - 1), D = P(x - 1, y), E = P(x, y), F = P(x + 1, y),
                     G = P(x - 1, y + 1), H2 = P(x, y + 1), I = P(x + 1, y + 1), o[9];
#undef P
            if (B != H2 && D != F) {
                o[0] = D == B ? D : E;
                o[1] = (D == B && E != C) || (B == F && E != A) ? B : E;
                o[2] = B == F ? F : E;
                o[3] = (D == B && E != G) || (D == H2 && E != A) ? D : E;
                o[4] = E;
                o[5] = (B == F && E != I) || (H2 == F && E != C) ? F : E;
                o[6] = D == H2 ? D : E;
                o[7] = (D == H2 && E != I) || (H2 == F && E != G) ? H2 : E;
                o[8] = H2 == F ? F : E;
            } else { int k; for (k = 0; k < 9; k++) o[k] = E; }
            {
                int k;
                for (k = 0; k < 9; k++) out[(y * 3 + k / 3) * (w * 3) + x * 3 + k % 3] = o[k];
            }
        }
}
typedef struct { const font *fo; int c, remap1; uint32_t palsum; SDL_Texture *tex; int w, h; } glyph_tex;
static glyph_tex g_gcache[1024];
static int g_ngcache;
static SDL_Texture *glyph_texture(SDL_Renderer *rd, const text_item *it, int c, int *gw_out)
{
    const font *fo = it->fo;
    int fh = fo->d[8], key = fo->d[12], gw, i, gx, gy;
    uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
    uint32_t *src, *dst;
    glyph_tex *g;
    if (o + 4 > (uint32_t)fo->len) { *gw_out = 4; return NULL; }
    gw = fo->d[o] | fo->d[o + 1] << 8;
    *gw_out = gw;
    for (i = 0; i < g_ngcache; i++) {
        g = &g_gcache[i];
        if (g->fo == fo && g->c == c && g->remap1 == it->remap1 && g->palsum == it->palsum) return g->tex;
    }
    if (gw <= 0) return NULL;
    if (g_ngcache == 1024) { for (i = 0; i < g_ngcache; i++) SDL_DestroyTexture(g_gcache[i].tex); g_ngcache = 0; }
    src = calloc((size_t)gw * (size_t)fh, 4); dst = calloc((size_t)gw * (size_t)fh * 9, 4);
    if (!src || !dst) { free(src); free(dst); return NULL; }
    for (gy = 0; gy < fh; gy++)
        for (gx = 0; gx < gw; gx++) {
            size_t si = o + 4 + (size_t)gy * (size_t)gw + (size_t)gx;
            uint8_t v = si < (size_t)fo->len ? fo->d[si] : (uint8_t)key;
            if (v == key) continue;
            if (it->remap1 >= 0 && v == 1) v = (uint8_t)it->remap1;
            src[gy * gw + gx] = 0xff000000u | (uint32_t)it->pal[v][2] << 16 | (uint32_t)it->pal[v][1] << 8 | it->pal[v][0];
        }
    /* the Win9x shell's look (default): the bitmap font at its own size, one texel per font pixel, scaled with the
     * 640 x 480 screen by whole pixels - every glyph pixel the same size, as DirectDraw drew it (a 3x texture squeezed
     * into a 2x screen made uneven strokes). MW2_TEXT_SMOOTH=1: Scale3x and linear filtering */
    int smooth = getenv("MW2_TEXT_SMOOTH") != NULL, k3 = smooth ? 3 : 1;
    if (smooth) scale3x(src, gw, fh, dst);
    else memcpy(dst, src, (size_t)gw * (size_t)fh * 4);
    g = &g_gcache[g_ngcache];
    g->tex = SDL_CreateTexture(rd, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, gw * k3, fh * k3);
    if (g->tex) {
        SDL_UpdateTexture(g->tex, NULL, dst, gw * k3 * 4);
        SDL_SetTextureBlendMode(g->tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(g->tex, getenv("MW2_TEXT_SMOOTH") ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
        g->fo = fo; g->c = c; g->remap1 = it->remap1; g->palsum = it->palsum; g->w = gw; g->h = fh;
        g_ngcache++;
    }
    free(src); free(dst);
    return g->tex;
}
/* the menu text as a vector font (user request: cleaner than the bitmap font scaled up by whole pixels): each string
 * in Liberation Sans Bold at the display's physical resolution, its cap height and top taken from the bitmap font's
 * 'H', fitted to the bitmap string's width (letter spacing added, or condensed when wider), in the bitmap font's main
 * ink colour. Strings with the fonts' special glyphs (arrows, < 32) keep the bitmap font. MW2_BITMAP_TEXT=1: the
 * original bitmap font throughout */
typedef struct { const font *fo; char t[96]; uint8_t rgb[3]; float ps; SDL_Texture *tex; int w, h; float dx, dy; } vec_entry;
static vec_entry g_vcache[256];
static int g_nvcache;
static void font_caps(const font *fo, int *top, int *cap)
{
    static const font *last; static int lt, lc;
    const char *probe = "HEI0";
    int k;
    if (fo == last) { *top = lt; *cap = lc; return; }
    *top = 0; *cap = fo->d[8];
    for (k = 0; probe[k]; k++) {
        int c = probe[k], fh = fo->d[8], key = fo->d[12], gw, x, y, y0 = -1, y1 = -1;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        if (o + 4 > (uint32_t)fo->len) continue;
        gw = fo->d[o] | fo->d[o + 1] << 8;
        for (y = 0; y < fh; y++)
            for (x = 0; x < gw; x++) {
                size_t si = o + 4 + (size_t)y * (size_t)gw + (size_t)x;
                if (si < (size_t)fo->len && fo->d[si] != key) { if (y0 < 0) y0 = y; y1 = y; }
            }
        if (y0 >= 0) { *top = y0; *cap = y1 - y0 + 1; break; }
    }
    last = fo; lt = *top; lc = *cap;
}
static int vec_text(SDL_Renderer *rd, const text_item *it)
{
    const font *fo = it->fo;
    float ps = 1.0f, tw, target, hs = 1.0f, track = 0.0f;
    int top, cap, i, n = (int)strlen(it->t), counts[256], best = -1, w, h, by;
    uint8_t rgb[3];
    vec_entry *e = NULL;
    if (!ttext_available() || getenv("MW2_BITMAP_TEXT") || n == 0) return 0;
    for (i = 0; i < n; i++) if ((unsigned char)it->t[i] < 32 || (unsigned char)it->t[i] > 126) return 0;
    {   /* the physical pixels per 640x480 unit */
        int ow = 0, oh = 0, lw = 0, lh = 0;
        SDL_RendererLogicalPresentation m = SDL_LOGICAL_PRESENTATION_DISABLED;
        SDL_GetRenderOutputSize(rd, &ow, &oh);
        SDL_GetRenderLogicalPresentation(rd, &lw, &lh, &m);
        if (m != SDL_LOGICAL_PRESENTATION_DISABLED && lw > 0 && lh > 0) { float a = (float)ow / (float)lw, b = (float)oh / (float)lh; ps = a < b ? a : b; }
        if (m == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE && ps >= 1.0f) ps = floorf(ps);
    }
    /* the ink colour: the most used palette index in the string's glyphs */
    memset(counts, 0, sizeof counts);
    for (i = 0; i < n; i++) {
        int c = (unsigned char)it->t[i], fh = fo->d[8], key = fo->d[12], gw, j;
        uint32_t o = fo->d[16 + c * 4] | fo->d[17 + c * 4] << 8 | fo->d[18 + c * 4] << 16;
        if (o + 4 > (uint32_t)fo->len) continue;
        gw = fo->d[o] | fo->d[o + 1] << 8;
        for (j = 0; j < gw * fh; j++) {
            size_t si = o + 4 + (size_t)j;
            int v;
            if (si >= (size_t)fo->len || fo->d[si] == key) continue;
            v = fo->d[si];
            if (it->remap1 >= 0 && v == 1) v = it->remap1;
            counts[v]++;
        }
    }
    for (i = 0; i < 256; i++) if (counts[i] && (best < 0 || counts[i] > counts[best])) best = i;
    if (best < 0) return 1;   /* spaces only */
    rgb[0] = it->pal[best][0]; rgb[1] = it->pal[best][1]; rgb[2] = it->pal[best][2];
    for (i = 0; i < g_nvcache; i++) {
        vec_entry *c = &g_vcache[i];
        if (c->fo == fo && c->ps == ps && !memcmp(c->rgb, rgb, 3) && !strcmp(c->t, it->t)) { e = c; break; }
    }
    if (!e) {
        uint8_t *img;
        uint32_t *rgba;
        font_caps(fo, &top, &cap);
        tw = ttext_width(it->t, (float)cap * ps, 1.0f);
        target = (float)text_width(fo, it->t) * ps;
        if (tw > target) { hs = target / tw; if (hs < 0.72f) hs = 0.72f; }
        else if (n > 1) track = (target - tw) / (float)n;
        if (track > (float)cap * ps * 0.6f) track = (float)cap * ps * 0.6f;
        if (!(img = ttext_render_track(it->t, (float)cap * ps, hs, track, &w, &h, &by))) return 0;
        if (g_nvcache == 256) { for (i = 0; i < g_nvcache; i++) SDL_DestroyTexture(g_vcache[i].tex); g_nvcache = 0; }
        e = &g_vcache[g_nvcache];
        e->tex = NULL;
        if ((rgba = malloc((size_t)w * (size_t)h * 4))) {
            for (i = 0; i < w * h; i++) rgba[i] = (uint32_t)img[i] << 24 | (uint32_t)rgb[2] << 16 | (uint32_t)rgb[1] << 8 | rgb[0];
            if ((e->tex = SDL_CreateTexture(rd, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h))) {
                SDL_UpdateTexture(e->tex, NULL, rgba, w * 4);
                SDL_SetTextureBlendMode(e->tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(e->tex, SDL_SCALEMODE_LINEAR);
            }
            free(rgba);
        }
        free(img);
        if (!e->tex) return 0;
        e->fo = fo; snprintf(e->t, sizeof e->t, "%s", it->t); memcpy(e->rgb, rgb, 3); e->ps = ps; e->w = w; e->h = h;
        e->dx = -1.0f / ps;                                         /* the renderer's 1-pixel left margin */
        e->dy = (float)top - ((float)by - (float)cap * ps) / ps;    /* its cap top on the bitmap font's */
        g_nvcache++;
    }
    {
        SDL_FRect dr = {(float)it->x + e->dx, (float)it->y + e->dy, (float)e->w / ps, (float)e->h / ps};
        SDL_RenderTexture(rd, e->tex, NULL, &dr);
    }
    return 1;
}
static void text_layer_draw(SDL_Renderer *rd)
{
    int i;
    for (i = 0; i < g_ntext; i++) {
        const text_item *it = &g_text[i];
        const char *t;
        float x = (float)it->x;
        int fh = it->fo->d[8];
        if (!it->bitmap && vec_text(rd, it)) continue;
        for (t = it->t; *t; t++) {
            int gw = 4;
            SDL_Texture *tex = glyph_texture(rd, it, (unsigned char)*t & 127, &gw);
            if (tex) { SDL_FRect dr = {x, (float)it->y, (float)gw, (float)fh}; SDL_RenderTexture(rd, tex, NULL, &dr); }
            x += (float)gw;
        }
    }
}

/* ---- images ---- */
static shell_image g_bg; static int g_bg_entry = -999;
static void load_bg(int entry)
{
    uint8_t *e;
    long n;
    if (entry == g_bg_entry) return;
    shell_image_free(&g_bg);
    g_bg_entry = entry;
    if (entry < 0) return;
    n = shdb(&g_db, entry, &e);
    if (n > 0) shell_pcx(e, (size_t)n, &g_bg, NULL);
    free(e);
}
static void draw_bg(void)
{
    int i;
    text_layer_clear();
    if (!g_bg.pix) { memset(g_fb, 0, sizeof g_fb); return; }
    for (i = 0; i < W * H && i < g_bg.w * g_bg.h; i++) memcpy(g_fb + (size_t)i * 3, g_bg.pal[g_bg.pix[i]], 3);
}
static smk *open_smk(const char *name)
{
    char p[700];
    {
        char dn[64];
        snprintf(dn, sizeof dn, "SMK\\%s.SMK", name);
        snprintf(p, sizeof p, "%s", gpath(dn));
    }
    return smk_open_file(p);
}
static void blit_smk(smk *s, int x, int y)
{
    int w = smk_width(s), h = smk_height(s), i, j;
    const uint8_t *px = smk_pixels(s);
    const uint8_t (*pal)[3] = smk_palette(s);
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++) {
            int X = x + i, Y = y + j;
            if (X < 0 || Y < 0 || X >= W || Y >= H) continue;
            memcpy(g_fb + ((size_t)Y * W + (size_t)X) * 3, pal[px[(size_t)j * (size_t)w + (size_t)i]], 3);
        }
}

/* ---- the full-screen videos' look (portcfg videos=, Combat Variables VIDEO; src/vidfx.h). The original player
 * (MW2SHELL FUN_00038c70 0x38d74, GBL FUN_0003c430 0x3c53d) sets the 320x200 mode (13h) and copies each frame 1:1: the
 * VGA double-scans it, the monitor fills its 4:3 tube - each pixel a solid block, no black lines. ORIGINAL keeps the
 * port's 640x480 stretch of that (g_fb, nearest, as before); the other looks are drawn at the renderer's real pixel size
 * (the 4:3 area, at most 1920x1440 - 1600x1200 curved - then scaled by the GPU) into their own texture */
static vidfx *g_vfx;
static SDL_Texture *g_vfx_tx;
static int g_vfx_tw, g_vfx_th;
static int video_look(void)
{
    portcfg pc;
    const char *e = mw2_development_env("MW2_VIDEOS");   /* tests: override the setting */
    int i;
    if (e) for (i = 0; i < PORTCFG_VID_COUNT; i++) if (!strcmp(e, PORTCFG_VID_NAME[i])) return i;
    portcfg_load(NULL, &pc);
    return pc.videos >= 0 && pc.videos < PORTCFG_VID_COUNT ? pc.videos : PORTCFG_VID_ORIGINAL;
}
/* the port's video_fit= (gblport.cfg; MW2_VIDEO_FIT overrides it, tests) */
static int video_fit(void)
{
    portcfg pc;
    const char *e = mw2_development_env("MW2_VIDEO_FIT");
    int i;
    if (e) for (i = 0; i < PORTCFG_FIT_COUNT; i++) if (!strcmp(e, PORTCFG_FIT_NAME[i])) return i;
    portcfg_load(NULL, &pc);
    return pc.video_fit >= 0 && pc.video_fit < PORTCFG_FIT_COUNT ? pc.video_fit : PORTCFG_FIT_43;
}
/* the frame in the look, in g_vfx_tx (drawn over the whole 640x480 logical screen); NULL: draw g_fb (ORIGINAL) */
static SDL_Texture *video_fx_texture(SDL_Renderer *rd, int look, smk *s)
{
    float sx = 1.0f, sy = 1.0f;
    int ow, oh, maxh = look == PORTCFG_VID_CRT_CURVED ? 1200 : 1440, pitch;
    void *px;
    if (!rd || look == PORTCFG_VID_ORIGINAL || smk_width(s) > W || smk_height(s) > H) return NULL;
    gbl_render_scale(rd, &sx, &sy);
    ow = (int)lroundf((float)W * sx); oh = (int)lroundf((float)H * sy);
    if (oh > maxh) { ow = ow * maxh / oh; oh = maxh; }
    if (ow < W || oh < H) { ow = W; oh = H; }
    if (!g_vfx && !(g_vfx = vidfx_new())) return NULL;
    if (!g_vfx_tx || g_vfx_tw != ow || g_vfx_th != oh) {
        if (g_vfx_tx) SDL_DestroyTexture(g_vfx_tx);
        g_vfx_tx = SDL_CreateTexture(rd, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, ow, oh);
        if (!g_vfx_tx) return NULL;
        SDL_SetTextureScaleMode(g_vfx_tx, SDL_SCALEMODE_LINEAR);   /* 1:1 unless capped */
        g_vfx_tw = ow; g_vfx_th = oh;
    }
    if (!SDL_LockTexture(g_vfx_tx, NULL, &px, &pitch)) return NULL;
    vidfx_render(g_vfx, look, smk_pixels(s), smk_width(s), smk_height(s), smk_palette(s), (uint8_t *)px, ow, oh, pitch);
    SDL_UnlockTexture(g_vfx_tx);
    return g_vfx_tx;
}
/* tests: MW2_VIDEO_SHOT=file.ppm writes the clip's last decoded frame in the look at MW2_VIDEO_SHOT_SIZE (WxH, default
 * 1280x960) - headless, where nothing is presented; MW2_VIDEO_FRAMES=n decodes n frames headless */
static void video_fx_shot(int look, smk *s)
{
    const char *path = mw2_development_env("MW2_VIDEO_SHOT"), *sz = mw2_development_env("MW2_VIDEO_SHOT_SIZE");
    int ow = 1280, oh = 960;
    uint8_t *buf;
    vidfx *v;
    FILE *o;
    if (!path || !s) return;
    if (sz && (sscanf(sz, "%dx%d", &ow, &oh) != 2 || ow < W || oh < H || ow > 4096 || oh > 4096)) { ow = 1280; oh = 960; }
    if (!(buf = malloc((size_t)ow * (size_t)oh * 3)) || !(v = vidfx_new())) { free(buf); return; }
    vidfx_render(v, look, smk_pixels(s), smk_width(s), smk_height(s), smk_palette(s), buf, ow, oh, ow * 3);
    if ((o = fopen(path, "wb"))) { fprintf(o, "P6\n%d %d\n255\n", ow, oh); fwrite(buf, 1, (size_t)ow * (size_t)oh * 3, o); fclose(o); }
    vidfx_free(v); free(buf);
}
static int video_headless_frames(int dflt) { const char *e = mw2_development_env("MW2_VIDEO_FRAMES"); return e && atoi(e) > 0 ? atoi(e) : dflt; }
static int mission_record(const char *scen, const char *suffix, prj_record *r);
static SDL_Window *g_win;

/* the chosen look's files (gbl's looks DOS / ENHANCED / TITANIUM, Combat Variables RENDERER; gblport.cfg renderer=, held
 * in portcfg as renderer + texset - portcfg_gbl_look), falling back to ENHANCED when that renderer's files are missing and
 * to the original textures when TITANIUM can't be had (no titanium/ folder) */
static struct { char models[PORTCFG_PATH], textures[PORTCFG_PATH], kind[16], sky[PORTCFG_PATH], fog[PORTCFG_PATH]; int ed, tx; } g_edf;
static void edition_files(void)
{
    char kind[PORTCFG_PATH], m[PORTCFG_PATH], t[PORTCFG_PATH], s[PORTCFG_PATH], f[PORTCFG_PATH];
    g_edf.ed = g_cfg.renderer;
    if (portcfg_edition(&g_cfg, g_edf.ed, m, t, kind, s, f) != 0) g_edf.ed = PORTCFG_ED_ENHANCED;
    g_edf.tx = portcfg_texset_ok(&g_cfg, g_edf.ed, g_cfg.texset) ? g_cfg.texset : PORTCFG_TX_ORIGINAL;
    if (portcfg_look(&g_cfg, g_edf.ed, g_edf.tx, g_edf.models, g_edf.textures, kind, g_edf.sky, g_edf.fog) != 0) {
        g_edf.tx = PORTCFG_TX_ORIGINAL;
        portcfg_look(&g_cfg, g_edf.ed, g_edf.tx, g_edf.models, g_edf.textures, kind, g_edf.sky, g_edf.fog);
    }
    snprintf(g_edf.kind, sizeof g_edf.kind, "%.15s", kind);
}
/* the archive the simulation will use (record ids differ between editions): MW2_SIM_PRJ (tests), else the edition's */
static const char *sim_archive(void)
{
    const char *e = mw2_development_env("MW2_SIM_PRJ");
    if (e) return e;
    edition_files();
    return g_edf.models[0] ? g_edf.models : gpath("MW2.PRJ");
}

static void setenv_or_unset(const char *k, const char *v) { if (v && v[0]) setenv(k, v, 1); else unsetenv(k); }

/* the simulation's exit: 42 = the in-game MAIN MENU's Flee to Windows (MW2.DLL 0x100642e0) - the game ends there */
static void sim_returned(int rc)
{
#ifdef _WIN32
    int code = rc;
#else
    int code = rc != -1 && WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
    if (code == 42) { printf("launch: fled to Windows\n"); SDL_Quit(); exit(0); }
}

/* the simulation's command line: MW2_SIM if set (tests), else this executable with --sim and the look's archives; the
 * child's paths and look go in its environment */
static void sim_command(char *line, size_t n, const char *scen, const char *save)
{
    const char *cmd = mw2_development_env("MW2_SIM");
    setenv("MW2_INSTALL_DIR", save, 1);   /* (the only place the child gets its paths) */
    if (g_cfg.cd[0]) {
        size_t k = strlen(g_cfg.cd);
        if (k > 4 && strcasecmp(g_cfg.cd + k - 4, ".iso") == 0) setenv("MW2_CD_IMAGE", g_cfg.cd, 1); else setenv("MW2_CD_DIR", g_cfg.cd, 1);
    }
    edition_files();
    /* the look decides the sky file and the fog (ENHANCED: the Titanium SKYGND.PAR's fog; TITANIUM: its sky file) */
    setenv_or_unset("MW2_SKYGND", g_edf.sky);
    setenv_or_unset("MW2_SKYGND_FOG", g_edf.fog);
    setenv("MW2_EDITION", PORTCFG_ED_NAME[g_edf.ed], 1);
    setenv("MW2_TEXTURES", PORTCFG_TX_NAME[g_edf.tx], 1);
    if (g_cfg.music[0] && !getenv("MW2_MUSIC_DIR")) setenv("MW2_MUSIC_DIR", g_cfg.music, 1);
    if (cmd) snprintf(line, n, cmd, scen);
    else {
        snprintf(line, n, "\"%s\" --sim \"%s\" \"%s\" %s @ %s", g_exe_path, g_edf.models, g_edf.textures, g_edf.kind, scen);
    }
}

#ifndef _WIN32
static int sim_run(const char *test_command, char *scene)
{
    if (mw2_development_env("MW2_SIM")) return system(test_command);
    char *const args[] = {g_exe_path, "--sim", g_edf.models, g_edf.textures, g_edf.kind, "@", scene, NULL};
    pid_t child, waited;
    int status;
    const int error = posix_spawn(&child, g_exe_path, NULL, NULL, args, environ);
    if (error != 0) {
        fprintf(stderr, "gbl: could not start %s: %s\n", g_exe_path, strerror(error));
        return -1;
    }
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    return waited < 0 ? -1 : status;
}
#endif
/* ---- per-mission records: <first 4 letters><suffix> (BRF1 briefing, BRF2 star setup SDSC / SUPS, DBFS / DBFF
 * aftermath after success / failure); ORDR text read into lines */
static int mission_record(const char *scen, const char *suffix, prj_record *r)
{
    char err[256], path[700], rec[16];
    prj_archive *a;
    int i, rc = -1;
    snprintf(path, sizeof path, "%s", gpath("MW2.PRJ"));
    snprintf(rec, sizeof rec, "%.4s%s", scen, suffix);
    for (i = 0; rec[i]; i++) if (rec[i] >= 'a' && rec[i] <= 'z') rec[i] = (char)(rec[i] - 32);
    if ((a = prj_open(path, err, sizeof err))) { rc = prj_read_named(a, "BWD", rec, r) == PRJ_OK ? 0 : -1; prj_close(a); }
    return rc;
}
static const uint8_t *chunk_find(const prj_record *r, const char *tag, uint32_t *len)
{
    size_t o = 12;
    while (o + 8 <= r->size) {
        uint32_t sz = r->data[o + 4] | r->data[o + 5] << 8 | r->data[o + 6] << 16 | (uint32_t)r->data[o + 7] << 24;
        if (memcmp(r->data + o, tag, 4) == 0) { *len = sz - 8; return r->data + o + 8; }
        if (sz < 8) break;
        o += sz;
    }
    return NULL;
}
static uint32_t rd32le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* the engine table (0x7f6cc, 79 x {rating, mass x 100, manufacturer}: ratings 10..400 in steps of 5); the ENGINE page's
 * "Manufactur" line is the entry of the design's engine (0x2bf80: object +0x24 -> the index, + 10000 for an XL -> % 10000) */
static const char *const ENGINE_MAKER[79] = {
    "Omni", "GM", "Pitban", "Omni", "Nissan", "VOX", "GM", "GM", "DAV", "VOX", "Leenex", "Nissan", "Omni", "GM",
    "VOX", "DAV", "DAV", "Nissan", "Hermes", "DAV", "GM", "GM", "GM", "Vlar", "Magna", "Hermes", "Leenex", "Omni",
    "GM", "GM", "LTV", "VOX", "DAV", "Omni", "GM", "GM", "DAV", "Nissan", "Nissan", "Vlar", "GM", "Core Tex", "DAV",
    "VOX", "Leenex", "GM", "Pitban", "Magna", "Magna", "Strand", "Magna", "Vlar", "GM", "Core Tex", "VOX", "Pitban",
    "Omni", "GM", "Vlar", "GM", "Magna", "GM", "Pitban", "VOX", "VOX", "Leenex", "VOX", "Vlar", "Magna", "LTV",
    "Hermes", "Hermes", "Magna", "GM", "GM", "LTV", "Magna", "Hermes", "LTV"};
static const char *engine_maker(int rating) { int i = (rating - 10) / 5; return ENGINE_MAKER[i < 0 ? 0 : i > 78 ? 78 : i]; }
/* the component table (BattleTech construction, Clan technology): matches the original's panel for the retail designs
 * (Mad Dog: engine 300 XL 9.5, gyro 3, cockpit 3, heat sinks 12 (24) 2, internal Std 6, armour Ferro 8.5, weapons 26, ammo 2) */
static double engine_std_tons(int r)
{
    static const double T[] = {   /* standard fusion engine, ratings 10..400 step 5 */
        0.5,0.5,0.5,0.5,1,1,1,1,1.5,1.5,1.5,2,2,2,2.5,2.5,3,3,3,3.5,3.5,4,4,4,4.5,4.5,5,5,5.5,5.5,6,6,6,7,7,7.5,7.5,8,8.5,8.5,
        9,8.5,10,10,10.5,11,11.5,12,12.5,13,13.5,14,14.5,15.5,16,16.5,17.5,18,19,19.5,20.5,21.5,22.5,23.5,24,25.5,27,28.5,29.5,31.5,
        33,34.5,36.5,38.5,41,43.5,46,49,52.5};   /* MW2SHELL table 0x7f6cc {rating, tons x 100, name}: 215 -> 8.5, 330 -> 24 as stored */
    int k = r / 5 - 2;
    if (k < 0) k = 0;
    if (k >= (int)(sizeof T / sizeof T[0])) k = (int)(sizeof T / sizeof T[0]) - 1;
    return T[k];
}
/* armour tons as MW2SHELL (0x314a4): points x 100 / 16 (/ 19.2 Ferro) truncated, then to the NEAREST half ton */
static double armor_tons(int pts, int ferro)
{
    int x = (int)(pts * (ferro ? 1 / 19.2 : 0.0625) * 100.0);
    return ((2 * x + 50) / 100) * 0.5;
}
static int masc_tons(int tonnage) { return (tonnage * 4 + 50) / 100; }   /* 0x31661: tons / 25 rounded half up (tons and slots) */
typedef struct { double engine, gyro, cockpit, sinks, jets, internal, armor, weapons, ammo, equip, used; int rating, xl, nsinks, dissip, njets, endo, ferro, dbl; } mek_mass;
static void mek_masses(const mek_def *d, mek_mass *m)
{
    char nb[64];
    int k, sl, pts = 0;
    memset(m, 0, sizeof *m);
    m->rating = (int)(d->walk_mp * d->tonnage);
    for (k = 0; k < MEK_LOC_COUNT; k++) {
        pts += (int)(d->loc[k].armor + d->loc[k].rear_armor);
        for (sl = 0; sl < d->loc[k].slot_count && sl < MEK_SLOTS; sl++) {
            const char *n;
            if (!d->loc[k].slots[sl]) continue;
            n = mek_item_name(d->loc[k].slots[sl], nb, sizeof nb);
            if ((k == MEK_RT || k == MEK_LT) && strcmp(n, "Engine") == 0) m->xl = 1;
            if (strstr(n, "Ferro")) m->ferro = 1;
            if (strstr(n, "Endo")) m->endo = 1;
        }
    }
    m->engine = m->xl ? engine_std_tons(m->rating) / 2.0 : engine_std_tons(m->rating);   /* XL: exactly half (quarter tons) */
    m->gyro = ceil(m->rating / 100.0);
    m->cockpit = 3;
    /* heat sinks (MW2SHELL load, FUN_00030db0): double when any 6001 slot is present; else double only when the design
     * is over its mass with single sinks, the extra sinks weigh 10 t or more and the count is even; else single */
    m->dissip = (int)d->heat_sinking;
    m->dbl = 0;
    for (k = 0; k < MEK_LOC_COUNT && !m->dbl; k++)
        for (sl = 0; sl < d->loc[k].slot_count && sl < MEK_SLOTS; sl++) if (d->loc[k].slots[sl] == 6001) { m->dbl = 1; break; }
    m->nsinks = m->dbl ? m->dissip / 2 : m->dissip;
    m->sinks = m->nsinks > 10 ? m->nsinks - 10 : 0;
    m->njets = (int)d->jump_mp;
    m->jets = m->njets * (d->tonnage <= 55 ? 0.5 : d->tonnage <= 85 ? 1.0 : 2.0);
    m->internal = m->endo ? d->tonnage / 20.0 : d->tonnage / 10.0;   /* exact, as the shell */
    m->armor = armor_tons(pts, m->ferro);
    for (k = 0; k < d->item_count; k++) {   /* (gl_masses, gbl_lab.c, redoes the weapons, equipment and sinks GBL's way) */
        int w = (int)(d->items[k].id / 100);
        if (d->items[k].id >= 5000 || w >= mek_weapon_table_count()) continue;
        if (w == 29) m->equip += mek_weapon_table()[w].weight_x100 / 100.0;   /* the anti-missile system: equipment (ASSUMED) */
        else m->weapons += mek_weapon_table()[w].weight_x100 / 100.0;
    }
    m->ammo = d->link_count;
    m->used = m->engine + m->gyro + m->cockpit + m->sinks + m->jets + m->internal + m->armor + m->weapons + m->ammo + m->equip;
    if (!m->dbl && m->used > d->tonnage + 1e-9 && m->sinks >= 10 && m->dissip % 2 == 0) {
        m->dbl = 1; m->nsinks = m->dissip / 2; m->sinks = m->nsinks > 10 ? m->nsinks - 10 : 0;
        m->used = m->engine + m->gyro + m->cockpit + m->sinks + m->jets + m->internal + m->armor + m->weapons + m->ammo + m->equip;
    }
}
static int load_mek(const char *loadout, mek_def *d)
{
    char err[256], up[16];
    prj_archive *a;
    int k, rc;
    snprintf(up, sizeof up, "%s", loadout);
    for (k = 0; up[k]; k++) if (up[k] >= 'a' && up[k] <= 'z') up[k] = (char)(up[k] - 32);
    a = prj_open(gpath("MW2.PRJ"), err, sizeof err);
    /* DOS shell 0x34b30 reads stock designs from the archive and other designs from loose files. */
    rc = mek_load(a, up, d, k >= 8 && !strncmp(up + 5, "STD", 3) ? MEK_ARCHIVE_ONLY : MEK_LOOSE_ONLY);
    if (a) prj_close(a);
    return rc;
}

/* ==== the Mech Lab editor (CUSTOMIZE): laid out from DOS captures (docs/reference/dos_customize_*.png).
 * A working copy of the design plus a pool of unassigned critical slots (one entry per slot). Clan rules:
 * engine rating = walk MP x tonnage (FASTER / SLOWER), rating / 25 heat sinks inside the engine (no slots), the first 10
 * sinks free; double heat sinks 2 slots; jump jets 1 slot each (at most walk MP); XL engine 2 slots in each side torso;
 * Endo-steel 7 slots (half the internal mass); Ferro-fibrous 7 slots (19.2 points a ton, else 16); armour bought in half
 * tons, at most 9 in the head and twice the internal structure elsewhere; weapons their table's slots; ammo 1 slot a ton;
 * MASC tonnage / 25 tons and slots (ASSUMED Clan figures). Slot ids as in the MEK data (equipment base + instance / side). */
typedef struct {
    mek_def  d;
    int      halftons;            /* armour bought, half tons */
    int      armor_capacity;      /* DOS loads the installed total, then recalculates on mass/type changes */
    uint16_t pool[128];
    int      npool;
    int      page;                /* 0 engine, 3 heat sinks, 4 jump jets, 5 internal, 6 armor, 7 weapons, 8 ammo, 9 equipment, 10 criticals */
    int      selected_loc, sel_fit, sel_table, sel_pool;
    int      rating;              /* engine table rating, which may not divide evenly by tonnage */
    int      masc;                /* tons */
    int      dbl;                 /* double heat sinks (else single: 1 slot, dissipation 1 each) */
    int      external_sinks;      /* DOS also counts sinks with no corresponding criticals in the design */
} medit;
/* MW2SHELL's location names (0x7f57c), used by index as they stand: 1 Right Torso, 3 Left Torso, 4 Right Arm, 5 Left Arm,
 * 6 Right Leg, 7 Left Leg (the engine's "... Selected" list agrees). mek.h's MEK_RT / MEK_LT etc. name the other way round. */
static const char *ARMOR_NAME[8] = {"Head", "Right Torso", "Center Torso", "Left Torso", "Right Arm", "Left Arm", "Right Leg", "Left Leg"};
static const int INTERNAL_ORDER[8] = {0, 1, 2, 3, 4, 5, 6, 7};   /* as the Armor page (DOS) */
static const char *LOC_NAME[8] = {"Head", "Right Torso", "Center Torso", "Left Torso", "Right Arm", "Left Arm", "Right Leg", "Left Leg"};

static int ed_count(const medit *e, uint16_t id)   /* slots holding id, placed or pooled */
{
    int n = 0, l, k;
    for (l = 0; l < MEK_LOC_COUNT; l++) for (k = 0; k < e->d.loc[l].slot_count; k++) if (e->d.loc[l].slots[k] == id) n++;
    for (k = 0; k < e->npool; k++) if (e->pool[k] == id) n++;
    return n;
}
static int ed_has_base(const medit *e, int base)   /* any slot with an id in base+1 .. base+49 */
{
    int k;
    for (k = 1; k < 50; k++) if (ed_count(e, (uint16_t)(base + k))) return 1;
    return 0;
}
static void ed_pool_add(medit *e, uint16_t id, int n) { while (n-- > 0 && e->npool < 128) e->pool[e->npool++] = id; }
static int ed_remove(medit *e, uint16_t id, int n)   /* n slots of id: the pool first, then the 'Mech; returns how many */
{
    int k, l, done = 0;
    for (k = e->npool - 1; k >= 0 && done < n; k--) if (e->pool[k] == id) { memmove(e->pool + k, e->pool + k + 1, (size_t)(e->npool - k - 1) * 2); e->npool--; done++; }
    for (l = MEK_LOC_COUNT - 1; l >= 0 && done < n; l--) for (k = e->d.loc[l].slot_count - 1; k >= 0 && done < n; k--) if (e->d.loc[l].slots[k] == id) { e->d.loc[l].slots[k] = 0; done++; }
    return done;
}
static int ed_is_xl(const medit *e)
{
    int k;
    for (k = 0; k < e->d.loc[MEK_RT].slot_count; k++) if (e->d.loc[MEK_RT].slots[k] == 5850) return 1;
    return 0;
}

static void ed_unplace_all(medit *e, uint16_t id)
{
    int count = 0;
    for (int l = 0; l < MEK_LOC_COUNT; l++) {
        mek_loc *loc = &e->d.loc[l];
        for (int k = 0; k < loc->slot_count; k++)
            if (loc->slots[k] == id) {
                loc->slots[k] = 0;
                count++;
            }
    }
    ed_pool_add(e, id, count);
}

static void ed_toggle_xl(medit *e)
{
    static const int sides[] = {MEK_LT, MEK_RT};
    const int xl = ed_is_xl(e);
    for (int sd = 0; sd < 2; sd++) {
        mek_loc *loc = &e->d.loc[sides[sd]];
        if (xl) {
            for (int k = 0; k < loc->slot_count; k++)
                if (loc->slots[k] == 5850) loc->slots[k] = 0;
            continue;
        }
        for (int k = 0; k < 2 && k < loc->slot_count; k++) {
            const uint16_t item = loc->slots[k];
            /* DOS (0x31510) unassigns the whole item, including copies in
             * other locations, then reserves the XL engine's criticals. */
            if (item && item != 5850) ed_unplace_all(e, item);
            loc->slots[k] = 5850;
        }
    }
}

static int ed_external_sinks(const medit *e)
{
    const int per = e->dbl ? 2 : 1;
    const int need = (int)e->d.heat_sinking / per - e->rating / 25;
    return need > 0 ? need : 0;
}

static void ed_sync_sinks(medit *e)
{
    /* FASTER/SLOWER and ADD/DELETE only touch the change in the DOS count
     * (0xabe88). Stock designs such as Raven omit pre-existing criticals. */
    const int need = ed_external_sinks(e), per = e->dbl ? 2 : 1;
    for (int k = e->external_sinks; k > need; k--) ed_remove(e, (uint16_t)(6000 + k), 9);
    for (int k = e->external_sinks + 1; k <= need; k++) ed_pool_add(e, (uint16_t)(6000 + k), per);
    e->external_sinks = need;
}

static void ed_del_jump_jet(medit *e)
{
    /* DOS deletes the count's numbered jet, even with gaps in the design
     * (0x31bd0 and the engine's speed callbacks). */
    if (!e->d.jump_mp) return;
    ed_remove(e, (uint16_t)(7000 + e->d.jump_mp), 99);
    e->d.jump_mp--;
}

static void ed_adjust_engine_speed(medit *e, int step)
{
    const int64_t proposed = ((int64_t)e->d.walk_mp + step) * e->d.tonnage;
    if (proposed < 10 || proposed > 400) return;
    /* FASTER/SLOWER (0x30e50 / 0x311b0) select the lower 5-point
     * table entry, then derive walk and jump limits from that engine. */
    e->rating = (int)(proposed - proposed % 5);
    e->d.walk_mp = (uint32_t)e->rating / e->d.tonnage;
    ed_sync_sinks(e);
    while (e->d.jump_mp > e->d.walk_mp) ed_del_jump_jet(e);
}

static void ed_toggle_sink_type(medit *e)
{
    /* Changing type unassigns every external sink (0x32170). */
    const int count = (int)e->d.heat_sinking / (e->dbl ? 2 : 1);
    for (int k = 1; k <= e->external_sinks; k++) ed_remove(e, (uint16_t)(6000 + k), 9);
    e->dbl = !e->dbl;
    const int per = e->dbl ? 2 : 1;
    e->d.heat_sinking = (uint32_t)(count * per);
    for (int k = 1; k <= e->external_sinks; k++) ed_pool_add(e, (uint16_t)(6000 + k), per);
}
static int ed_armor_alloc(const medit *e)
{
    int l, n = 0;
    for (l = 0; l < MEK_LOC_COUNT; l++) n += (int)(e->d.loc[l].armor + e->d.loc[l].rear_armor);
    return n;
}
static int ed_ferro(const medit *e) { return ed_has_base(e, 9000); }
static int ed_endo(const medit *e) { return ed_has_base(e, 8000); }
static void ed_update_armor_capacity(medit *e)   /* 0x2f8b0: recompute the budget and trim front, then rear, round-robin. */
{
    static int at;
    int alloc = ed_armor_alloc(e);
    e->armor_capacity = (e->halftons * (ed_ferro(e) ? 960 : 800) + 49) / 100;
    while (alloc > e->armor_capacity) {
        mek_loc *L = &e->d.loc[at];
        if (L->armor > 0) { L->armor--; alloc--; }
        if (alloc <= e->armor_capacity) break;
        if (L->rear_armor > 0) { L->rear_armor--; alloc--; }
        if (++at > 7) at = 0;
    }
}
static int ed_loc_max(const medit *e, int l) { return l == MEK_HEAD ? 9 : 2 * (int)e->d.loc[l].internal; }
static int ed_ammo_link(const mek_def *d, uint32_t token)
{
    for (int k = d->item_count; k < d->item_count + d->link_count; k++)
        if (d->items[k].id == token) return k;
    return -1;
}

/* Keep a separate token per bin in the editor. The DOS save path at
 * 0x389c3 then numbers the file's links consecutively within each type. */
static uint16_t ed_ammo_token(const medit *e, uint32_t wid)
{
    unsigned token = 10001 + (wid / 100) * 100;
    while (ed_ammo_link(&e->d, token) >= 0 || ed_count(e, (uint16_t)token))
        token++;
    return (uint16_t)token;
}

/* Earlier custom variants could store the same token for every bin of a
 * weapon. Preserve the first slot and assign later occurrences in order. */
static void ed_split_ammo_tokens(medit *e)
{
    mek_def *d = &e->d;
    for (int k = d->item_count; k < d->item_count + d->link_count; k++) {
        const uint32_t token = d->items[k].id;
        const int32_t wid = d->items[k].linked_id;
        if (token < 10000 || token > UINT16_MAX || ed_ammo_link(d, token) == k || wid <= 0 || wid >= 5000)
            continue;
        const uint16_t replacement = ed_ammo_token(e, (uint32_t)wid);
        int seen = 0;
        d->items[k].id = replacement;
        for (int l = 0; l < MEK_LOC_COUNT && seen < 2; l++)
            for (int slot = 0; slot < d->loc[l].slot_count; slot++)
                if (d->loc[l].slots[slot] == token && ++seen == 2) {
                    d->loc[l].slots[slot] = replacement;
                    break;
                }
    }
}

static void ed_renumber_ammo_links(mek_def *d)
{
    uint32_t old[MEK_MAX_ITEMS];
    for (int k = d->item_count; k < d->item_count + d->link_count; k++) {
        const int wid = d->items[k].linked_id;
        old[k] = d->items[k].id;
        if (wid <= 0 || wid >= 5000) continue;
        uint32_t token = 10001u + (uint32_t)(wid / 100) * 100u;
        for (int j = d->item_count; j < k; j++)
            if (d->items[j].linked_id > 0 && d->items[j].linked_id / 100 == wid / 100) token++;
        d->items[k].id = token;
    }
    for (int l = 0; l < MEK_LOC_COUNT; l++)
        for (int slot = 0; slot < d->loc[l].slot_count; slot++) {
            const uint16_t token = d->loc[l].slots[slot];
            if (token < 10000) continue;
            for (int k = d->item_count; k < d->item_count + d->link_count; k++)
                if (old[k] == token) {
                    d->loc[l].slots[slot] = (uint16_t)d->items[k].id;
                    break;
                }
        }
}

static void ed_init(medit *e, const mek_def *d, const mek_mass *mass)
{
    memset(e, 0, sizeof *e);
    e->d = *d;
    ed_split_ammo_tokens(e);
    e->armor_capacity = ed_armor_alloc(e);   /* 0x35290 copies the current allocation during load. */
    e->halftons = (int)(armor_tons(e->armor_capacity, ed_ferro(e)) * 2.0 + 0.5);
    e->sel_fit = e->sel_table = e->sel_pool = -1;
    e->selected_loc = MEK_HEAD;
    if (ed_count(e, 5001)) e->masc = masc_tons((int)e->d.tonnage);
    e->rating = mass->rating;
    if (d->tonnage) e->d.walk_mp = (uint32_t)e->rating / d->tonnage;
    e->dbl = mass->dbl;
    e->external_sinks = ed_external_sinks(e);
}
/* GBL allows 14 weapons, 10 ammo bins per weapon, 25 in all, and 78 unassigned items. */
static int ed_ammo_bins(const medit *e, uint32_t wid)
{
    int k, n = 0;
    for (k = e->d.item_count; k < e->d.item_count + e->d.link_count; k++) if (e->d.items[k].linked_id == (int32_t)wid) n++;
    return n;
}
static void ed_drop_ammo_link(medit *e, int k)
{
    mek_def *d = &e->d;
    const uint16_t token = (uint16_t)d->items[k].id;
    memmove(d->items + k, d->items + k + 1, (size_t)(d->item_count + d->link_count - k - 1) * sizeof d->items[0]);
    d->link_count--;
    ed_remove(e, token, 99);
}

static void ed_del_ammo(medit *e, uint32_t wid)
{
    mek_def *d = &e->d;
    for (int k = d->item_count + d->link_count - 1; k >= d->item_count; k--)
        if (d->items[k].linked_id == (int32_t)wid) {
            ed_drop_ammo_link(e, k);
            return;
        }
}
static int ed_is_later_weapon(uint32_t candidate, uint32_t removed)
{
    return candidate > removed && candidate / 100 == removed / 100;
}

static void ed_del_weapon(medit *e, int item)
{
    mek_def *d = &e->d;
    const uint32_t id = d->items[item].id;
    for (int k = d->item_count + d->link_count - 1; k >= d->item_count; k--)
        if (d->items[k].linked_id == (int32_t)id) ed_drop_ammo_link(e, k);
    ed_remove(e, (uint16_t)id, 99);
    memmove(d->items + item, d->items + item + 1, (size_t)(d->item_count + d->link_count - item - 1) * sizeof d->items[0]);
    d->item_count--;

    /* DOS compacts the numbered instances of the removed weapon type in
     * the weapon list (0x32f50), criticals and unassigned pool (0x2edb0).
     * Ammo tokens stay unique while their owning weapon IDs follow the change. */
    if (id == 0 || id >= 5000) return;
    for (int k = 0; k < d->item_count; k++)
        if (ed_is_later_weapon(d->items[k].id, id)) d->items[k].id--;
    for (int k = d->item_count; k < d->item_count + d->link_count; k++)
        if (ed_is_later_weapon((uint32_t)d->items[k].linked_id, id)) d->items[k].linked_id--;
    for (int l = 0; l < MEK_LOC_COUNT; l++)
        for (int slot = 0; slot < d->loc[l].slot_count; slot++)
            if (ed_is_later_weapon(d->loc[l].slots[slot], id)) d->loc[l].slots[slot]--;
    for (int k = 0; k < e->npool; k++)
        if (ed_is_later_weapon(e->pool[k], id)) e->pool[k]--;
}
static int ed_removable(uint16_t id)   /* items the player may move: not the structure */
{
    return id && !(id >= 5300 && id < 6000 && !(id >= 5400 && id < 5500));
}

static void ed_toggle_masc(medit *e)
{
    /* Each MASC critical has its own number, so DOS (0x33c80) can place
     * them independently and removes all of them when switching it off. */
    if (e->masc) {
        for (int k = 1; k <= e->masc; k++) ed_remove(e, (uint16_t)(5000 + k), 99);
        e->masc = 0;
        return;
    }
    e->masc = masc_tons((int)e->d.tonnage);
    for (int k = 1; k <= e->masc; k++) ed_pool_add(e, (uint16_t)(5000 + k), 1);
}

static int ed_toggle_actuator(medit *e, int arm, int hand)   /* arm: location 4 (right, 5401 / 5451) or 5 (left, 5402 / 5452) */
{   /* 0x300d0 / 0x30186: the lower arm always in slot 2, the hand in slot 3 - whatever is there goes to the unassigned
     * list; the two are independent (removing one leaves the other) */
    mek_loc *l = &e->d.loc[arm];
    uint16_t side = (uint16_t)(arm == 4 ? 1 : 2), want = (uint16_t)((hand ? 5450 : 5400) + side);
    int k, at = hand ? 3 : 2;
    for (k = 0; k < l->slot_count; k++) if (l->slots[k] == want) { l->slots[k] = 0; return 1; }
    if (at >= l->slot_count) return 0;
    if (l->slots[at]) ed_unplace_all(e, l->slots[at]);   /* DOS 0x33c80 removes the item from all locations. */
    l->slots[at] = want;
    return 1;
}
static int ed_has_actuator(const medit *e, int arm, int hand)
{
    uint16_t id = (uint16_t)((hand ? 5450 : 5400) + (arm == 4 ? 1 : 2));
    int k;
    for (k = 0; k < e->d.loc[arm].slot_count; k++) if (e->d.loc[arm].slots[k] == id) return 1;
    return 0;
}
/* Assign the entire pool item to the location's first free slots (0x338b0).
 * Arrow IV may continue into the adjacent section on the same side (0x2ea30).
 * Returns 1 if placed, -1 for insufficient space, -2 for invalid jump jet
 * placement, or -3 for invalid Arrow IV placement. */
static int ed_assign(medit *e, int loc)
{
    int targets[2] = {loc}, target_count = 1;
    int slots_needed = 0, slots_free = 0;
    if (e->sel_pool < 0 || e->sel_pool >= e->npool) return 0;
    const uint16_t id = e->pool[e->sel_pool];
    if (id >= 7000 && id < 8000 && (loc == MEK_HEAD || loc == MEK_RA || loc == MEK_LA)) return -2;
    if (id / 100 == 34) {
        switch (loc) {
        case MEK_RT: targets[1] = MEK_RA; break;
        case MEK_LT: targets[1] = MEK_LA; break;
        case MEK_RA: targets[1] = MEK_RT; break;
        case MEK_LA: targets[1] = MEK_LT; break;
        default: return -3;
        }
        target_count = 2;
    }
    for (int k = 0; k < e->npool; k++)
        if (e->pool[k] == id) slots_needed++;
    if (id >= 10000) slots_needed = 1;
    for (int t = 0; t < target_count; t++) {
        const mek_loc *section = &e->d.loc[targets[t]];
        for (int slot = 0; slot < section->slot_count; slot++)
            if (!section->slots[slot]) slots_free++;
    }
    if (slots_free < slots_needed) return -1;
    int remaining = slots_needed;
    for (int t = 0; t < target_count; t++) {
        mek_loc *section = &e->d.loc[targets[t]];
        for (int slot = 0; slot < section->slot_count && remaining; slot++) {
            if (section->slots[slot]) continue;
            section->slots[slot] = id;
            remaining--;
        }
    }
    for (int k = 0; k < e->npool && slots_needed; ) {
        if (e->pool[k] != id) {
            k++;
            continue;
        }
        memmove(e->pool + k, e->pool + k + 1, (size_t)(e->npool - k - 1) * sizeof e->pool[0]);
        e->npool--;
        slots_needed--;
    }
    if (e->sel_pool >= e->npool) e->sel_pool = e->npool - 1;
    return 1;
}
static void ed_unassign(medit *e, int loc, int s)
{
    uint16_t id = e->d.loc[loc].slots[s];
    if (!ed_removable(id) || (id >= 5400 && id < 5500)) return;   /* structure; actuators belong to the EQUIPMENT page */
    ed_unplace_all(e, id);
}
static const int DIAG_ORDER[8] = {4,5,6,7,1,3,2,0};   /* the diagram's pieces: piece p is location p */


/* little-endian fields (MW2DIF.CFG / MW2SND.CFG values) */
static int32_t rd32(const uint8_t *b) { return (int32_t)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24); }
static void wr32(uint8_t *b, int32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }

/* a DATABASE SHP entry's first frame at (x, y) in the screen's palette (the global menu panel is shell image 7 = entry 6,
 * drawn at its top-left: FUN_0003eac0(.., 0xc6, 0x74, 0xf4, 0xf8)) */
static void db_shp(int entry, int x, int y)
{
    uint8_t *e = NULL;
    long n = shdb(&g_db, entry, &e);
    shp_frame fr;
    if (n > 0 && shp_decode(e, (size_t)n, 0, &fr) == 0) {
        int X, Y;
        for (Y = 0; Y < fr.h; Y++)
            for (X = 0; X < fr.w; X++) {
                int px = x + X, py = y + Y;
                if (!fr.mask[Y * fr.w + X] || px < 0 || py < 0 || px >= W || py >= H) continue;
                memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr.pix[Y * fr.w + X]], 3);
            }
        shp_frame_free(&fr);
    }
    free(e);
}

/* ---- Cockpit Controls (FUN_00021f40, the pages in gbl_frame.c; the data and the INPUT.MAP writer in src/cockpitcfg.c):
 * the shared drawing. Background shell image 4 (entry 3) above y 105 (the logo and "COCKPIT CONTROLS"), black below;
 * the two red column rules at x 172 and 477 from y 120 (widgets 0x20110). */
static int cc_colour(int r, int g, int b)
{
    int i, best = 0, bd = 1 << 30;
    for (i = 0; i < 256; i++) { int d = abs(g_bg.pal[i][0] - r) + abs(g_bg.pal[i][1] - g) + abs(g_bg.pal[i][2] - b); if (d < bd) { bd = d; best = i; } }
    return best;
}
static smk *g_cclogo;          /* the amwlogo1 clip at (120,4), as FUN_00021020 plays it on these pages */
static Uint32 g_cclogo_t;
static void cc_frame(int lines)
{
    int x, y;
    draw_bg();
    if (g_cclogo) {
        Uint32 now = SDL_GetTicks();
        if (!g_cclogo_t || now - g_cclogo_t >= (Uint32)smk_frame_ms(g_cclogo)) { smk_next(g_cclogo); g_cclogo_t = now; }
        blit_smk(g_cclogo, 120, 4);
    }
    for (y = 105; y < H; y++) memset(g_fb + (size_t)y * W * 3, 0, (size_t)W * 3);
    text_layer_cull(0, 105, W, H);
    if (lines) {
        int red = cc_colour(255, 16, 24);
        for (y = 120; y <= 470; y++) for (x = 0; x < 2; x++) memcpy(g_fb + ((size_t)y * W + (size_t)(x ? 477 : 172)) * 3, g_bg.pal[red], 3);
    }
}

/* The shell's dialog (FUN_000263d0; the global menu's FLEE TO DOS the same): "line|line#Button|Button". Panel = shell
 * image 6 (DATABASE entry 5) frame 2, 296 x 150 at (172,165); lines centred on x 320 from y 197, 16 apart, in shell font
 * 0x20 (entry 31); n buttons centred on y 276 at x 320 - 30 (n - 1) + 61 k, each frame 0 (frame 1 while pressed) at
 * (x - 26, 263) with its label centred. Enter / Esc take the default button (the last for Yes / No, as FLEE TO DOS's
 * local default 1), a key equal to a label's first letter that button, a click a button. Returns the button. */
static void db_shp_frame(int entry, int frame, int x, int y)
{
    uint8_t *e = NULL;
    long n = shdb(&g_db, entry, &e);
    shp_frame fr;
    if (n > 0 && shp_decode(e, (size_t)n, frame, &fr) == 0) {
        int X, Y;
        for (Y = 0; Y < fr.h; Y++)
            for (X = 0; X < fr.w; X++) {
                int px = x + X, py = y + Y;
                if (!fr.mask[Y * fr.w + X] || px < 0 || py < 0 || px >= W || py >= H) continue;
                memcpy(g_fb + ((size_t)py * W + (size_t)px) * 3, g_bg.pal[fr.pix[Y * fr.w + X]], 3);
            }
        shp_frame_free(&fr);
    }
    free(e);
}
