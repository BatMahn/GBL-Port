/*
 * rb.h - the port's render backend: the small set of drawing operations the world renderer (glr.c), the HUD (hud.c)
 * and the simulation's frame (tools/glview.c) use. One implementation today, rb_gpu.c on SDL3's GPU API (SDL_GPU):
 * Direct3D 12 or Vulkan on Windows, Vulkan on Linux, Metal on macOS. The calls keep OpenGL's model - a current
 * target, viewport, scissor, blend and depth state, textures with their own filtering, whole-buffer uploads, draws
 * that see everything set before them - so a second implementation sits behind the same header: rb_gl12.c on OpenGL
 * 1.2's fixed-function pipeline (the legacy build for older PCs, make ... RB=gl12; chosen when building - docs/
 * RENDERER_GL12.md). Coordinates are OpenGL's: viewport, scissor, blit and read-back rectangles from the
 * target's bottom-left corner; texture rows top first as uploaded.
 *
 * rb_gpu.c records the frame and runs it at rb_present / rb_read_rgb / rb_finish: every upload made before a draw that
 * uses the resource reaches the GPU before that draw (a texture or buffer changed after a draw that used it is
 * uploaded in place, the earlier draw keeping the old contents), the frame's transient vertex data (rb_stream) goes
 * up in one copy, and uniform blocks are pushed only when they change.
 */
#ifndef GBL_RB_H
#define GBL_RB_H

#include <stddef.h>
#include <stdint.h>

struct SDL_Window;

typedef uint32_t rb_tex;   /* 0: none */
typedef uint32_t rb_buf;   /* 0: none (rb_vertex: zeros) */

/* texture filters and wraps: OpenGL's values, so settings written as GL enums read the same */
#define RB_NEAREST                0x2600
#define RB_LINEAR                 0x2601
#define RB_NEAREST_MIPMAP_NEAREST 0x2700
#define RB_LINEAR_MIPMAP_NEAREST  0x2701
#define RB_NEAREST_MIPMAP_LINEAR  0x2702
#define RB_LINEAR_MIPMAP_LINEAR   0x2703
#define RB_REPEAT                 0x2901
#define RB_CLAMP_TO_EDGE          0x812F

enum { RB_BLEND_OFF, RB_BLEND_ALPHA /* SRC_ALPHA, ONE_MINUS_SRC_ALPHA */, RB_BLEND_MUL /* DST_COLOR, ZERO */,
       RB_BLEND_ADD /* ONE, ONE */ };
enum { RB_LESS, RB_LEQUAL };
/* the programs (src/rb_shaders.c): the world (the TITANIUM look / the DOS and ENHANCED looks; _DOSDBG: the DOS one with
 * MW2_DOS_DEBUG's offsets painted) and the HUD. Vertex bindings: the world 0 = 13 floats (pos 3, normal 3, uv 2,
 * colour 3, texsel, edge), 1 = the bounding sphere (4 floats), 2 = the Titanium colour (4 floats); the HUD 0 = x, y,
 * u, v. Uniform slots: the world 0 rb_world_frame, 1 rb_world_draw (both stages); the HUD 0 rb_hud_draw (fragment).
 * Texture units: the world 0 u_tex, 1 u_dos_tab, 2 u_ptab; the HUD 0. Storage buffer (the DOS programs): the layer's
 * vertices; the DOS programs' vertex stage a second one: the polygons' draw-list depths (rb_storage_aux); the lean DOS
 * program's fragment stage a second one: the polygons' records (rb_storage_frag) */
enum { RB_PROG_WORLD, RB_PROG_WORLD_DOS, RB_PROG_HUD, RB_PROG_WORLD_DOSDBG, RB_PROG_WORLD_DOSCLIP, RB_PROG_COUNT };   /* _DOS: the lean
   * DOS fill (each polygon's records made on the CPU, glr.c glr_dos_records); _DOSCLIP: the per-pixel fill, with the
   * paint's 2D clip (what the records leave: lines, the polygons the CPU cannot reproduce, everything off the list) */
/* the GPU backends (gblport.cfg gpu=): AUTO = the platform's first (Windows Direct3D 12, then Vulkan); OPENGL: the
 * RB=gl12 build's (its only one) */
enum { RB_GPU_AUTO, RB_GPU_D3D12, RB_GPU_VULKAN, RB_GPU_METAL, RB_GPU_OPENGL };
#define RB_STREAM 0xffffffffu   /* rb_vertex: the frame's transient data (rb_stream) */

/* Start: a GPU device for the window (NULL: none, off-screen targets only), the backend `pref` if it starts here,
 * else the next; samples > 1: the window's picture multisampled. Says on stdout which backend started. 0 if one did,
 * else -1 with the reason in err */
int  rb_init(struct SDL_Window *win, int pref, int samples, int vsync, char *err, size_t errn);
void rb_quit(void);
const char *rb_backend_name(void);       /* "Direct3D 12", "Vulkan", "Metal", "OpenGL" */
int  rb_backend(void);                   /* RB_GPU_D3D12 / VULKAN / METAL / OPENGL */
/* the SDL_WindowFlags the backend's window needs (OpenGL: SDL_WINDOW_OPENGL, with its pixel format set - low 1: 5-6-5
 * colour and a 16-bit depth buffer, for a second try when 8-8-8 / 24 is refused); SDL_GPU: 0 */
uint64_t rb_window_flags(int low);
const char *rb_device_name(void);        /* the GPU and driver, as the backend reports them */
/* the backend's last error message since the last call (MW2_GL_CHECK): 1 and the message in msg, else 0 */
int  rb_error(char *msg, size_t n);

/* the window's picture: its size in pixels this frame, and multisampling (samples 1: off) */
void rb_frame(int w, int h);
void rb_samples(int samples);
/* the pipelines a mission uses, built ahead of it one at a time (the drop screen redrawn between them): their count, and
 * build the i-th (SDL_GPU; OpenGL 1.2: none) */
int  rb_prewarm_count(void);
int rb_prewarm(int i, int dos, int window_target);
/* an off-screen target (colour, with a depth buffer if depth), usable as a texture */
rb_tex rb_target_new(int w, int h, int depth);
void rb_target(rb_tex t);                /* draw into t (0: the window's picture) */
int  rb_target_height(void);
/* glBlitFramebuffer: colour from src's rectangle to dst's (0: the window's picture), bottom-left coordinates */
void rb_blit(rb_tex src, int sx0, int sy0, int sx1, int sy1, rb_tex dst, int dx0, int dy0, int dx1, int dy1, int linear);
/* glReadPixels(GL_RGB) of the current target: w x h RGB bytes, the bottom row first */
void rb_read_rgb(int x, int y, int w, int h, unsigned char *rgb);
void rb_finish(void);                    /* run everything recorded and wait for the GPU */
void rb_present(void);                   /* run the frame and show the window's picture */

/* state, as OpenGL's */
void rb_viewport(int x, int y, int w, int h);
void rb_scissor(int on, int x, int y, int w, int h);
/* TEST ONLY (MW2_TEST_SPARSE): when set, every clear and draw is cut to a 1 x 1 scissor - the frame's CPU work and
 * vertex stage run as always, the pixels are skipped (headless test runs render only the frames they write) */
extern int rb_test_tiny;
void rb_clear(const float rgba[4], int color, int depth);   /* inside the scissor when it is on (glClear) */
void rb_blend(int mode);
void rb_depth_test(int on);
void rb_depth_write(int on);
void rb_depth_func(int func);
void rb_depth_bias(int on, float slope, float units);   /* glPolygonOffset(slope, units) */

/* textures: RGBA8, rows top first; mipmaps: the chain made from it */
rb_tex rb_tex_new(void);
void rb_tex_delete(rb_tex t);
void rb_tex_image(rb_tex t, int w, int h, const void *rgba, int mipmaps);
void rb_tex_filter(rb_tex t, int min, int mag);
void rb_tex_wrap(rb_tex t, int s, int tw);

/* vertex (and, for the DOS look, storage) buffers: the whole contents each time */
rb_buf rb_buf_new(void);
void rb_buf_delete(rb_buf b);
void rb_buf_data(rb_buf b, const void *data, size_t bytes);
/* the frame's transient vertex data: bytes to fill now, bound as rb_vertex(k, RB_STREAM, *off) */
void *rb_stream(size_t bytes, size_t *off);

/* drawing: the program, its uniform blocks (copied; compared with the last ones), textures, vertex buffers (offset in
 * bytes), the DOS look's storage buffer; rb_draw: triangles, vertices first .. first + count - 1 of the bound buffers */
void rb_program(int prog);
void rb_uniforms(int slot, const void *data, size_t bytes);
void rb_texture(int unit, rb_tex t);
void rb_vertex(int binding, rb_buf b, size_t offset);
void rb_storage(rb_buf b);
/* the DOS program's second storage buffer, read by its vertex stage only: the layer's polygons' draw-list depths (glr.c
 * glr_dos_list; 0: none) */
void rb_storage_aux(rb_buf b);
/* the lean DOS program's storage buffer read by its fragment stage: the layer's polygon records (glr.c glr_dos_records;
 * 0: none) */
void rb_storage_frag(rb_buf b);
void rb_draw(int first, int count);

/* TEST ONLY (tools/audit/lookswitch.py): the live texture and buffer handles, and the GPU objects behind them (SDL_GPU:
 * textures incl. multisample / depth, buffers, releases pending; OpenGL: GL texture names) */
void rb_test_counts(long out[3]);

#endif
