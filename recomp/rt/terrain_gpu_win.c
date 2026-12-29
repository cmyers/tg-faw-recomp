/*
 * terrain_gpu (tgvm.ini, Windows): the terrain's surface drawn by the graphics card, at the window's own
 * resolution and out to the horizon, under the game's own picture.
 *
 * terrain.c hands over, per frame, the camera worked out from the game's rows (t_cam_fit), the vertical
 * table, the turn from the square the terrain is drawn into to the frame, the haze tables and palette
 * (terrain_gview), and the map (terrain_map: 256 x 256 tiles numbering the map's different 64 x 64 blocks).
 * The map goes to the GPU once per version: the tile numbers (two 256 x 256 textures) and an atlas of the
 * blocks (16 blocks across). The surface is two meshes made from the vertex number alone (no vertex buffers):
 *  - near: the map's cells around the camera, two triangles each, at each cell's own height (fixed to the
 *    map, as terrain_mesh on the CPU);
 *  - far: a grid across the view, rows evenly spaced in 1/distance (as the game's rows) out to its farthest
 *    row, heights blended from the four cells around each point.
 * Each pixel's colour is worked out as terrain.c t_map_rgb and t_light do: the four cells' colours (through
 * the haze table of its distance) blended, times the detail noise and the hillshade.
 *
 * The picture: the game's frame is drawn first with its alpha the terrain marks from terrain_apply (1 where
 * the pixel is the terrain's own: aircraft, buildings, HUD and sky keep 0); the surface is then blended in
 * by that alpha, so it shows only where the game showed terrain.
 */
#include "rtint.h"
#include "terrain.h"
#include "terrain_gpu_win.h"

#define TG_N 256                                   /* points across a ring (vs_ring) */

static const char tg_src[] =
"cbuffer G : register(b0) {\n"
"  float4 cam;   /* camera x, y (map units from the near mesh's corner), f, ccol */\n"
"  float4 dir;   /* forward x, y, right x, y */\n"
"  float4 mr0;   /* m0 m1 m2, frame width */\n"
"  float4 mr1;   /* m3 m4 m5, frame height */\n"
"  float4 vtp;   /* 1/dmax, 1/dmin (the vertical table's ends), near plane, near mesh's reach */\n"
"  int4 org;     /* the rings' origin cell x, y (absolute); points across a ring; the ring drawn */\n"
"  float4 ring;  /* this ring's centre x, y (cells from org), its half width, the inner ring's half width (cells) */\n"
"  float4 ring2; /* the inner ring's centre x, y */\n"
"  float4 farg;  /* far mesh points across, rows, square width, 0 */\n"
"  float4 shd;   /* hillshade strength, units of a 45-degree step, fade from, fade to (units a game pixel spans) */\n"
"  float4 misc;  /* noise on, output pixels per game pixel, 0, 0 */\n"
"  float4 fvp;   /* the frame on the target: left, top, width, height */\n"
"  float4 im0;   /* frame -> square: sx = im0.x (x - m2) + im0.y (y - m5), sy = im0.z (x - m2) + im0.w (y - m5) */\n"
"  float4 fog;   /* the fog: where level 1 starts, levels a unit after, the highest level, 0 */\n"
"  float4 ycv;   /* y0(d) = x + y / d + z / d^2, d in millions; w: use it */\n"
"  float4 ycv2;  /* sc d = x + y / d */\n"
"  float4 t3c;   /* terrain_3d: camera u, v (map units from org), its world height negated (0x236618), near plane */\n"
"  float4 t3r0;  /* rotation 0x236558 [0..2], fx */\n"
"  float4 t3r1;  /* [3..5], fy */\n"
"  float4 t3r2;  /* [6..8], 0 */\n"
"  float4 t3p;   /* use it, a height byte in world units, screen centre x, y in the frame */\n"
"  float4 cl3u;  /* the cloud homography: h0, h1, h2, use it */\n"
"  float4 cl3v;  /* h6 (x), h7 (y) of the denominator in .y .z; h3 in .w */\n"
"  float4 clhw;  /* h4, h5, the texel origin u, v */\n"
"  float4 misc2; /* dy0 / d(1/d) below the nearest row, and past the farthest; the reach and fog factor (terrain_distance); 0 */\n"
"  float4 cpl;   /* the cloud layer as a plane (terrain.c t_cloud_plane): its world height, texture u, v of the map's origin org, on */\n"
"  float4 cpl2;  /* the clouds' own average colour (rgb); the translucent layer's share (0: the opaque layer's pass) */\n"
"  float4 tcov;  /* terrain=3d (x): the GPU draws the whole background of the view (sky, cloud layer, terrain), the game's frame only what is over it; 0, 0, 0 */\n"
"  float4 skyc;  /* the sky's colour (rgb, the game's sky fill 0x236514), 0 */\n"
"  float4 clrc;  /* the cloud texture's clear colour (rgb), its palette index */\n"
"  float4 hzk;   /* above the cloud layer: the share of a ray to the ground that is under the layer (the haze), 1 below; 0, 0, 0 */\n"
"};\n"
"Texture2D<uint> HI : register(t0); Texture2D<uint> CI : register(t1);\n"
"Texture2D<uint> HA : register(t2); Texture2D<uint> CA : register(t3);\n"
"Texture2D<float> HT : register(t4); Texture2D<float4> PAL : register(t5); Texture2D<float4> VT : register(t6);\n"
"SamplerState SL : register(s0);\n"
"#define NVT 1024.0\n"
"uint blk(Texture2D<uint> ix, int2 c) { return ix.Load(int3((c.x >> 6) & 255, (c.y >> 6) & 255, 0)); }\n"
"int2 atl(uint b, int2 c) { return int2((int)(b & 15u) * 64 + (c.x & 63), (int)(b >> 4) * 64 + (c.y & 63)); }\n"
"/* outside the map (cells whose x and y differ in bit 14: 0xcaa38) its own tiles and blocks */\n"
"Texture2D<uint> HIO : register(t13); Texture2D<uint> CIO : register(t14); Texture2D<uint> HAO : register(t15); Texture2D<uint> CAO : register(t16);\n"
"bool outside(int2 c) { return ((c.x ^ c.y) & 0x4000) != 0; }\n"
"uint hraw(int2 c) { return outside(c) ? HAO.Load(int3(atl(blk(HIO, c), c), 0)) : HA.Load(int3(atl(blk(HI, c), c), 0)); }\n"
"float hcell(int2 c) { return HT.Load(int3((int)hraw(c), 0, 0)); }\n"
"uint ccell(int2 c) { return outside(c) ? CAO.Load(int3(atl(blk(CIO, c), c), 0)) : CA.Load(int3(atl(blk(CI, c), c), 0)); }\n"
"float hbil(float2 p) {\n"
"  float2 q = p / 8192.0, fl = floor(q), f = q - fl; int2 c = int2(fl) + org.xy;\n"
"  return lerp(lerp(hcell(c), hcell(c + int2(1, 0)), f.x), lerp(hcell(c + int2(0, 1)), hcell(c + int2(1, 1)), f.x), f.y);\n"
"}\n"
"float vtt(float d) { return saturate(log(d * vtp.y) / log(vtp.y / vtp.x)); }   /* d to the table (even in log d) */\n"
"float3 pc(uint ix, int h0, float hf) { return lerp(PAL.Load(int3(ix, h0, 0)).rgb, PAL.Load(int3(ix, min(h0 + 1, 64), 0)).rgb, hf); }\n"
"/* a point nearer than the nearest row (or behind) is drawn as if at that row and marks its triangles invalid:\n"
"   the game has no rows there, and a vertex behind the camera would throw its triangles across the view */\n"
"float4 proj(float2 p, float h, out float d, out float ok) {\n"
"  float2 r = p - cam.xy; d = dot(r, dir.xy); float l = dot(r, dir.zw);\n"
"  float dn = vtp.z; ok = d >= dn ? 1 : 0; if (d < dn) { l *= dn / max(abs(d), dn); d = dn; }\n"
"  float id = 1.0 / d;\n"
"  float sx = cam.w + cam.z * l * id;\n"
"  float4 v = VT.SampleLevel(SL, float2((vtt(d) * (NVT - 1) + 0.5) / NVT, 0.5), 0);\n"
"  /* nearer than the game's nearest row (a canyon wall beside the aircraft): its screen y for height 0 goes on as\n"
"     a + b / d, from the nearest rows (misc2.x: dy0 / d(1/d)); there the surface was missing and the game's flat\n"
"     stand-in colours showed */\n"
"  if (id > vtp.y) v.x += misc2.x * (id - vtp.y);\n"
"  else if (id < vtp.x) v.x += misc2.y * (id - vtp.x);   /* (past the farthest row: terrain_distance) */\n"
"  /* past 300k units: the smooth curves fitted to all far rows (terrain.c ya, yb), fully from 400k: the table's own\n"
"     entries followed each frame's rows and the far terrain moved up and down */\n"
"  if (ycv.w > 0.5) { float dm = d * 1e-6, t = saturate((d - 300000.0) / 100000.0);\n"
"    v.x = lerp(v.x, ycv.x + ycv.y / dm + ycv.z / (dm * dm), t); v.y = lerp(v.y, ycv2.x + ycv2.y / dm, t); }\n"
"  float sy = v.x + v.y * id * h;\n"
"  float fx = mr0.x * sx + mr0.y * sy + mr0.z, fy = mr1.x * sx + mr1.y * sy + mr1.z;\n"
"  return float4(float2(fx / mr0.w * 2 - 1, 1 - fy / mr1.w * 2) * d, vtp.z, d);   /* depth dn/d: nearer is larger */\n"
"}\n"
"/* terrain_3d: the engine's own camera (terrain.c e3*): p is a map point (units from org), h its height in world units;\n"
"   the camera at t3c.xy (map units from org) and world height -t3c.z; world x = u / 256, world y = -v / 256 (+ consts) */\n"
"float4 proj3(float2 p, float h, out float d, out float ok) {\n"
"  float3 w = float3((p.x - t3c.x) / 256.0, -h - t3c.z, -(p.y - t3c.y) / 256.0);\n"
"  float3 c = float3(dot(w, float3(t3r0.x, t3r1.x, t3r2.x)), dot(w, float3(t3r0.y, t3r1.y, t3r2.y)), dot(w, float3(t3r0.z, t3r1.z, t3r2.z)));\n"
"  /* (in clip space without dividing: the rasterizer clips at the near plane, z = near <= w. Vertices behind the near plane\n"
"     used to mark their triangles invalid, and close to a canyon wall the big near triangles beside the view left holes:\n"
"     with the whole background the GPU's, the sky showed through them) */\n"
"  d = c.z; ok = 1;\n"
"  float fxw = t3p.z * c.z + c.x * t3r0.w, fyw = t3p.w * c.z + c.y * t3r1.w;   /* (frame x, y times z) */\n"
"  return float4(fxw / mr0.w * 2 - c.z, c.z - fyw / mr1.w * 2, t3c.w, c.z);   /* depth near/z: nearer is larger */\n"
"}\n"
"struct V { float4 pos : SV_POSITION; float2 p : TEXCOORD0; float d : TEXCOORD1; float ok : TEXCOORD2; };\n"
"static const int2 corner[6] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 0), int2(1, 1), int2(0, 1) };\n"
"/* The surface as rings fixed to the map: ring k is an N x N grid of points 2^k cells apart around the camera (ring 0:\n"
"   every cell), each point at the average height of the 2^k x 2^k cells it stands for; towards its outer edge a ring's\n"
"   points blend to the next ring's heights, so where the next ring takes over they meet. (A grid across the view, fixed\n"
"   to the screen, sampled different ground as the view moved and far hills wobbled.) org.w = k, ring.xy its centre in\n"
"   cells from org, ring.z its half width in cells, ring.w the inner ring's (0 for ring 0) */\n"
"Texture2D<float> HP : register(t12); SamplerState SW : register(s1);\n"
"float hbyte(int2 c) { return (float)hraw(c); }\n"
"float hk(int2 c, int k) {   /* the height at ring k's point c (absolute cells, a multiple of 2^k) */\n"
"  float sc = t3p.x > 0.5 ? t3p.y : HT.Load(int3(255, 0, 0)) / 255.0;   /* (the height table is a straight line: 0x2626b0[i] = i * 65536 * cos pitch) */\n"
"  if (k == 0) return hbyte(c) * sc;\n"
"  if (k <= 2) { int n = 1 << k; float s = 0; [loop] for (int y = 0; y < n; y++) [loop] for (int x = 0; x < n; x++) s += hbyte(c + int2(x, y) - n / 2); return s / (n * n) * sc; }\n"
"  return HP.SampleLevel(SW, float2(c) / (8.0 * 4096.0), k - 3) * 255.0 * sc;   /* (4096 x 4096 averages of 8 x 8 cells over the map and\n"
"     what is outside it, 0..1 of 255, and their mips) */\n"
"}\n"
"V vs_ring(uint id : SV_VertexID) {\n"
"  V o; int k = org.w, n = org.z, s = 1 << k; uint q = id / 6; int2 g = int2(q % (uint)n, q / (uint)n) + corner[id % 6];\n"
"  int2 c = int2(ring.xy) + (g - n / 2) * s;\n"
"  float h = hk(c + org.xy, k);\n"
"  float2 dc = abs(float2(c) - ring.xy) / ring.z; float a = saturate((max(dc.x, dc.y) - 0.7) / 0.2);\n"
"  if (a > 0) {   /* towards the edge: the next ring's heights between its points */\n"
"    int s2 = s * 2; int2 c0 = int2(floor(float2(c) / s2)) * s2; float2 f = float2(c - c0) / s2;\n"
"    float h00 = hk(c0 + org.xy, k + 1), h10 = hk(c0 + int2(s2, 0) + org.xy, k + 1), h01 = hk(c0 + int2(0, s2) + org.xy, k + 1), h11 = hk(c0 + int2(s2, s2) + org.xy, k + 1);\n"
"    h = lerp(h, lerp(lerp(h00, h10, f.x), lerp(h01, h11, f.x), f.y), a);\n"
"  }\n"
"  o.p = float2(c) * 8192.0;\n"
"  /* (if / else, not ?: — HLSL works out both sides of ?:, and the out parameters came from the row camera's proj whatever\n"
"     the choice: with no rows of the game's, its stale table marked every vertex invalid and no terrain was drawn) */\n"
"  if (t3p.x > 0.5) o.pos = proj3(o.p, h, o.d, o.ok); else o.pos = proj(o.p, h, o.d, o.ok);\n"
"  return o;\n"
"}\n""uint hsh(uint x, uint y, uint s) { uint h = x * 0x8da6b343u ^ y * 0xd8163841u ^ s * 0xcb1ab31fu; h ^= h >> 13; h *= 0x85ebca6bu; h ^= h >> 16; return h & 255u; }\n"
"float vnoise(float2 p, int shift, uint seed) {   /* as terrain.c t_vnoise: -128..127, lattice 2^shift units */\n"
"  float sc = exp2((float)shift); float2 q = p / sc, fl = floor(q), f = q - fl;\n"
"  int2 b = (org.xy << (13 - shift)) + int2(fl);\n"
"  uint x = (uint)b.x & 1023u, y = (uint)b.y & 1023u, x1 = (x + 1u) & 1023u, y1 = (y + 1u) & 1023u;\n"
"  f = floor(f * 256.0) / 256.0; f = f * f * (3 - 2 * f);\n"
"  float a = hsh(x, y, seed), bb = hsh(x1, y, seed), c = hsh(x, y1, seed), e = hsh(x1, y1, seed);\n"
"  return lerp(lerp(a, bb, f.x), lerp(c, e, f.x), f.y) - 128;\n"
"}\n"
"float2 slope(int2 c) { return float2(hcell(c + int2(1, 0)) - hcell(c - int2(1, 0)), hcell(c + int2(0, 1)) - hcell(c - int2(0, 1))) * 0.5; }\n"
"/* How much of this target pixel the game's frame gives to class k (1 terrain, 2 cloud layer: terrain_apply puts it\n"
"   in the frame's alpha), blended over the 4 frame pixels around it: the shape's edges stay smooth when scaled up */\n"
"Texture2D FR : register(t7);\n"
"float2 framexy(float2 sp) { return (sp - fvp.xy) / fvp.zw * float2(mr0.w, mr1.w); }\n"
"float cls(float2 sp, float k) {\n"

"  float2 f = framexy(sp) - 0.5, fl = floor(f), t = f - fl; int2 i = int2(fl);\n"
"  float a = abs(FR.Load(int3(i, 0)).a * 255 - k) < 0.5, b = abs(FR.Load(int3(i + int2(1, 0), 0)).a * 255 - k) < 0.5;\n"
"  float c = abs(FR.Load(int3(i + int2(0, 1), 0)).a * 255 - k) < 0.5, d = abs(FR.Load(int3(i + int2(1, 1), 0)).a * 255 - k) < 0.5;\n"
"  return lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y);\n"
"}\n"
"/* the background: any of the 3D view's own classes (terrain, clouds, the sky the game left, under the translucent clouds),\n"
"   not what the game drew over it (aircraft, objects, cockpit, HUD: class 0) */\n"
"float bgr(float2 sp) {\n"
"  float2 f = framexy(sp) - 0.5, fl = floor(f), t = f - fl; int2 i = int2(fl);\n"
"  float a = FR.Load(int3(i, 0)).a > 0.5 / 255, b = FR.Load(int3(i + int2(1, 0), 0)).a > 0.5 / 255;\n"
"  float c = FR.Load(int3(i + int2(0, 1), 0)).a > 0.5 / 255, d = FR.Load(int3(i + int2(1, 1), 0)).a > 0.5 / 255;\n"
"  return lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y);\n"
"}\n"
"float bg(float2 sp) { return tcov.w > 0.5 ? 1.0 : bgr(sp); }\n"
"float4 ps_main(V i) : SV_TARGET {\n"
"  if (i.ok < 0.999) discard;\n"
"  if (org.w > 0) { float2 dq = abs(i.p / 8192.0 - ring2.xy); if (max(dq.x, dq.y) < ring.w * 0.96) discard; }   /* (the inner ring draws there) */\n"
"  /* the terrain's own pixels, and the sky the game left (class 3: higher hills, further terrain) */\n"
"  /* (4: under the translucent clouds; tcov.x, terrain=3d: every background pixel, the mesh alone says where the ground is) */\n"
"  float w = tcov.x > 0.5 ? bg(i.pos.xy) : cls(i.pos.xy, 1) + cls(i.pos.xy, 3) + cls(i.pos.xy, 4); if (w <= 0) discard;\n""  /* the far end fades out by ground distance over its last fifth: the mesh ends at one depth along the view, and\n"
"     at the sides of the view its end came and went as the aircraft turned */\n"
"  { float2 dq0 = i.p - cam.xy; float re = fog.w < 0.5 && hzk.x > 0.999 ? max(dot(dq0, farg.xy), 0.0) : length(dq0);   /* (by the fog's own distance: a circle showed through the straight fog) */\n"
"    w *= saturate((misc2.w - re) / (0.2 * misc2.w)); if (w <= 0) discard; }\n"
"  float2 q = i.p / 8192.0, fl = floor(q), f = q - fl; int2 c = int2(fl) + org.xy;\n"
"  /* the haze level, blended between the levels on either side (a step from level to level moved with the rows) */\n"
"  /* by the ground distance from the camera, not the depth along the view as the game's rows have it: the game's\n"
"     fog moved over the ground as the aircraft turned (a hill at the side of the view is nearer in depth) */\n"
"  /* the game's fog by ground distance: none to fog.x, level 1 there rising fog.y levels a unit up to level fog.z (terrain.c\n"
"     follows where the game's rows start and end their haze, smoothed over time: the game hazes by bands of screen\n"
"     rows, and as the aircraft banked its fog moved by hundreds of thousands of units and far hills came and went) */\n"
"  /* tgvm.ini fog (fog.w): 0 by distance straight ahead (the game's: a straight band at the horizon, which slides over the\n"
"     ground as the aircraft turns), 1 by real distance (stays on the ground, but over open sea the band bent down at the\n"
"     sides of a wide view: it looked like the earth's curve) */\n"
"  float2 dq = i.p - cam.xy; float rdist = length(dq), rahead = max(dot(dq, farg.xy), 0.0);\n"
"  /* (above the layer, hzk.x < 1: by the real distance and only the part of it under the layer: the haze is under the clouds;\n"
"     by the ground distance ahead from up there the whole sea went to the haze but for a corner with a straight edge) */\n"
"  float rd = hzk.x < 0.999 ? rdist * hzk.x : fog.w < 0.5 ? rahead : rdist;\n"
"  float hzf = rd < fog.x ? 0 : min(fog.z, 1 + fog.y * (rd - fog.x));\n"
"  if (fog.z < 0.5) hzf = 0;\n"
"  int hz = (int)floor(hzf); float hf = hzf - hz;\n"
"  /* the colour: where a pixel spans more than about a cell, the average of up to 4 x 4 points across it (one\n"
"     point sparkled from frame to frame in the distance) */\n"
"  float2 ex = ddx(i.p), ey = ddy(i.p); float fp = max(length(ex), length(ey));\n"
"  int n = misc.z > 0.5 ? 1 : (int)clamp(ceil(fp / 6000.0), 1, 4);\n"
"  float3 rgb = 0;\n"
"  /* the blend between cells covers 1/edge of the way near the camera (so close up a cell stays a cell, not a\n"
"     smear), all the way where a pixel spans half a cell or more */\n"
"  float ke = misc.z > 0.5 ? 1 : lerp(misc.w, 1, saturate(fp / 4096.0));\n"
"  [loop] for (int sy = 0; sy < n; sy++) [loop] for (int sx = 0; sx < n; sx++) {\n"
"    float2 ps = i.p + ex * ((sx + 0.5) / n - 0.5) + ey * ((sy + 0.5) / n - 0.5);\n"
"    /* close up, the cell edges wander a little (fixed to the ground): straight sharp cell edges made steps on walls */\n"
"    if (misc.x > 0.5 && misc.z < 0.5) ps += float2(vnoise(ps, 11, 6u), vnoise(ps, 11, 7u)) * (25.0 * saturate(2 - fp / 2048.0));\n"
"    float2 qs = ps / 8192.0, fs = floor(qs), ff = qs - fs; int2 cs = int2(fs) + org.xy;\n"
"    float3 c00 = pc(ccell(cs), hz, hf), c10 = pc(ccell(cs + int2(1, 0)), hz, hf);\n"
"    float3 c01 = pc(ccell(cs + int2(0, 1)), hz, hf), c11 = pc(ccell(cs + int2(1, 1)), hz, hf);\n"
"    float2 fs2 = saturate((ff - 0.5) * (outside(cs) ? 1.0 : ke) + 0.5);   /* (cell edges as sharp as the CPU's: terrain.c t_sharp;\n"
"       outside the map, the sea, blended all the way: its cells are noise, and sharp they were the game's blocks) */\n"
"    rgb += lerp(lerp(c00, c10, fs2.x), lerp(c01, c11, fs2.x), fs2.y);\n"
"  }\n"
"  rgb /= n * n;\n"
"  float b = 1;\n"
"  /* the detail noise fades out where a pixel spans its lattice (512 and 2048 units) */\n"
"  float fa = misc.z > 0.5 ? 1 : saturate(2 - fp / 1024.0), fb = misc.z > 0.5 ? 1 : saturate(2 - fp / 256.0);\n"
"  if (misc.x > 0.5) b = 1 + trunc((vnoise(i.p, 11, 4u) * fa + trunc(vnoise(i.p, 9, 3u) / 2) * fb) / 7) / 256.0;\n"
"  /* close up, a finer octave (128 units) so the ground keeps grain where a cell covers much of the view */\n"
"  if (misc.x > 0.5 && misc.z < 0.5) b += vnoise(i.p, 7, 5u) / 4 * saturate(2 - fp / 64.0) / 7 / 256.0;\n"
"  float jump = (abs(ddx(i.p.x)) + abs(ddx(i.p.y)) + abs(ddy(i.p.x)) + abs(ddy(i.p.y))) * misc.y;\n"
"  float shade = saturate((shd.w - jump) / (shd.w - shd.z));\n"
"  if (shd.x > 0 && shade > 0) {\n"
"    float2 g00 = slope(c), g10 = slope(c + int2(1, 0)), g01 = slope(c + int2(0, 1)), g11 = slope(c + int2(1, 1));\n"
"    float2 s = lerp(lerp(g00, g10, f.x), lerp(g01, g11, f.x), f.y) / shd.y;\n"
"    float3 sun = float3(-0.542, -0.542, 0.643);\n"
"    float nl = (-s.x * sun.x - s.y * sun.y + sun.z) / sqrt(dot(s, s) + 1);\n"
"    b *= clamp(1 + shd.x * shade * (nl - sun.z), 0.35, 1.6);\n"
"  }\n"
"  /* light and detail fade out with the fog: the haze is the game's palette remapped, and shading it drew the far\n"
"     hills as white relief */\n"
"  b = lerp(b, 1, saturate(hzf / max(fog.z, 1.0)));\n"
"  /* (terrain=3d: the game's own fog near the cloud layer, tcov.z, which its table puts on the ground's colours only) */\n"
"  if (hzk.y > 0.5) return float4(hzf / max(fog.z, 1.0), org.w / 8.0, 1 - hzf / max(fog.z, 1.0), w);   /* (DBG_TDBG: the terrain's pixels, red by their haze, green by their ring) */\n"
"  return float4(lerp(saturate(rgb * b), cpl2.rgb, tcov.z), w);\n"
"}\n"
"struct Q { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };\n"
"Q vs_quad(uint id : SV_VertexID) { Q o; float2 uv = float2((id << 1) & 2, id & 2); o.uv = uv; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
/* the game's frame, for pictures made without the window (TG_GPU_SHOTS) */
"float4 ps_quad(Q i) : SV_TARGET { return FR.Sample(SL, i.uv); }\n"
/* The cloud layer (rt/terrain.c t_cloud_row): each square row's texture point is a straight function of square x
   (CR: u = x0 + x1 x, v = x2 + x3 x; CRH: haze level + 1, -1 no cloud); a target pixel goes back through the
   turn to the square, between its two rows, and takes the 4 texels around its point, blended */
"Texture2D<float4> CR : register(t8); Texture2D<float> CRH : register(t9);\n"
"Texture2D<uint> CLI : register(t10); Texture2D<uint> CLA : register(t11);\n"
"float3 cltex(int2 t, int hz) {\n"
"  uint b = CLI.Load(int3((t.x >> 6) & 63, (t.y >> 6) & 63, 0));\n"
"  return PAL.Load(int3(CLA.Load(int3((int)(b & 15u) * 64 + (t.x & 63), (int)(b >> 4) * 64 + (t.y & 63), 0)), hz, 0)).rgb;\n"
"}\n"
"float4 ps_cloud(Q i) : SV_TARGET {\n"
"  /* (cpl2.w: the second pass, after the terrain: the translucent layer over it, class 4, that share of the way) */\n"
"  /* (tcov.x, terrain=3d: the whole background is the GPU's: over every background pixel where the plane is, cpl2.w of the way\n"
"     when it is above the terrain and see-through) */\n"
"  float w = tcov.x > 0.5 ? bg(i.p.xy) * (cpl2.w > 0 ? cpl2.w : 1) : cpl2.w > 0 ? cls(i.p.xy, 4) * cpl2.w : cls(i.p.xy, 2);\n"
"  float w1 = 0; if (w <= 0) discard;\n"
"  if (cpl.w > 0.5) {   /* the layer as a plane through the engine's camera: the ray from this pixel to the layer's height */\n"
"    float2 fr = framexy(i.p.xy);\n"
"    float3 cc = float3((fr.x - t3p.z) / t3r0.w, (fr.y - t3p.w) / t3r1.w, 1);\n"
"    float3 D = float3(dot(t3r0.xyz, cc), dot(t3r1.xyz, cc), dot(t3r2.xyz, cc));\n"
"    float s = (-cpl.x - t3c.z) / D.y;\n"
"    if (s > 0) {\n"
"      float2 uv = float2(t3c.x + 256.0 * s * D.x + cpl.y, t3c.y - 256.0 * s * D.z + cpl.z);\n"
"      float2 fr2 = fr - float2(mr0.z, mr1.z); float sy2 = im0.z * fr2.x + im0.w * fr2.y;\n"
"      float hc = CRH.Load(int3(clamp((int)sy2, 0, 2047), 0, 0));   /* (the haze of the game's row at this pixel) */\n"
"      float2 ex = ddx(uv), ey = ddy(uv); float fp = max(length(ex), length(ey)) / 8192.0;\n"
"      int n = (int)clamp(ceil(fp), 1, 8); float3 rgb = 0; float ca = 0;\n"
"      if (tcov.x > 0.5) {\n"
"        /* terrain=3d: the haze by distance along the ray, smooth (the game's rows haze in bands of screen rows, which jumped\n"
"           as the view moved: the clouds flickered), towards the sky's horizon colour; seen from below the texture's clear\n"
"           texels are see-through to the GPU's sky (an opaque painted ceiling looked like a flat picture); far off, where a\n"
"           pixel spans many texels, the texture's mean cover (8 x 8 of them sparkled) */\n"
"        float rd = 256.0 * s * length(D.xz), hzf = rd < fog.x ? 0 : min(fog.z, 1 + fog.y * (rd - fog.x)); if (fog.z < 0.5) hzf = 0;\n"
"        if (hzk.y > 0.5) return float4(1, 0, 1, w);   /* (DBG_TDBG: the cloud plane's pixels magenta) */\n"
"        if (hzk.x < 0.999) hzf *= saturate(hzk.x);   /* (from above: the haze is under the layer, not over its tops; at the game's ramp the cloud floor went to one flat colour) */\n"
"        /* (from above too: the terrain under the layer shows through its clear texels; the clear colour is the texture's own, clrc) */\n"
"        bool see = true; float kd = 1.0 / max(length(cpl2.rgb - clrc.rgb), 0.05);   /* (cpl2.rgb: the clouds' bright colour) */\n"
"        [loop] for (int sy3 = 0; sy3 < n; sy3++) [loop] for (int sx3 = 0; sx3 < n; sx3++) {\n"
"          float2 ps3 = uv + ex * ((sx3 + 0.5) / n - 0.5) + ey * ((sy3 + 0.5) / n - 0.5);\n"
"          float2 q2 = ps3 / 8192.0 - 0.5, f2l = floor(q2), f2 = q2 - f2l; int2 c2 = int2(f2l);\n"
"          float3 t0 = lerp(lerp(cltex(c2, 0), cltex(c2 + int2(1, 0), 0), f2.x), lerp(cltex(c2 + int2(0, 1), 0), cltex(c2 + int2(1, 1), 0), f2.x), f2.y);\n"
"          float a0 = see ? saturate(length(t0 - clrc.rgb) * kd * 1.5) : 1; ca += a0; rgb += t0 * a0;\n"
"        }\n"
"        rgb = ca > 0.001 ? rgb / ca : cpl2.rgb; ca /= n * n;\n"
"        if (see) ca = lerp(ca, tcov.y, saturate((fp - 2) / 6));\n"
"        float3 hzc = PAL.Load(int3((int)skyc.w, (int)clamp(fog.z, 0, 63), 0)).rgb;\n"
"        rgb = lerp(rgb, hzc, saturate(hzf / max(fog.z, 1.0)));\n"
"        return float4(saturate(rgb), w * ca);\n"
"      }\n"
"      if (hc < 0) hc = 0;\n"
"      int hz2 = (int)hc;\n"
"      /* near the horizon a pixel spans many texels: the texels under it averaged (up to 8 x 8 points across it: one point a pixel\n"
"         shimmered as the view pitched) */\n"
"      [loop] for (int sy3 = 0; sy3 < n; sy3++) [loop] for (int sx3 = 0; sx3 < n; sx3++) {\n"
"        float2 ps3 = uv + ex * ((sx3 + 0.5) / n - 0.5) + ey * ((sy3 + 0.5) / n - 0.5);\n"
"        float2 q2 = ps3 / 8192.0 - 0.5, f2l = floor(q2), f2 = q2 - f2l; int2 c2 = int2(f2l);\n"
"        rgb += lerp(lerp(cltex(c2, hz2), cltex(c2 + int2(1, 0), hz2), f2.x), lerp(cltex(c2 + int2(0, 1), hz2), cltex(c2 + int2(1, 1), hz2), f2.x), f2.y);\n"
"      }\n"
"      rgb /= n * n;\n"
"      return float4(rgb, w + w1);\n"
"    }\n"
"  }\n"
"  if (tcov.x > 0.5) discard;   /* (terrain=3d: the plane's own pixels only; the sky is drawn under it) */\n"
"  if (cl3u.w > 0.5) {   /* the layer as one plane: its texel from the homography fitted to all the cloud rows (terrain.c clh) */\n"
"    float2 fr2 = framexy(i.p.xy) - float2(mr0.z, mr1.z);\n"
"    float X = (im0.x * fr2.x + im0.y * fr2.y) / 1000.0, Y = (im0.z * fr2.x + im0.w * fr2.y) / 1000.0;\n"
"    float dn = 1 + cl3v.y * X + cl3v.z * Y;\n"
"    float uu = (cl3u.x + cl3u.y * X + cl3u.z * Y) / dn, vv = (cl3v.w + clhw.x * X + clhw.y * Y) / dn;\n"
"    int hzi = (int)max(CRH.Load(int3(clamp((int)(Y * 1000.0), 0, 2047), 0, 0)), 0.0);   /* (the haze of the row at this pixel) */\n"
"    float2 q3 = float2(uu + clhw.z, vv + clhw.w) - 0.5, fl3 = floor(q3), f33 = q3 - fl3; int2 c3 = int2(fl3);\n"
"    return float4(lerp(lerp(cltex(c3, hzi), cltex(c3 + int2(1, 0), hzi), f33.x), lerp(cltex(c3 + int2(0, 1), hzi), cltex(c3 + int2(1, 1), hzi), f33.x), f33.y), w);\n"
"  }\n""  float2 fr = framexy(i.p.xy) - float2(mr0.z, mr1.z);\n"
"  float sx = im0.x * fr.x + im0.y * fr.y, sy = im0.z * fr.x + im0.w * fr.y;\n"
"  float ty = sy - 0.5; int r0 = (int)floor(ty); float t = ty - r0;\n"
"  float h0 = CRH.Load(int3(r0, 0, 0)), h1 = CRH.Load(int3(r0 + 1, 0, 0));\n"
"  if (h0 < 0 && h1 < 0) discard;\n"
"  if (h0 < 0) { r0++; t = 0; h0 = h1; } else if (h1 < 0) t = 0;\n"
"  float4 a = CR.Load(int3(r0, 0, 0)), b = CR.Load(int3(min(r0 + 1, 2047), 0, 0));\n"
"  float u = lerp(a.x + a.y * sx, b.x + b.y * sx, t), v = lerp(a.z + a.w * sx, b.z + b.w * sx, t);\n"
"  int hz = (int)((t < 0.5 ? h0 : h1) + 0.5);\n"
"  float2 q = float2(u, v) / 8192.0 - 0.5, fl = floor(q), f = q - fl; int2 c = int2(fl);\n"
"  float3 rgb = lerp(lerp(cltex(c, hz), cltex(c + int2(1, 0), hz), f.x), lerp(cltex(c + int2(0, 1), hz), cltex(c + int2(1, 1), hz), f.x), f.y);\n"
"  return float4(rgb, w);\n"
"}\n"
/* Near the cloud layer's height the view whites out: the game swaps from the layer seen from below to the layer seen
   from above in one frame (the pass reuses ring.x: how much, 0..1, and ring2.rgb: the clouds' own average colour) */
"/* terrain=3d: the sky, under the cloud layer and the terrain, over the whole background */\n"
"/* terrain=3d draws its layers (sky, clouds, terrain) into a picture of their own first (tcov.w: every pixel theirs, each\n"
"   layer over the one below by its own cover only), then that picture over the frame by the background's share: drawn\n"
"   straight onto the frame, each layer went over the frame by that share at the edges of what is not background, and\n"
"   the layers under it showed through there (a light rim round the aircraft from the sky under the terrain) */\n"
"Texture2D OFF : register(t18);\n"
"float4 ps_comp(Q i) : SV_TARGET { float w = bgr(i.p.xy); if (w <= 0) discard; return float4(OFF.Load(int3(i.p.xy, 0)).rgb, w); }\n"
"float4 ps_sky(Q i) : SV_TARGET {\n"
"  float w = bg(i.p.xy); if (w <= 0) discard;\n"
"  /* by the direction of this pixel's ray through the engine's camera (world y is down): the game's sky colour overhead, a\n"
"     little deeper towards the zenith, going to the haze at the horizon (the sky colour through the farthest fog level), so\n"
"     the sky turns and tilts with the view (one flat colour looked like a picture behind the aircraft) */\n"
"  float2 fr = framexy(i.p.xy);\n"
"  float3 cc = float3((fr.x - t3p.z) / t3r0.w, (fr.y - t3p.w) / t3r1.w, 1);\n"
"  float3 D = float3(dot(t3r0.xyz, cc), dot(t3r1.xyz, cc), dot(t3r2.xyz, cc));\n"
"  float up = -D.y / length(D);\n"
"  float3 hor = PAL.Load(int3((int)skyc.w, (int)clamp(fog.z, 0, 63), 0)).rgb;\n"
"  float3 rgb = lerp(hor, skyc.rgb, smoothstep(0.0, 0.07, up)) * lerp(1.0, 0.85, saturate(up));   /* (the game's haze is a narrow band at the horizon) */\n"
"  return float4(rgb, w);\n"
"}\n"
"float4 ps_incloud(Q i) : SV_TARGET {\n"
"  float w = (cls(i.p.xy, 1) + cls(i.p.xy, 2) + cls(i.p.xy, 3) + cls(i.p.xy, 4)) * ring.x; if (w <= 0) discard;\n"
"  return float4(ring2.rgb, w);\n"
"}\n";

typedef struct {
    float cam[4], dir[4], mr0[4], mr1[4], vtp[4];
    int32_t org[4];
    float ring[4], ring2[4];
    float farg[4], shd[4], misc[4], fvp[4], im0[4], fog[4], ycv[4], ycv2[4], t3c[4], t3r0[4], t3r1[4], t3r2[4], t3p[4], cl3u[4], cl3v[4], clhw[4], misc2[4], cpl[4], cpl2[4], tcov[4], skyc[4], clrc[4], hzk[4];
} tg_cb;

static int tg_dbg_plain;                           /* (tests: no averaging, for comparing) */
struct tgpu {
    ID3D11Device *dev; ID3D11DeviceContext *ctx;
    ID3D11VertexShader *vs_ring, *vs_quad; ID3D11PixelShader *ps, *ps_quad, *ps_cloud, *ps_incloud, *ps_sky, *ps_comp;
    ID3D11Texture2D *off; ID3D11RenderTargetView *off_rtv; ID3D11ShaderResourceView *off_srv; int ow, oh;   /* (terrain=3d: the layers' own picture) */
    ID3D11Buffer *cb; ID3D11SamplerState *samp, *samp_wrap;
    ID3D11BlendState *blend; ID3D11DepthStencilState *dss; ID3D11RasterizerState *rs;
    ID3D11ShaderResourceView *map_srv[12];          /* tile numbers (heights, colours), atlases, height table, cloud tiles, cloud atlas */
    ID3D11Texture2D *map_tex[12];   /* (7: the height pyramid, 8 x 8 cell averages and their mips) */
    ID3D11Texture2D *cr_tex, *crh_tex; ID3D11ShaderResourceView *cr_srv, *crh_srv;   /* the cloud rows */
    uint32_t map_ver; const terrain_map *map;
    ID3D11Texture2D *pal_tex, *vt_tex; ID3D11ShaderResourceView *pal_srv, *vt_srv;
    uint8_t pal_last[768 + 64 * 256]; int pal_nfog;
    float cloud_rgb[3];                            /* the cloud texture's brightest quarter, averaged (the white-out's colour) */
    float cloud_cover;                             /* (its texels' mean see-through cover, 0..1) */
    int cloud_clear;                               /* the cloud texture's commonest colour (palette index): its clear sky, -1 none */
    ID3D11Texture2D *depth; ID3D11DepthStencilView *dsv; int dw, dh;
};

static void rel(void *p) { if (p) ((IUnknown *)p)->lpVtbl->Release((IUnknown *)p); }
static int tex2d(tgpu *g, int w, int h, DXGI_FORMAT fmt, const void *data, int pitch, int dynamic, ID3D11Texture2D **t, ID3D11ShaderResourceView **s) {
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = fmt; td.SampleDesc.Count = 1;
    td.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
    D3D11_SUBRESOURCE_DATA sd = { data, (UINT)pitch, 0 };
    if (FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, data ? &sd : NULL, t))) return 0;
    return SUCCEEDED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)*t, NULL, s));
}

typedef HRESULT (WINAPI *compile_fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
static ID3DBlob *tg_compile(compile_fn cf, const char *entry, const char *target) {
    ID3DBlob *b = NULL, *err = NULL;
    if (FAILED(cf(tg_src, sizeof tg_src - 1, "terrain_gpu", NULL, NULL, entry, target, 0, 0, &b, &err))) {
        lg("terrain_gpu: %s: %s\n", entry, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
        rel(err); return NULL;
    }
    rel(err); return b;
}
void tgpu_free(tgpu *g) {
    if (!g) return;
    rel(g->vs_ring); rel(g->vs_quad); rel(g->samp_wrap); rel(g->ps); rel(g->ps_quad); rel(g->ps_cloud); rel(g->ps_incloud); rel(g->ps_sky); rel(g->ps_comp); rel(g->off_srv); rel(g->off_rtv); rel(g->off); rel(g->cb); rel(g->samp);
    rel(g->cr_tex); rel(g->crh_tex); rel(g->cr_srv); rel(g->crh_srv);
    rel(g->blend); rel(g->dss); rel(g->rs);
    for (int k = 0; k < 12; k++) { rel(g->map_srv[k]); rel(g->map_tex[k]); }
    rel(g->pal_tex); rel(g->pal_srv); rel(g->vt_tex); rel(g->vt_srv); rel(g->depth); rel(g->dsv);
    free(g);
}
tgpu *tgpu_new(ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    compile_fn cf = dc ? (compile_fn)(void *)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!cf) { lg("terrain_gpu: no shader compiler\n"); return NULL; }
    tgpu *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->dev = dev; g->ctx = ctx;
    ID3DBlob *b;
    int ok = 1;
#define VS(name, field) if ((b = tg_compile(cf, name, "vs_4_0")) != NULL) { ok &= SUCCEEDED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g->field)); rel(b); } else ok = 0;
#define PS(name, field) if ((b = tg_compile(cf, name, "ps_4_0")) != NULL) { ok &= SUCCEEDED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g->field)); rel(b); } else ok = 0;
    VS("vs_ring", vs_ring) VS("vs_quad", vs_quad) PS("ps_main", ps) PS("ps_quad", ps_quad) PS("ps_cloud", ps_cloud) PS("ps_incloud", ps_incloud) PS("ps_sky", ps_sky) PS("ps_comp", ps_comp)
#undef VS
#undef PS
    D3D11_BUFFER_DESC bd; memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof(tg_cb); bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &g->cb));
    D3D11_SAMPLER_DESC sd; memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    ok = ok && SUCCEEDED(ID3D11Device_CreateSamplerState(dev, &sd, &g->samp));
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;   /* (the height pyramid: the map wraps) */
    ok = ok && SUCCEEDED(ID3D11Device_CreateSamplerState(dev, &sd, &g->samp_wrap));
    D3D11_BLEND_DESC bl; memset(&bl, 0, sizeof bl);   /* over the frame by the share the shader gives (cls) */
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ok = ok && SUCCEEDED(ID3D11Device_CreateBlendState(dev, &bl, &g->blend));
    D3D11_DEPTH_STENCIL_DESC ds; memset(&ds, 0, sizeof ds);
    ds.DepthEnable = TRUE; ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; ds.DepthFunc = D3D11_COMPARISON_GREATER;
    ok = ok && SUCCEEDED(ID3D11Device_CreateDepthStencilState(dev, &ds, &g->dss));
    D3D11_RASTERIZER_DESC rd; memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.ScissorEnable = TRUE; rd.DepthClipEnable = TRUE;
    ok = ok && SUCCEEDED(ID3D11Device_CreateRasterizerState(dev, &rd, &g->rs));
    if (!ok) { lg("terrain_gpu: not available\n"); tgpu_free(g); return NULL; }
    lg("terrain_gpu: ready\n");
    return g;
}

/* the map to the GPU (a new version: new textures) */
static int tg_map(tgpu *g, const terrain_map *m) {
    if (g->map == m && g->map_ver == m->version) return 1;
    for (int k = 0; k < 12; k++) { if (k == 4) continue; rel(g->map_srv[k]); rel(g->map_tex[k]); g->map_srv[k] = NULL; g->map_tex[k] = NULL; }
    g->map = NULL;
    /* slots: 0 1 tile numbers (heights, colours), 2 3 their atlases, 4 the height table (tg_tables), 5 6 the cloud
     * tiles and atlas, 7 the height pyramid, 8 9 10 11 the same as 0..3 outside the map (zeros when there is none) */
    static const uint16_t zero_idx[256 * 256]; static const uint8_t zero_blk[1024 * 64];
    int ok = tex2d(g, 256, 256, DXGI_FORMAT_R16_UINT, m->hi, 512, 0, &g->map_tex[0], &g->map_srv[0]) &&
             tex2d(g, 256, 256, DXGI_FORMAT_R16_UINT, m->ci, 512, 0, &g->map_tex[1], &g->map_srv[1]) &&
             tex2d(g, 256, 256, DXGI_FORMAT_R16_UINT, m->nho ? m->hio : zero_idx, 512, 0, &g->map_tex[8], &g->map_srv[8]) &&
             tex2d(g, 256, 256, DXGI_FORMAT_R16_UINT, m->nco ? m->cio : zero_idx, 512, 0, &g->map_tex[9], &g->map_srv[9]);
    if (ok && m->ncl) ok = tex2d(g, 64, 64, DXGI_FORMAT_R16_UINT, m->cli, 128, 0, &g->map_tex[5], &g->map_srv[5]);
    for (int w = 0; w < 5 && ok; w++) {               /* the atlases: 16 blocks across */
        static const int slot_of[5] = { 2, 3, 6, 10, 11 };
        uint32_t n = w == 0 ? m->nh : w == 1 ? m->nc : w == 2 ? m->ncl : w == 3 ? m->nho : m->nco;
        const uint8_t *src = w == 0 ? m->hb : w == 1 ? m->cb : w == 2 ? m->clb : w == 3 ? m->hbo : m->cbo;
        if (!n) { if (w >= 3) ok = tex2d(g, 1024, 64, DXGI_FORMAT_R8_UINT, zero_blk, 1024, 0, &g->map_tex[slot_of[w]], &g->map_srv[slot_of[w]]); continue; }
        int rows = (int)((n + 15) / 16) * 64;
        if (rows > 8192) { lg("terrain_gpu: %u blocks: too many\n", n); ok = 0; break; }
        uint8_t *a = calloc((size_t)1024 * rows, 1);
        if (!a) { ok = 0; break; }
        for (uint32_t bk = 0; bk < n; bk++) for (int y = 0; y < 64; y++)
            memcpy(a + (size_t)((bk >> 4) * 64 + y) * 1024 + (bk & 15) * 64, src + (size_t)bk * 4096 + y * 64, 64);
        ok = tex2d(g, 1024, rows, DXGI_FORMAT_R8_UINT, a, 1024, 0, &g->map_tex[slot_of[w]], &g->map_srv[slot_of[w]]);
        free(a);
    }
    if (ok) {   /* the height pyramid: 4096 x 4096 averages of 8 x 8 cells' height bytes (32768 cells: the map and what is
                 * outside it), as 0..1 of 255, then halved down to 1 x 1 */
        enum { PW = 4096 };
        float *lv[13]; int lw[13]; float *bavg = malloc((size_t)m->nh * 64 * sizeof(float)), *bavgo = m->nho ? malloc((size_t)m->nho * 64 * sizeof(float)) : NULL;
        lv[0] = malloc((size_t)PW * PW * sizeof(float)); lw[0] = PW;
        if (bavg && lv[0] && (!m->nho || bavgo)) {
            for (int o = 0; o < 2; o++) {
                uint32_t nb = o ? m->nho : m->nh; const uint8_t *hb = o ? m->hbo : m->hb; float *ba = o ? bavgo : bavg;
                for (uint32_t b = 0; b < nb; b++) for (int j = 0; j < 8; j++) for (int i = 0; i < 8; i++) {
                    int s = 0; const uint8_t *src = hb + (size_t)b * 4096 + j * 8 * 64 + i * 8;
                    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) s += src[y * 64 + x];
                    ba[b * 64 + j * 8 + i] = s / (64.0f * 255.0f);
                }
            }
            for (int ty = 0; ty < 512; ty++) for (int tx = 0; tx < 512; tx++) {
                int out = ((tx ^ ty) >> 8) & 1;     /* (cells' bit 14 = tiles' bit 8) */
                const float *a = out ? (m->nho ? bavgo + (size_t)m->hio[(ty & 255) * 256 + (tx & 255)] * 64 : NULL) : bavg + (size_t)m->hi[(ty & 255) * 256 + (tx & 255)] * 64;
                for (int j = 0; j < 8; j++) { float *d = lv[0] + (size_t)(ty * 8 + j) * PW + tx * 8; if (a) memcpy(d, a + j * 8, 8 * sizeof(float)); else memset(d, 0, 8 * sizeof(float)); }
            }
            int nl = 1;
            for (; lw[nl - 1] > 1; nl++) {
                int w = lw[nl - 1] / 2; lw[nl] = w; lv[nl] = malloc((size_t)w * w * sizeof(float));
                if (!lv[nl]) break;
                for (int y = 0; y < w; y++) for (int x = 0; x < w; x++) {
                    const float *s = lv[nl - 1] + (size_t)(2 * y) * lw[nl - 1] + 2 * x;
                    lv[nl][(size_t)y * w + x] = (s[0] + s[1] + s[lw[nl - 1]] + s[lw[nl - 1] + 1]) * 0.25f;
                }
            }
            D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
            td.Width = td.Height = PW; td.MipLevels = nl; td.ArraySize = 1; td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd[13];
            for (int k = 0; k < nl; k++) { sd[k].pSysMem = lv[k]; sd[k].SysMemPitch = lw[k] * sizeof(float); sd[k].SysMemSlicePitch = 0; }
            ok = SUCCEEDED(ID3D11Device_CreateTexture2D(g->dev, &td, sd, &g->map_tex[7])) &&
                 SUCCEEDED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->map_tex[7], NULL, &g->map_srv[7]));
            for (int k = 0; k < nl; k++) free(lv[k]);
        } else { free(lv[0]); ok = 0; }
        free(bavg); free(bavgo);
    }
    if (!ok) { lg("terrain_gpu: the map did not go to the GPU\n"); return 0; }
    g->map = m; g->map_ver = m->version;
    lg("terrain_gpu: map %u on the GPU (outside the map: %u height, %u colour blocks)\n", m->version, m->nho, m->nco);
    return 1;
}
/* the palette through each haze level (row 0: none; row k: level k - 1), the height table and the vertical table */
static int tg_tables(tgpu *g, const terrain_gview *v) {
    D3D11_MAPPED_SUBRESOURCE ms;
    if (!g->pal_tex && !tex2d(g, 256, 65, DXGI_FORMAT_R8G8B8A8_UNORM, NULL, 0, 1, &g->pal_tex, &g->pal_srv)) return 0;
    if (!g->vt_tex && !tex2d(g, TG_VT, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, NULL, 0, 1, &g->vt_tex, &g->vt_srv)) return 0;
    if (g->pal_nfog != v->nfog || memcmp(g->pal_last, v->pal, 768) || memcmp(g->pal_last + 768, v->fog, (size_t)v->nfog * 256)) {
        if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->pal_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return 0;
        for (int r = 0; r <= 64; r++) {
            uint8_t *o = (uint8_t *)ms.pData + (size_t)r * ms.RowPitch;
            for (int i = 0; i < 256; i++) {
                int ci = r == 0 || r > v->nfog ? i : v->fog[r - 1][i];
                for (int ch = 0; ch < 3; ch++) o[i * 4 + ch] = (uint8_t)(v->pal[ci * 3 + ch] * 255 / 63);
                o[i * 4 + 3] = 255;
            }
        }
        ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->pal_tex, 0);
        memcpy(g->pal_last, v->pal, 768); memcpy(g->pal_last + 768, v->fog, (size_t)v->nfog * 256); g->pal_nfog = v->nfog;
        g->cloud_rgb[0] = g->cloud_rgb[1] = g->cloud_rgb[2] = 0.9f; g->cloud_clear = -1; g->cloud_cover = 1;
        if (v->map->ncl) {                         /* the white-out's colour: the cloud texture's brightest quarter */
            static uint32_t cnt[256]; memset(cnt, 0, sizeof cnt);
            for (size_t k = 0; k < (size_t)v->map->ncl * 4096; k++) cnt[v->map->clb[k]]++;
            int ord[256]; for (int i = 0; i < 256; i++) ord[i] = i;
            for (int i = 1; i < 256; i++) for (int k = i; k > 0; k--) {
                const uint8_t *a = v->pal + ord[k - 1] * 3, *b = v->pal + ord[k] * 3;
                if (a[0] + a[1] + a[2] >= b[0] + b[1] + b[2]) break;
                int tt = ord[k]; ord[k] = ord[k - 1]; ord[k - 1] = tt;
            }
            double tot = (double)v->map->ncl * 4096 / 4, acc = 0, s[3] = { 0, 0, 0 };
            for (int i = 0; i < 256 && acc < tot; i++) { double n = cnt[ord[i]]; if (acc + n > tot) n = tot - acc; acc += n;
                for (int ch = 0; ch < 3; ch++) s[ch] += n * v->pal[ord[i] * 3 + ch] / 63.0; }
            if (acc > 0) for (int ch = 0; ch < 3; ch++) g->cloud_rgb[ch] = (float)(s[ch] / acc);
            int best = 0; for (int i = 1; i < 256; i++) if (cnt[i] > cnt[best]) best = i;
            g->cloud_clear = best;
            /* (how much of the texture is cloud, as the shader sees through it from below: what a pixel far off, spanning
             * many texels, shows, instead of 8 x 8 of them that sparkled frame to frame) */
            double kd = 0; for (int ch = 0; ch < 3; ch++) { double d = g->cloud_rgb[ch] - v->pal[best * 3 + ch] / 63.0; kd += d * d; }
            kd = 1.0 / fmax(sqrt(kd), 0.05); double sa = 0, sn = 0;
            for (int i = 0; i < 256; i++) if (cnt[i]) { double d2 = 0; for (int ch = 0; ch < 3; ch++) { double d = (v->pal[i * 3 + ch] - v->pal[best * 3 + ch]) / 63.0; d2 += d * d; }
                double a = sqrt(d2) * kd * 1.5; sa += cnt[i] * (a > 1 ? 1 : a); sn += cnt[i]; }
            g->cloud_cover = sn > 0 ? (float)(sa / sn) : 1;
        }
    }
    if (!g->map_tex[4] && !tex2d(g, 256, 1, DXGI_FORMAT_R32_FLOAT, NULL, 0, 1, &g->map_tex[4], &g->map_srv[4])) return 0;
    if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->map_tex[4], 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return 0;
    memcpy(ms.pData, v->htab, sizeof v->htab); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->map_tex[4], 0);
    if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->vt_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return 0;
    float *o = ms.pData;
    for (int i = 0; i < TG_VT; i++) { o[i * 4] = v->vt[i][0]; o[i * 4 + 1] = v->vt[i][1]; o[i * 4 + 2] = v->vt[i][2]; o[i * 4 + 3] = 0; }
    ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->vt_tex, 0);
    if (v->ncr) {                                  /* the cloud rows */
        if (!g->cr_tex && !tex2d(g, TG_CR, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, NULL, 0, 1, &g->cr_tex, &g->cr_srv)) return 0;
        if (!g->crh_tex && !tex2d(g, TG_CR, 1, DXGI_FORMAT_R32_FLOAT, NULL, 0, 1, &g->crh_tex, &g->crh_srv)) return 0;
        if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cr_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return 0;
        memcpy(ms.pData, v->cr, sizeof v->cr); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cr_tex, 0);
        if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->crh_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return 0;
        memcpy(ms.pData, v->crh, sizeof v->crh); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->crh_tex, 0);
    }
    return 1;
}
static int tg_off(tgpu *g, int w, int h) {
    if (g->off_rtv && g->ow == w && g->oh == h) return 1;
    rel(g->off_srv); rel(g->off_rtv); rel(g->off); g->off = NULL; g->off_rtv = NULL; g->off_srv = NULL;
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, NULL, &g->off))) return 0;
    if (FAILED(ID3D11Device_CreateRenderTargetView(g->dev, (ID3D11Resource *)g->off, NULL, &g->off_rtv))) return 0;
    if (FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->off, NULL, &g->off_srv))) return 0;
    g->ow = w; g->oh = h;
    return 1;
}
static int tg_depth(tgpu *g, int w, int h) {
    if (g->dsv && g->dw == w && g->dh == h) return 1;
    rel(g->dsv); rel(g->depth); g->dsv = NULL; g->depth = NULL;
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_D32_FLOAT; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, NULL, &g->depth))) return 0;
    if (FAILED(ID3D11Device_CreateDepthStencilView(g->dev, (ID3D11Resource *)g->depth, NULL, &g->dsv))) return 0;
    g->dw = w; g->dh = h;
    return 1;
}

/* The surface and the cloud layer onto the render target rtv (rt_w x rt_h), whose viewport vp shows the frame (fw x fh,
 * frame_srv) already drawn there; the frame's alpha says which pixels are the terrain's (1) and the clouds' (2). */
void tgpu_draw(tgpu *g, ID3D11RenderTargetView *rtv, int rt_w, int rt_h, const D3D11_VIEWPORT *vp, int fw, int fh,
               ID3D11ShaderResourceView *frame_srv, const terrain_gview *v) {
    if (!g || !v || !v->map || !frame_srv || fw <= 0 || fh <= 0) return;
    if (!tg_map(g, v->map) || !tg_tables(g, v) || !tg_depth(g, rt_w, rt_h)) return;
    /* the rings: as many as reach the far end (ring k: TG_N points 2^k cells apart), all on the grid of the coarsest,
     * whose origin (a multiple of its spacing twice over, near the camera) the cell numbers are counted from */
    /* (with no rows of the game's, above the cloud layer or looking up, the reach the rows last gave: a fixed 4e6 cut the
     * ground seen through the clouds off in a straight line) */
    static double last_dfar = 8e6;
    double dfar = v->terrain_ok ? (v->dist > 0 ? v->dist : 1) / v->id0 : v->e3ok ? (v->alt > v->cloud_alt && v->cloud_alt > 0 ? 6e7 : last_dfar) : 0;   /* (above the layer: as far as the rings go, the haze does the rest) */
    if (v->terrain_ok && dfar > 1e5) last_dfar = dfar;
    /* (looking steeply down the game's rows end close by, and its reach with them: the rings and the far fade stopped
     * short of the ground at the sides of the view, a sawtooth of the mesh's edge with the sky beyond (seen nose down).
     * At least 8e6 map units, and ten times the camera's height) */
    if (v->e3ok) dfar = fmax(dfar, fmax(8e6, 256.0 * 10.0 * fabs(v->e3pos[1])));
    { const char *e = getenv("DBG_DFARSET"); if (e) dfar = atof(e); }   /* (tests: as if the reach were this) */
    if (getenv("DBG_DFAR")) { static double lt; if (now_s() - lt > 0.25) { lt = now_s(); lg("DFAR clear %d cover %.2f cloud %.2f %.2f %.2f vx0 %d vw %d %.0f ok %d e3 %d dist %d dmax %.0f dmin %.0f alt %d cloud %d cam cell %.0f %.0f\n", g->cloud_clear, g->cloud_cover, g->cloud_rgb[0], g->cloud_rgb[1], g->cloud_rgb[2], v->vx0, v->vw, dfar, v->terrain_ok, v->e3ok, v->dist, v->id0 > 0 ? 1 / v->id0 : 0, v->id1 > 0 ? 1 / v->id1 : 0, v->alt, v->cloud_alt, (v->e3pos[0] + 262144.0) * 256.0 / 8192.0, (262144.0 - v->e3pos[2]) * 256.0 / 8192.0); } }
    int nring = 1; while (nring < 8 && (TG_N / 2) * (double)(1 << (nring - 1)) * 8192.0 * 0.9 < dfar * 1.4) nring++;   /* (x 1.4: the far end straight ahead reaches further at the view's sides) */
    int og = 1 << (nring + 1);
    /* the camera on the map: the engine's own with terrain_3d, else the one fitted from the rows */
    double camu = v->e3ok ? (v->e3pos[0] + 262144.0) * 256.0 : v->cx, camv = v->e3ok ? (262144.0 - v->e3pos[2]) * 256.0 : v->cy;
    double ccx = camu / 8192.0, ccy = camv / 8192.0;
    int ox = (int)floor(ccx / og) * og, oy = (int)floor(ccy / og) * og;
    double reach = 0;
    tg_cb c; memset(&c, 0, sizeof c);
    c.cam[0] = (float)(camu - ox * 8192.0); c.cam[1] = (float)(camv - oy * 8192.0); c.cam[2] = (float)v->f; c.cam[3] = (float)v->ccol;
    c.dir[0] = (float)v->fx; c.dir[1] = (float)v->fy; c.dir[2] = (float)v->rx; c.dir[3] = (float)v->ry;
    c.mr0[0] = (float)v->m[0]; c.mr0[1] = (float)v->m[1]; c.mr0[2] = (float)v->m[2]; c.mr0[3] = (float)fw;
    c.mr1[0] = (float)v->m[3]; c.mr1[1] = (float)v->m[4]; c.mr1[2] = (float)v->m[5]; c.mr1[3] = (float)fh;
    c.vtp[0] = (float)v->id0; c.vtp[1] = (float)v->id1; c.vtp[2] = 1024.0f; c.vtp[3] = (float)reach;
    c.org[0] = ox; c.org[1] = oy; c.org[2] = TG_N; c.org[3] = 0;
    c.farg[2] = (float)v->sqw; c.farg[3] = (float)(v->vx0 + v->vw);
    c.shd[0] = (float)v->shade_k; c.shd[1] = (float)v->shade_cell; c.shd[2] = (float)v->fade0; c.shd[3] = (float)v->fade1;
    c.misc[0] = (float)v->noise; c.misc[2] = (float)tg_dbg_plain; c.misc[3] = (float)(v->edge > 1.4 ? 1.4 : v->edge);   /* (3 made steps on walls close up) */ c.misc[1] = vp->Width > 0 ? (float)fw / vp->Width : 1;
    c.fog[0] = (float)v->fog0; c.fog[1] = (float)v->fog1; c.fog[2] = (float)v->foglev; c.fog[3] = (float)v->fogmode;
    {   /* (straight ahead on the map: the engine camera's view axis flattened, else the fitted one) */
        double fx = v->e3ok ? v->e3rot[2] : v->fx, fy = v->e3ok ? -v->e3rot[8] : v->fy, fl = hypot(fx, fy);
        c.farg[0] = (float)(fl > 1e-9 ? fx / fl : 0); c.farg[1] = (float)(fl > 1e-9 ? fy / fl : 0);
    }
    c.ycv[0] = (float)v->ya[0]; c.ycv[1] = (float)v->ya[1]; c.ycv[2] = (float)v->ya[2]; c.ycv[3] = (float)v->ycurve; c.ycv2[0] = (float)v->yb[0]; c.ycv2[1] = (float)v->yb[1];
    if (v->e3ok) {
        c.t3c[0] = c.cam[0]; c.t3c[1] = c.cam[1]; c.t3c[2] = (float)v->e3pos[1]; c.t3c[3] = 0.5f;   /* (the near plane, world units: at 8 the ground nearer than that went, and with the camera on the runway that was the bottom of the view) */
        for (int k = 0; k < 3; k++) { c.t3r0[k] = (float)v->e3rot[k]; c.t3r1[k] = (float)v->e3rot[3 + k]; c.t3r2[k] = (float)v->e3rot[6 + k]; }
        c.t3r0[3] = (float)v->e3fx; c.t3r1[3] = (float)v->e3fy;
        c.t3p[0] = 1; c.t3p[1] = v->seamap ? 0.0f : (float)(1 << v->hshift);   /* (a sea mission's ground is the sea at height 0: its map's heights are left-overs, and above the cloud layer, with no flat rows of the game's, the sea went up out of sight but for the cells outside the map) */
          /* (also where the game drew the ground flat, terrain.c t_flat_row: it does that only with no land in view, so the land keeps its heights and doesn't pop up when turned to) */ c.t3p[2] = (float)v->e3cx; c.t3p[3] = (float)v->e3cy;
    }
    if (v->cl3ok) {
        c.cl3u[0] = (float)v->clh[0]; c.cl3u[1] = (float)v->clh[1]; c.cl3u[2] = (float)v->clh[2]; c.cl3u[3] = 1;
        c.cl3v[1] = (float)v->clh[6]; c.cl3v[2] = (float)v->clh[7]; c.cl3v[3] = (float)v->clh[3];
        c.clhw[0] = (float)v->clh[4]; c.clhw[1] = (float)v->clh[5]; c.clhw[2] = (float)v->clo[0]; c.clhw[3] = (float)v->clo[1];
    }
    if (v->cl3d && v->e3ok) {   /* (the texture's repeat, 2^25 units, kept out of the floats) */
        c.cpl[0] = (float)v->clH; c.cpl[3] = 1; c.cpl2[0] = g->cloud_rgb[0]; c.cpl2[1] = g->cloud_rgb[1]; c.cpl2[2] = g->cloud_rgb[2];
        c.cpl[1] = (float)fmod(fmod(ox * 8192.0 + v->clou, 33554432.0) + 33554432.0, 33554432.0);
        c.cpl[2] = (float)fmod(fmod(oy * 8192.0 + v->clov, 33554432.0) + 33554432.0, 33554432.0);
    }
    /* Below the cloud layer the game's sky is all cloud pixels (class 2): with only its terrain pixels to draw on, the ridges
     * against the sky kept the game's blocky outline (a canyon save: 0 sky pixels, ~160000 cloud). The terrain, all of
     * it below the layer, is nearer than the clouds: with the engine's camera (terrain_3d) and the layer as a plane it may
     * cover them, and the clouds the game's terrain pixels the mesh leaves (getenv DBG_NOTCOV: as before) */
    /* That was only one case of a general limit: the GPU drew only where the game had drawn the same kind of pixel, so every
     * outline (ridges against the sky or clouds, the end of the game's rows) stayed the game's. With terrain=3d the GPU now
     * draws the whole background, every pixel that is the view's own (any class), and the mesh and the cloud plane alone say
     * which is ground, cloud or sky. (DBG_MASK3D: as before.) */
    int full = v->e3ok && !getenv("DBG_MASK3D");
    c.tcov[0] = full ? 1.0f : 0.0f;
    /* (the haze lives under the cloud layer: from above it, a ray to the ground goes through it for layer height / camera height of its length) */
    c.hzk[0] = 1.0f; c.hzk[1] = getenv("DBG_TDBG") ? 1.0f : 0.0f; double hzk_k = 0.7; { const char *e = getenv("DBG_HZK"); if (e) hzk_k = atof(e); }   /* (the game's fog ramp is set for looking across the ground under the layer; from above it, at its own slope, all but the nearest ground went to the haze) */
    /* (the haze must be the same above and below the deck: the game's own ramp both sides, now the terrain is drawn with no rows of the game's too; DBG_HZK=k scales it from above for tests) */
    if (getenv("DBG_HZK") && full && v->map->ncl && v->cloud_alt > 0 && v->alt > v->cloud_alt) c.hzk[0] = (float)(hzk_k * v->cloud_alt / v->alt);
    c.tcov[1] = g->cloud_cover; { const char *e = getenv("DBG_CLCOVER"); if (e) c.tcov[1] = (float)atof(e); } c.tcov[2] = full ? (float)v->cfog : 0.0f;
    /* (the sky's own colour: with a cloud layer, its texture's clear sky, which is what the game shows of the sky below it) */
    /* (above the layer the game's own sky fill, as it shows it: the sky should be blue; below it, the cloud texture's clear sky) */
    { int si = g->cloud_clear >= 0 && v->map->ncl && v->cloud_alt > 0 && v->alt < v->cloud_alt ? g->cloud_clear : (v->skyidx & 255); const uint8_t *p = v->pal + 3 * si;
      for (int k = 0; k < 3; k++) c.skyc[k] = (float)((p[k] << 2 | p[k] >> 4) / 255.0);
      c.skyc[3] = (float)si;
      if (g->cloud_clear >= 0) { const uint8_t *pc = v->pal + 3 * g->cloud_clear;   /* (the clouds' clear texels: see-through from above and below) */
          for (int k = 0; k < 3; k++) { c.clrc[k] = (float)((pc[k] << 2 | pc[k] >> 4) / 255.0); }
          c.clrc[3] = (float)g->cloud_clear; } }
    c.misc2[0] = (float)v->nearb; c.misc2[1] = (float)v->farb; c.misc2[2] = (float)(v->dist > 0 ? v->dist : 1); c.misc2[3] = (float)dfar;
    c.fvp[0] = vp->TopLeftX; c.fvp[1] = vp->TopLeftY; c.fvp[2] = vp->Width; c.fvp[3] = vp->Height;
    double det = v->m[0] * v->m[4] - v->m[1] * v->m[3];   /* (the turn backwards: frame -> square) */
    if (fabs(det) < 1e-9) return;
    c.im0[0] = (float)(v->m[4] / det); c.im0[1] = (float)(-v->m[1] / det); c.im0[2] = (float)(-v->m[3] / det); c.im0[3] = (float)(v->m[0] / det);
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cb, 0);
    /* the view's rectangle on the target */
    double sx = vp->Width / fw, sy = vp->Height / fh;
    /* (to the frame's right edge: the game's turned view is 848 columns of the 854 and left a bar of old pixels) */
    D3D11_RECT sc = { (LONG)(vp->TopLeftX + v->vx0 * sx), (LONG)(vp->TopLeftY + v->vy0 * sy),
                      (LONG)ceil(vp->TopLeftX + vp->Width), (LONG)ceil(vp->TopLeftY + (v->vy0 + v->vh) * sy) };
    float bf[4] = { 0, 0, 0, 0 };
    ID3D11DeviceContext_OMSetBlendState(g->ctx, g->blend, bf, 0xffffffff);
    ID3D11DeviceContext_RSSetState(g->ctx, g->rs);
    ID3D11DeviceContext_RSSetViewports(g->ctx, 1, vp);
    ID3D11DeviceContext_RSSetScissorRects(g->ctx, 1, &sc);
    ID3D11DeviceContext_IASetPrimitiveTopology(g->ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(g->ctx, NULL);
    ID3D11ShaderResourceView *srv[17] = { g->map_srv[0], g->map_srv[1], g->map_srv[2], g->map_srv[3], g->map_srv[4], g->pal_srv, g->vt_srv,
                                          frame_srv, g->cr_srv, g->crh_srv, g->map_srv[5], g->map_srv[6], g->map_srv[7],
                                          g->map_srv[8], g->map_srv[9], g->map_srv[10], g->map_srv[11] };
    ID3D11DeviceContext_VSSetShaderResources(g->ctx, 0, 17, srv);
    ID3D11DeviceContext_PSSetShaderResources(g->ctx, 0, 17, srv);
    ID3D11DeviceContext_VSSetConstantBuffers(g->ctx, 0, 1, &g->cb);
    ID3D11DeviceContext_PSSetConstantBuffers(g->ctx, 0, 1, &g->cb);
    ID3D11DeviceContext_VSSetSamplers(g->ctx, 0, 1, &g->samp);
    ID3D11DeviceContext_PSSetSamplers(g->ctx, 0, 1, &g->samp);
    /* terrain=3d: sky, then the cloud layer if above the camera, the terrain (none above the layer, as the game: unless the
     * layer is see-through there), then the layer if below the camera */
    int clouds = v->map->ncl && v->cloud_alt > 0 && g->cr_srv && g->map_srv[6] && (full ? v->cl3d : v->ncr != 0);
    int above = clouds && v->alt >= v->cloud_alt;
    /* (terrain=3d: the layers into their own picture, then over the frame: tg_off, ps_comp) */
    ID3D11RenderTargetView *drt = rtv;
    if (full && tg_off(g, rt_w, rt_h)) {
        drt = g->off_rtv; float z4[4] = { 0, 0, 0, 0 }; ID3D11DeviceContext_ClearRenderTargetView(g->ctx, drt, z4);
        c.tcov[3] = 1;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { memcpy(ms.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cb, 0); }
    }
    if (full) {
        ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &drt, NULL);
        ID3D11DeviceContext_VSSetShader(g->ctx, g->vs_quad, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g->ctx, g->ps_sky, NULL, 0);
        ID3D11DeviceContext_Draw(g->ctx, 3, 0);
    }
    if (clouds && !(full && above)) {              /* the cloud layer: one triangle over the frame, no depth */
        ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &drt, NULL);
        ID3D11DeviceContext_VSSetShader(g->ctx, g->vs_quad, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g->ctx, g->ps_cloud, NULL, 0);
        ID3D11DeviceContext_Draw(g->ctx, 3, 0);
    }
    if (v->terrain_ok || v->e3ok) {   /* the terrain: near and far meshes, nearest wins (terrain=3d: above the layer too, seen through its clear texels) */
        ID3D11DeviceContext_ClearDepthStencilView(g->ctx, g->dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
        ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &drt, g->dsv);
        ID3D11DeviceContext_OMSetDepthStencilState(g->ctx, g->dss, 0);
        ID3D11DeviceContext_PSSetShader(g->ctx, g->ps, NULL, 0);
        ID3D11DeviceContext_VSSetShader(g->ctx, g->vs_ring, NULL, 0);
        ID3D11DeviceContext_VSSetSamplers(g->ctx, 1, 1, &g->samp_wrap);
        ID3D11ShaderResourceView *hp = g->map_srv[7];
        ID3D11DeviceContext_VSSetShaderResources(g->ctx, 12, 1, &hp);
        double inner = 0; float ic[2] = { 0, 0 };
        for (int k = 0; k < nring; k++) {          /* ring k: centred on the camera's point of its own grid twice over */
            int s2 = 2 << k;
            c.org[3] = k;
            c.ring[0] = (float)(floor(ccx / s2) * s2 - ox); c.ring[1] = (float)(floor(ccy / s2) * s2 - oy);
            c.ring[2] = (float)(TG_N / 2 * (1 << k)); c.ring[3] = (float)inner;
            if (k) { c.ring2[0] = ic[0]; c.ring2[1] = ic[1]; }
            inner = c.ring[2]; ic[0] = c.ring[0]; ic[1] = c.ring[1];
            if (FAILED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) break;
            memcpy(ms.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cb, 0);
            ID3D11DeviceContext_Draw(g->ctx, TG_N * TG_N * 6, 0);
        }
        ID3D11ShaderResourceView *nhp = NULL; ID3D11DeviceContext_VSSetShaderResources(g->ctx, 12, 1, &nhp);
    }
    if (full ? above : (v->cltr > 0 && clouds)) {   /* the layer over the terrain: below the camera (terrain=3d), or see-through (class 4) */
        c.cpl2[3] = full ? (v->cltr > 0 ? (float)v->cltr : 1.0f) : (float)v->cltr;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            memcpy(ms.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cb, 0);
            ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &drt, NULL);
            ID3D11DeviceContext_VSSetShader(g->ctx, g->vs_quad, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g->ctx, g->ps_cloud, NULL, 0);
            ID3D11DeviceContext_Draw(g->ctx, 3, 0);
        }
        c.cpl2[3] = 0;
    }
    if (drt != rtv) {                              /* the layers' picture over the frame, by the background's share */
        c.tcov[3] = 0;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            memcpy(ms.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cb, 0);
            ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &rtv, NULL);
            ID3D11DeviceContext_PSSetShaderResources(g->ctx, 18, 1, &g->off_srv);
            ID3D11DeviceContext_VSSetShader(g->ctx, g->vs_quad, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g->ctx, g->ps_comp, NULL, 0);
            ID3D11DeviceContext_Draw(g->ctx, 3, 0);
            ID3D11ShaderResourceView *noff = NULL; ID3D11DeviceContext_PSSetShaderResources(g->ctx, 18, 1, &noff);
        }
    }
    if (v->map->ncl && v->cloud_alt > 0) {         /* in the cloud layer: white-out over the 3D view (not the cockpit or aircraft) */
        double dz = fabs((double)v->alt - v->cloud_alt);
        { const char *e = getenv("DBG_CLOUDDZ"); if (e) dz = atof(e); }   /* (tests: as if this far from the layer) */
        /* (terrain=3d: as strong as the game's own fog there, 0xc2824 by its level; it whitened the sky well above the layer) */
        double a = full ? 0 : (250.0 - dz) / 220.0;   /* (terrain=3d: none; the game's fog goes on the terrain alone, tcov.z: its table leaves the sky and clouds) */
        if (a > 0) {
            if (a > 1) a = 1;
            c.ring[0] = (float)a; c.ring2[0] = g->cloud_rgb[0]; c.ring2[1] = g->cloud_rgb[1]; c.ring2[2] = g->cloud_rgb[2];
            if (SUCCEEDED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                memcpy(ms.pData, &c, sizeof c); ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->cb, 0);
                ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &rtv, NULL);
                ID3D11DeviceContext_VSSetShader(g->ctx, g->vs_quad, NULL, 0);
                ID3D11DeviceContext_PSSetShader(g->ctx, g->ps_incloud, NULL, 0);
                ID3D11DeviceContext_Draw(g->ctx, 3, 0);
            }
        }
    }
    /* back to what the window's own drawing expects */
    ID3D11DeviceContext_OMSetBlendState(g->ctx, NULL, bf, 0xffffffff);
    ID3D11DeviceContext_OMSetDepthStencilState(g->ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(g->ctx, NULL);
    ID3D11DeviceContext_OMSetRenderTargets(g->ctx, 1, &rtv, NULL);
    ID3D11ShaderResourceView *none[17] = { 0 };
    ID3D11DeviceContext_VSSetShaderResources(g->ctx, 0, 17, none);
    ID3D11DeviceContext_PSSetShaderResources(g->ctx, 0, 17, none);
}

/* ---------- pictures without the window (tests: TG_GPU_SHOTS=WxH) ----------
 * The frame with its terrain marks and the GPU's surface, as the window would show it, at W x H, to a .ppm. */
static tgpu *shot_g; static ID3D11Device *shot_dev; static ID3D11DeviceContext *shot_ctx; static int shot_w, shot_h;
int tgpu_shots_init(void) {
    const char *e = getenv("TG_GPU_SHOTS");
    if (!e || sscanf(e, "%dx%d", &shot_w, &shot_h) != 2 || shot_w <= 0 || shot_h <= 0) return 0;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0, got;
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &shot_dev, &got, &shot_ctx)) &&
        FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &shot_dev, &got, &shot_ctx))) {
        lg("terrain_gpu: no Direct3D 11 device for pictures\n"); return 0; }
    shot_g = tgpu_new(shot_dev, shot_ctx);
    return shot_g != NULL;
}
void tgpu_shot(const uint32_t *px, int w, int h, const char *path) {
    if (!shot_g) return;
    terrain_gview *v = malloc(sizeof *v);
    if (!v) return;
    int have = terrain_gpu_view(v, 0);
    if (!have && getenv("DBG_GVFIT")) lg("GVNONE at %s\n", path);
    ID3D11Texture2D *ft = NULL, *rt = NULL, *st = NULL; ID3D11ShaderResourceView *fs = NULL; ID3D11RenderTargetView *rv = NULL;
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = { px, (UINT)w * 4, 0 };
    ID3D11Device_CreateTexture2D(shot_dev, &td, &sd, &ft);
    if (ft) ID3D11Device_CreateShaderResourceView(shot_dev, (ID3D11Resource *)ft, NULL, &fs);
    td.Width = shot_w; td.Height = shot_h; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Device_CreateTexture2D(shot_dev, &td, NULL, &rt);
    if (rt) ID3D11Device_CreateRenderTargetView(shot_dev, (ID3D11Resource *)rt, NULL, &rv);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(shot_dev, &td, NULL, &st);
    if (fs && rv && st) {
        /* the frame letterboxed to its shape, as the window does */
        double ar = (double)w / h; int ow = shot_w, oh = (int)(shot_w / ar + 0.5);
        if (oh > shot_h) { oh = shot_h; ow = (int)(shot_h * ar + 0.5); }
        D3D11_VIEWPORT vp = { (float)((shot_w - ow) / 2), (float)((shot_h - oh) / 2), (float)ow, (float)oh, 0, 1 };
        float black[4] = { 0, 0, 0, 0 };
        ID3D11DeviceContext_ClearRenderTargetView(shot_ctx, rv, black);
        ID3D11DeviceContext_OMSetRenderTargets(shot_ctx, 1, &rv, NULL);
        ID3D11DeviceContext_RSSetViewports(shot_ctx, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(shot_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetInputLayout(shot_ctx, NULL);
        ID3D11DeviceContext_VSSetShader(shot_ctx, shot_g->vs_quad, NULL, 0);
        ID3D11DeviceContext_PSSetShader(shot_ctx, shot_g->ps_quad, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(shot_ctx, 7, 1, &fs);
        ID3D11DeviceContext_PSSetSamplers(shot_ctx, 0, 1, &shot_g->samp);
        ID3D11DeviceContext_Draw(shot_ctx, 3, 0);
        ID3D11ShaderResourceView *none = NULL; ID3D11DeviceContext_PSSetShaderResources(shot_ctx, 7, 1, &none);
        /* the time to draw the surface and finish it (log: terrain_gpu: draw ms), for the cost per frame; the frame
         * itself is done first so only the surface is timed */
        ID3D11Query *qe = NULL; D3D11_QUERY_DESC qdesc = { D3D11_QUERY_EVENT, 0 }; BOOL done = FALSE;
        ID3D11Device_CreateQuery(shot_dev, &qdesc, &qe);
        if (qe) { ID3D11DeviceContext_End(shot_ctx, (ID3D11Asynchronous *)qe); while (ID3D11DeviceContext_GetData(shot_ctx, (ID3D11Asynchronous *)qe, &done, sizeof done, 0) == S_FALSE) Sleep(0); }
        double tq = now_s();
        if (have) tgpu_draw(shot_g, rv, shot_w, shot_h, &vp, w, h, fs, v);
        if (qe) {
            ID3D11DeviceContext_End(shot_ctx, (ID3D11Asynchronous *)qe);
            while (ID3D11DeviceContext_GetData(shot_ctx, (ID3D11Asynchronous *)qe, &done, sizeof done, 0) == S_FALSE) Sleep(0);
            if (have) lg("terrain_gpu: draw %.2f ms at %dx%d\n", (now_s() - tq) * 1000, shot_w, shot_h);
        }
        rel(qe);
        ID3D11DeviceContext_CopyResource(shot_ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt);
        D3D11_MAPPED_SUBRESOURCE ms;
        if (SUCCEEDED(ID3D11DeviceContext_Map(shot_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &ms))) {
            FILE *f = fopen(path, "wb");
            if (f) {
                fprintf(f, "P6\n%d %d\n255\n", shot_w, shot_h);
                uint8_t *row = malloc((size_t)shot_w * 3);
                for (int y = 0; y < shot_h && row; y++) {
                    const uint8_t *s = (const uint8_t *)ms.pData + (size_t)y * ms.RowPitch;
                    for (int x = 0; x < shot_w; x++) { row[x * 3] = s[x * 4 + 2]; row[x * 3 + 1] = s[x * 4 + 1]; row[x * 3 + 2] = s[x * 4]; }
                    fwrite(row, 1, (size_t)shot_w * 3, f);
                }
                free(row); fclose(f);
            }
            ID3D11DeviceContext_Unmap(shot_ctx, (ID3D11Resource *)st, 0);
        }
    }
    rel(fs); rel(ft); rel(rv); rel(rt); rel(st);
    if (have && getenv("DBG_GPU_AB") && !tg_dbg_plain) {   /* (tests: the same frame without the averaging, *_gpuA.ppm) */
        char p2[300]; snprintf(p2, sizeof p2, "%.*sA.ppm", (int)strlen(path) - 4, path);
        tg_dbg_plain = 1; tgpu_shot(px, w, h, p2); tg_dbg_plain = 0;
    }
    free(v);
}
