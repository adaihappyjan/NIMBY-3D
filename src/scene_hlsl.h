// HLSL for the 3D scene: sky with volumetric clouds, lit ground with shadows, water,
// vegetation, haze, buildings with windows, street lamps, the railway, the trains and what
// stands beside the track. Written for this project; the techniques are the common ones
// (ray-marched noise clouds with Beer-Lambert extinction and a Henyey-Greenstein phase
// function, Schlick Fresnel on a noise-perturbed water normal, cascaded shadow maps filtered
// by percentage-closer sampling with height-field shadows beyond them, a sky-and-ground
// ambient term, instanced low-poly trees, additive light sprites).
//
// Water ripples and grass come in fixed world sizes that double from one level to the next;
// each frame gets the two levels nearest the current zoom and a blend weight, so zooming
// slides between world-anchored patterns instead of rescaling one pattern under the camera.
// Clouds, trees, buildings and tracks have real sizes and places.
#pragma once

namespace n3d
{
inline const char kSceneShader[] = R"hlsl(
cbuffer Scene : register(b0) {
  row_major float4x4 vp;
  float4 cam_right; // w: tree level being drawn (0 = every tree, each level up keeps one in four)
  float4 cam_up;    // w: how far the tree level is on its way to the next one, 0..1
  float4 cam_fwd;
  float4 sun;     // xyz towards the sun, w cells after which the tree pattern repeats
  float4 params;  // x tan(fov/2), y aspect, z daylight 0..1, w fog distance
  float4 eye;     // xyz eye, w how much to soften the live image's border
  float4 foot;    // xy live image half extents, z 1 if relief is known, w shadow field half size
  float4 mem0; float4 mem1; float4 mem2; // remembered patches: xy centre, z 1/size, w usable
  float4 cloud;   // x base height, y thickness, z woodland tint outside the live image, w density threshold
  float4 lodA;    // cloud shapes: xy offset, z 1/size, w how much fine detail to carve
  float4 lodB;    // cloud cover over tens of km: xy offset, z 1/size
  float4 wavA; float4 wavB; // water/grass pattern levels: xy offset, z 1/size; wavB.w = weight of B
  float4 misc;    // x time (s), y highest ground, z grass strength, w cloud march steps for the sky
  float4 tune;    // x cloud amount 0..1, y water strength, z terrain shadow strength, w cloud shadow strength
  float4 tree;    // xy first cell relative to the camera, z cell size, w cells per row
  float4 treeh;   // z a real tree's size, w 1 if trees are on (tree: x how far the trees reach from the eye's spot, y 1 while they are drawn)
  float4 lodC;    // cloud cover over hundreds of km: xy offset, z 1/size, w radius kept clear around the eye
  float4 cl2;     // x distance over which clouds fade out, y per-frame shift of the cloud sampling, z cloud march steps over ground, w angle of one pixel
  float4 trk;     // tunnel/viaduct mask: x half width of its strips (logical px, 0 = no mask), y half width of a painted line, zw view size in logical px
  float4 rng;     // x how far from the view centre the railway model is drawn, y 1 if the railway layer is there, z 1 if the icon layer is, w how far buildings, roads and what stands on them are drawn (whatever the zoom)
  float4 shm[9];  // the three shadow maps: for each, the rows that take a point to its u, v and depth
  float4 shp;     // xyz the world size of a texel of each map, w 1 if the maps are there
  float4 lab;     // the label layer (drawn a frame ago): xy how far this view's centre is from that one's, zw that frame's pixels per metre over its width and height; z 0 = none
  float4 gnd;     // x 1: the ground is drawn from the world's own chunks (ground.h), y scaled height per metre of elevation, zw the finest and the coarsest level that has terrain patches
  float4 gnd2;    // xy the middle of the height field relative to the camera, z how much the game's own picture shows instead (seen straight down, where 3D meets 2D), w 1 for soft edges between the land's covers
  float4 lvl[18]; // per zoom level 2 to 19: xy where the camera is within the level's window of chunks, z 1 / a chunk's size
  float4 wmk;     // the world's track mask: xy its middle relative to the camera, z 1 / its half size, w 1 if it was drawn this frame
  float4 lbl;     // labels standing upright: x the distance from the eye to what it looks at, y 1 if they stand (none then lie on the ground), zw the picture's size in pixels
  float4 look;    // x how far the map's colours become the land's own (realism), y how much of the film's grading, z vignette, w shade at the foot of buildings
  float4 org;     // xy where the camera is on the map, modulo 8192 m: patterns fixed to the world in Mercator metres (their periods dividing 8192) are sampled at w.xy + org.xy
  float4 sty;     // x how far the picture is drawn like an anime film's (style), y glow, z rays of the sun, w 1 if the table of the land's colours is there (real_lut)
  float4 sun_uv;  // xy where the sun is on the screen (0..1), z 1 if it is in front of the eye, w how far it is above the horizon
  row_major float4x4 ivp; // the inverse of vp: from the screen and depth back to a place
  float4 prj;     // x, y: depth d to distance along the view, w = y / (d + x); z ambient occlusion strength, w reflections on the water
  float4 wth;     // the weather: x overcast 0..1, y rain 0..1, z how wet the ground is, w fog 0..1
  float4 ted;     // the land as buildings and roads leave it (tedit_tex): xy its middle relative to the camera, z 1 / its half size, w over how many Mercator metres it slopes back to the land as it was (0: unchanged)
  float4 geo;     // the mountains here: x the tree line (m above the sea; 0: none of this), y the snow line this time of year, z Mercator metres per real metre, w the view's height exaggeration
  float4 geo2;    // x 1 in the northern hemisphere, -1 in the southern; y 1 for the woods' crowns drawn far off; z 1 if the game's picture holds no map this frame (its tiles were not drawn); w how strongly the surfaces' textures show (0: none, or no textures)
  float4 trr[4];  // the rings of tree models: the rectangle each covers (x0, y0, x1, y1, relative to the camera)
  float4 tra[4];  // ... and its band of distance from the eye: x from, y to (0: no ring), z 1 for the last ring
  float4 plm;     // the platforms' lamps' light (plamp_tex): xy its middle relative to the camera, z 1 / its half size, w how strong (0: none, by day)
  float4 plm2;    // ... x scene height per metre of the railway's things, y the height the lamps' heights are from, z how far a lamp's light reaches (Mercator m)
  float4 org2;    // patterns laid in metres: sampled at w.xy / org2.z + org2.xy (z Mercator metres per pattern metre, fixed over tens of km; xy the camera there, modulo org2.w = 7200, which every such pattern's period must divide)
};
Texture2D tex0 : register(t0);        SamplerState samp0 : register(s0);
Texture2D memA : register(t1);
Texture2D memB : register(t2);
Texture2D memC : register(t3);        SamplerState mem_samp : register(s1);
Texture3D noise : register(t4);       SamplerState noise_samp : register(s2);
Texture2D height_tex : register(t5);  SamplerState height_samp : register(s3);
Texture2D slab_h : register(t6);
Texture2D mask_tex : register(t7);
Texture2D rail_tex : register(t8);    // what the game painted of the railway, on its own: premultiplied colour and coverage
Texture2D icon_tex : register(t9);    // the game's icons (signals, markers, handles), likewise
Texture2D shadow0 : register(t10);    // what the sun sees: close to where the view looks, the whole image, everything with models
Texture2D shadow1 : register(t11);
Texture2D shadow2 : register(t12);
SamplerComparisonState shadow_samp : register(s4);
Texture2DArray icon_art : register(t13); // the game's own icon pictures, for the signs
Texture2D label_tex : register(t14);  // what the game drew after the map: labels, and in the track tools the track being laid and its handles
Texture2D name_tex : register(t15);   // station boards, four across and up to sixteen rows
Texture2D<uint2> gnd_page : register(t16);     // which chunk is where: a window of 64 x 64 chunks around the view per level; x its picture, y its terrain patch (65535: none)
Texture2DArray gnd_tex : register(t17);        // the chunks' pictures: the map's colours, alpha how much is water
Texture2DArray<float2> gnd_hgt : register(t18); // the terrain patches' heights, metres of elevation, with a ring beyond the patch's edge: x the land as the elevation has it, y the detail it cannot hold (ground.h, terrain_detail)
Texture2D wmask_tex : register(t19);           // every strip of the railway model seen from above, over the range of the models (see wmask_at)
Texture2D tree_pos : register(t20);            // the trees of this frame, one texel per cell of a ring (ps_tree_field): x, y, ground, size (negative: a conifer)
Texture2D tree_col : register(t21);            // ... and their leaves' colour, a their turn
Texture2D<float2> tedit_tex : register(t24);   // the land as buildings and roads leave it (ground_edit)
Texture2D real_lut : register(t25);            // realistic() and land_props() worked out for a grid of 64 x 64 x 64 colours (land_lut)
Texture2D<float> wnear_tex : register(t26);    // the world's track mask coarsely: 1 where anything of the railway stands in 8 x 8 of its texels
Texture2D leaf_atlas : register(t28);
// the surfaces' textures (textures.h; CC0 materials of ambientCG, rooms of Poly Haven's indoor panoramas)
Texture2DArray mat_col : register(t29);    // per material (MAT_*): rgb its colour, a its height
Texture2DArray mat_nrm : register(t30);    // rg its normal (OpenGL: x right, y up the picture), b roughness, a occlusion
Texture2DArray room_faces : register(t31); // the rooms seen through windows: six faces each (a cube's, Direct3D's order: +X -X +Y -Y +Z -Z), +Z the room's far wall
Texture2D plamp_tex : register(t34);       // the platforms' lamps seen from above (vs_plamp_map): r their light, g how high the lamp it is from is (m over plm2.y)
Texture2DArray mat_fac : register(t32);    // the facades' (MAT_CURTAIN, MAT_TOWER_*): r emission, g metal, b glass
SamplerState mat_samp : register(s5);       // anisotropic, repeating          // the trees' branch cards (foliage_texture.h): four quarters, broadleaf and conifer; alpha the cutout (t27 is the capture's lamps)
// a texture a vehicle's own model is painted with (model_textures.h): one material's colours as the screen shows them, alpha how opaque
Texture2D model_tex : register(t35);
SamplerState model_samp : register(s6);     // anisotropic; repeating, clamped or mirrored each way, as that material's texture is laid on

static const float3 WATER = float3(0.573, 0.749, 0.871); // the game's water fill colour

// ---- patterns laid in metres ----------------------------------------------------------------
// Textures, bays of windows, tiles: their sizes are real metres. They are laid in the metres of org2,
// whose scale (Mercator metres to one of them) changes only every few tens of km north or south (taken
// from geo.z, which changes with every move of the view, they slid as it panned), and which wrap every
// 7200 of them: every such pattern's period divides 7200, so that the wrap shows no seam. (Patterns
// in Mercator metres whose period divides 8192 stay on org.)
float pattern_scale() { return org2.z > 0.0 ? org2.z : 1.0; } // Mercator metres a pattern metre
float2 pattern_xy(float2 wxy) { return wxy / pattern_scale() + org2.xy; }
// a period (metres) moved to the nearest that divides 7200
float pattern_period(float p) { return 7200.0 / max(round(7200.0 / p), 1.0); }
// A cell's index made fit to be hashed: wrapped into 0..n-1. Never negative (a negative number turned
// into an unsigned one is 0, and every cell on that side had had one hash), and, with n the cells in
// the 7200 m the pattern repeats in, the same on either side of the wrap.
float wrap_index(float c, float n) {
  float r = c - n * floor(c / n);
  return r >= n ? r - n : (r < 0.0 ? r + n : r);
}

float3 sun_color() {
  float3 c = lerp(float3(1.0, 0.48, 0.20), float3(1.0, 0.96, 0.88), saturate(sun.z * 4.0));
  return c * saturate(sun.z * 10.0 + 0.25);
}

float3 atmosphere_g(float3 d, float glow) {
  float day = params.z;
  float h = saturate(d.z);
  float3 zen = lerp(float3(0.010, 0.016, 0.050), lerp(float3(0.17, 0.38, 0.78), float3(0.06, 0.30, 0.88), sty.x), day);
  float3 hor = lerp(float3(0.040, 0.050, 0.100), lerp(float3(0.66, 0.79, 0.93), float3(0.74, 0.88, 0.99), sty.x), day);
  float3 c = lerp(hor, zen, pow(h, lerp(0.42, 0.55, sty.x)));
  float sd = dot(d, sun.xyz);
  float low = saturate(1.0 - abs(sun.z) * 3.0);
  float up = saturate(sun.z * 8.0 + 0.9);
  c += float3(1.0, 0.42, 0.12) * pow(saturate(sd * 0.5 + 0.5), 3.0) * low * (1.0 - h) * (1.0 - h) * 0.55 * up * lerp(0.5, 1.0, glow);
  c += float3(1.0, 0.60, 0.30) * pow(saturate(sd), 24.0) * (0.25 + low * 0.5) * up * glow;
  return c;
}

float3 atmosphere(float3 d) {
  float3 c = atmosphere_g(d, 1.0);
  // overcast: the sky one grey, a little lighter towards the zenith
  float l = dot(c, float3(0.3, 0.5, 0.2));
  float3 grey = lerp(float3(0.36, 0.37, 0.40), float3(0.66, 0.68, 0.71), saturate(d.z * 2.0)) * lerp(0.15, 1.0, params.z);
  return lerp(c, lerp(float3(l, l, l), grey, 0.7), wth.x * 0.85);
}

float3 sky_full(float3 d) {
  float3 c = atmosphere(d);
  float sd = dot(d, sun.xyz);
  c += float3(1.0, 0.95, 0.80) * smoothstep(0.99975, 0.99990, sd) * step(-0.02, sun.z) * 3.0;
  c += float3(0.85, 0.88, 0.95) * smoothstep(0.99980, 0.99992, -sd) * step(0.0, -sun.z) * 0.9;
  float3 cell = floor(d * 700.0);
  float star = frac(sin(dot(cell, float3(12.9898, 78.233, 37.719))) * 43758.5453);
  c += step(0.9990, star) * saturate(1.0 - params.z * 3.0) * saturate(d.z * 4.0) * 0.8;
  return c;
}

// the colour distance fades to; it must not carry the sun's glow down onto the ground
float3 haze(float3 dir) {
  float3 c = atmosphere_g(normalize(float3(dir.xy, 0.0) + float3(0.0, 0.0, 0.04)), 0.15);
  return lerp(c, float3(0.56, 0.58, 0.61) * lerp(0.15, 1.0, params.z), max(wth.x * 0.8, wth.w));
}

// ---- clouds ------------------------------------------------------------------------
// A layer of cumulus at a fixed real altitude, the same size from every zoom. The shapes
// are pinned to the world and drift with the wind; how much of the sky they fill varies
// over tens and hundreds of kilometres, so some regions are clear and some overcast.
float cloud_cover(float2 xy) {
  float a = noise.SampleLevel(noise_samp, float3(xy * lodB.z + lodB.xy, 0.13), 0.0).r;
  float b = noise.SampleLevel(noise_samp, float3(xy * lodC.z + lodC.xy, 0.61), 0.0).r;
  return (a - 0.5) * 0.9 + (b - 0.5) * 1.3;
}

float cloud_shape(float3 p) {
  float h = (p.z - cloud.x) / cloud.y;
  if (h <= 0.0 || h >= 1.0) return 0.0;
  float4 n = noise.SampleLevel(noise_samp, float3(p.xy * lodA.z + lodA.xy, h * 0.30), 0.0);
  float base = n.r * 0.74 + n.g * 0.26;
  float d = saturate((base - cloud.w + cloud_cover(p.xy) * 0.42) * lerp(6.0, 13.0, sty.x));
  // flat bases; thin clouds stay low, thick ones tower
  return d * saturate(h * 6.0) * saturate((0.35 + 0.65 * d - h) * 4.0);
}

float cloud_density(float3 p) {
  float d = cloud_shape(p);
  if (d <= 0.0) return 0.0;
  float3 q = float3((p.xy * lodA.z + lodA.xy) * 4.0, (p.z - cloud.x) / cloud.y * 1.3);
  float fine = noise.SampleLevel(noise_samp, q, 0.0).b;
  return saturate(d - fine * 0.35 * lodA.w * (1.0 - d));
}

// Where along its first step a ray starts sampling the clouds. An ordered pattern (interleaved
// gradient noise) rather than white noise: neighbouring pixels get evenly spread offsets, so
// the edge of a cloud dissolves smoothly instead of into speckle.
float march_offset(float2 pix) {
  return frac(frac(52.9829189 * frac(dot(pix, float2(0.06711056, 0.00583715)))) + cl2.y);
}

float hg(float mu, float g) {
  float g2 = g * g;
  return (1.0 - g2) / pow(1.0 + g2 - 2.0 * g * mu, 1.5);
}

// What the cloud layer does to a ray that leaves the eye and ends after `tmax` (at the ground,
// or never). rgb: light scattered towards the eye; a: how much of what lies behind still shows.
// The eye may be below, inside or above the layer.
float4 clouds(float3 ro, float3 rd, float tmax, float jit, int steps) {
  float4 none = float4(0.0, 0.0, 0.0, 1.0);
  if (tune.x <= 0.0) return none;
  float t0 = 0.0, t1 = tmax;
  if (abs(rd.z) > 1e-5) {
    float ta = (cloud.x - ro.z) / rd.z, tb = (cloud.x + cloud.y - ro.z) / rd.z;
    t0 = max(min(ta, tb), 0.0);
    t1 = min(max(ta, tb), tmax);
  } else if (ro.z < cloud.x || ro.z > cloud.x + cloud.y) return none;
  if (t1 <= t0 || t0 > cl2.x * 4.0) return none;
  t1 = min(t1, t0 + cloud.y * 8.0);
  float dt = (t1 - t0) / steps;
  float sigma = 7.0 / cloud.y;
  float3 ldir = sun.z > -0.02 ? sun.xyz : -sun.xyz;
  ldir = normalize(float3(ldir.xy, max(ldir.z, 0.06)));
  float mu = dot(rd, ldir);
  float phase = lerp(hg(mu, 0.55), hg(mu, -0.15), 0.35) * 0.5;
  float3 lcol = (sun.z > -0.02 ? sun_color() * lerp(1.45, 1.75, sty.x) : float3(0.16, 0.18, 0.26)) * (1.0 - 0.7 * wth.x);
  // an anime sky's clouds are white where the sun is on them and a soft blue-violet in their shade
  float3 amb = lerp(float3(0.10, 0.12, 0.19), lerp(float3(0.62, 0.70, 0.86), float3(0.58, 0.64, 0.92), sty.x), params.z) * (1.0 - 0.45 * wth.x);
  float T = 1.0;
  float3 L = float3(0.0, 0.0, 0.0);
  [loop] for (int i = 0; i < steps; i++) {
    float t = t0 + (i + jit) * dt;
    float3 p = ro + rd * t;
    // nothing right around the eye: flying through a cloud would only white out the map
    float d = cloud_density(p) * smoothstep(lodC.w * 0.4, lodC.w, t);
    if (d > 0.01) {
      float ls = cloud.y * 0.35;
      float od = cloud_shape(p + ldir * ls) * 2.0;
      float Tl = exp(-od * ls * sigma);
      float hrel = saturate((p.z - cloud.x) / cloud.y);
      float3 S = lcol * (Tl * phase + 0.10) + amb * (0.45 + 0.55 * hrel);
      float a = 1.0 - exp(-d * dt * sigma);
      L += T * a * S;
      T *= 1.0 - a;
      if (T < 0.03) break;
    }
  }
  float fade = exp(-t0 / cl2.x) * tune.x;
  // Looked down on from above them, the clouds lie between the eye and the map it is there to
  // show: they thin out to a veil, the more the further the eye is above their tops.
  if (rd.z < 0.0) fade *= lerp(1.0, 0.38, saturate((ro.z - cloud.x - cloud.y) / (cloud.y * 0.6)));
  return float4(L * fade, lerp(1.0, T, fade));
}

float cloud_shadow(float3 w) {
  float level = cloud.x + cloud.y * 0.4;
  if (tune.w <= 0.0 || sun.z <= 0.03 || w.z >= level) return 1.0;
  float3 p = w + sun.xyz * ((level - w.z) / max(sun.z, 0.10));
  return 1.0 - tune.w * smoothstep(0.05, 0.55, cloud_shape(p));
}

// ---- ground ------------------------------------------------------------------------
float terrain_shadow(float3 w) {
  if (sun.z <= 0.0) return 0.0;
  if (tune.z <= 0.0 || foot.z < 0.5) return 1.0;
  // start a couple of height-field texels out: closer than that the field and the mesh
  // disagree by more than the ray has climbed
  float t0 = foot.w * 0.022;
  float reach = min((misc.y - w.z) / max(sun.z, 0.03), foot.w * 0.9);
  if (reach <= t0) return 1.0;
  float res = 1.0;
  float inv = 0.5 / foot.w;
  [loop] for (int i = 0; i < 14; i++) {
    float t = t0 + (reach - t0) * ((i + 0.5) / 14.0);
    float3 p = w + sun.xyz * t;
    float h = height_tex.SampleLevel(height_samp, float2(p.x - gnd2.x, gnd2.y - p.y) * inv + 0.5, 0.0).r * gnd.y;
    res = min(res, 7.0 * (p.z - h) / t + 0.5);
  }
  return lerp(1.0, saturate(res), tune.z);
}

// How much of the sun reaches a point, from one shadow map: nine samples, each already the
// blend of four comparisons, so an edge is a ramp a couple of texels wide rather than a stair.
float shadow_pcf(Texture2D map, float3 q) {
  float2 size; map.GetDimensions(size.x, size.y);
  float2 d = 1.0 / size;
  float s = 0.0;
  [unroll] for (int j = -1; j <= 1; j++)
    [unroll] for (int i = -1; i <= 1; i++)
      s += map.SampleCmpLevelZero(shadow_samp, q.xy + float2(i, j) * d, q.z);
  return s / 9.0;
}
float3 shadow_coord(int c, float3 p) {
  float4 h = float4(p, 1.0);
  return float3(dot(shm[c * 3], h), dot(shm[c * 3 + 1], h), dot(shm[c * 3 + 2], h));
}
// 1 well inside a map, falling to 0 at its edge
float shadow_inside(float3 q) {
  float2 e = min(q.xy, 1.0 - q.xy);
  return saturate(min(e.x, e.y) / 0.06) * step(0.0, q.z) * step(q.z, 1.0);
}
// The sun at a point with normal n: everything that has a shape (the land, buildings, the
// railway, trains) throws a shadow, read from the finest map that covers the point; beyond
// the maps only the land does, from the height field.
// The land's own shadow comes from the height field: a ray marched towards the sun, soft at
// any zoom. The maps hold only the things that stand on the land.
float sun_visibility(float3 w, float3 n) {
  if (sun.z <= 0.0) return 0.0;
  if (tune.z <= 0.0) return 1.0;
  float land = terrain_shadow(w);
  if (shp.w < 0.5) return land;
  // a point is moved off its surface by a texel or so before it is looked up, or a surface
  // would shade itself wherever a texel straddles it
  float things = 1.0;
  float3 q2 = shadow_coord(2, w + n * (shp.z * 1.6) + sun.xyz * (shp.z * 0.8));
  float in2 = shadow_inside(q2);
  if (in2 > 0.0) things = lerp(1.0, shadow_pcf(shadow2, q2), in2);
  float3 q1 = shadow_coord(1, w + n * (shp.y * 1.6) + sun.xyz * (shp.y * 0.8));
  float in1 = shadow_inside(q1);
  if (in1 > 0.0) things = lerp(things, shadow_pcf(shadow1, q1), in1);
  float3 q0 = shadow_coord(0, w + n * (shp.x * 1.6) + sun.xyz * (shp.x * 0.8));
  float in0 = shadow_inside(q0);
  if (in0 > 0.0) things = lerp(things, shadow_pcf(shadow0, q0), in0);
  return land * lerp(1.0, things, tune.z);
}
// What of the sun reaches a point: what the shadows let through and what the clouds' shadows do.
// Worked out once per pixel and handed to whatever else of that pixel needs it (light_at, the water's
// and the glass's glint): each lookup marches the height field and reads the maps again.
float sun_share(float3 w, float3 n) { return sun_visibility(w, n) * cloud_shadow(w); }

// How much of a pixel's colour is the light of the sky and the ground (not the sun's, not its own
// glow, not the air in front of it): what ambient occlusion darkens. Worked out as a pixel is lit
// (light_at, with_haze) and written to the picture's alpha, which ps_compose reads.
static float g_amb_share = 1.0, g_haze_keep = 1.0;
float ao_share() { return saturate(g_amb_share * g_haze_keep); }
float ao_share_glow(float3 lit, float3 glow) {
  float l = dot(lit, float3(0.3, 0.5, 0.2)), gl = dot(glow, float3(0.3, 0.5, 0.2));
  return ao_share() * l / max(l + gl, 1e-4);
}
// The light of the platforms' lamps (and of those under the canopies) after dark: a surface a little
// under one, within its reach, is lit by it, the more the more it faces up
float3 platform_light(float3 nn, float3 w) {
  if (plm.w <= 0.0) return float3(0.0, 0.0, 0.0);
  float2 uv = (w.xy - plm.xy) * plm.z * float2(0.5, -0.5) + 0.5;
  if (any(uv < 0.0) || any(uv > 1.0)) return float3(0.0, 0.0, 0.0);
  float2 l = plamp_tex.SampleLevel(samp0, uv, 0.0).rg;
  float below = l.g - (w.z - plm2.y) / plm2.x; // metres under the lamp
  float h = smoothstep(-0.4, 0.1, below) * (1.0 - smoothstep(4.5, 6.0, below));
  return float3(1.0, 0.92, 0.78) * (0.95 * l.r * h * plm.w * (0.25 + 0.75 * saturate(nn.z)));
}
// sunlight and skylight arriving at a surface, `sh` what of the sun reaches it (sun_share)
float3 light_at(float3 nn, float3 w, float sh) {
  float day = params.z;
  float ndl = dot(nn, sun.xyz);
  float direct = min(saturate(ndl) / max(sun.z, 0.30), 1.0);
  // Drawn like an anime film: a face is in the light or in the shade, with a narrow step
  // between (the lit side nearly flat, a little brighter towards the sun), and shadows have
  // clean edges.
  float toon = smoothstep(-0.03, 0.09, ndl) * lerp(0.82, 1.0, min(saturate(ndl) / max(sun.z, 0.30), 1.0));
  direct = lerp(direct, toon, sty.x * 0.3);
  sh = lerp(sh, smoothstep(0.25, 0.75, sh), sty.x * 0.4);
  direct *= sh * (1.0 - 0.82 * wth.x);
  // What is not in the sun is lit by the sky from above and by the ground from below: the
  // top of a thing is cooler and brighter than its underside. Nights are moonlit rather than
  // black: the map has to stay readable.
  float up = nn.z * 0.5 + 0.5;
  float3 sky = lerp(float3(0.30, 0.34, 0.47), lerp(float3(0.50, 0.555, 0.655), float3(0.44, 0.52, 0.76), sty.x), day);
  float3 ground = lerp(float3(0.22, 0.23, 0.29), lerp(float3(0.50, 0.485, 0.45), float3(0.46, 0.46, 0.56), sty.x), day);
  float3 amb = lerp(ground, sky, up);
  // the golden hour: with the sun low the sky's light itself is warm, and fills the shade
  float golden = saturate(1.0 - sun.z * 3.5) * saturate(sun.z * 12.0 + 0.4) * sty.x;
  amb = lerp(amb, amb * float3(1.22, 0.96, 0.82) + float3(0.06, 0.03, 0.02), golden * 0.75 * (1.0 - wth.x));
  float amb_l = dot(amb, float3(0.3, 0.5, 0.2));
  amb = lerp(amb, float3(amb_l, amb_l, amb_l) * float3(0.97, 0.99, 1.04) * 1.25, wth.x * 0.75);
  float3 moon = float3(0.06, 0.07, 0.11) * saturate(dot(nn, -sun.xyz)) * (1.0 - day);
  float3 sunc = sun_color() * lerp(float3(1.0, 1.0, 1.0), float3(1.08, 0.99, 0.86), sty.x) * (1.0 + 0.35 * golden);
  float3 total = amb + sunc * (direct * lerp(0.52, 0.58, sty.x)) + moon + platform_light(nn, w);
  g_amb_share = dot(amb, float3(0.3, 0.5, 0.2)) / max(dot(total, float3(0.3, 0.5, 0.2)), 1e-4);
  return total;
}
float3 light_at(float3 nn, float3 w) { return light_at(nn, w, sun_share(w, nn)); }

// what the air and the clouds between the eye and a surface point do to its colour
// A film's grading over the finished picture: a gentle S-curve (more contrast), a little more
// colour, light a shade warm and shadow a shade cool by day, and the corners darkened a little.
float3 grade(float3 c, float2 pix) {
  if (look.y <= 0.0) return c;
  float3 g = saturate(c);
  g = lerp(g, g * g * (3.0 - 2.0 * g), 0.22 * look.y);
  float l = dot(g, float3(0.2126, 0.7152, 0.0722));
  g = lerp(float3(l, l, l), g, 1.0 + lerp(0.12, 0.30, sty.x) * look.y);
  float3 tint = lerp(float3(0.96, 0.99, 1.04), float3(1.035, 1.0, 0.955), smoothstep(0.25, 0.75, l));
  g *= lerp(float3(1.0, 1.0, 1.0), tint, 0.7 * look.y * params.z);
  float2 d = pix / max(lbl.zw, float2(1.0, 1.0)) - 0.5;
  g *= 1.0 - look.z * dot(d, d) * 0.85;
  return saturate(g);
}
float3 with_haze(float3 col, float3 w, float2 pix) {
  float3 v = w - eye.xyz;
  float dist = length(v);
  float3 dir = v / dist;
  float fog = 1.0 - exp(-pow(dist / params.w, 1.6));
  col = lerp(col, haze(dir), fog);
  float4 cl = clouds(eye.xyz, dir, dist, march_offset(pix), (int)cl2.z);
  g_haze_keep = (1.0 - fog) * cl.a;
  return grade(col * cl.a + cl.rgb, pix);
}

// ---- the land's own colours ------------------------------------------------------------
// The map paints land flat in its own palette: pale green for housing, lilac for shops, white
// roads. Seen in 3D the land is shown as what each colour stands for: lawns and gardens,
// paving, asphalt with kerbs, forest floor, fields, sand. Some classes the game paints in another
// class's colour (a forest, a meadow, a cemetery and a swamp alike; a field and an orchard; ice and
// a pier): in the world's own chunks those are drawn each in a colour of its own, a key close to
// the game's (landmat.h, which must agree with this table), so that each is shown as what it is.
// The game's own colours stay in the table for its own picture, where the classes that share a
// colour are told apart no better than the game paints them.
// For every entry: the colour (key), the game's colour it stands for (the map's look), its
// realistic and its anime colour, and what grows and lies there: x vegetation, y the share of
// the ground under tree crowns, z natural land (where the mountains' rock, meadows and snow
// lie), w paved (roads, paving, roofs: no snow, a sharp edge).
static const int LAND_N = 45;
static const float3 LAND_KEY[LAND_N] = {
  float3(0.839, 0.843, 0.804), // land
  float3(0.863, 0.918, 0.835), // residential
  float3(0.855, 0.863, 0.910), // commercial
  float3(0.918, 0.839, 0.835), // industrial
  float3(0.902, 0.812, 0.847), // retail
  float3(0.898, 0.804, 0.941), // school
  float3(0.553, 0.843, 0.506), // grass
  float3(0.565, 0.863, 0.518), // park
  float3(0.754, 0.849, 0.591), // wood
  float3(0.678, 0.820, 0.620), // forest|meadow|cemetery|swamp
  float3(0.741, 0.855, 0.557), // farmland|orchard
  float3(0.579, 0.755, 0.881), // water
  float3(0.792, 0.710, 0.549), // building
  float3(0.969, 0.969, 0.969), // road
  float3(0.905, 0.905, 0.905), // main road
  float3(0.600, 0.600, 0.600), // kerb
  float3(1.000, 1.000, 1.000), // runway
  float3(0.898, 0.835, 0.729), // sand
  float3(0.867, 0.694, 0.533), // pitch
  float3(0.780, 0.770, 0.730), // built-up
  float3(0.380, 0.800, 0.655), // wetland
  float3(0.808, 0.765, 0.545), // playground
  float3(0.911, 0.898, 0.849), // ice|pier
  float3(0.682, 0.875, 0.639), // vineyard
  float3(0.812, 0.812, 0.812), // rock
  float3(0.784, 0.843, 0.671), // mangrove
  float3(0.804, 0.922, 0.690), // wet meadow
  float3(0.839, 0.851, 0.624), // bog
  float3(0.639, 0.851, 0.608), // zoo
  float3(0.604, 0.855, 0.561), // allotments
  float3(0.658, 0.750, 0.600), // forest
  float3(0.658, 0.800, 0.690), // meadow
  float3(0.811, 0.875, 0.537), // farmland
  float3(0.721, 0.835, 0.487), // orchard
  float3(0.698, 0.790, 0.550), // cemetery
  float3(0.598, 0.790, 0.630), // swamp
  float3(0.623, 0.823, 0.486), // scrub
  float3(0.483, 0.823, 0.486), // fell
  float3(0.835, 0.843, 0.980), // aerodrome
  float3(0.931, 0.918, 0.779), // pier
  float3(0.911, 0.978, 0.839), // bridge
  float3(0.899, 0.949, 0.989), // path
  float3(0.955, 0.895, 0.965), // pedestrian
  float3(0.991, 0.878, 0.829), // ice
  float3(0.750, 0.755, 0.615) // open forest (the land cover map's)
};
static const float3 LAND_MAP[LAND_N] = {
  float3(0.839, 0.843, 0.804), // land
  float3(0.863, 0.918, 0.835), // residential
  float3(0.855, 0.863, 0.910), // commercial
  float3(0.918, 0.839, 0.835), // industrial
  float3(0.902, 0.812, 0.847), // retail
  float3(0.898, 0.804, 0.941), // school
  float3(0.553, 0.843, 0.506), // grass
  float3(0.565, 0.863, 0.518), // park
  float3(0.754, 0.849, 0.591), // wood
  float3(0.678, 0.820, 0.620), // forest|meadow|cemetery|swamp
  float3(0.741, 0.855, 0.557), // farmland|orchard
  float3(0.579, 0.755, 0.881), // water
  float3(0.792, 0.710, 0.549), // building
  float3(0.969, 0.969, 0.969), // road
  float3(0.905, 0.905, 0.905), // main road
  float3(0.600, 0.600, 0.600), // kerb
  float3(1.000, 1.000, 1.000), // runway
  float3(0.898, 0.835, 0.729), // sand
  float3(0.867, 0.694, 0.533), // pitch
  float3(0.780, 0.770, 0.730), // built-up
  float3(0.380, 0.800, 0.655), // wetland
  float3(0.808, 0.765, 0.545), // playground
  float3(0.911, 0.898, 0.849), // ice|pier
  float3(0.682, 0.875, 0.639), // vineyard
  float3(0.812, 0.812, 0.812), // rock
  float3(0.784, 0.843, 0.671), // mangrove
  float3(0.804, 0.922, 0.690), // wet meadow
  float3(0.839, 0.851, 0.624), // bog
  float3(0.639, 0.851, 0.608), // zoo
  float3(0.604, 0.855, 0.561), // allotments
  float3(0.678, 0.820, 0.620), // forest
  float3(0.678, 0.820, 0.620), // meadow
  float3(0.741, 0.855, 0.557), // farmland
  float3(0.741, 0.855, 0.557), // orchard
  float3(0.678, 0.820, 0.620), // cemetery
  float3(0.678, 0.820, 0.620), // swamp
  float3(0.553, 0.843, 0.506), // scrub
  float3(0.553, 0.843, 0.506), // fell
  float3(0.851, 0.859, 0.902), // aerodrome
  float3(0.911, 0.898, 0.849), // pier
  float3(0.911, 0.898, 0.849), // bridge
  float3(0.969, 0.969, 0.969), // path
  float3(0.945, 0.945, 0.945), // pedestrian
  float3(0.911, 0.898, 0.849), // ice
  float3(0.754, 0.849, 0.591) // open forest
};
static const float3 LAND_REAL[LAND_N] = {
  float3(0.530, 0.570, 0.440), // land
  float3(0.460, 0.570, 0.340), // residential
  float3(0.630, 0.630, 0.650), // commercial
  float3(0.600, 0.580, 0.550), // industrial
  float3(0.640, 0.620, 0.610), // retail
  float3(0.480, 0.590, 0.370), // school
  float3(0.380, 0.530, 0.270), // grass
  float3(0.380, 0.540, 0.270), // park
  float3(0.240, 0.350, 0.160), // wood
  float3(0.270, 0.390, 0.190), // forest|meadow|cemetery|swamp
  float3(0.580, 0.600, 0.340), // farmland|orchard
  float3(0.579, 0.755, 0.881), // water
  float3(0.480, 0.460, 0.430), // building
  float3(0.460, 0.460, 0.470), // road
  float3(0.370, 0.380, 0.400), // main road
  float3(0.620, 0.610, 0.580), // kerb
  float3(0.440, 0.440, 0.450), // runway
  float3(0.800, 0.740, 0.600), // sand
  float3(0.500, 0.440, 0.330), // pitch
  float3(0.470, 0.450, 0.420), // built-up
  float3(0.260, 0.400, 0.320), // wetland
  float3(0.600, 0.540, 0.380), // playground
  float3(0.620, 0.600, 0.560), // ice|pier
  float3(0.450, 0.550, 0.320), // vineyard
  float3(0.580, 0.570, 0.550), // rock
  float3(0.260, 0.380, 0.240), // mangrove
  float3(0.400, 0.520, 0.320), // wet meadow
  float3(0.500, 0.500, 0.360), // bog
  float3(0.370, 0.520, 0.270), // zoo
  float3(0.440, 0.520, 0.300), // allotments
  float3(0.210, 0.320, 0.160), // forest
  float3(0.460, 0.540, 0.300), // meadow
  float3(0.580, 0.600, 0.340), // farmland
  float3(0.400, 0.520, 0.250), // orchard
  float3(0.360, 0.480, 0.270), // cemetery
  float3(0.270, 0.380, 0.260), // swamp
  float3(0.400, 0.480, 0.270), // scrub
  float3(0.500, 0.530, 0.360), // fell
  float3(0.500, 0.580, 0.400), // aerodrome
  float3(0.500, 0.420, 0.330), // pier
  float3(0.580, 0.570, 0.550), // bridge
  float3(0.660, 0.610, 0.520), // path
  float3(0.660, 0.630, 0.590), // pedestrian
  float3(0.880, 0.910, 0.950), // ice
  float3(0.30, 0.42, 0.22) // open forest
};
static const float3 LAND_ANIME[LAND_N] = {
  float3(0.620, 0.700, 0.500), // land
  float3(0.520, 0.720, 0.380), // residential
  float3(0.700, 0.700, 0.760), // commercial
  float3(0.720, 0.660, 0.620), // industrial
  float3(0.740, 0.680, 0.700), // retail
  float3(0.560, 0.740, 0.440), // school
  float3(0.360, 0.660, 0.240), // grass
  float3(0.380, 0.680, 0.250), // park
  float3(0.220, 0.460, 0.200), // wood
  float3(0.260, 0.500, 0.240), // forest|meadow|cemetery|swamp
  float3(0.700, 0.740, 0.380), // farmland|orchard
  float3(0.579, 0.755, 0.881), // water
  float3(0.620, 0.580, 0.550), // building
  float3(0.470, 0.490, 0.550), // road
  float3(0.440, 0.460, 0.520), // main road
  float3(0.740, 0.740, 0.740), // kerb
  float3(0.500, 0.520, 0.570), // runway
  float3(0.900, 0.840, 0.660), // sand
  float3(0.660, 0.520, 0.360), // pitch
  float3(0.600, 0.580, 0.560), // built-up
  float3(0.300, 0.540, 0.440), // wetland
  float3(0.720, 0.640, 0.420), // playground
  float3(0.800, 0.780, 0.740), // ice|pier
  float3(0.500, 0.700, 0.360), // vineyard
  float3(0.720, 0.720, 0.720), // rock
  float3(0.280, 0.480, 0.280), // mangrove
  float3(0.460, 0.660, 0.380), // wet meadow
  float3(0.600, 0.620, 0.420), // bog
  float3(0.380, 0.660, 0.260), // zoo
  float3(0.500, 0.660, 0.340), // allotments
  float3(0.200, 0.420, 0.210), // forest
  float3(0.550, 0.710, 0.340), // meadow
  float3(0.700, 0.740, 0.380), // farmland
  float3(0.460, 0.660, 0.300), // orchard
  float3(0.400, 0.620, 0.300), // cemetery
  float3(0.300, 0.500, 0.330), // swamp
  float3(0.440, 0.600, 0.300), // scrub
  float3(0.600, 0.660, 0.420), // fell
  float3(0.600, 0.720, 0.460), // aerodrome
  float3(0.640, 0.530, 0.400), // pier
  float3(0.700, 0.700, 0.700), // bridge
  float3(0.820, 0.760, 0.640), // path
  float3(0.800, 0.770, 0.720), // pedestrian
  float3(0.930, 0.950, 0.990), // ice
  float3(0.30, 0.52, 0.25) // open forest
};
static const float4 LAND_PROP[LAND_N] = {
  float4(0.00, 0.00, 1.00, 0.00), // land
  float4(0.00, 0.00, 0.00, 0.00), // residential
  float4(0.00, 0.00, 0.00, 0.00), // commercial
  float4(0.00, 0.00, 0.00, 0.00), // industrial
  float4(0.00, 0.00, 0.00, 0.00), // retail
  float4(0.00, 0.00, 0.00, 0.00), // school
  float4(1.00, 0.15, 1.00, 0.00), // grass
  float4(1.00, 0.35, 0.50, 0.00), // park
  float4(1.00, 0.88, 1.00, 0.00), // wood
  float4(1.00, 0.70, 1.00, 0.00), // forest|meadow|cemetery|swamp
  float4(1.00, 0.15, 1.00, 0.00), // farmland|orchard
  float4(0.00, 0.00, 0.00, 0.00), // water
  float4(0.00, 0.00, 0.00, 1.00), // building
  float4(0.00, 0.00, 0.00, 1.00), // road
  float4(0.00, 0.00, 0.00, 1.00), // main road
  float4(0.00, 0.00, 0.00, 1.00), // kerb
  float4(0.00, 0.00, 0.00, 1.00), // runway
  float4(0.00, 0.00, 1.00, 0.00), // sand
  float4(0.00, 0.00, 0.00, 0.00), // pitch
  float4(0.00, 0.00, 0.00, 0.00), // built-up
  float4(1.00, 0.08, 1.00, 0.00), // wetland
  float4(0.00, 0.00, 0.00, 0.00), // playground
  float4(0.00, 0.00, 0.50, 0.50), // ice|pier
  float4(1.00, 0.05, 0.50, 0.00), // vineyard
  float4(0.00, 0.00, 1.00, 0.00), // rock
  float4(1.00, 0.80, 1.00, 0.00), // mangrove
  float4(1.00, 0.03, 1.00, 0.00), // wet meadow
  float4(0.70, 0.03, 1.00, 0.00), // bog
  float4(1.00, 0.35, 0.00, 0.00), // zoo
  float4(1.00, 0.12, 0.00, 0.00), // allotments
  float4(1.00, 0.92, 1.00, 0.00), // forest
  float4(1.00, 0.03, 1.00, 0.00), // meadow
  float4(1.00, 0.00, 1.00, 0.00), // farmland
  float4(1.00, 0.55, 1.00, 0.00), // orchard
  float4(1.00, 0.45, 0.00, 0.00), // cemetery
  float4(1.00, 0.55, 1.00, 0.00), // swamp
  float4(1.00, 0.25, 1.00, 0.00), // scrub
  float4(1.00, 0.02, 1.00, 0.00), // fell
  float4(0.60, 0.00, 0.00, 0.00), // aerodrome
  float4(0.00, 0.00, 0.00, 1.00), // pier
  float4(0.00, 0.00, 0.00, 1.00), // bridge
  float4(0.00, 0.00, 0.00, 1.00), // path
  float4(0.00, 0.00, 0.00, 1.00), // pedestrian
  float4(0.00, 0.00, 1.00, 0.00), // ice
  float4(1.00, 0.45, 1.00, 0.00) // open forest
};
// A colour is weighed against every entry: sharply (an entry's colour is that entry alone; the
// keys stand far enough apart for it), and how sure it is that the colour is one of them at all
// (a blend at an edge between two, or a colour no entry has, such as a line's: less).
float land_weights(float3 c, out float best) {
  best = 1e3;
  [loop] for (int k = 0; k < LAND_N; k++) { float3 d = c - LAND_KEY[k]; best = min(best, dot(d, d)); }
  float sure = 0.0;
  [loop] for (int j = 0; j < LAND_N; j++) { float3 d = c - LAND_KEY[j]; sure += exp(-dot(d, d) * 400.0); }
  return saturate(sure * 6.0);
}
float3 realistic(float3 c) {
  float best;
  float sure = land_weights(c, best);
  float3 acc = float3(0.0, 0.0, 0.0);
  float sum = 0.0;
  [loop] for (int k = 0; k < LAND_N; k++) {
    float3 d = c - LAND_KEY[k];
    float w = exp(-(dot(d, d) - best) * 1200.0);
    acc += lerp(LAND_MAP[k], lerp(LAND_REAL[k], LAND_ANIME[k], sty.x), look.x) * w;
    sum += w;
  }
  return lerp(c, acc / sum, sure);
}
// what grows and lies there (LAND_PROP), as sure as the colour is one of the entries
float4 land_props_direct(float3 c) {
  float best;
  float sure = land_weights(c, best);
  float4 acc = float4(0.0, 0.0, 0.0, 0.0);
  float sum = 0.0;
  [loop] for (int k = 0; k < LAND_N; k++) {
    float3 d = c - LAND_KEY[k];
    float w = exp(-(dot(d, d) - best) * 1200.0);
    acc += LAND_PROP[k] * w;
    sum += w;
  }
  return acc / sum * sure;
}
// How sure it is that a colour is one of the table's own, not a blend of two at an anti-aliased
// edge or a colour the table does not have: 1 within about 0.06 of one, 0 beyond about 0.11.
float palette_sure(float3 c) {
  float best = 1e3;
  [loop] for (int k = 0; k < LAND_N; k++) { float3 d = c - LAND_KEY[k]; best = min(best, dot(d, d)); }
  return 1.0 - smoothstep(0.004, 0.012, best);
}
// The same, looked up: realistic() and land_props_direct() for a grid of colours, drawn into a
// table when the look changes (ps_real_lut; 64 slices of blue side by side, red across and green
// down each; the colours in the upper 64 rows, what grows and lies there in the lower), read back
// with the table's own interpolation. Cheap enough to read several spots of the map per pixel.
float4 land_lut(float3 c, float rows) {
  c = saturate(c);
  float bz = c.b * 63.0;
  float z0 = floor(bz), fz = bz - z0, z1 = min(z0 + 1.0, 63.0);
  float2 q = float2(c.r * 63.0 + 0.5, c.g * 63.0 + 0.5 + rows);
  float4 s0 = real_lut.SampleLevel(samp0, float2((z0 * 64.0 + q.x) / 4096.0, q.y / 192.0), 0.0); // (192 rows: the colours, what grows, the materials)
  float4 s1 = real_lut.SampleLevel(samp0, float2((z1 * 64.0 + q.x) / 4096.0, q.y / 192.0), 0.0);
  return lerp(s0, s1, fz);
}
// realistic_lut, and in a how sure it is of the colour (palette_sure)
float4 realistic_lut4(float3 c) {
  if (sty.w < 0.5) return float4(realistic(c), palette_sure(c)); // no table this frame
  return land_lut(c, 0.0);
}
float3 realistic_lut(float3 c) {
  if (sty.w < 0.5) return realistic(c); // no table this frame
  return land_lut(c, 0.0).rgb;
}
float4 land_props(float3 c) {
  float4 p;
  [branch] if (sty.w < 0.5) p = land_props_direct(c); // no table this frame
  else p = land_lut(c, 64.0);
  return p;
}
// ---- the surfaces' textures
// The materials (textures.h mat_id, tools/make_textures.py), and how many metres one repeat covers
static const int MAT_N = 23;
#define MAT_GRASS 0
#define MAT_FOREST 1
#define MAT_SAND 2
#define MAT_SNOW 3
#define MAT_ROCK 4
#define MAT_SOIL 5
#define MAT_GRAVEL 6
#define MAT_ASPHALT 7
#define MAT_PAVING 8
#define MAT_CONCRETE 9
#define MAT_BRICK 10
#define MAT_STONE_IRR 11
#define MAT_BRICK_OLD 12
#define MAT_RUBBLE 13
#define MAT_PLASTER 14
#define MAT_CONCRETE_DARK 15
#define MAT_SIDING 16
#define MAT_METAL 17
#define MAT_CURTAIN 18
#define MAT_TOWER_BRICK 19
#define MAT_TOWER_OFFICE 20
#define MAT_ROOF_CLAY 21
#define MAT_ROOF_GREY 22
// (every one divides 7200: the patterns' metres wrap there, see pattern_xy)
static const float MAT_TILE[MAT_N] = { 2.5, 3.0, 3.0, 3.0, 4.0, 2.5, 1.5, 3.0, 2.0, 3.0, 1.6, 2.0, 1.6, 2.0, 3.0, 3.0, 2.0, 2.0, 36.0, 20.0, 20.0, 2.0, 2.0 };
// what each entry of the land's table is covered with: two materials (x, y), how much of the second
// (z), how strongly the texture shows (w; 0 none: water)
static const float4 LAND_MAT[LAND_N] = {
  float4(MAT_GRASS, MAT_SOIL, 0.30, 0.80),       // land
  float4(MAT_GRASS, MAT_PAVING, 0.15, 0.70),     // residential
  float4(MAT_PAVING, MAT_CONCRETE, 0.50, 0.70),  // commercial
  float4(MAT_CONCRETE, MAT_GRAVEL, 0.30, 0.70),  // industrial
  float4(MAT_PAVING, MAT_CONCRETE, 0.30, 0.70),  // retail
  float4(MAT_GRASS, MAT_PAVING, 0.10, 0.70),     // school
  float4(MAT_GRASS, MAT_GRASS, 0.00, 1.00),      // grass
  float4(MAT_GRASS, MAT_GRASS, 0.00, 1.00),      // park
  float4(MAT_FOREST, MAT_FOREST, 0.00, 1.00),    // wood
  float4(MAT_FOREST, MAT_GRASS, 0.40, 1.00),     // forest|meadow|cemetery|swamp
  float4(MAT_SOIL, MAT_GRASS, 0.50, 0.90),       // farmland|orchard
  float4(MAT_SAND, MAT_SAND, 0.00, 0.00),        // water
  float4(MAT_CONCRETE_DARK, MAT_CONCRETE_DARK, 0.00, 0.50), // building
  float4(MAT_ASPHALT, MAT_ASPHALT, 0.00, 0.90),  // road
  float4(MAT_ASPHALT, MAT_ASPHALT, 0.00, 0.90),  // main road
  float4(MAT_CONCRETE, MAT_CONCRETE, 0.00, 0.80), // kerb
  float4(MAT_ASPHALT, MAT_ASPHALT, 0.00, 0.90),  // runway
  float4(MAT_SAND, MAT_SAND, 0.00, 1.00),        // sand
  float4(MAT_GRASS, MAT_GRASS, 0.00, 0.80),      // pitch
  float4(MAT_PAVING, MAT_CONCRETE, 0.50, 0.70),  // built-up
  float4(MAT_FOREST, MAT_GRASS, 0.50, 0.90),     // wetland
  float4(MAT_SAND, MAT_GRASS, 0.30, 0.80),       // playground
  float4(MAT_CONCRETE, MAT_SNOW, 0.50, 0.70),    // ice|pier
  float4(MAT_SOIL, MAT_GRASS, 0.40, 0.90),       // vineyard
  float4(MAT_ROCK, MAT_ROCK, 0.00, 1.00),        // rock
  float4(MAT_FOREST, MAT_FOREST, 0.00, 1.00),    // mangrove
  float4(MAT_GRASS, MAT_FOREST, 0.30, 1.00),     // wet meadow
  float4(MAT_FOREST, MAT_SOIL, 0.40, 1.00),      // bog
  float4(MAT_GRASS, MAT_GRASS, 0.00, 0.90),      // zoo
  float4(MAT_SOIL, MAT_GRASS, 0.50, 0.90),       // allotments
  float4(MAT_FOREST, MAT_FOREST, 0.00, 1.00),    // forest
  float4(MAT_GRASS, MAT_GRASS, 0.00, 1.00),      // meadow
  float4(MAT_SOIL, MAT_GRASS, 0.25, 1.00),       // farmland
  float4(MAT_GRASS, MAT_SOIL, 0.30, 1.00),       // orchard
  float4(MAT_GRASS, MAT_GRASS, 0.00, 0.90),      // cemetery
  float4(MAT_FOREST, MAT_GRASS, 0.40, 1.00),     // swamp
  float4(MAT_GRASS, MAT_FOREST, 0.40, 1.00),     // scrub
  float4(MAT_GRASS, MAT_ROCK, 0.40, 1.00),       // fell
  float4(MAT_GRASS, MAT_GRASS, 0.00, 0.90),      // aerodrome
  float4(MAT_CONCRETE, MAT_CONCRETE, 0.00, 0.80), // pier
  float4(MAT_CONCRETE, MAT_CONCRETE, 0.00, 0.80), // bridge
  float4(MAT_GRAVEL, MAT_GRAVEL, 0.00, 0.90),    // path
  float4(MAT_PAVING, MAT_PAVING, 0.00, 0.90),    // pedestrian
  float4(MAT_SNOW, MAT_SNOW, 0.00, 1.00),        // ice
  float4(MAT_FOREST, MAT_GRASS, 0.40, 1.00)      // open forest
};
// what a colour of the map is covered with: the nearest entry's two materials (encoded for the table:
// x, y the materials / 255, z how much of the second, w strength)
float4 land_material_direct(float3 c) {
  float best = 1e3;
  int k0 = 0;
  [loop] for (int k = 0; k < LAND_N; k++) { float3 d = c - LAND_KEY[k]; float e = dot(d, d); if (e < best) { best = e; k0 = k; } }
  float4 m = LAND_MAT[k0];
  return float4(m.x / 255.0, m.y / 255.0, m.z, m.w * (1.0 - smoothstep(0.004, 0.02, best)));
}
// ... from the table (rows 128..191 of real_lut, read at the nearest cell: materials do not blend)
float4 land_material(float3 c) {
  [branch] if (sty.w < 0.5) return land_material_direct(c);
  c = saturate(c);
  int3 q = int3(round(c * 63.0));
  return real_lut.Load(int3(q.z * 64 + q.x, q.y + 128, 0));
}
// A material's texture at a point (pattern metres, pattern_xy: x east, y north) as the surface it lies
// on sees it: the colour, and the normal in the picture's frame (x along u, y up the picture, z out).
// Two samplings at scales 1 and about 2.3, turned against each other and blended by a slow pattern, so
// that the repeat does not show; mips by the point's derivatives (dx, dy: how p moves from pixel to
// pixel, taken by the caller outside any branch: of u = p / tile the derivatives jump where the
// material does, and a seam a pixel or two wide had been left untextured along every border).
float4 mat_sample(int m, float2 p, float2 dx, float2 dy, float pattern, out float4 nr) {
  float tile = MAT_TILE[m];
  // (the second turned by the 3-4-5 triangle's angle, which takes a step of 7200 m east or north to
  // whole steps of 1440 m: its size is the nearest dividing 1440, and the wrap shows no seam)
  float tile2 = 1440.0 / max(round(1440.0 / (tile * 2.3)), 1.0);
  float2 u1 = p / tile;
  float2 u2 = float2(0.8 * p.x - 0.6 * p.y, 0.6 * p.x + 0.8 * p.y) / tile2 + 0.37;
  float2 d1x = dx / tile, d1y = dy / tile;
  float2 d2x = float2(0.8 * dx.x - 0.6 * dx.y, 0.6 * dx.x + 0.8 * dx.y) / tile2, d2y = float2(0.8 * dy.x - 0.6 * dy.y, 0.6 * dy.x + 0.8 * dy.y) / tile2;
  float4 c1 = mat_col.SampleGrad(mat_samp, float3(u1, m), d1x, d1y), c2 = mat_col.SampleGrad(mat_samp, float3(u2, m), d2x, d2y);
  float4 n1 = mat_nrm.SampleGrad(mat_samp, float3(u1, m), d1x, d1y), n2 = mat_nrm.SampleGrad(mat_samp, float3(u2, m), d2x, d2y);
  // the second's normal is in its own turned picture: turned back into the first's before the two are
  // blended (its x, along u2, runs (0.8, 0.6) in the first's frame, its y (-0.6, 0.8))
  float2 t2 = n2.xy * 2.0 - 1.0;
  n2.xy = float2(0.8 * t2.x - 0.6 * t2.y, 0.6 * t2.x + 0.8 * t2.y) * 0.5 + 0.5;
  float t = smoothstep(0.3, 0.7, pattern);
  nr = lerp(n1, n2, t);
  return lerp(c1, c2, t);
}
// the material's mean colour (its last mip)
float3 mat_mean(int m) { return mat_col.SampleLevel(mat_samp, float3(0.5, 0.5, m), 12.0).rgb; }
// How the textures change the ground's colour and normal at w (camera-relative, Mercator) whose pixel
// is pxm Mercator metres: the materials `mm` (land_material) and the mountains' rock and snow (0..1)
// over them. The colour is the map's (its hue: what the land is), the texture's light and shade on it
// and some of its own hue; it fades out where a whole repeat would be a pixel or two. (gx, gy: how
// w.xy moves from pixel to pixel, taken outside the branches this is called in.)
float3 land_textured(float3 base, float3 w, float2 gx, float2 gy, float pxm, float4 mm, float rock, float snow, inout float3 n) {
  if (geo2.w <= 0.0 || mm.w <= 0.0 && rock <= 0.0 && snow <= 0.0) return base;
  float ls = pattern_scale();                     // Mercator metres a pattern metre
  float2 p = pattern_xy(w.xy);                    // pattern metres
  float2 dpx = gx / ls, dpy = gy / ls;
  float px = pxm / ls;
  // up to two materials: of the land's two, the rock and the snow, the two that weigh most
  int ma = (int)round(mm.x * 255.0), mb = (int)round(mm.y * 255.0);
  float wa = (1.0 - mm.z) * (1.0 - rock) * (1.0 - snow), wb = mm.z * (1.0 - rock) * (1.0 - snow);
  float wr = rock * (1.0 - snow), ws = snow;
  int m0 = ma, m1 = mb; float w0 = wa, w1 = wb;
  if (w1 > w0) { int ti = m0; m0 = m1; m1 = ti; float tw = w0; w0 = w1; w1 = tw; }
  if (wr > w1) { m1 = MAT_ROCK; w1 = wr; if (w1 > w0) { int ti = m0; m0 = m1; m1 = ti; float tw = w0; w0 = w1; w1 = tw; } }
  if (ws > w1) { m1 = MAT_SNOW; w1 = ws; if (w1 > w0) { int ti = m0; m0 = m1; m1 = ti; float tw = w0; w0 = w1; w1 = tw; } }
  if (m1 == m0) { w0 += w1; w1 = 0.0; }
  float strength = geo2.w * max(mm.w, max(rock, snow));
  float fade = 1.0 - smoothstep(MAT_TILE[m0] * 0.3, MAT_TILE[m0] * 0.8, px); // (the mips take it down to its mean before)
  if (fade * strength <= 0.01) return base;
  float pattern = noise.SampleLevel(noise_samp, float3(p * (195.0 / 7200.0), 0.31), 0.0).r; // (some 37 m, dividing 7200)
  float4 n0, n1 = float4(0.5, 0.5, 0.8, 1.0);
  float4 c0 = mat_sample(m0, p, dpx, dpy, pattern, n0), c1 = c0;
  [branch] if (w1 > 0.02) c1 = mat_sample(m1, p, dpx, dpy, pattern, n1);
  float sum = max(w0 + w1, 1e-4);
  float t1 = w1 / sum;
  // (the second only where its height stands above the first's: a crisp edge between two covers)
  t1 = saturate((t1 - 0.5) * 3.0 + 0.5 + (c1.a - c0.a) * 1.5) * step(0.02, w1);
  float3 tex = lerp(c0.rgb, c1.rgb, t1);
  float3 mean = lerp(mat_mean(m0), mat_mean(m1), t1);
  float4 nt = lerp(n0, n1, t1);
  // light and shade of the texture on the map's colour, and some of the texture's own hue
  float lum_t = dot(tex, float3(0.3, 0.5, 0.2)), lum_m = max(dot(mean, float3(0.3, 0.5, 0.2)), 0.02);
  float3 shade = clamp(lum_t / lum_m, 0.35, 1.9).xxx;
  float3 own = clamp(tex / max(mean, 0.02), 0.3, 2.2);
  float3 f = lerp(shade, own, 0.35) * lerp(1.0, nt.a, 0.6);
  float k = strength * fade;
  // the texture's normal (x east, y south: the picture's rows run north as p.y grows)
  float2 tn = (nt.xy * 2.0 - 1.0) * float2(1.0, -1.0);
  float3 t_e = normalize(float3(1.0, 0.0, -n.x / max(n.z, 0.2))), t_n = normalize(float3(0.0, 1.0, -n.y / max(n.z, 0.2)));
  n = normalize(n + (t_e * tn.x + t_n * tn.y) * (1.6 * k));
  return base * lerp(float3(1.0, 1.0, 1.0), f, k);
}

// The land's grain: patches of a few metres and of some tens of metres, fixed to the world,
// fading out where they would be smaller than a pixel. (gx, gy: how w.xy moves from pixel to pixel,
// taken outside the branches this is called in; the noise volume has one level, read at it.)
float3 land_grain(float3 col, float3 w, float2 gx, float2 gy) {
  if (look.x <= 0.0) return col;
  // (scales that divide 8192 m, so the pattern has no seam where org wraps)
  float2 q1 = (w.xy + org.xy) * 0.25, q2 = (w.xy + org.xy) * 0.03125;
  float2 fw = abs(gx) + abs(gy); // fwidth(w.xy)
  float f1 = saturate(1.6 - length(fw * 0.25) * 2.0), f2 = saturate(1.6 - length(fw * 0.03125) * 2.0);
  float n1 = noise.SampleLevel(noise_samp, float3(q1, 0.13), 0.0).r, n2 = noise.SampleLevel(noise_samp, float3(q2, 0.71), 0.0).g;
  return col * (1.0 + look.x * ((n1 - 0.5) * 0.14 * f1 + (n2 - 0.5) * 0.12 * f2));
}

float4 world_map(float2 xy, float2 dx, float2 dy);
float4 world_map_lod(float2 xy, float metres);
float4 world_map_blur(float2 xy, float2 dx, float2 dy, float s);
uint ihash(uint2 c, uint salt);

// ---- mountains ---------------------------------------------------------------------------------
// The land by its height, as mountains have it: woods up to the tree line (which falls from about
// 3800 m in the tropics to 2400 m at 45 degrees and to the sea beyond 72, geo.x), alpine meadows
// above it, scree and rock higher up, snow above the snow line (geo.y, lower in winter), and bare
// rock wherever the land is too steep for anything to hold (true slope, before the view's
// exaggeration). The lines wander with the lie of the land and are lower on slopes that face the
// pole. Only on the map's natural land (woods, grass, fields, bare land, rock, sand, ice), never on a
// town. Returns x rock, y meadow, z snow, w how much a tree may grow (0..1).
float natural_land(float3 c, out float ice) {
  // ice: the chunks' own (landmat.h), or the game's colour shared with piers (its own picture)
  ice = max(1.0 - smoothstep(0.025, 0.05, length(c - float3(0.991, 0.878, 0.829))),
            1.0 - smoothstep(0.025, 0.05, length(c - float3(0.911, 0.898, 0.849))));
  return saturate(max(land_props(c).z, ice));
}
// how much of a pattern whose cells are `cell` metres to keep where a pixel spans `px`: all of it
// down to three pixels a cell, none at one (the noise volume has no mip levels: finer than that,
// it had come out as streaks and speckles)
float nfade(float cell, float px) { return saturate(cell / max(px, 1e-4) * 0.5 - 0.5); }
float4 mountain_zones(float2 xy, float elev, float3 n, float px) {
  if (geo.x <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);
  float nz = max(abs(n.z), 1e-3);
  float steep = sqrt(max(0.0, 1.0 / (nz * nz) - 1.0)) / max(geo.w, 1e-3); // the true slope's tangent
  float2 p = xy + org.xy;
  float n1 = (noise.SampleLevel(noise_samp, float3(p / 1024.0, 0.31), 0.0).r - 0.5) * nfade(64.0, px);
  float n2 = (noise.SampleLevel(noise_samp, float3(p / 128.0, 0.67), 0.0).g - 0.5) * nfade(24.0, px);
  float2 nh = n.xy / max(length(n.xy), 1e-4);
  float pole = dot(nh, float2(0.0, geo2.x)) * saturate(steep * 2.5); // facing the pole: colder
  float e = elev + n1 * 260.0 + n2 * 70.0 + pole * 160.0;
  float T = geo.x, S = geo.y;
  float trees = 1.0 - smoothstep(T - 250.0, T + 40.0, e);
  float meadow = smoothstep(T - 150.0, T + 120.0, e);
  float snow = smoothstep(S - 50.0, S + 50.0, e);
  float scree = smoothstep(T + 350.0, max(S - 100.0, T + 400.0), e) * smoothstep(0.45, 0.65, n1 + 0.5 + n2 * 0.8);
  float cliff = smoothstep(0.65, 0.95, steep + n2 * 0.3); // from about 33 to 44 degrees
  snow *= 1.0 - smoothstep(0.80, 1.20, steep);             // snow does not lie on a cliff
  float rock = max(cliff, scree) * (1.0 - snow);
  meadow *= (1.0 - snow) * (1.0 - rock);
  trees *= 1.0 - cliff;
  return float4(rock, meadow, snow, trees * (1.0 - snow));
}
float3 mountain_colour(float3 base, float4 z, float ice, float nat, float3 w, float elev, float px) {
  float2 p = w.xy + org.xy;
  float strata = lerp(0.5, noise.SampleLevel(noise_samp, float3(p / 256.0, frac(elev * 0.013)), 0.0).r, nfade(16.0, px));
  float patch_n = lerp(0.5, noise.SampleLevel(noise_samp, float3(p / 128.0, 0.53), 0.0).g, nfade(24.0, px));
  float3 rockc = lerp(float3(0.45, 0.43, 0.40), float3(0.58, 0.56, 0.54), sty.x) * (0.78 + 0.36 * strata);
  float3 meadowc = lerp(float3(0.48, 0.53, 0.29), float3(0.60, 0.69, 0.38), sty.x) * (0.86 + 0.24 * patch_n);
  float3 snowc = lerp(float3(0.90, 0.92, 0.95), float3(0.95, 0.965, 0.99), sty.x);
  float snow = max(z.z, ice);
  float3 c = lerp(base, meadowc, z.y * nat);
  c = lerp(c, rockc, z.x * nat);
  return lerp(c, snowc, snow * nat);
}

// Far off a wood is its crowns: crowns 8 m apart on a jittered grid fixed to the world, each a dome
// lit from the sun's side, with darker gaps between; where a crown spans under a couple of pixels,
// their mean tone. (The flat tint that stood for woods beyond the tree models looked like a lawn.)
// Returns the crowns' colour (relative to the ground's own light) and how much of a spot they cover.
float4 canopy(float3 w, float3 tint, float px) {
  const float C = 8.0; // Mercator metres (8192 m, where org wraps, is a whole number of them)
  float detail = saturate((C / max(px, 1e-4) - 1.5) / 3.0);
  float3 light_dir = normalize(float3(sun.xy, max(sun.z, 0.08)));
  float mean_lit = 0.62 + 0.30 * saturate(light_dir.z * 1.5);
  float3 far_c = tint * mean_lit;
  if (detail <= 0.0) return float4(far_c, 0.82);
  float2 pp = (w.xy + org.xy) / C;
  float2 ip = floor(pp), fp = pp - ip;
  float best = 9.0;
  float2 off = float2(0.0, 0.0);
  uint hb = 0u;
  [unroll] for (int j = -1; j <= 1; j++)
    [unroll] for (int k = -1; k <= 1; k++) {
      float2 o = float2(k, j);
      // (the cell wrapped as org wraps, 1024 cells in 8192 m: the same crowns on either side of the wrap)
      uint h = ihash(uint2(wrap_index(ip.x + o.x, 1024.0), wrap_index(ip.y + o.y, 1024.0)), 7u);
      float2 c = o + 0.15 + 0.70 * float2(h & 1023u, (h >> 10) & 1023u) / 1023.0;
      float2 d = fp - c;
      float dd = dot(d, d);
      if (dd < best) { best = dd; off = d; hb = h; }
    }
  float rad = 0.55 + 0.22 * float((hb >> 20) & 255u) / 255.0;
  float2 q = off / rad;
  float r2 = dot(q, q);
  float cover = 1.0 - smoothstep(0.80, 1.0, r2);
  float3 nn = normalize(float3(q * 0.9, sqrt(saturate(1.0 - r2)) + 0.2));
  float lit = 0.42 + 0.62 * saturate(dot(nn, light_dir));
  float var = float((hb >> 12) & 255u) / 255.0;
  float3 near_c = tint * (0.86 + 0.28 * var) * lit;
  return float4(lerp(far_c, near_c, detail), lerp(0.82, cover, detail));
}
// ---- water ----------------------------------------------------------------------------------
// Waves in four sizes fixed to the world (64, 16, 4 and 1 m across), each drifting its own way and
// changing as it goes; a size finer than a few pixels is left out and only makes the surface
// rougher, so far off the sun's glitter spreads into a broad path instead of noise. The wind
// roughens the water in patches some hundreds of metres across, more so in rain and storm.
float wave_noise(float2 p, float size, float2 drift, float zs) {
  return noise.SampleLevel(noise_samp, float3(p / size + drift, zs), 0.0).a;
}
// the surface's slope (xy), and the variance of the slopes of the sizes left out (z), where a
// pixel spans `fp` metres
float3 water_slope(float2 xy, float fp) {
  float2 p = xy + org.xy; // (sizes that divide 8192 m: no seam where org wraps)
  float th = misc.x / 3600.0; // (the time wraps every hour)
  static const float L[4] = { 64.0, 16.0, 4.0, 1.0 };
  static const float A[4] = { 0.045, 0.06, 0.055, 0.045 };
  // How far each size drifts in an hour, and how far it changes, in repeats of the noise: whole
  // numbers, so that the waves go on with no jump where the time wraps. (Each its own way, as fast as
  // 0.35 / sqrt(L) repeats a second: (0.80, 0.60), (-0.50, 0.87), (0.96, -0.28), (-0.71, -0.71); and it
  // changes by 0.02 / sqrt(L) a second.)
  static const float2 DH[4] = { float2(126.0, 95.0), float2(-157.0, 274.0), float2(605.0, -176.0), float2(-895.0, -895.0) };
  static const float ZH[4] = { 9.0, 18.0, 36.0, 72.0 };
  float2 g = float2(0.0, 0.0);
  float var = 0.0;
  [unroll] for (int k = 0; k < 4; k++) {
    float keep = saturate(2.0 - fp * 8.0 / L[k]); // gone where one spans fewer than about four pixels
    float2 drift = DH[k] * th;
    float zs = 0.13 * k + ZH[k] * th;
    if (keep > 0.0) {
      float e = 0.06;
      float h0 = wave_noise(p, L[k], drift, zs);
      float hx = wave_noise(p + float2(e * L[k], 0.0), L[k], drift, zs);
      float hy = wave_noise(p + float2(0.0, e * L[k]), L[k], drift, zs);
      g += float2(hx - h0, hy - h0) / e * (A[k] * 0.15 * keep);
    }
    var += A[k] * A[k] * (1.0 - keep);
  }
  return float3(g, var);
}
// The water's colour at a spot: its own deep blue-green (lighter and greener over the shallows
// by a shore: `shore` 0..1), the sky in it by Fresnel's law, the sun's highlight on the waves'
// facets (a microfacet highlight as broad as the water is rough), and foam where it meets the
// shore (`edge` 0..1). `fp`: how many metres the pixel spans (its derivatives taken outside the branch
// this is called in); `vis`: what of the sun reaches the spot (sun_share, worked out once for the pixel).
float3 shade_water(float3 w, float shore, float edge, float fp, float vis) {
  float3 V = normalize(eye.xyz - w);
  float wind = noise.SampleLevel(noise_samp, float3((w.xy + org.xy) / 512.0, 0.77), 0.0).r;
  float amp = lerp(0.75, 1.20, wind) * (1.0 + 0.9 * wth.y + 0.4 * wth.x) * (1.0 - 0.5 * shore);
  float3 sl = water_slope(w.xy, fp);
  float3 n = normalize(float3(-sl.xy * amp, 1.0));
  float a2 = clamp(0.0015 + sl.z * amp * amp * 2.0 + fp * 0.002, 0.0015, 0.08); // (and rougher with the pixel's size: glitter, not sparkling noise)
  float ndv = max(dot(n, V), 0.02);
  float F = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);
  float3 R = reflect(-V, n);
  R = normalize(float3(R.xy, abs(R.z) + 0.02));
  float3 sky = atmosphere(R);
  float3 up_light = light_at(float3(0.0, 0.0, 1.0), w, vis);
  float3 deep = lerp(float3(0.020, 0.062, 0.085), float3(0.035, 0.115, 0.185), sty.x);
  float3 shallow = lerp(float3(0.065, 0.160, 0.150), float3(0.080, 0.230, 0.235), sty.x);
  float3 body = lerp(deep, shallow, shore) * up_light * 1.1;
  // (drawn like a film, the water keeps a little of the sky's sheen even seen from above)
  float3 col = lerp(body, sky, saturate(F + 0.06 * sty.x));
  // the sun
  float sh = vis * (1.0 - 0.9 * wth.x);
  float3 H = normalize(V + sun.xyz);
  float ndh = saturate(dot(n, H)), ndl = saturate(dot(n, sun.xyz));
  float dd = ndh * ndh * (a2 - 1.0) + 1.0;
  float D = a2 / (3.14159 * dd * dd);
  float Fh = 0.02 + 0.98 * pow(1.0 - saturate(dot(V, H)), 5.0);
  float spec = D * Fh * ndl / (4.0 * ndv);
  col += sun_color() * min(spec, 12.0) * sh * step(0.0, sun.z);
  // foam along the shore, broken up and moving
  float fn = noise.SampleLevel(noise_samp, float3((w.xy + org.xy) / 8.0, misc.x * 0.05), 0.0).g;
  float foam = edge * smoothstep(0.48, 0.78, fn) * saturate(2.0 - fp * 2.0);
  col = lerp(col, float3(0.86, 0.89, 0.91) * up_light, foam * 0.45);
  return col;
}

// how much of a map colour is vegetation (woods, grass, parks, cemeteries, fields), by the
// land's table (a line's colour is none of its entries: none)
float vegetation(float3 c) { return land_props(c).x; }

// Vegetation over an area rather than at a point: most of eight neighbours a few pixels away
// must be vegetation too. The antialiased edge of a green line colour passes the point test
// but has the line on one side and plain ground on the other; a path through a park only
// takes out a couple of the eight.
float veg_area(float2 uv) {
  float2 sz; tex0.GetDimensions(sz.x, sz.y);
  float2 d = 7.0 / sz;
  static const float2 ring[8] = { float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1),
    float2(0.7, 0.7), float2(-0.7, 0.7), float2(0.7, -0.7), float2(-0.7, -0.7) };
  float around = 0.0;
  for (int k = 0; k < 8; k++)
    around += vegetation(tex0.SampleLevel(samp0, uv + ring[k] * d, 1.5).rgb);
  return vegetation(tex0.SampleLevel(samp0, uv, 1.5).rgb) * smoothstep(0.55, 0.75, around / 8.0);
}

// share of the vegetation under tree crowns, by the land's table: woods and forests nearly all,
// cemeteries, orchards and swamps about half, parks a third, lawns some, meadows and fields none
float tree_share(float4 p) { return saturate(p.y / max(p.x, 0.01)); }
float tree_density(float3 c) { return tree_share(land_props(c)); }

// how much a wood is to be shown by the colour of its crowns: where no tree models stand
// How much the tree models stand here: within a ring's band of distance and its rectangle (the
// rings are cut to a budget of cells around the eye; outside what is left, no tree stands, and
// the woods there had been a flat green), fading out towards the last ring's end.
float models_cover(float3 w) {
  if (tree.y < 0.5) return 0.0;
  float d = length(w.xy - eye.xy);
  float cover = 0.0;
  [unroll] for (int k = 0; k < 4; k++) {
    if (tra[k].y <= 0.0) continue;
    float in_band = step(tra[k].x, d) * step(d, tra[k].y);
    float m = 0.03 * max(trr[k].z - trr[k].x, trr[k].w - trr[k].y);
    float inside = smoothstep(trr[k].x, trr[k].x + m, w.x) * (1.0 - smoothstep(trr[k].z - m, trr[k].z, w.x)) *
                   smoothstep(trr[k].y, trr[k].y + m, w.y) * (1.0 - smoothstep(trr[k].w - m, trr[k].w, w.y));
    float fade = tra[k].z > 0.5 ? 1.0 - smoothstep(0.55 * tra[k].y, tra[k].y, d) : 1.0;
    cover = max(cover, in_band * inside * fade);
  }
  return cover;
}
float woodland_at(float3 w) { return cloud.z * (1.0 - models_cover(w)); }
// `veg`: how much of this spot is vegetation; `woodland`: how much to stand in for trees
// that are not drawn as models here (too far to see, or outside the live image); `water`: how
// much of it is water (from the world's chunks; negative: told by the map colour)
float3 shade_ground_w(float3 base, float3 n, float3 w, float veg, float dense, float woodland, float2 pix, float water) {
  float3 nn = normalize(n);
  // (every derivative here, before the branches on what this pixel is: within them they are undefined
  // where the pixels beside it go the other way; and the noise volume has one level, read at it)
  float2 gx = ddx(w.xy), gy = ddy(w.xy);
  float fpx = max(length(abs(gx) + abs(gy)), 1e-4); // metres the pixel spans (fwidth)
  float wm = (water >= 0.0 ? saturate(water) : 1.0 - smoothstep(0.045, 0.12, length(base - WATER))) * tune.y;
  float vis = sun_share(w, nn); // (once for the pixel: the land's light and the water's)
  float3 light = light_at(nn, w, vis);
  if (veg > 0.01) {
    // grass: one pattern of fixed size on the world (it used to change size with the zoom),
    // smoothed away where it would be finer than a pixel
    float2 q = (w.xy + org.xy) * 0.0625;
    float g = lerp(0.5, noise.SampleLevel(noise_samp, float3(q, 0.61), 0.0).b, saturate(1.6 - fpx * 0.0625 * 2.0));
    // seen from afar a wood is its crowns (where the tree models do not reach), the ground dark
    // in the gaps between them
    float crowns = veg * dense * woodland;
    if (crowns > 0.01 && geo2.y > 0.5) {
      float3 tint = lerp(float3(0.21, 0.37, 0.17), float3(0.25, 0.45, 0.19), sty.x) * (0.88 + 0.24 * g);
      // stands of trees some tens and some hundreds of metres across, each its own shade and
      // hue (darker conifers, paler olive broadleaves): a wood far off is mottled, a lawn is not
      float2 mq = (w.xy + org.xy) / 128.0;
      float m1 = noise.SampleLevel(noise_samp, float3(mq, 0.29), 0.0).g, m2 = noise.SampleLevel(noise_samp, float3(mq * 0.25, 0.83), 0.0).r;
      tint *= 0.74 + 0.52 * m1;
      tint = lerp(tint * float3(0.82, 0.90, 0.92), tint * float3(1.14, 1.05, 0.80), smoothstep(0.25, 0.75, m2));
      // higher up the mountainside the darker blue-green of conifers (as the tree models there)
      if (geo.x > 0.0)
        tint = lerp(tint, tint * float3(0.66, 0.80, 0.82), 0.75 * smoothstep(0.35 * geo.x, 0.80 * geo.x, w.z / max(gnd.y, 1e-6) + 150.0 * (m1 - 0.5)));
      float4 cn = canopy(w, tint, fpx);
      // (in the gaps: the shade under the crowns, not the map's bright green)
      base = lerp(base, lerp(tint * 0.45, cn.rgb, cn.a), crowns);
    } else {
      crowns *= 0.55;
      base = lerp(base, float3(0.27, 0.46, 0.20) * (0.85 + 0.30 * g), crowns);
    }
    base *= lerp(1.0, 0.86 + 0.28 * g, veg * misc.z * (1.0 - crowns)); // grass
  }
  float3 col = base * light;
  if (wth.z > 0.01 && veg < 0.5) {
    // wet: darker, with the sky in it
    float3 V = normalize(eye.xyz - w);
    float3 R = reflect(-V, nn);
    float fres = 0.04 + 0.96 * pow(1.0 - saturate(dot(nn, V)), 5.0);
    col = lerp(col, col * 0.66 + atmosphere(normalize(float3(R.xy, max(R.z, 0.03)))) * fres * 0.5, wth.z * (1.0 - veg));
  }
  if (wm > 0.01) {
    // how near a shore: the water around, over some tens of metres and over a few
    float shore = 0.0, edge = 0.0;
    if (gnd.x > 0.5) {
      // (the water around read at points a little way off in eight directions, each from whichever
      // chunk is there: smooth, with no seam where one chunk meets the next)
      float far_w = 0.0, near_w = 0.0, far_n = 0.0, near_n = 0.0;
      float px = max(max(length(gx), length(gy)), 1e-3), blur_f = max(1.0, 10.0 / px), blur_n = max(1.0, 2.0 / px);
      [unroll] for (int k = 0; k < 8; k++) {
        float ang = k * 0.785398 + 0.39;
        float2 d = float2(cos(ang), sin(ang));
        float4 cf = world_map_blur(w.xy + d * 16.0, gx, gy, blur_f), cn = world_map_blur(w.xy + d * 3.0, gx, gy, blur_n);
        if (cf.a >= 0.0) { far_w += cf.a; far_n += 1.0; }
        if (cn.a >= 0.0) { near_w += cn.a; near_n += 1.0; }
      }
      if (far_n > 0.0) shore = 1.0 - smoothstep(0.45, 0.97, far_w / far_n);
      if (near_n > 0.0) edge = 1.0 - smoothstep(0.70, 0.97, near_w / near_n);
    }
    col = lerp(col, shade_water(w, shore, edge, fpx, vis), wm);
  }
  return with_haze(col, w, pix);
}
float3 shade_ground(float3 base, float3 n, float3 w, float veg, float woodland, float2 pix) { return shade_ground_w(base, n, w, veg, tree_density(base), woodland, pix, -1.0); }

// ---- tunnels and viaducts painted on the ground -------------------------------------
// The game paints every track flat on the map. Where the mask says a tunnel or a viaduct
// runs, what is painted there is taken off the ground again: its pixels are replaced by the
// ground found on either side of it. The track itself is redrawn where it belongs, under the
// ground or up on its deck (vs_track below). What counts as "painted there" is decided by
// distance from the track's centre line alone: close in the game paints rails and sleepers in
// greys and browns that no colour test could tell from a road. Returns the colour to use and,
// in `shade`, how much a deck overhead darkens the ground.
bool painted_line(float3 c) {
  float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
  return (mx > 0.47 && (mx - mn) > 0.55 * mx) || mx < 0.42; // a line colour, or the dark teeth and dots of its border
}
// a saturated colour: the colour of a line, as opposed to rails, sleepers or plain ground
bool line_painted(float3 c) {
  float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
  return mx > 0.47 && (mx - mn) > 0.55 * mx;
}
// how far a spot is from the centre line of the masked track it lies on, logical pixels
float mask_distance(float2 uv) {
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  if (m.b < 0.38 || length(m.rg * 2.0 - 1.0) < 0.5) return 1e6;
  return abs(m.a * 2.0 - 1.0) * trk.x;
}
float3 unpaint(float2 uv, float3 base, out float shade) {
  shade = 1.0;
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  if (m.b < 0.38) return base; // nothing, or a track on the ground: its bed covers what is painted
  float2 perp = m.rg * 2.0 - 1.0;
  float len = length(perp);
  if (len < 0.5) return base; // the blurred rim of a strip
  perp /= len;
  float2 step = float2(perp.x / trk.z, -perp.y / trk.w); // one logical pixel across the track, in image coordinates
  float d = (m.a * 2.0 - 1.0) * trk.x;                     // this pixel's distance from the centre line
  float hw = trk.y;                                        // half of what is painted, the teeth along its border included
  if (abs(d) > hw) return base;
  float2 c = uv - step * d;
  float3 found[2];
  float have[2];
  [unroll] for (int s = 0; s < 2; s++) {
    float dir = s == 0 ? -1.0 : 1.0;
    float r = hw + 6.0;
    have[s] = 0.0;
    found[s] = base;
    // step outwards past any other masked track lying alongside
    [unroll] for (int k = 0; k < 4; k++) {
      float2 q = c + step * (dir * r);
      if (mask_distance(q) > hw + 5.0) {
        // a blurred sample: the ground's tone there, not its detail, which would smear into stripes
        found[s] = tex0.SampleLevel(samp0, q, 3.0).rgb;
        have[s] = 1.0;
        break;
      }
      r += hw * 1.7 + 5.0;
    }
  }
  float w = saturate((d + hw) / (2.0 * hw));
  float3 fill = float3(0.70, 0.69, 0.66); // track as far as can be seen either way: a yard
  if (have[0] + have[1] > 0.5) fill = lerp(found[0], found[1], have[0] > 0.5 ? (have[1] > 0.5 ? w : 0.0) : 1.0);
  float edge = 1.0 - smoothstep(hw - 2.5, hw, abs(d));
  if (m.b < 0.75) shade = 1.0 - 0.16 * edge * saturate(1.5 - 1.5 * abs(d) / hw); // a viaduct: its deck shades the ground
  return lerp(base, fill, edge);
}

// ---- the railway as layers of its own -------------------------------------------------
// In 3D the add-on has the game draw its tracks, line colours and train sprites into one
// target of their own and its icons into another, instead of onto the map. The ground is then
// the clean map; the railway layer is laid over it only where no model stands in for what it
// shows: a track not in the save the models were built from (one just laid, a blueprint) is
// still there, flat. The icons are never dropped: they lie on the ground, and where a track
// has a model they lie on top of that model instead, at the height the track really is.
float4 rail_at(float2 uv) {
  if (rng.y < 0.5) return float4(0.0, 0.0, 0.0, 0.0);
  return rail_tex.SampleLevel(samp0, uv, 0.0);
}
// How much of the railway layer shows at a spot: none on a track that has a model, all
// elsewhere. `shade`: how much a deck overhead darkens the ground.
float rail_keep(float2 uv, out float shade) {
  shade = 1.0;
  if (trk.x <= 0.0) return 1.0;
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  if (m.b < 0.12 || length(m.rg * 2.0 - 1.0) < 0.5) return 1.0;
  float d = abs(m.a * 2.0 - 1.0) * trk.x;
  float inside = 1.0 - smoothstep(trk.y - 2.0, trk.y, d);
  if (m.b > 0.38 && m.b < 0.75) shade = 1.0 - 0.16 * inside * saturate(1.5 - 1.5 * d / trk.y);
  // what the game paints of a track reaches a little past the width measured for it (the teeth
  // of a viaduct, a line that is not quite where the model's curve runs): a few pixels more go
  return smoothstep(trk.y + 6.0, trk.y + 11.0, d);
}
// The game's icons over a spot of the image (premultiplied), none off the image.
float4 icon_uv(float2 uv) {
  if (rng.z < 0.5) return float4(0.0, 0.0, 0.0, 0.0);
  float2 e = min(uv, 1.0 - uv);
  if (min(e.x, e.y) < 0.0) return float4(0.0, 0.0, 0.0, 0.0);
  return icon_tex.SampleLevel(samp0, uv, 0.0);
}
// The icons as they lie on the ground: all of them, but for under the deck of a viaduct,
// where they are on the deck.
float4 icons_on_ground(float2 uv) {
  float4 ic = icon_uv(uv);
  if (ic.a <= 0.0 || trk.x <= 0.0) return ic;
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  if (m.b > 0.75 && length(m.rg * 2.0 - 1.0) >= 0.5) {
    // over a tunnel: what the game paints there (an underground station's concrete, the tunnel's
    // markers) is down there, not on the ground
    float dt = abs(m.a * 2.0 - 1.0) * trk.x;
    return ic * smoothstep(trk.y - 2.0, trk.y, dt);
  }
  if (m.b < 0.38 || m.b > 0.75 || length(m.rg * 2.0 - 1.0) < 0.5) return ic;
  float d = abs(m.a * 2.0 - 1.0) * trk.x;
  return ic * smoothstep(trk.y - 2.0, trk.y, d);
}
// What the game draws over the map in its label pass, laid on the ground where it belongs. It
// was drawn for the frame before this one, so it is looked up by where things were then.
float4 labels_at(float2 xy) {
  if (lab.z <= 0.0 || lbl.y > 0.5) return float4(0.0, 0.0, 0.0, 0.0);
  float2 uv = float2((xy.x + lab.x) * lab.z, -(xy.y + lab.y) * lab.w) + 0.5;
  float2 e = min(uv, 1.0 - uv);
  if (min(e.x, e.y) < 0.0) return float4(0.0, 0.0, 0.0, 0.0);
  // In the foreground of a low view the ground is shown several times larger than the game drew
  // it, and a label lying on it there becomes a slab of blurred letters across the picture: a
  // label fades out where one of its pixels covers more than about three of the screen's.
  float lw, lh;
  label_tex.GetDimensions(lw, lh);
  float2 px = uv * float2(lw, lh);
  float texels = max(length(ddx(px)), length(ddy(px)));
  float keep = smoothstep(0.22, 0.40, texels);
  return label_tex.SampleLevel(samp0, uv, 0.0) * keep;
}
// (duv_x, duv_y: how uv moves from pixel to pixel, for a caller that reads this within a branch,
// where the derivatives the sampler would take are undefined)
float3 ground_colour(float2 uv, float2 duv_x, float2 duv_y, out float shade) {
  float3 base = tex0.SampleGrad(samp0, uv, duv_x, duv_y).rgb;
  shade = 1.0;
  if (rng.y < 0.5) {
    // no layer this frame: the railway is in the image itself, and is taken off it as well as can be
    if (trk.x > 0.0) base = unpaint(uv, base, shade);
    return base;
  }
  float4 r = rail_tex.SampleGrad(samp0, uv, duv_x, duv_y);
  float keep = rail_keep(uv, shade);
  return base * (1.0 - r.a * keep) + r.rgb * keep;
}
float3 ground_colour(float2 uv, out float shade) { return ground_colour(uv, ddx(uv), ddy(uv), shade); }

// ---- passes ------------------------------------------------------------------------
struct FullV { float4 p : SV_Position; float2 ndc : TEXCOORD0; };
FullV vs_full(uint id : SV_VertexID) {
  FullV o;
  float2 uv = float2((id << 1) & 2, id & 2);
  o.ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
  o.p = float4(o.ndc, 0.0, 1.0);
  return o;
}

// the coarse railway map (wnear_tex): anything of the railway (a bed, a deck, a platform) in 8 x 8
// texels of the world's track mask
float4 ps_wnear(FullV i) : SV_Target {
  int2 p = int2(i.p.xy) * 8;
  float any = 0.0;
  [unroll] for (int y = 0; y < 8; y++)
    [unroll] for (int x = 0; x < 8; x++) {
      float b = wmask_tex.Load(int3(p + int2(x, y), 0)).b;
      any = max(any, step(128.0, b)); // kind 2 or more
    }
  return float4(any, 0.0, 0.0, 0.0);
}
// the table of the land's own colours (realistic_lut)
float4 ps_real_lut(FullV i) : SV_Target {
  int2 p = int2(i.p.xy);
  float3 c = float3(p.x % 64, p.y % 64, p.x / 64) / 63.0;
  if (p.y >= 128) return land_material_direct(c);
  if (p.y >= 64) return land_props_direct(c);
  return float4(realistic(c), palette_sure(c));
}
float4 ps_sky_plain(FullV i);
float4 ps_sky(FullV i) : SV_Target { float4 c = ps_sky_plain(i); return float4(grade(c.rgb, i.p.xy), 1.0); }
float4 ps_sky_plain(FullV i) {
  float3 d = normalize(cam_fwd.xyz + cam_right.xyz * (i.ndc.x * params.y * params.x) + cam_up.xyz * (i.ndc.y * params.x));
  float4 cl = clouds(eye.xyz, d, 1e9, march_offset(i.p.xy), (int)misc.w);
  float3 c;
  if (d.z < 0.0) {
    // below the horizon, past the end of the ground: haze, and clouds if the eye is above them
    c = haze(d) * (1.0 - 0.12 * saturate(-d.z * 4.0));
    c = c * cl.a + cl.rgb;
  } else {
    c = sky_full(d) * cl.a + cl.rgb;
    c = lerp(haze(d), c, smoothstep(0.0, 0.06, d.z));
  }
  return float4(c, 1.0);
}

// what is remembered of the land is remembered without the tunnels and viaducts painted on it
float4 ps_stamp(FullV i) : SV_Target {
  float2 uv = i.ndc * float2(0.5, -0.5) + 0.5;
  float under = 1.0;
  return float4(ground_colour(uv, under), 1.0);
}
// the railway layer put back on the image, for a frame that is shown in 2D after all
float4 ps_rail(FullV i) : SV_Target {
  float2 uv = i.ndc * float2(0.5, -0.5) + 0.5;
  float4 r = rail_tex.Sample(samp0, uv);
  float4 ic = rng.z > 0.5 ? icon_tex.Sample(samp0, uv) : float4(0.0, 0.0, 0.0, 0.0);
  return r * (1.0 - ic.a) + ic;
}
float4 ps_copy(FullV i) : SV_Target { return tex0.Sample(samp0, i.ndc * float2(0.5, -0.5) + 0.5); }

struct TerI { float3 p : POSITION; float2 uv : TEXCOORD0; float3 n : NORMAL; };
struct TerV { float4 p : SV_Position; float2 uv : TEXCOORD0; float3 n : NORMAL; float3 w : TEXCOORD1; };
TerV vs_terrain(TerI i) {
  TerV o;
  o.p = mul(vp, float4(i.p, 1.0));
  o.uv = i.uv; o.n = i.n; o.w = i.p;
  return o;
}

// The live image: what the game drew this frame. Its border is blended into the surroundings by the
// first output's alpha; the second's alpha is the share of its light ambient occlusion darkens
// (ao_share), which ps_compose reads from the picture's alpha. It gets there only with a blend state
// that weighs the second output by the first's alpha (dual-source: colour SRC_ALPHA / INV_SRC_ALPHA,
// alpha SRC1_ALPHA / INV_SRC_ALPHA); with plain alpha blending the second goes nowhere, and the
// picture's alpha is that of the border (1 inside it).
struct TerO { float4 c : SV_Target0; float4 share : SV_Target1; };
TerO ps_terrain(TerV i) {
  float under = 1.0;
  float3 base = ground_colour(i.uv, under);
  float2 e = min(i.uv, 1.0 - i.uv);
  float a = lerp(1.0, smoothstep(0.0, 0.05, min(e.x, e.y)), eye.w);
  float veg = vegetation(base);
  if (veg > 0.01) veg = min(veg, veg_area(i.uv));
  float4 ic = icons_on_ground(i.uv);
  base = base * under * (1.0 - ic.a) + ic.rgb;
  float3 c = shade_ground(base, i.n, i.w, veg * (1.0 - ic.a), woodland_at(i.w), i.p.xy);
  // labels and the track tools' drawings are not things in the scene: they keep their own colours
  float4 lb = labels_at(i.w.xy);
  float share = ao_share() * (1.0 - lb.a);
  c = c * (1.0 - lb.a) + lb.rgb * lerp(0.72, 1.0, params.z);
  TerO o;
  o.c = float4(c, a);
  o.share = float4(0.0, 0.0, 0.0, share);
  return o;
}

float2 mem_uv(float2 wxy, float4 m) { return float2((wxy.x - m.x) * m.z + 0.5, 0.5 - (wxy.y - m.y) * m.z); }

// the surroundings: remembered imagery, finest patch first, plain relief where nothing was seen
float4 ps_around(TerV i) : SV_Target {
  if (abs(i.w.x) < foot.x * 0.88 && abs(i.w.y) < foot.y * 0.88) discard;
  float elev = i.uv.x;
  // ground nobody has looked at yet takes the overall tone of the live image, so it does
  // not stand out as a differently coloured frame around it
  float3 tone = tex0.SampleLevel(samp0, float2(0.5, 0.5), 16.0).rgb;
  float3 land = lerp(float3(0.80, 0.85, 0.77), tone, 0.75) * lerp(1.0, 1.05, saturate(elev / 1200.0));
  // right next to the image the land carries on in the colours of the image's own edge
  float2 near_uv = saturate(float2(i.w.x / foot.x, -i.w.y / foot.y) * 0.5 + 0.5);
  float beyond = max(abs(i.w.x) / foot.x, abs(i.w.y) / foot.y) - 1.0;
  land = lerp(tex0.SampleLevel(samp0, near_uv, 6.0).rgb, land, smoothstep(0.0, 3.0, beyond));
  float3 base = lerp(land, WATER, foot.z * step(elev, 0.5) * step(-0.5, elev));
  float4 m = memC.Sample(mem_samp, mem_uv(i.w.xy, mem2)) * mem2.w;
  base = lerp(base, m.rgb / max(m.a, 0.001), smoothstep(0.25, 0.85, m.a));
  m = memB.Sample(mem_samp, mem_uv(i.w.xy, mem1)) * mem1.w;
  base = lerp(base, m.rgb / max(m.a, 0.001), smoothstep(0.25, 0.85, m.a));
  m = memA.Sample(mem_samp, mem_uv(i.w.xy, mem0)) * mem0.w;
  base = lerp(base, m.rgb / max(m.a, 0.001), smoothstep(0.25, 0.85, m.a));
  float3 c = shade_ground(base, i.n, i.w, vegetation(base), cloud.z, i.p.xy);
  return float4(c, ao_share()); // (drawn without blending: its alpha is the picture's, ps_compose's ambient share)
}

// ---- the ground from the world's own chunks (ground.h) -----------------------------------
// The land is a quadtree of chunks on the map's tile grid, zoom 2 to 19, each a 512-texel
// picture (and a margin of 8) drawn from the map's tiles in the game's style, and a patch of
// 32 x 32 grid cells of terrain. For every level a window of 64 x 64 chunks around the view
// says which picture and which patch is where.
static const float WORLD = 40075016.68557849;
static const float CHUNK_IN = 512.0 / 528.0, CHUNK_EDGE = 8.0 / 528.0;

// The cell of level k's window that holds a spot, and where in that chunk the spot is (0..1,
// rows running south).
bool chunk_cell(float2 xy, int k, out int2 cell, out float2 f) {
  float4 L = lvl[k];
  float2 c = float2(L.x + xy.x, L.y - xy.y) * L.z;
  float2 fc = floor(c);
  cell = int2(fc);
  f = c - fc;
  return fc.x >= 0.0 && fc.y >= 0.0 && fc.x < 64.0 && fc.y < 64.0;
}
uint2 chunk_entry(int2 cell, int k) { return gnd_page.Load(int3(cell.x, cell.y + 64 * k, 0)); }

// The map's colour at a spot (rgb) and how much of it is water (a), from the finest chunk
// there whose texels are no larger than the pixel (dx, dy: how the spot moves from pixel to
// pixel); a = -1 where no chunk is known.
float4 world_map(float2 xy, float2 dx, float2 dy) {
  float lx = length(dx), ly = length(dy);
  float fp = max(min(lx, ly), max(lx, ly) / 8.0); // the finer way, within what anisotropic filtering covers
  int want = (int)clamp(ceil(log2(WORLD / (512.0 * max(fp, 1e-3)))) - 2.0, 0.0, 17.0);
  [loop] for (int k = want; k >= 0; k--) {
    int2 cell; float2 f;
    if (!chunk_cell(xy, k, cell, f)) continue;
    uint2 e = chunk_entry(cell, k);
    if (e.x == 65535u) continue;
    float s = lvl[k].z * CHUNK_IN;
    return gnd_tex.SampleGrad(samp0, float3(CHUNK_EDGE + f * CHUNK_IN, (float)e.x), float2(dx.x, -dx.y) * s, float2(dy.x, -dy.y) * s);
  }
  return float4(0.0, 0.0, 0.0, -1.0);
}
// The same from the same chunk, blurred `s` times as wide as the pixel (a coarser level of the
// chunk's picture).
float4 world_map_blur(float2 xy, float2 dx, float2 dy, float s) {
  float lx = length(dx), ly = length(dy);
  float fp = max(min(lx, ly), max(lx, ly) / 8.0);
  int want = (int)clamp(ceil(log2(WORLD / (512.0 * max(fp, 1e-3)))) - 2.0, 0.0, 17.0);
  [loop] for (int k = want; k >= 0; k--) {
    int2 cell; float2 f;
    if (!chunk_cell(xy, k, cell, f)) continue;
    uint2 e = chunk_entry(cell, k);
    if (e.x == 65535u) continue;
    float g = lvl[k].z * CHUNK_IN * s;
    return gnd_tex.SampleGrad(samp0, float3(CHUNK_EDGE + f * CHUNK_IN, (float)e.x), float2(dx.x, -dx.y) * g, float2(dy.x, -dy.y) * g);
  }
  return float4(0.0, 0.0, 0.0, -1.0);
}
// The same where there are no pixels (in a vertex shader): `metres`, how large a spot to look at.
float4 world_map_lod(float2 xy, float metres) {
  int want = (int)clamp(ceil(log2(WORLD / (512.0 * max(metres, 1e-3)))) - 2.0, 0.0, 17.0);
  // the level asked for or a coarser one; failing those a finer one (close in, the coarse
  // chunks that are not drawn are not kept either)
  [loop] for (int n = 0; n < 18; n++) {
    int k = n <= want ? want - n : n;
    int2 cell; float2 f;
    if (!chunk_cell(xy, k, cell, f)) continue;
    uint2 e = chunk_entry(cell, k);
    if (e.x == 65535u) continue;
    float mip = max(0.0, log2(metres * lvl[k].z * 512.0));
    return gnd_tex.SampleLevel(samp0, float3(CHUNK_EDGE + f * CHUNK_IN, (float)e.x), mip);
  }
  return float4(0.0, 0.0, 0.0, -1.0);
}
// The ground's height (scaled) at a spot, from the terrain patch drawn there: the same two
// triangles per grid cell as the patch's mesh. False where no patch is drawn.
// (from level `from` down: where many spots close together are asked for, the first one's level
// is where the others start looking; `found` the level the height came from)
// (x the land as the elevation has it, which the railway, roads and buildings are built on; y the
// land as it is seen, with the detail the elevation cannot hold, as much of it as vs_ground keeps at
// each corner of the cell (detail_keep): none on water. With the whole detail everywhere, a boat, its
// wake and the water's mirror had found the water above or below where it is drawn. `vis` false: y is
// not wanted, and none of that is looked up.)
float detail_keep(float2 xy, float cell);
bool chunk_height2_from(float2 xy, int from, bool vis, out float2 h, out int found) {
  h = float2(0.0, 0.0);
  found = -1;
  [loop] for (int k = min(from, (int)gnd.z); k >= (int)gnd.w; k--) {
    int2 cell; float2 f;
    if (!chunk_cell(xy, k, cell, f)) continue;
    uint2 e = chunk_entry(cell, k);
    if (e.y == 65535u) continue;
    float2 g = f * 32.0;
    int2 q = clamp(int2(floor(g)), int2(0, 0), int2(31, 31));
    float2 t = saturate(g - float2(q));
    int s = (int)e.y;
    float2 ha = gnd_hgt.Load(int4(q.x + 1, q.y + 1, s, 0)), hb = gnd_hgt.Load(int4(q.x + 2, q.y + 1, s, 0));
    float2 hc = gnd_hgt.Load(int4(q.x + 1, q.y + 2, s, 0)), hd = gnd_hgt.Load(int4(q.x + 2, q.y + 2, s, 0));
    if (vis) {
      // the cell's corners where vs_ground has them (north-west, north-east, south-west, south-east;
      // rows run south), its grid's spacing (a loop: four copies of the lookup made every shader that
      // asks this half as large again)
      float span = 1.0 / (lvl[k].z * 32.0);
      float2 nw = xy + float2(q.x / 32.0 - f.x, f.y - q.y / 32.0) / lvl[k].z;
      float hy[4] = { ha.y, hb.y, hc.y, hd.y };
      [loop] for (int j = 0; j < 4; j++)
        if (hy[j] != 0.0) hy[j] *= detail_keep(nw + float2(span * (j & 1), -span * (j >> 1)), span);
      ha.y = hy[0]; hb.y = hy[1]; hc.y = hy[2]; hd.y = hy[3];
    }
    ha.y += ha.x; hb.y += hb.x; hc.y += hc.x; hd.y += hd.x;
    // the cell's two triangles meet along the diagonal from its north-east to its south-west corner
    float2 raw = (t.x + t.y <= 1.0) ? ha + (hb - ha) * t.x + (hc - ha) * t.y : hd + (hc - hd) * (1.0 - t.x) + (hb - hd) * (1.0 - t.y);
    h = raw * gnd.y;
    found = k;
    return true;
  }
  return false;
}
bool chunk_height_from(float2 xy, int from, out float h, out int found) { float2 h2; bool ok = chunk_height2_from(xy, from, false, h2, found); h = h2.x; return ok; }
bool chunk_height(float2 xy, out float h) { int k; return chunk_height_from(xy, (int)gnd.z, h, k); }
// the land as it is seen (with its detail, as vs_ground draws it)
bool chunk_height_vis(float2 xy, out float h) { int k; float2 h2; bool ok = chunk_height2_from(xy, (int)gnd.z, true, h2, k); h = h2.y; return ok; }
// The height field around the view (for the land's own shadows), laid on the world's grid.
float field_height(float2 p) {
  return height_tex.SampleLevel(height_samp, float2(p.x - gnd2.x, gnd2.y - p.y) * (0.5 / foot.w) + 0.5, 0.0).r * gnd.y;
}

// ---- the world's track mask --------------------------------------------------------------
// Every strip of the railway model (beds, decks, platforms, tunnels) drawn from straight above
// into a square fixed to the world's grid over the whole range of the models. A texel: rg the
// direction across the track, b its kind * 64 + half the width of what stands there (Mercator
// metres; kinds 1 tunnel, 2 viaduct, 3 bed, 4 platform), a the signed distance from the strip's
// middle line. Where strips overlap the nearest middle line wins. Unlike the mask of the game's
// picture it reaches as far as the models, and it measures what the models take up, not how
// wide the game paints a line.
bool wmask_at(float2 xy, out float4 m) {
  m = float4(0.0, 0.0, 0.0, 0.0);
  if (wmk.w < 0.5) return false;
  float2 uv = (xy - wmk.xy) * wmk.z * float2(0.5, -0.5) + 0.5;
  if (uv.x <= 0.0 || uv.y <= 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return false;
  float2 size; wmask_tex.GetDimensions(size.x, size.y);
  m = wmask_tex.Load(int3(int2(uv * size), 0));
  return m.b > 32.0;
}
int wmask_kind(float4 m) { return (int)(m.b / 64.0); }
float wmask_half(float4 m) { return m.b - 64.0 * floor(m.b / 64.0); }
// something of the railway stands on the land here: a bed, a deck, a platform (not a tunnel)
bool on_railway(float2 xy, out float4 m) { return wmask_at(xy, m) && wmask_kind(m) >= 2; }
// How much of the detail the elevation cannot hold the land keeps at a grid point (xy) of a terrain
// patch whose grid is `cell` across: none on water (it lies flat), and none on the railway where the
// engineered land does not reach to bank the land to it (far off). vs_ground draws its vertices so,
// and every height of the land as it is seen is read so (chunk_height2_from).
float detail_keep(float2 xy, float cell) {
  float keep = 1.0;
  float4 m = world_map_lod(xy, cell);
  if (m.a >= 0.0) keep *= smoothstep(0.045, 0.12, length(m.rgb - WATER));
  float4 wm;
  if (ted.w <= 0.0 && on_railway(xy, wm)) keep = 0.0;
  return keep;
}

// ---- the land as buildings, the railway and roads leave it (the engineered land) -----------
// Every building levels the land under it at its floor (the land at its middle), every road on
// the ground lays it at its surface (level across, or up the embankment of a ramp), and (phase
// three) the railway on the ground lays it at the foot of its bed: up its embankments, down its
// cuttings; around them the land slopes back to what it was. The footprints, the railway's beds
// and the roads' strips are drawn from above into a square fixed to the world's grid over the
// range of the models (vs_pad_*), in that order (the roads win: a level crossing, an underpass
// under the tracks), then every texel finds the nearest of them (ps_edit_x, ps_edit_y): x the
// height that one sets (scaled), y how far it is, texels, plus 1000 for a road, 2000 for an
// underpass, 3000 for the railway. Under a viaduct the land stays as it was.
// (Until phase three the railway kept the land it was built on and the rest was levelled round
// it, each on its own: where a road or a building was levelled beside an embankment the two met
// in a step.)
static const int EDIT_REACH = 10; // texels: how far ps_edit_x and ps_edit_y look for the nearest levelled spot
float ground_edit_w(float2 xy, float nat, out float w) {
  w = 0.0;
  if (ted.w <= 0.0) return nat;
  float4 m;
  if (on_railway(xy, m) && wmask_kind(m) == 2) return nat; // under a viaduct
  float2 size; tedit_tex.GetDimensions(size.x, size.y);
  float2 t = ((xy - ted.xy) * ted.z * float2(0.5, -0.5) + 0.5) * size - 0.5;
  float2 b = floor(t), f = t - b;
  int2 i0 = int2(b);
  if (i0.x < 0 || i0.y < 0 || i0.x + 1 >= (int)size.x || i0.y + 1 >= (int)size.y) return nat;
  float texel = 2.0 / (ted.z * size.x);
  float hs = 0.0, ws = 0.0;
  [loop] for (int k = 0; k < 4; k++) {
    int2 o = int2(k & 1, k >> 1);
    float2 e = tedit_tex.Load(int3(i0 + o, 0));
    float bw = (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
    bool rail = e.y >= 3000.0 && e.y < 1e6;
    if (!rail && (e.y > 1e6 || e.y >= 2000.0)) continue; // nothing levelled near, or an underpass: the land is opened there (cut_open)
    // (the railway is laid like a road: filled up to it and cut down to it, its banks as a road's)
    bool road = rail || e.y >= 1000.0;
    float dist = e.y - (rail ? 3000.0 : (road ? 1000.0 : 0.0));
    // texels: level within the first, back to the land at the second. Along a road (or the
    // railway) the bank no steeper than about 1 in 1.3 as drawn, wider where it is cut deeper,
    // as far as the nearest levelled spot is looked for; round a building a narrow strip only
    // (its foundation shows where the land falls away)
    float r0 = 0.75, r1 = road ? min(r0 + max(ted.w, 1.3 * abs(e.x - nat)) / texel, (float)EDIT_REACH - 0.5) : r0 + 0.6 * ted.w / texel;
    float fw = 1.0 - smoothstep(r0, r1, dist);
    // A building only cuts the land down to under its floor where it would rise into it; it
    // fills nothing (raised to the floor, the land had stood under each building as a mound with
    // cliffs round it): where the land falls away its foundation shows.
    float target = road ? e.x : min(e.x, nat);
    hs += target * fw * bw;
    ws += fw * bw;
  }
  if (ws < 1e-4) return nat;
  w = ws;
  return lerp(nat, hs / ws, ws);
}
float ground_edit(float2 xy, float nat) { float w; return ground_edit_w(xy, nat, w); }
// How much a spot is over an open-cut underpass (0..1, by the four texels around it): the land
// is left out there, and the trench's walls and the road below are seen.
float cut_open(float2 xy) {
  if (ted.w <= 0.0) return 0.0;
  float2 size; tedit_tex.GetDimensions(size.x, size.y);
  float2 t = ((xy - ted.xy) * ted.z * float2(0.5, -0.5) + 0.5) * size - 0.5;
  float2 b = floor(t), f = t - b;
  int2 i0 = int2(b);
  if (i0.x < 0 || i0.y < 0 || i0.x + 1 >= (int)size.x || i0.y + 1 >= (int)size.y) return 0.0;
  float acc = 0.0;
  [unroll] for (int k = 0; k < 4; k++) {
    int2 o = int2(k & 1, k >> 1);
    float2 e = tedit_tex.Load(int3(i0 + o, 0));
    float inside = (e.y >= 2000.0 && e.y < 3000.0) ? 1.0 - smoothstep(0.2, 0.8, e.y - 2000.0) : 0.0;
    acc += inside * (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
  }
  return acc;
}

// One patch of terrain per chunk drawn, all in one instanced draw. A vertex is a grid point
// (x, y) of the patch; z = 1 marks a skirt: the patch's edge hung down, so no gap opens where
// it meets a coarser patch.
struct GndI { float3 g : POSITION; float4 a : TEXCOORD1; float4 b : TEXCOORD2; };
struct GndV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; };
// The land as it is seen at a grid point of a patch: with its detail, less of it (`keep`) where it
// must not be (see vs_ground).
static float gnd_keep = 1.0;
float gnd_height(int2 c, int s) { float2 g = gnd_hgt.Load(int4(c.x, c.y, s, 0)); return g.x + g.y * gnd_keep; }
GndV vs_ground(GndI i) {
  GndV o;
  int2 c = int2(i.g.xy + 0.5);
  int s = (int)(i.a.w + 0.5);
  float cell = i.a.z / 32.0;
  float2 xy = i.a.xy + float2(c.x, -c.y) * cell;
  // the detail the elevation cannot hold: none on water (it lies flat), and none on the railway
  // where the engineered land does not reach to bank the land to it (far off)
  gnd_keep = detail_keep(xy, cell);
  float h = gnd_height(c + int2(1, 1), s);
  float sx = (gnd_height(c + int2(2, 1), s) - gnd_height(c + int2(0, 1), s)) * gnd.y / (2.0 * cell);
  float sy = (gnd_height(c + int2(1, 0), s) - gnd_height(c + int2(1, 2), s)) * gnd.y / (2.0 * cell); // rows run south
  // where a building or a road has levelled it, the land as they leave it; its slope from the
  // grid points around as they are left too (a bank lit as a bank)
  float w;
  float z = ground_edit_w(xy, h * gnd.y, w);
  if (w > 0.0) {
    float ze = ground_edit(xy + float2(cell, 0.0), gnd_height(c + int2(2, 1), s) * gnd.y), zw = ground_edit(xy - float2(cell, 0.0), gnd_height(c + int2(0, 1), s) * gnd.y);
    float zn = ground_edit(xy + float2(0.0, cell), gnd_height(c + int2(1, 0), s) * gnd.y), zs = ground_edit(xy - float2(0.0, cell), gnd_height(c + int2(1, 2), s) * gnd.y);
    sx = (ze - zw) / (2.0 * cell);
    sy = (zn - zs) / (2.0 * cell);
  }
  o.w = float3(xy, z - i.g.z * i.b.x * gnd.y);
  o.n = normalize(float3(-sx, -sy, 1.0));
  o.p = mul(vp, float4(o.w, 1.0));
  return o;
}

// Soft edges between the land's own covers. The chunks' pictures are drawn from the map's
// polygons, sharp to a few centimetres up close: water met grass, a wood met a field, sand met
// lawn along a ruled line. Where neither side is drawn sharp on purpose (a road or paved ground,
// a building, a painted line), the picture is read a little displaced, by a noise of a few metres
// fixed to the world, and blended with two neighbours across the edge: the line wanders and
// fades over a metre or two. Seen from far off the displacement is less than a pixel and this
// is skipped.
bool sharp_cover(float3 c) {
  // soft: what grows and the natural land (woods, grass, fields, sand, rock); sharp: paved ground,
  // roads and buildings, the town's land (housing, shops...), a painted line, a dark border
  float4 p = land_props(c);
  float mx = max(c.r, max(c.g, c.b));
  return max(p.x, p.z) < 0.5 || p.w > 0.5 || line_painted(c) || mx < 0.45;
}
float4 soft_cover(float2 xy, float4 m, float2 dx, float2 dy, out float3 real, out bool soft) {
  real = float3(0.0, 0.0, 0.0);
  soft = false;
  float px = max(length(dx), length(dy));
  float amp = 2.4;                                            // metres of displacement
  float keep = saturate(amp / max(px, 1e-3) * 0.6 - 0.3);
  if (keep <= 0.0 || sharp_cover(m.rgb)) return m;
  float2 p = (xy + org.xy) / 16.0;                            // (16 m divides 8192: no seam where org wraps)
  float2 n1 = float2(noise.SampleLevel(noise_samp, float3(p, 0.21), 0.0).r, noise.SampleLevel(noise_samp, float3(p, 0.53), 0.0).g) - 0.5;
  float2 n2 = float2(noise.SampleLevel(noise_samp, float3(p * 4.0, 0.37), 0.0).b, noise.SampleLevel(noise_samp, float3(p * 4.0, 0.81), 0.0).r) - 0.5;
  float2 warp = (n1 * 2.0 + n2 * 0.7) * amp * keep;
  // Four reads: there, and three more around it a metre and a half off, turned by the noise. Each
  // read is mapped to the land's own colour before they are blended (mapped after, a blend of two
  // covers came out as one or the other again, or as neither: a pale line between them). Left
  // out: what is drawn sharp; a read that is a blend of two colours itself, at an anti-aliased
  // edge (it maps to neither: spread a metre wide it showed as a pale fringe, and where the spot
  // itself is such a blend, the covers around fill it in); and the water's share of a read does
  // not tint the land beside it (the water is drawn over the land by its share).
  float turn = (n1.x + n2.y) * 6.2831853;
  float3 acc = float3(0.0, 0.0, 0.0);
  float4 macc = float4(0.0, 0.0, 0.0, 0.0);
  float lw = 0.0, n = 0.0;
  float3 any_real = float3(0.0, 0.0, 0.0);
  [unroll] for (int k = 0; k < 4; k++) {
    float ang = turn + k * 2.0943951;
    float2 at = xy + warp + (k == 0 ? float2(0.0, 0.0) : float2(cos(ang), sin(ang)) * (1.5 * keep));
    float4 t = world_map(at, dx, dy);
    if (t.a < 0.0 || sharp_cover(t.rgb)) continue;
    float4 rt = realistic_lut4(t.rgb);
    if (rt.a < 0.5) continue;
    float wk = k == 0 ? 1.5 : 1.0;
    float lt = (1.0 - saturate(t.a)) * wk;
    acc += rt.rgb * lt;
    lw += lt;
    macc += t * wk;
    n += wk;
    any_real = rt.rgb;
  }
  if (n <= 0.0) return m;
  real = lw > 1e-3 ? acc / lw : any_real;
  soft = true;
  return macc / n;
}

// The land: the chunk's picture, and on it what the game draws over its map this frame (the
// railway where no model stands in for it, its icons, its labels), where its picture reaches.
float4 ps_ground(GndV i) : SV_Target {
  float2 xy = i.w.xy;
  if (cut_open(xy) > 0.5) discard; // over an open-cut underpass
  float2 gx = ddx(xy), gy = ddy(xy);
  float pxm = max(length(gx), length(gy)); // Mercator metres a pixel
  float4 m = world_map(xy, gx, gy);
  float3 real_soft = float3(0.0, 0.0, 0.0);
  bool soft = false;
  if (m.a >= 0.0 && look.x > 0.0 && gnd2.w > 0.5) m = soft_cover(xy, m, gx, gy, real_soft, soft);
  float2 uv = float2(xy.x / foot.x, -xy.y / foot.y) * 0.5 + 0.5;
  // (how uv moves from pixel to pixel, for what is read of the game's picture within the branches
  // below, where the sampler's own derivatives are undefined)
  float2 duv_x = float2(gx.x / foot.x, -gx.y / foot.y) * 0.5, duv_y = float2(gy.x / foot.x, -gy.y / foot.y) * 0.5;
  float2 e = min(uv, 1.0 - uv);
  float edge = min(e.x, e.y);
  bool on_image = edge >= 0.0;
  float under = 1.0;
  float3 base;
  float veg = 0.0, dense = 0.0;
  float4 zone = float4(0.0, 0.0, 0.0, 1.0); // the mountains' zones here (mountain_zones)
  float3 gn = i.n; // the ground's normal, the textures' bumps on it
  if (m.a < 0.0) {
    // no chunk here yet: the game's picture where it has one, else the bare land
    base = on_image && geo2.z < 0.5 ? ground_colour(uv, duv_x, duv_y, under) : float3(0.839, 0.843, 0.804);
    float4 lp = land_props(base);
    veg = lp.x;
    dense = tree_share(lp);
  } else {
    base = m.rgb;
    float4 wm;
    if (wmk.w > 1.75 && wmask_at(xy, wm)) return float4(float3(wmask_kind(wm) == 4 ? 1.0 : 0.0, wmask_kind(wm) == 3 ? 1.0 : 0.0, wmask_kind(wm) == 2 ? 1.0 : 0.0) * (0.5 + 0.5 * saturate(abs(wm.a) / max(wmask_half(wm), 0.01))), 1.0); // N3D_DEBUG_WMASK
    if (on_railway(xy, wm)) {
      // The buildings the map has standing on modelled track are not drawn (vs_building): their
      // footprints on the map give way to railway land, which is what lies around a track.
      float footprint = 1.0 - smoothstep(0.05, 0.12, length(base - float3(0.792, 0.710, 0.549)));
      base = lerp(base, float3(0.78, 0.77, 0.73), footprint);
      soft = soft && footprint < 0.01;
    }
    float4 lp = land_props(base);
    veg = lp.x;
    dense = tree_share(lp);
    if (look.x <= 0.0) base = realistic_lut(base); // the map's look: a key back to the game's colour
    if (look.x > 0.0) {
      // shade where buildings stand close: the ground at the foot of their walls gets less sky
      float4 around = world_map_lod(xy, 7.0);
      float near = saturate(1.0 - length(around.rgb - float3(0.792, 0.710, 0.549)) / 0.22);
      float here = saturate(1.0 - length(base - float3(0.792, 0.710, 0.549)) / 0.10);
      float shade_b = 1.0 - look.w * near * (1.0 - here);
      // the land along the water is damp, darker for a few metres from it
      shade_b *= 1.0 - 0.22 * saturate((around.a - m.a) * 2.5) * step(0.0, around.a);
      base = land_grain(soft ? real_soft : realistic_lut(base), i.w, gx, gy) * shade_b;
      float4 mm = land_material(m.rgb);
      float snow_w = 0.0, rock_w = 0.0;
      if (geo.x > 0.0) {
        float ice;
        float nat = natural_land(m.rgb, ice);
        // snow lies on the town's ground too (gardens, lawns), not on roads, paving or roofs
        float hard = max(lp.w, 1.0 - smoothstep(0.05, 0.12, length(m.rgb - float3(0.792, 0.710, 0.549))));
        float snowable = max(nat, 1.0 - hard) * (1.0 - saturate(m.a * 2.0));
        if (snowable > 0.01) {
          float elev = i.w.z / max(gnd.y, 1e-6);
          zone = mountain_zones(xy, elev, normalize(i.n), pxm);
          float4 zn = float4(zone.x * nat, zone.y * nat, zone.z * snowable, zone.w);
          base = mountain_colour(base, float4(zn.xyz, 0.0), ice, 1.0, i.w, elev, pxm);
          veg *= 1.0 - max(max(zn.x, zn.z), ice * nat);
          zone.w = lerp(1.0, zone.w, nat);
          rock_w = zn.x;
          snow_w = max(zn.z, ice * nat);
        }
      }
      base = land_textured(base, i.w, gx, gy, pxm, mm * float4(1.0, 1.0, 1.0, 1.0 - saturate(m.a * 2.0)), rock_w, snow_w, gn);
    }
    if (on_image && rng.y > 0.5) {
      float4 r = rail_tex.SampleGrad(samp0, uv, duv_x, duv_y);
      float keep = rail_keep(uv, under);
      base = base * (1.0 - r.a * keep) + r.rgb * keep;
      veg *= 1.0 - r.a * keep;
    }
    // seen straight down the 3D view turns into the game's own picture, as the 2D view has it
    if (gnd2.z > 0.0 && on_image && geo2.z < 0.5) base = lerp(base, ground_colour(uv, duv_x, duv_y, under), gnd2.z * smoothstep(0.0, 0.03, edge));
  }
  float4 ic = icons_on_ground(uv);
  base = base * under * (1.0 - ic.a) + ic.rgb;
  // trees are models out to where they fade, a tint of crowns beyond; under the models the
  // forest floor, in their shade (it had been as bright as a lawn between the trunks)
  float mc = models_cover(i.w) * (1.0 - smoothstep(0.6, 2.5, pxm));
  base *= 1.0 - veg * (1.0 - ic.a) * dense * mc * zone.w * float3(0.30, 0.24, 0.30);
  float3 c = shade_ground_w(base, gn, i.w, veg * (1.0 - ic.a), dense, cloud.z * (1.0 - mc) * zone.w, i.p.xy, m.a < 0.0 ? -1.0 : m.a * (1.0 - ic.a));
  float4 lb = labels_at(xy);
  float share = ao_share() * (1.0 - lb.a);
  c = c * (1.0 - lb.a) + lb.rgb * lerp(0.72, 1.0, params.z);
  return float4(c, share);
}

// ---- trees -------------------------------------------------------------------------
// One instance per cell of a world-anchored grid over the live image. An instance looks up
// the map colour under it: no vegetation there, no tree. Which cells grow a tree, where in
// the cell, how big and what shade of green all come from the cell's own index, so a tree
// stays the same tree as the camera moves.
struct TreeI { float3 p : POSITION; float3 n : NORMAL; float kind : TEXCOORD0; float2 uv : TEXCOORD1; uint id : SV_InstanceID; };
struct TreeV { float4 p : SV_Position; float3 n : NORMAL; float3 w : TEXCOORD0; float3 c : COLOR0; float3 leaf : TEXCOORD1; };
// The trees' branch cards (foliage_mesh.h, the integration candidate's): their texel of the atlas
// (leaf.xy), for the crowns (leaf.z, the vertex's kind: 0 the trunk). The same cutout in colour, in
// the sun's shadow maps and in a shader pack's depth.
float4 leaf_sample(TreeV i) {
  return i.leaf.z > 0.5 ? leaf_atlas.Sample(samp0, i.leaf.xy) : float4(1, 1, 1, 1);
}
void ps_tree_shadow(TreeV i) { clip(leaf_sample(i).a - 0.45); }
// What the capture's geometry shaders put out (pack_hlsl.h, CapOut), here so that the pixel shader
// below has the whole of it: declaring only TEXCOORD10 at the pixel shader would put it in another
// input register. `leaf` goes to the rasteriser only: the stream output's 44 bytes leave it out.
struct CapRasterVertex {
  float4 sp : SV_Position; // (for the depth buffer only)
  float3 p : TEXCOORD0;
  nointerpolation uint n : TEXCOORD1;
  nointerpolation uint c : TEXCOORD2;
  nointerpolation uint uv : TEXCOORD3;
  nointerpolation uint lm : TEXCOORD4;
  nointerpolation uint ent : TEXCOORD5;
  nointerpolation uint mid : TEXCOORD6;
  nointerpolation uint tan : TEXCOORD7;
  nointerpolation uint mb : TEXCOORD8;
  float3 leaf : TEXCOORD10;
};
// a shader pack's depth of the trees: the crowns' cutout as in colour
void ps_tree_capture_depth(CapRasterVertex i) {
  if (i.leaf.z > 0.5) clip(leaf_atlas.Sample(samp0, i.leaf.xy).a - 0.45);
}

uint ihash(uint2 c, uint salt) {
  uint h = c.x * 73856093u ^ c.y * 19349663u ^ salt * 83492791u;
  h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
  return h;
}
float3 rand3(uint h) { return float3(h & 1023u, (h >> 10) & 1023u, (h >> 20) & 1023u) / 1023.0; }

// Seen from far away one tree in four is drawn, twice the size, then one in sixteen, and so
// on: a wood stays a wood of visible trees instead of turning into a carpet of specks. Each
// cell of a coarser grid hands down to one of its four quarters, level by level, so the tree
// that stands for a cell is a real tree inside it and is the same tree from every zoom.
float4 ps_tree(TreeV i, bool front : SV_IsFrontFace) : SV_Target {
  // (a branch card: its texel, cut out; seen from behind, its normal turned to the eye; its colour
  // the atlas's, a little of the tree's own)
  float4 texel = leaf_sample(i);
  clip(texel.a - 0.45);
  float3 nn = normalize(i.n) * (front ? 1.0 : -1.0);
  if (i.leaf.z > 0.5) i.c = texel.rgb * lerp(float3(1, 1, 1), saturate(i.c * 2.0), 0.25);
  // Crowns catch light from above even on their shaded side. The sun's shadow is looked up a
  // little towards the sun: a crown's own lumps had shaded it in stripes where the sun was low.
  float3 light = light_at(normalize(nn + float3(0.0, 0.0, 0.6)), i.w + sun.xyz * (treeh.z * 0.6));
  float3 col = i.c * light;
  if (sty.x > 0.0) {
    // Painted like an anime film's trees: the lit side warm yellow-green, the shaded side a
    // deep blue-green, a bright rim where the crown is seen against the light, and leafy
    // patches breaking up the surface.
    float3 V = normalize(eye.xyz - i.w);
    float lum = dot(light, float3(0.3, 0.5, 0.2));
    float lit = smoothstep(0.66, 0.84, lum);
    float3 leaf = i.c;
    float3 shade = leaf * float3(0.40, 0.56, 0.86);
    float3 sunlit = lerp(leaf * 1.30, float3(0.80, 0.88, 0.38), 0.28);
    float3 painted = lerp(shade, sunlit, lit) * lerp(0.62, 1.0, params.z) + leaf * 0.08;
    float patch_n = noise.SampleLevel(noise_samp, float3(pattern_xy(i.w.xy) * 0.22, i.w.z * 0.22), 0.0).g; // (some 4.5 m: 1584 to 7200 m)
    painted *= 0.93 + 0.12 * smoothstep(0.40, 0.60, patch_n);
    float rim = pow(1.0 - saturate(dot(nn, V)), 3.0) * saturate(dot(-V, sun.xyz) * 0.5 + 0.5) * params.z;
    painted += float3(0.85, 0.90, 0.50) * rim * 0.35;
    if (i.c.r < 0.40 && i.c.g < 0.30) painted = col; // the trunk keeps plain light
    col = lerp(col, painted, sty.x);
  }
  { float3 hz_ = with_haze(col, i.w, i.p.xy); return float4(hz_, ao_share()); }
}

// ---- buildings and street lamps ----------------------------------------------------
// Meshes come per map tile in the tile's own grid (quarter units, y down); one offset places
// a tile. A building stands on the ground under its anchor point, so it stays upright and
// whole on a slope, and sinks into the ground towards the border of the live image.
cbuffer Tile : register(b1) {
  float4 tile_o;  // xy north-west corner relative to the camera, z Mercator metres per quarter unit, w real metres per quarter unit
  float4 tile_p;  // x Mercator metres per real metre, y how far buildings have risen 0..1, z share of windows lit, w lamp brightness
  float4 tile_q;  // tracks only, see vs_track
};
struct BldI { int2 p : POSITION; int2 a : TEXCOORD0; uint2 hu : TEXCOORD1; float2 n : NORMAL; uint2 k : COLOR0; uint4 e : TEXCOORD2; uint2 ts : TEXCOORD3; };
struct BldV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; float4 q : TEXCOORD1; float3 c : COLOR0; nointerpolation uint4 sp : TEXCOORD2; float2 tq : TEXCOORD3; };

float ground_at(float2 uv) {
  float2 gsz; slab_h.GetDimensions(gsz.x, gsz.y);
  return slab_h.SampleLevel(height_samp, (uv * (gsz - 1.0) + 0.5) / gsz, 0.0).r;
}
float2 image_uv(float2 xy) { return float2(xy.x / foot.x, -xy.y / foot.y) * 0.5 + 0.5; }
// Ground height at a spot near the view: from the terrain patch drawn there (exactly as its
// triangles have it), or in the old way from the live image's own mesh on the image, and from
// the wider (and coarser) height field around it. The land as it is, before buildings and
// roads level it: what they stand on (their floors and surfaces are worked out from it).
float ground_nat(float2 xy) {
  if (gnd.x > 0.5) {
    float h;
    if (chunk_height(xy, h)) return h;
    return field_height(xy);
  }
  float2 uv = image_uv(xy);
  float2 e = min(uv, 1.0 - uv);
  if (min(e.x, e.y) >= 0.0) return ground_at(uv);
  return field_height(xy);
}
// The land as it is seen, before buildings and roads level it (with the detail the elevation
// cannot hold, ground.h terrain_detail)
float ground_vis(float2 xy) {
  float h;
  if (gnd.x > 0.5 && chunk_height_vis(xy, h)) return h;
  return ground_nat(xy);
}
// ... and as they leave it: what the land's own mesh shows (trees, lamps and labels stand on it)
float ground_xy(float2 xy) { return ground_edit(xy, ground_vis(xy)); }
// The map's colour at a spot: the world's chunks, or the live image, or what is remembered of
// the land around it. a = 0 where nothing is known.
// (One return, at the end: of the early ones the compiler took the value for one that may be unset,
// and a geometry shader that asks this, gs_cap_track, would then not emit what follows.)
float4 map_colour(float2 xy, float lod) {
  float4 c = float4(0.0, 0.0, 0.0, 0.0);
  if (gnd.x > 0.5) {
    float4 m = world_map_lod(xy, exp2(lod) * 0.75);
    if (m.a >= 0.0) c = float4(m.rgb, 1.0);
  }
  if (c.a < 0.5) {
    float2 uv = image_uv(xy);
    float2 e = min(uv, 1.0 - uv);
    if (min(e.x, e.y) >= 0.0 && geo2.z < 0.5) c = float4(tex0.SampleLevel(samp0, uv, lod).rgb, 1.0);
    else {
      float4 m = memA.SampleLevel(mem_samp, mem_uv(xy, mem0), lod) * mem0.w;
      if (m.a > 0.5) c = float4(m.rgb / m.a, 1.0);
    }
  }
  return c;
}
// Whether a train's model stands over a spot of the image (the mask has a code of its own for
// the footprints of the cars): what the railway layer shows there is the train's flat sprite.
bool under_a_car(float2 uv) {
  if (trk.x <= 0.0) return false;
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  return m.b > 0.275 && m.b < 0.325 && length(m.rg * 2.0 - 1.0) > 0.5 && abs(m.a * 2.0 - 1.0) * trk.x < trk.y;
}
// How far a spot of the image is from the centre line of a track that has a model above the
// ground (a bed or a deck), in logical pixels; a large number where there is none.
float track_distance(float2 uv) {
  if (trk.x <= 0.0) return 1e6;
  float2 e = min(uv, 1.0 - uv);
  if (min(e.x, e.y) < 0.0) return 1e6;
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  if (m.b < 0.12 || m.b > 0.75 || (m.b > 0.275 && m.b < 0.325) || length(m.rg * 2.0 - 1.0) < 0.5) return 1e6;
  return abs(m.a * 2.0 - 1.0) * trk.x;
}
// The colour the game gives the line that runs over a spot, if it paints one there (a = 1):
// the railway layer, where it is saturated. Known only on the image and with the layer.
float4 line_at(float2 xy) {
  float2 uv = image_uv(xy);
  float2 e = min(uv, 1.0 - uv);
  if (min(e.x, e.y) < 0.0) return float4(0.0, 0.0, 0.0, 0.0);
  if (under_a_car(uv)) return float4(0.0, 0.0, 0.0, 0.0);
  if (rng.y < 0.5) {
    float3 c = tex0.SampleLevel(samp0, uv, 0.0).rgb;
    return float4(c, line_painted(c) ? 1.0 : 0.0);
  }
  float4 r = rail_tex.SampleLevel(samp0, uv, 0.0);
  if (r.a < 0.5) return float4(0.0, 0.0, 0.0, 0.0);
  float3 c = r.rgb / r.a;
  return float4(c, line_painted(c) ? 1.0 : 0.0);
}
// 1 where buildings and the railway model are drawn, falling to 0 at the end of their range
// (the ranges are from the eye, across the ground: what the 3D camera sees, not the 2D view's middle)
float in_range(float2 xy) { return 1.0 - smoothstep(rng.w * 0.86, rng.w, length(xy - eye.xy)); }

// A building the map has standing across a modelled track is cut back to the side of the
// track its middle is on: every corner of it that is on the track, or beyond it, is moved to
// the edge of the room the track needs. The building keeps its walls and its roof (the walls
// of what lay beyond the track close the cut) and is only as much smaller as the track asks.
// (Cut away pixel by pixel instead, it stood open, with nothing in the cut.)
//
// One step: a corner that is on a track goes to that track's edge, on the building's side.
float2 off_the_track(float2 xy, float2 anchor) {
  float2 uv = image_uv(xy);
  float2 e = min(uv, 1.0 - uv);
  if (min(e.x, e.y) < 0.0) return xy;
  float4 m = mask_tex.SampleLevel(height_samp, uv, 0.0);
  float2 p = m.rg * 2.0 - 1.0;
  float len = length(p);
  if (m.b < 0.12 || m.b > 0.75 || (m.b > 0.275 && m.b < 0.325) || len < 0.5) return xy;
  p /= len;
  float need = (trk.y - 3.0) * 0.70 + 1.5;  // logical pixels from the centre line
  float d = (m.a * 2.0 - 1.0) * trk.x;      // where this corner is, along p
  if (abs(d) >= need) return xy;
  float mpp = 2.0 * foot.x / trk.z;         // metres to a logical pixel
  float2 centre = xy - p * (d * mpp);
  float side = dot(anchor - centre, p) >= 0.0 ? 1.0 : -1.0;
  return centre + p * (side * need * mpp);
}
// The whole of it: from the building's middle out to the corner, the first track met on the
// way is where the corner stops; then a step or two more for tracks that run alongside that one.
float2 clear_of_tracks(float2 xy, float2 anchor) {
  float2 ua = image_uv(anchor);
  float2 ea = min(ua, 1.0 - ua);
  if (min(ea.x, ea.y) < 0.0) return xy;      // the mask knows only what is on the image
  float mpp = 2.0 * foot.x / trk.z;          // metres to a logical pixel
  float need = ((trk.y - 3.0) * 0.70 + 1.5) * mpp;
  float2 to = xy - anchor;
  // the strips of the mask are trk.x wide to either side: steps shorter than that miss none
  int n = (int)clamp(ceil(length(to) / (trk.x * mpp * 1.6)), 1.0, 8.0);
  [loop] for (int k = 1; k <= n; k++) {
    float2 q = anchor + to * ((float)k / (float)n);
    float2 uq = image_uv(q);
    float2 eq = min(uq, 1.0 - uq);
    if (min(eq.x, eq.y) < 0.0) continue;
    float4 m = mask_tex.SampleLevel(height_samp, uq, 0.0);
    float2 p = m.rg * 2.0 - 1.0;
    float len = length(p);
    if (m.b < 0.12 || m.b > 0.75 || (m.b > 0.275 && m.b < 0.325) || len < 0.5) continue;
    p /= len;
    float2 centre = q - p * ((m.a * 2.0 - 1.0) * trk.x * mpp);
    float da = dot(anchor - centre, p), dv = dot(xy - centre, p);
    float side = da >= 0.0 ? 1.0 : -1.0;
    if (dv * side < need) {
      xy += p * (side * need - dv);
      break;
    }
  }
  xy = off_the_track(xy, anchor);
  return off_the_track(xy, anchor);
}
// What of the railway's models really stands at a spot: on the world's mask, and within the true
// width of what is there (a bed 2.8 m either side of its middle, a deck 3.4 m, a platform 6 m).
// Zoomed out the mask's strips are as wide as the game paints a line, many times that, and
// buildings beside a track had been taken for standing on it. `room`: that true half width.
bool rail_really(float2 xy, out float4 m, out float room) {
  room = 0.0;
  if (!on_railway(xy, m)) return false;
  int kind = wmask_kind(m);
  room = min(wmask_half(m), (kind == 2 ? 3.4 : (kind == 4 ? 6.0 : 2.8)) * tile_p.x);
  return abs(m.a) < room;
}
// The rest are cut back where they touch: a corner on the railway, or beyond it seen from the
// building's middle, goes to the edge of what stands there, on the building's side.
float2 clear_of_railway(float2 xy, float2 anchor) {
  float2 to = xy - anchor;
  float2 size; wmask_tex.GetDimensions(size.x, size.y);
  float texel = 2.0 / (wmk.z * size.x);
  float margin = 0.8 * tile_p.x;
  int n = (int)clamp(ceil(length(to) / (texel * 1.5)), 1.0, 24.0);
  float4 m;
  float room;
  [loop] for (int k = 1; k <= n; k++) {
    float2 q = anchor + to * ((float)k / (float)n);
    if (!rail_really(q, m, room)) continue;
    float2 p = m.rg / max(length(m.rg), 1e-4);
    float2 centre = q - p * m.a;
    float need = room + margin;
    float da = dot(anchor - centre, p), dv = dot(xy - centre, p);
    float side = da >= 0.0 ? 1.0 : -1.0;
    if (dv * side < need) {
      xy += p * (side * need - dv);
      break;
    }
  }
  [unroll] for (int r = 0; r < 2; r++) {
    if (!rail_really(xy, m, room)) break;
    float2 p = m.rg / max(length(m.rg), 1e-4);
    float2 centre = xy - p * m.a;
    float side = dot(anchor - centre, p) >= 0.0 ? 1.0 : -1.0;
    xy = centre + p * (side * (room + margin));
  }
  return xy;
}
// A building's floor: from the land under the corners and the middle of its box. Where the land
// falls away a foundation shows under the ground floor. (From the land at its middle alone, a long
// building on a slope was half buried at one end; from its highest corner, every building on a
// hillside stood on a tall plinth.)
float building_floor(float2 axy, uint4 e) {
  float ex = (exp2(e.x / 16.0) - 1.0) * tile_o.z, ey = (exp2(e.y / 16.0) - 1.0) * tile_o.z;
  float ang = e.z * (3.14159265 / 256.0);
  float2 u = float2(cos(ang), -sin(ang)); // the tile's axes have y down
  float2 v = float2(-u.y, u.x);
  // (the corners look for their land from the level the middle's came from: every vertex of every
  // building asks this, and searching every level for each of the five cost the most of its time)
  float mid, f;
  int lv = -1;
  if (gnd.x > 0.5 && chunk_height_from(axy, (int)gnd.z, mid, lv)) {
    f = mid;
    [unroll] for (int k = 0; k < 4; k++) {
      float2 c = axy + u * (((k & 1) != 0 ? 0.85 : -0.85) * ex) + v * (((k & 2) != 0 ? 0.85 : -0.85) * ey);
      float hc; int lc;
      f = max(f, chunk_height_from(c, lv, hc, lc) ? hc : field_height(c));
    }
    return lerp(mid, f, 0.5);
  }
  mid = ground_nat(axy); f = mid;
  [unroll] for (int k = 0; k < 4; k++) {
    float2 c = axy + u * (((k & 1) != 0 ? 0.85 : -0.85) * ex) + v * (((k & 2) != 0 ? 0.85 : -0.85) * ey);
    f = max(f, ground_nat(c));
  }
  // half way up from its middle to its highest corner: dug into the slope a little on the uphill
  // side (the land is cut back there), a foundation half as tall on the downhill side
  return lerp(mid, f, 0.5);
}
// Whether any of the railway's models is in the cells of the coarse map a building's box covers
// (or cannot be told: a box larger than the map's cells, no coarse map). Every vertex of a
// building asks the same; most buildings are nowhere near a track, and need ask no more.
bool rail_near_building(float2 axy, uint4 e) {
  if (wmk.w < 0.5) return false;
  if (wmk.w <= 1.25) return true;
  float ex = (exp2(e.x / 16.0) - 1.0) * tile_o.z, ey = (exp2(e.y / 16.0) - 1.0) * tile_o.z;
  float2 rel = (axy - wmk.xy) * wmk.z;
  float reach = (ex + ey) * wmk.z;
  if (abs(rel.x) > 1.0 + reach || abs(rel.y) > 1.0 + reach) return false;
  float ang = e.z * (3.14159265 / 256.0);
  float2 u = float2(cos(ang), -sin(ang));
  float2 v = float2(-u.y, u.x);
  float2 nsz; wnear_tex.GetDimensions(nsz.x, nsz.y);
  float2 half_ext = abs(u) * ex + abs(v) * ey;
  float2 lo = ((axy - half_ext - wmk.xy) * wmk.z * float2(0.5, -0.5) + 0.5) * nsz, hi = ((axy + half_ext - wmk.xy) * wmk.z * float2(0.5, -0.5) + 0.5) * nsz;
  int2 c0 = int2(floor(min(lo, hi))) - 1, c1 = int2(floor(max(lo, hi))) + 1;
  c0 = clamp(c0, int2(0, 0), int2(nsz) - 1); c1 = clamp(c1, int2(0, 0), int2(nsz) - 1);
  if (c1.x - c0.x > 8 || c1.y - c0.y > 8) return true;
  float any = 0.0;
  [loop] for (int cy = c0.y; cy <= c1.y; cy++)
    [loop] for (int cx = c0.x; cx <= c1.x; cx++)
      any = max(any, wnear_tex.Load(int3(cx, cy, 0)));
  return any >= 0.5;
}
// What of the railway's models a building stands over, all of its box looked at (its outline
// every few metres and a grid inside): 0 nothing, 1 track or platforms on the ground, 2 a viaduct.
// The answer is the same for every vertex of a building.
int railway_under(float2 axy, uint4 e) {
  if (wmk.w < 0.5) return 0;
  float ex = (exp2(e.x / 16.0) - 1.0) * tile_o.z * 0.92, ey = (exp2(e.y / 16.0) - 1.0) * tile_o.z * 0.92;
  float2 rel = (axy - wmk.xy) * wmk.z;
  float reach = (ex + ey) * wmk.z;
  if (abs(rel.x) > 1.0 + reach || abs(rel.y) > 1.0 + reach) return 0; // wholly outside the mask
  float ang = e.z * (3.14159265 / 256.0);
  float2 u = float2(cos(ang), -sin(ang)); // the tile's axes have y down
  float2 v = float2(-u.y, u.x);
  if (wmk.w > 1.25) {
    // first the coarse map: nothing of the railway in the cells the box covers, nothing under it
    float2 nsz; wnear_tex.GetDimensions(nsz.x, nsz.y);
    float2 half_ext = abs(u) * ex + abs(v) * ey;
    float2 lo = ((axy - half_ext - wmk.xy) * wmk.z * float2(0.5, -0.5) + 0.5) * nsz, hi = ((axy + half_ext - wmk.xy) * wmk.z * float2(0.5, -0.5) + 0.5) * nsz;
    int2 c0 = int2(floor(min(lo, hi))) - 1, c1 = int2(floor(max(lo, hi))) + 1;
    c0 = clamp(c0, int2(0, 0), int2(nsz) - 1); c1 = clamp(c1, int2(0, 0), int2(nsz) - 1);
    if (c1.x - c0.x <= 8 && c1.y - c0.y <= 8) {
      float any = 0.0;
      [loop] for (int cy = c0.y; cy <= c1.y; cy++)
        [loop] for (int cx = c0.x; cx <= c1.x; cx++)
          any = max(any, wnear_tex.Load(int3(cx, cy, 0)));
      if (any < 0.5) return 0;
    }
  }
  // A grid over the box (to 0.8 of its half sizes, a point every 4 m or so, 3 to 10 a side): over
  // the railway if its middle is, or one point in sixteen (and two at least) is. A building that
  // only touches a track at its side is not: its corners are moved off it (clear_of_railway).
  int nu = (int)clamp(ceil(1.6 * ex / (4.0 * tile_p.x)), 3.0, 10.0), nv = (int)clamp(ceil(1.6 * ey / (4.0 * tile_p.x)), 3.0, 10.0);
  float4 m;
  float room;
  int hits = 0, decks = 0;
  [loop] for (int gy = 0; gy < nv; gy++)
    [loop] for (int gx = 0; gx < nu; gx++) {
      float a = (gx + 0.5) / nu * 1.6 - 0.8, b = (gy + 0.5) / nv * 1.6 - 0.8;
      if (rail_really(axy + u * (a * ex) + v * (b * ey), m, room)) { hits++; decks += wmask_kind(m) == 2 ? 1 : 0; }
    }
  bool centre = rail_really(axy, m, room);
  if (centre) { hits++; decks += wmask_kind(m) == 2 ? 1 : 0; }
  if (!centre && (hits < 2 || hits * 16 < nu * nv)) return 0;
  return decks * 2 >= hits ? 2 : 1;
}
static const float AIR_RIGHTS = 8.0; // metres: a tower over the player's track stands on a deck this high
BldV vs_building(BldI i) {
  BldV o;
  float2 axy = tile_o.xy + float2(i.a.x, -i.a.y) * tile_o.z;
  float inside = in_range(axy) * tile_p.y;
  float h = i.hu.x * 0.1;
  float roof = (i.k.x & 1u) != 0u ? 1.0 : 0.0;
  bool foot = (i.k.x & 2u) != 0u; // a wall's foot: down into the land under it
  uint part = i.e.w;
  float2 pxy = tile_o.xy + float2(i.p.x, -i.p.y) * tile_o.z;
  // A tile read with the player's railway in hand had its buildings cut for the railway, and its
  // towers lifted over it, when it was read (railcut.h): this shader knows nothing of the railway.
  // Compiled with BLD_GPU_RAIL (a tile read without it) the railway is looked for on the world's
  // mask, vertex by vertex, as before. (Two shaders: a branch on a constant that chose between the
  // two made the shader compiler run out of stack.)
#ifdef BLD_GPU_RAIL
  // a wall shared with a lower building beside it: only while that building is not drawn (tile_q.x:
  // how tall a building must be to be drawn in this tile now)
  // (and near the railway: the building beside may be left out or lifted over a track, and the wall
  // they share had stayed unbuilt below its roof, the building standing open. Where both stand the
  // wall is inside them, and does not show.)
  const bool near_rail = wmk.w > 0.5 && rail_near_building(axy, i.e);
#else
  const bool near_rail = false;
#endif
  if ((i.k.x & 4u) != 0u && float(i.ts.y >> 8) >= tile_q.x && !near_rail) inside = 0.0;
  // Over the player's track (built where the map has a building): a tower is lifted onto a deck
  // over it, whole; anything smaller, or over a viaduct, is left out whole. (Cut back to the
  // track's edge instead, a building stood open, or its far side folded onto the cut as one blind
  // slab.) Near a track but not over it: corners on it are moved off it.
  // A tower is the building as a whole (kind bit 3, the height of its tallest part): its parts are
  // lifted together, and a part that stays below the deck is left out.
  float lift = 0.0;
#ifdef BLD_GPU_RAIL
  if (near_rail) {
    int under = railway_under(axy, i.e);
    if (under != 0) {
      if (under == 1 && (i.k.x & 8u) != 0u && i.ts.x * 0.1 > AIR_RIGHTS + 0.5) lift = AIR_RIGHTS;
      else inside = 0.0;
    } else pxy = clear_of_railway(pxy, axy);
  } else {
    // without the world's mask: by the mask of the game's picture, on the picture only
    if (trk.x > 0.0) pxy = clear_of_tracks(pxy, axy);
    // a building the map has standing right on a modelled track (a station hall over its
    // platforms, a shed over its yard) is left out: the track and what runs on it are to be seen
    if (track_distance(image_uv(axy)) < (trk.y - 3.0) * 0.70) inside = 0.0;
  }
  if (part == 7u && lift <= 0.0) inside = 0.0; // a tower's underside: only of one lifted over a track
#endif
  // The floor (building_floor). The walls go down from it to below the land at each corner: where
  // the land falls away, a foundation shows under the ground floor (and none floats on a slope).
  float floor_z = building_floor(axy, i.e);
  h = max(h, lift);
  float z = floor_z + h * inside * tile_p.x, below = 0.0;
  if (foot && lift <= 0.0) {
    z = min(floor_z, min(ground_xy(pxy), ground_nat(pxy))) - 0.8 * tile_p.x;
    below = (z - floor_z) / tile_p.x;
  }
  // Two walls the map has on one line (a terrace's outline and each house's, a building and a part
  // of it, their corners not shared) were both drawn there and fought over every pixel, the windows
  // of one showing through the other in specks; so did two roofs at one height. Each building's
  // walls stand out from it, and its roofs up, by a hair of its own (half a centimetre to six at a hundred
  // metres): of two such, one always wins.
  {
    float hair = length(float3(pxy, z) - eye.xyz) * (5.0e-5 + 6.0e-4 * frac(i.k.y * 0.618034 + 0.17)); // (two buildings' hairs well apart: the depth buffer tells them apart)
    if (roof > 0.5) z += hair;
    else if (part != 7u) pxy += float2(i.n.x, -i.n.y) / max(length(float2(i.n.x, i.n.y)), 1e-3) * hair;
  }
  float3 wp = float3(pxy, z);
  if (inside > 0.004) o.p = mul(vp, float4(wp, 1.0));
  else o.p = float4(0.0, 0.0, -1.0, 1.0); // out of range: the whole building goes behind the near plane
  o.w = wp;
  o.n = roof > 0.5 ? float3(0.0, 0.0, 1.0) : float3(i.n.x, -i.n.y, 0.0);
  if (i.e.w == 4u) o.n = float3(i.n.x, -i.n.y, sqrt(saturate(1.0 - dot(i.n, i.n)))); // a pitched roof's slope
  if (part == 7u) o.n = float3(0.0, 0.0, -1.0);
  o.q = float4(i.hu.y * tile_o.w, h + below, roof, i.k.y / 255.0);
  o.sp = uint4(i.e.w, i.ts.y & 255u, i.ts.x, 0u);
  o.tq = float2(i.p);
  // the colour the map itself gives this building's footprint, so the blocks keep the map's palette;
  // not where a line is painted across it
  float4 under = map_colour(axy, 2.0);
  o.c = (under.a < 0.5 || painted_line(under.rgb)) ? float3(0.82, 0.76, 0.66) : under.rgb;
  return o;
}

// ---- the buildings' own materials ---------------------------------------------------------
// Each building has a style (buildings.h, building_style): brick, stone, a glass tower, ribbon
// windows, a house, a warehouse, render. Its walls are painted by it: courses of brick, stone
// panels with floor bands, a curtain wall of glass with mullions, clapboard, ribbed metal;
// windows that hold the sky and the sun by day and are lit at night; shopfronts on the ground
// floor of the bigger ones; a parapet above the roof; roofs of bitumen, gravel or white
// membrane with plant on them; tiles on pitched roofs.
float hash1(float x) { return frac(sin(x * 91.3458) * 47453.5453); }
// glass: the sky in it, the sun's glint (as much as reaches it, `vis`: sun_share, worked out once for
// the pixel), darker straight on
float3 glass_of(float3 tint, float3 n, float3 w, float vis) {
  float3 V = normalize(eye.xyz - w);
  float3 R = reflect(-V, n);
  float3 sky = R.z > 0.0 ? atmosphere(normalize(float3(R.xy, max(R.z, 0.02)))) : lerp(haze(R) * 0.55, float3(0.20, 0.21, 0.24), saturate(-R.z * 3.0));
  float fres = 0.10 + 0.90 * pow(1.0 - saturate(dot(n, V)), 4.0);
  float3 c = lerp(tint * 0.35, sky, saturate(0.35 + fres));
  c += sun_color() * pow(saturate(dot(R, sun.xyz)), 350.0) * 6.0 * vis;
  return c;
}
// ---- The walls of real materials (textures.h): brick, stone, render, clapboard, ribbed metal, concrete;
// glass towers and tall brick ones of whole facade textures. Windows framed and set into the wall (what
// of the reveal shows depends on the view), a sill and a lintel; behind each pane a room (interior
// mapping: the view's ray goes on into a box the size of the room, and the room's panorama is looked up
// in the direction of where it meets the box's walls, from the room's middle): homes, offices, shops by
// what the building is, some with blinds drawn, some lit at night. The glass reflects the sky over it.
// the rooms (tools/make_textures.py ROOMS): homes 0-5, offices 6-7, shops 8-10, a reading room 11, a
// hospital's 12, a warehouse 13
uint room_of(uint style, bool shop, uint h) {
  if (shop) return 8u + h % 3u;
  if (style == 5u) return 13u;
  if (style == 2u || style == 3u) return 6u + h % 2u;
  if (style == 1u) return (h & 7u) < 2u ? 11u + (h >> 3) % 2u : 6u + (h >> 3) % 2u;
  return h % 6u;
}
// a room's panorama in the direction h (+Z its far wall, +Y up): the cube's face and the point on it
// (by hand: shader model 4.0 has no arrays of cubes)
float3 room_at(float3 h, uint room, float lod) {
  float3 a = abs(h);
  float2 f;
  uint face;
  if (a.x >= a.y && a.x >= a.z) { face = h.x > 0.0 ? 0u : 1u; f = float2(h.x > 0.0 ? -h.z : h.z, h.y) / a.x; }
  else if (a.y >= a.z) { face = h.y > 0.0 ? 2u : 3u; f = float2(h.x, h.y > 0.0 ? -h.z : h.z) / a.y; }
  else { face = h.z > 0.0 ? 4u : 5u; f = float2(h.z > 0.0 ? h.x : -h.x, h.y) / a.z; }
  float2 t = clamp(float2(f.x, -f.y) * 0.5 + 0.5, 0.004, 0.996);
  return room_faces.SampleLevel(mat_samp, float3(t, (float)(room * 6u + face)), lod).rgb;
}
// The room behind a pane: `p` where the pane is met on the room's front wall (x across, -0.5..0.5 of the
// room's width, y up, of its height), `d` the view's direction in the room's frame (x across, y up, z in),
// `size` the room's width, height and depth in metres; `hand` -1 where x runs to the viewer's left
float3 room_seen(float2 p, float3 d, float3 size, uint room, float hand, float lod) {
  float3 half_ = size * 0.5;
  float3 o = float3(p.x * size.x, p.y * size.y, -half_.z);
  float3 dd = d + (abs(d) < 1e-4 ? 1e-4 : 0.0);
  float3 t3 = (sign(dd) * half_ - o) / dd;
  float t = min(min(t3.x, t3.y), t3.z);
  float3 h = (o + dd * max(t, 0.0)) / half_;
  h.x *= hand;
  return room_at(h, room, lod);
}
// a material's texture on a wall at uv (its gradients given), its normal turned into the world by the
// wall's frame (n out, T along, up) and `k` how strongly
float4 wall_tex(int m, float2 uv, float2 gx, float2 gy, float3 n, float3 T, float k, out float3 nw) {
  float4 c = mat_col.SampleGrad(mat_samp, float3(uv, m), gx, gy);
  float4 nr = mat_nrm.SampleGrad(mat_samp, float3(uv, m), gx, gy);
  float2 tn = (nr.xy * 2.0 - 1.0) * k;
  nw = normalize(n + T * tn.x + float3(0.0, 0.0, 1.0) * tn.y);
  c.rgb *= lerp(1.0, nr.a, 0.7 * k); // its occlusion
  return c;
}
// (the glass's reflection is the sky's light, not the wall's: added after the wall is lit, as its glow is)
static const float REFLECT = 0.8;
// (`vis`: what of the sun reaches the wall, sun_share, worked out once for the pixel)
float3 facade_of(BldV i, inout float3 n, float night, inout float3 glow, float vis) {
  uint part = i.sp.x, style = i.sp.y;
  float roof_h = i.sp.z * 0.1;
  float rnd = i.q.w;
  uint seed = (uint)(rnd * 255.0 + 0.5);
  float r1 = frac(rnd * 13.7), r2 = frac(rnd * 7.31), r3 = frac(rnd * 3.17);
  float3 n0 = n;
  // u: metres along the wall, to the right as one faces it, from a line fixed in the world (not from
  // the outline's first corner: two outlines of one building on one line, the building and a part of
  // it, are both drawn there, and with their windows in different places they showed through each
  // other in specks). Pattern metres (pattern_xy): a wall along either axis of the world keeps its
  // windows where org2 wraps; one at an angle to them has them moved there, every 7.2 km the view
  // travels, which no pattern laid by its place in the world (known only modulo the wrap) can help.
  float3 right = normalize(float3(-n0.y, n0.x, 0.0) + float3(1e-6, 0.0, 0.0));
  float y = i.q.y, u = dot(pattern_xy(i.w.xy), right.xy);
  float k_tex = saturate(geo2.w);
  bool tex = k_tex > 0.0;
  // (all the gradients here, out of the branches below)
  float2 du = float2(ddx(u), ddy(u)), dyv = float2(ddx(y), ddy(y));
  float3 dwx = ddx(i.w), dwy = ddy(i.w);
  float2 fw = float2(max(abs(du.x) + abs(du.y), 1e-4), max(abs(dyv.x) + abs(dyv.y), 1e-4)); // metres per pixel along and up
  float3 V = normalize(eye.xyz - i.w);
  // the wall's frame: T along it (the way u grows: the viewer's right), up, n out
  float3 T = right;
  float hand = 1.0;
  // the building's colours: the tint of what is painted (render, clapboard, metal), as before
  static const float3 BRICKC[4] = { float3(0.55, 0.27, 0.20), float3(0.47, 0.22, 0.17), float3(0.62, 0.36, 0.26), float3(0.40, 0.26, 0.22) };
  static const float3 STONEC[4] = { float3(0.80, 0.76, 0.68), float3(0.70, 0.70, 0.68), float3(0.86, 0.84, 0.78), float3(0.62, 0.60, 0.57) };
  static const float3 TINTC[4] = { float3(0.30, 0.48, 0.62), float3(0.32, 0.58, 0.56), float3(0.50, 0.42, 0.32), float3(0.55, 0.58, 0.62) };
  static const float3 HOUSE[5] = { float3(0.86, 0.82, 0.70), float3(0.72, 0.80, 0.84), float3(0.84, 0.74, 0.62), float3(0.78, 0.82, 0.70), float3(0.90, 0.88, 0.84) };
  static const float3 METALC[3] = { float3(0.62, 0.64, 0.66), float3(0.72, 0.68, 0.58), float3(0.45, 0.52, 0.60) };
  static const float3 RENDER[4] = { float3(0.92, 0.89, 0.82), float3(0.86, 0.80, 0.70), float3(0.80, 0.84, 0.86), float3(0.90, 0.84, 0.78) };
  // the wall's material, and what it is painted (a tint on the texture; the colour without textures)
  int wm;
  float3 tint = float3(1.0, 1.0, 1.0), plain;
  if (style == 0u) {
    wm = roof_h >= 25.0 && r2 < 0.5 ? MAT_TOWER_BRICK : (r1 < 0.45 ? MAT_BRICK : (r1 < 0.80 ? MAT_BRICK_OLD : MAT_STONE_IRR));
    plain = BRICKC[(int)(r1 * 3.999)];
    if (wm == MAT_TOWER_BRICK) tint = float3(1.3, 1.25, 1.22);
  } else if (style == 1u) {
    wm = roof_h >= 20.0 ? (r1 < 0.5 ? MAT_CONCRETE : MAT_TOWER_OFFICE) : (r1 < 0.5 ? MAT_RUBBLE : MAT_STONE_IRR);
    tint = lerp(float3(1.0, 1.0, 1.0), float3(1.04, 1.0, 0.92), r2) * (wm == MAT_TOWER_OFFICE ? 1.3 : 1.0);
    plain = STONEC[(int)(r1 * 3.999)];
  } else if (style == 2u) {
    wm = r1 < 0.6 ? MAT_CURTAIN : MAT_TOWER_OFFICE;
    // (the office facade a little lighter, as in style 1: it had been set and then overwritten)
    tint = lerp(float3(1.0, 1.0, 1.0), TINTC[(int)(r2 * 3.999)] * 1.7, 0.30) * (wm == MAT_TOWER_OFFICE ? 1.25 : 1.0);
    plain = TINTC[(int)(r1 * 3.999)];
  } else if (style == 3u) {
    wm = r1 < 0.5 ? MAT_CONCRETE_DARK : MAT_CONCRETE;
    plain = STONEC[(int)(r1 * 3.999)];
  } else if (style == 4u) {
    wm = r1 < 0.6 ? MAT_SIDING : MAT_PLASTER;
    plain = HOUSE[(int)(r2 * 4.999)];
    tint = plain * 1.2;
  } else if (style == 5u) {
    wm = MAT_METAL;
    plain = METALC[(int)(r1 * 2.999)];
    tint = plain * 1.5;
  } else {
    wm = MAT_PLASTER;
    plain = RENDER[(int)(r1 * 3.999)];
    tint = plain * 1.1;
  }
  plain *= 0.93 + 0.14 * r2;
  // a facade texture with its own windows (the facade maps 0, 1, 2), and the plain wall it has where
  // it has none (a parapet, a gable, a penthouse, its shops)
  int facade = wm == MAT_CURTAIN ? 0 : (wm == MAT_TOWER_BRICK ? 1 : (wm == MAT_TOWER_OFFICE ? 2 : -1));
  int pm = facade == 0 ? MAT_CONCRETE_DARK : (facade == 1 ? MAT_BRICK_OLD : (facade == 2 ? MAT_CONCRETE : wm));
  float tile = MAT_TILE[wm];
  float2 uv = float2(u, -y) / tile, gx = float2(du.x, -dyv.x) / tile, gy = float2(du.y, -dyv.y) / tile;
  float ptile = MAT_TILE[pm];
  float2 puv = float2(u, -y) / ptile, pgx = gx * (tile / ptile), pgy = gy * (tile / ptile);
  if (!tex) facade = -1;

  if (part == 7u) return float3(0.40, 0.40, 0.41); // the concrete deck a tower over the track stands on, from below
  if (style == 7u) {
    // a column of that deck: concrete
    if (tex) { float ct = MAT_TILE[MAT_CONCRETE]; float3 nn; float3 c = wall_tex(MAT_CONCRETE, float2(u, -y) / ct, gx * (tile / ct), gy * (tile / ct), n0, T, k_tex, nn).rgb; n = nn; return c * 0.85; }
    float pn = noise.SampleLevel(noise_samp, float3(pattern_xy(i.w.xy) * 0.7, y * 0.5), 0.0).r; // (5040 to 7200 m)
    return float3(0.60, 0.59, 0.56) * (0.88 + 0.14 * pn) * (1.0 - 0.06 * step(0.92, frac(y / 1.2)));
  }
  if (part == 1u || part == 4u) {
    // roofs: flat ones of gravel, concrete or bitumen; pitched ones of clay or slate tiles, in courses
    // along the eaves
    if (tex) {
      int rm = part == 4u ? (r3 < 0.5 ? MAT_ROOF_GREY : MAT_ROOF_CLAY) : (style == 2u ? MAT_CONCRETE_DARK : (r2 < 0.55 ? MAT_GRAVEL : (r2 < 0.8 ? MAT_CONCRETE : MAT_CONCRETE_DARK)));
      // (in pattern metres: a flat roof's tiles run along the world's axes and keep their place where
      // org2 wraps; a pitched one's along its eaves, as a wall's windows do)
      float ls = pattern_scale();
      float3 Tr = n0.z < 0.97 ? normalize(float3(-n0.y, n0.x, 0.0)) : float3(1.0, 0.0, 0.0);
      float3 Br = normalize(cross(n0, Tr));
      float3 P = float3(pattern_xy(i.w.xy), i.w.z / ls);
      float rt = MAT_TILE[rm] * ls;
      float2 ruv = float2(dot(P, Tr), -dot(P, Br)) / MAT_TILE[rm];
      float2 rgx = float2(dot(dwx, Tr), -dot(dwx, Br)) / rt, rgy = float2(dot(dwy, Tr), -dot(dwy, Br)) / rt;
      float4 c = mat_col.SampleGrad(mat_samp, float3(ruv, rm), rgx, rgy);
      float4 nr = mat_nrm.SampleGrad(mat_samp, float3(ruv, rm), rgx, rgy);
      float2 tn = (nr.xy * 2.0 - 1.0) * k_tex;
      n = normalize(n0 + Tr * tn.x + Br * tn.y);
      float3 rc = c.rgb * lerp(1.0, nr.a, 0.7);
      if (part == 4u) {
        // the tiles' pattern (light and shade) in the colours of real roofs: terracotta, brown, slate, green-grey
        static const float3 TILEC[4] = { float3(0.58, 0.29, 0.20), float3(0.44, 0.33, 0.27), float3(0.31, 0.32, 0.35), float3(0.37, 0.41, 0.39) };
        float3 want = TILEC[(int)(r3 * 3.999)] * (0.92 + 0.16 * r1);
        rc = want * clamp(rc / max(mat_mean(rm), 0.03), 0.2, 2.5);
        return lerp(want, rc, k_tex);
      }
      return lerp(mat_mean(rm), rc, k_tex);
    }
    if (part == 4u) {
      static const float3 TILEC[4] = { float3(0.55, 0.27, 0.19), float3(0.30, 0.31, 0.34), float3(0.42, 0.32, 0.26), float3(0.36, 0.40, 0.38) };
      float course = smoothstep(0.75, 0.95, frac(y * 3.0)) * saturate(0.2 / fw.y - 0.3);
      return TILEC[(int)(r3 * 3.999)] * (1.0 - 0.18 * course);
    }
    float3 roofc = r2 < 0.40 ? float3(0.36, 0.36, 0.37) : (r2 < 0.75 ? float3(0.55, 0.54, 0.52) : float3(0.78, 0.78, 0.76));
    if (style == 2u) roofc = float3(0.30, 0.31, 0.33);
    float pn = noise.SampleLevel(noise_samp, float3(pattern_xy(i.w.xy) * 0.09, 0.47), 0.0).r; // (648 to 7200 m)
    return roofc * (0.90 + 0.18 * pn);
  }
  if (part == 3u) {
    // plant: ribbed grey metal
    if (tex) { float mt = MAT_TILE[MAT_METAL]; float3 nn; float3 c = wall_tex(MAT_METAL, float2(u, -y) / mt, gx * (tile / mt), gy * (tile / mt), n0, T, k_tex, nn).rgb; n = nn; return c * float3(0.92, 0.94, 0.97); }
    if (n.z > 0.5) return float3(0.70, 0.71, 0.72);
    return lerp(float3(0.58, 0.59, 0.61), float3(0.48, 0.49, 0.51), step(0.5, frac(y * 4.0)) * saturate(0.25 / fw.y - 0.5));
  }
  // the plain wall (its own material where the facade texture has windows)
  float3 nw = n0, pw = n0;
  float3 wallc = plain, pwallc = plain;
  if (tex) {
    float4 c = wall_tex(wm, uv, gx, gy, n0, T, k_tex, nw);
    wallc = lerp(plain, c.rgb * tint, k_tex);
    pwallc = wallc; pw = nw;
    if (pm != wm) {
      float4 pc = wall_tex(pm, puv, pgx, pgy, n0, T, k_tex, pw);
      pwallc = lerp(plain, pc.rgb * (facade == 0 ? float3(1.0, 1.0, 1.0) : tint), k_tex);
    }
  }
  if (y < 0.0) {
    // the foundation, below the ground floor where the land falls away: concrete, a band under the floor
    float3 fc = float3(0.58, 0.57, 0.54);
    if (tex) { float ct = MAT_TILE[MAT_CONCRETE]; float3 nn; fc = lerp(fc, wall_tex(MAT_CONCRETE, float2(u, -y) / ct, gx * (tile / ct), gy * (tile / ct), n0, T, k_tex, nn).rgb * 0.9, k_tex); n = nn; }
    return fc * (1.0 - 0.18 * step(-0.25, y));
  }
  if (part == 6u) {
    // a penthouse of lift and plant rooms: the plain wall, a band of louvres
    n = pw;
    return lerp(pwallc * 0.92, pwallc * 0.70, step(0.6, frac(y / 2.0)) * 0.5);
  }
  // above the roof: the parapet, its coping a lighter band (its inner face and its top are its own
  // faces: buildings.h)
  if (y > roof_h + 0.05 && part == 0u) {
    float cap = step(roof_h + (style == 2u ? 1.2 : 0.75), y);
    n = pw;
    return lerp(pwallc, float3(0.74, 0.73, 0.70), cap * 0.75);
  }
  bool shops = (style == 0u || style == 1u || style == 6u || style == 3u) && roof_h > 9.0 && y < 4.2;
  float3 g = glass_of(float3(0.20, 0.24, 0.28), n0, i.w, vis);
  float day = lerp(0.55, 0.05, night); // (the rooms by day: lit by the windows, darker than the street)
  float3 d = float3(dot(-V, T), -V.z, max(dot(V, n0), 0.05));
  float px = max(fw.x, fw.y);

  // ---- a facade texture's windows (a glass tower; tall brick or stone): its grid of panes, a window
  // in the middle of each cell (Facade018A, 020A: 6 by 6; Facade001: 16 by 10, edge to edge)
  [branch] if (facade >= 0 && part == 0u && !shops) {
    float4 fac = mat_fac.SampleGrad(mat_samp, float3(uv, facade), gx, gy);
    float2 cells = facade == 0 ? float2(16.0, 10.0) : float2(6.0, 6.0);
    float2 tc = uv * cells + (facade == 0 ? 0.0 : 0.5);
    float2 cell = floor(tc), cf = frac(tc) - 0.5; // (cf.y: down the picture)
    float2 csz = tile / cells;
    float sharp = saturate(1.4 - px / min(csz.x, csz.y) * 2.2);
    // (the cells along the wall wrapped with the 7200 m the texture repeats in: round(7200 / tile) repeats)
    uint hs = ihash(uint2(wrap_index(cell.x, round(7200.0 / tile) * cells.x), wrap_index(cell.y, 4096.0)), seed);
    float lit = lerp(tile_p.z, step((hs & 255u) / 255.0, tile_p.z), sharp);
    float3 lamp = lerp(float3(1.0, 0.80, 0.52), float3(0.90, 0.93, 1.0), step(0.6, ((hs >> 8) & 255u) / 255.0));
    float glass = smoothstep(0.2, 0.6, fac.b);
    uint room = room_of(style, false, hs >> 4);
    float3 inside = room_seen(float2(cf.x, -cf.y), d, float3(csz, facade == 0 ? 5.0 : 4.5), room, hand, clamp(log2(px * 128.0 / csz.x), 0.0, 6.0));
    float3 room_far = room_at(float3(0.0, 0.0, 1.0), room, 7.0);
    inside = lerp(room_far, inside, sharp);
    float fres = saturate(0.30 + 0.70 * pow(1.0 - saturate(dot(n0, V)), 3.0) + (facade == 0 ? 0.25 : 0.0));
    float3 pane_tint = lerp(float3(1.0, 1.0, 1.0), wallc / max(mat_mean(wm) * tint, 0.03), facade == 0 ? 0.35 : 0.0); // the curtain wall's panes of different tints
    n = lerp(nw, n0, glass);
    glow += (inside * lamp * lit * night * (1.0 - fres) * 1.1 + g * fres * REFLECT) * pane_tint * glass;
    return lerp(wallc, inside * day * (1.0 - fres) * pane_tint, glass);
  }

  // ---- our own windows on a wall of its material: storeys and bays by the style
  float3 wc = facade >= 0 ? pwallc : wallc; // (shops in a tower's foot: on its plain wall)
  float3 wn = facade >= 0 ? pw : nw;
  float fh = style == 4u ? 2.9 : (style == 5u ? max(roof_h, 3.0) : (style == 2u ? 3.8 : 3.3)); // storey height
  float bay = style == 4u ? 4.4 : (style == 0u ? 3.0 : (style == 2u ? 2.25 : 3.4));             // window bay
  if (shops) { fh = 4.2; bay = 6.0; }
  // (a bay the nearest that divides 7200 m: 4.4 and 3.4 m move by under a millimetre; its index
  // wrapped with the 7200 m, so that which windows are lit stays the same where org2 wraps)
  float bays = round(7200.0 / bay);
  bay = 7200.0 / bays;
  float fy = frac(y / fh), floor_i = floor(y / fh);
  float bay_i = wrap_index(floor(u / bay), bays), fx = frac(u / bay);
  float sharp = saturate(1.4 - max(fw.x / bay, fw.y / min(fh, 4.0)) * 2.2); // windows smaller than a couple of pixels blur into a tone
  uint hs = ihash(uint2(bay_i, wrap_index(floor_i, 4096.0)), seed);
  float lit = lerp(tile_p.z, step((hs & 255u) / 255.0, tile_p.z), sharp);
  if (shops) lit = step(0.2, frac(rnd * 5.9 + bay_i * 0.37));
  float3 lamp = lerp(float3(1.0, 0.76, 0.42), float3(0.90, 0.92, 1.0), step(0.82, ((hs >> 8) & 255u) / 255.0));
  // the opening (x0, y0, x1, y1) within its bay and storey
  float4 win_r;
  if (shops) win_r = float4(0.06, 0.03, 0.94, 0.78);
  else if (style == 3u) win_r = float4(0.0, 0.28, 1.0, 0.78);                         // ribbon windows
  else if (style == 5u) win_r = float4(0.12, (fh - 2.2) / fh, 0.88, (fh - 0.9) / fh); // a high strip under the eaves
  else if (style == 2u) win_r = float4(0.0, 0.0, 1.0, 0.80);                         // glass, a spandrel at each floor
  else if (style == 4u) win_r = float4(0.30, 0.33, 0.62, 0.78);
  else win_r = float4(0.22, 0.30, 0.78, 0.80);
  bool has_win = part != 5u && !(style == 4u && hash1(bay_i + floor_i * 7.0 + rnd * 31.0) < 0.25) && !(style == 5u && fh < 3.5);
  float ww = (win_r.z - win_r.x) * bay, wh = (win_r.w - win_r.y) * fh;
  float area = has_win ? ww * wh / (bay * fh) : 0.0;
  // far off, the windows a tone: the wall and its glass by their shares
  uint room = room_of(style, shops, hs >> 4);
  float3 room_far = tex ? room_at(float3(0.0, 0.0, 1.0), room, 7.0) : float3(0.22, 0.21, 0.19);
  float fres_far = saturate(0.22 + 0.78 * pow(1.0 - saturate(dot(n0, V)), 3.0));
  float3 col_far = lerp(wc, room_far * (shops ? 0.6 : day) * (1.0 - fres_far), area * 0.9);
  float3 glow_far = (room_far * lamp * lit * night * (1.0 - fres_far) + g * fres_far * REFLECT) * area * 0.9;
  float3 col = wc;
  float3 nn = wn;
  float3 glow_near = float3(0.0, 0.0, 0.0);
  [branch] if (has_win && sharp > 0.0) {
    float2 local = float2(fx * bay, fy * fh) - float2(win_r.x * bay, win_r.y * fh); // metres from the opening's lower left
    float depth = shops ? 0.10 : (style == 2u ? 0.04 : (style == 4u ? 0.12 : 0.20));
    float2 pane = local + d.xy / d.z * depth;      // where the view meets the glass, behind the wall's face
    float frame_w = shops ? 0.09 : (style == 2u ? 0.05 : 0.065);
    bool in_open = all(local >= 0.0) && all(local <= float2(ww, wh));
    // a sill and a lintel (brick, stone, render)
    if (!in_open && (style == 0u || style == 1u || style == 6u) && !shops) {
      if (local.x > -0.06 && local.x < ww + 0.06 && local.y > -0.10 && local.y < 0.0) { col = float3(0.80, 0.78, 0.73); nn = n0; }
      else if (style == 0u && local.x > -0.05 && local.x < ww + 0.05 && local.y > wh && local.y < wh + 0.22) col = wc * 0.82;
    }
    if (in_open) {
      float3 c = wc * 0.6; // the reveal
      nn = n0;
      if (all(pane >= 0.0) && all(pane <= float2(ww, wh))) {
        float3 frame_c = style == 0u || style == 4u ? float3(0.88, 0.87, 0.84) : (r3 < 0.5 ? float3(0.80, 0.81, 0.82) : float3(0.20, 0.21, 0.23));
        float2 e = min(pane, float2(ww, wh) - pane);
        bool mull = (ww > 1.6 && !shops && abs(pane.x - (style == 3u || style == 2u ? round(pane.x / 1.5) * 1.5 : ww * 0.5)) < frame_w * 0.5)
                 || (shops && abs(pane.y - 2.7) < frame_w * 0.5);
        c = frame_c;
        if (min(e.x, e.y) > frame_w && !mull) {
          // the glass: the room behind it, a blind in some, the sky in it
          float2 rp = (pane + float2(win_r.x * bay, win_r.y * fh)) / float2(bay, fh) - 0.5;
          float3 rs = shops ? float3(6.0, 4.2, 7.0) : (style == 5u ? float3(bay * 3.0, fh, 12.0) : float3(max(bay, 2.6), fh, 4.2));
          if (style == 5u) rp.x /= 3.0;
          float3 inside = tex ? room_seen(rp, d, rs, room, hand, clamp(log2(px * 128.0 / rs.x), 0.0, 6.0)) : float3(0.22, 0.21, 0.19);
          float cover = ((hs >> 12) & 3u) == 0u && !shops ? 0.25 + 0.7 * ((hs >> 14) & 255u) / 255.0 : 0.0;
          float blind = step(1.0 - cover, pane.y / wh);
          float3 blind_c = (((hs >> 22) & 1u) == 0u ? float3(0.86, 0.84, 0.78) : float3(0.70, 0.62, 0.52)) * (0.9 + 0.1 * step(0.5, frac(pane.y * 14.0)));
          inside = lerp(inside, blind_c, blind);
          float fres = saturate(0.15 + 0.85 * pow(1.0 - saturate(dot(n0, V)), 3.0) + (style == 2u ? 0.2 : 0.0));
          c = inside * (shops ? max(day, 0.5) : day) * (1.0 - fres);
          glow_near = inside * (shops ? float3(1.0, 0.86, 0.66) : lamp) * lit * night * (1.0 - fres) * (blind > 0.5 ? 0.6 : 1.1) + g * fres * REFLECT;
        }
      }
      col = c;
    }
  }
  n = normalize(lerp(wn, nn, sharp));
  glow += lerp(glow_far, glow_near, sharp);
  return lerp(col_far, col, sharp);
}

float4 ps_building(BldV i) : SV_Target {
  // Only what lies in the tile's own square: a building near the edge is in two tiles' data
  // (each has a margin of its neighbour's), and drawn by both it was there twice, the two copies
  // fighting over every pixel. (A wall exactly on the edge belongs to the tile east or south.)
  if (i.tq.x < 0.0 || i.tq.y < 0.0 || i.tq.x >= 16384.0 || i.tq.y >= 16384.0) discard;
  // ... and what of one still lies across a track (a wall or a roof that spans it from side to
  // side) is cut away there
  float3 n = normalize(i.n);
  bool cut = false;
  if (wmk.w > 0.5) {
    // (with the world's mask a building over a track is lifted or left out whole: vs_building)
  } else {
    float2 uvm = image_uv(i.w.xy);
    float from_track = track_distance(uvm), room = (trk.y - 3.0) * 0.70;
    clip(from_track - room);
    if (i.q.z < 0.5 && from_track < room + 2.7) {
      // A wall on the edge of the room a track was given. The walls of what lay beyond the track
      // all end up here, one on another: they are shown as one plain wall that faces the track.
      float4 m = mask_tex.SampleLevel(height_samp, uvm, 0.0);
      float2 across = m.rg * 2.0 - 1.0;
      n = float3(normalize(across) * (m.a > 0.5 ? -1.0 : 1.0), 0.0);
      cut = true;
    }
  }
  if (dot(n, i.w - eye.xyz) > 0.0) {
    // a wall seen from behind, through such a cut: the inside of the building, plain and in shade
    float3 inner = lerp(i.c, float3(0.74, 0.70, 0.64), 0.30) * 0.52;
    { float3 hz_ = with_haze(inner * light_at(float3(0.0, 0.0, 1.0), i.w), i.w, i.p.xy); return float4(hz_, ao_share()); }
  }
  float rnd = i.q.w;
  float night = saturate((0.04 - sun.z) / 0.14);
  float3 col;
  float3 glow = float3(0.0, 0.0, 0.0);
  float3 own = lerp(float3(0.74, 0.70, 0.64), float3(0.86, 0.80, 0.70), rnd);
  float3 body = lerp(i.c, own, 0.30);
  if (look.x > 0.0 && !cut) {
    float3 nl = n; // (turned by the textures)
    float vis = sun_share(i.w, n); // (once for the pixel: the windows' glint and the wall's light)
    float3 c2 = facade_of(i, nl, night, glow, vis);
    { float3 lit_ = c2 * light_at(nl, i.w, vis); float3 hz_ = with_haze(lit_ + glow, i.w, i.p.xy); return float4(hz_, ao_share_glow(lit_, glow)); }
  }
  if (look.x > 0.0) {
    // the map gives every building one colour; a city has brick, stone, render and concrete
    static const float3 FACADE[8] = { float3(0.56, 0.34, 0.27), float3(0.48, 0.27, 0.22), float3(0.78, 0.72, 0.60), float3(0.86, 0.85, 0.80),
      float3(0.63, 0.63, 0.61), float3(0.50, 0.51, 0.53), float3(0.80, 0.71, 0.50), float3(0.70, 0.52, 0.40) };
    static const float3 ROOF[6] = { float3(0.42, 0.42, 0.42), float3(0.38, 0.38, 0.40), float3(0.55, 0.54, 0.52), float3(0.56, 0.31, 0.24),
      float3(0.62, 0.62, 0.60), float3(0.45, 0.37, 0.31) };
    float3 facade = FACADE[(int)(frac(rnd * 13.7) * 7.999)] * (0.92 + 0.16 * frac(rnd * 5.3));
    float3 roofc = ROOF[(int)(frac(rnd * 7.9) * 5.999)] * (0.92 + 0.16 * frac(rnd * 3.1));
    body = lerp(body, i.q.z > 0.5 ? roofc : facade, look.x);
  }
  if (i.q.z > 0.5) {
    col = body * (0.98 + 0.10 * frac(rnd * 3.7));
  } else {
    float3 wall = body * 0.90;
    wall = lerp(wall, float3(0.60, 0.65, 0.72), 0.7 * step(0.84, frac(rnd * 7.31))); // now and then a glass tower
    // windows: one every 3.6 m along the wall and every 3.2 m up, fading to an even tone
    // where they are too small to see one by one
    float2 cell = float2(i.q.x / 3.6, i.q.y / 3.2);
    float2 f = frac(cell);
    float sharp = saturate(1.4 - max(fwidth(cell.x), fwidth(cell.y)) * 1.6);
    float win = step(0.2, f.x) * step(f.x, 0.8) * step(0.28, f.y) * step(f.y, 0.82);
    win = cut ? 0.0 : lerp(0.32, win, sharp) * step(0.0, i.q.y);
    float3 glass = lerp(float3(0.26, 0.31, 0.38), atmosphere(reflect(normalize(i.w - eye.xyz), n)) * 0.7, 0.5);
    col = lerp(wall, glass, win * 0.70);
    uint hs = ihash(uint2(floor(cell) + 4096.0), (uint)(rnd * 255.0 + 0.5));
    float lit = lerp(tile_p.z, step((hs & 255u) / 255.0, tile_p.z), sharp);
    float3 lamp = lerp(float3(1.0, 0.78, 0.45), float3(0.85, 0.90, 1.0), step(0.8, ((hs >> 8) & 255u) / 255.0));
    glow = lamp * (win * lit * night * lerp(1.5, 1.2, sharp));
    // less of the sky reaches the foot of a wall, in among the other buildings
    col *= 0.86 + 0.14 * saturate(i.q.y / 9.0);
  }
  { float3 lit_ = col * light_at(n, i.w); float3 hz_ = with_haze(lit_ + glow, i.w, i.p.xy); return float4(hz_, ao_share_glow(lit_, glow)); }
}

struct LampI { float2 c : POSITION; int2 p : TEXCOORD0; uint2 k : TEXCOORD1; };
struct LampV { float4 p : SV_Position; float2 c : TEXCOORD0; float3 col : COLOR0; };

float3 lamp_colour(uint2 k) {
  float r = k.y / 255.0;
  float3 c = k.x == 0u ? float3(1.0, 0.62, 0.26) : float3(1.0, 0.74, 0.42); // sodium on side streets, warmer white on main roads
  return lerp(c, float3(0.86, 0.92, 1.0), step(0.88, r));                  // a few are white LED
}
// how much of a lamp's light survives the air between it and the eye
float lamp_reach(float3 w, float2 xy) {
  return exp(-pow(length(w - eye.xyz) / params.w, 1.6)) * in_range(xy) * tile_p.w;
}

// the pool of light on the ground under a lamp
LampV vs_lamp_pool(LampI i) {
  LampV o;
  float2 cp = tile_o.xy + float2(i.p.x, -i.p.y) * tile_o.z;
  float radius = (i.k.x >= 2u ? 26.0 : (i.k.x == 1u ? 20.0 : 15.0)) * tile_p.x;
  float2 xy = cp + i.c * radius;
  float3 wp = float3(xy, ground_xy(xy) + 0.7 * tile_p.x);
  o.p = mul(vp, float4(wp, 1.0));
  o.c = i.c;
  o.col = lamp_colour(i.k) * ((i.k.x == 0u ? 0.42 : 0.30) * lamp_reach(wp, cp));
  return o;
}
// the lamp itself: a point of light that never gets smaller than about a pixel
LampV vs_lamp_bulb(LampI i) {
  LampV o;
  float2 cp = tile_o.xy + float2(i.p.x, -i.p.y) * tile_o.z;
  float3 centre = float3(cp, ground_xy(cp) + (i.k.x >= 2u ? 12.0 : 8.5) * tile_p.x);
  float real = 0.55 * tile_p.x;
  float size = max(real, length(centre - eye.xyz) * cl2.w * 1.1);
  float3 wp = centre + (cam_right.xyz * i.c.x + cam_up.xyz * i.c.y) * size;
  o.p = mul(vp, float4(wp, 1.0));
  o.c = i.c;
  float shrink = real / size;
  o.col = lamp_colour(i.k) * (1.1 * max(shrink * shrink, 0.14) * lamp_reach(centre, cp));
  return o;
}
float4 ps_lamp(LampV i) : SV_Target {
  float a = saturate(1.0 - dot(i.c, i.c));
  return float4(i.col * a * a, 0.0);
}

// ---- the railway ---------------------------------------------------------------------
// For everything drawn from the track meshes the per-mesh constants are:
//   tile_o: xy mesh origin relative to the camera, z Mercator metres per unit (half the width
//           a track is drawn with), w logical pixels per Mercator metre inverted (for the mask)
//   tile_p: x Mercator metres per real metre, y length of a tunnel dash, z how solid a tunnel
//           is drawn, w how dark it is (0 day .. 1 night)
//   tile_q: x Mercator metres per vertical unit, y 1 if rails are painted on the bed rather
//           than modelled, z distance between sleepers, w least half width of a far track in pixels
//
// Strips drawn into the mask: for every tunnel and viaduct edge, which way "across" is, how
// far each pixel is from the centre line, and which of the two it is.
struct MskI { float2 p : POSITION; float2 perp : TEXCOORD0; float2 sk : TEXCOORD1; float w : TEXCOORD2; };
struct MskV { float4 p : SV_Position; float4 d : TEXCOORD0; };
MskV vs_mask(MskI i) {
  MskV o;
  float2 xy = tile_o.xy + i.p + i.perp * (i.sk.x * trk.x * tile_o.w);
  o.p = float4(xy.x / foot.x, xy.y / foot.y, 0.5, 1.0);
  o.d = float4(i.perp * 0.5 + 0.5, i.sk.y, i.sk.x * 0.5 + 0.5);
  return o;
}
// Tracks side by side have strips that overlap. Each pixel keeps the strip whose centre line
// is nearest (the depth test does it: depth is the distance from the centre line), or a track
// would be measured from its neighbour and its own painted line left showing.
struct MskO { float4 c : SV_Target; float depth : SV_Depth; };
MskO ps_mask(MskV i) {
  MskO o;
  o.c = i.d;
  // A car's footprint (its own code) is drawn like the strips, and a little nearer: it takes
  // the place of the strip of the track it stands on, and of no other. (Drawn over everything,
  // as it was, it also covered the strip of the track beside it, and that track's flat picture
  // came back wherever a train stood next to it.)
  float car = step(0.275, i.d.z) * step(i.d.z, 0.325);
  o.depth = abs(i.d.w * 2.0 - 1.0) * (0.98 - 0.12 * car);
  return o;
}

// The same strips into the world's track mask (wmask_at), as wide as what stands there.
struct MskWV { float4 p : SV_Position; float4 d : TEXCOORD0; };
MskWV vs_mask_world(MskI i) {
  MskWV o;
  float half_w = min(i.w * tile_o.z, 63.5);
  float2 xy = tile_o.xy + i.p + i.perp * (i.sk.x * half_w);
  o.p = float4((xy - wmk.xy) * wmk.z, 0.5, 1.0);
  float kind = i.sk.y > 0.75 ? 1.0 : (i.sk.y > 0.4 ? 2.0 : (i.sk.y > 0.22 ? 3.0 : 4.0));
  o.d = float4(i.perp, kind * 64.0 + half_w, i.sk.x * half_w);
  return o;
}
MskO ps_mask_world(MskWV i) {
  MskO o;
  o.c = i.d;
  o.depth = saturate(abs(i.d.w) / 64.0);
  return o;
}

// The model: beds, rails, decks, piers, platforms, canopies, signals, covered ramps and the
// ribbons that stand for tunnels. A vertex is a point on a track's centre line plus an offset
// sideways in units and upwards in vertical units, so one mesh serves a range of zooms: far
// out a track is as wide as the line the game paints for it, close in it is true to scale.
struct TrkI { float2 p : POSITION; float2 q : TEXCOORD0; float2 ov : TEXCOORD1; float3 n : NORMAL; float3 kuv : TEXCOORD2; };
struct TrkV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; float4 c : COLOR0; float3 kuv : TEXCOORD1; nointerpolation float plan : TEXCOORD2; };
// Whether the map has a road (or other paved ground) at a spot: the game paints those in plain
// light greys and white, which no land, water or building of its map is.
bool road_at(float2 xy) {
  float4 c = map_colour(xy, 0.0);
  if (c.a < 0.5) return false;
  float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
  return mx - mn < 0.025 && mx > 0.86;
}
TrkV vs_track(TrkI i) {
  TrkV o;
  o.plan = 0.0;
  float2 cp = tile_o.xy + i.p;
  float gz = ground_nat(cp);
  // planned track (phase three: its kinds marked by 1000, in conflict 2000), the mark taken off
  float plan_lv = floor((i.kuv.x + 0.5) / 1000.0);
  i.kuv.x -= 1000.0 * plan_lv;
  float pinned = step(99.5, i.kuv.x); // stands in the ground under its centre line, whatever the track does
  if (abs(i.kuv.x - 100.0 * pinned - 19.0) < 0.5) {
    // A pier is not set down on a road: the deck spans the road from the piers to either side.
    // (Every corner of a pier shares its centre, so all of them agree.)
    float r = 0.45 * tile_o.z;
    if (road_at(cp) || road_at(cp + float2(r, 0.0)) || road_at(cp - float2(r, 0.0)) || road_at(cp + float2(0.0, r)) || road_at(cp - float2(0.0, r))) {
      o.p = float4(0.0, 0.0, -1.0, 1.0);
      o.w = float3(cp, gz); o.n = i.n; o.c = float4(0.0, 0.0, 0.0, 0.0); o.kuv = i.kuv;
      return o;
    }
  }
  // (what stands in the ground reaches down to the land as it is seen, where that is lower)
  float z = lerp(gz + i.ov.x * tile_p.x + i.ov.y * tile_q.x, (pinned > 0.5 ? min(gz, ground_vis(cp)) : gz) - 0.45 * tile_o.z, pinned);
  // true to scale, but far off never narrower than about a pixel: widened about its centre line
  float wide = max(1.0, length(float3(cp, gz) - eye.xyz) * cl2.w * 0.8 / tile_o.z);
  float3 wp = float3(cp + i.q * (tile_o.z * wide), z);
  o.p = mul(vp, float4(wp, 1.0));
  o.w = wp;
  o.n = i.n;
  o.c = line_at(cp); // the colour of the line the game paints along this track, if any
  o.kuv = float3(i.kuv.x - 100.0 * pinned, i.kuv.yz);
  o.plan = plan_lv;
  if (abs(o.kuv.x - 23.0) < 0.5) {
    // a wall under a ramp: how high the ramp's underside is above the ground here, real metres
    o.c = float4((i.ov.x * tile_p.x - 0.06 * tile_q.x) / max(gnd.y, 1e-6), 0.0, 0.0, 0.0);
  }
  return o;
}
// A platform lamp's light seen from above (plamp_tex): a disc about each lamp (one per instance: the
// lamp's place as the railway model has it, placed as vs_track places it), its height kept a little
// beyond where its light ends (the map is sampled between texels)
struct PlampI { float2 c : CORNER; float2 p : POSITION; float2 q : TEXCOORD0; float2 ov : TEXCOORD1; float3 n : NORMAL; float3 kuv : TEXCOORD2; };
struct PlampV { float4 p : SV_Position; float2 c : TEXCOORD0; float h : TEXCOORD1; };
PlampV vs_plamp_map(PlampI i) {
  TrkI t;
  t.p = i.p; t.q = i.q; t.ov = i.ov; t.n = i.n; t.kuv = i.kuv;
  TrkV v = vs_track(t);
  PlampV o;
  float2 xy = v.w.xy + i.c * (plm2.z * 1.15);
  o.p = float4((xy - plm.xy) * plm.z, 0.5, 1.0);
  o.c = i.c * 1.15;
  o.h = (v.w.z - plm2.y) / plm2.x;
  return o;
}
float4 ps_plamp_map(PlampV i) : SV_Target {
  float a = saturate(1.0 - dot(i.c, i.c));
  return float4(a * a, i.h, 0.0, 0.0);
}
float4 ps_track(TrkV i) : SV_Target {
  clip(rng.x - length(i.w.xy - eye.xy));
  int k = (int)(i.kuv.x + 0.5);
  float3 n = normalize(i.n);
  float night = tile_p.w;
  float3 concrete = float3(0.71, 0.70, 0.67);
  float3 col = concrete;
  float3 glow = float3(0.0, 0.0, 0.0);
  float lined = step(0.5, i.c.a);
  if (k == 0 || k == 4) {
    // the top of a bed or of a deck: gravel or slab, sleepers, and the rails where they are not modelled
    float3 bed = k == 0 ? float3(0.46, 0.43, 0.40) : float3(0.66, 0.65, 0.62);
    float3 tie = k == 0 ? float3(0.31, 0.25, 0.20) : float3(0.50, 0.49, 0.47);
    if (k == 0) bed *= 0.88 + 0.24 * noise.SampleLevel(noise_samp, float3((i.w.xy + org.xy) * 0.125, 0.37), 0.0).b;
    float su = i.kuv.y / tile_q.z;
    float fine = saturate(1.5 - fwidth(su) * 2.4); // sleepers too small to tell apart blur into one tone
    float across = step(abs(i.kuv.z), 0.50);
    float on_tie = (1.0 - smoothstep(0.17, 0.23, abs(frac(su) - 0.5))) * across;
    col = lerp(bed, tie, lerp(0.42 * across, on_tie, fine));
    if (tile_q.y > 0.5) {
      float w = max(fwidth(i.kuv.z), 1e-4);
      float r = 1.0 - smoothstep(0.035, 0.035 + w, abs(abs(i.kuv.z) - 0.29));
      col = lerp(col, float3(0.27, 0.27, 0.29), r * saturate(0.10 / w));
    }
    // the line's colour as a band between the rails, wider than the rails once they are too small to see
    float wide = saturate(0.5 - fine);
    float band = 1.0 - smoothstep(0.17 + 0.40 * wide, 0.22 + 0.40 * wide, abs(i.kuv.z));
    // and once the whole track is only a few pixels across, all of its top: far off the network
    // reads as the game's coloured lines (the track itself is true to scale, see vs_track)
    float thin = saturate((fwidth(i.kuv.z) - 0.12) / 0.30);
    band = max(band, thin);
    col = lerp(col, i.c.rgb, band * lined * lerp(0.82, 1.0, thin));
  } else if (k == 1) {
    col = float3(0.42, 0.39, 0.36);
  } else if (k == 2) {
    col = lerp(float3(0.30, 0.29, 0.29), float3(0.60, 0.61, 0.64), i.kuv.z); // worn bright on top
  } else if (k == 5) {
    // a platform: a white edge and a yellow warning strip along the track side
    float v = i.kuv.z;
    float w = max(fwidth(v), 1e-4);
    col = float3(0.76, 0.75, 0.72);
    col = lerp(col, float3(0.92, 0.78, 0.22), smoothstep(0.10 - w, 0.10, v) * (1.0 - smoothstep(0.30, 0.30 + w, v)) * 0.9);
    col = lerp(col, float3(0.93, 0.93, 0.90), 1.0 - smoothstep(0.04, 0.04 + w, v));
  } else if (k >= 24 && k <= 29) {
    // a continuous platform (platform_adapter.h): its bands are geometry, not decals laid on it
    col = k == 24 ? float3(0.76, 0.75, 0.72) : k == 25 ? float3(0.92, 0.91, 0.87) :
          k == 26 ? float3(0.94, 0.77, 0.18) : k == 27 ? float3(0.88, 0.71, 0.26) : concrete;
    if (k == 27) {
      float2 cell = frac(i.kuv.yz * 2.0 / 0.075) - 0.5;
      float dots = 1.0 - smoothstep(0.17, 0.27, length(cell));
      float fade = 1.0 - saturate(max(fwidth(i.kuv.y), fwidth(i.kuv.z)) * 40.0);
      col *= 1.0 - 0.18 * dots * fade;
    }
  } else if (k == 6) {
    col = float3(0.60, 0.59, 0.57);
  } else if (k == 7) {
    col = float3(0.40, 0.46, 0.52);
  } else if (k == 8) {
    col = float3(0.78, 0.78, 0.76);
    glow = float3(1.0, 0.88, 0.66) * (night * 0.85); // the lamps under a canopy
  } else if (k == 9) {
    col = float3(0.24, 0.26, 0.28);
  } else if (k == 10) {
    col = float3(0.07, 0.07, 0.08);
  } else if (k == 11) {
    // the face of a signal: the plain signal shows green over a dark red, the others one amber lamp
    float other = step(0.5, (i.kuv.x - 11.0) * 100.0);
    float2 d0 = float2(i.kuv.y / 0.70, (i.kuv.z - 0.70) / 0.155), d1 = float2(i.kuv.y / 0.70, (i.kuv.z - 0.30) / 0.155);
    float upper = 1.0 - smoothstep(0.7, 1.0, length(d0)), lower = 1.0 - smoothstep(0.7, 1.0, length(d1));
    col = float3(0.05, 0.05, 0.06);
    glow = lerp(float3(0.15, 1.0, 0.45), float3(1.0, 0.70, 0.12), other) * (upper * 1.3) + float3(0.35, 0.03, 0.02) * (lower * (1.0 - other));
  } else if (k == 12) {
    // the mouth of a covered ramp: a concrete frame around the dark of the tunnel
    float inside = step(abs(i.kuv.y), 0.86) * step(i.kuv.z, 1.98);
    col = lerp(concrete * 0.92, float3(0.035, 0.035, 0.045), inside);
  } else if (k == 15) {
    // the side of an embankment: the land's own colour carried up to the track, a little
    // darker and mottled, so the slope reads as ground and not as a slab
    float4 land = map_colour(i.w.xy, 2.0);
    float3 soil = land.a > 0.5 && !painted_line(land.rgb) ? realistic_lut(land.rgb) : float3(0.66, 0.68, 0.60);
    float mottle = noise.SampleLevel(noise_samp, float3((i.w.xy + org.xy) * 0.125, 0.61), 0.0).b;
    col = lerp(soil * 0.80, float3(0.42, 0.47, 0.33), 0.30) * (0.86 + 0.28 * mottle);
  } else if (k == 16) {
    // The worker lays out text and full-colour icons in the same cell.
    float slot = floor(i.kuv.y);
    float2 f = float2(frac(i.kuv.y), i.kuv.z);
    col = float3(0.07, 0.19, 0.42);
    if (slot > 0.5) {
      float s = slot - 1.0;
      float col_i = s - 4.0 * floor(s / 4.0);
      uint w, h;
      name_tex.GetDimensions(w, h);
      float2 uv = (float2(col_i, floor(s / 4.0)) + f) * float2(0.25, 128.0 / max(128u, h));
      float4 sign = name_tex.Sample(samp0, uv);
      col = lerp(col, sign.rgb, sign.a);
    }
    float2 rim = abs(f * 2.0 - 1.0);
    float border = max(step(0.975, rim.x), step(0.90, rim.y));
    col = lerp(col, float3(0.95, 0.95, 0.93), border);
    glow = col * (night * 0.60);
  } else if (k == 23) {
    // a wall under a ramp: open where a road passes under it and there is headroom (the deck or
    // the bed's underside stays: from below it is a bridge)
    if (i.c.r > 2.6 && (road_at(i.w.xy) || road_at(i.w.xy + float2(1.5, 0.0) * tile_p.x) || road_at(i.w.xy - float2(1.5, 0.0) * tile_p.x))) discard;
    col = concrete;
  } else if (k == 19) {
    col = concrete; // a pier
  } else if (k == 21) {
    // the housing of a stair: glass between steel posts, the sky in it
    float3 V = normalize(eye.xyz - i.w);
    float3 sky = atmosphere(reflect(-V, n));
    col = lerp(float3(0.46, 0.55, 0.60), sky * 0.9, 0.55 * saturate(1.0 - n.z));
    // the posts of its glazing, 0.9 units apart (in pattern metres, the nearest that divides 7200)
    float2 pp = pattern_xy(i.w.xy);
    col = lerp(col, float3(0.30, 0.31, 0.33), step(0.90, frac((pp.x + pp.y) / pattern_period(tile_o.z * 0.9 / pattern_scale()))) * 0.6 * saturate(1.0 - n.z));
    glow = float3(1.0, 0.90, 0.70) * (night * 0.35 * saturate(1.0 - n.z));
  } else if (k == 22) {
    col = float3(0.30, 0.32, 0.35); // a railing
  } else if (k == 17) {
    col = float3(0.36, 0.25, 0.15); // a bench: wood
  } else if (k == 18) {
    col = float3(0.86, 0.86, 0.82);
    glow = float3(1.0, 0.90, 0.70) * (night * 1.5); // a platform lamp
  } else if (k == 13 || k == 14) {
    // Planned track: where it would run, hatched like a drawing, in the blue the game gives
    // a blueprint (red where the game says it cannot be built). The gaps of the hatching are
    // left open: the ground, and what the game paints of the plan, show through.
    float su = i.kuv.y / (tile_q.z * 6.0) + i.kuv.z * 0.35;
    float edge = step(0.82, abs(i.kuv.z));
    clip(max(edge, step(frac(su), 0.45)) - 0.5);
    col = k == 13 ? float3(0.20, 0.52, 0.98) : float3(0.98, 0.26, 0.20);
    col = lerp(col, col * 0.72, edge);
    glow = col * 0.18; // a drawing, not a thing: it is not darkened much by shade or night
  }
  float3 lit = col * light_at(n, i.w) + glow;
  if (k <= 4 && n.z > 0.5) {
    // the game's icons for this track (a signal's, a handle's) lie on top of it
    float4 ic = icon_uv(image_uv(i.w.xy));
    lit = lit * (1.0 - ic.a) + ic.rgb * lerp(0.6, 1.0, params.z);
    float4 lb = labels_at(i.w.xy);
    lit = lit * (1.0 - lb.a) + lb.rgb * lerp(0.72, 1.0, params.z);
  }
  { float3 hz_ = with_haze(lit, i.w, i.p.xy); return float4(hz_, ao_share()); }
}
// a tunnel: its two walls as dashes in the line's colour, faint where the ground hides them
// Planned track (phase three): built as it would be and drawn after everything solid, see-through,
// in the blue of a blueprint (red where the game marks it in conflict), its edges brighter.
float4 ps_track_plan(TrkV i) : SV_Target {
  clip(rng.x - length(i.w.xy - eye.xy));
  float4 base = ps_track(i);
  float3 tint = i.plan > 1.5 ? float3(1.0, 0.32, 0.22) : float3(0.30, 0.72, 1.0);
  float3 V = normalize(eye.xyz - i.w);
  float rim = pow(1.0 - saturate(abs(dot(normalize(i.n), V))), 2.0);
  float3 col = lerp(base.rgb, tint * (0.55 + 0.45 * params.z), 0.6) + tint * rim * 0.5;
  return float4(col, 0.42 + 0.35 * rim);
}
float4 ps_track_ghost(TrkV i) : SV_Target {
  clip(rng.x - length(i.w.xy - eye.xy));
  // only near the middle of the view: further out a tube is a thin line across the land
  float near_view = 1.0 - smoothstep(rng.x * 0.35, rng.x * 0.8, length(i.w.xy - eye.xy));
  // One unbroken tube: the two walls of the bore, a faint floor, and the two rails on it. (It
  // used to be dashed; close in, the dashes were as long as a carriage and read as a track
  // with pieces missing.)
  float v = abs(i.kuv.z);
  float walls = smoothstep(0.60, 0.78, v);
  float rails = (1.0 - smoothstep(0.035, 0.085, abs(v - 0.36))) * (1.0 - walls);
  float3 col = (i.c.a > 0.5 ? i.c.rgb : float3(0.40, 0.42, 0.50)) * lerp(0.45, 0.9, params.z);
  col = lerp(col, col * 0.5, rails);
  // a tube only a few pixels across is a dark thread over the land: it is let go faint
  float thin = saturate((fwidth(v) - 0.12) / 0.30);
  return float4(col, tile_p.z * near_view * (1.0 - 0.75 * thin) * max(lerp(0.18, 0.9, walls), rails * 0.8));
}

// Beyond the image the game has drawn: every track as a ribbon lying on ground heights baked
// into the mesh, never thinner than a couple of pixels, so the network runs on to the horizon.
struct FarI { float3 p : POSITION; float2 q : TEXCOORD0; float3 oku : TEXCOORD1; uint id : SV_VertexID; };
struct FarV { float4 p : SV_Position; float3 w : TEXCOORD0; float2 ku : TEXCOORD1; };
FarV vs_track_far(FarI i) {
  FarV o;
  float2 cp = tile_o.xy + i.p.xy;
  float3 centre = float3(cp, (i.p.z + i.oku.x) * tile_p.x + 0.2 * tile_q.x);
  float dist = length(centre - eye.xyz);
  float half_w = max(tile_o.z, dist * cl2.w * tile_q.w);
  float3 wp = float3(cp + i.q * half_w, centre.z);
  if (i.oku.y > 2.5) wp.z -= 0.9 * half_w; // the lower edge of a deck's side
  o.w = wp;
  // a little towards the eye: the far terrain is coarse, and the track must not sink into it
  o.p = mul(vp, float4(lerp(wp, eye.xyz, 0.012), 1.0));
  o.ku = float2(i.oku.y, (i.id & 1u) != 0u ? 1.0 : -1.0); // vertices come in pairs, right then left
  return o;
}
float4 ps_track_far(FarV i) : SV_Target {
  clip(length(i.w.xy - eye.xy) - rng.x); // nearer than that the model takes over
  // the same track as the model, flat: its bed (or deck), and the two rails where they are wide enough to show
  float v = i.ku.y;
  float w = max(fwidth(v), 1e-4);
  if (i.ku.x > 2.5) { float3 hz_ = with_haze(float3(0.50, 0.50, 0.49) * light_at(float3(0.0, 0.0, 1.0), i.w) * 0.8, i.w, i.p.xy); return float4(hz_, ao_share()); } // a deck's side
  float3 col = i.ku.x > 1.0 ? float3(0.66, 0.65, 0.62) : lerp(float3(0.46, 0.43, 0.40), float3(0.42, 0.39, 0.36), smoothstep(0.62, 0.70, abs(v)));
  float rail = 1.0 - smoothstep(0.035, 0.035 + w, abs(abs(v) - 0.29));
  col = lerp(col, float3(0.27, 0.27, 0.29), rail * saturate(0.10 / w));
  { float3 hz_ = with_haze(col * light_at(float3(0.0, 0.0, 1.0), i.w), i.w, i.p.xy); return float4(hz_, ao_share()); }
}

// ---- trains -------------------------------------------------------------------------
// A car where the game drew its sprite, standing on the rails of its track: a body on two
// bogies with a rounded roof, the first and last car of a train with a sloping nose. The body
// is in the car's first livery colour with its second as a band along the windows and on the
// nose; the roof wears the game's own sprite of the car, seen from above as it is.
// After dark the windows are lit and each end of a train carries lamps that light the track.
struct CarI { float3 p : POSITION; float3 al : TEXCOORD0; float3 n : NORMAL; float3 uvk : TEXCOORD1; float4 c1 : COLOR0; float4 c2 : COLOR1; };
struct CarV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; float4 c : COLOR0; float3 uvk : TEXCOORD1; float3 c2 : COLOR1; float aux : TEXCOORD2; float metal : TEXCOORD3; };
float4 sprite_at(float2 xy) {
  float2 uv = image_uv(xy);
  if (rng.y > 0.5) {
    float4 r = rail_tex.SampleLevel(samp0, uv, 0.0);
    return r.a > 0.35 ? float4(r.rgb / r.a, 1.0) : float4(0.0, 0.0, 0.0, 0.0);
  }
  return float4(tex0.SampleLevel(samp0, uv, 0.0).rgb, 1.0);
}
CarV vs_car(CarI i) {
  CarV o;
  o.metal = 0.0;
  // true to scale, but far off a car stays a couple of pixels wide: grown about its own middle
  float gz = ground_nat(i.al.xy);
  float grow = max(1.0, length(float3(i.al.xy, gz) - eye.xyz) * cl2.w * 1.2 / (0.6 * tile_o.z));
  float3 wp = float3(i.al.xy + (i.p.xy - i.al.xy) * grow, gz + (i.al.z + i.p.z * grow) * tile_p.x);
  o.p = mul(vp, float4(wp, 1.0));
  o.w = wp;
  o.n = i.n;
  o.uvk = i.uvk;
  o.aux = i.c2.r * 255.0 + i.c2.g * 65280.0; // a sign's picture number travels in the second colour
  if (i.uvk.z > 9.5) {
    // something beside the track: its colour is its own
    o.c = i.c1;
    o.c2 = i.c2.rgb;
    return o;
  }
  // the game tints the sprite with the car's two colours; two whites mean it is not tinted,
  // and the car is then the colour of its sprite, with a darker band
  float4 sp = sprite_at(i.al.xy);
  float plain = step(0.93, min(min(i.c1.r, i.c1.g), i.c1.b)) * step(0.93, min(min(i.c2.r, i.c2.g), i.c2.b));
  float3 own = sp.a > 0.5 ? sp.rgb : float3(0.70, 0.72, 0.76);
  o.c = float4(lerp(i.c1.rgb, own, plain), i.c1.a); // a side's alpha: how far its doors are open
  o.aux = i.c2.a * 255.0;                             // and the second colour's: how long the car is, metres
  o.c2 = lerp(i.c2.rgb, own * 0.60 + 0.04, plain);
  return o;
}
// A vehicle with a model of its own (vehicle_models.h), one instance per car: the model's
// vertices in metres (x its front, y up, z right), its door leaves slid open by how far that
// side's doors are (eased, as the pack's own rig does), laid along the car where the game drew
// it and stood on its track like the generic car (vs_car: on the ground there, tilted with the
// grade, grown about its middle far off). io: its middle, how high its rails are, their rise per
// Mercator metre towards its front; iax: its front and its right; isc: Mercator metres per metre
// along and across, real metres per metre up; idr: how far its left and right doors are open.
struct ModI { float3 p : POSITION; float3 n : NORMAL; float4 c : COLOR0; float4 e : COLOR1; float4 door : TEXCOORD0; float metal : TEXCOORD1;
              float4 io : TEXCOORD2; float4 iax : TEXCOORD3; float4 isc : TEXCOORD4; float4 idr : TEXCOORD5; };
CarV vs_model(ModI i) {
  CarV o;
  float3 p = i.p;
  if (i.door.w > 0.5) {
    float ph = saturate(i.door.w < 1.5 ? i.idr.x : i.idr.y);
    p += i.door.xyz * (ph * ph * (3.0 - 2.0 * ph));
  }
  float2 front = i.iax.xy, right = i.iax.zw;
  float a = p.x * i.isc.x;
  float2 xy = i.io.xy + front * a + right * (p.z * i.isc.y);
  float gz = ground_nat(i.io.xy);
  float grow = max(1.0, length(float3(i.io.xy, gz) - eye.xyz) * cl2.w * 1.2 / (0.6 * tile_o.z));
  float3 wp = float3(i.io.xy + (xy - i.io.xy) * grow, gz + (i.io.z + i.io.w * a + p.y * i.isc.z * grow) * tile_p.x);
  o.p = mul(vp, float4(wp, 1.0));
  o.w = wp;
  o.n = normalize(float3(front * i.n.x + right * i.n.z, i.n.y));
  o.uvk = float3(0.0, 0.0, 20.0);
  o.c = i.c;
  o.c2 = i.e.rgb;
  o.aux = i.e.a; // its roughness
  o.metal = i.metal;
  return o;
}
// The same for a level that has textures (model_textures.h), all of it. Beside each vertex, in a
// buffer of its own: where on the texture it is, and the colour the texture is multiplied with.
// They travel where a plain model's vertices carry nothing (uvk.xy) and in the place of the
// material's colour (c): what draws them (ps_car_tex, ps_model_glass_tex) has its colour from the
// texture. A vertex of a material without a texture has its material's colour there, and is drawn
// by the shaders of the plain models: one vertex shader for the whole level, so that its surfaces
// meet to the last bit.
struct ModTexI { ModI m; float2 uv : TEXCOORD6; float4 tint : COLOR2; };
CarV vs_model_tex(ModTexI i) {
  CarV o = vs_model(i.m);
  o.uvk.xy = i.uv;
  o.c = i.tint;
  return o;
}
// A texture's colour and the colour it is multiplied with, both as the screen shows them: multiplied
// as light, as glTF has its base colour factor. Where one of the two is white the other comes out
// as it is, to the last bit: a white material's texture is drawn in the texture's own colours, as
// a material of that plain colour is.
float3 paint_light(float3 c) { return c <= 0.04045 ? c / 12.92 : pow(abs((c + 0.055) / 1.055), 2.4); }
float3 paint_mix(float3 tint, float3 own) {
  float3 l = paint_light(tint) * paint_light(own);
  float3 m = l <= 0.0031308 ? l * 12.92 : 1.055 * pow(abs(l), 1.0 / 2.4) - 0.055;
  m = own >= 0.9995 ? tint : m;
  return tint >= 0.9995 ? own : m;
}
// The traffic's and the boats' own models (ambient_models.h): real metres, x forward, y left, z up,
// the vertices the trains' models have; their door x says what a material is (1 paint: the vehicle's
// own colour; 2 headlight, 3 tail light: lit after dark, a tail light brighter while braking; 4 a
// boat's navigation light). Placed as vs_vehicle and vs_boat place the generic bodies, at their true
// size; drawn by ps_car as kind 21 (its colour, its own light as it is, its roughness and metal).
static const float3 AMB_CAR_PAINT[10] = { float3(0.92, 0.92, 0.90), float3(0.08, 0.08, 0.09), float3(0.62, 0.64, 0.66), float3(0.36, 0.37, 0.39),
  float3(0.66, 0.08, 0.07), float3(0.10, 0.22, 0.52), float3(0.14, 0.30, 0.20), float3(0.80, 0.74, 0.62), float3(0.86, 0.86, 0.84), float3(0.30, 0.42, 0.58) };
static const float3 AMB_HULL[6] = { float3(0.92, 0.92, 0.90), float3(0.10, 0.16, 0.32), float3(0.62, 0.10, 0.08), float3(0.12, 0.28, 0.20), float3(0.08, 0.08, 0.09), float3(0.55, 0.70, 0.82) };
CarV amb_out(float3 w, float3 n, float4 c, float4 e, float cls, float metal, float3 paint, float brake) {
  CarV o;
  o.w = w;
  o.p = mul(vp, float4(w, 1.0));
  o.n = n;
  float night = saturate((0.04 - sun.z) / 0.14);
  int k = (int)(cls + 0.5);
  o.c = float4(k == 1 ? paint : c.rgb, 1.0);
  float lit = k == 2 ? 0.12 + 1.6 * night : (k == 3 ? 0.08 + 0.9 * night + 1.8 * brake : (k == 4 ? 1.4 * night : 0.0));
  o.c2 = e.rgb * lit;
  o.uvk = float3(0.0, 0.0, 21.0);
  o.aux = e.a; // its roughness
  o.metal = metal;
  return o;
}
// a car, bus or lorry of the traffic: its instance as vs_vehicle's (a: place, heading; b: a bridge's
// ends; c: along it, kind, colour, braking; d: lift, centre line), in ModI's instance slots
CarV vs_amb_car(ModI i) {
  float4 a = i.io, b = i.iax, c = i.isc, d = i.idr;
  int kind = (int)(c.y + 0.5);
  float2 h = a.zw;
  float2 left = float2(-h.y, h.x);
  float2 xy = a.xy + (h * i.p.x + left * i.p.y) * tile_p.x;
  float raised = any(b != 0.0) ? 1.0 : saturate(abs(d.x) / 0.6);
  float gz = ground_nat(lerp(a.xy, d.yz, raised));
  if (any(b != 0.0)) gz = max(gz, lerp(ground_nat(b.xy), ground_nat(b.zw), c.x));
  gz += d.x * tile_p.x;
  float r = c.z;
  float3 paint = AMB_CAR_PAINT[(int)(r * 9.999)];
  if (kind == 2) paint = r < 0.5 ? float3(0.80, 0.12, 0.10) : float3(0.95, 0.75, 0.10);
  if (kind == 3) paint = r < 0.6 ? float3(0.90, 0.90, 0.88) : float3(0.30, 0.44, 0.66);
  return amb_out(float3(xy, gz + i.p.z * tile_p.x), normalize(float3(h * i.n.x + left * i.n.y, i.n.z)), i.c, i.e, i.door.x, i.metal, paint, c.w);
}
// a boat: its instance as vs_boat's (a: place, heading; b: kind, colour, speed, phase); the hull's
// origin is its waterline
struct AmbBoatI { float3 p : POSITION; float3 n : NORMAL; float4 c : COLOR0; float4 e : COLOR1; float4 door : TEXCOORD0; float metal : TEXCOORD1; float4 a : TEXCOORD2; float4 b : TEXCOORD3; };
// A boat on the swell: its roll, pitch and heave at time t (its own number in it), `calm` how much of
// them. Each turns a whole number of times an hour (516, 361 and 430: about 0.9, 0.63 and 0.75 radians a
// second), so that none jumps where the time wraps (misc.x, every 3600 s).
float3 boat_bob(float t, float calm) {
  float h = t / 3600.0;
  return float3(0.03 * sin(6.2831853 * frac(h * 516.0)), 0.012 * sin(6.2831853 * frac(h * 361.0) + 1.3), 0.10 * sin(6.2831853 * frac(h * 430.0) + 0.4)) * calm;
}
CarV vs_amb_boat(AmbBoatI i) {
  float2 h = normalize(i.a.zw);
  float2 left = float2(-h.y, h.x);
  float t = misc.x + i.b.w * 37.0;
  float calm = i.b.x > 1.5 ? 0.25 : 1.0;
  float3 bob = boat_bob(t, calm);
  float roll = bob.x, pitch = bob.y, heave = bob.z;
  float3 lp = i.p;
  float z = lp.z + lp.y * roll + lp.x * pitch + heave;
  float2 xy = i.a.xy + (h * lp.x + left * lp.y) * tile_p.x;
  float3 n = float3(h * i.n.x + left * i.n.y, i.n.z + i.n.y * roll + i.n.x * pitch);
  int kind = (int)(i.b.x + 0.5);
  float r = i.b.y;
  float3 paint = AMB_HULL[(int)(r * 5.999)];
  if (kind == 2) paint = r < 0.5 ? float3(0.90, 0.90, 0.88) : float3(0.12, 0.20, 0.40);
  if (kind == 3) paint = r < 0.5 ? float3(0.16, 0.18, 0.20) : float3(0.36, 0.12, 0.10);
  return amb_out(float3(xy, ground_xy(i.a.xy) + z * tile_p.x), normalize(n), i.c, i.e, i.door.x, i.metal, paint, 0.0);
}
// 1 inside the span a..b of x, with edges as soft as a pixel is wide
float span(float x, float a, float b) {
  float w = max(fwidth(x), 1e-5);
  return smoothstep(a - w, a + w, x) * (1.0 - smoothstep(b - w, b + w, x));
}
// `painted`: a material of a vehicle's own model that has a texture (vs_model_tex); said by the two
// shaders below, so that the one without textures has nothing of them in it.
float4 car_px(CarV i, bool painted) {
  float3 own = float3(1.0, 1.0, 1.0);
  if (painted) own = model_tex.Sample(model_samp, i.uvk.xy).rgb; // (an opaque material's texture is opaque even where it is see-through: glTF's OPAQUE)
  if (i.uvk.z < 20.5 || i.uvk.z > 21.5) clip(rng.x - length(i.w.xy - eye.xy)); // (the traffic's and boats' models go as far as the buildings)
  float night = saturate((0.04 - sun.z) / 0.14);
  float3 n = normalize(i.n);
  float3 V = normalize(eye.xyz - i.w);
  float3 mirror = atmosphere(reflect(-V, n));
  float3 livery = i.c.rgb;
  float3 second = i.c2;
  float3 body = lerp(livery, float3(0.80, 0.80, 0.82), 0.06);
  float3 glass = lerp(float3(0.085, 0.11, 0.15), mirror * 0.75, 0.42);
  float3 col = body;
  float3 glow = float3(0.0, 0.0, 0.0);
  float gloss = 0.10; // how much of the sky a surface mirrors when seen at a glancing angle
  float metal = 0.0, rough = 1.0;
  int k = (int)(i.uvk.z + 0.5);
  if (k == 0) {
    // the roof: grey, ribbed; its shoulders carry the body colour down to the cant rail
    float ribs = 0.5 + 0.5 * cos(i.uvk.x * 6.9813);
    float fine = saturate(1.3 - fwidth(i.uvk.x) * 4.0);
    col = lerp(float3(0.58, 0.59, 0.62), body * 0.94, smoothstep(0.80, 0.95, abs(i.uvk.y)));
    col *= 1.0 - 0.06 * ribs * fine;
    // and on top the game's own picture of the car, as it shows it from above: the roof is then
    // this train's roof, with whatever its artist drew on it
    float4 sp = sprite_at(i.w.xy);
    col = lerp(col, sp.rgb, sp.a * (1.0 - smoothstep(0.86, 0.98, abs(i.uvk.y))) * 0.94);
    gloss = 0.05;
  } else if (k == 1) {
    // A side, from the sole bar (0) to the cant rail (1): the lower body in the first colour,
    // a band in the second along the windows with a pale line under it, a door every ten
    // metres or so with a window of its own, a dark skirt along the bottom.
    float along = i.uvk.x, up = i.uvk.y;
    float fine = saturate(1.4 - fwidth(along) * 1.1); // 1 where a window is wider than a couple of pixels
    // A car has its doors spread evenly along it, in from its ends: one on a short car, two
    // (a quarter of the way in from either end) on most, three on a long one.
    float car_len = max(i.aux, 4.0);
    float doors = car_len < 14.0 ? 1.0 : (car_len < 28.0 ? 2.0 : 3.0);
    float slot = clamp(floor(along / car_len * doors), 0.0, doors - 1.0);
    float door_at = abs(along - (slot + 0.5) * car_len / doors); // metres from the middle of the nearest door
    // an open door: its two leaves slid apart, the doorway between them dark (lit after dark)
    float opened = 0.60 * i.c.a;
    float doorway = (1.0 - smoothstep(opened - 0.02, opened, door_at)) * span(up, 0.05, 0.92) * step(0.01, opened);
    float leaf_at = max(door_at - opened, 0.0);   // where on its leaf a point of a door is
    float door = 1.0 - smoothstep(0.62, 0.66, leaf_at);
    float door_line = (1.0 - smoothstep(0.0, 0.035, abs(leaf_at - 0.64))) * span(up, 0.04, 0.93) + (1.0 - smoothstep(0.0, 0.02, leaf_at)) * door * span(up, 0.04, 0.93);
    door_at = leaf_at;
    float band = span(up, 0.40, 0.88);
    float wa = max(fwidth(along) / 1.9, 1e-5), fx = frac(along / 1.9);
    float pane_x = lerp(smoothstep(0.07 - wa, 0.07 + wa, fx) * (1.0 - smoothstep(0.93 - wa, 0.93 + wa, fx)), 0.80, 1.0 - fine);
    float win = span(up, 0.47, 0.83) * pane_x * step(1.2, door_at);
    float door_win = door * span(up, 0.42, 0.86) * span(door_at, 0.10, 0.52);
    col = lerp(body, second, band);
    col = lerp(col, lerp(second, float3(0.96, 0.96, 0.96), 0.55), span(up, 0.335, 0.375));
    col = lerp(col, col * 0.86, door * (1.0 - band) * 0.5);
    col = lerp(col, col * 0.45, saturate(door_line) * fine * 0.8);
    col = lerp(col, float3(0.10, 0.10, 0.11), 1.0 - smoothstep(0.035, 0.06, up));
    float pane = saturate(win + door_win) * (1.0 - doorway);
    col = lerp(col, glass, pane * 0.93);
    col = lerp(col, float3(0.13, 0.12, 0.11), doorway);
    glow = float3(1.0, 0.90, 0.68) * (pane * night * 1.15 + doorway * (0.18 + 0.9 * night));
    gloss = lerp(0.14, 0.55, pane);
  } else if (k == 2) {
    // an end: the gangway between two cars, or the front of a train below its screen, with the lamps
    float front = step(2.2, i.uvk.z);
    float gangway = (1.0 - front) * span(abs(i.uvk.x), -1.0, 0.40) * span(i.uvk.y, -1.0, 0.86);
    col = lerp(body, float3(0.09, 0.09, 0.10), gangway);
    col = lerp(col, float3(0.20, 0.20, 0.22), (1.0 - front) * (1.0 - gangway) * 0.35);
    // the front: a dark band along the bottom for the coupler, a lamp each side
    float low = front * (1.0 - smoothstep(0.10, 0.14, i.uvk.y)) * span(abs(i.uvk.x), -1.0, 0.45);
    col = lerp(col, float3(0.08, 0.08, 0.09), low);
    col = lerp(col, second, front * span(i.uvk.y, 0.30, 0.42) * 0.9);
    float2 d = float2((abs(i.uvk.x) - 0.60) * 1.0, (i.uvk.y - 0.62) * 1.9);
    float lamp = front * (1.0 - smoothstep(0.10, 0.17, length(d)));
    col = lerp(col, float3(0.92, 0.92, 0.88), lamp);
    glow = float3(1.0, 0.95, 0.80) * (lamp * (0.55 + 2.0 * night));
  } else if (k == 4) {
    col = float3(0.105, 0.105, 0.115); // bogie frames and what hangs under the floor
    gloss = 0.03;
  } else if (k == 5) {
    // the windscreen: glass between two pillars, the body's colour round it and below it
    float pane = span(abs(i.uvk.x), -1.0, 0.80) * span(i.uvk.y, 0.07, 0.74);
    col = lerp(body, glass, pane);
    col = lerp(col, second, (1.0 - pane) * span(i.uvk.y, 0.80, 0.90));
    glow = float3(1.0, 0.90, 0.68) * (pane * night * 0.30);
    gloss = lerp(0.14, 0.60, pane);
  } else if (k == 6) {
    col = body;
    gloss = 0.14;
  } else if (k == 7) {
    // a wheel: a dark disc with a brighter tyre
    float r = length(i.uvk.xy);
    col = lerp(float3(0.16, 0.16, 0.17), float3(0.40, 0.40, 0.42), smoothstep(0.78, 0.86, r));
    col = lerp(col, float3(0.30, 0.30, 0.32), 1.0 - smoothstep(0.16, 0.22, r));
  } else if (k == 8) {
    col = float3(0.50, 0.51, 0.54);
    col *= 0.90 + 0.10 * step(0.5, frac(i.uvk.x * 6.0)); // louvres
    // its top takes the sprite too, or the roof's picture would have a grey patch in it
    if (n.z > 0.7) {
      float4 sp = sprite_at(i.w.xy);
      col = lerp(col, sp.rgb, sp.a * 0.85);
    }
  } else if (k == 10) {
    col = float3(0.40, 0.42, 0.44); // galvanised steel
  } else if (k == 11) {
    col = float3(0.045, 0.045, 0.05);
  } else if (k == 12) {
    // a lamp: lit in its colour if its alpha says so, a dark lens otherwise
    float r = length(i.uvk.xy);
    float lens = 1.0 - smoothstep(0.80, 0.92, r);
    float on = step(0.5, i.c.a);
    col = lerp(float3(0.045, 0.045, 0.05), i.c.rgb * lerp(0.55, 0.9, on), lens);
    glow = i.c.rgb * (lens * on * (1.6 + 1.2 * night) * (1.0 - 0.5 * r * r));
  } else if (k == 13) {
    // a sign: the game's own picture for it
    float4 t = icon_art.Sample(samp0, float3(i.uvk.xy, i.aux));
    clip(t.a - 0.5);
    col = t.rgb;
    glow = t.rgb * (0.10 + 0.25 * night); // signs are made to be read: retroreflective, more or less
  } else if (k == 15) {
    col = float3(0.93, 0.78, 0.16);
  } else if (k == 20 || k == 21) {
    // a vehicle's own model: its material's colour; its own light (lamps, a lit cab) shows a
    // little by day and fully after dark; the smoother it is, the more of the sky it mirrors
    if (dot(n, V) < 0.0) n = -n; // its surfaces are seen from either side
    col = i.c.rgb;
    if (painted) col = paint_mix(i.c.rgb, own); // (the colour is then the one its texture is multiplied with)
    glow = k == 20 ? i.c2 * (0.25 + 1.5 * night) : i.c2; // (kind 21 is lit by its vertex shader: lamps by the time of day, the brakes)
    rough = saturate(i.aux);
    gloss = lerp(0.45, 0.03, rough);
    metal = saturate(i.metal);
  }
  float fres = pow(1.0 - saturate(dot(n, V)), 4.0);
  float vis = sun_share(i.w, n); // (once for the pixel: its light and a metal's highlight)
  float3 lt = light_at(n, i.w, vis);
  float3 lit = col * lt;
  lit = lerp(lit, mirror * lerp(0.35, 1.0, params.z), gloss * fres);
  if (metal > 0.004) {
    // A metal (as much as its material says): it has no colour of its own under the light; it
    // mirrors the sky and the sun in its colour, at every angle and more so at a glancing one.
    // The rougher it is, the duller and more blurred what it mirrors (the light of the sky and
    // the ground about it standing in for the blur), and the wider and fainter the sun's highlight.
    float ndv = max(dot(n, V), 0.05);
    float3 F = col + (1.0 - col) * (pow(1.0 - ndv, 5.0) * (1.0 - 0.7 * rough));
    float3 env = lerp(atmosphere(reflect(-V, n)) * lerp(0.35, 1.0, params.z), lt * 0.62, rough);
    float a = max(rough * rough, 0.03), a2 = a * a;
    float3 H = normalize(V + sun.xyz);
    float ndh = saturate(dot(n, H)), ndl = saturate(dot(n, sun.xyz));
    float dd = ndh * ndh * (a2 - 1.0) + 1.0;
    float spec = a2 / (3.14159 * dd * dd) * ndl / (4.0 * ndv);
    float sh = vis * (1.0 - 0.9 * wth.x) * step(0.0, sun.z);
    float3 shine = env * F + sun_color() * F * (min(spec, 8.0) * sh * 0.5);
    lit = lerp(lit, shine, metal);
  }
  { float3 hz_ = with_haze(lit + glow, i.w, i.p.xy); return float4(hz_, ao_share_glow(lit, glow)); }
}
float4 ps_car(CarV i) : SV_Target { return car_px(i, false); }
float4 ps_car_tex(CarV i) : SV_Target { return car_px(i, true); }
// The glass of a vehicle's own model, drawn over the finished scene: as see-through as its
// material says, more of a mirror at a glancing angle, the lit cab behind it glowing after dark.
// With a texture (`painted`, as car_px's): as see-through as the material and the texture together
// say, and where the texture is clear there is no pane to mirror the sky either.
float4 glass_px(CarV i, bool painted) {
  clip(rng.x - length(i.w.xy - eye.xy));
  float night = saturate((0.04 - sun.z) / 0.14);
  float3 n = normalize(i.n);
  float3 V = normalize(eye.xyz - i.w);
  if (dot(n, V) < 0.0) n = -n;
  float fres = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, V)), 5.0);
  float3 mirror = atmosphere(reflect(-V, n)) * lerp(0.35, 1.0, params.z);
  float3 base = i.c.rgb;
  float through = i.c.a, pane = 1.0;
  if (painted) {
    float4 own = model_tex.Sample(model_samp, i.uvk.xy);
    base = paint_mix(i.c.rgb, own.rgb);
    through = i.c.a * own.a;
    pane = saturate(own.a * 8.0);
  }
  float3 lit = base * light_at(n, i.w);
  float3 c = lerp(lit, mirror, saturate(fres + 0.15)) + i.c2 * (0.2 + 1.2 * night);
  float a = saturate(through + fres * (1.0 - through));
  if (painted) a *= pane;
  return float4(with_haze(c, i.w, i.p.xy), a);
}
float4 ps_model_glass(CarV i) : SV_Target { return glass_px(i, false); }
float4 ps_model_glass_tex(CarV i) : SV_Target { return glass_px(i, true); }
// the light a train throws on the track ahead of it
float4 ps_car_glow(CarV i) : SV_Target {
  clip(rng.x - length(i.w.xy - eye.xy));
  float night = saturate((0.04 - sun.z) / 0.14);
  float along = saturate(0.5 - 0.5 * i.uvk.y); // 1 at the lamps, 0 at the far end
  float a = along * along * saturate(1.0 - i.uvk.x * i.uvk.x);
  float fog = exp(-pow(length(i.w - eye.xyz) / params.w, 1.6));
  return float4(float3(1.0, 0.93, 0.76) * (a * night * 0.8 * fog), 0.0);
}

// ---- the glow of the anime film ------------------------------------------------------------
// The finished picture (tex0, with its mips) shines where it is bright: what is above a
// threshold, spread wide, is laid over the picture with a screen blend (the blend state does
// it: the result is 1 - (1 - picture)(1 - glow)), and with the sun on the screen its light
// streams out of the gaps between buildings and clouds.
float3 bright_of(float2 uv, float lod) {
  float3 c = tex0.SampleLevel(samp0, uv, lod).rgb;
  float l = max(c.r, max(c.g, c.b));
  return c * smoothstep(0.80, 1.0, l);
}
float4 ps_glow(FullV i) : SV_Target {
  float2 uv = i.ndc * float2(0.5, -0.5) + 0.5;
  float2 size; tex0.GetDimensions(size.x, size.y);
  float3 g = float3(0.0, 0.0, 0.0);
  float wsum = 0.0;
  [unroll] for (int l = 2; l <= 6; l++) {
    float2 o = exp2((float)l) / size;
    float w = 1.0 / (1.0 + 0.6 * (6 - l));
    g += w * 0.25 * (bright_of(uv + float2(o.x, o.y) * 0.5, (float)l) + bright_of(uv + float2(-o.x, o.y) * 0.5, (float)l) +
                     bright_of(uv + float2(o.x, -o.y) * 0.5, (float)l) + bright_of(uv - o * 0.5, (float)l));
    wsum += w;
  }
  g = g / wsum * sty.y;
  // the soft haze of the whole picture: a little of it, blurred, over itself
  g += tex0.SampleLevel(samp0, uv, 4.5).rgb * 0.06 * sty.y;
  if (sun_uv.z > 0.5 && sty.z > 0.0) {
    // rays of the sun: what is bright on the way from this pixel to the sun
    float2 to = sun_uv.xy - uv;
    float3 r = float3(0.0, 0.0, 0.0);
    float decay = 1.0;
    [unroll] for (int k = 0; k < 16; k++) {
      float2 q = uv + to * ((k + 0.5) / 16.0);
      float3 s = tex0.SampleLevel(samp0, q, 3.0).rgb;
      r += s * smoothstep(0.80, 0.97, max(s.r, max(s.g, s.b))) * decay;
      decay *= 0.93;
    }
    float aspect = size.x / size.y;
    float near_sun = 1.0 - smoothstep(0.0, 0.9, length(float2(to.x * aspect, to.y)));
    g += r / 16.0 * float3(1.0, 0.92, 0.75) * sty.z * near_sun * saturate(sun_uv.w * 6.0) * params.z;
  }
  return float4(saturate(g), 1.0);
}

// ---- labels standing upright ---------------------------------------------------------------
// The label layer, shrunk eight times with each texel the most any of its pixels is covered:
// read back by the add-on to find where each label is (addon.cpp, find_labels).
float4 ps_label_small(FullV i) : SV_Target {
  int2 base = int2(i.p.xy) * 8;
  float a = 0.0;
  [unroll] for (int y = 0; y < 8; y++)
    [unroll] for (int x = 0; x < 8; x++)
      a = max(a, label_tex.Load(int3(base + int2(x, y), 0)).a);
  return float4(a, a, a, a);
}
// A label as a sign standing over its spot of the map, turned to the eye: its picture is the
// game's own, cut out of the label layer where the label lies (looked up by where it is on the
// map, so it holds still as the view moves). It keeps the size the game gives it on screen,
// a little smaller further off than what the view looks at.
struct LblI { float4 a : TEXCOORD0; float4 b : TEXCOORD1; uint vid : SV_VertexID; };
struct LblV { float4 p : SV_Position; float2 uv : TEXCOORD0; float fade : TEXCOORD1; };
LblV vs_label(LblI i) {
  LblV o;
  float2 corner = float2((i.vid & 1u) != 0u ? 1.0 : -1.0, (i.vid & 2u) != 0u ? 1.0 : -1.0);
  float2 xy = i.a.xy;
  float3 w = float3(xy, ground_xy(xy));
  float4 c = mul(vp, float4(w, 1.0));
  float2 screen = lbl.zw;
  float dist = length(w - eye.xyz);
  float k = 0.85 * clamp(lbl.x / max(dist, 1e-3), 0.6, 1.0); // a little smaller than the game draws them, and smaller still further off
  float2 half_ndc = i.a.zw * k * 2.0 / screen;
  float2 ndc = c.xy / max(c.w, 1e-6);
  ndc += float2(corner.x * half_ndc.x, (corner.y + 1.0) * half_ndc.y + 10.0 * 2.0 / screen.y);
  o.p = c.w > 1e-3 ? float4(ndc, 0.0, 1.0) : float4(0.0, 0.0, -1.0, 1.0);
  float2 centre = float2((xy.x + lab.x) * lab.z, -(xy.y + lab.y) * lab.w) + 0.5;
  o.uv = centre + float2(corner.x, -corner.y) * i.a.zw / screen;
  o.fade = i.b.x * exp(-pow(dist / params.w, 1.6)) * (1.0 - smoothstep(0.85, 1.0, max(abs(centre.x - 0.5), abs(centre.y - 0.5)) * 2.0));
  return o;
}
float4 ps_label(LblV i) : SV_Target {
  float4 t = label_tex.Sample(samp0, i.uv);
  return t * (i.fade * lerp(0.85, 1.0, params.z));
}

// A smooth noise fixed to the world, 0..1, of features some `cell` metres across (`cell` divides
// 8192 m: the pattern has no seam where org wraps).
float world_noise(float2 xy, float cell, uint salt) {
  float2 q = (xy + org.xy) / cell;
  float2 b = floor(q), f = q - b;
  f = f * f * (3.0 - 2.0 * f);
  float n = floor(8192.0 / cell + 0.5);
  float2 i0 = fmod(fmod(b, n) + n, n);
  float2 i1 = fmod(i0 + 1.0, n);
  float h00 = (float)(ihash(uint2(i0), salt) & 1023u), h10 = (float)(ihash(uint2(i1.x, i0.y), salt) & 1023u);
  float h01 = (float)(ihash(uint2(i0.x, i1.y), salt) & 1023u), h11 = (float)(ihash(uint2(i1), salt) & 1023u);
  return lerp(lerp(h00, h10, f.x), lerp(h01, h11, f.x), f.y) / 1023.0;
}
// What the engineered land has nearest a spot (tedit_tex, see ground_edit_w): the kind (0 a
// building, 1 a road, 2 an underpass, 3 the railway's bed; -1 nothing near) and how far, Mercator
// metres (0: on it).
int edit_nearest(float2 xy, out float dist) {
  dist = 1e9;
  if (ted.w <= 0.0) return -1;
  float2 size; tedit_tex.GetDimensions(size.x, size.y);
  float2 t = ((xy - ted.xy) * ted.z * float2(0.5, -0.5) + 0.5) * size;
  int2 i = int2(floor(t));
  if (i.x < 0 || i.y < 0 || i.x >= (int)size.x || i.y >= (int)size.y) return -1;
  float2 e = tedit_tex.Load(int3(i, 0));
  if (e.y > 1e6) return -1;
  int kind = e.y >= 3000.0 ? 3 : (e.y >= 2000.0 ? 2 : (e.y >= 1000.0 ? 1 : 0));
  dist = max(e.y - 1000.0 * kind - 0.5, 0.0) * 2.0 / (ted.z * size.x);
  return kind;
}
// Whether anything stands where a tree's crown would be: a building, the railway (its bed, a
// deck, a platform, and a strip cleared beside it), an underpass's trench; or the trunk on a road.
// Looked for at the trunk and at eight points round it at `r` (Mercator metres).
bool tree_blocked(float2 pos, float r) {
  float4 wm;
  float clear_rail = 4.0 * geo.z; // the strip kept clear beside a track (geo.z: Mercator metres a metre)
  float dist;
  int k = edit_nearest(pos, dist);
  if (k == 0 && dist < r) return true;
  if (k == 1 && dist < 1.5 * geo.z) return true;
  if ((k == 2 || k == 3) && dist < r + clear_rail) return true;
  if (on_railway(pos, wm)) return true;
  [unroll] for (int a = 0; a < 8; a++) {
    float ang = 0.7853982 * a;
    float2 d = float2(cos(ang), sin(ang));
    float2 q = pos + d * r;
    if (on_railway(q, wm) || on_railway(pos + d * (r + clear_rail), wm)) return true;
    int kq = edit_nearest(q, dist);
    if (kq == 0 && dist <= 0.0) return true;
  }
  return false;
}

// ---- trees: the field and the models (see the trees section above) ----
// One ring of trees (view3d.h, tree_rings), worked out once per cell into the tree field: where
// the cell's tree stands, how big it is (0: none), its kind and colour. The tree models then
// only read it (vs_tree). Constants (cb_tile): tile_o xy the ring's first cell, z its size,
// w the row of the field it starts at; tile_p xy the first cell's index (wrapped), z the level,
// w the period of the pattern; tile_q x, y the ring's inner and outer radius, z its columns,
// w 1 for the last ring.
struct FieldO { float4 p : SV_Target0; float4 c : SV_Target1; };
FieldO ps_tree_field(FullV i) {
  FieldO o;
  float2 cell = floor(i.p.xy) - float2(0.0, tile_o.w);
  uint2 ci = uint2(fmod(cell + tile_p.xy, tile_p.w) + 0.5);
  int level = (int)(tile_p.z + 0.5);
  uint2 c = ci;
  [loop] for (int l = level; l > 0; l--) {
    uint hl = ihash(c, (uint)l);
    c = c * 2u + uint2(hl & 1u, (hl >> 1) & 1u);
  }
  float3 r = rand3(ihash(c, 0u));
  float scale = exp2((float)level);
  float2 sub = float2(c) - float2(ci) * scale;
  // (anywhere in its cell: trees in rows read as a plantation)
  float2 pos = tile_o.xy + cell * tile_o.z + (sub + 0.04 + 0.92 * r.xy) * (tile_o.z / scale);
  float dist = length(pos - eye.xy);
  // at the ring's outer edge the trees that stay in the next ring grow to its size, the rest shrink away
  float t = tile_q.w > 0.5 ? 0.0 : smoothstep(0.70 * tile_q.y, tile_q.y, dist);
  uint hp = ihash(ci >> 1, (uint)(level + 1));
  float stays = ((hp & 1u) == (ci.x & 1u) && ((hp >> 1) & 1u) == (ci.y & 1u)) ? 1.0 : 0.0;
  float lv = lerp(1.0 - t, 1.0 + t, stays);
  float fade = tile_q.w > 0.5 ? 1.0 - smoothstep(0.55 * tile_q.y, tile_q.y, dist) : 1.0;
  float in_ring = step(tile_q.x, dist) * step(dist, tile_q.y);
  float2 uv = float2(pos.x / foot.x, -pos.y / foot.y) * 0.5 + 0.5;
  float3 col;
  float veg;
  float inside = 1.0;
  if (gnd.x > 0.5) {
    // the map's colour where the tree stands, and over the cell around it: a tree grows only
    // where both are vegetation (not on a path through a park, not half on a road)
    float4 here = world_map_lod(pos, tile_o.z / scale * 0.12), round = world_map_lod(pos, tile_o.z / scale * 0.9);
    col = here.rgb;
    veg = (here.a < 0.0 || round.a < 0.0) ? 0.0 : vegetation(col) * smoothstep(0.55, 0.75, vegetation(round.rgb));
  } else {
    col = tex0.SampleLevel(samp0, uv, 1.5).rgb;
    veg = veg_area(uv);
    float2 e = min(uv, 1.0 - uv);
    inside = smoothstep(0.0, 0.05, min(e.x, e.y));
  }
  // woods grow in clumps with clearings between (a noise of some 100 m), not evenly
  float dens = tree_density(col);
  dens *= lerp(1.0, 0.45 + 1.1 * world_noise(pos, 128.0, 77u), smoothstep(0.5, 0.8, dens));
  float keep = step(r.z, dens) * step(0.5, veg) * inside * in_ring;
  float size = treeh.z * scale * (0.72 + 0.50 * frac(r.z * 7.13 + r.x)) * keep * lv * fade;
  // nothing in its crown's way: a smaller tree where a full one would not fit, none where
  // neither would (the crown reaches some 0.42 of a tree's height from its trunk)
  if (keep > 0.0 && size > 0.0) {
    float reach = 0.42 * size / max(lv * fade, 1e-3);
    if (tree_blocked(pos, reach)) {
      if (tree_blocked(pos, 0.5 * reach)) { keep = 0.0; size = 0.0; }
      else size *= 0.5;
    }
  }
  float alpine = 0.0; // near the tree line: fewer, smaller trees, nearly all conifers
  float montane = 0.0; // up the mountainside, from about a third of the way to the tree line: more and more conifers
  float gz, wz;
  if (gnd.x > 0.5) gz = ground_edit(pos, chunk_height_vis(pos, wz) ? wz : field_height(pos));
  else gz = ground_xy(pos);
  if (geo.x > 0.0 && keep > 0.0) {
    // the mountains: the land's slope from two spots beside it, on the land as it is
    float d = 6.0 * geo.z, hx, hy;
    float h0 = chunk_height_vis(pos, wz) ? wz : field_height(pos);
    hx = chunk_height_vis(pos + float2(d, 0.0), wz) ? wz : h0;
    hy = chunk_height_vis(pos + float2(0.0, d), wz) ? wz : h0;
    float3 tn = normalize(float3(-(hx - h0) / d, -(hy - h0) / d, 1.0));
    float4 zt = mountain_zones(pos, h0 / max(gnd.y, 1e-6), tn, 0.0);
    keep *= step(frac(r.x * 13.1 + r.y * 7.7), zt.w);
    size *= lerp(0.55, 1.0, saturate(zt.w * 1.5)) * keep;
    alpine = 1.0 - zt.w;
    montane = smoothstep(0.35 * geo.x, 0.80 * geo.x, h0 / max(gnd.y, 1e-6) + 150.0 * (frac(r.y * 11.3) - 0.5));
  }
  float3 leaf = lerp(float3(0.20, 0.40, 0.17), float3(0.36, 0.56, 0.24), r.x);
  leaf = lerp(leaf, float3(0.44, 0.52, 0.20), 0.35 * frac(r.y * 3.7)); // a few yellower crowns
  // Conifers: about half the trees of a wood or a forest, a few elsewhere (parks, gardens, orchards)
  float forest = smoothstep(0.75, 0.88, tree_density(col));
  bool conifer = frac(r.z * 17.3 + r.y * 5.1) < saturate(lerp(0.10, 0.55, forest) + montane * 0.6 + alpine * 1.5);
  if (conifer) leaf = lerp(float3(0.12, 0.26, 0.14), float3(0.20, 0.34, 0.18), r.x);
  o.p = float4(pos, gz, conifer ? -size : size);
  o.c = float4(leaf, r.y);
  return o;
}

TreeV vs_tree(TreeI i) {
  TreeV o;
  o.leaf = float3(i.uv, i.kind);
  float row = floor((i.id + 0.5) / tile_q.z);
  int2 at = int2(i.id - row * tile_q.z, row + tile_o.w);
  float4 f = tree_pos.Load(int3(at, 0));
  float4 fc = tree_col.Load(int3(at, 0));
  bool conifer = f.w < 0.0;
  float size = abs(f.w);
  // a tree keeps one of its two crowns; the other's corners all go to one point inside the trunk
  bool other_crown = (i.kind > 0.5 && i.kind < 1.5 && conifer) || (i.kind > 1.5 && !conifer);
  float ang = fc.a * 6.2831853;
  float2 rot = float2(cos(ang), sin(ang));
  float3 lp = other_crown ? float3(0.0, 0.0, 0.3) : float3(i.p.x * rot.x - i.p.y * rot.y, i.p.x * rot.y + i.p.y * rot.x, i.p.z);
  float3 wp = float3(f.xy, f.z) + lp * size;
  o.p = size > 0.0 ? mul(vp, float4(wp, 1.0)) : float4(0.0, 0.0, -1.0, 1.0);
  o.w = wp;
  o.n = float3(i.n.x * rot.x - i.n.y * rot.y, i.n.x * rot.y + i.n.y * rot.x, i.n.z);
  o.c = i.kind < 0.5 ? float3(0.36, 0.27, 0.19) : fc.rgb;
  return o;
}


// ---- trees, the quick way (shader model 5, where the card has it) ---------------------------
// The field pass appends each cell that has a tree to a list (near trees, the first ring, to
// one; the rest to another) and the trees are drawn from the lists with as many instances as
// they hold: a city's thousands of empty cells cost nothing.
#ifdef TREES_SM5
struct TreeInst { float4 p; uint c; };
AppendStructuredBuffer<TreeInst> trees_near_out : register(u1);
AppendStructuredBuffer<TreeInst> trees_far_out : register(u2);
StructuredBuffer<TreeInst> trees_in : register(t20);
float4 ps_tree_list(FullV i) : SV_Target {
  FieldO f = ps_tree_field(i);
  if (abs(f.p.w) > 0.0) {
    TreeInst t;
    t.p = f.p;
    uint4 q = uint4(saturate(f.c) * 255.0 + 0.5);
    t.c = q.r | (q.g << 8) | (q.b << 16) | (q.a << 24);
    if (tile_p.z < 0.5) trees_near_out.Append(t);
    else trees_far_out.Append(t);
  }
  return float4(0.0, 0.0, 0.0, 0.0);
}
TreeV vs_tree_list(TreeI i) {
  TreeV o;
  o.leaf = float3(i.uv, i.kind);
  TreeInst t = trees_in[i.id];
  float4 f = t.p;
  float4 fc = float4(t.c & 255u, (t.c >> 8) & 255u, (t.c >> 16) & 255u, t.c >> 24) / 255.0;
  bool conifer = f.w < 0.0;
  float size = abs(f.w);
  bool other_crown = (i.kind > 0.5 && i.kind < 1.5 && conifer) || (i.kind > 1.5 && !conifer);
  float ang = fc.a * 6.2831853;
  float2 rot = float2(cos(ang), sin(ang));
  float3 lp = other_crown ? float3(0.0, 0.0, 0.3) : float3(i.p.x * rot.x - i.p.y * rot.y, i.p.x * rot.y + i.p.y * rot.x, i.p.z);
  float3 wp = float3(f.xy, f.z) + lp * size;
  o.p = mul(vp, float4(wp, 1.0));
  o.w = wp;
  o.n = float3(i.n.x * rot.x - i.n.y * rot.y, i.n.x * rot.y + i.n.y * rot.x, i.n.z);
  o.c = i.kind < 0.5 ? float3(0.36, 0.27, 0.19) : fc.rgb;
  return o;
}
#endif

// ---- light traced on the screen (shader model 5: the depth of the picture is read) ----------
// After the scene: how much of the sky each spot can see among the things around it (ambient
// occlusion: the foot of a wall, a courtyard, under the trees), and on water what it mirrors
// (rays traced through the picture's depth: the buildings and trees by the shore stand in the
// water). Both work on the finished picture and its depth.
#ifdef POST_SM5
#if DEPTH_MS
Texture2DMS<float> depth_ms : register(t22);
float depth_at(int2 p) { return depth_ms.Load(p, 0); }
#else
Texture2D<float> depth_tx : register(t22);
float depth_at(int2 p) { return depth_tx.Load(int3(p, 0)); }
#endif
Texture2D<float> ao_tex : register(t23);
float2 screen_size() { return lbl.zw; }
float lin(float d) { return prj.y / (d + prj.x); }
float3 place_at(float2 uv, float d) {
  float4 c = mul(ivp, float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0));
  return c.xyz / c.w;
}
float3 place_px(int2 px) {
  float2 uv = (float2(px) + 0.5) / screen_size();
  return place_at(uv, depth_at(px));
}
// half size: the ambient occlusion
float4 ps_ao(FullV i) : SV_Target {
  int2 px = int2(i.p.xy) * 2;
  float d = depth_at(px);
  if (d >= 1.0) return float4(1.0, 1.0, 1.0, 1.0);
  float3 P = place_px(px);
  // the surface's normal from the neighbours on the nearer side (nearer in space: by the height alone,
  // a wall's neighbour across its edge, far behind it but at the same height, had been taken)
  float3 Pr = place_px(px + int2(2, 0)), Pl = place_px(px - int2(2, 0)), Pd = place_px(px + int2(0, 2)), Pu = place_px(px - int2(0, 2));
  float3 dx = dot(Pr - P, Pr - P) < dot(P - Pl, P - Pl) ? Pr - P : P - Pl;
  float3 dy = dot(Pd - P, Pd - P) < dot(P - Pu, P - Pu) ? Pd - P : P - Pu;
  float3 n = normalize(cross(dy, dx));
  if (dot(n, eye.xyz - P) < 0.0) n = -n;
  float dist = length(P - eye.xyz);
  float radius = clamp(dist * 0.025, 1.0 * gnd.y, 30.0 * gnd.y);
  // a dozen directions over the hemisphere, turned per pixel
  float ang = frac(52.9829189 * frac(dot(i.p.xy, float2(0.06711056, 0.00583715)))) * 6.2831853;
  float3 t = normalize(abs(n.z) < 0.9 ? cross(n, float3(0.0, 0.0, 1.0)) : cross(n, float3(1.0, 0.0, 0.0)));
  float3 b = cross(n, t);
  float occ = 0.0;
  [unroll] for (int k = 0; k < 12; k++) {
    float a = ang + k * 2.39996;
    float r = (k + 0.5) / 12.0;
    float h = sqrt(1.0 - r);
    float3 dir = (t * cos(a) + b * sin(a)) * sqrt(r) + n * h;
    float3 S = P + dir * radius * (0.25 + 0.75 * r);
    float4 c = mul(vp, float4(S, 1.0));
    if (c.w <= 1e-4) continue;
    float2 uv = float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
    if (any(uv < 0.0) || any(uv > 1.0)) continue;
    float sd = depth_at(int2(uv * screen_size()));
    float scene_w = lin(sd), sample_w = c.w;
    float range = saturate(radius / max(abs(sample_w - scene_w), 1e-3));
    occ += step(scene_w, sample_w - radius * 0.03) * range;
  }
  float ao = 1.0 - occ / 12.0;
  return float4(ao, ao, ao, 1.0);
}
// the picture, with the ambient occlusion and the water's mirror
float4 ps_compose(FullV i) : SV_Target {
  int2 px = int2(i.p.xy);
  float2 uv = (float2(px) + 0.5) / screen_size();
  float4 c4 = tex0.Load(int3(px, 0));
  float3 c = c4.rgb;
  float d = depth_at(px);
  if (d >= 1.0) return float4(c, 1.0);
  // the occlusion, blurred a little where the depth agrees
  float w0 = lin(d);
  float ao = 0.0, wsum = 0.0;
  float2 asz; ao_tex.GetDimensions(asz.x, asz.y);
  [unroll] for (int y = -1; y <= 1; y++)
    [unroll] for (int x = -1; x <= 1; x++) {
      int2 q = px / 2 + int2(x, y);
      float dq = depth_at(clamp(q * 2, int2(0, 0), int2(screen_size()) - 1));
      float wq = exp(-abs(lin(dq) - w0) / max(w0 * 0.02, 1e-3));
      ao += ao_tex.Load(int3(clamp(q, int2(0, 0), int2(asz) - 1), 0)) * wq;
      wsum += wq;
    }
  ao = ao / max(wsum, 1e-4);
  // only on the light of the sky and the ground (the alpha the surfaces wrote): not on what the
  // sun lights, nor on lit windows and lamps (it had darkened all of the picture alike)
  c *= lerp(1.0, ao, prj.z * saturate(c4.a));
  if (prj.w > 0.0) {
    float3 P = place_at(uv, d);
    // on water? (open ground, low, water on the map)
    float4 m = world_map_lod(P.xy, max(length(P - eye.xyz) * cl2.w * 2.0, 0.5));
    float water = m.a < 0.0 ? 0.0 : m.a;
    if (water > 0.05) {
      // (at the land's height as vs_ground draws it there: flat on water, chunk_height_vis)
      float gz = 0.0, hz;
      if (gnd.x > 0.5 && chunk_height_vis(P.xy, hz)) gz = hz; else gz = field_height(P.xy);
      water *= 1.0 - smoothstep(0.3, 0.9, abs(P.z - gz) / max(gnd.y, 1e-6));
    }
    if (water > 0.05) {
      float3 V = normalize(P - eye.xyz);
      float3 sl = water_slope(P.xy, max(length(P - eye.xyz) * cl2.w, 0.05) * 3.0);
      float3 nw = normalize(float3(-sl.xy * 0.6, 1.0));
      float3 R = reflect(V, nw);
      R.z = abs(R.z);
      float dist = length(P - eye.xyz);
      float stepl = dist * 0.012 + 1.0;
      float3 Q = P;
      float3 hit = float3(0.0, 0.0, 0.0);
      float found = 0.0;
      [loop] for (int k = 0; k < 40; k++) {
        Q += R * stepl;
        stepl *= 1.07;
        float4 cq = mul(vp, float4(Q, 1.0));
        if (cq.w <= 1e-4) break;
        float2 uq = float2(cq.x / cq.w * 0.5 + 0.5, 0.5 - cq.y / cq.w * 0.5);
        if (any(uq < 0.0) || any(uq > 1.0)) break;
        float sd = depth_at(int2(uq * screen_size()));
        float sw = lin(sd);
        if (sd < 1.0 && cq.w > sw && cq.w - sw < stepl * 2.5 + sw * 0.01) {
          float edge = saturate(min(min(uq.x, 1.0 - uq.x), min(uq.y, 1.0 - uq.y)) * 10.0);
          hit = tex0.SampleLevel(samp0, uq, 0.0).rgb;
          // (what is found towards the end of the march fades, as what is not found at all: no
          // hard line on the water where the rays stop reaching the shore)
          found = edge * (1.0 - smoothstep(0.6, 1.0, k / 40.0));
          break;
        }
      }
      float fres = 0.02 + 0.98 * pow(1.0 - saturate(dot(-V, nw)), 5.0);
      // Seen from above the water mirrors little (Fresnel's two per cent) and the rays found or
      // not are a patchwork: the extra sheen of the anime look only where the view grazes the water.
      // (From high above, half a lake had been brighter than the other half, with an edge between.)
      float graze = smoothstep(0.35, 0.85, 1.0 - abs(V.z));
      c = lerp(c, hit, found * saturate(0.08 * graze + fres * 1.1) * water * prj.w);
    }
  }
  return float4(c, 1.0);
}
#endif

// ---- roads, cars and traffic lights (roads.h) ----------------------------------------------
// Placed per map tile like the buildings (cbuffer Tile). A road's surface lies level across, at
// the land's height at its centre line, raised by what its layer of the map or a ramp lifts it
// there; a bridge's deck lies at least on the straight line between the land at its two ends.
// Kept to the tile's own square (the neighbour draws what lies in its).
float2 tile_place(int2 q) { return tile_o.xy + float2(q.x, -q.y) * tile_o.z; }
float road_level(float2 c, int4 anchors, float t, float deck_m) {
  float gz = ground_nat(c);
  if (anchors.x != 0 || anchors.y != 0 || anchors.z != 0 || anchors.w != 0)
    gz = max(gz, lerp(ground_nat(tile_place(anchors.xy)), ground_nat(tile_place(anchors.zw)), t));
  return gz + deck_m * tile_p.x;
}
struct RoadI { int2 p : POSITION; int2 c : TEXCOORD5; int4 an : TEXCOORD0; uint2 tu : TEXCOORD1; uint4 k : TEXCOORD2; int lift : TEXCOORD3; uint2 fl : TEXCOORD4; int dk : TEXCOORD6; uint2 lf : TEXCOORD7; };
struct RoadV { float4 p : SV_Position; float3 w : TEXCOORD0; float4 r : TEXCOORD1; nointerpolation uint4 k : TEXCOORD2; float3 q : TEXCOORD3; };
// the height of a vertex of a road, and of the road's surface there (`level`)
float road_z(RoadI i, out float level) {
  float2 xy = tile_place(i.p), c = tile_place(i.c);
  bool bridge = (i.fl.x & 1u) != 0u;
  // A road on the ground lies on the land across as well as along (cut level across into a
  // hillside, and the hill made higher by the view's exaggeration, it stood in a trench); a raised
  // one, from a little above the ground on, lies level across at its centre line.
  float raised = bridge ? 1.0 : saturate(abs(i.dk * 0.01) / 0.6);
  level = road_level(raised >= 1.0 ? c : (raised > 0.0 ? lerp(xy, c, raised) : xy), bridge ? i.an : int4(0, 0, 0, 0), i.tu.x / 65535.0, i.dk * 0.01);
  uint part = i.k.y;
  bool foot = (i.fl.x & 4u) != 0u;
  if (part == 5u) {
    // a pier: from the land to under the deck; none where the deck stands low, or on the railway
    // (all its corners share the point of the centre line it stands under, so they agree)
    float gc = ground_nat(c);
    float4 m;
    if (level - gc < 2.5 * tile_p.x || on_railway(c, m)) return gc - 3.0 * tile_p.x;
    return foot ? ground_nat(xy) - 0.5 * tile_p.x : level + i.lift * 0.01 * tile_p.x;
  }
  if (foot) return min(ground_nat(xy), level) - 0.5 * tile_p.x; // a ramp's wall stands in the land
  if ((i.fl.x & 16u) != 0u) return max(ground_nat(xy), level) + (i.lift * 0.01 + 0.05) * tile_p.x; // an underpass's wall: up to the land
  return level + (i.lift * 0.01 + 0.10) * tile_p.x;
}
RoadV vs_road(RoadI i) {
  RoadV o;
  float level;
  float z = road_z(i, level);
  // (Not cut off vertex by vertex at the end of the range: a strip with some of its corners
  // sent away became a sliver across the picture. The pixel shader stops it at the range.)
  o.w = float3(tile_place(i.p), z);
  o.p = mul(vp, float4(o.w, 1.0));
  float across = i.k.x > 127u ? float(i.k.x) - 256.0 : float(i.k.x);
  o.r = float4(across / 127.0, i.tu.y * 0.1, i.k.w, i.lift * 0.01);
  o.k = uint4(i.k.y, i.k.z, i.fl.x, i.fl.y);
  o.q = float3(i.p.x, i.p.y, i.lf.x / 255.0);
  return o;
}
// A road's surface with its material's texture (asphalt, paving slabs, concrete) on it, seen from above:
// the texture's light and shade on the road's colour, a little of its hue; its bumps in the normal of
// what lies flat (the rain's reflections break up on them). (gx, gy: how w.xy moves from pixel to
// pixel, taken before the branches on the road's parts.)
float3 road_textured(float3 col, int m, float3 w, float2 gx, float2 gy, inout float3 n, float k) {
  if (geo2.w <= 0.0) return col;
  float ls = pattern_scale();
  float2 p = pattern_xy(w.xy);
  float4 nr;
  float pattern = noise.SampleLevel(noise_samp, float3(p * (195.0 / 7200.0), 0.31), 0.0).r; // (some 37 m, dividing 7200)
  float4 t = mat_sample(m, p, gx / ls, gy / ls, pattern, nr);
  float3 mean = mat_mean(m);
  float lt = dot(t.rgb, float3(0.3, 0.5, 0.2)), lm = max(dot(mean, float3(0.3, 0.5, 0.2)), 0.02);
  float3 f = lerp(clamp(lt / lm, 0.4, 1.8).xxx, clamp(t.rgb / max(mean, 0.02), 0.3, 2.2), 0.3) * lerp(1.0, nr.a, 0.6);
  float kk = k * saturate(geo2.w);
  if (n.z > 0.9) n = normalize(n + float3((nr.xy * 2.0 - 1.0) * float2(1.0, -1.0) * kk, 0.0));
  return col * lerp(float3(1.0, 1.0, 1.0), f, kk);
}
float4 ps_road(RoadV i) : SV_Target {
  // the tile's own square only, and within the range of the buildings
  if (i.q.x < 0.0 || i.q.y < 0.0 || i.q.x >= 16384.0 || i.q.y >= 16384.0) discard;
  clip(rng.w - length(i.w.xy - eye.xy));
  uint part = i.k.x, cls = i.k.y, flags = i.k.z, lanes = max(i.k.w, 1u);
  float across = i.r.x, along = i.r.y, end_m = i.r.z;
  float3 n = float3(0.0, 0.0, 1.0);
  float3 col;
  float2 fw = float2(max(fwidth(across), 1e-4), max(fwidth(along), 1e-4));
  float2 gx = ddx(i.w.xy), gy = ddy(i.w.xy); // (for the textures, before the branches)
  float noise_g = noise.SampleLevel(noise_samp, float3(pattern_xy(i.w.xy) * 0.35, 0.29), 0.0).r; // (2520 to 7200 m)
  if (part == 0u) {
    // asphalt, a little patchy, and its markings: lanes of their real width
    col = lerp(float3(0.25, 0.25, 0.27), float3(0.33, 0.33, 0.35), sty.x * 0.6) * (0.92 + 0.14 * noise_g);
    col = road_textured(col, MAT_ASPHALT, i.w, gx, gy, n, 1.0);
    float lf = max(i.q.z, 0.02);               // a lane, as a share of half the asphalt
    bool oneway = (flags & 2u) != 0u;
    float nl = (float)lanes;
    float a = abs(across);
    float lw = lf * 0.042;                     // a line about 13 cm wide
    float paint = 0.0;
    float dash12 = step(frac(along / 12.0), 0.33), dash9 = step(frac(along / 9.0), 0.5);
    if (oneway) {
      // lanes side by side about the middle: solid edge lines, dashed lines between
      float edge = nl * lf * 0.5;
      if (edge < 0.985) paint = max(paint, 1.0 - smoothstep(lw, lw + fw.x, abs(a - edge)));
      [unroll] for (int l = 1; l < 4; l++) {
        if (l < (int)nl)
          paint = max(paint, (1.0 - smoothstep(lw, lw + fw.x, abs(across + edge - l * lf))) * (cls <= 1u ? dash12 : dash9));
      }
    } else {
      // a two-way road: the middle line (a double yellow one on the bigger roads, as in North
      // America, a dashed one on the smaller), the lanes to each side, edge lines where a strip
      // lies beyond the outer lane
      float edge = nl * lf;
      if (cls <= 3u) paint = max(paint, 1.0 - smoothstep(lw, lw + fw.x, abs(a - lw * 1.7)));
      else if (cls == 4u) paint = max(paint, (1.0 - smoothstep(lw, lw + fw.x, a)) * dash9);
      [unroll] for (int l = 1; l < 4; l++) {
        if (l < (int)nl)
          paint = max(paint, (1.0 - smoothstep(lw, lw + fw.x, abs(a - l * lf))) * dash9);
      }
      if (cls <= 3u && edge < 0.985) paint = max(paint, 1.0 - smoothstep(lw, lw + fw.x, abs(a - edge)));
    }
    paint *= smoothstep(4.0, 9.0, end_m); // none in the junctions
    // markings smaller than a pixel fade into the asphalt's tone
    paint *= saturate(0.03 / max(fw.x, fw.y * 0.02) - 0.2);
    float3 paintc = (!oneway && cls <= 4u && a < lw * 3.5) ? float3(0.95, 0.78, 0.22) : float3(0.93, 0.93, 0.89);
    col = lerp(col, paintc, paint * 0.85);
  } else if (part == 1u) {
    col = lerp(float3(0.62, 0.61, 0.58), float3(0.72, 0.72, 0.70), sty.x * 0.6) * (0.94 + 0.10 * noise_g);
    if (geo2.w > 0.0) col = road_textured(col, MAT_PAVING, i.w, gx, gy, n, 1.0); // paving slabs
    else col *= 1.0 - 0.10 * smoothstep(0.85, 0.95, frac(along / 1.5)) * saturate(0.4 / fw.y - 0.5);
  } else if (part == 2u) {
    col = float3(0.74, 0.73, 0.70);
    float3 dx = ddx(i.w), dy = ddy(i.w);
    n = normalize(cross(dx, dy));
    if (dot(n, eye.xyz - i.w) < 0.0) n = -n;
  } else {
    // decks, piers and ramps' walls: concrete; the undersides in shade; parapets a little lighter
    col = float3(0.66, 0.65, 0.62) * (0.94 + 0.10 * noise_g);
    float3 dx = ddx(i.w), dy = ddy(i.w);
    n = normalize(cross(dx, dy));
    if (dot(n, eye.xyz - i.w) < 0.0) n = -n;
    if (n.z > 0.7) col = road_textured(col, MAT_CONCRETE, i.w, gx, gy, n, 0.8); // (a deck's top: concrete)
    if (part == 6u) col *= 0.8;
    if (part == 4u) col = float3(0.75, 0.74, 0.71) * (0.95 + 0.08 * noise_g);
    if (part == 7u) col *= 1.0 - 0.07 * step(0.95, frac(along / 4.0)) * saturate(0.3 / fw.y - 0.5); // the wall's panels
    if (part == 8u) { float3 hz_ = with_haze(float3(0.025, 0.025, 0.03), i.w, i.p.xy); return float4(hz_, 0.0); } // a tunnel's mouth: dark inside
  }
  float3 c = col * light_at(n, i.w);
  // wet roads in the rain: darker, and the sky in them
  if (wth.z > 0.01 && n.z > 0.9) {
    float3 V = normalize(eye.xyz - i.w);
    float3 R = reflect(-V, n);
    float fres = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, V)), 5.0);
    c = lerp(c, c * 0.62, wth.z) + atmosphere(normalize(float3(R.xy, max(R.z, 0.03)))) * fres * wth.z * 0.6;
  }
  { float3 hz_ = with_haze(c, i.w, i.p.xy); return float4(hz_, ao_share()); }
}

// Cars: one instance each, worked out on the processor for this moment (roads.h, cars_on_edge).
// a: where it is (camera-relative) and its heading; b: a bridge's two ends (0: none);
// c: how far along the bridge, its kind, its colour, whether it brakes; d: how high the road
// stands there (real metres), and the point of the centre line beside it.
struct VehI { float3 p : POSITION; float3 n : NORMAL; float kind : TEXCOORD0; float4 a : TEXCOORD1; float4 b : TEXCOORD2; float4 c : TEXCOORD3; float4 d : TEXCOORD4; };
struct VehV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; float4 col : COLOR0; nointerpolation float2 k : TEXCOORD1; };
VehV vs_vehicle(VehI i) {
  VehV o;
  int kind = (int)(i.c.y + 0.5);
  float3 dim = kind == 0 ? float3(4.4, 1.8, 1.45) : (kind == 1 ? float3(5.2, 2.0, 2.1) : (kind == 2 ? float3(12.0, 2.55, 3.1) : float3(9.5, 2.5, 3.5)));
  float3 lp = i.p;
  if (kind >= 2) {
    // a bus or a lorry: the cabin stretched over the whole length, glass a band along the side
    if (i.kind > 0.5 && i.kind < 1.5) { lp.x = lp.x < -0.05 ? -0.47 : 0.47; lp.z = lp.z > 0.6 ? 0.78 : 0.52; }
  }
  lp *= dim;
  float2 h = i.a.zw;
  float2 left = float2(-h.y, h.x);
  float2 xy = i.a.xy + (h * lp.x + left * lp.y) * tile_p.x;
  // the road's surface under it, as the road has it: on the land across on the ground, level
  // across at its centre line where it is raised
  float raised = any(i.b != 0.0) ? 1.0 : saturate(abs(i.d.x) / 0.6);
  float gz = ground_nat(lerp(i.a.xy, i.d.yz, raised));
  if (any(i.b != 0.0)) gz = max(gz, lerp(ground_nat(i.b.xy), ground_nat(i.b.zw), i.c.x));
  gz += i.d.x * tile_p.x;
  o.w = float3(xy, gz + (lp.z / 0.86 + 0.10) * tile_p.x);
  o.p = mul(vp, float4(o.w, 1.0));
  o.n = float3(h * i.n.x + left * i.n.y, i.n.z);
  static const float3 PAINT[10] = { float3(0.92, 0.92, 0.90), float3(0.08, 0.08, 0.09), float3(0.62, 0.64, 0.66), float3(0.36, 0.37, 0.39),
    float3(0.66, 0.08, 0.07), float3(0.10, 0.22, 0.52), float3(0.14, 0.30, 0.20), float3(0.80, 0.74, 0.62), float3(0.86, 0.86, 0.84), float3(0.30, 0.42, 0.58) };
  float r = i.c.z;
  float3 paint = PAINT[(int)(r * 9.999)];
  if (kind == 2) paint = r < 0.5 ? float3(0.80, 0.12, 0.10) : float3(0.95, 0.75, 0.10);
  if (kind == 3) paint = r < 0.6 ? float3(0.90, 0.90, 0.88) : float3(0.30, 0.44, 0.66);
  o.col = float4(paint, i.c.w);
  o.k = float2(i.kind, kind);
  return o;
}
float4 ps_vehicle(VehV i) : SV_Target {
  float3 n = normalize(i.n);
  int part = (int)(i.k.x + 0.5);
  float night = saturate((0.04 - sun.z) / 0.14);
  float3 col = i.col.rgb;
  float3 glow = float3(0.0, 0.0, 0.0);
  float gloss = 0.35;
  if (part == 1) {
    // the cabin: glass on its sides and ends, the car's paint on its roof
    if (n.z < 0.6) { col = float3(0.10, 0.12, 0.15); gloss = 0.8; } else col = i.col.rgb * 0.95;
  } else if (part == 2) { col = float3(0.05, 0.05, 0.05); gloss = 0.0; }
  else if (part == 3) { col = float3(0.92, 0.92, 0.85); glow = float3(1.0, 0.95, 0.80) * night * 2.5; }
  else if (part == 4) { col = float3(0.55, 0.05, 0.04); glow = float3(1.0, 0.08, 0.04) * (night * 1.2 + i.col.a * 1.8); }
  float3 V = normalize(eye.xyz - i.w);
  float3 R = reflect(-V, n);
  float fres = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, V)), 5.0);
  float3 lit = col * light_at(n, i.w);
  lit = lerp(lit, atmosphere(normalize(float3(R.xy, max(R.z, 0.02)))) * lerp(0.35, 1.0, params.z), gloss * fres);
  { float3 hz_ = with_haze(lit + glow, i.w, i.p.xy); return float4(hz_, ao_share_glow(lit, glow)); }
}

// Traffic lights, per tile like the street lamps: their state from the clock (the same cycle the
// cars keep to, roads.h light_red).
struct TlI { float3 p : POSITION; float3 n : NORMAL; float kind : TEXCOORD0; int2 at : TEXCOORD1; int2 dir : TEXCOORD2; uint4 g : TEXCOORD3; };
VehV vs_tlight(TlI i) {
  VehV o;
  float2 xy0 = tile_place(i.at);
  float2 d = normalize(float2(i.dir.x, -i.dir.y));  // the way the traffic drives, in the world
  float2 left = float2(-d.y, d.x);
  float3 lp = i.p;
  float reach = i.g.z * 0.2;
  // a traffic light (g.w 0) or a level crossing's post (1): each the parts that are its own
  bool crossing = i.g.w == 1u, crossing_part = i.kind > 4.5;
  if (crossing != crossing_part) {
    VehV z = (VehV)0;
    z.p = float4(0.0, 0.0, -1.0, 1.0); // (every corner of the part: no sliver)
    return z;
  }
  if (lp.y > 0.5 && !crossing) lp.y += reach - 1.0;   // the arm reaches over the road
  float2 xy = xy0 + (d * lp.x + left * lp.y) * tile_p.x;
  float gz = ground_nat(xy0);
  o.w = float3(xy, gz + lp.z * tile_p.x);
  float inside = in_range(xy0);
  o.p = inside > 0.01 ? mul(vp, float4(o.w, 1.0)) : float4(0.0, 0.0, -1.0, 1.0);
  o.n = float3(d * i.n.x + left * i.n.y, i.n.z);
  float tau = fmod(misc.x + i.g.y / 256.0 * 60.0 + (i.g.x != 0u ? 30.0 : 0.0), 60.0);
  float state = tau < 27.0 ? 4.0 : (tau < 30.0 ? 3.0 : 2.0); // green, amber, red
  o.col = float4(0.0, 0.0, 0.0, state);
  o.k = float2(i.kind, 0.0);
  return o;
}
float4 ps_tlight(VehV i) : SV_Target {
  float3 n = normalize(i.n);
  int part = (int)(i.k.x + 0.5);
  int on = (int)(i.col.a + 0.5);
  float night = saturate((0.04 - sun.z) / 0.14);
  float3 col = part == 0 ? float3(0.30, 0.31, 0.33) : float3(0.08, 0.08, 0.09);
  float3 glow = float3(0.0, 0.0, 0.0);
  if (part >= 5) {
    // a level crossing: a white post and crossbuck (a red rim on the boards), dark red lamps (no
    // train is known to come), the gate's arm in red and white bands
    if (part == 5) col = float3(0.78, 0.78, 0.76);
    else if (part == 6) col = float3(0.86, 0.86, 0.84);
    else if (part == 7) col = float3(0.25, 0.03, 0.02);
    else col = frac(i.w.z / (0.9 * tile_p.x)) < 0.5 ? float3(0.75, 0.07, 0.05) : float3(0.86, 0.86, 0.84);
  }
  else if (part >= 2) {
    float3 lamp = part == 2 ? float3(1.0, 0.10, 0.06) : (part == 3 ? float3(1.0, 0.62, 0.08) : float3(0.15, 1.0, 0.45));
    col = lamp * 0.12;
    if (part == on) glow = lamp * (1.6 + 1.6 * night);
  }
  { float3 lit_ = col * light_at(n, i.w); float3 hz_ = with_haze(lit_ + glow, i.w, i.p.xy); return float4(hz_, ao_share_glow(lit_, glow)); }
}

// ---- how buildings and roads level the land (ground_edit) ------------------------------------
// From straight above into the square of tedit_tex: every building's footprint (its roof, flat
// or pitched) at its floor, every road on the ground (its surface, kerbs and pavements) at its
// surface. Roads are drawn after the buildings and win where both are.
// (No vertex is sent away to leave a part out: a triangle with one corner sent off the map was cut
// through and drawn as a long sliver towards the view's middle, its height falling towards 0 m,
// and the land along it sank into a trench tens of metres deep. Every vertex stays where it is;
// what is left out is left out pixel by pixel, by `keep`.)
struct PadV { float4 p : SV_Position; float h : TEXCOORD0; float kind : TEXCOORD1; float keep : TEXCOORD2; };
float4 pad_place(float2 xy) { return float4((xy - ted.xy) * ted.z, 0.5, 1.0); }
PadV vs_pad_building(BldI i) {
  PadV o;
  float2 axy = tile_o.xy + float2(i.a.x, -i.a.y) * tile_o.z;
  o.p = pad_place(tile_o.xy + float2(i.p.x, -i.p.y) * tile_o.z);
  o.h = building_floor(axy, i.e) - 0.3 * tile_p.x; // a little under the floor: nothing pokes up inside
  o.kind = 1.0;
  // its roof (flat or pitched) only: walls, plant, gables leave nothing; nor a building out of
  // range or standing on the railway (all of a building agrees)
  uint part = i.e.w;
  bool keep = (part == 1u || part == 4u) && in_range(axy) >= 0.01 && railway_under(axy, i.e) == 0;
  o.keep = keep ? 1.0 : 0.0;
  return o;
}
PadV vs_pad_road(RoadI i) {
  PadV o;
  float level;
  road_z(i, level);
  float2 at = tile_place(i.p);
  bool cut = i.dk < -30;
  if (cut) {
    // out to the underpass's walls
    float2 out_dir = at - tile_place(i.c);
    float ol = length(out_dir);
    if (ol > 1e-4) at += out_dir / ol * (0.2 * tile_p.x);
  }
  o.p = pad_place(at);
  // The land under a road: at its surface where it lies on the ground, cut down to it in an
  // underpass (steeply: its walls hold the sides); under a ramp raised on walls, the land as it is
  // (raised to the ramps, the land around Union Station had become one raised slab).
  o.h = level - max(i.dk * 0.01, 0.0) * tile_p.x - 0.03 * tile_p.x;
  // at a level crossing the land rises to the road (it has no walls)
  if ((i.fl.x & 32u) != 0u) o.h = level - 0.03 * tile_p.x;
  o.kind = cut ? 3.0 : 2.0;
  // its surface, kerbs and pavements; not a bridge's deck, nor what stands on one
  o.keep = (i.k.y > 2u || (i.fl.x & 1u) != 0u) ? 0.0 : 1.0;
  return o;
}
// The railway on the ground (phase three): its bed's top and shoulders and the sides of its
// embankments, a little under their surfaces (the bed stands on the land), as vs_track places them.
// Not planned track, nor a viaduct's or a platform's parts.
PadV vs_pad_track(TrkI i) {
  PadV o;
  float plan_lv = floor((i.kuv.x + 0.5) / 1000.0);
  float k = i.kuv.x - 1000.0 * plan_lv;
  float pinned = step(99.5, k);
  k -= 100.0 * pinned;
  float2 cp = tile_o.xy + i.p;
  float gz = ground_nat(cp);
  float z = gz + i.ov.x * tile_p.x + i.ov.y * tile_q.x;
  o.p = pad_place(cp + i.q * tile_o.z);
  o.h = z - 0.15 * tile_q.x;
  o.kind = 4.0;
  int kk = (int)(k + 0.5);
  o.keep = (plan_lv < 0.5 && pinned < 0.5 && (kk == 0 || kk == 1 || kk == 15)) ? 1.0 : 0.0;
  return o;
}
float4 ps_pad(PadV i) : SV_Target {
  clip(i.keep - 0.5);
  return float4(i.h, i.kind, 0.0, 0.0);
}
// The nearest levelled spot to every texel, within EDIT_REACH texels: first along each row, then
// down each column from those. x: its height; y: how far, in texels, plus 1000 if it is a road's,
// 2000 if an underpass's (0: a building's); 1e7: none.
float4 ps_edit_x(FullV i) : SV_Target {
  int2 p = int2(i.p.xy);
  float2 size; tedit_tex.GetDimensions(size.x, size.y);
  float best = 1e4, h = 0.0, kind = 0.0;
  [unroll] for (int d = -EDIT_REACH; d <= EDIT_REACH; d++) {
    float2 e = tedit_tex.Load(int3(clamp(p.x + d, 0, (int)size.x - 1), p.y, 0));
    if (e.y > 0.5 && abs((float)d) < best) { best = abs((float)d); h = e.x; kind = e.y > 3.5 ? 3000.0 : (e.y > 2.5 ? 2000.0 : (e.y > 1.5 ? 1000.0 : 0.0)); }
  }
  return float4(h, best < 1e3 ? best + kind : 1e7, 0.0, 0.0);
}
float4 ps_edit_y(FullV i) : SV_Target {
  int2 p = int2(i.p.xy);
  float2 size; tedit_tex.GetDimensions(size.x, size.y);
  float best = 1e8, h = 0.0, kind = 0.0;
  [unroll] for (int d = -EDIT_REACH; d <= EDIT_REACH; d++) {
    float2 e = tedit_tex.Load(int3(p.x, clamp(p.y + d, 0, (int)size.y - 1), 0));
    if (e.y > 1e6) continue;
    float k = e.y >= 3000.0 ? 3000.0 : (e.y >= 2000.0 ? 2000.0 : (e.y >= 1000.0 ? 1000.0 : 0.0));
    float dx = e.y - k;
    float d2 = dx * dx + (float)(d * d);
    if (d2 < best) { best = d2; h = e.x; kind = k; }
  }
  return float4(h, best < 1e7 ? sqrt(best) + kind : 1e7, 0.0, 0.0);
}

// ---- boats (boats.h) ---------------------------------------------------------------------------
// One instance each, placed on the processor for this moment: a its place (camera-relative) and
// heading, b its kind, colour, speed (m/s) and a number of its own. A boat floats at the water's
// height, rising and rolling a little on the swell (the big ones less).
struct BoatI { float3 p : POSITION; float3 n : NORMAL; float part : TEXCOORD0; float4 a : TEXCOORD1; float4 b : TEXCOORD2; };
struct BoatV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; float3 m : TEXCOORD1; nointerpolation float4 k : TEXCOORD2; };
BoatV vs_boat(BoatI i) {
  BoatV o;
  float2 h = normalize(i.a.zw);
  float2 left = float2(-h.y, h.x);
  float t = misc.x + i.b.w * 37.0;
  float calm = i.b.x > 1.5 ? 0.25 : 1.0;
  float3 bob = boat_bob(t, calm);
  float roll = bob.x, pitch = bob.y, heave = bob.z;
  float3 lp = i.p;
  float z = lp.z + lp.y * roll + lp.x * pitch + heave;
  float2 xy = i.a.xy + (h * lp.x + left * lp.y) * tile_p.x;
  o.w = float3(xy, ground_xy(i.a.xy) + z * tile_p.x);
  o.p = mul(vp, float4(o.w, 1.0));
  o.n = float3(h * i.n.x + left * i.n.y, i.n.z);
  o.m = lp;
  o.k = float4(i.part, i.b.x, i.b.y, i.b.z);
  return o;
}
float4 ps_boat(BoatV i) : SV_Target {
  float3 n = normalize(i.n);
  int part = (int)(i.k.x + 0.5), kind = (int)(i.k.y + 0.5);
  float r = i.k.z;
  float night = saturate((0.04 - sun.z) / 0.14);
  // what of the sun reaches it, once for the pixel (its light and its windows' glint), on the side lit
  // (a sail's is the side it is seen from, see below)
  float vis = sun_share(i.w, part == 4 && dot(n, eye.xyz - i.w) < 0.0 ? -n : n);
  static const float3 HULL[6] = { float3(0.92, 0.92, 0.90), float3(0.10, 0.16, 0.32), float3(0.62, 0.10, 0.08), float3(0.12, 0.28, 0.20), float3(0.08, 0.08, 0.09), float3(0.55, 0.70, 0.82) };
  float3 col;
  float3 glow = float3(0.0, 0.0, 0.0);
  float gloss = 0.25;
  if (part == 0) {
    col = HULL[(int)(r * 5.999)];
    if (kind == 2) col = r < 0.5 ? float3(0.90, 0.90, 0.88) : float3(0.12, 0.20, 0.40);
    if (kind == 3) col = r < 0.5 ? float3(0.16, 0.18, 0.20) : float3(0.36, 0.12, 0.10);
    // a dark stripe along the waterline
    float stripe = (kind >= 2 ? 0.45 : 0.18);
    if (i.m.z < stripe) col = float3(0.10, 0.10, 0.12);
    gloss = 0.45;
  } else if (part == 1) {
    col = kind == 1 ? float3(0.62, 0.48, 0.32) : float3(0.74, 0.74, 0.72);
  } else if (part == 2) {
    // superstructure: white, windows along its sides (lit at night)
    col = float3(0.92, 0.92, 0.90);
    float deck_h = kind >= 2 ? 2.5 : 1.0;
    float fz = frac((i.m.z - (kind >= 2 ? 0.0 : 0.75)) / deck_h);
    float win = step(0.35, fz) * step(fz, 0.78) * step(abs(n.z), 0.5);
    if (kind >= 2) win *= step(0.25, frac(i.m.x / 1.6));
    float3 g = glass_of(float3(0.15, 0.18, 0.22), n, i.w, vis);
    col = lerp(col, g, win);
    glow = float3(1.0, 0.80, 0.52) * win * night * 1.2 * step(0.3, frac(r * 7.0 + floor(i.m.x / 1.6) * 0.37));
  } else if (part == 3) {
    col = glass_of(float3(0.15, 0.18, 0.22), n, i.w, vis);
  } else if (part == 4) {
    col = float3(0.95, 0.94, 0.90);
    if (dot(n, eye.xyz - i.w) < 0.0) n = -n; // a sail is lit from either side
  } else if (part == 5) {
    col = float3(0.74, 0.75, 0.77); gloss = 0.5;
  } else if (part == 6) {
    col = i.m.z > 9.0 ? float3(0.08, 0.08, 0.09) : float3(0.75, 0.12, 0.10);
  } else {
    // cargo: containers in many colours, in rows
    static const float3 BOX[6] = { float3(0.70, 0.18, 0.12), float3(0.12, 0.30, 0.55), float3(0.85, 0.62, 0.12), float3(0.20, 0.45, 0.30), float3(0.55, 0.55, 0.57), float3(0.80, 0.80, 0.78) };
    uint hb = ihash(uint2((uint)(i.m.x + 100.0) / 7u, (uint)(i.m.y + 20.0) / 5u + (uint)(i.m.z) * 7u), (uint)(r * 255.0));
    col = BOX[hb % 6u];
    col *= 1.0 - 0.12 * step(0.85, frac(i.m.x * 2.0)); // the containers' ribs
  }
  float3 V = normalize(eye.xyz - i.w);
  float3 R = reflect(-V, n);
  float fres = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, V)), 5.0);
  float3 lit = col * light_at(n, i.w, vis);
  lit = lerp(lit, atmosphere(normalize(float3(R.xy, max(R.z, 0.02)))) * lerp(0.35, 1.0, params.z), gloss * fres);
  { float3 hz_ = with_haze(lit + glow, i.w, i.p.xy); return float4(hz_, ao_share_glow(lit, glow)); }
}
// A wake behind a boat under way: two arms spreading at the angle every boat's wake keeps, and the
// churned water right behind it, fading out astern; laid on the water, see-through. The wake's
// mesh is one quad: x from 0 (the stern) to 1 (far astern), y from -1 to 1.
struct WakeV { float4 p : SV_Position; float3 w : TEXCOORD0; float2 uv : TEXCOORD1; };
WakeV vs_wake(BoatI i) {
  WakeV o;
  int kind = (int)(i.b.x + 0.5);
  float len = kind == 0 ? 7.0 : (kind == 1 ? 10.0 : (kind == 2 ? 30.0 : 60.0));
  float beam = kind == 0 ? 2.5 : (kind == 1 ? 3.2 : (kind == 2 ? 8.0 : 11.0));
  float speed = i.b.z;
  float L = len * (3.0 + speed * 0.9);
  float2 h = normalize(i.a.zw);
  float2 left = float2(-h.y, h.x);
  float ax = -len * 0.45 - i.p.x * L;
  float ay = i.p.y * (beam * 0.5 + i.p.x * L * 0.36);
  float2 xy = i.a.xy + (h * ax + left * ay) * tile_p.x;
  o.w = float3(xy, ground_xy(xy) + 0.06 * tile_p.x);
  o.p = speed > 0.2 ? mul(vp, float4(o.w, 1.0)) : float4(0.0, 0.0, -1.0, 1.0);
  o.uv = float2(i.p.x, i.p.y);
  return o;
}
float4 ps_wake(WakeV i) : SV_Target {
  float u = i.uv.x, v = abs(i.uv.y);
  float arms = exp(-pow((v - 0.90) / 0.09, 2.0));
  float wash = exp(-pow(v / (0.16 + 0.22 * u), 2.0)) * (1.0 - u);
  float fn = noise.SampleLevel(noise_samp, float3((i.w.xy + org.xy) / 4.0, misc.x * 0.08), 0.0).g;
  float a = (arms * 0.55 + wash * 0.9) * (1.0 - u) * (1.0 - u) * smoothstep(0.30, 0.62, fn + 0.25 * wash);
  float3 c = float3(0.88, 0.91, 0.93) * light_at(float3(0.0, 0.0, 1.0), i.w);
  return float4(with_haze(c, i.w, i.p.xy), saturate(a) * 0.85);
}

// What is around the listener (the add-on's sounds), over 5 x 5 spots within a radius of it (tile_o.xy
// the spot, tile_o.z the radius): r vegetation, g water, b town (paved or built), a mountain (rock, snow).
float4 ps_env_probe(FullV i) : SV_Target {
  float v = 0.0, wa = 0.0, b = 0.0, mt = 0.0, n = 0.0;
  [loop] for (int gy = -2; gy <= 2; gy++)
    [loop] for (int gx = -2; gx <= 2; gx++) {
      float2 q = tile_o.xy + float2(gx, gy) * 0.5 * tile_o.z;
      float4 c = world_map_lod(q, tile_o.z * 0.12);
      if (c.a < 0.0) continue;
      n += 1.0;
      v += vegetation(c.rgb);
      wa += c.a;
      float4 lp = land_props(c.rgb);
      b += (1.0 - saturate(c.a * 2.0)) * max(lp.w, 1.0 - max(lp.x, lp.z)); // paved, built, or the town's land
      float h;
      if (geo.x > 0.0 && chunk_height_vis(q, h)) {
        float ice;
        float nat = natural_land(c.rgb, ice);
        float4 z = mountain_zones(q, h / max(gnd.y, 1e-6), float3(0.0, 0.0, 1.0), tile_o.z);
        mt += nat * max(max(z.x, z.z), ice);
      }
    }
  return n > 0.0 ? float4(v, wa, b, mt) / n : float4(0.0, 0.0, 0.0, 0.0);
}

// ---- rain ----------------------------------------------------------------------------------
// Drops falling in the air, each a thin streak along its fall, drawn in the scene (behind what stands
// in front of them, in front of what stands behind). Four shells of them: three about the eye (some
// metres, tens, hundreds) and, from high up, one over the ground about the point looked at. Each is a
// grid of 128 x 128 cells fixed in the world, which the eye moves through; one drop falls in a cell at
// a time, and each time it falls again it starts at another place in its cell, with another length:
// nothing repeats, and there is no texture to tile. A drop's streak is at least about a pixel wide,
// and as much fainter as it is wider than a drop.
// (cbuffer Tile: o.xy the point looked at relative to the camera, o.z its height, o.w Mercator metres
// per real metre; p.x the rain 0..1, p.yz the wind (real m/s, east and north), p.w how high the eye is
// above the ground, real metres; q.x the cells of the ground's shell, real metres)
struct RainV { float4 p : SV_Position; float2 t : TEXCOORD0; float a : TEXCOORD1; };
static const float RAIN_CELL[4] = { 0.20, 0.9, 3.0, 3.5 };     // metres a cell is across
static const float RAIN_HALF[4] = { 5.0, 18.0, 90.0, 60.0 };   // metres the shell reaches up and down
static const float RAIN_DENSE[4] = { 1.0, 0.85, 0.7, 0.8 };     // the share of its cells that rain at full rain
RainV vs_rain3d(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
  RainV o;
  o.t = float2((vid & 1u) != 0u ? 1.0 : -1.0, (vid & 2u) != 0u ? 1.0 : 0.0);
  o.a = 0.0;
  o.p = float4(0.0, 0.0, -1.0, 1.0);
  uint layer = min(iid >> 14, 3u), k = iid & 16383u;
  float ls = max(tile_o.w, 1e-6);
  float cell = layer == 3u ? max(tile_q.x, 0.5) : RAIN_CELL[layer], halfh = RAIN_HALF[layer]; // (the ground's: as large as some pixels there)
  float high = smoothstep(60.0, 200.0, tile_p.w); // (the ground's shell only from high up)
  float weight = layer == 3u ? high : 1.0;
  if (weight <= 0.0) return o;
  // the shell's middle, real metres: the eye; the fourth, the ground about the point looked at
  float3 mid = layer == 3u ? float3(tile_o.xy, tile_o.z) / ls + float3(0.0, 0.0, halfh) : eye.xyz / ls;
  float2 org_r = org.xy / ls;
  int2 g = int2(k & 127u, k >> 7) - 64;
  int2 ci = int2(floor((mid.xy + org_r) / cell)) + g;
  uint2 cu = uint2(ci + 1048576);
  uint h0 = ihash(cu, 17u + layer * 101u);
  float r0 = float(h0 & 1023u) / 1023.0, r1 = float((h0 >> 10) & 1023u) / 1023.0;
  float H = 2.0 * halfh;
  // how fast it falls, m/s: 6 to 9.5, made such that it falls through its shell a whole number of
  // times an hour (the time wraps every 3600 s, and no drop jumps there); its falls counted round that
  // number, for the same reason
  float falls = floor(3600.0 * (6.0 + 3.5 * r0) / H + 0.5);
  float v = falls * H / 3600.0;
  float tt = misc.x * (falls / 3600.0) + r1 * 13.0;
  float cyc = floor(tt), f = frac(tt);
  uint h1 = ihash(cu, uint(wrap_index(cyc, falls)) * 7919u + layer * 31u + 5u);
  float2 jit = float2(float(h1 & 1023u), float((h1 >> 10) & 1023u)) / 1023.0;
  float keep = float((h1 >> 20) & 1023u) / 1023.0;
  if (keep > tile_p.x * RAIN_DENSE[layer]) return o;
  float2 wind = tile_p.yz;
  float fall_t = f * H / v;
  float3 pr = float3((float2(ci) + jit) * cell - org_r, mid.z + halfh - f * H); // real metres, x, y relative to the camera
  pr.xy += wind * (fall_t - 0.5 * H / v);
  float3 dir = normalize(float3(wind, -v));
  float len = layer == 3u ? cell * (0.8 + 0.6 * frac(keep * 7.31)) : v * (0.022 + 0.022 * frac(keep * 7.31)) * lerp(1.0, 1.8, float(layer) / 2.0); // (from afar a drop is a streak of a few pixels)
  float3 p0 = pr * ls, p1 = (pr + dir * len) * ls;
  float3 pm = 0.5 * (p0 + p1);
  float dist = length(pm - eye.xyz) / ls;      // real metres from the eye
  // as wide as a drop or about a pixel, and fainter as it is wider than one
  float w = max(0.0016, dist * cl2.w * (layer == 3u ? 1.1 : 0.8));
  float faint = layer == 3u ? 0.7 : pow(saturate(0.0016 / w), 0.45); // (from high up, a streak of grey a pixel or two wide)
  // faded towards the shell's sides, its top and bottom, and very near the eye
  float side = length(pr.xy - mid.xy) / (64.0 * cell);
  float fade = (1.0 - smoothstep(0.65, 1.0, side)) * smoothstep(0.0, 0.08, f) * (1.0 - smoothstep(0.90, 1.0, f)) * smoothstep(0.25, 0.8, dist);
  o.a = weight * faint * fade * exp(-dist / max(params.w / ls, 50.0) * 2.0) * lerp(0.55, 0.85, tile_p.x);
  float3 ax = normalize(p1 - p0);
  float3 toward = normalize(eye.xyz - pm);
  float3 across = normalize(cross(ax, toward) + float3(1e-6, 0.0, 0.0)) * (w * ls);
  float3 wp = ((vid & 2u) != 0u ? p1 : p0) + across * o.t.x;
  o.p = mul(vp, float4(wp, 1.0));
  return o;
}
float4 ps_rain3d(RainV i) : SV_Target {
  // a streak: bright in its middle, fading across, a head and a fading tail
  float a = i.a * (1.0 - i.t.x * i.t.x) * smoothstep(0.0, 0.12, i.t.y) * (1.0 - smoothstep(0.55, 1.0, i.t.y) * 0.85);
  float3 c = lerp(float3(0.36, 0.38, 0.43), float3(0.80, 0.83, 0.88), params.z);
  return float4(c, saturate(a));
}

// ---- the player's figure (avatar.h) --------------------------------------------------------
// A VRM model, skinned here (its joints' matrices in cbuffer Avatar), placed where the player stands:
// av_m takes the model's metres (glTF: y up) to the scene's (relative to the camera, Mercator, z up),
// and the land under it (ground_nat at av_root) and what it stands on (av_info.y: a platform, a car's
// floor) lift it. Drawn like an anime figure: its pictures' colours lit softly, a rim of light, a dark
// outline round it (a second pass, its faces pushed out along their normals by a pixel or two and only
// their backs drawn). Its hair and the see-through parts of its face by alpha to coverage.
cbuffer Avatar : register(b3) {
  float4 av_m[3];      // rows: the model's metres to the scene
  float4 av_info;      // x 1: on the land (ground_nat added); y what it stands on above that (scene units); z the outline's width, pixels; w 1 for the shadow maps
  float4 av_root;      // xy where it stands, relative to the camera
  float4 av_bone[768]; // 256 joints, three rows each
};
cbuffer AvatarMat : register(b4) {
  float4 am_colour;    // the material's colour factor (linear)
  float4 am_info;      // x 0 opaque, 1 cut out, 2 blended; y the cut-out's threshold; z 1 if it has a picture; w 1: no outline
};
Texture2D av_tex : register(t33);
struct AvI { float3 p : POSITION; float3 n : NORMAL; float2 uv : TEXCOORD0; uint4 j : BLENDINDICES; float4 w : BLENDWEIGHT; };
struct AvV { float4 p : SV_Position; float3 w : TEXCOORD0; float3 n : NORMAL; float2 uv : TEXCOORD1; };
float3x4 av_joint(uint k) { k = min(k, 255u); return float3x4(av_bone[k * 3], av_bone[k * 3 + 1], av_bone[k * 3 + 2]); }
void av_place(AvI i, out float3 wp, out float3 wn) {
  float3x4 m = av_joint(i.j.x) * i.w.x + av_joint(i.j.y) * i.w.y + av_joint(i.j.z) * i.w.z + av_joint(i.j.w) * i.w.w;
  float3 mp = mul(m, float4(i.p, 1.0));
  float3 mn = mul((float3x3)m, i.n);
  float3x4 M = float3x4(av_m[0], av_m[1], av_m[2]);
  wp = mul(M, float4(mp, 1.0));
  wp.z += (av_info.x > 0.5 ? ground_nat(av_root.xy) : 0.0) + av_info.y;
  wn = normalize(mul((float3x3)M, mn) + float3(0.0, 0.0, 1e-6));
}
AvV vs_avatar(AvI i) {
  AvV o;
  av_place(i, o.w, o.n);
  o.p = mul(vp, float4(o.w, 1.0));
  o.uv = i.uv;
  return o;
}
// the outline: pushed out along its normal by about av_info.z pixels where it is
AvV vs_avatar_outline(AvI i) {
  AvV o;
  av_place(i, o.w, o.n);
  float px = length(o.w - eye.xyz) * cl2.w;
  o.w += o.n * px * av_info.z * (am_info.w > 0.5 ? 0.0 : 1.0);
  o.p = mul(vp, float4(o.w, 1.0));
  o.uv = i.uv;
  return o;
}
float4 av_base(AvV i) {
  float4 c = am_colour;
  if (am_info.z > 0.5) c *= av_tex.Sample(mat_samp, i.uv);
  return c;
}
// The figure's colour, its alpha (what its blended parts cover), and in `share` the part of its light
// ambient occlusion darkens (ps_compose): the day's own light, the sky's in the scene's light at this
// spot; not the sun's, nor its rim.
float4 avatar_colour(AvV i, out float share) {
  float4 b = av_base(i);
  if (am_info.x > 0.5 && b.a < (am_info.x > 1.5 ? 0.02 : am_info.y)) discard;
  float3 n = normalize(i.n);
  float3 V = normalize(eye.xyz - i.w);
  if (dot(n, V) < 0.0) n = -n; // (a face seen from behind: its other side)
  // lit as a drawn figure is (its pictures have their light and shade painted in: VRM models are made
  // to be seen unlit): mostly the day's own light, a little of the scene's at this spot (the sun, a
  // building's shadow); a rim of the sky's light along its edges
  float3 L = light_at(n, i.w);
  float day = lerp(0.30, 1.0, params.z) * (1.0 - 0.30 * wth.x);
  float3 soft = day * 0.72 + L * 0.34;
  float lum_l = dot(L, float3(0.3, 0.5, 0.2));
  g_amb_share = (day * 0.72 + g_amb_share * lum_l * 0.34) / max(day * 0.72 + lum_l * 0.34, 1e-4);
  float rim = pow(1.0 - saturate(dot(n, V)), 3.0) * lerp(0.10, 0.28, params.z);
  float3 lit = b.rgb * soft, rim_c = rim * lerp(float3(0.5, 0.55, 0.65), float3(0.95, 0.97, 1.0), params.z);
  float3 hz = with_haze(lit + rim_c, i.w, i.p.xy);
  share = ao_share_glow(lit, rim_c);
  return float4(hz, am_info.x > 1.5 ? b.a : 1.0);
}
// Drawn with alpha to coverage (all its parts, as the add-on draws it now): the alpha is what the part
// covers, and ps_compose takes it for the ambient share.
float4 ps_avatar(AvV i) : SV_Target { float share; return avatar_colour(i, share); }
// Its parts that are not blended (am_info.x 0 opaque, 1 cut out), for a draw without alpha to coverage
// (the add-on's blend state without it, g.bs): the alpha is the ambient share. (Under alpha to coverage
// it would cover only that share of the pixel's samples.)
float4 ps_avatar_solid(AvV i) : SV_Target { float share; float4 c = avatar_colour(i, share); return float4(c.rgb, share); }
float4 ps_avatar_outline(AvV i) : SV_Target {
  float4 b = av_base(i);
  if (b.a < 0.5) discard;
  float3 L = light_at(float3(0.0, 0.0, 1.0), i.w);
  float3 c = b.rgb * 0.22 * dot(L, float3(0.3, 0.5, 0.2)) + float3(0.02, 0.02, 0.03);
  return float4(with_haze(c, i.w, i.p.xy), 1.0);
}
// in the shadow maps: what is see-through throws no shadow
void ps_avatar_shadow(AvV i) {
  float4 b = av_base(i);
  if (b.a < 0.5) discard;
}
)hlsl";
} // namespace n3d
