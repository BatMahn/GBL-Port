#version 450
#extension GL_GOOGLE_include_directive : require
// world.frag - the world renderer's fragment shader (src/glr.c; the OpenGL 3.3 program's FS, ported to SDL_GPU).
// Compiled as DOS_LOOK 0 / 1 (see world.vert) and, for MW2_DOS_DEBUG, DOS_LOOK 1 with DOS_DEBUG 1; the DOS look's lean
// program with DOS_REC 1 (its polygons' corner records and chains made once a frame on the CPU, glr_dosrec.c - the
// per-pixel fill below, DOS_REC 0, works them out for every pixel). Differences from the OpenGL program, none in what it
// computes:
//  - gl_FragCoord is SDL_GPU's (top-left origin): glFragCoord below is GL's (bottom-left), u_fbh the target's height
//  - samplers: u_tex, u_dos_tab, u_ptab are fragment textures 0, 1, 2; the DOS look's vertex table a storage buffer
#ifndef DOS_DEBUG
#define DOS_DEBUG 0
#endif
#ifndef DOS_REC
#define DOS_REC 0
#endif
#define UBO_SET 3
#define SSBO_SET 2
#define SSBO_BINDING 3
#include "world_common.glsl"

layout(set = 2, binding = 0) uniform sampler2D u_tex;
layout(set = 2, binding = 1) uniform sampler2D u_dos_tab;
layout(set = 2, binding = 2) uniform sampler2D u_ptab;
#define VARY in
V_LOCATIONS
layout(location = 0) out vec4 o_color;

vec4 glFragCoord;   // gl_FragCoord with GL's origin (set first thing in main)

// the Titanium lights (mercsw 0x1002ecaa): u_tilit 1 objects, 2 the ground (one colour, 0x1005527e); the ambient, two
// world lights (type 1 directional - the unit vector the light travels along -, 2 point - its position), the
// explosion lights (u_tidp: position, radius; 0x1002f238)
// the engine's vector length (0x100462fe): the largest component + a quarter of the other two
float ti_len(vec3 v) { vec3 a = abs(v); float m = max(a.x, max(a.y, a.z)); return m + (a.x + a.y + a.z - m) * 0.25; }
vec3 ti_light(vec3 nn) {
  vec3 c = u_tiamb;
  for (int i = 0; i < 2; i++) {
    if (u_tilt[i] == 1) { float d = -dot(u_tilv[i].xyz, nn); if (d > 0.0) c += u_tilc[i].xyz * d; }
    else if (u_tilt[i] == 2) { vec3 l = u_tilv[i].xyz - v_world; float d = dot(l, nn); if (d > 0.0) c += u_tilc[i].xyz * d / max(ti_len(l), 1e-3); }
    else c += u_tilc[i].xyz;
  }
  c = min(c, vec3(1.0));
// an explosion / projectile light lights an object's polygon if one of its vertices is inside the light's +-radius
// box (0x1002eb36): here the object's bounding sphere's box against it (INFERRED); N.L / |L|, no falloff. The engine's
// sums (0x1002f3f9..0x1002f5d5) are never cleared after the static lights: each vertex gets the running total, which
// starts at the polygon's LAST vertex's lit colour - so a light that reaches an object adds that colour again on top
// of its own (here this point's colour, INFERRED: the vertices' lit colours alike), clamped
  vec3 acc = c; bool hit = false;
  for (int j = 0; j < 8; j++) {
    if (j >= u_tidn) break;
    vec3 dd = abs(v_sph.xyz - u_tidp[j].xyz);
    if (v_sph.w > 0.0 && (dd.x > u_tidp[j].w + v_sph.w || dd.y > u_tidp[j].w + v_sph.w || dd.z > u_tidp[j].w + v_sph.w)) continue;
    vec3 l = u_tidp[j].xyz - v_world; float d = dot(l, nn);
    hit = true;
    if (d > 0.0) acc += u_tidc[j].xyz * d / max(ti_len(l), 1e-3);
  }
  return hit ? min(c + acc, vec3(1.0)) : c;
}
// the DOS Gouraud fill (dos_gouraud below): the layer's vertices (13 floats each) as a storage buffer, the MVP, the
// viewport (origin, size); u_dos_smooth: the port's dos_shading=smooth
// the Titanium edition (mercsw.dll): its vertex fog - x 1 = on, y the full-fog depth Z (0: none), w the camera's
// factor; u_blend: alpha-blended (no alpha test), the texel's alpha out
// the DOS horizon fill (MW2.EXE 0x3c000): a pixel is sky when its view ray's world y >= 0 - ray = R (sx - cx) / fx +
// U (cy - sy) / fy + F; above the line a haze band of u_hz_band pixels fades from 0xEE (on the line) to 0xE0;
// u_hz_x: the window's left and right x; u_hz_smooth: the port's dos_sky=smooth (the band's colours blended)
// the DOS edition (MW2.EXE 0x38ae3 / 0x3e086 / 0x38ee0): v_color = (kind, base index, intensity C); kind 0 unlit
// (base is the index), 1 flat lit (base = ramp x 16), 2 textured (the texel's index through LUMA). The shade level =
// ((C >> 1) x ((f x (128 - amb) >> 7) + amb)) / 0x440, f = 127 x cos(light, normal), less one per fog distance of
// depth, clamped 0-15
vec3 dos_colour(float idx) { return texture(u_dos_tab, vec2((idx + 0.5) / 256.0, 16.5 / 17.0)).rgb; }
// gbl ENHANCED (u_dos_tc, glr_view.dos_tc): the DOS tables in true colour - a texel's colour at an unrounded shade
// level l is its two LUMA rows' colours blended (level 15 = the texel itself, as the DOS fill), a texture sampled
// bilinearly through the live palette (the palette fades still apply), over the pixel's footprint when minified
// (4 bilinear taps 1/4 footprint apart), transparent texels (alpha 0) left out; then the Titanium SKYGND.PAR fog
// (u_tifog, as the 3D path's: a = (1 - min(1, z / Z)) x the camera factor)
#if DOS_LOOK
float dos_luma(float t, float l) { return l >= 15.0 ? t : floor(texture(u_dos_tab, vec2((t + 0.5) / 256.0, (l + 0.5) / 17.0)).r * 255.0 + 0.5); }
vec3 dos_tc_shade(float t, float l) { float l0 = min(floor(l), 15.0); vec3 a = dos_colour(dos_luma(t, l0)); return l0 >= 15.0 ? a : mix(a, dos_colour(dos_luma(t, l0 + 1.0)), l - l0); }
vec4 dos_tc_bilin(vec2 uv, float l, bool lit) {
  ivec2 sz = max(ivec2(u_texsize + 0.5), ivec2(1)); vec2 p = uv - 0.5, f = fract(p); ivec2 b = ivec2(floor(p));
  vec3 acc = vec3(0.0); float ws = 0.0;
  for (int j = 0; j < 4; j++) {
    ivec2 o = ivec2(j & 1, j >> 1), q = (b + o) % sz; q += sz * ivec2(lessThan(q, ivec2(0)));
    vec4 tx = texelFetch(u_tex, q, 0); float w = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
    if (tx.a < 0.5 || w <= 0.0) continue;
    float t = floor(tx.r * 255.0 + 0.5); acc += w * (lit ? dos_tc_shade(t, l) : dos_colour(t)); ws += w;
  }
  return vec4(ws > 0.0 ? acc / ws : vec3(0.0), ws);
}
vec4 dos_tc_tex(float l, bool lit) {
  vec2 fw = fwidth(v_uv); float d = clamp(max(fw.x, fw.y), 1.0, 8.0);
  if (d <= 1.25) return dos_tc_bilin(v_uv, l, lit);
  vec4 a = vec4(0.0); vec2 e = dFdx(v_uv) * 0.25, g = dFdy(v_uv) * 0.25;
  for (int j = 0; j < 4; j++) { vec4 c = dos_tc_bilin(v_uv + ((j & 1) != 0 ? e : -e) + ((j & 2) != 0 ? g : -g), l, lit); a += vec4(c.rgb * c.a, c.a); }
  return vec4(a.a > 0.0 ? a.rgb / a.a : vec3(0.0), a.a * 0.25);
}
vec4 dos_tc_out(vec3 c) {
  if (u_tifog.x > 0.5) { float fz = max(-v_viewpos.z, 1.0); c = mix(c, u_fog_color, 1.0 - (u_tifog.y > 0.0 ? 1.0 - min(1.0, fz / u_tifog.y) : 1.0) * u_tifog.w); }
  return vec4(c, 1.0);
}
// DOS Gouraud (type 4: 0x3bb80 -> 0x3bd08 / 0x3bd69, the map mode's 0x12690 -> 0x1272d; both only with Gouraud on,
// DAT_00097024, else the flat fill 0x59180). The vertices: projected to whole pixels about the window's centre,
// ((p << s) / z + 2) >> 2 (0x3dfb7: quarter pixels, rounded), the shade c (16.16) = ramp x 16 + i (L + 1) / 16
// (0x3bd22; a < 48 as it is). MW2.EXE 0x59e77 then fills row by row from the top vertex (the last of the least y,
// 0x59f58) down two chains, one backward and one forward through the vertex list (0x59f9f / 0x5a03a, the first
// edges of no height skipped; later ones count 1 row, 0x5a61d), each edge starting at its upper vertex's x << 16 +
// 0x8000 and c + 0x8000 (0x5a01f / 0x5a0b7, 0x5a662) and stepping dx / dy, dc / dy per row (16.16, truncated; the
// last row steps on without switching, 0x5a33f). A row's span runs from the smaller chain's x >> 16 to the
// larger's (0x5a1d5), stepped per PIXEL PAIR: s = (cR - cL) / max(w >> 1, 1), w its last pixel - its first
// (0x5a1ea..0x5a202). Two accumulators run the pairs: the even pixel (from the span's own left end) at cL + DA,
// the odd at cL + DB, + s per pair (0x5a214..0x5a2fd); the colour is the byte of the integer part (the palette
// index). DA = 0x7fff (the callers' push, 0x3bd6b / 0x12723), DB = 0, swapped after every row (0x5a310..0x5a320;
// at the top clip by the rows skipped, 0x5a10b), the top row starting with DA; a left-clipped span keeps its
// phase (0x5a5c4). So pixel k of row r (from the unclipped span's left end / the polygon's top row): idx =
// (cL + floor(k / 2) s + (k + r even ? 0x7fff : 0)) >> 16 - a 1-pixel checkerboard of n / n + 1 where the shade's
// fraction is under 0.5, flat n + 1 above, its phase per polygon (DOSBox YELLSCN1 1024 x 768: the cockpit's
// checkerboards change phase at polygon edges). The port does it in integers per output pixel at any size (DOS
// draws it at its own resolution - 1024 x 768 one checker cell per pixel): the fragment reads its polygon
// (v_texsel - 1: its fan's first vertex in the layer's buffer; the triangles end at the one whose edge code has
// the closing bit), near-clips it (GL's plane, not DOS's 0x3de4e - near-clipped polygons approximate), rounds the
// vertices as 0x3dfb7 about the viewport's centre and walks the chains to its row; the pixels GL covers outside
// the DOS span take its end. dos_shading=smooth (not the original): the colours blended at c + 0.25 - the
// dither's mean - within the polygon's own shades
vec4 dos_gclip(int i) { int b = i * 13; return u_mvp * vec4(dvtx(b), dvtx(b + 1), dvtx(b + 2), 1.0); }
float dos_gshade(int i, float g) { int b = i * 13; return dvtx(b + 7) + dvtx(b + 6) * g; }
int dos_q(float p) { return (int(trunc(p * 4.0)) + 2) >> 2; }
// 0x3dfb7: quarter pixels, + 2 >> 2
ivec2 dos_gvtx(vec4 q) { vec2 p = q.xy / q.w * 0.5 * u_vp; ivec2 c = ivec2(u_vp) / 2; return ivec2(c.x + dos_q(p.x), c.y - dos_q(p.y)); }
// 0x3c610 type 4: a corner's baked index a (16.16) as the fill takes it - ramp + i (L + 1) / 16 when a >= 48, else a
int dos_gsc(int a16, int L1) { return a16 < 0x300000 ? a16 : (a16 & int(0xfff00000u)) + ((((a16 >> 16) & 15) * L1) << 12); }
// 0x3e8fe's attributes at the near plane: as x and y, from the corner of the smaller z (imul / idiv)
ivec2 dos_nclip_a(ivec3 A, ivec3 B, ivec2 Aa, ivec2 Ba, int nr) {
  if (B.z <= A.z) return A.z == B.z ? Aa : ivec2(dos_muldiv(Aa.x - Ba.x, nr - B.z, A.z - B.z) + Ba.x, dos_muldiv(Aa.y - Ba.y, nr - B.z, A.z - B.z) + Ba.y);
  return ivec2(dos_muldiv(Ba.x - Aa.x, nr - A.z, B.z - A.z) + Aa.x, dos_muldiv(Ba.y - Aa.y, nr - A.z, B.z - A.z) + Aa.y);
}
// The type-7 CEL fill (GBL 0x5ccc9) rounds the two edges before walking the span.
// Its inclusive span steps by the distance between the edge pixels.
ivec2 dos_cel_edge(ivec2 a, ivec2 b, int delta, int rows) {
  return a + 0x8000 + delta * ((b - a) / rows);
}
ivec2 dos_cel_uv(int x1, int x2, ivec2 uv1, ivec2 uv2) {
  if (x2 <= x1) {
    int x = x1; x1 = x2; x2 = x;
    ivec2 uv = uv1; uv1 = uv2; uv2 = uv;
  }
  int left = x1 >> 16, width = (x2 >> 16) - left;
  int k = clamp(int(floor(glFragCoord.x)) - int(u_vpo.x) - left, 0, width);
  ivec2 uv = (uv1 + k * ((uv2 - uv1) / max(width, 1))) >> 16;
  if (any(lessThan(uv, ivec2(0))) || any(greaterThanEqual(uv, ivec2(u_texsize)))) return ivec2(-2);
  return uv;
}
#if !DOS_REC
// one chain (dir -1: backward, the first, 0x5a5eb; + 1 forward, 0x5a689) at DOS row y: (x, c) in 16.16
// an edge's x step, trunc((dx << 16) / rows), modulo 2^32 as the original's 32-bit registers hold it - computed in parts so
// that a dx of 32768 px or more (a corner far off the window at high resolutions) does not overflow (dx << 16) here first:
// the chain's x at a row in the window then comes out exactly (the wrapped terms cancel)
uint dos_xstep(int dx, int cnt) {
  int qd = dos_idiv(dx, cnt), rd = dx - qd * cnt;
  int sf = abs(rd) < 32768 ? dos_idiv(rd * 65536, cnt) : int(trunc(float(rd) * 65536.0 / float(cnt)));
  return uint(qd) * 65536u + uint(sf);
}
// The paint's 2D clip (GBL MW2.EXE 0x3dd70 -> 0x3de30): a listed polygon with a corner beyond -0x3fff..0x3ffe in x or y
// is first cut to x <= 0x3fff, x >= -0x4000, y >= -0x4000, y <= 0x3fff (Sutherland-Hodgman, in that order) on its corner
// records - camera x, y, z (Rc), screen x, y (Rs), two attributes (Ra: a Gouraud corner's baked index << 16, a texture's
// u, v << 16). A cut point (0x3e3d0 / 0x3e5f0): its camera z where the camera edge meets the limit's screen line (0x3e330,
// from the corner of the smaller z), the other screen coordinate linear in this one (from the corner of the larger), its
// camera x, y back from the screen point and z, the attributes linear along the camera axis the edge runs farther in
// (0x3e3d0 ties: y, 0x3e5f0 ties: x; no run: the mean) - imul / idiv throughout (64-bit products: the i64 helpers, 32-bit
// parts only). Without it the chains of a near-clipped polygon whose corners project tens of thousands of pixels off the
// window wrapped (JESS: a mountain's foot covered the ground in front); with the cut's shade linear in the screen
// coordinate a near-clipped Gouraud face showed stripes (JESS mountain foot). gl12's copy (rb_gl12_world.c) was run
// against 0x3de30 under unicorn: identical on 3000 random polygons
#ifndef DOS_CLIP2D
#define DOS_CLIP2D 1
#endif
#if DOS_CLIP2D
uvec2 i64_neg(uvec2 a) { uint lo = ~a.y + 1u; return uvec2(~a.x + (lo == 0u ? 1u : 0u), lo); }
uvec2 i64_mul(int a, int b) { uvec2 p = dos_mul64(uint(abs(a)), uint(abs(b))); return (a < 0) != (b < 0) ? i64_neg(p) : p; }
uvec2 i64_sub(uvec2 a, uvec2 b) { return uvec2(a.x - b.x - (a.y < b.y ? 1u : 0u), a.y - b.y); }
int i64_sar(uvec2 a, int s) { return s <= 0 ? int(a.y) : int((a.y >> uint(s)) | (a.x << uint(32 - s))); }   // the low 32 bits (shrd)
int i64_div(uvec2 n, int d) {   // idiv: trunc(n / d)
  if (d == 0) return 0;
  bool ng = (n.x >> 31) != 0u; uvec2 P = ng ? i64_neg(n) : n; uint uc = uint(abs(d));
  uint q = uint(clamp((float(P.x) * 4294967296.0 + float(P.y)) / float(uc), 0.0, 4294967040.0));
  for (int it = 0; it < 8; it++) {
    uvec2 Q = dos_mul64(q, uc);
    if (!dos_le64(Q, P)) { q--; continue; }
    uvec2 Q1 = dos_mul64(q + 1u, uc);
    if (dos_le64(Q1, P)) { q++; continue; }
    break;
  }
  return ng != (d < 0) ? -int(q) : int(q);
}
int dos_c2lin(int o, int a0, int b0, int a1, int b1) { return b0 <= a0 ? dos_muldiv(o - a0, b1 - a1, b0 - a0) + a1 : dos_muldiv(o - b0, a1 - b1, a0 - b0) + b1; }
int dos_c2z(int a, int b, int L, bool isx, int za, int zb) {   // 0x3e330
  int bx = a, dx = b - a, bz = za, dz = zb - za;
  if (dz < 0) { dz = -dz; bx = b; dx = -dx; bz = zb; }
  ivec2 c = ivec2(u_vp) / 2;
  int k = isx ? L - c.x : c.y - L, t = i64_sar(i64_mul(k << 2, dz), isx ? u_dos_ps.x : u_dos_ps.y) - dx;
  return t == 0 ? bz : i64_div(i64_sub(i64_mul(bx, dz), i64_mul(bz, dx)), t);
}
bool dos_c2out(ivec2 p, int e) { return e == 0 ? p.x > 16383 : e == 1 ? p.x < -16384 : e == 2 ? p.y < -16384 : p.y > 16383; }
int dos_clip2d(inout ivec3 Rc[20], inout ivec2 Rs[20], inout ivec2 Ra[20], int m) {
  bool big = false;
  for (int i = 0; i < m; i++) big = big || Rs[i].x < -16383 || Rs[i].x > 16382 || Rs[i].y < -16383 || Rs[i].y > 16382;
  if (!big) return m;
  ivec2 c = ivec2(u_vp) / 2;
  for (int e = 0; e < 4; e++) {
    ivec3 Wc[20]; ivec2 Ws[20], Wa[20]; int n = 0;
    int L = e == 0 || e == 3 ? 16383 : -16384; bool isx = e < 2;
    for (int i = 0; i < m && i < 20; i++) {
      int pi = (i + m - 1) % m;
      bool po = dos_c2out(Rs[pi], e), qo = dos_c2out(Rs[i], e);
      if (po != qo && n < 20) {   // the cut point: A the previous corner, B this one
        ivec3 A = Rc[pi], B = Rc[i];
        int z = dos_c2z(isx ? A.x : A.y, isx ? B.x : B.y, L, isx, A.z, B.z);
        ivec2 sp = isx ? ivec2(L, dos_c2lin(L, Rs[pi].x, Rs[i].x, Rs[pi].y, Rs[i].y)) : ivec2(dos_c2lin(L, Rs[pi].y, Rs[i].y, Rs[pi].x, Rs[i].x), L);
        ivec3 oc = ivec3(i64_sar(i64_mul((sp.x - c.x) << 2, z), u_dos_ps.x), i64_sar(i64_mul((c.y - sp.y) << 2, z), u_dos_ps.y), z);
        int adx = abs(A.x - B.x), ady = abs(A.y - B.y);
        int by = isx ? (adx > ady ? 0 : ady != 0 ? 1 : 2) : (ady > adx ? 1 : adx != 0 ? 0 : 2);
        ivec2 oa;
        for (int j = 0; j < 2; j++)
          oa[j] = by == 2 ? (Ra[pi][j] + Ra[i][j]) >> 1 : by == 0 ? dos_c2lin(oc.x, A.x, B.x, Ra[pi][j], Ra[i][j]) : dos_c2lin(oc.y, A.y, B.y, Ra[pi][j], Ra[i][j]);
        Wc[n] = oc; Ws[n] = sp; Wa[n] = oa; n++;
      }
      if (!qo && n < 20) { Wc[n] = Rc[i]; Ws[n] = Rs[i]; Wa[n] = Ra[i]; n++; }
    }
    m = n;
    for (int i = 0; i < 20; i++) { Rc[i] = Wc[i]; Rs[i] = Ws[i]; Ra[i] = Wa[i]; }
  }
  return m;
}
#endif
ivec2 dos_gchain(ivec2 V[20], int C[20], int m, int top, int dir, int y, int ybot) {
  int a = top, b = (a + dir + m) % m, r0 = V[top].y;
  for (int g = 0; g < 20 && V[b].y == V[a].y && b != top; g++) { a = b; b = (a + dir + m) % m; }
  int cnt = V[b].y - V[a].y, yq = y == ybot && y > r0 ? y - 1 : y;
  for (int g = 0; g < 20 && yq >= r0 + cnt && b != top; g++) { r0 += cnt; a = b; b = (a + dir + m) % m; cnt = V[b].y - V[a].y; if (cnt == 0) cnt = 1; }
  if (cnt == 0) cnt = 1;
  uint t = uint(y - r0);
  return ivec2(int(uint(V[a].x) * 65536u + 0x8000u + t * dos_xstep(V[b].x - V[a].x, cnt)),
               int(uint(C[a] + 0x8000) + t * uint(dos_idiv(C[b] - C[a], cnt))));
}
// a two-corner polygon (a line, GBL 0x3d780 -> 0x54fa9 for two records) as the original lists and paints it: the walk
// (0x3ec8e) gives the corners in front and, where the edge crosses the near plane, its point there - once from each edge,
// so a line with one end behind it is three records (the front corner and the near point twice); the paint (0x3dd70)
// cuts records beyond -0x3fff..0x3ffe to the +-0x4000 box (0x3de30, dos_clip2d) - a line from inside to outside gives
// three again (the cut point from each edge); 0x3d780 then draws one record as a point, two as the line, three or more
// with the flat filler (0x3c610 type 0 -> 0x5a900: the chains as dos_gchain, nothing when every record is on one row).
// Returns the records' screen points in Rs (0: nothing listed). 0x5a900 run under unicorn against this rule (600
// polygons: degenerate, one-row and general): identical
int dos_line_recs(vec3 A, vec3 B, out ivec2 Rs[20]) {
  int nr = max(u_dos_order != 0 ? u_dos_near : 0, 1); float t;
  ivec3 a = dos_cam(A), b = dos_cam(B), Rc[20]; ivec2 Ra[20];
  bool ba = a.z < nr, bb = b.z < nr; int m = 0;
  for (int i = 0; i < 20; i++) { Rc[i] = ivec3(0); Rs[i] = ivec2(0); Ra[i] = ivec2(0); }
  if (ba && bb) return 0;
  if (!ba) { Rc[m] = a; m++; }
  if (ba != bb) { Rc[m] = dos_nclip(a, b, nr, t); m++; }
  if (!bb) { Rc[m] = b; m++; }
  if (ba != bb) { Rc[m] = dos_nclip(b, a, nr, t); m++; }
  for (int i = 0; i < m; i++) Rs[i] = dos_camscr(Rc[i]);
#if DOS_CLIP2D
  return dos_clip2d(Rc, Rs, Ra, m);
#else
  return m;   // (a line needing the cut is drawn by the clip variant: glr's draw list flags it)
#endif
}
bool dos_line_px(ivec2 p, ivec2 Rs[20], int m) {
  if (m == 1) return p == Rs[0];
  if (m == 2) return dos_line_on(p, Rs[0], Rs[1]);
  if (m < 3) return false;
  int top = 0, ybot = Rs[0].y, C[20];
  for (int i = 0; i < 20; i++) C[i] = 0;
  for (int i = 0; i < m; i++) { if (Rs[i].y <= Rs[top].y) top = i; ybot = max(ybot, Rs[i].y); }
  if (ybot == Rs[top].y || p.y < Rs[top].y || p.y > ybot) return false;
  ivec2 e1 = dos_gchain(Rs, C, m, top, -1, p.y, ybot), e2 = dos_gchain(Rs, C, m, top, 1, p.y, ybot);
  if (e2.x <= e1.x) { ivec2 t2 = e1; e1 = e2; e2 = t2; }
  int x0 = e1.x >> 16, w = (e2.x >> 16) - x0;
  return p.x >= x0 && p.x <= x0 + w;
}
// one chain's edge at DOS row y, as dos_gchain walks it: (a, b, rows into the edge, its row count)
ivec4 dos_gedge(ivec2 V[20], int m, int top, int dir, int y, int ybot) {
  int a = top, b = (a + dir + m) % m, r0 = V[top].y;
  for (int g = 0; g < 20 && V[b].y == V[a].y && b != top; g++) { a = b; b = (a + dir + m) % m; }
  int cnt = V[b].y - V[a].y, yq = y == ybot && y > r0 ? y - 1 : y;
  for (int g = 0; g < 20 && yq >= r0 + cnt && b != top; g++) { r0 += cnt; a = b; b = (a + dir + m) % m; cnt = V[b].y - V[a].y; if (cnt == 0) cnt = 1; }
  if (cnt == 0) cnt = 1;
  return ivec4(a, b, y - r0, cnt);
}
// The textured types 5 / 6 (GBL MW2.EXE 0x3c610 -> 0x382f0 -> 0x405d0 -> 0x760ec, its renderer from the table 0x653b0 by
// the flags: 0x691 perspective, 0x673b0, for type 5 with DISPLAY DETAIL high (DAT_000a79ac 0); 0x491 affine, 0x68ac2, for
// type 6 (0x3c610 sets DAT_000a79ac for it)). Their coverage is the Gouraud fill's (chains from x << 16 + 0x8000, rows
// and spans inclusive); the texel of pixel k of a span (w = xR - xL + 1 pixels):
//  affine: u = uL + 0x8000 + k trunc((uR - uL) / w), the chains carrying u, v (16.16, the vertex's texel << 16);
//  perspective: the chains carry u q, v q and q (q = (zoom x half width << 16) / z, 0x3c610), u = u q / q + 0x8000
//  exactly at every 16th pixel from the left end (u q, q stepped by 16 trunc(d / w)) and at the right end for the last
//  run of w & 15, linear between: (u_end - u_start) >> 4 a pixel in a run of 16, trunc((u_end - u_start) / n) in the last.
// The texel is (u >> 16) & (width - 1), (v >> 16) & (height - 1). Here in floats where the original's 64-bit products
// lose nothing (u q / q), integers for the steps. ivec2(-1): not applicable (near-clipped, not trusted)
ivec2 dos_ttex(int ptype) {
  bool persp = ptype == 5;
  int s = v_texsel - 1, n = 0, top = 0, ybot, nc = 0, nr = dos_nearof(s);
  ivec2 V[20]; vec3 A[20];   // (u or u q, v or v q, q)
  ivec3 Cc[18]; ivec2 Uc[18]; bool near = false;   // Uc: u, v << 16 (0x3e80c: the vertex's texel << 16)
  for (int t = 0; t < 16; t++) {
    int b = s + 3 * t;
    for (int c = (t == 0 ? 0 : 1); c < 3; c++) {
      if (c == 2 && ((int(dvtx(b * 13 + 12) + 0.5) % 32 / 3) & 2) == 0) break;
      int b2 = (b + c) * 13;
      vec3 w = vec3(dvtx(b2), dvtx(b2 + 1), dvtx(b2 + 2));
      vec4 q = u_mvp * vec4(w, 1.0);
      if (nc >= 18 || (nr == 0 && q.z + q.w < 0.0)) return ivec2(-1);
      Cc[nc] = dos_cam(w); Uc[nc] = ivec2(int(floor(dvtx(b2 + 6) + 0.5)) << 16, int(floor(dvtx(b2 + 7) + 0.5)) << 16);
      if (Cc[nc].z < max(nr, 1)) near = true;
      nc++;
    }
    if (((int(dvtx(b * 13 + 12) + 0.5) % 32 / 3) & 2) != 0) break;
  }
  if (near && nr == 0) return ivec2(-1);
  // the corners in front, and on the near plane where an edge crosses it (0x3e8fe: x, y, u, v, imul / idiv); each
  // record's attributes straight into A - the records' camera integers (Rc, Ra) are only kept for the 2D clip, whose
  // rare case (a corner beyond the +-0x4000 box) walks them again below. (Building and copying those 20-entry arrays
  // for every pixel made the DOS look's fill 2.5x slower on GPUs: 1.0.0 - 1.0.5, an M4 Pro at 3600 x 2260: 7 fps)
  for (int k = 0; k <= nc && nc >= 3; k++) {
    int cur = k % nc, prv = (k + nc - 1) % nc; float tt;
    bool bc = Cc[cur].z < max(nr, 1), bp = Cc[prv].z < max(nr, 1);
    ivec3 rc; ivec2 ra;
    if (k > 0 && bc != bp && n < 18) { rc = dos_nclip(Cc[prv], Cc[cur], max(nr, 1), tt); ra = dos_nclip_a(Cc[prv], Cc[cur], Uc[prv], Uc[cur], max(nr, 1));
      V[n] = dos_camscr(rc); if (persp) { float qq = 1.0 / float(max(rc.z, 1)); A[n] = vec3(vec2(ra) * qq, qq); } else A[n] = vec3(vec2(ra), 0.0); n++; }
    if (k < nc && !bc && n < 18) { rc = Cc[cur]; ra = Uc[cur];
      V[n] = dos_camscr(rc); if (persp) { float qq = 1.0 / float(max(rc.z, 1)); A[n] = vec3(vec2(ra) * qq, qq); } else A[n] = vec3(vec2(ra), 0.0); n++; }
  }
  bool big = false;
  for (int i = 0; i < n; i++) big = big || V[i].x < -16383 || V[i].x > 16382 || V[i].y < -16383 || V[i].y > 16382;
#if DOS_CLIP2D
  if (big && n >= 3) {   // the 2D clip (0x3de30): the same records again, with their camera integers
    ivec3 Rc[20]; ivec2 Ra[20]; int m = 0;
    for (int k = 0; k <= nc && nc >= 3; k++) {
      int cur = k % nc, prv = (k + nc - 1) % nc; float tt;
      bool bc = Cc[cur].z < max(nr, 1), bp = Cc[prv].z < max(nr, 1);
      if (k > 0 && bc != bp && m < 18) { Rc[m] = dos_nclip(Cc[prv], Cc[cur], max(nr, 1), tt); Ra[m] = dos_nclip_a(Cc[prv], Cc[cur], Uc[prv], Uc[cur], max(nr, 1)); V[m] = dos_camscr(Rc[m]); m++; }
      if (k < nc && !bc && m < 18) { Rc[m] = Cc[cur]; Ra[m] = Uc[cur]; V[m] = dos_camscr(Rc[m]); m++; }
    }
    n = dos_clip2d(Rc, V, Ra, m);
    for (int i = 0; i < n; i++) { if (persp) { float qq = 1.0 / float(max(Rc[i].z, 1)); A[i] = vec3(vec2(Ra[i]) * qq, qq); } else A[i] = vec3(vec2(Ra[i]), 0.0); }
  }
#endif
  if (n < 3) return ivec2(-1);
  ybot = V[0].y;
  for (int i = 0; i < n; i++) { if (V[i].y <= V[top].y) top = i; ybot = max(ybot, V[i].y); }
  int y = clamp(int(u_vp.y) - 1 - (int(floor(glFragCoord.y)) - int(u_vpo.y)), V[top].y, ybot);
  ivec4 e1 = dos_gedge(V, n, top, -1, y, ybot), e2 = dos_gedge(V, n, top, 1, y, ybot);
  int x1 = int(uint(V[e1.x].x) * 65536u + 0x8000u + uint(e1.z) * dos_xstep(V[e1.y].x - V[e1.x].x, e1.w));
  int x2 = int(uint(V[e2.x].x) * 65536u + 0x8000u + uint(e2.z) * dos_xstep(V[e2.y].x - V[e2.x].x, e2.w));
  if (ptype == 7) {
    ivec2 u1 = dos_cel_edge(ivec2(A[e1.x].xy), ivec2(A[e1.y].xy), e1.z, e1.w);
    ivec2 u2 = dos_cel_edge(ivec2(A[e2.x].xy), ivec2(A[e2.y].xy), e2.z, e2.w);
    return dos_cel_uv(x1, x2, u1, u2);
  }
  vec3 a1 = A[e1.x] + float(e1.z) * (A[e1.y] - A[e1.x]) / float(e1.w), a2 = A[e2.x] + float(e2.z) * (A[e2.y] - A[e2.x]) / float(e2.w);
  if (x2 <= x1) { int ti = x1; x1 = x2; x2 = ti; vec3 ta = a1; a1 = a2; a2 = ta; }   // (0x67681: the larger x the right)
  int xL = x1 >> 16, w = (x2 >> 16) - xL + 1, k = clamp(int(floor(glFragCoord.x)) - int(u_vpo.x) - xL, 0, w - 1);
  ivec2 uv;
  if (!persp) {
    uv = ivec2(int(a1.x) + 0x8000 + k * int(trunc((a2.x - a1.x) / float(w))), int(a1.y) + 0x8000 + k * int(trunc((a2.y - a1.y) / float(w))));
  } else {
    vec3 d16 = 16.0 * (a2 - a1) / float(w);
    int r = k >> 4, j = k & 15, nr = w >> 4;
    vec3 p0 = a1 + float(r) * d16;
    ivec2 u0 = ivec2(trunc(p0.xy / p0.z)) + 0x8000, u1;
    if (r < nr) { vec3 p1 = p0 + d16; u1 = ivec2(trunc(p1.xy / p1.z)) + 0x8000; uv = u0 + j * ((u1 - u0) >> 4); }
    else { u1 = ivec2(trunc(a2.xy / a2.z)) + 0x8000; int rem = w & 15; uv = u0 + j * ivec2(trunc(vec2(u1 - u0) / float(max(rem, 1)))); }
  }
  ivec2 ts = ivec2(u_texsize);
  return ivec2((uv.x >> 16) & (ts.x - 1), (uv.y >> 16) & (ts.y - 1));
}
vec3 dos_gouraud(float lev) {
#if DOS_DEBUG
  if (v_texsel <= 0) return vec3(0.5, 0.5, 0.5);
#endif
  float g = (lev + 1.0) / 16.0, px = floor(glFragCoord.x), py = floor(glFragCoord.y);
  float cc = v_gs.y + v_gs.x * g + 0.5, cmin = -1e9, cmax = 1e9;
// (no polygon: interpolated, screen parity)
  int k = int(px), r = int(py);
  uint val = 0u; bool exact = false;
  if (v_texsel > 0) {
    vec4 P[18]; float C[18]; int I[18], RA[18]; ivec2 V[20]; int CF[20]; int n = 0, m = 0, s = v_texsel - 1, L1 = int(lev) + 1;
    bool cam = false;   // (the records' camera integers and baked indices: kept only by the clip variant's rare case)
    bool trust = u_dos_exact != 0;   // (the vertex shader places the polygon at the DOS points: always the DOS spans)
    for (int t = 0; t < 16; t++) {
      int b = s + 3 * t;
      if (t == 0) { P[0] = dos_gclip(b); C[0] = dos_gshade(b, g); I[0] = b; n = 1; }
      P[n] = dos_gclip(b + 1); C[n] = dos_gshade(b + 1, g); I[n] = b + 1; n++;
      if (((int(dvtx(b * 13 + 12) + 0.5) % 32 / 3) & 2) != 0) { P[n] = dos_gclip(b + 2); C[n] = dos_gshade(b + 2, g); I[n] = b + 2; n++; break; }
    }
    // each corner's baked index a << 16 (the record's +0x14, 0x3e80c; dos_gshade's two parts again)
    for (int i = 0; i < n; i++) RA[i] = int(floor(dvtx(I[i] * 13 + 7) + dvtx(I[i] * 13 + 6) + 0.5)) << 16;
    cmin = 1e9; cmax = -1e9;
    // a polygon reaching nearer than its near plane (the cockpit set's, or the view's): clipped in the camera's integers
    // (world.vert); the cut's x, y and attributes as 0x3e8fe (imul / idiv from the corner of the smaller z)
    bool pitclip = false; int nr = dos_nearof(s);
    if (trust && nr > 0) {
      ivec3 Cc[18]; bool near = false;
      // (a corner GL's near plane cuts too - z + w < 0: a cockpit corner between the set's near plane, 8 cm, and GL's -
      // the camera integers then, not GL's cut, as world.vert's box; GL's cut left the span short of the original's and a
      // thin line of the world between the pieces, DOSBox NEWCSCN1 Warhammer IIC: none)
      for (int i = 0; i < n; i++) { int b2 = I[i] * 13; Cc[i] = dos_cam(vec3(dvtx(b2), dvtx(b2 + 1), dvtx(b2 + 2))); if (Cc[i].z < nr || P[i].z + P[i].w < 0.0 || P[i].w <= 0.0) near = true; cmin = min(cmin, C[i]); cmax = max(cmax, C[i]); }
      if (near) {
        pitclip = true; cam = true; float tt;
        for (int k = 0; k <= n; k++) {
          int cur = k % n, prv = (k + n - 1) % n;
          bool bc = Cc[cur].z < nr, bp = Cc[prv].z < nr;
          if (k > 0 && bc != bp && m < 20) { ivec3 rc = dos_nclip(Cc[prv], Cc[cur], nr, tt); V[m] = dos_camscr(rc); CF[m] = dos_gsc(dos_nclip_a(Cc[prv], Cc[cur], ivec2(RA[prv], 0), ivec2(RA[cur], 0), nr).x, L1); m++; }
          if (k < n && !bc && m < 20) { V[m] = dos_camscr(Cc[cur]); CF[m] = dos_gsc(RA[cur], L1); m++; }
        }
      }
    }
    for (int i = 0; i < n && !pitclip; i++) {
// the near plane (z + w >= 0), the shade carried
      vec4 a = P[i], b = P[(i + 1) % n]; float da = a.z + a.w, db = b.z + b.w;
      cmin = min(cmin, C[i]); cmax = max(cmax, C[i]);
      if (da >= 0.0) { int b2 = I[i] * 13;
// the first corner checked here too (the vertex shader's check passed on macOS while this stage's integer projection
// still disagreed): more than 3 px from GL's point -> GL's points, no exact-span discards
        if (m == 0 && trust) { ivec2 ds = dos_scr(vec3(dvtx(b2), dvtx(b2 + 1), dvtx(b2 + 2))), dg = dos_gvtx(a);
#if DOS_DEBUG
          return vec3(clamp(0.5 + float(ds.x - dg.x) / 64.0, 0.0, 1.0), clamp(0.5 + float(ds.y - dg.y) / 64.0, 0.0, 1.0), max(abs(ds.x - dg.x), abs(ds.y - dg.y)) <= 3 ? 1.0 : 0.0);
#endif
          V[m] = trust ? ds : dg; }
        else V[m] = trust ? dos_scr(vec3(dvtx(b2), dvtx(b2 + 1), dvtx(b2 + 2))) : dos_gvtx(a);
        CF[m] = int(floor(C[i] * 65536.0 + 0.5)); m++; }
      if ((da >= 0.0) != (db >= 0.0)) { float t = da / (da - db); V[m] = dos_gvtx(mix(a, b, t)); CF[m] = int(floor(mix(C[i], C[(i + 1) % n], t) * 65536.0 + 0.5)); m++; }
    }
    if (trust && m >= 3 && !pitclip && m == n) cam = true;   // (not near-clipped: every record from a corner)
    // (not near-clipped, every record a corner: record i is corner i; near-clipped, CF was set as the records were made)
    if (cam && !pitclip) for (int i = 0; i < m; i++) CF[i] = dos_gsc(RA[i], L1);
#if DOS_CLIP2D
    if (cam && m >= 3) {   // the 2D clip's rare case: the records again, with their camera integers (0x3de30)
      bool big = false;
      for (int i = 0; i < m; i++) big = big || V[i].x < -16383 || V[i].x > 16382 || V[i].y < -16383 || V[i].y > 16382;
      if (big) {
        ivec3 Rc[20]; ivec2 Ra[20]; int q = 0;
        if (!pitclip) for (int i = 0; i < m; i++) { int b2 = I[i] * 13; Rc[i] = dos_cam(vec3(dvtx(b2), dvtx(b2 + 1), dvtx(b2 + 2))); Ra[i] = ivec2(RA[i], 0); }
        else {
          ivec3 Cc[18]; float tt;
          for (int i = 0; i < n; i++) { int b2 = I[i] * 13; Cc[i] = dos_cam(vec3(dvtx(b2), dvtx(b2 + 1), dvtx(b2 + 2))); }
          for (int k = 0; k <= n; k++) {
            int cur = k % n, prv = (k + n - 1) % n;
            bool bc = Cc[cur].z < nr, bp = Cc[prv].z < nr;
            if (k > 0 && bc != bp && q < 20) { Rc[q] = dos_nclip(Cc[prv], Cc[cur], nr, tt); Ra[q] = dos_nclip_a(Cc[prv], Cc[cur], ivec2(RA[prv], 0), ivec2(RA[cur], 0), nr); V[q] = dos_camscr(Rc[q]); q++; }
            if (k < n && !bc && q < 20) { Rc[q] = Cc[cur]; Ra[q] = ivec2(RA[cur], 0); V[q] = dos_camscr(Cc[cur]); q++; }
          }
        }
        if (pitclip) m = q;
        m = dos_clip2d(Rc, V, Ra, m);
        for (int i = 0; i < m; i++) CF[i] = dos_gsc(Ra[i].x, L1);
      }
    }
#endif
    if (m >= 3) {
      int top = 0, ybot = V[0].y;
      for (int i = 0; i < m; i++) { if (V[i].y <= V[top].y) top = i; ybot = max(ybot, V[i].y); }
// 0x59f58: the last of the least y
      int y0 = int(u_vp.y) - 1 - (int(py) - int(u_vpo.y)), y = clamp(y0, V[top].y, ybot);
// the DOS row (y down)
      if (trust && (m == n || pitclip) && (y0 != y || ybot == V[top].y)) discard;
// not near-clipped: the DOS span's rows only (see the vertex shader); a polygon all on one row draws nothing (0x59e77 /
// 0x5a900: no row between its top and bottom - both fillers run under unicorn on one-row polygons: no pixel)
      ivec2 e1 = dos_gchain(V, CF, m, top, -1, y, ybot), e2 = dos_gchain(V, CF, m, top, 1, y, ybot);
      if (e2.x <= e1.x) { ivec2 t2 = e1; e1 = e2; e2 = t2; }
// 0x5a1d5
      int x0 = e1.x >> 16, w = (e2.x >> 16) - x0;
      int st = w != 0 ? dos_idiv(e2.y - e1.y, max(w >> 1, 1)) : 0;
      k = int(px) - int(u_vpo.x) - x0;
      if (trust && (m == n || pitclip) && (k < 0 || k > w)) discard;
// and its pixels, both ends inclusive (0x5a213)
      k = clamp(k, 0, w); r = y - V[top].y;
      val = uint(e1.y) + uint(k >> 1) * uint(st); exact = true;
      cc = float(int(val)) / 65536.0;
    }
  }
  if (u_dos_smooth != 0 || u_dos_tc != 0) {
    float e = clamp(cc - 0.25, cmin, cmax), e0 = floor(e);
    return mix(dos_colour(e0), dos_colour(e0 + 1.0), e - e0);
  }
  if (exact) return dos_colour(float(((val + (((k + r) & 1) == 0 ? 0x7fffu : 0u)) >> 16) & 0xffu));
  return dos_colour(floor(cc + (((k + r) & 1) == 0 ? 32767.0 / 65536.0 : 0.0)));
}
#else
// DOS_REC (the lean program): the polygon's records made once a frame on the CPU (glr.c glr_dos_records, glr_dosrec.c:
// this file's per-pixel arithmetic above, line for line) - at v_drec in the layer's record buffer: a header (the left
// chain's edges' offset and count, the right chain's count, the records' offset; the top and bottom rows, no-discard +
// 2 x the corner count, the corners' offset), each chain's edges (2 ivec4: the row the walk passes on at, the first
// row, the row count, the x step; the upper corner's x, the corners' records), the records (a << 16, u << 16, v << 16,
// camera z) and, for the ENHANCED / smooth Gouraud's range, the corners' u, v. Here only the row's two edges and the span
// (before: every corner re-read, projected, near-cut and 2D-clipped for every pixel)
layout(std430, set = SSBO_SET, binding = SSBO_BINDING + 1) readonly buffer DosRec { ivec4 u_drec[]; };
// the chain's edge at DOS row yq (dos_gedge's walk): its first ivec4's index
int dos_rchain(int e0, int ne, int yq) { int k = 0; while (k < ne - 1 && yq >= u_drec[e0 + 2 * k].x) k++; return e0 + 2 * k; }
// dos_gchain: (x, c) in 16.16 at row y
ivec2 dos_rgchain(int e, int ro, int y, int L1) {
  ivec4 E0 = u_drec[e], E1 = u_drec[e + 1];
  uint t = uint(y - E0.y);
  int ca = dos_gsc(u_drec[ro + E1.y].x, L1), cb = dos_gsc(u_drec[ro + E1.z].x, L1);
  return ivec2(int(uint(E1.x) * 65536u + 0x8000u + t * uint(E0.w)), int(uint(ca + 0x8000) + t * uint(dos_idiv(cb - ca, E0.z))));
}
// the coverage alone - dos_gouraud(0)'s discards, for the flat and textured kinds (their spans are the Gouraud fill's)
void dos_cover() {
  if (v_texsel <= 0 || v_drec < 0) return;
  ivec4 H0 = u_drec[v_drec], H1 = u_drec[v_drec + 1];
  if ((H1.z & 1) != 0) return;
  int ytop = H1.x, ybot = H1.y, y = int(u_vp.y) - 1 - (int(floor(glFragCoord.y)) - int(u_vpo.y));
  if (y < ytop || y > ybot || ybot == ytop) discard;
  int yq = y == ybot && y > ytop ? y - 1 : y;
  int ea = dos_rchain(H0.x, H0.y, yq), eb = dos_rchain(H0.x + 2 * H0.y, H0.z, yq);
  ivec4 A0 = u_drec[ea], A1 = u_drec[ea + 1], B0 = u_drec[eb], B1 = u_drec[eb + 1];
  int x1 = int(uint(A1.x) * 65536u + 0x8000u + uint(y - A0.y) * uint(A0.w));
  int x2 = int(uint(B1.x) * 65536u + 0x8000u + uint(y - B0.y) * uint(B0.w));
  int x0 = min(x1, x2) >> 16, w = (max(x1, x2) >> 16) - x0, k = int(floor(glFragCoord.x)) - int(u_vpo.x) - x0;
  if (k < 0 || k > w) discard;
}
// a record's texture attributes as dos_ttex's A: (u q, v q, q) or (u, v, 0)
vec3 dos_ra(int i, bool persp) { ivec4 R = u_drec[i]; if (persp) { float qq = 1.0 / float(max(R.w, 1)); return vec3(vec2(R.yz) * qq, qq); } return vec3(vec2(R.yz), 0.0); }
// dos_ttex from the records (the coverage's discards were dos_gouraud's)
ivec2 dos_ttex(int ptype) {
  bool persp = ptype == 5;
  if (v_drec < 0) return ivec2(-1);
  ivec4 H0 = u_drec[v_drec], H1 = u_drec[v_drec + 1];
  int ybot = H1.y, ytop = H1.x;
  int y = clamp(int(u_vp.y) - 1 - (int(floor(glFragCoord.y)) - int(u_vpo.y)), ytop, ybot), yq = y == ybot && y > ytop ? y - 1 : y;
  int ea = dos_rchain(H0.x, H0.y, yq), eb = dos_rchain(H0.x + 2 * H0.y, H0.z, yq);
  ivec4 A0 = u_drec[ea], A1 = u_drec[ea + 1], B0 = u_drec[eb], B1 = u_drec[eb + 1];
  int x1 = int(uint(A1.x) * 65536u + 0x8000u + uint(y - A0.y) * uint(A0.w));
  int x2 = int(uint(B1.x) * 65536u + 0x8000u + uint(y - B0.y) * uint(B0.w));
  if (ptype == 7) {
    ivec2 u1 = dos_cel_edge(u_drec[H0.w + A1.y].yz, u_drec[H0.w + A1.z].yz, y - A0.y, A0.z);
    ivec2 u2 = dos_cel_edge(u_drec[H0.w + B1.y].yz, u_drec[H0.w + B1.z].yz, y - B0.y, B0.z);
    return dos_cel_uv(x1, x2, u1, u2);
  }
  vec3 p1 = dos_ra(H0.w + A1.y, persp), q1 = dos_ra(H0.w + A1.z, persp), p2 = dos_ra(H0.w + B1.y, persp), q2 = dos_ra(H0.w + B1.z, persp);
  vec3 a1 = p1 + float(y - A0.y) * (q1 - p1) / float(A0.z), a2 = p2 + float(y - B0.y) * (q2 - p2) / float(B0.z);
  if (x2 <= x1) { int ti = x1; x1 = x2; x2 = ti; vec3 ta = a1; a1 = a2; a2 = ta; }   // (0x67681: the larger x the right)
  int xL = x1 >> 16, w = (x2 >> 16) - xL + 1, k = clamp(int(floor(glFragCoord.x)) - int(u_vpo.x) - xL, 0, w - 1);
  ivec2 uv;
  if (!persp) {
    uv = ivec2(int(a1.x) + 0x8000 + k * int(trunc((a2.x - a1.x) / float(w))), int(a1.y) + 0x8000 + k * int(trunc((a2.y - a1.y) / float(w))));
  } else {
    vec3 d16 = 16.0 * (a2 - a1) / float(w);
    int r = k >> 4, j = k & 15, nr = w >> 4;
    vec3 p0 = a1 + float(r) * d16;
    ivec2 u0 = ivec2(trunc(p0.xy / p0.z)) + 0x8000, u1;
    if (r < nr) { vec3 p1 = p0 + d16; u1 = ivec2(trunc(p1.xy / p1.z)) + 0x8000; uv = u0 + j * ((u1 - u0) >> 4); }
    else { u1 = ivec2(trunc(a2.xy / a2.z)) + 0x8000; int rem = w & 15; uv = u0 + j * ivec2(trunc(vec2(u1 - u0) / float(max(rem, 1)))); }
  }
  ivec2 ts = ivec2(u_texsize);
  return ivec2((uv.x >> 16) & (ts.x - 1), (uv.y >> 16) & (ts.y - 1));
}
vec3 dos_gouraud(float lev) {
  float g = (lev + 1.0) / 16.0, px = floor(glFragCoord.x), py = floor(glFragCoord.y);
  float cc = v_gs.y + v_gs.x * g + 0.5, cmin = -1e9, cmax = 1e9;
  int k = int(px), r = int(py);
  uint val = 0u; bool exact = false;
  if (v_texsel > 0 && v_drec >= 0) {
    ivec4 H0 = u_drec[v_drec], H1 = u_drec[v_drec + 1];
    int L1 = int(lev) + 1, ytop = H1.x, ybot = H1.y; bool nd = (H1.z & 1) != 0;
    if (u_dos_smooth != 0 || u_dos_tc != 0) {
      cmin = 1e9; cmax = -1e9;
      for (int i = 0; i < (H1.z >> 1); i++) {
        ivec4 q = u_drec[H1.w + (i >> 1)]; vec2 cu = intBitsToFloat((i & 1) == 0 ? q.xy : q.zw);
        float C = cu.y + cu.x * g; cmin = min(cmin, C); cmax = max(cmax, C);
      }
    }
    int y0 = int(u_vp.y) - 1 - (int(py) - int(u_vpo.y)), y = clamp(y0, ytop, ybot);
    if (!nd && (y0 != y || ybot == ytop)) discard;
    int yq = y == ybot && y > ytop ? y - 1 : y;
    ivec2 e1 = dos_rgchain(dos_rchain(H0.x, H0.y, yq), H0.w, y, L1), e2 = dos_rgchain(dos_rchain(H0.x + 2 * H0.y, H0.z, yq), H0.w, y, L1);
    if (e2.x <= e1.x) { ivec2 t2 = e1; e1 = e2; e2 = t2; }
    int x0 = e1.x >> 16, w = (e2.x >> 16) - x0;
    int st = w != 0 ? dos_idiv(e2.y - e1.y, max(w >> 1, 1)) : 0;
    k = int(px) - int(u_vpo.x) - x0;
    if (!nd && (k < 0 || k > w)) discard;
    k = clamp(k, 0, w); r = y - ytop;
    val = uint(e1.y) + uint(k >> 1) * uint(st); exact = true;
    cc = float(int(val)) / 65536.0;
  }
  if (u_dos_smooth != 0 || u_dos_tc != 0) {
    float e = clamp(cc - 0.25, cmin, cmax), e0 = floor(e);
    return mix(dos_colour(e0), dos_colour(e0 + 1.0), e - e0);
  }
  if (exact) return dos_colour(float(((val + (((k + r) & 1) == 0 ? 0x7fffu : 0u)) >> 16) & 0xffu));
  return dos_colour(floor(cc + (((k + r) & 1) == 0 ? 32767.0 / 65536.0 : 0.0)));
}
#endif
#endif
#if DOS_LOOK
vec3 dos_gouraud_colour(float level) {
  if (u_dos != 2) return dos_gouraud(level);
  // Native coverage uses perspective interpolation to keep near-clipped
  // cockpit and scenery vertices inside the palette ramp.
  float c = v_uv.y + v_uv.x * ((level + 1.0) / 16.0);
  if (u_dos_smooth != 0 || u_dos_tc != 0) {
    float i = floor(c);
    return mix(dos_colour(i), dos_colour(i + 1.0), c - i);
  }
  ivec2 pixel = ivec2(floor(glFragCoord.xy));
  float dither = ((pixel.x + pixel.y) & 1) == 0 ? 32767.0 / 65536.0 : 0.0;
  return dos_colour(floor(c + 0.5 + dither));
}
#endif
void main() {
  glFragCoord = vec4(gl_FragCoord.x, u_fbh - gl_FragCoord.y, gl_FragCoord.zw);   // GL's bottom-left origin
// the DOS / TITANIUM draw order (world.vert): a listed polygon's pixels all at its key's depth
  gl_FragDepth = v_dord < 1.5 && u_dos_order != 0 ? v_dord * 0.5 + 0.5 : gl_FragCoord.z;
// Image Enhancement draws the polygon's own edges and leaves its interior black.
// Edge k is opposite corner k.
  if (u_wire.a > 0.0) {
    bool interior;
#if !DOS_LOOK
    if ((v_emask & 256) != 0) {
      vec3 pt = vec3(glFragCoord.xy - u_vpo - 0.5 * u_vp, 1.0);
      vec3 edge = abs(vec3(dot(v_normal, pt), dot(v_viewpos, pt), dot(v_world, pt)));
      interior = ((v_emask & 1) == 0 || edge.x > 1.0) &&
                 ((v_emask & 2) == 0 || edge.y > 1.0) &&
                 ((v_emask & 4) == 0 || edge.z > 1.0);
    } else
#endif
    {
      vec3 w = fwidth(v_bary);
      float d = 1.0e9;
      if ((v_emask & 1) != 0) d = min(d, v_bary.x / max(w.x, 1e-6));
      if ((v_emask & 2) != 0) d = min(d, v_bary.y / max(w.y, 1e-6));
      if ((v_emask & 4) != 0) d = min(d, v_bary.z / max(w.z, 1e-6));
      interior = d > 1.0;
    }
// hidden lines removed: a polygon's inside is drawn black (it hides what is behind it, as DOS); edges in the
// layer's colour, an active building's (flag 8) in the mechs' blue
    if (interior) {
      if (u_wire.a > 1.0) discard;
      o_color = vec4(0.0, 0.0, 0.0, 1.0);
      return;
    }
    int wc = (v_emask >> 3) & 7;
#if DOS_LOOK
    const float wire_index[4] = float[4](7.0, 11.0, 3.0, 8.0);
    o_color = vec4(wc >= 1 && wc <= 4 ? dos_colour(wire_index[wc - 1]) : u_wire.rgb, 1.0);
    return;
#else
// 1 colour 7 blue, 2 0xb red, 3 3 yellow, 4 8 dark red (60,0,0)
    o_color = wc == 1 ? vec4(0.0, 48.0 / 255.0, 212.0 / 255.0, 1.0) : wc == 2 ? vec4(252.0 / 255.0, 24.0 / 255.0, 24.0 / 255.0, 1.0)
            : wc == 3 ? vec4(252.0 / 255.0, 204.0 / 255.0, 0.0, 1.0) : wc == 4 ? vec4(60.0 / 255.0, 0.0, 0.0, 1.0) : vec4(u_wire.rgb, 1.0); return;
#endif
  }
  if (u_shadow != 0) { o_color = vec4(0.0, 0.0, 0.0, 0.45); return; }
  if (u_horizon != 0) {
    float sx = glFragCoord.x, sy = glFragCoord.y;
// GL y up: sy grows upward
    vec3 ray = u_hz_r * (sx - u_hz_c.x) / u_hz_c.z + u_hz_u * (sy - u_hz_c.y) / u_hz_c.w + u_hz_f;
// the DOS band's own rows (GBL MW2.EXE 0x3ca90 -> 0x57978 / 0x59e77; DOSBox BASS / CATH 640 x 480 and 1024 x 768):
// rows r = 0 (the quad's top) .. band (the line's own row L: 0x3ab4d's integer at the window's left and right columns,
// u_hz_L, its offset from the centre row truncated toward zero - the band one row lower when the line is above the centre;
// between the ends the rounded straight line, ASSUMED for a rolled view - the filler's chains not emulated),
// colour C = (0xE0 << 16) + 0x8000 + r ((14 << 16) / band), each row's pixels in pairs (C + 0x8000) >> 16 / C >> 16 -
// the first where (row + col) is even, row counted from the quad's top row (the higher line end's, minus band; the
// filler's pair swaps every row, from the polygon's top), col from the window's left; at r = band C can reach 238.5: 0xEE / 0xEF
// (the ground's colour), as DOS shows at 640 x 480. band = the integer rows (glr.c). dos_shading=smooth and the
// ENHANCED look keep the blended band below
    if (u_hz_band > 0.0 && abs(u_hz_u.y) > 1e-6 && u_hz_smooth == 0 && u_dos_tc == 0) {
      float G = floor(mix(u_hz_L.x, u_hz_L.y, (sx - 0.5 - u_hz_x.x) / max(u_hz_x.y - 1.0 - u_hz_x.x, 1.0)) + 0.5);
      int r = int(u_hz_band) - int(floor(sy - G + 1.0));
      if (r >= 0 && r <= int(u_hz_band)) {
        int C = (224 << 16) + 32768 + r * int(floor(917504.0 / u_hz_band)), col = int(floor(sx - u_hz_x.x));
        int rowq = int(u_hz_band) + int(floor(max(u_hz_L.x, u_hz_L.y) - sy - 0.5));
        o_color = vec4(dos_colour(float(((rowq + col) & 1) == 0 ? (C + 32768) >> 16 : C >> 16)), 1.0);
        return;
      }
    }
    if (ray.y < 0.0) { vec3 gc = dos_colour(239.0);
// ENHANCED: the ground fill fogged at the depth where its view ray meets the ground plane
      if (u_dos_tc != 0 && u_tifog.x > 0.5) { float gz = u_hz_eye / max(-ray.y, 1e-6);
// the view depth where the ray meets y = 0
        gc = mix(gc, u_fog_color, 1.0 - (u_tifog.y > 0.0 ? 1.0 - min(1.0, gz / u_tifog.y) : 1.0) * u_tifog.w); }
      o_color = vec4(gc, 1.0); return; }
// 0xEF ground
    float idx = 224.0;
// 0xE0 sky
// the band (0x3c000 -> 0x59e77, only with Gouraud on, DAT_00097024): a quad from the line (corners 0xEE << 16,
// DAT_00096eac - 1) up u_hz_band rows (corners 0xE0 << 16, DAT_00096ea8), its colour c = 238 - 14 d / band (d: the
// rows above the line) stepped down the edges from c + 0x8000 (0x5a0xx), each row's pixels in pairs as c + 0x8000 and
// c (in_stack 8 = 0x8000 from 0x3cc8b), the pair swapped every row (0x5a310): idx = floor(c + 0.5 + 0.5 chk) - a
// half-step checkerboard, counted from the span's left end and the quad's top row (DOSBox YELLSCN1 1024 x 768:
// every step one flat band and one 1-pixel checkerboard band of it and the next, row for row as here; the phase -
// which pixel of a pair is the brighter - set to that capture, the GL row count being one off the quad's own). dos_sky=smooth: the same
// colours blended at e = c + 0.25 (the staircase's mean: each flat band's middle = its own colour)
    if (u_hz_band > 0.0 && abs(u_hz_u.y) > 1e-6) {
      float sh = u_hz_c.y - u_hz_c.w * ((sx - u_hz_c.x) * u_hz_r.y / u_hz_c.z + u_hz_f.y) / u_hz_u.y;
// the line's row here
      float d = sy - sh;
      if (d >= 0.0 && d < u_hz_band) {
        float c = 238.0 - 14.0 * d / u_hz_band;
        if (u_hz_smooth != 0 || u_dos_tc != 0) {
          float e = clamp(c + 0.25, 224.0, 238.0), e0 = min(floor(e), 237.0);
          o_color = vec4(mix(dos_colour(e0), dos_colour(e0 + 1.0), e - e0), 1.0);
          if (u_dos_tc != 0 && u_tifog.x > 0.5) o_color.rgb = mix(u_fog_color, o_color.rgb, u_tifog.z);
// sky x g + fog x (1 - g)
          return;
        }
        float shl = u_hz_c.y - u_hz_c.w * ((u_hz_x.x - u_hz_c.x) * u_hz_r.y / u_hz_c.z + u_hz_f.y) / u_hz_u.y;
        float shr = u_hz_c.y - u_hz_c.w * ((u_hz_x.y - u_hz_c.x) * u_hz_r.y / u_hz_c.z + u_hz_f.y) / u_hz_u.y;
        int row = int(floor(max(shl, shr) + u_hz_band - sy)), col = int(floor(sx - u_hz_x.x));
        idx = min(floor(c + (((row + col) & 1) != 0 ? 1.0 : 0.5)), 238.0);
      }
    }
    o_color = vec4(dos_colour(idx), 1.0);
    if (u_dos_tc != 0 && u_tifog.x > 0.5) o_color.rgb = mix(u_fog_color, o_color.rgb, u_tifog.z);
    return;
  }
#if DOS_LOOK
  if (u_dos != 0) {
    int kind = int(v_color.r + 0.5); float base = floor(v_color.g + 0.5), C = floor(v_color.b + 0.5);
// the flat colour types 0 / 1 (0x3c610 -> 0x5a900) and the affine textured type 7 (0x382f0 -> 0x5ccc9): the same
// exact spans as the Gouraud fill (dos_gouraud's discards; its shade unused) - the rows from the top vertex's to the
// bottom one's and each from the left chain's x >> 16 to the right one's, both inclusive, chains from x + 0.5
// kind 5: a line (a two-corner polygon, colour type 0) - 0x54fa9's pixels in the palette colour (world.vert: its box)
#if DOS_CLIP2D
    if (kind == 5) {
      int s = v_texsel - 1; ivec2 Rs[20];
      if (s < 0) discard;
      int m = dos_line_recs(vec3(dvtx(s * 13), dvtx(s * 13 + 1), dvtx(s * 13 + 2)), vec3(dvtx(s * 13 + 3), dvtx(s * 13 + 4), dvtx(s * 13 + 5)), Rs);
      ivec2 pp = ivec2(int(floor(glFragCoord.x)) - int(u_vpo.x), int(u_vp.y) - 1 - (int(floor(glFragCoord.y)) - int(u_vpo.y)));
      if (!dos_line_px(pp, Rs, m)) discard;
      o_color = u_dos_tc != 0 ? dos_tc_out(dos_colour(base)) : vec4(dos_colour(base), 1.0); return;
    }
#else
    if (kind == 5) discard;   // (a line: glr's draw list sends it to the clip variant, which holds 0x54fa9's pixel rule)
#endif
#if DOS_REC
    if (kind <= 2 && v_texsel > 0 && u_dos_exact != 0) dos_cover();
#else
    if (kind <= 2 && v_texsel > 0 && u_dos_exact != 0) dos_gouraud(0.0);
#endif
    if (kind == 0) { o_color = u_dos_tc != 0 ? dos_tc_out(dos_colour(base)) : vec4(dos_colour(base), 1.0); return; }
// kind 4: a type 3 billboard - its texel indices as they are (0x38ae3 returns a 0x3000 word unshaded)
    if (kind == 4 && u_dos_tc != 0) { vec4 tc = dos_tc_tex(15.0, false); if (tc.a < 0.5) discard; o_color = dos_tc_out(tc.rgb); return; }
    if (kind == 4) { vec4 tb = texture(u_tex, v_uv / u_texsize); if (tb.a < 0.5) discard; o_color = vec4(dos_colour(floor(tb.r * 255.0 + 0.5)), 1.0); return; }
    float nl = length(v_normal); vec3 Ld = u_dos_dir != 0 ? normalize(u_dos_lpos) : normalize(u_dos_lpos - v_world);
// one-sided (0x3e1de): a polygon is drawn only when its normal faces the eye - (v0 - eye) . n < 0 - and lit by the
// same normal, signed (0x3e086: 127 cos; behind the light below the ambient). The DOS normal (0x380a0 -> 0x3a4b9)
// is the winding's: here -cross(v1 - v0, v2 - v0) of the file's vertices (the 3D editions' stored normals, which
// the engine negates at load, 0x10042140, agree)
    vec3 nf = nl > 0.0 ? -v_normal / nl : vec3(0.0);
    if (nl > 0.0 && v_dosf == 0 && dot(v_viewpos, mat3(u_view) * nf) >= 0.0) discard;   // (v_dosf: the vertex shader's test, once a polygon)
    float f = v_dosf != 0 ? float(v_dosf - 1000) : nl > 0.0 ? trunc(127.0 * dot(nf, Ld)) : 127.0;
    float lev = floor(floor(C / 2.0) * (floor(f * (128.0 - u_dos_amb) / 128.0) + u_dos_amb) / 1088.0);
    if (u_dos_fogdist > 0.0) lev -= v_dkey >= 0.0 ? float((int(v_dkey) * 16 / int(u_dos_fogdist)) >> 4) : floor(max(-v_viewpos.z, 0.0) / u_dos_fogdist);
    lev = clamp(lev, 0.0, 15.0);
    if (u_dos_tc != 0) {
// the same level, unrounded (f, the products and the depth steps not truncated)
      float fl = nl > 0.0 ? 127.0 * dot(nf, Ld) : 127.0;
      float lf = floor(C / 2.0) * (fl * (128.0 - u_dos_amb) / 128.0 + u_dos_amb) / 1088.0;
      if (u_dos_fogdist > 0.0) lf -= max(-v_viewpos.z, 0.0) / u_dos_fogdist;
      lf = clamp(lf, 0.0, 15.0);
      if (kind == 1) { float l0 = min(floor(lf), 14.0); o_color = dos_tc_out(mix(dos_colour(base + l0), dos_colour(base + l0 + 1.0), lf - l0)); return; }
      if (kind == 3) { o_color = dos_tc_out(dos_gouraud_colour(lev)); return; }
      vec4 tc = dos_tc_tex(lf, true); if (tc.a < 0.5) discard; o_color = dos_tc_out(tc.rgb); return;
    }
    if (kind == 1) { o_color = vec4(dos_colour(base + lev), 1.0); return; }
// Gouraud (0x3bb80): each vertex's baked index a = ramp | i, rescaled by the polygon's level - ramp + i (L + 1) / 16 -
// when a >= 48 (16.16 a >= 0x300000), else taken as it is: the fixed part in the vertex's v (ramp, or a), the scaled
// part in its u (i, or 0); filled and dithered as 0x59e77 does (dos_gouraud). Flat-lit (types 1 / 2, 0x59180) and
// textured (5-7: 0x5b549 affine, 0x3fb20 perspective) polygons have no dither in DOS
    if (kind == 3) { o_color = vec4(dos_gouraud_colour(lev), 1.0); return; }
    vec4 tx = texture(u_tex, v_uv / u_texsize);
    int ptype = int(base);
    if ((ptype >= 5 && ptype <= 7) && v_texsel > 0 && u_dos_exact != 0 && v_dtrust != 0) {
      ivec2 tc = dos_ttex(ptype);
      if (tc.x == -2) discard;
      if (tc.x >= 0) tx = texelFetch(u_tex, tc, 0);
    }
    if (tx.a < 0.5) discard;
    float ti = floor(tx.r * 255.0 + 0.5);
    float si = lev >= 15.0 ? ti : floor(texture(u_dos_tab, vec2((ti + 0.5) / 256.0, (lev + 0.5) / 17.0)).r * 255.0 + 0.5);
    o_color = vec4(dos_colour(si), 1.0); return;
  }
#endif
// a Titanium colour kind 2 polygon (mercsw 0x1001b466 / 0x10053280): drawn only as the kind 1 shade its object's
// texture switch makes it (its class in -v_texsel switched off, 0x1001b47a..0x1001b4f3) - or as an outline (above)
  if (v_ticm == 3 && ((-v_texsel) & u_notex) == 0) discard;
  vec3 base = u_mono.a > 1.5 ? v_color : u_mono.a > 0.0 ? u_mono.rgb : v_ticm >= 2 ? v_tic : v_color; float ta = 1.0; bool tinted = false;
// the Combat Variables texture switches (0x1002a8a0 render flags DAT_1024e228, 0x1002a748..): a textured polygon whose
// object class (-v_texsel: 1 OBJECT, 2 TERRAIN) is switched off is drawn in its texture's average colour (v_color)
  if (u_textured != 0 && u_mono.a <= 0.0 && (v_texsel >= 0 || ((-v_texsel) & u_notex) == 0)) {
    vec4 t;
    t = texture(u_tex, v_uv / u_texsize);
    if (u_blend != 0) { if (t.a < 0.004) discard; } else if (t.a < 0.5) discard; base = t.rgb * u_tint; ta = t.a; tinted = u_tinton != 0; }
// an untextured polygon's palette colour toward the fade's target palette (its index + 1 in v_texsel)
  else if (u_pfade > 0.0 && v_texsel > 0 && v_bb == 0) base = mix(base, texture(u_ptab, vec2((float(v_texsel - 1) + 0.5) / 256.0, 0.5)).rgb, u_pfade);
  float n = length(v_normal);
  vec3 L = u_point != 0 ? normalize(u_lpos - v_world) : u_light;
  float diff = n > 0.0 ? abs(dot(v_normal / n, L)) : 0.5;
// two-sided: winding unknown
// a tinted textured polygon (the 3D editions' palette fades, 0x1002c880 with DAT_1024e494): the tint is its vertex
// colour - unlit. A mech location (type word 0x100) by its damage nibble n (0x1002b9b0, DAT_1024e428 = PLNT +52):
// the light x (1 - n / 15), or x (1 + n / 15) when the planet's flag is set, at most full
  float ds = v_dnib > 0 ? (u_dsign != 0 ? 1.0 + float(v_dnib) / 15.0 : 1.0 - float(v_dnib) / 15.0) : 1.0;
// Titanium: a polygon lit per vertex (v_ticm 1: the colour the lights gave its corners, interpolated - Gouraud, as
// mercsw 0x1002ecaa / 0x1002f238 and dx5draw's SHADEMODE)
  vec3 lit = u_unlit != 0 || v_bb != 0 || tinted || (v_tif & 2) != 0 || v_ticm == 3 ? base : u_tilit == 1 ? base * (v_ticm == 1 ? v_tic : ti_light((v_tif & 1) != 0 ? v_normal : n > 0.0 ? v_normal / n : vec3(0.0)))
           : u_tilit == 2 ? base * u_tignd : base * min(1.0, (u_ambient + diff) * ds);
// SGL: ambient + parallel light, saturating
  float fz = max(-v_viewpos.z, 1.0), ff = 0.0;
// Titanium (mercsw.dll): the vertex fog the D3D plugin takes as the specular alpha a (fog = 1 - a); the world, the
// objects and the ground (0x10053474, 0x10001b53): a = (1 - min(1, z / Z)) x the camera's factor (density Y's
// ground fog / low cloud, 0x1006a851); Z = 0: no distance fog
  if (u_tifog.x > 0.5 && v_tinofog == 0) ff = 1.0 - (u_tifog.y > 0.0 ? 1.0 - min(1.0, fz / u_tifog.y) : 1.0) * u_tifog.w;
  o_color = vec4(lit + (u_fog_color - lit) * ff, u_blend != 0 ? ta * u_alpha : u_alpha);
}
