// HLSL for handing the scene to a Minecraft shader pack (src/iris/bridge.h). Compiled after
// kSceneShader (scene_hlsl.h), whose vertex shaders' outputs these geometry shaders read.
//
// With a pack chosen, the world is drawn once more through these: each triangle as the add-on's own
// vertex shader placed it is written to a buffer (stream output) as Minecraft vertices: Minecraft's
// axes (y up), real metres from the pack's scene origin, a colour per vertex (worked out as the
// pixel shader would, for the whole vertex), the material's cell in the pack's atlas and the block
// id the pack knows it by, full sky light. A triangle is always written as three vertices; one left
// out is not written: what the pixel shader would discard, and what is neither close to the eye nor
// seen (outside the view, or smaller than a quarter of a pixel). The add-on learns how many were
// written from the card a frame or two later, and has the buffer cleared ahead of them each frame:
// the pack draws as many as it expects, those past the end are zeros, triangles of no size. The
// triangles go on to the depth buffer as well, so that what is laid over the pack's picture (lamps,
// the plan, labels) is hidden where it should be.
#pragma once

namespace n3d
{
inline const char kPackShader[] = R"hlsl(
// ---- the scene for a shader pack ------------------------------------------------------------
cbuffer Cap : register(b2) {
  float4 cap_o;       // xy the scene origin relative to the camera (Mercator m), z real metres per Mercator metre, w the origin's height (scaled m)
  float4 cap_land;    // the land's picture: xy its middle (relative to the camera, Mercator m), z texels across, w its finest texel (real m)
  float4 cap_land2;   // x how far from its middle its texels keep that size (real m), y how fast they grow beyond, zw unused
  float4 cap_view;    // xy half the picture in pixels, z how far from the eye everything is kept, seen or not (real m: what the pack's shadows reach), w the least area kept (pixels)
  float4 cap_lamp;    // the street lamps' light (cap_lamps): xy its middle relative to the camera (Mercator m), z 1 / its half size, w how strong (0 by day)
  float4 cap_cell[8]; // per material (bridge.h CapMaterial): xy its cell's corner in the pack's atlas, z the cell's size, w the block id
  float4 cap_mid[8];  // ... xy the cell's middle, z the block light it is lit with (0..240), w the light it gives (0..15)
};
// (scene_hlsl.h, CapRasterVertex: its fields as the stream output takes them, 44 bytes, and `leaf`,
// for the rasteriser only: the trees' cutout in the depth buffer, ps_tree_capture_depth)
#define CapOut CapRasterVertex
// The light the street lamps throw on the ground about them, seen from above (ps_pack_lamp_light): a
// pack lights what is near a lamp by its block light, which Minecraft gives every vertex
Texture2D<float> cap_lamps : register(t27);
float cap_block(float2 xy) {
  if (cap_lamp.w <= 0.0) return 0.0;
  float2 uv = (xy - cap_lamp.xy) * cap_lamp.z * float2(0.5, -0.5) + 0.5;
  if (any(uv < 0.0) || any(uv > 1.0)) return 0.0;
  return 240.0 * saturate(cap_lamps.SampleLevel(samp0, uv, 0.0) * cap_lamp.w);
}
static const int CAP_STONE = 0, CAP_METAL = 1, CAP_LEAVES = 2, CAP_WATER = 3, CAP_GLASS = 4, CAP_LAMP = 5, CAP_VEHICLE = 6, CAP_VEHICLE_METAL = 7;

uint cap_snorm4(float4 v) { int4 q = int4(round(clamp(v, -1.0, 1.0) * 127.0)); return (uint(q.x) & 255u) | ((uint(q.y) & 255u) << 8) | ((uint(q.z) & 255u) << 16) | ((uint(q.w) & 255u) << 24); }
uint cap_unorm4(float4 v) { uint4 q = uint4(round(saturate(v) * 255.0)); return q.x | (q.y << 8) | (q.z << 16) | (q.w << 24); }
uint cap_half2(float2 v) { return f32tof16(v.x) | (f32tof16(v.y) << 16); }
uint cap_short2(int a, int b) { return (uint(a) & 65535u) | ((uint(b) & 65535u) << 16); }
uint cap_byte4(int4 v) { return (uint(v.x) & 255u) | ((uint(v.y) & 255u) << 8) | ((uint(v.z) & 255u) << 16) | ((uint(v.w) & 255u) << 24); }

// the add-on's place (relative to the camera, Mercator metres, heights scaled) to the pack's
float3 cap_pos(float3 w) { float s = cap_o.z; return float3((w.x - cap_o.x) * s, (w.z - cap_o.w) * s, -(w.y - cap_o.y) * s); }
float3 cap_dir(float3 n) { float l = length(n); n = l > 1e-6 ? n / l : float3(0.0, 0.0, 1.0); return float3(n.x, n.z, -n.y); }

CapOut cap_out(float4 sp, float3 w, float3 n, float3 col, float2 uv, float2 mid, int block, float block_light, float emits) {
  CapOut o;
  o.leaf = float3(0.0, 0.0, 0.0);
  o.sp = sp;
  o.p = cap_pos(w);
  float3 m = cap_dir(n);
  o.n = cap_snorm4(float4(m, 0.0));
  o.c = cap_unorm4(float4(col, 1.0));
  o.uv = cap_half2(uv);
  o.lm = cap_short2((int)block_light, 240);
  o.ent = cap_short2(block, 0);
  o.mid = cap_half2(mid);
  float3 t = abs(m.y) > 0.9 ? float3(1.0, 0.0, 0.0) : normalize(float3(-m.z, 0.0, m.x));
  o.tan = cap_snorm4(float4(t, 1.0));
  o.mb = cap_byte4(int4(0, 0, 0, (int)emits));
  return o;
}
// the street lamps' light (cap_block), or a platform lamp's (scene_hlsl.h platform_light), as block light
float cap_block_at(float3 w) {
  float3 pl = platform_light(float3(0.0, 0.0, 1.0), w);
  return max(cap_block(w.xy), 240.0 * saturate(dot(pl, float3(0.3, 0.5, 0.2)) * 1.25));
}
// a vertex of a material from the atlas
CapOut cap_vertex(float4 sp, float3 w, float3 n, float3 col, int mat) {
  float4 c = cap_cell[mat], m = cap_mid[mat];
  return cap_out(sp, w, n, col, m.xy, m.xy, (int)c.w, max(m.z, cap_block_at(w)), m.w);
}
// The land's picture: its texels the finest size out to cap_land2.x from its middle, then growing
// (by cap_land2.y per metre), so that one picture reaches from the eye's feet to the horizon.
float cap_warp(float d) {
  float a = cap_land.w, r0 = cap_land2.x, k = cap_land2.y, m = abs(d);
  float t = m <= r0 ? m / a : r0 / a + log(1.0 + k * (m - r0) / a) / k;
  return d < 0.0 ? -t : t;
}
float cap_unwarp(float t) {
  float a = cap_land.w, r0 = cap_land2.x, k = cap_land2.y, m = abs(t);
  float d = m <= r0 / a ? m * a : r0 + a * (exp(k * (m - r0 / a)) - 1.0) / k;
  return t < 0.0 ? -d : d;
}
float2 cap_land_uv(float2 xy) {
  float2 d = (xy - cap_land.xy) * cap_o.z;
  return float2(0.5 + cap_warp(d.x) / cap_land.z, 0.5 - cap_warp(d.y) / cap_land.z);
}
CapOut cap_land_vertex(float4 sp, float3 w, float3 n) {
  float2 uv = cap_land_uv(w.xy);
  return cap_out(sp, w, n, float3(1.0, 1.0, 1.0), uv, uv, -1, cap_block(w.xy), 0.0);
}
// Texture coordinates that repeat (a facade's windows, the sleepers): the whole repeats the
// triangle's lowest corner is past taken off all three, so that what a vertex keeps (a half float)
// stays near 0, where its fraction is exact
void cap_unwrap(inout float2 a, inout float2 b, inout float2 c) {
  float2 base = floor(min(a, min(b, c)));
  a -= base; b -= base; c -= base;
}
// a triangle, unless left out
void cap_emit(inout TriangleStream<CapOut> s, CapOut a, CapOut b, CapOut c, bool keep) {
  if (!keep) return;
  s.Append(a); s.Append(b); s.Append(c);
  s.RestartStrip();
}
// Whether a triangle (its corners as the view sees them, its middle) is wanted: close to the eye
// always (it may throw a shadow into the view), otherwise if it is in the view and not too small
bool cap_seen_area(float4 a, float4 b, float4 c, float3 mid, float least) {
  if (length(mid.xy - eye.xy) * cap_o.z < cap_view.z) return true;
  if ((a.x < -a.w && b.x < -b.w && c.x < -c.w) || (a.x > a.w && b.x > b.w && c.x > c.w) || (a.y < -a.w && b.y < -b.w && c.y < -c.w) ||
      (a.y > a.w && b.y > b.w && c.y > c.w) || (a.w <= 0.0 && b.w <= 0.0 && c.w <= 0.0)) return false;
  if (a.w <= 0.0 || b.w <= 0.0 || c.w <= 0.0) return true; // (across the eye's plane)
  float2 pa = a.xy / a.w * cap_view.xy, pb = b.xy / b.w * cap_view.xy, pc = c.xy / c.w * cap_view.xy;
  float2 e1 = pb - pa, e2 = pc - pa;
  return abs(e1.x * e2.y - e1.y * e2.x) * 0.5 >= least;
}
// A vertex shader leaves a thing out by sending its corners behind the near plane, to this one point
// (vs_building: out of range, over the railway, a tower's underside; vs_track: a pier on a road;
// vs_tlight). Its place (w) stays where it was, and near the eye cap_seen_area would keep it: a
// triangle with a corner there is dropped.
bool cap_hidden(float4 a, float4 b, float4 c) {
  const float4 gone = float4(0.0, 0.0, -1.0, 1.0);
  return all(a == gone) || all(b == gone) || all(c == gone);
}
#define CAP_HIDDEN(v) cap_hidden(v[0].p, v[1].p, v[2].p)
#define CAP_SEEN(v) cap_seen_area(v[0].p, v[1].p, v[2].p, (v[0].w + v[1].w + v[2].w) / 3.0, cap_view.w)
// (the small things there are many of, trees, cars, lamps: left out sooner, at four times the area)
#define CAP_SEEN_SMALL(v) cap_seen_area(v[0].p, v[1].p, v[2].p, (v[0].w + v[1].w + v[2].w) / 3.0, cap_view.w * 4.0)
float3 cap_face(float3 a, float3 b, float3 c) { float3 n = cross(b - a, c - a); float l = length(n); return l > 1e-12 ? n / l : float3(0.0, 0.0, 1.0); }
float cap_water_at(float2 xy) { float4 m = world_map_lod(xy, 4.0 / cap_o.z); return m.a >= 0.0 ? m.a : 0.0; }
// the same over some 20 m (for how deep the bed lies: no pits along a ragged shore)
float cap_water_soft(float2 xy) { float4 m = world_map_lod(xy, 20.0 / cap_o.z); return m.a >= 0.0 ? m.a : 0.0; }

// ---- the land
[maxvertexcount(3)]
void gs_cap_ground(triangle GndV v[3], inout TriangleStream<CapOut> s) {
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    // well inside the water the land lies down to a metre and a half below it (the pack sees water
    // with depth to it); towards the shore it rises to the water's edge
    float3 w = v[k].w;
    w.z -= 1.5 / cap_o.z * smoothstep(0.8, 1.0, cap_water_soft(w.xy));
    o[k] = cap_land_vertex(v[k].p, w, v[k].n);
  }
  cap_emit(s, o[0], o[1], o[2], true);
}
[maxvertexcount(3)]
void gs_cap_terrain(triangle TerV v[3], inout TriangleStream<CapOut> s) {
  cap_emit(s, cap_land_vertex(v[0].p, v[0].w, v[0].n), cap_land_vertex(v[1].p, v[1].w, v[1].n), cap_land_vertex(v[2].p, v[2].w, v[2].n), true);
}
// the land around the live image (the old ground): what lies under the image is the image's
[maxvertexcount(3)]
void gs_cap_around(triangle TerV v[3], inout TriangleStream<CapOut> s) {
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  bool keep = abs(c.x) > foot.x || abs(c.y) > foot.y;
  cap_emit(s, cap_land_vertex(v[0].p, v[0].w, v[0].n), cap_land_vertex(v[1].p, v[1].w, v[1].n), cap_land_vertex(v[2].p, v[2].w, v[2].n), keep);
}
// The water: of each of the land's triangles the part where the map has half of it water or more,
// cut along that line (between the corners, where the share passes a half): a shore that follows
// the map, not the triangles' teeth. The surface a few centimetres over the land as the elevation
// has it.
CapOut cap_water_vertex(float4 sp, float3 w) {
  w.z += 0.03 / cap_o.z;
  return cap_vertex(sp, w, float3(0.0, 0.0, 1.0), float3(0.25, 0.46, 0.89), CAP_WATER);
}
// the point on the edge from a to b where the share is a half (da, db: the shares less a half)
void cap_water_edge(GndV a, GndV b, float da, float db, out float3 w, out float4 sp) {
  float t = saturate(da / (da - db));
  w = lerp(a.w, b.w, t);
  sp = lerp(a.p, b.p, t);
}
// the part of the triangle (a, b, c) on a's side of the line, when a is the only corner on it (da >= 0, db, dc < 0)
void cap_water_one(inout TriangleStream<CapOut> s, GndV a, GndV b, GndV c, float da, float db, float dc) {
  float3 wb, wc; float4 pb, pc;
  cap_water_edge(a, b, da, db, wb, pb);
  cap_water_edge(a, c, da, dc, wc, pc);
  s.Append(cap_water_vertex(a.p, a.w)); s.Append(cap_water_vertex(pb, wb)); s.Append(cap_water_vertex(pc, wc)); s.RestartStrip();
}
// ... when a and b are on it, c not (a quad: two triangles)
void cap_water_two(inout TriangleStream<CapOut> s, GndV a, GndV b, GndV c, float da, float db, float dc) {
  float3 wbc, wca; float4 pbc, pca;
  cap_water_edge(b, c, db, dc, wbc, pbc);
  cap_water_edge(c, a, dc, da, wca, pca);
  CapOut oa = cap_water_vertex(a.p, a.w), ob = cap_water_vertex(b.p, b.w), obc = cap_water_vertex(pbc, wbc), oca = cap_water_vertex(pca, wca);
  s.Append(oa); s.Append(ob); s.Append(obc); s.RestartStrip();
  s.Append(oa); s.Append(obc); s.Append(oca); s.RestartStrip();
}
[maxvertexcount(6)]
void gs_cap_water(triangle GndV v[3], inout TriangleStream<CapOut> s) {
  if (abs(cap_face(v[0].w, v[1].w, v[2].w).z) <= 0.5) return; // (a skirt hung down)
  float d0 = cap_water_at(v[0].w.xy) - 0.5, d1 = cap_water_at(v[1].w.xy) - 0.5, d2 = cap_water_at(v[2].w.xy) - 0.5;
  bool i0 = d0 >= 0.0, i1 = d1 >= 0.0, i2 = d2 >= 0.0;
  int n = (i0 ? 1 : 0) + (i1 ? 1 : 0) + (i2 ? 1 : 0);
  if (n == 0) return;
  if (n == 3) {
    s.Append(cap_water_vertex(v[0].p, v[0].w)); s.Append(cap_water_vertex(v[1].p, v[1].w)); s.Append(cap_water_vertex(v[2].p, v[2].w)); s.RestartStrip();
    return;
  }
  // (the corners turned round, keeping the triangle's winding, so that the one alone is first)
  if (n == 1) {
    if (i0) cap_water_one(s, v[0], v[1], v[2], d0, d1, d2);
    else if (i1) cap_water_one(s, v[1], v[2], v[0], d1, d2, d0);
    else cap_water_one(s, v[2], v[0], v[1], d2, d0, d1);
  } else {
    if (!i2) cap_water_two(s, v[0], v[1], v[2], d0, d1, d2);
    else if (!i0) cap_water_two(s, v[1], v[2], v[0], d1, d2, d0);
    else cap_water_two(s, v[2], v[0], v[1], d2, d0, d1);
  }
}

// ---- the railway: beds, rails, decks, platforms, canopies, what stands by the track
void cap_track_look(int k, float4 c, out float3 col, out int mat) {
  mat = CAP_STONE;
  col = float3(0.71, 0.70, 0.67); // concrete
  if (k == 0) col = float3(0.40, 0.37, 0.34);      // ballast with its sleepers
  else if (k == 1) col = float3(0.42, 0.39, 0.36);
  else if (k == 2) { col = float3(0.46, 0.46, 0.48); mat = CAP_METAL; } // a rail
  else if (k == 4) col = float3(0.66, 0.65, 0.62);  // a deck
  else if (k == 5) col = float3(0.76, 0.75, 0.72);  // a platform
  else if (k >= 24 && k <= 29) // a continuous platform's bands (platform_adapter.h; as ps_track)
    col = k == 24 ? float3(0.76, 0.75, 0.72) : k == 25 ? float3(0.92, 0.91, 0.87) : k == 26 ? float3(0.94, 0.77, 0.18) : k == 27 ? float3(0.88, 0.71, 0.26) : float3(0.71, 0.70, 0.67);
  else if (k == 6) col = float3(0.60, 0.59, 0.57);
  else if (k == 7) col = float3(0.40, 0.46, 0.52);
  else if (k == 8) col = float3(0.78, 0.78, 0.76);
  else if (k == 9) col = float3(0.24, 0.26, 0.28);
  else if (k == 10) col = float3(0.07, 0.07, 0.08);
  else if (k == 11) col = float3(0.05, 0.05, 0.06); // a signal's face
  else if (k == 15) col = float3(0.50, 0.50, 0.38); // an embankment's side: soil
  else if (k == 16) col = float3(0.07, 0.19, 0.42); // a name board
  else if (k == 17) col = float3(0.36, 0.25, 0.15); // a bench
  else if (k == 18) { col = float3(0.86, 0.86, 0.82); mat = CAP_LAMP; } // a platform lamp
  else if (k == 21) col = float3(0.46, 0.55, 0.60); // a stair's glazed housing
  else if (k == 22) { col = float3(0.30, 0.32, 0.35); mat = CAP_METAL; } // a railing
}
// The mouth of a covered ramp (k 12) as ps_track draws it: the dark of the tunnel where |u| <= 0.86
// and v <= 1.98, a concrete frame round it. The mouth is one upright rectangle across the track
// (tracks.h: wall(..., -1.1, 1.1, 0, roof, mat::portal), u across, v up), two triangles; over a
// triangle everything is an affine function of (u, v), and so over the whole rectangle. Its pieces
// (the dark, the frame's two sides and its top) are written as quads from the one of its triangles with
// two corners at its foot, and nothing from the other.
// The face as a function of (u, v): its place on the screen (p) and in the world (w) at the corner a
// (uv a) and how they change along u (pu, wu) and v (pv, wv); the block light it is lit with (one for
// the whole mouth, a few metres across: as cap_vertex has it at its middle).
struct TrkFace { float2 a; float4 p, pu, pv; float3 w, wu, wv, n; float light; };
CapOut trk_corner(TrkFace f, float2 q, float3 col) {
  float2 d = q - f.a;
  float4 c = cap_cell[CAP_STONE], m = cap_mid[CAP_STONE];
  return cap_out(f.p + f.pu * d.x + f.pv * d.y, f.w + f.wu * d.x + f.wv * d.y, f.n, col, m.xy, m.xy, (int)c.w, f.light, m.w);
}
// a rectangle of the face (u0..u1 by v0..v1) as a strip of four, wound as the face's triangles are
// (ccw: as u then v turn)
void trk_rect(inout TriangleStream<CapOut> s, TrkFace f, float u0, float u1, float v0, float v1, bool ccw, float3 col) {
  if (u1 - u0 <= 1e-4 || v1 - v0 <= 1e-4) return;
  float2 c0 = float2(u0, v0), c2 = float2(u1, v1);
  float2 c1 = ccw ? float2(u1, v0) : float2(u0, v1), c3 = ccw ? float2(u0, v1) : float2(u1, v0);
  s.Append(trk_corner(f, c0, col)); s.Append(trk_corner(f, c1, col)); s.Append(trk_corner(f, c3, col)); s.Append(trk_corner(f, c2, col));
  s.RestartStrip();
}
// (sixteen corners at most: the mouth's four quads)
[maxvertexcount(16)]
void gs_cap_track(triangle TrkV v[3], inout TriangleStream<CapOut> s) {
  if (CAP_HIDDEN(v)) return; // (left out by vs_track: a pier on a road)
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  int k0 = (int)(v[0].kuv.x + 0.5);
  bool keep = length(c.xy - eye.xy) <= rng.x && k0 != 13 && k0 != 14 && k0 != 0 && k0 != 4 && CAP_SEEN(v); // (as ps_track: out to the models' range; no plans; the beds' tops: gs_cap_trackbed)
  if (!keep) return;
  // A wall under a ramp: open where ps_track opens it, where a road passes under it with headroom
  // (vs_track: c.r how high the ramp's underside is, real metres), by the triangle's middle
  if (k0 == 23) {
    float head = (v[0].c.r + v[1].c.r + v[2].c.r) / 3.0;
    if (head > 2.6 && (road_at(c.xy) || road_at(c.xy + float2(1.5, 0.0) * tile_p.x) || road_at(c.xy - float2(1.5, 0.0) * tile_p.x))) return;
  }
  if (k0 == 12) {
    float2 a = v[0].kuv.yz, b = v[1].kuv.yz, e = v[2].kuv.yz;
    float d = (b.x - a.x) * (e.y - a.y) - (e.x - a.x) * (b.y - a.y);
    if (abs(d) > 1e-6) { // (else, a triangle of no extent across or up: as the other parts are)
      float u0 = min(a.x, min(b.x, e.x)), u1 = max(a.x, max(b.x, e.x)), v0 = min(a.y, min(b.y, e.y)), v1 = max(a.y, max(b.y, e.y));
      float half_v = 0.5 * (v0 + v1);
      int low = (a.y < half_v ? 1 : 0) + (b.y < half_v ? 1 : 0) + (e.y < half_v ? 1 : 0);
      if (low == 2) {
        // (the plane through the three corners: along b - a and e - a, solved for u and v)
        float2 ab = b - a, ae = e - a;
        TrkFace f;
        f.a = a; f.p = v[0].p; f.w = v[0].w; f.n = v[0].n;
        f.light = max(cap_mid[CAP_STONE].z, cap_block_at(c));
        f.pu = ((v[1].p - v[0].p) * ae.y - (v[2].p - v[0].p) * ab.y) / d;
        f.pv = ((v[2].p - v[0].p) * ab.x - (v[1].p - v[0].p) * ae.x) / d;
        f.wu = ((v[1].w - v[0].w) * ae.y - (v[2].w - v[0].w) * ab.y) / d;
        f.wv = ((v[2].w - v[0].w) * ab.x - (v[1].w - v[0].w) * ae.x) / d;
        float3 frame = float3(0.71, 0.70, 0.67) * 0.92, dark = float3(0.035, 0.035, 0.045);
        float top = min(1.98, v1);
        trk_rect(s, f, max(u0, -0.86), min(u1, 0.86), v0, top, d > 0.0, dark); // the dark of the tunnel
        trk_rect(s, f, u0, min(u1, -0.86), v0, top, d > 0.0, frame);           // the frame: its sides
        trk_rect(s, f, max(u0, 0.86), u1, v0, top, d > 0.0, frame);
        trk_rect(s, f, u0, u1, max(v0, 1.98), v1, d > 0.0, frame);             // ... and its top
      }
      return;
    }
  }
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    float3 col; int mat;
    cap_track_look((int)(v[k].kuv.x + 0.5), v[k].c, col, mat);
    o[k] = cap_vertex(v[k].p, v[k].w, v[k].n, col, mat);
    if (k0 == 16 && v[k].kuv.y >= 1.0) {
      // Station boards occupy the lower half of the pack's 1024-square atlas.
      float slot = floor(v[k].kuv.y) - 1.0;
      float2 origin = float2(fmod(slot, 4.0) * 256.0, 512.0 + floor(slot / 4.0) * 32.0);
      float2 local = float2(frac(v[k].kuv.y), v[k].kuv.z);
      o[k].uv = cap_half2((origin + 0.5 + local * float2(255.0, 31.0)) / 1024.0);
      o[k].mid = cap_half2((origin + float2(128.0, 16.0)) / 1024.0);
      o[k].c = 0xffffffffu;
    }
  }
  cap_emit(s, o[0], o[1], o[2], keep);
}
// The tops of the beds (ballast) and of the decks (slab): their sleepers, and the rails where they are
// not models, from the track's texture (bridge.h make_track_texture): across it the bed from edge to
// edge, along it a sleeper a repeat; the vertex colour the bed's (the texture is pale, its sleepers dark)
[maxvertexcount(3)]
void gs_cap_trackbed(triangle TrkV v[3], inout TriangleStream<CapOut> s) {
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  int k0 = (int)(v[0].kuv.x + 0.5);
  bool keep = length(c.xy - eye.xy) <= rng.x && (k0 == 0 || k0 == 4) && !CAP_HIDDEN(v) && CAP_SEEN(v);
  float2 uv[3];
  [unroll] for (int k = 0; k < 3; k++)
    uv[k] = float2(v[k].kuv.z * 0.5 + 0.5, v[k].kuv.y / max(tile_q.z, 1e-6));
  cap_unwrap(uv[0], uv[1], uv[2]);
  float4 cell = cap_cell[CAP_STONE];
  float3 col = k0 == 0 ? float3(0.56, 0.53, 0.50) : float3(0.82, 0.81, 0.78);
  CapOut o[3];
  [unroll] for (int j = 0; j < 3; j++)
    o[j] = cap_out(v[j].p, v[j].w, v[j].n, col, uv[j], uv[j], (int)cell.w, cap_block(v[j].w.xy), 0.0);
  cap_emit(s, o[0], o[1], o[2], keep);
}
// the railway beyond the models: flat ribbons
[maxvertexcount(3)]
void gs_cap_far(triangle FarV v[3], inout TriangleStream<CapOut> s) {
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  bool keep = length(c.xy - eye.xy) >= rng.x && CAP_SEEN(v);
  float3 fn = cap_face(v[0].w, v[1].w, v[2].w);
  if (fn.z < 0.0) fn = -fn;
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    float u = v[k].ku.x;
    float3 col = u > 2.5 ? float3(0.50, 0.50, 0.49) : (u > 1.0 ? float3(0.66, 0.65, 0.62) : float3(0.45, 0.42, 0.39));
    o[k] = cap_vertex(v[k].p, v[k].w, u > 2.5 ? fn : float3(0.0, 0.0, 1.0), col, CAP_STONE);
  }
  cap_emit(s, o[0], o[1], o[2], keep);
}

// ---- buildings: only what lies in the tile's own square (a building near the edge is in two
// tiles' data; ps_building leaves out the copy outside), by the triangle's middle
// A building's colour at a vertex, as facade_of (scene_hlsl.h) has it for its style and part: the
// wall's material, a roof's covering; a wall's windows (too fine for a vertex) as their share of it
float3 cap_building_look(BldV i, float3 n, bool windows) {
  uint part = i.sp.x, style = i.sp.y;
  float rnd = i.q.w;
  float r1 = frac(rnd * 13.7), r2 = frac(rnd * 7.31), r3 = frac(rnd * 3.17);
  static const float3 BRICK[4] = { float3(0.55, 0.27, 0.20), float3(0.47, 0.22, 0.17), float3(0.62, 0.36, 0.26), float3(0.40, 0.26, 0.22) };
  static const float3 STONE[4] = { float3(0.80, 0.76, 0.68), float3(0.70, 0.70, 0.68), float3(0.86, 0.84, 0.78), float3(0.62, 0.60, 0.57) };
  static const float3 TINT[4] = { float3(0.30, 0.48, 0.62), float3(0.32, 0.58, 0.56), float3(0.50, 0.42, 0.32), float3(0.55, 0.58, 0.62) };
  static const float3 HOUSE[5] = { float3(0.86, 0.82, 0.70), float3(0.72, 0.80, 0.84), float3(0.84, 0.74, 0.62), float3(0.78, 0.82, 0.70), float3(0.90, 0.88, 0.84) };
  static const float3 METAL[3] = { float3(0.62, 0.64, 0.66), float3(0.72, 0.68, 0.58), float3(0.45, 0.52, 0.60) };
  static const float3 RENDER[4] = { float3(0.92, 0.89, 0.82), float3(0.86, 0.80, 0.70), float3(0.80, 0.84, 0.86), float3(0.90, 0.84, 0.78) };
  static const float3 TILE[4] = { float3(0.55, 0.27, 0.19), float3(0.30, 0.31, 0.34), float3(0.42, 0.32, 0.26), float3(0.36, 0.40, 0.38) };
  float3 wallc;
  if (style == 0u) wallc = BRICK[(int)(r1 * 3.999)];
  else if (style == 1u || style == 3u) wallc = STONE[(int)(r1 * 3.999)];
  else if (style == 2u) wallc = TINT[(int)(r1 * 3.999)];
  else if (style == 4u) wallc = HOUSE[(int)(r1 * 4.999)];
  else if (style == 5u) wallc = METAL[(int)(r1 * 2.999)];
  else wallc = RENDER[(int)(r1 * 3.999)];
  wallc *= 0.93 + 0.14 * r2;
  if (part == 7u) return float3(0.40, 0.40, 0.41);
  if (style == 7u) return float3(0.60, 0.59, 0.56);
  if (part == 1u) return style == 2u ? float3(0.30, 0.31, 0.33) : (r2 < 0.40 ? float3(0.36, 0.36, 0.37) : (r2 < 0.75 ? float3(0.55, 0.54, 0.52) : float3(0.78, 0.78, 0.76)));
  if (part == 3u) return n.z > 0.5 ? float3(0.70, 0.71, 0.72) : float3(0.53, 0.54, 0.56);
  if (part == 4u) return TILE[(int)(r3 * 3.999)] * 0.95;
  if (part == 6u) return style == 2u ? float3(0.32, 0.34, 0.37) : wallc * 0.85;
  if (i.q.y < 0.0) return (style == 1u || style == 6u) ? lerp(wallc, float3(0.62, 0.61, 0.58), 0.5) : float3(0.58, 0.57, 0.54);
  if (windows) return wallc; // (its windows are the facade texture's)
  float glass = style == 2u ? 0.70 : (style == 3u ? 0.38 : (style == 4u ? 0.10 : (style == 5u ? 0.06 : 0.24)));
  if (part == 5u) glass = 0.0; // a gable
  return lerp(wallc, float3(0.20, 0.24, 0.28), glass);
}
// The family of a building's face (buildings.h building_family): 0 rendered walls, 1 brick, 2 glass,
// 3 flat roofs, 4 tiled roofs. Each is drawn into a buffer of its own (the add-on draws each family's
// range of a tile's indices), and the pack draws each with its own textures (surfaces.h).
uint cap_family(uint part, uint style) {
  if (part == 1u) return 3u;
  if (part == 4u) return 4u;
  if (style == 0u) return 1u;
  if (style == 2u) return 2u;
  return 0u;
}
// metres along a wall from a line fixed in the world, to the right as one faces it (as facade_of has
// it: two outlines of one building on one line show the same windows), in pattern metres (pattern_xy)
float cap_wall_u(float3 w, float3 n) {
  float3 right = normalize(float3(-n.y, n.x, 0.0) + float3(1e-6, 0.0, 0.0));
  return dot(pattern_xy(w.xy), right.xy);
}
// Where a wall's vertex is on the walls' texture (surfaces.h, or bridge.h make_facades: 8 x 8 bays of a
// storey, repeating): by its bay and storey as facade_of has them for the building's style (the eight
// bays the nearest that divides 7200 m: 4.4 and 3.4 m bays become under a centimetre narrower)
float2 cap_facade_uv(BldV i, float u) {
  uint style = i.sp.y;
  float fh = style == 4u ? 2.9 : (style == 2u ? 3.8 : 3.3);
  float bay = style == 2u ? 1.5 : (style == 4u ? 4.4 : (style == 3u ? 1.2 : (style == 0u ? 3.0 : 3.4)));
  return float2(u / pattern_period(bay * 8.0), i.q.y / (fh * 8.0));
}
// the means of the textures a family's plain parts take their spot of (surfaces.h: Bricks101, Facade001)
static const float3 CAP_BRICK_MEAN = float3(0.633, 0.439, 0.344), CAP_GLASS_MEAN = float3(0.274, 0.301, 0.326);
[maxvertexcount(3)]
void gs_cap_building(triangle BldV v[3], inout TriangleStream<CapOut> s) {
  if (CAP_HIDDEN(v)) return; // (left out by vs_building)
  float2 q = (v[0].tq + v[1].tq + v[2].tq) / 3.0;
  bool keep = q.x >= 0.0 && q.y >= 0.0 && q.x < 16384.0 && q.y < 16384.0 && CAP_SEEN(v);
  // a wall with windows (by the triangle's middle: a parapet above the roof, a gable, plant, a
  // foundation and what stands over a track have none) takes them from its family's texture; what
  // has none, a plain spot of it
  uint part = v[0].sp.x, style = v[0].sp.y;
  uint fam = cap_family(part, style);
  float mid_y = (v[0].q.y + v[1].q.y + v[2].q.y) / 3.0;
  float3 fn = cap_face(v[0].w, v[1].w, v[2].w);
  bool windows = part == 0u && style != 5u && style != 7u && mid_y > 0.0 && mid_y < v[0].sp.z * 0.1 + 0.05 && abs(fn.z) < 0.5;
  float ls = pattern_scale(); // (pattern metres, pattern_xy: every repeat below divides 7200 of them)
  float3 wn = normalize(v[0].n);
  float4 cell = cap_cell[CAP_STONE];
  float2 fuv[3];
  [unroll] for (int j = 0; j < 3; j++) {
    float3 w = v[j].w;
    if (fam == 3u) fuv[j] = pattern_xy(w.xy) / 6.0; // flat roofs: 6 m to a repeat, north up
    else if (fam == 4u) {
      // tiled roofs: 4 m, along the eaves and up the slope
      float3 Tr = abs(wn.z) < 0.97 ? normalize(float3(-wn.y, wn.x, 0.0)) : float3(1.0, 0.0, 0.0);
      float3 Br = normalize(cross(wn, Tr));
      float3 P = float3(pattern_xy(w.xy), w.z / ls);
      fuv[j] = float2(dot(P, Tr), dot(P, Br)) / 4.0;
    } else {
      float u = cap_wall_u(w, wn);
      fuv[j] = fam == 2u ? float2(u, v[j].q.y) / 36.0 : cap_facade_uv(v[j], u); // (a glass tower's facade: 36 m to a repeat)
    }
  }
  cap_unwrap(fuv[0], fuv[1], fuv[2]);
  bool textured = fam >= 3u || windows;
  float r1 = frac(v[0].q.w * 13.7), r2 = frac(v[0].q.w * 7.31);
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    float3 n = normalize(v[k].n);
    float2 uv = textured ? fuv[k] : float2(0.05, 0.05) / 8.0;
    float3 col = look.x > 0.0 ? cap_building_look(v[k], n, windows) : v[k].c;
    if (look.x > 0.0) {
      if (fam >= 3u) col /= 0.85; // (the roofs' textures are a grain, its mean 0.85)
      else if (fam == 1u) col = windows ? float3(1.0 + 0.07 * (r1 - 0.5), 1.0, 1.0 - 0.07 * (r1 - 0.5)) * (0.86 + 0.22 * r2) : col / CAP_BRICK_MEAN; // (the texture's own brick)
      else if (fam == 2u) col = windows ? lerp(float3(1.0, 1.0, 1.0), col * 1.7, 0.3) : col / CAP_GLASS_MEAN;
      col = min(col, float3(1.0, 1.0, 1.0));
    }
    // the street lamps' light: on its walls low down, not on its roof
    float block = cap_block(v[k].w.xy) * saturate(1.0 - (v[k].q.y - 6.0) / 10.0);
    o[k] = cap_out(v[k].p, v[k].w, n, col, uv, uv, (int)cell.w, block, 0.0);
  }
  cap_emit(s, o[0], o[1], o[2], keep);
}
// ---- roads: likewise their tile's square, and out to where the buildings end
[maxvertexcount(3)]
void gs_cap_road(triangle RoadV v[3], inout TriangleStream<CapOut> s) {
  float2 q = (v[0].q.xy + v[1].q.xy + v[2].q.xy) / 3.0;
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  bool keep = q.x >= 0.0 && q.y >= 0.0 && q.x < 16384.0 && q.y < 16384.0 && length(c.xy - eye.xy) <= rng.w && CAP_SEEN(v);
  float3 fn = cap_face(v[0].w, v[1].w, v[2].w);
  if (fn.z < -0.3) fn = -fn; // (a surface faces up; a wall keeps the way it was wound)
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    uint part = v[k].k.x;
    float3 col = float3(0.66, 0.65, 0.62);
    if (part == 0u) col = float3(0.29, 0.29, 0.31);      // asphalt
    else if (part == 1u) col = float3(0.67, 0.66, 0.63); // pavement
    else if (part == 2u) col = float3(0.74, 0.73, 0.70); // kerb
    else if (part == 4u) col = float3(0.75, 0.74, 0.71);
    else if (part == 6u) col = float3(0.53, 0.52, 0.50);
    else if (part == 8u) col = float3(0.03, 0.03, 0.04); // a tunnel's mouth
    o[k] = cap_vertex(v[k].p, v[k].w, fn, col, CAP_STONE);
  }
  cap_emit(s, o[0], o[1], o[2], keep);
}
// ---- trees
[maxvertexcount(3)]
// A tree: its trunk as stone; its branch cards (foliage_mesh.h) from the leaves' cell of the pack's
// atlas, which holds the branch atlas (bridge.h, the leaves' material image), drawn as a cutout
// (render type 1), their colour the atlas's with a little of the tree's own
void gs_cap_tree(triangle TreeV v[3], inout TriangleStream<CapOut> s) {
  // (a tree not there this frame was read as one of no size: its triangles are points)
  bool keep = any(v[0].w != v[1].w) || any(v[0].w != v[2].w);
  CapOut o[3] = { (CapOut)0, (CapOut)0, (CapOut)0 }; // (filled in branches: the compiler wants it whole first)
  [unroll] for (int k = 0; k < 3; k++) {
    if (v[k].leaf.z < 0.5)
      o[k] = cap_vertex(v[k].p, v[k].w, v[k].n, v[k].c, CAP_STONE);
    else {
      float4 cell = cap_cell[CAP_LEAVES], m = cap_mid[CAP_LEAVES];
      float2 uv = cell.xy + v[k].leaf.xy * cell.z;
      float3 tint = lerp(float3(1.0, 1.0, 1.0), saturate(v[k].c * 2.0), 0.25);
      o[k] = cap_out(v[k].p, v[k].w, v[k].n, tint, uv, m.xy, (int)cell.w, max(m.z, cap_block(v[k].w.xy)), m.w);
      o[k].ent |= 1u << 16;
    }
    o[k].leaf = v[k].leaf;
  }
  cap_emit(s, o[0], o[1], o[2], keep && CAP_SEEN_SMALL(v));
}

// ---- train cars, the vehicles' own models, signals and signs
void cap_car_look(CarV i, out float3 col, out int mat) {
  int k = (int)(i.uvk.z + 0.5);
  mat = CAP_VEHICLE;
  col = i.c.rgb;
  if (k == 0) col = float3(0.58, 0.59, 0.62);       // a roof
  else if (k == 4) col = float3(0.105, 0.105, 0.115); // bogies and what hangs under the floor
  else if (k == 5) col = float3(0.12, 0.14, 0.18);  // a windscreen
  else if (k == 7) col = float3(0.22, 0.22, 0.23);  // a wheel
  else if (k == 8) col = float3(0.50, 0.51, 0.54);
  else if (k == 10) { col = float3(0.40, 0.42, 0.44); mat = CAP_VEHICLE_METAL; } // galvanised steel
  else if (k == 11) col = float3(0.045, 0.045, 0.05);
  else if (k == 12) { col = i.c.a > 0.5 ? i.c.rgb : float3(0.045, 0.045, 0.05); mat = i.c.a > 0.5 ? CAP_LAMP : CAP_VEHICLE; } // a lamp, lit or not
  else if (k == 13) col = icon_art.SampleLevel(samp0, float3(0.5, 0.5, i.aux), 4.0).rgb; // a sign: its picture's colour
  else if (k == 15) col = float3(0.93, 0.78, 0.16);
  else if (k == 20 && i.metal > 0.5) mat = CAP_VEHICLE_METAL; // a model's bare metal
  else if (k == 21) mat = dot(i.c2, float3(0.3, 0.5, 0.2)) > 0.3 ? CAP_LAMP : (i.metal > 0.5 ? CAP_VEHICLE_METAL : CAP_VEHICLE); // the traffic's and boats' models
}
// A car's side (k 1) in two colours, as ps_car draws it: cut where the band in the second colour
// begins and ends (up 0.40 and 0.88 of the side), the pieces each in their own colour
struct CarCut { float4 p; float3 w; float3 n; float up; };
CarCut car_cut_mix(CarCut a, CarCut b, float t) {
  CarCut r;
  r.p = lerp(a.p, b.p, t); r.w = lerp(a.w, b.w, t); r.n = lerp(a.n, b.n, t); r.up = lerp(a.up, b.up, t);
  return r;
}
// what of a polygon (n corners, at most 5) lies on one side of a height (side 1: above it, -1: below)
int car_clip(CarCut src[5], int n, float edge, float side, inout CarCut dst[5]) {
  int m = 0;
  [unroll] for (int k = 0; k < 5; k++) {
    if (k < n) {
      CarCut a = src[k], b = src[k + 1 < n ? k + 1 : 0];
      float da = (a.up - edge) * side, db = (b.up - edge) * side;
      if (da >= 0.0 && m < 5) { dst[m] = a; m++; }
      if ((da >= 0.0) != (db >= 0.0) && m < 5) { dst[m] = car_cut_mix(a, b, da / (da - db)); m++; }
    }
  }
  return m;
}
[maxvertexcount(27)]
void gs_cap_car(triangle CarV v[3], inout TriangleStream<CapOut> s) {
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  bool keep = (length(c.xy - eye.xy) <= rng.x || abs(v[0].uvk.z - 21.0) < 0.5) && CAP_SEEN(v);
  if (keep && (int)(v[0].uvk.z + 0.5) == 1 && any(abs(v[0].c.rgb - v[0].c2) > 0.02)) {
    float3 body = lerp(v[0].c.rgb, float3(0.80, 0.80, 0.82), 0.06), second = v[0].c2;
    CarCut tri[5];
    [unroll] for (int j = 0; j < 3; j++) { tri[j].p = v[j].p; tri[j].w = v[j].w; tri[j].n = v[j].n; tri[j].up = v[j].uvk.y; }
    tri[3] = tri[0]; tri[4] = tri[0];
    [unroll] for (int b = 0; b < 3; b++) {
      float lo = b == 0 ? -1e9 : (b == 1 ? 0.40 : 0.88), hi = b == 0 ? 0.40 : (b == 1 ? 0.88 : 1e9);
      CarCut t1[5], t2[5];
      [unroll] for (int j = 0; j < 5; j++) { t1[j] = tri[0]; t2[j] = tri[0]; }
      int n1 = car_clip(tri, 3, lo, 1.0, t1);
      int n2 = car_clip(t1, n1, hi, -1.0, t2);
      float3 col = b == 1 ? second : body;
      [unroll] for (int f = 1; f < 4; f++) {
        if (f + 1 < n2)
          cap_emit(s, cap_vertex(t2[0].p, t2[0].w, t2[0].n, col, CAP_VEHICLE), cap_vertex(t2[f].p, t2[f].w, t2[f].n, col, CAP_VEHICLE),
            cap_vertex(t2[f + 1].p, t2[f + 1].w, t2[f + 1].n, col, CAP_VEHICLE), true);
      }
    }
    return;
  }
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    float3 col; int mat;
    cap_car_look(v[k], col, mat);
    o[k] = cap_vertex(v[k].p, v[k].w, v[k].n, col, mat);
  }
  cap_emit(s, o[0], o[1], o[2], keep);
}
// the glass of the vehicles' own models (drawn as the pack draws glass)
[maxvertexcount(3)]
void gs_cap_glass(triangle CarV v[3], inout TriangleStream<CapOut> s) {
  float3 c = (v[0].w + v[1].w + v[2].w) / 3.0;
  bool keep = length(c.xy - eye.xy) <= rng.x && CAP_SEEN(v);
  cap_emit(s, cap_vertex(v[0].p, v[0].w, v[0].n, v[0].c.rgb, CAP_GLASS), cap_vertex(v[1].p, v[1].w, v[1].n, v[1].c.rgb, CAP_GLASS),
    cap_vertex(v[2].p, v[2].w, v[2].n, v[2].c.rgb, CAP_GLASS), keep);
}

// ---- the traffic: cars and buses, and the traffic lights
[maxvertexcount(3)]
void gs_cap_vehicle(triangle VehV v[3], inout TriangleStream<CapOut> s) {
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    int part = (int)(v[k].k.x + 0.5);
    float3 col = v[k].col.rgb;
    if (part == 1) col = v[k].n.z < 0.6 ? float3(0.10, 0.12, 0.15) : v[k].col.rgb * 0.95; // the cabin: glass, its roof painted
    else if (part == 2) col = float3(0.05, 0.05, 0.05);
    else if (part == 3) col = float3(0.92, 0.92, 0.85);
    else if (part == 4) col = float3(0.55, 0.05, 0.04);
    o[k] = cap_vertex(v[k].p, v[k].w, v[k].n, col, CAP_VEHICLE);
  }
  cap_emit(s, o[0], o[1], o[2], CAP_SEEN_SMALL(v));
}
[maxvertexcount(3)]
void gs_cap_tlight(triangle VehV v[3], inout TriangleStream<CapOut> s) {
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    int part = (int)(v[k].k.x + 0.5), on = (int)(v[k].col.a + 0.5);
    float3 col = part == 0 ? float3(0.30, 0.31, 0.33) : float3(0.08, 0.08, 0.09);
    int mat = part == 0 ? CAP_METAL : CAP_STONE;
    if (part == 5) col = float3(0.78, 0.78, 0.76);
    else if (part == 6) col = float3(0.86, 0.86, 0.84);
    else if (part == 7) col = float3(0.25, 0.03, 0.02);
    else if (part >= 8) col = float3(0.75, 0.07, 0.05);
    else if (part >= 2) {
      float3 lamp = part == 2 ? float3(1.0, 0.10, 0.06) : (part == 3 ? float3(1.0, 0.62, 0.08) : float3(0.15, 1.0, 0.45));
      col = part == on ? lamp : lamp * 0.12;
      mat = part == on ? CAP_LAMP : CAP_STONE;
    }
    o[k] = cap_vertex(v[k].p, v[k].w, v[k].n, col, mat);
  }
  cap_emit(s, o[0], o[1], o[2], !CAP_HIDDEN(v) && CAP_SEEN_SMALL(v)); // (vs_tlight leaves out what is out of range, and the parts not of its kind)
}
// ---- boats
[maxvertexcount(3)]
void gs_cap_boat(triangle BoatV v[3], inout TriangleStream<CapOut> s) {
  CapOut o[3];
  [unroll] for (int k = 0; k < 3; k++) {
    int part = (int)(v[k].k.x + 0.5), kind = (int)(v[k].k.y + 0.5);
    float r = v[k].k.z;
    float3 col = float3(0.30, 0.30, 0.32);
    if (part == 0) {
      static const float3 HULL[6] = { float3(0.92, 0.92, 0.90), float3(0.10, 0.16, 0.32), float3(0.62, 0.10, 0.08), float3(0.12, 0.28, 0.20), float3(0.08, 0.08, 0.09), float3(0.55, 0.70, 0.82) };
      col = HULL[(int)(r * 5.999)];
      if (kind == 2) col = r < 0.5 ? float3(0.90, 0.90, 0.88) : float3(0.12, 0.20, 0.40);
      if (kind == 3) col = r < 0.5 ? float3(0.16, 0.18, 0.20) : float3(0.36, 0.12, 0.10);
    } else if (part == 1) col = kind == 1 ? float3(0.62, 0.48, 0.32) : float3(0.74, 0.74, 0.72);
    else if (part == 2) col = float3(0.92, 0.92, 0.90);
    o[k] = cap_vertex(v[k].p, v[k].w, v[k].n, col, CAP_VEHICLE);
  }
  cap_emit(s, o[0], o[1], o[2], CAP_SEEN_SMALL(v));
}

// ---- street lamps (tiles.h: a tile's lamps, as the add-on draws their light): for a pack, a pole and
// a head each, the head giving light after dark
struct LampP { float4 p : SV_Position; float3 base : TEXCOORD0; float3 hk : TEXCOORD1; float3 col : TEXCOORD2; };
LampP vs_cap_lamp(LampI i) {
  LampP o;
  float2 cp = tile_o.xy + float2(i.p.x, -i.p.y) * tile_o.z;
  o.base = float3(cp, ground_xy(cp));
  o.hk = float3((i.k.x >= 2u ? 12.0 : 8.5) * tile_p.x, (float)i.k.x, tile_p.w);
  o.col = lamp_colour(i.k);
  o.p = mul(vp, float4(o.base, 1.0));
  return o;
}
void cap_box(inout TriangleStream<CapOut> s, float3 lo, float3 hi, float3 col, int mat, bool bottom) {
  float3 c[8] = { float3(lo.x, lo.y, lo.z), float3(hi.x, lo.y, lo.z), float3(hi.x, hi.y, lo.z), float3(lo.x, hi.y, lo.z),
                  float3(lo.x, lo.y, hi.z), float3(hi.x, lo.y, hi.z), float3(hi.x, hi.y, hi.z), float3(lo.x, hi.y, hi.z) };
  int f[24] = { 0, 1, 5, 4, 1, 2, 6, 5, 2, 3, 7, 6, 3, 0, 4, 7, 4, 5, 6, 7, 3, 2, 1, 0 };
  float3 nn[6] = { float3(0.0, -1.0, 0.0), float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), float3(-1.0, 0.0, 0.0), float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0) };
  [unroll] for (int k = 0; k < 6; k++) {
    if (k == 5 && !bottom) break;
    float3 w0 = c[f[k * 4]], w1 = c[f[k * 4 + 1]], w2 = c[f[k * 4 + 2]], w3 = c[f[k * 4 + 3]];
    CapOut q0 = cap_vertex(mul(vp, float4(w0, 1.0)), w0, nn[k], col, mat), q1 = cap_vertex(mul(vp, float4(w1, 1.0)), w1, nn[k], col, mat);
    CapOut q2 = cap_vertex(mul(vp, float4(w2, 1.0)), w2, nn[k], col, mat), q3 = cap_vertex(mul(vp, float4(w3, 1.0)), w3, nn[k], col, mat);
    // (a face as a strip of four: the stream output writes its two triangles; the output's size per vertex
    // times the vertices allowed must stay within 1024 scalars)
    s.Append(q0); s.Append(q1); s.Append(q3); s.Append(q2); s.RestartStrip();
  }
}
[maxvertexcount(44)]
void gs_cap_lamp(point LampP l[1], inout TriangleStream<CapOut> s) {
  float3 b = l[0].base;
  float d = length(b.xy - eye.xy) * cap_o.z;
  if (d > 1500.0) return;
  float h = l[0].hk.x, m = 1.0 / cap_o.z; // (Mercator metres per real metre)
  // out of the view, and not close enough to throw a shadow into it: left out
  float4 pb = mul(vp, float4(b, 1.0)), pt = mul(vp, float4(b + float3(0.0, 0.0, h), 1.0));
  if (d > cap_view.z && ((pb.x < -pb.w && pt.x < -pt.w) || (pb.x > pb.w && pt.x > pt.w) || (pb.y < -pb.w && pt.y < -pt.w) || (pb.y > pb.w && pt.y > pt.w) || (pb.w <= 0.0 && pt.w <= 0.0))) return;
  cap_box(s, b + float3(-0.07, -0.07, 0.0) * m, b + float3(0.07, 0.07, 0.0) * m + float3(0.0, 0.0, h), float3(0.32, 0.33, 0.35), CAP_METAL, false);
  bool lit = l[0].hk.z > 0.3;
  float3 top = b + float3(0.0, 0.0, h);
  cap_box(s, top + float3(-0.35, -0.18, 0.0) * m, top + float3(0.35, 0.18, 0.22) * m, lit ? l[0].col : float3(0.70, 0.71, 0.72), lit ? CAP_LAMP : CAP_METAL, true);
}
// their light on the ground, from above into cap_lamps (added up): a pool as the add-on draws it
struct LampL { float4 p : SV_Position; float2 c : TEXCOORD0; };
LampL vs_pack_lamp_light(LampI i) {
  LampL o;
  float2 cp = tile_o.xy + float2(i.p.x, -i.p.y) * tile_o.z;
  float radius = (i.k.x >= 2u ? 26.0 : (i.k.x == 1u ? 20.0 : 15.0)) * tile_p.x;
  float2 xy = cp + i.c * radius;
  o.p = float4((xy - cap_lamp.xy) * cap_lamp.z, 0.5, 1.0);
  o.c = i.c;
  return o;
}
float4 ps_pack_lamp_light(LampL i) : SV_Target {
  float a = saturate(1.0 - dot(i.c, i.c));
  return float4(a * a, 0.0, 0.0, 0.0);
}

// ---- the player's figure (scene_hlsl.h vs_avatar), in the third person: as an entity, each vertex the
// colour of its picture there (a little blurred: the pack has no picture of it), what is see-through left out
[maxvertexcount(3)]
void gs_cap_avatar(triangle AvV v[3], inout TriangleStream<CapOut> s) {
  float4 c0 = am_colour, c1 = am_colour, c2 = am_colour;
  if (am_info.z > 0.5) {
    c0 *= av_tex.SampleLevel(mat_samp, v[0].uv, 1.5);
    c1 *= av_tex.SampleLevel(mat_samp, v[1].uv, 1.5);
    c2 *= av_tex.SampleLevel(mat_samp, v[2].uv, 1.5);
  }
  bool keep = (c0.a + c1.a + c2.a) > 1.2 && CAP_SEEN(v);
  cap_emit(s, cap_vertex(v[0].p, v[0].w, v[0].n, c0.rgb, CAP_VEHICLE), cap_vertex(v[1].p, v[1].w, v[1].n, c1.rgb, CAP_VEHICLE),
           cap_vertex(v[2].p, v[2].w, v[2].n, c2.rgb, CAP_VEHICLE), keep);
}

// ---- the capture buffers cleared ahead of the triangles: a vertex of zeros a point, written by
// stream output like the rest
CapOut vs_pack_zero(uint id : SV_VertexID) {
  CapOut o = (CapOut)0;
  o.sp = float4(0.0, 0.0, 0.0, 1.0);
  return o;
}

// ---- the land's picture for the pack: the map's colours as the land shows them, texel by texel
// (a full-screen pass over the picture; cap_land says where each texel is)
float4 ps_pack_land(FullV i) : SV_Target {
  float half_n = cap_land.z * 0.5;
  float2 t = float2(i.p.x - half_n, half_n - i.p.y);           // texels from the middle (y north)
  float2 d = float2(cap_unwarp(t.x), cap_unwarp(t.y));         // real metres
  float2 xy = cap_land.xy + d / cap_o.z;
  // how large a texel is here (Mercator metres), for the level of the chunks' pictures to read
  float2 sz = float2(cap_land.w + cap_land2.y * max(abs(d.x) - cap_land2.x, 0.0), cap_land.w + cap_land2.y * max(abs(d.y) - cap_land2.x, 0.0)) / cap_o.z;
  // (how xy moves from texel to texel, east and south: what is read below within a branch is read with it)
  float2 gx = float2(sz.x, 0.0), gy = float2(0.0, -sz.y);
  float4 m = world_map(xy, gx, gy);
  float3 base;
  if (m.a < 0.0) {
    // no chunk here: the game's own picture where it reaches, else the bare land
    float2 uv = float2(xy.x / foot.x, -xy.y / foot.y) * 0.5 + 0.5;
    float under;
    base = (all(uv >= 0.0) && all(uv <= 1.0) && geo2.z < 0.5) ? ground_colour(uv, float2(gx.x / foot.x, 0.0) * 0.5, float2(0.0, -gy.y / foot.y) * 0.5, under) : float3(0.839, 0.843, 0.804);
    base = realistic_lut(base);
  } else {
    base = realistic_lut(m.rgb);
    // the surfaces' textures (scene_hlsl.h land_textured: grass, sand, snow, rock, paving...), at this
    // texel's size: they fade into their mean where a texel is larger than a repeat
    float3 tn = float3(0.0, 0.0, 1.0);
    base = land_textured(base, float3(xy, 0.0), gx, gy, max(sz.x, sz.y), land_material(m.rgb) * float4(1.0, 1.0, 1.0, 1.0 - saturate(m.a * 2.0)), 0.0, 0.0, tn);
    // under the water: its bed, dark
    base = lerp(base, float3(0.16, 0.20, 0.19), smoothstep(0.55, 0.95, m.a));
  }
  return float4(base, 1.0);
}
)hlsl";
} // namespace n3d
