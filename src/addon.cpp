// NIMBY Rails in-window 3D observation mode (ReShade add-on, Direct3D 11 only).
//
// Each frame:
//   1. Watches constant-buffer uploads to read the map scale and tile lattice (camera_core.h).
//   2. At the first interface-pass upload (world layer finished, labels not yet drawn) it
//      locks the absolute camera position against save data.
//   3. In 2D it marks every station. In 3D (hold the middle mouse button and drag, or F8) it
//      takes the finished world layer as a texture and redraws it draped over real terrain
//      under a tilted camera: sky with a cloud layer at a real altitude, sun and cloud shadows,
//      water, haze, and the surrounding ground filled in from what was seen there before. On
//      top of that come trees, the buildings and street lamps of the map's own data, viaducts
//      and tunnels at their own heights, and the trains as boxes with lights. The game's flat
//      map labels are skipped while tilted.
//   4. While the view is turned, right-button drags and the map pan keys are translated so
//      that panning follows the camera rather than the compass.
//   5. The time of day follows the clock on the game's toolbar.
// Elevation, buildings and roads are read from the map archives the game ships (loader.h).
// It never writes game memory and never changes what the game uploads. What it learns of the
// game's state comes from the graphics calls the game makes, with one exception: where on the
// map the view is, which it reads from the game's camera object in memory (memcam.h).
//
// Only plain C entry points of ReShade are used, so the add-on does not depend on the compiler
// ABI ReShade was built with. One exception: the settings panel asks the swap chain for its
// native object (get_native, the first entry of every ReShade object's table, a function that
// takes nothing and returns a 64-bit number: called the same way by either compiler).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <reshade.hpp>
#include <atomic>
#include <map>
#include <condition_variable>
#include <cstdarg>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>
#include "camera_core.h"
#include "view3d.h"
#include "noise.h"
#include "scene_hlsl.h"
#include "loader.h"
#include "ground.h"
#include "tracks.h"
#include "station_board.h"
#include "live.h"
#include "memcam.h"
#include "clock.h"
#include "rollingstock.h"
#include "trains.h"
#include "textures.h"
#include "avatar.h"
#include "car_identity.h"
#include "vehicle_models.h"
#include "health.h"
#include "stock_reload.h"
#include "stock_files.h"
#include "trainmem.h"
#include "inputgate.h"
#include "dump.h"
#include "sound.h"
#include "settings.h"
#include "panel.h"
#include "pack_hlsl.h"
#include "ambient_models.h"
#include "iris/bridge.h"
#include <mmsystem.h>

// The add-on's version, for the log (health.h, `addon`): build.py passes what the VERSION file holds
// (-DN3D_VERSION="0.1.1"); a build made without it says so.
#ifndef N3D_VERSION
#define N3D_VERSION "dev"
#endif

extern "C" __declspec(dllexport) const char *NAME = "NIMBY 3D";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Tilted terrain view of the map inside the game window, driven by the game's own camera.";

namespace
{
HMODULE g_module = nullptr;
FILE *g_log = nullptr;
bool g_started = false;
wchar_t g_dir[MAX_PATH] = L"";

n3d::WorldData g_data;
n3d::Dem g_dem, g_flat; // g_flat stays empty: zero elevation everywhere
n3d::TrackGraph g_tracks; // the save's track graph, with its platforms and signals
std::shared_ptr<const n3d::RailIndex> g_rails; // its track on the ground, for the roads to cross (on a bridge or under it)
std::shared_ptr<const n3d::RailIndex> g_rails_save; // ... of the save alone
std::shared_ptr<const n3d::RailIndex> g_rails_any;  // all of the save's track, on the ground, in tunnels and on viaducts (what is known)
std::vector<n3d::RailIndex::Seg> g_rails_extra;   // track on the ground the game draws that the save does not have (built since)
n3d::RailIndex g_rails_extra_index;             // those, to find whether a piece is one of them already (whatever the graph's points this time)
std::unordered_set<uint64_t> g_tiles_refresh;    // tiles to be read again with the railway as it is now (new track near them), shown as they were until then
uint32_t g_rail_fins = 0, g_rail_cut_parts = 0, g_rail_removed = 0, g_rail_lifted = 0, g_rail_columns = 0, g_rail_cut_tiles = 0; // what the railway did to the buildings of the tiles taken
int g_rails_extra_reloads = 0;
n3d::MidpointIndex g_mids;            // the middles of the save's edges: what the ends of the game's pieces of track are matched to
bool g_tracks_ok = false;
ID3D11Device *g_dev_seen = nullptr; // the game's device, by identity (not owned)

// train cars, rebuilt every frame from the sprites the game draws (see the trains section)
std::vector<uint8_t> g_sprite_bytes;    // this frame's sprite vertices, draw after draw
struct SpriteChunk { size_t bytes; uint8_t group; }; // one draw's share of them, and which level group it was drawn with (255: not known)
std::vector<SpriteChunk> g_sprite_chunks;
std::vector<n3d::Car> g_cars;
int g_rain_drops = 0; // the rain's drops drawn last frame (at most)
std::vector<n3d::CarVertex> g_car_verts;
std::vector<uint32_t> g_car_idx;
int g_train_draws = 0, g_cars_drawn = 0, g_world_probe = 0, g_cars_logged = 0, g_sprite_misses = 0;
// how the game's vertex data was seen arriving (see "what the game writes")
int g_wr_copies = 0, g_wr_updates = 0, g_wr_direct = 0, g_wr_unseen = 0, g_wr_short = 0, g_wr_maps = 0, g_wr_logged = 0;
int64_t g_wr_bytes = 0;

// What the graphics card spends on each part of the 3D picture: timestamps between the parts,
// read back some frames later (never waited for), smoothed by the part's name.
struct GpuTimes
{
	static constexpr int kFrames = 5, kMarks = 40;
	ID3D11Device *dev = nullptr;
	ID3D11Query *disjoint[kFrames] = {};
	ID3D11Query *stamp[kFrames][kMarks] = {};
	const char *name[kFrames][kMarks] = {};
	int count[kFrames] = {};
	bool open[kFrames] = {};
	int cur = -1;
	uint64_t issued = 0;
	// results: smoothed milliseconds by part, in the order first seen
	const char *part[kMarks] = {};
	double ms[kMarks] = {};
	int parts = 0;
	double total = 0;
	void release()
	{
		for (int f = 0; f < kFrames; ++f)
		{
			if (disjoint[f]) { disjoint[f]->Release(); disjoint[f] = nullptr; }
			for (int k = 0; k < kMarks; ++k)
				if (stamp[f][k]) { stamp[f][k]->Release(); stamp[f][k] = nullptr; }
			open[f] = false;
		}
		dev = nullptr;
		cur = -1;
	}
	bool ensure(ID3D11Device *d)
	{
		if (dev == d)
			return disjoint[0] != nullptr;
		release();
		dev = d;
		D3D11_QUERY_DESC qd = {};
		for (int f = 0; f < kFrames; ++f)
		{
			qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
			bool made = SUCCEEDED(d->CreateQuery(&qd, &disjoint[f]));
			qd.Query = D3D11_QUERY_TIMESTAMP;
			for (int k = 0; k < kMarks && made; ++k)
				made = SUCCEEDED(d->CreateQuery(&qd, &stamp[f][k]));
			if (!made)
			{
				// (none then: a frame begun with some of its queries missing would end a query that is not there)
				release();
				dev = d;
				return false;
			}
		}
		return true;
	}
	void begin(ID3D11DeviceContext *ctx)
	{
		cur = int(issued % kFrames);
		if (open[cur] || disjoint[cur] == nullptr)
		{
			cur = -1; // the card is that far behind: this frame goes untimed
			return;
		}
		ctx->Begin(disjoint[cur]);
		count[cur] = 0;
	}
	// the part that starts here
	void mark(ID3D11DeviceContext *ctx, const char *what)
	{
		if (cur < 0 || count[cur] >= kMarks)
			return;
		ctx->End(stamp[cur][count[cur]]);
		name[cur][count[cur]] = what;
		++count[cur];
	}
	void end(ID3D11DeviceContext *ctx)
	{
		if (cur < 0)
			return;
		mark(ctx, nullptr);
		ctx->End(disjoint[cur]);
		open[cur] = true;
		++issued;
		cur = -1;
	}
	void collect(ID3D11DeviceContext *ctx)
	{
		for (int f = 0; f < kFrames; ++f)
		{
			if (!open[f])
				continue;
			D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
			if (ctx->GetData(disjoint[f], &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
				continue;
			UINT64 t[kMarks] = {};
			bool all = true;
			for (int k = 0; k < count[f] && all; ++k)
				all = ctx->GetData(stamp[f][k], &t[k], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
			open[f] = false;
			if (!all || dj.Disjoint || dj.Frequency == 0 || count[f] < 2)
				continue;
			double sum = 0;
			for (int k = 0; k + 1 < count[f]; ++k)
			{
				const double d = double(t[k + 1] - t[k]) * 1000.0 / double(dj.Frequency);
				if (d < 0 || d > 1000)
					continue;
				sum += d;
				int at = -1;
				for (int p = 0; p < parts; ++p)
					if (part[p] == name[f][k] || (part[p] && name[f][k] && strcmp(part[p], name[f][k]) == 0))
						at = p;
				if (at < 0 && parts < kMarks)
				{
					at = parts++;
					part[at] = name[f][k];
					ms[at] = d;
				}
				if (at >= 0)
					ms[at] += (d - ms[at]) * 0.05;
			}
			total += (sum - total) * 0.05;
		}
	}
	// "ground 2.31, buildings 1.20, ..." the largest first
	std::string text(int most = kMarks) const
	{
		int order[kMarks];
		for (int p = 0; p < parts; ++p)
			order[p] = p;
		std::sort(order, order + parts, [&](int a, int b) { return ms[a] > ms[b]; });
		std::string s;
		char buf[96];
		for (int k = 0; k < parts && k < most; ++k)
		{
			snprintf(buf, sizeof(buf), "%s%s %.2f", s.empty() ? "" : ", ", part[order[k]] ? part[order[k]] : "?", ms[order[k]]);
			s += buf;
		}
		return s;
	}
};
GpuTimes g_gpu;
// The shadow maps of what stands still (buildings, roads, the railway, trees), kept while the sun,
// the map's square and what stands in it stay as they were: a map's square is snapped to a grid
// an eighth of its size, so a view that moves a little keeps its maps. Kept with the cascade they
// were drawn for and where the camera was then (the cascade is camera-relative).
struct ShadowKeep { uint64_t key = 0; n3d::ShadowCascade c; double cx = 0, cy = 0; bool valid = false; };
ShadowKeep g_shadow_keep[3];
int g_shadow_drawn = 0, g_shadow_kept = 0; // maps drawn anew, maps taken from the kept copy (since the last report)
// Where the add-on's own time goes, for the log: ticks spent in each part since the last report.
struct Cost { int64_t ticks = 0; };
Cost g_c_frame, g_c_render, g_c_tracks, g_c_tiles, g_c_check, g_c_mirror, g_c_clock, g_c_shadow, g_c_geom, g_c_live, g_c_props, g_c_ground;
int64_t g_c_worst = 0; // the longest single frame's share
int64_t g_c_tracks_worst = 0; // ... and the longest the railway's part took in one frame
struct Timed
{
	Cost &cost;
	LARGE_INTEGER t0;
	explicit Timed(Cost &c) : cost(c) { QueryPerformanceCounter(&t0); }
	~Timed()
	{
		LARGE_INTEGER t1;
		QueryPerformanceCounter(&t1);
		cost.ticks += t1.QuadPart - t0.QuadPart;
	}
};
constexpr size_t kMaxCars = 2500;   // sprites read in a frame
constexpr size_t kDrawCars = 400;   // cars and signs modelled in a frame
constexpr size_t kDrawProps = 1000;
std::vector<n3d::Car> g_cars_built;  // the cars that got a model this frame, where they stand
std::vector<n3d::CarVertex> g_car_glow;
std::vector<uint32_t> g_prop_under;  // the triangles of the signals and signs that stand in tunnels
int g_props_under = 0;
std::vector<n3d::Prop> g_props;      // what the game drew icons for this frame, as far as the icons are known
int g_props_built = 0, g_icon_draws = 0, g_icon_misses = 0, g_icon_reads = 0, g_icons_erased = 0;
size_t g_props_last = 0;
bool g_markers_3d = false;
bool g_data_ok = false, g_dem_ok = false;

n3d::FrameCollector g_fc;
n3d::Camera g_cam;        // camera of the most recent frame that had one
n3d::Mask g_mask;
bool g_have_lock = false; // absolute centre known and being followed
int g_strikes = 0;        // image checks in a row that spoke against the lock
uint64_t g_recheck_at = 0; // frame of an early re-check after such a check
double g_lock_x = 0, g_lock_y = 0, g_last_T = 0;

enum class Layer { world, labels, windows };
Layer g_layer = Layer::world;
float g_label_ortho = 0;       // f[0] of the label pass's matrix this frame
bool g_boundary_done = false;
bool g_map_frame = false;      // this frame's world layer was the map: its scale and tile lattice could be read
bool g_suppress_labels = false; // this frame was redrawn in 3D; flat labels would be misplaced
bool g_busy = false;           // inside our own D3D calls; ignore re-entrant events
uint64_t g_frame = 0;

// view pose; pitch 90 with yaw 0 is the game's own 2D view
bool g_mode3d = false;
bool g_forced = false;         // test override via environment
double g_pitch = 90, g_yaw = 0;          // what is drawn
double g_pitch_goal = 90, g_yaw_goal = 0; // what it eases towards
double g_saved_pitch = 40, g_saved_yaw = 0; // the 3D pose F8 goes back to
const double kExaggerations[] = { 1.0, 2.0, 3.0, 5.0 };
int g_exag_index = 1;
double g_exag = 2.0;
double g_clock = 10.0;         // hours; not the game's clock
bool g_clock_runs = true;
double g_time = 0;             // seconds since start, drives clouds and water
double g_frame_ms = 0;          // smoothed time between frames
double g_dt = 0.016;            // the time the last frame took, seconds
double g_cloud_base_m = 0;     // cloud base above sea level, eased towards what the ground under the view asks for
bool g_markers = false;        // a square on every station of the save (the first test of the position lock; markers=1 or Ctrl+F9)

// look settings (nimby3d.ini)
int g_cloud_quality = 1;       // 0 off, 1 normal, 2 high
double g_water = 1.0, g_shadows = 0.65, g_cloud_shadows = 0.22, g_grass = 1.0;
bool g_trees = true;
std::atomic<bool> g_remap_input{ true }; // (read by the window thread, set on the render thread)
std::atomic<bool> g_mouse_3d{ true };        // every mouse position over the map follows the 3D view (0: only right-button drags do)
bool g_live_tracks = true;     // the railway is modelled from the track the game is drawing, not only from the save
bool g_memory_camera = true;   // where the view is comes from the game's own camera, read from its memory
bool g_props_on = true;        // the game's signal and sign icons are stood up as models
bool g_buildings = true, g_lights = true, g_track_models = true, g_use_game_clock = true, g_train_models = true, g_rail_layer = true;
bool g_vehicle_models = true; // trains whose mod brings models of their own (vehicle_models.h) are drawn with them
bool g_mem_trains = true; // every train, from the game's memory (trainmem.h): those off the game's picture are laid on the track
bool g_reload_mods = true; // the mods' lists and models are read again when their files change (reload_mods=0 in nimby3d.ini: read once, as the game starts)
bool g_skip_game_map = true;  // in 3D, the game does not draw its map's tiles and roads where the land's own chunks cover them
bool g_test_game_clock = false; // replay host only: let the clock read off the replayed toolbar set the time
int g_track_builds = 0, g_track_tris = 0, g_far_builds = 0, g_far_tris = 0, g_locks_kept = 0;
bool g_test_wait = false;      // replay host only: wait for streamed tiles before drawing
bool g_dump_wanted = false;    // the screenshot key went down: the next frame with a map in it is written out (dump.h)
int g_test_dump = 0;           // replay host only: write out this many frames once the view is locked

// input
HWND g_hwnd = nullptr;
bool g_key_f8 = false, g_key_f9c = false, g_key_f12 = false;
bool g_dump_frames = true;     // a screenshot (F12) also writes the frame out for looking at afterwards (dumps=0 turns it off)
bool g_labels_on = true;       // in 3D the game's label pass is shown (labels=0 leaves it out, as before step 14)
bool g_labels_upright = true;  // ... as signs standing over their places (labels=2, the default); labels=1 lays them on the ground
bool g_signal_blocks = true;   // signals show danger, caution or clear by where the trains are (signal_blocks=0: always clear)
bool g_pan_glide = true;       // the view glides while the pan keys drive it (pan_glide=0: it follows the game's view exactly)
bool g_furniture = true;       // name boards, benches and lamps on platforms (furniture=0 leaves them out)
bool g_underground = true;     // tunnels, and what stands in them, seen through the ground (underground=0, or Shift+F8, hides them)
bool g_auto_tilt = true;       // zoomed out, the view is raised (auto_tilt=0: it stays as low as it was set)
double g_realism = 1.0;        // the map's colours shown as the land's own materials (realism=0: the map's palette as it is)
double g_style = 1.0;          // drawn like an anime film (style=0: plainly lit, as step 18)
double g_glow = 1.0;           // the glow of bright things and the rays of the sun (glow=0: none)
double g_textures = 1.0;       // how strongly the surfaces' textures show (textures=0: plain colours)
double g_ao = 1.0;             // ambient occlusion traced on the screen (ao=0: none)
bool g_traffic = true;         // cars on the roads, traffic lights (traffic=0: none)
bool g_roads3d = true;         // roads as surfaces of their own with pavements and bridges (roads=0: the ground's paint only)
bool g_level_land = true;      // buildings and roads level the land under them (level_land=0: they stand on it as it is)
bool g_boats = true;           // boats on the water (boats=0: none)
bool g_amb_on = true;          // the traffic and the boats drawn with their own models where they are near enough (ambient_models=0: the simple ones only)
int g_sun_month = 0, g_sun_day = 0; // the date the sun is worked out for (sun_date=MM-DD); 0: today's
double g_sun_tz = -99;         // the clocks' offset from UTC there, hours (timezone=); -99: by the longitude, with summer time
bool g_soft_edges = true;
bool g_sound_on = true;        // the sounds of the 3D view (sound=0, or Ctrl+Shift+F9: off)
double g_sound_volume = 0.7;   // their loudness, 0..1 (sound_volume=)
bool g_mountains = true;       // the land by its height: tree line, alpine meadows, rock, snow (mountains=0: as the map paints it)
bool g_canopy = true;          // woods far off drawn as crowns (canopy=0: a flat tint)
// First person: the eye stands on the ground in the middle of the view and looks about, up at the
// sky too (Ctrl+F10, first_person=; the eye's height eye_height=). Only while 3D is on.
bool g_first_person = false;
double g_look = 0, g_look_goal = 0; // how far up it looks, degrees (negative: down)
double g_eye_height = 1.7;          // real metres above the ground
bool first_person() { return g_first_person && g_mode3d; }
void toggle_first_person(const char *how);
// The player's figure (avatar.h): a VRM model beside the add-on (nimby3d_avatar.vrm), standing where
// the first person's eye stands. Seen from behind in the third person (C, or Shift+F10); it walks as
// the pan keys move the view, stands on platforms, and gets on and off the train beside it (R).
bool g_avatar_on = true;         // avatar=
double g_test_av_pace = -1, g_test_av_turn = 0; // (replay host: N3D_AVATAR_PACE, N3D_AVATAR_TURN)
int g_test_av_ride = 0, g_test_av_off = 0, g_test_av_jump = 0; // (replay host: N3D_AVATAR_RIDE, N3D_AVATAR_OFF, N3D_AVATAR_JUMP, the frames)
bool g_third_person = false;     // third_person=
double g_tp_dist = 4.5;          // third_person_distance=, real metres behind the head
bool third_person() { return first_person() && g_third_person; }
// In the first person the game's zoom stays where it was: the wheel zooms the eye (narrower, in the
// first person; nearer the figure, in the third), and the pan keys walk the figure at a walking pace
// (Shift: running), not by panning the game's view (whose pace was the zoom's)
double g_fp_zoom = 1.0;          // the first person's zoom: the field of view narrowed this many times
double g_walk_speed = 1.5, g_run_speed = 6.0; // walk_speed=, run_speed= (real m/s)
std::atomic<bool> g_fp_keys{ false };  // the pan keys walk the figure (set by the render thread)
std::atomic<int> g_wheel_fp{ 0 };      // the wheel turned in the first person (120 a notch), for the render thread
double g_view_range_w = 0;             // the last 3D view's range_w (view3d.h)
bool key_down(int vk);
bool g_station_base = true;    // a station's track levelled on a foundation (station_base=0: it follows the land)
bool g_air_rights = false;     // tall buildings over the track lifted onto columns (air_rights=1); otherwise cut back
int g_air_rights_gen = 0;      // bumped when it changes: the railway index and the tiles near track are made again
bool g_footbridges = true;     // a footbridge across a station's platforms (footbridges=0: none)
// Single stations set otherwise by the player (the panel's stations page), by name; kept in
// nimby3d_stations.txt. base and bridge: -1 as for all stations, 0 off, 1 on; raise in metres.
struct StationOverride { int base = -1; double raise = 0; int bridge = -1; };
std::map<std::string, StationOverride> g_station_rules;
uint64_t g_station_gen = 0;    // counts changes to what stations should look like (the model is built again)
std::string g_panel_station;   // the station in the middle of the view, as the panel shows it (UTF-8)
bool g_key_f9cs = false;
double g_bld_range = 5000;     // metres from the view's middle out to which buildings and roads are drawn (bld_range=), whatever the zoom      // soft, wandering edges between the land's covers near the eye (soft_edges=0: the map's sharp lines)
int g_boats_drawn = 0, g_land_levelled = 0; // boats drawn last frame; times the levelled land was worked out
// where the levelled land was last worked out (it is kept while the view stays well inside it)
struct LandEdit { bool valid = false; double X = 0, Y = 0, R = 0, zscale = 0; uint64_t hash = 0, frame = 0; };
LandEdit g_edit;
int g_rail_pads_drawn = 0; // times the railway's beds were drawn into the engineered land
int g_weather_mode = -1;       // -1 the weather changes by itself; 0 clear, 1 cloudy, 2 overcast, 3 rain, 4 storm (weather=, Ctrl+Shift+F8)
double g_weather = 0.2, g_wet = 0.0; // how bad the weather is now 0..1, how wet the ground
int g_vehicles_drawn = 0, g_tlights_drawn = 0;
double g_reflect = 1.0;        // the water mirrors what stands by it (reflections=0: none)
double g_grading = 1.0;        // a film's grading over the 3D picture (grading=0: none)
bool g_pack_on = false;        // a Minecraft shader pack draws the 3D view (shaderpack=1; src/iris)
std::string g_pack_file, g_pack_profile; // which pack (shaderpack_file=, a name in .minecraft\shaderpacks or a full path; empty: a known one found there), its profile (shaderpack_profile=)
std::vector<std::string> g_pack_names;   // the packs found in .minecraft\shaderpacks, as the panel offers them (the setting's value 1 is the first)
std::string g_pack_options;              // shaderpack_options= in nimby3d.ini: NAME=VALUE ... (the pack's own options; over what the add-on sets for NIMBY's scale)
bool g_symbol_tracks = false;  // the railway as wide as the game paints its lines (symbol_tracks=1, the way before step 18); otherwise true to scale
bool g_ground_on = true;       // the land is drawn from chunks fixed to the world (ground.h); ground=0: from the game's picture and remembered patches, as before
int g_ground_slots = 160;      // pictures of chunks kept on the graphics card (ground_slots, 64 to 320; 1.5 MB each)
double g_ground_detail = 1.5;  // a chunk is split while its texels would show larger than this many pixels of a 1440-line screen (ground_detail)
n3d::GroundLoader g_ground_loader;          // draws the chunks' pictures, on threads of its own
n3d::GroundSet g_ground;                    // which chunks the view uses, and where they are on the graphics card
std::vector<uint32_t> g_ground_table_sent;  // the page table as the card has it
constexpr int kGroundHeightSlots = 1024, kGroundMaxLeaves = 1024;
int g_ground_taken = 0, g_ground_dropped = 0, g_ground_built = 0;
size_t g_ground_leaves = 0, g_ground_wanted = 0;
bool g_ground_used = false;    // the last 3D frame's land came from the chunks
std::atomic<int> g_wheel_turns{ 0 }, g_wheel_kept{ 0 }; // wheel turns over the map in 3D; of those, the ones whose spot had to be brought in to the view's edge
bool g_dragging = false;
POINT g_drag_last = {};
double g_sens = 1.0, g_sign_yaw = 1.0, g_sign_pitch = 1.0;
LARGE_INTEGER g_qpc_last = {}, g_qpc_freq = {};

// counters for the status line
int g_boundaries = 0, g_matches = 0, g_relocks = 0, g_drawn = 0, g_world_updates = 0, g_tiles = 0, g_skipped = 0, g_checks = 0, g_zoom_fixes = 0, g_recentres = 0;
int g_alt_wins = 0, g_plain_wins = 0; // confirmed zooms: about the cursor vs about the centre
int g_tree_cells = 0;
double g_test_tree_scale = 1.0; // replay host only: enlarge trees to stand in for a closer zoom
bool g_test_debug_wmask = false; // replay host only (N3D_DEBUG_WMASK=1): the ground shows the world's track mask
bool g_format_warned = false, g_scale_warned = false;

// A line of the log. It is put together first and written at once, as one line whatever is in it: a
// unit's name out of a mod's manifest or a compiler's message may hold line breaks, and what followed
// one would stand in the log as a line of its own - a `health:` line, if a mod's author wished, which
// the manager would take for the add-on's (health.h, one_line: such bytes are written as blanks).
void logf(const char *fmt, ...)
{
	if (g_log == nullptr)
		return;
	SYSTEMTIME st;
	GetLocalTime(&st);
	char buf[2048];
	const size_t head = size_t(std::max(0, snprintf(buf, 32, "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds)));
	va_list args, again;
	va_start(args, fmt);
	va_copy(again, args);
	const int wanted = vsnprintf(buf + head, sizeof(buf) - head - 1, fmt, args);
	va_end(args);
	char *line = buf, *more = nullptr;
	size_t n = wanted < 0 ? 0 : std::min(size_t(wanted), sizeof(buf) - head - 2);
	// (longer than that: room for all of it - and if there is none to be had, as much as fits here)
	if (wanted >= 0 && size_t(wanted) > n && (more = static_cast<char *>(malloc(head + size_t(wanted) + 2))) != nullptr)
	{
		memcpy(more, buf, head);
		n = size_t(std::clamp(vsnprintf(more + head, size_t(wanted) + 1, fmt, again), 0, wanted));
		line = more;
	}
	va_end(again);
	n3d::one_line(line + head, n);
	line[head + n] = '\n';
	fwrite(line, 1, head + n + 1, g_log);
	fflush(g_log);
	free(more);
}

// A line of the log for the manager to read: what state the add-on is in, in a form that stays as it
// is whatever the log's own words become (health.h has the form, and every line there is).
void health(const n3d::HealthLine &line)
{
	logf("%s", line.str().c_str());
}
int g_gfx_own_models = -1; // whether this card can draw vehicles' own models (set with the graphics; -1: not known yet)

bool env_number(const wchar_t *name, double &out)
{
	wchar_t buf[64];
	const DWORD n = GetEnvironmentVariableW(name, buf, 64);
	if (n == 0 || n >= 64)
		return false;
	out = wcstod(buf, nullptr);
	return true;
}

double g_default_pitch = 40;  // the tilt F8 first goes to (default_pitch=)
std::wstring g_settings_path; // nimby3d.ini

// The settings as the add-on has them now (what the panel shows and changes, and writes out).
// The shader packs in .minecraft\shaderpacks (zips and folders), as the panel offers them: those
// known to work first, in the order find_pack prefers them, then the rest by name
const wchar_t *const kKnownPacks[] = { L"complementaryreimagined", L"complementaryshaders", L"bsl", L"photon", L"sildur", L"seus-renewed", L"sundial", L"continuum", L"kuda", L"rre36", L"bvs" };
std::wstring shaderpacks_dir()
{
	wchar_t appdata[MAX_PATH] = L"";
	GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
	return std::wstring(appdata) + L"\\.minecraft\\shaderpacks";
}
std::string pack_label(const std::string &file)
{
	std::string l = file;
	if (l.size() > 4 && _stricmp(l.c_str() + l.size() - 4, ".zip") == 0)
		l.resize(l.size() - 4);
	const size_t slash = l.find_last_of("/\\");
	if (slash != std::string::npos)
		l = l.substr(slash + 1);
	if (l.size() > 30)
		l = l.substr(0, 28) + "..";
	return l;
}
void scan_packs()
{
	std::vector<std::wstring> names;
	WIN32_FIND_DATAW fd;
	const HANDLE h = FindFirstFileW((shaderpacks_dir() + L"\\*").c_str(), &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			const std::wstring n = fd.cFileName;
			const bool folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			if (n != L"." && n != L".." && (folder || (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".zip") == 0)))
				names.push_back(n);
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	std::sort(names.begin(), names.end(), [](const std::wstring &a, const std::wstring &b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
	const auto rank = [](const std::wstring &n) {
		std::wstring low = n;
		for (wchar_t &c : low)
			c = wchar_t(towlower(c));
		for (size_t k = 0; k < sizeof(kKnownPacks) / sizeof(kKnownPacks[0]); ++k)
			if (low.find(kKnownPacks[k]) != std::wstring::npos)
				return int(k);
		return 1000;
	};
	std::stable_sort(names.begin(), names.end(), [&](const std::wstring &a, const std::wstring &b) { return rank(a) < rank(b); });
	g_pack_names.clear();
	auto &labels = n3d::pick_list("shaderpack");
	labels.clear();
	for (const std::wstring &n : names)
	{
		g_pack_names.push_back(n3d::iris::narrow(n));
		labels.push_back(pack_label(g_pack_names.back()));
	}
}
// a pack's place in the panel's list (1 the first); one named that is not there is put at its end
int pack_index(const std::string &file)
{
	if (file.empty())
		return g_pack_names.empty() ? 0 : 1;
	for (size_t i = 0; i < g_pack_names.size(); ++i)
		if (_stricmp(g_pack_names[i].c_str(), file.c_str()) == 0)
			return int(i + 1);
	g_pack_names.push_back(file);
	n3d::pick_list("shaderpack").push_back(pack_label(file));
	return int(g_pack_names.size());
}
// the file again with `key=value` (the line it had, or one at the end)
std::string ini_set_line(const std::string &text, const std::string &key, const std::string &value)
{
	std::string out;
	bool done = false;
	for (const std::string &line : n3d::split_lines(text))
	{
		if (n3d::ini_key(line) == key)
		{
			if (!done)
				out += key + "=" + value + "\n";
			done = true;
			continue;
		}
		out += line + "\n";
	}
	if (!done)
		out += key + "=" + value + "\n";
	return out;
}

int pack_index(const std::string &file);
n3d::Settings settings_from_globals()
{
	n3d::Settings s;
	const auto put = [&s](const char *k, double v) { s.set(k, v); };
	put("invert_yaw", g_sign_yaw < 0); put("invert_pitch", g_sign_pitch < 0); put("sensitivity", g_sens); put("default_pitch", g_default_pitch);
	put("clouds", g_cloud_quality); put("water", g_water); put("shadows", g_shadows); put("cloud_shadows", g_cloud_shadows);
	put("remap_input", g_remap_input); put("mouse_3d", g_mouse_3d); put("live_tracks", g_live_tracks); put("memory_camera", g_memory_camera);
	put("markers", g_markers); put("props", g_props_on); put("dumps", g_dump_frames);
	put("labels", !g_labels_on ? 0 : (g_labels_upright ? 2 : 1));
	put("signal_blocks", g_signal_blocks); put("pan_glide", g_pan_glide); put("furniture", g_furniture); put("underground", g_underground);
	put("auto_tilt", g_auto_tilt); put("symbol_tracks", g_symbol_tracks); put("realism", g_realism); put("grading", g_grading); put("style", g_style);
	put("glow", g_glow); put("textures", g_textures); put("ao", g_ao); put("reflections", g_reflect); put("traffic", g_traffic); put("roads", g_roads3d); put("level_land", g_level_land);
	put("boats", g_boats); put("ambient_models", g_amb_on); put("soft_edges", g_soft_edges); put("sound", g_sound_on); put("sound_volume", g_sound_volume); put("mountains", g_mountains);
	put("canopy", g_canopy); put("timezone", g_sun_tz < -50 ? n3d::kZoneAuto : g_sun_tz); put("sun_date", g_sun_month > 0 ? g_sun_month * 100 + g_sun_day : 0);
	put("bld_range", g_bld_range); put("weather", g_weather_mode); put("ground", g_ground_on); put("ground_slots", g_ground_slots); put("ground_detail", g_ground_detail);
	put("trees", g_trees); put("grass", g_grass); put("buildings", g_buildings); put("lights", g_lights); put("tracks", g_track_models);
	put("rail_layer", g_rail_layer); put("game_clock", g_use_game_clock); put("trains", g_train_models); put("vehicle_models", g_vehicle_models); put("mem_trains", g_mem_trains); put("skip_game_map", g_skip_game_map); put("exaggeration", g_exag);
	put("station_base", g_station_base); put("footbridges", g_footbridges); put("air_rights", g_air_rights);
	put("first_person", first_person()); put("eye_height", g_eye_height);
	put("third_person", g_third_person); put("third_person_distance", g_tp_dist); put("avatar", g_avatar_on);
	put("walk_speed", g_walk_speed); put("run_speed", g_run_speed); put("shaderpack", g_pack_on ? pack_index(g_pack_file) : 0);
	const auto here = g_station_rules.find(g_panel_station);
	const StationOverride ov = here != g_station_rules.end() ? here->second : StationOverride();
	put("this_station_base", ov.base); put("this_station_raise", ov.raise); put("this_station_bridge", ov.bridge);
	return s;
}
void save_station_rules();

// Takes settings over (from the file at the start, from the panel while the game runs). Values come
// already held to their ranges (settings.h).
void apply_settings(const n3d::Settings &s)
{
	const auto on = [&s](const char *k) { return s.get(k) != 0; };
	const auto num = [&s](const char *k) { return s.get(k); };
	g_sign_yaw = on("invert_yaw") ? -1.0 : 1.0;
	g_sign_pitch = on("invert_pitch") ? -1.0 : 1.0;
	g_sens = num("sensitivity");
	if (num("default_pitch") != g_default_pitch)
		g_default_pitch = g_saved_pitch = num("default_pitch"); // (the pose F8 goes back to, only when the setting itself changes)
	g_cloud_quality = int(num("clouds"));
	g_water = num("water");
	g_shadows = num("shadows");
	g_cloud_shadows = num("cloud_shadows");
	g_remap_input = on("remap_input");
	g_mouse_3d = on("mouse_3d");
	g_live_tracks = on("live_tracks");
	g_memory_camera = on("memory_camera");
	g_markers = on("markers");
	g_props_on = on("props");
	g_dump_frames = on("dumps");
	g_labels_on = num("labels") != 0;
	g_labels_upright = num("labels") >= 2;
	g_signal_blocks = on("signal_blocks");
	g_pan_glide = on("pan_glide");
	g_furniture = on("furniture");
	g_underground = on("underground");
	g_auto_tilt = on("auto_tilt");
	g_symbol_tracks = on("symbol_tracks");
	g_realism = num("realism");
	g_grading = num("grading");
	{
		// off, or the n-th pack found (the panel's list)
		const int pk = int(num("shaderpack"));
		g_pack_on = pk > 0;
		if (pk > 0 && size_t(pk) <= g_pack_names.size())
			g_pack_file = g_pack_names[size_t(pk - 1)];
	}
	g_style = num("style");
	g_glow = num("glow");
	g_textures = num("textures");
	g_ao = num("ao");
	g_reflect = num("reflections");
	g_traffic = on("traffic");
	g_roads3d = on("roads");
	g_level_land = on("level_land");
	g_boats = on("boats");
	g_amb_on = on("ambient_models");
	g_soft_edges = on("soft_edges");
	g_sound_on = on("sound");
	g_sound_volume = num("sound_volume");
	g_mountains = on("mountains");
	g_canopy = on("canopy");
	g_sun_tz = num("timezone"); // (-99: by the longitude, as before)
	const int date = int(num("sun_date"));
	g_sun_month = date / 100;
	g_sun_day = date % 100;
	g_bld_range = num("bld_range");
	g_weather_mode = int(num("weather"));
	g_ground_on = on("ground");
	g_ground_slots = int(num("ground_slots"));
	g_ground_detail = num("ground_detail");
	g_trees = on("trees");
	g_grass = num("grass");
	g_buildings = on("buildings");
	g_lights = on("lights");
	g_track_models = on("tracks");
	g_rail_layer = on("rail_layer");
	g_use_game_clock = on("game_clock");
	g_train_models = on("trains");
	g_vehicle_models = on("vehicle_models");
	g_mem_trains = on("mem_trains");
	g_skip_game_map = on("skip_game_map");
	for (int i = 0; i < int(sizeof(kExaggerations) / sizeof(kExaggerations[0])); ++i)
		if (kExaggerations[i] == num("exaggeration"))
		{
			g_exag_index = i;
			g_exag = kExaggerations[i];
		}
	g_eye_height = num("eye_height");
	g_third_person = on("third_person");
	g_tp_dist = num("third_person_distance");
	g_avatar_on = on("avatar");
	g_walk_speed = num("walk_speed");
	g_run_speed = num("run_speed");
	if (on("first_person") != first_person())
		toggle_first_person("the settings panel");
	if (on("air_rights") != g_air_rights)
	{
		g_air_rights = on("air_rights");
		++g_air_rights_gen;
	}
	// the stations: for all, and the one in the middle of the view
	if (on("station_base") != g_station_base || on("footbridges") != g_footbridges)
	{
		g_station_base = on("station_base");
		g_footbridges = on("footbridges");
		++g_station_gen;
	}
	if (!g_panel_station.empty())
	{
		StationOverride ov;
		ov.base = int(num("this_station_base"));
		ov.raise = num("this_station_raise");
		ov.bridge = int(num("this_station_bridge"));
		const auto here = g_station_rules.find(g_panel_station);
		const StationOverride was = here != g_station_rules.end() ? here->second : StationOverride();
		if (ov.base != was.base || ov.raise != was.raise || ov.bridge != was.bridge)
		{
			if (ov.base < 0 && ov.raise == 0 && ov.bridge < 0)
				g_station_rules.erase(g_panel_station);
			else
				g_station_rules[g_panel_station] = ov;
			++g_station_gen;
			save_station_rules();
		}
	}
}

// nimby3d_stations.txt: a line a station, its name, then foundation (-1 as for all, 0 off, 1 on),
// raise in metres and footbridge (-1, 0, 1), separated by tabs
std::wstring g_station_rules_path;
void load_station_rules(const std::wstring &path)
{
	g_station_rules_path = path;
	g_station_rules.clear();
	FILE *f = _wfopen(path.c_str(), L"rb");
	if (f == nullptr)
		return;
	char line[1024];
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#')
			continue;
		char *tab = strchr(line, '\t');
		if (tab == nullptr)
			continue;
		*tab = 0;
		StationOverride ov;
		double base = -1, raise = 0, bridge = -1;
		if (sscanf(tab + 1, "%lf\t%lf\t%lf", &base, &raise, &bridge) >= 1)
		{
			ov.base = base < -0.5 ? -1 : (base > 0.5 ? 1 : 0);
			ov.raise = raise < 0 ? 0 : (raise > 20 ? 20 : raise);
			ov.bridge = bridge < -0.5 ? -1 : (bridge > 0.5 ? 1 : 0);
			g_station_rules[line] = ov;
		}
	}
	fclose(f);
	if (!g_station_rules.empty())
		logf("stations: %zu set on their own (nimby3d_stations.txt)", g_station_rules.size());
}
// A file of the add-on's written whole or not at all: into a .tmp beside it, every byte checked, then put
// in its place (a full disk or a crash part way leaves the old one as it was)
bool write_file_atomic(const std::wstring &path, const std::string &text)
{
	const std::wstring tmp = path + L".tmp";
	FILE *f = _wfopen(tmp.c_str(), L"wb");
	if (f == nullptr)
		return false;
	const bool written = fwrite(text.data(), 1, text.size(), f) == text.size();
	const bool closed = fclose(f) == 0;
	if (!written || !closed || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		DeleteFileW(tmp.c_str());
		return false;
	}
	return true;
}
// A number with one decimal, a point whatever the locale the game may have set
std::string tenths(double v)
{
	const long long t = std::llround(v * 10.0);
	char b[48];
	snprintf(b, sizeof b, "%s%lld.%lld", t < 0 ? "-" : "", (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
	return b;
}

void save_station_rules()
{
	if (g_station_rules_path.empty())
		return;
	std::string text = "# NIMBY 3D: stations set on their own in the settings panel (F10, Stations). name, foundation (-1 as for all, 0 off, 1 on), raise in metres, footbridge (-1, 0, 1)\n";
	for (const auto &kv : g_station_rules)
		text += kv.first + "\t" + std::to_string(kv.second.base) + "\t" + tenths(kv.second.raise) + "\t" + std::to_string(kv.second.bridge) + "\n";
	if (!write_file_atomic(g_station_rules_path, text))
		logf("stations: nimby3d_stations.txt could not be written");
}

std::string read_file_text(const std::wstring &path, bool *readable = nullptr)
{
	// readable: false when the file is there but could not be read whole (held by an editor or a sync
	// tool, an error part way, larger than a settings file can be): it is then not written over from scratch
	std::string text;
	bool ok = true;
	if (FILE *f = _wfopen(path.c_str(), L"rb"))
	{
		char buf[4096];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		{
			text.append(buf, n);
			if (text.size() > (size_t(1) << 20))
			{
				ok = false;
				break;
			}
		}
		ok = ok && !ferror(f);
		fclose(f);
	}
	else
		ok = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES; // (not there at all: nothing to lose)
	if (readable != nullptr)
		*readable = ok;
	return text;
}

// shaderpack_file= and shaderpack_profile= (words, not numbers: kept in the file as they are)
void read_pack_names(const std::string &text)
{
	g_pack_file.clear();
	g_pack_profile.clear();
	g_pack_options.clear();
	size_t at = 0;
	while (at < text.size())
	{
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string value;
		const std::string key = n3d::ini_key(text.substr(at, end - at), &value);
		if (key == "shaderpack_file")
			g_pack_file = n3d::trim(value);
		else if (key == "shaderpack_options")
			g_pack_options = n3d::trim(value);
		else if (key == "shaderpack_profile")
			g_pack_profile = n3d::trim(value);
		at = end + 1;
	}
}

// reload_mods= (not one of the panel's settings: read here, and kept in the file as it is). On unless
// the file says 0.
bool read_reload_mods(const std::string &text)
{
	bool on = true;
	size_t at = 0;
	while (at < text.size())
	{
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string value;
		if (n3d::ini_key(text.substr(at, end - at), &value) == "reload_mods")
			on = n3d::trim(value) != "0";
		at = end + 1;
	}
	return on;
}

// Optional nimby3d.ini next to the add-on: "key=value" lines (settings.h has them all).
void load_settings(const wchar_t *path)
{
	g_settings_path = path;
	scan_packs();
	n3d::Settings s; // the defaults
	const std::string text = read_file_text(path);
	read_pack_names(n3d::ini_text(text)); // (UTF-16 or with a BOM, as the settings themselves are read)
	g_reload_mods = read_reload_mods(n3d::ini_text(text));
	n3d::ini_read(text, s);
	// the pack is the one named, wherever it now is in the list
	if (s.get("shaderpack") != 0 && !g_pack_file.empty())
		s.set("shaderpack", pack_index(g_pack_file));
	apply_settings(s);
	logf("settings: sensitivity %.2f, invert_yaw %d, invert_pitch %d, default_pitch %.0f, clouds %d, water %.0f, shadows %.2f, cloud_shadows %.2f, trees %d, grass %.0f, buildings %d, lights %d, tracks %d, trains %d, game_clock %d, remap_input %d, mouse_3d %d, rail_layer %d, live_tracks %d, memory_camera %d",
		g_sens, g_sign_yaw < 0, g_sign_pitch < 0, g_saved_pitch, g_cloud_quality, g_water, g_shadows, g_cloud_shadows, int(g_trees), g_grass, int(g_buildings), int(g_lights), int(g_track_models), int(g_train_models), int(g_use_game_clock), int(g_remap_input),
		int(g_mouse_3d), int(g_rail_layer), int(g_live_tracks), int(g_memory_camera));
	if (!g_reload_mods)
		logf("settings: reload_mods 0: the mods' lists and models are read once, not again when their files change");
}

// Writes the settings as they are now into nimby3d.ini, keeping what else the file holds.
void save_settings()
{
	if (g_settings_path.empty())
		return;
	bool readable = true;
	const std::string old = read_file_text(g_settings_path, &readable);
	if (!readable)
	{
		// (the file is there but cannot be read just now: written over from scratch it would lose its comments
		// and the keys only it has, shaderpack_options and the like; tried again with the next change)
		static int said = 0;
		if (said++ < 3)
			logf("settings: nimby3d.ini could not be read, so it is not written now");
		return;
	}
	std::string text = n3d::ini_write(old, settings_from_globals());
	if (g_pack_on && !g_pack_file.empty())
		text = ini_set_line(text, "shaderpack_file", g_pack_file); // (the pack by its name: the list's order changes as packs come and go)
	if (text == old)
		return;
	if (write_file_atomic(g_settings_path, text))
		logf("settings: written to nimby3d.ini (%zu bytes)", text.size());
	else
		logf("settings: nimby3d.ini could not be written (error %lu); the one there is kept", GetLastError());
}

void load_pan_keys();
void start_streaming();
std::shared_ptr<n3d::LandCover> open_land_cover();
void mt_read_frame();
void make_texture_library(ID3D11Device *dev);
void make_avatar(ID3D11Device *dev);
void mt_match_and_lay(const n3d::Camera &cam, double lat_scale, double range, std::vector<n3d::Car> &cars);
std::string mt_summary();
void read_icon_layers(ID3D11Device *dev, ID3D11DeviceContext *ctx);
void release_icons();
// the game's icons (see "signals and signs")
constexpr int kIconLayers = 2048;
uint8_t g_icon_class[kIconLayers] = {};
std::vector<uint16_t> g_icon_wanted;
ID3D11Texture2D *g_icon_art = nullptr;            // the game's array of icon pictures, held
ID3D11ShaderResourceView *g_icon_art_srv = nullptr;
void load_tracks(const wchar_t *path);
void live_touched(const void *buffer);
void live_forget(const void *buffer);

// When the two files that come from the save were last written, as they were when loaded.
FILETIME g_data_written = {}, g_tracks_written = {};
FILETIME written(const wchar_t *path)
{
	WIN32_FILE_ATTRIBUTE_DATA fa = {};
	GetFileAttributesExW(path, GetFileExInfoStandard, &fa);
	return fa.ftLastWriteTime;
}

void panel_open_for_test(int page, double lang);
void ensure_started()
{
	if (g_started)
		return;
	g_started = true;
	// The add-on starts threads of its own (the railway's builder, the sound, the readers of the game's
	// memory, the map readers) and hooks the game's window: they all run this module's code, so it must
	// stay loaded as long as the process lives, whatever is found below (ReShade lets go of add-ons
	// when its last device goes).
	{
		HMODULE pinned = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&ensure_started), &pinned);
	}
	GetModuleFileNameW(g_module, g_dir, MAX_PATH);
	if (wchar_t *slash = wcsrchr(g_dir, L'\\'))
		*slash = 0;
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_probe.log", g_dir);
	g_log = _wfopen(path, L"w");
	logf("nimby3d started");
	health(n3d::HealthLine("addon").text("version", N3D_VERSION));
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_data.bin", g_dir);
	g_data_written = written(path);
	if (FILE *f = _wfopen(path, L"rb"))
	{
		g_data_ok = n3d::load_world_data(f, g_data);
		fclose(f);
	}
	logf("data: %s, stations %zu, track nodes %zu", g_data_ok ? "loaded" : "MISSING OR INVALID", g_data.stations.size(), g_data.nodes.size());
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_dem.bin", g_dir);
	if (FILE *f = _wfopen(path, L"rb"))
	{
		g_dem_ok = g_dem.load(f);
		fclose(f);
	}
	logf("elevation file: %s, %zu tiles at zoom %d", g_dem_ok ? "loaded" : "none (terrain then comes from the game's archive only)", g_dem.tiles.size(), g_dem.zoom);
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_tracks.bin", g_dir);
	g_tracks_written = written(path);
	load_tracks(path);
	swprintf(path, MAX_PATH, L"%ls\\nimby3d.ini", g_dir);
	load_settings(path);
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_stations.txt", g_dir);
	load_station_rules(path);
	load_pan_keys();
	start_streaming();

	// Test overrides, used by the replay host: start directly in a given 3D pose.
	double v;
	if (env_number(L"N3D_FIRST_PERSON", v)) // replay host: first person, looking this far up
	{
		g_first_person = true;
		g_look = g_look_goal = v;
		if (env_number(L"N3D_EYE", v))
			g_eye_height = v;
		if (env_number(L"N3D_THIRD_PERSON", v) && v > 0) // replay host: in the third person, so many metres behind
		{
			g_third_person = true;
			g_tp_dist = v;
		}
		if (env_number(L"N3D_AVATAR_PACE", v)) // replay host: the figure walking (1) or running (2) on the spot
			g_test_av_pace = v;
		if (env_number(L"N3D_AVATAR_RIDE", v) && v > 0) // replay host: getting on the car beside it at that frame
			g_test_av_ride = int(v);
		if (env_number(L"N3D_AVATAR_OFF", v) && v > 0) // ... and off at that one
			g_test_av_off = int(v);
		if (env_number(L"N3D_AVATAR_JUMP", v) && v > 0) // replay host: jumping at that frame
			g_test_av_jump = int(v);
		if (env_number(L"N3D_AVATAR_TURN", v)) // replay host: the figure turned so many degrees from the view
			g_test_av_turn = v;
	}
	if (env_number(L"N3D_PANEL", v))
	{
		double lang = -1;
		env_number(L"N3D_PANEL_LANG", lang);
		panel_open_for_test(int(v), lang);
	}
	if (env_number(L"N3D_FORCE_3D", v) && v != 0)
	{
		g_forced = g_mode3d = true;
		g_pitch = 40;
		if (env_number(L"N3D_PITCH", v)) g_pitch = v;
		if (env_number(L"N3D_YAW", v)) g_yaw = v;
		if (env_number(L"N3D_EXAG", v)) g_exag = v;
		if (env_number(L"N3D_HOUR", v)) { g_clock = v; g_clock_runs = false; }
		if (env_number(L"N3D_TIME", v)) g_time = v;
		if (env_number(L"N3D_TREE_SCALE", v) && v > 0) g_test_tree_scale = v;
		g_test_debug_wmask = env_number(L"N3D_DEBUG_WMASK", v) && v != 0;
		g_test_wait = !(env_number(L"N3D_NO_WAIT", v) && v != 0); // N3D_NO_WAIT=1: draw as the game would, without waiting (for timings)
		if (env_number(L"N3D_DUMP", v) && v > 0) g_test_dump = int(v);
		g_test_game_clock = env_number(L"N3D_GAME_CLOCK", v) && v != 0;
		g_pitch_goal = g_pitch; g_yaw_goal = g_yaw;
		logf("forced 3D: pitch %.1f yaw %.1f exaggeration %.1f hour %.2f", g_pitch, g_yaw, g_exag, g_clock);
	}
	QueryPerformanceFrequency(&g_qpc_freq);
	QueryPerformanceCounter(&g_qpc_last);
}

template <class T> void safe_release(T *&p)
{
	if (p != nullptr)
	{
		p->Release();
		p = nullptr;
	}
}

bool view_is_3d() { return first_person() || g_pitch < 89.7 || std::fabs(g_yaw) > 0.3; }

// What is actually drawn: the player's pitch and yaw, eased back to the flat map at
// continental zoom (see flatten_for_width).
double g_show_pitch = 90, g_show_yaw = 0;
void settle_view(double half_w)
{
	if (first_person())
	{
		g_show_pitch = 10; // (only to say that the picture is a 3D one: the first person's own view is set apart)
		g_show_yaw = g_yaw;
		return;
	}
	const double t = n3d::flatten_for_width(half_w);
	const double pitch = g_auto_tilt ? std::max(g_pitch, n3d::least_pitch_for_width(half_w)) : g_pitch;
	g_show_pitch = pitch + (90.0 - pitch) * t;
	g_show_yaw = g_yaw * (1.0 - t);
}
bool shown_is_3d() { return g_show_pitch < 89.7 || std::fabs(g_show_yaw) > 0.3; }

// The game's window, only while it has focus.
HWND focused_game_window()
{
	DWORD pid = 0;
	const HWND fg = GetForegroundWindow();
	if (fg == nullptr)
		return nullptr;
	GetWindowThreadProcessId(fg, &pid);
	if (pid != GetCurrentProcessId())
		return nullptr;
	g_hwnd = fg;
	return fg;
}

// Where the game was last told the mouse is (client pixels), once the input hook has seen a
// mouse message: in 3D that is not where the cursor is, see "camera-relative input".
std::atomic<int> g_told_x{ 0 }, g_told_y{ 0 };
std::atomic<bool> g_told{ false };

// Cursor position in the game's logical pixels (the units of its map matrix), as the game knows it:
// that is the point it zooms about.
bool cursor_logical(const n3d::Camera &cam, double &cx, double &cy)
{
	POINT pt;
	RECT rc;
	if (g_hwnd == nullptr || !GetCursorPos(&pt) || !ScreenToClient(g_hwnd, &pt) || !GetClientRect(g_hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0)
		return false;
	if (g_told.load())
	{
		pt.x = g_told_x.load();
		pt.y = g_told_y.load();
	}
	cx = double(pt.x) / rc.right * cam.W;
	cy = double(pt.y) / rc.bottom * cam.H;
	return cx >= 0 && cy >= 0 && cx <= cam.W && cy <= cam.H;
}

// ---------------------------------------------------------------- camera-relative input
//
// The game pans along the compass: W is always north, a drag always moves the map by the
// mouse delta. With the view turned or tilted that no longer matches what is on screen. While
// the 3D view is up, a subclass of the game's window procedure:
//   - rewrites every mouse position over the map to where the ground point under the cursor
//     sits in the game's flat view. The game then picks, highlights and edits what the player
//     points at, keeps that ground point under the cursor in a drag (which is exactly a drag in
//     the 3D view), and zooms about it. Positions over the game's own windows and toolbar are
//     left as they are, and a click whose ground point the flat view does not show is not
//     passed on at all;
//   - swallows the four map pan keys and feeds the game the compass keys that move the map the
//     way the key points on screen (alternating two keys for directions in between).
// Everything else passes through untouched. remap_input=0 in nimby3d.ini turns this off.

constexpr UINT kMsgPanKey = WM_APP + 0x3D1;
WNDPROC g_old_proc = nullptr;
HWND g_sub_hwnd = nullptr;

struct RemapView
{
	bool active = false;
	double W = 0, H = 0, s = 0;
	n3d::View3D view;
} g_remap;
SRWLOCK g_remap_lock = SRWLOCK_INIT;
// Where the game's own windows and toolbar are, on a grid over the window. Written by the
// render thread from the interface's draws, read by the window thread: a mouse position over
// them is the game's business and is left as it is.
constexpr int kCoverW = 192, kCoverH = 108;
uint8_t g_ui_cover[2][kCoverH][kCoverW] = {}; // (two: the render thread fills the one the window thread is not reading)
std::atomic<int> g_ui_cover_cur{ 0 };
uint8_t g_cover_next[kCoverH][kCoverW] = {}; // being collected from this frame's draws (render thread only)
bool g_cover_open = false;                   // this frame's interface draws are being collected
bool g_cover_seen = false;                   // and at least one of the game's window draws came by
int g_cover_cells = 0, g_cover_draws = 0, g_cover_blind = 0, g_cover_frames = 0;
enum { kPass = n3d::mouse_pass, kRemap = n3d::mouse_remap, kSwallow = n3d::mouse_swallow };
int g_button_mode[2] = { kPass, kPass }; // left, right: what was decided when the button went down (window thread only)
std::atomic<int> g_remap_events{ 0 }, g_swallowed{ 0 };
// Whether the hook may translate anything at all (inputgate.h). Kept by the render thread at
// every present; the window thread reads when the last 3D frame with a known interface was
// shown, 0 for "the frame on screen is not one".
n3d::InputGate g_gate;
std::atomic<uint64_t> g_gate_ms{ 0 };
uint64_t g_view_frame = ~uint64_t(0);  // the last frame drawn in 3D (render thread)
int g_gate_closed = 0;                 // times translation was switched off because the game stopped drawing its map
bool input_live()
{
	const uint64_t t = g_gate_ms.load();
	return t != 0 && GetTickCount64() - t <= n3d::InputGate::kStaleMs;
}
std::atomic<int> g_seen_rdown{ 0 }, g_seen_keys{ 0 }, g_eaten_keys{ 0 }; // what reaches the hook at all
std::atomic<int> g_seen_move{ 0 }, g_seen_lm{ 0 }, g_seen_raw{ 0 }, g_seen_pointer{ 0 };

// pan keys: index 0 north, 1 south, 2 west, 3 east (as bound in the game: W S A D by default)
int g_pan_vk[4] = { 'W', 'S', 'A', 'D' };
bool g_pan_keys_ok = true;
std::atomic<int> g_keys_real{ 0 };    // what the player is holding
std::atomic<int> g_keys_sent{ 0 };    // what the game has been told
std::atomic<int> g_keys_taken{ 0 };   // of those, the ones whose press was kept from the game: the controller answers for them
std::atomic<bool> g_jump_wanted{ false }; // Space pressed in the first person: the figure jumps (the render thread takes it)
bool g_space_taken = false;               // (window thread) that press of Space was kept from the game, which pauses with it
std::atomic<bool> g_keys_remapped{ false };
double g_duty = 0;

void load_pan_keys()
{
	// SDL keycodes in the game's config; letters are their lowercase ASCII codes
	wchar_t path[MAX_PATH];
	const DWORD n = GetEnvironmentVariableW(L"APPDATA", path, MAX_PATH);
	if (n == 0 || n >= MAX_PATH - 64)
		return;
	wcscat(path, L"\\Weird and Wry\\NIMBY Rails\\config.txt");
	FILE *f = _wfopen(path, L"r");
	if (f == nullptr)
		return;
	const char *names[4] = { "kb1_map_up", "kb1_map_down", "kb1_map_left", "kb1_map_right" };
	char line[256];
	while (fgets(line, sizeof(line), f))
		for (int i = 0; i < 4; ++i)
		{
			const size_t len = strlen(names[i]);
			if (strncmp(line, names[i], len) == 0 && line[len] == '=')
			{
				const long code = strtol(line + len + 1, nullptr, 10);
				if (code >= 'a' && code <= 'z')
					g_pan_vk[i] = int(code) - 'a' + 'A';
				else
					g_pan_keys_ok = false; // not a letter key: leave the keyboard alone
			}
		}
	fclose(f);
	logf("pan keys: north %c south %c west %c east %c%s", g_pan_vk[0], g_pan_vk[1], g_pan_vk[2], g_pan_vk[3], g_pan_keys_ok ? "" : " (non-letter binding found: key remapping off)");
}

int pan_key_index(WPARAM vk)
{
	for (int i = 0; i < 4; ++i)
		if (int(vk) == g_pan_vk[i])
			return i;
	return -1;
}

// Whether a client-area position is over one of the game's windows.
bool over_interface(HWND hwnd, int x, int y)
{
	RECT rc;
	if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0 || x < 0 || y < 0 || x >= rc.right || y >= rc.bottom)
		return false;
	return g_ui_cover[g_ui_cover_cur.load()][y * kCoverH / rc.bottom][x * kCoverW / rc.right] != 0;
}

// Replace a client-area mouse position with where its ground point sits in the game's 2D view.
// `inside`: whether that place is in the window at all.
bool remap_point(HWND hwnd, LPARAM &lp, bool *inside = nullptr)
{
	AcquireSRWLockShared(&g_remap_lock);
	const RemapView rv = g_remap;
	ReleaseSRWLockShared(&g_remap_lock);
	RECT rc;
	if (!rv.active || !input_live() || !GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0)
		return false;
	const double px = double(GET_X_LPARAM(lp)) / rc.right * rv.W, py = double(GET_Y_LPARAM(lp)) / rc.bottom * rv.H;
	double gx, gy;
	rv.view.screen_to_ground(px, py, rv.W, rv.H, gx, gy);
	double vx = (rv.W * 0.5 + gx * rv.s) / rv.W * rc.right, vy = (rv.H * 0.5 - gy * rv.s) / rv.H * rc.bottom;
	if (inside != nullptr)
		*inside = vx >= 0 && vy >= 0 && vx < rc.right && vy < rc.bottom;
	vx = vx < -30000 ? -30000 : (vx > 30000 ? 30000 : vx);
	vy = vy < -30000 ? -30000 : (vy > 30000 ? 30000 : vy);
	lp = MAKELPARAM(short(std::lround(vx)), short(std::lround(vy)));
	++g_remap_events;
	return true;
}

// What to do with a mouse position while the 3D view is up. Over the game's own windows it is
// passed on as it is. Over the map it is replaced by the place in the game's flat view that
// shows the same spot of ground, so that the game picks what the player points at; and if that
// place is off the window, or happens to lie under one of the game's windows, the game is not
// told at all, or a click on the ground would press a button it cannot see.
int point_mode(HWND hwnd, LPARAM &lp, bool right_button = false)
{
	// Not unless the frame on screen is a 3D one whose interface is known: at its highest speed
	// the game shows no map, only its speed buttons, and those must get their clicks.
	const bool live = input_live();
	if (!live || !g_remap_input)
		return kPass;
	if (!g_mouse_3d)
	{
		// the older, narrower way: only a drag with the right button follows the view
		if (right_button)
			remap_point(hwnd, lp);
		return right_button ? kRemap : kPass;
	}
	const bool over = over_interface(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
	LPARAM mapped = lp;
	bool inside = false;
	const bool has_place = !over && remap_point(hwnd, mapped, &inside); // false: the view is flat, nothing to translate
	const int action = n3d::mouse_action(live, over, has_place, inside, has_place && over_interface(hwnd, GET_X_LPARAM(mapped), GET_Y_LPARAM(mapped)));
	if (action == kRemap)
		lp = mapped;
	return action;
}

// ---- the settings panel (panel.h): F10, or a click on the status square
// The panel lives on the render thread. The window thread only decides which mouse events are
// the panel's (on it, or a drag that began on it) and queues them; the game does not see those.
n3d::SettingsPanel g_panel;
SRWLOCK g_panel_lock = SRWLOCK_INIT;
std::vector<n3d::PanelEvent> g_panel_events;          // queued by the window thread
std::atomic<bool> g_panel_shown{ false };             // the panel is on the screen
std::atomic<int> g_pnl_l{ 0 }, g_pnl_t{ 0 }, g_pnl_r{ 0 }, g_pnl_b{ 0 }; // where, in pixels of the back buffer
std::atomic<float> g_pnl_sx{ 1.f }, g_pnl_sy{ 1.f };  // back buffer pixels per client pixel
std::atomic<int> g_badge_l{ 0 }, g_badge_t{ 0 }, g_badge_r{ 0 }, g_badge_b{ 0 }; // the status square, client pixels (0 wide: unknown)
std::atomic<int> g_panel_toggles{ 0 };                 // clicks on the status square, for the render thread
bool g_panel_capture = false, g_badge_down = false;   // (window thread)

// Returns true when the game is not to see this message.
bool panel_input(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP)
	{
		if (wp == VK_F10)
			return true; // the panel's key (looked at on the render thread); Windows would open the window menu with it
		if (wp == VK_ESCAPE && g_panel_shown.load())
		{
			if (msg == WM_KEYDOWN)
			{
				n3d::PanelEvent e;
				e.type = n3d::PanelEvent::close;
				AcquireSRWLockExclusive(&g_panel_lock);
				g_panel_events.push_back(e);
				ReleaseSRWLockExclusive(&g_panel_lock);
			}
			return true;
		}
		return false;
	}
	const bool wheel = msg == WM_MOUSEWHEEL;
	if (!(msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
		msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || wheel))
		return false;
	POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
	if (wheel)
		ScreenToClient(hwnd, &pt); // (the wheel's position is on the screen)
	// the status square opens and closes the panel
	if ((msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) && g_badge_r.load() > g_badge_l.load() &&
		pt.x >= g_badge_l.load() && pt.x < g_badge_r.load() && pt.y >= g_badge_t.load() && pt.y < g_badge_b.load())
	{
		g_badge_down = true;
		++g_panel_toggles;
		return true;
	}
	if (msg == WM_LBUTTONUP && g_badge_down)
	{
		g_badge_down = false;
		return true;
	}
	if (!g_panel_shown.load())
	{
		g_panel_capture = false;
		return false;
	}
	n3d::PanelEvent e;
	e.x = int(float(pt.x) * g_pnl_sx.load());
	e.y = int(float(pt.y) * g_pnl_sy.load());
	const bool inside = e.x >= g_pnl_l.load() && e.x < g_pnl_r.load() && e.y >= g_pnl_t.load() && e.y < g_pnl_b.load();
	const auto queue = [&e]() {
		AcquireSRWLockExclusive(&g_panel_lock);
		if (g_panel_events.size() < 256)
			g_panel_events.push_back(e);
		ReleaseSRWLockExclusive(&g_panel_lock);
	};
	static bool was_inside = false; // (the last move was on the panel: one move off it clears its hover)
	if (g_panel_capture)
	{
		// a press that began on the panel: until the button comes up, the panel's
		if (msg == WM_LBUTTONUP || (msg == WM_MOUSEMOVE && (wp & MK_LBUTTON) == 0))
		{
			// (a move without the button: it came up where the window did not hear of it)
			g_panel_capture = false;
			e.type = n3d::PanelEvent::up;
			queue();
			return msg == WM_LBUTTONUP || inside;
		}
		if (msg == WM_MOUSEMOVE)
		{
			e.type = n3d::PanelEvent::move;
			queue();
			return true;
		}
	}
	if (!inside)
	{
		if (msg == WM_MOUSEMOVE && was_inside)
		{
			e.type = n3d::PanelEvent::move;
			queue();
		}
		was_inside = false;
		return false;
	}
	switch (msg)
	{
	case WM_MOUSEMOVE:
		if ((wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0)
			return false; // a drag of the game's crossing the panel stays the game's
		e.type = n3d::PanelEvent::move;
		was_inside = true;
		break;
	case WM_LBUTTONDOWN:
	case WM_LBUTTONDBLCLK:
		e.type = n3d::PanelEvent::down;
		g_panel_capture = true;
		break;
	case WM_MOUSEWHEEL:
		e.type = n3d::PanelEvent::wheel;
		e.delta = GET_WHEEL_DELTA_WPARAM(wp);
		break;
	case WM_RBUTTONDOWN:
	case WM_RBUTTONDBLCLK:
	case WM_MBUTTONDOWN:
		return true; // kept from the game, and do nothing
	default:
		return false; // the release of a button pressed elsewhere is the game's
	}
	queue();
	return true;
}

LRESULT CALLBACK n3d_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	if (panel_input(hwnd, msg, wp, lp))
		return 0;
	// which kind of mouse input this window gets at all (classic messages, raw input, pointer)
	if (msg == WM_MOUSEMOVE) ++g_seen_move;
	else if (msg == WM_LBUTTONDOWN || msg == WM_MBUTTONDOWN) ++g_seen_lm;
	else if (msg == WM_INPUT) ++g_seen_raw;
	else if (msg >= 0x0245 && msg <= 0x024A) ++g_seen_pointer; // WM_POINTERUPDATE..WM_POINTERLEAVE
	switch (msg)
	{
	case WM_LBUTTONDOWN:
	case WM_LBUTTONDBLCLK:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONDBLCLK:
	{
		const int b = (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) ? 1 : 0;
		g_seen_rdown += b;
		g_button_mode[b] = point_mode(hwnd, lp, b == 1);
		if (g_button_mode[b] == kSwallow)
		{
			++g_swallowed;
			return 0;
		}
		break;
	}
	case WM_LBUTTONUP:
	case WM_RBUTTONUP:
	{
		const int b = msg == WM_RBUTTONUP ? 1 : 0;
		const int mode = g_button_mode[b];
		g_button_mode[b] = kPass;
		if (mode == kSwallow)
			return 0; // the press was kept from the game, so is the release
		if (mode == kRemap)
			remap_point(hwnd, lp);
		break;
	}
	case WM_MOUSEMOVE:
	{
		// while a button is down the whole drag is treated the way its start was
		int mode;
		if ((wp & MK_LBUTTON) != 0) mode = g_button_mode[0];
		else if ((wp & MK_RBUTTON) != 0) mode = g_button_mode[1];
		else
		{
			g_button_mode[0] = g_button_mode[1] = kPass;
			LPARAM hover = lp;
			mode = point_mode(hwnd, hover);
			if (mode == kRemap)
				lp = hover;
			break; // a hover over ground the game cannot place is passed on as it is: harmless, and the cursor stays alive
		}
		if (mode == kSwallow)
			return 0;
		if (mode == kRemap)
			remap_point(hwnd, lp);
		break;
	}
	case WM_MOUSEWHEEL:
	{
		// The game zooms about the place the mouse was last at, which over the map in 3D is the
		// spot of ground under the cursor (see the hover above). A spot far off towards the
		// horizon, or the sky, lies far outside the flat view, and one notch of the wheel would
		// carry the view a long way: the game is then told the point where the line from the
		// middle of the view to that spot leaves the view, a little inside its edge. Told just
		// before the wheel turns; the next movement of the mouse puts it back.
		POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; // screen coordinates, for this message
		ScreenToClient(hwnd, &pt);
		RECT rc;
		if (g_fp_keys.load() && input_live() && GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0 && !over_interface(hwnd, pt.x, pt.y))
		{
			// In the first person the wheel zooms the eye and nothing else: the game is not told (its
			// zoom set how far the pan keys walked, how far the view reached, how large the shadows were)
			g_wheel_fp += GET_WHEEL_DELTA_WPARAM(wp);
			++g_wheel_turns;
			return 0;
		}
		else if (g_remap_input && g_mouse_3d && input_live() && GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0 && !over_interface(hwnd, pt.x, pt.y))
		{
			LPARAM at = MAKELPARAM(short(pt.x), short(pt.y));
			bool inside = false;
			if (remap_point(hwnd, at, &inside))
			{
				double vx = GET_X_LPARAM(at), vy = GET_Y_LPARAM(at);
				const double cx = rc.right * 0.5, cy = rc.bottom * 0.5, ox = vx - cx, oy = vy - cy;
				const double k = std::max(std::fabs(ox) / (rc.right * 0.46), std::fabs(oy) / (rc.bottom * 0.46));
				if (k > 1)
				{
					vx = cx + ox / k; vy = cy + oy / k;
					++g_wheel_kept;
				}
				if (over_interface(hwnd, int(vx), int(vy)))
				{
					vx = cx; vy = cy; // not onto one of the game's windows: about the middle then
				}
				const LPARAM told = MAKELPARAM(short(std::lround(vx)), short(std::lround(vy)));
				CallWindowProcW(g_old_proc, hwnd, WM_MOUSEMOVE, WPARAM(GET_KEYSTATE_WPARAM(wp)), told);
				g_told_x = int(std::lround(vx)); g_told_y = int(std::lround(vy)); g_told = true;
				++g_wheel_turns;
			}
		}
		break;
	}
	case WM_MOUSELEAVE:
		g_told = false;
		break;
	case WM_CHAR:
		if (wp == L' ' && g_space_taken)
			return 0; // (the character of a Space kept from the game)
		break;
	case WM_KEYDOWN:
	case WM_KEYUP:
	case WM_SYSKEYUP: // (a key let go while Alt is held: its release all the same, or it would stay down)
	{
		// Space in the first person: a jump, kept from the game as the pan keys are (the game pauses with it)
		if (wp == VK_SPACE)
		{
			const bool first_press = msg == WM_KEYDOWN && (lp & (LPARAM(1) << 30)) == 0;
			if (first_press)
				g_space_taken = g_fp_keys.load() && n3d::take_pan_key(true, input_live(), GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_MENU) < 0, GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0);
			if (g_space_taken)
			{
				if (first_press)
					g_jump_wanted = true;
				if (msg != WM_KEYDOWN)
					g_space_taken = false;
				++g_eaten_keys;
				return 0;
			}
			break;
		}
		const int idx = pan_key_index(wp);
		if (idx >= 0)
		{
			const int bit = 1 << idx;
			++g_seen_keys;
			// A press is taken from the game only while a 3D frame is on screen, and never as part
			// of a shortcut; a release follows what was done with its press.
			const bool first_press = msg == WM_KEYDOWN && (lp & (LPARAM(1) << 30)) == 0; // not the keyboard repeating a held key
			const bool take = first_press
				? n3d::take_pan_key(g_keys_remapped.load() || g_fp_keys.load(), input_live(), GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_MENU) < 0, GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0)
				: (g_keys_taken & bit) != 0;
			if (msg == WM_KEYDOWN) g_keys_real |= bit; else g_keys_real &= ~bit;
			if (take)
			{
				if (msg == WM_KEYDOWN) g_keys_taken |= bit; else g_keys_taken &= ~bit;
				++g_eaten_keys;
				return 0; // the controller decides what the game sees
			}
			// the game gets the key itself, and the controller leaves it as it is
			if (msg == WM_KEYDOWN) g_keys_sent |= bit; else g_keys_sent &= ~bit;
		}
		break;
	}
	case WM_NCDESTROY:
	{
		// the window goes: put its own procedure back, and look for the game's window again
		const WNDPROC old = g_old_proc;
		SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(old));
		g_sub_hwnd = nullptr;
		g_told = false;
		return CallWindowProcW(old, hwnd, msg, wp, lp);
	}
	case WM_KILLFOCUS:
		g_space_taken = false;
		g_keys_real = 0;
		g_keys_sent = 0; // the game releases everything on focus loss
		g_keys_taken = 0;
		g_button_mode[0] = g_button_mode[1] = kPass;
		break;
	default:
		if (msg == kMsgPanKey)
		{
			const int idx = int(wp);
			const bool down = lp != 0;
			// (a press posted just before the window lost focus arrives after the game let go of every key:
			// it would never be released)
			if (idx >= 0 && idx < 4 && !(down && GetForegroundWindow() != GetAncestor(hwnd, GA_ROOT)))
			{
				const UINT sc = MapVirtualKeyW(UINT(g_pan_vk[idx]), MAPVK_VK_TO_VSC);
				const LPARAM klp = LPARAM(1 | (sc << 16) | (down ? 0u : 0xC0000000u));
				CallWindowProcW(g_old_proc, hwnd, down ? WM_KEYDOWN : WM_KEYUP, WPARAM(g_pan_vk[idx]), klp);
			}
			return 0;
		}
		break;
	}
	if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_RBUTTONUP)
	{
		g_told_x = GET_X_LPARAM(lp);
		g_told_y = GET_Y_LPARAM(lp);
		g_told = true;
	}
	return CallWindowProcW(g_old_proc, hwnd, msg, wp, lp);
}

std::atomic<HWND> g_swap_hwnd{ nullptr }; // the window the game presents to (on_present)
void install_input_hook(HWND hwnd)
{
	// (the window the game presents its frames to, rather than whichever of its windows had focus first:
	// a splash or a message box; and again if the one hooked is gone)
	if (g_sub_hwnd != nullptr && !IsWindow(g_sub_hwnd))
		g_sub_hwnd = nullptr;
	const HWND swap = g_swap_hwnd.load();
	if (swap != nullptr && IsWindow(swap) && hwnd != nullptr && GetAncestor(hwnd, GA_ROOT) == GetAncestor(swap, GA_ROOT))
		hwnd = swap;
	if (g_sub_hwnd != nullptr || hwnd == nullptr)
		return;
	g_old_proc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
	if (g_old_proc == nullptr)
		return;
	g_sub_hwnd = hwnd;
	SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(n3d_wndproc));
	logf("input: hooked on the game window (the settings panel's clicks%s)", g_remap_input ? "; mouse positions and pan keys follow the 3D view" : "; remap_input=0: nothing else is translated");
}

void remove_input_hook()
{
	if (g_sub_hwnd != nullptr && IsWindow(g_sub_hwnd) &&
		reinterpret_cast<WNDPROC>(GetWindowLongPtrW(g_sub_hwnd, GWLP_WNDPROC)) == n3d_wndproc)
		SetWindowLongPtrW(g_sub_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_old_proc));
	g_sub_hwnd = nullptr;
	g_told = false;
}

// Decide which compass keys the game should see this frame, and tell it about changes.
void drive_pan_keys()
{
	if (g_sub_hwnd == nullptr)
		return;
	const bool remap = g_remap_input && g_pan_keys_ok && shown_is_3d() && std::fabs(g_show_yaw) > 2.0 && g_gate.view;
	g_keys_remapped = remap;
	const int real = g_keys_real.load(), taken = g_keys_taken.load() & real;
	// The player's keys mean forward/back/left/right on screen; the game wants compass keys.
	// Only the keys that were kept from the game are turned; one the game got itself (a
	// shortcut, or pressed before the view was turned) stays what it is.
	// (in the first person the keys taken walk the figure: the game's view stays where it is)
	const int want = g_fp_keys.load() ? (real & ~taken) : (remap ? (n3d::compass_keys(taken, g_show_yaw, g_duty) | (real & ~taken)) : real);
	const int sent = g_keys_sent.load();
	for (int i = 0; i < 4; ++i)
	{
		const int bit = 1 << i;
		if ((want & bit) != (sent & bit))
			PostMessageW(g_sub_hwnd, kMsgPanKey, WPARAM(i), LPARAM((want & bit) ? 1 : 0));
	}
	g_keys_sent = want;
}

// ---------------------------------------------------------------- graphics objects

struct Vertex { float x, y; uint32_t rgba; };
constexpr UINT kMaxVerts = 24000;
constexpr int kGridX = 192, kGridY = 108, kAround = 176, kHeightN = 192, kNoiseN = 64;
constexpr int kMaxTreeCells = 220000;
constexpr int kTreeField = 256;    // a ring of trees has at most this many cells along each side
constexpr int kTreeLevels = 3; // trees are drawn up to 2^3 = 8 times their real size, far off
std::string g_tree_rings_info; // for the log: the rings of tree models of the last 3D frame (real metres)
constexpr size_t kCarBufferVertices = kDrawCars * n3d::kCarVertices + kDrawProps * n3d::kPropVertices + kDrawCars * 4;
constexpr size_t kCarBufferIndices = kDrawCars * n3d::kCarIndices + kDrawProps * n3d::kPropIndices + kDrawCars * 6;
constexpr int kMemLevels = 3;
constexpr UINT kWorldMaskSize = 2048;
constexpr UINT kEditSize = 2048; // the levelled land: texels across its square
constexpr size_t kUprightMax = 320; // labels standing upright at most
constexpr size_t kMaxVehicles = 9000; // cars drawn at most
constexpr size_t kMaxBoats = 3000;    // boats drawn at most
constexpr int kShadowMaps = 3;
const UINT kShadowSize[kShadowMaps] = { 4096, 2048, 2048 };
const double kMemSpan[kMemLevels] = { 3.0, 9.0, 30.0 }; // side length in view widths
const int kMemSize[kMemLevels] = { 4096, 4096, 2048 };

constexpr int kPlampMap = 1024; // the platforms' lamps' light seen from above, texels across
int g_plamps_drawn = 0;         // platform lamps whose light was drawn last frame
struct SceneConstants
{
	float vp[16];
	float right[4], up[4], fwd[4], sun[4];
	float params[4]; // tan(fov/2), aspect, daylight 0..1, fog distance
	float eye[4];    // xyz, w = how much to soften the live image's border (0 when top-down)
	float foot[4];   // live image half extents x, y; z = 1 if relief is known; w = shadow field half size
	float mem[kMemLevels][4]; // remembered patches: centre x, y relative to the camera, 1/size, 1 if usable
	float cloud[4];  // base height, thickness, woodland tint outside the live image, density threshold
	float lod_a[4], lod_b[4]; // cloud shapes and cover over tens of km: offset xy, 1/size; lod_a[3] = fine detail
	float wav_a[4], wav_b[4]; // water and grass pattern levels: offset xy, 1/size; wav_b[3] = weight of the second
	float misc[4];   // time, highest ground, grass strength, cloud march steps for the sky
	float tune[4];   // cloud amount, water strength, terrain shadow strength, cloud shadow strength
	float tree[4];   // first tree cell relative to the camera xy, cell size, cells per row
	float treeh[4];  // first cell's wrapped index xy, tree size, woodland tint on the live image
	float lod_c[4];  // cloud cover over hundreds of km: offset xy, 1/size; [3] = radius kept clear around the eye
	float cl2[4];    // cloud fade distance, per-frame sampling shift, cloud march steps over ground, angle of one pixel
	float trk[4];    // tunnel/viaduct mask: half width of its strips in logical px (0 = none), half width of a painted line, view size in logical px
	float rng[4];    // how far from the view centre buildings and the railway model are drawn
	float shm[9][4]; // the three shadow maps: the rows that take a point to each one's u, v and depth
	float shp[4];    // the world size of a texel of each; 1 if they are there
	float lab[4];    // the label layer: where its frame's centre was relative to this one's, its pixels per metre over its size
	float gnd[4];    // the ground from the world's chunks: on, scaled height per metre, the finest and coarsest levels with terrain patches
	float gnd2[4];   // the height field's middle relative to the camera; how much the game's own picture shows instead (seen straight down)
	float lvl[n3d::kGroundLevels][4]; // per level: where the camera is within its window of chunks, 1 / a chunk's size
	float wmk[4];    // the world's track mask: its middle relative to the camera, 1 / its half size, 1 if drawn this frame
	float lbl[4];    // labels standing upright: the distance from the eye to what it looks at; 1 if they stand; the picture's size
	float look[4];   // realism, grading, vignette, shade at the foot of buildings
	float org[4];    // where the camera is on the map, modulo 8192 m
	float sty[4];    // anime style, glow, rays of the sun
	float sun_uv[4]; // where the sun is on the screen, whether it is in front, how high it is
	float ivp[16];   // the inverse of vp
	float prj[4];    // depth to distance; ambient occlusion strength; reflections on the water
	float wth[4];    // the weather: overcast, rain, wetness, fog
	float ted[4];    // the levelled land: its middle relative to the camera, 1 / its half size, how far it slopes back to the land as it was (0: unchanged)
	float geo[4];    // the mountains: tree line, snow line (m), Mercator metres per real metre, height exaggeration
	float geo2[4];   // 1 north / -1 south of the equator; 1 for the woods' crowns far off
	float trr[4][4]; // the rings of tree models: the rectangle each covers (camera-relative x0, y0, x1, y1)
	float tra[4][4]; // ... and its band of distance from the eye (r_in, r_out; 0, 0: none), z 1 for the last ring
	float plm[4];    // the platforms' lamps' light (plamp_tex): its middle relative to the camera, 1 / its half size, how strong (0: none)
	float plm2[4];   // ... scene height per metre of the railway's things, the height the lamps' are from, how far a lamp's light reaches
	float org2[4];   // patterns in metres: where the camera is in pattern metres (Mercator / org2[2]) modulo org2[3]; Mercator metres per pattern metre (lat_scale in steps of 1/64); the wrap, 7200 m
};

struct MemLevel
{
	n3d::MemoryRegion region;
	ID3D11Texture2D *tex[2] = {};
	ID3D11ShaderResourceView *srv[2] = {};
	ID3D11RenderTargetView *rtv[2] = {};
	int cur = 0;
};

struct Gfx
{
	ID3D11Device *dev = nullptr; // identity only, not owned
	// markers
	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ID3D11InputLayout *il = nullptr;
	ID3D11Buffer *vb = nullptr;
	ID3D11BlendState *bs = nullptr, *bs_alpha = nullptr, *bs_terrain = nullptr; // (bs_terrain: bs_alpha with the ambient share from ps_terrain's second output)
	ID3D11BlendState *bs_see = nullptr; // through by a set share, whatever the shader's alpha: for things seen through the ground
	ID3D11RasterizerState *rs = nullptr, *rs_far = nullptr;
	ID3D11DepthStencilState *dss_off = nullptr, *dss_on = nullptr;
	// 3D scene
	ID3D11VertexShader *vs_full = nullptr, *vs_terrain = nullptr;
	ID3D11PixelShader *ps_glow = nullptr, *ps_rain3d = nullptr;
	ID3D11VertexShader *vs_rain3d = nullptr; // the rain's drops (scene_hlsl.h vs_rain3d)
	// roads, vehicles, traffic lights
	ID3D11VertexShader *vs_road = nullptr, *vs_vehicle = nullptr, *vs_tlight = nullptr;
	ID3D11PixelShader *ps_road = nullptr, *ps_vehicle = nullptr, *ps_tlight = nullptr;
	ID3D11InputLayout *il_road = nullptr, *il_vehicle = nullptr, *il_tlight = nullptr;
	ID3D11RasterizerState *rs_road = nullptr;
	ID3D11Buffer *veh_vb = nullptr, *veh_ib = nullptr, *tl_vb = nullptr, *tl_ib = nullptr, *veh_inst = nullptr;
	UINT veh_indices = 0, tl_indices = 0;
	// boats and their wakes
	ID3D11VertexShader *vs_boat = nullptr, *vs_wake = nullptr;
	ID3D11PixelShader *ps_boat = nullptr, *ps_wake = nullptr;
	ID3D11InputLayout *il_boat = nullptr;
	ID3D11Buffer *boat_vb = nullptr, *boat_ib = nullptr, *boat_inst = nullptr, *wake_vb = nullptr, *wake_ib = nullptr;
	UINT boat_first[4] = {}, boat_count[4] = {};
	// light traced on the screen: the depth readable, the occlusion at half size, and the passes
	ID3D11ShaderResourceView *depth_srv = nullptr;
	ID3D11Texture2D *ao_tex = nullptr;
	ID3D11RenderTargetView *ao_rtv = nullptr;
	ID3D11ShaderResourceView *ao_srv = nullptr;
	ID3D11PixelShader *ps_ao = nullptr, *ps_compose = nullptr;
	UINT post_samples = 0; // the sample count the passes were made for
	ID3D11BlendState *bs_screen = nullptr;
	ID3D11PixelShader *ps_sky = nullptr, *ps_terrain = nullptr, *ps_around = nullptr, *ps_stamp = nullptr, *ps_copy = nullptr;
	ID3D11InputLayout *il_terrain = nullptr;
	ID3D11Buffer *vb_terrain = nullptr, *ib_terrain = nullptr, *vb_around = nullptr, *ib_around = nullptr, *cb_scene = nullptr;
	ID3D11SamplerState *sampler = nullptr, *sampler_mem = nullptr, *sampler_noise = nullptr, *sampler_height = nullptr;
	// trees
	ID3D11VertexShader *vs_tree = nullptr;
	ID3D11PixelShader *ps_tree = nullptr;
	ID3D11PixelShader *ps_tree_shadow = nullptr, *ps_tree_capture_depth = nullptr; // the crowns' cutout in the shadow maps and in a shader pack's depth
	ID3D11ShaderResourceView *leaf_srv = nullptr; // the branch cards' atlas (foliage_texture.h), t28
	// the surfaces' textures (textures.h): t29 colour, t30 normal, t31 the rooms (six faces each), t32 the facades; s5
	ID3D11ShaderResourceView *mat_col_srv = nullptr, *mat_nrm_srv = nullptr, *room_srv = nullptr, *mat_fac_srv = nullptr;
	ID3D11SamplerState *sampler_mat = nullptr;
	// the player's figure (avatar.h): its mesh, pictures, joints (b3) and material (b4), its shaders
	ID3D11Buffer *av_vb = nullptr, *av_ib = nullptr, *cb_avatar = nullptr, *cb_avatar_mat = nullptr;
	std::vector<ID3D11ShaderResourceView *> av_tex;
	ID3D11InputLayout *il_avatar = nullptr;
	ID3D11VertexShader *vs_avatar = nullptr, *vs_avatar_outline = nullptr;
	ID3D11PixelShader *ps_avatar = nullptr, *ps_avatar_outline = nullptr, *ps_avatar_shadow = nullptr;
	ID3D11PixelShader *ps_avatar_solid = nullptr; // (its parts not blended, drawn without alpha to coverage: alpha the ambient share)
	ID3D11BlendState *bs_a2c = nullptr;      // alpha to coverage (its hair, the see-through parts of its face)
	ID3D11RasterizerState *rs_front = nullptr; // the outline: only the faces turned away
	ID3D11InputLayout *il_tree = nullptr;
	ID3D11Buffer *vb_tree = nullptr, *ib_tree = nullptr;
	UINT tree_indices = 0;
	// buildings and street lamps
	ID3D11VertexShader *vs_building = nullptr, *vs_building_rail = nullptr, *vs_lamp_pool = nullptr, *vs_lamp_bulb = nullptr; // (_rail: for tiles read without the railway in hand)
	ID3D11PixelShader *ps_building = nullptr, *ps_lamp = nullptr;
	ID3D11InputLayout *il_building = nullptr, *il_lamp = nullptr;
	ID3D11Buffer *cb_tile = nullptr, *vb_corners = nullptr;
	ID3D11BlendState *bs_add = nullptr;
	ID3D11DepthStencilState *dss_test = nullptr;
	// the platforms' lamps after dark: where they are (the railway model's, tracks.h TrackMesh::lamps), and
	// their light seen from above (scene_hlsl.h platform_light, vs_plamp_map)
	ID3D11Buffer *vb_plamps = nullptr;
	UINT n_plamps = 0;
	ID3D11VertexShader *vs_plamp_map = nullptr;
	ID3D11PixelShader *ps_plamp_map = nullptr;
	ID3D11InputLayout *il_plamp = nullptr;
	ID3D11BlendState *bs_max = nullptr;
	ID3D11Texture2D *plamp_tex = nullptr;
	ID3D11RenderTargetView *plamp_rtv = nullptr;
	ID3D11ShaderResourceView *plamp_srv = nullptr;
	// tunnels and viaducts
	ID3D11VertexShader *vs_mask = nullptr, *vs_track = nullptr, *vs_track_far = nullptr;
	ID3D11PixelShader *ps_mask = nullptr, *ps_track = nullptr, *ps_track_ghost = nullptr, *ps_track_far = nullptr, *ps_track_plan = nullptr;
	ID3D11VertexShader *vs_pad_track = nullptr; // the railway's beds into the engineered land (phase three)
	ID3D11InputLayout *il_mask = nullptr, *il_track = nullptr, *il_far = nullptr;
	ID3D11Buffer *vb_track = nullptr, *ib_track = nullptr, *vb_mask = nullptr, *ib_mask = nullptr, *vb_far = nullptr, *ib_far = nullptr;
	UINT track_idx = 0, track_solid = 0, track_planned = 0, mask_idx = 0, far_idx = 0;
	ID3D11Texture2D *mask_tex = nullptr;
	ID3D11RenderTargetView *mask_rtv = nullptr;
	ID3D11ShaderResourceView *mask_srv = nullptr;
	ID3D11Texture2D *mask_depth = nullptr;   // which strip is nearest at each pixel of the mask
	ID3D11DepthStencilView *mask_dsv = nullptr;
	UINT mask_w = 0, mask_h = 0;
	ID3D11DepthStencilState *dss_behind = nullptr;
	// train cars
	ID3D11VertexShader *vs_car = nullptr;
	ID3D11PixelShader *ps_car = nullptr, *ps_car_glow = nullptr;
	ID3D11InputLayout *il_car = nullptr;
	ID3D11Buffer *vb_car = nullptr, *ib_car = nullptr;
	// vehicles with models of their own (vehicle_models.h): each model's levels of detail in
	// buffers of their own, drawn instanced; their glass blended over the finished scene
	ID3D11VertexShader *vs_model = nullptr;
	ID3D11PixelShader *ps_model_glass = nullptr;
	ID3D11InputLayout *il_model = nullptr;
	// the traffic's and the boats' own models (ambient_models.h), three levels of each
	ID3D11VertexShader *vs_amb_car = nullptr, *vs_amb_boat = nullptr;
	ID3D11InputLayout *il_amb_boat = nullptr;
	ID3D11Buffer *amb_vb[n3d::kAmbModels][3] = {}, *amb_ib[n3d::kAmbModels][3] = {};
	UINT amb_count[n3d::kAmbModels][3] = {};
	float amb_len[n3d::kAmbModels] = {};
	bool amb_tried = false, amb_ready = false;
	ID3D11BlendState *bs_glass = nullptr;
	ID3D11Buffer *vb_model_inst = nullptr;
	// (tb: for a level with pictures, where each vertex is on its material's picture; bytes: what they take on the card)
	struct ModelBuffers { ID3D11Buffer *vb = nullptr, *ib = nullptr, *tb = nullptr; uint32_t opaque = 0, count = 0, bytes = 0; };
	std::vector<ModelBuffers> model_bufs; // model * 3 + level of detail
	bool model_bufs_made = false;         // the table is laid out; each model is sent when first wanted (send_model)
	std::vector<uint8_t> model_sent;      // per model: sent, or tried and not to be tried again
	uint64_t model_card_bytes = 0;        // what the models sent take on the card
	int models_on_card = 0, models_said = 0; // ... how many they are, and how many the log was told of
	// The textures the models are painted with (model_textures.h): what draws a material with one, a
	// sampler for each way of laying a texture on (texture_wrap: across * 3 + down), the textures on the
	// card - each once, whichever models it is on (stock_reload.h, TextureCard) - and for each model
	// which of its textures it holds there (ModelTextures, below).
	ID3D11VertexShader *vs_model_tex = nullptr;
	ID3D11PixelShader *ps_car_tex = nullptr, *ps_model_glass_tex = nullptr;
	ID3D11InputLayout *il_model_tex = nullptr;
	ID3D11SamplerState *sampler_model[9] = {};
	n3d::TextureCard<ID3D11ShaderResourceView *> textures;
	struct ModelTextures
	{
		uint8_t state = 0;                           // 0 not on the card yet (asked for, or not even that), 1 there, 2 plain: the card has no room for them, or would not take one
		bool late = false;                           // (state 0) it has waited long for them: drawn in its plain colours until they are there
		n3d::TextureWait wait;                       // ... since when it waits
		std::vector<std::string> took;               // the textures it holds on the card, by their hashes
		std::vector<ID3D11ShaderResourceView *> srv; // ... each of the model's textures there (VehicleModel::textures), the card's own (not counted here)
	};
	std::vector<ModelTextures> model_textures; // per model
	// shadows: what the sun sees, at three sizes
	ID3D11Texture2D *shadow_tex[kShadowMaps] = {};
	ID3D11DepthStencilView *shadow_dsv[kShadowMaps] = {};
	ID3D11Texture2D *shadow_still_tex[kShadowMaps] = {};         // what stands still, kept from frame to frame (the moving things go on a copy)
	ID3D11DepthStencilView *shadow_still_dsv[kShadowMaps] = {};
	ID3D11ShaderResourceView *shadow_srv[kShadowMaps] = {};
	ID3D11RasterizerState *rs_shadow = nullptr, *rs_shadow_far = nullptr;
	ID3D11SamplerState *sampler_shadow = nullptr;
	ID3D11Buffer *vb_car_mask = nullptr;
	bool shadows_ready = false;
	// the railway layer: what the game draws of the railway, in a target of its own
	ID3D11Texture2D *rail_ms = nullptr, *rail_tex = nullptr;
	ID3D11RenderTargetView *rail_rtv = nullptr;
	ID3D11ShaderResourceView *rail_srv = nullptr;
	ID3D11Texture2D *name_tex = nullptr;       // the names of the stations whose platforms have models
	ID3D11ShaderResourceView *name_srv = nullptr;
	ID3D11Texture2D *label_ms = nullptr, *label_tex = nullptr; // what the game draws in its label pass, on its own
	ID3D11RenderTargetView *label_rtv = nullptr;
	ID3D11ShaderResourceView *label_srv = nullptr;
	ID3D11Texture2D *icon_ms = nullptr, *icon_tex = nullptr; // the game's icons, on their own
	ID3D11RenderTargetView *icon_rtv = nullptr;
	ID3D11ShaderResourceView *icon_srv = nullptr;
	ID3D11BlendState *bs_rail = nullptr;
	ID3D11PixelShader *ps_rail = nullptr;
	ID3D11Texture2D *slab_tex = nullptr;       // the live image's own ground heights
	ID3D11ShaderResourceView *slab_srv = nullptr;
	UINT terrain_indices = 0, around_indices = 0;
	ID3D11Texture2D *world_tex = nullptr, *depth_tex = nullptr, *height_tex = nullptr;
	ID3D11Texture3D *noise_tex = nullptr;
	ID3D11ShaderResourceView *world_srv = nullptr, *height_srv = nullptr, *noise_srv = nullptr;
	ID3D11DepthStencilView *depth_dsv = nullptr;
	UINT sw = 0, sh = 0, ssamples = 0;
	DXGI_FORMAT sfmt = DXGI_FORMAT_UNKNOWN;
	MemLevel mem[kMemLevels]; // what has been seen around the live view, fine to coarse
	// the ground from the world's chunks (ground.h)
	ID3D11Texture2D *gnd_tex = nullptr, *gnd_hgt = nullptr, *gnd_page = nullptr;
	ID3D11ShaderResourceView *gnd_tex_srv = nullptr, *gnd_hgt_srv = nullptr, *gnd_page_srv = nullptr;
	ID3D11Buffer *gnd_vb = nullptr, *gnd_ib = nullptr, *gnd_inst = nullptr;
	ID3D11VertexShader *vs_ground = nullptr;
	ID3D11PixelShader *ps_ground = nullptr;
	ID3D11InputLayout *il_ground = nullptr;
	UINT gnd_idx = 0, gnd_leaves = 0;
	int gnd_slots = 0;
	bool ground_ready = false;
	// the world's track mask: the railway's strips from above, over the range of the models
	ID3D11Texture2D *wmask_tex = nullptr, *wmask_depth = nullptr;
	ID3D11RenderTargetView *wmask_rtv = nullptr;
	ID3D11ShaderResourceView *wmask_srv = nullptr;
	ID3D11DepthStencilView *wmask_dsv = nullptr;
	ID3D11VertexShader *vs_mask_world = nullptr;
	ID3D11PixelShader *ps_mask_world = nullptr;
	// ... and where on it anything of the railway stands at all, a texel for 8 x 8 of it (wnear_tex)
	ID3D11Texture2D *wnear_tex = nullptr;
	ID3D11RenderTargetView *wnear_rtv = nullptr;
	ID3D11ShaderResourceView *wnear_srv = nullptr;
	ID3D11PixelShader *ps_wnear = nullptr;
	// what is around the listener (for the sounds): one texel, read back a few frames later
	ID3D11Texture2D *env_tex = nullptr, *env_stage[3] = {};
	ID3D11RenderTargetView *env_rtv = nullptr;
	ID3D11PixelShader *ps_env_probe = nullptr;
	int env_next = 0, env_filled = 0;
	// the land as buildings and roads leave it: their footprints from above, then the nearest of them to every texel
	ID3D11Texture2D *tedit_tex[2] = {};
	ID3D11RenderTargetView *tedit_rtv[2] = {};
	ID3D11ShaderResourceView *tedit_srv[2] = {};
	ID3D11VertexShader *vs_pad_building = nullptr, *vs_pad_road = nullptr;
	ID3D11PixelShader *ps_pad = nullptr, *ps_edit_x = nullptr, *ps_edit_y = nullptr;
	// the map's colours as the land's own, and what grows and lies there, for a grid of colours (land_lut)
	ID3D11Texture2D *real_lut_tex = nullptr;
	ID3D11RenderTargetView *real_lut_rtv = nullptr;
	ID3D11ShaderResourceView *real_lut_srv = nullptr;
	ID3D11PixelShader *ps_real_lut = nullptr;
	float real_lut_for[2] = { -1.f, -1.f }; // the realism and the style it was drawn for (-1: not drawn)
	// labels standing upright: the label layer shrunk for reading back, and the signs drawn from it
	ID3D11Texture2D *lbl_small = nullptr;
	ID3D11RenderTargetView *lbl_small_rtv = nullptr;
	ID3D11Texture2D *lbl_stage[3] = {};
	UINT lbl_w = 0, lbl_h = 0;
	ID3D11PixelShader *ps_label_small = nullptr, *ps_label = nullptr;
	ID3D11VertexShader *vs_label = nullptr;
	ID3D11InputLayout *il_label = nullptr;
	ID3D11Buffer *lbl_inst = nullptr;
	// the tree field: one texel per cell of each ring of trees (position and size; colour and turn)
	ID3D11Texture2D *tree_field[2] = {};
	ID3D11RenderTargetView *tree_field_rtv[2] = {};
	ID3D11ShaderResourceView *tree_field_srv[2] = {};
	ID3D11PixelShader *ps_tree_field = nullptr;
	// the quick way (shader model 5): lists of the cells that have a tree, drawn indirectly
	ID3D11Buffer *tree_list[2] = {}, *tree_args = nullptr;
	ID3D11UnorderedAccessView *tree_list_uav[2] = {};
	ID3D11ShaderResourceView *tree_list_srv[2] = {};
	ID3D11PixelShader *ps_tree_list = nullptr;
	ID3D11VertexShader *vs_tree_list = nullptr;
	UINT tree_near_indices = 0;
	// read-back
	ID3D11Texture2D *staging = nullptr, *resolve = nullptr;
	UINT rw = 0, rh = 0;
	int rrows = 0; // (the rows of the image the mask looks at: the staging texture's height)
	DXGI_FORMAT rfmt = DXGI_FORMAT_UNKNOWN;
	bool resolve_needed = false;
	bool ready = false, failed = false, scene_ready = false;
} g;

// geometry only changes when the map view does; remember what it was built for
struct GeometryKey
{
	double Xc = 0, Yc = 0, s = 0, W = 0, H = 0, exag = 0;
	uint64_t dem_gen = 0;
	bool relief = false, valid = false;
	bool same(const GeometryKey &o) const { return valid && o.valid && Xc == o.Xc && Yc == o.Yc && s == o.s && W == o.W && H == o.H && exag == o.exag && relief == o.relief && dem_gen == o.dem_gen; }
} g_geometry;
float g_height_top = 0; // metres of elevation: the highest point of the height field

// The height field for the land's own shadows: its size steps by quarter octaves with the zoom
// and its grid is fixed to the world, so it is only made again when one of those changes (or
// the elevation does), and the shadows it gives do not crawl as the view moves.
struct FieldKey
{
	double ext = 0;
	int64_t i = 0, j = 0;
	uint64_t dem_gen = 0;
	bool relief = false, valid = false;
} g_field;
double g_field_x = 0, g_field_y = 0, g_field_ext = 1; // its middle on the map, its half size

void release_gpu_tiles();
std::vector<int32_t> g_name_have; // the stations whose names are in the picture of names, place by place
std::vector<uint8_t> g_board_pack;
uint64_t g_board_revision = 0;

void forget_memory()
{
	for (MemLevel &m : g.mem)
		m.region.valid = false;
}

// The cars drawn with models of their own this frame: an instance each, and the draws of them, each
// naming the buffers of a model's level in g.model_bufs. They go with those buffers (release_gfx) and
// are made anew for every picture (render_3d), whether or not it has trains: a draw left over from the
// picture before named buffers that were gone, or drew its cars where they had been.
std::vector<n3d::ModelInstance> g_model_inst;
struct ModelDraw { uint32_t buffers, first, count; };
std::vector<ModelDraw> g_model_draws;

void release_panel_gfx();
void release_pack();
void release_gfx()
{
	for (ShadowKeep &k : g_shadow_keep)
		k = ShadowKeep(); // (the kept maps go with their textures: a new texture at the same address is not them)
	release_pack();
	release_panel_gfx();
	g_gpu.release();
	safe_release(g.vs); safe_release(g.ps); safe_release(g.il); safe_release(g.vb);
	safe_release(g.bs); safe_release(g.bs_alpha); safe_release(g.bs_terrain); safe_release(g.bs_see); safe_release(g.rs); safe_release(g.rs_far);
	safe_release(g.dss_off); safe_release(g.dss_on);
	safe_release(g.vs_full); safe_release(g.vs_terrain);
	safe_release(g.ps_glow); safe_release(g.bs_screen); safe_release(g.ps_rain3d); safe_release(g.vs_rain3d);
	safe_release(g.vs_road); safe_release(g.vs_vehicle); safe_release(g.vs_tlight); safe_release(g.ps_road); safe_release(g.ps_vehicle); safe_release(g.ps_tlight);
	safe_release(g.il_road); safe_release(g.il_vehicle); safe_release(g.il_tlight); safe_release(g.rs_road);
	safe_release(g.veh_vb); safe_release(g.veh_ib); safe_release(g.tl_vb); safe_release(g.tl_ib); safe_release(g.veh_inst);
	safe_release(g.vs_boat); safe_release(g.vs_wake); safe_release(g.ps_boat); safe_release(g.ps_wake); safe_release(g.il_boat);
	safe_release(g.boat_vb); safe_release(g.boat_ib); safe_release(g.boat_inst); safe_release(g.wake_vb); safe_release(g.wake_ib);
	safe_release(g.depth_srv); safe_release(g.ao_srv); safe_release(g.ao_rtv); safe_release(g.ao_tex); safe_release(g.ps_ao); safe_release(g.ps_compose);
	g.post_samples = 0;
	safe_release(g.ps_sky); safe_release(g.ps_terrain); safe_release(g.ps_around); safe_release(g.ps_stamp); safe_release(g.ps_copy);
	safe_release(g.il_terrain); safe_release(g.vb_terrain); safe_release(g.ib_terrain); safe_release(g.vb_around); safe_release(g.ib_around);
	safe_release(g.cb_scene); safe_release(g.sampler); safe_release(g.sampler_mem); safe_release(g.sampler_noise); safe_release(g.sampler_height);
	safe_release(g.world_srv); safe_release(g.world_tex); safe_release(g.depth_dsv); safe_release(g.depth_tex);
	safe_release(g.height_srv); safe_release(g.height_tex); safe_release(g.noise_srv); safe_release(g.noise_tex);
	safe_release(g.vs_tree); safe_release(g.ps_tree); safe_release(g.il_tree); safe_release(g.vb_tree); safe_release(g.ib_tree);
	safe_release(g.ps_tree_shadow); safe_release(g.ps_tree_capture_depth); safe_release(g.leaf_srv);
	safe_release(g.mat_col_srv); safe_release(g.mat_nrm_srv); safe_release(g.room_srv); safe_release(g.mat_fac_srv); safe_release(g.sampler_mat);
	safe_release(g.av_vb); safe_release(g.av_ib); safe_release(g.cb_avatar); safe_release(g.cb_avatar_mat); safe_release(g.il_avatar);
	for (ID3D11ShaderResourceView *&t : g.av_tex)
		safe_release(t);
	g.av_tex.clear();
	safe_release(g.vs_avatar); safe_release(g.vs_avatar_outline); safe_release(g.ps_avatar); safe_release(g.ps_avatar_outline); safe_release(g.ps_avatar_shadow); safe_release(g.ps_avatar_solid);
	safe_release(g.bs_a2c); safe_release(g.rs_front);
	safe_release(g.slab_srv); safe_release(g.slab_tex);
	safe_release(g.vs_building); safe_release(g.vs_building_rail); safe_release(g.vs_lamp_pool); safe_release(g.vs_lamp_bulb); safe_release(g.ps_building); safe_release(g.ps_lamp);
	safe_release(g.il_building); safe_release(g.il_lamp); safe_release(g.cb_tile); safe_release(g.vb_corners); safe_release(g.bs_add); safe_release(g.dss_test);
	safe_release(g.vb_plamps); g.n_plamps = 0; safe_release(g.vs_plamp_map); safe_release(g.ps_plamp_map); safe_release(g.il_plamp); safe_release(g.bs_max);
	safe_release(g.plamp_srv); safe_release(g.plamp_rtv); safe_release(g.plamp_tex);
	release_gpu_tiles();
	safe_release(g.vs_mask); safe_release(g.vs_track); safe_release(g.ps_mask); safe_release(g.ps_track); safe_release(g.ps_track_ghost); safe_release(g.ps_track_plan); safe_release(g.vs_pad_track);
	safe_release(g.il_mask); safe_release(g.il_track); safe_release(g.vb_track); safe_release(g.ib_track); safe_release(g.vb_mask); safe_release(g.ib_mask);
	safe_release(g.vs_track_far); safe_release(g.ps_track_far); safe_release(g.il_far); safe_release(g.vb_far); safe_release(g.ib_far);
	safe_release(g.mask_srv); safe_release(g.mask_rtv); safe_release(g.mask_tex); safe_release(g.dss_behind);
	safe_release(g.mask_dsv); safe_release(g.mask_depth);
	safe_release(g.vs_car); safe_release(g.ps_car); safe_release(g.ps_car_glow); safe_release(g.il_car); safe_release(g.vb_car); safe_release(g.ib_car);
	safe_release(g.vs_model); safe_release(g.ps_model_glass); safe_release(g.il_model); safe_release(g.bs_glass); safe_release(g.vb_model_inst);
	safe_release(g.vs_amb_car); safe_release(g.vs_amb_boat); safe_release(g.il_amb_boat);
	for (int m = 0; m < n3d::kAmbModels; ++m)
		for (int l = 0; l < 3; ++l)
		{
			safe_release(g.amb_vb[m][l]);
			safe_release(g.amb_ib[m][l]);
			g.amb_count[m][l] = 0;
		}
	g.amb_tried = g.amb_ready = false;
	for (auto &mb : g.model_bufs) { safe_release(mb.vb); safe_release(mb.ib); safe_release(mb.tb); }
	g.model_bufs.clear();
	g.model_bufs_made = false;
	g.model_sent.clear();
	g.model_card_bytes = 0;
	g.models_on_card = g.models_said = 0;
	// (the models' textures go with the device too; what was unpacked and not yet sent is still good)
	safe_release(g.vs_model_tex); safe_release(g.ps_car_tex); safe_release(g.ps_model_glass_tex); safe_release(g.il_model_tex);
	for (ID3D11SamplerState *&s : g.sampler_model)
		safe_release(s);
	g.textures.clear([](ID3D11ShaderResourceView *v) { if (v != nullptr) v->Release(); });
	g.model_textures.clear();
	g_model_draws.clear(); // (they name the buffers just let go)
	g_model_inst.clear();
	for (int i = 0; i < kShadowMaps; ++i)
	{
		safe_release(g.shadow_srv[i]); safe_release(g.shadow_dsv[i]); safe_release(g.shadow_tex[i]);
		safe_release(g.shadow_still_dsv[i]); safe_release(g.shadow_still_tex[i]);
	}
	safe_release(g.rs_shadow); safe_release(g.rs_shadow_far); safe_release(g.sampler_shadow); safe_release(g.vb_car_mask);
	safe_release(g.rail_srv); safe_release(g.rail_rtv); safe_release(g.rail_tex); safe_release(g.rail_ms); safe_release(g.bs_rail); safe_release(g.ps_rail);
	safe_release(g.icon_srv); safe_release(g.icon_rtv); safe_release(g.icon_tex); safe_release(g.icon_ms);
	safe_release(g.label_srv); safe_release(g.label_rtv); safe_release(g.label_tex); safe_release(g.label_ms);
	safe_release(g.name_srv); safe_release(g.name_tex);
	g_board_pack.clear();
	safe_release(g.gnd_tex_srv); safe_release(g.gnd_tex); safe_release(g.gnd_hgt_srv); safe_release(g.gnd_hgt); safe_release(g.gnd_page_srv); safe_release(g.gnd_page);
	safe_release(g.gnd_vb); safe_release(g.gnd_ib); safe_release(g.gnd_inst); safe_release(g.vs_ground); safe_release(g.ps_ground); safe_release(g.il_ground);
	safe_release(g.wmask_srv); safe_release(g.wmask_rtv); safe_release(g.wmask_tex); safe_release(g.wmask_dsv); safe_release(g.wmask_depth);
	for (int i = 0; i < 2; ++i) { safe_release(g.tedit_srv[i]); safe_release(g.tedit_rtv[i]); safe_release(g.tedit_tex[i]); }
	safe_release(g.vs_pad_building); safe_release(g.vs_pad_road); safe_release(g.ps_pad); safe_release(g.ps_edit_x); safe_release(g.ps_edit_y);
	safe_release(g.real_lut_srv); safe_release(g.real_lut_rtv); safe_release(g.real_lut_tex); safe_release(g.ps_real_lut);
	safe_release(g.wnear_srv); safe_release(g.wnear_rtv); safe_release(g.wnear_tex); safe_release(g.ps_wnear);
	safe_release(g.env_rtv); safe_release(g.env_tex); safe_release(g.ps_env_probe);
	for (ID3D11Texture2D *&t : g.env_stage) safe_release(t);
	g.env_next = g.env_filled = 0;
	safe_release(g.vs_mask_world); safe_release(g.ps_mask_world);
	safe_release(g.lbl_small_rtv); safe_release(g.lbl_small);
	for (ID3D11Texture2D *&t : g.lbl_stage) safe_release(t);
	safe_release(g.ps_label_small); safe_release(g.ps_label); safe_release(g.vs_label); safe_release(g.il_label); safe_release(g.lbl_inst);
	for (int i = 0; i < 2; ++i)
	{
		safe_release(g.tree_field_srv[i]); safe_release(g.tree_field_rtv[i]); safe_release(g.tree_field[i]);
	}
	safe_release(g.ps_tree_field);
	for (int i = 0; i < 2; ++i)
	{
		safe_release(g.tree_list_uav[i]); safe_release(g.tree_list_srv[i]); safe_release(g.tree_list[i]);
	}
	safe_release(g.tree_args); safe_release(g.ps_tree_list); safe_release(g.vs_tree_list);
	g_name_have.clear();
	for (MemLevel &m : g.mem)
		for (int i = 0; i < 2; ++i)
		{
			safe_release(m.rtv[i]); safe_release(m.srv[i]); safe_release(m.tex[i]);
		}
	safe_release(g.staging); safe_release(g.resolve);
	g = Gfx();
	g_geometry.valid = false;
	g_field.valid = false;
}

const char kMarkerShader[] =
	"struct VSI { float2 p : POSITION; float4 c : COLOR; };\n"
	"struct VSO { float4 p : SV_Position; float4 c : COLOR; };\n"
	"VSO vs_main(VSI i) { VSO o; o.p = float4(i.p, 0.0, 1.0); o.c = i.c; return o; }\n"
	"float4 ps_main(VSO i) : SV_Target { return i.c; }\n";

typedef HRESULT(WINAPI *D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
D3DCompileFn g_compile = nullptr;
typedef HRESULT(WINAPI *D3DCreateBlobFn)(SIZE_T, ID3DBlob **);
D3DCreateBlobFn g_create_blob = nullptr;

// Compiled shaders kept on disk (nimby3d_shaders.bin next to the add-on), found by a hash of the
// source, the entry point, the target and the defines. Compiling every shader of the scene took
// about half a minute, all of it before the game's first picture; with the shaders kept it is a
// moment. A changed shader simply has a new hash and is compiled again; the file keeps only the
// shaders used in the last run.
struct ShaderCache
{
	bool loaded = false, dirty = false;
	std::unordered_map<uint64_t, std::vector<uint8_t>> code;
	std::unordered_set<uint64_t> used;
	int hits = 0, misses = 0;
	double compile_ms = 0;
};
ShaderCache g_shaders;

uint64_t fnv1a(const void *data, size_t n, uint64_t h = 1469598103934665603ull)
{
	const uint8_t *b = static_cast<const uint8_t *>(data);
	for (size_t i = 0; i < n; ++i)
		h = (h ^ b[i]) * 1099511628211ull;
	return h;
}

void shader_cache_path(wchar_t *path)
{
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_shaders.bin", g_dir);
}

void shader_cache_load()
{
	g_shaders.loaded = true;
	wchar_t path[MAX_PATH];
	shader_cache_path(path);
	FILE *f = _wfopen(path, L"rb");
	if (f == nullptr)
		return;
	char magic[4];
	uint32_t count = 0;
	if (fread(magic, 1, 4, f) == 4 && memcmp(magic, "N3DS", 4) == 0 && fread(&count, 4, 1, f) == 1 && count < 4096)
		for (uint32_t i = 0; i < count; ++i)
		{
			uint64_t key = 0;
			uint32_t size = 0;
			if (fread(&key, 8, 1, f) != 1 || fread(&size, 4, 1, f) != 1 || size > (16u << 20))
				break;
			std::vector<uint8_t> bytes(size);
			if (fread(bytes.data(), 1, size, f) != size)
				break;
			g_shaders.code[key] = std::move(bytes);
		}
	fclose(f);
}

void shader_cache_save()
{
	if (!g_shaders.dirty)
		return;
	g_shaders.dirty = false;
	wchar_t path[MAX_PATH], tmp[MAX_PATH];
	shader_cache_path(path);
	swprintf(tmp, MAX_PATH, L"%ls.tmp", path);
	FILE *f = _wfopen(tmp, L"wb");
	if (f == nullptr)
		return;
	uint32_t count = 0;
	for (uint64_t k : g_shaders.used)
		count += g_shaders.code.count(k) ? 1 : 0;
	bool ok = fwrite("N3DS", 1, 4, f) == 4 && fwrite(&count, 4, 1, f) == 1;
	for (uint64_t k : g_shaders.used)
	{
		const auto it = g_shaders.code.find(k);
		if (it == g_shaders.code.end())
			continue;
		const uint32_t size = uint32_t(it->second.size());
		ok = ok && fwrite(&k, 8, 1, f) == 1 && fwrite(&size, 4, 1, f) == 1 && fwrite(it->second.data(), 1, size, f) == size;
	}
	ok = fclose(f) == 0 && ok;
	if (ok)
		MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
	else
		DeleteFileW(tmp);
}

ID3DBlob *compile(const char *src, size_t len, const char *entry, const char *target, const D3D_SHADER_MACRO *defines = nullptr)
{
	if (!g_shaders.loaded)
		shader_cache_load();
	// the key: the source, the entry point, the target, the defines (and the compiler's flags, 0)
	uint64_t key = fnv1a(src, len);
	key = fnv1a(entry, strlen(entry) + 1, key);
	key = fnv1a(target, strlen(target) + 1, key);
	for (const D3D_SHADER_MACRO *d = defines; d != nullptr && d->Name != nullptr; ++d)
	{
		key = fnv1a(d->Name, strlen(d->Name) + 1, key);
		key = fnv1a(d->Definition ? d->Definition : "", strlen(d->Definition ? d->Definition : "") + 1, key);
	}
	const auto hit = g_shaders.code.find(key);
	if (hit != g_shaders.code.end() && g_create_blob != nullptr)
	{
		ID3DBlob *blob = nullptr;
		if (SUCCEEDED(g_create_blob(hit->second.size(), &blob)) && blob != nullptr)
		{
			memcpy(blob->GetBufferPointer(), hit->second.data(), hit->second.size());
			if (g_shaders.used.insert(key).second)
				g_shaders.dirty = g_shaders.dirty || g_shaders.used.size() != g_shaders.code.size();
			++g_shaders.hits;
			return blob;
		}
	}
	LARGE_INTEGER t0, t1, fq;
	QueryPerformanceCounter(&t0);
	ID3DBlob *code = nullptr, *err = nullptr;
	const HRESULT hr = g_compile(src, len, "nimby3d", defines, nullptr, entry, target, 0, 0, &code, &err);
	QueryPerformanceCounter(&t1);
	QueryPerformanceFrequency(&fq);
	g_shaders.compile_ms += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(fq.QuadPart);
	if (FAILED(hr))
	{
		logf("gfx: %s compile failed 0x%08lx %s", entry, hr, err ? static_cast<const char *>(err->GetBufferPointer()) : "");
		safe_release(code);
	}
	else if (code != nullptr)
	{
		const uint8_t *b = static_cast<const uint8_t *>(code->GetBufferPointer());
		g_shaders.code[key].assign(b, b + code->GetBufferSize());
		g_shaders.used.insert(key);
		g_shaders.dirty = true;
		++g_shaders.misses;
	}
	safe_release(err);
	return code;
}

bool make_ps(ID3D11Device *dev, const char *entry, ID3D11PixelShader **out)
{
	ID3DBlob *b = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, entry, "ps_4_0");
	const bool ok = b != nullptr && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, out));
	safe_release(b);
	return ok;
}

bool make_grid_buffers(ID3D11Device *dev, int nx, int ny, ID3D11Buffer **vb, ID3D11Buffer **ib, UINT *count)
{
	D3D11_BUFFER_DESC bd = {};
	bd.ByteWidth = UINT(sizeof(n3d::TerrainVertex) * (nx + 1) * (ny + 1));
	bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	std::vector<uint32_t> indices;
	n3d::build_grid_indices(nx, ny, indices);
	*count = UINT(indices.size());
	D3D11_BUFFER_DESC id = {};
	id.ByteWidth = UINT(indices.size() * sizeof(uint32_t));
	id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
	D3D11_SUBRESOURCE_DATA init = { indices.data(), 0, 0 };
	return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, vb)) && SUCCEEDED(dev->CreateBuffer(&id, &init, ib));
}

// The ground from the world's chunks: an array of chunk pictures, an array of terrain patches,
// the page table that says which is where, and one grid mesh drawn once per patch. Without
// them (too little memory) the land is drawn the old way.
bool create_ground(ID3D11Device *dev)
{
	ID3DBlob *vs_gnd = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_ground", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC gnd_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
	};
	bool ok = vs_gnd != nullptr && SUCCEEDED(dev->CreateVertexShader(vs_gnd->GetBufferPointer(), vs_gnd->GetBufferSize(), nullptr, &g.vs_ground)) &&
		SUCCEEDED(dev->CreateInputLayout(gnd_layout, 3, vs_gnd->GetBufferPointer(), vs_gnd->GetBufferSize(), &g.il_ground));
	safe_release(vs_gnd);
	ok = ok && make_ps(dev, "ps_ground", &g.ps_ground);
	// the grid: 33 x 33 points, and the skirt hung from each of its four edges
	{
		const int n = n3d::kGroundCells;
		std::vector<float> v;
		std::vector<uint16_t> idx;
		for (int j = 0; j <= n; ++j)
			for (int i = 0; i <= n; ++i)
				v.insert(v.end(), { float(i), float(j), 0.f });
		const auto at = [n](int i, int j) { return uint16_t(j * (n + 1) + i); };
		for (int j = 0; j < n; ++j)
			for (int i = 0; i < n; ++i)
				idx.insert(idx.end(), { at(i, j), at(i, j + 1), at(i + 1, j), at(i + 1, j), at(i, j + 1), at(i + 1, j + 1) });
		for (int side = 0; side < 4; ++side)
		{
			const uint16_t first = uint16_t(v.size() / 3);
			for (int k = 0; k <= n; ++k)
			{
				const int i = side == 0 ? k : (side == 1 ? k : (side == 2 ? 0 : n)), j = side == 0 ? 0 : (side == 1 ? n : k);
				v.insert(v.end(), { float(i), float(j), 1.f });
			}
			for (int k = 0; k < n; ++k)
			{
				const int i0 = side == 0 ? k : (side == 1 ? k : (side == 2 ? 0 : n)), j0 = side == 0 ? 0 : (side == 1 ? n : k);
				const int i1 = side <= 1 ? i0 + 1 : i0, j1 = side <= 1 ? j0 : j0 + 1;
				const uint16_t a = at(i0, j0), b = at(i1, j1), c = uint16_t(first + k), d = uint16_t(first + k + 1);
				idx.insert(idx.end(), { a, b, c, b, d, c });
			}
		}
		g.gnd_idx = UINT(idx.size());
		D3D11_BUFFER_DESC vd = {};
		vd.ByteWidth = UINT(v.size() * sizeof(float)); vd.Usage = D3D11_USAGE_IMMUTABLE; vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA vi = { v.data(), 0, 0 };
		D3D11_BUFFER_DESC id = {};
		id.ByteWidth = UINT(idx.size() * sizeof(uint16_t)); id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
		D3D11_SUBRESOURCE_DATA ii = { idx.data(), 0, 0 };
		ok = ok && SUCCEEDED(dev->CreateBuffer(&vd, &vi, &g.gnd_vb)) && SUCCEEDED(dev->CreateBuffer(&id, &ii, &g.gnd_ib));
	}
	D3D11_BUFFER_DESC ib = {};
	ib.ByteWidth = UINT(kGroundMaxLeaves * sizeof(n3d::GroundInstance)); ib.Usage = D3D11_USAGE_DYNAMIC; ib.BindFlags = D3D11_BIND_VERTEX_BUFFER; ib.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&ib, nullptr, &g.gnd_inst));
	// the pictures: as many as asked for, fewer if the card says no
	for (int slots = g_ground_slots; ok && slots >= 48 && g.gnd_tex == nullptr; slots = slots * 2 / 3)
	{
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = td.Height = n3d::kChunkSide; td.MipLevels = n3d::kChunkMips; td.ArraySize = UINT(slots); td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &g.gnd_tex)))
			g.gnd_slots = slots;
	}
	ok = ok && g.gnd_tex != nullptr && SUCCEEDED(dev->CreateShaderResourceView(g.gnd_tex, nullptr, &g.gnd_tex_srv));
	{
		D3D11_TEXTURE2D_DESC hd = {};
		hd.Width = hd.Height = n3d::kGroundHeightSide; hd.MipLevels = 1; hd.ArraySize = kGroundHeightSlots; hd.Format = DXGI_FORMAT_R32G32_FLOAT; hd.SampleDesc.Count = 1;
		hd.Usage = D3D11_USAGE_DEFAULT; hd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		ok = ok && SUCCEEDED(dev->CreateTexture2D(&hd, nullptr, &g.gnd_hgt)) && SUCCEEDED(dev->CreateShaderResourceView(g.gnd_hgt, nullptr, &g.gnd_hgt_srv));
		D3D11_TEXTURE2D_DESC pd = {};
		pd.Width = n3d::kGroundWindow; pd.Height = n3d::kGroundWindow * n3d::kGroundLevels; pd.MipLevels = 1; pd.ArraySize = 1; pd.Format = DXGI_FORMAT_R16G16_UINT; pd.SampleDesc.Count = 1;
		pd.Usage = D3D11_USAGE_DEFAULT; pd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		ok = ok && SUCCEEDED(dev->CreateTexture2D(&pd, nullptr, &g.gnd_page)) && SUCCEEDED(dev->CreateShaderResourceView(g.gnd_page, nullptr, &g.gnd_page_srv));
	}
	if (ok)
	{
		g_ground.init(g.gnd_slots, kGroundHeightSlots);
		g_ground_table_sent.clear();
	}
	logf("gfx: the ground from the world's chunks %s (%d pictures, %.0f MB)", ok ? "ready" : "could NOT be set up: the land is drawn from the game's picture",
		g.gnd_slots, double(g.gnd_slots) * double(n3d::chunk_mip_offset(n3d::kChunkMips)) / 1048576.0);
	return ok;
}

// The remembered patches (some 400 MB) are only needed where the land is drawn the old way:
// they are made the first time it is.
bool ensure_memory(ID3D11Device *dev)
{
	if (g.mem[0].tex[0] != nullptr)
		return g.mem[kMemLevels - 1].rtv[1] != nullptr;
	bool ok = true;
	for (int l = 0; l < kMemLevels && ok; ++l)
		for (int i = 0; i < 2 && ok; ++i)
		{
			D3D11_TEXTURE2D_DESC md = {};
			md.Width = md.Height = UINT(kMemSize[l]); md.MipLevels = 0; md.ArraySize = 1; md.Format = DXGI_FORMAT_R8G8B8A8_UNORM; md.SampleDesc.Count = 1;
			md.Usage = D3D11_USAGE_DEFAULT; md.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; md.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
			ok = SUCCEEDED(dev->CreateTexture2D(&md, nullptr, &g.mem[l].tex[i])) &&
				SUCCEEDED(dev->CreateShaderResourceView(g.mem[l].tex[i], nullptr, &g.mem[l].srv[i])) &&
				SUCCEEDED(dev->CreateRenderTargetView(g.mem[l].tex[i], nullptr, &g.mem[l].rtv[i]));
		}
	if (!ok)
		logf("gfx: the remembered patches could not be made: around the game's picture there is plain land");
	return ok;
}

bool create_scene(ID3D11Device *dev)
{
	ID3DBlob *vs_full = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_full", "vs_4_0");
	ID3DBlob *vs_ter = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_terrain", "vs_4_0");
	bool ok = vs_full && vs_ter;
	const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ok = ok && SUCCEEDED(dev->CreateVertexShader(vs_full->GetBufferPointer(), vs_full->GetBufferSize(), nullptr, &g.vs_full));
	ok = ok && SUCCEEDED(dev->CreateVertexShader(vs_ter->GetBufferPointer(), vs_ter->GetBufferSize(), nullptr, &g.vs_terrain));
	ok = ok && SUCCEEDED(dev->CreateInputLayout(layout, 3, vs_ter->GetBufferPointer(), vs_ter->GetBufferSize(), &g.il_terrain));
	safe_release(vs_full); safe_release(vs_ter);
	ok = ok && make_ps(dev, "ps_glow", &g.ps_glow) && make_ps(dev, "ps_rain3d", &g.ps_rain3d);
	if (ok)
	{
		ID3DBlob *vr = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_rain3d", "vs_4_0");
		ok = vr != nullptr && SUCCEEDED(dev->CreateVertexShader(vr->GetBufferPointer(), vr->GetBufferSize(), nullptr, &g.vs_rain3d));
		safe_release(vr);
	}
	{
		// roads, vehicles and traffic lights
		static_assert(sizeof(n3d::RoadVertex) == 32 && sizeof(n3d::LightInstance) == 12 && sizeof(n3d::CarModelVertex) == 28, "vertex layouts");
		ID3DBlob *vr = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_road", "vs_4_0");
		ID3DBlob *vv = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_vehicle", "vs_4_0");
		ID3DBlob *vt = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_tlight", "vs_4_0");
		const D3D11_INPUT_ELEMENT_DESC road_layout[] = {
			{ "POSITION", 0, DXGI_FORMAT_R16G16_SINT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 5, DXGI_FORMAT_R16G16_SINT, 0, 4, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R16G16B16A16_SINT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R16G16_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UINT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 3, DXGI_FORMAT_R16_SINT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 4, DXGI_FORMAT_R8G8_UINT, 0, 26, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 6, DXGI_FORMAT_R16_SINT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 7, DXGI_FORMAT_R8G8_UINT, 0, 30, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		};
		const D3D11_INPUT_ELEMENT_DESC veh_layout[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		};
		const D3D11_INPUT_ELEMENT_DESC tl_layout[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R16G16_SINT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R16G16_SINT, 1, 4, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UINT, 1, 8, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		};
		bool r = vr && vv && vt &&
			SUCCEEDED(dev->CreateVertexShader(vr->GetBufferPointer(), vr->GetBufferSize(), nullptr, &g.vs_road)) &&
			SUCCEEDED(dev->CreateInputLayout(road_layout, 9, vr->GetBufferPointer(), vr->GetBufferSize(), &g.il_road)) &&
			SUCCEEDED(dev->CreateVertexShader(vv->GetBufferPointer(), vv->GetBufferSize(), nullptr, &g.vs_vehicle)) &&
			SUCCEEDED(dev->CreateInputLayout(veh_layout, 7, vv->GetBufferPointer(), vv->GetBufferSize(), &g.il_vehicle)) &&
			SUCCEEDED(dev->CreateVertexShader(vt->GetBufferPointer(), vt->GetBufferSize(), nullptr, &g.vs_tlight)) &&
			SUCCEEDED(dev->CreateInputLayout(tl_layout, 6, vt->GetBufferPointer(), vt->GetBufferSize(), &g.il_tlight)) &&
			make_ps(dev, "ps_road", &g.ps_road) && make_ps(dev, "ps_vehicle", &g.ps_vehicle) && make_ps(dev, "ps_tlight", &g.ps_tlight);
		safe_release(vr); safe_release(vv); safe_release(vt);
		D3D11_RASTERIZER_DESC rr = {};
		rr.FillMode = D3D11_FILL_SOLID; rr.CullMode = D3D11_CULL_NONE; rr.DepthClipEnable = TRUE; rr.MultisampleEnable = TRUE;
		rr.DepthBias = -64; rr.SlopeScaledDepthBias = -1.5f;
		r = r && SUCCEEDED(dev->CreateRasterizerState(&rr, &g.rs_road));
		std::vector<n3d::CarModelVertex> mv;
		std::vector<uint16_t> mi;
		const auto upload = [&](ID3D11Buffer **vb, ID3D11Buffer **ib, UINT *count) {
			D3D11_BUFFER_DESC vd = {};
			vd.ByteWidth = UINT(mv.size() * sizeof(n3d::CarModelVertex)); vd.Usage = D3D11_USAGE_IMMUTABLE; vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA vi = { mv.data(), 0, 0 };
			D3D11_BUFFER_DESC id = {};
			id.ByteWidth = UINT(mi.size() * sizeof(uint16_t)); id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
			D3D11_SUBRESOURCE_DATA ii = { mi.data(), 0, 0 };
			*count = UINT(mi.size());
			return SUCCEEDED(dev->CreateBuffer(&vd, &vi, vb)) && SUCCEEDED(dev->CreateBuffer(&id, &ii, ib));
		};
		n3d::build_vehicle_mesh(mv, mi);
		r = r && upload(&g.veh_vb, &g.veh_ib, &g.veh_indices);
		n3d::build_light_mesh(mv, mi);
		r = r && upload(&g.tl_vb, &g.tl_ib, &g.tl_indices);
		D3D11_BUFFER_DESC ib = {};
		ib.ByteWidth = UINT(kMaxVehicles * 64); ib.Usage = D3D11_USAGE_DYNAMIC; ib.BindFlags = D3D11_BIND_VERTEX_BUFFER; ib.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		r = r && SUCCEEDED(dev->CreateBuffer(&ib, nullptr, &g.veh_inst));
		if (!r)
		{
			safe_release(g.vs_road); safe_release(g.vs_vehicle); safe_release(g.vs_tlight); safe_release(g.ps_road); safe_release(g.ps_vehicle); safe_release(g.ps_tlight);
			safe_release(g.il_road); safe_release(g.il_vehicle); safe_release(g.il_tlight); safe_release(g.rs_road);
			logf("gfx: roads, cars and traffic lights could NOT be set up");
		}
		// boats: four models in one buffer, the boats of a frame as instances; and a quad for the wakes
		static_assert(sizeof(n3d::BoatModelVertex) == 28, "boat vertex");
		ID3DBlob *vb_ = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_boat", "vs_4_0");
		ID3DBlob *vw_ = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_wake", "vs_4_0");
		const D3D11_INPUT_ELEMENT_DESC boat_layout[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		};
		bool bt = vb_ && vw_ && SUCCEEDED(dev->CreateVertexShader(vb_->GetBufferPointer(), vb_->GetBufferSize(), nullptr, &g.vs_boat)) &&
			SUCCEEDED(dev->CreateVertexShader(vw_->GetBufferPointer(), vw_->GetBufferSize(), nullptr, &g.vs_wake)) &&
			SUCCEEDED(dev->CreateInputLayout(boat_layout, 5, vb_->GetBufferPointer(), vb_->GetBufferSize(), &g.il_boat)) &&
			make_ps(dev, "ps_boat", &g.ps_boat) && make_ps(dev, "ps_wake", &g.ps_wake);
		safe_release(vb_); safe_release(vw_);
		{
			n3d::BoatMeshes bm;
			n3d::build_boat_meshes(bm);
			const n3d::BoatModelVertex quad[4] = { { 0, -1, 0, 0, 0, 1, 0 }, { 1, -1, 0, 0, 0, 1, 0 }, { 1, 1, 0, 0, 0, 1, 0 }, { 0, 1, 0, 0, 0, 1, 0 } };
			const uint16_t quad_idx[6] = { 0, 1, 2, 0, 2, 3 };
			const auto make = [&](ID3D11Buffer **buf, const void *data, size_t bytes, UINT bind) {
				D3D11_BUFFER_DESC d = {};
				d.ByteWidth = UINT(bytes); d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = bind;
				D3D11_SUBRESOURCE_DATA i = { data, 0, 0 };
				return SUCCEEDED(dev->CreateBuffer(&d, &i, buf));
			};
			bt = bt && make(&g.boat_vb, bm.v.data(), bm.v.size() * sizeof(n3d::BoatModelVertex), D3D11_BIND_VERTEX_BUFFER) &&
				make(&g.boat_ib, bm.idx.data(), bm.idx.size() * sizeof(uint16_t), D3D11_BIND_INDEX_BUFFER) &&
				make(&g.wake_vb, quad, sizeof(quad), D3D11_BIND_VERTEX_BUFFER) && make(&g.wake_ib, quad_idx, sizeof(quad_idx), D3D11_BIND_INDEX_BUFFER);
			for (int k = 0; k < 4; ++k) { g.boat_first[k] = bm.first[k]; g.boat_count[k] = bm.count[k]; }
			D3D11_BUFFER_DESC bi = {};
			bi.ByteWidth = UINT(kMaxBoats * 32); bi.Usage = D3D11_USAGE_DYNAMIC; bi.BindFlags = D3D11_BIND_VERTEX_BUFFER; bi.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			bt = bt && SUCCEEDED(dev->CreateBuffer(&bi, nullptr, &g.boat_inst));
		}
		if (!bt)
		{
			safe_release(g.vs_boat); safe_release(g.vs_wake); safe_release(g.ps_boat); safe_release(g.ps_wake); safe_release(g.il_boat);
			safe_release(g.boat_vb); safe_release(g.boat_ib); safe_release(g.boat_inst); safe_release(g.wake_vb); safe_release(g.wake_ib);
			logf("gfx: boats could NOT be set up");
		}
	}
	{
		// screen blend: 1 - (1 - dst)(1 - src) = dst + src (1 - dst)
		D3D11_BLEND_DESC sb2 = {};
		sb2.RenderTarget[0].BlendEnable = TRUE;
		sb2.RenderTarget[0].SrcBlend = D3D11_BLEND_INV_DEST_COLOR; sb2.RenderTarget[0].DestBlend = D3D11_BLEND_ONE; sb2.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		sb2.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; sb2.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; sb2.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		sb2.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		ok = ok && SUCCEEDED(dev->CreateBlendState(&sb2, &g.bs_screen));
	}
	ok = ok && make_ps(dev, "ps_sky", &g.ps_sky) && make_ps(dev, "ps_terrain", &g.ps_terrain) && make_ps(dev, "ps_around", &g.ps_around) &&
		make_ps(dev, "ps_stamp", &g.ps_stamp) && make_ps(dev, "ps_copy", &g.ps_copy) && make_ps(dev, "ps_rail", &g.ps_rail);
	{
		// premultiplied colour over what is there, coverage kept in the alpha channel
		D3D11_BLEND_DESC rb = {};
		rb.RenderTarget[0].BlendEnable = TRUE;
		rb.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; rb.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; rb.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		rb.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; rb.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; rb.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		rb.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		ok = ok && SUCCEEDED(dev->CreateBlendState(&rb, &g.bs_rail));
	}
	ok = ok && make_grid_buffers(dev, kGridX, kGridY, &g.vb_terrain, &g.ib_terrain, &g.terrain_indices);
	ok = ok && make_grid_buffers(dev, kAround, kAround, &g.vb_around, &g.ib_around, &g.around_indices);

	D3D11_BUFFER_DESC cd = {};
	cd.ByteWidth = sizeof(SceneConstants);
	cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cd, nullptr, &g.cb_scene));

	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_ANISOTROPIC; sd.MaxAnisotropy = 16;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g.sampler));
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER; // transparent outside a patch
	ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g.sampler_mem));
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.MaxAnisotropy = 1;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g.sampler_noise));
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g.sampler_height));

	D3D11_DEPTH_STENCIL_DESC dd = {};
	dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
	ok = ok && SUCCEEDED(dev->CreateDepthStencilState(&dd, &g.dss_on));

	D3D11_BLEND_DESC bl = {};
	bl.RenderTarget[0].BlendEnable = TRUE;
	bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ok = ok && SUCCEEDED(dev->CreateBlendState(&bl, &g.bs_alpha));
	{
		// the live image over the land around it: its colour blended by its border's alpha, and the ambient
		// share (ps_terrain's second output) blended into the picture's alpha the same way (ps_compose reads it)
		D3D11_BLEND_DESC tb = bl;
		tb.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC1_ALPHA;
		if (FAILED(dev->CreateBlendState(&tb, &g.bs_terrain)))
			g.bs_terrain = nullptr; // (bs_alpha then, as before)
	}
	{
		D3D11_BLEND_DESC sb = {};
		sb.RenderTarget[0].BlendEnable = TRUE;
		sb.RenderTarget[0].SrcBlend = D3D11_BLEND_BLEND_FACTOR; sb.RenderTarget[0].DestBlend = D3D11_BLEND_INV_BLEND_FACTOR; sb.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		sb.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; sb.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; sb.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		sb.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		ok = ok && SUCCEEDED(dev->CreateBlendState(&sb, &g.bs_see));
	}

	// surroundings are pushed slightly away so the live image wins where the two overlap
	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; rd.MultisampleEnable = TRUE;
	rd.DepthBias = 4096; rd.SlopeScaledDepthBias = 2.0f;
	ok = ok && SUCCEEDED(dev->CreateRasterizerState(&rd, &g.rs_far));

	for (int l = 0; l < kMemLevels; ++l)
		g.mem[l].region.span = kMemSpan[l];

	// noise volume for clouds and water
	std::vector<uint16_t> noise;
	n3d::build_noise_volume(kNoiseN, noise);
	D3D11_TEXTURE3D_DESC nd = {};
	nd.Width = nd.Height = nd.Depth = kNoiseN; nd.MipLevels = 1; nd.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
	nd.Usage = D3D11_USAGE_IMMUTABLE; nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA ninit = { noise.data(), UINT(kNoiseN * 8), UINT(kNoiseN * kNoiseN * 8) };
	ok = ok && SUCCEEDED(dev->CreateTexture3D(&nd, &ninit, &g.noise_tex)) && SUCCEEDED(dev->CreateShaderResourceView(g.noise_tex, nullptr, &g.noise_srv));

	// ground heights around the view, for sun shadows
	D3D11_TEXTURE2D_DESC hd = {};
	hd.Width = hd.Height = kHeightN; hd.MipLevels = 1; hd.ArraySize = 1; hd.Format = DXGI_FORMAT_R32_FLOAT; hd.SampleDesc.Count = 1;
	hd.Usage = D3D11_USAGE_DYNAMIC; hd.BindFlags = D3D11_BIND_SHADER_RESOURCE; hd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ok = ok && SUCCEEDED(dev->CreateTexture2D(&hd, nullptr, &g.height_tex)) && SUCCEEDED(dev->CreateShaderResourceView(g.height_tex, nullptr, &g.height_srv));
	hd.Width = kGridX + 1; hd.Height = kGridY + 1;
	ok = ok && SUCCEEDED(dev->CreateTexture2D(&hd, nullptr, &g.slab_tex)) && SUCCEEDED(dev->CreateShaderResourceView(g.slab_tex, nullptr, &g.slab_srv));

	// trees: one small mesh, drawn once per vegetated grid cell
	ID3DBlob *vs_tree = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_tree", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC tree_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 }, // (a branch card's place in the atlas)
	};
	ok = ok && make_ps(dev, "ps_tree_field", &g.ps_tree_field);
	for (int i = 0; i < 2 && ok; ++i)
	{
		D3D11_TEXTURE2D_DESC fd = {};
		fd.Width = kTreeField; fd.Height = kTreeField * (kTreeLevels + 1); fd.MipLevels = 1; fd.ArraySize = 1; fd.SampleDesc.Count = 1;
		fd.Format = i == 0 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
		fd.Usage = D3D11_USAGE_DEFAULT; fd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		ok = SUCCEEDED(dev->CreateTexture2D(&fd, nullptr, &g.tree_field[i])) && SUCCEEDED(dev->CreateRenderTargetView(g.tree_field[i], nullptr, &g.tree_field_rtv[i])) &&
			SUCCEEDED(dev->CreateShaderResourceView(g.tree_field[i], nullptr, &g.tree_field_srv[i]));
	}
	ok = ok && vs_tree != nullptr && SUCCEEDED(dev->CreateVertexShader(vs_tree->GetBufferPointer(), vs_tree->GetBufferSize(), nullptr, &g.vs_tree)) &&
		SUCCEEDED(dev->CreateInputLayout(tree_layout, 4, vs_tree->GetBufferPointer(), vs_tree->GetBufferSize(), &g.il_tree));
	safe_release(vs_tree);
	ok = ok && make_ps(dev, "ps_tree", &g.ps_tree);
	ok = ok && make_ps(dev, "ps_tree_shadow", &g.ps_tree_shadow);
	ok = ok && make_ps(dev, "ps_tree_capture_depth", &g.ps_tree_capture_depth);
	if (ok)
	{
		// the branch atlas, embedded (foliage_asset.h), with its mips made so that thin twigs and
		// needles do not vanish early (foliage_texture.h)
		n3d::iris::Image8 image;
		std::string error;
		if (!n3d::leaf_image(image, error))
		{
			logf("foliage: the branch atlas could not be read: %s", error.c_str());
			ok = false;
		}
		else
		{
			const std::vector<n3d::iris::Image8> mips = n3d::leaf_mips(image);
			std::vector<D3D11_SUBRESOURCE_DATA> init;
			for (const n3d::iris::Image8 &mip : mips)
				init.push_back({ mip.rgba.data(), UINT(mip.w * 4), 0 });
			D3D11_TEXTURE2D_DESC desc = {};
			desc.Width = UINT(image.w); desc.Height = UINT(image.h); desc.MipLevels = UINT(mips.size()); desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			ID3D11Texture2D *texture = nullptr;
			ok = SUCCEEDED(dev->CreateTexture2D(&desc, init.data(), &texture)) && SUCCEEDED(dev->CreateShaderResourceView(texture, nullptr, &g.leaf_srv));
			safe_release(texture);
			if (!ok)
				logf("foliage: no room on the card for the branch atlas");
		}
	}
	if (ok)
		make_texture_library(dev); // (without it the surfaces are plain, as before)
	if (ok)
		make_avatar(dev); // (without it the third person shows no one)
	std::vector<n3d::TreeVertex> tv;
	std::vector<uint16_t> ti;
	size_t near_idx = 0;
	n3d::build_tree_mesh(tv, ti, &near_idx);
	g.tree_indices = UINT(ti.size());
	g.tree_near_indices = UINT(near_idx);
	D3D11_BUFFER_DESC tvd = {};
	tvd.ByteWidth = UINT(tv.size() * sizeof(n3d::TreeVertex)); tvd.Usage = D3D11_USAGE_IMMUTABLE; tvd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	D3D11_SUBRESOURCE_DATA tvi = { tv.data(), 0, 0 };
	D3D11_BUFFER_DESC tid = {};
	tid.ByteWidth = UINT(ti.size() * sizeof(uint16_t)); tid.Usage = D3D11_USAGE_IMMUTABLE; tid.BindFlags = D3D11_BIND_INDEX_BUFFER;
	D3D11_SUBRESOURCE_DATA tii = { ti.data(), 0, 0 };
	ok = ok && SUCCEEDED(dev->CreateBuffer(&tvd, &tvi, &g.vb_tree)) && SUCCEEDED(dev->CreateBuffer(&tid, &tii, &g.ib_tree));
	if (ok && dev->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0)
	{
		// the quick way for the trees
		const D3D_SHADER_MACRO sm5[] = { { "TREES_SM5", "1" }, { nullptr, nullptr } };
		ID3DBlob *vsl = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_tree_list", "vs_5_0", sm5);
		ID3DBlob *psl = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "ps_tree_list", "ps_5_0", sm5);
		bool q = vsl && psl && SUCCEEDED(dev->CreateVertexShader(vsl->GetBufferPointer(), vsl->GetBufferSize(), nullptr, &g.vs_tree_list)) &&
			SUCCEEDED(dev->CreatePixelShader(psl->GetBufferPointer(), psl->GetBufferSize(), nullptr, &g.ps_tree_list));
		safe_release(vsl); safe_release(psl);
		const UINT max_trees = UINT(kTreeField * kTreeField * (kTreeLevels + 1));
		for (int i = 0; i < 2 && q; ++i)
		{
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = max_trees * 20; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride = 20;
			D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
			ud.Format = DXGI_FORMAT_UNKNOWN; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = max_trees; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
			D3D11_SHADER_RESOURCE_VIEW_DESC sd2 = {};
			sd2.Format = DXGI_FORMAT_UNKNOWN; sd2.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd2.Buffer.FirstElement = 0; sd2.Buffer.NumElements = max_trees;
			q = SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &g.tree_list[i])) && SUCCEEDED(dev->CreateUnorderedAccessView(g.tree_list[i], &ud, &g.tree_list_uav[i])) &&
				SUCCEEDED(dev->CreateShaderResourceView(g.tree_list[i], &sd2, &g.tree_list_srv[i]));
		}
		if (q)
		{
			D3D11_BUFFER_DESC ad = {};
			ad.ByteWidth = 10 * sizeof(UINT); ad.Usage = D3D11_USAGE_DEFAULT; ad.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
			q = SUCCEEDED(dev->CreateBuffer(&ad, nullptr, &g.tree_args));
		}
		if (!q)
		{
			for (int i = 0; i < 2; ++i)
			{
				safe_release(g.tree_list_uav[i]); safe_release(g.tree_list_srv[i]); safe_release(g.tree_list[i]);
			}
			safe_release(g.tree_args); safe_release(g.ps_tree_list); safe_release(g.vs_tree_list);
		}
		logf("gfx: trees %s", q ? "are listed on the card and drawn as many as there are" : "are drawn cell by cell (no shader model 5)");
	}

	// buildings (a mesh per map tile) and street lamps (an instance per lamp)
	ID3DBlob *vs_bld = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_building", "vs_4_0");
	{
		const D3D_SHADER_MACRO gpu_rail[] = { { "BLD_GPU_RAIL", "1" }, { nullptr, nullptr } };
		ID3DBlob *b = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_building", "vs_4_0", gpu_rail);
		if (b != nullptr)
		{
			dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g.vs_building_rail);
			b->Release();
		}
	}
	ID3DBlob *vs_pool = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_lamp_pool", "vs_4_0");
	ID3DBlob *vs_bulb = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_lamp_bulb", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC bld_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R16G16_SINT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R16G16_SINT, 0, 4, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R16G16_UINT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R8G8_SNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R8G8_UINT, 0, 14, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 3, DXGI_FORMAT_R16G16_UINT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	const D3D11_INPUT_ELEMENT_DESC lamp_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R16G16_SINT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R8G8_UINT, 1, 4, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
	};
	ok = ok && vs_bld && vs_pool && vs_bulb &&
		SUCCEEDED(dev->CreateVertexShader(vs_bld->GetBufferPointer(), vs_bld->GetBufferSize(), nullptr, &g.vs_building)) &&
		SUCCEEDED(dev->CreateInputLayout(bld_layout, 7, vs_bld->GetBufferPointer(), vs_bld->GetBufferSize(), &g.il_building)) &&
		SUCCEEDED(dev->CreateVertexShader(vs_pool->GetBufferPointer(), vs_pool->GetBufferSize(), nullptr, &g.vs_lamp_pool)) &&
		SUCCEEDED(dev->CreateVertexShader(vs_bulb->GetBufferPointer(), vs_bulb->GetBufferSize(), nullptr, &g.vs_lamp_bulb)) &&
		SUCCEEDED(dev->CreateInputLayout(lamp_layout, 3, vs_pool->GetBufferPointer(), vs_pool->GetBufferSize(), &g.il_lamp));
	safe_release(vs_bld); safe_release(vs_pool); safe_release(vs_bulb);
	ok = ok && make_ps(dev, "ps_building", &g.ps_building) && make_ps(dev, "ps_lamp", &g.ps_lamp);
	D3D11_BUFFER_DESC tcd = {};
	tcd.ByteWidth = sizeof(float) * 12; tcd.Usage = D3D11_USAGE_DEFAULT; tcd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&tcd, nullptr, &g.cb_tile));
	const float corners[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	D3D11_BUFFER_DESC cvd = {};
	cvd.ByteWidth = sizeof(corners); cvd.Usage = D3D11_USAGE_IMMUTABLE; cvd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	D3D11_SUBRESOURCE_DATA cvi = { corners, 0, 0 };
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cvd, &cvi, &g.vb_corners));
	D3D11_BLEND_DESC add = {};
	add.RenderTarget[0].BlendEnable = TRUE;
	add.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; add.RenderTarget[0].DestBlend = D3D11_BLEND_ONE; add.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	add.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; add.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; add.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	add.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ok = ok && SUCCEEDED(dev->CreateBlendState(&add, &g.bs_add));
	D3D11_DEPTH_STENCIL_DESC tdd = {};
	tdd.DepthEnable = TRUE; tdd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; tdd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
	ok = ok && SUCCEEDED(dev->CreateDepthStencilState(&tdd, &g.dss_test));

	// the railway: mask strips, the model, tunnel ribbons, far ribbons
	ID3DBlob *vs_msk = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_mask", "vs_4_0");
	ID3DBlob *vs_trk = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_track", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC mask_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	const D3D11_INPUT_ELEMENT_DESC track_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ID3DBlob *vs_far = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_track_far", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC far_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ok = ok && vs_far && SUCCEEDED(dev->CreateVertexShader(vs_far->GetBufferPointer(), vs_far->GetBufferSize(), nullptr, &g.vs_track_far)) &&
		SUCCEEDED(dev->CreateInputLayout(far_layout, 3, vs_far->GetBufferPointer(), vs_far->GetBufferSize(), &g.il_far)) && make_ps(dev, "ps_track_far", &g.ps_track_far);
	safe_release(vs_far);
	ok = ok && vs_msk && vs_trk &&
		SUCCEEDED(dev->CreateVertexShader(vs_msk->GetBufferPointer(), vs_msk->GetBufferSize(), nullptr, &g.vs_mask)) &&
		SUCCEEDED(dev->CreateInputLayout(mask_layout, 4, vs_msk->GetBufferPointer(), vs_msk->GetBufferSize(), &g.il_mask)) &&
		SUCCEEDED(dev->CreateVertexShader(vs_trk->GetBufferPointer(), vs_trk->GetBufferSize(), nullptr, &g.vs_track)) &&
		SUCCEEDED(dev->CreateInputLayout(track_layout, 5, vs_trk->GetBufferPointer(), vs_trk->GetBufferSize(), &g.il_track));
	safe_release(vs_msk); safe_release(vs_trk);
	ok = ok && make_ps(dev, "ps_mask", &g.ps_mask) && make_ps(dev, "ps_track", &g.ps_track) && make_ps(dev, "ps_track_ghost", &g.ps_track_ghost);
	if (ok)
	{
		make_ps(dev, "ps_track_plan", &g.ps_track_plan); // (planned track drawn only if it compiles)
		// the platforms' lamps' light from above: a disc about each (the lamp an instance: a track vertex)
		if (ID3DBlob *vpl = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_plamp_map", "vs_4_0"))
		{
			const D3D11_INPUT_ELEMENT_DESC plamp_layout[] = {
				{ "CORNER", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
				{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
				{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 8, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
				{ "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
				{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, 24, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
				{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT, 1, 36, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			};
			D3D11_BLEND_DESC mx = {};
			mx.RenderTarget[0].BlendEnable = TRUE;
			mx.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; mx.RenderTarget[0].DestBlend = D3D11_BLEND_ONE; mx.RenderTarget[0].BlendOp = D3D11_BLEND_OP_MAX;
			mx.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; mx.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; mx.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_MAX;
			mx.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			D3D11_TEXTURE2D_DESC pd = {};
			pd.Width = pd.Height = kPlampMap; pd.MipLevels = 1; pd.ArraySize = 1; pd.Format = DXGI_FORMAT_R16G16_FLOAT;
			pd.SampleDesc.Count = 1; pd.Usage = D3D11_USAGE_DEFAULT; pd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			const bool made = SUCCEEDED(dev->CreateVertexShader(vpl->GetBufferPointer(), vpl->GetBufferSize(), nullptr, &g.vs_plamp_map)) &&
				SUCCEEDED(dev->CreateInputLayout(plamp_layout, 6, vpl->GetBufferPointer(), vpl->GetBufferSize(), &g.il_plamp)) &&
				make_ps(dev, "ps_plamp_map", &g.ps_plamp_map) && SUCCEEDED(dev->CreateBlendState(&mx, &g.bs_max)) &&
				SUCCEEDED(dev->CreateTexture2D(&pd, nullptr, &g.plamp_tex)) && SUCCEEDED(dev->CreateRenderTargetView(g.plamp_tex, nullptr, &g.plamp_rtv)) &&
				SUCCEEDED(dev->CreateShaderResourceView(g.plamp_tex, nullptr, &g.plamp_srv));
			vpl->Release();
			if (!made)
			{
				safe_release(g.vs_plamp_map); safe_release(g.ps_plamp_map); safe_release(g.il_plamp); safe_release(g.bs_max);
				safe_release(g.plamp_srv); safe_release(g.plamp_rtv); safe_release(g.plamp_tex);
				logf("platform lamps: their light could not be made; the platforms stay dark after dark");
			}
		}
		// the railway's beds into the engineered land (its input is the track's vertex: il_track)
		if (ID3DBlob *vpt = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_pad_track", "vs_4_0"))
		{
			if (FAILED(dev->CreateVertexShader(vpt->GetBufferPointer(), vpt->GetBufferSize(), nullptr, &g.vs_pad_track)))
				g.vs_pad_track = nullptr;
			vpt->Release();
		}
	}
	D3D11_DEPTH_STENCIL_DESC bdd = {};
	bdd.DepthEnable = TRUE; bdd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; bdd.DepthFunc = D3D11_COMPARISON_GREATER;
	ok = ok && SUCCEEDED(dev->CreateDepthStencilState(&bdd, &g.dss_behind));

	// train cars: rebuilt every frame from the game's sprites
	ID3DBlob *vs_car = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_car", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC car_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	ok = ok && vs_car && SUCCEEDED(dev->CreateVertexShader(vs_car->GetBufferPointer(), vs_car->GetBufferSize(), nullptr, &g.vs_car)) &&
		SUCCEEDED(dev->CreateInputLayout(car_layout, 6, vs_car->GetBufferPointer(), vs_car->GetBufferSize(), &g.il_car));
	safe_release(vs_car);
	ok = ok && make_ps(dev, "ps_car", &g.ps_car) && make_ps(dev, "ps_car_glow", &g.ps_car_glow);
	D3D11_BUFFER_DESC cvb = {};
	cvb.ByteWidth = UINT(kCarBufferVertices * sizeof(n3d::CarVertex)); cvb.Usage = D3D11_USAGE_DYNAMIC; cvb.BindFlags = D3D11_BIND_VERTEX_BUFFER; cvb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	D3D11_BUFFER_DESC cib = {};
	cib.ByteWidth = UINT(kCarBufferIndices * sizeof(uint32_t)); cib.Usage = D3D11_USAGE_DYNAMIC; cib.BindFlags = D3D11_BIND_INDEX_BUFFER; cib.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cvb, nullptr, &g.vb_car)) && SUCCEEDED(dev->CreateBuffer(&cib, nullptr, &g.ib_car));
	D3D11_BUFFER_DESC cmb = {};
	cmb.ByteWidth = UINT(kDrawCars * 6 * sizeof(n3d::MaskVertex)); cmb.Usage = D3D11_USAGE_DYNAMIC; cmb.BindFlags = D3D11_BIND_VERTEX_BUFFER; cmb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cmb, nullptr, &g.vb_car_mask));
	// vehicles with models of their own: one vertex shader for all, instanced (a car a model can
	// not be drawn for keeps the generic one)
	{
		ID3DBlob *vm = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_model", "vs_4_0");
		const D3D11_INPUT_ELEMENT_DESC model_layout[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		};
		// glass: over what is behind it by its own opacity; the picture's alpha (the share of the
		// light ambient occlusion takes from) is left as what is behind the glass made it
		D3D11_BLEND_DESC gb = {};
		gb.RenderTarget[0].BlendEnable = TRUE;
		gb.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; gb.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; gb.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		gb.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; gb.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; gb.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		gb.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		D3D11_BUFFER_DESC ivb = {};
		ivb.ByteWidth = UINT(kDrawCars * sizeof(n3d::ModelInstance)); ivb.Usage = D3D11_USAGE_DYNAMIC; ivb.BindFlags = D3D11_BIND_VERTEX_BUFFER; ivb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		const bool mok = vm != nullptr && SUCCEEDED(dev->CreateVertexShader(vm->GetBufferPointer(), vm->GetBufferSize(), nullptr, &g.vs_model)) &&
			SUCCEEDED(dev->CreateInputLayout(model_layout, UINT(sizeof(model_layout) / sizeof(model_layout[0])), vm->GetBufferPointer(), vm->GetBufferSize(), &g.il_model)) && make_ps(dev, "ps_model_glass", &g.ps_model_glass) &&
			SUCCEEDED(dev->CreateBlendState(&gb, &g.bs_glass)) && SUCCEEDED(dev->CreateBuffer(&ivb, nullptr, &g.vb_model_inst));
		safe_release(vm);
		g_gfx_own_models = mok ? 1 : 0;
		if (!mok)
		{
			safe_release(g.vs_model); safe_release(g.ps_model_glass); safe_release(g.il_model); safe_release(g.bs_glass); safe_release(g.vb_model_inst);
			logf("gfx: vehicles' own models cannot be drawn on this card: every car is the generic model");
		}
		// The same for the materials that have textures (model_textures.h): the vertices' places on the
		// texture come in a third buffer, the texture in t35 with a sampler for the way it is laid on in s6.
		// Without any of this the models are drawn all the same, in their plain colours.
		if (mok)
		{
			ID3DBlob *vt = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_model_tex", "vs_4_0");
			const size_t plain = sizeof(model_layout) / sizeof(model_layout[0]);
			D3D11_INPUT_ELEMENT_DESC tex_layout[plain + 2];
			memcpy(tex_layout, model_layout, sizeof(model_layout));
			tex_layout[plain] = { "TEXCOORD", 6, DXGI_FORMAT_R32G32_FLOAT, 2, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
			tex_layout[plain + 1] = { "COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 };
			bool tok = vt != nullptr && SUCCEEDED(dev->CreateVertexShader(vt->GetBufferPointer(), vt->GetBufferSize(), nullptr, &g.vs_model_tex)) &&
				SUCCEEDED(dev->CreateInputLayout(tex_layout, UINT(plain + 2), vt->GetBufferPointer(), vt->GetBufferSize(), &g.il_model_tex)) &&
				make_ps(dev, "ps_car_tex", &g.ps_car_tex) && make_ps(dev, "ps_model_glass_tex", &g.ps_model_glass_tex);
			safe_release(vt);
			const D3D11_TEXTURE_ADDRESS_MODE ways[n3d::texture_wrap::kinds] = { D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_MIRROR };
			for (int k = 0; k < 9 && tok; ++k)
			{
				D3D11_SAMPLER_DESC sd = {};
				sd.Filter = D3D11_FILTER_ANISOTROPIC;
				sd.MaxAnisotropy = 8;
				sd.AddressU = ways[k / 3];
				sd.AddressV = ways[k % 3];
				sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
				sd.MaxLOD = D3D11_FLOAT32_MAX;
				tok = SUCCEEDED(dev->CreateSamplerState(&sd, &g.sampler_model[k]));
			}
			if (!tok)
			{
				safe_release(g.vs_model_tex); safe_release(g.ps_car_tex); safe_release(g.ps_model_glass_tex); safe_release(g.il_model_tex);
				for (ID3D11SamplerState *&s : g.sampler_model)
					safe_release(s);
				logf("gfx: the textures of vehicles' own models cannot be drawn on this card: the models are drawn in their plain colours");
			}
		}
	}

	// Shadow maps. Without them the scene is still drawn, with the land's own shadows only.
	{
		bool sh = true;
		for (int i = 0; i < kShadowMaps && sh; ++i)
		{
			D3D11_TEXTURE2D_DESC sd = {};
			sd.Width = sd.Height = kShadowSize[i]; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_R32_TYPELESS; sd.SampleDesc.Count = 1;
			sd.Usage = D3D11_USAGE_DEFAULT; sd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
			D3D11_DEPTH_STENCIL_VIEW_DESC dv = {};
			dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
			D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
			sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
			sh = SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &g.shadow_tex[i])) && SUCCEEDED(dev->CreateDepthStencilView(g.shadow_tex[i], &dv, &g.shadow_dsv[i])) &&
				SUCCEEDED(dev->CreateShaderResourceView(g.shadow_tex[i], &sv, &g.shadow_srv[i]));
			// (without the kept copy every map is drawn whole every frame, as before)
			sd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
			if (sh && (FAILED(dev->CreateTexture2D(&sd, nullptr, &g.shadow_still_tex[i])) || FAILED(dev->CreateDepthStencilView(g.shadow_still_tex[i], &dv, &g.shadow_still_dsv[i]))))
			{
				safe_release(g.shadow_still_dsv[i]); safe_release(g.shadow_still_tex[i]);
			}
		}
		// drawn from the sun's side with a bias that grows with the slope; nothing is clipped for being too near the sun
		D3D11_RASTERIZER_DESC sr = {};
		sr.FillMode = D3D11_FILL_SOLID; sr.CullMode = D3D11_CULL_NONE; sr.DepthClipEnable = FALSE; sr.DepthBias = 64; sr.SlopeScaledDepthBias = 2.0f;
		sh = sh && SUCCEEDED(dev->CreateRasterizerState(&sr, &g.rs_shadow));
		sr.DepthBias = 4000; sr.SlopeScaledDepthBias = 4.0f;
		sh = sh && SUCCEEDED(dev->CreateRasterizerState(&sr, &g.rs_shadow_far));
		D3D11_SAMPLER_DESC cs = {};
		cs.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; cs.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
		cs.AddressU = cs.AddressV = cs.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
		cs.BorderColor[0] = cs.BorderColor[1] = cs.BorderColor[2] = cs.BorderColor[3] = 1.0f;
		cs.MaxLOD = D3D11_FLOAT32_MAX;
		sh = sh && SUCCEEDED(dev->CreateSamplerState(&cs, &g.sampler_shadow));
		g.shadows_ready = sh;
		if (!sh)
			logf("gfx: shadow maps could not be made; buildings and trains will throw no shadows");
	}
	if (ok)
		g.ground_ready = create_ground(dev);
	if (ok)
	{
		// the world's track mask: 2048 x 2048, half floats, with a depth buffer for "nearest strip wins"
		ID3DBlob *vs_mw = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_mask_world", "vs_4_0");
		bool wm = vs_mw != nullptr && SUCCEEDED(dev->CreateVertexShader(vs_mw->GetBufferPointer(), vs_mw->GetBufferSize(), nullptr, &g.vs_mask_world)) && make_ps(dev, "ps_mask_world", &g.ps_mask_world);
		safe_release(vs_mw);
		D3D11_TEXTURE2D_DESC wd = {};
		wd.Width = wd.Height = kWorldMaskSize; wd.MipLevels = 1; wd.ArraySize = 1; wd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; wd.SampleDesc.Count = 1;
		wd.Usage = D3D11_USAGE_DEFAULT; wd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		wm = wm && SUCCEEDED(dev->CreateTexture2D(&wd, nullptr, &g.wmask_tex)) && SUCCEEDED(dev->CreateRenderTargetView(g.wmask_tex, nullptr, &g.wmask_rtv)) &&
			SUCCEEDED(dev->CreateShaderResourceView(g.wmask_tex, nullptr, &g.wmask_srv));
		wd.Format = DXGI_FORMAT_D16_UNORM; wd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		wm = wm && SUCCEEDED(dev->CreateTexture2D(&wd, nullptr, &g.wmask_depth)) && SUCCEEDED(dev->CreateDepthStencilView(g.wmask_depth, nullptr, &g.wmask_dsv));
		if (!wm)
		{
			safe_release(g.wmask_srv); safe_release(g.wmask_rtv); safe_release(g.wmask_tex); safe_release(g.wmask_dsv); safe_release(g.wmask_depth);
			logf("gfx: the world's track mask could not be made: buildings make room for tracks on the game's picture only");
		}
		else
		{
			D3D11_TEXTURE2D_DESC nd = {};
			nd.Width = nd.Height = kWorldMaskSize / 8; nd.MipLevels = 1; nd.ArraySize = 1; nd.Format = DXGI_FORMAT_R8_UNORM; nd.SampleDesc.Count = 1;
			nd.Usage = D3D11_USAGE_DEFAULT; nd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			if (!(make_ps(dev, "ps_wnear", &g.ps_wnear) && SUCCEEDED(dev->CreateTexture2D(&nd, nullptr, &g.wnear_tex)) &&
				SUCCEEDED(dev->CreateRenderTargetView(g.wnear_tex, nullptr, &g.wnear_rtv)) && SUCCEEDED(dev->CreateShaderResourceView(g.wnear_tex, nullptr, &g.wnear_srv))))
			{
				safe_release(g.wnear_srv); safe_release(g.wnear_rtv); safe_release(g.wnear_tex); safe_release(g.ps_wnear);
			}
		}
		{
			// the levelled land: two targets of float pairs, one drawn into and one for the passes between
			ID3DBlob *vpb = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_pad_building", "vs_4_0");
			ID3DBlob *vpr = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_pad_road", "vs_4_0");
			bool te = vpb != nullptr && vpr != nullptr && SUCCEEDED(dev->CreateVertexShader(vpb->GetBufferPointer(), vpb->GetBufferSize(), nullptr, &g.vs_pad_building)) &&
				SUCCEEDED(dev->CreateVertexShader(vpr->GetBufferPointer(), vpr->GetBufferSize(), nullptr, &g.vs_pad_road)) &&
				make_ps(dev, "ps_pad", &g.ps_pad) && make_ps(dev, "ps_edit_x", &g.ps_edit_x) && make_ps(dev, "ps_edit_y", &g.ps_edit_y);
			safe_release(vpb); safe_release(vpr);
			D3D11_TEXTURE2D_DESC ed = {};
			ed.Width = ed.Height = kEditSize; ed.MipLevels = 1; ed.ArraySize = 1; ed.Format = DXGI_FORMAT_R32G32_FLOAT; ed.SampleDesc.Count = 1;
			ed.Usage = D3D11_USAGE_DEFAULT; ed.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			for (int i = 0; i < 2; ++i)
				te = te && SUCCEEDED(dev->CreateTexture2D(&ed, nullptr, &g.tedit_tex[i])) && SUCCEEDED(dev->CreateRenderTargetView(g.tedit_tex[i], nullptr, &g.tedit_rtv[i])) &&
					SUCCEEDED(dev->CreateShaderResourceView(g.tedit_tex[i], nullptr, &g.tedit_srv[i]));
			if (!te)
			{
				for (int i = 0; i < 2; ++i) { safe_release(g.tedit_srv[i]); safe_release(g.tedit_rtv[i]); safe_release(g.tedit_tex[i]); }
				safe_release(g.vs_pad_building); safe_release(g.vs_pad_road); safe_release(g.ps_pad); safe_release(g.ps_edit_x); safe_release(g.ps_edit_y);
				logf("gfx: the levelled land could not be set up: buildings and roads stand on the land as it is");
			}
			// what is around the listener: a texel to draw into and three to read it back from
			{
				D3D11_TEXTURE2D_DESC ed1 = {};
				ed1.Width = ed1.Height = 1; ed1.MipLevels = 1; ed1.ArraySize = 1; ed1.Format = DXGI_FORMAT_R8G8B8A8_UNORM; ed1.SampleDesc.Count = 1;
				ed1.Usage = D3D11_USAGE_DEFAULT; ed1.BindFlags = D3D11_BIND_RENDER_TARGET;
				bool env = make_ps(dev, "ps_env_probe", &g.ps_env_probe) && SUCCEEDED(dev->CreateTexture2D(&ed1, nullptr, &g.env_tex)) &&
					SUCCEEDED(dev->CreateRenderTargetView(g.env_tex, nullptr, &g.env_rtv));
				ed1.Usage = D3D11_USAGE_STAGING; ed1.BindFlags = 0; ed1.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				for (ID3D11Texture2D *&t : g.env_stage)
					env = env && SUCCEEDED(dev->CreateTexture2D(&ed1, nullptr, &t));
				if (!env)
				{
					safe_release(g.env_rtv); safe_release(g.env_tex); safe_release(g.ps_env_probe);
					for (ID3D11Texture2D *&t : g.env_stage) safe_release(t);
				}
			}
			// the table of the land's own colours: 64 slices of 64 x 64 side by side, and below them
			// the same for what grows and lies there
			g.real_lut_for[0] = g.real_lut_for[1] = -1.f;
			D3D11_TEXTURE2D_DESC ld = {};
			ld.Width = 4096; ld.Height = 192; ld.MipLevels = 1; ld.ArraySize = 1; ld.Format = DXGI_FORMAT_R8G8B8A8_UNORM; ld.SampleDesc.Count = 1;
			ld.Usage = D3D11_USAGE_DEFAULT; ld.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			const bool lut = make_ps(dev, "ps_real_lut", &g.ps_real_lut) && SUCCEEDED(dev->CreateTexture2D(&ld, nullptr, &g.real_lut_tex)) &&
				SUCCEEDED(dev->CreateRenderTargetView(g.real_lut_tex, nullptr, &g.real_lut_rtv)) && SUCCEEDED(dev->CreateShaderResourceView(g.real_lut_tex, nullptr, &g.real_lut_srv));
			if (!lut)
			{
				safe_release(g.real_lut_srv); safe_release(g.real_lut_rtv); safe_release(g.real_lut_tex); safe_release(g.ps_real_lut);
				logf("gfx: the table of the land's colours could not be made: each spot is worked out on its own, and edges between covers stay sharp");
			}
		}
		// labels standing upright
		ID3DBlob *vs_lb = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_label", "vs_4_0");
		const D3D11_INPUT_ELEMENT_DESC lbl_layout[] = {
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
			{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		};
		bool lb = vs_lb != nullptr && SUCCEEDED(dev->CreateVertexShader(vs_lb->GetBufferPointer(), vs_lb->GetBufferSize(), nullptr, &g.vs_label)) &&
			SUCCEEDED(dev->CreateInputLayout(lbl_layout, 2, vs_lb->GetBufferPointer(), vs_lb->GetBufferSize(), &g.il_label)) &&
			make_ps(dev, "ps_label", &g.ps_label) && make_ps(dev, "ps_label_small", &g.ps_label_small);
		safe_release(vs_lb);
		D3D11_BUFFER_DESC lbd = {};
		lbd.ByteWidth = UINT(kUprightMax * 8 * sizeof(float)); lbd.Usage = D3D11_USAGE_DYNAMIC; lbd.BindFlags = D3D11_BIND_VERTEX_BUFFER; lbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		lb = lb && SUCCEEDED(dev->CreateBuffer(&lbd, nullptr, &g.lbl_inst));
		if (!lb)
		{
			safe_release(g.vs_label); safe_release(g.il_label); safe_release(g.ps_label); safe_release(g.ps_label_small); safe_release(g.lbl_inst);
			logf("gfx: labels cannot stand upright: they lie on the ground");
		}
	}
	return ok;
}

bool ensure_gfx(ID3D11Device *dev)
{
	if (g.dev == dev && (g.ready || g.failed))
		return g.ready;
	release_gfx();
	g.dev = dev;
	g.failed = true;

	if (g_compile == nullptr)
	{
		HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
		g_compile = compiler ? reinterpret_cast<D3DCompileFn>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
		g_create_blob = compiler ? reinterpret_cast<D3DCreateBlobFn>(GetProcAddress(compiler, "D3DCreateBlob")) : nullptr;
	}
	if (g_compile == nullptr)
	{
		logf("gfx: d3dcompiler_47.dll not available");
		return false;
	}
	ID3DBlob *vsb = compile(kMarkerShader, sizeof(kMarkerShader) - 1, "vs_main", "vs_4_0");
	ID3DBlob *psb = compile(kMarkerShader, sizeof(kMarkerShader) - 1, "ps_main", "ps_4_0");
	if (vsb == nullptr || psb == nullptr)
	{
		safe_release(vsb); safe_release(psb);
		return false;
	}
	const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	bool ok = SUCCEEDED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g.vs));
	ok = ok && SUCCEEDED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g.ps));
	ok = ok && SUCCEEDED(dev->CreateInputLayout(layout, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g.il));
	safe_release(vsb); safe_release(psb);

	D3D11_BUFFER_DESC bd = {};
	bd.ByteWidth = kMaxVerts * sizeof(Vertex);
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &g.vb));

	D3D11_BLEND_DESC bl = {};
	bl.RenderTarget[0].BlendEnable = FALSE;
	bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ok = ok && SUCCEEDED(dev->CreateBlendState(&bl, &g.bs));

	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	rd.MultisampleEnable = TRUE;
	ok = ok && SUCCEEDED(dev->CreateRasterizerState(&rd, &g.rs));

	D3D11_DEPTH_STENCIL_DESC dd = {};
	dd.DepthEnable = FALSE;
	dd.StencilEnable = FALSE;
	ok = ok && SUCCEEDED(dev->CreateDepthStencilState(&dd, &g.dss_off));

	if (!ok)
	{
		logf("gfx: creating marker pipeline failed");
		return false;
	}
	g.failed = false;
	g.ready = true;

	g.scene_ready = create_scene(dev);
	logf("gfx: marker pipeline ready, 3D scene pipeline %s", g.scene_ready ? "ready" : "FAILED");
	logf("gfx: shaders: %d taken from those kept on disk, %d compiled (%.1f s of compiling)", g_shaders.hits, g_shaders.misses, g_shaders.compile_ms / 1000.0);
	shader_cache_save();
	return true;
}

DXGI_FORMAT typed_format(DXGI_FORMAT f)
{
	switch (f)
	{
	case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8X8_UNORM:
		return f;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

// ---------------------------------------------------------------- image read-back

// Copies the rows of the current render target the coloured-pixel mask looks at to system memory (one row
// of pixels for each row of its cells: a hundredth of the image or so, rather than all of it) and builds
// the mask.
bool read_mask(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, const D3D11_TEXTURE2D_DESC &td, const n3d::Camera &cam)
{
	const int rows = std::max(1, int(cam.H / n3d::kCell));
	const DXGI_FORMAT fmt = typed_format(td.Format);
	if (fmt == DXGI_FORMAT_UNKNOWN)
	{
		if (!g_format_warned)
			logf("readback: unsupported render target format %d", int(td.Format));
		g_format_warned = true;
		return false;
	}
	const bool msaa = td.SampleDesc.Count > 1;
	if (g.staging == nullptr || g.rw != td.Width || g.rh != td.Height || g.rfmt != fmt || g.resolve_needed != msaa || g.rrows != rows)
	{
		safe_release(g.staging); safe_release(g.resolve);
		D3D11_TEXTURE2D_DESC sd = {};
		sd.Width = td.Width; sd.Height = UINT(rows); sd.MipLevels = 1; sd.ArraySize = 1;
		sd.Format = fmt; sd.SampleDesc.Count = 1;
		sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		static uint64_t failed_at = ~uint64_t(0);
		if (failed_at != ~uint64_t(0) && g_frame - failed_at < 600)
			return false; // (failed a moment ago: not tried at every check)
		if (FAILED(dev->CreateTexture2D(&sd, nullptr, &g.staging)))
		{
			if (failed_at == ~uint64_t(0))
				logf("readback: staging texture failed (tried again every 600 frames)");
			failed_at = g_frame;
			return false;
		}
		failed_at = ~uint64_t(0);
		if (msaa)
		{
			sd.Height = td.Height;
			sd.Usage = D3D11_USAGE_DEFAULT; sd.CPUAccessFlags = 0; sd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			if (FAILED(dev->CreateTexture2D(&sd, nullptr, &g.resolve)))
			{
				logf("readback: resolve texture failed");
				safe_release(g.staging);
				return false;
			}
		}
		g.rw = td.Width; g.rh = td.Height; g.rfmt = fmt; g.resolve_needed = msaa; g.rrows = rows;
		logf("readback: target %ux%u format %d samples %u", td.Width, td.Height, int(td.Format), td.SampleDesc.Count);
	}
	ID3D11Texture2D *from = tex;
	if (msaa)
	{
		ctx->ResolveSubresource(g.resolve, 0, tex, 0, fmt);
		from = g.resolve;
	}
	for (int cy = 0; cy < rows; ++cy)
	{
		const UINT y = UINT(n3d::mask_row(cy, int(td.Height), cam.H));
		const D3D11_BOX row = { 0, y, 0, td.Width, y + 1, 1 };
		ctx->CopySubresourceRegion(g.staging, 0, 0, UINT(cy), 0, from, 0, &row);
	}
	D3D11_MAPPED_SUBRESOURCE ms = {};
	if (FAILED(ctx->Map(g.staging, 0, D3D11_MAP_READ, 0, &ms)) || ms.pData == nullptr)
	{
		logf("readback: map failed");
		return false;
	}
	n3d::build_mask_rows(static_cast<const uint8_t *>(ms.pData), int(td.Width), int(ms.RowPitch), cam.W, cam.H, g_mask);
	ctx->Unmap(g.staging, 0);
	++g_checks;
	return true;
}

// ---------------------------------------------------------------- the railway as a layer of its own
//
// The game draws its world layer in passes, lowest level first: map, tracks, icons, trains,
// map again, and so on, and last the coloured lines. While the 3D view is up, every draw that
// belongs to the railway (told apart by its vertex layout and its textures) is sent to a
// target of the add-on's own instead of the game's, with the game's depth buffer and all its
// other state as they are; the next draw that does not belong to it gets the game's target
// back. The game's image is then the map alone, and the railway is a second image with its
// own coverage. What that buys: the ground under a viaduct is simply the map, a track the
// models do not know (just built, or a blueprint) can still be shown, and a train's sprite can
// be put on the roof of its model.
enum class DrawClass : uint8_t { base, track, lines, icon, sprite, roads, ribbon, platform };
struct ShaderClass { const void *vs; DrawClass c; bool tiles; }; // tiles: the map's own tile meshes (see classify_draw)
ShaderClass g_shader_class[48];
int g_shader_classes = 0;
bool g_split_on = false;               // this frame's railway draws go to the layer
// This frame's map tiles and roads are not drawn at all: in 3D, where the land comes from the
// world's own chunks and the game's picture of its map is not looked at (decided with
// g_split_on, for the coming frame).
bool g_skip_map = false;
uint64_t g_map_skipped_at = ~uint64_t(0); // the last frame some of them were left out
int g_map_left_out = 0;                   // draws left out since the last report
uint64_t g_rail_frame = ~uint64_t(0);  // the frame the layer was last drawn to
uint64_t g_icon_frame = ~uint64_t(0);  // the same for the icon layer
bool g_redirected = false;             // the layer is the bound target right now
ID3D11RenderTargetView *g_saved_rtv = nullptr;
ID3D11BlendState *g_saved_bs = nullptr;
FLOAT g_saved_factor[4] = {};
UINT g_saved_mask = 0xffffffff;
const void *g_world_target = nullptr;  // the texture the game draws its world layer to, by identity
int g_rail_draws = 0, g_rail_frames = 0, g_rail_classes_logged = 0;

// Which kind of thing the draw about to happen is, from the pipeline as it is bound.
DrawClass classify_draw(ID3D11DeviceContext *ctx, bool *tiles = nullptr)
{
	if (tiles != nullptr)
		*tiles = false;
	ID3D11VertexShader *vs = nullptr;
	ctx->VSGetShader(&vs, nullptr, nullptr);
	if (vs == nullptr)
		return DrawClass::base;
	vs->Release(); // identity only
	for (int i = 0; i < g_shader_classes; ++i)
		if (g_shader_class[i].vs == vs)
		{
			if (tiles != nullptr)
				*tiles = g_shader_class[i].tiles;
			return g_shader_class[i].c;
		}
	ID3D11Buffer *vb = nullptr;
	UINT stride = 0, off = 0;
	ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
	safe_release(vb);
	ID3D11ShaderResourceView *vsr[2] = {}, *psr[4] = {};
	ctx->VSGetShaderResources(0, 2, vsr);
	ctx->PSGetShaderResources(0, 4, psr);
	D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ctx->IAGetPrimitiveTopology(&topology);
	const auto dimension = [](ID3D11ShaderResourceView *v) {
		if (v == nullptr)
			return D3D11_SRV_DIMENSION_UNKNOWN;
		D3D11_SHADER_RESOURCE_VIEW_DESC d;
		v->GetDesc(&d);
		return d.ViewDimension;
	};
	DrawClass c = DrawClass::base;
	if (stride == 4 && dimension(vsr[0]) == D3D11_SRV_DIMENSION_BUFFER)
	{
		// ribbons whose shape comes from a buffer: tracks (two texture arrays and a palette), the
		// coloured lines over them (two buffers), or the roads of the map (neither)
		if (dimension(vsr[1]) == D3D11_SRV_DIMENSION_BUFFER)
			c = DrawClass::lines;
		else if (dimension(psr[3]) == D3D11_SRV_DIMENSION_TEXTURE2D)
			c = DrawClass::track;
		else
			c = DrawClass::roads; // part of the map, but worth knowing: the game draws a layer of them between the levels of the railway
	}
	else if (stride == 16 && topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP && dimension(psr[0]) != D3D11_SRV_DIMENSION_TEXTURE2DARRAY && dimension(psr[1]) == D3D11_SRV_DIMENSION_TEXTURE2DARRAY)
		// Strips of plain vertices painted with the track art: track the game shapes by hand
		// rather than from a tile's buffers (what is being laid or picked in the track tools).
		// It is railway, and goes with the railway: flat where no model stands, and not in
		// among the icons, where the wiping of modelled signals would cut holes in it.
		c = DrawClass::ribbon;
	else if (stride == 24 && dimension(vsr[0]) == D3D11_SRV_DIMENSION_TEXTURE2DARRAY && dimension(vsr[1]) == D3D11_SRV_DIMENSION_TEXTURE2DARRAY)
		// the concrete of the stations: ribbons along the platform tracks, from small buffers of each tile
		c = DrawClass::platform;
	else if (stride == 24 || stride == 16)
		c = dimension(psr[0]) == D3D11_SRV_DIMENSION_TEXTURE2DARRAY || dimension(psr[1]) == D3D11_SRV_DIMENSION_TEXTURE2DARRAY || stride == 24 ? DrawClass::icon : DrawClass::base;
	else if (stride == 28 && dimension(psr[0]) == D3D11_SRV_DIMENSION_TEXTURE2DARRAY)
		c = DrawClass::sprite;
	const int dim[6] = { int(dimension(vsr[0])), int(dimension(vsr[1])), int(dimension(psr[0])), int(dimension(psr[1])), int(dimension(psr[2])), int(dimension(psr[3])) };
	// The map's tiles: triangles of 8-byte vertices with a picture each for the vertex and the
	// pixel shader (the land, water and buildings of every tile). Whatever else is taken for the
	// map is not one of them, and is never left out.
	const bool map_tiles = c == DrawClass::base && stride == 8 && topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
		dim[0] == int(D3D11_SRV_DIMENSION_TEXTURE2D) && dim[2] == int(D3D11_SRV_DIMENSION_TEXTURE2D);
	if (tiles != nullptr)
		*tiles = map_tiles;
	for (ID3D11ShaderResourceView *&v : vsr) safe_release(v);
	for (ID3D11ShaderResourceView *&v : psr) safe_release(v);
	if (g_shader_classes < int(sizeof(g_shader_class) / sizeof(g_shader_class[0])))
		g_shader_class[g_shader_classes++] = { vs, c, map_tiles };
	if (g_rail_classes_logged < 40)
	{
		// what each pipeline looks like, so that one taken for the wrong thing can be told from the log
		++g_rail_classes_logged;
		static const char *names[] = { "map", "track", "line colours", "icons", "train sprites", "map lines", "track shaped by hand (the track tools)", "the stations' concrete" };
		static const char dims[] = "-b1L2AMN3CDX????"; // none, buffer, 1D, 1D array, 2D, 2D array, multisampled, its array, 3D, cube, cube array, extended buffer
		char res[8] = { dims[dim[0] & 15], dims[dim[1] & 15], '/', dims[dim[2] & 15], dims[dim[3] & 15], dims[dim[4] & 15], dims[dim[5] & 15], 0 };
		logf("world layer: a pipeline with %u-byte vertices is taken for %s%s (topology %d, resources vs/ps %s, at scale %.3f)", stride, names[int(c)], map_tiles ? " (its tiles)" : "", int(topology), res, g_cam.s);
	}
	return c;
}

// Gives the game its own target and blend state back, if a layer's are bound.
void unredirect(ID3D11DeviceContext *ctx)
{
	if (!g_redirected)
		return;
	g_redirected = false;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(1, &rtv, &dsv);
	if (rtv != nullptr && (rtv == g.rail_rtv || rtv == g.icon_rtv) && g_saved_rtv != nullptr)
		ctx->OMSetRenderTargets(1, &g_saved_rtv, dsv);
	safe_release(rtv); safe_release(dsv);
	ID3D11BlendState *bs = nullptr;
	FLOAT factor[4];
	UINT mask = 0;
	ctx->OMGetBlendState(&bs, factor, &mask);
	if (bs == g.bs_rail)
		ctx->OMSetBlendState(g_saved_bs, g_saved_factor, g_saved_mask);
	safe_release(bs);
	safe_release(g_saved_rtv); safe_release(g_saved_bs);
}

// Sends the draw about to happen to its layer: the icons' if it draws icons and there is one,
// the railway's otherwise.
void redirect(ID3D11DeviceContext *ctx, DrawClass c)
{
	const bool icons = (c == DrawClass::icon || c == DrawClass::platform) && g.icon_rtv != nullptr;
	ID3D11RenderTargetView *const want = icons ? g.icon_rtv : g.rail_rtv;
	uint64_t &drawn = icons ? g_icon_frame : g_rail_frame;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(1, &rtv, &dsv);
	if (rtv != want)
	{
		// only what goes to the world layer's own target is taken
		const bool other_layer = g_redirected && rtv != nullptr && (rtv == g.rail_rtv || rtv == g.icon_rtv);
		ID3D11Resource *res = nullptr;
		if (rtv != nullptr && !other_layer)
			rtv->GetResource(&res);
		const bool world = res != nullptr && res == g_world_target;
		safe_release(res);
		if (world || other_layer)
		{
			if (drawn != g_frame)
			{
				const FLOAT nothing[4] = { 0, 0, 0, 0 };
				ctx->ClearRenderTargetView(want, nothing);
				drawn = g_frame;
				g_rail_frames += icons ? 0 : 1;
			}
			if (world)
			{
				safe_release(g_saved_rtv);
				g_saved_rtv = rtv; // keeps the reference
				rtv = nullptr;
			}
			ctx->OMSetRenderTargets(1, &want, dsv);
			g_redirected = true;
		}
		else if (g_redirected)
		{
			// the game has bound another target of its own since: nothing of ours is bound any more
			g_redirected = false;
			safe_release(g_saved_rtv); safe_release(g_saved_bs);
		}
	}
	safe_release(rtv); safe_release(dsv);
	if (!g_redirected)
		return;
	// the game leaves the alpha channel alone; a layer needs it written, as coverage
	ID3D11BlendState *bs = nullptr;
	FLOAT factor[4];
	UINT mask = 0;
	ctx->OMGetBlendState(&bs, factor, &mask);
	if (bs != g.bs_rail)
	{
		safe_release(g_saved_bs);
		g_saved_bs = bs; // keeps the reference
		bs = nullptr;
		memcpy(g_saved_factor, factor, sizeof(factor));
		g_saved_mask = mask;
		ctx->OMSetBlendState(g.bs_rail, factor, mask);
	}
	safe_release(bs);
	++g_rail_draws;
}

// ---------------------------------------------------------------- the label pass as a layer
//
// After the map the game draws a pass of things placed on the map but drawn flat on the screen:
// station and train labels, and in the track tools everything about the track being laid (the
// track itself, its handles, its guide lines and measurements; while "add track" is up the game
// does not even draw the ordinary track of the map). In 3D none of it is where the picture now
// has that spot of ground, so it used to be left out, and a blueprint being drawn was invisible.
// Now, while the 3D view is up, those draws go to a target of the add-on's own, with the game's
// state as it is, and the next frame lays that picture on the ground the way it lays the icons:
// each thing where the map has it. It is a frame late; it is looked up by where the view was
// when it was drawn, so it does not swim when the view moves.
//
// The game's blend state for these draws is kept for colour and given an alpha channel that
// adds up coverage (the game's own leave alpha alone). The game's target and blend state are
// put back when the window pass begins, and at the end of the frame whatever happens.
ID3D11RenderTargetView *g_label_saved_rtv = nullptr;
bool g_label_redirected = false;
uint64_t g_label_frame = ~uint64_t(0);   // the frame the layer was last drawn to
uint64_t g_label_ready = ~uint64_t(0);   // the frame whose layer is resolved and can be shown
n3d::Camera g_label_cam;                 // the view it was drawn for
int g_label_draws = 0;
struct LabelBlend { ID3D11BlendState *game; ID3D11BlendState *ours; };
LabelBlend g_label_blend[12] = {};
int g_label_blends = 0;

ID3D11BlendState *label_blend_for(ID3D11Device *dev, ID3D11BlendState *game)
{
	for (int i = 0; i < g_label_blends; ++i)
		if (g_label_blend[i].game == game)
			return g_label_blend[i].ours;
	if (g_label_blends >= int(sizeof(g_label_blend) / sizeof(g_label_blend[0])))
		return nullptr;
	D3D11_BLEND_DESC d = {};
	if (game != nullptr)
		game->GetDesc(&d);
	else
	{
		d.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; d.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO; d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	}
	d.AlphaToCoverageEnable = FALSE;
	d.IndependentBlendEnable = FALSE;
	d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	d.RenderTarget[0].DestBlendAlpha = d.RenderTarget[0].BlendEnable ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_ZERO;
	d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	d.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ID3D11BlendState *ours = nullptr;
	if (FAILED(dev->CreateBlendState(&d, &ours)))
		return nullptr;
	if (game != nullptr)
		game->AddRef(); // kept, so that its address stays its own
	g_label_blend[g_label_blends++] = { game, ours };
	return ours;
}

// The draw about to happen belongs to the label pass of a frame shown in 3D: it goes to the
// label layer. Returns 1 if it does; 0 if it cannot (there is no layer: the draw is then left
// out, as before); 2 if the draw is not to the game's picture at all (the game filling a
// texture of its own in passing): that is none of our business and goes ahead untouched.
int label_redirect()
{
	if (g.label_rtv == nullptr || g_dev_seen == nullptr)
		return 0;
	ID3D11DeviceContext *ctx = nullptr;
	g_dev_seen->GetImmediateContext(&ctx);
	if (ctx == nullptr)
		return 0;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(1, &rtv, &dsv);
	bool ok = rtv == g.label_rtv;
	bool foreign = false;
	if (!ok && rtv != nullptr)
	{
		ID3D11Resource *res = nullptr;
		rtv->GetResource(&res);
		foreign = res != g_world_target;
		if (res != nullptr && res == g_world_target)
		{
			if (g_label_frame != g_frame)
			{
				const FLOAT nothing[4] = { 0, 0, 0, 0 };
				ctx->ClearRenderTargetView(g.label_rtv, nothing);
				g_label_frame = g_frame;
				g_label_cam = g_cam;
			}
			safe_release(g_label_saved_rtv);
			g_label_saved_rtv = rtv; // keeps the reference
			rtv = nullptr;
			ctx->OMSetRenderTargets(1, &g.label_rtv, dsv);
			g_label_redirected = true;
			ok = true;
		}
		safe_release(res);
	}
	safe_release(rtv); safe_release(dsv);
	if (ok)
	{
		ID3D11BlendState *bs = nullptr;
		FLOAT factor[4];
		UINT mask = 0;
		ctx->OMGetBlendState(&bs, factor, &mask);
		bool ours = false;
		for (int i = 0; i < g_label_blends; ++i)
			ours = ours || (bs != nullptr && g_label_blend[i].ours == bs);
		if (!ours)
		{
			ID3D11BlendState *mine = label_blend_for(g_dev_seen, bs);
			if (mine != nullptr)
				ctx->OMSetBlendState(mine, factor, mask);
		}
		safe_release(bs);
		++g_label_draws;
	}
	ctx->Release();
	return ok ? 1 : (foreign ? 2 : 0);
}

// The label pass is over (the window pass begins, or the frame ends): the game gets its target
// and its blend state back, and the layer is made ready for the next frame.
void label_finish()
{
	if (!g_label_redirected || g_dev_seen == nullptr)
		return;
	g_label_redirected = false;
	ID3D11DeviceContext *ctx = nullptr;
	g_dev_seen->GetImmediateContext(&ctx);
	if (ctx == nullptr)
		return;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(1, &rtv, &dsv);
	if (rtv != nullptr && rtv == g.label_rtv && g_label_saved_rtv != nullptr)
		ctx->OMSetRenderTargets(1, &g_label_saved_rtv, dsv);
	safe_release(rtv); safe_release(dsv);
	ID3D11BlendState *bs = nullptr;
	FLOAT factor[4];
	UINT mask = 0;
	ctx->OMGetBlendState(&bs, factor, &mask);
	for (int i = 0; i < g_label_blends; ++i)
		if (bs != nullptr && g_label_blend[i].ours == bs)
			ctx->OMSetBlendState(g_label_blend[i].game, factor, mask);
	safe_release(bs);
	safe_release(g_label_saved_rtv);
	if (g.label_tex != nullptr && g.label_ms != nullptr && g_label_frame == g_frame)
	{
		if (g.ssamples > 1)
			ctx->ResolveSubresource(g.label_tex, 0, g.label_ms, 0, g.sfmt);
		else
			ctx->CopyResource(g.label_tex, g.label_ms);
		g_label_ready = g_frame;
	}
	ctx->Release();
}

void release_label_layer()
{
	safe_release(g_label_saved_rtv);
	g_label_redirected = false;
	for (int i = 0; i < g_label_blends; ++i)
	{
		safe_release(g_label_blend[i].game); safe_release(g_label_blend[i].ours);
	}
	g_label_blends = 0;
	g_label_frame = g_label_ready = ~uint64_t(0);
}

// ---------------------------------------------------------------- pipeline state save/restore

constexpr UINT kSrvSlots = 33, kSamplerSlots = 7; // (t27: a shader pack's capture, the lamps' light; t28 the branch atlas; t29-t32 the textures, s5 theirs; s6 that of a vehicle's own model's texture: set by its draws)
// What the add-on binds at all, and so what is put back for the game afterwards: textures up to t35 (t33 the
// figure's picture, t34 the platform lamps' light, t35 the texture a vehicle's own model is painted with),
// constant buffers up to b4 (b2 a shader pack's capture, b3-b4 the figure), in the vertex, pixel and geometry
// stages, the stream-output targets, and three vertex buffers (the third: where a model's vertices are on its textures)
constexpr UINT kBackupSrv = 36, kBackupCb = 5, kBackupSo = 4, kBackupVb = 3;

struct StateBackup
{
	UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
	D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
	ID3D11RasterizerState *rs = nullptr;
	ID3D11BlendState *bs = nullptr;
	FLOAT blend_factor[4] = {};
	UINT sample_mask = 0, stencil_ref = 0;
	ID3D11DepthStencilState *dss = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ID3D11VertexShader *vs = nullptr;
	ID3D11GeometryShader *gs = nullptr;
	UINT ps_ci = 256, vs_ci = 256, gs_ci = 256;
	ID3D11ClassInstance *ps_inst[256], *vs_inst[256], *gs_inst[256];
	D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11Buffer *ib = nullptr, *vb[kBackupVb] = {};
	UINT ib_offset = 0, vb_stride[kBackupVb] = {}, vb_offset[kBackupVb] = {};
	DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
	ID3D11InputLayout *il = nullptr;
	ID3D11RenderTargetView *rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
	ID3D11DepthStencilView *dsv = nullptr;
	ID3D11ShaderResourceView *ps_srv[kBackupSrv] = {}, *vs_srv[kBackupSrv] = {}, *gs_srv[kBackupSrv] = {};
	ID3D11SamplerState *ps_samp[kSamplerSlots] = {}, *vs_samp[kSamplerSlots] = {}, *gs_samp[kSamplerSlots] = {};
	ID3D11Buffer *vs_cb[kBackupCb] = {}, *ps_cb[kBackupCb] = {}, *gs_cb[kBackupCb] = {};
	ID3D11Buffer *so[kBackupSo] = {};
	bool live = false; // captured and not yet put back

	void capture(ID3D11DeviceContext *ctx)
	{
		live = true;
		// (the counts are in and out: each capture asks for as many as there can be)
		scissor_count = viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		ps_ci = vs_ci = gs_ci = 256;
		ctx->RSGetScissorRects(&scissor_count, scissors);
		ctx->RSGetViewports(&viewport_count, viewports);
		ctx->RSGetState(&rs);
		ctx->OMGetBlendState(&bs, blend_factor, &sample_mask);
		ctx->OMGetDepthStencilState(&dss, &stencil_ref);
		ctx->PSGetShader(&ps, ps_inst, &ps_ci);
		ctx->VSGetShader(&vs, vs_inst, &vs_ci);
		ctx->GSGetShader(&gs, gs_inst, &gs_ci);
		ctx->IAGetPrimitiveTopology(&topology);
		ctx->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
		ctx->IAGetVertexBuffers(0, kBackupVb, vb, vb_stride, vb_offset);
		ctx->IAGetInputLayout(&il);
		ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
		ctx->PSGetShaderResources(0, kBackupSrv, ps_srv);
		ctx->PSGetSamplers(0, kSamplerSlots, ps_samp);
		ctx->VSGetShaderResources(0, kBackupSrv, vs_srv);
		ctx->VSGetSamplers(0, kSamplerSlots, vs_samp);
		ctx->GSGetShaderResources(0, kBackupSrv, gs_srv);
		ctx->GSGetSamplers(0, kSamplerSlots, gs_samp);
		ctx->VSGetConstantBuffers(0, kBackupCb, vs_cb);
		ctx->PSGetConstantBuffers(0, kBackupCb, ps_cb);
		ctx->GSGetConstantBuffers(0, kBackupCb, gs_cb);
		ctx->SOGetTargets(kBackupSo, so);
	}
	void restore(ID3D11DeviceContext *ctx)
	{
		live = false;
		ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
		for (ID3D11RenderTargetView *&v : rtvs) safe_release(v);
		safe_release(dsv);
		ctx->RSSetScissorRects(scissor_count, scissors);
		ctx->RSSetViewports(viewport_count, viewports);
		ctx->RSSetState(rs); safe_release(rs);
		ctx->OMSetBlendState(bs, blend_factor, sample_mask); safe_release(bs);
		ctx->OMSetDepthStencilState(dss, stencil_ref); safe_release(dss);
		ctx->PSSetShader(ps, ps_inst, ps_ci); safe_release(ps);
		for (UINT i = 0; i < ps_ci; ++i) safe_release(ps_inst[i]);
		ctx->VSSetShader(vs, vs_inst, vs_ci); safe_release(vs);
		for (UINT i = 0; i < vs_ci; ++i) safe_release(vs_inst[i]);
		ctx->GSSetShader(gs, gs_inst, gs_ci); safe_release(gs);
		for (UINT i = 0; i < gs_ci; ++i) safe_release(gs_inst[i]);
		ctx->IASetPrimitiveTopology(topology);
		ctx->IASetIndexBuffer(ib, ib_format, ib_offset); safe_release(ib);
		ctx->IASetVertexBuffers(0, kBackupVb, vb, vb_stride, vb_offset);
		for (ID3D11Buffer *&b : vb)
			safe_release(b);
		ctx->IASetInputLayout(il); safe_release(il);
		ctx->PSSetShaderResources(0, kBackupSrv, ps_srv);
		for (ID3D11ShaderResourceView *&v : ps_srv) safe_release(v);
		ctx->PSSetSamplers(0, kSamplerSlots, ps_samp);
		for (ID3D11SamplerState *&v : ps_samp) safe_release(v);
		ctx->VSSetShaderResources(0, kBackupSrv, vs_srv);
		for (ID3D11ShaderResourceView *&v : vs_srv) safe_release(v);
		ctx->VSSetSamplers(0, kSamplerSlots, vs_samp);
		for (ID3D11SamplerState *&v : vs_samp) safe_release(v);
		ctx->GSSetShaderResources(0, kBackupSrv, gs_srv);
		for (ID3D11ShaderResourceView *&v : gs_srv) safe_release(v);
		ctx->GSSetSamplers(0, kSamplerSlots, gs_samp);
		for (ID3D11SamplerState *&v : gs_samp) safe_release(v);
		ctx->VSSetConstantBuffers(0, kBackupCb, vs_cb);
		ctx->PSSetConstantBuffers(0, kBackupCb, ps_cb);
		ctx->GSSetConstantBuffers(0, kBackupCb, gs_cb);
		for (UINT i = 0; i < kBackupCb; ++i)
		{
			safe_release(vs_cb[i]); safe_release(ps_cb[i]); safe_release(gs_cb[i]);
		}
		// (stream output: what the game had, carried on where it was; D3D11 does not say the offsets)
		bool any_so = false;
		for (ID3D11Buffer *b : so)
			any_so = any_so || b != nullptr;
		if (any_so)
		{
			const UINT on[kBackupSo] = { UINT(-1), UINT(-1), UINT(-1), UINT(-1) };
			ctx->SOSetTargets(kBackupSo, so, on);
		}
		for (ID3D11Buffer *&b : so)
			safe_release(b);
	}
};

StateBackup g_backup; // large; kept out of the stack

// ---------------------------------------------------------------- drawing

Vertex g_verts[kMaxVerts];
UINT g_nverts = 0;

void quad(const n3d::Camera &cam, double cx, double cy, double half, uint32_t rgba)
{
	if (g_nverts + 6 > kMaxVerts)
		return;
	const float x0 = float((cx - half) / cam.W * 2.0 - 1.0), x1 = float((cx + half) / cam.W * 2.0 - 1.0);
	const float y0 = float(1.0 - (cy - half) / cam.H * 2.0), y1 = float(1.0 - (cy + half) / cam.H * 2.0);
	Vertex *v = g_verts + g_nverts;
	v[0] = { x0, y0, rgba }; v[1] = { x1, y0, rgba }; v[2] = { x0, y1, rgba };
	v[3] = { x1, y0, rgba }; v[4] = { x1, y1, rgba }; v[5] = { x0, y1, rgba };
	g_nverts += 6;
}

// Colours are little-endian RGBA bytes.
constexpr uint32_t kBlack = 0xFF000000u, kMagenta = 0xFFFF00FFu, kGreen = 0xFF00E000u, kRed = 0xFF0000FFu, kCyan = 0xFFFFE000u, kOrange = 0xFF0090FFu;

// Fills g_verts with station markers (2D or through the 3D view) and the status square.
void build_markers(const n3d::Camera &cam, const n3d::View3D *view)
{
	g_nverts = 0;
	int drawn = 0;
	if (cam.locked && g_markers && (view == nullptr || g_markers_3d))
	{
		for (const n3d::Vec2d &st : g_data.stations)
		{
			double px, py;
			if (view != nullptr)
			{
				// only the ground the 2D view covers is live in 3D; skip stations beyond it
				if (std::fabs(st.x - cam.Xc) > view->half_w || std::fabs(st.y - cam.Yc) > view->half_h)
					continue;
				const double h = double(g_dem.sample(st.x, st.y)) * view->zscale;
				double cl[4];
				if (!view->clip({ st.x - cam.Xc, st.y - cam.Yc, h }, cl))
					continue;
				px = (cl[0] / cl[3] * 0.5 + 0.5) * cam.W;
				py = (0.5 - cl[1] / cl[3] * 0.5) * cam.H;
			}
			else
				n3d::project(cam, st, px, py);
			if (px < -20 || py < -20 || px > cam.W + 20 || py > cam.H + 20)
				continue;
			quad(cam, px, py, view ? 7 : 9, kBlack);
			quad(cam, px, py, view ? 5 : 6, kMagenta);
			++drawn;
		}
	}
	g_drawn = drawn;
	// Status square near the bottom-left corner.
	//   red = searching, green = position known, cyan = 3D on real terrain, orange = 3D on flat ground
	quad(cam, 28, cam.H - 28, 13, kBlack);
	quad(cam, 28, cam.H - 28, 10, view ? (cam.locked ? kCyan : kOrange) : (cam.locked ? kGreen : kRed));
}

// Draws g_verts. The caller has already saved the pipeline state.
void draw_markers(ID3D11DeviceContext *ctx)
{
	D3D11_MAPPED_SUBRESOURCE ms = {};
	if (g_nverts == 0 || FAILED(ctx->Map(g.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
		return;
	memcpy(ms.pData, g_verts, g_nverts * sizeof(Vertex));
	ctx->Unmap(g.vb, 0);
	const UINT stride = sizeof(Vertex), offset = 0;
	const FLOAT factor[4] = { 0, 0, 0, 0 };
	ctx->RSSetState(g.rs);
	ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
	ctx->OMSetDepthStencilState(g.dss_off, 0);
	ctx->IASetInputLayout(g.il);
	ctx->IASetVertexBuffers(0, 1, &g.vb, &stride, &offset);
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->VSSetShader(g.vs, nullptr, 0);
	ctx->PSSetShader(g.ps, nullptr, 0);
	ctx->GSSetShader(nullptr, nullptr, 0);
	ctx->Draw(g_nverts, 0);
}

// Textures that depend on the render target's size and sample count.
bool ensure_scene_targets(ID3D11Device *dev, const D3D11_TEXTURE2D_DESC &td, DXGI_FORMAT fmt)
{
	if (g.world_tex != nullptr && g.sw == td.Width && g.sh == td.Height && g.ssamples == td.SampleDesc.Count && g.sfmt == fmt)
		return true;
	// (after a failure the same size is asked for again only now and then, and said once: out of memory
	// on the card, a try every frame stalls it and floods the log)
	static uint64_t failed_key = 0, failed_frame = 0;
	const uint64_t key = (uint64_t(td.Width) << 40) ^ (uint64_t(td.Height) << 16) ^ (uint64_t(td.SampleDesc.Count) << 8) ^ uint64_t(fmt);
	if (failed_key == key && g_frame - failed_frame < 600)
		return false;
	safe_release(g.world_srv); safe_release(g.world_tex); safe_release(g.depth_dsv); safe_release(g.depth_tex);
	safe_release(g.depth_srv); safe_release(g.ao_srv); safe_release(g.ao_rtv); safe_release(g.ao_tex);
	safe_release(g.mask_srv); safe_release(g.mask_rtv); safe_release(g.mask_tex);
	safe_release(g.mask_dsv); safe_release(g.mask_depth);
	safe_release(g.rail_srv); safe_release(g.rail_rtv); safe_release(g.rail_tex); safe_release(g.rail_ms);
	safe_release(g.icon_srv); safe_release(g.icon_rtv); safe_release(g.icon_tex); safe_release(g.icon_ms);
	safe_release(g.label_srv); safe_release(g.label_rtv); safe_release(g.label_tex); safe_release(g.label_ms);
	D3D11_TEXTURE2D_DESC wd = {};
	wd.Width = td.Width; wd.Height = td.Height; wd.MipLevels = 0; wd.ArraySize = 1; wd.Format = fmt; wd.SampleDesc.Count = 1;
	wd.Usage = D3D11_USAGE_DEFAULT; wd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	wd.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
	D3D11_TEXTURE2D_DESC dd = {};
	dd.Width = td.Width; dd.Height = td.Height; dd.MipLevels = 1; dd.ArraySize = 1; dd.Format = DXGI_FORMAT_R32_TYPELESS;
	dd.SampleDesc = td.SampleDesc; dd.Usage = D3D11_USAGE_DEFAULT; dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	D3D11_DEPTH_STENCIL_VIEW_DESC dvd = {};
	dvd.Format = DXGI_FORMAT_D32_FLOAT; dvd.ViewDimension = td.SampleDesc.Count > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
	D3D11_SHADER_RESOURCE_VIEW_DESC dsr = {};
	dsr.Format = DXGI_FORMAT_R32_FLOAT; dsr.ViewDimension = td.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
	dsr.Texture2D.MipLevels = 1;
	const bool ok = SUCCEEDED(dev->CreateTexture2D(&wd, nullptr, &g.world_tex)) &&
		SUCCEEDED(dev->CreateShaderResourceView(g.world_tex, nullptr, &g.world_srv)) &&
		SUCCEEDED(dev->CreateTexture2D(&dd, nullptr, &g.depth_tex)) &&
		SUCCEEDED(dev->CreateDepthStencilView(g.depth_tex, &dvd, &g.depth_dsv));
	if (ok && FAILED(dev->CreateShaderResourceView(g.depth_tex, &dsr, &g.depth_srv)))
		g.depth_srv = nullptr; // no traced light, the rest is drawn
	if (ok && g.depth_srv != nullptr)
	{
		D3D11_TEXTURE2D_DESC ad = {};
		ad.Width = std::max(1u, td.Width / 2); ad.Height = std::max(1u, td.Height / 2); ad.MipLevels = 1; ad.ArraySize = 1; ad.Format = DXGI_FORMAT_R8_UNORM; ad.SampleDesc.Count = 1;
		ad.Usage = D3D11_USAGE_DEFAULT; ad.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		if (!(SUCCEEDED(dev->CreateTexture2D(&ad, nullptr, &g.ao_tex)) && SUCCEEDED(dev->CreateRenderTargetView(g.ao_tex, nullptr, &g.ao_rtv)) &&
			SUCCEEDED(dev->CreateShaderResourceView(g.ao_tex, nullptr, &g.ao_srv))))
		{
			safe_release(g.ao_srv); safe_release(g.ao_rtv); safe_release(g.ao_tex);
		}
	}
	if (!ok)
	{
		if (failed_key != key)
			logf("scene: creating world/depth textures failed (%ux%u, %u samples); tried again every 600 frames", td.Width, td.Height, td.SampleDesc.Count);
		failed_key = key;
		failed_frame = g_frame;
		safe_release(g.world_srv); safe_release(g.world_tex); safe_release(g.depth_dsv); safe_release(g.depth_tex);
		return false;
	}
	failed_key = 0;
	// half-size mask of where tunnels and viaducts are painted; without it they are simply left as painted
	D3D11_TEXTURE2D_DESC kd = {};
	kd.Width = td.Width / 2 ? td.Width / 2 : 1; kd.Height = td.Height / 2 ? td.Height / 2 : 1; kd.MipLevels = 1; kd.ArraySize = 1;
	kd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; kd.SampleDesc.Count = 1;
	kd.Usage = D3D11_USAGE_DEFAULT; kd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	D3D11_TEXTURE2D_DESC kz = kd;
	kz.Format = DXGI_FORMAT_D32_FLOAT; kz.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	if (SUCCEEDED(dev->CreateTexture2D(&kd, nullptr, &g.mask_tex)) && SUCCEEDED(dev->CreateRenderTargetView(g.mask_tex, nullptr, &g.mask_rtv)) &&
		SUCCEEDED(dev->CreateShaderResourceView(g.mask_tex, nullptr, &g.mask_srv)) &&
		SUCCEEDED(dev->CreateTexture2D(&kz, nullptr, &g.mask_depth)) && SUCCEEDED(dev->CreateDepthStencilView(g.mask_depth, nullptr, &g.mask_dsv)))
	{
		g.mask_w = kd.Width; g.mask_h = kd.Height;
	}
	else
	{
		safe_release(g.mask_srv); safe_release(g.mask_rtv); safe_release(g.mask_tex);
		safe_release(g.mask_dsv); safe_release(g.mask_depth);
	}
	// the railway layer: a target like the game's own (so the game's depth buffer goes with it), and its resolved copy
	D3D11_TEXTURE2D_DESC rd = {};
	rd.Width = td.Width; rd.Height = td.Height; rd.MipLevels = 1; rd.ArraySize = 1; rd.Format = fmt; rd.SampleDesc = td.SampleDesc;
	rd.Usage = D3D11_USAGE_DEFAULT; rd.BindFlags = D3D11_BIND_RENDER_TARGET;
	D3D11_TEXTURE2D_DESC rr = rd;
	rr.SampleDesc.Count = 1; rr.SampleDesc.Quality = 0; rr.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	if (!(SUCCEEDED(dev->CreateTexture2D(&rd, nullptr, &g.rail_ms)) && SUCCEEDED(dev->CreateRenderTargetView(g.rail_ms, nullptr, &g.rail_rtv)) &&
		SUCCEEDED(dev->CreateTexture2D(&rr, nullptr, &g.rail_tex)) && SUCCEEDED(dev->CreateShaderResourceView(g.rail_tex, nullptr, &g.rail_srv))))
	{
		safe_release(g.rail_srv); safe_release(g.rail_rtv); safe_release(g.rail_tex); safe_release(g.rail_ms);
		logf("scene: no railway layer (its targets could not be made); the railway stays in the map image");
	}
	else if (!(SUCCEEDED(dev->CreateTexture2D(&rd, nullptr, &g.icon_ms)) && SUCCEEDED(dev->CreateRenderTargetView(g.icon_ms, nullptr, &g.icon_rtv)) &&
		SUCCEEDED(dev->CreateTexture2D(&rr, nullptr, &g.icon_tex)) && SUCCEEDED(dev->CreateShaderResourceView(g.icon_tex, nullptr, &g.icon_srv))))
	{
		safe_release(g.icon_srv); safe_release(g.icon_rtv); safe_release(g.icon_tex); safe_release(g.icon_ms);
		logf("scene: no icon layer (its targets could not be made); the game's icons go with its tracks");
	}
	if (!(SUCCEEDED(dev->CreateTexture2D(&rd, nullptr, &g.label_ms)) && SUCCEEDED(dev->CreateRenderTargetView(g.label_ms, nullptr, &g.label_rtv)) &&
		SUCCEEDED(dev->CreateTexture2D(&rr, nullptr, &g.label_tex)) && SUCCEEDED(dev->CreateShaderResourceView(g.label_tex, nullptr, &g.label_srv))))
	{
		safe_release(g.label_srv); safe_release(g.label_rtv); safe_release(g.label_tex); safe_release(g.label_ms);
		logf("scene: no label layer (its targets could not be made); labels and the track tools' drawings stay hidden in 3D");
	}
	g.sw = td.Width; g.sh = td.Height; g.ssamples = td.SampleDesc.Count; g.sfmt = fmt;
	logf("scene: targets %ux%u, %u samples", td.Width, td.Height, td.SampleDesc.Count);
	return true;
}

// The world layer as the game finished it, as a texture with mips.
void grab_world(ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, const D3D11_TEXTURE2D_DESC &td, DXGI_FORMAT fmt)
{
	if (td.SampleDesc.Count > 1)
		ctx->ResolveSubresource(g.world_tex, 0, tex, 0, fmt);
	else
		ctx->CopySubresourceRegion(g.world_tex, 0, 0, 0, 0, tex, 0, nullptr);
	ctx->GenerateMips(g.world_srv);
}

// Draws one full-target triangle into a sub-rectangle of the current render target.
void draw_into_rect(ID3D11DeviceContext *ctx, const float rect[4], ID3D11PixelShader *ps, ID3D11ShaderResourceView *src)
{
	const D3D11_VIEWPORT vp = { rect[0], rect[1], rect[2], rect[3], 0, 1 };
	ctx->RSSetViewports(1, &vp);
	ctx->PSSetShader(ps, nullptr, 0);
	ctx->PSSetShaderResources(0, 1, &src);
	ctx->Draw(3, 0);
}

// Stamps the current world image into every remembered patch, re-centring a patch when the
// view has moved or zoomed too far for it. The caller has saved the pipeline state and
// grabbed the world texture.
void update_memory(ID3D11DeviceContext *ctx, const n3d::Camera &cam, bool mips, ID3D11ShaderResourceView *mask = nullptr, ID3D11ShaderResourceView *rail = nullptr)
{
	const FLOAT factor[4] = { 0, 0, 0, 0 }, clear[4] = { 0, 0, 0, 0 };
	ID3D11ShaderResourceView *null_srvs[kSrvSlots] = {};
	ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
	ctx->RSSetState(g.rs);
	ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
	ctx->OMSetDepthStencilState(g.dss_off, 0);
	ctx->IASetInputLayout(nullptr);
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->VSSetShader(g.vs_full, nullptr, 0);
	ctx->GSSetShader(nullptr, nullptr, 0);
	ctx->PSSetSamplers(0, 1, &g.sampler);
	ctx->PSSetSamplers(3, 1, &g.sampler_height);
	ctx->PSSetConstantBuffers(0, 1, &g.cb_scene);
	const double hw = cam.W / (2.0 * cam.s), hh = cam.H / (2.0 * cam.s);
	float rect[4];
	for (int l = 0; l < kMemLevels; ++l)
	{
		MemLevel &m = g.mem[l];
		if (m.region.stale(cam))
		{
			const n3d::MemoryRegion old = m.region;
			const int dst = 1 - m.cur;
			m.region.recentre(cam);
			ctx->OMSetRenderTargets(1, &m.rtv[dst], nullptr);
			ctx->ClearRenderTargetView(m.rtv[dst], clear);
			if (old.valid)
			{
				// carry over what the old patch held, resampled into the new one
				ctx->GenerateMips(m.srv[m.cur]);
				m.region.rect(old.Xa - old.L * 0.5, old.Ya + old.L * 0.5, old.L, old.L, kMemSize[l], rect);
				draw_into_rect(ctx, rect, g.ps_copy, m.srv[m.cur]);
				ctx->PSSetShaderResources(0, 1, null_srvs);
			}
			m.cur = dst;
			++g_recentres;
		}
		ctx->OMSetRenderTargets(1, &m.rtv[m.cur], nullptr);
		m.region.rect(cam.Xc - hw, cam.Yc + hh, 2 * hw, 2 * hh, kMemSize[l], rect);
		ctx->PSSetShaderResources(7, 1, &mask); // where the tracks that have models run: what is painted of them is not remembered
		ctx->PSSetShaderResources(8, 1, &rail);
		draw_into_rect(ctx, rect, g.ps_stamp, g.world_srv);
		ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
	}
	ID3D11RenderTargetView *none = nullptr;
	ctx->OMSetRenderTargets(1, &none, nullptr);
	if (mips)
		for (MemLevel &m : g.mem)
			ctx->GenerateMips(m.srv[m.cur]);
}

std::vector<n3d::TerrainVertex> g_terrain;
std::vector<float> g_heights;

bool upload_grid(ID3D11DeviceContext *ctx, ID3D11Buffer *vb)
{
	D3D11_MAPPED_SUBRESOURCE ms = {};
	if (FAILED(ctx->Map(vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
		return false;
	memcpy(ms.pData, g_terrain.data(), g_terrain.size() * sizeof(n3d::TerrainVertex));
	ctx->Unmap(vb, 0);
	return true;
}

bool update_field(ID3D11DeviceContext *ctx, const n3d::Camera &cam, const n3d::Dem &dem, const n3d::View3D &view, bool relief)
{
	// (only where no terrain patch is in hand, and for the land's own shadows: its 192 cells stay
	// fine about the view; the land itself, near and far, is drawn from the patches)
	const double ext = std::exp2(std::ceil(std::log2(std::max(4.0 * view.range_w, 1.0)) * 4.0) / 4.0);
	const double cell = 2.0 * ext / kHeightN;
	FieldKey key;
	key.ext = ext; key.i = std::llround(cam.Xc / cell); key.j = std::llround(cam.Yc / cell); key.dem_gen = dem.generation; key.relief = relief; key.valid = true;
	g_field_ext = ext;
	g_field_x = double(key.i) * cell;
	g_field_y = double(key.j) * cell;
	if (g_field.valid && g_field.ext == key.ext && g_field.i == key.i && g_field.j == key.j && g_field.dem_gen == key.dem_gen && g_field.relief == key.relief)
		return true;
	g_height_top = n3d::build_height_field(dem, g_field_x, g_field_y, ext, kHeightN, g_heights);
	D3D11_MAPPED_SUBRESOURCE ms = {};
	if (FAILED(ctx->Map(g.height_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
		return false;
	for (int j = 0; j < kHeightN; ++j)
		memcpy(static_cast<uint8_t *>(ms.pData) + size_t(j) * ms.RowPitch, &g_heights[size_t(j) * kHeightN], kHeightN * sizeof(float));
	ctx->Unmap(g.height_tex, 0);
	g_field = key;
	return true;
}

// Rebuilds the two ground meshes of the old way (the live image and its surroundings) when the
// map view changed; `ground`: the land comes from the world's chunks, only the field is needed.
bool update_geometry(ID3D11DeviceContext *ctx, const n3d::Camera &cam, const n3d::Dem &dem, const n3d::View3D &view, bool relief, bool ground)
{
	if (!update_field(ctx, cam, dem, view, relief))
		return false;
	if (ground)
		return true;
	GeometryKey key;
	key.Xc = cam.Xc; key.Yc = cam.Yc; key.s = cam.s; key.W = cam.W; key.H = cam.H; key.exag = g_exag; key.relief = relief; key.valid = true;
	key.dem_gen = dem.generation;
	if (g_geometry.same(key))
		return true;
	n3d::build_surroundings(cam, dem, view, kAround, g_terrain);
	if (!upload_grid(ctx, g.vb_around))
		return false;
	n3d::build_terrain(cam, dem, view, kGridX, kGridY, g_terrain);
	if (!upload_grid(ctx, g.vb_terrain))
		return false;
	D3D11_MAPPED_SUBRESOURCE sm = {};
	if (FAILED(ctx->Map(g.slab_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &sm)))
		return false;
	for (int j = 0; j <= kGridY; ++j)
	{
		float *row = reinterpret_cast<float *>(static_cast<uint8_t *>(sm.pData) + size_t(j) * sm.RowPitch);
		for (int i = 0; i <= kGridX; ++i)
			row[i] = g_terrain[size_t(j) * (kGridX + 1) + i].z;
	}
	ctx->Unmap(g.slab_tex, 0);
	g_geometry = key;
	return true;
}

double frac(double v) { return v - std::floor(v); }

// How far from the eye (across the ground) the railway model and the buildings are drawn
// (View3D::models_reach).
double object_range(const n3d::View3D &view, double lat_scale) { return view.models_reach(lat_scale); }

const FLOAT *factor_none()
{
	static const FLOAT f[4] = { 0, 0, 0, 0 };
	return f;
}

// ---------------------------------------------------------------- streamed map data
//
// Elevation for anywhere in the world, and the buildings and roads of the area in view, are
// read from the game's own archives (resources/maps) by a background thread (loader.h). The
// render thread asks for what the current view needs every frame, takes finished tiles a few
// at a time, and drops what has not been used for a while.
n3d::TileLoader g_loader;
bool g_streaming = false;
struct TileState { uint8_t status = 0; uint8_t detail = 0; uint64_t retry = 0; }; // 1 loaded, 2 not in the archive, 3 failed, 4 no room on the card (asked for again from frame `retry` on)
std::unordered_map<uint64_t, TileState> g_tile_state;
std::unordered_map<uint64_t, uint64_t> g_dem_used; // elevation tile -> last frame it was needed

struct GpuTile
{
	ID3D11Buffer *vb = nullptr, *ib = nullptr, *lamps = nullptr;
	ID3D11Buffer *road_vb = nullptr, *road_ib = nullptr, *tlights = nullptr; // the roads in 3D, the traffic lights
	UINT n_idx = 0, n_tall = 0, n_mid = 0, n_lamps = 0, n_road = 0, n_tlights = 0;
	UINT fam_first[n3d::bfam::count] = {}, fam_n[n3d::bfam::count][3] = {}; // its buildings' indices by family (TileMesh)
	bool rail_cut = false; // its buildings made room for the player's railway when it was read (railcut.h)
	std::shared_ptr<n3d::RoadNet> net; // for the traffic
	std::shared_ptr<const std::vector<n3d::BoatSpot>> boats; // boats on its water
	uint32_t rail_over = 0, rail_under = 0, rail_level = 0; // where its roads pass over or under the railway, or cross it on the level
	uint32_t rail_raised = 0, rail_covered = 0;             // bridges raised to clear a train over the track; roads under the railway's bed (no cars there)
	size_t bytes = 0;
	uint64_t used = 0;
	uint8_t detail = 0;
	void release()
	{
		safe_release(vb); safe_release(ib); safe_release(lamps); safe_release(road_vb); safe_release(road_ib); safe_release(tlights);
		net.reset();
		boats.reset();
	}
};
std::unordered_map<uint64_t, GpuTile> g_gpu_tiles;
size_t g_gpu_bytes = 0;
struct TileDraw { const GpuTile *t; float ox, oy; UINT n; float thr = 0; uint8_t level = 0; }; // thr: how tall a building must be to be among the n indices drawn; level: which of them (0 all, 1 of 15 m or more, 2 of 40 m)
// A tile's buildings as far as the view wants them: all their faces, or one family's (buildings.h bfam).
// The indices drawn.
UINT draw_tile_buildings(ID3D11DeviceContext *ctx, const TileDraw &d, int family = -1)
{
	if (family < 0 && d.level == 0)
	{
		ctx->DrawIndexed(d.t->n_idx, 0, 0);
		return d.t->n_idx;
	}
	UINT drawn = 0;
	for (int f = 0; f < n3d::bfam::count; ++f)
	{
		const UINT n = d.t->fam_n[f][d.level];
		if ((family < 0 || f == family) && n > 0)
		{
			ctx->DrawIndexed(n, d.t->fam_first[f], 0);
			drawn += n;
		}
	}
	return drawn;
}
std::vector<TileDraw> g_tile_draws;
double g_building_rise = 0;
double g_view_reach = 0; // how far the land was drawn last frame (View3D::reach): what elevation is asked for
int g_tiles_wanted = 0, g_tiles_drawn = 0, g_lamps_drawn = 0, g_tiles_culled = 0; // (culled: tile draws left out, in the picture and the shadow maps, as not seen)

void release_gpu_tiles()
{
	for (auto &kv : g_gpu_tiles)
	{
		kv.second.release();
	}
	g_gpu_tiles.clear();
	g_tile_draws.clear();
	g_gpu_bytes = 0;
	for (auto it = g_tile_state.begin(); it != g_tile_state.end();)
		it = (it->first >> 62) == 1 ? g_tile_state.erase(it) : std::next(it);
}

void load_tracks(const wchar_t *path)
{
	if (FILE *f = _wfopen(path, L"rb"))
	{
		g_tracks_ok = g_tracks.load(f);
		fclose(f);
	}
	size_t placed = 0;
	for (const n3d::TrackSignal &sg : g_tracks.signals)
		placed += sg.edge >= 0 ? 1 : 0;
	g_mids.points.clear();
	g_mids.T = 0;
	for (const n3d::TrackEdge &e : g_tracks.edges)
	{
		const n3d::TrackNode &A = g_tracks.nodes[size_t(e.a)], &B = g_tracks.nodes[size_t(e.b)];
		g_mids.points.push_back({ (A.x + B.x) * 0.5, (A.y + B.y) * 0.5 });
	}
	logf("tracks: %s, %zu nodes, %zu edges (%zu in tunnels or on viaducts), %zu platforms, %zu signals (%zu on a track)", g_tracks_ok ? "loaded" : "no nimby3d_tracks.bin (the railway stays as painted on the ground)",
		g_tracks.nodes.size(), g_tracks.edges.size(), g_tracks.structure_edges, g_tracks.platforms.size(), g_tracks.signals.size(), placed);
	// the track on the ground (built, not a blueprint; a platform's own edge carries no track), for
	// the roads to cross; tiles read before this get their roads again
	// The save's nodes are the corners of a control polygon: the track runs through the middle of
	// each edge and rounds each node (a quadratic curve with the node as its control point). The
	// track as it runs: from the middle of one edge round its node to the middle of the next.
	auto rails = std::make_shared<n3d::RailIndex>();
	auto any = std::make_shared<n3d::RailIndex>();
	n3d::rail_index_from_graph(g_tracks, *rails, *any);
	rails->lift_towers = g_air_rights;
	{
		// replay host only: a made-up track on the ground (N3D_FAKE_RAIL="lon0,lat0,lon1,lat1"), to see the roads cross it
		char fake[160] = "";
		double lo0, la0, lo1, la1;
		if (GetEnvironmentVariableA("N3D_FAKE_RAIL", fake, sizeof fake) > 0 && sscanf(fake, "%lf,%lf,%lf,%lf", &lo0, &la0, &lo1, &la1) == 4)
		{
			const auto merc = [](double lon, double lat, double &x, double &y) {
				x = lon / 360.0 * n3d::kWorld;
				y = std::log(std::tan(3.14159265358979 / 4.0 + lat * 3.14159265358979 / 360.0)) / (2.0 * 3.14159265358979) * n3d::kWorld;
			};
			double x0, y0, x1, y1;
			merc(lo0, la0, x0, y0);
			merc(lo1, la1, x1, y1);
			rails->add(x0, y0, x1, y1);
			logf("tracks: a made-up track on the ground for the replay, from %.5f,%.5f to %.5f,%.5f", lo0, la0, lo1, la1);
		}
	}
	const bool again = g_rails != nullptr;
	g_rails_any = any;
	g_rails_save = rails;
	g_rails_extra.clear();
	g_rails_extra_index = n3d::RailIndex();
	g_rails = rails;
	logf("tracks: %zu pieces of track (on the ground, viaducts, platforms) for the roads to cross and the buildings to make room for", rails->segs.size());
	if (g_streaming)
	{
		g_loader.set_rails(g_rails);
		if (again)
			release_gpu_tiles();
	}
}

void start_streaming()
{
	wchar_t maps[MAX_PATH] = L"";
	const DWORD n = GetEnvironmentVariableW(L"N3D_MAPS", maps, MAX_PATH);
	if (n == 0 || n >= MAX_PATH)
	{
		wchar_t exe[MAX_PATH];
		GetModuleFileNameW(nullptr, exe, MAX_PATH);
		if (wchar_t *slash = wcsrchr(exe, L'\\'))
			*slash = 0;
		swprintf(maps, MAX_PATH, L"%ls\\resources\\maps", exe);
	}
	wchar_t probe[MAX_PATH];
	swprintf(probe, MAX_PATH, L"%ls\\dem400.pmtiles", maps);
	if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES)
	{
		logf("map archives: none at %ls (terrain only where the install exported it; no buildings)", maps);
		return;
	}
	// (the module is pinned in ensure_started: the reader threads run its code)
	g_streaming = g_loader.start(maps);
	if (g_streaming && g_rails)
		g_loader.set_rails(g_rails);
	logf("map archives: reading from %ls%s", maps, g_streaming ? "" : " FAILED to start the reader");
	// the style the game draws its map in, for the land's own chunks
	if (g_streaming && g_ground_on)
	{
		wchar_t style_path[MAX_PATH];
		swprintf(style_path, MAX_PATH, L"%ls\\..\\styles\\mod.txt", maps);
		std::vector<char> text;
		if (FILE *f = _wfopen(style_path, L"rb"))
		{
			char buf[4096];
			size_t n;
			while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (size_t(4) << 20))
				text.insert(text.end(), buf, buf + n);
			fclose(f);
		}
		auto style = std::make_shared<n3d::GStyle>();
		if (!text.empty() && style->parse(text.data(), text.size()))
		{
			// the land's cover where the map has none (landcover.h): the land cover map and its
			// overview, beside nimby3d.ini (N3D_LANDCOVER_DIR: elsewhere, for the replay host)
			auto cover = open_land_cover();
			const bool ok = g_ground_loader.start(maps, style, 2, cover);
			logf("ground: %zu rules of the game's map style read from %ls; %s", style->rules.size(), style_path, ok ? "chunks are drawn on 2 threads" : "the threads could NOT start: the land is drawn from the game's picture");
		}
		else
			logf("ground: no map style at %ls: the land is drawn from the game's picture", style_path);
	}
}

// The global land cover map (landcover.h) and its overview, if they are there: files read by
// the chunk threads, a block at a time (one handle each, reads under a lock).
struct SharedFile
{
	FILE *f = nullptr;
	SRWLOCK lock = SRWLOCK_INIT;
	~SharedFile() { if (f) fclose(f); }
	bool read(uint64_t at, size_t n, uint8_t *out)
	{
		AcquireSRWLockExclusive(&lock);
		const bool ok = f != nullptr && _fseeki64(f, int64_t(at), SEEK_SET) == 0 && fread(out, 1, n, f) == n;
		ReleaseSRWLockExclusive(&lock);
		return ok;
	}
};
std::shared_ptr<n3d::LandCover> g_land_cover;
std::shared_ptr<n3d::LandCover> open_land_cover()
{
	wchar_t dir[MAX_PATH];
	const DWORD got = GetEnvironmentVariableW(L"N3D_LANDCOVER_DIR", dir, MAX_PATH);
	if (got == 0 || got >= MAX_PATH)
		wcsncpy(dir, g_dir, MAX_PATH - 1), dir[MAX_PATH - 1] = 0;
	const auto open = [&](const wchar_t *name) {
		wchar_t path[MAX_PATH];
		swprintf(path, MAX_PATH, L"%ls\\%ls", dir, name);
		auto sf = std::make_shared<SharedFile>();
		sf->f = _wfopen(path, L"rb");
		return sf->f != nullptr ? sf : nullptr;
	};
	auto full = open(L"nimby3d_landcover.tif"), over = open(L"nimby3d_landcover.bin");
	if (!full && !over)
	{
		logf("land cover: no nimby3d_landcover.tif or nimby3d_landcover.bin in %ls: where the map says nothing of the land, it stays bare", dir);
		return nullptr;
	}
	auto lc = std::make_shared<n3d::LandCover>();
	std::string why;
	const n3d::FileRead rf = full ? n3d::FileRead([full](uint64_t at, size_t n, uint8_t *out) { return full->read(at, n, out); }) : n3d::FileRead();
	const n3d::FileRead ro = over ? n3d::FileRead([over](uint64_t at, size_t n, uint8_t *out) { return over->read(at, n, out); }) : n3d::FileRead();
	if (!lc->open(rf, ro, why))
	{
		logf("land cover: the files in %ls cannot be read (%s): the land stays bare where the map says nothing", dir, why.c_str());
		return nullptr;
	}
	const n3d::TiffImage &im = lc->full_image();
	logf("land cover: %s%s; overview %s (%zu levels) | the Copernicus Global Land Service's 100 m land cover of 2019 (CC BY 4.0) under the map's own covers",
		rf ? "the 100 m map " : "no 100 m map", rf ? (std::to_string(im.w) + " x " + std::to_string(im.h) + ", " + (im.tile_w ? "tiled" : "in strips")).c_str() : "",
		lc->levels().empty() ? "none" : "in use", lc->levels().size());
	g_land_cover = lc;
	return lc;
}

// Takes finished tiles from the reader: elevation into the height table, buildings and lamps
// into vertex buffers.
void take_loaded_tiles(ID3D11Device *dev)
{
	if (!g_streaming)
		return;
	g_loader.set_frame(uint32_t(g_frame));
	n3d::TileResult r;
	// Up to 8 a frame, but no more than a few megabytes of buildings and roads: a city's tiles of
	// some tens of megabytes each, all sent to the card in one frame, stopped the game for hundreds
	// of milliseconds.
	size_t sent = 0;
	for (int taken = 0; taken < 8 && sent < (size_t(8) << 20) && g_loader.poll(r); ++taken)
	{
		const uint64_t k = r.id.key();
		TileState &st = g_tile_state[k];
		if (r.id.kind == 0)
		{
			if (r.status == 1 && r.heights && (g_dem.px == 0 || g_dem.px == r.px))
			{
				g_dem.px = r.px;
				g_dem.put(r.id.z, r.id.x, r.id.y, r.heights);
				g_dem_ok = true;
				st.status = 1;
			}
			else if (r.status == 0)
			{
				g_dem.put(r.id.z, r.id.x, r.id.y, std::make_shared<std::vector<uint16_t>>()); // nothing in the archive: open sea
				st.status = 2;
			}
			else
				st.status = 3;
			g_dem_used[n3d::Dem::key(r.id.z, r.id.x, r.id.y)] = g_frame;
			continue;
		}
		if (r.status != 1 || !r.mesh)
		{
			static int failures_said = 0;
			if (r.status < 0 && !r.note.empty() && failures_said++ < 10)
				logf("map tiles: tile %u/%u/%u could not be made: %s", unsigned(r.id.z), unsigned(r.id.x), unsigned(r.id.y), r.note.c_str());
			st.status = r.status == 0 ? 2 : 3;
			continue;
		}
		const n3d::TileMesh &m = *r.mesh;
		sent += m.verts.size() * sizeof(n3d::BuildingVertex) + m.idx.size() * sizeof(uint32_t) + m.roads.verts.size() * sizeof(n3d::RoadVertex);
		GpuTile t;
		bool ok = true;
		if (!m.idx.empty() && !m.verts.empty())
		{
			D3D11_BUFFER_DESC vd = {};
			vd.ByteWidth = UINT(m.verts.size() * sizeof(n3d::BuildingVertex)); vd.Usage = D3D11_USAGE_IMMUTABLE; vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA vi = { m.verts.data(), 0, 0 };
			D3D11_BUFFER_DESC id = {};
			id.ByteWidth = UINT(m.idx.size() * sizeof(uint32_t)); id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
			D3D11_SUBRESOURCE_DATA ii = { m.idx.data(), 0, 0 };
			ok = SUCCEEDED(dev->CreateBuffer(&vd, &vi, &t.vb)) && SUCCEEDED(dev->CreateBuffer(&id, &ii, &t.ib));
			t.n_idx = UINT(m.idx.size()); t.n_tall = m.idx_tall; t.n_mid = m.idx_mid;
			for (int f = 0; f < n3d::bfam::count; ++f)
			{
				t.fam_first[f] = m.fam_first[f];
				for (int l = 0; l < 3; ++l)
					t.fam_n[f][l] = m.fam_n[f][l];
			}
			t.bytes += vd.ByteWidth + id.ByteWidth;
		}
		if (ok && !m.lamps.empty())
		{
			D3D11_BUFFER_DESC ld = {};
			ld.ByteWidth = UINT(m.lamps.size() * sizeof(n3d::LampInstance)); ld.Usage = D3D11_USAGE_IMMUTABLE; ld.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA li = { m.lamps.data(), 0, 0 };
			ok = SUCCEEDED(dev->CreateBuffer(&ld, &li, &t.lamps));
			t.n_lamps = UINT(m.lamps.size());
			t.bytes += ld.ByteWidth;
		}
		if (ok && !m.roads.idx.empty())
		{
			D3D11_BUFFER_DESC vd = {};
			vd.ByteWidth = UINT(m.roads.verts.size() * sizeof(n3d::RoadVertex)); vd.Usage = D3D11_USAGE_IMMUTABLE; vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA vi = { m.roads.verts.data(), 0, 0 };
			D3D11_BUFFER_DESC id = {};
			id.ByteWidth = UINT(m.roads.idx.size() * sizeof(uint32_t)); id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
			D3D11_SUBRESOURCE_DATA ii = { m.roads.idx.data(), 0, 0 };
			ok = SUCCEEDED(dev->CreateBuffer(&vd, &vi, &t.road_vb)) && SUCCEEDED(dev->CreateBuffer(&id, &ii, &t.road_ib));
			t.n_road = UINT(m.roads.idx.size());
			t.bytes += vd.ByteWidth + id.ByteWidth;
			if (ok && !m.roads.lights.empty())
			{
				D3D11_BUFFER_DESC ld = {};
				ld.ByteWidth = UINT(m.roads.lights.size() * sizeof(n3d::LightInstance)); ld.Usage = D3D11_USAGE_IMMUTABLE; ld.BindFlags = D3D11_BIND_VERTEX_BUFFER;
				D3D11_SUBRESOURCE_DATA li = { m.roads.lights.data(), 0, 0 };
				ok = SUCCEEDED(dev->CreateBuffer(&ld, &li, &t.tlights));
				t.n_tlights = UINT(m.roads.lights.size());
				t.bytes += ld.ByteWidth;
			}
			t.net = m.roads.net;
			t.rail_over = m.roads.overpasses;
			t.rail_under = m.roads.underpasses;
			t.rail_level = m.roads.level_crossings;
			t.rail_raised = m.roads.overpasses_raised;
			t.rail_covered = m.roads.roads_under_track;
		}
		if (ok && !m.boats.empty())
			t.boats = std::make_shared<const std::vector<n3d::BoatSpot>>(m.boats);
		if (!ok)
		{
			// (no room on the card just now: asked for again later rather than left without buildings for good)
			t.release();
			st.status = 4;
			st.retry = g_frame + 600;
			continue;
		}
		t.detail = r.id.detail;
		t.used = g_frame;
		t.rail_cut = m.rail_cut;
		if (m.rail_cut)
		{
			g_rail_cut_parts += m.rail_cut_parts; g_rail_removed += m.rail_removed; g_rail_fins += m.rail_fins; g_rail_lifted += m.rail_lifted; g_rail_columns += m.rail_columns;
			++g_rail_cut_tiles;
		}
		// read with the railway as it is now: no longer waiting to be read again
		if (r.rails != nullptr && r.rails == static_cast<const void *>(g_rails.get()))
		{
			if (g_tiles_refresh.erase(k))
				++g_rails_extra_reloads;
		}
		const auto old = g_gpu_tiles.find(k);
		if (old != g_gpu_tiles.end())
		{
			old->second.release();
			g_gpu_bytes -= old->second.bytes;
		}
		g_tile_draws.clear(); // may point at the tile just replaced
		g_gpu_tiles[k] = t;
		g_gpu_bytes += t.bytes;
		st.status = 1;
		st.detail = r.id.detail;
	}
}

// Takes chunk pictures the threads have drawn (at most `most`) and puts them on the card.
void ground_take(ID3D11DeviceContext *ctx, int most)
{
	n3d::GroundResult r;
	for (int taken = 0; taken < most && g_ground_loader.poll(r); ++taken)
	{
		if (r.status != 1 || r.texels.size() < n3d::chunk_mip_offset(n3d::kChunkMips))
		{
			++g_ground_dropped;
			continue;
		}
		const int slot = g_ground.place(r.id, g_frame);
		if (slot < 0)
		{
			++g_ground_dropped; // every picture there is needed more
			continue;
		}
		for (int m = 0; m < n3d::kChunkMips; ++m)
		{
			const int s = n3d::chunk_mip_size(m);
			ctx->UpdateSubresource(g.gnd_tex, D3D11CalcSubresource(UINT(m), UINT(slot), n3d::kChunkMips), nullptr, r.texels.data() + n3d::chunk_mip_offset(m), UINT(s * 4), UINT(s * s * 4));
		}
		++g_ground_taken;
	}
}

// ---------------------------------------------------------------- labels standing upright
//
// The game draws its labels (station and train tags, place names) flat on the screen for its 2D
// view; laid on the 3D ground they were stretched slabs of letters. So each frame the label
// layer is shrunk eight times on the card and read back a couple of frames later (no waiting),
// and the labels are found in it as blobs of covered pixels: each one's place on the map and
// its size on screen. They are then drawn as signs standing over those places, turned to the
// eye, each showing its own part of the current label layer. In the track tools the label layer
// holds the track being laid and its handles, which are not labels: a layer with a blob that big
// is laid on the ground as before.
// A label as it was found, and as it is shown: matched from one reading to the next, its place
// and size eased towards what was found, faded in when it appears and out when it is gone (a
// label the game drops for a moment, or one found as two pieces, no longer flickers).
struct UprightLabel { double x, y; float hw, hh; float alpha = 0; int missed = 0; bool seen = false; };
std::vector<UprightLabel> g_upright;  // where the labels stand on the map, their half sizes in pixels
std::vector<UprightLabel> g_found;    // the last reading
bool g_labels_tool = false;           // the last layer looked at held more than labels
struct LabelStage { bool pending = false; n3d::Camera cam; UINT w = 0, h = 0, tw = 0, th = 0; };
LabelStage g_label_stage[3];
int g_label_stage_next = 0, g_label_finds = 0, g_label_tool_finds = 0, g_upright_drawn = 0;

// Blobs of covered texels in the shrunk layer (one texel of slack, so the parts of a label hold together).
void find_labels(const uint8_t *px, UINT pitch, const LabelStage &st)
{
	const int w = int(st.w), h = int(st.h);
	static std::vector<uint8_t> on;
	static std::vector<int> parent;
	on.assign(size_t(w) * h, 0);
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
			if (px[size_t(y) * pitch + x] > 24)
				for (int dy = -1; dy <= 1; ++dy)
					for (int dx = -1; dx <= 1; ++dx)
					{
						const int xx = x + dx, yy = y + dy;
						if (xx >= 0 && yy >= 0 && xx < w && yy < h)
							on[size_t(yy) * w + xx] = 1;
					}
	parent.assign(size_t(w) * h, -1);
	const auto root = [&](int i) { while (parent[size_t(i)] != i) { parent[size_t(i)] = parent[size_t(parent[size_t(i)])]; i = parent[size_t(i)]; } return i; };
	const auto join = [&](int a, int b) { a = root(a); b = root(b); if (a != b) parent[size_t(a < b ? b : a)] = a < b ? a : b; };
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
		{
			const int i = y * w + x;
			if (!on[size_t(i)])
				continue;
			parent[size_t(i)] = i;
			if (x > 0 && on[size_t(i - 1)]) join(i, i - 1);
			if (y > 0)
			{
				if (on[size_t(i - w)]) join(i, i - w);
				if (x > 0 && on[size_t(i - w - 1)]) join(i, i - w - 1);
				if (x + 1 < w && on[size_t(i - w + 1)]) join(i, i - w + 1);
			}
		}
	struct Box { int x0, y0, x1, y1, n; };
	static std::unordered_map<int, Box> boxes;
	boxes.clear();
	size_t covered = 0;
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
		{
			const int i = y * w + x;
			if (!on[size_t(i)])
				continue;
			++covered;
			const int r = root(i);
			auto it = boxes.find(r);
			if (it == boxes.end())
				boxes[r] = { x, y, x, y, 1 };
			else
			{
				Box &b = it->second;
				b.x0 = std::min(b.x0, x); b.y0 = std::min(b.y0, y); b.x1 = std::max(b.x1, x); b.y1 = std::max(b.y1, y); ++b.n;
			}
		}
	// something far bigger than a label: the track tools' drawings are in the layer
	bool tool = covered > size_t(w) * h * 15 / 100;
	for (const auto &kv : boxes)
		tool = tool || (kv.second.x1 - kv.second.x0) > w * 2 / 5 || (kv.second.y1 - kv.second.y0) > h * 2 / 5;
	g_labels_tool = tool;
	++g_label_finds;
	g_label_tool_finds += tool ? 1 : 0;
	g_found.clear();
	if (tool)
	{
		g_upright.clear();
		return;
	}
	const double sx = double(st.tw) / double(w), sy = double(st.th) / double(h);
	for (const auto &kv : boxes)
	{
		const Box &b = kv.second;
		if (b.n < 3 || g_upright.size() >= kUprightMax)
			continue;
		// texels to the layer's pixels, the slack taken off again and a little margin given
		const double x0 = (b.x0 + 1) * sx - 4, x1 = b.x1 * sx + 4, y0 = (b.y0 + 1) * sy - 4, y1 = b.y1 * sy + 4;
		const double u = (x0 + x1) * 0.5 / double(st.tw), v = (y0 + y1) * 0.5 / double(st.th);
		UprightLabel L;
		L.x = st.cam.Xc + (u - 0.5) * st.cam.W / st.cam.s;
		L.y = st.cam.Yc - (v - 0.5) * st.cam.H / st.cam.s;
		L.hw = float(std::max(4.0, (x1 - x0) * 0.5));
		L.hh = float(std::max(4.0, (y1 - y0) * 0.5));
		g_found.push_back(L);
	}
	// Each label shown takes the nearest found within its own size (on the map, at that
	// reading's scale); found ones nobody took are new labels.
	const double mpp = st.cam.W / (st.cam.s * double(st.tw)); // map metres per pixel of the layer
	for (UprightLabel &L : g_upright)
		L.seen = false;
	std::vector<uint8_t> taken(g_found.size(), 0);
	for (UprightLabel &L : g_upright)
	{
		int best = -1;
		double bd = 1e30;
		for (size_t i = 0; i < g_found.size(); ++i)
		{
			if (taken[i])
				continue;
			const double dx = (g_found[i].x - L.x) / mpp, dy = (g_found[i].y - L.y) / mpp;
			const double reach_x = std::max(double(L.hw), double(g_found[i].hw)) + 10.0, reach_y = std::max(double(L.hh), double(g_found[i].hh)) + 10.0;
			if (std::fabs(dx) > reach_x || std::fabs(dy) > reach_y)
				continue;
			const double d = dx * dx + dy * dy;
			if (d < bd)
			{
				bd = d;
				best = int(i);
			}
		}
		if (best < 0)
			continue;
		taken[size_t(best)] = 1;
		const UprightLabel &F = g_found[size_t(best)];
		L.x += (F.x - L.x) * 0.35;
		L.y += (F.y - L.y) * 0.35;
		L.hw += (F.hw - L.hw) * (F.hw > L.hw ? 0.6f : 0.25f); // grows quickly (a label never cut short), shrinks slowly
		L.hh += (F.hh - L.hh) * (F.hh > L.hh ? 0.6f : 0.25f);
		L.seen = true;
		L.missed = 0;
	}
	for (size_t i = 0; i < g_found.size(); ++i)
		if (!taken[i] && g_upright.size() < kUprightMax)
		{
			UprightLabel L = g_found[i];
			L.alpha = 0;
			L.seen = true;
			g_upright.push_back(L);
		}
	for (UprightLabel &L : g_upright)
		if (!L.seen)
			++L.missed;
	g_upright.erase(std::remove_if(g_upright.begin(), g_upright.end(), [](const UprightLabel &L) { return L.missed > 8 && L.alpha <= 0.02f; }), g_upright.end());
}

// Shrinks this frame's label layer into a free read-back slot, and reads the oldest one done.
void label_readback(ID3D11Device *dev, ID3D11DeviceContext *ctx, const D3D11_TEXTURE2D_DESC &td)
{
	if (g.ps_label_small == nullptr || g.label_srv == nullptr)
		return;
	const UINT w = std::max(1u, td.Width / 8), h = std::max(1u, td.Height / 8);
	static uint64_t failed_at = 0;
	static UINT failed_w = 0, failed_h = 0;
	if (g.lbl_small == nullptr && failed_w == w && failed_h == h && g_frame - failed_at < 600)
		return; // (failed for this size: tried again now and then, not every frame)
	if (g.lbl_small == nullptr || g.lbl_w != w || g.lbl_h != h)
	{
		safe_release(g.lbl_small_rtv); safe_release(g.lbl_small);
		for (ID3D11Texture2D *&t : g.lbl_stage) safe_release(t);
		for (LabelStage &s : g_label_stage) s.pending = false;
		D3D11_TEXTURE2D_DESC d = {};
		d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8_UNORM; d.SampleDesc.Count = 1;
		d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET;
		bool ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &g.lbl_small)) && SUCCEEDED(dev->CreateRenderTargetView(g.lbl_small, nullptr, &g.lbl_small_rtv));
		d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		for (ID3D11Texture2D *&t : g.lbl_stage)
			ok = ok && SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &t));
		if (!ok)
		{
			safe_release(g.lbl_small_rtv); safe_release(g.lbl_small);
			for (ID3D11Texture2D *&t : g.lbl_stage) safe_release(t);
			failed_at = g_frame; failed_w = w; failed_h = h;
			return;
		}
		g.lbl_w = w; g.lbl_h = h;
	}
	// the oldest slot that was filled, if the card is done with it
	for (int k = 1; k <= 3; ++k)
	{
		const int i = (g_label_stage_next + k) % 3;
		LabelStage &s = g_label_stage[i];
		if (!s.pending)
			continue;
		D3D11_MAPPED_SUBRESOURCE m = {};
		if (ctx->Map(g.lbl_stage[i], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) == S_OK)
		{
			find_labels(static_cast<const uint8_t *>(m.pData), m.RowPitch, s);
			ctx->Unmap(g.lbl_stage[i], 0);
			s.pending = false;
		}
		break;
	}
	// this frame's layer into the next slot, unless that one is still waiting to be read
	LabelStage &s = g_label_stage[g_label_stage_next];
	if (s.pending)
		return;
	const D3D11_VIEWPORT vp = { 0, 0, float(w), float(h), 0, 1 };
	const FLOAT factor[4] = { 0, 0, 0, 0 };
	ctx->OMSetRenderTargets(1, &g.lbl_small_rtv, nullptr);
	ctx->RSSetViewports(1, &vp);
	ctx->RSSetState(g.rs);
	ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
	ctx->OMSetDepthStencilState(g.dss_off, 0);
	ctx->IASetInputLayout(nullptr);
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->VSSetShader(g.vs_full, nullptr, 0);
	ctx->PSSetShader(g.ps_label_small, nullptr, 0);
	ctx->PSSetShaderResources(14, 1, &g.label_srv);
	ctx->Draw(3, 0);
	ID3D11ShaderResourceView *none = nullptr;
	ctx->PSSetShaderResources(14, 1, &none);
	ID3D11RenderTargetView *no_target = nullptr;
	ctx->OMSetRenderTargets(1, &no_target, nullptr);
	ctx->CopyResource(g.lbl_stage[g_label_stage_next], g.lbl_small);
	s.pending = true;
	s.cam = g_label_cam;
	s.w = w; s.h = h; s.tw = td.Width; s.th = td.Height;
	g_label_stage_next = (g_label_stage_next + 1) % 3;
}

// Picks this frame's chunks (ground.h), sends the card what changed, asks the threads for the
// pictures still missing and fills in the scene's constants. False if there is nothing to draw.
bool ground_frame(ID3D11DeviceContext *ctx, const n3d::Camera &cam, const n3d::View3D &view, const n3d::Dem &dem, UINT height_px, SceneConstants &sc, bool test)
{
	n3d::GroundView gv;
	gv.Xc = cam.Xc; gv.Yc = cam.Yc;
	gv.tx = view.shift_x; gv.ty = view.shift_y;
	gv.eye = view.eye; gv.zscale = view.zscale; gv.target_z = view.target_z;
	gv.pixel = 2.0 * view.tan_half / double(height_px > 0 ? height_px : 1080);
	gv.reach = view.reach;
	gv.threshold = g_ground_detail * std::max(1.0, double(height_px) / 1440.0);
	gv.view = &view;
	gv.frame = g_frame;
	gv.build_budget = test ? 1000000 : 24;
	g_ground.select(gv, dem);
	for (const n3d::GroundSet::Upload &u : g_ground.uploads)
		ctx->UpdateSubresource(g.gnd_hgt, D3D11CalcSubresource(0, UINT(u.slot), 1), nullptr, u.h.data(), UINT(n3d::kGroundHeightSide * 8), UINT(n3d::kGroundHeightSide * n3d::kGroundHeightSide * 8));
	g_ground_built += g_ground.built + g_ground.rebuilt;
	const size_t n = std::min(g_ground.leaves.size(), size_t(kGroundMaxLeaves));
	if (n == 0)
		return false;
	D3D11_MAPPED_SUBRESOURCE mi = {};
	if (FAILED(ctx->Map(g.gnd_inst, 0, D3D11_MAP_WRITE_DISCARD, 0, &mi)))
		return false;
	memcpy(mi.pData, g_ground.leaves.data(), n * sizeof(n3d::GroundInstance));
	ctx->Unmap(g.gnd_inst, 0);
	g.gnd_leaves = UINT(n);
	if (g_ground.table != g_ground_table_sent)
	{
		ctx->UpdateSubresource(g.gnd_page, 0, nullptr, g_ground.table.data(), UINT(n3d::kGroundWindow * 4), 0);
		g_ground_table_sent = g_ground.table;
	}
	// the pictures still missing, the most needed first, as many as there is room for
	g_ground_loader.set_frame(uint32_t(g_frame));
	const size_t ask = std::min(g_ground.wanted.size(), size_t(g.gnd_slots));
	for (size_t i = 0; i < ask; ++i)
		g_ground_loader.want(g_ground.wanted[i].id, uint32_t(g_frame), -g_ground.wanted[i].need);
	sc.gnd[0] = 1.f;
	sc.gnd[2] = float(g_ground.leaf_hi);
	sc.gnd[3] = float(g_ground.leaf_lo);
	for (int k = 0; k < n3d::kGroundLevels; ++k)
	{
		const double S = n3d::GroundChunk{ n3d::kGroundMinZ + k, 0, 0 }.size();
		sc.lvl[k][0] = float(cam.Xc + n3d::kWorld * 0.5 - double(g_ground.win_x[k]) * S);
		sc.lvl[k][1] = float(n3d::kWorld * 0.5 - cam.Yc - double(g_ground.win_y[k]) * S);
		sc.lvl[k][2] = float(1.0 / S);
		sc.lvl[k][3] = 0.f;
	}
	g_ground_leaves = n;
	g_ground_wanted = g_ground.wanted.size();
	return true;
}

// Picks the elevation level that suits the zoom (a height sample about every grid line of
// the terrain mesh) and asks for the tiles within reach of the view.
void request_elevation(const n3d::Camera &cam)
{
	if (!g_streaming || !g_loader.has_dem || !cam.locked)
		return;
	const double half_w = first_person() && g_view_range_w > 0 ? g_view_range_w : cam.W / (2.0 * cam.s), reach = std::max(12.0 * half_w, g_view_reach), W = n3d::kWorld;
	int z = int(std::floor(std::log2(W / (434.0 * (2.0 * half_w / kGridX))) + 0.5));
	z = z < 0 ? 0 : (z > 8 ? 8 : z);
	int64_t x0 = 0, x1 = 0, y0 = 0, y1 = 0, n = 1;
	for (;; --z)
	{
		n = int64_t(1) << z;
		const double T = W / double(n);
		x0 = int64_t(std::floor((cam.Xc - reach + W * 0.5) / T)); x1 = int64_t(std::floor((cam.Xc + reach + W * 0.5) / T));
		y0 = int64_t(std::floor((W * 0.5 - (cam.Yc + reach)) / T)); y1 = int64_t(std::floor((W * 0.5 - (cam.Yc - reach)) / T));
		if (y0 < 0) y0 = 0;
		if (y1 > n - 1) y1 = n - 1;
		if (x1 - x0 + 1 > n) { x0 = 0; x1 = n - 1; }
		if (z == 0 || (x1 - x0 + 1) * (y1 - y0 + 1) <= 36)
			break;
	}
	if (g_dem.zoom != z)
	{
		g_dem.zoom = z;
		g_dem.cache_.valid = false;
		++g_dem.generation;
	}
	const double T = W / double(n), cx = (cam.Xc + W * 0.5) / T, cy = (W * 0.5 - cam.Yc) / T;
	for (int64_t y = y0; y <= y1; ++y)
		for (int64_t x = x0; x <= x1; ++x)
		{
			const int64_t xx = ((x % n) + n) % n;
			const uint64_t dk = n3d::Dem::key(z, xx, y);
			g_dem_used[dk] = g_frame;
			if (g_dem.tiles.find(dk) != g_dem.tiles.end())
				continue;
			n3d::TileId id;
			id.kind = 0; id.z = uint8_t(z); id.x = uint32_t(xx); id.y = uint32_t(y);
			const auto st = g_tile_state.find(id.key());
			if (st != g_tile_state.end() && st->second.status == 3)
				continue; // failed once: do not keep asking
			const double dx = double(x) + 0.5 - cx, dy = double(y) + 0.5 - cy;
			g_loader.want(id, uint32_t(g_frame), float(dx * dx + dy * dy));
		}
	// let go of tiles nothing has needed for a good while
	if (g_frame % 240 == 0 && g_dem.tiles.size() > 380)
	{
		std::vector<uint64_t> old;
		for (const auto &kv : g_dem.tiles)
		{
			const auto u = g_dem_used.find(kv.first);
			if (u == g_dem_used.end() || u->second + 1500 < g_frame)
				old.push_back(kv.first);
		}
		for (uint64_t k : old)
		{
			n3d::TileId id;
			id.kind = 0; id.z = uint8_t(k >> 58); id.x = uint32_t((k >> 29) & 0x1fffffff); id.y = uint32_t(k & 0x1fffffff);
			g_dem.erase(k);
			g_dem_used.erase(k);
			g_tile_state.erase(id.key());
		}
	}
}

// Lists the building tiles the eye sees within `range` of it (across the ground), nearest first
// for the reader, and asks for the ones not loaded. Buildings exist at tile zoom 14 only: of the
// tiles, the 48 nearest the eye get every building, the rest only the taller ones, and none beyond
// 170 or so far off that even a tall one would be under two pixels. (Until the 3D camera was its
// own, the range was measured from the middle of the 2D view, and a 2D view spanning more than 170
// tiles had no buildings at all, however close the eye was to some.)
void gather_buildings(const n3d::Camera &cam, const n3d::View3D &view, double lat_scale, double range)
{
	g_tile_draws.clear();
	g_tiles_wanted = 0;
	g_building_rise = 0;
	if (!g_streaming || !g_loader.has_osm || !g_buildings || !cam.locked)
		return;
	const int64_t n = 16384;
	const double W = n3d::kWorld, T = W / double(n);
	// the buildings rise as the eye comes down to them: from 30 km away from what it looks at to 20 km
	{
		const double away = view.dist / std::max(lat_scale, 1e-9), t = std::clamp((30000.0 - away) / 10000.0, 0.0, 1.0);
		g_building_rise = t * t * (3 - 2 * t);
		if (g_building_rise <= 0.0)
			return;
	}
	// the tiles within range of the eye that the view can see, nearest first
	struct Wanted { int64_t x, y; double d2, eye; };
	static std::vector<Wanted> wanted;
	wanted.clear();
	const double ex_w = cam.Xc + view.eye.x, ey_w = cam.Yc + view.eye.y; // the eye, across the ground
	const int64_t x0 = int64_t(std::floor((ex_w - range + W * 0.5) / T)), x1 = int64_t(std::floor((ex_w + range + W * 0.5) / T));
	int64_t y0 = int64_t(std::floor((W * 0.5 - (ey_w + range)) / T)), y1 = int64_t(std::floor((W * 0.5 - (ey_w - range)) / T));
	if (y0 < 0) y0 = 0;
	if (y1 > n - 1) y1 = n - 1;
	if ((x1 - x0 + 1) * (y1 - y0 + 1) > 4096)
		return;
	for (int64_t y = y0; y <= y1; ++y)
		for (int64_t x = x0; x <= x1; ++x)
		{
			// the tile's square, relative to the camera
			const double wx = double(x) * T - W * 0.5 - cam.Xc, ny = W * 0.5 - double(y) * T - cam.Yc;
			// its nearest point to the eye, across the ground
			const double hx = std::max({ 0.0, wx - view.eye.x, view.eye.x - (wx + T) }), hy = std::max({ 0.0, (ny - T) - view.eye.y, view.eye.y - ny });
			const double d2 = hx * hx + hy * hy;
			if (d2 > range * range)
				continue;
			// out of sight if all its corners (on the ground and well above it) are off the same side of the screen
			int off[5] = { 0, 0, 0, 0, 0 };
			for (int c = 0; c < 8; ++c)
			{
				const n3d::Vec3 pt{ wx + ((c & 1) ? T : 0), ny - ((c & 2) ? T : 0), view.target_z + ((c & 4) ? 400.0 * view.zscale : -50.0 * view.zscale) };
				double q[4];
				view.clip(pt, q);
				off[0] += q[0] < -q[3]; off[1] += q[0] > q[3]; off[2] += q[1] < -q[3]; off[3] += q[1] > q[3]; off[4] += q[3] <= 1e-6;
			}
			if (off[0] == 8 || off[1] == 8 || off[2] == 8 || off[3] == 8 || off[4] == 8)
				continue;
			// how far the tile's nearest point is from the eye
			const double ex = std::max({ 0.0, wx - view.eye.x, view.eye.x - (wx + T) }), ey = std::max({ 0.0, (ny - T) - view.eye.y, view.eye.y - ny });
			const double ez = std::max(0.0, view.eye.z - view.target_z);
			wanted.push_back({ x, y, d2, std::sqrt(ex * ex + ey * ey + ez * ez) });
		}
	// nearest the eye first: the 48 nearest get every building, the rest only the taller ones
	std::sort(wanted.begin(), wanted.end(), [](const Wanted &a, const Wanted &b) { return a.eye < b.eye; });
	// Buildings lower than about a pixel and a half where the tile is nearest the eye are left
	// out (by the tile's own distance: the foreground of a low view is many times closer than
	// what the view looks at, and its houses had been cut by the scale of the view's middle).
	const double px_per_m_at = cam.H / (2.0 * view.tan_half); // pixels per Mercator metre at unit distance
	const auto min_h_at = [&](double eye_dist) { return 1.5 * std::max(eye_dist, 1.0) / (px_per_m_at * lat_scale); };
	// none where even a tower of 80 m would be under that
	while (!wanted.empty() && min_h_at(wanted.back().eye) > 80.0)
		wanted.pop_back();
	if (wanted.size() > 170)
		wanted.resize(170);
	g_tiles_wanted = int(wanted.size());
	for (size_t wi = 0; wi < wanted.size(); ++wi)
	{
		const Wanted &w = wanted[wi];
		const uint8_t detail = wi < 48 ? 0 : 1;
		n3d::TileId id;
		id.kind = 1; id.z = 14; id.detail = detail; id.x = uint32_t(((w.x % n) + n) % n); id.y = uint32_t(w.y);
		const uint64_t k = id.key();
		const auto gt = g_gpu_tiles.find(k);
		bool fine_enough = false;
		if (gt != g_gpu_tiles.end())
		{
			GpuTile &t = gt->second;
			t.used = g_frame;
			fine_enough = t.detail <= detail;
			const double min_h = min_h_at(w.eye);
			const UINT shown = min_h <= 7.0 ? t.n_idx : (min_h <= 20.0 ? t.n_mid : t.n_tall);
			const float thr = min_h <= 7.0 ? 0.f : (min_h <= 20.0 ? 15.f : 40.f);
			g_tile_draws.push_back({ &t, float(double(w.x) * T - W * 0.5 - cam.Xc), float(W * 0.5 - double(w.y) * T - cam.Yc), shown, thr, uint8_t(min_h <= 7.0 ? 0 : (min_h <= 20.0 ? 1 : 2)) });
		}
		// (a tile near new track is read again, with it, and shown as it was until then)
		const bool refresh = gt != g_gpu_tiles.end() && g_tiles_refresh.count(k) != 0;
		if (fine_enough && !refresh)
			continue;
		const auto st = g_tile_state.find(k);
		if (st != g_tile_state.end() && (st->second.status == 4 ? g_frame < st->second.retry : st->second.status >= 2))
			continue; // not in the archive, or failed (the card's lack of room only for a while)
		if (refresh)
			id.detail = gt->second.detail < detail ? gt->second.detail : detail;
		g_loader.want(id, uint32_t(g_frame), refresh ? -1.f : float(wi));
	}
	// keep the buffers within a budget: drop the tiles used longest ago
	if (g_gpu_bytes > (size_t(260) << 20))
	{
		std::vector<std::pair<uint64_t, uint64_t>> by_age;
		for (const auto &kv : g_gpu_tiles)
			if (kv.second.used != g_frame)
				by_age.emplace_back(kv.second.used, kv.first);
		std::sort(by_age.begin(), by_age.end());
		for (size_t i = 0; i < by_age.size() && g_gpu_bytes > (size_t(200) << 20); ++i)
		{
			GpuTile &t = g_gpu_tiles[by_age[i].second];
			t.release();
			g_gpu_bytes -= t.bytes;
			g_gpu_tiles.erase(by_age[i].second);
			g_tile_state.erase(by_age[i].second);
		}
	}
}

// The sun as it stands at the view's place at the game clock's time: on the date set (sun_date) or
// today's, the clock taken as the local time there (its zone by the longitude, with summer time,
// or timezone= in hours). So it rises and sets when it really does there: in Toronto in August
// at about 06:30 and 20:05.
int g_sun_doy = 0;
double g_snow_winter = 0; // how deep in winter it is there, 0..1
float g_env[4] = { 0, 0, 0, 0 }; // around the listener: vegetation, water, town, mountain (0..1)
bool g_env_known = false;
double g_sun_offset = 0;
n3d::Vec3 real_sun()
{
	if (!g_cam.valid)
		return n3d::sun_direction(g_clock);
	double lon = 0, lat = 0;
	n3d::mercator_to_lonlat(g_cam.Xc, g_cam.Yc, lon, lat);
	int month = g_sun_month, day = g_sun_day;
	if (month < 1 || month > 12 || day < 1 || day > 31)
	{
		SYSTEMTIME st;
		GetLocalTime(&st);
		month = st.wMonth; day = st.wDay;
	}
	static const int first[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
	g_sun_doy = first[month - 1] + day;
	g_sun_offset = g_sun_tz > -50 ? g_sun_tz : n3d::clock_offset_hours(lat, lon, g_sun_doy);
	return n3d::sun_position(g_clock, g_sun_doy, lat, lon, g_sun_offset);
}

// ---------------------------------------------------------------- the track the game is drawing
//
// live.h: the game keeps the centre lines of its tracks in buffers, a pair per map tile, and
// draws them level by level. Every track draw of the world layer is noted here (which buffers,
// which stretch, where the tile is on screen); once a frame the tiles whose buffers have not
// been read yet, or have changed, are read back and turned into pieces of track. That is the
// railway as it is at this moment: what was built a minute ago is in it, and what was torn up
// is not. The pieces also say where the view is (their ends are the middles of the network's
// edges, which the save has), far more surely than colours in the image can.
//
// Reading a buffer back makes the graphics card catch up, so it is done for a few tiles a
// frame and only when there is a reason: a buffer not seen before, one the game was seen
// writing to, one whose draws changed, and now and then one at random to catch what was missed.
n3d::LiveDraws g_live_frame;              // this frame's track draws
int g_live_frame_stats[5] = {};           // of the last frame that had any: draws told by picture, by order; levels of each kind
std::vector<ID3D11Buffer *> g_live_held;  // the buffers named in it, kept alive until they have been looked at
float g_cb_tx = 0, g_cb_ty = 0;           // the tile translation in the constants uploaded last
uint8_t g_cb_rows[16 * n3d::kLiveStyles]; // the start of the style table in them
bool g_cb_rows_ok = false;

// What each picture of the game's track art is (live.h: classify_border), found out by looking
// at it once: the pictures live in two texture arrays the track's pixel shader is given, a
// small copy of every one in the first and sharper copies of those in use close up in the
// second, numbered from 2048 on. A sharper copy can be given to another picture later, so
// those are looked at again now and then.
constexpr int kTrackLayers = 2048 + 256;
uint8_t g_layer_class[kTrackLayers] = {};
uint64_t g_layer_seen[kTrackLayers] = {};  // the frame each was looked at
std::vector<uint16_t> g_layer_wanted;      // asked about this frame and not known (or due another look)
ID3D11Texture2D *g_track_art[2] = {};      // the two arrays, held
// (a picture is copied out one frame and read once the card has done so, without waiting for it: three at a time)
struct LayerRead
{
	ID3D11Texture2D *staging = nullptr;
	D3D11_TEXTURE2D_DESC desc = {};
	uint16_t layer = 0;
	bool pending = false;
};
LayerRead g_layer_reads_slot[3];
int g_layer_reads = 0;

n3d::LiveBorder layer_class(uint16_t layer)
{
	if (layer >= kTrackLayers)
		return n3d::border_unknown;
	const bool stale = layer >= 2048 ? g_frame > g_layer_seen[layer] + 240 : false;
	if ((g_layer_class[layer] == 0 || stale) && g_layer_wanted.size() < 64 && std::find(g_layer_wanted.begin(), g_layer_wanted.end(), layer) == g_layer_wanted.end())
		g_layer_wanted.push_back(layer);
	return n3d::LiveBorder(g_layer_class[layer]);
}

// One picture of one of the game's texture arrays, at about 32 pixels across, copied into `r`'s staging
// texture. False: it cannot be looked at (not four plain bytes a pixel, too large, no staging texture).
bool copy_art(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *src, UINT slice, LayerRead &r)
{
	D3D11_TEXTURE2D_DESC td;
	src->GetDesc(&td);
	if (slice >= td.ArraySize || td.SampleDesc.Count != 1)
		return false;
	// four plain bytes a pixel, or nothing can be made of it (a compressed picture has no pixels to look at row by row)
	if (td.Format != DXGI_FORMAT_R8G8B8A8_UNORM && td.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && td.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS &&
		td.Format != DXGI_FORMAT_B8G8R8A8_UNORM && td.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && td.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS)
		return false;
	UINT mip = 0;
	while (mip + 1 < td.MipLevels && (td.Width >> mip) > 32)
		++mip;
	const UINT w = std::max(1u, td.Width >> mip), h = std::max(1u, td.Height >> mip);
	if (w > 256 || h > 256)
		return false;
	if (r.staging == nullptr || r.desc.Width != w || r.desc.Height != h || r.desc.Format != td.Format)
	{
		safe_release(r.staging);
		D3D11_TEXTURE2D_DESC sd = {};
		sd.Width = w; sd.Height = h; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = td.Format; sd.SampleDesc.Count = 1;
		sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(dev->CreateTexture2D(&sd, nullptr, &r.staging)))
		{
			r.staging = nullptr;
			return false;
		}
		r.desc = sd;
	}
	Timed timed(g_c_mirror);
	ctx->CopySubresourceRegion(r.staging, 0, 0, 0, 0, src, mip + slice * td.MipLevels, nullptr);
	return true;
}
// The picture `r` holds, as RGBA bytes, once the card has copied it. `wait`: wait for it (the replay host).
// 1 read, 0 not yet, -1 failed.
int read_art(ID3D11DeviceContext *ctx, LayerRead &r, bool wait, std::vector<uint8_t> &px)
{
	D3D11_MAPPED_SUBRESOURCE ms = {};
	const HRESULT hr = ctx->Map(r.staging, 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &ms);
	if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
		return 0;
	if (FAILED(hr) || ms.pData == nullptr)
		return -1;
	const UINT w = r.desc.Width, h = r.desc.Height;
	px.resize(size_t(w) * h * 4);
	for (UINT y = 0; y < h; ++y)
		memcpy(px.data() + size_t(y) * w * 4, static_cast<const uint8_t *>(ms.pData) + size_t(y) * ms.RowPitch, size_t(w) * 4);
	ctx->Unmap(r.staging, 0);
	return 1;
}

// Looks at the pictures of track art asked about: each is copied out one frame and classified once the
// card has done that (a later frame), so that the frame does not wait for the card.
void read_track_layers(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
	std::vector<uint8_t> px;
	const auto classified = [&](uint16_t layer, n3d::LiveBorder b) {
		if (g_layer_class[layer] != uint8_t(b) && g_layer_reads < 60)
		{
			static const char *names[] = { "not known", "empty (the border of track on the ground)", "dots (the border of a tunnel)", "teeth (the border of a viaduct)", "something else" };
			logf("track art: picture %u is %s", unsigned(layer), names[int(b)]);
		}
		g_layer_class[layer] = uint8_t(b);
		g_layer_seen[layer] = g_frame;
		++g_layer_reads;
	};
	// what was copied out before: read now if the card is done with it
	for (LayerRead &r : g_layer_reads_slot)
	{
		if (!r.pending)
			continue;
		const int got = read_art(ctx, r, g_test_wait, px);
		if (got == 0)
			continue;
		r.pending = false;
		classified(r.layer, got > 0 ? n3d::classify_border(px.data(), int(r.desc.Width), int(r.desc.Height)) : n3d::border_other);
	}
	// what is asked about and not on its way: copied out into a free slot
	int budget = g_test_wait ? 64 : 3;
	for (size_t k = 0; k < g_layer_wanted.size() && budget > 0; ++k)
	{
		const uint16_t layer = g_layer_wanted[k];
		ID3D11Texture2D *src = g_track_art[layer >= 2048 ? 1 : 0];
		if (src == nullptr)
			continue;
		bool on_its_way = false;
		LayerRead *slot = nullptr;
		for (LayerRead &r : g_layer_reads_slot)
		{
			on_its_way = on_its_way || (r.pending && r.layer == layer);
			if (!r.pending && slot == nullptr)
				slot = &r;
		}
		if (on_its_way)
			continue;
		if (slot == nullptr)
			break; // (all three on their way)
		--budget;
		if (!copy_art(dev, ctx, src, layer >= 2048 ? UINT(layer - 2048) : UINT(layer), *slot))
		{
			classified(layer, n3d::border_other); // a picture that cannot be looked at is no border
			continue;
		}
		slot->layer = layer;
		slot->pending = true;
		if (g_test_wait)
		{
			// (the replay host: at once, as before)
			const int got = read_art(ctx, *slot, true, px);
			slot->pending = false;
			classified(layer, got > 0 ? n3d::classify_border(px.data(), int(slot->desc.Width), int(slot->desc.Height)) : n3d::border_other);
		}
	}
	g_layer_wanted.clear();
}

struct LiveCached
{
	uint64_t signature = 0; // of the stretches the frame drew from it
	uint64_t content = 0;   // of the pieces read from it
	uint64_t version = 0;   // changes when the pieces do
	uint64_t seen = 0, read = 0;
	bool dirty = false;
	std::shared_ptr<const std::vector<n3d::LiveSegment>> pieces;
};
std::unordered_map<const void *, LiveCached> g_live_cache;
struct LiveNow
{
	double x, y; // the tile's corner, metres from the centre of the screen
	uint64_t version;
	std::shared_ptr<const std::vector<n3d::LiveSegment>> pieces;
};
std::vector<LiveNow> g_live_now;      // the tiles drawn this frame whose pieces are known
std::vector<n3d::Vec2d> g_live_ends;  // the ends of their pieces, metres from the centre of the screen
bool g_live_complete = false;         // every tile drawn this frame is among them
uint64_t g_live_version = 0;
ID3D11Buffer *g_live_staging = nullptr;
UINT g_live_staging_bytes = 0;
int g_live_reads = 0, g_live_failed = 0, g_live_changed = 0, g_live_logged = 0, g_live_plans = 0, g_live_plan_logged = 0;
int g_live_buffers_most = 0;   // the most vertex buffers one tile was ever drawn from
int g_live_shadowed = 0;       // stretches left out last frame because they lay within another
int g_geo_matches = 0, g_geo_confirms = 0, g_geo_locks = 0, g_geo_moves = 0;

// A track draw is about to happen.
void live_track_draw(ID3D11DeviceContext *ctx, uint32_t vertex_count, uint32_t first_vertex)
{
	if (g_live_frame.tiles.size() > 600 || vertex_count < 4)
		return;
	ID3D11ShaderResourceView *srv = nullptr;
	ID3D11Resource *res = nullptr;
	ID3D11Buffer *elements = nullptr, *ids = nullptr;
	UINT stride = 0, off = 0;
	ctx->VSGetShaderResources(0, 1, &srv);
	if (srv != nullptr)
		srv->GetResource(&res);
	if (res != nullptr)
		res->QueryInterface(__uuidof(ID3D11Buffer), reinterpret_cast<void **>(&elements));
	ctx->IAGetVertexBuffers(0, 1, &ids, &stride, &off);
	if (elements != nullptr && ids != nullptr && stride == 4)
	{
		const bool fresh = g_live_frame.index.find(elements) == g_live_frame.index.end();
		const bool new_ids = !fresh && !g_live_frame.knows(elements, ids);
		// the two arrays of track art, and what this draw's rows of the style table say it is
		ID3D11ShaderResourceView *art[2] = {};
		ctx->PSGetShaderResources(1, 2, art);
		for (int a = 0; a < 2; ++a)
		{
			ID3D11Resource *ar = nullptr;
			ID3D11Texture2D *at = nullptr;
			if (art[a] != nullptr)
				art[a]->GetResource(&ar);
			if (ar != nullptr)
				ar->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&at));
			if (at != nullptr && at != g_track_art[a])
			{
				safe_release(g_track_art[a]);
				g_track_art[a] = at;
				at = nullptr;
				for (int l = a == 0 ? 0 : 2048; l < (a == 0 ? 2048 : kTrackLayers); ++l)
					g_layer_class[l] = 0; // another array: its pictures are not known
				for (LayerRead &r : g_layer_reads_slot)
					if (r.pending && (r.layer >= 2048) == (a == 1))
						r.pending = false; // (copied out of the array that was)
			}
			safe_release(at); safe_release(ar); safe_release(art[a]);
		}
		n3d::LiveRows rows;
		uint8_t kind = 255;
		if (g_cb_rows_ok)
		{
			n3d::rows_from_constants(g_cb_rows, sizeof(g_cb_rows), rows);
			kind = n3d::class_of_rows(rows, layer_class);
		}
		g_live_frame.track(elements, ids, off + first_vertex * 4, vertex_count, g_cb_tx, g_cb_ty, kind, g_cb_rows_ok ? &rows : nullptr);
		if (fresh)
		{
			g_live_held.push_back(elements); g_live_held.push_back(ids); // the references go with them
			elements = nullptr; ids = nullptr;
		}
		else if (new_ids)
		{
			g_live_held.push_back(ids); // a second vertex buffer for the same tile
			ids = nullptr;
		}
	}
	safe_release(elements); safe_release(ids); safe_release(res); safe_release(srv);
}

// The game wrote to a buffer, or let go of it.
// (the buffers platforms are read from, their vertices' and their indices': how many times each was written,
// so that every stretch drawn from one is read again, not only the first)
std::unordered_map<const void *, uint64_t> g_plat_buffers;
void live_touched(const void *buffer)
{
	if (!g_plat_buffers.empty())
	{
		const auto pt = g_plat_buffers.find(buffer);
		if (pt != g_plat_buffers.end())
			++pt->second;
	}
	if (g_live_cache.empty())
		return;
	const auto it = g_live_cache.find(buffer);
	if (it != g_live_cache.end())
		it->second.dirty = true;
}
struct PlatCached;
void platforms_forget(const void *buffer);
void live_forget(const void *buffer)
{
	if (!g_live_cache.empty())
		g_live_cache.erase(buffer);
	if (!g_plat_buffers.empty() && g_plat_buffers.erase(buffer) != 0)
		platforms_forget(buffer);
}

// The contents of one of the game's buffers, by way of a staging copy.
bool read_game_buffer(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Buffer *buffer, std::vector<uint8_t> &out)
{
	D3D11_BUFFER_DESC bd;
	buffer->GetDesc(&bd);
	// a tile's buffers are tens or hundreds of kilobytes; anything far larger is not one of them
	// (the game's scratch buffer for the frame, say) and is not worth a copy of that size
	if (bd.ByteWidth == 0 || bd.ByteWidth > (12u << 20))
		return false;
	if (g_live_staging == nullptr || g_live_staging_bytes < bd.ByteWidth)
	{
		safe_release(g_live_staging);
		D3D11_BUFFER_DESC sd = {};
		sd.ByteWidth = (bd.ByteWidth + (1u << 20)) & ~((1u << 20) - 1u);
		sd.Usage = D3D11_USAGE_STAGING;
		sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (FAILED(dev->CreateBuffer(&sd, nullptr, &g_live_staging)))
		{
			g_live_staging = nullptr;
			return false;
		}
		g_live_staging_bytes = sd.ByteWidth;
	}
	const D3D11_BOX box = { 0, 0, 0, bd.ByteWidth, 1, 1 };
	ctx->CopySubresourceRegion(g_live_staging, 0, 0, 0, 0, buffer, 0, &box);
	D3D11_MAPPED_SUBRESOURCE ms = {};
	if (FAILED(ctx->Map(g_live_staging, 0, D3D11_MAP_READ, 0, &ms)) || ms.pData == nullptr)
		return false;
	out.assign(static_cast<const uint8_t *>(ms.pData), static_cast<const uint8_t *>(ms.pData) + bd.ByteWidth);
	ctx->Unmap(g_live_staging, 0);
	return true;
}

// ---- the platforms the game is drawing (live.h)
struct PlatDraw
{
	ID3D11Buffer *vb, *ib; // references held until the frame's track is collected
	UINT voff, ioff, isize;
	uint32_t index_count, first_index;
	int32_t base;
	float tx, ty;
};
std::vector<PlatDraw> g_plat_draws;
struct PlatCached
{
	const void *vb = nullptr, *ib = nullptr;
	uint64_t vb_writes = ~uint64_t(0), ib_writes = ~uint64_t(0); // the buffers' write counts when they were read
	uint64_t seen = 0, version = 0;
	std::shared_ptr<const std::vector<n3d::LivePlatform>> lines;
};
std::unordered_map<uint64_t, PlatCached> g_plat_cache; // by vertex buffer and the stretch of indices drawn
struct PlatNow
{
	double x, y; // the tile's corner, metres from the centre of the screen
	uint64_t version;
	std::shared_ptr<const std::vector<n3d::LivePlatform>> lines;
};
std::vector<PlatNow> g_plat_now;  // the platform ribbons drawn this frame, as far as they are read
bool g_plat_complete = false;     // ... and that is all of them
uint64_t g_plat_version = 0;
uint32_t g_draw_first_index = 0;  // of the indexed draw being looked at
int g_plat_reads = 0, g_plat_seen = 0, g_plat_left_out = 0;

// A draw with the icons' kind of vertex from one of the small buffers each map tile has: the concrete of its platforms.
void record_platforms(ID3D11DeviceContext *ctx, uint32_t index_count, int32_t base)
{
	if (index_count < 6 || index_count > 600000 || g_plat_draws.size() > 400)
		return;
	ID3D11Buffer *vb = nullptr, *ib = nullptr;
	UINT stride = 0, voff = 0, ioff = 0;
	DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
	ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &voff);
	ctx->IAGetIndexBuffer(&ib, &fmt, &ioff);
	bool kept = false;
	if (vb != nullptr && ib != nullptr && stride == 24 && (fmt == DXGI_FORMAT_R16_UINT || fmt == DXGI_FORMAT_R32_UINT))
	{
		D3D11_BUFFER_DESC bd;
		vb->GetDesc(&bd);
		if (bd.ByteWidth < (1u << 20))
		{
			g_plat_draws.push_back({ vb, ib, voff, ioff, UINT(fmt == DXGI_FORMAT_R16_UINT ? 2 : 4), index_count, g_draw_first_index, base, g_cb_tx, g_cb_ty });
			kept = true;
			++g_plat_seen;
		}
	}
	if (!kept)
	{
		safe_release(vb); safe_release(ib);
	}
}

void platforms_collect(ID3D11Device *dev, ID3D11DeviceContext *ctx, const n3d::Camera &cam)
{
	g_plat_now.clear();
	g_plat_complete = !g_plat_draws.empty();
	int budget = g_test_wait ? 100000 : 4;
	std::vector<uint8_t> pv, pi;
	for (const PlatDraw &d : g_plat_draws)
	{
		const uint64_t key = (uint64_t(reinterpret_cast<uintptr_t>(d.vb)) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(d.first_index) << 40) ^ (uint64_t(d.index_count) << 16) ^ uint64_t(uint32_t(d.base));
		PlatCached &c = g_plat_cache[key];
		g_plat_buffers.try_emplace(d.vb, 0);
		g_plat_buffers.try_emplace(d.ib, 0);
		const uint64_t vw = g_plat_buffers[d.vb], iw = g_plat_buffers[d.ib];
		if ((c.lines == nullptr || c.vb_writes != vw || c.ib_writes != iw) && budget > 0)
		{
			--budget;
			if (read_game_buffer(dev, ctx, d.vb, pv) && read_game_buffer(dev, ctx, d.ib, pi))
			{
				auto lines = std::make_shared<std::vector<n3d::LivePlatform>>();
				const size_t vat = d.voff, iat = size_t(d.ioff) + size_t(d.first_index) * d.isize;
				if (vat < pv.size() && iat < pi.size())
					n3d::decode_platforms(pv.data() + vat, pv.size() - vat, pi.data() + iat, pi.size() - iat, d.isize, d.index_count, d.base, 0.4f, *lines);
				c.lines = lines;
				c.vb = d.vb;
				c.ib = d.ib;
				c.vb_writes = vw;
				c.ib_writes = iw;
				c.version = ++g_plat_version;
				++g_plat_reads;
			}
		}
		c.seen = g_frame;
		if (c.lines == nullptr)
		{
			g_plat_complete = false;
			continue;
		}
		g_plat_now.push_back({ (double(d.tx) - cam.W * 0.5) / cam.s, (double(d.ty) - cam.H * 0.5) / cam.s, c.version, c.lines });
	}
	for (PlatDraw &d : g_plat_draws)
	{
		safe_release(d.vb); safe_release(d.ib);
	}
	g_plat_draws.clear();
	if (g_frame % 900 == 0)
		for (auto it = g_plat_cache.begin(); it != g_plat_cache.end();)
			it = it->second.seen + 5000 < g_frame ? g_plat_cache.erase(it) : std::next(it);
}

void platforms_forget(const void *buffer)
{
	for (auto it = g_plat_cache.begin(); it != g_plat_cache.end();)
		it = it->second.vb == buffer || it->second.ib == buffer ? g_plat_cache.erase(it) : std::next(it);
}

void release_platforms()
{
	for (PlatDraw &d : g_plat_draws)
	{
		safe_release(d.vb); safe_release(d.ib);
	}
	g_plat_draws.clear();
	g_plat_cache.clear();
	g_plat_buffers.clear();
	g_plat_now.clear();
}

// ---- a frame written out, to be looked at afterwards (dump.h)
bool g_dump_view = false, g_dump_by_memory = false; // filled in by the caller: the frame is drawn in 3D; its place came from the game's camera
int g_dumps = 0;
void write_dump(ID3D11Device *dev, ID3D11DeviceContext *ctx, const n3d::Camera &cam)
{
	g_dump_wanted = false;
	n3d::FrameDump d;
	d.frame = g_frame;
	SYSTEMTIME st;
	GetLocalTime(&st);
	memcpy(d.when, &st, sizeof(d.when));
	d.Xc = cam.Xc; d.Yc = cam.Yc; d.s = cam.s; d.W = cam.W; d.H = cam.H; d.T = cam.T; d.z = cam.z;
	d.locked = cam.locked ? 1 : 0; d.by_memory = g_dump_by_memory ? 1 : 0; d.mode3d = g_dump_view ? 1 : 0; d.split = g_split_on ? 1 : 0;
	d.pitch = g_pitch; d.yaw = g_yaw; d.exag = g_exag; d.clock = g_clock;
	for (int i = 0; i < g_fc.ntiles; ++i)
	{
		d.map_tiles.push_back(g_fc.tx[i]);
		d.map_tiles.push_back(g_fc.ty[i]);
	}
	d.group = g_live_frame.group;
	for (int k = 0; k < 3; ++k)
		d.runs[k] = g_live_frame.runs[k];
	d.track_draws = g_live_frame.track_draws; d.by_picture = g_live_frame.by_picture; d.by_order = g_live_frame.by_order;
	size_t bytes = 0;
	for (const n3d::LiveTile &t : g_live_frame.tiles)
	{
		if (bytes > (96u << 20))
			break; // more than anyone will look at
		n3d::DumpTile dt;
		dt.tx = t.tx; dt.ty = t.ty;
		read_game_buffer(dev, ctx, static_cast<ID3D11Buffer *>(const_cast<void *>(t.elements)), dt.elements);
		std::vector<const void *> buffers;
		dt.ranges = t.ranges;
		for (n3d::LiveRange &r : dt.ranges)
		{
			size_t k = 0;
			while (k < buffers.size() && buffers[k] != r.ids)
				++k;
			if (k == buffers.size() && r.ids != nullptr)
			{
				buffers.push_back(r.ids);
				dt.ids.emplace_back();
				read_game_buffer(dev, ctx, static_cast<ID3D11Buffer *>(const_cast<void *>(r.ids)), dt.ids.back());
				bytes += dt.ids.back().size();
			}
			r.ids = reinterpret_cast<const void *>(r.ids != nullptr ? uintptr_t(k + 1) : uintptr_t(0));
		}
		bytes += dt.elements.size();
		d.tiles.push_back(std::move(dt));
	}
	d.classes.assign(g_layer_class, g_layer_class + kTrackLayers);
	d.props = g_props;
	for (const PlatNow &t : g_plat_now)
		for (const n3d::LivePlatform &l : *t.lines)
		{
			std::vector<float> line;
			for (size_t k = 0; k + 1 < l.xy.size(); k += 2)
			{
				line.push_back(float(t.x + double(l.xy[k])));
				line.push_back(float(t.y + double(l.xy[k + 1])));
			}
			d.platforms.push_back(std::move(line));
		}

	wchar_t dir[MAX_PATH], path[MAX_PATH];
	swprintf(dir, MAX_PATH, L"%ls\\nimby3d_dumps", g_dir);
	CreateDirectoryW(dir, nullptr);
	// named like the screenshot it goes with
	swprintf(path, MAX_PATH, L"%ls\\%04u%02u%02u%02u%02u%02u_%llu.n3dd", dir, unsigned(st.wYear), unsigned(st.wMonth), unsigned(st.wDay), unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond),
		static_cast<unsigned long long>(g_frame));
	bool ok = false;
	if (FILE *f = _wfopen(path, L"wb"))
	{
		ok = d.write(f);
		fclose(f);
	}
	++g_dumps;
	logf("dump: the frame was written out with the screenshot (%s): %zu tiles of track, %zu icons, %zu stretches of platform, %.1f MB, the view at scale %.4f px/m %s", ok ? "nimby3d_dumps" : "FAILED",
		d.tiles.size(), d.props.size(), d.platforms.size(), double(bytes) / 1048576.0, cam.s, g_dump_view ? "in 3D" : "flat");
	// only the newest sixty are kept: names sort by time
	std::vector<std::wstring> names;
	wchar_t pattern[MAX_PATH];
	swprintf(pattern, MAX_PATH, L"%ls\\*.n3dd", dir);
	WIN32_FIND_DATAW fd;
	const HANDLE h = FindFirstFileW(pattern, &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
			names.emplace_back(fd.cFileName);
		while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	std::sort(names.begin(), names.end());
	for (size_t i = 0; i + 60 < names.size(); ++i)
	{
		swprintf(path, MAX_PATH, L"%ls\\%ls", dir, names[i].c_str());
		DeleteFileW(path);
	}
}

// Once a frame, when the world layer is done: bring the pieces of every tile drawn up to date.
void live_collect(ID3D11Device *dev, ID3D11DeviceContext *ctx, const n3d::Camera &cam)
{
	Timed timed_live(g_c_live);
	g_live_now.clear();
	g_live_ends.clear();
	g_live_complete = !g_live_frame.tiles.empty();
	g_live_frame.finish();
	g_live_shadowed = 0;
	for (const n3d::LiveTile &t : g_live_frame.tiles)
		for (const n3d::LiveRange &r : t.ranges)
			g_live_shadowed += r.shadowed ? 1 : 0;
	if (!g_layer_wanted.empty())
		read_track_layers(dev, ctx);
	int budget = g_test_wait ? 100000 : 6;
	std::vector<uint8_t> el;
	std::vector<std::pair<const void *, std::vector<uint8_t>>> id_buffers; // a tile's vertex buffers: one, as a rule
	const auto mix = [](uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; };
	for (const n3d::LiveTile &t : g_live_frame.tiles)
	{
		uint64_t sig = 1469598103934665603ull;
		for (const n3d::LiveRange &r : t.ranges)
		{
			sig = mix(mix(mix(mix(sig, r.offset), r.count), uint64_t(g_live_frame.level(r))), (r.draws >= 2 ? 1 : 0) | (r.shadowed ? 2 : 0));
			sig = mix(sig, uint64_t(reinterpret_cast<uintptr_t>(r.ids)));
			for (int i = 0; i < int(r.styles); ++i)
				sig = mix(sig, r.tint[i]);
		}
		LiveCached &c = g_live_cache[t.elements];
		const bool stale = c.pieces == nullptr || c.dirty || c.signature != sig;
		// a buffer that looks unchanged is looked at again now and then all the same
		const bool again = !stale && g_frame > c.read + 1800 && (g_frame + (reinterpret_cast<uintptr_t>(t.elements) >> 6)) % 64 == 0;
		if ((stale || again) && budget > 0)
		{
			--budget;
			Timed timed(g_c_mirror);
			bool have = read_game_buffer(dev, ctx, static_cast<ID3D11Buffer *>(const_cast<void *>(t.elements)), el);
			id_buffers.clear();
			for (const n3d::LiveRange &r : t.ranges)
			{
				bool known = false;
				for (const auto &b : id_buffers)
					known = known || b.first == r.ids;
				if (known || r.ids == nullptr || !have)
					continue;
				id_buffers.emplace_back(r.ids, std::vector<uint8_t>());
				have = read_game_buffer(dev, ctx, static_cast<ID3D11Buffer *>(const_cast<void *>(r.ids)), id_buffers.back().second);
			}
			g_live_buffers_most = std::max(g_live_buffers_most, int(id_buffers.size()));
			if (have)
			{
				++g_live_reads;
				auto pieces = std::make_shared<std::vector<n3d::LiveSegment>>();
				const auto ids_of = [&](const void *buffer, const uint8_t *&data, size_t &bytes) {
					for (const auto &b : id_buffers)
						if (b.first == buffer)
						{
							data = b.second.data(); bytes = b.second.size();
							return true;
						}
					return false;
				};
				if (!n3d::decode_tile_from(g_live_frame, t, el.data(), el.size(), ids_of, *pieces))
					++g_live_failed;
				uint64_t h = 1469598103934665603ull;
				for (const n3d::LiveSegment &sg : *pieces)
				{
					h = mix(mix(h, sg.level), sg.tint);
					g_live_plans += sg.tint != 0 ? 1 : 0;
					for (float v : sg.xy)
					{
						uint32_t bits;
						memcpy(&bits, &v, 4);
						h = mix(h, bits);
					}
				}
				if (c.pieces == nullptr || h != c.content)
				{
					g_live_changed += c.pieces != nullptr ? 1 : 0;
					c.pieces = pieces;
					c.content = h;
					c.version = ++g_live_version;
				}
				c.signature = sig;
				c.dirty = false;
				c.read = g_frame;
			}
			else
				++g_live_failed;
		}
		c.seen = g_frame;
		if (c.pieces == nullptr || (stale && c.signature != sig))
		{
			g_live_complete = false; // not read yet: what is known of this tile may be out of date
			if (c.pieces == nullptr)
				continue;
		}
		LiveNow now;
		now.x = (double(t.tx) - cam.W * 0.5) / cam.s; now.y = (double(t.ty) - cam.H * 0.5) / cam.s;
		now.version = c.version;
		now.pieces = c.pieces;
		for (const n3d::LiveSegment &sg : *c.pieces)
		{
			const size_t n = sg.xy.size();
			g_live_ends.push_back({ now.x + double(sg.xy[0]), now.y + double(sg.xy[1]) });
			g_live_ends.push_back({ now.x + double(sg.xy[n - 2]), now.y + double(sg.xy[n - 1]) });
		}
		g_live_now.push_back(std::move(now));
	}
	platforms_collect(dev, ctx, cam);
	if (g_test_dump > 0 && cam.locked && g_live_complete && g_frame > 40)
	{
		--g_test_dump;
		g_dump_wanted = true;
	}
	if (g_dump_wanted)
		write_dump(dev, ctx, cam);
	for (ID3D11Buffer *&b : g_live_held)
		safe_release(b);
	g_live_held.clear();
	if (g_live_logged < 3 && !g_live_now.empty() && g_live_complete)
	{
		++g_live_logged;
		size_t pieces = 0;
		for (const LiveNow &n : g_live_now)
			pieces += n.pieces->size();
		logf("live track: %d track draws over %zu tiles this frame (levels drawn: %d of tunnels, %d on the ground, %d of viaducts; %d draws told by their border's picture, %d by the order alone); %zu pieces of track read from the game's buffers",
			g_live_frame.track_draws, g_live_frame.tiles.size(), g_live_frame.runs[0], g_live_frame.runs[1], g_live_frame.runs[2], g_live_frame.by_picture, g_live_frame.by_order, pieces);
	}
	if (g_live_plan_logged < 8)
		for (const LiveNow &n : g_live_now)
			for (const n3d::LiveSegment &sg : *n.pieces)
				if (sg.tint != 0 && g_live_plan_logged < 8)
				{
					++g_live_plan_logged;
					logf("live track: a piece of level %d is tinted %08x: taken for a blueprint (%s)", int(sg.level), sg.tint, (sg.tint & 255u) > ((sg.tint >> 16) & 255u) + 40u ? "in conflict" : "planned");
				}
	if (g_frame % 900 == 0)
		for (auto it = g_live_cache.begin(); it != g_live_cache.end();)
			it = it->second.seen + 5000 < g_frame ? g_live_cache.erase(it) : std::next(it);
}

void release_live()
{
	for (ID3D11Buffer *&b : g_live_held)
		safe_release(b);
	g_live_held.clear();
	safe_release(g_live_staging);
	g_live_staging_bytes = 0;
	safe_release(g_track_art[0]); safe_release(g_track_art[1]);
	for (LayerRead &r : g_layer_reads_slot)
	{
		safe_release(r.staging);
		r.pending = false;
	}
	memset(g_layer_class, 0, sizeof(g_layer_class));
	g_layer_wanted.clear();
	g_live_cache.clear();
	g_live_now.clear();
	g_live_ends.clear();
	g_live_frame.reset();
}

// ---------------------------------------------------------------- the railway
//
// tracks.h builds the railway as two meshes. The near one is a model of everything around the
// view (with the strips that let the ground shader take the flat painted track off the
// ground); the far one is plain ribbons out to the horizon, from the save.
//
// The near one comes from one graph of the land around the view: the pieces of track the game
// is drawing, where it draws them, and the save's track beyond the tiles the game has loaded
// (a tilted view sees further than the flat one the game draws for). Building that graph,
// working out its heights and building the model takes a few hundredths of a second, which
// would be a hitch every time the view crosses into another tile, so it is done on a thread of
// its own and the result swapped in when it is ready.
n3d::TrackMesh g_track_mesh;
n3d::FarMesh g_far_mesh;
n3d::TrackGraph g_region;       // the graph the near mesh was built from: where the trains find their track
bool g_region_ok = false;

// Track on the ground the game draws near the view that the save does not have (built since it
// was saved): added to what the roads cross, and the loaded tiles whose roads it crosses are made
// again. A piece counts as the save's if its middle lies within 6 m of the save's track (the
// save's track is the corners of its curves, the game's the curve itself).
void rails_from_region()
{
	if (!g_rails_save || !g_rails_any)
		return;
	const n3d::RailIndex &save = *g_rails_any;
	n3d::RailIndex raised; // the region's own track in tunnels and on viaducts
	for (const n3d::TrackEdge &e : g_region.edges)
		if (e.kind != 0)
		{
			const n3d::TrackNode &A = g_region.nodes[size_t(e.a)], &B = g_region.nodes[size_t(e.b)];
			raised.add(A.x, A.y, B.x, B.y);
		}
	// (an index holds a piece in the cells its bounds cover: every cell the circle reaches is looked in)
	const auto near_any = [](const n3d::RailIndex &ix, double mx, double my, double r) {
		const double c = n3d::RailIndex::kCell;
		const int64_t x0 = int64_t(std::floor((mx - r) / c)), x1 = int64_t(std::floor((mx + r) / c));
		const int64_t y0 = int64_t(std::floor((my - r) / c)), y1 = int64_t(std::floor((my + r) / c));
		for (int64_t cy = y0; cy <= y1; ++cy)
			for (int64_t cx = x0; cx <= x1; ++cx)
			{
				const auto it = ix.cells.find(n3d::RailIndex::cell(cx, cy));
				if (it == ix.cells.end())
					continue;
				for (uint32_t k : it->second)
				{
					const n3d::RailIndex::Seg &g = ix.segs[k];
					const double dx = g.x1 - g.x0, dy = g.y1 - g.y0, l2 = dx * dx + dy * dy;
					const double t = l2 > 1e-9 ? std::clamp(((mx - g.x0) * dx + (my - g.y0) * dy) / l2, 0.0, 1.0) : 0.0;
					if (std::hypot(mx - (g.x0 + dx * t), my - (g.y0 + dy * t)) < r)
						return true;
				}
			}
		return false;
	};
	const double W = n3d::kWorld, T = W / 16384.0;
	std::unordered_set<uint64_t> dirty;
	std::vector<n3d::RailIndex::Seg> added;
	// The tiles a new piece lies in or near (its room reaches into the next tile, a building on
	// the edge is in both): read again with it, for their buildings, and for their roads to cross it.
	const auto touch = [&](double x0, double y0, double x1, double y1, double reach) {
		const int64_t tx0 = int64_t((std::min(x0, x1) - reach + W * 0.5) / T), tx1 = int64_t((std::max(x0, x1) + reach + W * 0.5) / T);
		const int64_t ty0 = int64_t((W * 0.5 - std::max(y0, y1) - reach) / T), ty1 = int64_t((W * 0.5 - std::min(y0, y1) + reach) / T);
		for (int64_t ty = ty0; ty <= ty1; ++ty)
			for (int64_t tx = tx0; tx <= tx1; ++tx)
			{
				n3d::TileId id;
				id.kind = 1; id.z = 14; id.x = uint32_t(tx); id.y = uint32_t(ty);
				dirty.insert(id.key());
			}
	};
	const double ls = 1.0 / std::max(0.2, std::cos(std::atan(std::sinh(g_region.nodes.empty() ? 0.0 : g_region.nodes[0].y / 6378137.0)))); // Mercator metres per metre
	// A piece is new when it is not near the save's track (the save's track is the corners of its curves, the
	// game's the curve itself: 8 m), nor near the region's own raised track, nor near a piece taken as new
	// before (by where it lies, whatever points the graph was made of this time: those change with the zoom)
	const double near_r = 8.0 * ls, again_r = 1.5 * ls;
	const auto add = [&](const n3d::RailIndex::Seg &sg) {
		g_rails_extra.push_back(sg);
		g_rails_extra_index.add(sg.x0, sg.y0, sg.x1, sg.y1, sg.kind, sg.half, sg.z0, sg.z1);
		added.push_back(sg);
		touch(sg.x0, sg.y0, sg.x1, sg.y1, 40.0 * ls);
	};
	const n3d::RailRoom track_room = n3d::rail_room_ground(), plat_room = n3d::rail_room_platform();
	for (const n3d::TrackEdge &e : g_region.edges)
	{
		if (e.platform == 2 || g_region.planned(e) != 0 || (e.kind != 0 && e.kind != 2))
			continue;
		const n3d::TrackNode &A = g_region.nodes[size_t(e.a)], &B = g_region.nodes[size_t(e.b)];
		const double mx = (A.x + B.x) * 0.5, my = (A.y + B.y) * 0.5;
		if (near_any(g_rails_extra_index, mx, my, again_r) || near_any(save, mx, my, near_r))
			continue;
		n3d::RailIndex::Seg sg;
		sg.x0 = A.x; sg.y0 = A.y; sg.x1 = B.x; sg.y1 = B.y;
		if (e.kind == 0)
		{
			if (near_any(raised, mx, my, near_r))
				continue;
			sg.kind = 0; sg.half = track_room.half; sg.z0 = track_room.z0; sg.z1 = track_room.z1;
		}
		else
		{
			// a viaduct the save does not have (not near any of its track): the room it needs where its deck
			// was solved to be (over a valley, higher than its level's clearance)
			const n3d::RailRoom room = n3d::rail_room_of_viaduct(g_region, e);
			sg.kind = 2; sg.half = room.half; sg.z0 = room.z0; sg.z1 = room.z1;
		}
		add(sg);
	}
	// platforms the game draws that the save does not have (a station built since): their track as wide as a platform
	for (const n3d::TrackGraph::PlatformRun &pl : g_region.platform_runs)
	{
		if (pl.kind != 0 || pl.station >= 0)
			continue; // (the save's own platforms are in the index already)
		const double L = pl.c1 - pl.c0;
		const int steps = std::max(1, std::min(200, int(L / (10.0 * ls))));
		double px = 0, py = 0;
		bool have = false;
		for (int k = 0; k <= steps; ++k)
		{
			uint32_t ek = 0;
			double et = 0;
			if (!g_region.edge_at_chain(pl.run, pl.c0 + L * k / steps, ek, et))
				continue;
			const n3d::TrackNode &A = g_region.nodes[size_t(g_region.edges[ek].a)], &B = g_region.nodes[size_t(g_region.edges[ek].b)];
			const double x = A.x + (B.x - A.x) * et, y = A.y + (B.y - A.y) * et;
			if (have)
			{
				const double mx = (px + x) * 0.5, my = (py + y) * 0.5;
				bool known = false;
				{
					// (a platform's piece is known when a platform's piece taken before lies there)
					const double c = n3d::RailIndex::kCell;
					const auto it = g_rails_extra_index.cells.find(n3d::RailIndex::cell(int64_t(std::floor(mx / c)), int64_t(std::floor(my / c))));
					if (it != g_rails_extra_index.cells.end())
						for (uint32_t i : it->second)
						{
							const n3d::RailIndex::Seg &g = g_rails_extra_index.segs[i];
							known = known || (g.kind == 4 && std::hypot((g.x0 + g.x1) * 0.5 - mx, (g.y0 + g.y1) * 0.5 - my) < again_r * 2.0);
						}
				}
				if (!known)
				{
					n3d::RailIndex::Seg sg;
					sg.x0 = px; sg.y0 = py; sg.x1 = x; sg.y1 = y; sg.kind = 4; sg.half = plat_room.half; sg.z0 = plat_room.z0; sg.z1 = plat_room.z1;
					add(sg);
				}
			}
			px = x; py = y; have = true;
		}
	}
	if (added.empty())
		return;
	// the index the roads and buildings are made with: the one in use and the new pieces (the loader's
	// threads keep the one they have until they are given this)
	auto rails = g_rails != nullptr ? std::make_shared<n3d::RailIndex>(*g_rails) : std::make_shared<n3d::RailIndex>();
	if (g_rails == nullptr)
	{
		rails->lift_towers = g_air_rights;
		for (const n3d::RailIndex::Seg &g : g_rails_save->segs)
			rails->add(g.x0, g.y0, g.x1, g.y1, g.kind, g.half, g.z0, g.z1);
		for (const n3d::RailIndex::Seg &g : g_rails_extra)
			rails->add(g.x0, g.y0, g.x1, g.y1, g.kind, g.half, g.z0, g.z1);
	}
	else
		for (const n3d::RailIndex::Seg &g : added)
			rails->add(g.x0, g.y0, g.x1, g.y1, g.kind, g.half, g.z0, g.z1);
	g_rails = rails;
	if (g_streaming)
		g_loader.set_rails(g_rails);
	// the loaded tiles near the new track: read again (shown as they are until then)
	for (uint64_t k : dirty)
		if (g_gpu_tiles.count(k))
			g_tiles_refresh.insert(k);
}
// The setting air_rights changed: the railway index with it, and every tile loaded read again.
int g_air_rights_seen = 0;
void air_rights_changed()
{
	g_air_rights_seen = g_air_rights_gen;
	if (g_rails == nullptr)
		return;
	auto rails = std::make_shared<n3d::RailIndex>(*g_rails);
	rails->lift_towers = g_air_rights;
	g_rails = rails;
	if (g_rails_save != nullptr)
	{
		auto save = std::make_shared<n3d::RailIndex>(*g_rails_save);
		save->lift_towers = g_air_rights;
		g_rails_save = save;
	}
	if (g_streaming)
		g_loader.set_rails(g_rails);
	for (const auto &kv : g_gpu_tiles)
		g_tiles_refresh.insert(kv.first);
	logf("buildings and the railway: towers over the track are now %s; %zu tiles read again", g_air_rights ? "lifted onto columns where enough fit" : "cut back like the rest", g_tiles_refresh.size());
}
// The save's railway index made again from its solved profiles (FarDone): taken when a viaduct's room moved,
// and the loaded tiles near what moved read again
void rails_from_profiles(std::shared_ptr<n3d::RailIndex> save, std::shared_ptr<n3d::RailIndex> any)
{
	if (!g_rails_save || !save || !any)
		return;
	const double W = n3d::kWorld, T = W / 16384.0, reach = 60.0;
	std::unordered_set<uint64_t> dirty;
	const size_t moved = n3d::rail_bands_moved(*g_rails_save, *save, 1.0f, [&](const n3d::RailIndex::Seg &g) {
		const int64_t tx0 = int64_t((std::min(g.x0, g.x1) - reach + W * 0.5) / T), tx1 = int64_t((std::max(g.x0, g.x1) + reach + W * 0.5) / T);
		const int64_t ty0 = int64_t((W * 0.5 - std::max(g.y0, g.y1) - reach) / T), ty1 = int64_t((W * 0.5 - std::min(g.y0, g.y1) + reach) / T);
		for (int64_t ty = ty0; ty <= ty1; ++ty)
			for (int64_t tx = tx0; tx <= tx1; ++tx)
			{
				n3d::TileId id;
				id.kind = 1; id.z = 14; id.x = uint32_t(tx); id.y = uint32_t(ty);
				dirty.insert(id.key());
			}
	});
	if (moved == 0)
		return;
	for (size_t k = save->segs.size(); k < g_rails_save->segs.size(); ++k) // (the replay's N3D_FAKE_RAIL piece, if any)
	{
		const n3d::RailIndex::Seg &g = g_rails_save->segs[k];
		save->add(g.x0, g.y0, g.x1, g.y1, g.kind, g.half, g.z0, g.z1);
	}
	save->lift_towers = g_air_rights;
	auto rails = std::make_shared<n3d::RailIndex>(*save);
	for (const n3d::RailIndex::Seg &g : g_rails_extra)
		rails->add(g.x0, g.y0, g.x1, g.y1, g.kind, g.half, g.z0, g.z1);
	g_rails_save = save;
	g_rails_any = any;
	g_rails = rails;
	if (g_streaming)
		g_loader.set_rails(g_rails);
	for (uint64_t k : dirty)
		if (g_gpu_tiles.count(k))
			g_tiles_refresh.insert(k);
	logf("railway: %zu viaducts' room for the buildings follows their decks as solved; %zu tiles read again", moved, dirty.size());
}
uint64_t g_profile_gen = ~uint64_t(0);
double g_profile_exag = 0;

struct LivePlaced
{
	double x, y; // the tile's corner, Web-Mercator metres
	std::shared_ptr<const std::vector<n3d::LiveSegment>> pieces;
};
// ---- what can be stood on: the tops of platforms, foundations, footbridges and decks of the railway's
// model (its triangles that face up), kept from the model on the thread that builds it (before it goes
// to the card); heights as the track's vertex shader has them (vs_track: above the land under its centre line)
struct WalkTri
{
	float px[3], py[3], qx[3], qy[3], off[3], vert[3];
};
struct WalkIndex
{
	std::vector<WalkTri> tris;
	std::unordered_map<int64_t, std::vector<uint32_t>> cells; // 8 m cells of the mesh's own frame
	double ox = 0, oy = 0, cell = 8.0, unit = 0;
};
extern WalkIndex g_walk; // (the one in use, with the model in use)
void clear_walk_index();
void build_walk_index(const n3d::TrackMesh &m, double unit, double lat_scale, WalkIndex &w)
{
	w = WalkIndex();
	w.ox = m.ox;
	w.oy = m.oy;
	w.unit = unit;
	w.cell = 8.0 * lat_scale;
	for (size_t t = 0; t + 2 < m.idx.size(); t += 3)
	{
		const n3d::TrackVertex &a = m.verts[m.idx[t]];
		const int kind = int(a.kind + 0.5f);
		if (kind >= 1000)
			continue; // (planned)
		const int k = kind % 100;
		// (24 to 28: the continuous platforms' paving, coping, safety strip, tactile strip and concrete,
		// platform_adapter.h and platform_mesh.h; not 29, their canopies' roofs)
		if (k != n3d::mat::platform && k != n3d::mat::slab && k != n3d::mat::concrete && k != n3d::mat::ballast && !(k >= 24 && k < 29))
			continue;
		WalkTri tri;
		bool up = true;
		for (int c = 0; c < 3; ++c)
		{
			const n3d::TrackVertex &v = m.verts[m.idx[t + size_t(c)]];
			tri.px[c] = v.x; tri.py[c] = v.y; tri.qx[c] = v.qx; tri.qy[c] = v.qy; tri.off[c] = v.off; tri.vert[c] = v.vert;
			up = up && v.nz > 0.7f;
		}
		if (!up)
			continue;
		const uint32_t ti = uint32_t(w.tris.size());
		w.tris.push_back(tri);
		double lo_x = 1e30, lo_y = 1e30, hi_x = -1e30, hi_y = -1e30;
		for (int c = 0; c < 3; ++c)
		{
			const double x = tri.px[c] + tri.qx[c] * unit, y = tri.py[c] + tri.qy[c] * unit;
			lo_x = std::min(lo_x, x); hi_x = std::max(hi_x, x); lo_y = std::min(lo_y, y); hi_y = std::max(hi_y, y);
		}
		const int64_t x0 = int64_t(std::floor(lo_x / w.cell)), x1 = int64_t(std::floor(hi_x / w.cell)), y0 = int64_t(std::floor(lo_y / w.cell)), y1 = int64_t(std::floor(hi_y / w.cell));
		if ((x1 - x0 + 1) * (y1 - y0 + 1) > 64)
			continue;
		for (int64_t y = y0; y <= y1; ++y)
			for (int64_t x = x0; x <= x1; ++x)
				w.cells[(x << 32) ^ (y & 0xffffffff)].push_back(ti);
	}
}

// the roads of a loaded tile, for the piers not to stand on (read on the builder thread: a road net is not
// changed once made)
struct RoadTile
{
	std::shared_ptr<const n3d::RoadNet> net;
	double ox = 0, oy = 0; // the tile's corner, Web-Mercator metres
};
struct RegionJob
{
	n3d::MeshOptions o;
	std::vector<RoadTile> roads;          // the loaded tiles' roads over the region (o.roads is made of them on the builder thread)
	double lat_scale = 1, exag = 1, scale = 0;
	std::vector<LivePlaced> live;
	std::vector<n3d::PlatformSpan> plats; // the platform tracks the game is drawing, straight stretch by straight stretch
	bool have_plats = false;              // ... and they stand for every platform within the game's tiles
	bool have_live = false;
	double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0; // what the game's tiles cover
	n3d::Dem dem;
	uint64_t live_set = 0, dem_gen = 0, frame = 0;
	uint64_t station_revision = 0;        // g_station_gen when it was asked for
	std::vector<int32_t> names_have;      // the stations whose names the picture of names holds now
	n3d::TrackGraph::StationPlan stations; // foundations and footbridges
};
struct RegionDone
{
	n3d::TrackGraph graph;
	n3d::TrackMesh mesh;
	WalkIndex walk;                       // what the player's figure can stand on in it
	n3d::board::Atlas names;
	uint64_t live_set = 0, dem_gen = 0, frame = 0;
	uint64_t station_revision = 0;
	double exag = 0, ms = 0;
	size_t live_pieces = 0, save_pieces = 0, platforms = 0;
	bool have_live = false;
};
// The far ribbons are made on the same thread: working out the heights of the whole of the
// save's network and laying its ribbons takes some hundredths of a second too, and is wanted
// again whenever more of the terrain has streamed in, which is all the time while the view moves.
struct FarJob
{
	n3d::Dem dem;
	double exag = 1, x0 = 0, y0 = 0, x1 = 0, y1 = 0, step = 100, scale = 0;
	uint64_t dem_gen = 0;
};
struct FarDone
{
	n3d::FarMesh mesh;
	uint64_t dem_gen = 0;
	double exag = 0, ms = 0;
	// the save's railway index made again once its profiles were solved anew (null: they were not): a viaduct's
	// room for the buildings from where its deck is, not from its level's clearance
	std::shared_ptr<n3d::RailIndex> rails_save, rails_any;
};
SRWLOCK g_region_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_region_wake = CONDITION_VARIABLE_INIT;
std::unique_ptr<RegionJob> g_region_job;   // waiting to be done
std::unique_ptr<RegionDone> g_region_done; // done, waiting to be taken
std::unique_ptr<FarJob> g_far_job;
std::unique_ptr<FarDone> g_far_done;
bool g_region_busy = false, g_far_busy = false;
bool g_region_failed = false; // (under g_region_lock) the last model failed to build: the stations' part is asked for again
int g_region_failures = 0;    // (the worker's) builds that failed: the first few logged
uint64_t g_far_dem_gen = ~uint64_t(0), g_far_asked = 0;
double g_far_exag = 0, g_far_ms = 0;
uint64_t g_region_gen = 0;                 // counts the graphs taken: what was worked out on one is not good for the next
int g_name_pictures = 0;

// The picture goes to the graphics card (the render thread, when the mesh it belongs to is taken).
void take_names(ID3D11Device *dev, n3d::board::Atlas &atlas, const std::vector<int32_t> &stations)
{
	safe_release(g.name_srv); safe_release(g.name_tex);
	g_name_have.clear();
	g_board_pack = std::move(atlas.pack);
	++g_board_revision;
	const auto &pixels = atlas.pixels;
	D3D11_TEXTURE2D_DESC td = {};
	td.Width = n3d::board::stride; td.Height = n3d::board::height * atlas.rows;
	td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA init[16] = {};
	size_t at = 0;
	UINT levels = 0;
	for (UINT w = td.Width, h = td.Height; h && at + size_t(w) * h * 4 <= pixels.size() && levels < 16; w /= 2, h /= 2)
	{
		init[levels].pSysMem = pixels.data() + at;
		init[levels].SysMemPitch = w * 4;
		at += size_t(w) * h * 4;
		++levels;
	}
	td.MipLevels = levels;
	if (levels == 0 || FAILED(dev->CreateTexture2D(&td, init, &g.name_tex)) || FAILED(dev->CreateShaderResourceView(g.name_tex, nullptr, &g.name_srv)))
	{
		safe_release(g.name_srv); safe_release(g.name_tex);
		return;
	}
	g_name_have = stations;
	if (g_name_pictures++ < 3)
		logf("stations: the names of %zu stations were written for the boards on their platforms (%zu names in the save's data)", stations.size(), g_tracks.stations.size());
}
HANDLE g_region_thread = nullptr;
uint64_t g_region_live_set = ~uint64_t(0), g_region_dem_gen = ~uint64_t(0), g_region_asked = 0, g_region_station_gen = ~uint64_t(0);
int g_region_road_tiles = -1; // the tiles with roads the model was built with (its piers keep off their roads)

// The roads of the tiles in hand over a box (Web-Mercator metres), for the piers to keep off
// them (tracks.h GroundObstacles): every stretch, its asphalt and pavements and a little more.
// `count`: the tiles that had roads. Null `out`: only counted.
int roads_in(double x0, double y0, double x1, double y1, std::vector<RoadTile> *out)
{
	int count = 0;
	const double W = n3d::kWorld, T = W / 16384.0;
	for (const auto &kv : g_gpu_tiles)
	{
		const GpuTile &t = kv.second;
		if (!t.net)
			continue;
		const uint32_t tx = uint32_t((kv.first >> 28) & 0xfffffff), ty = uint32_t(kv.first & 0xfffffff);
		const double ox = double(tx) * T - W * 0.5, oy = W * 0.5 - double(ty) * T;
		if (ox > x1 || ox + T < x0 || oy < y0 || oy - T > y1)
			continue;
		++count;
		if (out != nullptr)
			out->push_back({ t.net, ox, oy });
	}
	return count;
}
// what the piers must not stand on: the roads of the tiles taken, each as wide as it is with its pavements
std::shared_ptr<const n3d::GroundObstacles> obstacles_of(const std::vector<RoadTile> &tiles, double lat_scale)
{
	auto out = std::make_shared<n3d::GroundObstacles>();
	const double q = n3d::kWorld / 16384.0 / 16384.0;
	for (const RoadTile &rt : tiles)
	{
		const n3d::RoadNet &net = *rt.net;
		for (const n3d::RoadEdge &e : net.edges)
		{
			const float half = float((e.half + n3d::road_class(e.cls).pavement + 0.5f) * lat_scale);
			for (uint32_t i = e.first; i + 1 < e.first + e.count && size_t(i) * 2 + 3 < net.pts.size(); ++i)
				out->add(rt.ox + net.pts[i * 2] * q, rt.oy - net.pts[i * 2 + 1] * q, rt.ox + net.pts[i * 2 + 2] * q, rt.oy - net.pts[i * 2 + 3] * q, half);
		}
	}
	return out;
}
size_t g_region_foundations = 0, g_region_footbridges = 0; int g_region_levelled = 0;
double g_region_exag = 0, g_region_ms = 0;
bool g_region_have_live = false;
size_t g_region_live_pieces = 0, g_region_save_pieces = 0;
int g_region_jobs = 0;

void run_region_job(const RegionJob &j, RegionDone &d)
{
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	std::vector<n3d::PolySeg> segs;
	for (const LivePlaced &t : j.live)
		for (const n3d::LiveSegment &sg : *t.pieces)
		{
			n3d::PolySeg ps;
			ps.level = sg.level;
			// red more than blue: the part of a blueprint the game marks as in conflict
			ps.plan = sg.tint == 0 ? uint8_t(0) : ((sg.tint & 255u) > ((sg.tint >> 16) & 255u) + 40u ? uint8_t(2) : uint8_t(1));
			ps.xy.reserve(sg.xy.size());
			for (size_t i = 0; i + 1 < sg.xy.size(); i += 2)
			{
				ps.xy.push_back(t.x + double(sg.xy[i]));
				ps.xy.push_back(t.y + double(sg.xy[i + 1]));
			}
			segs.push_back(std::move(ps));
		}
	d.live_pieces = segs.size();
	if (g_tracks_ok)
	{
		// the save's track: everywhere, or only beyond what the game has in its tiles
		n3d::segments_from_save(g_tracks, j.o.x0, j.o.y0, j.o.x1, j.o.y1, [&](int32_t i) {
			const n3d::TrackNode &p = g_tracks.nodes[size_t(i)];
			return j.have_live && p.x > j.bx0 && p.x < j.bx1 && p.y > j.by0 && p.y < j.by1;
		}, segs);
		for (const n3d::TrackSignal &sg : g_tracks.signals)
			if (sg.x > j.o.x0 && sg.x < j.o.x1 && sg.y > j.o.y0 && sg.y < j.o.y1)
				d.graph.signals.push_back(sg);
	}
	{
		// replay host only (N3D_FAKE_PLAN="lon0,lat0,lon1,lat1,level[,conflict]"): a made-up planned track, to see blueprints
		static char fake[200] = "";
		static int known = -1;
		if (known < 0)
			known = GetEnvironmentVariableA("N3D_FAKE_PLAN", fake, sizeof fake) > 0 ? 1 : 0;
		double lo0, la0, lo1, la1;
		int level = 0, conflict = 0;
		if (known == 1 && sscanf(fake, "%lf,%lf,%lf,%lf,%d,%d", &lo0, &la0, &lo1, &la1, &level, &conflict) >= 5)
		{
			const auto merc = [](double lon, double lat, double &x, double &y) {
				x = lon / 360.0 * n3d::kWorld;
				y = std::log(std::tan(3.14159265358979 / 4.0 + lat * 3.14159265358979 / 360.0)) / (2.0 * 3.14159265358979) * n3d::kWorld;
			};
			n3d::PolySeg ps;
			double x0, y0, x1, y1;
			merc(lo0, la0, x0, y0);
			merc(lo1, la1, x1, y1);
			ps.level = uint8_t(level);
			ps.plan = conflict ? 2 : 1;
			for (int k = 0; k <= 20; ++k)
			{
				ps.xy.push_back(x0 + (x1 - x0) * k / 20.0);
				ps.xy.push_back(y0 + (y1 - y0) * k / 20.0);
			}
			segs.push_back(std::move(ps));
		}
	}
	d.save_pieces = segs.size() - d.live_pieces;
	const double tolerance = 0.25 / j.scale > 0.08 * j.lat_scale ? 0.25 / j.scale : 0.08 * j.lat_scale;
	n3d::build_region(segs, 40.0 * j.lat_scale, tolerance, d.graph);
	if (g_tracks_ok && j.o.platforms)
		for (const n3d::TrackPlatform &pf : g_tracks.platforms)
		{
			const n3d::TrackNode &A = g_tracks.nodes[size_t(pf.a)], &B = g_tracks.nodes[size_t(pf.b)];
			if (pf.a >= pf.b || (A.a != pf.b && A.b != pf.b))
				continue; // a platform is one edge of the network: two nodes that are neighbours (the save lists each from both ends)
			const double mx = (A.x + B.x) * 0.5, my = (A.y + B.y) * 0.5;
			if (j.have_plats && mx > j.bx0 && mx < j.bx1 && my > j.by0 && my < j.by1)
				continue; // the game's own are used there
			if (mx > j.o.x0 && mx < j.o.x1 && my > j.o.y0 && my < j.o.y1)
				d.platforms += d.graph.add_platform(A.x, A.y, B.x, B.y, pf.station) ? 1 : 0;
		}
	if (j.o.platforms)
		for (const n3d::PlatformSpan &sp : j.plats)
			d.platforms += d.graph.add_platform(sp.ax, sp.ay, sp.bx, sp.by, g_tracks_ok ? g_tracks.station_near((sp.ax + sp.bx) * 0.5, (sp.ay + sp.by) * 0.5) : -1) ? 1 : 0;
	d.graph.finish_platforms();
	// a branch keeps to the height of the track it leaves until their decks no longer overlap
	d.graph.station_plan = j.stations;
	d.graph.update_profiles(j.dem, j.exag, 0.05, 60.0 * j.lat_scale, 2.1 * j.o.unit);
	d.graph.index_edges();
	n3d::MeshOptions o = j.o;
	if (o.pillars && !j.roads.empty())
		o.roads = obstacles_of(j.roads, j.lat_scale);
	d.graph.build_mesh(o, d.mesh);
	build_walk_index(d.mesh, j.o.unit, j.lat_scale, d.walk);
	if (!d.mesh.name_stations.empty() && d.mesh.name_stations != j.names_have)
		n3d::board::render(g_tracks, d.mesh.name_stations, d.names);
	d.mesh.built_scale = j.scale;
	d.live_set = j.live_set; d.dem_gen = j.dem_gen; d.exag = j.exag; d.have_live = j.have_live; d.frame = j.frame;
	d.station_revision = j.station_revision;
	QueryPerformanceCounter(&t1);
	d.ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
}

void run_far_job(const FarJob &j, FarDone &d)
{
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	// the save's own profiles follow the terrain
	if (g_profile_gen != j.dem_gen || g_profile_exag != j.exag)
	{
		g_tracks.update_profiles(j.dem, j.exag);
		g_profile_gen = j.dem_gen;
		g_profile_exag = j.exag;
		d.rails_save = std::make_shared<n3d::RailIndex>();
		d.rails_any = std::make_shared<n3d::RailIndex>();
		n3d::rail_index_from_graph(g_tracks, *d.rails_save, *d.rails_any);
	}
	g_tracks.build_far(j.dem, j.exag, j.x0, j.y0, j.x1, j.y1, j.step, d.mesh);
	d.mesh.built_scale = j.scale;
	d.dem_gen = j.dem_gen; d.exag = j.exag;
	QueryPerformanceCounter(&t1);
	d.ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
}

DWORD WINAPI region_worker(void *)
{
	for (;;)
	{
		AcquireSRWLockExclusive(&g_region_lock);
		while (g_region_job == nullptr && g_far_job == nullptr)
			SleepConditionVariableSRW(&g_region_wake, &g_region_lock, INFINITE, 0);
		std::unique_ptr<RegionJob> job = std::move(g_region_job);
		std::unique_ptr<FarJob> far_job;
		if (job != nullptr)
			g_region_busy = true;
		else
		{
			far_job = std::move(g_far_job);
			g_far_busy = true;
		}
		ReleaseSRWLockExclusive(&g_region_lock);
		if (job != nullptr)
		{
			// (a model that cannot be built, out of memory or worse: the one there is stays)
			std::unique_ptr<RegionDone> done;
			try
			{
				done = std::make_unique<RegionDone>();
				run_region_job(*job, *done);
			}
			catch (const std::exception &e)
			{
				if (++g_region_failures <= 5) logf("railway: the model could not be built (%s); the one there is stays", e.what());
				done.reset();
			}
			catch (...)
			{
				if (++g_region_failures <= 5) logf("railway: the model could not be built; the one there is stays");
				done.reset();
			}
			AcquireSRWLockExclusive(&g_region_lock);
			g_region_failed = done == nullptr;
			g_region_done = std::move(done);
			g_region_busy = false;
			ReleaseSRWLockExclusive(&g_region_lock);
		}
		else
		{
			std::unique_ptr<FarDone> done;
			try
			{
				done = std::make_unique<FarDone>();
				run_far_job(*far_job, *done);
			}
			catch (const std::exception &e)
			{
				if (++g_region_failures <= 5) logf("railway: the far ribbons could not be built (%s)", e.what());
				done.reset();
			}
			catch (...)
			{
				if (++g_region_failures <= 5) logf("railway: the far ribbons could not be built");
				done.reset();
			}
			AcquireSRWLockExclusive(&g_region_lock);
			g_far_done = std::move(done);
			g_far_busy = false;
			ReleaseSRWLockExclusive(&g_region_lock);
		}
	}
}

// How big the railway is drawn at the current zoom.
struct TrackScale
{
	double unit = 0;  // Mercator metres per unit: half the width of a track
	double vunit = 0; // real metres per vertical unit
	bool near_ok = false, far_ok = false;
};

void release_track_buffers()
{
	clear_walk_index(); // (what was stood on goes with the model)
	safe_release(g.vb_track); safe_release(g.ib_track); safe_release(g.vb_mask); safe_release(g.ib_mask);
	safe_release(g.vb_plamps); g.n_plamps = 0;
	g.track_idx = g.track_solid = g.track_planned = g.mask_idx = 0;
	g_track_mesh.valid = false;
}

void release_far_buffers()
{
	safe_release(g.vb_far); safe_release(g.ib_far);
	g.far_idx = 0;
	g_far_mesh.valid = false;
}

bool make_static(ID3D11Device *dev, const void *data, size_t bytes, UINT bind, ID3D11Buffer **out)
{
	if (bytes == 0)
		return true;
	D3D11_BUFFER_DESC bd = {};
	bd.ByteWidth = UINT(bytes); bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = bind;
	D3D11_SUBRESOURCE_DATA init = { data, 0, 0 };
	return SUCCEEDED(dev->CreateBuffer(&bd, &init, out));
}

void clear_walk_index();
TrackScale update_tracks(ID3D11Device *dev, const n3d::Camera &cam, const n3d::View3D &view, double lat_scale, bool relief, double range)
{
	TrackScale ts;
	if (!g_track_models || !cam.locked || !relief || (!g_tracks_ok && g_live_now.empty()))
		return ts;
	Timed timed(g_c_tracks);
	// A track is drawn as wide as the game paints it at this zoom: true to scale close in
	// (a 5.2 m bed), and as much wider as the map's own symbol further out. Heights follow,
	// but only up to two and a half times life size.
	// (Since step 18 true to scale at every zoom, unless symbol_tracks=1; far off the shaders keep
	// a track about a pixel wide.)
	const double real = 2.6 * lat_scale;
	ts.unit = g_symbol_tracks ? 0.5 * n3d::painted_width_px(cam.s) / cam.s : real;
	if (ts.unit < real)
		ts.unit = real;
	const double k = ts.unit / real;
	ts.vunit = 2.6 * (k < 2.5 ? k : 2.5);

	if (g.mask_rtv != nullptr)
	{
		// a model that was being built is ready
		std::unique_ptr<RegionDone> ready;
		AcquireSRWLockExclusive(&g_region_lock);
		ready = std::move(g_region_done);
		const bool busy = g_region_busy || g_region_job != nullptr;
		const bool failed = g_region_failed;
		g_region_failed = false;
		ReleaseSRWLockExclusive(&g_region_lock);
		if (failed)
			g_region_station_gen = ~uint64_t(0); // (asked for again)
		const auto take = [&](std::unique_ptr<RegionDone> done) {
			// (not one built for what has changed since it was asked for: the stations, the heights)
			if (!done || done->frame < g_region_asked || !done->mesh.valid || done->station_revision != g_station_gen || done->exag != g_exag)
				return;
			n3d::TrackMesh &m = done->mesh;
			// all four buffers made before the old ones are let go: a failure keeps the model there is
			ID3D11Buffer *vb = nullptr, *ib = nullptr, *mv = nullptr, *mi = nullptr;
			const bool ok = make_static(dev, m.verts.data(), m.verts.size() * sizeof(n3d::TrackVertex), D3D11_BIND_VERTEX_BUFFER, &vb) &&
				make_static(dev, m.idx.data(), m.idx.size() * sizeof(uint32_t), D3D11_BIND_INDEX_BUFFER, &ib) &&
				make_static(dev, m.mask.data(), m.mask.size() * sizeof(n3d::MaskVertex), D3D11_BIND_VERTEX_BUFFER, &mv) &&
				make_static(dev, m.mask_idx.data(), m.mask_idx.size() * sizeof(uint32_t), D3D11_BIND_INDEX_BUFFER, &mi);
			if (!ok)
			{
				safe_release(vb); safe_release(ib); safe_release(mv); safe_release(mi);
				g_region_station_gen = ~uint64_t(0);
				logf("railway: no room on the card for the new model; the one there is stays");
			}
			else
			{
				release_track_buffers();
				g.vb_track = vb; g.ib_track = ib; g.vb_mask = mv; g.ib_mask = mi;
				if (!m.lamps.empty() && make_static(dev, m.lamps.data(), m.lamps.size() * sizeof(n3d::TrackVertex), D3D11_BIND_VERTEX_BUFFER, &g.vb_plamps))
					g.n_plamps = UINT(m.lamps.size());
				m.lamps.clear(); m.lamps.shrink_to_fit();
				g.track_idx = UINT(m.idx.size()); g.track_solid = m.idx_solid; g.track_planned = m.idx_planned; g.mask_idx = UINT(m.mask_idx.size());
				// what can be stood on (made with the model, on its thread)
				g_walk = std::move(done->walk);
				// the mesh itself is on the graphics card now: keep what says where it is and how it was built
				m.verts.clear(); m.verts.shrink_to_fit(); m.idx.clear(); m.idx.shrink_to_fit(); m.mask.clear(); m.mask_idx.clear();
				if (m.name_stations != g_name_have || !done->names.pixels.empty())
					take_names(dev, done->names, m.name_stations);
				g_track_mesh = std::move(m);
				g_track_mesh.valid = true;
				g_region = std::move(done->graph);
				g_region_ok = true;
				rails_from_region();
				++g_region_gen;
				g_region_live_set = done->live_set; g_region_dem_gen = done->dem_gen; g_region_exag = done->exag;
				g_region_foundations = done->mesh.foundations; g_region_footbridges = done->mesh.footbridges; g_region_levelled = done->graph.stations_levelled;
				g_region_have_live = done->have_live; g_region_ms = done->ms;
				g_region_live_pieces = done->live_pieces; g_region_save_pieces = done->save_pieces;
				++g_track_builds;
				if (g_track_builds <= 3)
				{
					const n3d::MeshOptions &bo = g_track_mesh.built;
					const double real = 1.0 / std::cosh(g_track_mesh.oy / 6378137.0); // real metres per Mercator metre
					logf("railway: model built in %.1f ms from %zu pieces of track the game is drawing and %zu from the save beyond its tiles: %zu nodes in %zu runs, %zu platforms, %u triangles; "
						"%.1f by %.1f km, detail by distance from the eye (%.0f m above the land): rails within %.0f m, beds %.0f, piers %.0f, signals %.0f, platform furniture %.0f; platform sides built continuous %zu (%zu kept their old body)",
						done->ms, done->live_pieces, done->save_pieces, g_region.nodes.size(), g_region.run_first.empty() ? size_t(0) : g_region.run_first.size() - 1, done->platforms, g.track_idx / 3,
						(bo.x1 - bo.x0) * real / 1000.0, (bo.y1 - bo.y0) * real / 1000.0, bo.eye_h * real, bo.d_rails * real, bo.d_beds * real, bo.d_pillars * real, bo.d_signals * real, bo.d_furniture * real,
						g_track_mesh.continuous_claims.size(), g_track_mesh.continuous_fallbacks);
				}
			}
		};
		if (ready != nullptr)
			take(std::move(ready));

		// What is worth building depends on how much of it would show from where the eye is: each piece
		// gets what would be a pixel or so at its own distance from the eye (rails within some 3 km,
		// the furniture of platforms within 1.5 km, decks within 35 km...: the scales at which the 2D
		// view used to switch them on, as distances from the eye). Near and far in one view are each as
		// detailed as they look. (Until the 3D camera was its own, the 2D view's scale switched each of
		// them on or off for the whole model: zoomed out a little, a station right in front of a low eye
		// lost its platforms.)
		n3d::MeshOptions o;
		o.unit = ts.unit; o.vunit = ts.vunit;
		o.decks = o.fine = o.pillars = o.platforms = o.beds = o.signals = o.rails = true;
		o.furniture = g_furniture;
		const double f_px = cam.H / (2.0 * view.tan_half); // logical pixels a Mercator metre makes one Mercator metre from the eye
		o.eye_x = cam.Xc + view.eye.x; o.eye_y = cam.Yc + view.eye.y;
		o.eye_h = std::max(0.0, view.eye.z - view.target_z) / std::max(view.exaggeration, 1e-6);
		o.d_decks = f_px / 0.05; o.d_fine = f_px / 0.10; o.d_pillars = f_px / 0.10; o.d_beds = f_px / 0.22;
		o.d_signals = f_px / 0.35; o.d_rails = f_px / 0.60; o.d_furniture = f_px / 1.2;
		o.step = view.range_w / 40.0 > 25.0 * lat_scale ? view.range_w / 40.0 : 25.0 * lat_scale;
		// The model covers the ground the eye sees out to the object range (from the eye), with a margin
		// all round, and the ground about the eye (it turns): not a square about the 2D view's middle.
		double gx0, gy0, gx1, gy1;
		view.ground_box(range, gx0, gy0, gx1, gy1);
		{
			const double about = 0.3 * range, margin = 0.12 * range + 300.0 * lat_scale;
			gx0 = std::min(gx0, view.eye.x - about) - margin; gx1 = std::max(gx1, view.eye.x + about) + margin;
			gy0 = std::min(gy0, view.eye.y - about) - margin; gy1 = std::max(gy1, view.eye.y + about) + margin;
		}
		const double x0 = cam.Xc + gx0, x1 = cam.Xc + gx1, y0 = cam.Yc + gy0, y1 = cam.Yc + gy1;
		// built for an eye that has since moved a good way (its detail is about where it was)
		const n3d::MeshOptions &was = g_track_mesh.built;
		const double eye_moved = std::sqrt((o.eye_x - was.eye_x) * (o.eye_x - was.eye_x) + (o.eye_y - was.eye_y) * (o.eye_y - was.eye_y) + (o.eye_h - was.eye_h) * (o.eye_h - was.eye_h));
		const bool eye_away = eye_moved > 0.15 * std::min(std::max(was.d_rails, 1.0), range) || std::fabs(o.d_rails - was.d_rails) > 0.3 * std::max(was.d_rails, 1.0);

		// the game's own track, if all of it is in hand: the tiles by where they are in the world
		const bool use_live = g_live_tracks && g_live_complete && !g_live_now.empty();
		uint64_t live_set = 0;
		if (use_live)
			for (const LiveNow &t : g_live_now)
			{
				const int64_t ix = int64_t(std::llround((cam.Xc + t.x + n3d::kWorld * 0.5) / cam.T)), iy = int64_t(std::llround((cam.Yc + t.y + n3d::kWorld * 0.5) / cam.T));
				live_set += (uint64_t(ix) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(iy) * 0xC2B2AE3D27D4EB4Full) ^ (t.version * 0x165667B19E3779F9ull) ^ (uint64_t(cam.z) << 56);
			}
		// the platforms the game draws go with its track: seen (and all read), they replace the save's within the game's tiles
		const bool use_plats = use_live && g_plat_complete && !g_plat_now.empty();
		if (use_plats)
			for (const PlatNow &t : g_plat_now)
				live_set += (t.version + 1) * 0x2545F4914F6CDD1Dull;
		const n3d::TrackMesh &m = g_track_mesh;
		const n3d::MeshOptions &b = m.built;
		// while the game's tiles are still being read the model of the moment stays (unless there is none)
		const bool live_changed = g_live_tracks && (g_live_complete || g_live_now.empty()) && (live_set != g_region_live_set || use_live != g_region_have_live);
		const bool terrain_changed = (g_region_dem_gen != g_dem.generation && g_frame > g_region_asked + 30) || g_region_exag != g_exag;
		// more of the roads its piers keep off have been read since (now and then: the roads come tile by tile)
		const bool roads_changed = o.pillars && g_frame > g_region_asked + 90 && g_frame % 30 == 0 && m.valid && roads_in(m.x0, m.y0, m.x1, m.y1, nullptr) > g_region_road_tiles;
		// (the region asked for has its margin: built again once the eye sees past what was built)
		double sx0, sy0, sx1, sy1;
		view.ground_box(range, sx0, sy0, sx1, sy1);
		const bool stale = !m.covers(cam.Xc + std::min(sx0, view.eye.x), cam.Yc + std::min(sy0, view.eye.y), cam.Xc + std::max(sx1, view.eye.x), cam.Yc + std::max(sy1, view.eye.y)) ||
			live_changed || terrain_changed || roads_changed || g_region_station_gen != g_station_gen || b.furniture != o.furniture || eye_away || !m.valid;
		if (stale && !busy)
		{
			auto job = std::make_unique<RegionJob>();
			o.x0 = x0; o.y0 = y0; o.x1 = x1; o.y1 = y1;
			o.roads = nullptr;
			if (o.pillars)
				g_region_road_tiles = roads_in(o.x0, o.y0, o.x1, o.y1, &job->roads); // (their segments indexed on the builder thread)
			job->o = o;
			job->lat_scale = lat_scale; job->exag = g_exag; job->scale = cam.s;
			job->have_live = use_live;
			job->live_set = use_live ? live_set : 0;
			job->dem_gen = g_dem.generation;
			job->frame = g_frame;
			job->station_revision = g_station_gen;
			job->dem = g_dem;
			job->names_have = g_name_have;
			// the stations: for all, and those the player set otherwise (by name: every station of that name)
			job->stations.base = g_station_base;
			job->stations.bridges = g_footbridges;
			job->stations.unit = o.unit;
			if (g_tracks_ok && !g_station_rules.empty())
				for (size_t i = 0; i < g_tracks.stations.size(); ++i)
				{
					const auto it = g_station_rules.find(g_tracks.stations[i].name);
					if (it == g_station_rules.end())
						continue;
					n3d::TrackGraph::StationRule r;
					r.station = int32_t(i);
					r.base = int8_t(it->second.base);
					r.raise = float(it->second.raise);
					r.bridge = int8_t(it->second.bridge);
					job->stations.rules.push_back(r);
				}
			g_region_station_gen = g_station_gen;
			if (use_live)
			{
				for (const LiveNow &t : g_live_now)
				{
					// on the tile lattice exactly, so that the same tile is in the same place whenever it is read
					const double cx = std::round((cam.Xc + t.x + n3d::kWorld * 0.5) / cam.T) * cam.T - n3d::kWorld * 0.5, cy = std::round((cam.Yc + t.y + n3d::kWorld * 0.5) / cam.T) * cam.T - n3d::kWorld * 0.5;
					job->live.push_back({ cx, cy, t.pieces });
				}
				if (use_plats)
				{
					job->have_plats = true;
					for (const PlatNow &t : g_plat_now)
					{
						const double cx = std::round((cam.Xc + t.x + n3d::kWorld * 0.5) / cam.T) * cam.T - n3d::kWorld * 0.5, cy = std::round((cam.Yc + t.y + n3d::kWorld * 0.5) / cam.T) * cam.T - n3d::kWorld * 0.5;
						for (const n3d::LivePlatform &l : *t.lines)
							for (size_t k = 0; k + 3 < l.xy.size(); k += 2)
								job->plats.push_back({ cx + double(l.xy[k]), cy + double(l.xy[k + 1]), cx + double(l.xy[k + 2]), cy + double(l.xy[k + 3]) });
					}
				}
				// everything the game has loaded tiles for, track in them or not
				job->bx0 = job->by0 = 1e30; job->bx1 = job->by1 = -1e30;
				for (int i = 0; i < g_fc.ntiles; ++i)
				{
					const double cx = cam.Xc + (double(g_fc.tx[i]) - cam.W * 0.5) / cam.s, cy = cam.Yc + (double(g_fc.ty[i]) - cam.H * 0.5) / cam.s;
					job->bx0 = std::min(job->bx0, cx); job->by0 = std::min(job->by0, cy);
					job->bx1 = std::max(job->bx1, cx + cam.T); job->by1 = std::max(job->by1, cy + cam.T);
				}
			}
			g_region_asked = g_frame;
			++g_region_jobs;
			if (g_test_wait)
			{
				// the replay host wants the same picture every time: do it here and now
				auto result = std::make_unique<RegionDone>();
				run_region_job(*job, *result);
				take(std::move(result));
			}
			else
			{
				if (g_region_thread == nullptr)
					g_region_thread = CreateThread(nullptr, 0, &region_worker, nullptr, 0, nullptr);
				AcquireSRWLockExclusive(&g_region_lock);
				g_region_job = std::move(job);
				ReleaseSRWLockExclusive(&g_region_lock);
				WakeConditionVariable(&g_region_wake);
			}
		}
		ts.near_ok = g.track_idx > 0 || g.mask_idx > 0;
	}

	// the far ribbons: everything the terrain around the view reaches
	if (g_tracks_ok)
	{
		const double r = view.reach;
		std::unique_ptr<FarDone> ready;
		AcquireSRWLockExclusive(&g_region_lock);
		ready = std::move(g_far_done);
		const bool busy = g_far_busy || g_far_job != nullptr;
		ReleaseSRWLockExclusive(&g_region_lock);
		const auto take = [&](std::unique_ptr<FarDone> done) {
			release_far_buffers();
			n3d::FarMesh &f = done->mesh;
			if (make_static(dev, f.verts.data(), f.verts.size() * sizeof(n3d::FarVertex), D3D11_BIND_VERTEX_BUFFER, &g.vb_far) &&
				make_static(dev, f.idx.data(), f.idx.size() * sizeof(uint32_t), D3D11_BIND_INDEX_BUFFER, &g.ib_far))
			{
				g.far_idx = UINT(f.idx.size());
				f.verts.clear(); f.verts.shrink_to_fit(); f.idx.clear(); f.idx.shrink_to_fit();
				g_far_mesh = std::move(f);
				g_far_mesh.valid = true;
				++g_far_builds;
			}
			else
				release_far_buffers();
			// whether it could be drawn or not, this is what was asked for: not again until something changes
			g_far_dem_gen = done->dem_gen; g_far_exag = done->exag; g_far_ms = done->ms;
			if (done->rails_save)
				rails_from_profiles(std::move(done->rails_save), std::move(done->rails_any));
		};
		if (ready != nullptr)
			take(std::move(ready));
		const n3d::FarMesh &f = g_far_mesh;
		// redone when the terrain under it changes, but not for every tile that streams in
		const bool terrain_changed = (g_far_dem_gen != g_dem.generation && g_frame > g_far_asked + 20) || g_far_exag != g_exag;
		const bool stale = !f.covers(cam.Xc - r, cam.Yc - r, cam.Xc + r, cam.Yc + r) || terrain_changed || cam.s > f.built_scale * 1.6 || cam.s < f.built_scale / 1.6;
		if (stale && !busy)
		{
			auto job = std::make_unique<FarJob>();
			job->dem = g_dem;
			job->exag = g_exag;
			job->x0 = cam.Xc - r * 1.5; job->y0 = cam.Yc - r * 1.5; job->x1 = cam.Xc + r * 1.5; job->y1 = cam.Yc + r * 1.5;
			job->step = r / 100.0 > 120.0 * lat_scale ? r / 100.0 : 120.0 * lat_scale;
			job->scale = cam.s;
			job->dem_gen = g_dem.generation;
			g_far_asked = g_frame;
			if (g_test_wait)
			{
				auto result = std::make_unique<FarDone>();
				run_far_job(*job, *result);
				take(std::move(result));
			}
			else
			{
				if (g_region_thread == nullptr)
					g_region_thread = CreateThread(nullptr, 0, &region_worker, nullptr, 0, nullptr);
				AcquireSRWLockExclusive(&g_region_lock);
				g_far_job = std::move(job);
				ReleaseSRWLockExclusive(&g_region_lock);
				WakeConditionVariable(&g_region_wake);
			}
		}
		ts.far_ok = g.far_idx > 0;
	}
	return ts;
}

// The files made from the save can be made again while the game runs (tools/install.py refresh,
// or its watch mode, after the game has saved): when they change they are read again. Not
// while the model is being built, which reads the same data on its own thread.
int g_data_reloads = 0;
extern std::unique_ptr<n3d::TrainPlacer> g_placer;
void reload_save_data()
{
	if (g_frame % 240 != 120 || g_forced)
		return;
	wchar_t tracks_path[MAX_PATH], data_path[MAX_PATH];
	swprintf(tracks_path, MAX_PATH, L"%ls\\nimby3d_tracks.bin", g_dir);
	swprintf(data_path, MAX_PATH, L"%ls\\nimby3d_data.bin", g_dir);
	const FILETIME tw = written(tracks_path), dw = written(data_path);
	const bool tracks_new = CompareFileTime(&tw, &g_tracks_written) != 0 && (tw.dwLowDateTime | tw.dwHighDateTime) != 0;
	const bool data_new = CompareFileTime(&dw, &g_data_written) != 0 && (dw.dwLowDateTime | dw.dwHighDateTime) != 0;
	if (!tracks_new && !data_new)
		return;
	AcquireSRWLockExclusive(&g_region_lock);
	const bool busy = g_region_busy || g_region_job != nullptr || g_far_busy || g_far_job != nullptr;
	ReleaseSRWLockExclusive(&g_region_lock);
	if (busy)
		return; // next time
	if (data_new)
	{
		n3d::WorldData fresh;
		bool ok = false;
		if (FILE *f = _wfopen(data_path, L"rb"))
		{
			ok = n3d::load_world_data(f, fresh);
			fclose(f);
		}
		if (ok)
		{
			g_data = std::move(fresh);
			g_data_ok = true;
		}
		g_data_written = dw;
	}
	if (tracks_new)
	{
		load_tracks(tracks_path);
		g_tracks_written = tw;
		g_profile_gen = ~uint64_t(0);
		g_far_dem_gen = ~uint64_t(0);
		release_far_buffers();
		g_name_have.clear();              // the names may have changed with it
		g_region_live_set = ~uint64_t(0); // the model is built again with the new platforms and signals
		g_region_station_gen = ~uint64_t(0); // (whether or not the live track is read)
		// What was worked out over the graph as it was is not used with this one: the game's track numbers
		// to its nodes (the trains from memory), and a model or ribbons finished before it was read
		g_placer.reset();
		AcquireSRWLockExclusive(&g_region_lock);
		g_region_done.reset();
		g_far_done.reset();
		ReleaseSRWLockExclusive(&g_region_lock);
	}
	++g_data_reloads;
	logf("save data read again (it was written anew): %zu stations, %zu track nodes", g_data.stations.size(), g_tracks.nodes.size());
}

struct TileConstants
{
	float o[4]; // tile corner relative to the camera xy, Mercator metres per quarter unit, real metres per quarter unit
	float p[4]; // Mercator metres per real metre, how far buildings have risen, share of windows lit, lamp brightness
	float q[4]; // the railway only: see vs_track in scene_hlsl.h
};

// ---- the view glides while the pan keys drive it
// The game pans along the compass only, so a turned view is moved forward by holding one of the
// game's keys and tapping another (see compass_keys): the game's view then goes in a zigzag of a
// few pixels a frame, which shows as a judder. So while the keys drive, the 3D view does not
// look at the middle of the game's view but at a point that follows it smoothly (it lags by
// under a tenth of a second and closes up when the keys are let go). The ground itself is
// where the game drew it: only the eye glides.
struct Glide
{
	bool on = false;
	double x = 0, y = 0, s = 0; // where the view looks, Web-Mercator metres; the scale it was started at
} g_glide;
int g_glides = 0;
void glide(const n3d::Camera &cam, double &shift_x, double &shift_y)
{
	shift_x = shift_y = 0;
	if (!g_pan_glide || g_forced || !cam.locked || cam.s <= 0)
	{
		g_glide.on = false;
		return;
	}
	const bool driving = g_keys_remapped.load() && (g_keys_taken.load() & g_keys_real.load()) != 0;
	if (!g_glide.on)
	{
		if (!driving)
			return;
		g_glide.on = true;
		g_glide.x = cam.Xc; g_glide.y = cam.Yc; g_glide.s = cam.s;
		++g_glides;
	}
	const double half_w = cam.W / (2.0 * cam.s);
	// the view jumped, or was zoomed: from where it is now
	if (cam.s != g_glide.s || std::fabs(cam.Xc - g_glide.x) > 0.5 * half_w || std::fabs(cam.Yc - g_glide.y) > 0.5 * half_w)
	{
		g_glide.x = cam.Xc; g_glide.y = cam.Yc; g_glide.s = cam.s;
	}
	const double a = 1.0 - std::exp(-g_dt / 0.085);
	g_glide.x += (cam.Xc - g_glide.x) * a;
	g_glide.y += (cam.Yc - g_glide.y) * a;
	shift_x = g_glide.x - cam.Xc; shift_y = g_glide.y - cam.Yc;
	if (!driving && (std::fabs(shift_x) + std::fabs(shift_y)) * cam.s < 0.3)
	{
		g_glide.on = false;
		shift_x = shift_y = 0;
	}
}

// ---- where each icon's track is, for the track's model of the moment (by the icon's place)
std::unordered_map<uint64_t, n3d::TrackGraph::Spot> g_prop_places;
uint64_t g_prop_places_gen = ~uint64_t(0);
int g_prop_places_used = 0;

// ---- the cars from frame to frame
// The game draws its cars afresh every frame and says nothing of which is which. A car is taken
// to be the one of the frame before that stood nearest to it (a car moves well under three
// metres in a frame): so it is known how long it has stood still, and a car that has stood a
// second beside a platform opens its doors on that side (they close again as it moves off).
// Which carriages have a pantograph is drawn by lot when a car is first seen.
struct FollowedCar
{
	double x = 0, y = 0;     // Web-Mercator metres
	float still = 0;         // seconds it has stood
	float door_l = 0, door_r = 0;
	uint32_t lot = 0;        // drawn when it is first seen: which carriages carry a pantograph
	float speed = 0;         // real metres a second, smoothed
	uint32_t id = 0;         // the same car from frame to frame
	int32_t unit = -1;       // the unit it was last told to be (kept while it is followed: see keep_units)
	uint16_t span = 0;
	uint8_t unit_src = 0;    // how (trains.h, unit_from), and the record's car it is bound to
	uint32_t bind_train = 0;
	uint16_t bind_index = 0xFFFF;
	n3d::TrackedCar t;       // as the next frame's matching sees it (car_identity.h, match_cars)
};
uint32_t g_next_car_id = 1;
uint64_t g_followed_region = 0; // g_region_gen when g_followed was made (runs of track are compared only within one graph)
n3d::MatchStats g_match_stats;  // the last frame's: which car of the frame before each car was
n3d::CarryStats g_carry_stats;  // the last frame's: what the cars kept of it
int g_carry_undone[4] = {};     // since the last report: bindings undone (another record's train, its record car another's, its hash gone, not fitting)
constexpr uint16_t kLaidTrain = 50000; // the trains laid from their records, not drawn by the game, are numbered from here
int g_units_kept = 0;      // cars last frame told their unit only by the frame before
int g_trains_joined = 0;   // trains last frame drawn in two draws (on two levels), joined

// ---- what kind of vehicle each car is (rollingstock.h): the game's list of trains and the mods',
// read when trains are first to be drawn, and again whenever they change (stock_reload.h)
n3d::RollingStock g_stock;
bool g_stock_read = false;  // the lists are read (stock_ready): g_stock is what they hold
bool g_models_read = false; // ... and the packs too: g_vmodels and g_unit_model are what they hold
int g_stock_files = 0, g_cars_known = 0, g_cars_modelled = 0;
// the models the mods bring (each mod's nimby3d/manifest.json), and which unit has which. A model is
// shared with the reader, which keeps what it read of every pack: read again from the same files it is
// the same model, and what the card holds of it stays there (stock_swap).
std::vector<n3d::ModelPtr> g_vmodels;
std::string g_vmodels_summary = "none found";
std::vector<int32_t> g_unit_model;                  // per unit of g_stock: its model, -1 none
int32_t g_test_model = -1;                          // N3D_TEST_MODEL: the model every car is drawn with
std::vector<int32_t> g_test_tour;                   // ... several named: every car is drawn with each in turn, and the last stays
uint64_t g_test_tour_pictures = 0;                  // ... the pictures drawn with them so far
std::string g_units_seen;                           // the last frame's cars: which units, for the log
std::unordered_map<uint32_t, int32_t> g_car_pictures; // a sprite's picture (array << 16 | layer) -> the unit it was found to be
std::unordered_map<uint32_t, int32_t> g_car_picture_guesses; // contextual guesses, never training evidence
// What the trains' records told the cars drawn with each picture: a picture only ever told one
// unit becomes that unit's (g_car_pictures) after a few; one told two is shared by them (a mod
// may give several units one picture, as the VIA Long Distance mod does) and is never remembered.
std::unordered_map<uint32_t, std::unordered_map<int32_t, int>> g_pic_votes;
std::unordered_set<uint32_t> g_pic_shared;
int g_pics_learnt = 0;
std::vector<n3d::CarPlacement> g_car_placed;        // this frame's cars drawn with their own models
// (g_model_inst and g_model_draws, this frame's instances and draws of them: above, with release_gfx)

// The lists and the packs are read by a thread of their own. Read where they were first wanted, in the
// middle of a picture, they stopped the game for as long as they took: a second for nine packs
// (measured), more with every pack installed, whether or not its trains are in the save. What the
// reader makes is its own (g_stock_made) until it says so through g_stock_stage; the render thread
// then takes it (stock_take), and nothing else is shared between the two. The lists come first and
// are handed over at once: from then on the trains are drawn, each as the kind of vehicle it is. The
// packs follow when they are read, however long that takes: the cars with models of their own get
// them then, and nothing a pack holds can keep the lists from being read.
//
// The reader then stays and watches (stock_watch; reload_mods=0 in nimby3d.ini: it does not): every
// two seconds it looks at the mods' files from outside - names, sizes, the times they were written;
// nothing is opened (stock_files.h) -, and once they have changed and then stayed as they are for a
// second it reads again: the lists, and of the packs those whose files changed (stock_reload.h). What
// it made is taken between two pictures (on_present; stock_swap), and it reads again only when that
// is done: there is never more than one read waiting, and never two within two seconds. A read that
// could not open a file - held by another program for that moment, perhaps - is made again without
// a change, three times at most, some seconds apart: nothing else would tell that the file now can.
//
// Something that was not used, for the health lines (health.h, `issue`). Those of the packs are raised
// in vehicle_models.h (VehicleIssue has their codes); the codes raised here:
//   kind list: list_unreadable (a mod.txt that is there cannot be read), list_too_large (over 4 MB),
//     list_read_failed (the memory ran out over it: left out whole), local_mod_name_taken (a local
//     folder with the name of a Workshop item: not read), lists_failed (the lists as a whole could not
//     be worked out)
//   kind limit: units_left_out, trains_left_out, compositions_left_out (what rollingstock.h's limits
//     left out of a list; n: how many), limit_frame_triangles (cars keep the generic model, the models
//     in view having more triangles than a picture may draw; n: how many cars)
//   kind manifest: packs_read_failed (the packs as a whole could not be read: no models)
//   kind gpu: card_full (a model not sent: the models on the card take all they may), upload_failed
//     (the card did not take a level of detail); and of a model's textures, the model then drawn in its
//     plain colours: texture_card_full (the textures on the card take all they may), texture_upload_failed
//     (the card did not take a texture, or it could not be made ready for it), textures_unsupported (the
//     card cannot draw textures on models at all); and textures_late (a model in view has waited
//     kTextureLateMs for its textures: plain colours until they are there)
//   kind other: mods_skipped (mod folders that could not be gone through; n), borrow_line_bad and
//     borrow_not_found (nimby3d_vehicles.txt: a line not understood; a unit or a model it names is
//     not there), reload_failed (the mods could not be read again: what was read before stays)
struct StockIssue
{
	const char *kind = "other", *code = "";
	bool of_mod = false; // it is about a mod (`mod`; empty: the game's own)
	std::string mod, unit, file, detail;
	long long n = -1;    // how many things it is about, where that is a number (-1: it is not)
};
struct StockMade
{
	int gen = 0; // which read this is, from 1 (0: nothing is made)
	// from stage 2 on
	n3d::RollingStock stock;
	int files = 0;
	std::vector<std::string> said_lists; // for the log (the render thread writes them: lines of two threads at once run into each other)
	// from stage 3 on (of a later read: everything at once, stage 5)
	std::vector<n3d::ModelPtr> models;
	std::vector<int32_t> unit_model; // per unit of the stock: its model, -1 none
	std::string summary = "none found";
	int32_t test_model = -1;
	std::vector<int32_t> test_tour; // (N3D_TEST_MODEL names several: each of them, -1 for one not found; test_model is the last)
	std::vector<std::string> said_packs;
	std::vector<StockIssue> issues; // what was not used, piece by piece (health.h, `issue`)
	size_t issues_left_out = 0;
	// the numbers of the health line (health.h, `stock`, says what each counts)
	int mods = 0, manifests = 0, refused = 0, with_model = 0;
	size_t units = 0, compositions = 0;
	double ms = 0;       // how long the read took
	bool failed = false; // it could not be done: of a later read, what is in use stays; of the first, there are no lists
	// of a later read
	bool stock_same = false;       // the lists came out as they were: `stock` is not made, every unit keeps its number
	std::vector<int32_t> units_now; // else: per unit of the lists as they were, its number now (-1: gone)
	n3d::SeenDiff changed;         // what of the files had changed
	int packs_read = 0, packs_as_were = 0;
	// (for the reader alone) a list, a manifest or a file a manifest names could not be opened: it may
	// be there a moment later with nothing looking any different, so the reader tries again soon
	// (stock_reload.h, ReloadTimer)
	bool not_opened = false;
};
StockMade g_stock_made;
// 0 not begun; 1 the reader is at the lists; 2 the lists are made, it is at the packs; 3 all is made;
// 4 all is taken, and the reader watches the files; 5 it has read again, and what it made waits
std::atomic<int> g_stock_stage{ 0 };
std::atomic<int> g_stock_begun{ 0 }; // the last read the reader began (StockMade::gen)
bool g_stock_watched = false;        // the reader stays and watches (render thread)
int g_stock_gen = 0;                 // the read whose lists and models are in use (render thread)
int g_stock_reading_said = 0;        // the last read the health lines said was begun
std::string g_stock_health;          // the last `stock` health line of a read in use, to be said again when the trains are switched back on
bool g_stock_off_said = false;       // the health lines say the trains are off

static std::string said(const char *fmt, ...)
{
	char line[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(line, sizeof(line), fmt, args);
	va_end(args);
	return line;
}

// What stays with the reader from one read to the next.
struct StockReader
{
	std::wstring game, local_dir, borrow_list; // the game's folder, the player's own mods', nimby3d_vehicles.txt
	n3d::RollingStock stock;  // the lists as they were last handed over
	uint64_t stock_print = 0; // ... as one number (RollingStock::fingerprint)
	n3d::PackCache packs;     // each pack as it was last read
	n3d::StockSeen seen;      // what the files looked like before the last read
	int gen = 0;
};
StockReader g_stock_reader;

// One read (the reader's thread's, or - should no thread be had - the render thread's own, as it used
// to be): the lists of the mods `places` names, and their packs, into g_stock_made. `seen`: what their
// files looked like just before. `first`: the stage is set to 2 once the lists are made, and the render
// thread takes them while the packs are read. Throws if it cannot be done (the memory ran out).
void read_rolling_stock(StockReader &rd, const n3d::ModPlaces &places, const n3d::StockSeen &seen, bool first)
{
	StockMade &made = g_stock_made;
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	n3d::RollingStock stock;
	const auto issue = [&](const char *kind, const char *code, const std::string *mod, const std::string &unit, const std::string &file, const std::string &detail, long long n = -1) {
		try
		{
			StockIssue i;
			i.kind = kind;
			i.code = code;
			i.of_mod = mod != nullptr;
			if (mod != nullptr)
				i.mod = *mod;
			i.unit = unit;
			i.file = file;
			i.detail = detail;
			i.n = n;
			made.issues.push_back(std::move(i));
		}
		catch (...)
		{
			++made.issues_left_out;
		}
	};
	const std::string none;
	const auto read_bytes = [](const wchar_t *path, std::vector<uint8_t> &out, size_t most) {
		out.clear();
		FILE *f = _wfopen(path, L"rb");
		if (f == nullptr)
			return false;
		uint8_t buf[65536];
		size_t n;
		bool fits = true;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		{
			if (out.size() + n > most) { fits = false; break; }
			out.insert(out.end(), buf, buf + n);
		}
		fclose(f);
		return fits;
	};
	// One list into the stock. One that cannot be read through (the memory ran out part way) is left out
	// whole - what it had added is taken back - with a line in the log, and the others are read.
	const auto read_one = [&](const n3d::ModPlace &p) {
		const n3d::RollingStock::Mark before = stock.mark();
		const n3d::RollingStock::LeftOut out = stock.left_out;
		try
		{
			std::vector<uint8_t> text;
			if (!read_bytes(p.list.c_str(), text, size_t(4) << 20))
			{
				if (text.empty())
				{
					issue("list", "list_unreadable", &p.mod, none, "mod.txt", "mod.txt cannot be read; its units are not known");
					made.not_opened = true;
				}
				else
					issue("list", "list_too_large", &p.mod, none, "mod.txt", "mod.txt is larger than a list is (4 MB); not read");
				return;
			}
			stock.add_text(reinterpret_cast<const char *>(text.data()), text.size(), p.mod);
			++made.files;
			// what the limits left out of this list (rollingstock.h, kStockUnits and those beside it)
			if (stock.left_out.units > out.units)
				issue("limit", "units_left_out", &p.mod, none, "mod.txt", "units past what a list, or all the lists together, may hold are left out", (long long)(stock.left_out.units - out.units));
			if (stock.left_out.trains > out.trains)
				issue("limit", "trains_left_out", &p.mod, none, "mod.txt", "trains past what the lists together may hold are left out", (long long)(stock.left_out.trains - out.trains));
			if (stock.left_out.compositions > out.compositions)
				issue("limit", "compositions_left_out", &p.mod, none, "mod.txt", "compositions too long, or past what the lists together may hold, are left out", (long long)(stock.left_out.compositions - out.compositions));
		}
		catch (...)
		{
			stock.rewind(before);
			try
			{
				made.said_lists.push_back(said("trains: the list of %s could not be read through (out of memory?): left out, the others are read", p.mod.empty() ? "the game" : p.mod.c_str()));
			}
			catch (...)
			{
			}
			issue("list", "list_read_failed", &p.mod, none, "mod.txt", "the list could not be read through (out of memory?): left out, the others are read");
		}
	};
	// the mods that bring models (a nimby3d folder with a manifest.json in it): read after the lists
	std::vector<n3d::PackSource> packs;
	int local_models = 0;
	// Whatever goes wrong over one mod (the memory running out over its list, its name, its paths) leaves
	// that mod out, and the others are read: each has a try block of its own.
	int mods_failed = places.failed;
	for (size_t i = 0; i < places.mods.size() && i < seen.mods.size(); ++i)
	{
		const n3d::ModPlace &p = places.mods[i];
		try
		{
			if (seen.mods[i].list)
				read_one(p);
			// and the models it brings, if any: files of its nimby3d folder, by their plain names
			if (!seen.mods[i].manifest)
				continue;
			n3d::PackSource src;
			src.mod = p.mod;
			src.sig = seen.mods[i].pack_sig;
			src.read = [folder = p.pack, &read_bytes](const std::string &name, std::vector<uint8_t> &out) {
				wchar_t wname[MAX_PATH];
				if (MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, wname, MAX_PATH) == 0)
					return false;
				// (of a manifest no more than tells that it is larger than one may be: the library says so)
				if (name == "manifest.json")
					return read_bytes((folder + wname).c_str(), out, n3d::kManifestBytes + 65536) || !out.empty();
				return read_bytes((folder + wname).c_str(), out, size_t(64) << 20);
			};
			packs.push_back(std::move(src));
			local_models += p.where == 2 ? 1 : 0;
		}
		catch (...)
		{
			++mods_failed;
		}
	}
	for (const std::string &mod : places.doubles)
	{
		try
		{
			made.said_lists.push_back(said("trains: the local mod in the folder %s has the name of a Workshop item read before it: one name, one mod, so it is not read (give the folder a name of its own)", mod.c_str()));
		}
		catch (...)
		{
		}
		issue("list", "local_mod_name_taken", &mod, none, none, "the local mod's folder has the name of a Workshop item: one name, one mod, so it is not read (give the folder a name of its own)");
	}
	try
	{
		stock.finish();
	}
	catch (...)
	{
		// (what the lists hold could not be worked out: none of it, then - every car is drawn as before
		// there were lists - rather than half of it)
		stock = n3d::RollingStock();
		packs.clear();
		made.files = 0;
		made.failed = true;
		try
		{
			made.said_lists.push_back(said("trains: the lists could not be worked out (out of memory?): no car is told apart this time"));
		}
		catch (...)
		{
		}
		issue("list", "lists_failed", nullptr, none, none, "the lists could not be worked out (out of memory?)");
		if (!first)
			return; // (what is in use stays)
	}
	uint64_t print = 0;
	try
	{
		if (mods_failed > 0)
		{
			made.said_lists.push_back(said("trains: %d mods could not be gone through (out of memory?): left out, the others are read", mods_failed));
			issue("other", "mods_skipped", nullptr, none, none, "mods could not be gone through (out of memory?): left out, the others are read", mods_failed);
		}
		made.said_lists.push_back(said("trains: %d local mods read (%d with models of their own)", places.local, local_models));
		if (stock.left_out.units + stock.left_out.trains + stock.left_out.compositions > 0)
			made.said_lists.push_back(said("trains: past what a list may hold and left out: %zu units, %zu trains, %zu compositions (rollingstock.h, kStockUnits and the limits beside it)",
				stock.left_out.units, stock.left_out.trains, stock.left_out.compositions));
		made.said_lists.push_back(said("trains: %zu units in %zu trains read from %d lists (the game's and the Workshop's, from %s): each car is drawn as the kind of vehicle its unit is",
			stock.units.size(), stock.train_count(), made.files, n3d::utf8_name(rd.game.c_str()).c_str()));
		print = stock.fingerprint();
		made.stock_same = !first && print == rd.stock_print;
		if (!made.stock_same)
		{
			made.stock = stock; // (a copy: the reader keeps its own, for the packs and for the next read)
			if (!first)
				made.units_now = n3d::units_now(rd.stock, stock);
		}
	}
	catch (...)
	{
		if (!first)
			throw;
		made.stock = n3d::RollingStock();
	}
	made.mods = places.workshop + places.local;
	made.units = stock.units.size();
	made.compositions = stock.compositions.size();
	if (first)
		g_stock_stage.store(2, std::memory_order_release);

	// ---- the packs: those whose files are as they were are taken as they were last read
	n3d::PacksRead read = n3d::read_packs(packs, rd.packs); // (a pack that cannot be read through is left out there, with a note)
	made.not_opened = made.not_opened || read.not_opened > 0;
	std::vector<int32_t> unit_model(stock.units.size(), -1);
	int with_model = 0;
	{
		std::unordered_map<std::string, int32_t> model_of; // mod / unit -> its model (the first of a name)
		for (size_t m = 0; m < read.models.size(); ++m)
			model_of.emplace(read.models[m]->mod + "/" + read.models[m]->unit, int32_t(m));
		for (size_t u = 0; u < stock.units.size(); ++u)
		{
			const auto it = model_of.find(stock.units[u].mod + "/" + stock.units[u].id);
			if (it != model_of.end())
			{
				unit_model[u] = it->second;
				++with_model;
			}
		}
	}
	// nimby3d_vehicles.txt beside nimby3d.ini: units that borrow another unit's model, a line each,
	// "<mod>/<unit> = <mod>/<unit>" ("game" for the game's own trains; # starts a comment)
	{
		std::vector<uint8_t> text;
		if (read_bytes(rd.borrow_list.c_str(), text, size_t(1) << 20))
		{
			const std::string all(text.begin(), text.end());
			size_t a = 0;
			int lent = 0, bad = 0;
			const auto trim = [](std::string t) {
				while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\r')) t.pop_back();
				size_t k = 0;
				while (k < t.size() && (t[k] == ' ' || t[k] == '\t' || uint8_t(t[k]) == 0xEF || uint8_t(t[k]) == 0xBB || uint8_t(t[k]) == 0xBF)) ++k;
				return t.substr(k);
			};
			const auto split = [](const std::string &t, std::string &mod, std::string &id) {
				const size_t sl = t.find('/');
				if (sl == std::string::npos)
					return false;
				mod = t.substr(0, sl);
				id = t.substr(sl + 1);
				if (mod == "game")
					mod.clear();
				return !id.empty();
			};
			while (a < all.size())
			{
				size_t b = all.find('\n', a);
				if (b == std::string::npos)
					b = all.size();
				std::string line = all.substr(a, b - a);
				a = b + 1;
				const size_t hash = line.find('#');
				if (hash != std::string::npos)
					line.resize(hash);
				const size_t eq = line.find('=');
				if (trim(line).empty())
					continue;
				std::string fm, fu, tm, tu;
				if (eq == std::string::npos || !split(trim(line.substr(0, eq)), fm, fu) || !split(trim(line.substr(eq + 1)), tm, tu))
				{
					if (++bad <= 20)
					{
						made.said_packs.push_back(said("vehicle models: nimby3d_vehicles.txt: a line not of the form <mod>/<unit> = <mod>/<unit>: %s", trim(line).c_str()));
						issue("other", "borrow_line_bad", nullptr, none, "nimby3d_vehicles.txt", "a line not of the form <mod>/<unit> = <mod>/<unit>: " + trim(line));
					}
					continue;
				}
				const int32_t m = n3d::find_model(read.models, tm, tu);
				int matched = 0;
				for (size_t u = 0; u < stock.units.size(); ++u)
					if (stock.units[u].mod == fm && stock.units[u].id == fu)
					{
						if (m >= 0)
							unit_model[u] = m;
						++matched;
					}
				if (m < 0 || matched == 0)
				{
					if (++bad <= 20)
					{
						const std::string what = said("%s/%s borrows %s/%s, but %s", fm.empty() ? "game" : fm.c_str(), fu.c_str(), tm.empty() ? "game" : tm.c_str(), tu.c_str(),
							m < 0 ? "no model of that name was found" : "no unit of that name is in the lists");
						made.said_packs.push_back("vehicle models: nimby3d_vehicles.txt: " + what);
						issue("other", "borrow_not_found", &fm, fu, "nimby3d_vehicles.txt", what);
					}
					continue;
				}
				++lent;
				with_model += matched;
			}
			made.said_packs.push_back(said("vehicle models: nimby3d_vehicles.txt: %d units borrow a model%s", lent, bad ? " (some lines could not be used, see above)" : ""));
		}
	}
	for (const std::string &note : read.notes)
		made.said_packs.push_back("vehicle models: " + note);
	if (read.notes_left_out > 0)
		made.said_packs.push_back(said("vehicle models: and %zu more of the like, not listed", read.notes_left_out));
	for (const n3d::VehicleIssue &i : read.issues)
	{
		issue(i.kind, i.code, &i.mod, i.unit, i.file, i.detail);
		// (a model a manifest names that is not used: an issue that names its unit - but for those of a
		// model's textures: that model is used, a material of it in its plain colour)
		made.refused += (!i.unit.empty() && !n3d::issue_of_a_texture(i)) || strcmp(i.code, "model_entry_incomplete") == 0 ? 1 : 0;
	}
	made.issues_left_out += read.issues_left_out;
	if (!read.models.empty())
		made.summary = std::to_string(read.models.size()) + " models for " + std::to_string(with_model) + " units";
	// N3D_TEST_MODEL=<mod>/<unit>: every car drawn with that model (the replay host has no such trains).
	// Several, with | between them: every car is drawn with each in turn, for N3D_TEST_MODEL_PICTURES
	// pictures (60 if that is not said), and the last stays - trains that come into view and leave it.
	char test[2048];
	const DWORD tn = GetEnvironmentVariableA("N3D_TEST_MODEL", test, sizeof(test));
	if (tn > 0 && tn < sizeof(test))
	{
		const std::string all(test);
		for (size_t a = 0; a <= all.size();)
		{
			const size_t e = std::min(all.find('|', a), all.size());
			const std::string t = all.substr(a, e - a);
			const size_t slash = t.find('/');
			made.test_model = slash != std::string::npos ? n3d::find_model(read.models, t.substr(0, slash), t.substr(slash + 1)) : -1;
			made.test_tour.push_back(made.test_model);
			made.said_packs.push_back(said("vehicle models: every car drawn as %s (%s)", t.c_str(), made.test_model >= 0 ? "found" : "NOT found"));
			a = e + 1;
		}
	}
	made.said_packs.push_back(said("vehicle models: %zu models read (%.1f MB of files read, %.1f MB kept for the card, %.1f MB of texture files kept)", read.models.size(),
		double(read.read_bytes) / 1048576.0, double(read.kept_bytes) / 1048576.0, double(read.texture_bytes) / 1048576.0));
	made.manifests = int(packs.size());
	made.with_model = with_model;
	made.packs_read = read.packs_read;
	made.packs_as_were = read.packs_as_were;
	made.models = std::move(read.models);
	made.unit_model = std::move(unit_model);
	// (only now, when nothing more can go wrong, is it what the next read is compared with)
	rd.packs = std::move(read.cache);
	if (!made.stock_same)
	{
		rd.stock = std::move(stock);
		rd.stock_print = print;
	}
	QueryPerformanceCounter(&t1);
	made.ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
}

// The reader, after its first read: looks at the files every so often and reads again when they have
// changed and settled (stock_reload.h, ReloadTimer). Never returns.
void stock_watch(StockReader &rd, n3d::ReloadTimer &timer)
{
	// (what it reads from now on is wanted in a few seconds, not in this picture: the game's own threads first)
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	for (;;)
	{
		Sleep(DWORD(timer.wait()));
		// (not before what was made last is taken: there is one place to hand things over in)
		if (g_stock_stage.load(std::memory_order_acquire) != 4)
			continue;
		// what the render thread left there of the tables it had before: let go of here, off its thread
		if (g_stock_made.gen != 0)
			g_stock_made = StockMade();
		n3d::ModPlaces places;
		n3d::StockSeen seen;
		uint64_t all = 0;
		try
		{
			places = n3d::find_mods(rd.game, rd.local_dir);
			seen = n3d::look_at_mods(places, rd.borrow_list);
			all = seen.all();
			if (!timer.look(int64_t(GetTickCount64()), all))
				continue;
		}
		catch (...)
		{
			continue; // (looked at again in a while)
		}
		StockMade &made = g_stock_made;
		made.gen = ++rd.gen;
		g_stock_begun.store(rd.gen, std::memory_order_release);
		try
		{
			made.changed = n3d::diff_seen(rd.seen, seen);
			made.changed.again = timer.again_now; // (nothing changed: the read before could not open a file)
			read_rolling_stock(rd, places, seen, false);
			if (!made.failed)
				rd.seen = std::move(seen);
		}
		catch (...)
		{
			made.failed = true;
		}
		// (read or not, the files as they were are done with: they are read again when they change again -
		// or, if one of them could not be opened, in a while without that, a few times: ReloadTimer)
		timer.read_done(int64_t(GetTickCount64()), all, made.not_opened && !made.failed);
		g_stock_stage.store(5, std::memory_order_release);
	}
}

// The reader's thread (`watch` not null: it stays and watches the files); without a thread, called once
// by the render thread itself.
DWORD WINAPI stock_worker(void *watch)
{
	StockReader &rd = g_stock_reader;
	StockMade &made = g_stock_made;
	n3d::ReloadTimer timer;
	bool lists_made = false;
	try
	{
		// (N3D_GAME_DIR: where the game is, for the replay host, which runs elsewhere)
		wchar_t game[MAX_PATH];
		const DWORD got = GetEnvironmentVariableW(L"N3D_GAME_DIR", game, MAX_PATH);
		rd.game = got == 0 || got >= MAX_PATH ? std::wstring(g_dir) : std::wstring(game);
		// The player's own (local) mods: <Saved Games>\Weird and Wry\NIMBY Rails\mods\<mod>\mod.txt, beside the
		// saves (N3D_MODS_DIR: elsewhere, for tests). A mod is known by its folder's name, as a Workshop item is by
		// its number, and its nimby3d\manifest.json names that folder as its source (the train editor writes so).
		wchar_t mods[MAX_PATH] = L"";
		const DWORD n = GetEnvironmentVariableW(L"N3D_MODS_DIR", mods, MAX_PATH);
		if (n == 0 || n >= MAX_PATH)
		{
			wchar_t home[MAX_PATH];
			const DWORD hn = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
			mods[0] = 0;
			if (hn > 0 && hn < MAX_PATH - 64)
				swprintf(mods, MAX_PATH, L"%ls\\Saved Games\\Weird and Wry\\NIMBY Rails\\mods", home);
		}
		rd.local_dir = mods;
		rd.borrow_list = std::wstring(g_dir) + L"\\nimby3d_vehicles.txt";
		const n3d::ModPlaces places = n3d::find_mods(rd.game, rd.local_dir);
		n3d::StockSeen seen = n3d::look_at_mods(places, rd.borrow_list);
		timer.read_done(int64_t(GetTickCount64()), seen.all());
		made.gen = rd.gen = 1;
		read_rolling_stock(rd, places, seen, true);
		lists_made = true;
		rd.seen = std::move(seen);
	}
	catch (...)
	{
		// (Past the lists - they are handed over whatever happens - this is of the packs as a whole. What was
		// made so far is what there is: no models.)
		lists_made = lists_made || g_stock_stage.load(std::memory_order_acquire) >= 2;
		try
		{
			made.gen = rd.gen = 1;
			StockIssue i;
			i.kind = lists_made ? "manifest" : "list";
			i.code = lists_made ? "packs_read_failed" : "lists_failed";
			i.detail = lists_made ? "the packs could not be read through (out of memory?): no car has a model of its own this time" : "the lists could not be read (out of memory?)";
			made.failed = made.failed || !lists_made;
			made.issues.push_back(i);
			made.said_packs.push_back(lists_made ? "vehicle models: the packs could not be read through (out of memory?): no car has a model of its own this time" :
				"trains: the lists could not be read (out of memory?): no car is told apart this time");
		}
		catch (...)
		{
		}
	}
	// (never left short of its last stage: the render thread asks for it every picture)
	timer.read_done(int64_t(GetTickCount64()), timer.in_use, made.not_opened && !made.failed);
	g_stock_stage.store(3, std::memory_order_release);
	if (watch != nullptr)
		stock_watch(rd, timer);
	return 0;
}

// ---- what the health lines are told of the mods (health.h)
int g_issues_gen = 0, g_issues_said = 0, g_issues_more = 0; // the `issue` lines of the read in use: written, and not written for being too many
// ... of them, those of the card, one of a kind (bit 0 card_full, 1 upload_failed, 2 limit_frame_triangles, 3 textures_unsupported, 4 texture_card_full, 5 texture_upload_failed, 6 textures_late)
uint32_t g_gpu_issues_said = 0;
// (they are counted read by read)
void health_issues_of(int gen)
{
	if (gen == g_issues_gen)
		return;
	g_issues_gen = gen;
	g_issues_said = g_issues_more = 0;
	g_gpu_issues_said = 0;
}
// One thing not used, cut or refused, of read `gen`: a line of its own while they are few
// (n3d::kHealthIssues a read), then counted. Returns whether it was written.
bool health_issue(int gen, const StockIssue &i)
{
	health_issues_of(gen);
	if (g_issues_said >= n3d::kHealthIssues)
	{
		++g_issues_more;
		return false;
	}
	++g_issues_said;
	n3d::HealthLine l("issue");
	l.num("gen", gen).word("kind", i.kind).word("code", i.code);
	if (i.of_mod)
		l.text("mod", i.mod.empty() ? std::string("game") : i.mod);
	l.text_if("unit", i.unit).text_if("file", i.file);
	if (i.n >= 0)
		l.num("n", i.n);
	l.text_if("detail", i.detail);
	health(l);
	return true;
}
// ... and how many more there were than lines (said again whenever it grows)
void health_issues_more()
{
	if (g_issues_more > 0)
		health(n3d::HealthLine("issues_more").num("gen", g_issues_gen).num("n", g_issues_more));
}
// Something of the card's (a model that cannot be sent, cars turned away): once a read, however many
// models or pictures it is true of.
void health_gpu_issue(int bit, const char *kind, const char *code, const n3d::VehicleModel *vm, const std::string &detail, long long n = -1)
{
	health_issues_of(g_stock_gen);
	if ((g_gpu_issues_said >> bit) & 1u)
		return;
	g_gpu_issues_said |= 1u << bit;
	StockIssue i;
	i.kind = kind;
	i.code = code;
	if (vm != nullptr)
	{
		i.of_mod = true;
		i.mod = vm->mod;
		i.unit = vm->unit;
	}
	i.detail = detail;
	i.n = n;
	if (!health_issue(g_stock_gen, i))
		health_issues_more();
}
// The `stock` line of a read in use, and the issues of it before: when the line is there, they all are.
void health_stock(const StockMade &made, const char *state)
{
	health_issues_of(made.gen);
	for (const StockIssue &i : made.issues)
		health_issue(made.gen, i);
	g_issues_more += int(std::min<size_t>(made.issues_left_out, 1000000));
	health_issues_more();
	n3d::HealthLine l("stock");
	l.word("state", state).num("gen", made.gen).num("in_use", g_stock_gen);
	if (g_stock_gen == made.gen)
		l.num("mods", made.mods).num("lists", made.files).num("units", (long long)made.units).num("compositions", (long long)made.compositions).num("manifests", made.manifests)
			.num("models", (long long)g_vmodels.size()).num("refused", made.refused).num("own", made.with_model);
	l.num("ms", (long long)std::llround(made.ms)).num("issues", (long long)(made.issues.size() + made.issues_left_out)).num("watch", g_stock_watched ? 1 : 0);
	health(l);
	if (g_stock_gen == made.gen)
		g_stock_health = l.str();
	g_stock_off_said = false; // (said again after this line, if the trains are off: the last line is what holds)
}

// ---- the models' textures (model_textures.h) on their way to the card
// A texture goes to the card when a car is first to be drawn with a model painted with it. Its file,
// kept as it was read, is unpacked and its smaller copies are made by a thread of its own (a texture
// of 2048 pixels a side takes a tenth of a second and more: the game's picture cannot wait for that),
// and the render thread sends what that thread has ready: no more than kTextureUploadBytes in one
// picture of the game (the first whatever its size), no more than kTextureCardBytes in all. Until a
// model's textures are all on the card its cars keep the generic model, as they do while the model
// itself waits its turn (send_model). A model whose textures have no room there, or one of which the
// card will not take, is drawn in its plain colours: it is never left out for them. Nor does it wait
// for ever: one that has waited kTextureLateMs is drawn in its plain colours until its textures are
// there, and the health lines say that it waits (textures_late).
// A model asks for its textures in every picture it is in view without them, and the thread works
// for those that ask: what it is asked, in which order it unpacks, and what becomes of a texture
// whose model asks no more - its train left the view, the 3D view was closed, the models were
// switched off - is model_textures.h's (TextureQueue). Here are the thread, its lock and the card.
constexpr size_t kTextureUploadBytes = size_t(16) << 20;
constexpr uint64_t kTextureCardBytes = uint64_t(512) << 20;
size_t g_texture_sent_bytes = 0; // this picture's
struct TextureWork
{
	SRWLOCK lock = SRWLOCK_INIT;
	CONDITION_VARIABLE wake = CONDITION_VARIABLE_INIT;
	n3d::TextureQueue<n3d::TexturePtr, std::unique_ptr<n3d::TextureMips>> queue; // what is asked for, what lies unpacked (under the lock)
	int thread = 0; // 0 not begun; 1 there; -1 none to be had: the render thread unpacks them itself
};
TextureWork g_texture_work;
uint64_t g_textures_unpacked = 0; // how many went through it, for the log

std::unique_ptr<n3d::TextureMips> texture_unpacked(const n3d::ModelTexture &tex)
{
	try
	{
		n3d::TexturePixels px;
		std::string why;
		const char *code = "";
		if (!n3d::texture_decode(tex.png.data(), tex.png.size(), px, why, code))
			return nullptr; // (never: the reader unpacked this very file once)
		auto mips = std::make_unique<n3d::TextureMips>();
		n3d::texture_mips(px, *mips);
		return mips->levels > 0 ? std::move(mips) : nullptr;
	}
	catch (...)
	{
		return nullptr;
	}
}
DWORD WINAPI texture_worker(LPVOID)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	TextureWork &w = g_texture_work;
	for (;;)
	{
		n3d::TexturePtr tex;
		AcquireSRWLockExclusive(&w.lock);
		// (it rests until a model asks or a picture begins - and, while anything is asked for or lies
		// unpacked, looks at the clock every second, for when no picture comes any more: that is let go then)
		while (!w.queue.next(tex))
			if (!SleepConditionVariableSRW(&w.wake, &w.lock, w.queue.known.empty() ? INFINITE : 1000, 0))
				w.queue.idle(int64_t(GetTickCount64()));
		const uint32_t round = w.queue.round;
		ReleaseSRWLockExclusive(&w.lock);
		// (N3D_TEST_TEXTURE_MS, for the replay: every texture takes so much longer to unpack - a slow disk
		// or processor, as it were, so that what a model does that waits long for its textures can be seen)
		static const DWORD slow = [] {
			double ms = 0;
			return env_number(L"N3D_TEST_TEXTURE_MS", ms) && ms > 0 ? DWORD(std::min(ms, 60000.0)) : DWORD(0);
		}();
		if (slow != 0)
			Sleep(slow);
		std::unique_ptr<n3d::TextureMips> mips = texture_unpacked(*tex);
		const uint64_t bytes = mips ? mips->px.size() : 0;
		AcquireSRWLockExclusive(&w.lock);
		w.queue.done(tex->sha, round, std::move(mips), bytes); // (kept only if it is still asked for)
		ReleaseSRWLockExclusive(&w.lock);
	}
}
// A texture unpacked for the card: 1 `out` is it, 0 not yet (it is asked for), -1 it cannot be had.
// `take`: the card takes it in this picture, if it is there; without, this only says that the model
// still wants it. Asked in every picture a model is in view without the texture: the thread works for
// those that ask, and what nobody asks for any more is forgotten (model_textures.h, TextureQueue).
int texture_ready(const n3d::TexturePtr &tex, bool take, std::unique_ptr<n3d::TextureMips> &out)
{
	TextureWork &w = g_texture_work;
	if (w.thread == 0)
	{
		const HANDLE thread = CreateThread(nullptr, 0, &texture_worker, nullptr, 0, nullptr);
		w.thread = thread != nullptr ? 1 : -1;
		if (thread != nullptr)
			CloseHandle(thread);
	}
	if (w.thread < 0)
	{
		if (!take)
			return 0;
		out = texture_unpacked(*tex);
		++g_textures_unpacked;
		return out ? 1 : -1;
	}
	int got = 0;
	AcquireSRWLockExclusive(&w.lock);
	try
	{
		got = w.queue.ask(tex->sha, tex, take, out);
	}
	catch (...)
	{
		got = 0; // (no memory to ask by: asked again in the next picture)
	}
	ReleaseSRWLockExclusive(&w.lock);
	WakeAllConditionVariable(&w.wake);
	g_textures_unpacked += got != 0 ? 1 : 0;
	return got;
}
// A picture begins: what no model has asked for in a long while is forgotten, and what lies unpacked
// for models that ask no more makes room for what is wanted now (TextureQueue::begin_picture). The log
// is told when textures were let go unused - not picture by picture: at most every ten seconds.
void textures_begin_picture()
{
	TextureWork &w = g_texture_work;
	if (w.thread < 0)
		return; // (no thread: nothing is asked of one)
	AcquireSRWLockExclusive(&w.lock);
	const bool wake = w.queue.begin_picture(int64_t(GetTickCount64()));
	const uint64_t dropped = w.queue.dropped, unpacked = w.queue.dropped_unpacked, bytes = w.queue.dropped_bytes;
	ReleaseSRWLockExclusive(&w.lock);
	if (wake)
		WakeAllConditionVariable(&w.wake);
	static uint64_t said = 0, said_at = 0;
	const uint64_t now = GetTickCount64();
	if (dropped != said && (said == 0 || now - said_at >= 10000))
	{
		said = dropped;
		said_at = now;
		logf("vehicle models: %llu textures so far were asked for by models that then left the view (or were drawn otherwise) before the card had them: forgotten, %llu of them unpacked (%.1f MB); they are asked for again when their models are in view again",
			(unsigned long long)dropped, (unsigned long long)unpacked, double(bytes) / 1048576.0);
	}
}
// The mods were read again: what was asked for is asked again by the models that are still there.
void textures_forget_asked()
{
	TextureWork &w = g_texture_work;
	AcquireSRWLockExclusive(&w.lock);
	w.queue.forget();
	ReleaseSRWLockExclusive(&w.lock);
}
// One on the card, with its smaller copies. Its colours stay as the screen shows them, like the colours
// of the models' vertices (no conversion on the way in or out: ps_car_tex takes both the same way).
ID3D11ShaderResourceView *texture_to_card(ID3D11Device *dev, const n3d::TextureMips &mips)
{
	D3D11_TEXTURE2D_DESC d = {};
	d.Width = mips.w; d.Height = mips.h; d.MipLevels = mips.levels; d.ArraySize = 1;
	d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA init[16] = {};
	if (mips.levels == 0 || mips.levels > 16 || mips.levels != n3d::texture_levels(mips.w, mips.h) || mips.px.size() != n3d::texture_card_bytes(mips.w, mips.h))
		return nullptr;
	size_t at = 0;
	for (uint32_t l = 0; l < mips.levels; ++l)
	{
		const uint32_t w = std::max<uint32_t>(1, mips.w >> l), h = std::max<uint32_t>(1, mips.h >> l);
		init[l].pSysMem = mips.px.data() + at;
		init[l].SysMemPitch = w * 4;
		at += size_t(w) * h * 4;
	}
	ID3D11Texture2D *t = nullptr;
	ID3D11ShaderResourceView *view = nullptr;
	if (FAILED(dev->CreateTexture2D(&d, init, &t)) || FAILED(dev->CreateShaderResourceView(t, nullptr, &view)))
		view = nullptr;
	safe_release(t);
	return view;
}
// A model gives back what it holds of the card's textures (they stay there while another model holds
// them, or until the mods are read again: stock_swap).
void model_textures_back(Gfx::ModelTextures &mp)
{
	for (const std::string &sha : mp.took)
		g.textures.give_back(sha);
	mp.took.clear();
	mp.srv.clear();
}
// Model m's textures to the card, as far as this picture goes. Returns whether that is settled: they
// are all there, or the model has none, or it is to be drawn in its plain colours - for good, or, having
// waited long for them, until they are there.
bool settle_model_textures(ID3D11Device *dev, size_t m)
{
	if (m >= g.model_textures.size() || m >= g_vmodels.size())
		return true;
	Gfx::ModelTextures &mp = g.model_textures[m];
	const n3d::VehicleModel &vm = (*g_vmodels[m]);
	if (vm.textures.empty() || mp.state != 0)
		return true;
	const auto plain = [&](int bit, const char *code, const std::string &detail) {
		model_textures_back(mp);
		mp.state = 2;
		static int said = 0;
		if (said++ < 6)
			logf("vehicle models: %s/%s is drawn in its plain colours: %s", vm.mod.empty() ? "game" : vm.mod.c_str(), vm.unit.c_str(), detail.c_str());
		health_gpu_issue(bit, "gpu", code, &vm, detail + "; the model is drawn in its plain colours");
		return true;
	};
	if (g.ps_car_tex == nullptr || g.vs_model_tex == nullptr || g.il_model_tex == nullptr)
		return plain(3, "textures_unsupported", "the graphics card could not make what drawing textures on models needs");
	mp.srv.resize(vm.textures.size(), nullptr);
	// what of its textures the card has not: is there room for all of that?
	uint64_t need = 0;
	for (size_t i = 0; i < vm.textures.size(); ++i)
		if (mp.srv[i] == nullptr && g.textures.held.count(vm.textures[i]->sha) == 0)
			need += n3d::texture_card_bytes(vm.textures[i]->w, vm.textures[i]->h);
	if (g.textures.bytes + need > kTextureCardBytes)
		return plain(4, "texture_card_full", "the textures on the graphics card take as much as they may (" + std::to_string(kTextureCardBytes >> 20) + " MB), and this model's have no room there");
	bool waiting = false;
	for (size_t i = 0; i < vm.textures.size(); ++i)
	{
		if (mp.srv[i] != nullptr)
			continue;
		const n3d::TexturePtr &tex = vm.textures[i];
		if (ID3D11ShaderResourceView *const *there = g.textures.take(tex->sha))
		{
			mp.srv[i] = *there;
			mp.took.push_back(tex->sha);
			continue;
		}
		const uint64_t bytes = n3d::texture_card_bytes(tex->w, tex->h);
		// (asked for also in a picture that has sent its share: only what is asked for picture after
		// picture is unpacked and kept, and this model is in view and waits its turn)
		const bool room = g_texture_sent_bytes == 0 || g_texture_sent_bytes + bytes <= kTextureUploadBytes;
		std::unique_ptr<n3d::TextureMips> mips;
		const int got = texture_ready(tex, room, mips);
		if (got == 0)
		{
			waiting = true; // (it is not unpacked yet, or it is and goes in a picture after this one)
			continue;
		}
		ID3D11ShaderResourceView *view = got > 0 ? texture_to_card(dev, *mips) : nullptr;
		if (view == nullptr)
			return plain(5, "texture_upload_failed", got > 0 ? "the graphics card did not take one of its textures" : "one of its textures could not be made ready for the graphics card (out of memory?)");
		g.textures.put(tex->sha, view, bytes);
		g_texture_sent_bytes += size_t(bytes);
		mp.srv[i] = view;
		mp.took.push_back(tex->sha);
	}
	if (!waiting)
	{
		mp.state = 1;
		mp.wait.over();
		mp.late = false;
		return true;
	}
	// It waits - and not for ever without a word: after kTextureLateMs in view it is drawn in its plain
	// colours until its textures are there (as a model is whose textures are sent anew after the mods
	// were read again), and the health lines say that a model waits that long.
	if (!mp.late && mp.wait.waits(g_frame, int64_t(GetTickCount64())))
	{
		mp.late = true;
		static int said = 0;
		if (said++ < 6)
			logf("vehicle models: %s/%s has waited %d seconds for its textures: drawn in its plain colours until they are on the card", vm.mod.empty() ? "game" : vm.mod.c_str(), vm.unit.c_str(), int(n3d::kTextureLateMs / 1000));
		health_gpu_issue(6, "gpu", "textures_late", &vm, "its textures were not ready for the graphics card after " + std::to_string(n3d::kTextureLateMs / 1000) + " seconds in view; the model is drawn in its plain colours until they are");
	}
	return mp.late;
}

extern std::vector<FollowedCar> g_followed;
extern n3d::UnitBook g_units_book;
// The lists changed: each car keeps its unit by the unit's name (`units_now`: per unit of the lists
// as they were, its number now, -1 if it is gone).
void stock_renumber_cars(const std::vector<int32_t> &units_now)
{
	const auto now = [&units_now](int32_t u) { return u >= 0 && size_t(u) < units_now.size() ? units_now[size_t(u)] : -1; };
	for (FollowedCar &f : g_followed)
	{
		if (f.unit < 0)
			continue;
		f.unit = now(f.unit);
		if (f.unit < 0)
		{
			// (its unit is gone: it is told anew, as a car first seen)
			f.unit_src = n3d::unit_from::none;
			f.bind_train = 0;
			f.bind_index = 0xFFFF;
		}
	}
	for (n3d::Car &c : g_cars)
		if (c.unit >= 0)
			c.unit = now(c.unit);
	for (n3d::Car &c : g_cars_built)
		if (c.unit >= 0)
			c.unit = now(c.unit);
}

// N3D_TEST_MODEL, of the table of models as it is now (asked of the table it is in: no index is trusted
// across the hand-over).
void take_test_model(const StockMade &made)
{
	const auto there = [](int32_t m) { return m >= 0 && size_t(m) < g_vmodels.size() ? m : -1; };
	g_test_model = there(made.test_model);
	g_test_tour.clear();
	if (made.test_tour.size() > 1)
		for (const int32_t m : made.test_tour)
			g_test_tour.push_back(there(m));
}

// What a later read made takes the place of what is in use: between two pictures, when no draw names
// a model's buffers. The lists: if they came out as they were, every unit keeps its number and all
// that was told of the cars stays. If not, a unit's number is its place in the new lists: what was
// verified of the game's unit hashes is kept by the units' names (UnitBook::restock), a car followed
// keeps its unit by its name, and what was learnt from the lists as they were - the session's hashes,
// which unit a picture is - is learnt again. The models: one made from the same files as before is the
// same model, and what the card holds of it moves to its new place in the table; what the card holds
// of the others is let go, and the room that leaves is there for the models to come (send_model).
void stock_swap(StockMade &made)
{
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	if (made.failed)
	{
		logf("mods: read again (read %d) because %s, but that could not be done (out of memory?): what was read before stays in use", made.gen, made.changed.text().c_str());
		StockIssue i;
		i.code = "reload_failed";
		i.detail = "the mods could not be read again (out of memory?): what was read before stays in use";
		made.issues.push_back(i);
		health_stock(made, "failed");
		return;
	}
	int hashes_kept = -1;
	if (!made.stock_same)
	{
		hashes_kept = g_units_book.restock(g_stock, made.stock, made.units_now);
		stock_renumber_cars(made.units_now);
		std::swap(g_stock, made.stock); // (the lists as they were go back to the reader, which lets go of them)
		g_stock_files = made.files;
		// which unit a picture is was learnt from the units as they were numbered
		g_car_pictures.clear();
		g_car_picture_guesses.clear();
		g_pic_votes.clear();
		g_pic_shared.clear();
		g_pics_learnt = 0;
		for (const std::string &line : made.said_lists)
			logf("%s", line.c_str());
	}
	// the models: what the card holds of those that stay, to their new places
	const n3d::CarryPlan plan = n3d::plan_carry(g_vmodels, made.models);
	const uint64_t card_before = g.model_card_bytes;
	int on_card_before = g.models_on_card;
	int textures_freed = 0;
	textures_forget_asked(); // (what was being unpacked for the models as they were: those that stay ask again)
	if (g.model_bufs_made)
	{
		n3d::carry_levels(plan, g.model_bufs, g.model_sent,
			[](Gfx::ModelBuffers &mb) { safe_release(mb.vb); safe_release(mb.ib); safe_release(mb.tb); mb = Gfx::ModelBuffers(); },
			[](const Gfx::ModelBuffers &mb) { return mb.vb != nullptr && mb.ib != nullptr && mb.count > 0; });
		// Their textures: a model that stays keeps those it holds on the card, one that is gone gives its
		// own back, and what no model holds any more, nor any model of the new table names, is let go: a
		// texture of models that stay - or of one made anew from other files, if that file is the same -
		// is not sent a second time, and one exported again and again leaves only its latest there. A
		// model that was drawn in its plain colours for the card's sake is tried again, as a model that
		// could not be sent is.
		n3d::carry_models(plan, g.model_textures, [](Gfx::ModelTextures &mt) { model_textures_back(mt); });
		std::unordered_set<std::string> named;
		for (const n3d::ModelPtr &vm : made.models)
			for (const n3d::TexturePtr &t : vm->textures)
				named.insert(t->sha);
		textures_freed = int(g.textures.sweep([&named](const std::string &sha) { return named.count(sha) != 0; }, [](ID3D11ShaderResourceView *v) { if (v != nullptr) v->Release(); }));
		for (Gfx::ModelTextures &mt : g.model_textures)
		{
			if (mt.state == 2)
				mt.state = 0;
			// (and one that waited waits anew: its textures are asked for again from now)
			mt.late = false;
			mt.wait.over();
		}
		g.model_card_bytes = 0;
		g.models_on_card = 0;
		for (size_t m = 0; m * 3 + 2 < g.model_bufs.size(); ++m)
		{
			uint64_t bytes = 0;
			for (size_t l = 0; l < 3; ++l)
				bytes += g.model_bufs[m * 3 + l].bytes;
			g.model_card_bytes += bytes;
			g.models_on_card += bytes > 0 ? 1 : 0;
		}
	}
	g.models_said = -1; // (the log is told anew how many models the card holds, once those wanted now are sent)
	// (the last picture's draws name the table's places as they were; so do its cars)
	g_model_draws.clear();
	g_model_inst.clear();
	g_car_placed.clear();
	for (n3d::Car &c : g_cars)
		c.model = -1;
	g_vmodels.swap(made.models); // (the table as it was goes back to the reader too)
	g_unit_model = made.unit_model.size() == g_stock.units.size() ? std::move(made.unit_model) : std::vector<int32_t>(g_stock.units.size(), -1);
	g_vmodels_summary = made.summary;
	take_test_model(made);
	for (int32_t &m : g_unit_model)
		if (m >= 0 && size_t(m) >= g_vmodels.size())
			m = -1;
	g_stock_gen = made.gen;
	for (const std::string &line : made.said_packs)
		logf("%s", line.c_str());
	QueryPerformanceCounter(&t1);
	const double swap_ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
	const int models_new = int(g_vmodels.size() - plan.kept);
	char lists[160];
	if (made.stock_same)
		snprintf(lists, sizeof(lists), "the lists as they were");
	else
		snprintf(lists, sizeof(lists), "the lists changed (%zu units now, %d verified unit hashes kept)", g_stock.units.size(), hashes_kept);
	logf("mods: read again (read %d) in %.0f ms because %s: %s; %d packs read, %d taken as they were; models: %zu the same, %d new or changed, %zu gone; of them on the card %d stay (%.1f MB), %d were let go (%.1f MB); of their textures %zu stay there (%.1f MB), %d were let go; taken over between two pictures in %.2f ms",
		made.gen, made.ms, made.changed.text().c_str(), lists, made.packs_read, made.packs_as_were, plan.kept, models_new, plan.gone,
		g.models_on_card, double(g.model_card_bytes) / 1048576.0, on_card_before - g.models_on_card, double(card_before - g.model_card_bytes) / 1048576.0,
		g.textures.held.size(), double(g.textures.bytes) / 1048576.0, textures_freed, swap_ms);
	health(n3d::HealthLine("reload").num("gen", made.gen).num("ms", (long long)std::llround(made.ms)).tenths("swap_ms", swap_ms)
		.num("mods_added", (long long)made.changed.added.size()).num("mods_removed", (long long)made.changed.removed.size())
		.num("lists_changed", (long long)made.changed.lists.size()).num("packs_changed", (long long)made.changed.packs.size()).num("other_changed", made.changed.other || made.changed.doubles ? 1 : 0)
		.num("stock_changed", made.stock_same ? 0 : 1).num("packs_read", made.packs_read).num("packs_kept", made.packs_as_were)
		.num("models_kept", (long long)plan.kept).num("models_new", models_new).num("models_gone", (long long)plan.gone)
		.num("card_kept", g.models_on_card).num("card_freed", on_card_before - g.models_on_card)
		.num("tex_kept", (long long)g.textures.held.size()).num("tex_freed", textures_freed));
	health_stock(made, "ready");
}

// What the reader has made since is taken over (render thread): the lists and the packs of the first
// read as each is made; a later read's (`between_pictures`: only there) all at once.
void stock_take(bool between_pictures)
{
	const int begun = g_stock_begun.load(std::memory_order_acquire);
	if (begun > g_stock_reading_said)
	{
		g_stock_reading_said = begun;
		health(n3d::HealthLine("stock").word("state", "reading").num("gen", begun).num("in_use", g_stock_gen).num("watch", g_stock_watched ? 1 : 0));
		g_stock_off_said = false;
	}
	const int stage = g_stock_stage.load(std::memory_order_acquire);
	if (!g_stock_read && (stage == 2 || stage == 3))
	{
		g_stock = std::move(g_stock_made.stock);
		g_stock_files = g_stock_made.files;
		g_unit_model.assign(g_stock.units.size(), -1); // (no model yet: the packs follow)
		g_vmodels_summary = "still being read";
		for (const std::string &line : g_stock_made.said_lists)
			logf("%s", line.c_str());
		g_stock_read = true;
	}
	if (g_stock_read && !g_models_read && stage == 3)
	{
		StockMade &made = g_stock_made;
		g_vmodels = std::move(made.models);
		if (made.unit_model.size() == g_stock.units.size())
			g_unit_model = std::move(made.unit_model);
		g_vmodels_summary = made.summary;
		take_test_model(made);
		for (int32_t &m : g_unit_model)
			if (m >= 0 && size_t(m) >= g_vmodels.size())
				m = -1;
		for (const std::string &line : made.said_packs)
			logf("%s", line.c_str());
		g_models_read = true;
		g_stock_gen = made.gen > 0 ? made.gen : 1;
		made.gen = g_stock_gen;
		logf("mods: read (read %d) in %.0f ms: %d lists, %d packs%s", made.gen, made.ms, made.files, made.manifests,
			g_stock_watched ? "; their files are watched from now on, and read again when they change (reload_mods=0 in nimby3d.ini: not)" : "; read this once (they are not watched)");
		health_stock(made, made.failed ? "failed" : "ready");
		// (from here on the reader may make the next: stock_watch; one that read this once is done with it)
		if (g_stock_watched)
			g_stock_stage.store(4, std::memory_order_release);
		else
			g_stock_made = StockMade();
	}
	if (stage == 5 && between_pictures)
	{
		stock_swap(g_stock_made);
		g_stock_stage.store(4, std::memory_order_release);
	}
}

// Whether the lists are read: the trains can be told apart. The first call sets the reader to work;
// each call takes over what it has made since (the lists, then the packs).
bool stock_ready()
{
	if (g_stock_read && g_models_read)
		return true;
	if (g_stock_stage.load(std::memory_order_acquire) == 0)
	{
		g_stock_stage.store(1, std::memory_order_release);
		g_stock_begun.store(1, std::memory_order_release);
		g_stock_watched = g_reload_mods;
		static int watch_it = 1;
		const HANDLE thread = CreateThread(nullptr, 0, &stock_worker, g_stock_watched ? &watch_it : nullptr, 0, nullptr);
		if (thread == nullptr)
			g_stock_watched = false;
		stock_take(false); // (the health lines are told it has begun)
		if (thread != nullptr)
			CloseHandle(thread);
		else
			stock_worker(nullptr); // (no thread to be had: here and now, once, as it used to be)
	}
	stock_take(false);
	return g_stock_read;
}

// The models' levels of detail go to the card when a car is first to be drawn with one: a model's three
// levels together, no more than kModelUploadBytes of them in one picture (the first of a picture whatever
// its size) and the rest in the pictures after - until then the car keeps the generic model -, and no
// more than kModelCardBytes in all. (They all went at once, in the picture the lists were read in: every
// model of every pack on the card, whether or not its trains are in the save.)
constexpr size_t kModelUploadBytes = size_t(8) << 20;
constexpr uint64_t kModelCardBytes = uint64_t(768) << 20;
size_t g_model_sent_bytes = 0; // this picture's
int g_model_sent_count = 0;

// The table of the models' buffers, none sent yet.
void make_model_buffers()
{
	g.model_bufs_made = true;
	g.model_bufs.assign(g_vmodels.size() * 3, Gfx::ModelBuffers());
	g.model_sent.assign(g_vmodels.size(), 0);
	g.model_textures.assign(g_vmodels.size(), Gfx::ModelTextures()); // (no texture is on the card yet either: g.textures is empty)
	g.model_card_bytes = 0;
	g.models_on_card = 0;
}

// Model m to the card, if it is not there and this picture still has room. One that cannot be sent (the
// card will not have it, or all the models' room on it is taken) is not tried again every picture: its
// cars keep the generic model. (It is tried again when the mods are read again: stock_swap.)
void send_model(ID3D11Device *dev, size_t m)
{
	if (m >= g.model_sent.size() || m >= g_vmodels.size() || g.model_sent[m] != 0)
		return;
	const n3d::VehicleModel &vm = (*g_vmodels[m]);
	size_t bytes = 0;
	for (int l = 0; l < vm.lod_count && l < 3; ++l)
		bytes += vm.lods[l].verts.size() * sizeof(n3d::ModelVertex) + vm.lods[l].idx.size() * sizeof(uint32_t) + vm.lods[l].tex.size() * sizeof(n3d::ModelTexVertex);
	if (g_model_sent_bytes > 0 && g_model_sent_bytes + bytes > kModelUploadBytes)
		return; // (in a picture after this one)
	g.model_sent[m] = 1;
	if (g.model_card_bytes + bytes > kModelCardBytes)
	{
		static int said_full = 0;
		if (said_full++ < 3)
			logf("vehicle models: %s/%s is not sent to the card: the models on it take %.0f MB, as much as they may", vm.mod.empty() ? "game" : vm.mod.c_str(), vm.unit.c_str(), double(g.model_card_bytes) / 1048576.0);
		health_gpu_issue(0, "gpu", "card_full", &vm, "not sent to the card: the models on it take as much as they may (" + std::to_string(kModelCardBytes >> 20) + " MB); its cars keep the generic model");
		return;
	}
	bool held = false;
	for (int l = 0; l < vm.lod_count && l < 3; ++l)
	{
		const n3d::ModelLod &lod = vm.lods[l];
		Gfx::ModelBuffers &mb = g.model_bufs[m * 3 + size_t(l)];
		D3D11_BUFFER_DESC vd = {}, id = {};
		vd.ByteWidth = UINT(lod.verts.size() * sizeof(n3d::ModelVertex)); vd.Usage = D3D11_USAGE_IMMUTABLE; vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		id.ByteWidth = UINT(lod.idx.size() * sizeof(uint32_t)); id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
		D3D11_SUBRESOURCE_DATA vi = { lod.verts.data(), 0, 0 }, ii = { lod.idx.data(), 0, 0 };
		if (lod.verts.empty() || lod.idx.empty())
			continue;
		if (FAILED(dev->CreateBuffer(&vd, &vi, &mb.vb)) || FAILED(dev->CreateBuffer(&id, &ii, &mb.ib)))
		{
			safe_release(mb.vb); safe_release(mb.ib);
			health_gpu_issue(1, "gpu", "upload_failed", &vm, "the card did not take a level of detail of it: its cars are drawn with the levels the card has, or keep the generic model");
			continue;
		}
		mb.opaque = lod.opaque;
		mb.count = uint32_t(lod.idx.size());
		mb.bytes = vd.ByteWidth + id.ByteWidth;
		// a level with textures: where each vertex is on its material's (without this buffer the level is
		// drawn in its plain colours, which the other two hold)
		if (!lod.tex.empty() && lod.tex.size() == lod.verts.size() && !lod.ranges.empty())
		{
			D3D11_BUFFER_DESC td = {};
			td.ByteWidth = UINT(lod.tex.size() * sizeof(n3d::ModelTexVertex)); td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA ti = { lod.tex.data(), 0, 0 };
			if (SUCCEEDED(dev->CreateBuffer(&td, &ti, &mb.tb)))
				mb.bytes += td.ByteWidth;
			else
			{
				mb.tb = nullptr;
				health_gpu_issue(5, "gpu", "texture_upload_failed", &vm, "the graphics card did not take where its textures lie on a level of detail; that level is drawn in its plain colours");
			}
		}
		g.model_card_bytes += mb.bytes;
		held = true;
	}
	g_model_sent_bytes += bytes;
	++g_model_sent_count;
	g.models_on_card += held ? 1 : 0;
}

struct DoorEvent { float x, y; }; // a car whose doors began to open, camera-relative Mercator metres
std::vector<DoorEvent> g_door_events;
struct SoundCarAt { float x, y, speed; uint8_t kind; uint32_t id; }; // a road vehicle this frame, camera-relative Mercator metres
std::vector<SoundCarAt> g_snd_cars;
std::vector<FollowedCar> g_followed;
int g_doors_open = 0;      // cars with their doors open, last frame
// The sides of the car (seen along its +a) that have a platform beside them.
void platform_beside(const n3d::Car &c, const n3d::Camera &cam, double lat_scale, bool &left, bool &right)
{
	left = right = false;
	const double la = std::sqrt(double(c.ax) * c.ax + double(c.ay) * c.ay);
	if (la < 1e-3 || g_track_mesh.platform_sides.empty())
		return;
	const int want = c.group == 2 ? 2 : (c.group == 1 ? 0 : -1);
	const n3d::TrackGraph::Spot sp = g_region.locate(cam.Xc + double(c.cx), cam.Yc + double(c.cy), 6.0 * lat_scale, want, c.ax, c.ay);
	if (!sp.found || sp.edge < 0)
		return;
	const n3d::TrackEdge &e = g_region.edges[size_t(sp.edge)];
	const uint32_t r = g_region.run[size_t(e.a)];
	const double ca = g_region.chain[size_t(e.a)], cb = g_region.chain[size_t(e.b)], ch = ca + (cb - ca) * double(sp.t);
	for (const n3d::TrackMesh::PlatformSide &ps : g_track_mesh.platform_sides)
	{
		if (ps.run != r || ch < ps.c0 - 3.0 || ch > ps.c1 + 3.0)
			continue;
		// the run's distance grows along the edge's own way, or against it
		const double way = ((cb >= ca) ? 1.0 : -1.0) * (double(sp.tx) * c.ax + double(sp.ty) * c.ay) / la;
		const bool chain_left = (ps.sides & 1) != 0, chain_right = (ps.sides & 2) != 0;
		left = way >= 0 ? chain_left : chain_right;
		right = way >= 0 ? chain_right : chain_left;
		return;
	}
}
// What a car is, from frame to frame (car_identity.h). Which car of the frame before each car is:
// match_cars, along its own line, facing as it did, in its livery, of its length, on its level and
// on its run of track, each car of the frame before taken once (a car of the GO train beside an LRC
// train, nearer than the LRC's own car of the frame before at a low frame rate, is not it). What it
// keeps of that: carry_units. A car bound to its train's record (counted from an end of the train in
// view: unit_from::record) stays bound while it is followed, its unit the one its record's car has
// now, unless something this frame says otherwise (its drawn train another record's, its record's
// car another car's, its hash revoked, a unit that does not fit it): then it is undone at once. A
// car its own picture tells keeps that. Any other car takes what it was in the frame before if
// nothing told it this frame (VIA's Budd cars all look alike; each frame told afresh by place alone,
// they were seen changing from one kind to another).
extern std::vector<n3d::MotionTrain> g_mtrains; // (the trains from the game's memory: below)
extern n3d::UnitBook g_units_book;
// The run of track under a car (its graph there), and whether it is near an end of the run.
void car_run(n3d::Car &c, const n3d::Camera &cam, double lat_scale)
{
	c.run = -1;
	c.run_end = false;
	const double la = std::sqrt(double(c.ax) * c.ax + double(c.ay) * c.ay);
	if (la < 0.5)
		return;
	const int want = c.group == 2 ? 2 : (c.group == 1 ? 0 : -1);
	const n3d::TrackGraph::Spot sp = g_region.locate(cam.Xc + double(c.cx), cam.Yc + double(c.cy), 4.0 * lat_scale, want, c.ax, c.ay);
	if (!sp.found || sp.edge < 0 || size_t(sp.edge) >= g_region.edges.size())
		return;
	const n3d::TrackEdge &e = g_region.edges[size_t(sp.edge)];
	if (size_t(e.a) >= g_region.run.size() || size_t(e.a) >= g_region.chain.size() || size_t(e.b) >= g_region.chain.size())
		return;
	const uint32_t r = g_region.run[size_t(e.a)];
	if (size_t(r) + 1 >= g_region.run_first.size() || g_region.run_first[r + 1] == 0 || size_t(g_region.run_first[r + 1] - 1) >= g_region.order.size())
		return;
	const double ch = g_region.chain[size_t(e.a)] + (g_region.chain[size_t(e.b)] - g_region.chain[size_t(e.a)]) * double(sp.t);
	const double c0 = g_region.chain[g_region.order[g_region.run_first[r]]], c1 = g_region.chain[g_region.order[g_region.run_first[r + 1] - 1]];
	c.run = int32_t(r);
	c.run_end = std::min(std::fabs(ch - c0), std::fabs(c1 - ch)) < 2.0 * la + 10.0 * lat_scale;
}
n3d::TrackedCar tracked_of(const n3d::Car &c, const n3d::Camera &cam, bool mixed)
{
	n3d::TrackedCar t;
	t.x = cam.Xc + double(c.cx);
	t.y = cam.Yc + double(c.cy);
	t.ax = c.ax;
	t.ay = c.ay;
	t.half_width = std::sqrt(c.bx * c.bx + c.by * c.by);
	t.front_at_a = c.front_at_a;
	t.drawn = c.train < kLaidTrain;
	t.group = c.group;
	t.mixed = mixed;
	t.c1 = c.c1;
	t.c2 = c.c2;
	t.span = c.span;
	t.run = c.run;
	t.run_end = c.run_end;
	return t;
}
// the drawn trains with cars on two levels (running onto a viaduct, into a tunnel)
std::unordered_set<uint16_t> trains_on_two_levels()
{
	std::unordered_map<uint16_t, uint8_t> levels;
	for (const n3d::Car &c : g_cars)
		levels[c.train] |= c.group < 3 ? uint8_t(1u << c.group) : uint8_t(0);
	std::unordered_set<uint16_t> out;
	for (const auto &kv : levels)
		if ((kv.second & (kv.second - 1)) != 0)
			out.insert(kv.first);
	return out;
}
void keep_units(const n3d::Camera &cam, double lat_scale)
{
	g_units_kept = 0;
	g_carry_stats = n3d::CarryStats();
	const std::unordered_set<uint16_t> two = trains_on_two_levels();
	std::vector<n3d::TrackedCar> now(g_cars.size());
	size_t located = 0;
	for (size_t i = 0; i < g_cars.size(); ++i)
	{
		n3d::Car &c = g_cars[i];
		c.run = -1;
		c.run_end = false;
		if (g_region_ok && c.train < kLaidTrain && located < 800)
		{
			car_run(c, cam, lat_scale);
			++located;
		}
		now[i] = tracked_of(c, cam, two.count(c.train) > 0);
	}
	std::vector<n3d::TrackedCar> before(g_followed.size());
	std::vector<n3d::CarMemory> was(g_followed.size());
	for (size_t j = 0; j < g_followed.size(); ++j)
	{
		const FollowedCar &f = g_followed[j];
		before[j] = f.t;
		if (g_followed_region != g_region_gen)
			before[j].run = -1;
		was[j].unit = f.unit;
		was[j].src = f.unit_src;
		was[j].bind_train = f.bind_train;
		was[j].bind_index = f.bind_index;
	}
	const std::vector<int32_t> prev = n3d::match_cars(before, now, lat_scale, &g_match_stats);
	for (size_t i = 0; i < g_cars.size(); ++i)
		g_cars[i].prev = prev[i];
	if (g_followed.empty())
		return;
	// this frame's records by their trains' indices, and the mods each drawn train is sure of
	std::unordered_map<uint32_t, const n3d::MotionTrain *> records;
	for (const n3d::MotionTrain &m : g_mtrains)
		records.emplace(n3d::motion::index_of(m.id), &m);
	std::unordered_map<uint16_t, std::vector<uint16_t>> spans;
	for (const n3d::Car &c : g_cars)
		if (c.span != 0 && c.train < kLaidTrain)
			spans[c.train].push_back(c.span);
	std::unordered_map<uint16_t, std::vector<std::string>> mods;
	for (const auto &kv : spans)
		mods[kv.first] = n3d::sure_mods(g_stock, kv.second);
	const auto record_unit = [&](uint32_t t, uint16_t k, int32_t &u, bool &verified) {
		const auto it = records.find(t);
		if (it == records.end())
			return false;
		const uint64_t h = k < it->second->cars.size() ? it->second->cars[k].unit_hash : 0;
		u = h != 0 ? g_units_book.unit(h, n3d::kHashSession) : -1;
		verified = h != 0 && g_units_book.sure(h) >= n3d::kHashVerified;
		return true;
	};
	const auto record_cars = [&](uint32_t t) {
		const auto it = records.find(t);
		return it == records.end() ? 0 : int(it->second->cars.size());
	};
	const auto fits = [&](const n3d::Car &c, int32_t u, bool verified) {
		if (!n3d::unit_ok(g_stock, u))
			return false;
		if (c.span != 0 && std::abs(int(g_stock.units[size_t(u)].span()) - int(c.span)) > 3)
			return false;
		if (verified)
			return true; // (as may_apply: not undone by what the train's lengths suggest)
		const auto m = mods.find(c.train);
		return m == mods.end() || !n3d::other_mod(g_stock, u, c.span, m->second);
	};
	g_carry_stats = n3d::carry_units(g_cars, was, record_unit, record_cars, fits);
	g_units_kept = g_carry_stats.kept + g_carry_stats.kept_bound;
	g_carry_undone[0] += g_carry_stats.other_record;
	g_carry_undone[1] += g_carry_stats.claimed;
	g_carry_undone[2] += g_carry_stats.undone;
	g_carry_undone[3] += g_carry_stats.misfit;
}

// ---- the player's figure, frame by frame
TrackScale g_ts_last; // (the railway's scale the frame before: what the figure stands on is known before this frame's)
extern n3d::AvatarModel g_avatar; // (read with the graphics, make_avatar)
extern bool g_avatar_ready;
// Where it stands: where the first person's eye stands (the middle of the game's view, the glide, and
// an offset of its own once it has ridden somewhere); which way it faces (the way it walks; the view's
// in the first person); how fast it walks; what it stands on (the land, a platform, a car's floor).
struct AvatarState
{
	bool valid = false;
	double x = 0, y = 0;          // Web-Mercator metres
	double off_x = 0, off_y = 0;  // from the middle of the game's view (and the glide), Mercator metres
	double heading = 0;           // radians, 0 north, clockwise
	double stride = 0, pace = 0;  // the walk's phase; 0 standing .. 1 walking .. 2 running
	double stand = 0;             // above the land, scene units (a platform, a car's floor)
	double air = 0, rise = 0;     // in the air (a jump, a step off an edge): how high over what it stands on (scene units), how fast it rises (m/s)
	// riding
	bool riding = false;
	uint32_t ride_id = 0;         // the car (FollowedCar::id)
	double ride_along = 0;        // where along it, -1..1 of its half length
	int ride_dir = 1;             // facing its +a (1) or its -a (-1)
	double ride_lost = 0;         // seconds the car has not been seen
	double car_x = 0, car_y = 0, car_vx = 0, car_vy = 0, car_ax = 1, car_ay = 0, car_bx = 0, car_by = 1, car_la = 10, car_lb = 1.5, car_lift = 0;
	bool car_seen = false;
	int ride_index = -1;          // this frame's car (index in g_cars), once the cars are known
	double since = 0;             // seconds since it got on or off
} g_av;
bool g_av_ride_wanted = false;    // R pressed: get on, or off
std::vector<float> g_av_rows;     // the pose's joints, this frame
int g_av_rides = 0;
double g_av_stand_m = 0; // (for the log: what it stands on, real metres above the land)
std::string g_av_last;            // what it last did, for the log

// ---- what can be stood on (WalkIndex, made with the railway's model on its builder thread)
WalkIndex g_walk;
void clear_walk_index() { g_walk = WalkIndex(); }
// The heights of what can be stood on at (x, y) (Web-Mercator), above the land, scene units: the highest
// no more than `reach` above `now` (a step up onto a platform; not up onto a deck far overhead)
bool walk_support(double x, double y, double now, double reach, const TrackScale &ts, double lat_scale, double &out)
{
	if (g_walk.tris.empty() || ts.unit <= 0)
		return false; // (no model this frame: nothing of it to stand on)
	const double lx = x - g_walk.ox, ly = y - g_walk.oy;
	const int64_t cx = int64_t(std::floor(lx / g_walk.cell)), cy = int64_t(std::floor(ly / g_walk.cell));
	const auto it = g_walk.cells.find((cx << 32) ^ (cy & 0xffffffff));
	if (it == g_walk.cells.end())
		return false;
	bool found = false;
	for (const uint32_t ti : it->second)
	{
		const WalkTri &w = g_walk.tris[ti];
		double px[3], py[3], h[3];
		for (int c = 0; c < 3; ++c)
		{
			px[c] = w.px[c] + w.qx[c] * ts.unit;
			py[c] = w.py[c] + w.qy[c] * ts.unit;
			h[c] = double(w.off[c]) * lat_scale + double(w.vert[c]) * ts.vunit * lat_scale;
		}
		const double area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
		if (std::fabs(area) < 1e-12)
			continue;
		const double b0 = ((px[1] - lx) * (py[2] - ly) - (px[2] - lx) * (py[1] - ly)) / area;
		const double b1 = ((px[2] - lx) * (py[0] - ly) - (px[0] - lx) * (py[2] - ly)) / area;
		const double b2 = 1.0 - b0 - b1;
		if (b0 < -1e-6 || b1 < -1e-6 || b2 < -1e-6)
			continue;
		const double z = b0 * h[0] + b1 * h[1] + b2 * h[2];
		if (z > now + reach || (found && z <= out))
			continue;
		out = z;
		found = true;
	}
	return found;
}
// Before the view is set up: where the figure stands this frame (riding: where its car is about to
// be), and the offset the eye takes from the middle of the game's view.
void avatar_before_view(const n3d::Camera &cam, double lat_scale, double glide_x, double glide_y, const TrackScale &ts)
{
	if (!first_person() || !cam.locked)
	{
		if (g_av.valid || g_av.riding)
			g_av = AvatarState();
		return;
	}
	const double dt = std::max(g_dt, 1e-4);
	const double was_x = g_av.x, was_y = g_av.y;
	if (!g_av.valid)
		g_av.heading = g_yaw * 3.14159265358979 / 180.0; // (first seen: facing the way the view looks)
	if (g_av.riding)
	{
		// where the car will be: where it was, moved on as it moved
		g_av.car_x += g_av.car_vx * dt;
		g_av.car_y += g_av.car_vy * dt;
		g_av.x = g_av.car_x + g_av.car_ax * g_av.car_la * g_av.ride_along;
		g_av.y = g_av.car_y + g_av.car_ay * g_av.car_la * g_av.ride_along;
		g_av.off_x = g_av.x - (cam.Xc + glide_x);
		g_av.off_y = g_av.y - (cam.Yc + glide_y);
	}
	else
	{
		// walking: the pan keys (taken from the game) move it, forward, back and to the sides as the view
		// faces, at a walking pace, running with Shift
		const int held = g_keys_taken.load() & g_keys_real.load();
		if (g_fp_keys.load() && held != 0)
		{
			const double fw = ((held & 1) ? 1.0 : 0.0) - ((held & 2) ? 1.0 : 0.0), rt = ((held & 8) ? 1.0 : 0.0) - ((held & 4) ? 1.0 : 0.0);
			const double yaw = g_yaw * 3.14159265358979 / 180.0;
			double dx = std::sin(yaw) * fw + std::cos(yaw) * rt, dy = std::cos(yaw) * fw - std::sin(yaw) * rt;
			const double l = std::hypot(dx, dy);
			if (l > 1e-6)
			{
				const double speed = (key_down(VK_SHIFT) ? g_run_speed : g_walk_speed) * lat_scale;
				g_av.off_x += dx / l * speed * dt;
				g_av.off_y += dy / l * speed * dt;
			}
		}
		g_av.x = cam.Xc + glide_x + g_av.off_x;
		g_av.y = cam.Yc + glide_y + g_av.off_y;
	}
	g_av.since += dt;
	// how fast it goes, which way it faces, the walk's phase
	const double moved = g_av.valid ? std::hypot(g_av.x - was_x, g_av.y - was_y) / lat_scale : 0.0; // real metres
	const double speed = g_av.riding ? 0.0 : moved / dt;
	const double want = speed < 0.25 ? 0.0 : (speed < 2.2 ? std::min(1.0, speed / 1.4) : std::min(2.0, 1.0 + (speed - 2.2) / 2.5));
	g_av.pace += (std::min(want, 2.0) - g_av.pace) * std::min(1.0, dt / 0.25);
	if (g_test_av_pace >= 0)
	{
		g_av.pace = g_test_av_pace;
		g_av.stride = std::fmod(g_time * (g_av.pace > 1.0 ? 9.0 : 5.5), 6.283185307 * 64.0);
	}
	const double step = g_av.pace > 1.0 ? 2.6 : 1.4; // metres of a stride (two steps)
	// (no faster than a sprinter's legs go, however fast the view is panned: past that it glides)
	g_av.stride = std::fmod(g_av.stride + std::min(moved / step * 6.283185307, dt * 11.0), 6.283185307 * 64.0);
	if (g_av.riding)
		g_av.heading = std::atan2(g_av.car_ax * g_av.ride_dir, g_av.car_ay * g_av.ride_dir);
	else if (!third_person())
		g_av.heading = g_yaw * 3.14159265358979 / 180.0;
	else if (g_test_av_turn != 0)
		g_av.heading = (g_yaw + g_test_av_turn) * 3.14159265358979 / 180.0;
	else if (moved > 0.02 && moved < 50.0)
	{
		const double h = std::atan2(g_av.x - was_x, g_av.y - was_y);
		double d = std::remainder(h - g_av.heading, 6.283185307);
		g_av.heading += d * std::min(1.0, dt / 0.12);
	}
	// what it stands on: a car's floor riding, else a platform's top or the like, else the land (what is
	// in reach of its feet, in the air too: it can jump up onto a platform)
	const double feet = g_av.valid ? g_av.stand + g_av.air : 0.0;
	if (g_av.riding)
		g_av.stand = g_av.car_lift + 1.15 * lat_scale;
	else
	{
		double z = 0;
		g_av.stand = walk_support(g_av.x, g_av.y, feet, 1.4 * lat_scale, ts, lat_scale, z) ? std::max(0.0, z) : 0.0;
		// stepped off an edge: it falls from where its feet were
		g_av.air = std::max(0.0, feet - g_av.stand);
		if (g_av.air < 0.05 * lat_scale && g_av.rise <= 0.0)
			g_av.air = 0.0;
	}
	// a jump (Space): up at 4.2 m/s, about 0.9 m, and down again as anything thrown does
	if (g_test_av_jump > 0 && int(g_frame) == g_test_av_jump)
		g_jump_wanted = true;
	if (g_jump_wanted.exchange(false) && g_av.valid && g_av.air <= 0.0)
	{
		g_av.rise = 4.2;
		g_av_last = "jumped";
	}
	if (g_av.air > 0.0 || g_av.rise > 0.0)
	{
		g_av.air += g_av.rise * dt * lat_scale;
		g_av.rise -= 9.81 * dt;
		if (g_av.air <= 0.0)
			g_av.air = g_av.rise = 0.0;
	}
	g_av.valid = true;
	g_av_stand_m = g_av.stand / lat_scale;
}
// Once the cars of the frame are known (follow_cars): the ridden car found again (its id), getting on
// and off. `place_of`: where a car stands (its middle moved onto its track, and its height above the land).
template <class Place> void avatar_after_cars(const n3d::Camera &cam, double lat_scale, double glide_x, double glide_y, const TrackScale &ts, Place place_of)
{
	g_av.ride_index = -1;
	if (g_test_av_ride > 0 && int(g_frame) == g_test_av_ride && !g_av.riding)
		g_av_ride_wanted = true;
	if (g_test_av_off > 0 && int(g_frame) == g_test_av_off && g_av.riding)
		g_av_ride_wanted = true;
	if (!g_av.valid)
	{
		g_av_ride_wanted = false;
		return;
	}
	const auto car_frame = [&](size_t i, double &cx, double &cy, double &ax, double &ay, double &la, double &bx, double &by, double &lb, double &lift) {
		const n3d::Car &c = g_cars[i];
		float lf = 0, sl = 0, sx = 0, sy = 0;
		place_of(c, lf, sl, sx, sy);
		cx = cam.Xc + double(c.cx) + double(sx);
		cy = cam.Yc + double(c.cy) + double(sy);
		la = std::max(1e-6, std::hypot(double(c.ax), double(c.ay)));
		ax = c.ax / la; ay = c.ay / la;
		lb = std::max(1e-6, std::hypot(double(c.bx), double(c.by)));
		bx = -ay; by = ax;
		lift = double(lf) * lat_scale; // (place gives metres stretched like the terrain: scene units as stand is, as vs_car makes them)
	};
	if (g_av.riding)
	{
		int found = -1;
		for (size_t i = 0; i < g_followed.size() && i < g_cars.size(); ++i)
			if (g_followed[i].id == g_av.ride_id)
				found = int(i);
		if (found < 0)
		{
			// lost (it left the game's picture, or was laid from its record): the nearest car where it should be
			double best = 15.0 * lat_scale;
			for (size_t i = 0; i < g_cars.size() && i < g_followed.size(); ++i)
			{
				double cx, cy, ax, ay, la, bx, by, lb, lift;
				car_frame(i, cx, cy, ax, ay, la, bx, by, lb, lift);
				const double d = std::hypot(cx - g_av.car_x, cy - g_av.car_y);
				if (d < best && std::fabs(ax * g_av.car_ax + ay * g_av.car_ay) > 0.9)
				{
					best = d;
					found = int(i);
				}
			}
			if (found >= 0)
				g_av.ride_id = g_followed[size_t(found)].id;
		}
		if (found >= 0)
		{
			double cx, cy, ax, ay, la, bx, by, lb, lift;
			car_frame(size_t(found), cx, cy, ax, ay, la, bx, by, lb, lift);
			// (its axis kept pointing the same way as before)
			if (ax * g_av.car_ax + ay * g_av.car_ay < 0)
			{
				ax = -ax; ay = -ay; bx = -bx; by = -by;
			}
			const double dt = std::max(g_dt, 1e-4);
			if (g_av.car_seen)
			{
				const double vx = (cx - (g_av.car_x - g_av.car_vx * dt)) / dt, vy = (cy - (g_av.car_y - g_av.car_vy * dt)) / dt;
				const double k = std::min(1.0, dt / 0.3);
				g_av.car_vx += (vx - g_av.car_vx) * k;
				g_av.car_vy += (vy - g_av.car_vy) * k;
			}
			g_av.car_x = cx; g_av.car_y = cy; g_av.car_ax = ax; g_av.car_ay = ay; g_av.car_bx = bx; g_av.car_by = by;
			g_av.car_la = la; g_av.car_lb = lb; g_av.car_lift = lift;
			g_av.car_seen = true;
			g_av.ride_lost = 0;
			g_av.ride_index = found;
			g_av.x = cx + ax * la * g_av.ride_along;
			g_av.y = cy + ay * la * g_av.ride_along;
			g_av.stand = lift + 1.15 * lat_scale;
		}
		else
		{
			g_av.ride_lost += g_dt;
			if (g_av.ride_lost > 1.5)
			{
				g_av.riding = false;
				g_av.car_vx = g_av.car_vy = 0;
				g_av_last = "got off where its car was lost";
				g_av.since = 0;
			}
		}
	}
	if (g_av_ride_wanted)
	{
		g_av_ride_wanted = false;
		if (!g_av.riding)
		{
			// on: the car nearest it, within 6 m of its side or end
			double best = 6.0 * lat_scale, nearest = 1e30, nearest_x = 0, nearest_y = 0;
			int pick = -1;
			double along = 0;
			for (size_t i = 0; i < g_cars.size() && i < g_followed.size(); ++i)
			{
				double cx, cy, ax, ay, la, bx, by, lb, lift;
				car_frame(i, cx, cy, ax, ay, la, bx, by, lb, lift);
				const double dx = g_av.x - cx, dy = g_av.y - cy;
				const double a = dx * ax + dy * ay, b = dx * bx + dy * by;
				const double oa = std::max(0.0, std::fabs(a) - la), ob = std::max(0.0, std::fabs(b) - lb);
				const double d = std::hypot(oa, ob);
				if (d < nearest)
				{
					nearest = d;
					nearest_x = cx - g_av.x;
					nearest_y = cy - g_av.y;
				}
				if (d < best)
				{
					best = d;
					pick = int(i);
					along = std::clamp(a / la, -0.8, 0.8);
				}
			}
			if (pick >= 0)
			{
				double cx, cy, ax, ay, la, bx, by, lb, lift;
				car_frame(size_t(pick), cx, cy, ax, ay, la, bx, by, lb, lift);
				g_av.riding = true;
				g_av.ride_id = g_followed[size_t(pick)].id;
				g_av.ride_along = along;
				g_av.ride_dir = std::sin(g_av.heading) * ax + std::cos(g_av.heading) * ay >= 0 ? 1 : -1;
				g_av.car_x = cx; g_av.car_y = cy; g_av.car_ax = ax; g_av.car_ay = ay; g_av.car_bx = bx; g_av.car_by = by;
				g_av.car_la = la; g_av.car_lb = lb; g_av.car_lift = lift;
				g_av.car_vx = g_av.car_vy = 0;
				g_av.car_seen = true;
				g_av.ride_lost = 0;
				g_av.ride_index = pick;
				g_av.since = 0;
				++g_av_rides;
				char said[80];
				snprintf(said, sizeof said, "got on a car %.1f m away", best / lat_scale);
				g_av_last = said;
			}
			else
			{
				char said[160];
				if (nearest < 1e29)
					snprintf(said, sizeof said, "no car within 6 m to get on (the nearest %.1f m off, its middle %.0f m east, %.0f m north)", nearest / lat_scale, nearest_x / lat_scale, nearest_y / lat_scale);
				else
					snprintf(said, sizeof said, "no car to get on (none drawn)");
				g_av_last = said;
			}
		}
		else
		{
			// off: beside the car, on the side a platform is (else the side it faced from), a metre out
			double best_side = 1.0, z = 0, platform = -1;
			for (double side : { 1.0, -1.0 })
			{
				// (beside where the figure is along its car, where it will be put: a car's middle may be beside a
				// platform its end is past)
				const double x = g_av.x + g_av.car_bx * side * (g_av.car_lb + 1.0 * lat_scale), y = g_av.y + g_av.car_by * side * (g_av.car_lb + 1.0 * lat_scale);
				if (walk_support(x, y, g_av.car_lift + 0.5 * lat_scale, 1.4 * lat_scale, ts, lat_scale, z) && z > 0.3 * lat_scale)
				{
					best_side = side;
					platform = z / lat_scale;
					break;
				}
			}
			g_av.x = g_av.x + g_av.car_bx * best_side * (g_av.car_lb + 1.0 * lat_scale);
			g_av.y = g_av.y + g_av.car_by * best_side * (g_av.car_lb + 1.0 * lat_scale);
			g_av.riding = false;
			g_av.car_vx = g_av.car_vy = 0;
			g_av.since = 0;
			char said[120];
			if (platform >= 0)
				snprintf(said, sizeof said, "got off onto a platform %.2f m above the land", platform);
			else
				snprintf(said, sizeof said, "got off (no platform beside the car: onto the ground)");
			g_av_last = said;
		}
		logf("avatar: %s", g_av_last.c_str());
	}
	if (g_av.riding || g_av_last.rfind("got off", 0) == 0)
	{
		g_av.off_x = g_av.x - (cam.Xc + glide_x);
		g_av.off_y = g_av.y - (cam.Yc + glide_y);
	}
	// the pose, and the constants the shaders place it with
	n3d::AvatarPose pose;
	pose.time = float(g_time);
	pose.stride = float(g_av.stride);
	pose.pace = float(g_av.pace);
	pose.look = float(g_look * 3.14159265358979 / 180.0);
	pose.air = float(std::clamp(g_av.air / (0.25 * lat_scale), 0.0, 1.0));
	if (g_avatar_ready)
		n3d::avatar_pose(g_avatar, pose, g_av_rows);
}

// Each car as it is followed (its doors, speed, pantograph, the id the sounds know it by): from the
// car of the frame before it is (keep_units, match_cars).
void follow_cars(const n3d::Camera &cam, double lat_scale, bool on_model)
{
	const std::unordered_set<uint16_t> two = trains_on_two_levels();
	std::vector<FollowedCar> now(g_cars.size());
	const double dt = std::max(g_dt, 1e-3);
	const float open_rate = float(g_dt / 1.6), close_rate = float(g_dt / 0.7);
	g_doors_open = 0;
	for (size_t i = 0; i < g_cars.size(); ++i)
	{
		n3d::Car &c = g_cars[i];
		FollowedCar &f = now[i];
		f.x = cam.Xc + double(c.cx); f.y = cam.Yc + double(c.cy);
		f.unit = c.unit;
		f.span = c.span;
		f.unit_src = c.unit_src;
		f.bind_train = c.bind_train;
		f.bind_index = c.bind_index;
		f.t = tracked_of(c, cam, two.count(c.train) > 0);
		const int32_t was = c.prev >= 0 && size_t(c.prev) < g_followed.size() ? c.prev : -1;
		if (was >= 0)
		{
			const FollowedCar &p = g_followed[size_t(was)];
			const double speed = std::hypot(p.x - f.x, p.y - f.y) / lat_scale / dt; // real metres a second
			f.still = speed < 0.3 ? p.still + float(g_dt) : 0.f;
			f.door_l = p.door_l; f.door_r = p.door_r;
			f.lot = p.lot;
			f.speed = p.speed + (float(std::min(speed, 120.0)) - p.speed) * float(std::min(1.0, g_dt / 0.35));
			f.id = p.id;
		}
		else
		{
			// a car first seen: its lot (for its pantograph), from where it is
			const uint64_t h = (uint64_t(int64_t(std::floor(f.x))) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(int64_t(std::floor(f.y))) * 0xC2B2AE3D27D4EB4Full);
			f.lot = uint32_t(h >> 29);
			f.id = g_next_car_id++;
		}
		const bool was_open = f.door_l > 0.f || f.door_r > 0.f;
		bool want_l = false, want_r = false;
		if (f.still > 1.0f && on_model && !(c.head && c.tail))
			platform_beside(c, cam, lat_scale, want_l, want_r);
		f.door_l = want_l ? std::min(1.f, f.door_l + open_rate) : std::max(0.f, f.door_l - close_rate);
		f.door_r = want_r ? std::min(1.f, f.door_r + open_rate) : std::max(0.f, f.door_r - close_rate);
		c.door_l = uint8_t(std::lround(f.door_l * 255.f));
		c.door_r = uint8_t(std::lround(f.door_r * 255.f));
		c.pantograph = f.lot % 3u == 0u && !c.head && !c.tail;
		g_doors_open += (c.door_l | c.door_r) != 0 ? 1 : 0;
		if (!was_open && (f.door_l > 0.f || f.door_r > 0.f) && g_door_events.size() < 64)
			g_door_events.push_back({ c.cx, c.cy });
	}
	g_followed.swap(now);
	g_followed_region = g_region_gen;
}

// ---------------------------------------------------------------- sounds
// sound.h makes them; a thread of its own plays them through the system's wave output (four
// buffers of 1024 frames: about 90 ms ahead). Only in the game itself (not in the replay host).
struct SoundOut
{
	HANDLE thread = nullptr, event = nullptr;
	std::atomic<bool> quit{ false };
	SRWLOCK lock = SRWLOCK_INIT;
	n3d::SoundScene scene;
	std::atomic<int> voices{ 0 }, clicks{ 0 };
	std::atomic<bool> failed{ false }, playing{ false };
	uint32_t serial = 0;
};
SoundOut g_snd;
double g_snd_last_chime = -10;

DWORD WINAPI sound_thread(void *)
{
	WAVEFORMATEX wf = {};
	wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = n3d::kSoundRate; wf.wBitsPerSample = 16;
	wf.nBlockAlign = 4; wf.nAvgBytesPerSec = n3d::kSoundRate * 4;
	HWAVEOUT h = nullptr;
	if (waveOutOpen(&h, WAVE_MAPPER, &wf, reinterpret_cast<DWORD_PTR>(g_snd.event), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
	{
		g_snd.failed = true;
		return 0;
	}
	constexpr int kFrames = 1024, kBufs = 4;
	std::vector<int16_t> mem(size_t(kFrames) * 2 * kBufs);
	std::vector<float> f(size_t(kFrames) * 2);
	WAVEHDR hdr[kBufs] = {};
	for (int i = 0; i < kBufs; ++i)
	{
		hdr[i].lpData = reinterpret_cast<LPSTR>(mem.data() + size_t(i) * kFrames * 2);
		hdr[i].dwBufferLength = kFrames * 4;
		waveOutPrepareHeader(h, &hdr[i], sizeof(WAVEHDR));
		hdr[i].dwFlags |= WHDR_DONE;
	}
	auto mixer = std::make_unique<n3d::SoundMixer>();
	g_snd.playing = true;
	while (!g_snd.quit.load())
	{
		for (int i = 0; i < kBufs; ++i)
		{
			if (!(hdr[i].dwFlags & WHDR_DONE))
				continue;
			n3d::SoundScene sc;
			AcquireSRWLockExclusive(&g_snd.lock);
			sc = g_snd.scene;
			g_snd.scene.n_events = 0; // taken
			ReleaseSRWLockExclusive(&g_snd.lock);
			try
			{
				mixer->take(sc);
				mixer->render(f.data(), kFrames);
			}
			catch (...)
			{
				std::fill(f.begin(), f.end(), 0.f); // (silence for this buffer rather than the game ended)
			}
			int16_t *o = mem.data() + size_t(i) * kFrames * 2;
			for (int k = 0; k < kFrames * 2; ++k)
				o[k] = int16_t(std::lround(std::clamp(f[size_t(k)], -1.f, 1.f) * 32000.f));
			hdr[i].dwFlags &= ~DWORD(WHDR_DONE);
			waveOutWrite(h, &hdr[i], sizeof(WAVEHDR));
		}
		g_snd.voices = mixer->voices();
		g_snd.clicks = mixer->clicks;
		WaitForSingleObject(g_snd.event, 50);
	}
	waveOutReset(h);
	for (int i = 0; i < kBufs; ++i)
		waveOutUnprepareHeader(h, &hdr[i], sizeof(WAVEHDR));
	waveOutClose(h);
	g_snd.playing = false;
	return 0;
}

bool in_the_game()
{
	static int known = -1;
	if (known < 0)
	{
		wchar_t exe[MAX_PATH];
		GetModuleFileNameW(nullptr, exe, MAX_PATH);
		const wchar_t *name = wcsrchr(exe, L'\\');
		known = _wcsicmp(name ? name + 1 : exe, L"NimbyRails.exe") == 0 ? 1 : 0;
	}
	return known == 1;
}

// The scene of this frame for the sounds: the listener a little above the point looked at (higher
// the further out the view is: zoomed out, the trains and streets fade and the wind is heard).
float g_snd_height = 0;
void update_sound(const n3d::View3D &view, double lat_scale, double daylight, double overcast, double rain, bool focused)
{
	if (!g_sound_on || !in_the_game() || g_snd.failed)
	{
		if (g_snd.thread)
		{
			AcquireSRWLockExclusive(&g_snd.lock);
			g_snd.scene.master = 0;
			ReleaseSRWLockExclusive(&g_snd.lock);
		}
		g_door_events.clear();
		return;
	}
	if (g_snd.thread == nullptr)
	{
		g_snd.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		g_snd.thread = CreateThread(nullptr, 0, sound_thread, nullptr, 0, nullptr);
		logf("sound: started (Ctrl+Shift+F9 turns it off)");
	}
	n3d::SoundScene s;
	const double ls = std::max(lat_scale, 1e-6);
	const double px = view.shift_x, py = view.shift_y;
	const double eye_d = view.dist / ls; // real metres from the eye to the point looked at
	const float h = float(std::max(12.0, 0.25 * eye_d));
	g_snd_height = h;
	double rx = view.right.x, ry = view.right.y;
	const double rl = std::hypot(rx, ry);
	if (rl > 1e-9) { rx /= rl; ry /= rl; } else { rx = 1; ry = 0; }
	const auto place = [&](double x, double y, float &dist, float &pan) {
		const double dx = (x - px) / ls, dy = (y - py) / ls, dh = std::hypot(dx, dy);
		dist = float(std::sqrt(dh * dh + double(h) * h));
		pan = dh > 1e-3 ? float(std::clamp((dx * rx + dy * ry) / dh * (dh / double(dist)), -1.0, 1.0)) : 0.f;
	};
	// the trains on the screen: their nearest cars
	{
		struct C { float d, pan; size_t i; };
		static std::vector<C> close_by;
		close_by.clear();
		for (size_t i = 0; i < g_cars.size() && i < g_followed.size(); ++i)
		{
			C c{ 0, 0, i };
			place(g_cars[i].cx, g_cars[i].cy, c.d, c.pan);
			if (c.d < 1500.f)
				close_by.push_back(c);
		}
		const size_t n = std::min<size_t>(close_by.size(), 16);
		std::partial_sort(close_by.begin(), close_by.begin() + std::ptrdiff_t(n), close_by.end(), [](const C &a, const C &b) { return a.d < b.d; });
		for (size_t k = 0; k < n; ++k)
		{
			const n3d::Car &car = g_cars[close_by[k].i];
			const FollowedCar &f = g_followed[close_by[k].i];
			n3d::SoundRail &r = s.rail[s.n_rail++];
			r.id = f.id; r.dist = close_by[k].d; r.pan = close_by[k].pan; r.speed = f.speed;
			if (car.group == 0) // in a tunnel: heard through the ground, quieter and duller (as if further off)
				r.dist = r.dist * 2.5f + 80.f;
			r.length = float(2.0 * std::hypot(car.ax, car.ay) / ls);
			r.motor = car.pantograph || car.head || car.tail;
		}
	}
	// the streets: the nearest vehicles each, and all of them as the roar of the traffic
	{
		struct C { float d, pan; size_t i; };
		static std::vector<C> close_by;
		close_by.clear();
		double sum = 0, pan_sum = 0;
		for (size_t i = 0; i < g_snd_cars.size(); ++i)
		{
			C c{ 0, 0, i };
			place(g_snd_cars[i].x, g_snd_cars[i].y, c.d, c.pan);
			const double w = 1.0 / (1.0 + (c.d / 45.0) * (c.d / 45.0));
			sum += w; pan_sum += w * c.pan;
			if (c.d < 400.f)
				close_by.push_back(c);
		}
		s.traffic = float(1.0 - std::exp(-sum / 5.0));
		s.traffic_pan = sum > 1e-6 ? float(pan_sum / sum) : 0.f;
		const size_t n = std::min<size_t>(close_by.size(), 6);
		std::partial_sort(close_by.begin(), close_by.begin() + std::ptrdiff_t(n), close_by.end(), [](const C &a, const C &b) { return a.d < b.d; });
		for (size_t k = 0; k < n; ++k)
		{
			const SoundCarAt &c = g_snd_cars[close_by[k].i];
			s.cars[s.n_cars++] = { c.id, close_by[k].d, close_by[k].pan, c.speed, c.kind };
		}
	}
	// the place: high up, its own sounds fade and the wind rises
	const float local = float(1.0 - std::clamp((h - 150.0) / 1200.0, 0.0, 1.0));
	s.city = g_env[2] * local;
	s.veg = g_env[0] * local;
	s.water = g_env[1] * local;
	s.wind = float(std::clamp(0.10 + 0.45 * g_env[3] + 0.55 * overcast + 0.45 * (1.0 - local), 0.0, 1.0));
	s.rain = float(rain) * (0.4f + 0.6f * local);
	s.day = float(daylight);
	s.warm = float(1.0 - g_snow_winter);
	// doors: the nearest that began to open, once in two seconds at most
	if (!g_door_events.empty() && g_time - g_snd_last_chime > 2.0)
	{
		float best = 1e9f, bp = 0;
		for (const DoorEvent &e : g_door_events)
		{
			float d, pan;
			place(e.x, e.y, d, pan);
			if (d < best) { best = d; bp = pan; }
		}
		if (best < 400.f)
		{
			s.events[s.n_events++] = { 0, best, bp };
			g_snd_last_chime = g_time;
		}
	}
	g_door_events.clear();
	s.master = (g_mode3d && focused) ? float(g_sound_volume) : 0.f;
	AcquireSRWLockExclusive(&g_snd.lock);
	const int pending = g_snd.scene.n_events;
	n3d::SoundEvent keep[4];
	for (int i = 0; i < pending && i < 4; ++i)
		keep[i] = g_snd.scene.events[i];
	s.serial = ++g_snd.serial;
	// events not yet taken by the sound thread stay
	for (int i = 0; i < pending && s.n_events < 4; ++i)
		s.events[s.n_events++] = keep[i];
	g_snd.scene = s;
	ReleaseSRWLockExclusive(&g_snd.lock);
}

// ---- what the signals show
// The game's icon says what kind of signal it is, not whether the line beyond it is clear.
// That is worked out from the trains the game is drawing (TrackGraph::signals_clear): where
// they are on the track is looked up every few frames, the signals' aspects every frame.
n3d::TrackGraph::BlockMarks g_block_marks;
uint64_t g_block_frame = 0, g_block_gen = ~uint64_t(0);
int g_signal_states[3] = {}; // last frame: signals at danger, at caution, clear
int g_signal_logged = 0;
std::unordered_map<uint64_t, uint8_t> g_aspects; // what each signal showed when that was last worked out, by where it stands
size_t g_block_trains = 0;   // edges of track with a train on them
void signal_aspects(const n3d::Camera &cam, double lat_scale, bool on_model, bool cars_known)
{
	g_signal_states[0] = g_signal_states[1] = g_signal_states[2] = 0;
	if (!g_signal_blocks || !on_model || g_region.incident.size() != g_region.nodes.size() * 2)
	{
		for (n3d::Prop &pr : g_props)
			pr.aspect = n3d::prop_aspect::by_kind;
		return;
	}
	// where the trains are, and with that what every signal shows: worked out afresh every few
	// frames and whenever the track's model is replaced; in between a signal shows what it
	// showed (it is known by where it stands), and one not seen before is worked out on its own
	const bool afresh = g_block_gen != g_region_gen || g_frame >= g_block_frame + 6 || g_test_wait;
	if (afresh)
	{
		g_block_marks.clear();
		g_aspects.clear();
		const double reach = 9.0 * lat_scale;
		size_t n = 0;
		if (cars_known)
			for (const n3d::Car &c : g_cars)
			{
				if (++n > 1500)
					break;
				const int want = c.group == 2 ? 2 : (c.group == 1 ? 0 : (c.group == 0 ? 1 : -1));
				const double X = cam.Xc + double(c.cx), Y = cam.Yc + double(c.cy);
				for (double k : { -0.8, 0.0, 0.8 })
					g_region.mark_train(g_block_marks, X + double(c.ax) * k, Y + double(c.ay) * k, reach, want, double(c.ax), double(c.ay));
			}
		g_block_gen = g_region_gen;
		g_block_frame = g_frame;
		g_block_trains = g_block_marks.busy.size();
	}
	struct Post { uint32_t edge; float along; bool against, found; };
	static std::vector<Post> posts;
	posts.assign(g_props.size(), Post{ 0, 0, false, false });
	const auto key_of = [&](const n3d::Prop &pr) {
		const int64_t ix = int64_t(std::floor((cam.Xc + double(pr.x)) * 2.0)), iy = int64_t(std::floor((cam.Yc + double(pr.y)) * 2.0));
		return (uint64_t(uint32_t(ix)) << 34) ^ (uint64_t(uint32_t(iy)) << 2) ^ (pr.dx > 0 ? 1u : 0u) ^ (pr.dy > 0 ? 2u : 0u);
	};
	const auto place = [&](size_t i) {
		const n3d::Prop &pr = g_props[i];
		posts[i].found = g_region.mark_signal(g_block_marks, cam.Xc + double(pr.x), cam.Yc + double(pr.y), 2.2 * double(pr.size) + 6.0 * lat_scale, double(pr.dx), double(pr.dy), posts[i].edge, posts[i].along, posts[i].against);
	};
	// every signal is entered before any is looked at: what one shows depends on where the next one stands
	if (afresh)
		for (size_t i = 0; i < g_props.size(); ++i)
			if (g_props[i].kind == n3d::prop_kind::signal_go)
				place(i);
	for (size_t i = 0; i < g_props.size(); ++i)
	{
		n3d::Prop &pr = g_props[i];
		pr.aspect = n3d::prop_aspect::by_kind;
		if (pr.kind != n3d::prop_kind::signal_go)
			continue;
		const uint64_t key = key_of(pr);
		const auto known = g_aspects.find(key);
		if (known != g_aspects.end())
			pr.aspect = known->second;
		else
		{
			if (!afresh)
				place(i);
			if (posts[i].found)
			{
				const int ahead = g_region.signals_clear(g_block_marks, posts[i].edge, posts[i].along, posts[i].against);
				pr.aspect = ahead == 0 ? uint8_t(n3d::prop_aspect::danger) : (ahead == 1 ? uint8_t(n3d::prop_aspect::caution) : uint8_t(n3d::prop_aspect::clear));
			}
			g_aspects[key] = pr.aspect;
		}
		if (pr.aspect != n3d::prop_aspect::by_kind)
			++g_signal_states[pr.aspect == n3d::prop_aspect::danger ? 0 : (pr.aspect == n3d::prop_aspect::caution ? 1 : 2)];
	}
	if (g_signal_logged < 4 && g_signal_states[0] + g_signal_states[1] > 0)
	{
		++g_signal_logged;
		logf("signals: %d at danger, %d at caution, %d clear, by the trains on %zu pieces of track (%zu cars drawn by the game)", g_signal_states[0], g_signal_states[1], g_signal_states[2], g_block_trains, cars_known ? g_cars.size() : size_t(0));
	}
}

// Replaces the finished 2D world layer with the same image draped over terrain, seen from
// a tilted camera, under a sky. Returns false if nothing was drawn.
// ---------------------------------------------------------------- a Minecraft shader pack draws the world
//
// shaderpack=1 (the panel's look page), and shaderpack_file= in nimby3d.ini: a zip or a folder in
// %APPDATA%\.minecraft\shaderpacks, or a full path (none named: the first of a few known packs found
// there). The add-on works out its scene as always and draws it, but through the capture geometry
// shaders (pack_hlsl.h): its triangles go to a buffer the pack reads, and to the depth buffer; and the
// land's colours are drawn into a picture of their own. The pack (src/iris: OpenGL on the same card,
// which sees those without a copy) draws them, and its picture is laid on the game's; what goes over
// the world (the lamps' light, the plan, tunnels seen through the ground, rain, labels, markers) is
// drawn over it as before. Off, or when anything of it fails, the add-on's own look is drawn: nothing
// of this runs then, and nothing of OpenGL is loaded.
// (the buildings by the families of their faces, buildings.h bfam: rendered walls, brick, glass, flat roofs, tiled roofs)
enum PackCat : int { kPkLand, kPkWater, kPkTrack, kPkFar, kPkBuildings, kPkRoads, kPkTrees, kPkCars, kPkGlass, kPkTraffic, kPkBoats, kPkLamps, kPkTrackBed, kPkBrick, kPkGlassWalls, kPkRoofs, kPkPitched, kPkAvatar, kPkCats };
const char *const kPackCatName[kPkCats] = { "land", "water", "railway", "far railway", "buildings", "roads", "trees", "trains and signs", "glass", "traffic", "boats", "street lamps", "track beds",
	"brick walls", "glass walls", "flat roofs", "tiled roofs", "the player's figure" };
const char *const kPackCatMark[kPkCats] = { "pack: land", "pack: water", "pack: railway", "pack: far railway", "pack: buildings", "pack: roads", "pack: trees", "pack: trains", "pack: glass", "pack: traffic", "pack: boats", "pack: lamps", "pack: track beds",
	"pack: brick walls", "pack: glass walls", "pack: flat roofs", "pack: tiled roofs", "pack: the player's figure" };
enum PackGs : int { kGsGround, kGsTerrain, kGsAround, kGsWater, kGsTrack, kGsFar, kGsBuilding, kGsRoad, kGsTree, kGsCar, kGsGlass, kGsVehicle, kGsTlight, kGsBoat, kGsLamp, kGsTrackBed, kGsAvatar, kPackGs };
const char *const kPackGsEntry[kPackGs] = { "gs_cap_ground", "gs_cap_terrain", "gs_cap_around", "gs_cap_water", "gs_cap_track", "gs_cap_far", "gs_cap_building", "gs_cap_road",
	"gs_cap_tree", "gs_cap_car", "gs_cap_glass", "gs_cap_vehicle", "gs_cap_tlight", "gs_cap_boat", "gs_cap_lamp", "gs_cap_trackbed", "gs_cap_avatar" };
constexpr int kPackLand = 4096; // the land's picture, texels across
// the capture buffer of each category (bridge.h CapSlot), and the room each has at first and at most
// (vertices; 44 bytes each)
const int kPackSlotOf[kPkCats] = { n3d::iris::kSlotLand, n3d::iris::kSlotTranslucent, n3d::iris::kSlotSolid, n3d::iris::kSlotSolid, n3d::iris::kSlotBuildings, n3d::iris::kSlotSolid,
	n3d::iris::kSlotFoliage, n3d::iris::kSlotEntities, n3d::iris::kSlotTranslucent, n3d::iris::kSlotEntities, n3d::iris::kSlotEntities, n3d::iris::kSlotSolid, n3d::iris::kSlotTrack,
	n3d::iris::kSlotBrick, n3d::iris::kSlotGlassWalls, n3d::iris::kSlotRoofs, n3d::iris::kSlotPitched, n3d::iris::kSlotEntities };
// (a buffer that fills is given half as much again as was asked of it, up to these: in a big city's
// middle the buildings' alone have needed eight million vertices; what is not there to be had on the
// card is left out, and said)
const uint32_t kPackRoomFirst[n3d::iris::kCapSlots] = { 1u << 20, 2u << 20, 1u << 20, 1u << 19, 2u << 20, 1u << 20, 1u << 20, 1u << 20, 1u << 20, 1u << 19, 1u << 19 };
const uint32_t kPackRoomMost[n3d::iris::kCapSlots] = { 4u << 20, 10u << 20, 6u << 20, 3u << 20, 8u << 20, 4u << 20, 6u << 20, 6u << 20, 6u << 20, 3u << 20, 3u << 20 };
constexpr int kPackLampMap = 1024; // the street lamps' light seen from above, texels across
constexpr int kPackRing = 4; // frames of counts in flight

// the capture's constants (pack_hlsl.h, cbuffer Cap)
struct CapConstants
{
	float o[4], land[4], land2[4], view[4], lamp[4];
	float cell[8][4], mid[8][4];
};

struct PackGfx
{
	bool tried = false, ok = false; // the capture's shaders: made once a device, or failed
	ID3D11GeometryShader *gs[kPackGs] = {};
	ID3D11PixelShader *ps_land = nullptr;
	ID3D11Buffer *cb_cap = nullptr;
	ID3D11Texture2D *land_of = nullptr; // the land's picture the views below are of
	ID3D11RenderTargetView *land_rtv = nullptr;
	ID3D11ShaderResourceView *land_srv = nullptr;
	uint64_t land_key = 0;               // what it was last drawn for
	int land_drawn = 0;
	ID3D11Buffer *tree_stage[3] = {};    // the tree lists' lengths, read back a frame or two late
	int tree_next = 0, tree_filled = 0;
	UINT tree_seen[2] = { 0, 0 };
	// the capture buffers cleared ahead of the triangles: zeros written as points by stream output
	ID3D11VertexShader *vs_zero = nullptr;
	ID3D11GeometryShader *gs_zero = nullptr;
	// street lamps: their poles and heads (from their instances, by the capture), their light from above
	ID3D11VertexShader *vs_lamp = nullptr, *vs_lamp_light = nullptr;
	ID3D11PixelShader *ps_lamp_light = nullptr;
	ID3D11Texture2D *lamp_tex = nullptr;
	ID3D11RenderTargetView *lamp_rtv = nullptr;
	ID3D11ShaderResourceView *lamp_srv = nullptr;
	// how many triangles each category wrote (stream output statistics), a few frames in flight
	ID3D11Query *query[kPackRing][kPkCats] = {};
	uint64_t query_frame[kPackRing] = {};
	bool query_out[kPackRing] = {};
	uint64_t written[kPkCats] = {}, needed[kPkCats] = {}; // the latest known, primitives
	uint32_t slot_hist[2][n3d::iris::kCapSlots] = {};      // vertices written to each buffer, the last two frames known
	uint32_t room_wanted[n3d::iris::kCapSlots] = {};
	uint32_t room_refused[n3d::iris::kCapSlots] = {}; // room asked for that the card did not give (not asked for again: each try is a failed allocation of hundreds of MB)
	void release()
	{
		for (ID3D11GeometryShader *&x : gs)
			safe_release(x);
		safe_release(ps_land); safe_release(cb_cap); safe_release(land_rtv); safe_release(land_srv);
		land_of = nullptr;
		land_key = 0;
		for (ID3D11Buffer *&b : tree_stage)
			safe_release(b);
		tree_next = tree_filled = 0;
		tree_seen[0] = tree_seen[1] = 0;
		safe_release(vs_zero);
		safe_release(gs_zero);
		safe_release(vs_lamp); safe_release(vs_lamp_light); safe_release(ps_lamp_light);
		safe_release(lamp_rtv); safe_release(lamp_srv); safe_release(lamp_tex);
		for (int k = 0; k < n3d::iris::kCapSlots; ++k)
		{
			room_wanted[k] = room_refused[k] = 0;
			slot_hist[0][k] = slot_hist[1][k] = 0;
		}
		for (int r = 0; r < kPackRing; ++r)
		{
			for (ID3D11Query *&q : query[r])
				safe_release(q);
			query_out[r] = false;
		}
		for (int c = 0; c < kPkCats; ++c)
			written[c] = needed[c] = 0;
		tried = ok = false;
	}
};
PackGfx g_pk;

// What the world's draws are writing now (the hooks in render_3d's draw_ functions)
struct PackCapture
{
	bool on = false;
	int cat = kPkLand;
	bool writing = false; // the draw being made goes to a buffer (its vertex shader has a capture shader)
	uint64_t sent = 0;    // vertices sent through the capture shaders this frame (before what is not wanted is left out)
};
PackCapture g_cap;

// The pack's scene origin: where the view's middle was when it was set, its height 64 m below the
// land there (Minecraft's sea is at 63), kept while the eye stays within a few kilometres: what a
// pack fixes to the world (waves, wind, its clouds) then stays where it is as the view moves.
struct PackOrigin
{
	bool valid = false;
	double X = 0, Y = 0, Z = 0, exag = 0; // Mercator metres; Z the land's scaled height
	unsigned epoch = 0;
};
PackOrigin g_pack_origin;

std::unique_ptr<n3d::iris::Bridge> g_pack;
std::string g_pack_failed;          // why it is not drawing (not tried again until the setting is turned off and on)
std::string g_pack_status = "off";  // for the log
std::string g_pack_path;
int g_pack_frames = 0;              // frames the pack drew since the last report
double g_pack_cpu_ms = 0;           // ... their time on the CPU in all
uint64_t g_pack_sent = 0;         // vertices sent through the capture shaders, the last frame
uint32_t g_pack_drawn[n3d::iris::kCapSlots] = {}; // vertices of each buffer the pack drew, the last frame
bool g_pack_overflow = false;     // a buffer had too little room (it gets more)

void release_pack()
{
	g_pack.reset();
	g_pk.release();
	g_pack_origin = PackOrigin();
}
// The pack closed (turned off, another chosen, or failed): with it the views of its land's picture, which
// kept that picture (some 85 MB with its mips) alive until the device went
void close_pack()
{
	g_pack.reset();
	safe_release(g_pk.land_rtv);
	safe_release(g_pk.land_srv);
	g_pk.land_of = nullptr;
}

// the capture shader for a vertex shader the world's draws set (none: that draw is not captured)
void cap_vs(ID3D11DeviceContext *ctx, ID3D11VertexShader *vs)
{
	if (!g_cap.on)
		return;
	int k = -1;
	if (g_cap.cat == kPkWater)
		k = vs == g.vs_ground ? kGsWater : -1;
	else if (g_cap.cat == kPkGlass)
		k = vs == g.vs_model ? kGsGlass : -1;
	else if (vs == g.vs_ground)
		k = kGsGround;
	else if (vs == g.vs_terrain)
		k = kGsTerrain; // (and kGsAround for the land around the live image: cap_around)
	else if (vs == g.vs_track)
		k = g_cap.cat == kPkTrackBed ? kGsTrackBed : kGsTrack;
	else if (vs == g.vs_track_far)
		k = kGsFar;
	else if (vs == g.vs_building || vs == g.vs_building_rail)
		k = kGsBuilding;
	else if (vs == g.vs_road)
		k = kGsRoad;
	else if (vs == g.vs_tree || vs == g.vs_tree_list)
		k = kGsTree;
	else if (vs == g.vs_car || vs == g.vs_model || (vs != nullptr && (vs == g.vs_amb_car || vs == g.vs_amb_boat)))
		k = kGsCar;
	else if (vs == g.vs_vehicle)
		k = kGsVehicle;
	else if (vs == g.vs_tlight)
		k = kGsTlight;
	else if (vs == g.vs_boat)
		k = kGsBoat;
	else if (vs != nullptr && vs == g_pk.vs_lamp)
		k = kGsLamp;
	else if (vs != nullptr && vs == g.vs_avatar)
		k = kGsAvatar;
	g_cap.writing = k >= 0 && g_pk.gs[k] != nullptr;
	ctx->GSSetShader(g_cap.writing ? g_pk.gs[k] : nullptr, nullptr, 0);
}
// the land around the live image (the old ground, ground=0): what lies under the image is left out
void cap_around(ID3D11DeviceContext *ctx, bool around)
{
	if (g_cap.on && g_cap.writing)
		ctx->GSSetShader(g_pk.gs[around ? kGsAround : kGsTerrain], nullptr, 0);
}
// Why the cars of the last frame that have no model of their own have none: how many for each reason
// (car_identity.h, car_why), and the nearest few car by car, with what their record's hash is. In
// the shader pack's view, the capture buffer of the trains may have had too little room: which cars
// it left out is not known, only how much (a share of the trains' triangles).
std::string g_why_summary = "no cars yet";
void car_why_summary(const n3d::Camera &cam, double lat_scale)
{
	int count[n3d::car_why::kinds] = {};
	std::vector<std::pair<double, size_t>> nearby;
	for (size_t i = 0; i < g_cars.size(); ++i)
	{
		const n3d::Car &c = g_cars[i];
		const uint8_t w = c.why < n3d::car_why::kinds ? c.why : uint8_t(n3d::car_why::modelled);
		++count[w];
		if (w != n3d::car_why::modelled)
			nearby.push_back({ double(c.cx) * c.cx + double(c.cy) * c.cy, i });
	}
	std::string s;
	char item[400];
	const int unresolved = count[n3d::car_why::no_unit_of_length] + count[n3d::car_why::length_shared] + count[n3d::car_why::hash_unknown] + count[n3d::car_why::hash_unsure] + count[n3d::car_why::revoked];
	snprintf(item, sizeof(item), "%zu cars, %d with their own model | identity unresolved %d (no unit as long %d, length shared by several units %d, record's hash not learnt %d, hash only for this session and could be another mod's %d, revoked this frame %d), asset missing %d, upload failed %d, not drawn %d",
		g_cars.size(), count[n3d::car_why::modelled], unresolved, count[n3d::car_why::no_unit_of_length], count[n3d::car_why::length_shared], count[n3d::car_why::hash_unknown],
		count[n3d::car_why::hash_unsure], count[n3d::car_why::revoked], count[n3d::car_why::no_model], count[n3d::car_why::not_on_card], count[n3d::car_why::not_drawn]);
	s = item;
	if (g_pack_on && g_pk.needed[kPkCars] > g_pk.written[kPkCars] && g_pk.needed[kPkCars] > 0)
	{
		const double lost = 1.0 - double(g_pk.written[kPkCars]) / double(g_pk.needed[kPkCars]);
		snprintf(item, sizeof(item), ", capture truncated: the shader pack's buffer held %llu of %llu triangles of the trains (%.0f%% left out; which cars, not known)",
			(unsigned long long)g_pk.written[kPkCars], (unsigned long long)g_pk.needed[kPkCars], lost * 100.0);
		s += item;
	}
	else if (g_pack_on)
		s += ", capture truncated 0";
	std::sort(nearby.begin(), nearby.end());
	if (!nearby.empty())
		s += " | car by car, the nearest first:";
	for (size_t k = 0; k < nearby.size() && k < 12; ++k)
	{
		const n3d::Car &c = g_cars[nearby[k].second];
		std::string hash = "no record lined up";
		if (c.hash != 0)
		{
			const n3d::HashEntry *e = g_units_book.find(c.hash);
			char hb[200];
			if (e == nullptr || e->unit < 0)
				snprintf(hb, sizeof(hb), "hash %016llx not known", (unsigned long long)c.hash);
			else
				snprintf(hb, sizeof(hb), "hash %016llx %s (%s, sure %d)", (unsigned long long)c.hash, n3d::unit_name(g_stock, e->unit).c_str(), n3d::hash_from::name(e->from), int(e->sure));
			hash = hb;
		}
		snprintf(item, sizeof(item), " %s[%.0f m E, %.0f m N, %s train %u, %.1f m, level %u%s%s; %s] %s", k ? "; " : "", c.cx / lat_scale, c.cy / lat_scale,
			c.train >= kLaidTrain ? "laid" : "drawn", unsigned(c.train >= kLaidTrain ? c.train - kLaidTrain : c.train), 2.0 * std::hypot(c.ax, c.ay) / lat_scale, unsigned(c.group),
			c.unit >= 0 ? ", unit " : "", c.unit >= 0 ? n3d::unit_name(g_stock, c.unit).c_str() : "", hash.c_str(), n3d::car_why::name(c.why));
		s += item;
	}
	(void)cam;
	g_why_summary = s;
}

// a draw just made of `vertices` (its indices times its instances), for the log
void cap_drawn(uint64_t vertices)
{
	if (g_cap.on && g_cap.writing)
		g_cap.sent += vertices;
}
// The stream output counts of a frame in flight, if the card has them (`wait`: until it has):
// the latest known for each category, and what each buffer held
bool pack_read_counts(ID3D11DeviceContext *ctx, int r, bool wait)
{
	if (!g_pk.query_out[r])
		return false;
	D3D11_QUERY_DATA_SO_STATISTICS st[kPkCats] = {};
	for (int c = 0; c < kPkCats; ++c)
	{
		HRESULT hr;
		while ((hr = ctx->GetData(g_pk.query[r][c], &st[c], sizeof st[c], wait ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE && wait)
			Sleep(0);
		if (hr != S_OK)
			return false;
	}
	g_pk.query_out[r] = false;
	uint32_t slot[n3d::iris::kCapSlots] = {};
	for (int c = 0; c < kPkCats; ++c)
	{
		g_pk.written[c] = st[c].NumPrimitivesWritten;
		g_pk.needed[c] = st[c].PrimitivesStorageNeeded;
		slot[kPackSlotOf[c]] += uint32_t(std::min<uint64_t>(st[c].PrimitivesStorageNeeded * 3, UINT32_MAX / 2));
	}
	for (int k = 0; k < n3d::iris::kCapSlots; ++k)
	{
		g_pk.slot_hist[1][k] = g_pk.slot_hist[0][k];
		g_pk.slot_hist[0][k] = slot[k];
	}
	return true;
}
// how many trees of list `list` to capture: as many as it held a frame or two ago and some more (the
// lists are emptied each frame in pack mode: what is not there this frame is read as a tree of no size)
UINT pack_tree_instances(int list)
{
	const UINT seen = g_pk.tree_seen[list];
	return seen == 0 ? 0 : seen + seen / 6 + 64;
}

// ---------------------------------------------------------------- the player's figure
n3d::AvatarModel g_avatar;
bool g_avatar_ready = false;
std::string g_avatar_status = "not read yet";
struct AvatarConstants
{
	float m[3][4];
	float info[4];
	float root[4];
	float bone[768][4];
};
struct AvatarMatConstants
{
	float colour[4];
	float info[4];
};
void make_avatar(ID3D11Device *dev)
{
	g_avatar_ready = false;
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_avatar.vrm", g_dir);
	FILE *f = _wfopen(path, L"rb");
	if (f == nullptr)
	{
		g_avatar_status = "no nimby3d_avatar.vrm beside the add-on (the third person shows no one)";
		logf("avatar: %s", g_avatar_status.c_str());
		return;
	}
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	std::vector<uint8_t> data;
	fseek(f, 0, SEEK_END);
	const long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	data.resize(size_t(n > 0 ? n : 0));
	const bool read = fread(data.data(), 1, data.size(), f) == data.size();
	fclose(f);
	std::string err;
	if (!read || !n3d::read_avatar(data, g_avatar, err))
	{
		g_avatar = n3d::AvatarModel();
		g_avatar_status = "nimby3d_avatar.vrm could not be read: " + (read ? err : std::string("a read failed"));
		logf("avatar: %s", g_avatar_status.c_str());
		return;
	}
	if (g_avatar.joint_node.size() > 256)
	{
		g_avatar_status = "nimby3d_avatar.vrm has more than 256 joints (" + std::to_string(g_avatar.joint_node.size()) + ")";
		logf("avatar: %s", g_avatar_status.c_str());
		g_avatar = n3d::AvatarModel();
		return;
	}
	bool ok = make_static(dev, g_avatar.verts.data(), g_avatar.verts.size() * sizeof(n3d::AvatarVertex), D3D11_BIND_VERTEX_BUFFER, &g.av_vb) &&
		make_static(dev, g_avatar.idx.data(), g_avatar.idx.size() * sizeof(uint32_t), D3D11_BIND_INDEX_BUFFER, &g.av_ib);
	// its pictures, with their mips (halved by averaging)
	for (const n3d::AvatarImage &im : g_avatar.images)
	{
		ID3D11ShaderResourceView *srv = nullptr;
		if (ok)
		{
			std::vector<std::vector<uint8_t>> levels{ im.rgba };
			std::vector<std::pair<int, int>> sizes{ { im.w, im.h } };
			while (sizes.back().first > 1 || sizes.back().second > 1)
			{
				const int pw = sizes.back().first, ph = sizes.back().second, w = std::max(1, pw / 2), h = std::max(1, ph / 2);
				const std::vector<uint8_t> &a = levels.back();
				std::vector<uint8_t> b(size_t(w) * size_t(h) * 4);
				// (the colours weighed by how opaque each texel is: what is see-through is often black, and
				// averaged in plainly it darkened the hair and the skin far off)
				for (int y = 0; y < h; ++y)
					for (int x = 0; x < w; ++x)
					{
						float sum[4] = { 0, 0, 0, 0 }, plain[3] = { 0, 0, 0 }, wsum = 0;
						for (int j = 0; j < 2; ++j)
							for (int i = 0; i < 2; ++i)
							{
								const uint8_t *q = &a[(size_t(std::min(ph - 1, y * 2 + j)) * size_t(pw) + size_t(std::min(pw - 1, x * 2 + i))) * 4];
								const float al = q[3] / 255.f;
								for (int c = 0; c < 3; ++c)
								{
									sum[c] += q[c] * al;
									plain[c] += q[c];
								}
								sum[3] += q[3];
								wsum += al;
							}
						uint8_t *o = &b[(size_t(y) * size_t(w) + size_t(x)) * 4];
						for (int c = 0; c < 3; ++c)
							o[c] = uint8_t(std::lround(wsum > 1e-3f ? sum[c] / wsum : plain[c] / 4.f));
						o[3] = uint8_t(std::lround(sum[3] / 4.f));
					}
				levels.push_back(std::move(b));
				sizes.push_back({ w, h });
			}
			D3D11_TEXTURE2D_DESC d = {};
			d.Width = UINT(im.w); d.Height = UINT(im.h); d.MipLevels = UINT(levels.size()); d.ArraySize = 1;
			d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; // (as the picture is: the scene's colours are the screen's)
			std::vector<D3D11_SUBRESOURCE_DATA> init;
			for (size_t l = 0; l < levels.size(); ++l)
				init.push_back({ levels[l].data(), UINT(sizes[l].first * 4), 0 });
			ID3D11Texture2D *t = nullptr;
			ok = SUCCEEDED(dev->CreateTexture2D(&d, init.data(), &t)) && SUCCEEDED(dev->CreateShaderResourceView(t, nullptr, &srv));
			safe_release(t);
		}
		g.av_tex.push_back(srv);
	}
	D3D11_BUFFER_DESC cb = {};
	cb.ByteWidth = sizeof(AvatarConstants); cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cb, nullptr, &g.cb_avatar));
	cb.ByteWidth = sizeof(AvatarMatConstants);
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cb, nullptr, &g.cb_avatar_mat));
	// its shaders
	if (ok)
	{
		ID3DBlob *vs = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_avatar", "vs_4_0");
		ID3DBlob *vo = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_avatar_outline", "vs_4_0");
		const D3D11_INPUT_ELEMENT_DESC il[] = {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		};
		ok = vs != nullptr && vo != nullptr && SUCCEEDED(dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g.vs_avatar)) &&
			SUCCEEDED(dev->CreateVertexShader(vo->GetBufferPointer(), vo->GetBufferSize(), nullptr, &g.vs_avatar_outline)) &&
			SUCCEEDED(dev->CreateInputLayout(il, 5, vs->GetBufferPointer(), vs->GetBufferSize(), &g.il_avatar));
		safe_release(vs); safe_release(vo);
		ok = ok && make_ps(dev, "ps_avatar", &g.ps_avatar) && make_ps(dev, "ps_avatar_outline", &g.ps_avatar_outline) && make_ps(dev, "ps_avatar_shadow", &g.ps_avatar_shadow);
		if (ok && !make_ps(dev, "ps_avatar_solid", &g.ps_avatar_solid))
			g.ps_avatar_solid = nullptr; // (then every part as before)
		D3D11_BLEND_DESC bd = {};
		bd.AlphaToCoverageEnable = TRUE;
		bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		ok = ok && SUCCEEDED(dev->CreateBlendState(&bd, &g.bs_a2c));
		D3D11_RASTERIZER_DESC rd = {};
		// (glTF's faces turn counter-clockwise to the front; seen through the scene's projection they turn
		// the way Direct3D takes for the back: so these, the backs, are culled as the fronts)
		rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_BACK; rd.DepthClipEnable = TRUE; rd.MultisampleEnable = TRUE;
		ok = ok && SUCCEEDED(dev->CreateRasterizerState(&rd, &g.rs_front));
	}
	QueryPerformanceCounter(&t1);
	char b[400];
	if (!ok)
		snprintf(b, sizeof b, "no room on the card for nimby3d_avatar.vrm, or its shaders failed");
	else
		snprintf(b, sizeof b, "%s \"%s\"%s%s (licence as it says: %s), %zu triangles, %zu joints, %zu pictures, %.2f m tall; read in %.0f ms",
			g_avatar.version.c_str(), g_avatar.title.c_str(), g_avatar.author.empty() ? "" : " by ", g_avatar.author.c_str(), g_avatar.licence.empty() ? "not given" : g_avatar.licence.c_str(),
			g_avatar.idx.size() / 3, g_avatar.joint_node.size(), g_avatar.images.size(), g_avatar.top, double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart));
	g_avatar_status = b;
	g_avatar_ready = ok;
	logf("avatar: %s", g_avatar_status.c_str());
}

// ---------------------------------------------------------------- the surfaces' textures
// nimby3d_textures.bin beside the add-on (textures.h): the materials as two texture arrays, their
// mips made on reading; the facades' third maps as a third; the rooms as an array of cubes.
n3d::TextureLibrary g_texlib;
std::string g_texlib_status = "not read yet";
bool load_texture_library()
{
	if (!g_texlib.materials.empty())
		return true;
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_textures.bin", g_dir);
	FILE *f = _wfopen(path, L"rb");
	if (f == nullptr)
	{
		g_texlib_status = "nimby3d_textures.bin is not there (the surfaces are plain)";
		return false;
	}
	std::vector<uint8_t> data;
	fseek(f, 0, SEEK_END);
	const long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	data.resize(size_t(n > 0 ? n : 0));
	const bool read = fread(data.data(), 1, data.size(), f) == data.size();
	fclose(f);
	std::string err;
	if (!read || !g_texlib.load(data.data(), data.size(), err))
	{
		g_texlib = n3d::TextureLibrary();
		g_texlib_status = "nimby3d_textures.bin could not be read: " + (read ? err : std::string("a read failed"));
		return false;
	}
	return true;
}
void make_texture_library(ID3D11Device *dev)
{
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	if (!load_texture_library())
	{
		logf("textures: %s", g_texlib_status.c_str());
		return;
	}
	const auto array_of = [&](const std::vector<const n3d::TexMap *> &maps, ID3D11ShaderResourceView **srv) {
		if (maps.empty())
			return false;
		const int mips = int(maps[0]->mips.size());
		D3D11_TEXTURE2D_DESC d = {};
		d.Width = d.Height = UINT(maps[0]->size);
		d.MipLevels = UINT(mips);
		d.ArraySize = UINT(maps.size());
		d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		d.SampleDesc.Count = 1;
		d.Usage = D3D11_USAGE_IMMUTABLE;
		d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		std::vector<D3D11_SUBRESOURCE_DATA> init;
		for (const n3d::TexMap *m : maps)
			for (int l = 0; l < mips; ++l)
				init.push_back({ m->mips[size_t(l)].data(), UINT((m->size >> l) * 4), 0 });
		ID3D11Texture2D *t = nullptr;
		const bool ok = SUCCEEDED(dev->CreateTexture2D(&d, init.data(), &t)) && SUCCEEDED(dev->CreateShaderResourceView(t, nullptr, srv));
		safe_release(t);
		return ok;
	};
	std::vector<const n3d::TexMap *> col, nrm, fac;
	size_t bytes = 0;
	for (const n3d::TextureLibrary::Material &m : g_texlib.materials)
	{
		col.push_back(&m.colour);
		nrm.push_back(&m.normal);
		if (m.facade.size > 0)
			fac.push_back(&m.facade);
		bytes += size_t(m.colour.size) * m.colour.size * 4 * 2 * 4 / 3;
	}
	bool ok = array_of(col, &g.mat_col_srv) && array_of(nrm, &g.mat_nrm_srv) && (fac.empty() || array_of(fac, &g.mat_fac_srv));
	if (ok && !g_texlib.rooms.empty())
	{
		// the rooms: a cube each, its faces with their mips
		const int face = g_texlib.face;
		int mips = 1;
		while ((face >> mips) >= 1 && mips < 8)
			++mips;
		std::vector<std::vector<uint8_t>> levels;
		std::vector<D3D11_SUBRESOURCE_DATA> init;
		for (const n3d::TextureLibrary::Room &r : g_texlib.rooms)
			for (int k = 0; k < 6; ++k)
			{
				n3d::TexMap t;
				t.size = face;
				t.mips.push_back(std::vector<uint8_t>(r.faces.begin() + ptrdiff_t(size_t(k) * face * face * 4), r.faces.begin() + ptrdiff_t(size_t(k + 1) * face * face * 4)));
				n3d::TextureLibrary::make_mips(t, false);
				mips = std::min(mips, int(t.mips.size()));
				for (std::vector<uint8_t> &l : t.mips)
					levels.push_back(std::move(l));
			}
		const int per = int(levels.size() / (g_texlib.rooms.size() * 6));
		for (size_t s = 0; s < g_texlib.rooms.size() * 6; ++s)
			for (int l = 0; l < mips; ++l)
				init.push_back({ levels[s * size_t(per) + size_t(l)].data(), UINT((face >> l) * 4), 0 });
		D3D11_TEXTURE2D_DESC d = {};
		d.Width = d.Height = UINT(face);
		d.MipLevels = UINT(mips);
		d.ArraySize = UINT(g_texlib.rooms.size() * 6);
		d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		d.SampleDesc.Count = 1;
		d.Usage = D3D11_USAGE_IMMUTABLE;
		d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		// (an array of faces, six a room: shader model 4.0 has no arrays of cubes)
		ID3D11Texture2D *t = nullptr;
		ok = SUCCEEDED(dev->CreateTexture2D(&d, init.data(), &t)) && SUCCEEDED(dev->CreateShaderResourceView(t, nullptr, &g.room_srv));
		safe_release(t);
	}
	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_ANISOTROPIC;
	sd.MaxAnisotropy = 8;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g.sampler_mat));
	QueryPerformanceCounter(&t1);
	if (!ok)
	{
		safe_release(g.mat_col_srv); safe_release(g.mat_nrm_srv); safe_release(g.room_srv); safe_release(g.mat_fac_srv); safe_release(g.sampler_mat);
		g_texlib_status = "no room on the card for the textures (the surfaces are plain)";
	}
	else
	{
		char b[200];
		snprintf(b, sizeof b, "%zu materials (%d x %d, %d of them facades) and %zu rooms on the card, %.0f MB; read in %.0f ms", g_texlib.materials.size(), g_texlib.size, g_texlib.size,
			g_texlib.facades, g_texlib.rooms.size(), double(bytes) / 1048576.0, double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart));
		g_texlib_status = b;
	}
	logf("textures: %s", g_texlib_status.c_str());
}

bool make_pack_shaders(ID3D11Device *dev)
{
	g_pk.tried = true;
	const std::string src = std::string(n3d::kSceneShader) + n3d::kPackShader;
	const D3D11_SO_DECLARATION_ENTRY decl[] = { { 0, "TEXCOORD", 0, 0, 3, 0 }, { 0, "TEXCOORD", 1, 0, 1, 0 }, { 0, "TEXCOORD", 2, 0, 1, 0 }, { 0, "TEXCOORD", 3, 0, 1, 0 },
		{ 0, "TEXCOORD", 4, 0, 1, 0 }, { 0, "TEXCOORD", 5, 0, 1, 0 }, { 0, "TEXCOORD", 6, 0, 1, 0 }, { 0, "TEXCOORD", 7, 0, 1, 0 }, { 0, "TEXCOORD", 8, 0, 1, 0 } };
	const UINT stride = sizeof(n3d::iris::CapVertex);
	bool ok = true;
	for (int i = 0; i < kPackGs && ok; ++i)
	{
		ID3DBlob *b = compile(src.c_str(), src.size(), kPackGsEntry[i], "gs_5_0");
		// (the water and the glass are not in the depth buffer: what is under them shows through)
		const UINT raster = (i == kGsWater || i == kGsGlass) ? D3D11_SO_NO_RASTERIZED_STREAM : 0;
		ok = b != nullptr && SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(b->GetBufferPointer(), b->GetBufferSize(), decl, UINT(sizeof(decl) / sizeof(decl[0])), &stride, 1, raster, nullptr, &g_pk.gs[i]));
		if (!ok)
			logf("shader pack: the capture shader %s could not be made", kPackGsEntry[i]);
		safe_release(b);
	}
	ID3DBlob *p = ok ? compile(src.c_str(), src.size(), "ps_pack_land", "ps_5_0") : nullptr;
	ok = ok && p != nullptr && SUCCEEDED(dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &g_pk.ps_land));
	safe_release(p);
	// the street lamps: their poles and heads, and their light from above into a texture of its own
	ID3DBlob *lv = ok ? compile(src.c_str(), src.size(), "vs_cap_lamp", "vs_5_0") : nullptr;
	ID3DBlob *ll = ok ? compile(src.c_str(), src.size(), "vs_pack_lamp_light", "vs_5_0") : nullptr;
	ID3DBlob *lp = ok ? compile(src.c_str(), src.size(), "ps_pack_lamp_light", "ps_5_0") : nullptr;
	ok = ok && lv != nullptr && ll != nullptr && lp != nullptr && SUCCEEDED(dev->CreateVertexShader(lv->GetBufferPointer(), lv->GetBufferSize(), nullptr, &g_pk.vs_lamp)) &&
		SUCCEEDED(dev->CreateVertexShader(ll->GetBufferPointer(), ll->GetBufferSize(), nullptr, &g_pk.vs_lamp_light)) &&
		SUCCEEDED(dev->CreatePixelShader(lp->GetBufferPointer(), lp->GetBufferSize(), nullptr, &g_pk.ps_lamp_light));
	safe_release(lv); safe_release(ll); safe_release(lp);
	{
		D3D11_TEXTURE2D_DESC ld = {};
		ld.Width = ld.Height = kPackLampMap;
		ld.MipLevels = 1;
		ld.ArraySize = 1;
		ld.Format = DXGI_FORMAT_R16_FLOAT;
		ld.SampleDesc.Count = 1;
		ld.Usage = D3D11_USAGE_DEFAULT;
		ld.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		ok = ok && SUCCEEDED(dev->CreateTexture2D(&ld, nullptr, &g_pk.lamp_tex)) && SUCCEEDED(dev->CreateRenderTargetView(g_pk.lamp_tex, nullptr, &g_pk.lamp_rtv)) &&
			SUCCEEDED(dev->CreateShaderResourceView(g_pk.lamp_tex, nullptr, &g_pk.lamp_srv));
	}
	ID3DBlob *z = ok ? compile(src.c_str(), src.size(), "vs_pack_zero", "vs_5_0") : nullptr;
	ok = ok && z != nullptr && SUCCEEDED(dev->CreateVertexShader(z->GetBufferPointer(), z->GetBufferSize(), nullptr, &g_pk.vs_zero)) &&
		SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(z->GetBufferPointer(), z->GetBufferSize(), decl, UINT(sizeof(decl) / sizeof(decl[0])), &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &g_pk.gs_zero));
	safe_release(z);
	D3D11_QUERY_DESC qd = {};
	qd.Query = D3D11_QUERY_SO_STATISTICS;
	for (int r = 0; r < kPackRing && ok; ++r)
		for (int k = 0; k < kPkCats && ok; ++k)
			ok = SUCCEEDED(dev->CreateQuery(&qd, &g_pk.query[r][k]));
	for (int k = 0; k < n3d::iris::kCapSlots; ++k)
		g_pk.room_wanted[k] = kPackRoomFirst[k];
	D3D11_BUFFER_DESC cd = {};
	cd.ByteWidth = sizeof(CapConstants);
	cd.Usage = D3D11_USAGE_DEFAULT;
	cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ok = ok && SUCCEEDED(dev->CreateBuffer(&cd, nullptr, &g_pk.cb_cap));
	D3D11_BUFFER_DESC sd = {};
	sd.ByteWidth = 40; // (the tree draws' arguments: two draws of five words)
	sd.Usage = D3D11_USAGE_STAGING;
	sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	for (ID3D11Buffer *&b : g_pk.tree_stage)
		ok = ok && SUCCEEDED(dev->CreateBuffer(&sd, nullptr, &b));
	g_pk.ok = ok;
	shader_cache_save();
	return ok;
}

// The pack to use: shaderpack_file= (a full path, or a name in .minecraft\shaderpacks), or else the
// first there of a few packs known to work. "" with `why` set if there is none.
std::string find_pack(std::string &why)
{
	wchar_t appdata[MAX_PATH] = L"";
	GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
	const std::wstring dir = std::wstring(appdata) + L"\\.minecraft\\shaderpacks";
	const auto exists = [](const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
	if (!g_pack_file.empty())
	{
		const std::wstring w = n3d::iris::widen(g_pack_file);
		const bool full = w.size() > 2 && (w[1] == L':' || (w[0] == L'\\' && w[1] == L'\\'));
		const std::wstring p = full ? w : dir + L"\\" + w;
		if (exists(p))
			return n3d::iris::narrow(p);
		why = "shaderpack_file=" + g_pack_file + " is not there (" + n3d::iris::narrow(p) + ")";
		return "";
	}
	std::vector<std::wstring> names;
	WIN32_FIND_DATAW fd;
	const HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			const std::wstring n = fd.cFileName;
			const bool folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			if (n != L"." && n != L".." && (folder || (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".zip") == 0)))
				names.push_back(n);
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	std::sort(names.begin(), names.end());
	static const wchar_t *const known[] = { L"complementaryreimagined", L"complementaryshaders", L"bsl", L"photon", L"sildur", L"seus-renewed", L"sundial", L"continuum", L"kuda", L"rre36", L"bvs" };
	for (const wchar_t *k : known)
		for (const std::wstring &n : names)
		{
			std::wstring low = n;
			for (wchar_t &c : low)
				c = wchar_t(towlower(c));
			if (low.find(k) != std::wstring::npos)
				return n3d::iris::narrow(dir + L"\\" + n);
		}
	why = names.empty() ? "no shader packs in " + n3d::iris::narrow(dir) : "none of the shader packs in " + n3d::iris::narrow(dir) + " is one known to work; name one with shaderpack_file= in nimby3d.ini";
	return "";
}

// Whether the pack draws this frame: opened the first time (seconds: the game waits), built again for
// a new size of the picture. False (and why, logged once) when it cannot.
bool pack_ready(ID3D11Device *dev, const D3D11_TEXTURE2D_DESC &td)
{
	if (!g_pack_on)
	{
		if (g_pack)
			logf("shader pack: turned off");
		close_pack();
		g_pack_failed.clear();
		g_pack_status = "off";
		return false;
	}
	// another pack chosen (the panel): the one open is closed, the new one opened
	static std::string opened, failed_for;
	if (g_pack && g_pack_file != opened)
	{
		logf("shader pack: %s chosen instead of %s", g_pack_file.c_str(), opened.c_str());
		close_pack();
	}
	if (!g_pack_failed.empty() && g_pack_file != failed_for)
		g_pack_failed.clear();
	if (!g_pack_failed.empty())
		return false;
	const auto fail = [](const std::string &why) {
		failed_for = g_pack_file;
		g_pack_failed = why.empty() ? "?" : why;
		g_pack_status = "NOT in use: " + g_pack_failed + " (the add-on's own look instead)";
		logf("shader pack: %s", g_pack_status.c_str());
		close_pack();
		return false;
	};
	if (dev->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
		return fail("the game's Direct3D device is below feature level 11_0");
	if (!g_pk.tried)
		make_pack_shaders(dev);
	if (!g_pk.ok)
		return fail("the capture shaders could not be made");
	if (!g_pack)
	{
		opened = g_pack_file;
		std::string why;
		g_pack_path = find_pack(why);
		if (g_pack_path.empty())
			return fail(why);
		logf("shader pack: opening %s, profile %s (the game waits while it is read and its programs are compiled)", g_pack_path.c_str(), g_pack_profile.empty() ? "the pack's own" : g_pack_profile.c_str());
		auto b = std::make_unique<n3d::iris::Bridge>();
		std::string err;
		// the pack's own options named in nimby3d.ini (shaderpack_options=NAME=VALUE NAME=VALUE ...)
		n3d::iris::OptionValues chosen;
		{
			std::string word;
			const auto take = [&] {
				const size_t eq = word.find('=');
				if (eq != std::string::npos && eq > 0 && eq + 1 < word.size())
					chosen[word.substr(0, eq)] = word.substr(eq + 1);
				word.clear();
			};
			for (char ch : g_pack_options + " ")
				if (ch == ' ' || ch == ',' || ch == ';' || ch == '\t')
					take();
				else
					word += ch;
		}
		b->textures = load_texture_library() ? &g_texlib : nullptr; // (the buildings' surfaces: surfaces.h)
		const bool ok = b->open(dev, g_pack_path, g_pack_profile, int(td.Width), int(td.Height), err, chosen);
		for (const std::string &n : b->notes)
			logf("shader pack: %s", n.c_str());
		b->notes.clear();
		if (!ok)
			return fail(err);
		b->measure = g_test_wait;
		g_pack = std::move(b);
		g_pack_origin.valid = false;
		g_pk.land_key = 0;
		logf("shader pack: %s in use, ready in %.0f ms", g_pack->pack_name.c_str(), g_pack->open_ms);
	}
	else if (g_pack->width() != int(td.Width) || g_pack->height() != int(td.Height))
	{
		std::string err;
		const bool ok = g_pack->resize(int(td.Width), int(td.Height), err);
		for (const std::string &n : g_pack->notes)
			logf("shader pack: %s", n.c_str());
		g_pack->notes.clear();
		if (!ok)
			return fail(err);
	}
	g_pack_status = "in use: " + g_pack->pack_name;
	return true;
}

// The pack's scene origin for this frame (see PackOrigin), and the capture's constants from it
void pack_constants(const n3d::Camera &cam, const n3d::View3D &view, double lat_scale, CapConstants &k)
{
	PackOrigin &o = g_pack_origin;
	const double ex = cam.Xc + view.eye.x, ey = cam.Yc + view.eye.y;
	if (!o.valid || std::hypot(ex - o.X, ey - o.Y) > 4000.0 * lat_scale || std::fabs(view.target_z - o.Z) > 400.0 * view.zscale || o.exag != g_exag)
	{
		o.X = cam.Xc + view.shift_x;
		o.Y = cam.Yc + view.shift_y;
		o.Z = view.target_z;
		o.exag = g_exag;
		++o.epoch;
		o.valid = true;
	}
	k.o[0] = float(o.X - cam.Xc);
	k.o[1] = float(o.Y - cam.Yc);
	k.o[2] = float(1.0 / lat_scale);
	k.o[3] = float(o.Z - 64.0 * lat_scale);
	const n3d::iris::CapCell *cells = g_pack->cells();
	for (int m = 0; m < 8 && m < n3d::iris::kCapMaterials; ++m)
		for (int c = 0; c < 4; ++c)
		{
			k.cell[m][c] = cells[m].cell[c];
			k.mid[m][c] = cells[m].mid[c];
		}
}

// Where the land's picture lies and how its texels grow (pack_hlsl.h, cap_warp): its middle under the
// eye, on a grid of 8 of its finest texels; its finest texel by how far the eye is from what it looks
// at (a power of two of metres); beyond 1200 of those the texels grow, so that its edge is at the
// horizon. `key`: what it is drawn for.
void pack_land_layout(const n3d::Camera &cam, const n3d::View3D &view, double lat_scale, CapConstants &k, uint64_t &key)
{
	// (in the first person what the eye looks at is the land at its feet: by its height over it)
	const double look_dist = view.first_person ? std::max(view.eye.z - view.target_z, 1.0) : view.dist;
	const double a = std::exp2(std::round(std::log2(std::clamp(look_dist / lat_scale / 1500.0, 0.125, 8.0)))); // (down to 12.5 cm: the land's textures show near the eye)
	const double r0 = 1200.0 * a, reach = std::max(40000.0, 1.2 * view.reach / lat_scale), T = kPackLand / 2 - 2;
	double lo = 1e-7, hi = 10.0; // (texels to the edge fall as the growth rises)
	for (int i = 0; i < 64; ++i)
	{
		const double mid = std::sqrt(lo * hi);
		(r0 / a + std::log1p(mid * (reach - r0) / a) / mid > T ? lo : hi) = mid;
	}
	const double grow = std::sqrt(lo * hi);
	const double grid = 8.0 * a * lat_scale;
	const double X = std::round((cam.Xc + view.eye.x) / grid) * grid, Y = std::round((cam.Yc + view.eye.y) / grid) * grid;
	k.land[0] = float(X - cam.Xc);
	k.land[1] = float(Y - cam.Yc);
	k.land[2] = float(kPackLand);
	k.land[3] = float(a);
	k.land2[0] = float(r0);
	k.land2[1] = float(grow);
	k.land2[2] = k.land2[3] = 0.f;
	key = 1469598103934665603ull;
	const auto mix = [&key](uint64_t v) { key = (key ^ v) * 1099511628211ull; };
	mix(uint64_t(int64_t(std::llround(X / grid))));
	mix(uint64_t(int64_t(std::llround(Y / grid))));
	mix(uint64_t(int64_t(std::llround(a * 1000.0))));
	mix(uint64_t(int64_t(std::llround(grow * 1e7))));
}

// ---------------------------------------------------------------- the traffic's and the boats' own models
//
// assets/ambient_vehicles (installed as nimby3d_ambient beside the add-on; N3D_AMBIENT_DIR for the
// replay host): sedan, SUV, van, bus, lorry; motorboat, sailboat, ferry, barge; three levels of detail
// each (ambient_models.h). Read and put on the card once. Each car or boat of the traffic is drawn
// with its model where it shows large enough, at the level its size on the screen asks for; further
// off, or if its model could not be read, with the simple body as before (never both). Its place,
// heading, bridge and waves are the simple body's (vs_amb_car, vs_amb_boat).
std::string g_amb_status = "not read yet";
constexpr int kAmbBuckets = 1 + n3d::kAmbModels * 3; // the simple bodies, then each model's three levels
bool ensure_ambient(ID3D11Device *dev)
{
	if (!g_amb_on)
		return false;
	if (g.amb_tried)
		return g.amb_ready;
	g.amb_tried = true;
	if (g.il_model == nullptr)
	{
		g_amb_status = "not drawn: this card does not draw models";
		logf("traffic models: %s", g_amb_status.c_str());
		return false;
	}
	wchar_t env[MAX_PATH] = L"";
	const std::wstring dir = GetEnvironmentVariableW(L"N3D_AMBIENT_DIR", env, MAX_PATH) > 0 ? std::wstring(env) : std::wstring(g_dir) + L"\\nimby3d_ambient";
	std::vector<n3d::AmbientModel> models;
	std::vector<std::string> notes;
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	const bool read = n3d::read_ambient_pack(dir, models, notes);
	QueryPerformanceCounter(&t1);
	for (const std::string &n : notes)
		logf("traffic models: %s", n.c_str());
	if (!read)
	{
		g_amb_status = "not there (" + n3d::iris::narrow(dir) + "): the simple bodies";
		logf("traffic models: %s", g_amb_status.c_str());
		return false;
	}
	ID3DBlob *vc = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_amb_car", "vs_4_0");
	ID3DBlob *vb = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "vs_amb_boat", "vs_4_0");
	const D3D11_INPUT_ELEMENT_DESC boat_layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
		{ "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
	};
	bool ok = vc != nullptr && vb != nullptr && SUCCEEDED(dev->CreateVertexShader(vc->GetBufferPointer(), vc->GetBufferSize(), nullptr, &g.vs_amb_car)) &&
		SUCCEEDED(dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &g.vs_amb_boat)) &&
		SUCCEEDED(dev->CreateInputLayout(boat_layout, UINT(sizeof(boat_layout) / sizeof(boat_layout[0])), vb->GetBufferPointer(), vb->GetBufferSize(), &g.il_amb_boat));
	safe_release(vc);
	safe_release(vb);
	int made = 0;
	size_t bytes = 0;
	for (int m = 0; m < n3d::kAmbModels && ok; ++m)
	{
		const n3d::AmbientModel &am = models[size_t(m)];
		if (!am.ok())
			continue;
		bool mok = true;
		for (int l = 0; l < 3 && mok; ++l)
		{
			const n3d::AmbientLod &lod = am.lod[l];
			D3D11_BUFFER_DESC vd = {};
			vd.ByteWidth = UINT(lod.verts.size() * sizeof(n3d::ModelVertex)); vd.Usage = D3D11_USAGE_IMMUTABLE; vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			D3D11_SUBRESOURCE_DATA vi = { lod.verts.data(), 0, 0 };
			D3D11_BUFFER_DESC id = {};
			id.ByteWidth = UINT(lod.idx.size() * sizeof(uint32_t)); id.Usage = D3D11_USAGE_IMMUTABLE; id.BindFlags = D3D11_BIND_INDEX_BUFFER;
			D3D11_SUBRESOURCE_DATA ii = { lod.idx.data(), 0, 0 };
			mok = SUCCEEDED(dev->CreateBuffer(&vd, &vi, &g.amb_vb[m][l])) && SUCCEEDED(dev->CreateBuffer(&id, &ii, &g.amb_ib[m][l]));
			g.amb_count[m][l] = mok ? UINT(lod.idx.size()) : 0;
			bytes += vd.ByteWidth + id.ByteWidth;
		}
		if (!mok)
			for (int l = 0; l < 3; ++l)
			{
				safe_release(g.amb_vb[m][l]);
				safe_release(g.amb_ib[m][l]);
				g.amb_count[m][l] = 0;
			}
		g.amb_len[m] = am.length();
		made += mok ? 1 : 0;
	}
	g.amb_ready = ok && made > 0;
	char b[200];
	snprintf(b, sizeof b, "%d of %d models on the card (%.1f MB), read in %.0f ms", made, n3d::kAmbModels, double(bytes) / 1048576.0, double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart));
	g_amb_status = g.amb_ready ? std::string(b) : std::string("could NOT be put on the card: the simple bodies");
	logf("traffic models: %s", g_amb_status.c_str());
	return g.amb_ready;
}
// Which level of its model a vehicle is drawn with, by how many pixels long it shows: 3 the finest
// (LOD0) from 300, 2 from 90, 1 (the coarsest) from 22, 0 the simple body below that. A vehicle keeps
// the level it had while within 15 % of the edge between the two (no flicker at the edge).
// (by the vehicle's id, in a table kept from frame to frame: cleared by a new generation, not freed and
// allocated again for each of some thousands of vehicles every frame)
struct AmbLod
{
	std::vector<uint32_t> key, gen;
	std::vector<uint8_t> val;
	uint32_t cur = 1;
	size_t n = 0;
	static size_t slot_of(uint32_t id, size_t mask) { return size_t((id * 0x9E3779B1u) >> 7) & mask; }
	void clear()
	{
		n = 0;
		if (++cur == 0)
		{
			std::fill(gen.begin(), gen.end(), 0u);
			cur = 1;
		}
	}
	int get(uint32_t id) const
	{
		if (key.empty())
			return -1;
		const size_t mask = key.size() - 1;
		for (size_t i = slot_of(id, mask);; i = (i + 1) & mask)
		{
			if (gen[i] != cur)
				return -1;
			if (key[i] == id)
				return val[i];
		}
	}
	void put(uint32_t id, uint8_t v)
	{
		if ((n + 1) * 2 > key.size())
		{
			// grow: what is in the table now, into one twice the size
			std::vector<uint32_t> ok = std::move(key), og = std::move(gen);
			std::vector<uint8_t> ov = std::move(val);
			const size_t size = std::max<size_t>(1024, ok.size() * 2);
			key.assign(size, 0); gen.assign(size, 0); val.assign(size, 0);
			const uint32_t was = cur;
			cur = 1;
			n = 0;
			for (size_t i = 0; i < ok.size(); ++i)
				if (og[i] == was)
					put(ok[i], ov[i]);
		}
		const size_t mask = key.size() - 1;
		for (size_t i = slot_of(id, mask);; i = (i + 1) & mask)
		{
			if (gen[i] != cur)
			{
				gen[i] = cur; key[i] = id; val[i] = v;
				++n;
				return;
			}
			if (key[i] == id)
			{
				val[i] = v;
				return;
			}
		}
	}
};
AmbLod g_amb_was, g_amb_now;
int g_amb_drawn[4] = {}; // vehicles and boats at each level last frame (0: the simple bodies)
int amb_detail(uint32_t id, double px)
{
	static const double edge[4] = { 0.0, 22.0, 90.0, 300.0 };
	int d = px >= edge[3] ? 3 : (px >= edge[2] ? 2 : (px >= edge[1] ? 1 : 0));
	const int p = g_amb_was.get(id);
	if (p >= 0)
	{
		if (p > d && px >= edge[p] / 1.15)
			d = p;
		else if (p < d && px < edge[p + 1] * 1.15)
			d = p;
	}
	g_amb_now.put(id, uint8_t(d));
	++g_amb_drawn[d];
	return d;
}

bool render_3d(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, const D3D11_TEXTURE2D_DESC &td, ID3D11RenderTargetView *rtv, const n3d::Camera &cam)
{
	const DXGI_FORMAT fmt = typed_format(td.Format);
	if (fmt == DXGI_FORMAT_UNKNOWN || !g.scene_ready || !ensure_scene_targets(dev, td, fmt))
		return false;

	Timed timed_render(g_c_render);
	// the card's time for each part of the picture (GpuTimes)
	g_gpu.ensure(dev);
	g_gpu.collect(ctx);
	g_gpu.begin(ctx);
	struct GpuFrameEnd { ID3D11DeviceContext *c; ~GpuFrameEnd() { g_gpu.end(c); } } gpu_end{ ctx };
	g_gpu.mark(ctx, "uploads, masks, fields");
	{
		Timed timed(g_c_tiles);
		take_loaded_tiles(dev);
		request_elevation(cam);
	}

	// Without a position lock the terrain is unknown: draw it flat rather than guess.
	bool relief = cam.locked && g_dem_ok;
	n3d::View3D view;
	view.pitch_deg = g_show_pitch; view.yaw_deg = g_show_yaw; view.exaggeration = g_exag;
	view.first_person = first_person(); view.look_deg = g_look; view.eye_m = g_eye_height;
	if (first_person() && !third_person())
		view.fov_deg = 45.0 / g_fp_zoom;
	glide(cam, view.shift_x, view.shift_y);
	const double glide_x = view.shift_x, glide_y = view.shift_y;
	{
		// (Mercator metres a real metre here, as the view will have it)
		double lon = 0, lat = 0;
		n3d::mercator_to_lonlat(cam.Xc, cam.Yc, lon, lat);
		avatar_before_view(cam, 1.0 / std::cos(lat * 0.017453292519943295), glide_x, glide_y, g_ts_last);
	}
	if (first_person() && g_av.valid)
	{
		// the eye stands where the figure stands (riding, it is carried off), on what it stands on
		view.shift_x += g_av.off_x;
		view.shift_y += g_av.off_y;
		view.stand = g_av.stand + g_av.air;
		view.third_person = third_person();
		view.tp_m = g_av.riding ? std::max(g_tp_dist, 16.0) : g_tp_dist; // (riding: far enough back to see the train it is on)
	}
	view.setup(cam, relief ? g_dem : g_flat);
	g_view_reach = view.reach;
	g_view_range_w = view.range_w;
	double obj_range = object_range(view, view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0);
	// Buildings, roads and what stands on them: out to a fixed distance from the view's middle
	// (bld_range= metres, 5 km), whatever the zoom; zoomed out further, as far as the railway model.
	// (Tied to the zoom alone, the wheel moved where the city ended.) Without the world's chunks the
	// land is only known about as far as the railway model, and so are they.
	const auto building_range = [&](double rail_range) {
		const double ls = view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0;
		return (g_ground_on && g.ground_ready) ? std::max(rail_range, g_bld_range * ls) : rail_range;
	};
	double bld_range = building_range(obj_range);
	if (g_air_rights_seen != g_air_rights_gen)
		air_rights_changed();
	{
		Timed timed(g_c_tiles);
		gather_buildings(cam, view, view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0, bld_range);
	}
	// the replay host draws a single frame: give the reader time to deliver what that frame asked for
	for (int i = 0; g_test_wait && i < 2500 && !g_loader.idle(); ++i)
	{
		Sleep(2);
		take_loaded_tiles(dev);
		request_elevation(cam);
		relief = cam.locked && g_dem_ok;
		view.setup(cam, relief ? g_dem : g_flat);
		obj_range = object_range(view, view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0);
		bld_range = building_range(obj_range);
		gather_buildings(cam, view, view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0, bld_range);
	}
	const n3d::Dem &dem = relief ? g_dem : g_flat;
	// the land from the world's chunks where it can be: a known place, the archives read
	bool ground = g.ground_ready && g_ground_on && cam.locked && g_ground_loader.running();
	{
		Timed timed(g_c_geom);
		if (!update_geometry(ctx, cam, dem, view, relief, ground))
			return false;
	}
	const int64_t tracks_before = g_c_tracks.ticks;
	const TrackScale ts = update_tracks(dev, cam, view, view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0, relief, obj_range);
	g_ts_last = ts;
	if (g_c_tracks.ticks - tracks_before > g_c_tracks_worst)
		g_c_tracks_worst = g_c_tracks.ticks - tracks_before;
	const bool have_tracks = ts.near_ok;

	// let the window procedure translate drags with this frame's view
	AcquireSRWLockExclusive(&g_remap_lock);
	g_remap.active = g_remap_input;
	g_remap.W = cam.W; g_remap.H = cam.H; g_remap.s = cam.s; g_remap.view = view;
	ReleaseSRWLockExclusive(&g_remap_lock);
	g_view_frame = g_frame;

	const n3d::Vec3 sun = real_sun();
	{
		// replay host only (N3D_VIEW_OUT=file): the view and the sun of each frame, for
		// tools/export_scene.cpp to put the same camera in a scene exported for Blender
		static wchar_t view_out[MAX_PATH] = L"";
		static int view_out_known = -1;
		if (view_out_known < 0)
			view_out_known = GetEnvironmentVariableW(L"N3D_VIEW_OUT", view_out, MAX_PATH) > 0 ? 1 : 0;
		if (view_out_known == 1)
			if (FILE *f = _wfopen(view_out, L"w"))
			{
				fprintf(f, "centre %.6f %.6f %.17g\nexaggeration %.17g\nscale %.17g %.17g %.17g\n", cam.Xc, cam.Yc, view.zscale, view.exaggeration, cam.s, cam.W, cam.H);
				fprintf(f, "eye %.17g %.17g %.17g\nfwd %.17g %.17g %.17g\nup %.17g %.17g %.17g\nfov %.17g %.17g\n", view.eye.x, view.eye.y, view.eye.z, view.fwd.x, view.fwd.y, view.fwd.z,
					view.up.x, view.up.y, view.up.z, view.fov_deg, view.aspect);
				fprintf(f, "sun %.17g %.17g %.17g\n", sun.x, sun.y, sun.z);
				fclose(f);
			}
	}
	const double t = (sun.z + 0.12) / 0.32;
	const double daylight = t <= 0 ? 0 : (t >= 1 ? 1 : t * t * (3 - 2 * t));
	SceneConstants sc = {};
	memcpy(sc.vp, view.vp, sizeof(sc.vp));
	const n3d::Vec3 vecs[4] = { view.right, view.up, view.fwd, sun };
	float *dst[4] = { sc.right, sc.up, sc.fwd, sc.sun };
	for (int i = 0; i < 4; ++i)
	{
		dst[i][0] = float(vecs[i].x); dst[i][1] = float(vecs[i].y); dst[i][2] = float(vecs[i].z); dst[i][3] = 0;
	}
	sc.params[0] = float(view.tan_half); sc.params[1] = float(view.aspect); sc.params[2] = float(daylight); sc.params[3] = float(view.fog_dist);
	sc.eye[0] = float(view.eye.x); sc.eye[1] = float(view.eye.y); sc.eye[2] = float(view.eye.z);
	// soften the live image's border only once the view is tilted; top-down must match 2D exactly
	const double tilt = (90.0 - g_show_pitch) / 20.0;
	sc.eye[3] = float(tilt < 0 ? 0 : (tilt > 1 ? 1 : tilt));
	sc.foot[0] = float(view.half_w); sc.foot[1] = float(view.half_h); sc.foot[2] = relief ? 1.f : 0.f; sc.foot[3] = float(g_field_ext);
	sc.sty[0] = float(g_style); sc.sty[1] = float(0.38 * g_glow * g_style); sc.sty[2] = float(0.55 * g_glow * g_style);
	// ---- the weather: how bad it is, eased towards what it is to be; rain wets the ground, which dries slowly
	{
		double want;
		if (g_weather_mode >= 0)
		{
			static const double level[5] = { 0.0, 0.35, 0.62, 0.82, 1.0 }; // clear, cloudy, overcast, rain, storm
			want = level[g_weather_mode];
		}
		else
		{
			// by itself: slow swells over a quarter of an hour to a couple of hours, different from place to place
			const double tw = g_time / 60.0, px = cam.Xc / 400000.0, py = cam.Yc / 400000.0;
			const double s = 0.55 * std::sin(tw * 0.071 + px * 2.3 + 1.7) + 0.30 * std::sin(tw * 0.193 + py * 3.1 + 0.4) + 0.15 * std::sin(tw * 0.47 + 2.9);
			want = std::clamp(0.30 + 0.55 * s, 0.0, 1.0);
		}
		const double rate = g_forced ? 1.0 : std::min(1.0, g_dt / 20.0);
		g_weather += (want - g_weather) * rate;
		const auto sm = [](double a, double b, double x) { const double t = std::clamp((x - a) / (b - a), 0.0, 1.0); return t * t * (3 - 2 * t); };
		const double overcast = sm(0.35, 0.80, g_weather), rain = sm(0.66, 0.92, g_weather);
		const double wet_want = rain > 0.05 ? std::min(1.0, 0.4 + rain) : 0.0;
		g_wet += (wet_want - g_wet) * (g_forced ? 1.0 : std::min(1.0, g_dt / (wet_want > g_wet ? 30.0 : 240.0)));
		sc.wth[0] = float(overcast); sc.wth[1] = float(rain); sc.wth[2] = float(g_wet); sc.wth[3] = float(0.45 * overcast + 0.25 * rain);
		// closer haze (the clouds are set further on, with the weather)
		sc.params[3] = float(view.fog_dist * (1.0 - 0.55 * overcast - 0.2 * rain));
		sc.sty[1] *= float(1.0 - 0.8 * overcast); sc.sty[2] *= float(1.0 - overcast);
	}
	{
		// where the sun is on the screen
		const n3d::Vec3 sp = view.eye + sun * (view.dist * 50.0);
		double q[4];
		if (view.clip(sp, q) && q[3] > 1e-6)
		{
			sc.sun_uv[0] = float(q[0] / q[3] * 0.5 + 0.5); sc.sun_uv[1] = float(0.5 - q[1] / q[3] * 0.5);
			sc.sun_uv[2] = 1.f;
		}
		sc.sun_uv[3] = float(sun.z);
	}
	view.inverse_vp(sc.ivp);
	{
		// The mountains: the tree line by the latitude (about 3800 m in the tropics and the Himalaya,
		// 3000 m at 40 degrees (Colorado), 2400 m at 45 (between the Alps' 2100 and the Rockies'
		// 2900), 2050 m at 50 (the Canadian Rockies), the sea beyond 72), the snow line above it by
		// a gap that narrows from about 1300 m in the dry subtropics to 500 m in the Arctic (lower
		// in winter, down to the sea in the middle of a winter north of 42 degrees). (The first
		// table followed Europe's oceanic mountains: the Rockies came out meadow from 1400 m up.)
		double lon = 0, lat = 0;
		n3d::mercator_to_lonlat(cam.Xc, cam.Yc, lon, lat);
		const double alat = std::fabs(lat);
		const auto table = [alat](const double *L, const double *V, int n) {
			for (int k = 0; k + 1 < n; ++k)
				if (alat <= L[k + 1]) return V[k] + (V[k + 1] - V[k]) * (alat - L[k]) / (L[k + 1] - L[k]);
			return V[n - 1];
		};
		static const double L[] = { 0, 20, 30, 35, 40, 45, 50, 55, 60, 65, 72, 90 };
		static const double Tl[] = { 3800, 3900, 3900, 3500, 3000, 2400, 2050, 1500, 950, 550, 0, 0 };
		static const double Lg[] = { 0, 25, 35, 45, 55, 65, 90 };
		static const double Gap[] = { 1100, 1300, 1200, 800, 650, 500, 400 };
		const double tl = table(L, Tl, 12);
		const double perm = tl + table(Lg, Gap, 7);
		const int doy_n = lat >= 0 ? g_sun_doy : (g_sun_doy + 182) % 365;
		const double winter = alat < 25 ? 0.0 : std::clamp(std::cos((doy_n - 20) / 365.0 * 6.283185307179586) * 1.5 - 0.45, 0.0, 1.0);
		const double low = alat >= 42 ? 0.0 : (42.0 - alat) * 250.0;
		const double snow = low < perm ? perm - winter * (perm - low) : perm;
		g_snow_winter = winter;
		sc.geo[0] = g_mountains ? float(std::max(tl, 1.0)) : 0.f;
		sc.geo[1] = float(snow);
		// replay host only: N3D_TREELINE / N3D_SNOWLINE (metres) to see the zones on low hills
		double ov;
		if (env_number(L"N3D_TREELINE", ov) && g_mountains) sc.geo[0] = float(ov);
		if (env_number(L"N3D_SNOWLINE", ov)) sc.geo[1] = float(ov);
		sc.geo[2] = float(view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0);
		sc.geo[3] = float(std::max(view.exaggeration, 0.25));
		sc.geo2[0] = lat >= 0 ? 1.f : -1.f;
		sc.geo2[1] = g_canopy ? 1.f : 0.f;
		sc.geo2[2] = g_map_skipped_at == g_frame ? 1.f : 0.f; // the game's picture holds no map this frame
		sc.geo2[3] = g.mat_col_srv != nullptr ? float(g_textures) : 0.f; // how strongly the surfaces' textures show
	}
	{
		const double a = view.zf / (view.zn - view.zf), b = view.zn * view.zf / (view.zn - view.zf);
		// d = (a ze + b) / -ze, so the distance along the view w = -ze = b / (d + a)
		sc.prj[0] = float(a); sc.prj[1] = float(b);
	}
	sc.org[0] = float(cam.Xc - std::floor(cam.Xc / 8192.0) * 8192.0);
	sc.org[1] = float(cam.Yc - std::floor(cam.Yc / 8192.0) * 8192.0);
	{
		// Patterns laid in metres (textures, bays, tiles) are sampled at w.xy / org2.z + org2.xy: one scale for
		// a long way (the latitude's, in steps of 1/64: it changes every few tens of km north or south, not
		// with every move of the view, which made them slide), and a wrap every 7200 of those metres, which
		// every such pattern's period divides (so that crossing it shows no seam)
		const double ls = view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0; // (Mercator metres per real metre, as geo.z)
		const double q = std::max(1.0 / 64.0, std::round(ls * 64.0) / 64.0), wrap = 7200.0;
		const double px = cam.Xc / q, py = cam.Yc / q;
		sc.org2[0] = float(px - std::floor(px / wrap) * wrap);
		sc.org2[1] = float(py - std::floor(py / wrap) * wrap);
		sc.org2[2] = float(q);
		sc.org2[3] = float(wrap);
	}
	sc.gnd[1] = float(view.zscale);
	sc.gnd2[0] = float(g_field_x - cam.Xc); sc.gnd2[1] = float(g_field_y - cam.Yc);
	sc.gnd2[3] = g_soft_edges ? 1.f : 0.f;

	const double lat_scale = view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0; // Mercator metres per real metre
	const auto ramp = [](double t) { const double c = t < 0 ? 0 : (t > 1 ? 1 : t); return c * c * (3 - 2 * c); };
	const auto level = [&](float *dst, double size, double drift_x, double drift_y, double weight) {
		dst[0] = float(frac(cam.Xc / size + drift_x)); dst[1] = float(frac(cam.Yc / size + drift_y));
		dst[2] = float(1.0 / size); dst[3] = float(weight);
	};

	// ---- the land's chunks: which the view uses, those the threads have drawn since, those still wanted
	if (ground)
	{
		Timed timed(g_c_ground);
		ground_take(ctx, g_test_wait ? 100000 : 2);
		ground = ground_frame(ctx, cam, view, dem, td.Height, sc, g_test_wait);
		// the replay host draws a single frame: wait for every picture it wants
		for (int i = 0; ground && g_test_wait && i < 6000; ++i)
		{
			if (g_ground_loader.idle() && g_ground.wanted.empty())
				break;
			Sleep(2);
			ground_take(ctx, 100000);
			ground = ground_frame(ctx, cam, view, dem, td.Height, sc, true);
		}
		if (!ground)
		{
			sc.gnd[0] = 0.f; // nothing to draw after all: the old way this frame
			if (!update_geometry(ctx, cam, dem, view, relief, false))
				return false;
		}
		// seen straight down the 3D view turns into the game's own picture, as the 2D view has it
		sc.gnd2[2] = float(ramp((g_show_pitch - 87.5) / 2.5));
	}
	g_ground_used = ground;

	// Clouds: a cumulus layer at a real altitude, its base 1500 m above the sea or 1100 m
	// above the ground under the view, whichever is higher, and 1500 m thick. Heights are
	// stretched like the terrain. The shapes are a fixed 14 km pattern pinned to the world
	// that drifts with a 10 m/s wind; cover varies over about 100 km and about 600 km.
	// Seen from so high that single clouds are a pixel or two, the layer is taken away.
	{
		const double ground_m = view.zscale > 0 ? view.target_z / view.zscale : 0;
		const double want_base = ground_m + 1100.0 > 1500.0 ? ground_m + 1100.0 : 1500.0;
		if (g_cloud_base_m <= 0 || std::fabs(want_base - g_cloud_base_m) > 3000.0)
			g_cloud_base_m = want_base; // first frame, or a jump across the map
		else
			g_cloud_base_m += (want_base - g_cloud_base_m) * 0.02; // settle over a second or so
		const double base_z = g_cloud_base_m * view.zscale, thick_z = 1500.0 * view.zscale;
		// the threshold of the cloud shapes: lower in bad weather, more of the sky covered
		const double bad = std::clamp((g_weather - 0.15) / 0.7, 0.0, 1.0);
		sc.cloud[0] = float(base_z); sc.cloud[1] = float(thick_z); sc.cloud[2] = g_trees ? 1.f : 0.f; sc.cloud[3] = float(0.56 - 0.34 * bad * bad * (3 - 2 * bad));
		const double shapes = 14000.0 * lat_scale, cover_a = 97000.0 * lat_scale, cover_b = 610000.0 * lat_scale;
		const double wind_x = g_time * 9.0 * lat_scale, wind_y = g_time * 4.0 * lat_scale;
		const double m_per_px = 1.0 / (cam.s * lat_scale);  // real metres per logical pixel at the view centre
		level(sc.lod_a, shapes, wind_x / shapes, wind_y / shapes, 1.0 - ramp((m_per_px - 40.0) / 120.0));
		level(sc.lod_b, cover_a, wind_x / cover_a, wind_y / cover_a, 0);
		level(sc.lod_c, cover_b, wind_x / cover_b, wind_y / cover_b, 2600.0 * lat_scale);
		const double above = view.eye.z - base_z;
		double fade_len = 9.0 * thick_z;
		if (4.0 * above > fade_len) fade_len = 4.0 * above;
		if (1.2 * view.fog_dist > fade_len) fade_len = 1.2 * view.fog_dist;
		// looked down on from far above, clouds only get in the way of the map: they thin out with height
		const double thin = 1.0 - 0.65 * ramp((above - thick_z) / (2.5 * thick_z));
		// and once the view is tens of kilometres across the same few cloud shapes show as a repeating pattern: no clouds then
		const double amount = g_cloud_quality > 0 ? thin * (1.0 - ramp((view.range_h / lat_scale - 14000.0) / 22000.0)) : 0.0;
		sc.cl2[0] = float(fade_len); sc.cl2[2] = g_cloud_quality >= 2 ? 24.f : 16.f;
		sc.cl2[3] = float(2.0 * view.tan_half / double(td.Height));
		// a different sampling offset each frame: at the game's frame rate the grain averages out
		// One sampling offset for every frame: shifting it frame by frame was meant to average out,
		// but nothing averages the frames, and the clouds shimmered (the more, the more the view moved).
		sc.cl2[1] = 0.f;
		sc.tune[0] = float(g_cloud_quality > 0 ? std::min(1.0, amount + 0.6 * double(sc.wth[0])) : 0.0);
		sc.tune[3] = float(g_cloud_shadows * amount);
		sc.misc[3] = g_cloud_quality >= 2 ? 36.f : 26.f;
	}
	// Water ripples and grass keep the two-level scheme: fixed world sizes that double from
	// level to level, the two nearest the zoom blended, so nothing slides when zooming.
	const n3d::LodPair wv = n3d::lod_pair(view.range_h > 60.0 ? view.range_h : 60.0, 110.0);
	level(sc.wav_a, wv.size_a, 0, 0, 0);
	level(sc.wav_b, wv.size_b, 0, 0, wv.blend);
	sc.misc[0] = float(std::fmod(g_time, 3600.0)); sc.misc[1] = float(double(g_height_top) * view.zscale); sc.misc[2] = float(g_grass);
	sc.tune[1] = float(g_water); sc.tune[2] = float(g_shadows);

	// Trees are real-sized and fixed in the world: about 13 m apart, 10 to 16 m tall. Zoomed
	// out to where a real tree would be under 9 pixels, one in four is drawn at twice the
	// size, then one in sixteen at four times, up to 16 times; past that the models fade and
	// a wood is shown by tinting the ground with the colour of its crowns.
	// (Step 18: by the distance from the eye, in rings, see tree_rings in view3d.h.)
	const double merc = lat_scale * g_test_tree_scale;
	n3d::TreeRing rings[kTreeLevels + 1];
	int n_rings = 0;
	double tree_fade = 0;
	if (g_trees && cam.locked && g.ps_tree_field != nullptr) // tree identity comes from absolute position
	{
		tree_fade = ramp((86.0 - g_show_pitch) / 12.0); // seen straight down the 2D picture's own trees are the game's
		const double px_at = double(td.Height) / (2.0 * view.tan_half);
		n_rings = n3d::tree_rings(cam, view, merc, px_at, 7.0, kTreeLevels, kTreeField * kTreeField, rings);
		sc.treeh[2] = float(11.0 * merc * tree_fade);
		sc.tree[0] = n_rings > 0 ? float(rings[n_rings - 1].r_out) : 0.f;
		sc.tree[1] = tree_fade > 0.02 && n_rings > 0 ? 1.f : 0.f;
		double only;
		if (env_number(L"N3D_CANOPY_ONLY", only) && only != 0) // replay host only: no tree models, the woods all crowns
			sc.tree[1] = 0.f;
		if (g_frame % 30 == 0)
		{
			// for the log: each ring's band and the cells it was given
			g_tree_rings_info.clear();
			for (int k = 0; k < n_rings; ++k)
			{
				const n3d::TreeRing &r = rings[k];
				char item[200];
				snprintf(item, sizeof item, "%slevel %d %.0f-%.0f m: %dx%d cells of %.0f m (x %.0f..%.0f, y %.0f..%.0f from the eye)", k ? "; " : "", r.level, r.r_in / lat_scale, r.r_out / lat_scale,
					r.cols, r.rows, r.cell / lat_scale, (r.origin_x - view.eye.x) / lat_scale, (r.origin_x + r.cols * r.cell - view.eye.x) / lat_scale, (r.origin_y - view.eye.y) / lat_scale, (r.origin_y + r.rows * r.cell - view.eye.y) / lat_scale);
				g_tree_rings_info += item;
			}
		}
		for (int k = 0; k < n_rings && k < 4; ++k)
		{
			const n3d::TreeRing &r = rings[k];
			sc.trr[k][0] = float(r.origin_x); sc.trr[k][1] = float(r.origin_y);
			sc.trr[k][2] = float(r.origin_x + r.cols * r.cell); sc.trr[k][3] = float(r.origin_y + r.rows * r.cell);
			sc.tra[k][0] = float(r.r_in); sc.tra[k][1] = float(r.r_out); sc.tra[k][2] = r.last ? 1.f : 0.f;
		}
	}
	sc.treeh[3] = g_trees ? 1.f : 0.f;

	g_backup = StateBackup();
	g_backup.capture(ctx);

	sc.rng[0] = float(obj_range);
	sc.rng[3] = float(bld_range);
	const bool have_rail = g_rail_frame == g_frame && g.rail_srv != nullptr;
	bool have_icons = g_icon_frame == g_frame && g.icon_srv != nullptr;
	sc.rng[1] = have_rail ? 1.f : 0.f;
	const D3D11_VIEWPORT vp = { 0, 0, float(td.Width), float(td.Height), 0, 1 };
	const FLOAT factor[4] = { 0, 0, 0, 0 };
	const UINT offset = 0;
	const double dusk = (0.04 - sun.z) / 0.14, after_dark = dusk < 0 ? 0 : (dusk > 1 ? 1 : dusk);
	TileConstants trc = {}; // for everything drawn from the track meshes
	trc.o[0] = float(g_track_mesh.ox - cam.Xc); trc.o[1] = float(g_track_mesh.oy - cam.Yc); trc.o[2] = float(ts.unit); trc.o[3] = float(1.0 / cam.s);
	trc.p[0] = float(lat_scale); trc.p[1] = float(n3d::pattern_step(9.0 * ts.unit)); trc.p[2] = 0.55f; trc.p[3] = float(after_dark);
	trc.q[0] = float(ts.vunit * lat_scale); trc.q[1] = g_track_mesh.built.rails ? 0.f : 1.f; trc.q[2] = float(n3d::pattern_step(0.25 * ts.unit)); trc.q[3] = 1.1f;
	TileConstants frc = trc;
	frc.o[0] = float(g_far_mesh.ox - cam.Xc); frc.o[1] = float(g_far_mesh.oy - cam.Yc);
	TileConstants crc = trc; // for what is placed relative to the view's centre: cars, signs, the cars' footprints
	crc.o[0] = crc.o[1] = 0;

	// ---- the trains, and what stands by the track: built first, for they throw shadows too
	LARGE_INTEGER props_t0;
	QueryPerformanceCounter(&props_t0);
	const int cars_before = g_cars_drawn;
	g_cars_drawn = 0;
	g_props_built = 0;
	g_car_verts.clear(); g_car_idx.clear(); g_car_glow.clear(); g_cars_built.clear(); g_prop_under.clear();
	// (and the cars with models of their own: a picture without trains - they were switched off, or the
	// game drew none - drew the last picture's again, where they had stood)
	g_model_inst.clear(); g_model_draws.clear();
	g_model_sent_bytes = 0; g_model_sent_count = 0;
	g_texture_sent_bytes = 0;
	textures_begin_picture();
	uint32_t car_solid = 0;
	bool cars_ready = false;
	// things are as much larger than life as the track is drawn at this zoom
	const bool modelled = ts.near_ok && ts.unit > 0;
	const bool on_model = modelled && g_region_ok && relief;
	// (stock_ready last: the lists are read when trains are first to be drawn, by a thread of their own,
	// and until it has them - a few pictures - there are no trains, as when there is nothing to read them from)
	if (g_train_models && (!g_sprite_bytes.empty() || (g_mem_trains && g_tracks_ok)) && g.vb_car != nullptr && stock_ready())
	{
		g_cars.clear();
		{
			// draw by draw, as each draw's cars are of one level
			size_t at = 0;
			static std::vector<uint16_t> draw_of;
			draw_of.clear();
			for (const SpriteChunk &ch : g_sprite_chunks)
			{
				const size_t first = g_cars.size();
				if (at + ch.bytes <= g_sprite_bytes.size())
					n3d::cars_from_sprites(g_sprite_bytes.data() + at, ch.bytes, cam.s, cam.W, cam.H, g_cars);
				for (size_t i = first; i < g_cars.size(); ++i)
					g_cars[i].group = ch.group;
				draw_of.resize(g_cars.size(), uint16_t(std::min<size_t>(&ch - g_sprite_chunks.data(), 65535)));
				at += ch.bytes;
			}
			// a train on two levels is drawn in two draws: one train again
			g_trains_joined = int(n3d::join_trains(g_cars, draw_of));
		}
		// which unit each car is (in the order the game drew them: a train's cars side by side),
		// and the model its mod brings for it, if any
		// (the lists are read: stock_ready, above. The models follow when the packs are read, and each goes
		// to the card when a car is first to be drawn with it: send_model, below)
		if (g.vs_model != nullptr && !g.model_bufs_made && !g_vmodels.empty())
			make_model_buffers();
		if (g_car_pictures.size() > 4096)
			g_car_pictures.clear();
		if (g_car_picture_guesses.size() > 4096)
			g_car_picture_guesses.clear();
		g_stock.identify(g_cars, g_car_pictures, &g_car_picture_guesses, &g_pic_shared);
		// every train, from the game's memory: matched to those on screen, the rest laid on the track
		mt_read_frame();
		if (g_mem_trains && cam.locked)
			mt_match_and_lay(cam, lat_scale, std::max(4000.0 * lat_scale, 6.0 * std::max(cam.W, cam.H) / cam.s), g_cars);
		keep_units(cam, lat_scale);
		g_cars_known = g_cars_modelled = 0;
		const bool own_models = g_vehicle_models && g.model_bufs_made && g.vs_model != nullptr && g.vb_model_inst != nullptr;
		// (N3D_TEST_MODEL: the one model every car is drawn with; of several, the one whose turn it is)
		int32_t test_model = g_test_model;
		if (own_models && !g_test_tour.empty())
		{
			static uint64_t each = 0;
			double said = 0;
			if (each == 0)
				each = env_number(L"N3D_TEST_MODEL_PICTURES", said) && said >= 1 ? uint64_t(said) : 60;
			test_model = g_test_tour[size_t(std::min<uint64_t>(g_test_tour_pictures++ / each, g_test_tour.size() - 1))];
		}
		for (n3d::Car &c : g_cars)
		{
			g_cars_known += c.unit >= 0 ? 1 : 0;
			c.model = -1;
			const int32_t m = !own_models ? -1 : (test_model >= 0 ? test_model : (c.unit >= 0 && size_t(c.unit) < g_unit_model.size() ? g_unit_model[size_t(c.unit)] : -1));
			if (m >= 0 && size_t(m) < g_vmodels.size() && size_t(m) * 3 + 2 < g.model_bufs.size())
			{
				// (only if the card holds a level it can be drawn with; a model no car was drawn with yet is
				// sent now, if this picture has room for it: until it is, the car keeps the generic one. A
				// model with textures is sent when those are on the card, so that it is not seen without them
				// first; one that is there already - the mods were read again, and its textures are sent anew -
				// is drawn in its plain colours meanwhile, and so is one that has waited long for them)
				if (settle_model_textures(dev, size_t(m)) || g.model_sent[size_t(m)] != 0)
					send_model(dev, size_t(m));
				bool resident = false;
				for (int l = 0; l < (*g_vmodels[size_t(m)]).lod_count && l < 3; ++l)
				{
					const auto &mb = g.model_bufs[size_t(m) * 3 + size_t(l)];
					resident = resident || (mb.vb != nullptr && mb.ib != nullptr && mb.count > 0);
				}
				if (resident)
					c.model = m;
				else
					c.why = n3d::car_why::not_on_card;
			}
			else if (c.unit >= 0)
				c.why = n3d::car_why::no_model;
			else if (c.why == n3d::car_why::modelled)
				c.why = c.span == 0 ? n3d::car_why::hash_unknown : (g_stock.units_of_span(c.span).empty() ? n3d::car_why::no_unit_of_length : n3d::car_why::length_shared);
			if (c.model >= 0)
				c.why = n3d::car_why::modelled;
			g_cars_modelled += c.model >= 0 ? 1 : 0;
		}
		if (g_model_sent_count == 0 && g.models_on_card != g.models_said)
		{
			// (once the models wanted so far are all sent, not a line for each)
			g.models_said = g.models_on_card;
			logf("vehicle models: %d of %zu models on the card (%.1f MB): each is sent when a car is first drawn with it", g.models_on_card, g_vmodels.size(), double(g.model_card_bytes) / 1048576.0);
		}
		// for the log: the units on screen, most first, and the lengths of the cars no unit was found for
		if (g_frame % 30 == 0)
		{
			std::unordered_map<int64_t, int> seen;
			for (const n3d::Car &c : g_cars)
				++seen[c.unit >= 0 ? int64_t(c.unit) : -1 - int64_t(c.span)];
			std::vector<std::pair<int, int64_t>> order;
			for (const auto &kv : seen)
				order.push_back({ kv.second, kv.first });
			std::sort(order.begin(), order.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
			g_units_seen.clear();
			for (size_t k = 0; k < order.size() && k < 10; ++k)
			{
				char item[160];
				const int64_t key = order[k].second;
				if (key >= 0)
				{
					const n3d::RollingUnit &u = g_stock.units[size_t(key)];
					snprintf(item, sizeof(item), "%s%s/%s x%d%s", g_units_seen.empty() ? "" : ", ", u.mod.empty() ? "game" : u.mod.c_str(), u.id.c_str(), order[k].first,
						size_t(key) < g_unit_model.size() && g_unit_model[size_t(key)] >= 0 ? " (has a model)" : "");
				}
				else if (key == -1)
					snprintf(item, sizeof(item), "%sunresolved (laid from their records, off the game's picture; their hashes not learnt) x%d", g_units_seen.empty() ? "" : ", ", order[k].first);
				else
					snprintf(item, sizeof(item), "%sunresolved (sprite span %u, %zu catalogue candidates) x%d", g_units_seen.empty() ? "" : ", ",
						unsigned(-1 - key), g_stock.units_of_span(uint16_t(-1 - key)).size(), order[k].first);
				g_units_seen += item;
			}
		}
		// a car stands on the rails of the track under it, and is as much larger than life as that track is drawn
		const double car_half = modelled ? 0.6 * ts.unit : 1.55 * lat_scale, car_height = modelled ? 1.46 * ts.vunit : 3.8;
		// A car is where the game drew it, on the track of the level the game drew it with: each
		// bogie on the rail, so the car tilts with the grade, and its middle on the centre line.
		const auto place = [&](const n3d::Car &c, float &lift, float &slope, float &sx, float &sy) {
			lift = slope = sx = sy = 0;
			if (c.group == 0)
				return false; // drawn with the tunnels
			if (!on_model)
				return true;
			const double la = std::sqrt(double(c.ax) * c.ax + double(c.ay) * c.ay);
			if (la < 0.5)
				return true;
			const double dx = c.ax / la, dy = c.ay / la, bogie = 0.56 * la, reach = 9.0 * lat_scale;
			const double X = cam.Xc + c.cx, Y = cam.Yc + c.cy;
			int want = c.group == 2 ? 2 : (c.group == 1 ? 0 : -1);
			n3d::TrackGraph::Spot front = g_region.locate(X + dx * bogie, Y + dy * bogie, reach, want, dx, dy), back = g_region.locate(X - dx * bogie, Y - dy * bogie, reach, want, dx, dy);
			if ((!front.found || !back.found) && want >= 0)
			{
				// a car half over the end of a viaduct, or the levels were told apart wrongly: whatever track is there
				want = -1;
				front = g_region.locate(X + dx * bogie, Y + dy * bogie, reach, want, dx, dy);
				back = g_region.locate(X - dx * bogie, Y - dy * bogie, reach, want, dx, dy);
			}
			if (!front.found && !back.found)
				return true; // no track known here (not read yet): on the ground where the game drew it
			if (!front.found) front = back;
			if (!back.found) back = front;
			if (c.group == 255 && front.kind == 1 && back.kind == 1)
				return false;
			const auto top = [&](const n3d::TrackGraph::Spot &sp) {
				// the top of the rail above the track's own height
				const double rail = sp.kind == 2 || (sp.kind == 0 && g_track_mesh.built.beds) ? double(n3d::kRailTop) * ts.vunit : 0.0;
				return double(sp.height) + rail;
			};
			const double zf = top(front), zb = top(back), ground = (double(front.ground) + double(back.ground)) * 0.5;
			lift = float((zf + zb) * 0.5 - ground);
			slope = float((zf - zb) / (2.0 * bogie));
			const double mx = (front.x + back.x) * 0.5 - X, my = (front.y + back.y) * 0.5 - Y;
			// sideways only: along the track the car is where the game says
			const double side = -mx * dy + my * dx, limit = 3.0 * lat_scale;
			const double shift = side < -limit ? -limit : (side > limit ? limit : side);
			sx = float(-dy * shift); sy = float(dx * shift);
			return true;
		};
		// the nearest to the middle of the view first, should there be more than can be modelled
		if (g_cars.size() > kDrawCars)
			std::sort(g_cars.begin(), g_cars.end(), [](const n3d::Car &p, const n3d::Car &q) { return p.cx * p.cx + p.cy * p.cy < q.cx * q.cx + q.cy * q.cy; });
		follow_cars(cam, lat_scale, on_model);
		avatar_after_cars(cam, lat_scale, glide_x, glide_y, ts, place);
		// (riding in the first person, the car it is in is not drawn: the eye would be inside its walls)
		const auto place_shown = [&](const n3d::Car &c, float &lift, float &slope, float &sx, float &sy) {
			if (g_av.riding && !third_person() && g_av.ride_index >= 0 && size_t(g_av.ride_index) < g_cars.size() && &c == &g_cars[size_t(g_av.ride_index)])
				return false;
			return place(c, lift, slope, sx, sy);
		};
		// (a car goes without its generic body only when its own model will be drawn: a model of no length, or
		// with no level of detail on the card, keeps the generic one, else it would be drawn by neither)
		// And only while the picture has triangles left for its model (n3d::ModelBudget): four hundred cars
		// of a model as heavy as one may be are a thousand million triangles, and the card is lost over them.
		const auto levels_on_card = [&](int32_t model, const n3d::VehicleModel &vm) {
			unsigned resident = 0;
			for (int l = 0; l < vm.lod_count && l < 3 && size_t(model) * 3 + size_t(l) < g.model_bufs.size(); ++l)
			{
				const auto &mb = g.model_bufs[size_t(model) * 3 + size_t(l)];
				if (mb.vb && mb.ib && mb.count > 0) resident |= 1u << l;
			}
			return resident;
		};
		{
			n3d::ModelBudget room;
			int turned_away = 0;
			for (n3d::Car &c : g_cars)
			{
				if (c.model < 0)
					continue;
				if (size_t(c.model) >= g_vmodels.size())
				{
					c.model = -1; // (never: no car is given a model the library has not)
					continue;
				}
				const n3d::VehicleModel &vm = (*g_vmodels[size_t(c.model)]);
				const unsigned resident = levels_on_card(c.model, vm);
				if (vm.length_m <= 0 || resident == 0 || c.ax * c.ax + c.ay * c.ay < 1e-6f)
				{
					c.model = -1;
					c.why = n3d::car_why::not_on_card;
				}
				else if (!room.admit(vm, resident))
				{
					c.model = -1;
					c.why = n3d::car_why::not_drawn;
					++turned_away;
				}
			}
			static unsigned said_heavy = 0;
			if (turned_away > 0)
				health_gpu_issue(2, "limit", "limit_frame_triangles", nullptr, "cars keep the generic model: the models in view have more triangles than a picture may draw (" + std::to_string(n3d::kModelFrameTriangles) + ")", turned_away);
			if (turned_away > 0 && (++said_heavy <= 3 || said_heavy % 600 == 0))
				logf("vehicle models: %d cars keep the generic model: the models in view have more triangles than a picture may draw (%llu)", turned_away, (unsigned long long)n3d::kModelFrameTriangles);
		}
		g_car_placed.clear();
		g_cars_drawn = int(n3d::build_car_mesh(g_cars, lat_scale, car_half, car_height, place_shown, g_car_verts, g_car_idx, g_car_glow, kDrawCars, &g_cars_built, &g_car_placed));
		// The cars with models of their own: one instance each, grouped by model and level of
		// detail. A model faces where its unit's front is (trains.h, Car::front_at_a), is as long
		// as the game's sprite, and as much larger than life across and up as the generic cars
		// are at this zoom; its doors open on the sides the generic car's would.
		g_model_inst.clear();
		g_model_draws.clear();
		if (!g_car_placed.empty())
		{
			const double kw = car_half / (1.55 * lat_scale), kh = car_height / 3.8;
			std::vector<std::pair<uint32_t, n3d::ModelInstance>> list;
			list.reserve(g_car_placed.size());
			// the picture's triangles among the cars placed: each is sure of its cheapest level (they all
			// had room for that above, with the cars not placed), and has the level asked for while there is room
			n3d::ModelBudget budget;
			for (const n3d::CarPlacement &pl : g_car_placed)
				if (pl.car < g_cars.size() && g_cars[pl.car].model >= 0 && size_t(g_cars[pl.car].model) < g_vmodels.size())
					budget.admit((*g_vmodels[size_t(g_cars[pl.car].model)]), levels_on_card(g_cars[pl.car].model, (*g_vmodels[size_t(g_cars[pl.car].model)])));
			for (const n3d::CarPlacement &pl : g_car_placed)
			{
				if (pl.car >= g_cars.size() || g_cars[pl.car].model < 0 || size_t(g_cars[pl.car].model) >= g_vmodels.size())
					continue;
				const n3d::Car &c = g_cars[pl.car];
				const n3d::VehicleModel &vm = (*g_vmodels[size_t(c.model)]);
				const float la = std::sqrt(c.ax * c.ax + c.ay * c.ay);
				if (la < 1e-3f || vm.length_m <= 0)
					continue;
				const float fs = c.front_at_a ? 1.f : -1.f, fx = c.ax / la * fs, fy = c.ay / la * fs;
				// how far off it is, in lengths of itself: the finest level close by, the coarsest far off
				const double ex = double(pl.ox) - view.eye.x, ey = double(pl.oy) - view.eye.y, ez = view.eye.z;
				const double lengths = std::sqrt(ex * ex + ey * ey + ez * ez) / (2.0 * la);
				int lod = lengths < 10.0 ? 0 : (lengths < 35.0 ? 1 : 2);
				const unsigned resident = levels_on_card(c.model, vm);
				lod = budget.level(vm, resident, n3d::resident_model_lod(resident, lod));
				if (lod < 0) continue;
				n3d::ModelInstance in = {};
				in.o[0] = pl.ox; in.o[1] = pl.oy; in.o[2] = pl.lift; in.o[3] = pl.slope * fs;
				in.f[0] = fx; in.f[1] = fy; in.f[2] = fy; in.f[3] = -fx; // its front, and its right
				in.s[0] = float(2.0 * la / vm.length_m); in.s[1] = float(lat_scale * kw); in.s[2] = float(kh);
				// its doors: the car's sides seen along +a, turned to the model's own left and right
				const float dl = float(c.door_l) / 255.f, dr = float(c.door_r) / 255.f;
				in.d[0] = c.front_at_a ? dl : dr; in.d[1] = c.front_at_a ? dr : dl;
				list.push_back({ uint32_t(c.model) * 3u + uint32_t(lod), in });
			}
			std::stable_sort(list.begin(), list.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
			for (size_t i = 0; i < list.size() && i < kDrawCars; ++i)
			{
				if (g_model_draws.empty() || g_model_draws.back().buffers != list[i].first)
					g_model_draws.push_back({ list[i].first, uint32_t(i), 0 });
				++g_model_draws.back().count;
				g_model_inst.push_back(list[i].second);
			}
			D3D11_MAPPED_SUBRESOURCE im = {};
			if (g_model_inst.empty())
				g_model_draws.clear();
			else if (FAILED(ctx->Map(g.vb_model_inst, 0, D3D11_MAP_WRITE_DISCARD, 0, &im)))
			{
				// Custom cars were omitted from the generic mesh. If their instance
				// upload fails, rebuild the fallback now instead of leaving invisible cars.
				g_model_draws.clear();
				g_model_inst.clear();
				for (n3d::Car &c : g_cars) c.model = -1;
				g_car_placed.clear();
				g_car_verts.clear(); g_car_idx.clear(); g_car_glow.clear(); g_cars_built.clear();
				g_cars_modelled = 0;
				g_cars_drawn = int(n3d::build_car_mesh(g_cars, lat_scale, car_half, car_height, place_shown, g_car_verts, g_car_idx, g_car_glow, kDrawCars, &g_cars_built, &g_car_placed));
				static unsigned upload_failures = 0;
				if (++upload_failures <= 3 || upload_failures % 300 == 0)
					logf("vehicle models: instance upload failed; generic cars retained (%u failures)", upload_failures);
			}
			else
			{
				memcpy(im.pData, g_model_inst.data(), g_model_inst.size() * sizeof(n3d::ModelInstance));
				ctx->Unmap(g.vb_model_inst, 0);
			}
		}
		// why the cars that have no model of their own have none (for the log, every half second)
		if (own_models)
		{
			std::vector<uint8_t> placed(g_cars.size(), 0);
			for (const n3d::CarPlacement &pl : g_car_placed)
				if (pl.car < placed.size())
					placed[pl.car] = 1;
			for (size_t i = 0; i < g_cars.size(); ++i)
				if (g_cars[i].model >= 0 && !placed[i])
					g_cars[i].why = n3d::car_why::not_drawn;
			if (g_frame % 30 == 0)
				car_why_summary(cam, lat_scale);
		}
		else if (g_frame % 30 == 0)
			g_why_summary = "the vehicles' own models are off, or not on the card";
		if (cars_before == 0 && g_cars_drawn > 0 && g_cars_logged++ < 3)
			logf("trains: %zu cars read from the game's sprites, %d modelled (the rest are in tunnels)", g_cars.size(), g_cars_drawn);
	}
	else
	{
		// No cars this frame (the trains are off, or there is nothing to read them from): none are followed
		// (their sounds stop), and a figure riding one loses its car and gets off; R still works
		g_cars.clear();
		g_followed.clear();
		avatar_after_cars(cam, lat_scale, glide_x, glide_y, ts, [](const n3d::Car &, float &, float &, float &, float &) { return false; });
	}
	if (g_props_on && !g_props.empty() && g.vb_car != nullptr && g_icon_art_srv != nullptr)
	{
		const double real = 2.6 * lat_scale;
		const float ku = float(modelled ? ts.unit / 2.6 : lat_scale), kv = float(modelled ? ts.vunit / 2.6 : 1.0);
		const float half_track = float(modelled ? 1.32 * ts.unit : 1.32 * real);
		if (g_prop_places_gen != g_region_gen || g_prop_places.size() > 30000)
		{
			g_prop_places.clear();
			g_prop_places_gen = g_region_gen;
		}
		const auto where = [&](const n3d::Prop &pr, float &x, float &y, float &lift, float &tx, float &ty, float &side) -> int {
			if (!on_model)
				return 0;
			// The track the icon was drawn for: the nearest, within a couple of icons' width. An icon
			// stays where it is, so that is looked up once for the track's model of the moment.
			const double wx = cam.Xc + double(pr.x), wy = cam.Yc + double(pr.y);
			const uint64_t key = (uint64_t(uint32_t(int64_t(std::floor(wx * 4.0)))) << 32) ^ uint64_t(uint32_t(int64_t(std::floor(wy * 4.0)))) ^ (uint64_t(pr.layer) << 50) ^ (uint64_t(int(std::log2(std::max(pr.size, 1e-3f)) * 4.0f) & 63) << 44);
			n3d::TrackGraph::Spot sp;
			const auto known = g_prop_places.find(key);
			if (known != g_prop_places.end())
			{
				sp = known->second;
				++g_prop_places_used;
			}
			else
			{
				sp = g_region.locate(wx, wy, 2.2 * double(pr.size) + 6.0 * lat_scale, -1);
				g_prop_places.emplace(key, sp);
			}
			if (!sp.found)
				return 0;
			if (sp.kind == 1)
			{
				// in a tunnel: down there with its track, not on the ground above it
				x = float(sp.x - cam.Xc); y = float(sp.y - cam.Yc);
				tx = sp.tx; ty = sp.ty;
				lift = float(double(sp.height) - double(sp.ground));
				const float along = pr.dx * sp.tx + pr.dy * sp.ty, sgn = along >= 0 ? 1.f : -1.f;
				const float off = (pr.x - x) * -(sp.ty * sgn) + (pr.y - y) * (sp.tx * sgn);
				side = std::fabs(off) < 0.15f * pr.size ? -1.f : (off >= 0 ? 1.f : -1.f);
				return lift < -1.0f ? 2 : 1;
			}
			x = float(sp.x - cam.Xc); y = float(sp.y - cam.Yc);
			tx = sp.tx; ty = sp.ty;
			const double rail = sp.kind == 2 ? double(n3d::kDeckLift) * ts.vunit : (g_track_mesh.built.beds ? 0.17 * ts.vunit : 0.0);
			lift = float(double(sp.height) + rail - double(sp.ground));
			// which side of the track the icon lies on, seen along the way the icon points
			const float along = pr.dx * sp.tx + pr.dy * sp.ty, sgn = along >= 0 ? 1.f : -1.f;
			const float dxn = sp.tx * sgn, dyn = sp.ty * sgn;
			const float off = (pr.x - x) * -dyn + (pr.y - y) * dxn;
			side = off >= 0 ? 1.f : -1.f;
			// a signal whose icon sits right on the track stands to the right of the trains it speaks to
			if (std::fabs(off) < 0.15f * pr.size)
				side = -1.f;
			return 1;
		};
		n3d::dedupe_props(g_props);
		if (g_props.size() > kDrawProps)
			std::sort(g_props.begin(), g_props.end(), [](const n3d::Prop &p, const n3d::Prop &q) { return p.x * p.x + p.y * p.y < q.x * q.x + q.y * q.y; });
		signal_aspects(cam, lat_scale, on_model, g_train_models && !g_sprite_bytes.empty());
		g_props_built = int(n3d::build_prop_mesh(g_props, ku, kv, half_track, where, g_car_verts, g_car_idx, kDrawProps, &g_prop_under));
	}
	car_solid = uint32_t(g_car_idx.size());
	{
		const uint32_t base = uint32_t(g_car_verts.size());
		g_car_verts.insert(g_car_verts.end(), g_car_glow.begin(), g_car_glow.end());
		for (uint32_t i = 0; i + 4 <= uint32_t(g_car_glow.size()); i += 4)
			g_car_idx.insert(g_car_idx.end(), { base + i, base + i + 1, base + i + 2, base + i + 2, base + i + 1, base + i + 3 });
	}
	// what stands in tunnels comes last: it is drawn on its own, through the ground
	const uint32_t under_first = uint32_t(g_car_idx.size());
	g_car_idx.insert(g_car_idx.end(), g_prop_under.begin(), g_prop_under.end());
	const uint32_t under_count = uint32_t(g_prop_under.size());
	g_props_under = int(under_count);
	if (!g_car_idx.empty() && g_car_verts.size() <= kCarBufferVertices && g_car_idx.size() <= kCarBufferIndices)
	{
		D3D11_MAPPED_SUBRESOURCE vm = {}, im = {};
		if (SUCCEEDED(ctx->Map(g.vb_car, 0, D3D11_MAP_WRITE_DISCARD, 0, &vm)))
		{
			memcpy(vm.pData, g_car_verts.data(), g_car_verts.size() * sizeof(n3d::CarVertex));
			ctx->Unmap(g.vb_car, 0);
			if (SUCCEEDED(ctx->Map(g.ib_car, 0, D3D11_MAP_WRITE_DISCARD, 0, &im)))
			{
				memcpy(im.pData, g_car_idx.data(), g_car_idx.size() * sizeof(uint32_t));
				ctx->Unmap(g.ib_car, 0);
				cars_ready = true;
			}
		}
	}
	if (!cars_ready)
	{
		g_cars_drawn = 0;
		g_props_built = 0;
		g_cars_built.clear();
	}
	{
		LARGE_INTEGER props_t1;
		QueryPerformanceCounter(&props_t1);
		g_c_props.ticks += props_t1.QuadPart - props_t0.QuadPart;
	}

	// ---- the icons that now stand as models are wiped off the flat icon layer
	g_icons_erased = 0;
	if (have_icons && g_props_built > 0 && g.icon_rtv != nullptr)
	{
		g_nverts = 0;
		const size_t n = std::min(g_props.size(), size_t(g_props_built));
		for (size_t k = 0; k < n && g_nverts + 6 <= kMaxVerts; ++k)
		{
			const n3d::Prop &pr = g_props[k];
			float q[4][2];
			for (int c = 0; c < 4; ++c)
			{
				// a little larger than the icon: its edge is soft
				const float wx = pr.x + (pr.quad[c * 2] - pr.x) * 1.25f, wy = pr.y + (pr.quad[c * 2 + 1] - pr.y) * 1.25f;
				q[c][0] = float(double(wx) * cam.s * 2.0 / cam.W); q[c][1] = float(double(wy) * cam.s * 2.0 / cam.H);
			}
			Vertex *v = g_verts + g_nverts;
			v[0] = { q[0][0], q[0][1], 0 }; v[1] = { q[1][0], q[1][1], 0 }; v[2] = { q[2][0], q[2][1], 0 };
			v[3] = { q[2][0], q[2][1], 0 }; v[4] = { q[1][0], q[1][1], 0 }; v[5] = { q[3][0], q[3][1], 0 };
			g_nverts += 6;
			++g_icons_erased;
		}
		ctx->OMSetRenderTargets(1, &g.icon_rtv, nullptr);
		ctx->RSSetViewports(1, &vp);
		draw_markers(ctx); // plain triangles, written as they are: nothing, where an icon was
		if (td.SampleDesc.Count > 1)
			ctx->ResolveSubresource(g.icon_tex, 0, g.icon_ms, 0, g.sfmt);
		else
			ctx->CopyResource(g.icon_tex, g.icon_ms);
	}
	sc.rng[2] = have_icons ? 1.f : 0.f;
	// the label pass of the frame before, placed by the view it was drawn for
	const bool have_labels = g_labels_on && g.label_srv != nullptr && g_label_ready + 1 == g_frame && g_label_cam.valid && g_label_cam.s > 0 && g_label_cam.locked == cam.locked;
	if (have_labels)
	{
		const bool placed = cam.locked && g_label_cam.locked;
		sc.lab[0] = placed ? float(cam.Xc - g_label_cam.Xc) : 0.f;
		sc.lab[1] = placed ? float(cam.Yc - g_label_cam.Yc) : 0.f;
		sc.lab[2] = float(g_label_cam.s / g_label_cam.W);
		sc.lab[3] = float(g_label_cam.s / g_label_cam.H);
	}
	// labels standing upright, where they were found: unless the layer holds the track tools' drawings
	const bool upright = have_labels && g_labels_upright && cam.locked && g.vs_label != nullptr;
	if (upright)
		label_readback(dev, ctx, td);
	const bool labels_stand = upright && !g_labels_tool;
	sc.lbl[0] = float(view.dist);
	sc.lbl[1] = labels_stand ? 1.f : 0.f;
	sc.lbl[2] = float(td.Width); sc.lbl[3] = float(td.Height);
	// the look: seen straight down (where 3D turns into the game's 2D picture) it fades to the map as it is
	{
		const double plain = sc.gnd2[2];
		sc.look[0] = float((ground ? g_realism : 0.0) * (1.0 - plain));
		sc.look[1] = float(g_grading * (1.0 - plain));
		sc.look[2] = float(0.55 * g_grading * (1.0 - plain));
		sc.look[3] = 0.32f;
	}
	build_markers(cam, &view);

	// ---- where the game's flat railway is not to show: along every track that has a model, and under every car that has one
	UINT car_strips = 0;
	if (cars_ready && !g_cars_built.empty() && g.vb_car_mask != nullptr)
	{
		D3D11_MAPPED_SUBRESOURCE mm = {};
		if (SUCCEEDED(ctx->Map(g.vb_car_mask, 0, D3D11_MAP_WRITE_DISCARD, 0, &mm)))
		{
			n3d::MaskVertex *mv = static_cast<n3d::MaskVertex *>(mm.pData);
			for (const n3d::Car &c : g_cars_built)
			{
				if (car_strips >= kDrawCars)
					break;
				const float lb = std::sqrt(c.bx * c.bx + c.by * c.by);
				if (lb < 1e-3f)
					continue;
				const float px = c.bx / lb, py = c.by / lb;
				// a little longer than the car: the sprite has its couplers
				const float ax = c.cx - c.ax * 1.06f, ay = c.cy - c.ay * 1.06f, bx = c.cx + c.ax * 1.06f, by = c.cy + c.ay * 1.06f;
				const n3d::MaskVertex q[4] = { { ax, ay, px, py, -1, 0.30f }, { ax, ay, px, py, 1, 0.30f }, { bx, by, px, py, -1, 0.30f }, { bx, by, px, py, 1, 0.30f } };
				mv[0] = q[0]; mv[1] = q[1]; mv[2] = q[2]; mv[3] = q[2]; mv[4] = q[1]; mv[5] = q[3];
				mv += 6;
				++car_strips;
			}
			ctx->Unmap(g.vb_car_mask, 0);
		}
	}
	const bool track_mask = have_tracks && g.mask_idx > 0;
	if ((track_mask || car_strips > 0) && g.mask_rtv != nullptr)
	{
		const double painted = 0.5 * n3d::painted_width_px(cam.s) * 2.0 + 3.0; // a track as painted, the teeth or dashes along its border included: they nearly double it
		sc.trk[0] = float(painted + 16.0); sc.trk[1] = float(painted); sc.trk[2] = float(cam.W); sc.trk[3] = float(cam.H);
	}

	grab_world(ctx, tex, td, fmt);
	// the mask pass and the stamping of remembered imagery need the scene's constants; where the
	// remembered patches lie is only known after the stamping, so the constants are sent again then
	ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
	if (sc.trk[0] > 0)
	{
		const D3D11_VIEWPORT mvp = { 0, 0, float(g.mask_w), float(g.mask_h), 0, 1 };
		const UINT mstride = sizeof(n3d::MaskVertex);
		ctx->OMSetRenderTargets(1, &g.mask_rtv, g.mask_dsv);
		ctx->ClearRenderTargetView(g.mask_rtv, factor);
		ctx->ClearDepthStencilView(g.mask_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
		ctx->RSSetViewports(1, &mvp);
		ctx->RSSetState(g.rs);
		ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_on, 0); // of overlapping strips the nearest centre line wins
		ctx->GSSetShader(nullptr, nullptr, 0);
		ctx->VSSetConstantBuffers(0, 1, &g.cb_scene);
		ctx->VSSetConstantBuffers(1, 1, &g.cb_tile);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->IASetInputLayout(g.il_mask);
		ctx->VSSetShader(g.vs_mask, nullptr, 0);
		ctx->PSSetShader(g.ps_mask, nullptr, 0);
		if (track_mask)
		{
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
			ctx->IASetVertexBuffers(0, 1, &g.vb_mask, &mstride, &offset);
			ctx->IASetIndexBuffer(g.ib_mask, DXGI_FORMAT_R32_UINT, 0);
			ctx->DrawIndexed(g.mask_idx, 0, 0);
		}
		if (car_strips > 0)
		{
			// a car's footprint takes the place of the strip of the track it stands on (the shader
			// draws it a little nearer than a strip), and of no other track's
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &crc, 0, 0);
			ctx->IASetVertexBuffers(0, 1, &g.vb_car_mask, &mstride, &offset);
			ctx->Draw(car_strips * 6, 0);
		}
		ID3D11RenderTargetView *no_target = nullptr;
		ctx->OMSetRenderTargets(1, &no_target, nullptr);
	}
	// The world's track mask: the model's strips from straight above, over the range of the models,
	// on a grid fixed to the world (so what makes room for a track does not crawl as the view moves).
	if (track_mask && g.wmask_rtv != nullptr && g.vs_mask_world != nullptr)
	{
		// (about the eye, at most 4 km: further off a texel would be wider than a track bed)
		const double R = std::min(obj_range * 1.05, 4000.0 * lat_scale), texel = 2.0 * R / double(kWorldMaskSize);
		const double mx = cam.Xc + view.eye.x + view.fwd.x / std::max(std::hypot(view.fwd.x, view.fwd.y), 1e-6) * 0.6 * R * std::min(1.0, std::hypot(view.fwd.x, view.fwd.y) * 3.0);
		const double my = cam.Yc + view.eye.y + view.fwd.y / std::max(std::hypot(view.fwd.x, view.fwd.y), 1e-6) * 0.6 * R * std::min(1.0, std::hypot(view.fwd.x, view.fwd.y) * 3.0);
		sc.wmk[0] = float(std::round(mx / texel) * texel - cam.Xc);
		sc.wmk[1] = float(std::round(my / texel) * texel - cam.Yc);
		sc.wmk[2] = float(1.0 / R);
		sc.wmk[3] = g_test_debug_wmask ? 2.f : 1.f;
		ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
		const D3D11_VIEWPORT wvp = { 0, 0, float(kWorldMaskSize), float(kWorldMaskSize), 0, 1 };
		const UINT mstride = sizeof(n3d::MaskVertex);
		ctx->OMSetRenderTargets(1, &g.wmask_rtv, g.wmask_dsv);
		ctx->ClearRenderTargetView(g.wmask_rtv, factor);
		ctx->ClearDepthStencilView(g.wmask_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
		ctx->RSSetViewports(1, &wvp);
		ctx->RSSetState(g.rs);
		ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_on, 0);
		ctx->GSSetShader(nullptr, nullptr, 0);
		ctx->VSSetConstantBuffers(0, 1, &g.cb_scene);
		ctx->VSSetConstantBuffers(1, 1, &g.cb_tile);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->IASetInputLayout(g.il_mask);
		ctx->VSSetShader(g.vs_mask_world, nullptr, 0);
		ctx->PSSetShader(g.ps_mask_world, nullptr, 0);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
		ctx->IASetVertexBuffers(0, 1, &g.vb_mask, &mstride, &offset);
		ctx->IASetIndexBuffer(g.ib_mask, DXGI_FORMAT_R32_UINT, 0);
		ctx->DrawIndexed(g.mask_idx, 0, 0);
		ID3D11RenderTargetView *no_target = nullptr;
		ctx->OMSetRenderTargets(1, &no_target, nullptr);
		if (g.wnear_rtv != nullptr)
		{
			// where anything of the railway stands, coarsely: buildings far from it look no further
			const D3D11_VIEWPORT nvp = { 0, 0, float(kWorldMaskSize / 8), float(kWorldMaskSize / 8), 0, 1 };
			ctx->OMSetRenderTargets(1, &g.wnear_rtv, nullptr);
			ctx->RSSetViewports(1, &nvp);
			ctx->OMSetDepthStencilState(g.dss_off, 0);
			ctx->IASetInputLayout(nullptr);
			ctx->VSSetShader(g.vs_full, nullptr, 0);
			ctx->PSSetShader(g.ps_wnear, nullptr, 0);
			ctx->PSSetShaderResources(19, 1, &g.wmask_srv);
			ctx->Draw(3, 0);
			ID3D11ShaderResourceView *none = nullptr;
			ctx->PSSetShaderResources(19, 1, &none);
			ctx->OMSetRenderTargets(1, &no_target, nullptr);
			sc.wmk[3] = g_test_debug_wmask ? 2.f : 1.5f; // (1.5: the coarse map is there too)
			ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
		}
	}
	// a Minecraft shader pack draws the world this frame (pack_ready: opened the first time)
	const bool use_pack = pack_ready(dev, td);
	// the tree field: each ring's cells worked out once (where the tree stands, its size, kind, colour)
	TileConstants ring_c[kTreeLevels + 1] = {};
	int tree_instances = 0;
	if (sc.tree[1] > 0.5)
	{
		for (int k = 0; k < n_rings; ++k)
		{
			const n3d::TreeRing &r = rings[k];
			TileConstants &c = ring_c[k];
			c.o[0] = float(r.origin_x); c.o[1] = float(r.origin_y); c.o[2] = float(r.cell); c.o[3] = float(k * kTreeField);
			c.p[0] = r.hash_x; c.p[1] = r.hash_y; c.p[2] = float(r.level); c.p[3] = r.period;
			c.q[0] = float(r.r_in); c.q[1] = float(r.r_out); c.q[2] = float(r.cols); c.q[3] = r.last ? 1.f : 0.f;
		}
	}
	const bool mem = cam.locked && !ground && ensure_memory(dev);
	if (mem)
	{
		if (g_map_skipped_at != g_frame) // (nothing of the map to remember in a picture without it)
			update_memory(ctx, cam, true, sc.trk[0] > 0 ? g.mask_srv : nullptr, have_rail ? g.rail_srv : nullptr);
		for (int l = 0; l < kMemLevels; ++l)
		{
			const n3d::MemoryRegion &r = g.mem[l].region;
			sc.mem[l][0] = float(r.Xa - cam.Xc); sc.mem[l][1] = float(r.Ya - cam.Yc); sc.mem[l][2] = float(1.0 / r.L); sc.mem[l][3] = 1;
		}
	}

	ID3D11ShaderResourceView *null_srvs[kSrvSlots] = {};
	ID3D11SamplerState *samplers[kSamplerSlots] = { g.sampler, g.sampler_mem, g.sampler_noise, g.sampler_height, g.sampler_shadow, g.sampler_mat };
	// what the vertex shaders look things up in: the image, what is remembered around it, ground heights, the mask, the railway layer
	ID3D11ShaderResourceView *vs_srvs[kSrvSlots] = { g.world_srv, mem ? g.mem[0].srv[g.mem[0].cur] : nullptr, nullptr, nullptr, g.noise_srv, g.height_srv, g.slab_srv,
		sc.trk[0] > 0 ? g.mask_srv : nullptr, have_rail ? g.rail_srv : nullptr };
	if (ground)
	{
		vs_srvs[16] = g.gnd_page_srv; vs_srvs[17] = g.gnd_tex_srv; vs_srvs[18] = g.gnd_hgt_srv;
	}
	if (sc.wmk[3] > 0)
	{
		vs_srvs[19] = g.wmask_srv;
		vs_srvs[26] = g.wnear_srv;
	}
	ctx->GSSetShader(nullptr, nullptr, 0);
	ctx->VSSetConstantBuffers(0, 1, &g.cb_scene);
	ctx->VSSetConstantBuffers(1, 1, &g.cb_tile);
	ctx->PSSetConstantBuffers(0, 1, &g.cb_scene);
	ctx->PSSetConstantBuffers(1, 1, &g.cb_tile);
	ctx->PSSetSamplers(0, kSamplerSlots, samplers);
	ctx->VSSetSamplers(0, kSamplerSlots, samplers);
	ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
	// ---- the land as buildings and roads leave it (ground_edit): their footprints and strips from
	// above, then for every texel the nearest of them. Kept while the view stays well inside it and
	// what is drawn stays the same.
	sc.ted[3] = 0.f;
	if (ground && g_level_land && g.tedit_rtv[0] != nullptr && !g_tile_draws.empty() && g_building_rise > 0.01 && cam.locked)
	{
		// within 4 km of the view's middle at most: further out its texels would be wider than a house
		// (fine near the view's middle, where it is seen: no wider than 4 km, no narrower than 800 m).
		// Sized by how far the eye is from what it looks at, not by how far the models reach (that is
		// now as far as the eye sees: its texels would be 4 m wide at the eye's feet).
		const double R = std::clamp(3.0 * view.dist, 800.0 * lat_scale, 4000.0 * lat_scale);
		uint64_t hs = 1469598103934665603ull;
		for (const TileDraw &d : g_tile_draws)
		{
			hs = (hs ^ uint64_t(uintptr_t(d.t))) * 1099511628211ull;
			hs = (hs ^ uint64_t(d.n)) * 1099511628211ull;
		}
		// and again when the land's own patches change (finer ones come in as the view comes closer):
		// what a building or a road is levelled to is worked out from them
		hs = (hs ^ uint64_t(g_ground_built)) * 1099511628211ull;
		// and when the railway model is built again (its beds are in it)
		hs = (hs ^ uint64_t(g_track_builds + 1)) * 1099511628211ull;
		const double falloff = 4.0 * lat_scale; // the land slopes back to what it was over at least 4 m beside a road
		const bool stale = !g_edit.valid || hs != g_edit.hash || std::fabs(R - g_edit.R) > 0.08 * R || std::hypot(cam.Xc - g_edit.X, cam.Yc - g_edit.Y) > 0.12 * R ||
			std::fabs(view.zscale - g_edit.zscale) > 1e-6 * std::max(1.0, view.zscale) || g_frame - g_edit.frame > 300;
		if (stale)
		{
			const double texel = 2.0 * R / double(kEditSize);
			g_edit.R = R; g_edit.X = std::round(cam.Xc / texel) * texel; g_edit.Y = std::round(cam.Yc / texel) * texel;
			g_edit.zscale = view.zscale; g_edit.hash = hs; g_edit.frame = g_frame; g_edit.valid = true;
			++g_land_levelled;
		}
		sc.ted[0] = float(g_edit.X - cam.Xc); sc.ted[1] = float(g_edit.Y - cam.Yc); sc.ted[2] = float(1.0 / g_edit.R); sc.ted[3] = float(falloff);
		if (stale)
		{
			ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
			const D3D11_VIEWPORT evp = { 0, 0, float(kEditSize), float(kEditSize), 0, 1 };
			const FLOAT clear0[4] = { 0, 0, 0, 0 };
			ctx->VSSetShaderResources(0, kSrvSlots, vs_srvs);
			ctx->OMSetRenderTargets(1, &g.tedit_rtv[0], nullptr);
			ctx->ClearRenderTargetView(g.tedit_rtv[0], clear0);
			ctx->RSSetViewports(1, &evp);
			ctx->RSSetState(g.rs);
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_off, 0);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->PSSetShader(g.ps_pad, nullptr, 0);
			TileConstants pc = {};
			const double unit_e = n3d::kWorld / 16384.0 / 16384.0;
			pc.o[2] = float(unit_e); pc.o[3] = float(unit_e / lat_scale);
			pc.p[0] = float(lat_scale); pc.p[1] = float(g_building_rise);
			const UINT bstride = sizeof(n3d::BuildingVertex), rstride = sizeof(n3d::RoadVertex);
			// the buildings' footprints, then the roads (which win where both are)
			ctx->IASetInputLayout(g.il_building);
			ctx->VSSetShader(g.vs_pad_building, nullptr, 0);
			for (const TileDraw &d : g_tile_draws)
			{
				if (d.n == 0 || d.t->vb == nullptr)
					continue;
				pc.o[0] = d.ox; pc.o[1] = d.oy;
				ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &pc, 0, 0);
				ctx->IASetVertexBuffers(0, 1, &d.t->vb, &bstride, &offset);
				ctx->IASetIndexBuffer(d.t->ib, DXGI_FORMAT_R32_UINT, 0);
				draw_tile_buildings(ctx, d);
			}
			// the railway's beds on the ground (after the buildings, before the roads)
			if (have_tracks && g.vs_pad_track != nullptr && g.track_solid > 0)
			{
				const UINT tstride = sizeof(n3d::TrackVertex);
				ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
				ctx->IASetInputLayout(g.il_track);
				ctx->IASetVertexBuffers(0, 1, &g.vb_track, &tstride, &offset);
				ctx->IASetIndexBuffer(g.ib_track, DXGI_FORMAT_R32_UINT, 0);
				ctx->VSSetShader(g.vs_pad_track, nullptr, 0);
				ctx->DrawIndexed(g.track_solid, 0, 0);
				++g_rail_pads_drawn;
			}
			if (g_roads3d && g.il_road != nullptr)
			{
				ctx->IASetInputLayout(g.il_road);
				ctx->VSSetShader(g.vs_pad_road, nullptr, 0);
				for (const TileDraw &d : g_tile_draws)
				{
					if (d.t->road_vb == nullptr)
						continue;
					pc.o[0] = d.ox; pc.o[1] = d.oy;
					ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &pc, 0, 0);
					ctx->IASetVertexBuffers(0, 1, &d.t->road_vb, &rstride, &offset);
					ctx->IASetIndexBuffer(d.t->road_ib, DXGI_FORMAT_R32_UINT, 0);
					ctx->DrawIndexed(d.t->n_road, 0, 0);
				}
			}
			// the nearest of them to every texel: along the rows, then down the columns
			ID3D11ShaderResourceView *none = nullptr;
			ID3D11RenderTargetView *no_target = nullptr;
			ctx->IASetInputLayout(nullptr);
			ctx->VSSetShader(g.vs_full, nullptr, 0);
			ctx->OMSetRenderTargets(1, &g.tedit_rtv[1], nullptr);
			ctx->PSSetShaderResources(24, 1, &g.tedit_srv[0]);
			ctx->PSSetShader(g.ps_edit_x, nullptr, 0);
			ctx->Draw(3, 0);
			ctx->OMSetRenderTargets(1, &no_target, nullptr);
			ctx->PSSetShaderResources(24, 1, &none);
			ctx->OMSetRenderTargets(1, &g.tedit_rtv[0], nullptr);
			ctx->PSSetShaderResources(24, 1, &g.tedit_srv[1]);
			ctx->PSSetShader(g.ps_edit_y, nullptr, 0);
			ctx->Draw(3, 0);
			ctx->OMSetRenderTargets(1, &no_target, nullptr);
			ctx->PSSetShaderResources(24, 1, &none);
		}
		vs_srvs[24] = g.tedit_srv[0];
		ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
	}
	else
		g_edit.valid = false;
	// ---- the land's own colours for a grid of the map's colours (land_lut), when the look changes
	sc.sty[3] = 0.f;
	if (g.real_lut_rtv != nullptr)
	{
		// (half a million texels, each weighed against every entry of the land's table: only when
		// the realism or the style has changed)
		sc.sty[3] = 1.f;
		ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
		if (g.real_lut_for[0] != sc.look[0] || g.real_lut_for[1] != sc.sty[0])
		{
			g.real_lut_for[0] = sc.look[0];
			g.real_lut_for[1] = sc.sty[0];
			const D3D11_VIEWPORT lvp = { 0, 0, 4096.f, 192.f, 0, 1 };
			ID3D11RenderTargetView *no_target = nullptr;
			ctx->OMSetRenderTargets(1, &g.real_lut_rtv, nullptr);
			ctx->RSSetViewports(1, &lvp);
			ctx->RSSetState(g.rs);
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_off, 0);
			ctx->IASetInputLayout(nullptr);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->VSSetShader(g.vs_full, nullptr, 0);
			ctx->PSSetShader(g.ps_real_lut, nullptr, 0);
			ctx->Draw(3, 0);
			ctx->OMSetRenderTargets(1, &no_target, nullptr);
		}
		vs_srvs[25] = g.real_lut_srv; // (the trees and the listener's surroundings read what grows where in it too)
	}
	const bool trees_listed = g.ps_tree_list != nullptr && g.tree_args != nullptr;
	if (sc.tree[1] > 0.5 && n_rings > 0)
	{
		// the field pass reads what the vertex shaders read: the same resources, in the pixel shader
		ID3D11RenderTargetView *field_rtv[2] = { g.tree_field_rtv[0], g.tree_field_rtv[1] };
		ctx->OMSetRenderTargets(2, field_rtv, nullptr);
		ctx->PSSetShaderResources(0, kSrvSlots, vs_srvs);
		ctx->RSSetState(g.rs);
		ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(g.vs_full, nullptr, 0);
		ctx->PSSetShader(g.ps_tree_field, nullptr, 0);
		if (trees_listed)
		{
			// one target (for the rasteriser's sake) and the two lists, emptied (for a shader pack also
			// cleared: it reads a known number of trees from them, those past the end as nothing)
			if (use_pack)
			{
				const UINT zeros[4] = { 0, 0, 0, 0 };
				ctx->ClearUnorderedAccessViewUint(g.tree_list_uav[0], zeros);
				ctx->ClearUnorderedAccessViewUint(g.tree_list_uav[1], zeros);
			}
			const UINT zero[2] = { 0, 0 };
			ctx->OMSetRenderTargetsAndUnorderedAccessViews(1, field_rtv, nullptr, 1, 2, g.tree_list_uav, zero);
			ctx->PSSetShader(g.ps_tree_list, nullptr, 0);
		}
		for (int k = 0; k < n_rings; ++k)
		{
			const D3D11_VIEWPORT fvp = { 0, float(k * kTreeField), float(rings[k].cols), float(rings[k].rows), 0, 1 };
			ctx->RSSetViewports(1, &fvp);
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &ring_c[k], 0, 0);
			ctx->Draw(3, 0);
			tree_instances += rings[k].cols * rings[k].rows;
		}
		if (trees_listed)
		{
			ID3D11UnorderedAccessView *no_uavs[3] = {};
			ctx->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 3, no_uavs, nullptr);
			// the draws' arguments: index count, instances (from the lists), first index, base vertex, first instance
			const UINT args[10] = { g.tree_near_indices, 0, 0, 0, 0, g.tree_indices - g.tree_near_indices, 0, g.tree_near_indices, 0, 0 };
			ctx->UpdateSubresource(g.tree_args, 0, nullptr, args, 0, 0);
			ctx->CopyStructureCount(g.tree_args, 4, g.tree_list_uav[0]);
			ctx->CopyStructureCount(g.tree_args, 24, g.tree_list_uav[1]);
			if (use_pack && g_pk.tree_stage[0] != nullptr)
			{
				// the lists' lengths back to the CPU, a frame or two late (the replay host waits for this frame's)
				const D3D11_BOX box = { 0, 0, 0, 40, 1, 1 };
				ctx->CopySubresourceRegion(g_pk.tree_stage[g_pk.tree_next], 0, 0, 0, 0, g.tree_args, 0, &box);
				g_pk.tree_next = (g_pk.tree_next + 1) % 3;
				g_pk.tree_filled = std::min(3, g_pk.tree_filled + 1);
				for (int k = 0; k < g_pk.tree_filled; ++k)
				{
					const int i = (g_pk.tree_next + 2 - k) % 3;
					D3D11_MAPPED_SUBRESOURCE tm = {};
					if (ctx->Map(g_pk.tree_stage[i], 0, D3D11_MAP_READ, g_test_wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &tm) == S_OK)
					{
						const UINT *a = static_cast<const UINT *>(tm.pData);
						g_pk.tree_seen[0] = a[1];
						g_pk.tree_seen[1] = a[6];
						ctx->Unmap(g_pk.tree_stage[i], 0);
						break;
					}
				}
			}
		}
		ID3D11RenderTargetView *no_targets[2] = {};
		ctx->OMSetRenderTargets(2, no_targets, nullptr);
		ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
		vs_srvs[20] = g.tree_field_srv[0];
		vs_srvs[21] = g.tree_field_srv[1];
	}
	ctx->VSSetShaderResources(0, kSrvSlots, vs_srvs);
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	if (ground && g_sound_on && g.env_rtv != nullptr)
	{
		// what is around the listener (for the sounds): 5 x 5 spots within 250 m of the point looked at
		D3D11_MAPPED_SUBRESOURCE em = {};
		for (int k = 0; k < 3 && g.env_filled > 0; ++k)
		{
			const int i = (g.env_next + k) % 3;
			if (ctx->Map(g.env_stage[i], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &em) == S_OK)
			{
				const uint8_t *px = static_cast<const uint8_t *>(em.pData);
				for (int c = 0; c < 4; ++c)
					g_env[c] = px[c] / 255.f;
				g_env_known = true;
				ctx->Unmap(g.env_stage[i], 0);
			}
		}
		TileConstants ec = {};
		ec.o[0] = float(view.shift_x); ec.o[1] = float(view.shift_y); ec.o[2] = float(250.0 * lat_scale);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &ec, 0, 0);
		const D3D11_VIEWPORT evp1 = { 0, 0, 1.f, 1.f, 0, 1 };
		ID3D11RenderTargetView *no_target = nullptr;
		ctx->OMSetRenderTargets(1, &g.env_rtv, nullptr);
		ctx->RSSetViewports(1, &evp1);
		ctx->RSSetState(g.rs);
		ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->VSSetShader(g.vs_full, nullptr, 0);
		ctx->PSSetShader(g.ps_env_probe, nullptr, 0);
		ctx->PSSetShaderResources(0, kSrvSlots, vs_srvs);
		ctx->Draw(3, 0);
		ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
		ctx->OMSetRenderTargets(1, &no_target, nullptr);
		ctx->CopyResource(g.env_stage[g.env_next], g.env_tex);
		g.env_next = (g.env_next + 1) % 3;
		g.env_filled = std::min(3, g.env_filled + 1);
	}

	// ---- everything solid, as the picture draws it and as the sun sees it
	const UINT stride = sizeof(n3d::TerrainVertex);
	const auto draw_ground = [&](bool shadow) {
		if (ground)
		{
			// a patch of terrain per chunk, all in one draw
			const UINT strides[2] = { 3 * sizeof(float), sizeof(n3d::GroundInstance) }, offsets[2] = { 0, 0 };
			ID3D11Buffer *vbs[2] = { g.gnd_vb, g.gnd_inst };
			ctx->IASetInputLayout(g.il_ground);
			ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
			ctx->IASetIndexBuffer(g.gnd_ib, DXGI_FORMAT_R16_UINT, 0);
			ctx->VSSetShader(g.vs_ground, nullptr, 0);
			cap_vs(ctx, g.vs_ground);
			if (!shadow)
			{
				ctx->OMSetDepthStencilState(g.dss_on, 0);
				ctx->RSSetState(g.rs);
				ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
				ctx->PSSetShader(g.ps_ground, nullptr, 0);
				ctx->PSSetShaderResources(0, 1, &g.world_srv);
			}
			ctx->DrawIndexedInstanced(g.gnd_idx, g.gnd_leaves, 0, 0, 0);
			cap_drawn(uint64_t(g.gnd_idx) * g.gnd_leaves);
			return;
		}
		// surrounding terrain: remembered imagery where there is some, plain relief elsewhere
		ctx->IASetInputLayout(g.il_terrain);
		ctx->VSSetShader(g.vs_terrain, nullptr, 0);
		cap_vs(ctx, g.vs_terrain);
		cap_around(ctx, true);
		ctx->IASetVertexBuffers(0, 1, &g.vb_around, &stride, &offset);
		ctx->IASetIndexBuffer(g.ib_around, DXGI_FORMAT_R32_UINT, 0);
		if (!shadow)
		{
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->RSSetState(g.rs_far);
			ctx->PSSetShader(g.ps_around, nullptr, 0);
			ctx->PSSetShaderResources(0, 1, &g.world_srv);
		}
		else
			ctx->RSSetState(g.rs_shadow_far); // the coarse mesh, pushed back: it must not shade the finer one that lies in it
		ctx->DrawIndexed(g.around_indices, 0, 0);
		cap_drawn(g.around_indices);
		cap_around(ctx, false);
		if (shadow)
			ctx->RSSetState(g.rs_shadow);
		// the live image on top, its border blended into the surroundings
		ctx->IASetVertexBuffers(0, 1, &g.vb_terrain, &stride, &offset);
		ctx->IASetIndexBuffer(g.ib_terrain, DXGI_FORMAT_R32_UINT, 0);
		if (!shadow)
		{
			ctx->RSSetState(g.rs);
			ctx->OMSetBlendState(g.bs_terrain != nullptr ? g.bs_terrain : g.bs_alpha, factor, 0xffffffff);
			ctx->PSSetShader(g.ps_terrain, nullptr, 0);
		}
		ctx->DrawIndexed(g.terrain_indices, 0, 0);
		cap_drawn(g.terrain_indices);
		if (!shadow)
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
	};
	// the railway on the image: beds and rails, decks on piers, platforms, covered ramps, plans
	const auto draw_railway = [&](bool shadow) {
		if (!have_tracks || g.track_solid == 0)
			return;
		const UINT tstride = sizeof(n3d::TrackVertex);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
		ctx->IASetInputLayout(g.il_track);
		ctx->IASetVertexBuffers(0, 1, &g.vb_track, &tstride, &offset);
		ctx->IASetIndexBuffer(g.ib_track, DXGI_FORMAT_R32_UINT, 0);
		ctx->VSSetShader(g.vs_track, nullptr, 0);
		cap_vs(ctx, g.vs_track);
		if (!shadow)
		{
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->PSSetShader(g.ps_track, nullptr, 0);
			g_track_tris += int(g.track_solid / 3);
		}
		ctx->DrawIndexed(g.track_solid, 0, 0);
		cap_drawn(g.track_solid);
	};
	// the cars with models of their own: the opaque part of each, or its glass
	const auto draw_models = [&](bool shadow, bool glass) {
		if (g_model_draws.empty())
			return;
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &crc, 0, 0);
		ctx->IASetInputLayout(g.il_model);
		ctx->VSSetShader(g.vs_model, nullptr, 0);
		cap_vs(ctx, g.vs_model);
		if (!shadow)
		{
			ctx->OMSetBlendState(glass ? g.bs_glass : g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(glass ? g.dss_test : g.dss_on, 0);
			ctx->PSSetShader(glass ? g.ps_model_glass : g.ps_car, nullptr, 0);
		}
		const UINT strides[3] = { sizeof(n3d::ModelVertex), sizeof(n3d::ModelInstance), sizeof(n3d::ModelTexVertex) }, offsets[3] = { 0, 0, 0 };
		// A level whose model has its textures on the card is drawn run by run (ModelLod::ranges): the
		// triangles of each texture with that texture and the way it is laid on, those of no texture in
		// their material's colour as ever - but all of the level through the one vertex shader, so that
		// its surfaces meet to the last bit. Not for the shadows nor for a shader pack's capture
		// (`shadow`): there the models are their shapes and their plain colours.
		bool with_uv = false, with_texture = false, any_painted = false;
		const auto shaders = [&](bool uv, bool texture) {
			if (uv != with_uv)
			{
				with_uv = uv;
				ctx->IASetInputLayout(uv ? g.il_model_tex : g.il_model);
				ctx->VSSetShader(uv ? g.vs_model_tex : g.vs_model, nullptr, 0);
			}
			if (texture != with_texture)
			{
				with_texture = texture;
				ctx->PSSetShader(texture ? (glass ? g.ps_model_glass_tex : g.ps_car_tex) : (glass ? g.ps_model_glass : g.ps_car), nullptr, 0);
			}
		};
		for (const ModelDraw &d : g_model_draws)
		{
			if (d.buffers >= g.model_bufs.size())
				continue; // (never: the draws are made anew for each picture, and go with the buffers)
			const Gfx::ModelBuffers &mb = g.model_bufs[d.buffers];
			const UINT n = glass ? mb.count - mb.opaque : mb.opaque, first = glass ? mb.opaque : 0;
			if (n == 0 || mb.vb == nullptr || mb.ib == nullptr || mb.opaque > mb.count)
				continue;
			const size_t model = d.buffers / 3;
			const Gfx::ModelTextures *held = !shadow && mb.tb != nullptr && model < g.model_textures.size() && g.model_textures[model].state == 1 ? &g.model_textures[model] : nullptr;
			const n3d::ModelLod *lod = held != nullptr && model < g_vmodels.size() ? &(*g_vmodels[model]).lods[d.buffers % 3] : nullptr;
			ID3D11Buffer *vbs[3] = { mb.vb, g.vb_model_inst, mb.tb };
			ctx->IASetVertexBuffers(0, lod != nullptr ? 3 : 2, vbs, strides, offsets);
			ctx->IASetIndexBuffer(mb.ib, DXGI_FORMAT_R32_UINT, 0);
			if (lod == nullptr || lod->ranges.empty())
			{
				if (!shadow)
					shaders(false, false);
				ctx->DrawIndexedInstanced(n, d.count, first, 0, d.first);
				cap_drawn(uint64_t(n) * d.count);
				continue;
			}
			for (const n3d::ModelRange &r : lod->ranges)
			{
				// (the opaque runs come first, up to mb.opaque, then the glass)
				if (r.count == 0 || (r.first >= mb.opaque) != glass || uint64_t(r.first) + r.count > (glass ? mb.count : mb.opaque))
					continue;
				ID3D11ShaderResourceView *view = r.texture >= 0 && size_t(r.texture) < held->srv.size() ? held->srv[size_t(r.texture)] : nullptr;
				shaders(true, view != nullptr);
				if (view != nullptr)
				{
					ctx->PSSetShaderResources(35, 1, &view);
					ctx->PSSetSamplers(6, 1, &g.sampler_model[std::min<unsigned>(r.wrap_s, 2) * 3 + std::min<unsigned>(r.wrap_t, 2)]);
					any_painted = true;
				}
				ctx->DrawIndexedInstanced(r.count, d.count, r.first, 0, d.first);
				cap_drawn(uint64_t(r.count) * d.count);
			}
		}
		if (any_painted)
		{
			ID3D11ShaderResourceView *none = nullptr;
			ctx->PSSetShaderResources(35, 1, &none);
		}
	};
	// train cars, signals and signs
	const auto draw_cars = [&](bool shadow) {
		draw_models(shadow, false);
		if (!cars_ready || car_solid == 0)
			return;
		const UINT cstride = sizeof(n3d::CarVertex);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &crc, 0, 0);
		ctx->IASetInputLayout(g.il_car);
		ctx->IASetVertexBuffers(0, 1, &g.vb_car, &cstride, &offset);
		ctx->IASetIndexBuffer(g.ib_car, DXGI_FORMAT_R32_UINT, 0);
		ctx->VSSetShader(g.vs_car, nullptr, 0);
		cap_vs(ctx, g.vs_car);
		if (!shadow)
		{
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->PSSetShader(g.ps_car, nullptr, 0);
		}
		ctx->DrawIndexed(car_solid, 0, 0);
		cap_drawn(car_solid);
	};
	// the player's figure: its constants for the frame (where it stands, which way, its joints)
	const bool avatar_drawn = g_avatar_ready && g_avatar_on && first_person() && g_av.valid && !g_av_rows.empty() && relief;
	if (avatar_drawn)
	{
		static AvatarConstants ac;
		const double ls = view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0, f = double(g_avatar.forward);
		const double ch = std::cos(g_av.heading), sh = std::sin(g_av.heading);
		const double rx = g_av.x - cam.Xc, ry = g_av.y - cam.Yc;
		// the model's metres (glTF: x its right with f = -1, y up, z its back) to the scene's
		const double m[3][4] = { { -f * ch * ls, 0, f * sh * ls, rx }, { f * sh * ls, 0, f * ch * ls, ry }, { 0, ls, 0, 0 } };
		for (int r = 0; r < 3; ++r)
			for (int c = 0; c < 4; ++c)
				ac.m[r][c] = float(m[r][c]);
		ac.info[0] = 1.f; ac.info[1] = float(g_av.stand + g_av.air); ac.info[2] = 1.6f; ac.info[3] = 0.f;
		ac.root[0] = float(rx); ac.root[1] = float(ry); ac.root[2] = ac.root[3] = 0.f;
		const size_t joints = std::min<size_t>(256, g_av_rows.size() / 12);
		memcpy(ac.bone, g_av_rows.data(), joints * 12 * sizeof(float));
		ctx->UpdateSubresource(g.cb_avatar, 0, nullptr, &ac, 0, 0);
	}
	// shadow: into the maps (what is see-through throws none), and into a shader pack's buffers (in the
	// third person only: in the first it would stand in front of the eye); otherwise its picture, then its outline
	const auto draw_avatar = [&](bool shadow) {
		if (!avatar_drawn || ((!shadow || g_cap.on) && !third_person()))
			return;
		const UINT stride = sizeof(n3d::AvatarVertex);
		ctx->IASetInputLayout(g.il_avatar);
		ctx->IASetVertexBuffers(0, 1, &g.av_vb, &stride, &offset);
		ctx->IASetIndexBuffer(g.av_ib, DXGI_FORMAT_R32_UINT, 0);
		ID3D11Buffer *cbs[2] = { g.cb_avatar, g.cb_avatar_mat };
		ctx->VSSetConstantBuffers(3, 2, cbs);
		ctx->PSSetConstantBuffers(3, 2, cbs);
		ID3D11PixelShader *had_ps = nullptr;
		if (shadow)
			ctx->PSGetShader(&had_ps, nullptr, nullptr);
		if (g_cap.on)
			ctx->GSSetConstantBuffers(3, 2, cbs);
		for (int pass = 0; pass < (shadow ? 1 : 2); ++pass)
		{
			ctx->VSSetShader(pass == 0 ? g.vs_avatar : g.vs_avatar_outline, nullptr, 0);
			cap_vs(ctx, pass == 0 ? g.vs_avatar : g.vs_avatar_outline);
			ctx->PSSetShader(shadow ? g.ps_avatar_shadow : (pass == 0 ? g.ps_avatar : g.ps_avatar_outline), nullptr, 0);
			if (!shadow)
			{
				ctx->OMSetBlendState(pass == 0 ? g.bs_a2c : g.bs, factor_none(), 0xffffffff);
				ctx->OMSetDepthStencilState(g.dss_on, 0);
				ctx->RSSetState(pass == 0 ? g.rs : g.rs_front);
			}
			for (const n3d::AvatarPart &part : g_avatar.parts)
			{
				const n3d::AvatarMaterial &mt = g_avatar.materials[size_t(part.material)];
				if (pass == 1 && !mt.outline)
					continue;
				AvatarMatConstants mc = {};
				for (int k = 0; k < 4; ++k)
					mc.colour[k] = mt.colour[k];
				ID3D11ShaderResourceView *tex = mt.image >= 0 && size_t(mt.image) < g.av_tex.size() ? g.av_tex[size_t(mt.image)] : nullptr;
				mc.info[0] = float(mt.alpha); mc.info[1] = mt.cutoff; mc.info[2] = tex != nullptr ? 1.f : 0.f; mc.info[3] = mt.outline ? 0.f : 1.f;
				ctx->UpdateSubresource(g.cb_avatar_mat, 0, nullptr, &mc, 0, 0);
				ctx->PSSetShaderResources(33, 1, &tex);
				if (g_cap.on)
					ctx->GSSetShaderResources(33, 1, &tex);
				if (!shadow && pass == 0 && g.ps_avatar_solid != nullptr)
				{
					// (only what is blended under alpha to coverage: an opaque or cut-out part writes the ambient
					// share in its alpha, which under coverage would cover only that much of the pixel)
					const bool blended = mt.alpha >= 2;
					ctx->PSSetShader(blended ? g.ps_avatar : g.ps_avatar_solid, nullptr, 0);
					ctx->OMSetBlendState(blended ? g.bs_a2c : g.bs, factor_none(), 0xffffffff);
				}
				ctx->DrawIndexed(part.count, part.first, 0);
				cap_drawn(part.count);
			}
		}
		ID3D11ShaderResourceView *none = nullptr;
		ctx->PSSetShaderResources(33, 1, &none);
		if (g_cap.on)
			ctx->GSSetShaderResources(33, 1, &none);
		if (shadow)
		{
			ctx->PSSetShader(had_ps, nullptr, 0);
			safe_release(had_ps);
		}
		else
		{
			ctx->RSSetState(g.rs);
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		}
	};
	// buildings on the live image
	const double unit = n3d::kWorld / 16384.0 / 16384.0; // a zoom-14 tile is 4096 units across, stored in quarters
	const double night = (0.04 - sun.z) / 0.14, dark = night < 0 ? 0 : (night > 1 ? 1 : night);
	// lit windows: most in the evening, few in the small hours, some again before sunrise
	const double evening = ramp((g_clock - 16.5) / 2.5) * (1.0 - 0.7 * ramp((g_clock - 21.5) / 2.5));
	const double morning = ramp((g_clock - 5.0) / 1.5) * (1.0 - ramp((g_clock - 7.5) / 1.5));
	TileConstants tc = {};
	tc.o[2] = float(unit); tc.o[3] = float(unit / lat_scale);
	tc.p[0] = float(lat_scale); tc.p[1] = float(g_building_rise); tc.p[2] = float(0.10 + 0.40 * evening + 0.14 * morning); tc.p[3] = float(dark);
	const bool have_buildings = !g_tile_draws.empty() && g_building_rise > 0.01;
	// Whether a tile's buildings, roads and lamps can show through a matrix (the view's, or a shadow
	// map's): its square, a little larger, from far under its land to far over its tallest tower. (All
	// were drawn whatever the view looked at: the shadow maps drew every tile of the building range
	// again, three times.)
	const double tile_T = n3d::kWorld / 16384.0;
	const float *cull_m = view.vp;
	g_tiles_culled = 0;
	const auto tile_seen = [&](const TileDraw &d) {
		if (cull_m == nullptr)
			return true;
		if (g_cap.on)
		{
			// (for a shader pack: what is close by throws its shadow into the view from outside it too)
			const double ex = std::max({ 0.0, double(d.ox) - view.eye.x, view.eye.x - (double(d.ox) + tile_T) });
			const double ey = std::max({ 0.0, (double(d.oy) - tile_T) - view.eye.y, view.eye.y - double(d.oy) });
			if (std::hypot(ex, ey) < 600.0 * lat_scale)
				return true;
		}
		const double m = 80.0 * lat_scale;
		const double xs[2] = { double(d.ox) - m, double(d.ox) + tile_T + m }, ys[2] = { double(d.oy) - tile_T - m, double(d.oy) + m };
		const double zs[2] = { view.target_z - 4000.0 * view.zscale, view.target_z + 4000.0 * view.zscale + 700.0 * lat_scale };
		int out[5] = {};
		for (int k = 0; k < 8; ++k)
		{
			const double x = xs[k & 1], y = ys[(k >> 1) & 1], z = zs[k >> 2];
			double c[4];
			for (int r = 0; r < 4; ++r)
				c[r] = double(cull_m[r * 4 + 0]) * x + double(cull_m[r * 4 + 1]) * y + double(cull_m[r * 4 + 2]) * z + double(cull_m[r * 4 + 3]);
			out[0] += c[0] < -c[3]; out[1] += c[0] > c[3]; out[2] += c[1] < -c[3]; out[3] += c[1] > c[3]; out[4] += c[3] <= 0;
		}
		const bool seen = out[0] < 8 && out[1] < 8 && out[2] < 8 && out[3] < 8 && out[4] < 8;
		g_tiles_culled += seen ? 0 : 1;
		return seen;
	};
	// (family: one family of their faces, for a shader pack's buffers; -1 all)
	const auto draw_buildings = [&](bool shadow, int family) {
		if (!have_buildings)
			return;
		const UINT bstride = sizeof(n3d::BuildingVertex);
		ctx->IASetInputLayout(g.il_building);
		ctx->VSSetShader(g.vs_building, nullptr, 0);
		cap_vs(ctx, g.vs_building);
		ID3D11VertexShader *bound = g.vs_building;
		if (!shadow)
		{
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->PSSetShader(g.ps_building, nullptr, 0);
		}
		for (const TileDraw &d : g_tile_draws)
		{
			if (d.n == 0 || d.t->vb == nullptr || !tile_seen(d))
				continue;
			tc.o[0] = d.ox; tc.o[1] = d.oy;
			tc.q[0] = d.thr;
			// cut for the railway when read: the shader that knows nothing of it; otherwise the one that looks
			ID3D11VertexShader *want = (d.t->rail_cut || g.vs_building_rail == nullptr) ? g.vs_building : g.vs_building_rail;
			if (want != bound)
			{
				ctx->VSSetShader(want, nullptr, 0);
				cap_vs(ctx, want);
				bound = want;
			}
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &tc, 0, 0);
			ctx->IASetVertexBuffers(0, 1, &d.t->vb, &bstride, &offset);
			ctx->IASetIndexBuffer(d.t->ib, DXGI_FORMAT_R32_UINT, 0);
			cap_drawn(draw_tile_buildings(ctx, d, family));
			g_tiles_drawn += shadow ? 0 : 1;
		}
	};

	// ---- the traffic of this moment: the cars of the nearest tiles, from the clock (roads.h)
	UINT vehicles = 0;
	// with their own models: which of them (the simple bodies first, then each model's three levels)
	const bool amb = (g_traffic || g_boats) && have_buildings && cam.locked && ensure_ambient(dev);
	UINT car_first[kAmbBuckets] = {}, car_n[kAmbBuckets] = {};
	std::swap(g_amb_was, g_amb_now);
	g_amb_now.clear();
	for (int &k : g_amb_drawn)
		k = 0;
	const double amb_eye_h = view.eye.z - view.target_z;
	if (g_traffic && g.vs_vehicle != nullptr && have_buildings && cam.locked)
	{
		Timed timed(g_c_props);
		static std::vector<n3d::CarPlace> places;
		static std::vector<float> inst;
		static std::vector<uint8_t> bucket;
		inst.clear();
		bucket.clear();
		g_snd_cars.clear();
		const double h = g_clock;
		const double dens = 0.30 + 0.55 * std::exp(-std::pow((h - 8.0) / 1.4, 2.0)) + 0.60 * std::exp(-std::pow((h - 17.5) / 1.8, 2.0)) +
			0.30 * std::clamp((h - 6.0) / 2.0, 0.0, 1.0) * std::clamp((22.0 - h) / 2.0, 0.0, 1.0);
		const double px_at = double(td.Height) / (2.0 * view.tan_half);
		const double car_range = 4.5 * lat_scale * px_at / 2.5; // where a car is two and a half pixels long
		for (const TileDraw &d : g_tile_draws)
		{
			if (!d.t->net || inst.size() / 16 >= kMaxVehicles)
				continue;
			const n3d::RoadNet &net = *d.t->net;
			const double q = unit; // Mercator metres per quarter unit
			// the tile's nearest point to the eye
			const double tx0 = d.ox, tx1 = d.ox + 16384.0 * q, ty1 = d.oy, ty0 = d.oy - 16384.0 * q;
			const double ex = std::max({ 0.0, tx0 - view.eye.x, view.eye.x - tx1 }), ey = std::max({ 0.0, ty0 - view.eye.y, view.eye.y - ty1 });
			if (std::sqrt(ex * ex + ey * ey) > car_range)
				continue;
			for (uint32_t k = 0; k < net.edges.size() && inst.size() / 16 < kMaxVehicles; ++k)
			{
				const n3d::RoadEdge &e = net.edges[k];
				if (!e.near_home)
					continue; // (a stretch of the tiles around, there for the heights)
				const float *p0 = &net.pts[size_t(e.first) * 2];
				const double wx = d.ox + p0[0] * q, wy = d.oy - p0[1] * q;
				if (std::hypot(wx - view.eye.x, wy - view.eye.y) > car_range + 300.0 * lat_scale)
					continue;
				places.clear();
				n3d::cars_on_edge(net, k, g_time, dens, places, 64);
				for (const n3d::CarPlace &c : places)
				{
					if (c.x < 0 || c.y < 0 || c.x >= 16384.f || c.y >= 16384.f || inst.size() / 16 >= kMaxVehicles)
						continue;
					const float x = float(d.ox + c.x * q), y = float(d.oy - c.y * q);
					if (g_snd_cars.size() < 4000)
						g_snd_cars.push_back({ x, y, c.speed, c.kind, c.id ^ uint32_t(uintptr_t(d.t) * 2654435761u) });
					inst.insert(inst.end(), { x, y, c.hx, -c.hy });
					if (e.bridge)
						inst.insert(inst.end(), { float(d.ox + e.ax0 * q), float(d.oy - e.ay0 * q), float(d.ox + e.ax1 * q), float(d.oy - e.ay1 * q) });
					else
						inst.insert(inst.end(), { 0.f, 0.f, 0.f, 0.f });
					inst.insert(inst.end(), { c.bt, float(c.kind), c.colour / 255.f, float(c.brake) });
					inst.insert(inst.end(), { c.lift, float(d.ox + c.cx * q), float(d.oy - c.cy * q), 0.f });
					// its own model, at the level its size on the screen asks for (an SUV for some of the cars)
					int b = 0;
					if (amb)
					{
						const uint32_t vid = c.id ^ uint32_t(uintptr_t(d.t) * 2654435761u);
						const int model = c.kind == 0 ? ((vid * 2246822519u) >> 29 < 2 ? n3d::kAmbSuv : n3d::kAmbSedan) : (c.kind == 1 ? n3d::kAmbVan : (c.kind == 2 ? n3d::kAmbBus : n3d::kAmbTruck));
						if (g.amb_count[model][0] > 0)
						{
							const double dist = std::max(1.0, std::sqrt(double(x - view.eye.x) * double(x - view.eye.x) + double(y - view.eye.y) * double(y - view.eye.y) + amb_eye_h * amb_eye_h));
							const int dl = amb_detail(vid, double(g.amb_len[model]) * lat_scale * px_at / dist);
							b = dl == 0 ? 0 : 1 + model * 3 + (3 - dl);
						}
					}
					bucket.push_back(uint8_t(b));
				}
			}
		}
		// grouped by what they are drawn with
		static std::vector<float> sorted;
		const size_t n = inst.size() / 16;
		for (size_t i = 0; i < n; ++i)
			++car_n[bucket[i]];
		for (int b = 1; b < kAmbBuckets; ++b)
			car_first[b] = car_first[b - 1] + car_n[b - 1];
		sorted.resize(inst.size());
		UINT at[kAmbBuckets];
		std::copy(car_first, car_first + kAmbBuckets, at);
		for (size_t i = 0; i < n; ++i)
			std::copy(inst.begin() + ptrdiff_t(i * 16), inst.begin() + ptrdiff_t(i * 16 + 16), sorted.begin() + ptrdiff_t(at[bucket[i]]++ * 16));
		D3D11_MAPPED_SUBRESOURCE mi = {};
		if (!sorted.empty() && SUCCEEDED(ctx->Map(g.veh_inst, 0, D3D11_MAP_WRITE_DISCARD, 0, &mi)))
		{
			memcpy(mi.pData, sorted.data(), sorted.size() * sizeof(float));
			ctx->Unmap(g.veh_inst, 0);
			vehicles = UINT(n);
		}
		else
			std::fill(car_n, car_n + kAmbBuckets, 0u);
	}
	g_vehicles_drawn = int(vehicles);
	if (!(g_traffic && g.vs_vehicle != nullptr && have_buildings && cam.locked))
		g_snd_cars.clear();
	update_sound(view, lat_scale, daylight, double(sc.wth[0]), double(sc.wth[1]), focused_game_window() != nullptr);
	// ---- the boats of this moment, on the water of the nearest tiles (boats.h), by kind
	UINT boats_n[4] = {}, boats_first[4] = {}, boats_total = 0;
	UINT amb_boat_first[4][3] = {}, amb_boat_n[4][3] = {}; // each kind's own model, its three levels
	if (g_boats && g.vs_boat != nullptr && have_buildings && cam.locked)
	{
		static std::vector<float> by_kind[4][4], inst; // kind, then the simple body or one of the model's levels
		for (auto &k : by_kind)
			for (auto &v : k)
				v.clear();
		const double px_at = double(td.Height) / (2.0 * view.tan_half);
		const double q = unit, mpq = unit / lat_scale;
		for (const TileDraw &d : g_tile_draws)
		{
			if (!d.t->boats)
				continue;
			for (const n3d::BoatSpot &b : *d.t->boats)
			{
				float x, y, hx, hy;
				n3d::boat_at(b, g_time, mpq, x, y, hx, hy);
				const double wx = d.ox + x * q, wy = d.oy - y * q;
				// where it is at least two pixels long, within the range of the models
				const double reach = n3d::boat_length(b.kind) * lat_scale * px_at / 2.0;
				if (std::hypot(wx - view.eye.x, wy - view.eye.y) > reach || wx * wx + wy * wy > bld_range * bld_range)
					continue;
				const int kind = b.kind & 3;
				int level = 0;
				const int model = n3d::kAmbMotorboat + kind;
				if (amb && g.amb_count[model][0] > 0)
				{
					const uint32_t vid = uint32_t(uintptr_t(&b) * 2654435761u) ^ 0x5bd1e995u;
					const double dist = std::max(1.0, std::sqrt((wx - view.eye.x) * (wx - view.eye.x) + (wy - view.eye.y) * (wy - view.eye.y) + amb_eye_h * amb_eye_h));
					level = amb_detail(vid, double(g.amb_len[model]) * lat_scale * px_at / dist);
				}
				std::vector<float> &v = by_kind[kind][level == 0 ? 0 : 1 + (3 - level)];
				size_t of_kind = 0;
				for (const auto &w : by_kind[kind])
					of_kind += w.size() / 8;
				if (of_kind >= kMaxBoats / 4)
					continue;
				v.insert(v.end(), { float(wx), float(wy), hx, -hy, float(kind), b.colour / 255.f, b.speed, std::fmod(b.x * 0.013f + b.y * 0.007f, 97.f) });
			}
		}
		inst.clear();
		for (int k = 0; k < 4; ++k)
		{
			boats_first[k] = UINT(inst.size() / 8);
			boats_n[k] = UINT(by_kind[k][0].size() / 8);
			inst.insert(inst.end(), by_kind[k][0].begin(), by_kind[k][0].end());
			for (int l = 0; l < 3; ++l)
			{
				amb_boat_first[k][l] = UINT(inst.size() / 8);
				amb_boat_n[k][l] = UINT(by_kind[k][1 + l].size() / 8);
				inst.insert(inst.end(), by_kind[k][1 + l].begin(), by_kind[k][1 + l].end());
			}
		}
		D3D11_MAPPED_SUBRESOURCE mb = {};
		if (!inst.empty() && SUCCEEDED(ctx->Map(g.boat_inst, 0, D3D11_MAP_WRITE_DISCARD, 0, &mb)))
		{
			memcpy(mb.pData, inst.data(), inst.size() * sizeof(float));
			ctx->Unmap(g.boat_inst, 0);
			boats_total = UINT(inst.size() / 8);
		}
		else
			for (int k = 0; k < 4; ++k)
				for (int l = 0; l < 3; ++l)
					amb_boat_n[k][l] = 0;
	}
	g_boats_drawn = int(boats_total);
	const auto draw_boats = [&](bool shadow) {
		if (boats_total == 0)
			return;
		const UINT strides[2] = { sizeof(n3d::BoatModelVertex), 32 }, offsets[2] = { 0, 0 };
		if (!shadow)
		{
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->PSSetShader(g.ps_boat, nullptr, 0);
		}
		ID3D11Buffer *vbs[2] = { g.boat_vb, g.boat_inst };
		ctx->IASetInputLayout(g.il_boat);
		ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
		ctx->IASetIndexBuffer(g.boat_ib, DXGI_FORMAT_R16_UINT, 0);
		ctx->VSSetShader(g.vs_boat, nullptr, 0);
		cap_vs(ctx, g.vs_boat);
		for (int k = 0; k < 4; ++k)
			if (boats_n[k] > 0)
			{
				ctx->DrawIndexedInstanced(g.boat_count[k], boats_n[k], g.boat_first[k], 0, boats_first[k]);
				cap_drawn(uint64_t(g.boat_count[k]) * boats_n[k]);
			}
		// those with their own models
		if (g.vs_amb_boat != nullptr)
		{
			bool set = false;
			for (int k = 0; k < 4; ++k)
				for (int l = 0; l < 3; ++l)
				{
					const int m = n3d::kAmbMotorboat + k;
					if (amb_boat_n[k][l] == 0 || g.amb_count[m][l] == 0)
						continue;
					if (!set)
					{
						ctx->IASetInputLayout(g.il_amb_boat);
						ctx->VSSetShader(g.vs_amb_boat, nullptr, 0);
						cap_vs(ctx, g.vs_amb_boat);
						if (!shadow)
							ctx->PSSetShader(g.ps_car, nullptr, 0);
						set = true;
					}
					const UINT ms[2] = { sizeof(n3d::ModelVertex), 32 };
					ID3D11Buffer *mvbs[2] = { g.amb_vb[m][l], g.boat_inst };
					ctx->IASetVertexBuffers(0, 2, mvbs, ms, offsets);
					ctx->IASetIndexBuffer(g.amb_ib[m][l], DXGI_FORMAT_R32_UINT, 0);
					ctx->DrawIndexedInstanced(g.amb_count[m][l], amb_boat_n[k][l], 0, 0, amb_boat_first[k][l]);
					cap_drawn(uint64_t(g.amb_count[m][l]) * amb_boat_n[k][l]);
				}
		}
	};
	const auto draw_traffic = [&](bool shadow) {
		if (!g_traffic || g.vs_vehicle == nullptr || !have_buildings)
			return;
		const UINT strides[2] = { sizeof(n3d::CarModelVertex), 64 }, offsets[2] = { 0, 0 };
		if (!shadow)
		{
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
		}
		if (vehicles > 0)
		{
			ID3D11Buffer *vbs[2] = { g.veh_vb, g.veh_inst };
			ctx->IASetInputLayout(g.il_vehicle);
			ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
			ctx->IASetIndexBuffer(g.veh_ib, DXGI_FORMAT_R16_UINT, 0);
			ctx->VSSetShader(g.vs_vehicle, nullptr, 0);
			cap_vs(ctx, g.vs_vehicle);
			if (!shadow)
				ctx->PSSetShader(g.ps_vehicle, nullptr, 0);
			if (car_n[0] > 0)
				ctx->DrawIndexedInstanced(g.veh_indices, car_n[0], 0, 0, 0);
			cap_drawn(uint64_t(g.veh_indices) * car_n[0]);
			// those with their own models, model by model, level by level
			if (g.vs_amb_car != nullptr && car_n[0] < vehicles)
			{
				const UINT ms[2] = { sizeof(n3d::ModelVertex), 64 };
				ctx->IASetInputLayout(g.il_model);
				ctx->VSSetShader(g.vs_amb_car, nullptr, 0);
				cap_vs(ctx, g.vs_amb_car);
				if (!shadow)
					ctx->PSSetShader(g.ps_car, nullptr, 0);
				for (int b = 1; b < kAmbBuckets; ++b)
				{
					const int m = (b - 1) / 3, l = (b - 1) % 3;
					if (car_n[b] == 0 || g.amb_count[m][l] == 0)
						continue;
					ID3D11Buffer *mvbs[2] = { g.amb_vb[m][l], g.veh_inst };
					ctx->IASetVertexBuffers(0, 2, mvbs, ms, offsets);
					ctx->IASetIndexBuffer(g.amb_ib[m][l], DXGI_FORMAT_R32_UINT, 0);
					ctx->DrawIndexedInstanced(g.amb_count[m][l], car_n[b], 0, 0, car_first[b]);
					cap_drawn(uint64_t(g.amb_count[m][l]) * car_n[b]);
				}
			}
		}
		// the traffic lights, tile by tile
		const UINT tl_strides[2] = { sizeof(n3d::CarModelVertex), sizeof(n3d::LightInstance) };
		ctx->IASetInputLayout(g.il_tlight);
		ctx->IASetIndexBuffer(g.tl_ib, DXGI_FORMAT_R16_UINT, 0);
		ctx->VSSetShader(g.vs_tlight, nullptr, 0);
		cap_vs(ctx, g.vs_tlight);
		if (!shadow)
			ctx->PSSetShader(g.ps_tlight, nullptr, 0);
		int lights = 0;
		for (const TileDraw &d : g_tile_draws)
		{
			if (d.t->tlights == nullptr || !tile_seen(d))
				continue;
			tc.o[0] = d.ox; tc.o[1] = d.oy;
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &tc, 0, 0);
			ID3D11Buffer *vbs[2] = { g.tl_vb, d.t->tlights };
			ctx->IASetVertexBuffers(0, 2, vbs, tl_strides, offsets);
			ctx->DrawIndexedInstanced(g.tl_indices, d.t->n_tlights, 0, 0, 0);
			cap_drawn(uint64_t(g.tl_indices) * d.t->n_tlights);
			lights += int(d.t->n_tlights);
		}
		if (!shadow)
			g_tlights_drawn = lights;
	};

	// the trees, ring by ring
	const auto draw_trees = [&](bool shadow) {
		if (tree_instances == 0)
			return;
		const UINT tstride = sizeof(n3d::TreeVertex);
		ctx->IASetInputLayout(g.il_tree);
		ctx->IASetVertexBuffers(0, 1, &g.vb_tree, &tstride, &offset);
		ctx->IASetIndexBuffer(g.ib_tree, DXGI_FORMAT_R16_UINT, 0);
		// the branch cards' atlas; in the sun's shadow maps and in a shader pack's depth, their cutout too
		ctx->PSSetShaderResources(28, 1, &g.leaf_srv);
		if (shadow)
		{
			ctx->PSSetSamplers(0, 1, &g.sampler);
			ctx->PSSetShader(g_cap.on ? g.ps_tree_capture_depth : g.ps_tree_shadow, nullptr, 0);
		}
		struct NoCutout
		{
			ID3D11DeviceContext *ctx;
			bool shadow;
			~NoCutout()
			{
				if (shadow)
					ctx->PSSetShader(nullptr, nullptr, 0); // (the shadow maps' and the capture's other draws: depth alone)
			}
		} no_cutout{ ctx, shadow };
		if (!shadow)
		{
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->PSSetShader(g.ps_tree, nullptr, 0);
		}
		if (trees_listed)
		{
			// the near trees in full; the rest, simpler, and casting no shadow
			ctx->VSSetShader(g.vs_tree_list, nullptr, 0);
			cap_vs(ctx, g.vs_tree_list);
			for (int list = 0; list < (shadow && !g_cap.on ? 1 : 2); ++list)
			{
				ctx->VSSetShaderResources(20, 1, &g.tree_list_srv[list]);
				if (g_cap.on)
				{
					// (for a shader pack: a known number of trees, to know where they are in its buffer)
					const UINT n = list == 0 ? g.tree_near_indices : g.tree_indices - g.tree_near_indices, inst = pack_tree_instances(list);
					if (inst > 0)
						ctx->DrawIndexedInstanced(n, inst, list == 0 ? 0 : g.tree_near_indices, 0, 0);
					cap_drawn(uint64_t(n) * inst);
				}
				else
					ctx->DrawIndexedInstancedIndirect(g.tree_args, UINT(list * 20));
			}
			ID3D11ShaderResourceView *none = nullptr;
			ctx->VSSetShaderResources(20, 1, &none);
			return;
		}
		ctx->VSSetShader(g.vs_tree, nullptr, 0);
		cap_vs(ctx, g.vs_tree);
		for (int k = 0; k < n_rings; ++k)
		{
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &ring_c[k], 0, 0);
			ctx->DrawIndexedInstanced(g.tree_near_indices, UINT(rings[k].cols * rings[k].rows), 0, 0, 0);
			cap_drawn(uint64_t(g.tree_near_indices) * UINT(rings[k].cols * rings[k].rows));
		}
	};

	// the roads in 3D: surfaces, kerbs, decks, piers and ramps' walls
	const auto draw_roads = [&](bool shadow) {
		if (!g_roads3d || g.vs_road == nullptr || !have_buildings)
			return;
		const UINT rstride = sizeof(n3d::RoadVertex);
		ctx->IASetInputLayout(g.il_road);
		ctx->VSSetShader(g.vs_road, nullptr, 0);
		cap_vs(ctx, g.vs_road);
		if (!shadow)
		{
			ctx->PSSetShader(g.ps_road, nullptr, 0);
			ctx->RSSetState(g.rs_road);
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
		}
		for (const TileDraw &d : g_tile_draws)
		{
			if (d.t->road_vb == nullptr || !tile_seen(d))
				continue;
			tc.o[0] = d.ox; tc.o[1] = d.oy;
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &tc, 0, 0);
			ctx->IASetVertexBuffers(0, 1, &d.t->road_vb, &rstride, &offset);
			ctx->IASetIndexBuffer(d.t->road_ib, DXGI_FORMAT_R32_UINT, 0);
			ctx->DrawIndexed(d.t->n_road, 0, 0);
			cap_drawn(d.t->n_road);
		}
		if (!shadow)
			ctx->RSSetState(g.rs);
	};

	// ---- what the sun sees: three maps, each a square of the scene seen from the sun
	g_gpu.mark(ctx, "shadow maps");
	// What stands still in the maps, as a number: the building tiles drawn (and how much of each),
	// how far up the buildings have risen, the railway's model and where it is, the rings of trees,
	// the land's chunks and the land levelled under buildings, the terrain's exaggeration.
	uint64_t still_key = 1469598103934665603ull;
	{
		const auto mixs = [&still_key](uint64_t v) { still_key = (still_key ^ v) * 1099511628211ull; };
		for (const TileDraw &d : g_tile_draws)
		{
			mixs(uint64_t(reinterpret_cast<uintptr_t>(d.t))); mixs(uint64_t(reinterpret_cast<uintptr_t>(d.t->vb))); mixs(d.n);
			mixs(uint64_t(int64_t(std::llround(double(d.thr)))));
			mixs(uint64_t(int64_t(std::llround(double(d.ox) + cam.Xc)))); mixs(uint64_t(int64_t(std::llround(double(d.oy) + cam.Yc))));
		}
		mixs(uint64_t(int64_t(std::llround(g_building_rise * 100.0))));
		mixs(uint64_t(reinterpret_cast<uintptr_t>(g.vb_track))); mixs(g.track_solid);
		mixs(uint64_t(int64_t(std::llround(g_track_mesh.ox)))); mixs(uint64_t(int64_t(std::llround(g_track_mesh.oy))));
		for (int k = 0; k < n_rings; ++k)
		{
			mixs(uint64_t(rings[k].level)); mixs(uint64_t(rings[k].cols)); mixs(uint64_t(rings[k].rows));
			mixs(uint64_t(int64_t(std::llround((rings[k].origin_x + cam.Xc) / std::max(rings[k].cell, 1e-6)))));
			mixs(uint64_t(int64_t(std::llround((rings[k].origin_y + cam.Yc) / std::max(rings[k].cell, 1e-6)))));
		}
		mixs(uint64_t(tree_instances));
		mixs(uint64_t(g_ground_built)); mixs(uint64_t(g_ground_taken)); mixs(uint64_t(g_land_levelled));
		mixs(uint64_t(int64_t(std::llround(g_exag * 100.0))));
		mixs(uint64_t(g_roads3d) | (uint64_t(g_trees) << 1) | (uint64_t(g_buildings) << 2) | (uint64_t(g_track_models) << 3));
	}
	const bool shadows = !use_pack && g.shadows_ready && g_shadows > 0 && sun.z > 0.035 && relief; // (a pack makes its own)
	if (shadows)
	{
		Timed timed(g_c_shadow);
		// The first hugs what the view looks at (its foreground, where a train is a few hundred
		// pixels long), the second covers the image the game has drawn, the third everything
		// that has models. Each is as deep as it has to be for what stands outside it to still
		// throw its shadow in.
		const double fl = std::sqrt(view.fwd.x * view.fwd.x + view.fwd.y * view.fwd.y);
		const double tilt01 = fl; // 0 looking straight down, towards 1 looking along the ground
		const double near_r = view.range_h * (0.80 + (1.0 - tilt01) * 1.1);
		const n3d::Vec3 near_c{ fl > 1e-6 ? -view.fwd.x / fl * 0.28 * view.range_h * tilt01 : 0.0, fl > 1e-6 ? -view.fwd.y / fl * 0.28 * view.range_h * tilt01 : 0.0, view.target_z };
		const n3d::Vec3 mid_c{ 0, 0, view.target_z };
		// (Since the models reach as far as the eye sees, the third stops at 4 km: drawn over all of
		// it, its texels were metres wide; and in a low view the second reaches out to five times the
		// first, where the image the game has drawn is only a strip at the eye's feet.)
		const double far_r = std::max(1.5 * view.range_w, std::min(obj_range * 1.05, 4000.0 * lat_scale));
		const double mid_r = std::min(std::max(1.35 * view.range_w, near_r * (1.0 + 4.0 * tilt01 * tilt01)), std::max(1.35 * view.range_w, 0.5 * far_r));
		const double radius[kShadowMaps] = { near_r, mid_r, far_r };
		const n3d::Vec3 centre[kShadowMaps] = { near_c, mid_c, mid_c };
		SceneConstants light = sc;
		// What is grown far off to stay a pixel or two wide (a track, a lamp post, a signal) throws
		// the shadow of its true size: grown, a post far away threw a shadow hundreds of metres long
		// at a low sun.
		light.cl2[3] = 0.f;
		ID3D11RenderTargetView *no_target = nullptr;
		ctx->PSSetShader(nullptr, nullptr, 0);
		ctx->RSSetState(g.rs_shadow);
		ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_on, 0);
		for (int i = 0; i < kShadowMaps; ++i)
		{
			// the square: its size up to the next of eight steps an octave, its middle on a grid of an
			// eighth of it fixed to the world (and its height to a metre or so)
			const double r_q = std::exp2(std::ceil(std::log2(std::max(radius[i], 1e-6)) * 8.0) / 8.0) * 1.125;
			const double grid = r_q / 8.0;
			const double wx = std::round((centre[i].x + cam.Xc) / grid), wy = std::round((centre[i].y + cam.Yc) / grid);
			const n3d::Vec3 at{ wx * grid - cam.Xc, wy * grid - cam.Yc, std::round(centre[i].z / std::max(view.zscale, 1e-9)) * view.zscale };
			const double depth = 6.0 * r_q + 4000.0 * view.zscale;
			// what the map would hold: the square, the sun (to a twentieth of a degree), and what stands still in it
			uint64_t key = 1469598103934665603ull;
			const auto mixk = [&key](uint64_t v) { key = (key ^ v) * 1099511628211ull; };
			mixk(uint64_t(i)); mixk(uint64_t(int64_t(wx))); mixk(uint64_t(int64_t(wy))); mixk(uint64_t(int64_t(std::llround(r_q * 1000.0))));
			mixk(uint64_t(int64_t(std::llround(at.z * 10.0))));
			for (const double v : { sun.x, sun.y, sun.z })
				mixk(uint64_t(int64_t(std::llround(v * 1150.0))));
			mixk(still_key);
			ShadowKeep &keep = g_shadow_keep[i];
			const bool can_keep = g.shadow_still_dsv[i] != nullptr;
			const bool kept = can_keep && keep.valid && keep.key == key;
			n3d::ShadowCascade c;
			if (kept)
			{
				// the cascade it was drawn for, moved with the camera since
				c = keep.c;
				const double dx = cam.Xc - keep.cx, dy = cam.Yc - keep.cy;
				for (int r = 0; r < 3; ++r)
				{
					c.vp[r * 4 + 3] += float(double(c.vp[r * 4 + 0]) * dx + double(c.vp[r * 4 + 1]) * dy);
					c.rows[r][3] += float(double(c.rows[r][0]) * dx + double(c.rows[r][1]) * dy);
				}
			}
			else
				c = n3d::shadow_cascade(sun, at, cam.Xc, cam.Yc, r_q, depth, int(kShadowSize[i]));
			memcpy(light.vp, c.vp, sizeof(light.vp));
			cull_m = light.vp;
			memcpy(sc.shm[i * 3], c.rows, sizeof(c.rows));
			sc.shp[i] = c.texel;
			ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &light, 0, 0);
			const D3D11_VIEWPORT svp = { 0, 0, float(kShadowSize[i]), float(kShadowSize[i]), 0, 1 };
			ctx->RSSetViewports(1, &svp);
			// The land is not in the maps: its own shadows come from the height field (smooth at
			// any zoom, where a map of a coarse mesh gave facets and blocks with hard edges).
			// And a map whose texels are wider than a house only blurs houses into a grey veil
			// over the whole town: things stand in the maps that are fine enough to show them.
			const bool things = double(c.texel) <= 6.0 * lat_scale, small_things = double(c.texel) <= 2.5 * lat_scale;
			const auto still = [&]() {
				if (!things)
					return;
				draw_railway(true);
				draw_buildings(true, -1);
				draw_roads(true);
				if (small_things)
					draw_trees(true); // where a map's texel is no wider than a crown
			};
			if (can_keep)
			{
				if (!kept)
				{
					ctx->OMSetRenderTargets(1, &no_target, g.shadow_still_dsv[i]);
					ctx->ClearDepthStencilView(g.shadow_still_dsv[i], D3D11_CLEAR_DEPTH, 1.0f, 0);
					still();
					keep.key = key; keep.c = c; keep.cx = cam.Xc; keep.cy = cam.Yc; keep.valid = true;
					++g_shadow_drawn;
				}
				else
					++g_shadow_kept;
				ctx->OMSetRenderTargets(1, &no_target, nullptr);
				ctx->CopyResource(g.shadow_tex[i], g.shadow_still_tex[i]);
				ctx->OMSetRenderTargets(1, &no_target, g.shadow_dsv[i]);
			}
			else
			{
				ctx->OMSetRenderTargets(1, &no_target, g.shadow_dsv[i]);
				ctx->ClearDepthStencilView(g.shadow_dsv[i], D3D11_CLEAR_DEPTH, 1.0f, 0);
				still();
				++g_shadow_drawn;
			}
			// what moves, every frame
			if (things)
			{
				draw_cars(true);
				draw_avatar(true);
				if (small_things)
				{
					draw_traffic(true);
					draw_boats(true);
				}
			}
		}
		sc.shp[3] = 1.f;
		ctx->OMSetRenderTargets(1, &no_target, nullptr);
		cull_m = view.vp;
	}
	// The platforms' lamps after dark: their light seen from above round the eye (texels of 0.6 to 3 m),
	// with how high each is (scene_hlsl.h platform_light; a shader pack's capture lights by it too)
	const bool plamps = have_tracks && g.track_solid > 0 && g.n_plamps > 0 && g.plamp_rtv != nullptr && g_lights && dark > 0.01;
	sc.plm[3] = 0.f;
	if (plamps)
	{
		const double half = std::clamp(view.dist / lat_scale, 300.0, 1500.0) * lat_scale, texel = 2.0 * half / kPlampMap;
		const double lx = std::round((cam.Xc + view.eye.x) / (8.0 * texel)) * 8.0 * texel, ly = std::round((cam.Yc + view.eye.y) / (8.0 * texel)) * 8.0 * texel;
		const double metre = lat_scale * ts.vunit / 2.6; // (the railway's things are drawn true to scale up to a point: tracks.h vertical units)
		sc.plm[0] = float(lx - cam.Xc); sc.plm[1] = float(ly - cam.Yc); sc.plm[2] = float(1.0 / half); sc.plm[3] = float(dark);
		sc.plm2[0] = float(metre); sc.plm2[1] = float(view.target_z); sc.plm2[2] = float(9.0 * metre); sc.plm2[3] = 0.f;
	}
	ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
	{
		ID3D11ShaderResourceView *none = nullptr;
		ctx->PSSetShaderResources(34, 1, &none);
		ctx->GSSetShaderResources(34, 1, &none);
	}
	if (plamps)
	{
		g_gpu.mark(ctx, "platform lamps");
		const FLOAT clear[4] = { 0.f, -1000.f, 0.f, 0.f };
		ctx->ClearRenderTargetView(g.plamp_rtv, clear);
		const D3D11_VIEWPORT pvp = { 0, 0, float(kPlampMap), float(kPlampMap), 0, 1 };
		ctx->OMSetRenderTargets(1, &g.plamp_rtv, nullptr);
		ctx->RSSetViewports(1, &pvp);
		ctx->RSSetState(g.rs);
		ctx->OMSetBlendState(g.bs_max, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		ctx->IASetInputLayout(g.il_plamp);
		const UINT pst[2] = { 2 * sizeof(float), sizeof(n3d::TrackVertex) }, pof[2] = { 0, 0 };
		ID3D11Buffer *pvb[2] = { g.vb_corners, g.vb_plamps };
		ctx->IASetVertexBuffers(0, 2, pvb, pst, pof);
		ctx->VSSetShader(g.vs_plamp_map, nullptr, 0);
		ctx->GSSetShader(nullptr, nullptr, 0);
		ctx->PSSetShader(g.ps_plamp_map, nullptr, 0);
		ctx->DrawInstanced(4, g.n_plamps, 0, 0);
		ID3D11RenderTargetView *no_rt = nullptr;
		ctx->OMSetRenderTargets(1, &no_rt, nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		g_plamps_drawn = int(g.n_plamps);
	}
	else
		g_plamps_drawn = 0;
	ID3D11ShaderResourceView *const plamp_view = plamps ? g.plamp_srv : nullptr;
	ctx->PSSetShaderResources(34, 1, &plamp_view);

	// ---- the picture
	// t0 live image (set per pass), t1-t3 remembered patches, t4 noise, t5 ground heights, t7 track mask, t8, t9 the railway's layers, t10-t12 shadows, t13 the game's icon pictures, t14 the label layer, t15 station names
	ID3D11ShaderResourceView *srvs[kSrvSlots] = { nullptr,
		mem ? g.mem[0].srv[g.mem[0].cur] : nullptr, mem ? g.mem[1].srv[g.mem[1].cur] : nullptr, mem ? g.mem[2].srv[g.mem[2].cur] : nullptr,
		g.noise_srv, g.height_srv, nullptr, sc.trk[0] > 0 ? g.mask_srv : nullptr, have_rail ? g.rail_srv : nullptr, have_icons ? g.icon_srv : nullptr,
		shadows ? g.shadow_srv[0] : nullptr, shadows ? g.shadow_srv[1] : nullptr, shadows ? g.shadow_srv[2] : nullptr, g_icon_art_srv,
		have_labels ? g.label_srv : nullptr, g.name_srv, ground ? g.gnd_page_srv : nullptr, ground ? g.gnd_tex_srv : nullptr, ground ? g.gnd_hgt_srv : nullptr,
		sc.wmk[3] > 0 ? g.wmask_srv : nullptr, tree_instances > 0 ? g.tree_field_srv[0] : nullptr, tree_instances > 0 ? g.tree_field_srv[1] : nullptr };
	srvs[24] = vs_srvs[24];
	srvs[25] = sc.sty[3] > 0 ? g.real_lut_srv : nullptr;
	srvs[26] = sc.wmk[3] > 0 ? g.wnear_srv : nullptr;
	srvs[28] = g.leaf_srv;
	srvs[29] = g.mat_col_srv; srvs[30] = g.mat_nrm_srv; srvs[31] = g.room_srv; srvs[32] = g.mat_fac_srv;

	// ---- with a shader pack: the world's triangles to it (and to the depth buffer), the land's
	// colours, the pack's picture back over the game's; then what goes over the world, as always
	bool packed = false;
	if (use_pack)
	{
		const LARGE_INTEGER pack_t0 = [] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t; }();
		g_gpu.mark(ctx, "shader pack: the scene to it");
		std::string err;
		// the capture buffers, with room for what the last frames wrote
		ID3D11Buffer *cap[n3d::iris::kCapSlots] = {};
		bool have_cap = true;
		for (int k = 0; k < n3d::iris::kCapSlots && have_cap; ++k)
		{
			have_cap = (cap[k] = g_pack->capture(k, g_pk.room_wanted[k], err)) != nullptr;
			if (have_cap && g_pack->capture_room(k) < g_pk.room_wanted[k])
			{
				// (the card had no room for more: the buffer there is kept, and that much is not asked for again)
				g_pk.room_refused[k] = g_pk.room_wanted[k];
				g_pk.room_wanted[k] = g_pack->capture_room(k);
			}
		}
		ID3D11Texture2D *land = have_cap ? g_pack->land(kPackLand, err) : nullptr;
		if (land != nullptr && land != g_pk.land_of)
		{
			safe_release(g_pk.land_rtv);
			safe_release(g_pk.land_srv);
			D3D11_RENDER_TARGET_VIEW_DESC rd = {};
			rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
			sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			sd.Texture2D.MipLevels = UINT(-1);
			if (FAILED(dev->CreateRenderTargetView(land, &rd, &g_pk.land_rtv)) || FAILED(dev->CreateShaderResourceView(land, &sd, &g_pk.land_srv)))
				land = nullptr, err = "no views of the land's picture";
			g_pk.land_of = land;
			g_pk.land_key = 0;
		}
		if (have_cap && land != nullptr)
		{
			CapConstants k = {};
			pack_constants(cam, view, lat_scale, k);
			uint64_t land_key = 0;
			pack_land_layout(cam, view, lat_scale, k, land_key);
			k.view[0] = 0.5f * float(td.Width);
			k.view[1] = 0.5f * float(td.Height);
			k.view[2] = 320.f;  // (most packs' shadows reach 128 to 256 blocks)
			k.view[3] = 0.25f;  // a quarter of a pixel
			// The street lamps' light, after dark: from above, round the eye (its texels a metre or two;
			// as far out as the view is from what it looks at, half a kilometre to two)
			const bool lamps = have_buildings && g_lights && dark > 0.01 && g.il_lamp != nullptr;
			{
				const double half = std::clamp(1.5 * view.dist / lat_scale, 500.0, 2000.0) * lat_scale;
				const double texel = 2.0 * half / kPackLampMap;
				const double lx = std::round((cam.Xc + view.eye.x) / (8.0 * texel)) * 8.0 * texel, ly = std::round((cam.Yc + view.eye.y) / (8.0 * texel)) * 8.0 * texel;
				k.lamp[0] = float(lx - cam.Xc);
				k.lamp[1] = float(ly - cam.Yc);
				k.lamp[2] = float(1.0 / half);
				k.lamp[3] = lamps ? float(dark) : 0.f;
			}
			ctx->UpdateSubresource(g_pk.cb_cap, 0, nullptr, &k, 0, 0);
			{
				const FLOAT zero[4] = { 0, 0, 0, 0 };
				ctx->ClearRenderTargetView(g_pk.lamp_rtv, zero);
				if (lamps)
				{
					const D3D11_VIEWPORT lvp = { 0, 0, float(kPackLampMap), float(kPackLampMap), 0, 1 };
					ctx->OMSetRenderTargets(1, &g_pk.lamp_rtv, nullptr);
					ctx->RSSetViewports(1, &lvp);
					ctx->RSSetState(g.rs);
					ctx->OMSetBlendState(g.bs_add, factor_none(), 0xffffffff);
					ctx->OMSetDepthStencilState(g.dss_off, 0);
					ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
					ctx->IASetInputLayout(g.il_lamp);
					ctx->VSSetShader(g_pk.vs_lamp_light, nullptr, 0);
					ctx->VSSetConstantBuffers(2, 1, &g_pk.cb_cap);
					ctx->PSSetShader(g_pk.ps_lamp_light, nullptr, 0);
					const UINT ls[2] = { 2 * sizeof(float), sizeof(n3d::LampInstance) }, lo[2] = { 0, 0 };
					for (const TileDraw &d : g_tile_draws)
					{
						if (d.t->lamps == nullptr)
							continue;
						tc.o[0] = d.ox; tc.o[1] = d.oy;
						ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &tc, 0, 0);
						ID3D11Buffer *lvbs[2] = { g.vb_corners, d.t->lamps };
						ctx->IASetVertexBuffers(0, 2, lvbs, ls, lo);
						ctx->DrawInstanced(4, d.t->n_lamps, 0, 0);
					}
					ID3D11RenderTargetView *none = nullptr;
					ctx->OMSetRenderTargets(1, &none, nullptr);
					ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				}
			}
			// What each buffer is to hold: as much as the latest frames known wrote, and some more (all
			// of it for the replay host, which waits for this frame's counts). Cleared that far: the pack
			// draws that far, what was not written is zeros, triangles of no size.
			const int ring = int(g_frame % kPackRing);
			if (g_pk.query_out[ring])
				pack_read_counts(ctx, ring, true); // (four frames late: wait for it rather than lose it)
			uint32_t draw_n[n3d::iris::kCapSlots] = {};
			ctx->IASetInputLayout(nullptr);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
			ctx->VSSetShader(g_pk.vs_zero, nullptr, 0);
			ctx->GSSetShader(g_pk.gs_zero, nullptr, 0);
			ctx->PSSetShader(nullptr, nullptr, 0);
			for (int s = 0; s < n3d::iris::kCapSlots; ++s)
			{
				const uint32_t room = g_pack->capture_room(s);
				const uint64_t seen = std::max(g_pk.slot_hist[0][s], g_pk.slot_hist[1][s]);
				draw_n[s] = g_test_wait ? room : uint32_t(std::min<uint64_t>(room, seen + seen / 6 + 3072));
				const UINT so_offset = 0;
				ctx->SOSetTargets(1, &cap[s], &so_offset);
				ctx->Draw(draw_n[s], 0);
			}
			ctx->SOSetTargets(0, nullptr, nullptr);
			ctx->GSSetShader(nullptr, nullptr, 0);
			// the world's draws, through the capture shaders: to the buffers, and to the depth buffer
			ID3D11RenderTargetView *no_target = nullptr;
			ctx->OMSetRenderTargets(1, &no_target, g.depth_dsv);
			ctx->ClearDepthStencilView(g.depth_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
			ctx->RSSetViewports(1, &vp);
			ctx->RSSetState(g.rs);
			ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
			ctx->OMSetDepthStencilState(g.dss_on, 0);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ctx->PSSetShader(nullptr, nullptr, 0);
			ctx->VSSetShaderResources(0, kSrvSlots, vs_srvs);
			ID3D11Buffer *gcb[3] = { g.cb_scene, g.cb_tile, g_pk.cb_cap };
			ctx->GSSetConstantBuffers(0, 3, gcb);
			ctx->GSSetSamplers(0, kSamplerSlots, samplers);
			ctx->GSSetShaderResources(0, kSrvSlots, srvs);
			ctx->GSSetShaderResources(27, 1, &g_pk.lamp_srv);
			ctx->GSSetShaderResources(34, 1, &plamp_view);
			g_cap = PackCapture();
			g_cap.on = true;
			int bound_slot = -1;
			bool slot_begun[n3d::iris::kCapSlots] = {};
			const auto category = [&](int c, const auto &draw) {
				if (kPackSlotOf[c] != bound_slot)
				{
					// (a buffer bound again later in the frame, as the figure's for the entities, goes on
					// after what is already in it: from the start it would write over the trains)
					bound_slot = kPackSlotOf[c];
					const UINT so_offset = slot_begun[bound_slot] ? UINT(-1) : 0;
					slot_begun[bound_slot] = true;
					ctx->SOSetTargets(1, &cap[bound_slot], &so_offset);
				}
				g_cap.cat = c;
				if (g_test_wait)
					g_gpu.mark(ctx, kPackCatMark[c]); // (the replay host: the cost of each)
				ctx->Begin(g_pk.query[ring][c]);
				draw();
				ctx->End(g_pk.query[ring][c]);
			};
			category(kPkLand, [&] { draw_ground(true); });
			category(kPkTrack, [&] { draw_railway(true); });
			category(kPkFar, [&] {
				if (!ts.far_ok)
					return;
				const UINT fstride = sizeof(n3d::FarVertex);
				ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &frc, 0, 0);
				ctx->IASetInputLayout(g.il_far);
				ctx->IASetVertexBuffers(0, 1, &g.vb_far, &fstride, &offset);
				ctx->IASetIndexBuffer(g.ib_far, DXGI_FORMAT_R32_UINT, 0);
				ctx->VSSetShader(g.vs_track_far, nullptr, 0);
				cap_vs(ctx, g.vs_track_far);
				ctx->DrawIndexed(g.far_idx, 0, 0);
				cap_drawn(g.far_idx);
			});
			category(kPkRoads, [&] { draw_roads(true); });
			category(kPkLamps, [&] {
				// the street lamps' poles and heads, from their instances (points: the capture shader makes them)
				if (!have_buildings || !g_lights || g.il_lamp == nullptr)
					return;
				ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
				ctx->IASetInputLayout(g.il_lamp);
				ctx->VSSetShader(g_pk.vs_lamp, nullptr, 0);
				cap_vs(ctx, g_pk.vs_lamp);
				const UINT ls[2] = { 2 * sizeof(float), sizeof(n3d::LampInstance) }, lo[2] = { 0, 0 };
				for (const TileDraw &d : g_tile_draws)
				{
					if (d.t->lamps == nullptr || !tile_seen(d))
						continue;
					tc.o[0] = d.ox; tc.o[1] = d.oy;
					ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &tc, 0, 0);
					ID3D11Buffer *lvbs[2] = { g.vb_corners, d.t->lamps };
					ctx->IASetVertexBuffers(0, 2, lvbs, ls, lo);
					ctx->DrawInstanced(1, d.t->n_lamps, 0, 0);
					cap_drawn(uint64_t(d.t->n_lamps) * 60);
				}
				ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			});
			category(kPkTrees, [&] { draw_trees(true); }); // (last of its buffer: a buffer too small loses trees first)
			category(kPkCars, [&] { draw_cars(true); });
			category(kPkTraffic, [&] { draw_traffic(true); });
			category(kPkBoats, [&] { draw_boats(true); });
			category(kPkWater, [&] {
				if (ground)
					draw_ground(true);
			});
			category(kPkGlass, [&] { draw_models(true, true); });
			category(kPkBuildings, [&] { draw_buildings(true, n3d::bfam::render); });
			category(kPkBrick, [&] { draw_buildings(true, n3d::bfam::brick); });
			category(kPkGlassWalls, [&] { draw_buildings(true, n3d::bfam::glass); });
			category(kPkRoofs, [&] { draw_buildings(true, n3d::bfam::roof); });
			category(kPkPitched, [&] { draw_buildings(true, n3d::bfam::pitched); });
			category(kPkAvatar, [&] { draw_avatar(true); });
			category(kPkTrackBed, [&] { draw_railway(true); });
			g_cap.on = false;
			g_pk.query_out[ring] = true;
			g_pk.query_frame[ring] = g_frame;
			ctx->SOSetTargets(0, nullptr, nullptr);
			ctx->GSSetShader(nullptr, nullptr, 0);
			ctx->GSSetShaderResources(0, kSrvSlots, null_srvs);
			ID3D11ShaderResourceView *no_lamps = nullptr;
			ctx->GSSetShaderResources(27, 1, &no_lamps);
			ID3D11Buffer *no_cb[3] = {};
			ctx->GSSetConstantBuffers(0, 3, no_cb);
			ctx->RSSetState(g.rs);
			g_pack_sent = g_cap.sent;
			// the counts that have come back (this frame's for the replay host), the newest last
			for (int back = kPackRing - 1; back >= 0; --back)
				pack_read_counts(ctx, int((g_frame + kPackRing - uint64_t(back)) % kPackRing), g_test_wait && back == 0);
			if (g_test_wait)
				for (int s = 0; s < n3d::iris::kCapSlots; ++s)
					draw_n[s] = std::min(draw_n[s], g_pk.slot_hist[0][s]);
			// a buffer that had too little room gets more (from the next frame)
			g_pack_overflow = false;
			for (int s = 0; s < n3d::iris::kCapSlots; ++s)
			{
				const uint32_t need = g_pk.slot_hist[0][s];
				if (need > g_pack->capture_room(s))
				{
					g_pack_overflow = true;
					uint32_t want = uint32_t(std::min<uint64_t>(kPackRoomMost[s], uint64_t(need) + need / 2));
					if (g_pk.room_refused[s] != 0)
						want = std::min(want, g_pk.room_refused[s] - std::min(g_pk.room_refused[s], g_pk.room_refused[s] / 8)); // (less than was refused, or nothing more)
					if (want > g_pack->capture_room(s))
						g_pk.room_wanted[s] = want;
				}
			}
			std::vector<n3d::iris::CapRange> ranges;
			for (int s = 0; s < n3d::iris::kCapSlots; ++s)
			{
				n3d::iris::CapRange r;
				r.slot = s;
				r.count = draw_n[s] / 3 * 3;
				g_pack_drawn[s] = r.count;
				ranges.push_back(r);
			}
			// the land's colours, when where it lies or what it shows has changed
			g_gpu.mark(ctx, "shader pack: the land's picture");
			{
				const auto mix = [&land_key](uint64_t v) { land_key = (land_key ^ v) * 1099511628211ull; };
				mix(uint64_t(g_ground_taken)); mix(uint64_t(g_ground_built)); mix(uint64_t(ground)); mix(uint64_t(int64_t(std::llround(double(sc.look[0]) * 1000.0))));
				mix(uint64_t(sc.sty[3] > 0)); mix(uint64_t(ground ? 0 : g_frame / 30)); // (the old ground follows the game's picture)
			}
			if (land_key != g_pk.land_key)
			{
				g_pk.land_key = land_key;
				++g_pk.land_drawn;
				const D3D11_VIEWPORT lvp = { 0, 0, float(kPackLand), float(kPackLand), 0, 1 };
				ctx->OMSetRenderTargets(1, &g_pk.land_rtv, nullptr);
				ctx->RSSetViewports(1, &lvp);
				ctx->OMSetDepthStencilState(g.dss_off, 0);
				ctx->IASetInputLayout(nullptr);
				ctx->VSSetShader(g.vs_full, nullptr, 0);
				ctx->PSSetShader(g_pk.ps_land, nullptr, 0);
				ctx->PSSetConstantBuffers(2, 1, &g_pk.cb_cap);
				ctx->PSSetShaderResources(0, kSrvSlots, srvs);
				ctx->PSSetShaderResources(0, 1, &g.world_srv);
				ctx->Draw(3, 0);
				ctx->OMSetRenderTargets(1, &no_target, nullptr);
				ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
				ctx->GenerateMips(g_pk.land_srv);
			}
			// the pack
			g_gpu.mark(ctx, "shader pack: the pack (OpenGL)");
			ctx->Flush();
			const double ls = 1.0 / lat_scale;
			n3d::iris::SceneSnapshot snap;
			snap.origin_epoch = g_pack_origin.epoch;
			const double o3[3] = { double(k.o[0]), double(k.o[1]), double(k.o[3]) };
			const double eye3[3] = { view.eye.x, view.eye.y, view.eye.z }, fwd3[3] = { view.fwd.x, view.fwd.y, view.fwd.z };
			for (int i = 0; i < 3; ++i)
			{
				snap.eye[i] = (eye3[i] - o3[i]) * ls;
				snap.look_at[i] = snap.eye[i] + fwd3[i];
			}
			snap.fov_y = float(view.fov_deg);
			snap.near_plane = float(view.zn * ls);
			snap.far_plane = float(view.zf * ls);
			snap.sun_dir[0] = float(sun.x); snap.sun_dir[1] = float(sun.y); snap.sun_dir[2] = float(sun.z);
			snap.day = g_sun_doy;
			snap.seconds = g_time;
			snap.rain = sc.wth[1];
			snap.thunder = float(std::clamp((g_weather - 0.88) / 0.12, 0.0, 1.0));
			snap.overcast = sc.wth[0];
			snap.wet = sc.wth[2];
			// the point looked at on the ground (the orbit's target; standing in the view, 120 m ahead): the
			// pack's shadow map is centred there, and rain falls round it
			{
				n3d::Vec3 f = view.eye + view.fwd * view.dist;
				if (view.first_person)
				{
					const double hl = std::hypot(view.fwd.x, view.fwd.y), reach = 120.0 * lat_scale;
					f = { view.eye.x + (hl > 1e-6 ? view.fwd.x / hl : 0.0) * reach, view.eye.y + (hl > 1e-6 ? view.fwd.y / hl : 1.0) * reach, view.target_z };
				}
				const double f3[3] = { f.x, f.y, f.z };
				for (int i = 0; i < 3; ++i)
					snap.focus[i] = (f3[i] - o3[i]) * ls;
				snap.has_focus = true;
			}
			const double up_mc[3] = { view.up.x, view.up.z, -view.up.y };
			const bool ok = g_pack->frame(snap, up_mc, ranges, dark > 0.3 ? float(tc.p[2] * dark) : 0.f, err, &g_board_pack, g_board_revision);
			for (const std::string &n : g_pack->notes)
				logf("shader pack: %s", n.c_str());
			g_pack->notes.clear();
			if (ok)
			{
				// its picture over the game's (the depth buffer keeps the world's, for what goes over it)
				g_gpu.mark(ctx, "shader pack: its picture");
				ctx->OMSetRenderTargets(1, &rtv, g.depth_dsv);
				ctx->RSSetViewports(1, &vp);
				ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
				ctx->OMSetDepthStencilState(g.dss_off, 0);
				ctx->IASetInputLayout(nullptr);
				ctx->VSSetShader(g.vs_full, nullptr, 0);
				ctx->PSSetShader(g.ps_copy, nullptr, 0);
				ID3D11ShaderResourceView *pic = g_pack->picture();
				ctx->PSSetShaderResources(0, 1, &pic);
				ctx->Draw(3, 0);
				ID3D11ShaderResourceView *none = nullptr;
				ctx->PSSetShaderResources(0, 1, &none);
				packed = true;
				++g_pack_frames;
			}
			else
			{
				g_pack_failed = err.empty() ? "a frame failed" : err;
				g_pack_status = "NOT in use: " + g_pack_failed + " (the add-on's own look instead)";
				logf("shader pack: %s", g_pack_status.c_str());
				close_pack();
			}
		}
		else
		{
			g_pack_failed = err.empty() ? "no capture buffers" : err;
			g_pack_status = "NOT in use: " + g_pack_failed + " (the add-on's own look instead)";
			logf("shader pack: %s", g_pack_status.c_str());
			close_pack();
		}
		LARGE_INTEGER pack_t1;
		QueryPerformanceCounter(&pack_t1);
		g_pack_cpu_ms += double(pack_t1.QuadPart - pack_t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
	}

	ctx->OMSetRenderTargets(1, &rtv, g.depth_dsv);
	if (!packed)
		ctx->ClearDepthStencilView(g.depth_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
	ctx->RSSetViewports(1, &vp);
	ctx->RSSetState(g.rs);
	ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
	ctx->PSSetShaderResources(0, kSrvSlots, srvs);

	if (!packed)
	{
		// sky: one triangle covering the target
		g_gpu.mark(ctx, "sky and clouds");
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->VSSetShader(g.vs_full, nullptr, 0);
		ctx->PSSetShader(g.ps_sky, nullptr, 0);
		ctx->Draw(3, 0);

		g_gpu.mark(ctx, "ground");
		draw_ground(false);
		// the roads in 3D, on the ground and on their decks
		g_gpu.mark(ctx, "roads");
		draw_roads(false);
	}
	g_gpu.mark(ctx, "tunnels, far track");
	// Tunnels: tubes seen through the ground, and only through the ground: drawn now, before
	// anything that stands on it, which then covers them as it covers the ground. (Drawn last,
	// they showed through buildings and trains too, as long thin lines across the city.)
	g_track_tris = 0;
	if (g_underground && have_tracks && g.track_idx > g.track_planned)
	{
		const UINT tstride = sizeof(n3d::TrackVertex);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
		ctx->OMSetBlendState(g.bs_alpha, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_behind, 0);
		ctx->IASetInputLayout(g.il_track);
		ctx->IASetVertexBuffers(0, 1, &g.vb_track, &tstride, &offset);
		ctx->IASetIndexBuffer(g.ib_track, DXGI_FORMAT_R32_UINT, 0);
		ctx->VSSetShader(g.vs_track, nullptr, 0);
		ctx->PSSetShader(g.ps_track_ghost, nullptr, 0);
		ctx->DrawIndexed(g.track_idx - g.track_planned, g.track_planned, 0);
		g_track_tris += int((g.track_idx - g.track_planned) / 3);
	}
	// the signals and signs of tunnel tracks: down in the tunnel, seen through the ground like it
	if (g_underground && cars_ready && under_count > 0 && g.bs_see != nullptr)
	{
		const UINT cstride = sizeof(n3d::CarVertex);
		const FLOAT see[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &crc, 0, 0);
		ctx->OMSetBlendState(g.bs_see, see, 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_behind, 0);
		ctx->IASetInputLayout(g.il_car);
		ctx->IASetVertexBuffers(0, 1, &g.vb_car, &cstride, &offset);
		ctx->IASetIndexBuffer(g.ib_car, DXGI_FORMAT_R32_UINT, 0);
		ctx->VSSetShader(g.vs_car, nullptr, 0);
		ctx->PSSetShader(g.ps_car, nullptr, 0);
		ctx->DrawIndexed(under_count, under_first, 0);
	}

	// the railway beyond the image: ribbons to the horizon
	g_far_tris = 0;
	if (ts.far_ok && !packed)
	{
		const UINT fstride = sizeof(n3d::FarVertex);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &frc, 0, 0);
		ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_on, 0);
		ctx->IASetInputLayout(g.il_far);
		ctx->IASetVertexBuffers(0, 1, &g.vb_far, &fstride, &offset);
		ctx->IASetIndexBuffer(g.ib_far, DXGI_FORMAT_R32_UINT, 0);
		ctx->VSSetShader(g.vs_track_far, nullptr, 0);
		ctx->PSSetShader(g.ps_track_far, nullptr, 0);
		ctx->DrawIndexed(g.far_idx, 0, 0);
		g_far_tris = int(g.far_idx / 3);
	}

	// trees on vegetated ground
	g_tree_cells = tree_instances;
	if (!packed)
	{
		g_gpu.mark(ctx, "trees");
		draw_trees(false);
		g_gpu.mark(ctx, "railway, trains");
		draw_railway(false);
		draw_cars(false);
		draw_avatar(false);
	}
	if (cars_ready && g_lights && sun.z < 0.04 && under_first > car_solid)
	{
		// the trains' lamps on the track ahead (the cars' buffers bound again: the figure, or the cars' own
		// models, were drawn since)
		{
			const UINT cstride = sizeof(n3d::CarVertex);
			ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &crc, 0, 0);
			ctx->IASetInputLayout(g.il_car);
			ctx->IASetVertexBuffers(0, 1, &g.vb_car, &cstride, &offset);
			ctx->IASetIndexBuffer(g.ib_car, DXGI_FORMAT_R32_UINT, 0);
			ctx->VSSetShader(g.vs_car, nullptr, 0);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		}
		ctx->OMSetBlendState(g.bs_add, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_test, 0);
		ctx->PSSetShader(g.ps_car_glow, nullptr, 0);
		ctx->DrawIndexed(under_first - car_solid, car_solid, 0);
	}

	// buildings, then the street lamps once it gets dark
	g_tiles_drawn = 0;
	g_lamps_drawn = 0;
	if (!packed)
	{
		g_gpu.mark(ctx, "buildings");
		draw_buildings(false, -1);
		g_gpu.mark(ctx, "traffic, boats, lamps");
		draw_traffic(false);
		draw_boats(false);
		// the glass of the cars with models of their own, over everything opaque
		draw_models(false, true);
	}
	// planned track (phase three): built as it would be, drawn see-through over everything solid
	if (have_tracks && g.track_planned > g.track_solid && g.ps_track_plan != nullptr && g.bs_glass != nullptr)
	{
		const UINT tstride = sizeof(n3d::TrackVertex);
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &trc, 0, 0);
		ctx->IASetInputLayout(g.il_track);
		ctx->IASetVertexBuffers(0, 1, &g.vb_track, &tstride, &offset);
		ctx->IASetIndexBuffer(g.ib_track, DXGI_FORMAT_R32_UINT, 0);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(g.vs_track, nullptr, 0);
		ctx->PSSetShader(g.ps_track_plan, nullptr, 0);
		ctx->OMSetBlendState(g.bs_glass, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_test, 0);
		ctx->DrawIndexed(g.track_planned - g.track_solid, g.track_solid, 0);
		g_track_tris += int((g.track_planned - g.track_solid) / 3);
	}
	if (boats_total > 0)
	{
		// the wakes of the boats under way, laid over the water
		const UINT strides[2] = { sizeof(n3d::BoatModelVertex), 32 }, offsets[2] = { 0, 0 };
		ID3D11Buffer *vbs[2] = { g.wake_vb, g.boat_inst };
		ctx->OMSetBlendState(g.bs_alpha, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_test, 0);
		ctx->IASetInputLayout(g.il_boat);
		ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
		ctx->IASetIndexBuffer(g.wake_ib, DXGI_FORMAT_R16_UINT, 0);
		ctx->VSSetShader(g.vs_wake, nullptr, 0);
		ctx->PSSetShader(g.ps_wake, nullptr, 0);
		ctx->DrawIndexedInstanced(6, boats_total, 0, 0, 0);
		ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_on, 0);
	}
	if (have_buildings && g_lights && dark > 0.01)
	{
		const UINT strides[2] = { 2 * sizeof(float), sizeof(n3d::LampInstance) }, offsets[2] = { 0, 0 };
		ctx->OMSetBlendState(g.bs_add, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_test, 0);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		ctx->IASetInputLayout(g.il_lamp);
		ctx->PSSetShader(g.ps_lamp, nullptr, 0);
		for (int pass = packed ? 1 : 0; pass < 2; ++pass) // (a shader pack lights the ground under them itself)
		{
			ctx->VSSetShader(pass == 0 ? g.vs_lamp_pool : g.vs_lamp_bulb, nullptr, 0);
			for (const TileDraw &d : g_tile_draws)
			{
				if (d.t->lamps == nullptr || !tile_seen(d))
					continue;
				tc.o[0] = d.ox; tc.o[1] = d.oy;
				ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &tc, 0, 0);
				ID3D11Buffer *vbs[2] = { g.vb_corners, d.t->lamps };
				ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
				ctx->DrawInstanced(4, d.t->n_lamps, 0, 0);
				g_lamps_drawn += pass == 0 ? int(d.t->n_lamps) : 0;
			}
		}
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	}
	// the rain: drops falling in the air about the eye, in the scene (a shader pack has its own, from
	// the drops the bridge hands it)
	g_rain_drops = 0;
	if (!packed && sc.wth[1] > 0.02 && g.vs_rain3d != nullptr && g.ps_rain3d != nullptr)
	{
		g_gpu.mark(ctx, "rain");
		const double ls = view.exaggeration > 0 ? view.zscale / view.exaggeration : 1.0;
		const n3d::Vec3 f = view.first_person ? n3d::Vec3{ view.eye.x, view.eye.y, view.target_z } : view.eye + view.fwd * view.dist;
		TileConstants rc = {};
		rc.o[0] = float(f.x); rc.o[1] = float(f.y); rc.o[2] = float(view.target_z); rc.o[3] = float(ls);
		// the wind: a breeze in the rain, a gale in a storm (from the north-west here, turning slowly)
		const double storm = std::clamp((g_weather - 0.85) / 0.15, 0.0, 1.0), wa = 2.4 + 0.3 * std::sin(g_time / 300.0);
		const double wind = 0.8 + 6.0 * storm;
		rc.p[0] = sc.wth[1]; rc.p[1] = float(std::cos(wa) * wind); rc.p[2] = float(-std::sin(wa) * wind);
		rc.p[3] = float(std::max(0.0, view.eye.z - view.target_z) / ls);
		{
			// the ground's shell: its cells some fourteen pixels across where it is seen
			const double away = std::sqrt((f.x - view.eye.x) * (f.x - view.eye.x) + (f.y - view.eye.y) * (f.y - view.eye.y) + (f.z - view.eye.z) * (f.z - view.eye.z)) / ls;
			const double px = 2.0 * view.tan_half / std::max(1.0, double(td.Height));
			rc.q[0] = float(std::clamp(away * px * 14.0, 1.5, 40.0)); // (128 of them: a square some 1800 pixels across where it is looked at)
		}
		ctx->UpdateSubresource(g.cb_tile, 0, nullptr, &rc, 0, 0);
		ctx->OMSetBlendState(g.bs_alpha, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_test, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		ctx->VSSetShader(g.vs_rain3d, nullptr, 0);
		ctx->PSSetShader(g.ps_rain3d, nullptr, 0);
		ctx->DrawInstanced(4, 4 * 16384, 0, 0);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_on, 0);
		g_rain_drops = int(4 * 16384 * sc.wth[1]);
	}
	// light traced on the screen: ambient occlusion and the water's mirror (shader model 5)
	g_gpu.mark(ctx, "AO, reflections");
	const bool post = !packed && g_show_pitch < 87.5 && (g_ao > 0 || g_reflect > 0) && g.depth_srv != nullptr && g.ao_rtv != nullptr && dev->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0;
	if (post && g.post_samples != td.SampleDesc.Count)
	{
		safe_release(g.ps_ao); safe_release(g.ps_compose);
		const D3D_SHADER_MACRO defs[] = { { "POST_SM5", "1" }, { "DEPTH_MS", td.SampleDesc.Count > 1 ? "1" : "0" }, { nullptr, nullptr } };
		ID3DBlob *a = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "ps_ao", "ps_5_0", defs);
		ID3DBlob *c = compile(n3d::kSceneShader, sizeof(n3d::kSceneShader) - 1, "ps_compose", "ps_5_0", defs);
		if (!(a && c && SUCCEEDED(dev->CreatePixelShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &g.ps_ao)) &&
			SUCCEEDED(dev->CreatePixelShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &g.ps_compose))))
		{
			safe_release(g.ps_ao); safe_release(g.ps_compose);
		}
		safe_release(a); safe_release(c);
		g.post_samples = td.SampleDesc.Count;
		logf("gfx: light traced on the screen %s", g.ps_compose != nullptr ? "ready" : "could NOT be made");
	}
	const bool traced = post && g.ps_compose != nullptr;
	const bool glowing = !packed && g_style > 0 && g_glow > 0 && g.ps_glow != nullptr && g.bs_screen != nullptr && g_show_pitch < 87.5;
	if (traced || glowing)
	{
		// the finished picture into tex0, with its mips
		ID3D11ShaderResourceView *none = nullptr;
		ctx->PSSetShaderResources(0, 1, &none);
		ID3D11RenderTargetView *no_target = nullptr;
		ctx->OMSetRenderTargets(1, &no_target, nullptr);
		if (td.SampleDesc.Count > 1)
			ctx->ResolveSubresource(g.world_tex, 0, tex, 0, fmt);
		else
			ctx->CopySubresourceRegion(g.world_tex, 0, 0, 0, 0, tex, 0, nullptr);
		ctx->GenerateMips(g.world_srv);
	}
	if (traced)
	{
		sc.prj[2] = float(0.75 * g_ao); sc.prj[3] = float(g_reflect);
		ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &sc, 0, 0);
		ID3D11ShaderResourceView *none = nullptr;
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(g.vs_full, nullptr, 0);
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->OMSetBlendState(g.bs, factor_none(), 0xffffffff);
		// the occlusion, at half size
		const D3D11_VIEWPORT avp = { 0, 0, float(std::max(1u, td.Width / 2)), float(std::max(1u, td.Height / 2)), 0, 1 };
		ctx->OMSetRenderTargets(1, &g.ao_rtv, nullptr);
		ctx->RSSetViewports(1, &avp);
		ctx->PSSetShaderResources(22, 1, &g.depth_srv);
		ctx->PSSetShader(g.ps_ao, nullptr, 0);
		ctx->Draw(3, 0);
		// the picture with it, and the water's mirror
		ID3D11RenderTargetView *no_target = nullptr;
		ctx->OMSetRenderTargets(1, &no_target, nullptr);
		ctx->OMSetRenderTargets(1, &rtv, nullptr);
		ctx->RSSetViewports(1, &vp);
		ctx->PSSetShaderResources(0, 1, &g.world_srv);
		ctx->PSSetShaderResources(23, 1, &g.ao_srv);
		ctx->PSSetShader(g.ps_compose, nullptr, 0);
		ctx->Draw(3, 0);
		ctx->PSSetShaderResources(22, 1, &none);
		ctx->PSSetShaderResources(23, 1, &none);
		if (glowing)
		{
			// the glow reads the picture as it is now
			ctx->OMSetRenderTargets(1, &no_target, nullptr);
			if (td.SampleDesc.Count > 1)
				ctx->ResolveSubresource(g.world_tex, 0, tex, 0, fmt);
			else
				ctx->CopySubresourceRegion(g.world_tex, 0, 0, 0, 0, tex, 0, nullptr);
			ctx->GenerateMips(g.world_srv);
		}
	}
	// the glow: the finished picture in tex0 with its mips, laid over itself
	g_gpu.mark(ctx, "glow");
	if (glowing)
	{
		ID3D11ShaderResourceView *none = nullptr;
		ctx->PSSetShaderResources(0, 1, &none);
		ctx->OMSetRenderTargets(1, &rtv, nullptr);
		ctx->RSSetViewports(1, &vp);
		ctx->OMSetBlendState(g.bs_screen, factor_none(), 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(g.vs_full, nullptr, 0);
		ctx->PSSetShader(g.ps_glow, nullptr, 0);
		ctx->PSSetShaderResources(0, 1, &g.world_srv);
		ctx->Draw(3, 0);
		ctx->PSSetShaderResources(0, 1, &none);
	}
	g_gpu.mark(ctx, "labels");
	// the labels, standing over their places: last, over everything, the furthest first
	g_upright_drawn = 0;
	if (labels_stand && !g_upright.empty() && g.lbl_inst != nullptr)
	{
		static std::vector<std::pair<double, size_t>> order;
		order.clear();
		for (size_t i = 0; i < g_upright.size(); ++i)
		{
			const double dx = g_upright[i].x - cam.Xc - view.eye.x, dy = g_upright[i].y - cam.Yc - view.eye.y;
			order.emplace_back(-(dx * dx + dy * dy), i);
		}
		std::sort(order.begin(), order.end());
		// fade in what is seen, out what is gone, at the frame's pace
		const float step = float(std::min(1.0, g_dt / 0.20));
		for (UprightLabel &L : g_upright)
			L.alpha = L.missed == 0 ? std::min(1.f, L.alpha + step) : std::max(0.f, L.alpha - step);
		D3D11_MAPPED_SUBRESOURCE mi = {};
		if (SUCCEEDED(ctx->Map(g.lbl_inst, 0, D3D11_MAP_WRITE_DISCARD, 0, &mi)))
		{
			float *f = static_cast<float *>(mi.pData);
			for (const auto &o : order)
			{
				const UprightLabel &L = g_upright[o.second];
				f[0] = float(L.x - cam.Xc); f[1] = float(L.y - cam.Yc); f[2] = L.hw; f[3] = L.hh;
				f[4] = L.alpha; f[5] = f[6] = f[7] = 0.f;
				f += 8;
			}
			ctx->Unmap(g.lbl_inst, 0);
			const UINT lstride = 8 * sizeof(float);
			ctx->IASetInputLayout(g.il_label);
			ctx->IASetVertexBuffers(0, 1, &g.lbl_inst, &lstride, &offset);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
			ctx->VSSetShader(g.vs_label, nullptr, 0);
			ctx->PSSetShader(g.ps_label, nullptr, 0);
			ctx->OMSetBlendState(g.bs_rail, factor_none(), 0xffffffff); // premultiplied, as the layer is
			ctx->OMSetDepthStencilState(g.dss_off, 0);
			ctx->DrawInstanced(4, UINT(order.size()), 0, 0);
			ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			g_upright_drawn = int(order.size());
		}
	}
	ctx->VSSetShaderResources(0, kSrvSlots, null_srvs);
	ctx->PSSetShaderResources(0, kSrvSlots, null_srvs);
	{
		ID3D11ShaderResourceView *none = nullptr;
		ctx->PSSetShaderResources(34, 1, &none);
		ctx->GSSetShaderResources(34, 1, &none);
	}

	draw_markers(ctx);
	g_backup.restore(ctx);
	return true;
}

void render_2d(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, const D3D11_TEXTURE2D_DESC &td, const n3d::Camera &cam)
{
	AcquireSRWLockExclusive(&g_remap_lock);
	g_remap.active = false;
	ReleaseSRWLockExclusive(&g_remap_lock);

	build_markers(cam, nullptr);
	g_backup = StateBackup();
	g_backup.capture(ctx);
	if ((g_rail_frame == g_frame || g_icon_frame == g_frame) && g.rail_srv != nullptr && g.ps_rail != nullptr)
	{
		// (a layer not drawn to this frame holds an older frame: it is cleared first, so that nothing of it shows)
		const bool icons = g_icon_frame == g_frame && g.icon_srv != nullptr;
		if (g_rail_frame != g_frame)
		{
			const FLOAT nothing[4] = { 0, 0, 0, 0 };
			ctx->ClearRenderTargetView(g.rail_rtv, nothing);
			if (g.ssamples > 1)
				ctx->ResolveSubresource(g.rail_tex, 0, g.rail_ms, 0, g.sfmt);
			else
				ctx->CopyResource(g.rail_tex, g.rail_ms); // (single-sampled: a resolve would do nothing)
		}
		SceneConstants only = {};
		only.rng[1] = 1.f;
		only.rng[2] = icons ? 1.f : 0.f;
		ctx->UpdateSubresource(g.cb_scene, 0, nullptr, &only, 0, 0);
		ctx->PSSetConstantBuffers(0, 1, &g.cb_scene);
		// the railway went to its own layer this frame, but the frame is shown as the game drew it: lay it back on
		const D3D11_VIEWPORT whole = { 0, 0, float(td.Width), float(td.Height), 0, 1 };
		const FLOAT factor[4] = { 0, 0, 0, 0 };
		ID3D11ShaderResourceView *none = nullptr;
		ctx->RSSetViewports(1, &whole);
		ctx->RSSetState(g.rs);
		ctx->OMSetBlendState(g.bs_rail, factor, 0xffffffff);
		ctx->OMSetDepthStencilState(g.dss_off, 0);
		ctx->IASetInputLayout(nullptr);
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->GSSetShader(nullptr, nullptr, 0);
		ctx->VSSetShader(g.vs_full, nullptr, 0);
		ctx->PSSetShader(g.ps_rail, nullptr, 0);
		ctx->PSSetSamplers(0, 1, &g.sampler);
		ctx->PSSetShaderResources(8, 1, &g.rail_srv);
		ctx->PSSetShaderResources(9, 1, icons ? &g.icon_srv : &none);
		ctx->Draw(3, 0);
		ctx->PSSetShaderResources(8, 1, &none);
		ctx->PSSetShaderResources(9, 1, &none);
	}
	// have the terrain ready before the view is tilted
	take_loaded_tiles(dev);
	request_elevation(cam);
	// With the land drawn from the world's chunks: have the threads draw the chunks the view
	// will want once it is tilted (as the player last had it tilted), every eighth frame.
	const bool ground = g.ground_ready && g_ground_on && cam.locked && g_ground_loader.running() && g.scene_ready;
	if (ground && g_frame % 8 == 0)
	{
		const bool relief = g_dem_ok;
		n3d::View3D view;
		view.pitch_deg = g_auto_tilt ? std::max(g_saved_pitch, n3d::least_pitch_for_width(cam.W / (2.0 * cam.s))) : g_saved_pitch;
		view.yaw_deg = g_saved_yaw; view.exaggeration = g_exag;
		view.setup(cam, relief ? g_dem : g_flat);
		SceneConstants unused = {};
		ground_take(ctx, 2);
		ground_frame(ctx, cam, view, relief ? g_dem : g_flat, td.Height, unused, false);
	}
	// Without them: keep remembering what the player looks at in 2D too, so the surroundings
	// are already there when the view is tilted. Every fourth frame is plenty.
	const DXGI_FORMAT fmt = typed_format(td.Format);
	if (!ground && cam.locked && g.scene_ready && g_frame % 4 == 0 && fmt != DXGI_FORMAT_UNKNOWN && ensure_scene_targets(dev, td, fmt) && ensure_memory(dev))
	{
		grab_world(ctx, tex, td, fmt);
		update_memory(ctx, cam, false);
		ID3D11RenderTargetView *rtv = g_backup.rtvs[0];
		ctx->OMSetRenderTargets(1, &rtv, g_backup.dsv);
	}
	const D3D11_VIEWPORT vp = { 0, 0, float(td.Width), float(td.Height), 0, 1 };
	ctx->RSSetViewports(1, &vp);
	draw_markers(ctx);
	g_backup.restore(ctx);
}

// ---------------------------------------------------------------- the game's camera, read from its memory
//
// memcam.h: the game's camera object holds the view's centre as two doubles and its zoom as a
// third. A thread of the add-on's own looks for it through the process's memory when asked
// (a second or two, at low priority); every frame the places it found are read again and the
// one that agrees with this frame's constants says where the view is. All reads go through
// ReadProcessMemory on the add-on's own process, which fails politely where a plain read would
// crash if the game has let go of the memory in the meantime.
struct MemCamPlace
{
	uintptr_t at = 0;
	bool whole = false;
	int misses = 0; // frames in a row it did not agree with the constants
};
std::vector<MemCamPlace> g_memcam;      // where the camera may be (render thread only)
SRWLOCK g_memcam_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_memcam_wake = CONDITION_VARIABLE_INIT;
struct MemCamAsk { double zoom = 0, scale = 0; float W = 0, H = 0; };
bool g_memcam_wanted = false, g_memcam_busy = false, g_memcam_fresh = false; // under the lock
MemCamAsk g_memcam_ask;                                                       // under the lock
std::vector<n3d::MemCamHit> g_memcam_found;                                   // under the lock
double g_memcam_ms = 0, g_memcam_mb = 0;                                      // under the lock: the last search
HANDLE g_memcam_thread = nullptr;
uint64_t g_memcam_next = 0;             // the frame before which no new search is started
int g_memcam_searches = 0, g_memcam_empty = 0, g_memcam_locks = 0, g_memcam_jumps = 0;
uint64_t g_memcam_frames = 0, g_memcam_silent = 0; // frames the camera spoke, frames in a row it did not
bool g_memcam_spoke = false;            // this frame's centre came from the game's camera

bool read_own_memory(uintptr_t at, void *out, size_t n)
{
	SIZE_T got = 0;
	return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(at), out, n, &got) && got == n;
}

// Every private, writable page of the process, a megabyte at a time.
void memcam_search(const MemCamAsk &ask, std::vector<n3d::MemCamHit> &hits, double &megabytes)
{
	constexpr size_t kChunk = size_t(1) << 20;
	std::vector<uint8_t> buf(kChunk);
	const uintptr_t own0 = reinterpret_cast<uintptr_t>(buf.data()), own1 = own0 + kChunk;
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	uintptr_t at = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
	const uintptr_t end = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);
	uint64_t total = 0;
	const HANDLE self = GetCurrentProcess();
	while (at < end && hits.size() < 64)
	{
		MEMORY_BASIC_INFORMATION mbi;
		if (VirtualQuery(reinterpret_cast<const void *>(at), &mbi, sizeof(mbi)) != sizeof(mbi))
			break;
		const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress), size = mbi.RegionSize;
		// plain read-write private memory only: heaps and stacks. Guard pages are left alone
		// (touching one, even this way, would use up the guard a stack needs to grow).
		if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && mbi.Protect == PAGE_READWRITE && !(base < own1 && base + size > own0))
		{
			// chunks overlap by two doubles, so that the three are never split between two of them
			for (uintptr_t off = 0; off < size; off += kChunk - 16)
			{
				const size_t n = size_t(std::min<uintptr_t>(kChunk, size - off));
				SIZE_T got = 0;
				if (n >= 24 && ReadProcessMemory(self, reinterpret_cast<const void *>(base + off), buf.data(), n, &got) && got >= 24)
				{
					n3d::scan_block(buf.data(), got, base + off, ask.zoom, ask.W, ask.H, ask.scale, hits);
					total += got;
				}
				if (n < kChunk)
					break;
			}
		}
		at = base + size;
		if (base + size < base)
			break;
	}
	megabytes = double(total) / 1048576.0;
}

DWORD WINAPI memcam_worker(void *)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	for (;;)
	{
		AcquireSRWLockExclusive(&g_memcam_lock);
		while (!g_memcam_wanted)
			SleepConditionVariableSRW(&g_memcam_wake, &g_memcam_lock, INFINITE, 0);
		const MemCamAsk ask = g_memcam_ask;
		g_memcam_wanted = false;
		g_memcam_busy = true;
		ReleaseSRWLockExclusive(&g_memcam_lock);
		LARGE_INTEGER t0, t1;
		QueryPerformanceCounter(&t0);
		std::vector<n3d::MemCamHit> hits;
		double mb = 0;
		try
		{
			memcam_search(ask, hits, mb);
		}
		catch (...)
		{
			hits.clear(); // (out of memory, or worse: nothing found this time; never out of the thread, which would end the game)
		}
		QueryPerformanceCounter(&t1);
		AcquireSRWLockExclusive(&g_memcam_lock);
		g_memcam_found = std::move(hits);
		g_memcam_fresh = true;
		g_memcam_busy = false;
		g_memcam_ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
		g_memcam_mb = mb;
		ReleaseSRWLockExclusive(&g_memcam_lock);
	}
}

// Asks the game's camera where the view is. On success `cam` has the centre and is locked.
bool memcam_locate(n3d::Camera &cam)
{
	if (!g_memory_camera || !cam.valid)
		return false;
	const double zoom = n3d::zoom_of_scale(cam.s);
	// a search that has finished: its places join the list, the camera object itself first
	{
		std::vector<n3d::MemCamHit> found;
		bool fresh = false;
		double ms = 0, mb = 0;
		AcquireSRWLockExclusive(&g_memcam_lock);
		if (g_memcam_fresh)
		{
			found = std::move(g_memcam_found);
			g_memcam_found.clear();
			g_memcam_fresh = false;
			fresh = true;
			ms = g_memcam_ms; mb = g_memcam_mb;
		}
		ReleaseSRWLockExclusive(&g_memcam_lock);
		if (fresh)
		{
			size_t added = 0;
			for (int pass = 0; pass < 2; ++pass)
				for (const n3d::MemCamHit &h : found)
				{
					if (h.whole != (pass == 0))
						continue;
					bool known = false;
					for (const MemCamPlace &p : g_memcam)
						known = known || p.at == h.address;
					if (!known && g_memcam.size() < 48)
					{
						g_memcam.push_back({ h.address, h.whole, 0 });
						++added;
					}
				}
			g_memcam_empty = found.empty() ? g_memcam_empty + 1 : 0;
			if (g_memcam_searches <= 6 || g_memcam_searches % 20 == 0)
				logf("camera in memory: search %d looked through %.0f MB in %.0f ms and found %zu places that could be it (%zu new)", g_memcam_searches, mb, ms, found.size(), added);
		}
	}
	bool spoke = false;
	size_t answered = 0;
	for (size_t k = 0; k < g_memcam.size();)
	{
		if (spoke && g_frame % 32 != 0)
			break; // the rest are looked at now and then only
		double v[3];
		bool ok = read_own_memory(g_memcam[k].at, v, sizeof(v)) && std::fabs(v[2] - zoom) <= n3d::kZoomTolerance && n3d::plausible_centre(v[0], v[1]);
		if (ok)
		{
			n3d::Camera probe = cam;
			ok = n3d::centre_on_lattice(probe, v[0], v[1]);
			if (ok && !spoke)
			{
				cam = probe;
				spoke = true;
				answered = k;
			}
		}
		if (ok)
			g_memcam[k].misses = 0;
		else if (++g_memcam[k].misses > 900)
		{
			g_memcam.erase(g_memcam.begin() + long(k)); // a copy of the camera that has long gone stale
			continue;
		}
		++k;
	}
	if (spoke && answered != 0 && answered < g_memcam.size())
		std::swap(g_memcam[0], g_memcam[answered]); // the one that answers is asked first
	if (spoke)
	{
		++g_memcam_frames;
		g_memcam_silent = 0;
		return true;
	}
	// nothing answered: look again, but not over and over if looking finds nothing
	++g_memcam_silent;
	if ((g_memcam.empty() || g_memcam_silent > 45) && g_frame >= g_memcam_next)
	{
		AcquireSRWLockExclusive(&g_memcam_lock);
		const bool idle = !g_memcam_busy && !g_memcam_wanted && !g_memcam_fresh;
		if (idle)
		{
			g_memcam_ask = { zoom, cam.s, float(cam.W), float(cam.H) };
			g_memcam_wanted = true;
		}
		ReleaseSRWLockExclusive(&g_memcam_lock);
		if (idle)
		{
			++g_memcam_searches;
			const int wait = g_memcam_empty < 3 ? 400 : (g_memcam_empty < 10 ? 2000 : 12000);
			g_memcam_next = g_frame + uint64_t(wait);
			if (g_memcam_thread == nullptr)
				g_memcam_thread = CreateThread(nullptr, 0, &memcam_worker, nullptr, 0, nullptr);
			WakeConditionVariable(&g_memcam_wake);
		}
	}
	return false;
}

// ---------------------------------------------------------------- every train, from the game's memory
//
// trainmem.h: the game keeps a record of every train (where it is on the track, which way it
// runs, how fast, its cars) in several buffers, each with some of the trains (a train's record
// is in five or six of them). A thread of the add-on's own looks for the records (as for the
// camera: a second or two, at low priority), finds the buffers they lie in, reads those twice a
// moment apart and chooses as few as hold every train, of those that move and agree with the
// rest. Every frame those are read again (some hundreds of kilobytes). A train the game draws on screen is matched to
// its record: so the add-on learns which unit each of the game's unit hashes is (kept in
// nimby3d_units.txt) and which end of a train the record's place is. A train off the screen is
// laid on the save's track from its record and drawn like the rest.
SRWLOCK g_mt_lock = SRWLOCK_INIT;
CONDITION_VARIABLE g_mt_wake = CONDITION_VARIABLE_INIT;
bool g_mt_wanted = false, g_mt_busy = false, g_mt_fresh = false; // under the lock
std::vector<n3d::MotionRun> g_mt_found;                       // under the lock
size_t g_mt_found_records = 0, g_mt_found_runs = 0, g_mt_found_live = 0, g_mt_found_trains = 0, g_mt_found_held = 0; // under the lock
double g_mt_ms = 0, g_mt_mb = 0;                               // under the lock
HANDLE g_mt_thread = nullptr;
std::vector<n3d::MotionRun> g_mt_reads; // the buffers read every frame (render thread)
size_t g_mt_expect = 0;                 // the trains they held when chosen
uint64_t g_mt_next_search = 0;
int g_mt_searches = 0, g_mt_bad_frames = 0;
std::vector<n3d::MotionTrain> g_mtrains;
struct MtCars { uint64_t at = 0, end = 0; uint64_t read_frame = 0; std::vector<n3d::MotionCar> cars; };
std::unordered_map<uint64_t, MtCars> g_mt_cars;   // by train id
n3d::UnitBook g_units_book; // which unit each of the game's unit hashes is, how sure, from where (car_identity.h; nimby3d_units.txt)
std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> g_mt_colours; // a train's livery, as last seen on screen
uint64_t g_hash_unit_saved = 0;
int g_mt_where[10] = {};     // matched trains: how much of the train is ahead of its record's place, by tenths
int g_mt_first_at[2] = {};   // matched trains: their first car at the end ahead [0], at the other end [1]
int g_mt_face[2] = {};       // matched cars: facing as (flip, which end the first car is at) says [0], the other way [1]
std::unordered_map<uint64_t, bool> g_mt_reversed; // a train's first car at the end behind, as last seen on screen
std::unordered_map<uint64_t, uint64_t> g_mt_orient_sure; // a train's record last lined up with its drawn cars without doubt which way round (g_mt_reversed): the frame
std::unordered_set<uint64_t> g_mt_patterns_tried;  // trains' patterns of cars already tried against the compositions
int g_mt_by_comp = 0, g_mt_applied = 0, g_mt_patterns_fitted = 0;
float g_mt_nearest[3] = {}; // for the log: the nearest train laid, metres east and north of the view's centre, and its level
int g_mt_matched = 0, g_mt_laid = 0, g_mt_laid_cars = 0, g_mt_off_track = 0, g_mt_on_image = 0;
int g_mt_by_front = 0, g_mt_by_rear = 0, g_mt_by_place = 0, g_mt_unmapped = 0, g_mt_by_cars = 0; // how matched trains' cars were told apart
std::string g_mt_detail; // a few matched trains, car by car, every few seconds (for the log)
// Learnt from trains whose head is in view: how much room the couplings take between two cars
// (real metres, beyond the units' lengths), and how far ahead of its record's place the game
// draws a train's head (along the track; both medians of the last samples). A record's train is
// laid with them, so that, its ends out of view, its cars lie where the game drew them.
float g_mt_gap = 0.f, g_mt_head = 0.f;
std::vector<float> g_mt_gap_seen, g_mt_head_seen;
void mt_learn(std::vector<float> &seen, float v, float &median)
{
	if (!std::isfinite(v))
		return;
	if (seen.size() >= 101)
		seen.erase(seen.begin());
	seen.push_back(v);
	std::vector<float> s = seen;
	std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
	if (s.size() >= 5)
		median = s[s.size() / 2];
}
std::unique_ptr<n3d::TrainPlacer> g_placer;
std::vector<uint8_t> g_mt_raw;                     // the frame's copy of the buffers (render thread)
std::atomic<uintptr_t> g_mt_raw_lo{ 0 }, g_mt_raw_hi{ 0 }; // where that copy is: the search leaves it out
uint64_t g_mt_last_sum = 0;
int g_mt_still_frames = 0;

// Every record in the process's memory, the buffers they lie in, and those to read.
void mt_search(std::vector<n3d::MotionRun> &chosen, size_t &records, size_t &runs, size_t &live, size_t &trains, size_t &held, double &megabytes)
{
	constexpr size_t kChunk = size_t(1) << 20;
	std::vector<uint8_t> buf(kChunk);
	const uintptr_t own0 = reinterpret_cast<uintptr_t>(buf.data()), own1 = own0 + kChunk;
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	uintptr_t at = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
	const uintptr_t end = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);
	uint64_t total = 0;
	const HANDLE self = GetCurrentProcess();
	std::vector<uint64_t> found;
	while (at < end && found.size() < 200000)
	{
		MEMORY_BASIC_INFORMATION mbi;
		if (VirtualQuery(reinterpret_cast<const void *>(at), &mbi, sizeof(mbi)) != sizeof(mbi))
			break;
		const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress), size = mbi.RegionSize;
		if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && mbi.Protect == PAGE_READWRITE && !(base < own1 && base + size > own0))
		{
			// chunks overlap by a record, so that none is split between two of them
			for (uintptr_t off = 0; off < size; off += kChunk - n3d::motion::kRecordBytes)
			{
				const size_t n = size_t(std::min<uintptr_t>(kChunk, size - off));
				SIZE_T got = 0;
				if (n >= n3d::motion::kRecordBytes && ReadProcessMemory(self, reinterpret_cast<const void *>(base + off), buf.data(), n, &got) && got >= n3d::motion::kRecordBytes)
				{
					n3d::scan_motion(buf.data(), got, base + off, found);
					total += got;
				}
				if (n < kChunk)
					break;
			}
		}
		at = base + size;
		if (base + size < base)
			break;
	}
	megabytes = double(total) / 1048576.0;
	SecureZeroMemory(buf.data(), buf.size());
	const uint64_t raw_lo = g_mt_raw_lo, raw_hi = g_mt_raw_hi;
	found.erase(std::remove_if(found.begin(), found.end(), [&](uint64_t a) { return a >= raw_lo && a < raw_hi; }), found.end());
	std::sort(found.begin(), found.end());
	found.erase(std::unique(found.begin(), found.end()), found.end());
	records = found.size();
	chosen.clear();
	live = trains = held = 0;
	// the buffers they lie in (trainmem.h); read twice, a moment apart: which move, and which agree
	std::vector<n3d::MotionRun> list = n3d::motion_runs(found);
	runs = list.size();
	if (list.size() > 512)
		list.resize(512);
	const auto read_run = [&](const n3d::MotionRun &r, std::vector<n3d::MotionTrain> &out) {
		out.clear();
		std::vector<uint8_t> b(size_t(r.count) * r.stride);
		if (read_own_memory(uintptr_t(r.first), b.data(), b.size()))
			for (uint32_t k = 0; k < r.count; ++k)
			{
				n3d::MotionTrain m;
				if (n3d::parse_motion(b.data() + size_t(k) * r.stride, m))
					out.push_back(m);
			}
		SecureZeroMemory(b.data(), b.size()); // (a copy left in freed memory would be found by the next search)
	};
	std::vector<std::vector<n3d::MotionTrain>> before(list.size()), after(list.size());
	for (size_t r = 0; r < list.size(); ++r)
		read_run(list[r], before[r]);
	Sleep(150);
	for (size_t r = 0; r < list.size(); ++r)
		read_run(list[r], after[r]);
	for (size_t r : n3d::cover_runs(list, before, after, live, trains, held))
		chosen.push_back(list[r]);
}

DWORD WINAPI mt_worker(void *)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	for (;;)
	{
		AcquireSRWLockExclusive(&g_mt_lock);
		while (!g_mt_wanted)
			SleepConditionVariableSRW(&g_mt_wake, &g_mt_lock, INFINITE, 0);
		g_mt_wanted = false;
		g_mt_busy = true;
		ReleaseSRWLockExclusive(&g_mt_lock);
		LARGE_INTEGER t0, t1;
		QueryPerformanceCounter(&t0);
		std::vector<n3d::MotionRun> chosen;
		size_t records = 0, runs = 0, live = 0, trains = 0, held = 0;
		double mb = 0;
		try
		{
			mt_search(chosen, records, runs, live, trains, held, mb);
		}
		catch (...)
		{
			chosen.clear(); // (as the camera's search: nothing this time rather than the game ended)
		}
		QueryPerformanceCounter(&t1);
		AcquireSRWLockExclusive(&g_mt_lock);
		g_mt_found = std::move(chosen);
		g_mt_found_records = records; g_mt_found_runs = runs; g_mt_found_live = live; g_mt_found_trains = trains; g_mt_found_held = held;
		g_mt_fresh = true;
		g_mt_busy = false;
		g_mt_ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(g_qpc_freq.QuadPart);
		g_mt_mb = mb;
		ReleaseSRWLockExclusive(&g_mt_lock);
	}
}

// what the add-on learnt of the game's unit hashes (nimby3d_units.txt; car_identity.h, UnitBook)
void mt_load_units()
{
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_units.txt", g_dir);
	FILE *f = _wfopen(path, L"rb");
	if (f == nullptr)
	{
		logf("identity: no nimby3d_units.txt yet (what the unit hashes are is learnt as trains are seen)");
		return;
	}
	std::string text;
	char buf[4096];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (4u << 20))
		text.append(buf, got);
	fclose(f);
	const n3d::UnitBook::LoadReport r = g_units_book.load_text(text, g_stock);
	if (r.version < n3d::kUnitsFileVersion)
	{
		// (the first format's file is kept beside the new one, as it was: what it held can still be looked at)
		wchar_t old[MAX_PATH];
		swprintf(old, MAX_PATH, L"%ls\\nimby3d_units.v1.txt", g_dir);
		CopyFileW(path, old, TRUE);
	}
	logf("identity: nimby3d_units.txt (format %d): %d hashes verified, %d kept only as hints (not given to any car until borne out), %d guesses learnt by length alone dropped, %d of units not installed, %d lines not read%s",
		r.version, r.verified, r.hints, r.dropped_guesses, r.unknown_units, r.bad_lines, g_units_book.dirty ? "; the file is rewritten in the new format" : "");
}

void mt_save_units()
{
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"%ls\\nimby3d_units.txt", g_dir);
	// (whole or not at all: a crash or a full disk part way would lose what was learnt)
	if (write_file_atomic(path, g_units_book.save_text(g_stock)))
		g_units_book.dirty = false;
}

// This frame's records: the buffers chosen read again; the cars of each train now and then.
void mt_read_frame()
{
	// A hash is settled when it is known at least for this session (car_identity.h): a train with a
	// hash not settled has its pattern of cars tried against the mods' compositions (again whenever
	// anything becomes known or is revoked)
	static uint64_t tried_serial = 0;
	if (tried_serial != g_units_book.serial)
	{
		g_mt_patterns_tried.clear();
		tried_serial = g_units_book.serial;
	}
	const auto hash_settled = [](uint64_t h) { return g_units_book.sure(h) >= n3d::kHashSession; };
	std::unordered_map<uint64_t, int32_t> settled;
	bool settled_made = false;
	g_mtrains.clear();
	if (!g_mem_trains || !g_tracks_ok || g_tracks.game_index.empty())
		return;
	if (!g_placer)
	{
		g_placer = std::make_unique<n3d::TrainPlacer>(g_tracks);
		// (the hashes learnt are read once: the placer is made again whenever the save's track is, and
		// reading the file then would put it over what this session has learnt since)
		static bool units_loaded = false;
		if (!units_loaded)
		{
			units_loaded = true;
			mt_load_units();
		}
	}
	{
		AcquireSRWLockExclusive(&g_mt_lock);
		if (g_mt_fresh)
		{
			g_mt_fresh = false;
			g_mt_reads = g_mt_found;
			g_mt_expect = g_mt_found_held;
			g_mt_bad_frames = g_mt_still_frames = 0;
			size_t bytes = 0;
			for (const n3d::MotionRun &r : g_mt_reads)
				bytes += size_t(r.count) * r.stride;
			if (g_mt_searches <= 6 || g_mt_searches % 10 == 0)
				logf("trains from memory: search %d looked through %.0f MB in %.0f ms: %zu records of %zu trains in %zu buffers (%u bytes apart), %zu of them moving; reading %zu of the buffers (%.0f KB a frame), which hold %zu trains",
					g_mt_searches, g_mt_mb, g_mt_ms, g_mt_found_records, g_mt_found_trains, g_mt_found_runs, g_mt_reads.empty() ? 0u : g_mt_reads[0].stride, g_mt_found_live, g_mt_reads.size(), double(bytes) / 1024.0, g_mt_expect);
		}
		ReleaseSRWLockExclusive(&g_mt_lock);
	}
	if (!g_mt_reads.empty())
	{
		size_t bytes = 0;
		for (const n3d::MotionRun &r : g_mt_reads)
			bytes += size_t(r.count) * r.stride;
		if (g_mt_raw.size() != bytes)
		{
			if (!g_mt_raw.empty())
				SecureZeroMemory(g_mt_raw.data(), g_mt_raw.size());
			g_mt_raw_lo = g_mt_raw_hi = 0;
			std::vector<uint8_t>(bytes).swap(g_mt_raw);
			g_mt_raw_lo = reinterpret_cast<uintptr_t>(g_mt_raw.data());
			g_mt_raw_hi = g_mt_raw_lo + bytes;
		}
		uint64_t sum = 0;
		size_t at = 0;
		for (const n3d::MotionRun &r : g_mt_reads)
		{
			uint8_t *b = g_mt_raw.data() + at;
			at += size_t(r.count) * r.stride;
			if (!read_own_memory(uintptr_t(r.first), b, size_t(r.count) * r.stride))
				continue;
			for (uint32_t k = 0; k < r.count; ++k)
			{
				n3d::MotionTrain m;
				if (n3d::parse_motion(b + size_t(k) * r.stride, m))
					g_mtrains.push_back(std::move(m));
			}
		}
		// a train found twice (two copies of its record): the first kept (sorted by id rather than a set
		// built anew every frame)
		{
			static std::vector<std::pair<uint64_t, uint32_t>> ids;
			static std::vector<uint8_t> keep;
			ids.clear();
			for (size_t i = 0; i < g_mtrains.size(); ++i)
				ids.push_back({ g_mtrains[i].id, uint32_t(i) });
			std::sort(ids.begin(), ids.end());
			keep.assign(g_mtrains.size(), 0);
			for (size_t i = 0; i < ids.size(); ++i)
				keep[ids[i].second] = i == 0 || ids[i].first != ids[i - 1].first;
			size_t out = 0;
			for (size_t i = 0; i < g_mtrains.size(); ++i)
			{
				if (!keep[i])
					continue;
				uint64_t a;
				memcpy(&a, &g_mtrains[i].along, 8);
				sum = sum * 1000003u + (a ^ g_mtrains[i].track);
				if (out != i)
					g_mtrains[out] = std::move(g_mtrains[i]);
				++out;
			}
			g_mtrains.resize(out);
		}
		g_mt_bad_frames = g_mtrains.size() * 2 < g_mt_expect ? g_mt_bad_frames + 1 : 0;
		// nothing moving for half a minute: the game paused, or this copy is one it no longer keeps
		g_mt_still_frames = sum == g_mt_last_sum ? g_mt_still_frames + 1 : 0;
		g_mt_last_sum = sum;
	}
	// no buffer yet, or it has gone: look (again), but not over and over
	if ((g_mt_reads.empty() || g_mt_bad_frames > 60 || g_mt_still_frames > 1800) && g_frame >= g_mt_next_search)
	{
		AcquireSRWLockExclusive(&g_mt_lock);
		const bool idle = !g_mt_busy && !g_mt_wanted && !g_mt_fresh;
		if (idle)
			g_mt_wanted = true;
		ReleaseSRWLockExclusive(&g_mt_lock);
		if (idle)
		{
			++g_mt_searches;
			g_mt_next_search = g_frame + (g_mt_searches < 4 ? 600 : 3600);
			if (g_mt_thread == nullptr)
				g_mt_thread = CreateThread(nullptr, 0, &mt_worker, nullptr, 0, nullptr);
			WakeConditionVariable(&g_mt_wake);
		}
	}
	// the cars: read again when they move in memory, or every two seconds; a few trains a frame
	if (g_mt_cars.size() > 4096)
		for (auto it = g_mt_cars.begin(); it != g_mt_cars.end();)
			it = g_frame - it->second.read_frame > 600 ? g_mt_cars.erase(it) : std::next(it);
	int budget = 24, patterns_left = 4;
	for (n3d::MotionTrain &m : g_mtrains)
	{
		MtCars &c = g_mt_cars[m.id];
		if ((c.at != m.cars_at || c.end != m.cars_end || g_frame - c.read_frame > 120) && budget > 0)
		{
			--budget;
			c.at = m.cars_at; c.end = m.cars_end; c.read_frame = g_frame;
			const uint64_t bytes = m.cars_end > m.cars_at ? m.cars_end - m.cars_at : 0;
			std::vector<n3d::MotionCar> cars;
			if (bytes > 0 && bytes <= 64 * n3d::motion::kCarBytes)
			{
				std::vector<uint8_t> cb(static_cast<size_t>(bytes));
				if (read_own_memory(uintptr_t(m.cars_at), cb.data(), cb.size()) && n3d::parse_cars(cb.data(), cb.size(), m.id, cars))
					c.cars = std::move(cars);
			}
		}
		m.cars = c.cars;
		// cars whose unit is not known yet: which units the pattern of the train's cars can be, by
		// the compositions of the mods (each pattern tried once while nothing more becomes known)
		bool unknown = false;
		for (const n3d::MotionCar &mc : m.cars)
			unknown = unknown || !hash_settled(mc.unit_hash);
		if (unknown && patterns_left > 0)
		{
			if (!settled_made)
			{
				settled = g_units_book.settled();
				settled_made = true;
			}
			std::vector<uint64_t> keys;
			uint64_t print = 1469598103934665603ull ^ g_units_book.serial;
			for (const n3d::MotionCar &mc : m.cars)
			{
				keys.push_back(mc.unit_hash);
				print = (print ^ mc.unit_hash) * 1099511628211ull;
			}
			if (g_mt_patterns_tried.insert(print).second)
			{
				--patterns_left;
				std::vector<int32_t> told;
				if (g_stock.units_by_pattern(keys, settled, told) > 0)
				{
					// (only for this session: a pattern a player put together may fit another mod's
					// composition; given to a car only where that cannot be wrong, until borne out)
					++g_mt_patterns_fitted;
					const int fresh = g_units_book.told_by_fit(keys, told, g_stock);
					g_mt_by_comp += fresh;
					if (fresh > 0)
						settled = g_units_book.settled();
				}
			}
		}
	}
	if (g_mt_patterns_tried.size() > 20000)
		g_mt_patterns_tried.clear();
	if (g_units_book.dirty && g_frame - g_hash_unit_saved > 600)
	{
		g_hash_unit_saved = g_frame;
		mt_save_units();
	}
}

// The trains of the records against those the game drew this frame; then those it did not
// draw, laid on the track and added to the cars.
//
// Where a record's place is on its train (its head, its tail, its middle), which end of the
// train its first car is at, and which way a car not turned round faces, are not known from the
// research: each is learnt here from the trains on screen, counted over many frames.
void mt_match_and_lay(const n3d::Camera &cam, double lat_scale, double range, std::vector<n3d::Car> &cars)
{
	g_mt_matched = g_mt_laid = g_mt_laid_cars = g_mt_off_track = g_mt_on_image = g_mt_applied = 0;
	g_mt_by_front = g_mt_by_rear = g_mt_by_place = g_mt_unmapped = g_mt_by_cars = 0;
	g_mt_nearest[0] = g_mt_nearest[1] = 1e9f;
	if (g_mtrains.empty() || !g_placer)
		return;
	// the game's trains on screen: their cars, and their two outer ends
	struct Drawn { size_t first, count; double ex[2], ey[2]; };
	std::vector<Drawn> drawn;
	for (size_t i = 0; i < cars.size();)
	{
		size_t j = i + 1;
		while (j < cars.size() && cars[j].train == cars[i].train)
			++j;
		Drawn d{ i, j - i, { 0, 0 }, { 0, 0 } };
		double widest = -1;
		for (size_t k = i; k < j; ++k)
			for (size_t l = k; l < j; ++l)
				for (int sk = -1; sk <= 1; sk += 2)
					for (int sl = -1; sl <= 1; sl += 2)
					{
						const double x0 = cars[k].cx + sk * cars[k].ax, y0 = cars[k].cy + sk * cars[k].ay;
						const double x1 = cars[l].cx + sl * cars[l].ax, y1 = cars[l].cy + sl * cars[l].ay;
						const double dd = (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0);
						if (dd > widest) { widest = dd; d.ex[0] = cam.Xc + x0; d.ey[0] = cam.Yc + y0; d.ex[1] = cam.Xc + x1; d.ey[1] = cam.Yc + y1; }
					}
		drawn.push_back(d);
		i = j;
	}
	const double hx = cam.W * 0.5 / cam.s, hy = cam.H * 0.5 / cam.s;
	const double near_track = 3.0 * lat_scale;
	const double now_s = double(GetTickCount64()) / 1000.0;
	// the mods of a record's verified hashes (what backs the session's hashes of its other cars)
	const auto record_mods = [](const n3d::MotionTrain &m) {
		std::vector<std::string> out;
		for (const n3d::MotionCar &mc : m.cars)
		{
			const int32_t u = g_units_book.unit(mc.unit_hash, n3d::kHashVerified);
			if (u >= 0 && std::find(out.begin(), out.end(), g_stock.units[size_t(u)].mod) == out.end())
				out.push_back(g_stock.units[size_t(u)].mod);
		}
		return out;
	};
	// A train laid on the track from its record: where on the train the place is and which end its
	// first car is at, as learnt; each car as long as its unit, if known, else as `fallback` (real
	// metres; 0: the mean of those known, or 20 m). `units`: each laid car's (from the head), -1
	// not known; `reversed`: the record's first car is the last laid. `extra`: how much further on
	// (behind, if less than 0) along its track the train is laid than its record says.
	const auto lay = [&](const n3d::MotionTrain &m, int32_t node, double fallback, double extra, std::vector<n3d::LaidCar> &laid, std::vector<int32_t> &units, bool &reversed) {
		laid.clear();
		units.clear();
		if (m.cars.empty())
			return false;
		int votes = 0, top = 0;
		for (int b = 0; b < 10; ++b)
		{
			votes += g_mt_where[b];
			if (g_mt_where[b] > g_mt_where[top]) top = b;
		}
		const double share_ahead = votes >= 5 ? (top == 0 ? 0.0 : (top == 9 ? 1.0 : (top + 0.5) / 10.0)) : 0.0;
		const auto rv = g_mt_reversed.find(m.id);
		reversed = rv != g_mt_reversed.end() ? rv->second : g_mt_first_at[1] > g_mt_first_at[0];
		const size_t n = m.cars.size();
		if (fallback <= 0)
		{
			double known = 0;
			int nknown = 0;
			for (const n3d::MotionCar &mc : m.cars)
			{
				const int32_t u = g_units_book.unit(mc.unit_hash);
				if (u >= 0) { known += g_stock.units[size_t(u)].length; ++nknown; }
			}
			fallback = nknown > 0 ? known / nknown : 20.0;
		}
		// each car as long as the unit its hash is (for this session at least); given that unit only
		// where it cannot be another mod's (car_identity.h, may_apply: the train's verified hashes back it)
		const std::vector<std::string> backed = record_mods(m);
		std::vector<double> lengths;
		double total = 0;
		for (size_t k = 0; k < n; ++k)
		{
			const n3d::MotionCar &mc = m.cars[reversed ? n - 1 - k : k];
			const int32_t u = g_units_book.unit(mc.unit_hash);
			const n3d::HashEntry *e = g_units_book.find(mc.unit_hash);
			units.push_back(e != nullptr && n3d::may_apply(*e, g_stock, 0, backed) ? e->unit : -1);
			lengths.push_back(((u >= 0 ? g_stock.units[size_t(u)].length : fallback) + double(g_mt_gap)) * lat_scale);
			total += lengths.back();
		}
		// from the place on to the train's head, then its cars back from there
		n3d::MotionTrain head = m;
		{
			int32_t i = node;
			double t = m.along;
			int way = m.way;
			const double on = share_ahead * total + extra;
			if (on >= 0)
				g_placer->walk(i, t, way, on);
			else
			{
				way = -way;
				g_placer->walk(i, t, way, -on);
				way = -way;
			}
			if (i < 0 || size_t(i) >= g_tracks.game_index.size())
				return false; // (walked off what the placer knows)
			head.track = g_tracks.game_index[size_t(i)];
			head.along = t;
			head.way = way;
		}
		return n3d::lay_train(*g_placer, head, lengths, true, laid) > 0;
	};
	// Which drawn train each record is: the one a car of which lies on its place (its head), along
	// the track; else, its head beyond the picture's edge (a long train seen close), the one most of
	// its cars, laid on the track, lie on. A drawn train is the record's that fits it best (two
	// records on one drawn train, as when a train waits close behind another: the nearer).
	struct Cand { const n3d::MotionTrain *m; int32_t node; double px, py, tx, ty; int hit; double score; bool by_place; };
	std::vector<Cand> cands;
	cands.reserve(g_mtrains.size());
	std::vector<int> winner(drawn.size(), -1);
	for (const n3d::MotionTrain &m : g_mtrains)
	{
		const int32_t node = g_placer->node_of(m.track);
		if (node < 0)
		{
			++g_mt_off_track;
			continue;
		}
		Cand cd{ &m, node, 0, 0, 0, 0, -1, 1e30, true };
		g_placer->at(node, m.along, cd.px, cd.py, cd.tx, cd.ty);
		cd.tx *= m.way; cd.ty *= m.way; // the way it runs
		const double px = cd.px, py = cd.py, tx = cd.tx, ty = cd.ty;
		double best = near_track + 2.5 * lat_scale; // (by the score: beside it, plus a tenth of how far beyond its end)
		if (std::fabs(px - cam.Xc) < hx + 300.0 * lat_scale && std::fabs(py - cam.Yc) < hy + 300.0 * lat_scale)
			for (size_t d = 0; d < drawn.size(); ++d)
				for (size_t k = drawn[d].first; k < drawn[d].first + drawn[d].count; ++k)
				{
					const n3d::Car &c = cars[k];
					const double la2 = double(c.ax) * c.ax + double(c.ay) * c.ay;
					if (la2 < 1e-6)
						continue;
					// beside the car's line within a few metres; along it, up to 25 m beyond its end
					const double qx = px - (cam.Xc + c.cx), qy = py - (cam.Yc + c.cy);
					const double la = std::sqrt(la2);
					const double along = (qx * c.ax + qy * c.ay) / la2; // half-lengths from the middle
					const double side = std::fabs(qx * c.ay - qy * c.ax) / la;
					const double beyond = std::max(0.0, std::fabs(along) - 1.0) * la;
					const double score = side + 0.1 * beyond;
					if (side < near_track && beyond < 25.0 * lat_scale && score < best && std::fabs(c.ax * tx + c.ay * ty) > 0.7 * la)
					{
						best = score;
						cd.hit = int(d);
					}
				}
		if (cd.hit < 0 && !m.cars.empty() && std::fabs(px - cam.Xc) < hx + 2000.0 * lat_scale && std::fabs(py - cam.Yc) < hy + 2000.0 * lat_scale)
		{
			// its head beyond the picture: its cars, laid on the track, against the cars drawn
			std::vector<n3d::LaidCar> laid;
			std::vector<int32_t> units;
			bool reversed = false;
			if (lay(m, node, 0.0, double(g_mt_head) * lat_scale, laid, units, reversed))
			{
				std::unordered_map<int, int> on; // drawn train -> laid cars lying on one of its cars
				for (const n3d::LaidCar &lc : laid)
				{
					const double mx = (lc.fx + lc.bx) * 0.5, my = (lc.fy + lc.by) * 0.5;
					if (std::fabs(mx - cam.Xc) > hx || std::fabs(my - cam.Yc) > hy)
						continue;
					const double lx = lc.fx - lc.bx, ly = lc.fy - lc.by, ll = std::hypot(lx, ly);
					bool found = false;
					for (size_t d = 0; d < drawn.size() && !found; ++d)
						for (size_t k = drawn[d].first; k < drawn[d].first + drawn[d].count && !found; ++k)
						{
							const n3d::Car &c = cars[k];
							const double la2 = double(c.ax) * c.ax + double(c.ay) * c.ay;
							if (la2 < 1e-6 || ll < 1e-6)
								continue;
							const double la = std::sqrt(la2);
							const double qx = mx - (cam.Xc + c.cx), qy = my - (cam.Yc + c.cy);
							const double along = (qx * c.ax + qy * c.ay) / la2, side = std::fabs(qx * c.ay - qy * c.ax) / la;
							if (side < near_track && std::fabs(along) <= 1.0 && std::fabs(c.ax * lx + c.ay * ly) > 0.7 * la * ll)
							{
								++on[int(d)];
								found = true;
							}
						}
				}
				for (const auto &kv : on)
				{
					if (kv.second < 2 && !(kv.second == 1 && drawn[size_t(kv.first)].count == 1))
						continue;
					const double score = near_track + 2.0 * lat_scale - 0.01 * kv.second;
					if (score < best)
					{
						best = score;
						cd.hit = kv.first;
						cd.by_place = false;
					}
				}
			}
		}
		cd.score = best;
		if (cd.hit >= 0 && (winner[size_t(cd.hit)] < 0 || cd.score < cands[size_t(winner[size_t(cd.hit)])].score))
			winner[size_t(cd.hit)] = int(cands.size());
		cands.push_back(cd);
	}
	const bool detail = g_frame % 300 == 0;
	if (detail)
		g_mt_detail.clear();
	for (size_t ci = 0; ci < cands.size(); ++ci)
	{
		const Cand &cd = cands[ci];
		const n3d::MotionTrain &m = *cd.m;
		const int32_t node = cd.node;
		const double px = cd.px, py = cd.py, tx = cd.tx, ty = cd.ty;
		if (cd.hit >= 0 && winner[size_t(cd.hit)] != int(ci))
		{
			++g_mt_on_image; // drawn by the game, but its drawn train fits another record better
			continue;
		}
		if (cd.hit >= 0)
		{
			const Drawn *hit = &drawn[size_t(cd.hit)];
			++g_mt_matched;
			g_mt_by_cars += cd.by_place ? 0 : 1;
			// which end it runs towards, and how much of the train is ahead of the place
			const double d0 = std::hypot(hit->ex[0] - px, hit->ey[0] - py), d1 = std::hypot(hit->ex[1] - px, hit->ey[1] - py);
			const double dot0 = (hit->ex[0] - px) * tx + (hit->ey[0] - py) * ty, dot1 = (hit->ex[1] - px) * tx + (hit->ey[1] - py) * ty;
			const int ahead = dot0 > dot1 ? 0 : 1;
			const double da = ahead == 0 ? d0 : d1, db = ahead == 0 ? d1 : d0;
			if (cd.by_place && da + db > 1e-6)
				++g_mt_where[std::min(9, int(da / (da + db) * 10.0))];
			// its livery, for when it is off the screen
			g_mt_colours[m.id] = { cars[hit->first].c1, cars[hit->first].c2 };
			// the drawn cars in order from the end ahead
			const double ax = hit->ex[ahead], ay = hit->ey[ahead];
			std::vector<std::pair<double, size_t>> order;
			for (size_t k = hit->first; k < hit->first + hit->count; ++k)
				order.push_back({ std::hypot(cam.Xc + cars[k].cx - ax, cam.Yc + cars[k].cy - ay), k });
			std::sort(order.begin(), order.end());
			// its cars from the end ahead, against the record's: the first car at the end ahead, or at the other
			if (m.cars.size() == hit->count)
			{
				const size_t n = order.size();
				// for each way round: how many hashes would be more than one unit (or units more
				// than one hash), and how many agree with what was learnt before
				int clash[2] = { 0, 0 }, agree[2] = { 0, 0 };
				bool same_pairs = true;
				for (int o = 0; o < 2; ++o)
				{
					std::unordered_map<uint64_t, int32_t> h2u;
					std::unordered_map<int32_t, uint64_t> u2h;
					for (size_t k = 0; k < n; ++k)
					{
						const n3d::Car &c = cars[order[k].second];
						const int32_t unit = c.unit_src == n3d::unit_from::sprite ? c.unit : -1;
						const uint64_t h = m.cars[o == 0 ? k : n - 1 - k].unit_hash;
						if (o == 1 && m.cars[k].unit_hash != h)
							same_pairs = false;
						if (unit < 0)
							continue;
						const auto a = h2u.emplace(h, unit);
						const auto b = u2h.emplace(unit, h);
						clash[o] += (!a.second && a.first->second != unit) || (!b.second && b.first->second != h) ? 1 : 0;
						agree[o] += g_units_book.unit(h, n3d::kHashVerified) == unit ? 1 : 0;
					}
				}
				int o = -1;
				if (same_pairs || clash[0] < clash[1] || (clash[0] == clash[1] && agree[0] > agree[1]))
					o = 0;
				else if (clash[1] < clash[0] || (clash[0] == clash[1] && agree[1] > agree[0]))
					o = 1;
				if (same_pairs || clash[0] != clash[1] || agree[0] != agree[1])
					g_mt_orient_sure[m.id] = g_frame;
				else
					g_mt_orient_sure.erase(m.id);
				if (o >= 0)
				{
					if (!same_pairs)
					{
						++g_mt_first_at[o];
						g_mt_reversed[m.id] = o == 1;
					}
					for (size_t k = 0; k < n; ++k)
					{
						const n3d::Car &c = cars[order[k].second];
						const n3d::MotionCar &mc = m.cars[o == 0 ? k : n - 1 - k];
						// which way the car faces: towards the end ahead, as the game drew it
						const double fx = c.front_at_a ? c.ax : -c.ax, fy = c.front_at_a ? c.ay : -c.ay;
						const bool faces_ahead = fx * (ax - (cam.Xc + c.cx)) + fy * (ay - (cam.Yc + c.cy)) > 0;
						if (!same_pairs)
							++g_mt_face[(faces_ahead == (!mc.flip != (o == 1))) ? 0 : 1];
					}
				}
			}
			// Which of the record's cars each drawn car is: with the end ahead in the picture, the first
			// drawn is the record's head car and the rest follow one by one; else, with the end behind
			// in it, counted from the record's last car; with neither (a long train seen close), by
			// where the record's cars lie on the track, if most of them say the same. A car counted
			// from an end is bound to its record's car; one placed only gives its unit until bound.
			// (Laid on the track, a record's cars run behind or ahead of the drawn ones by what the
			// couplings and the track's curves add up to over the train: counted, never by place
			// alone where an end is seen.)
			{
				const size_t n = m.cars.size(), cnt = hit->count;
				double drawn_len = 0;
				for (size_t k = hit->first; k < hit->first + hit->count; ++k)
					drawn_len += 2.0 * std::hypot(cars[k].ax, cars[k].ay);
				const double mean_len = drawn_len / double(std::max<size_t>(cnt, 1));
				const double margin = 0.5 * mean_len;
				const auto inside = [&](double x, double y) { return std::fabs(x - cam.Xc) < hx - margin && std::fabs(y - cam.Yc) < hy - margin; };
				const bool front_in = inside(hit->ex[ahead], hit->ey[ahead]), rear_in = inside(hit->ex[1 - ahead], hit->ey[1 - ahead]);
				std::vector<n3d::LaidCar> laid;
				std::vector<int32_t> units;
				bool reversed = false;
				const bool laid_ok = lay(m, node, mean_len / lat_scale, double(g_mt_head) * lat_scale, laid, units, reversed);
				// each drawn car's nearest laid car (for when neither end is in view)
				std::vector<long> nearest(cnt, -1);
				for (size_t k = 0; k < cnt && laid_ok; ++k)
				{
					const n3d::Car &c = cars[order[k].second];
					const double cx = cam.Xc + c.cx, cy = cam.Yc + c.cy;
					double nd = 1e30;
					size_t nj = SIZE_MAX;
					for (size_t j = 0; j < laid.size(); ++j)
					{
						const double dd = std::hypot((laid[j].fx + laid[j].bx) * 0.5 - cx, (laid[j].fy + laid[j].by) * 0.5 - cy);
						if (dd < nd) { nd = dd; nj = j; }
					}
					if (nj != SIZE_MAX && nd < 0.35 * std::hypot(laid[nj].fx - laid[nj].bx, laid[nj].fy - laid[nj].by))
						nearest[k] = long(nj);
				}
				long first = -1;
				const int how = n3d::cars_of_record(n, cnt, front_in, cd.by_place, rear_in, nearest, first); // 1 from the end ahead, 2 from the end behind, 3 by place
				(how == 1 ? g_mt_by_front : how == 2 ? g_mt_by_rear : how == 3 ? g_mt_by_place : g_mt_unmapped) += 1;
				std::string seq_drawn, seq_record;
				// Which of its cars line up with the record's beyond doubt: all of them, when the whole
				// train is in view, as many cars as its record has, and which way round it is sure; else
				// the car at the end it is counted from, if its record's ends are alike or the way round
				// it is was found sure before. Only those teach and test the hashes (car_identity.h).
				const auto sure_way = g_mt_orient_sure.find(m.id);
				const bool way_sure = sure_way != g_mt_orient_sure.end() && g_frame - sure_way->second < 600; // (within ten seconds or so)
				const bool whole = how < 3 && n == cnt && front_in && rear_in && way_sure;
				const bool ends_alike = n > 0 && m.cars.front().unit_hash == m.cars.back().unit_hash;
				std::vector<uint16_t> drawn_spans;
				for (size_t k = hit->first; k < hit->first + hit->count; ++k)
					drawn_spans.push_back(cars[k].span);
				const std::vector<std::string> train_mods = n3d::sure_mods(g_stock, drawn_spans);
				std::vector<std::string> backing = record_mods(m);
				for (const std::string &tm : train_mods)
					if (std::find(backing.begin(), backing.end(), tm) == backing.end())
						backing.push_back(tm);
				for (size_t k = 0; k < cnt && how > 0; ++k)
				{
					const size_t j = size_t(first) + k;
					if (j >= n)
						break;
					n3d::Car &c = cars[order[k].second];
					const size_t r = reversed ? n - 1 - j : j;
					const uint64_t h = m.cars[r].unit_hash;
					const uint8_t was_src = c.unit_src;
					const int32_t was_unit = c.unit;
					c.hash = h;
					// lined up beyond doubt: what the hash is, tested and taught (a vote only from a car
					// its own sprite told: else it would learn what it already said, or a neighbour's)
					const bool solid = how < 3 && (whole || (((how == 1 && k == 0) || (how == 2 && k + 1 == cnt)) && (way_sure || ends_alike)));
					if (solid)
					{
						n3d::Sighting sg;
						sg.train = m.id;
						sg.at = now_s;
						sg.sprite_unit = was_src == n3d::unit_from::sprite ? was_unit : -1;
						sg.span = c.span;
						sg.mods = &train_mods;
						g_units_book.sighted(h, sg, g_stock);
					}
					const n3d::HashEntry *he = g_units_book.find(h);
					if (he == nullptr || he->unit < 0 || he->sure < n3d::kHashSession)
					{
						if (c.unit < 0)
							c.why = n3d::car_why::hash_unknown;
						continue;
					}
					if (!n3d::may_apply(*he, g_stock, c.span, backing))
					{
						if (c.unit < 0)
							c.why = n3d::car_why::hash_unsure;
						continue;
					}
					const int32_t u = he->unit;
					if (std::abs(int(g_stock.units[size_t(u)].span()) - int(c.span)) > 3)
						continue;
					if (was_src == n3d::unit_from::sprite && was_unit >= 0 && was_unit != u)
						continue; // its own picture says otherwise
					if (u != c.unit)
						++g_mt_applied;
					c.unit = u;
					c.unit_src = how < 3 ? n3d::unit_from::record : n3d::unit_from::placed;
					if (how < 3)
					{
						c.bind_train = n3d::motion::index_of(m.id);
						c.bind_index = uint16_t(r);
					}
					if (detail && g_mt_detail.size() < 1500)
					{
						seq_drawn += g_stock.units[size_t(u)].id + " ";
						seq_record += std::to_string(r) + " ";
					}
					// what the picture is, as a verified hash not taught by the sprites says, counted from an
					// end (as the sprites taught it, it would teach the picture what it already said)
					const uint32_t pic = n3d::picture_of(c);
					if (how < 3 && he->sure >= n3d::kHashVerified && he->from != n3d::hash_from::cars && !g_pic_shared.count(pic))
					{
						auto &pv = g_pic_votes[pic];
						++pv[u];
						if (pv.size() > 1)
						{
							g_pic_shared.insert(pic);
							g_car_picture_guesses.erase(pic);
							g_pic_votes.erase(pic);
							const auto was = g_car_pictures.find(pic);
							if (was != g_car_pictures.end())
							{
								g_car_pictures.erase(was);
								--g_pics_learnt;
							}
						}
						else if (pv[u] >= 3 && !g_car_pictures.count(pic))
						{
							g_car_pictures[pic] = u;
							++g_pics_learnt;
						}
					}
				}
				// told from the end ahead: how far ahead of the place the game drew the head, and the
				// room between cars whose units are now known
				if (how == 1 && laid_ok && !laid.empty())
				{
					const double drawn_ahead = (hit->ex[ahead] - laid.front().fx) * tx + (hit->ey[ahead] - laid.front().fy) * ty;
					mt_learn(g_mt_head_seen, float(drawn_ahead / lat_scale) + g_mt_head, g_mt_head);
					for (size_t k = 0; k + 1 < cnt && k + 1 < n; ++k)
					{
						const n3d::Car &c0 = cars[order[k].second], &c1 = cars[order[k + 1].second];
						if (c0.unit_src != n3d::unit_from::record || c1.unit_src != n3d::unit_from::record)
							continue;
						const double apart = std::hypot(double(c1.cx) - c0.cx, double(c1.cy) - c0.cy) / lat_scale;
						const double lengths = 0.5 * (g_stock.units[size_t(c0.unit)].length + g_stock.units[size_t(c1.unit)].length);
						mt_learn(g_mt_gap_seen, float(apart - lengths), g_mt_gap);
					}
				}
				if (detail && g_mt_detail.size() < 1500)
				{
					char head[200];
					snprintf(head, sizeof(head), "%strain %u: %zu cars in its record, %zu drawn (end ahead %s, end behind %s), told %s from car %ld%s: units ",
						g_mt_detail.empty() ? "" : " || ", n3d::motion::index_of(m.id), n, cnt, front_in ? "in view" : "out of view", rear_in ? "in view" : "out of view",
						how == 1 ? "from the end ahead" : how == 2 ? "from the end behind" : how == 3 ? "by place" : "not at all", first, reversed ? " (its record turned round)" : "");
					g_mt_detail += head + seq_drawn + "for record cars " + seq_record;
				}
			}
			continue;
		}
		// not drawn by the game: laid on the track from its record, if it is near enough
		if (std::hypot(px - cam.Xc, py - cam.Yc) > range || m.cars.empty())
			continue;
		const bool face_turned = g_mt_face[1] > g_mt_face[0];
		const size_t n = m.cars.size();
		std::vector<n3d::LaidCar> laid;
		std::vector<int32_t> units;
		bool reversed = false;
		if (!lay(m, node, 0.0, double(g_mt_head) * lat_scale, laid, units, reversed))
			continue;
		// a train with a car on the game's picture is the game's to draw
		bool on_image = false;
		for (const n3d::LaidCar &lc : laid)
		{
			const double mx = (lc.fx + lc.bx) * 0.5, my = (lc.fy + lc.by) * 0.5;
			on_image = on_image || (std::fabs(mx - cam.Xc) < hx && std::fabs(my - cam.Yc) < hy);
		}
		if (on_image)
		{
			++g_mt_on_image;
			continue;
		}
		const auto col = g_mt_colours.find(m.id);
		const uint16_t train_no = uint16_t(kLaidTrain + std::min(g_mt_laid, 15000));
		for (size_t k = 0; k < laid.size(); ++k)
		{
			const n3d::LaidCar &lc = laid[k];
			const n3d::MotionCar &mc = m.cars[reversed ? n - 1 - k : k];
			const int32_t unit = units[k];
			n3d::Car c;
			c.cx = float((lc.fx + lc.bx) * 0.5 - cam.Xc);
			c.cy = float((lc.fy + lc.by) * 0.5 - cam.Yc);
			c.ax = float((lc.fx - lc.bx) * 0.5); // +a towards the train's head
			c.ay = float((lc.fy - lc.by) * 0.5);
			const double la = std::hypot(c.ax, c.ay);
			if (la < 1e-3)
				continue;
			const double width = unit >= 0 && g_stock.units[size_t(unit)].width > 0 ? g_stock.units[size_t(unit)].width : 3.0;
			const double lb = width * 0.5 / 0.6 * lat_scale; // as wide as the game's sprite would be (trains.h draws 0.6 of it)
			c.bx = float(-c.ay / la * lb);
			c.by = float(c.ax / la * lb);
			c.head = k == 0;
			c.tail = k + 1 == laid.size();
			if (col != g_mt_colours.end()) { c.c1 = col->second.first; c.c2 = col->second.second; }
			c.group = n3d::is_tunnel(lc.level) ? 0 : (n3d::is_viaduct(lc.level) ? 2 : 1);
			c.unit = unit;
			c.unit_src = unit >= 0 ? n3d::unit_from::record : n3d::unit_from::none;
			c.span = unit >= 0 ? g_stock.units[size_t(unit)].span() : 0;
			c.hash = mc.unit_hash;
			if (unit < 0)
				c.why = g_units_book.sure(mc.unit_hash) >= n3d::kHashSession ? n3d::car_why::hash_unsure : n3d::car_why::hash_unknown;
			c.front_at_a = (!mc.flip != reversed) != face_turned;
			c.train = train_no;
			cars.push_back(c);
			++g_mt_laid_cars;
			if (c.cx * c.cx + c.cy * c.cy < g_mt_nearest[0] * g_mt_nearest[0] + g_mt_nearest[1] * g_mt_nearest[1])
			{
				g_mt_nearest[0] = c.cx; g_mt_nearest[1] = c.cy; g_mt_nearest[2] = c.group;
			}
		}
		++g_mt_laid;
	}
}

// for the log
std::string mt_summary()
{
	char line[2000];
	int votes = 0;
	std::string where;
	for (int b = 0; b < 10; ++b)
	{
		votes += g_mt_where[b];
		where += (b ? " " : "") + std::to_string(g_mt_where[b]);
	}
	AcquireSRWLockShared(&g_mt_lock);
	const bool busy = g_mt_busy || g_mt_wanted;
	ReleaseSRWLockShared(&g_mt_lock);
	snprintf(line, sizeof(line), "%zu trains read (from %zu buffers%s), %d of them drawn by the game and matched (%d of them by their cars, the head out of view; their cars told apart from the end ahead %d, from the end behind %d, by place %d, not %d), %d laid off its picture (%d cars), %d off the screen's picture but on it, %d on track not in the save; the nearest laid %.0f m east, %.0f m north (level %.0f) | the place on the train, by tenths from its head: %s (%d) | first car at the head %d, at the tail %d | couplings %.2f m, the head drawn %.2f m ahead of its record (%zu, %zu samples) | cars facing as their flip says %d, the other way %d | unit hashes: %zu verified, %zu for this session, %zu hints (%d told by fits of the mods' compositions, %d trains' patterns fitted one, %d fits refused as seen wrong before; %d revoked, %d taken back to hints since the start); %d cars on screen given their unit by their record",
		g_mtrains.size(), g_mt_reads.size(), busy ? ", searching" : "", g_mt_matched, g_mt_by_cars, g_mt_by_front, g_mt_by_rear, g_mt_by_place, g_mt_unmapped, g_mt_laid, g_mt_laid_cars, g_mt_on_image, g_mt_off_track, g_mt_nearest[0], g_mt_nearest[1], g_mt_nearest[2], where.c_str(), votes, g_mt_first_at[0], g_mt_first_at[1], double(g_mt_gap), double(g_mt_head), g_mt_gap_seen.size(), g_mt_head_seen.size(), g_mt_face[0], g_mt_face[1], g_units_book.count(n3d::kHashVerified), g_units_book.count(n3d::kHashSession) - g_units_book.count(n3d::kHashVerified),
		g_units_book.count(n3d::kHashHint) - g_units_book.count(n3d::kHashSession), g_mt_by_comp, g_mt_patterns_fitted, g_units_book.refused_fits, g_units_book.revoked, g_units_book.demoted, g_mt_applied);
	return line;
}

// ---------------------------------------------------------------- per-frame logic

// `poisoned`: the lock had been wrong for a while, so imagery remembered with it is misplaced.
void drop_lock(n3d::Camera &cam, const char *why, bool poisoned)
{
	logf("lock dropped: %s | scale %.6f px/m, tile zoom %d, coloured share %.3f", why, cam.s, cam.z, g_mask.chance);
	g_have_lock = false;
	g_strikes = 0;
	cam.locked = false;
	if (poisoned)
		forget_memory();
	++g_relocks;
}

// Called once per frame, right before the game uploads constants for its first interface draw.
void on_boundary(ID3D11Buffer *any_game_buffer)
{
	ensure_started();
	++g_boundaries;
	g_world_updates = g_fc.world_updates;
	g_tiles = g_fc.ntiles;

	// Whatever else happens in this frame, the game's interface is drawn to the game's own
	// target: a railway layer still bound here (the last thing in the world layer was railway)
	// is taken off first, before anything below can decide that the frame is not for us.
	if (g_redirected)
	{
		ID3D11Device *d = nullptr;
		any_game_buffer->GetDevice(&d);
		ID3D11DeviceContext *c = nullptr;
		if (d != nullptr)
			d->GetImmediateContext(&c);
		if (c != nullptr)
		{
			unredirect(c);
			c->Release();
		}
		safe_release(d);
	}

	n3d::Camera cam;
	if (!n3d::derive_camera(g_fc, cam, g_last_T))
	{
		// A world layer that is not the map (the notice the game shows at its highest speed):
		// what went to the railway's layer is not put back by anyone, so no more goes there.
		g_split_on = false;
		g_rail_frame = g_icon_frame = ~uint64_t(0);
		return;
	}
	g_map_frame = true;
	g_last_T = cam.T;
	const bool wide = n3d::view_too_wide(cam);
	// The game's own camera says where the view is, anywhere on the map and at any zoom. The
	// older ways below (following from frame to frame, the track on screen, the image) only
	// have a say in a frame where it does not answer.
	g_memcam_spoke = memcam_locate(cam);
	if (g_memcam_spoke)
	{
		const bool jumped = g_have_lock && g_cam.locked && (std::fabs(cam.Xc - g_lock_x) > cam.T * 0.5 || std::fabs(cam.Yc - g_lock_y) > cam.T * 0.5) && std::fabs(cam.s - g_cam.s) <= 0.1 * g_cam.s;
		if (!g_have_lock || g_memcam_frames == 1)
		{
			double lon, lat;
			n3d::mercator_to_lonlat(cam.Xc, cam.Yc, lon, lat);
			++g_memcam_locks;
			if (g_memcam_locks <= 10 || g_memcam_locks % 50 == 0)
				logf("LOCKED by the game's own camera: centre lon %.6f lat %.6f | scale %.6f px/m, tile zoom %d | %zu places in memory hold it", lon, lat, cam.s, cam.z, g_memcam.size());
		}
		g_memcam_jumps += jumped ? 1 : 0;
		g_have_lock = true;
		g_strikes = 0;
	}
	// So wide a view cannot be followed from frame to frame. While the game's camera is being
	// read it need not be: a frame in which it did not answer (the zoom is in motion) is simply
	// a frame without a place, and the lock is given up only once it has been silent for a while.
	// (Until then the place is carried over from the last frame like any other; at this width
	// the view is drawn flat anyway.)
	if (wide && g_have_lock && !g_memcam_spoke && (g_memcam.empty() || g_memcam_silent > 45))
		drop_lock(cam, "the view is wider than a quarter of the globe", false);

	// Carry the lock over from the last frame. Following is only trustworthy for small steps,
	// so anything else is checked against the image straight away. When the scale changed,
	// a second guess assumes the zoom kept the map point under the cursor fixed.
	n3d::Camera alt = cam;
	bool have_alt = false, uncertain = false, teleport = false;
	if (g_have_lock && !g_memcam_spoke)
	{
		const double moved = n3d::follow(cam, g_lock_x, g_lock_y);
		const bool scale_changed = g_cam.valid && std::fabs(cam.s - g_cam.s) > 1e-6 * g_cam.s;
		double cx, cy;
		if (scale_changed && g_cam.locked && cursor_logical(cam, cx, cy))
		{
			const n3d::Vec2d anchor = n3d::unproject(g_cam, cx, cy);
			n3d::follow(alt, anchor.x - (cx - cam.W * 0.5) / cam.s, anchor.y + (cy - cam.H * 0.5) / cam.s);
			have_alt = std::fabs(alt.Xc - cam.Xc) > cam.T * 0.5 || std::fabs(alt.Yc - cam.Yc) > cam.T * 0.5;
		}
		teleport = moved > 0.25 && !scale_changed;
		uncertain = moved > 0.25 || have_alt || (g_cam.valid && std::fabs(cam.s - g_cam.s) > 0.1 * g_cam.s);
	}

	ID3D11Device *dev = nullptr;
	any_game_buffer->GetDevice(&dev);
	if (dev == nullptr)
		return;
	g_dev_seen = dev;
	ID3D11DeviceContext *ctx = nullptr;
	dev->GetImmediateContext(&ctx);
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11DepthStencilView *dsv = nullptr;
	ID3D11Resource *res = nullptr;
	ID3D11Texture2D *tex = nullptr;
	if (ctx != nullptr)
	{
		unredirect(ctx); // the world layer is done: the game's own target is bound again
		ctx->OMGetRenderTargets(1, &rtv, &dsv);
	}
	if (rtv != nullptr)
		rtv->GetResource(&res);
	g_world_target = res;
	if (res != nullptr)
		res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&tex));

	if (tex != nullptr && ensure_gfx(dev))
	{
		D3D11_TEXTURE2D_DESC td;
		tex->GetDesc(&td);

		// the railway layer, if this frame's railway went there: resolved for the shaders, and the image the lock is checked against
		const bool railed = g_rail_frame == g_frame && g.rail_ms != nullptr && g.rail_tex != nullptr && g.sw == td.Width && g.sh == td.Height;
		if (railed)
		{
			if (td.SampleDesc.Count > 1)
				ctx->ResolveSubresource(g.rail_tex, 0, g.rail_ms, 0, g.sfmt);
			else
				ctx->CopyResource(g.rail_tex, g.rail_ms);
		}
		else if (g_rail_frame == g_frame)
			g_rail_frame = ~uint64_t(0); // drawn to a layer that does not fit this target: not usable
		if (g_icon_frame == g_frame && g.icon_ms != nullptr && g.icon_tex != nullptr && g.sw == td.Width && g.sh == td.Height)
		{
			if (td.SampleDesc.Count > 1)
				ctx->ResolveSubresource(g.icon_tex, 0, g.icon_ms, 0, g.sfmt);
			else
				ctx->CopyResource(g.icon_tex, g.icon_ms);
		}
		else if (g_icon_frame == g_frame)
			g_icon_frame = ~uint64_t(0);
		if (!g_icon_wanted.empty())
			read_icon_layers(dev, ctx);
		// the track the game drew this frame, and where it says the view is
		bool track_spoke = false;
		if (g_live_tracks && g_track_models)
		{
			g_dump_view = view_is_3d() && shown_is_3d();
			g_dump_by_memory = g_memcam_spoke;
			live_collect(dev, ctx, cam);
			if (g_tracks_ok && !wide && !g_memcam_spoke && g_live_ends.size() >= 12 && (!g_have_lock || uncertain || g_frame % 24 == 0))
			{
				Timed timed(g_c_check);
				if (g_mids.T != cam.T)
					g_mids.build(cam.T);
				const n3d::GeoMatch gm = n3d::match_geometry(cam, g_mids, g_live_ends);
				++g_geo_matches;
				if (gm.ok)
				{
					track_spoke = true;
					double lon, lat;
					n3d::mercator_to_lonlat(gm.Xc, gm.Yc, lon, lat);
					const auto at = [&](const n3d::Camera &c) { return std::fabs(gm.Xc - c.Xc) < cam.T * 0.5 && std::fabs(gm.Yc - c.Yc) < cam.T * 0.5; };
					if (!g_have_lock)
					{
						cam.Xc = gm.Xc; cam.Yc = gm.Yc; cam.locked = true;
						g_have_lock = true;
						++g_geo_locks;
						logf("LOCKED by the track on screen: centre lon %.6f lat %.6f | %d of %d piece ends are where the save has track, the next best place has %d | scale %.6f px/m, tile zoom %d",
							lon, lat, gm.votes, gm.ends, gm.second, cam.s, cam.z);
					}
					else if (at(cam))
					{
						++g_geo_confirms;
						if (have_alt) ++g_plain_wins;
					}
					else if (have_alt && at(alt))
					{
						cam = alt; // the zoom was about the cursor
						++g_alt_wins;
						++g_zoom_fixes;
					}
					else
					{
						++g_geo_moves;
						if (g_geo_moves <= 20 || g_geo_moves % 50 == 0)
							logf("lock moved: the track on screen is at lon %.6f lat %.6f (%d of %d piece ends agree, next best %d), not where the view was followed to | scale %.6f px/m, tile zoom %d",
								lon, lat, gm.votes, gm.ends, gm.second, cam.s, cam.z);
						cam.Xc = gm.Xc; cam.Yc = gm.Yc;
						forget_memory(); // remembered with the wrong place
						++g_relocks;
					}
					g_strikes = 0;
					have_alt = false; uncertain = false; teleport = false;
				}
			}
		}
		const bool check = g_data_ok && !wide && !track_spoke && !g_memcam_spoke && (g_have_lock ? (uncertain || g_frame % 60 == 0 || g_frame == g_recheck_at) : (g_frame % 10 == 0));
		bool mask_read = false;
		if (check)
		{
			Timed timed_check(g_c_check);
			mask_read = read_mask(dev, ctx, railed ? g.rail_ms : tex, td, cam);
		}
		if (mask_read)
		{
			if (g_have_lock)
			{
				n3d::Measure a = n3d::measure(cam, g_mask, g_data.nodes), b;
				if (have_alt)
					b = n3d::measure(alt, g_mask, g_data.nodes);
				// remember which guess the game's zoom has been confirming
				if (have_alt && b.confirms() && !a.confirms()) ++g_alt_wins;
				if (have_alt && a.confirms() && !b.confirms()) ++g_plain_wins;
				const float chance = g_mask.chance;
				if (have_alt && b.usable() && !b.refutes(chance) && (a.refutes(chance) || !a.usable() || b.rate() > a.rate() + 0.1f))
				{
					cam = alt; a = b; // the zoom was about the cursor
					have_alt = false;
					++g_zoom_fixes;
				}
				cam.n = a.n; cam.rate = a.rate();
				char why[160];
				if (a.refutes(chance))
				{
					// A low score alone does not say the lock is wrong: close in, the game paints
					// rails and sleepers instead of line colours, and a right lock scores next to
					// nothing. What does say so is another place that fits the image well. So the
					// image is searched: a good fit elsewhere takes the lock over, and a lock that
					// was being followed in small steps is otherwise kept. Only after a jump, when
					// the new place was a guess to begin with, is an unconfirmed lock given up.
					const n3d::MatchResult found = n3d::match(cam, g_mask, g_data.nodes);
					++g_matches;
					if (found.ok && (std::fabs(found.Xc - cam.Xc) > cam.T * 0.5 || std::fabs(found.Yc - cam.Yc) > cam.T * 0.5))
					{
						double lon, lat;
						n3d::mercator_to_lonlat(found.Xc, found.Yc, lon, lat);
						logf("lock moved: the image fits lon %.6f lat %.6f (hit rate %.2f over %d nodes) and not where it was followed to (%.2f over %d) | scale %.6f px/m, tile zoom %d",
							lon, lat, found.rate, found.n, a.rate(), a.n, cam.s, cam.z);
						cam.Xc = found.Xc; cam.Yc = found.Yc; cam.rate = found.rate; cam.n = found.n;
						forget_memory(); // remembered with the wrong place
						++g_relocks;
						g_strikes = 0;
					}
					else if (found.ok)
						g_strikes = 0; // the search agrees with the lock after all
					else if (teleport || have_alt)
					{
						snprintf(why, sizeof(why), "image check failed (hit rate %.2f over %d nodes) after %s", a.rate(), a.n, teleport ? "the view jumped" : "an ambiguous zoom");
						drop_lock(cam, why, false);
					}
					else
					{
						++g_strikes;
						++g_locks_kept;
						if (g_locks_kept <= 3 || g_locks_kept % 50 == 0)
							logf("lock kept: nothing in the image to check it against (hit rate %.2f over %d nodes, coloured share %.3f, %d times so far) | scale %.6f px/m",
								a.rate(), a.n, chance, g_locks_kept, cam.s);
					}
				}
				else if (a.usable())
					g_strikes = 0;
				if (!g_have_lock)
					;
				else if (!a.usable())
				{
					if (have_alt && g_alt_wins >= 3 && g_plain_wins == 0)
						cam = alt; // nothing in view to check, but zooms have always been about the cursor
					else if (have_alt && g_plain_wins >= 3 && g_alt_wins == 0)
						; // ... or always about the centre: keep the plain guess
					else if (have_alt || teleport)
					{
						// no tracks in view to check against, and the move was too big to follow blindly
						snprintf(why, sizeof(why), "%s with no tracks in view to confirm the new position", teleport ? "view jumped" : "zoom was ambiguous");
						drop_lock(cam, why, false);
					}
				}
			}
			if (!g_have_lock)
			{
				const n3d::MatchResult m = n3d::match(cam, g_mask, g_data.nodes);
				++g_matches;
				if (m.ok)
				{
					cam.Xc = m.Xc; cam.Yc = m.Yc; cam.locked = true; cam.rate = m.rate; cam.n = m.n;
					g_have_lock = true;
					double lon, lat;
					n3d::mercator_to_lonlat(m.Xc, m.Yc, lon, lat);
					logf("LOCKED: centre lon %.6f lat %.6f | hit rate %.2f over %d nodes, excess %.1f vs runner-up %.1f, %d candidates | scale %.6f px/m, tile zoom %d",
						lon, lat, m.rate, m.n, m.excess, m.second, m.candidates, cam.s, cam.z);
				}
				else if (g_matches <= 5 || g_matches % 30 == 0)
					logf("no lock: best hit rate %.2f over %d nodes, excess %.1f vs %.1f, %d candidates (mask coverage %.3f)",
						m.rate, m.n, m.excess, m.second, m.candidates, g_mask.chance);
			}
		}
		if (cam.locked)
		{
			g_lock_x = cam.Xc;
			g_lock_y = cam.Yc;
		}
		if (cam.locked && cam.n == 0)
		{
			cam.n = g_cam.n; cam.rate = g_cam.rate; // carry the last measurement for the status line
		}
		g_cam = cam;

		settle_view(cam.W / (2.0 * cam.s));
		// (whatever goes wrong in the drawing, out of memory or worse, does not reach ReShade and the game:
		// the game's pipeline is put back as it was, and the 3D view rests for ten seconds)
		static uint64_t rest_until = 0;
		const auto recover = [&](const char *what) {
			if (g_backup.live)
				g_backup.restore(ctx);
			rest_until = g_frame + 600;
			static int said = 0;
			if (said++ < 5)
				logf("3D view: drawing failed (%s); the game's own picture for ten seconds", what);
		};
		bool drew = false;
		if (view_is_3d() && shown_is_3d() && g_frame >= rest_until)
		{
			try
			{
				drew = render_3d(dev, ctx, tex, td, rtv, cam);
			}
			catch (const std::exception &e)
			{
				recover(e.what());
			}
			catch (...)
			{
				recover("?");
			}
		}
		if (drew)
		{
			// The label pass draws flat at 2D positions. Only skip it when it can be told apart
			// from window UI, which needs the two passes to use different pixel scales.
			const double k = double(td.Width) / cam.W;
			g_suppress_labels = k > 1.05;
			if (!g_suppress_labels && !g_scale_warned)
			{
				logf("display scale is %.2f: map labels cannot be told apart from window UI, leaving them visible in 3D", k);
				g_scale_warned = true;
			}
		}
		else
		{
			try
			{
				render_2d(dev, ctx, tex, td, cam);
			}
			catch (const std::exception &e)
			{
				recover(e.what());
			}
			catch (...)
			{
				recover("?");
			}
		}
	}
	safe_release(tex); safe_release(res); safe_release(rtv); safe_release(dsv);
	safe_release(ctx); safe_release(dev);
}

struct Mirror;
Mirror *mirror_of(const void *buffer);
void mirror_store(Mirror *m, uint64_t at, const void *data, size_t n);

bool on_update_buffer_region(reshade::api::device *, const void *data, reshade::api::resource dest, uint64_t offset, uint64_t size)
{
	if (g_busy || data == nullptr || dest.handle == 0)
		return false;
	live_touched(reinterpret_cast<const void *>(static_cast<uintptr_t>(dest.handle)));
	if (Mirror *m = mirror_of(reinterpret_cast<const void *>(static_cast<uintptr_t>(dest.handle))))
	{
		// one of the vertex buffers watched below, written in one call
		D3D11_BUFFER_DESC md;
		reinterpret_cast<ID3D11Buffer *>(static_cast<uintptr_t>(dest.handle))->GetDesc(&md);
		const uint64_t room = offset < md.ByteWidth ? md.ByteWidth - offset : 0;
		++g_wr_updates;
		mirror_store(m, offset, data, size_t(size == 0 || size > room ? room : size));
		return false;
	}
	if (offset != 0)
		return false;
	if (g_boundary_done && g_layer == Layer::windows)
		return false; // nothing left to learn this frame
	ID3D11Buffer *buf = reinterpret_cast<ID3D11Buffer *>(static_cast<uintptr_t>(dest.handle));
	D3D11_BUFFER_DESC bd;
	buf->GetDesc(&bd);
	if ((bd.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0 || bd.ByteWidth < 64)
		return false;
	const uint64_t bytes = (size == 0 || size > bd.ByteWidth) ? bd.ByteWidth : size;
	if (bytes < 64)
		return false; // (a partial update of a few bytes: there are not 64 to look at)
	float f[16];
	memcpy(f, data, sizeof(f));
	if (!g_boundary_done)
	{
		const n3d::CbKind kind = g_fc.feed(f, bytes);
		if (kind == n3d::CbKind::world && bytes > 80)
		{
			g_cb_tx = f[12]; g_cb_ty = f[13]; // the tile the draws that follow belong to
			g_cb_rows_ok = bytes >= 192 + sizeof(g_cb_rows);
			if (g_cb_rows_ok)
				memcpy(g_cb_rows, static_cast<const uint8_t *>(data) + 192, sizeof(g_cb_rows));
		}
		if (kind == n3d::CbKind::ui && g_fc.world_updates > 0)
		{
			g_boundary_done = true;
			g_layer = Layer::labels;
			g_label_ortho = f[0];
			g_busy = true;
			const int64_t before = g_c_frame.ticks;
			{
				Timed timed(g_c_frame);
				on_boundary(buf);
			}
			if (g_c_frame.ticks - before > g_c_worst)
				g_c_worst = g_c_frame.ticks - before;
			g_busy = false;
		}
	}
	else if (bytes == 64 && n3d::is_ui_ortho(f) && std::fabs(f[0] - g_label_ortho) > 0.02f * g_label_ortho)
	{
		g_layer = Layer::windows; // pixel scale changed: the window UI pass has begun
		const bool was = g_busy;
		g_busy = true;
		label_finish();
		g_busy = was;
	}
	return false; // never block the game's own upload
}

// ---------------------------------------------------------------- what the game writes
//
// Two of the game's vertex buffers matter here: the interface's (the clock is read from it)
// and the ones the train sprites are drawn from. Each has a "mirror": a copy in plain memory
// of what the buffer holds, kept up to date from whatever the game is seen writing to it. The
// game fills them by mapping a write-only staging buffer, writing the vertices, unmapping it
// and copying a range of it into the real buffer. So: where a staging buffer that has fed a
// watched buffer is mapped is remembered, and when the game copies a range of it into a
// watched buffer, that same range is read from there into the buffer's mirror.
//
// The range is read at the copy and not while the buffer is mapped, because only the copy
// says which range matters: the staging buffer is large, is mapped many times a frame, and
// copying its start at every unmap cost a tenth of a second per frame. Reading it after the
// game has unmapped it relies on a staging buffer living in ordinary memory that stays where
// it is, which is how Direct3D 11 keeps them; the pages are checked to be readable first, so
// a driver that does otherwise costs the clock and the trains, not a crash.
//
// The other ways a buffer can be written (in one call with the data, or mapped itself) are
// followed too. Nothing is asked of the GPU, and the game's own data and calls are untouched.
// A mirror keeps what was written until it is overwritten, like the buffer itself: the game
// does not rewrite every buffer every frame.
struct Staged
{
	const void *buffer = nullptr; // a staging buffer of the game's, by identity
	void *mapped = nullptr;       // where it was last mapped
	size_t capacity = 0;
	uint64_t used = 0;            // the frame it last fed a watched buffer
};
constexpr int kStaged = 8;
Staged g_staged[kStaged];

struct Mirror
{
	const void *vb = nullptr;     // the game's vertex buffer, by identity
	bool ui = false;
	bool index = false;           // the interface's index buffer: kept only to know which vertices a draw uses
	std::vector<uint8_t> bytes;   // what it holds, as far as it was seen being written
	void *mapped = nullptr;       // set while the game has the buffer itself mapped for writing
	size_t capacity = 0;
	size_t need = 0;              // the furthest byte a draw has asked for
	uint64_t used = 0;
};
constexpr int kSpriteMirrors = 4;
Mirror g_ui_mirror, g_ui_index_mirror, g_sprite_mirror[kSpriteMirrors];
constexpr size_t kMirrorLimit = size_t(12) << 20;

Mirror *mirror_of(const void *buffer)
{
	if (buffer == nullptr)
		return nullptr;
	if (buffer == g_ui_mirror.vb)
		return &g_ui_mirror;
	if (buffer == g_ui_index_mirror.vb)
		return &g_ui_index_mirror;
	for (Mirror &m : g_sprite_mirror)
		if (m.vb == buffer)
			return &m;
	return nullptr;
}

// The mirror of a buffer sprites are drawn from; the least recently used one is given over to a new buffer.
Mirror *sprite_mirror_for(const void *buffer)
{
	Mirror *oldest = &g_sprite_mirror[0];
	for (Mirror &m : g_sprite_mirror)
	{
		if (m.vb == buffer)
		{
			m.used = g_frame;
			return &m;
		}
		if (m.used < oldest->used)
			oldest = &m;
	}
	*oldest = Mirror();
	oldest->vb = buffer;
	oldest->used = g_frame;
	return oldest;
}

void interface_written(const Mirror &m, uint64_t at, size_t n);
bool interface_wanted(const Mirror &m, uint64_t at, uint64_t n);

void mirror_store(Mirror *m, uint64_t at, const void *data, size_t n)
{
	if (at >= kMirrorLimit || n == 0)
		return;
	if (at + n > kMirrorLimit)
		n = size_t(kMirrorLimit - at);
	if (m->ui && !interface_wanted(*m, at, n))
		return; // not a part or not a frame that is looked at
	Timed timed(g_c_mirror);
	if (m->bytes.size() < size_t(at) + n)
		m->bytes.resize(size_t(at) + n);
	memcpy(m->bytes.data() + at, data, n);
	g_wr_bytes += int64_t(n);
	if (m->ui)
		interface_written(*m, at, n);
}

// Whether `n` bytes at `p` can be read without a fault.
bool readable(const void *p, size_t n)
{
	const uint8_t *at = static_cast<const uint8_t *>(p), *end = at + n;
	while (at < end)
	{
		MEMORY_BASIC_INFORMATION mbi;
		if (VirtualQuery(at, &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
			(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0)
			return false;
		at = static_cast<const uint8_t *>(mbi.BaseAddress) + mbi.RegionSize;
	}
	return true;
}

void on_map_buffer_region(reshade::api::device *, reshade::api::resource resource, uint64_t, uint64_t, reshade::api::map_access access, void **data)
{
	const void *buf = reinterpret_cast<const void *>(static_cast<uintptr_t>(resource.handle));
	if (buf == nullptr || data == nullptr || *data == nullptr)
		return;
	for (Staged &st : g_staged)
	{
		if (buf != st.buffer)
			continue;
		// ask the buffer itself how large it is: the game may have replaced it by another at the same address
		D3D11_BUFFER_DESC bd;
		reinterpret_cast<ID3D11Buffer *>(static_cast<uintptr_t>(resource.handle))->GetDesc(&bd);
		st.capacity = bd.Usage == D3D11_USAGE_STAGING ? bd.ByteWidth : 0;
		st.mapped = st.capacity > 0 ? *data : nullptr;
		++g_wr_maps;
		return;
	}
	if (access == reshade::api::map_access::read_only)
		return;
	live_touched(buf); // if it is one of the buffers track was read from, it is being rewritten
	Mirror *m = mirror_of(buf);
	if (m != nullptr && !m->ui) // the interface's buffer is known to be filled by copies
	{
		D3D11_BUFFER_DESC bd;
		reinterpret_cast<ID3D11Buffer *>(static_cast<uintptr_t>(resource.handle))->GetDesc(&bd);
		m->capacity = bd.ByteWidth;
		m->mapped = *data;
	}
}

void on_unmap_buffer_region(reshade::api::device *, reshade::api::resource resource)
{
	const void *buf = reinterpret_cast<const void *>(static_cast<uintptr_t>(resource.handle));
	if (buf == nullptr)
		return;
	Mirror *m = mirror_of(buf);
	if (m != nullptr && m->mapped != nullptr)
	{
		// the buffer itself was mapped and written: take what the draws have been asking for, and a bit more
		size_t n = m->need + m->need / 4 + (size_t(1) << 14);
		n = n > m->capacity ? m->capacity : n;
		n = n > (size_t(1) << 20) ? (size_t(1) << 20) : n;
		const void *from = m->mapped;
		m->mapped = nullptr;
		++g_wr_direct;
		mirror_store(m, 0, from, n);
	}
}

bool on_copy_buffer_region(reshade::api::command_list *, reshade::api::resource source, uint64_t source_offset, reshade::api::resource dest, uint64_t dest_offset, uint64_t size)
{
	if (g_busy || source.handle == 0 || size == 0)
		return false;
	live_touched(reinterpret_cast<const void *>(static_cast<uintptr_t>(dest.handle)));
	Mirror *m = mirror_of(reinterpret_cast<const void *>(static_cast<uintptr_t>(dest.handle)));
	if (m == nullptr)
		return false;
	++g_wr_copies;
	const void *src = reinterpret_cast<const void *>(static_cast<uintptr_t>(source.handle));
	Staged *st = nullptr, *oldest = &g_staged[0];
	for (Staged &c : g_staged)
	{
		if (c.buffer == src)
		{
			st = &c;
			break;
		}
		if (c.used < oldest->used)
			oldest = &c;
	}
	if (st == nullptr)
	{
		// first seen feeding a watched buffer: from its next mapping on, where it lives is known
		*oldest = Staged();
		oldest->buffer = src;
		oldest->used = g_frame;
		++g_wr_unseen;
		return false;
	}
	st->used = g_frame;
	const bool in_range = st->mapped != nullptr && source_offset + size <= st->capacity && size <= kMirrorLimit;
	const uint8_t *from = static_cast<const uint8_t *>(st->mapped) + source_offset;
	if (g_wr_logged < 12)
	{
		++g_wr_logged;
		logf("vertex data: %llu bytes copied into the %s buffer at %llu, from %llu in a staging buffer of %zu bytes (%s)", static_cast<unsigned long long>(size), m->ui ? "interface" : "sprite",
			static_cast<unsigned long long>(dest_offset), static_cast<unsigned long long>(source_offset), st->capacity, st->mapped == nullptr ? "never seen mapped" : (in_range ? "followed" : "out of range"));
	}
	if (!in_range || !readable(from, size_t(size)))
	{
		++g_wr_short;
		return false;
	}
	mirror_store(m, dest_offset, from, size_t(size));
	return false; // never stops the game's own copy
}

// ---------------------------------------------------------------- trains
//
// The game draws its trains as sprites. While the 3D view is up, each sprite draw is noted
// and its vertices are taken from the mirror of the buffer it draws from; trains.h turns them
// into boxes with lit windows and lamps.
const void *g_train_vb = nullptr; // the buffer sprites were last drawn from, by identity

// A draw of train sprites is about to happen: take its vertices.
void record_sprites(ID3D11DeviceContext *ctx, uint32_t index_count, int32_t vertex_offset)
{
	if (index_count < 6 || index_count > 600000)
		return;
	ID3D11Buffer *vb = nullptr;
	UINT stride = 0, off = 0;
	ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
	if (vb != nullptr && stride == 28)
	{
		g_train_vb = vb;
		Mirror *m = sprite_mirror_for(vb);
		++g_train_draws;
		const uint64_t start = uint64_t(off) + uint64_t(vertex_offset < 0 ? 0 : vertex_offset) * 28, bytes = uint64_t(index_count / 6) * 4 * 28;
		if (start + bytes > m->need && start + bytes < kMirrorLimit)
			m->need = size_t(start + bytes);
		if (start + bytes <= m->bytes.size() && g_sprite_bytes.size() + bytes <= kMaxCars * 4 * 28)
		{
			g_sprite_bytes.insert(g_sprite_bytes.end(), m->bytes.begin() + long(start), m->bytes.begin() + long(start + bytes));
			// the game draws the trains of each level right after that level's track
			const bool known = g_live_tracks && g_live_frame.track_draws > 0;
			g_sprite_chunks.push_back({ size_t(bytes), uint8_t(known ? g_live_frame.last_class() : 255) });
		}
		else
			++g_sprite_misses;
	}
	safe_release(vb);
}

// ---------------------------------------------------------------- signals and signs
//
// The game marks what stands by its tracks with icons: flat pictures, always sixteen pixels
// across. Their vertices travel the same way the train sprites do and are read the same way;
// which icon one is, is which picture of the game's icon array it shows, and what a picture
// is, is found out by looking at it once (trains.h: classify_icon). Signals become signals,
// balises boxes between the rails, everything else a board on a post that shows the picture.
// The icons that got a model are then wiped off the flat icon layer.
uint8_t icon_kind(uint16_t layer)
{
	if (layer >= kIconLayers)
		return n3d::prop_kind::unknown;
	if (g_icon_class[layer] == 0 && g_icon_wanted.size() < 32 && std::find(g_icon_wanted.begin(), g_icon_wanted.end(), layer) == g_icon_wanted.end())
		g_icon_wanted.push_back(layer);
	return g_icon_class[layer] == 255 ? uint8_t(n3d::prop_kind::unknown) : g_icon_class[layer];
}

LayerRead g_icon_reads_slot[2]; // (as the track art: copied out one frame, classified once the card has done it)
void read_icon_layers(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
	std::vector<uint8_t> px;
	const auto classified = [&](uint16_t layer, int got, const LayerRead &r) {
		uint8_t kind = 255; // looked at, and nothing to make of it
		if (got > 0)
		{
			kind = n3d::classify_icon(px.data(), int(r.desc.Width), int(r.desc.Height));
			if (kind == n3d::prop_kind::unknown)
				kind = 255;
		}
		g_icon_class[layer] = kind;
		++g_icon_reads;
		static const char *names[] = { "nothing", "a signal showing proceed", "a signal showing stop", "a balise", "a sign" };
		logf("icons: picture %u is %s", unsigned(layer), kind < 5 ? names[kind] : "nothing that can be told");
	};
	for (LayerRead &r : g_icon_reads_slot)
	{
		if (!r.pending)
			continue;
		const int got = read_art(ctx, r, g_test_wait, px);
		if (got == 0)
			continue;
		r.pending = false;
		classified(r.layer, got, r);
	}
	int budget = g_test_wait ? 32 : 2;
	for (size_t k = 0; k < g_icon_wanted.size() && budget > 0 && g_icon_art != nullptr; ++k)
	{
		const uint16_t layer = g_icon_wanted[k];
		bool on_its_way = false;
		LayerRead *slot = nullptr;
		for (LayerRead &r : g_icon_reads_slot)
		{
			on_its_way = on_its_way || (r.pending && r.layer == layer);
			if (!r.pending && slot == nullptr)
				slot = &r;
		}
		if (on_its_way)
			continue;
		if (slot == nullptr)
			break;
		--budget;
		if (!copy_art(dev, ctx, g_icon_art, layer, *slot))
		{
			classified(layer, -1, *slot);
			continue;
		}
		slot->layer = layer;
		slot->pending = true;
		if (g_test_wait)
		{
			const int got = read_art(ctx, *slot, true, px);
			slot->pending = false;
			classified(layer, got, *slot);
		}
	}
	g_icon_wanted.clear();
}

// A draw of icons is about to happen: take its vertices.
void record_icons(ID3D11DeviceContext *ctx, uint32_t index_count, int32_t vertex_offset)
{
	if (index_count < 6 || index_count > 120000 || g_props.size() > 6000)
		return;
	ID3D11Buffer *vb = nullptr;
	UINT stride = 0, off = 0;
	ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
	if (vb != nullptr && stride == 24)
	{
		D3D11_BUFFER_DESC bd;
		vb->GetDesc(&bd);
		// the icons come from the large buffer the game refills every frame; the small buffers
		// drawn with the same kind of vertex are each map tile's own (platforms)
		if (bd.ByteWidth >= (1u << 20))
		{
			Mirror *m = sprite_mirror_for(vb);
			++g_icon_draws;
			const uint64_t start = uint64_t(off) + uint64_t(vertex_offset < 0 ? 0 : vertex_offset) * 24, bytes = uint64_t(index_count / 6) * 4 * 24;
			if (start + bytes > m->need && start + bytes < kMirrorLimit)
				m->need = size_t(start + bytes);
			if (start + bytes <= m->bytes.size())
			{
				if (g_icon_art == nullptr || g_frame % 64 == 0)
				{
					ID3D11ShaderResourceView *srv = nullptr;
					ID3D11Resource *res = nullptr;
					ID3D11Texture2D *tex = nullptr;
					ctx->PSGetShaderResources(0, 1, &srv);
					if (srv != nullptr)
						srv->GetResource(&res);
					if (res != nullptr)
						res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&tex));
					D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
					if (srv != nullptr)
						srv->GetDesc(&vd);
					if (tex != nullptr && vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY && tex != g_icon_art)
					{
						safe_release(g_icon_art); safe_release(g_icon_art_srv);
						g_icon_art = tex; g_icon_art_srv = srv;
						tex = nullptr; srv = nullptr;
						memset(g_icon_class, 0, sizeof(g_icon_class)); // another array: its pictures are not known
						for (LayerRead &r : g_icon_reads_slot)
							r.pending = false;
					}
					safe_release(tex); safe_release(res); safe_release(srv);
				}
				if (g_icon_art != nullptr)
					n3d::props_from_icons(m->bytes.data() + start, size_t(bytes), icon_kind, g_props);
			}
			else
				++g_icon_misses;
		}
	}
	safe_release(vb);
}

void release_icons()
{
	safe_release(g_icon_art); safe_release(g_icon_art_srv);
	for (LayerRead &r : g_icon_reads_slot)
	{
		safe_release(r.staging);
		r.pending = false;
	}
	memset(g_icon_class, 0, sizeof(g_icon_class));
	g_icon_wanted.clear();
	g_props.clear();
}

// Called for every draw of the game's in the world layer. True: the draw is to be left out.
bool note_world_draw(uint32_t index_count, int32_t vertex_offset, bool indexed)
{
	if (g_dev_seen == nullptr)
		return false;
	const bool sprites_wanted = g_train_models && indexed && (g_mode3d || view_is_3d() || g_train_vb == nullptr);
	// in the flat view the track is only looked at now and then, to know where the view is before it is tilted
	const bool live_wanted = g_live_tracks && g_track_models && (g_mode3d || view_is_3d() || g_frame % 12 == 0);
	if (!g_split_on && !live_wanted && !(sprites_wanted && ++g_world_probe <= 4000))
		return false;
	ID3D11DeviceContext *ctx = nullptr;
	g_dev_seen->GetImmediateContext(&ctx);
	if (ctx == nullptr)
		return false;
	bool tiles = false;
	const DrawClass c = classify_draw(ctx, &tiles);
	if (live_wanted)
	{
		if (c == DrawClass::track && !indexed)
			live_track_draw(ctx, index_count, uint32_t(vertex_offset < 0 ? 0 : vertex_offset));
		else if (c == DrawClass::roads)
			g_live_frame.roads();
		else
			g_live_frame.other();
	}
	if (c == DrawClass::sprite && sprites_wanted)
		record_sprites(ctx, index_count, vertex_offset);
	if (c == DrawClass::icon && indexed && g_props_on && g_split_on)
		record_icons(ctx, index_count, vertex_offset);
	if (c == DrawClass::platform && indexed && live_wanted)
		record_platforms(ctx, index_count, vertex_offset);
	// In 3D the stations have models: the game's flat concrete is not drawn at all (laid on the
	// ground it showed beside and under the models, and over underground stations).
	// Nor, when the land comes from the chunks, the map's tiles and roads (the game's picture of
	// its map is not looked at then: g_skip_map). What they tell (where the roads are drawn
	// between the levels of the railway) has been taken above.
	const bool map_out = g_split_on && g_skip_map && (tiles || c == DrawClass::roads);
	if (map_out)
	{
		++g_map_left_out;
		g_map_skipped_at = g_frame;
	}
	const bool leave_out = (g_split_on && c == DrawClass::platform && g_track_models) || map_out;
	if (g_split_on && !leave_out)
	{
		if (c != DrawClass::base && c != DrawClass::roads)
			redirect(ctx, c);
		else
			unredirect(ctx);
	}
	ctx->Release();
	if (leave_out && !map_out)
		++g_plat_left_out;
	return leave_out;
}

// ---------------------------------------------------------------- the game's clock
//
// The time of day comes from the clock on the game's toolbar (clock.h). The interface's
// vertices reach the GPU by a copy from a staging buffer once a frame; that copy is read back
// here, the clock's four digits are found in it, and each digit is recognised once from its
// picture in the glyph cache and remembered. Game memory is not read.
n3d::GameClock g_gclock;
const void *g_ui_vb = nullptr;           // the interface's vertex buffer, by identity
ID3D11Texture2D *g_ui_tex[4] = {};       // textures seen bound while the interface is drawn (owned)
ID3D11Texture2D *g_glyph_read = nullptr; // staging copy of one glyph
DXGI_FORMAT g_glyph_read_fmt = DXGI_FORMAT_UNKNOWN;
constexpr UINT kGlyphRead = 128;
std::vector<n3d::GlyphQuad> g_ui_quads;
std::vector<n3d::ClockSpot> g_ui_spots;
std::unordered_map<uint64_t, int8_t> g_digit_cache; // (texture, rectangle) -> digit, or -1 for "not a digit"
LARGE_INTEGER g_clock_qpc = {};
int g_clock_h = -1, g_clock_m = -1, g_clock_s = -1, g_ui_copies = 0, g_clock_misses = 0, g_glyph_reads = 0;
uint64_t g_ui_probe_frame = 0;
int g_ui_probes = 0;

void release_clock_reader()
{
	for (ID3D11Texture2D *&t : g_ui_tex)
		safe_release(t);
	safe_release(g_glyph_read);
	g_glyph_read_fmt = DXGI_FORMAT_UNKNOWN;
	g_ui_vb = nullptr;
	g_dev_seen = nullptr;
	g_digit_cache.clear();
	g_train_vb = nullptr;
	g_ui_mirror = Mirror();
	for (Mirror &m : g_sprite_mirror)
		m = Mirror();
	for (Staged &st : g_staged)
		st = Staged();
	g_wr_logged = 0;
}

// Called for the game's indexed draws after the world layer: notes which vertex buffer and
// which textures the interface uses. Cheap, and only looked at now and then.
void note_interface_draw()
{
	if ((!g_use_game_clock && !g_remap_input) || g_dev_seen == nullptr)
		return;
	if (g_ui_probe_frame != g_frame)
	{
		if (g_ui_vb != nullptr && g_frame % 240 != 0)
			return;
		g_ui_probe_frame = g_frame;
		g_ui_probes = 0;
	}
	if (++g_ui_probes > 96)
		return;
	ID3D11DeviceContext *ctx = nullptr;
	g_dev_seen->GetImmediateContext(&ctx);
	if (ctx == nullptr)
		return;
	ID3D11Buffer *vb = nullptr;
	UINT stride = 0, off = 0;
	ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
	if (vb != nullptr && stride == 20)
	{
		g_ui_vb = vb;
		if (g_ui_mirror.vb != vb)
		{
			g_ui_mirror = Mirror();
			g_ui_mirror.vb = vb;
			g_ui_mirror.ui = true;
		}
		ID3D11ShaderResourceView *srv = nullptr;
		ID3D11Resource *res = nullptr;
		ID3D11Texture2D *tex = nullptr;
		ctx->PSGetShaderResources(0, 1, &srv);
		if (srv != nullptr)
			srv->GetResource(&res);
		if (res != nullptr)
			res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&tex));
		if (tex != nullptr)
		{
			D3D11_TEXTURE2D_DESC td;
			tex->GetDesc(&td);
			bool known = false;
			for (ID3D11Texture2D *t : g_ui_tex)
				known = known || t == tex;
			const bool plain = td.ArraySize == 1 && td.SampleDesc.Count == 1 && td.Width <= 16384 && td.Height <= 16384 &&
				(td.Format == DXGI_FORMAT_R8G8B8A8_UNORM || td.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS || td.Format == DXGI_FORMAT_B8G8R8A8_UNORM || td.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
				 td.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
			if (!known && plain)
			{
				// keep the most recent few; the glyph cache is among them
				safe_release(g_ui_tex[3]);
				for (int i = 3; i > 0; --i)
					g_ui_tex[i] = g_ui_tex[i - 1];
				g_ui_tex[0] = tex;
				tex = nullptr; // reference kept
			}
		}
		safe_release(tex); safe_release(res); safe_release(srv);
	}
	safe_release(vb);
	ctx->Release();
}

// The digit a rectangle shows, looking in each of the interface's textures; -1 if none.
int digit_at(ID3D11Device *dev, ID3D11DeviceContext *ctx, const n3d::GlyphQuad &q)
{
	for (ID3D11Texture2D *tex : g_ui_tex)
	{
		if (tex == nullptr)
			continue;
		uint32_t bits[4];
		memcpy(bits, &q.u0, 16);
		uint64_t key = reinterpret_cast<uintptr_t>(tex) * 0x9E3779B97F4A7C15ull;
		for (uint32_t b : bits)
			key = (key ^ b) * 0x100000001B3ull;
		const auto hit = g_digit_cache.find(key);
		if (hit != g_digit_cache.end())
		{
			if (hit->second >= 0)
				return hit->second;
			continue;
		}
		if (g_digit_cache.size() > 8192)
			g_digit_cache.clear();
		int8_t digit = -1;
		D3D11_TEXTURE2D_DESC td;
		tex->GetDesc(&td);
		const long x0 = long(std::floor(q.u0 * td.Width)), y0 = long(std::floor(q.v0 * td.Height)), x1 = long(std::ceil(q.u1 * td.Width)), y1 = long(std::ceil(q.v1 * td.Height));
		if (x0 >= 0 && y0 >= 0 && x1 <= long(td.Width) && y1 <= long(td.Height) && x1 - x0 >= 2 && y1 - y0 >= 6 && x1 - x0 <= long(kGlyphRead) && y1 - y0 <= long(kGlyphRead))
		{
			if (g_glyph_read == nullptr || g_glyph_read_fmt != td.Format)
			{
				safe_release(g_glyph_read);
				D3D11_TEXTURE2D_DESC sd = {};
				sd.Width = sd.Height = kGlyphRead; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = td.Format; sd.SampleDesc.Count = 1;
				sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				g_glyph_read_fmt = SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &g_glyph_read)) ? td.Format : DXGI_FORMAT_UNKNOWN;
			}
			D3D11_MAPPED_SUBRESOURCE ms = {};
			const D3D11_BOX box = { UINT(x0), UINT(y0), 0, UINT(x1), UINT(y1), 1 };
			if (g_glyph_read != nullptr)
			{
				ctx->CopySubresourceRegion(g_glyph_read, 0, 0, 0, 0, tex, 0, &box);
				++g_glyph_reads;
				if (SUCCEEDED(ctx->Map(g_glyph_read, 0, D3D11_MAP_READ, 0, &ms)) && ms.pData != nullptr)
				{
					const int w = int(x1 - x0), h = int(y1 - y0);
					std::vector<uint8_t> cov(size_t(w) * size_t(h));
					// glyph coverage is in alpha; a cache that keeps it in the colour channels has alpha all alike
					uint8_t amin = 255, amax = 0;
					for (int y = 0; y < h; ++y)
						for (int x = 0; x < w; ++x)
						{
							const uint8_t a = static_cast<const uint8_t *>(ms.pData)[size_t(y) * ms.RowPitch + size_t(x) * 4 + 3];
							amin = a < amin ? a : amin; amax = a > amax ? a : amax;
						}
					const int channel = amax - amin > 32 ? 3 : 1;
					for (int y = 0; y < h; ++y)
						for (int x = 0; x < w; ++x)
							cov[size_t(y) * w + x] = static_cast<const uint8_t *>(ms.pData)[size_t(y) * ms.RowPitch + size_t(x) * 4 + channel];
					ctx->Unmap(g_glyph_read, 0);
					float score;
					digit = int8_t(n3d::classify_digit(cov.data(), w, h, w, score));
				}
			}
		}
		g_digit_cache[key] = digit;
		if (digit >= 0)
			return digit;
	}
	return -1;
}

// The interface's vertices for this frame are in `bytes`: look for the clock in them.
void read_interface(const uint8_t *bytes, size_t size)
{
	ID3D11DeviceContext *ctx = nullptr;
	if (g_dev_seen == nullptr)
		return;
	g_dev_seen->GetImmediateContext(&ctx);
	if (ctx == nullptr)
		return;
	bool read = false;
	n3d::find_glyph_quads(bytes, size, g_ui_quads);
	n3d::find_clock_spots(g_ui_quads, g_ui_spots);
	// other windows can show times too (a timetable, say): the toolbar's clock is the one in the largest type
	std::stable_sort(g_ui_spots.begin(), g_ui_spots.end(), [](const n3d::ClockSpot &a, const n3d::ClockSpot &b) { return a.height > b.height; });
	if (g_ui_spots.size() > 6)
		g_ui_spots.resize(6);
	for (const n3d::ClockSpot &s : g_ui_spots)
	{
		int d[4];
		bool all = true;
		for (int k = 0; k < 4 && all; ++k)
			all = (d[k] = digit_at(g_dev_seen, ctx, g_ui_quads[size_t(s.digit[k])])) >= 0;
		const int h = d[0] * 10 + d[1], m = d[2] * 10 + d[3];
		if (!all || h > 23 || m > 59)
			continue;
		int sec = -1;
		if (s.second[0] >= 0)
		{
			const int s0 = digit_at(g_dev_seen, ctx, g_ui_quads[size_t(s.second[0])]), s1 = digit_at(g_dev_seen, ctx, g_ui_quads[size_t(s.second[1])]);
			if (s0 >= 0 && s1 >= 0 && s0 * 10 + s1 < 60)
				sec = s0 * 10 + s1;
		}
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		const double dt = g_clock_qpc.QuadPart ? double(now.QuadPart - g_clock_qpc.QuadPart) / double(g_qpc_freq.QuadPart) : 0;
		g_clock_qpc = now;
		if (g_gclock.readings == 0)
			logf("game clock: found on the toolbar, %02d:%02d%s", h, m, sec >= 0 ? " with seconds" : "");
		else if (std::fabs(n3d::GameClock::wrap(h + m / 60.0 - g_gclock.last_read)) > 0.5)
			logf("game clock: jumped to %02d:%02d", h, m);
		g_gclock.read(h, m, sec, dt);
		g_clock_h = h; g_clock_m = m; g_clock_s = sec;
		read = true;
		break;
	}
	g_clock_misses += read ? 0 : 1;
	ctx->Release();
}

// Whether a write to the interface's vertex or index buffer is worth mirroring. The interface
// is at the start of both (further up are other things), and every third frame is plenty: for
// the clock once it is known, and for where the windows are.
bool interface_frame() { return g_frame % 3 == 0; }
bool interface_wanted(const Mirror &m, uint64_t at, uint64_t n)
{
	if (at >= (uint64_t(4) << 20) || n < 12)
		return false;
	if (at == 0 && !m.index)
		++g_ui_copies;
	if (m.index)
		return g_cover_open;
	return g_cover_open || (g_use_game_clock && (interface_frame() || !g_gclock.valid));
}

// A draw of the game's windows is about to happen: what it covers on screen is the box round
// its vertices, cut to its scissor rectangle. A window's frame is drawn with the whole screen
// as scissor and its contents with the window's own, so the two together are the window.
void note_window_draw(uint32_t index_count, uint32_t first_index, int32_t base_vertex)
{
	if (!g_cover_open || g_dev_seen == nullptr || index_count < 3 || index_count > 600000)
		return;
	g_cover_seen = true;
	ID3D11DeviceContext *ctx = nullptr;
	g_dev_seen->GetImmediateContext(&ctx);
	if (ctx == nullptr)
		return;
	ID3D11Buffer *vb = nullptr, *ib = nullptr;
	UINT stride = 0, voff = 0, ioff = 0, count = 1, nvp = 1;
	DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
	D3D11_RECT sc = {};
	D3D11_VIEWPORT vp = {};
	ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &voff);
	ctx->IAGetIndexBuffer(&ib, &fmt, &ioff);
	ctx->RSGetScissorRects(&count, &sc);
	ctx->RSGetViewports(&nvp, &vp);
	if (vb != nullptr && vb == g_ui_mirror.vb && stride == 20 && ib != nullptr && nvp > 0 && vp.Width >= 16 && vp.Height >= 16)
	{
		if (g_ui_index_mirror.vb != ib)
		{
			g_ui_index_mirror = Mirror(); // seen from its next write on
			g_ui_index_mirror.vb = ib;
			g_ui_index_mirror.ui = true;
			g_ui_index_mirror.index = true;
		}
		const double W = vp.Width, H = vp.Height;
		double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
		const size_t isz = fmt == DXGI_FORMAT_R16_UINT ? 2 : 4, at = size_t(ioff) + size_t(first_index) * isz;
		bool known = at + size_t(index_count) * isz <= g_ui_index_mirror.bytes.size();
		if (known)
		{
			const uint8_t *ind = g_ui_index_mirror.bytes.data() + at;
			uint32_t lo = 0xFFFFFFFFu, hi = 0;
			for (uint32_t i = 0; i < index_count; ++i)
			{
				uint32_t v = 0;
				memcpy(&v, ind + size_t(i) * isz, isz);
				lo = v < lo ? v : lo;
				hi = v > hi ? v : hi;
			}
			const int64_t first = int64_t(lo) + base_vertex, last = int64_t(hi) + base_vertex;
			known = first >= 0 && last - first < 400000 && size_t(voff) + size_t(last + 1) * 20 <= g_ui_mirror.bytes.size();
			for (int64_t v = first; known && v <= last; ++v)
			{
				float xy[2];
				memcpy(xy, g_ui_mirror.bytes.data() + voff + size_t(v) * 20, 8);
				if (!(xy[0] > -1e6f && xy[0] < 1e6f && xy[1] > -1e6f && xy[1] < 1e6f))
					continue;
				x0 = xy[0] < x0 ? xy[0] : x0; x1 = xy[0] > x1 ? xy[0] : x1;
				y0 = xy[1] < y0 ? xy[1] : y0; y1 = xy[1] > y1 ? xy[1] : y1;
			}
		}
		const bool clipped = count > 0 && (sc.right - sc.left < 0.9 * W || sc.bottom - sc.top < 0.9 * H);
		if (!known)
		{
			// which vertices it uses is not known (yet): its scissor rectangle, if it has one of its own
			++g_cover_blind;
			x0 = clipped ? sc.left : 0; x1 = clipped ? sc.right : -1;
			y0 = clipped ? sc.top : 0; y1 = clipped ? sc.bottom : -1;
		}
		else if (count > 0)
		{
			x0 = x0 > sc.left ? x0 : sc.left; x1 = x1 < sc.right ? x1 : sc.right;
			y0 = y0 > sc.top ? y0 : sc.top; y1 = y1 < sc.bottom ? y1 : sc.bottom;
		}
		if (x1 > x0 && y1 > y0 && !(x1 - x0 > 0.97 * W && y1 - y0 > 0.97 * H)) // a veil over the whole screen is not a window
		{
			const int cx0 = int(std::floor(x0 / W * kCoverW)), cx1 = int(std::floor((x1 - 0.01) / W * kCoverW));
			const int cy0 = int(std::floor(y0 / H * kCoverH)), cy1 = int(std::floor((y1 - 0.01) / H * kCoverH));
			for (int y = cy0 < 0 ? 0 : cy0; y <= cy1 && y < kCoverH; ++y)
				for (int x = cx0 < 0 ? 0 : cx0; x <= cx1 && x < kCoverW; ++x)
					g_cover_next[y][x] = 1;
			++g_cover_draws;
		}
	}
	safe_release(vb); safe_release(ib);
	ctx->Release();
}

// The frame is over: what its interface draws covered becomes what the mouse is checked
// against, and whether the coming frame's draws are collected is decided.
bool turn_interface_cover()
{
	// A frame in which the game drew no windows at all was not looked at: what is known stays.
	const bool read = g_cover_open && g_cover_seen;
	g_cover_seen = false;
	if (read)
	{
		int cells = 0, cx0 = kCoverW, cx1 = -1, cy0 = kCoverH, cy1 = -1;
		for (int y = 0; y < kCoverH; ++y)
			for (int x = 0; x < kCoverW; ++x)
				if (g_cover_next[y][x] != 0)
				{
					++cells;
					cx0 = x < cx0 ? x : cx0; cx1 = x > cx1 ? x : cx1;
					cy0 = y < cy0 ? y : cy0; cy1 = y > cy1 ? y : cy1;
				}
		static int logged = 0, last = -1000;
		if (logged < 8 && std::abs(cells - last) > 40)
		{
			++logged;
			last = cells;
			logf("input: the game's interface takes %d of %d cells of the screen (columns %d-%d, rows %d-%d); the mouse is left alone there", cells, kCoverW * kCoverH, cx0, cx1, cy0, cy1);
		}
		g_cover_cells = cells;
		++g_cover_frames;
		const int next = 1 - g_ui_cover_cur.load();
		memcpy(g_ui_cover[next], g_cover_next, sizeof(g_ui_cover[next]));
		g_ui_cover_cur = next;
	}
	memset(g_cover_next, 0, sizeof(g_cover_next));
	g_cover_open = g_remap_input && g_mouse_3d && interface_frame() && view_is_3d();
	return read;
}

void interface_written(const Mirror &m, uint64_t at, size_t n)
{
	if (at != 0 || m.index || !g_use_game_clock || n < 400 || !(interface_frame() || !g_gclock.valid))
		return;
	Timed timed(g_c_clock);
	const bool was = g_busy;
	g_busy = true; // glyph pictures are fetched with copies of our own
	read_interface(m.bytes.data(), n < m.bytes.size() ? n : m.bytes.size());
	g_busy = was;
}

// Returning true makes ReShade skip the game's draw call.
bool skip_this_draw()
{
	if (g_busy || !g_suppress_labels || g_layer != Layer::labels)
		return false;
	// drawn after all, into the label layer; left out only if there is no such layer
	if (g_labels_on && label_redirect() != 0)
		return false;
	++g_skipped;
	return true;
}
bool on_draw(reshade::api::command_list *, uint32_t vertex_count, uint32_t, uint32_t first_vertex, uint32_t)
{
	bool leave_out = false;
	if (!g_busy && !g_boundary_done)
		leave_out = note_world_draw(vertex_count, int32_t(first_vertex), false);
	return skip_this_draw() || leave_out;
}
bool on_draw_indexed(reshade::api::command_list *, uint32_t index_count, uint32_t, uint32_t first_index, int32_t vertex_offset, uint32_t)
{
	if (!g_busy && g_boundary_done)
	{
		note_interface_draw();
		if (g_layer == Layer::windows)
			note_window_draw(index_count, first_index, vertex_offset);
	}
	else if (!g_busy)
	{
		g_draw_first_index = first_index;
		if (note_world_draw(index_count, vertex_offset, true))
			return true;
	}
	return skip_this_draw();
}

bool key_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

double wrap180(double a)
{
	a = std::fmod(a + 180.0, 360.0);
	return (a < 0 ? a + 360.0 : a) - 180.0;
}

bool g_key_f10 = false, g_key_c = false, g_key_r = false;
void toggle_third_person(const char *how)
{
	// (out of the first person the third person is off, whatever it was: the key then always goes into it)
	g_third_person = first_person() ? !g_third_person : true;
	if (g_third_person && !first_person())
		toggle_first_person(how);
	logf("third person: %s (%s)%s", g_third_person ? "on" : "off", how, g_third_person && !g_avatar_ready ? ", but there is no figure to see (nimby3d_avatar.vrm)" : "");
}
void toggle_first_person(const char *how)
{
	if (!first_person())
	{
		g_first_person = true;
		g_mode3d = true;
		g_look = g_look_goal = 0; // level, facing the way the view faced
		logf("first person: on (%s), eye %.1f m above the ground", how, g_eye_height);
	}
	else
	{
		g_first_person = false;
		logf("first person: off (%s)", how);
	}
}
// Opens or closes the settings panel, in the game's language as it is now.
void toggle_panel(const char *how)
{
	if (!g_panel.open)
	{
		wchar_t cfg[MAX_PATH];
		const DWORD n = GetEnvironmentVariableW(L"APPDATA", cfg, MAX_PATH);
		if (n > 0 && n < MAX_PATH - 64)
		{
			wcscat(cfg, L"\\Weird and Wry\\NIMBY Rails\\config.txt");
			g_panel.lang = n3d::lang_of_config(read_file_text(cfg));
		}
		g_panel.load_fonts(std::wstring(g_dir) + L"\\resources\\fonts");
		g_panel.dirty = true;
	}
	g_panel.open = !g_panel.open;
	logf("settings panel: %s (%s)%s", g_panel.open ? "opened" : "closed", how,
		g_panel.open ? (g_panel.lang == n3d::Lang::zh ? ", in Chinese" : ", in English") : "");
	if (g_panel.open && g_panel.game_fonts() < 3)
		logf("settings panel: %d of the game's 3 fonts loaded (the system's fonts stand in)", g_panel.game_fonts());
}
// whether the cursor is on the open panel (the middle button does not turn the view there)
bool cursor_on_panel(HWND hwnd)
{
	POINT pt;
	if (!g_panel_shown.load() || hwnd == nullptr || !GetCursorPos(&pt) || !ScreenToClient(hwnd, &pt))
		return false;
	const int x = int(float(pt.x) * g_pnl_sx.load()), y = int(float(pt.y) * g_pnl_sy.load());
	return x >= g_pnl_l.load() && x < g_pnl_r.load() && y >= g_pnl_t.load() && y < g_pnl_b.load();
}

// replay host only (N3D_PANEL=page, N3D_PANEL_LANG=1 for Chinese): the panel open from the start
void panel_open_for_test(int page, double lang)
{
	toggle_panel("N3D_PANEL");
	g_panel.page = page % n3d::kPanelPages;
	if (lang >= 0)
		g_panel.lang = lang != 0 ? n3d::Lang::zh : n3d::Lang::en;
}

// Middle-button drag orbits the view; F8 flips between 2D and the last 3D pose.
// The game binds F1-F7, Home/End/Insert, PageUp/PageDown, so those are left alone.
void handle_input(double dt)
{
	const HWND hwnd = focused_game_window();
	const bool focus = hwnd != nullptr;
	const bool ctrl = focus && key_down(VK_CONTROL), shift = focus && key_down(VK_SHIFT);
	install_input_hook(hwnd);

	const bool f8 = focus && key_down(VK_F8);
	if (f8 && !g_key_f8)
	{
		if (ctrl && shift)
		{
			static const char *names[] = { "changing by itself", "clear", "cloudy", "overcast", "rain", "storm" };
			g_weather_mode = g_weather_mode >= 4 ? -1 : g_weather_mode + 1;
			logf("weather: %s (Ctrl+Shift+F8)", names[g_weather_mode + 1]);
		}
		else if (ctrl)
		{
			g_exag_index = (g_exag_index + 1) % int(sizeof(kExaggerations) / sizeof(kExaggerations[0]));
			g_exag = kExaggerations[g_exag_index];
			logf("terrain exaggeration x%.0f (Ctrl+F8)", g_exag);
		}
		else if (shift)
		{
			g_underground = !g_underground;
			logf("underground %s (Shift+F8)", g_underground ? "shown through the ground" : "hidden");
		}
		else if (!g_mode3d)
		{
			g_mode3d = true;
			g_pitch_goal = g_saved_pitch; g_yaw_goal = g_saved_yaw;
			logf("3D on (F8): pitch %.0f yaw %.0f", g_pitch_goal, g_yaw_goal);
		}
		else
		{
			g_saved_pitch = g_pitch_goal < 80 ? g_pitch_goal : 40; g_saved_yaw = g_yaw_goal;
			g_mode3d = false;
			logf("3D off (F8)");
		}
	}
	g_key_f8 = f8;

	const bool f9 = focus && key_down(VK_F9);
	if (f9 && ctrl && !shift && !g_key_f9c)
	{
		g_markers = !g_markers;
		logf("station markers %s (Ctrl+F9)", g_markers ? "on" : "off");
	}
	g_key_f9c = f9 && ctrl;
	if (f9 && ctrl && shift && !g_key_f9cs)
	{
		g_sound_on = !g_sound_on;
		logf("sound %s (Ctrl+Shift+F9)", g_sound_on ? "on" : "off");
	}
	g_key_f9cs = f9 && ctrl && shift;
	// F12 is the key Steam takes screenshots with: the frame is written out to go with it (dump.h)
	const bool f12 = focus && key_down(VK_F12);
	if (f12 && !g_key_f12 && g_dump_frames)
		g_dump_wanted = true;
	g_key_f12 = f12;
	const bool f10 = focus && key_down(VK_F10);
	if (f10 && !g_key_f10)
	{
		if (ctrl)
			toggle_first_person("Ctrl+F10");
		else if (shift)
			toggle_third_person("Shift+F10");
		else
			toggle_panel("F10");
	}
	g_key_f10 = f10;
	// in the first person: C the third person, R on or off the train beside the figure (keys the game
	// leaves free)
	const bool key_c = focus && first_person() && !ctrl && key_down('C'), key_r = focus && first_person() && !ctrl && key_down('R');
	if (key_c && !g_key_c)
		toggle_third_person("C");
	if (key_r && !g_key_r)
	{
		g_av_ride_wanted = true;
		logf("avatar: %s (R)", g_av.riding ? "getting off" : "getting on the car beside it");
	}
	g_key_c = key_c;
	g_key_r = key_r;
	g_fp_keys = first_person() && g_remap_input && g_pan_keys_ok;
	{
		const int turned = g_wheel_fp.exchange(0);
		if (turned != 0 && first_person())
		{
			const double notches = turned / 120.0;
			if (third_person())
				g_tp_dist = std::clamp(g_tp_dist * std::pow(0.85, notches), 1.5, 30.0);
			else
				g_fp_zoom = std::clamp(g_fp_zoom * std::pow(1.18, notches), 1.0, 8.0);
		}
		if (!first_person())
			g_fp_zoom = 1.0;
	}
	if (f9 && !ctrl && !(g_use_game_clock && g_gclock.valid)) // the game's own clock, when it can be read, is not to be nudged
		g_clock += (shift ? -6.0 : 6.0) * dt;

	// orbit with the middle button: right/left turns, down tilts towards the horizon, up back to top-down
	const bool mmb = focus && key_down(VK_MBUTTON);
	POINT pt = {};
	GetCursorPos(&pt);
	if (mmb && !g_dragging && !cursor_on_panel(hwnd))
	{
		g_dragging = true;
		g_drag_last = pt;
		if (!g_mode3d)
		{
			g_mode3d = true;
			g_pitch_goal = g_pitch; g_yaw_goal = g_yaw;
			logf("3D on (middle-button drag)");
		}
	}
	else if (mmb && g_dragging && first_person())
	{
		// turning the head: right and left, and up (the hand moving up) or down
		const double dx = double(pt.x - g_drag_last.x), dy = double(pt.y - g_drag_last.y);
		g_drag_last = pt;
		g_yaw_goal = wrap180(g_yaw_goal + dx * 0.16 * g_sens * g_sign_yaw);
		g_look_goal = std::max(-85.0, std::min(85.0, g_look_goal - dy * 0.14 * g_sens * g_sign_pitch));
		g_yaw = g_yaw_goal;
		g_look = g_look_goal;
	}
	else if (mmb && g_dragging)
	{
		const double dx = double(pt.x - g_drag_last.x), dy = double(pt.y - g_drag_last.y);
		g_drag_last = pt;
		g_yaw_goal = wrap180(g_yaw_goal + dx * 0.20 * g_sens * g_sign_yaw);
		g_pitch_goal -= dy * 0.15 * g_sens * g_sign_pitch;
		g_pitch_goal = g_pitch_goal < 6 ? 6 : (g_pitch_goal > 90 ? 90 : g_pitch_goal);
		g_pitch = g_pitch_goal; g_yaw = g_yaw_goal; // follow the hand directly
	}
	else if (!mmb && g_dragging)
	{
		g_dragging = false;
		if (g_pitch_goal > 86 && !first_person()) // dragged back up to top-down: leave 3D
		{
			g_mode3d = false;
			logf("3D off (dragged back to top-down)");
		}
	}

	if (!g_mode3d)
	{
		g_pitch_goal = 90; g_yaw_goal = 0;
	}
	if (!g_dragging)
	{
		const double a = dt * 7.0 > 1 ? 1 : dt * 7.0;
		g_pitch += (g_pitch_goal - g_pitch) * a;
		g_yaw = wrap180(g_yaw + wrap180(g_yaw_goal - g_yaw) * a);
		if (std::fabs(g_pitch_goal - g_pitch) < 0.05) g_pitch = g_pitch_goal;
		if (std::fabs(wrap180(g_yaw_goal - g_yaw)) < 0.05) g_yaw = g_yaw_goal;
	}
	drive_pan_keys();
}

// The panel's pipeline: a rectangle of the screen showing the panel's bitmap pixel for pixel.
const char kPanelShader[] = R"(
cbuffer P : register(b0) { float4 rect; float4 org; };
Texture2D panel_tex : register(t0);
float4 vs_panel(uint id : SV_VertexID) : SV_Position {
  float2 c = float2(id & 1, id >> 1);
  return float4(lerp(rect.x, rect.z, c.x), lerp(rect.y, rect.w, c.y), 0.0, 1.0);
}
float4 ps_panel(float4 p : SV_Position) : SV_Target {
  return float4(panel_tex.Load(int3(int2(p.xy) - int2(org.xy), 0)).rgb, 1.0);
}
)";
struct PanelGfx
{
	ID3D11Device *dev = nullptr;
	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ID3D11Buffer *cb = nullptr;
	ID3D11Texture2D *tex = nullptr;
	ID3D11ShaderResourceView *srv = nullptr;
	int w = 0, h = 0;
	bool failed = false, upload = true;
} g_pg;
void release_panel_gfx()
{
	safe_release(g_pg.vs); safe_release(g_pg.ps); safe_release(g_pg.cb); safe_release(g_pg.srv); safe_release(g_pg.tex);
	g_pg.w = g_pg.h = 0;
	g_pg.dev = nullptr;
	g_pg.failed = false;
	g_pg.upload = true;
}
double g_addon_ms = 0;                 // the add-on's own time a frame, smoothed (shown on the panel)
int64_t g_addon_ticks_seen = 0;
uint64_t g_settings_changed_ms = 0;    // when the panel last changed a setting not yet written (0: none)
uint64_t g_panel_stats_ms = 0;

void panel_frame(reshade::api::swapchain *swapchain)
{
	// the add-on's own cost this frame (its counters are emptied every few seconds)
	{
		const int64_t t = g_c_frame.ticks;
		const int64_t d = t >= g_addon_ticks_seen ? t - g_addon_ticks_seen : t;
		g_addon_ticks_seen = t;
		g_addon_ms += (double(d) * 1000.0 / double(g_qpc_freq.QuadPart) - g_addon_ms) * 0.05;
	}
	for (int n = g_panel_toggles.exchange(0); n > 0; --n)
		toggle_panel("the status square");
	std::vector<n3d::PanelEvent> events;
	AcquireSRWLockExclusive(&g_panel_lock);
	events.swap(g_panel_events);
	ReleaseSRWLockExclusive(&g_panel_lock);
	const uint64_t now = GetTickCount64();
	// the status square, in client pixels, for the window thread
	const HWND hwnd = g_sub_hwnd != nullptr ? g_sub_hwnd : g_hwnd;
	RECT rc = {};
	if (hwnd != nullptr && GetClientRect(hwnd, &rc) && rc.right > 0 && g_cam.valid && g_cam.W > 0)
	{
		const double k = double(rc.right) / g_cam.W;
		g_badge_l = int((28 - 14) * k); g_badge_r = int((28 + 14) * k);
		g_badge_t = int(rc.bottom - (28 + 14) * k); g_badge_b = int(rc.bottom - (28 - 14) * k);
	}
	if (!g_panel.open)
	{
		g_panel_shown = false;
		if (g_settings_changed_ms != 0)
		{
			save_settings();
			g_settings_changed_ms = 0;
		}
		return;
	}
	if (swapchain == nullptr || g_dev_seen == nullptr || !g.ready)
		return;
	// the swap chain's back buffer, this frame
	IDXGISwapChain *sc = reinterpret_cast<IDXGISwapChain *>(swapchain->get_native());
	ID3D11Texture2D *bb = nullptr;
	if (sc == nullptr || FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&bb))) || bb == nullptr)
		return;
	D3D11_TEXTURE2D_DESC bd = {};
	bb->GetDesc(&bd);
	DXGI_SWAP_CHAIN_DESC sd = {};
	sc->GetDesc(&sd);
	RECT wr = {};
	if (sd.OutputWindow == nullptr || !GetClientRect(sd.OutputWindow, &wr) || wr.right <= 0 || wr.bottom <= 0)
		wr = { 0, 0, LONG(bd.Width), LONG(bd.Height) };
	g_pnl_sx = float(double(bd.Width) / wr.right);
	g_pnl_sy = float(double(bd.Height) / wr.bottom);
	// the game's interface scale: back buffer pixels per point of its interface
	double ui = 1.0;
	if (g_cam.valid && g_cam.W > 0)
		ui = double(bd.Width) / g_cam.W;
	else if (HDC sdc = GetDC(nullptr))
	{
		ui = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0;
		ReleaseDC(nullptr, sdc);
	}
	g_panel.place(int(bd.Width), int(bd.Height), ui);
	// the stations page: which station is in the middle of the view (by its platforms, or its place)
	static uint64_t station_ms = 0;
	if (g_panel.page == n3d::kStationPage && now - station_ms > 300)
	{
		station_ms = now;
		std::string name;
		if (g_tracks_ok && g_cam.locked)
		{
			int32_t id = g_tracks.station_near(g_cam.Xc, g_cam.Yc);
			if (id < 0)
			{
				double best = 1500.0 * 1500.0;
				for (size_t i = 0; i < g_tracks.stations.size(); ++i)
				{
					const double dx = g_tracks.stations[i].x - g_cam.Xc, dy = g_tracks.stations[i].y - g_cam.Yc;
					if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; id = int32_t(i); }
				}
			}
			if (id >= 0 && size_t(id) < g_tracks.stations.size())
				name = g_tracks.stations[size_t(id)].name;
		}
		if (name != g_panel_station)
		{
			g_panel_station = name;
			g_panel.station_name = name;
			g_panel.dirty = true;
		}
	}
	n3d::Settings s = settings_from_globals();
	bool changed = false;
	for (const n3d::PanelEvent &e : events)
		changed = g_panel.handle(e, s) || changed;
	if (changed)
	{
		apply_settings(s);
		g_settings_changed_ms = now;
	}
	if (g_settings_changed_ms != 0 && (now - g_settings_changed_ms > 700 || !g_panel.open))
	{
		save_settings();
		g_settings_changed_ms = 0;
		g_panel.saved = true;
		g_panel.dirty = true;
	}
	if (g_panel.page == 0 && now - g_panel_stats_ms > 500)
	{
		g_panel.frame_ms = g_frame_ms;
		g_panel.addon_ms = g_addon_ms;
		// the graphics card's time, the largest parts first, in the panel's language
		if (g_gpu.parts > 0)
		{
			static const char *names[][2] = {
				{ "uploads, masks, fields", "上传和遮罩" }, { "shadow maps", "阴影贴图" }, { "sky and clouds", "天空和云" }, { "ground", "地面" },
				{ "roads", "道路" }, { "tunnels, far track", "隧道和远景轨道" }, { "trees", "树" }, { "railway, trains", "铁路和列车" },
				{ "buildings", "建筑" }, { "traffic, boats, lamps", "车流、船和路灯" }, { "AO, reflections", "环境光遮蔽和倒影" }, { "glow", "辉光" },
				{ "rain, labels", "雨和标签" } };
			const bool zh = g_panel.lang == n3d::Lang::zh;
			int order[GpuTimes::kMarks];
			for (int k = 0; k < g_gpu.parts; ++k)
				order[k] = k;
			std::sort(order, order + g_gpu.parts, [](int a, int b) { return g_gpu.ms[a] > g_gpu.ms[b]; });
			char buf[160];
			snprintf(buf, sizeof(buf), zh ? "显卡画三维每帧 %.1f 毫秒，最多的是：" : "The graphics card's 3D picture: %.1f ms a frame, most of it ", g_gpu.total);
			std::string line = buf;
			for (int k = 0; k < g_gpu.parts && k < 4; ++k)
			{
				const char *nm = g_gpu.part[order[k]] ? g_gpu.part[order[k]] : "?";
				for (const auto &pair : names)
					if (strcmp(pair[0], nm) == 0)
						nm = pair[zh ? 1 : 0];
				snprintf(buf, sizeof(buf), zh ? "%s%s %.1f" : "%s%s %.1f", k ? (zh ? "，" : ", ") : "", nm, g_gpu.ms[order[k]]);
				line += buf;
			}
			g_panel.gpu_line = line;
		}
		g_panel_stats_ms = now;
		g_panel.dirty = true;
	}
	if (!g_panel.open)
	{
		g_panel_shown = false;
		bb->Release();
		return;
	}
	const RECT r = g_panel.rect();
	g_pnl_l = int(r.left); g_pnl_t = int(r.top); g_pnl_r = int(r.right); g_pnl_b = int(r.bottom);
	g_panel_shown = true;
	if (g_panel.dirty)
	{
		g_panel.paint(s);
		g_pg.upload = true;
	}
	// its pipeline and its picture on the card
	ID3D11Device *dev = g_dev_seen;
	if (g_pg.dev != dev)
	{
		release_panel_gfx();
		g_pg.dev = dev;
		ID3DBlob *vsb = compile(kPanelShader, sizeof(kPanelShader) - 1, "vs_panel", "vs_4_0");
		ID3DBlob *psb = compile(kPanelShader, sizeof(kPanelShader) - 1, "ps_panel", "ps_4_0");
		D3D11_BUFFER_DESC cd = {};
		cd.ByteWidth = 32; cd.Usage = D3D11_USAGE_DEFAULT; cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		g_pg.failed = vsb == nullptr || psb == nullptr ||
			FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_pg.vs)) ||
			FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_pg.ps)) ||
			FAILED(dev->CreateBuffer(&cd, nullptr, &g_pg.cb));
		safe_release(vsb); safe_release(psb);
		if (g_pg.failed)
			logf("settings panel: its shaders could not be made");
	}
	if (!g_pg.failed && (g_pg.w != g_panel.width() || g_pg.h != g_panel.height() || g_pg.tex == nullptr))
	{
		safe_release(g_pg.srv); safe_release(g_pg.tex);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = UINT(g_panel.width()); td.Height = UINT(g_panel.height()); td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &g_pg.tex)))
			dev->CreateShaderResourceView(g_pg.tex, nullptr, &g_pg.srv);
		g_pg.w = g_panel.width(); g_pg.h = g_panel.height();
		g_pg.upload = true;
	}
	ID3D11RenderTargetView *rtv = nullptr; // (made and let go every frame: a view kept on the back buffer would stop the game resizing it)
	if (g_pg.failed || g_pg.srv == nullptr || FAILED(dev->CreateRenderTargetView(bb, nullptr, &rtv)))
	{
		bb->Release();
		return;
	}
	ID3D11DeviceContext *ctx = nullptr;
	dev->GetImmediateContext(&ctx);
	if (g_pg.upload && g_panel.pixels() != nullptr)
	{
		ctx->UpdateSubresource(g_pg.tex, 0, nullptr, g_panel.pixels(), UINT(g_panel.width() * 4), 0);
		g_pg.upload = false;
	}
	const float W = float(bd.Width), H = float(bd.Height);
	const float cbd[8] = { float(r.left) / W * 2.f - 1.f, 1.f - float(r.top) / H * 2.f, float(r.right) / W * 2.f - 1.f, 1.f - float(r.bottom) / H * 2.f,
		float(r.left), float(r.top), 0.f, 0.f };
	g_backup.capture(ctx);
	ctx->UpdateSubresource(g_pg.cb, 0, nullptr, cbd, 0, 0);
	ctx->OMSetRenderTargets(1, &rtv, nullptr);
	const D3D11_VIEWPORT vp = { 0, 0, W, H, 0, 1 };
	ctx->RSSetViewports(1, &vp);
	ctx->RSSetState(g.rs);
	const FLOAT factor[4] = { 0, 0, 0, 0 };
	ctx->OMSetBlendState(g.bs, factor, 0xffffffff);
	ctx->OMSetDepthStencilState(g.dss_off, 0);
	ctx->IASetInputLayout(nullptr);
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	ctx->VSSetShader(g_pg.vs, nullptr, 0);
	ctx->GSSetShader(nullptr, nullptr, 0);
	ctx->PSSetShader(g_pg.ps, nullptr, 0);
	ctx->VSSetConstantBuffers(0, 1, &g_pg.cb);
	ctx->PSSetConstantBuffers(0, 1, &g_pg.cb);
	ctx->PSSetShaderResources(0, 1, &g_pg.srv);
	ctx->Draw(4, 0);
	g_backup.restore(ctx);
	ctx->Release();
	rtv->Release();
	bb->Release();
}

// The health lines of what is on the screen (health.h): each written when what it says has changed.
// `drawn_3d`: the picture being presented was drawn in 3D; `t`: now, seconds.
void health_frame(bool drawn_3d, double t)
{
	// the 3D view, open or closed (closed once no picture was drawn in 3D for a second: the game does
	// not draw its map in every one)
	static bool open = false;
	static int opened = 0;
	static double drawn_at = -1e9;
	if (drawn_3d)
		drawn_at = t;
	const bool is_open = drawn_3d || (open && t - drawn_at < 1.0);
	if (is_open != open)
	{
		open = is_open;
		opened += open ? 1 : 0;
		health(n3d::HealthLine("view").word("state", open ? "open" : "closed").num("opened", opened));
	}
	// the trains switched off (trains=0): nothing of the mods is used, whatever was read
	if (!g_train_models)
	{
		if (!g_stock_off_said)
		{
			g_stock_off_said = true;
			health(n3d::HealthLine("stock").word("state", "off").num("gen", g_stock_gen).num("in_use", g_stock_gen).num("watch", g_stock_watched ? 1 : 0));
		}
	}
	else if (g_stock_off_said)
	{
		g_stock_off_said = false;
		if (!g_stock_health.empty())
			logf("%s", g_stock_health.c_str()); // (switched back on: what was read holds again)
	}
	// whether vehicles' own models are drawn at all: the card can, and the setting is on
	static int gfx_said = -1;
	const int gfx = g_gfx_own_models < 0 ? -1 : (g_gfx_own_models == 0 ? 0 : (g_vehicle_models ? 2 : 1));
	if (gfx >= 0 && gfx != gfx_said)
	{
		gfx_said = gfx;
		health(n3d::HealthLine("gfx").num("own_models", gfx == 2 ? 1 : 0).word("why", gfx == 2 ? "ok" : (gfx == 1 ? "setting" : "card")));
	}
	// the cars of the last picture drawn in 3D: no more often than every ten seconds (the replay host
	// runs for a few: every second there)
	static double draw_said_at = -1e9;
	static long long draw_said[9] = { -1, -1, -1, -1, -1, -1, -1, -1, -1 };
	if (drawn_3d && g_train_models && g_stock_read && t - draw_said_at >= (g_forced ? 1.0 : 10.0))
	{
		long long unassigned = 0;
		for (const n3d::Car &c : g_cars_built)
			unassigned += c.unit < 0 ? 1 : 0;
		const long long cars = g_cars_drawn, own = (long long)g_model_inst.size();
		// (and of the models on the card: those whose textures are there too, how many textures those are, what they take)
		long long textured = 0;
		for (const Gfx::ModelTextures &mt : g.model_textures)
			textured += mt.state == 1 ? 1 : 0;
		const long long now[9] = { cars, own, cars - own, unassigned, g.models_on_card, (long long)std::llround(double(g.model_card_bytes) / 104857.6),
			textured, (long long)g.textures.held.size(), (long long)std::llround(double(g.textures.bytes) / 104857.6) };
		if (memcmp(now, draw_said, sizeof(now)) != 0)
		{
			memcpy(draw_said, now, sizeof(now));
			draw_said_at = t;
			health(n3d::HealthLine("draw").num("cars", now[0]).num("own", now[1]).num("generic", now[2]).num("unassigned", now[3]).num("on_card", now[4])
				.tenths("card_mb", double(g.model_card_bytes) / 1048576.0).num("textured", now[6]).num("tex", now[7]).tenths("tex_mb", double(g.textures.bytes) / 1048576.0));
		}
	}
}

void forget_queued();
extern std::atomic<DWORD> g_render_tid;
void on_present(reshade::api::command_queue *, reshade::api::swapchain *swapchain, const reshade::api::rect *, const reshade::api::rect *, uint32_t, const reshade::api::rect *)
{
	if (swapchain != nullptr)
		g_swap_hwnd = static_cast<HWND>(swapchain->get_hwnd());
	g_render_tid = GetCurrentThreadId();
	forget_queued();
	ensure_started();
	const bool drawn_3d = g_view_frame == g_frame; // the frame that is being presented
	const bool had_world = g_map_frame;            // the game drew its map in it
	g_map_frame = false;
	label_finish();
	if (g_redirected && g_dev_seen != nullptr)
	{
		// never into the next frame with a layer of ours bound
		ID3D11DeviceContext *c = nullptr;
		g_dev_seen->GetImmediateContext(&c);
		if (c != nullptr)
		{
			unredirect(c);
			c->Release();
		}
	}
	panel_frame(swapchain); // over everything the game drew this frame
	++g_frame;

	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	health_frame(drawn_3d, double(now.QuadPart) / double(g_qpc_freq.QuadPart));
	// what the mods' reader has made since the last picture (a later read's is taken only here, when
	// nothing of this picture is still to be drawn: stock_swap)
	stock_take(true);
	double dt = double(now.QuadPart - g_qpc_last.QuadPart) / double(g_qpc_freq.QuadPart);
	g_qpc_last = now;
	if (dt < 0 || dt > 0.25)
		dt = 0.25;
	g_frame_ms += (dt * 1000.0 - g_frame_ms) * 0.05;
	g_dt = dt;

	if (!g_forced)
	{
		handle_input(dt);
		g_time += dt;
	}
	g_gclock.advance(dt);
	if (g_use_game_clock && g_gclock.valid && (!g_forced || g_test_game_clock))
		g_clock = g_gclock.hours; // the game's own time of day
	else if (g_clock_runs)
		g_clock += dt * (24.0 / 720.0); // no clock to read: a full day every 12 minutes
	g_clock = std::fmod(g_clock + 24.0, 24.0);

	const uint64_t report_every = g_forced ? 60 : 300; // the replay host runs for a second or two
	if (g_frame % report_every == 0)
	{
		double lon = 0, lat = 0;
		if (g_cam.locked)
			n3d::mercator_to_lonlat(g_cam.Xc, g_cam.Yc, lon, lat);
		shader_cache_save(); // shaders compiled since (the screen-traced passes are compiled when first used)
		logf("status: frame %llu | boundaries %d | last frame: world uploads %d, tiles %d | camera %s scale %.6f zoom %d | lock %s lon %.6f lat %.6f rate %.2f n %d | stations drawn %d | matches %d, drops %d, image checks %d, zooms confirmed cursor/centre %d/%d | 3D %s pitch %.1f yaw %.1f exag %.0f clock %.2f | label draws skipped %d and %d laid on the ground, memory recentres %d | input hook saw: mouse moves %d, left/middle presses %d, right presses %d (points remapped %d, clicks kept from the game %d), raw input %d, pointer %d, pan key messages %d (%d taken over), pan keys now %s held %d sent %d, translation %s (switched off %d times because the game drew no map) | tree cells %d",
			static_cast<unsigned long long>(g_frame), g_boundaries, g_world_updates, g_tiles, g_cam.valid ? "ok" : "none", g_cam.s, g_cam.z,
			g_cam.locked ? (g_memcam_spoke ? "yes (the game's camera)" : "yes") : "no", lon, lat, g_cam.rate, g_cam.n, g_drawn, g_matches, g_relocks, g_checks, g_alt_wins, g_plain_wins,
			view_is_3d() ? "on" : "off", g_pitch, g_yaw, g_exag, g_clock, g_skipped, g_label_draws, g_recentres,
			g_seen_move.load(), g_seen_lm.load(), g_seen_rdown.load(), g_remap_events.load(), g_swallowed.load(), g_seen_raw.load(), g_seen_pointer.load(), g_seen_keys.load(), g_eaten_keys.load(),
			g_keys_remapped.load() ? "remapped" : "direct", g_keys_real.load(), g_keys_sent.load(), g_gate_ms.load() != 0 ? "on" : "off", g_gate_closed, g_tree_cells);
		logf("world: frame time %.1f ms | elevation level %d, %zu tiles held | reader %s: %d elevation and %d building tiles read, %d not in the archive, %d failed, %d ms in all (buildings %d, roads %d, the roads of the tiles around read in %d), %zu waiting | buildings: %d tiles wanted, %d drawn (%d tile draws left out as not seen), %zu held in %.0f MB | lamps drawn %d, platform lamps lit %d",
			g_frame_ms, g_dem.zoom, g_dem.tiles.size(), g_streaming ? "on" : "off", g_loader.loaded_dem.load(), g_loader.loaded_osm.load(), g_loader.absent.load(), g_loader.failed.load(),
			g_loader.total_ms.load(), n3d::TileLoader::buildings_ms.load(), n3d::TileLoader::roads_ms.load(), n3d::TileLoader::around_ms.load(), g_streaming ? g_loader.waiting() : size_t(0), g_tiles_wanted, g_tiles_drawn, g_tiles_culled, g_gpu_tiles.size(), double(g_gpu_bytes) / 1048576.0, g_lamps_drawn, g_plamps_drawn);
		logf("railway layer: %s | drawn to on %d frames, %d draws sent there in all, %d kinds of pipeline seen",
			!g_rail_layer ? "off (rail_layer=0)" : (g.rail_rtv == nullptr ? "no target" : (g_split_on ? "in use" : "ready (used in 3D)")), g_rail_frames, g_rail_draws, g_shader_classes);
		logf("stations: %d levelled on a foundation in the last model (%zu foundations and %zu footbridges built; for all: foundations %s, footbridges %s; %zu set on their own)",
			g_region_levelled, g_region_foundations, g_region_footbridges, g_station_base ? "on" : "off", g_footbridges ? "on" : "off", g_station_rules.size());
		logf("railway: model rebuilt %d times (asked %d), last in %.1f ms from %zu pieces of the game's track and %zu of the save's; %d triangles drawn last frame (%zu piers, %zu of them moved off a track or road under the deck, %zu portals, %zu left out, %zu platforms (%zu of their ends taken back off a road), %zu signals, %zu covered ramps, %zu pieces of planned track drawn as blueprints), %u mask strips; detail by distance from the eye (%.0f m above the land): rails within %.0f m, platform furniture %.0f | far ribbons rebuilt %d times, %d triangles | lock kept without evidence %d times | stations: %zu name boards for %zu stations, the picture of names made %d times, %zu names in the save's data",
			g_track_builds, g_region_jobs, g_region_ms, g_region_live_pieces, g_region_save_pieces, g_track_tris, g_track_mesh.piers, g_track_mesh.piers_moved, g_track_mesh.portal_piers, g_track_mesh.piers_left_out, g_track_mesh.platforms, g_track_mesh.platforms_shortened, g_track_mesh.signals, g_track_mesh.portals, g_track_mesh.plans, g.mask_idx / 6,
			g_track_mesh.built.eye_h / std::cosh(g_track_mesh.oy / 6378137.0), g_track_mesh.built.d_rails / std::cosh(g_track_mesh.oy / 6378137.0), g_track_mesh.built.d_furniture / std::cosh(g_track_mesh.oy / 6378137.0), g_far_builds, g_far_tris, g_locks_kept,
			g_track_mesh.boards, g_track_mesh.name_stations.size(), g_name_pictures, g_tracks.stations.size());
		logf("live track: %s | this frame %zu tiles with %zu piece ends, %s | buffers read %d times (%d failed), %d found changed, %zu remembered | place checked against the track %d times: confirmed %d, locked %d, moved %d",
			!g_live_tracks ? "off (live_tracks=0)" : (g_live_now.empty() ? "no track draws seen" : "in use"), g_live_now.size(), g_live_ends.size(), g_live_complete ? "all read" : "some not read yet",
			g_live_reads, g_live_failed, g_live_changed, g_live_cache.size(), g_geo_matches, g_geo_confirms, g_geo_locks, g_geo_moves);
		{
			int kinds[5] = {};
			for (int l = 0; l < kTrackLayers; ++l)
				++kinds[g_layer_class[l] < 5 ? g_layer_class[l] : 0];
			logf("levels: last frame %d track draws were told by their border's picture and %d by the order of the draws (levels: %d of tunnels, %d on the ground, %d of viaducts) | pictures looked at %d times: %d empty, %d dots, %d teeth, %d other | %d pieces of planned track seen so far, %zu in the model | %d stretches left out last frame as drawn within another, the most vertex buffers to a tile %d | platforms: %d draws of the game's concrete seen (%d left out in 3D, where the stations have models), read %d times, %zu ribbons in hand (%s) | %d frames written out with screenshots",
				g_live_frame_stats[0], g_live_frame_stats[1], g_live_frame_stats[2], g_live_frame_stats[3], g_live_frame_stats[4], g_layer_reads, kinds[1], kinds[2], kinds[3], kinds[4], g_live_plans, g_track_mesh.plans, g_live_shadowed, g_live_buffers_most, g_plat_seen, g_plat_left_out, g_plat_reads, g_plat_now.size(), g_plat_complete ? "all read" : "not all read, or none drawn", g_dumps);
		}
		{
			AcquireSRWLockExclusive(&g_memcam_lock);
			const double ms = g_memcam_ms, mb = g_memcam_mb;
			const bool busy = g_memcam_busy || g_memcam_wanted;
			ReleaseSRWLockExclusive(&g_memcam_lock);
			logf("camera in memory: %s | it gave the view's place on %llu frames (the view jumped %d times) | %zu places held, %d searches (the last: %.0f MB in %.0f ms%s), locked %d times",
				!g_memory_camera ? "off (memory_camera=0)" : (g_memcam_spoke ? "in use" : (g_memcam.empty() ? "not found yet" : "found, not answering this frame")),
				static_cast<unsigned long long>(g_memcam_frames), g_memcam_jumps, g_memcam.size(), g_memcam_searches, mb, ms, busy ? ", one running" : "", g_memcam_locks);
		}
		logf("signals and signs: %s | %d icon draws seen in all (%d could not be read), %zu icons known last frame, %d stood up as models (%d triangles of them down in tunnels) and %d wiped off the flat layer | pictures looked at %d times | what the signals show (%s): %d at danger, %d at caution, %d clear, from trains on %zu pieces of track | the view glided for the pan keys %d times",
			!g_props_on ? "off (props=0)" : (g_icon_art_srv == nullptr ? "the game's icon pictures not seen yet" : "in use"), g_icon_draws, g_icon_misses, g_props_last, g_props_built, g_props_under / 3, g_icons_erased, g_icon_reads,
			g_signal_blocks ? "by where the trains are" : "off (signal_blocks=0)", g_signal_states[0], g_signal_states[1], g_signal_states[2], g_block_trains, g_glides);
		if (!g_tree_rings_info.empty())
			logf("trees: %s", g_tree_rings_info.c_str());
		if (first_person() || g_avatar_ready)
			logf("avatar: %s | %s; it is %s, %.2f m above the land (%s)%s; got on a train %d times; last: %s", g_avatar_status.c_str(),
				!first_person() ? "not in the first person" : (third_person() ? "third person" : "first person"),
				g_av.air > 0.0 ? "in the air" : (g_av.riding ? "riding" : (g_av.pace > 1.2 ? "running" : (g_av.pace > 0.2 ? "walking" : "standing"))), g_av_stand_m,
				g_av.riding ? "a car's floor" : (g_av_stand_m > 0.3 ? "a platform or a deck" : "the land"),
				(std::fabs(g_av.off_x) + std::fabs(g_av.off_y)) > 1.0 ? ", away from the game's view" : "", g_av_rides, g_av_last.empty() ? "nothing" : g_av_last.c_str());
		logf("3D extras: wheel turns over the map %d (%d of them about a spot brought in to the view's edge), the view raised for the zoom by %.1f degrees | underground %s | cars with their doors open %d of %zu followed | icon places looked up again %zu, reused %d | labels %s: layers looked at %d (%d held the track tools' drawings and lay on the ground), %d standing last frame",
			g_wheel_turns.load(), g_wheel_kept.load(), std::max(0.0, g_show_pitch - g_pitch), g_underground ? "shown (Shift+F8 hides it)" : "hidden (Shift+F8 shows it)", g_doors_open, g_followed.size(), g_prop_places.size(), g_prop_places_used,
			!g_labels_on ? "off" : (g_labels_upright ? "upright" : "on the ground"), g_label_finds, g_label_tool_finds, g_upright_drawn);
		uint32_t over = 0, under = 0, level = 0, raised = 0, covered = 0;
		for (const TileDraw &d : g_tile_draws)
		{
			over += d.t->rail_over;
			under += d.t->rail_under;
			level += d.t->rail_level;
			raised += d.t->rail_raised;
			covered += d.t->rail_covered;
		}
		logf("sound: %s | %d voices, %d axle knocks so far, the listener %.0f m above the point looked at | around it: vegetation %.2f, water %.2f, town %.2f, mountain %.2f%s",
			!in_the_game() ? "not in the game" : (g_snd.failed ? "FAILED to open the wave output" : (!g_sound_on ? "off" : (g_snd.playing ? "playing" : "starting"))),
			g_snd.voices.load(), g_snd.clicks.load(), g_snd_height, g_env[0], g_env[1], g_env[2], g_env[3], g_env_known ? "" : " (not read yet)");
		logf("buildings and the railway: %u tiles read with the railway in hand: %u outlines cut, %u buildings left out whole, %u pieces left between tracks taken out, %u towers lifted onto a deck over the track on %u columns | %zu tiles waiting to be read again for new track",
			g_rail_cut_tiles, g_rail_cut_parts, g_rail_removed, g_rail_fins, g_rail_lifted, g_rail_columns, g_tiles_refresh.size());
		logf("streets and weather: roads over the railway %u, under it %u, across it on the level %u in the tiles drawn, %u bridges raised to clear a train and its wires, %u stretches with a part under the railway's bed (no cars there) (%zu pieces of track not in the save added, %d tiles read again for it) | %d cars, %d traffic lights and %d boats drawn last frame | the land levelled under buildings and roads %s (worked out %d times) | weather %s, now %.2f (0 clear .. 1 storm), ground wet %.2f",
			over, under, level, raised, covered, g_rails_extra.size(), g_rails_extra_reloads, g_vehicles_drawn, g_tlights_drawn, g_boats_drawn, !g_level_land ? "off" : (g_edit.valid ? "in use" : "not this frame"), g_land_levelled, g_weather_mode < 0 ? "changing by itself" : "set", g_weather, g_wet);
		{
			const int painted = g_ground_loader.painted.load();
			logf("ground: %s | last frame %zu terrain patches (zoom %d to %d), %zu chunk pictures on the card of %d, %zu more wanted | pictures drawn %d (%.1f ms each, on the threads), %d failed, %d put on the card, %d dropped | terrain patches made %d",
				!g_ground_on ? "off (ground=0)" : (!g_ground_loader.running() ? "not running" : (!g.ground_ready ? "no room on the card" : (g_ground_used ? "the land is drawn from it" : "not used in the last 3D frame"))),
				g_ground_leaves, g_ground.leaf_lo + n3d::kGroundMinZ, g_ground.leaf_hi + n3d::kGroundMinZ, g_ground.colours.size(), g.gnd_slots, g_ground_wanted,
				painted, painted > 0 ? double(g_ground_loader.total_us.load()) / 1000.0 / painted : 0.0, g_ground_loader.failed.load(), g_ground_taken, g_ground_dropped, g_ground_built);
		}
		if (g_land_cover)
			logf("land cover: %zu blocks of the land cover map read so far, %zu could not be", g_land_cover->blocks_read(), g_land_cover->blocks_failed());
		logf("traffic models: %s | last frame, of the cars and boats: %d drawn with the simple shapes, %d with their models' coarsest level, %d middle, %d finest",
			!g_amb_on ? "off (ambient_models=0)" : g_amb_status.c_str(), g_amb_drawn[0], g_amb_drawn[1], g_amb_drawn[2], g_amb_drawn[3]);
		if (g_pack_on || g_pack)
		{
			std::string cats;
			uint64_t total = 0;
			for (int c = 0; c < kPkCats; ++c)
			{
				total += g_pk.written[c];
				if (g_pk.written[c] > 0)
					cats += std::string(cats.empty() ? "" : ", ") + kPackCatName[c] + " " + std::to_string(g_pk.written[c]);
			}
			std::string rooms;
			for (int k = 0; k < n3d::iris::kCapSlots; ++k)
				rooms += std::string(k ? ", " : "") + std::to_string(g_pack_drawn[k] / 3) + " of " + std::to_string(g_pack ? g_pack->capture_room(k) / 3 : 0);
			std::string passes;
			if (g_pack && !g_pack->times.empty())
			{
				double total = 0;
				for (const n3d::iris::PassTime &t : g_pack->times)
					total += t.ms;
				char b[96];
				snprintf(b, sizeof b, " | the pack's %zu passes %.2f ms on the card", g_pack->times.size(), total);
				passes = b;
			}
			if (g_pack)
			{
				char b[160];
				snprintf(b, sizeof b, " | the last frame on the CPU: taking the capture %.2f ms, the pack %.2f, giving it back %.2f, its picture %.2f", g_pack->step_ms[0], g_pack->step_ms[1], g_pack->step_ms[2], g_pack->step_ms[3]);
				passes += b;
			}
			logf("shader pack: %s | %d frames drawn since the last report, %.2f ms each on the CPU (handing the scene over, the pack's own work in OpenGL, its picture back) | triangles to it, as last counted: %llu (%s) of %llu sent through the capture (the rest not seen, too small, or not drawn by the add-on either)%s | drawn by the pack (land, solid, entities, translucent, buildings, track beds, trees; with what the buffers hold): %s | the land's picture drawn %d times%s",
				g_pack_status.c_str(), g_pack_frames, g_pack_frames > 0 ? g_pack_cpu_ms / g_pack_frames : 0.0, static_cast<unsigned long long>(total), cats.empty() ? "none" : cats.c_str(),
				static_cast<unsigned long long>(g_pack_sent / 3), g_pack_overflow ? " - a buffer had too little room: it gets more" : "", rooms.c_str(), g_pk.land_drawn, passes.c_str());
			g_pack_frames = 0;
			g_pack_cpu_ms = 0;
		}
		if (g_skip_game_map)
			logf("game map: %d draws of its tiles and roads left out in 3D since the last report (%.1f a frame; the land from the chunks)%s",
				g_map_left_out, double(g_map_left_out) / double(report_every), g_skip_map ? "" : " | not now (2D, near straight down, or the land not from the chunks)");
		g_map_left_out = 0;
		logf("trains: sprite buffer %s, %d sprite draws seen in all (%d could not be read), %d cars drawn last frame | vertex data seen arriving: %d copies (%d from a staging buffer not yet followed, %d not readable), %d direct writes, %d mapped writes, %.0f KB mirrored per frame, staging buffers mapped %.1f times per frame",
			g_train_vb ? "known" : "not seen yet", g_train_draws, g_sprite_misses, g_cars_drawn, g_wr_copies, g_wr_unseen, g_wr_short, g_wr_updates, g_wr_direct, double(g_wr_bytes) / 1024.0 / double(report_every), double(g_wr_maps) / double(report_every));
		if (g_stock_read)
		{
			logf("trains: of the cars last frame, %d have a unit assignment (%d only by the frame before), %d selected an own model before visibility checks (vehicle models: %s); %d trains drawn in two draws joined; %d pictures learnt from the trains' records, %zu found shared by several units | on screen: %s",
				g_cars_known, g_units_kept, g_cars_modelled, g_vmodels_summary.c_str(), g_trains_joined, g_pics_learnt, g_pic_shared.size(), g_units_seen.empty() ? "no cars" : g_units_seen.c_str());
			logf("trains, car to car: last frame %d cars were cars of the frame before; not taken for the car beside them because lying across %d, beside its line (another track) %d, facing the other way %d, another livery %d, another length %d, another level %d, another run of track %d | kept: %d bound to their record's car, %d by what they were | bindings undone since the last report: their drawn train another record's %d, their record's car another car's %d, their hash revoked %d, the unit not fitting the car %d",
				g_match_stats.matched, g_match_stats.across, g_match_stats.beside, g_match_stats.facing, g_match_stats.livery, g_match_stats.length, g_match_stats.level, g_match_stats.track,
				g_carry_stats.kept_bound, g_carry_stats.kept, g_carry_undone[0], g_carry_undone[1], g_carry_undone[2], g_carry_undone[3]);
			g_carry_undone[0] = g_carry_undone[1] = g_carry_undone[2] = g_carry_undone[3] = 0;
			logf("trains, why no model of its own: %s", g_why_summary.c_str());
			// what became known of the unit hashes, or was revoked, since the last report
			const size_t shown = std::min<size_t>(g_units_book.notes.size(), 24);
			for (size_t k = 0; k < shown; ++k)
				logf("identity: %s", g_units_book.notes[k].c_str());
			if (g_units_book.notes.size() > shown)
				logf("identity: and %zu more changes", g_units_book.notes.size() - shown);
			g_units_book.notes.clear();
		}
		if (g_mem_trains && g_stock_read)
			logf("trains from memory: %s", mt_summary().c_str());
		if (g_mem_trains && g_stock_read && !g_mt_detail.empty())
			logf("trains from memory, car by car: %s", g_mt_detail.c_str());
		{
			const double k = 1000.0 / double(g_qpc_freq.QuadPart) / double(report_every);
			const double one = 1000.0 / double(g_qpc_freq.QuadPart);
			if (g_gpu.parts > 0)
				logf("graphics card: %.2f ms a 3D frame for the add-on's picture: %s | shadow maps of what stands still: %d drawn, %d kept", g_gpu.total, g_gpu.text().c_str(), g_shadow_drawn, g_shadow_kept);
			g_shadow_drawn = g_shadow_kept = 0;
			logf("cost: %.2f ms per frame in the add-on at the world layer (worst frame %.1f ms), of which reading the game's track %.2f, reading the image for a lock check %.2f, drawing 3D %.2f (tiles %.2f, terrain for a view that moved %.2f, taking new railway meshes %.2f with the worst frame %.1f ms, trains and signals %.2f, sending the shadow maps' draws %.2f, the land's chunks %.2f) | elsewhere: mirroring vertex data %.3f, reading the clock %.3f | on the railway's own thread: the far ribbons last took %.0f ms, the model %.0f ms",
				double(g_c_frame.ticks) * k, double(g_c_worst) * one, double(g_c_live.ticks) * k, double(g_c_check.ticks) * k, double(g_c_render.ticks) * k, double(g_c_tiles.ticks) * k, double(g_c_geom.ticks) * k,
				double(g_c_tracks.ticks) * k, double(g_c_tracks_worst) * one, double(g_c_props.ticks) * k, double(g_c_shadow.ticks) * k, double(g_c_ground.ticks) * k,
				double(g_c_mirror.ticks) * k, double(g_c_clock.ticks) * k, g_far_ms, g_region_ms);
			g_c_frame = g_c_render = g_c_tracks = g_c_tiles = g_c_check = g_c_mirror = g_c_clock = g_c_shadow = g_c_geom = g_c_live = g_c_props = g_c_ground = Cost();
			g_c_worst = 0;
			g_c_tracks_worst = 0;
			g_wr_bytes = 0;
			g_wr_maps = 0;
		}
		logf("game clock: %s | last read %02d:%02d:%02d, %d readings, %d interface copies seen, %d without a clock in them, %d glyphs looked at, speed %.2f game minutes per second | interface buffer %s | windows: %d of %d cells of the screen taken by the game's interface, from %d draws in %d frames (%d without vertex data)",
			!g_use_game_clock ? "off" : (g_gclock.valid ? "in use" : "not found (own clock runs)"), g_clock_h, g_clock_m, g_clock_s, g_gclock.readings, g_ui_copies, g_clock_misses, g_glyph_reads,
			g_gclock.rate * 60.0, g_ui_vb ? "known" : "not seen yet", g_cover_cells, kCoverW * kCoverH, g_cover_draws, g_cover_frames, g_cover_blind);
		g_cover_draws = g_cover_frames = g_cover_blind = 0;
	}
	reload_save_data();
	g_fc.reset();
	g_boundary_done = false;
	g_suppress_labels = false;
	g_layer = Layer::world;
	g_sprite_bytes.clear();
	g_sprite_chunks.clear();
	g_props_last = g_props.size();
	g_props.clear();
	if (g_live_frame.track_draws > 0)
	{
		g_live_frame_stats[0] = g_live_frame.by_picture; g_live_frame_stats[1] = g_live_frame.by_order;
		g_live_frame_stats[2] = g_live_frame.runs[0]; g_live_frame_stats[3] = g_live_frame.runs[1]; g_live_frame_stats[4] = g_live_frame.runs[2];
	}
	g_live_frame.reset();
	for (ID3D11Buffer *&b : g_live_held)
		safe_release(b); // a frame that never reached the interface
	g_live_held.clear();
	for (PlatDraw &d : g_plat_draws)
	{
		safe_release(d.vb); safe_release(d.ib);
	}
	g_plat_draws.clear();
	g_world_probe = 0;
	const bool cover_read = turn_interface_cover();
	// What the window hook may do follows the frame on screen (inputgate.h): a frame that was
	// not drawn in 3D, for whatever reason, takes every translation off the mouse and the keys.
	{
		const bool was = g_gate.view;
		g_gate.present(drawn_3d, cover_read, GetTickCount64());
		g_gate_ms = g_gate.view && g_gate.cover ? g_gate.view_ms : 0;
		if (!drawn_3d)
		{
			AcquireSRWLockExclusive(&g_remap_lock);
			g_remap.active = false;
			ReleaseSRWLockExclusive(&g_remap_lock);
			if (was && !had_world && view_is_3d())
			{
				++g_gate_closed;
				if (g_gate_closed <= 5 || g_gate_closed % 50 == 0)
					logf("input: the game has stopped drawing its map (its highest speed, a menu, a load): mouse and keys go to it untouched until it draws the map again (%d times so far)", g_gate_closed);
			}
		}
	}
	// The coming frame's railway goes to its own layer if that frame will be drawn in 3D. Only
	// after a frame in which the game did draw its map: a layer nobody puts back on the image
	// would swallow whatever is drawn in the railway's pipelines.
	g_split_on = g_rail_layer && g.rail_rtv != nullptr && g.bs_rail != nullptr && g_world_target != nullptr && view_is_3d() && shown_is_3d() && had_world;
	// ... and its map's tiles and roads are left out if its land will come from the chunks: the
	// last 3D frame's did, and the view is well away from straight down (where the 3D view turns
	// into the game's own picture, from 87.5 degrees)
	g_skip_map = g_split_on && g_skip_game_map && g_ground_used && g_show_pitch < 86.0;
}

// A resource is destroyed on whichever thread let go of it last: on the render thread its cached contents
// are forgotten at once, from any other thread (a loader of the game's, a driver thread) it is queued and
// forgotten at the next present, for those caches are the render thread's alone.
std::atomic<DWORD> g_render_tid{ 0 };
SRWLOCK g_forget_lock = SRWLOCK_INIT;
std::vector<const void *> g_forget_queue;
void forget_queued()
{
	std::vector<const void *> q;
	AcquireSRWLockExclusive(&g_forget_lock);
	q.swap(g_forget_queue);
	ReleaseSRWLockExclusive(&g_forget_lock);
	for (const void *b : q)
		live_forget(b);
}
void on_destroy_resource(reshade::api::device *, reshade::api::resource resource)
{
	const void *buffer = reinterpret_cast<const void *>(static_cast<uintptr_t>(resource.handle));
	if (GetCurrentThreadId() == g_render_tid.load())
	{
		live_forget(buffer);
		return;
	}
	AcquireSRWLockExclusive(&g_forget_lock);
	g_forget_queue.push_back(buffer);
	ReleaseSRWLockExclusive(&g_forget_lock);
}

void on_destroy_device(reshade::api::device *)
{
	safe_release(g_saved_rtv); safe_release(g_saved_bs);
	g_redirected = false;
	g_split_on = false;
	g_world_target = nullptr;
	g_shader_classes = 0;
	release_gfx();
	g_track_mesh.valid = false; // their buffers went with the device
	g_far_mesh.valid = false;
	release_clock_reader();
	release_live();
	release_platforms();
	release_icons();
	release_label_layer();
	g_region_ok = false;
	g_ui_index_mirror = Mirror();
	g_cover_open = false;
	memset(g_ui_cover, 0, sizeof(g_ui_cover));
	g_ui_cover_cur = 0;
}
} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved)
{
	// The process is ending: other modules may already be gone and the reader thread has been
	// stopped by the system. Nothing here is worth touching.
	if (reason == DLL_PROCESS_DETACH && reserved != nullptr)
		return TRUE;
	switch (reason)
	{
	case DLL_PROCESS_ATTACH:
		if (!reshade::register_addon(module))
			return FALSE;
		g_module = module;
		reshade::register_event<reshade::addon_event::update_buffer_region>(on_update_buffer_region);
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::register_event<reshade::addon_event::copy_buffer_region>(on_copy_buffer_region);
		reshade::register_event<reshade::addon_event::map_buffer_region>(on_map_buffer_region);
		reshade::register_event<reshade::addon_event::unmap_buffer_region>(on_unmap_buffer_region);
		reshade::register_event<reshade::addon_event::present>(on_present);
		reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
		reshade::register_event<reshade::addon_event::destroy_resource>(on_destroy_resource);
		break;
	case DLL_PROCESS_DETACH:
		remove_input_hook();
		reshade::unregister_event<reshade::addon_event::update_buffer_region>(on_update_buffer_region);
		reshade::unregister_event<reshade::addon_event::draw>(on_draw);
		reshade::unregister_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::unregister_event<reshade::addon_event::copy_buffer_region>(on_copy_buffer_region);
		reshade::unregister_event<reshade::addon_event::map_buffer_region>(on_map_buffer_region);
		reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(on_unmap_buffer_region);
		reshade::unregister_event<reshade::addon_event::present>(on_present);
		reshade::unregister_event<reshade::addon_event::destroy_device>(on_destroy_device);
		reshade::unregister_event<reshade::addon_event::destroy_resource>(on_destroy_resource);
		reshade::unregister_addon(module);
		if (g_log != nullptr)
			fclose(g_log);
		break;
	}
	return TRUE;
}
