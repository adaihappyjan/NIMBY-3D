// The add-on's settings: what each one is, its range and default, its name and explanation in
// the game's languages, the pages of the settings panel it shows on; nimby3d.ini read and
// written back keeping whatever else is in it; the performance presets. Pure C++.
#pragma once
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace n3d
{
// The panel's language follows the game's: its config.txt has `language_code_iso_639_2=` (eng,
// chi or zho, ...). Chinese gets Chinese, anything else English.
enum class Lang : uint8_t { en = 0, zh = 1 };
inline Lang lang_of_config(const std::string &text)
{
	const char *key = "language_code_iso_639_2=";
	size_t at = text.find(key);
	if (at == std::string::npos)
		return Lang::en;
	at += strlen(key);
	std::string code;
	while (at < text.size() && text[at] != '\n' && text[at] != '\r' && code.size() < 16)
		code += char(tolower(static_cast<unsigned char>(text[at++])));
	return (code.rfind("chi", 0) == 0 || code.rfind("zho", 0) == 0 || code.rfind("zh", 0) == 0 || code.rfind("cmn", 0) == 0 || code.rfind("yue", 0) == 0) ? Lang::zh : Lang::en;
}

// pick: a choice among what is found at run time (pick_list); its value is the index, 0 its first
// choice ("off"), named in choices like a choice's
enum class SetKind : uint8_t { toggle, slider, choice, date, zone, pick };
// the pages of the panel (a setting may show on more than one)
enum : uint8_t { kPagePerf = 1, kPageLook = 2, kPageWorld = 4, kPageRail = 8, kPageStation = 16, kPageControls = 32, kPageTime = 64 };
constexpr int kPanelPages = 8; // the seven above and the keys
constexpr int kStationPage = 4;
// flags (kStation: of the station in the middle of the view, kept in nimby3d_stations.txt rather than the ini)
enum : uint8_t { kRestart = 1, kPercent = 2, kMetres = 4, kDegrees = 8, kTimes = 16, kStation = 32, kHeight = 64, kNoFile = 128 };

struct SettingDef
{
	const char *key;
	SetKind kind;
	double def, lo, hi, step;
	uint8_t pages, flags;
	const char *name[2];
	const char *hint[2];
	const char *choices[2] = { "", "" }; // '|' between choices
	double values[6] = {};               // what each choice writes; unused ones 0
};

// Values: a toggle 0/1; sun_date month*100+day, 0 for the computer's date; timezone hours from UTC,
// -99 for "by the longitude".
constexpr double kZoneAuto = -99;
inline const std::vector<SettingDef> &setting_defs()
{
	static const std::vector<SettingDef> defs = {
		// ---- performance (and looks)
		{ "clouds", SetKind::choice, 1, 0, 2, 1, kPagePerf | kPageLook, 0, { "Clouds", "云" },
			{ "Volumetric clouds at a real height. High is smoother and costs more.", "真实高度的体积云。高：更细腻，更吃显卡。" },
			{ "Off|Normal|High", "关|普通|高" }, { 0, 1, 2 } },
		{ "shadows", SetKind::slider, 0.65, 0, 1, 0.05, kPagePerf | kPageLook, kPercent, { "Sun shadows", "阳光阴影" },
			{ "Shadows of the land, buildings, railway and trains. 0 turns them off and stops drawing the shadow maps.", "地形、建筑、铁路、列车的影子深浅。0 关闭，也不再画阴影贴图。" } },
		{ "ao", SetKind::slider, 1, 0, 1.5, 0.1, kPagePerf | kPageLook, kPercent, { "Ambient occlusion", "环境光遮蔽" },
			{ "Soft shade in corners and gaps, worked out on the screen. 0 off.", "墙角和缝隙里的柔和暗部（按屏幕计算）。0 关闭。" } },
		{ "reflections", SetKind::slider, 1, 0, 1, 0.05, kPagePerf | kPageLook, kPercent, { "Water reflections", "水面倒影" },
			{ "Buildings and hills mirrored in the water (from what is on the screen). 0 off.", "岸上的建筑和山映在水里（取自屏幕上的画面）。0 关闭。" } },
		{ "glow", SetKind::slider, 1, 0, 2, 0.1, kPagePerf | kPageLook, kPercent, { "Glow and sun rays", "辉光和太阳光芒" },
			{ "Bright things glow, the sun has rays. 0 off.", "亮处发光、太阳有光芒。0 关闭。" } },
		{ "textures", SetKind::slider, 1, 0, 1, 0.1, kPagePerf | kPageLook, kPercent, { "Surface textures", "表面纹理" },
			{ "Photographed materials (CC0, ambientCG) on the land, roads and buildings: grass, sand, snow, rock, asphalt, brick, plaster. 0 plain colours.",
				"地面、道路和建筑铺上照片材质（CC0，来自 ambientCG）：草地、沙、雪、岩石、沥青、砖、抹灰。0 为纯色。" } },
		{ "skip_game_map", SetKind::toggle, 1, 0, 1, 1, kPagePerf, 0, { "Skip the game's flat map in 3D", "三维时不画游戏的平面地图" },
			{ "While the 3D land covers it, the game does not draw its map's tiles and roads (faster). Turn off if something is missing.", "三维地面盖住时，让游戏不画地图图块和道路（更快）。发现缺东西时关掉。" } },
		{ "soft_edges", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "Soft land edges", "柔和的地面边界" },
			{ "Soft, curving borders between water, woods, fields and sand near the eye (about 1.5 ms at 4K).", "近处水、树林、田地、沙地之间柔和弯曲的边界（4K 下约 1.5 毫秒）。" } },
		{ "bld_range", SetKind::slider, 5000, 1000, 12000, 500, kPagePerf | kPageWorld, kMetres, { "Building distance", "建筑显示距离" },
			{ "Buildings, roads and cars are drawn this far from the middle of the view, whatever the zoom.", "建筑、道路和车辆画到离视野中心多远，不随缩放变。" } },
		{ "ground_detail", SetKind::slider, 1.5, 0.75, 6, 0.25, kPagePerf | kPageWorld, 0, { "Ground texture coarseness", "地面贴图粗细" },
			{ "How many screen pixels one texel of the ground may cover before it is refined. Higher: blurrier, cheaper.", "地面贴图的一个纹素在屏幕上占多少像素才细分。调大更省、更糊。" } },
		{ "ground_slots", SetKind::slider, 160, 64, 320, 16, kPagePerf | kPageWorld, kRestart, { "Ground pictures in video memory", "地面贴图占用显存" },
			{ "About 1.5 MB each (160 is 240 MB). Fewer for cards with little memory.", "每块约 1.5 MB（160 块约 240 MB）。显存小的显卡调低。" } },
		{ "trees", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "Tree models", "树模型" },
			{ "Trees standing in parks and woods near the eye.", "近处公园和林地里立着的树。" } },
		{ "roads", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "3D roads", "立体道路" },
			{ "Roads with kerbs, pavements and bridges. Off: painted on the ground only.", "带路缘、人行道和桥的道路。关闭则只画在地面上。" } },
		{ "traffic", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "Traffic", "车流" },
			{ "Cars, buses and traffic lights.", "汽车、公交车和红绿灯。" } },
		{ "ambient_models", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "Detailed cars and boats", "精细车辆和船" },
			{ "Cars, buses, lorries and boats near the eye drawn with their own 3D models; further off, or off, the simple shapes.", "近处的汽车、公交、货车和船用精细三维模型；远处或关闭时用简单形状。" } },
		{ "boats", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "Boats", "船" },
			{ "Boats on the water and their wakes.", "水面上的船和尾迹。" } },
		{ "level_land", SetKind::toggle, 1, 0, 1, 1, kPagePerf | kPageWorld, 0, { "Level the land", "整平地基" },
			{ "Buildings and roads level the ground under them, with foundations showing on slopes.", "建筑和道路整平脚下的地形，坡上露出地基。" } },
		// ---- the world
		{ "buildings", SetKind::toggle, 1, 0, 1, 1, kPageWorld, 0, { "Buildings", "建筑" },
			{ "Buildings from the game's map data, with windows and roofs.", "用游戏地图数据生成的建筑，带窗户和屋顶。" } },
		{ "lights", SetKind::toggle, 1, 0, 1, 1, kPageWorld, 0, { "Night lights", "夜间灯光" },
			{ "Street lamps and train headlights lighting the ground.", "路灯和列车车头灯照在地上的光。" } },
		{ "canopy", SetKind::toggle, 1, 0, 1, 1, kPageWorld, 0, { "Forest canopy", "树冠" },
			{ "Woods without tree models drawn as crowns seen from above; off: a flat green.", "没有树模型的林地画成一棵棵树冠；关闭则是平涂的绿色。" } },
		{ "grass", SetKind::toggle, 1, 0, 1, 1, kPageWorld, 0, { "Grass texture", "草地纹理" },
			{ "A grain on lawns and fields.", "草坪和田地上的纹理。" } },
		{ "mountains", SetKind::toggle, 1, 0, 1, 1, kPageWorld, 0, { "Mountain zones", "山区分带" },
			{ "Tree line, alpine meadows, rock and snow by height, latitude and season.", "按海拔、纬度和季节画林线、高山草甸、裸岩和雪。" } },
		{ "exaggeration", SetKind::choice, 2, 1, 5, 1, kPageWorld, kTimes, { "Terrain exaggeration", "地形起伏夸张" },
			{ "Hills drawn this many times higher (Ctrl+F8).", "山画高几倍（Ctrl+F8）。" },
			{ "1x|2x|3x|5x", "1 倍|2 倍|3 倍|5 倍" }, { 1, 2, 3, 5 } },
		{ "ground", SetKind::toggle, 1, 0, 1, 1, kPageWorld, kRestart, { "Ground from the map data", "用地图数据画地面" },
			{ "Off: the ground is the game's own flat picture stretched over the land (older, blurrier).", "关闭则把游戏的二维画面铺在地形上（旧做法，更糊）。" } },
		// ---- the picture
		{ "water", SetKind::toggle, 1, 0, 1, 1, kPageLook, 0, { "Water surface", "水面效果" },
			{ "Waves, the sky mirrored and the sun's glitter.", "波纹、天空反射和阳光反光。" } },
		{ "cloud_shadows", SetKind::slider, 0.22, 0, 1, 0.02, kPageLook, kPercent, { "Cloud shadows", "云影深浅" },
			{ "How dark the clouds' shadows on the ground are. 0 off.", "云投在地上的影子有多深。0 关闭。" } },
		{ "weather", SetKind::choice, -1, -1, 4, 1, kPageLook, 0, { "Weather", "天气" },
			{ "Auto changes by itself. Ctrl+Shift+F8 also cycles it.", "自动：自己变化。也可以按 Ctrl+Shift+F8 切换。" },
			{ "Auto|Clear|Cloudy|Overcast|Rain|Storm", "自动|晴|多云|阴|雨|暴雨" }, { -1, 0, 1, 2, 3, 4 } },
		{ "style", SetKind::slider, 1, 0, 1, 0.05, kPageLook, kPercent, { "Anime film look", "二次元电影画风" },
			{ "Light, sky, clouds and colours like an anime film. 0: plain lighting.", "光影、天空、云和配色。0 为普通光照。" } },
		{ "realism", SetKind::slider, 1, 0, 1, 0.05, kPageLook, kPercent, { "Realistic ground colours", "写实地面配色" },
			{ "The map's colours shown as lawn, asphalt, woods, roofs... 0: the map's own palette.", "把地图颜色画成草坪、沥青、林地、屋顶等材质。0 为地图原色。" } },
		{ "grading", SetKind::slider, 1, 0, 1, 0.05, kPageLook, kPercent, { "Colour grading", "调色" },
			{ "Contrast, saturation, warm and cool tints, vignette. 0 off.", "对比、饱和度、冷暖色调和暗角。0 关闭。" } },
		{ "shaderpack", SetKind::pick, 0, 0, 0, 1, kPageLook, 0, { "Minecraft shader pack (experimental)", "Minecraft 光影包（实验）" },
			{ "The 3D view drawn by an Iris/OptiFine shader pack from .minecraft\\shaderpacks: off, or one of those found there (the ones known to work first). NVIDIA cards only for now; choosing one takes a few seconds.",
				"用 Iris/OptiFine 光影包画三维视图（取自 .minecraft\\shaderpacks）：关，或那里找到的某一个（已知能用的排在前面）。目前只支持 NVIDIA 显卡；选中后要等几秒。" },
			{ "Off", "关" } },
		// ---- the railway
		{ "tracks", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Railway models", "铁路模型" },
			{ "Ballast, rails, viaducts, tunnels, platforms and signals. Off: tracks stay painted lines.", "道床、钢轨、高架、隧道、站台和信号机。关闭则铁路仍是画在地上的线。" } },
		{ "trains", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Train models", "列车模型" },
			{ "Cars with the game's liveries, doors opening at platforms.", "带游戏涂装的车厢，在站台开关门。" } },
		{ "mem_trains", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Every train, from the game's memory", "所有列车（读游戏内存）" },
			{ "Trains outside the game's own 2D view are drawn too, where the save's track has them (read from the game's memory, never written).", "游戏二维视野以外的列车也画出来（只读游戏内存，从不写入；只限存档里有的轨道）。" } },
		{ "vehicle_models", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Vehicles' own models", "车辆自带模型" },
			{ "Trains whose mod brings 3D models (a nimby3d folder) are drawn with them. Off: every car is the generic one.", "模组带了三维模型（nimby3d 文件夹）的列车用这些模型画。关闭则都用通用车厢。" } },
		{ "live_tracks", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Live track", "实时轨道" },
			{ "Models follow the track the game is drawing now; off: only the track in the save.", "模型跟随游戏正在画的轨道；关闭则只用存档里的轨道。" } },
		{ "rail_layer", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Railway layer of its own", "铁路分层" },
			{ "In 3D the game's own track drawing is lifted off the ground, so nothing shows under viaducts.", "三维下把游戏画的铁路从地面上拿开，高架下面不留痕迹。" } },
		{ "props", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Signals and signs as models", "信号和标志立成模型" },
			{ "The game's signal, sign and balise icons stood up as models.", "游戏的信号、标志、应答器图标立成模型。" } },
		{ "signal_blocks", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Signal lights", "信号灯颜色" },
			{ "Red, yellow or green by where the trains are (the add-on's own guess, not the game's paths).", "按列车位置亮红、黄、绿（插件自己估的，不是游戏的进路）。" } },
		{ "furniture", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Station furniture", "站台设施" },
			{ "Name boards, benches, lamps and stairs on platforms.", "站台上的站名牌、长椅、灯和楼梯间。" } },
		{ "underground", SetKind::toggle, 1, 0, 1, 1, kPageRail, 0, { "Show underground", "显示地下" },
			{ "Tunnels and what is in them seen through the ground (Shift+F8).", "透过地面看到隧道和里面的东西（Shift+F8）。" } },
		{ "labels", SetKind::choice, 2, 0, 2, 1, kPageRail, 0, { "The game's labels in 3D", "游戏标签" },
			{ "Station and train names standing up, lying on the ground, or not shown.", "站名和车牌立起来、铺在地面上，或者不显示。" },
			{ "Off|Flat|Upright", "关|铺在地面|立起来" }, { 0, 1, 2 } },
		{ "symbol_tracks", SetKind::toggle, 0, 0, 1, 1, kPageRail, 0, { "Wide tracks from afar", "拉远时轨道加宽" },
			{ "Tracks as wide as the game paints them when zoomed out; off: true width.", "拉远时轨道和游戏画的线一样宽；关闭为真实宽度。" } },
		{ "markers", SetKind::toggle, 0, 0, 1, 1, kPageRail, 0, { "Station markers (2D)", "车站标记（二维）" },
			{ "A magenta square on every station of the save (Ctrl+F9).", "存档里每个车站一个洋红方块（Ctrl+F9）。" } },
		// ---- stations
		{ "station_base", SetKind::toggle, 1, 0, 1, 1, kPageStation, 0, { "Stations on a foundation", "车站建在统一的地基上" },
			{ "The track of a station on the ground is levelled to one height (the highest land under its platforms), on a concrete slab walled round; the line ramps up to it.",
			  "地面车站的轨道统一到同一个高度（站台下最高处的地面），下面是一圈挡墙围着的混凝土平台，线路以坡道接上来。" } },
		{ "air_rights", SetKind::toggle, 0, 0, 1, 1, kPageStation, 0, { "Towers over the track on columns", "铁路上方的高楼立柱架起" },
			{ "A tall building standing over your track is lifted onto a deck on columns between the tracks (only where enough columns fit). Off: it is cut back to clear the track like any other.",
			  "压在你铁路上的高楼抬到轨道之间立柱撑起的平台上（只在柱子够的地方）。关闭则和别的楼一样按铁路净空裁掉。" } },
		{ "footbridges", SetKind::toggle, 1, 0, 1, 1, kPageStation, 0, { "Footbridges", "站内天桥" },
			{ "A footbridge across the platforms of a station, clear of the trains, with a railed stair down to each platform.",
			  "横跨同一车站各站台的人行天桥（在列车上方），每个站台一段带栏杆的楼梯。" } },
		{ "this_station_base", SetKind::choice, -1, -1, 1, 1, kPageStation, kStation, { "This station's foundation", "这个车站的地基" },
			{ "As the setting above for all stations, or otherwise for this one.", "跟随上面对所有车站的设置，或者单独给这个车站设。" },
			{ "As for all|Off|On", "跟随全部|关|开" }, { -1, 0, 1 } },
		{ "this_station_raise", SetKind::slider, 0, 0, 20, 0.5, kPageStation, kStation | kHeight, { "Raise this station", "把这个车站抬高" },
			{ "Above its foundation's level (with the foundation on): an elevated station, its line ramping up to it.", "在地基高度上再抬高（地基开着时）：做成高架车站，线路以坡道上去。" } },
		{ "this_station_bridge", SetKind::choice, -1, -1, 1, 1, kPageStation, kStation, { "This station's footbridge", "这个车站的天桥" },
			{ "", "" }, { "As for all|Off|On", "跟随全部|关|开" }, { -1, 0, 1 } },
		// ---- controls
		{ "first_person", SetKind::toggle, 0, 0, 1, 1, kPageControls, kNoFile, { "First-person view (Ctrl+F10)", "第一人称视角（Ctrl+F10）" },
			{ "Stand on the ground in the middle of the view and look about, up at the sky too: drag with the middle button to look, the pan keys to walk (the game's zoom sets the pace).",
			  "站在视野中心的地面上环顾四周，也能抬头看天：按住中键拖动转头，平移键走路（游戏的缩放决定走多快）。" } },
		{ "eye_height", SetKind::slider, 1.7, 1.5, 200, 0.5, kPageControls, kHeight, { "Eye height (first person)", "眼睛高度（第一人称）" },
			{ "1.7 m standing on the street; higher for the view from a roof or a drone.", "站在街上 1.7 米；调高就是从楼顶或无人机上看。" } },
		{ "third_person", SetKind::toggle, 0, 0, 1, 1, kPageControls, 0, { "Third person: see yourself (C)", "第三人称：看到自己（C 键）" },
			{ "In the first person, the camera stands behind your figure (nimby3d_avatar.vrm beside the add-on, a VRM model of your own). C or Shift+F10 switches; R gets on or off the train beside you.",
			  "第一人称下镜头放到你的人物身后（插件旁边的 nimby3d_avatar.vrm，你自己的 VRM 模型）。C 键或 Shift+F10 切换；R 键上下旁边的列车。" } },
		{ "third_person_distance", SetKind::slider, 4.5, 1.5, 30, 0.5, kPageControls, kHeight, { "Camera behind you (third person)", "第三人称镜头距离" },
			{ "How far behind your figure's head the camera is.", "镜头离人物头部多远。" } },
		{ "walk_speed", SetKind::slider, 1.5, 0.5, 5, 0.1, kPageControls, 0, { "Walking pace (m/s, first person)", "走路速度（米/秒，第一人称）" },
			{ "The pan keys walk this fast in the first and third person; the wheel only zooms there.", "第一、第三人称里平移键走这么快；滚轮在那里只管缩放。" } },
		{ "run_speed", SetKind::slider, 6, 2, 60, 0.5, kPageControls, 0, { "Running pace (m/s, with Shift)", "跑步速度（米/秒，按住 Shift）" },
			{ "Holding Shift with the pan keys: running (more than about 10 m/s is not a run but a glide).", "按住 Shift 再按平移键就是跑（超过约 10 米/秒就不是跑而是滑行了）。" } },
		{ "avatar", SetKind::toggle, 1, 0, 1, 1, kPageControls, 0, { "Your figure", "你的人物" },
			{ "Draw your figure (nimby3d_avatar.vrm) where you stand in the first person, and its shadow; off: the third person shows no one.",
			  "在第一人称所站的地方画出你的人物（nimby3d_avatar.vrm）和它的影子；关掉后第三人称看不到人。" } },
		{ "sensitivity", SetKind::slider, 1, 0.2, 3, 0.1, kPageControls, kTimes, { "Middle-drag sensitivity", "中键拖动灵敏度" },
			{ "How fast dragging with the middle button turns and tilts the view.", "按住中键拖动时视角转动和俯仰的快慢。" } },
		{ "invert_yaw", SetKind::toggle, 0, 0, 1, 1, kPageControls, 0, { "Invert left and right", "反转左右" }, { "", "" } },
		{ "invert_pitch", SetKind::toggle, 0, 0, 1, 1, kPageControls, 0, { "Invert up and down", "反转上下" }, { "", "" } },
		{ "default_pitch", SetKind::slider, 40, 6, 85, 1, kPageControls, kDegrees, { "Tilt for F8", "F8 的俯仰角" },
			{ "How low F8 tilts the view when it switches to 3D.", "按 F8 进入三维时视角压多低。" } },
		{ "auto_tilt", SetKind::toggle, 1, 0, 1, 1, kPageControls, 0, { "Raise the view when zoomed out", "拉远时自动抬高视角" },
			{ "From 1.5 km half width; at least 55 degrees at 60 km.", "视野半宽 1.5 公里起抬高，60 公里时至少 55 度。" } },
		{ "pan_glide", SetKind::toggle, 1, 0, 1, 1, kPageControls, 0, { "Smooth panning", "平移平滑" },
			{ "The 3D view glides while the pan keys move it.", "按平移键时三维镜头平滑跟随。" } },
		{ "remap_input", SetKind::toggle, 1, 0, 1, 1, kPageControls, 0, { "Mouse and keys follow the 3D view", "鼠标和按键跟随三维视角" },
			{ "Clicks, hovers and pan keys act on what you see. Off: the game gets them untouched.", "点击、悬停和平移键作用在看到的地方。关闭则原样交给游戏。" } },
		{ "mouse_3d", SetKind::toggle, 1, 0, 1, 1, kPageControls, 0, { "Every mouse position follows", "所有鼠标位置都跟随" },
			{ "Off: only dragging with the right button follows the 3D view.", "关闭则只有右键拖动跟随三维视角。" } },
		{ "memory_camera", SetKind::toggle, 1, 0, 1, 1, kPageControls, 0, { "Read the game's camera", "读取游戏相机" },
			{ "Where the view is, read from the game's memory: works anywhere in the world.", "从游戏内存里读视野位置：全世界任何地方都能定位。" } },
		// ---- time and sound
		{ "game_clock", SetKind::toggle, 1, 0, 1, 1, kPageTime, 0, { "Follow the game clock", "跟随游戏时钟" },
			{ "Time of day from the toolbar's clock. Off: a day every 12 minutes (hold F9 to run it).", "时间取自工具栏的时钟。关闭则 12 分钟一天（按住 F9 快进）。" } },
		{ "sun_date", SetKind::date, 0, 0, 1231, 1, kPageTime, 0, { "Date for the sun", "太阳按哪天算" },
			{ "The sun's path and the season (snow, insects). The game's own date cannot be read yet.", "决定太阳轨迹和季节（积雪、虫鸣）。游戏里的日期还读不出来。" } },
		{ "timezone", SetKind::zone, kZoneAuto, -12, 14, 0.5, kPageTime, 0, { "Time zone of the game clock", "游戏时钟的时区" },
			{ "Hours from UTC. Auto: by the longitude, with summer time.", "相对 UTC 的小时数。自动：按经度，含夏令时。" } },
		{ "sound", SetKind::toggle, 1, 0, 1, 1, kPageTime, 0, { "Sound", "声音" },
			{ "Trains, cars, birds, water, wind and rain in 3D (Ctrl+Shift+F9).", "三维下的火车、汽车、鸟、水、风雨声（Ctrl+Shift+F9）。" } },
		{ "sound_volume", SetKind::slider, 0.7, 0, 1, 0.05, kPageTime, kPercent, { "Volume", "音量" }, { "", "" } },
		{ "dumps", SetKind::toggle, 1, 0, 1, 1, kPageTime, 0, { "Frame data with screenshots", "截图时保存帧数据" },
			{ "F12 also writes the frame to nimby3d_dumps (for reporting problems).", "按 F12 截图时同时写入 nimby3d_dumps（排查问题用）。" } },
	};
	return defs;
}
inline int setting_index(const char *key)
{
	const auto &d = setting_defs();
	for (size_t i = 0; i < d.size(); ++i)
		if (strcmp(d[i].key, key) == 0)
			return int(i);
	return -1;
}
// what a pick setting offers after its first choice (filled at run time: the shader packs found)
inline std::vector<std::string> &pick_list(const char *key)
{
	static std::vector<std::pair<std::string, std::vector<std::string>>> lists;
	for (auto &l : lists)
		if (l.first == key)
			return l.second;
	lists.push_back({ key, {} });
	return lists.back().second;
}
inline int choice_count(const SettingDef &d)
{
	if (d.kind == SetKind::pick)
		return 1 + int(pick_list(d.key).size());
	if (d.kind != SetKind::choice)
		return 0;
	int n = 1;
	for (const char *c = d.choices[0]; *c; ++c)
		n += *c == '|';
	return n;
}
// the n-th choice's label
inline std::string choice_label(const SettingDef &d, Lang lang, int n)
{
	if (d.kind == SetKind::pick && n > 0)
	{
		const auto &l = pick_list(d.key);
		return size_t(n - 1) < l.size() ? l[size_t(n - 1)] : std::string();
	}
	const char *c = d.choices[int(lang)];
	for (int k = 0; k < n && c; ++k)
	{
		c = strchr(c, '|');
		if (c) ++c;
	}
	if (!c)
		return "";
	const char *e = strchr(c, '|');
	return e ? std::string(c, e) : std::string(c);
}
inline int choice_of(const SettingDef &d, double v)
{
	const int n = choice_count(d);
	if (d.kind == SetKind::pick)
		return v != v ? 0 : std::max(0, std::min(n - 1, int(std::lround(v))));
	int best = 0;
	for (int k = 1; k < n; ++k)
		if (std::fabs(d.values[k] - v) < std::fabs(d.values[best] - v))
			best = k;
	return best;
}

struct Settings
{
	std::vector<double> v;
	Settings()
	{
		for (const SettingDef &d : setting_defs())
			v.push_back(d.def);
	}
	double get(const char *key) const { const int i = setting_index(key); return i >= 0 ? v[size_t(i)] : 0.0; }
	void set(const char *key, double value) { const int i = setting_index(key); if (i >= 0) v[size_t(i)] = clamp_value(setting_defs()[size_t(i)], value); }
	static double clamp_value(const SettingDef &d, double x)
	{
		switch (d.kind)
		{
		case SetKind::toggle: return x != 0 ? 1.0 : 0.0;
		case SetKind::choice: return d.values[choice_of(d, x)];
		case SetKind::pick: return double(choice_of(d, x));
		case SetKind::date:
		{
			const int m = int(x) / 100, day = int(x) % 100;
			return (m >= 1 && m <= 12 && day >= 1 && day <= 31) ? double(m * 100 + day) : 0.0;
		}
		case SetKind::zone: return x < -12.01 || x > 14.01 ? kZoneAuto : std::round(x * 2.0) / 2.0;
		default: break;
		}
		if (!(x == x)) return d.def;
		x = x < d.lo ? d.lo : (x > d.hi ? d.hi : x);
		return x;
	}
};

// ---- nimby3d.ini: "key=value" lines; anything else in the file is kept as it is
inline std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
	return s.substr(a, b - a);
}
// The file's text as UTF-8, without a byte order mark. A player's editor may have saved it with one:
// UTF-8's (EF BB BF) hid the first line's key ("\xEF\xBB\xBFclouds" is no key: the setting was not
// read, and a second line for it was written at the end), and Notepad's "Unicode" is UTF-16, where
// every key was lost among its zero bytes (and lines of ASCII were written after them). UTF-16 (by its
// mark, or without one by its zero bytes, every other byte of ASCII text) is turned into UTF-8.
// `bom`: whether the file had a mark (ini_write writes the text back with UTF-8's).
inline std::string ini_text(const std::string &raw, bool *bom = nullptr)
{
	if (bom)
		*bom = false;
	const unsigned char *u = reinterpret_cast<const unsigned char *>(raw.data());
	const size_t n = raw.size();
	if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF)
	{
		if (bom)
			*bom = true;
		return raw.substr(3);
	}
	int order = 0; // UTF-16: 1 little-endian, 2 big-endian
	size_t at = 0;
	if (n >= 2 && u[0] == 0xFF && u[1] == 0xFE)
		order = 1, at = 2;
	else if (n >= 2 && u[0] == 0xFE && u[1] == 0xFF)
		order = 2, at = 2;
	else if (n >= 2 && memchr(raw.data(), 0, n) != nullptr)
	{
		// no mark: UTF-16 if a quarter of the bytes or more are zeros, all on one side of their pairs
		// (a stray zero in a text of bytes is not enough to read it all as something else)
		size_t even = 0, odd = 0;
		for (size_t k = 0; k < n; ++k)
			if (u[k] == 0)
				++((k & 1) ? odd : even);
		if (odd * 4 >= n && even * 16 <= odd)
			order = 1;
		else if (even * 4 >= n && odd * 16 <= even)
			order = 2;
	}
	if (order == 0)
		return raw;
	if (bom)
		*bom = at == 2;
	const auto unit = [&](size_t k) { return order == 1 ? uint32_t(u[k]) | (uint32_t(u[k + 1]) << 8) : (uint32_t(u[k]) << 8) | uint32_t(u[k + 1]); };
	std::string out;
	out.reserve(n);
	for (size_t k = at; k + 1 < n; k += 2)
	{
		uint32_t c = unit(k);
		if (c >= 0xD800 && c <= 0xDBFF && k + 3 < n && unit(k + 2) >= 0xDC00 && unit(k + 2) <= 0xDFFF)
		{
			c = 0x10000 + ((c - 0xD800) << 10) + (unit(k + 2) - 0xDC00);
			k += 2;
		}
		else if (c >= 0xD800 && c <= 0xDFFF)
			c = 0xFFFD; // (half a pair)
		if (c == 0)
			continue;
		if (c < 0x80)
			out += char(c);
		else if (c < 0x800)
		{
			out += char(0xC0 | (c >> 6));
			out += char(0x80 | (c & 63));
		}
		else if (c < 0x10000)
		{
			out += char(0xE0 | (c >> 12));
			out += char(0x80 | ((c >> 6) & 63));
			out += char(0x80 | (c & 63));
		}
		else
		{
			out += char(0xF0 | (c >> 18));
			out += char(0x80 | ((c >> 12) & 63));
			out += char(0x80 | ((c >> 6) & 63));
			out += char(0x80 | (c & 63));
		}
	}
	return out;
}
// the key a line sets ("" for a comment or anything else), and its value text
inline std::string ini_key(const std::string &line, std::string *value = nullptr)
{
	std::string t = trim(line);
	if (t.compare(0, 3, "\xEF\xBB\xBF") == 0)
		t = trim(t.substr(3)); // (the first line of a file read as it is, with its UTF-8 mark)
	if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[')
		return "";
	const size_t eq = t.find('=');
	if (eq == std::string::npos)
		return "";
	if (value)
		*value = trim(t.substr(eq + 1));
	return trim(t.substr(0, eq));
}
inline std::vector<std::string> split_lines(const std::string &text)
{
	std::vector<std::string> lines;
	size_t a = 0;
	while (a < text.size())
	{
		size_t e = text.find('\n', a);
		if (e == std::string::npos) e = text.size();
		std::string l = text.substr(a, e - a);
		if (!l.empty() && l.back() == '\r') l.pop_back();
		lines.push_back(l);
		a = e + 1;
	}
	return lines;
}
// A number written with a '.', whatever the C runtime's locale (strtod follows it: under a German
// one "0.65" was read as 0). False if the text does not start with one.
inline bool ini_number(const std::string &s, double &x)
{
	const char *b = s.data(), *e = s.data() + s.size();
	if (b < e && *b == '+')
		++b;
	const std::from_chars_result r = std::from_chars(b, e, x);
	return r.ec == std::errc() && r.ptr != b;
}
// Reads what the file sets; settings it does not mention keep their values.
inline void ini_read(const std::string &text, Settings &s)
{
	const auto &defs = setting_defs();
	for (const std::string &line : split_lines(ini_text(text)))
	{
		std::string val;
		const std::string key = ini_key(line, &val);
		const int i = key.empty() ? -1 : setting_index(key.c_str());
		if (i < 0 || val.empty() || (defs[size_t(i)].flags & (kStation | kNoFile)))
			continue;
		const SettingDef &d = defs[size_t(i)];
		if (d.kind == SetKind::date)
		{
			int m = 0, day = 0;
			if (sscanf(val.c_str(), "%d-%d", &m, &day) == 2)
				s.v[size_t(i)] = Settings::clamp_value(d, m * 100 + day);
			continue;
		}
		double x = 0;
		if (!ini_number(val, x))
			continue;
		if (strcmp(d.key, "labels") == 0 && x < 0)
			s.v[size_t(i)] = 2; // (labels=-1 meant upright too)
		else if (strcmp(d.key, "weather") == 0 && x < 0)
			s.v[size_t(i)] = -1;
		else
			s.v[size_t(i)] = Settings::clamp_value(d, x);
	}
}
// how a value is written: as few digits as its step needs, with a '.' (whatever the C runtime's locale)
inline std::string ini_value(const SettingDef &d, double x)
{
	char buf[400];
	if (d.kind == SetKind::date)
	{
		snprintf(buf, sizeof(buf), "%02d-%02d", int(x) / 100, int(x) % 100);
		return buf;
	}
	const double step = d.kind == SetKind::slider || d.kind == SetKind::zone ? d.step : 1.0;
	int digits = 0;
	for (double s = step; digits < 3 && std::fabs(s - std::round(s)) > 1e-6; s *= 10)
		++digits;
	const std::to_chars_result r = std::to_chars(buf, buf + sizeof(buf), x, std::chars_format::fixed, digits);
	return r.ec == std::errc() ? std::string(buf, r.ptr) : std::string("0");
}
// whether a value is the one that needs no line ("today", "by the longitude")
inline bool ini_omitted(const SettingDef &d, double x)
{
	return (d.kind == SetKind::date && x == 0) || (d.kind == SetKind::zone && x == kZoneAuto);
}
// The file again with these settings: lines of known keys get the new values (in place), a setting
// that differs from its default and has no line gets one at the end; comments and keys this table
// does not know stay as they were.
inline std::string ini_write(const std::string &old_text, const Settings &s)
{
	const auto &defs = setting_defs();
	std::vector<bool> done(defs.size(), false);
	bool bom = false;
	const std::string text = ini_text(old_text, &bom);
	std::string out = bom ? "\xEF\xBB\xBF" : "";
	for (const std::string &line : split_lines(text))
	{
		const std::string key = ini_key(line);
		const int i = key.empty() ? -1 : setting_index(key.c_str());
		if (i < 0 || (defs[size_t(i)].flags & (kStation | kNoFile)))
		{
			out += line + "\n";
			continue;
		}
		if (done[size_t(i)])
			continue; // a second line for the same key
		done[size_t(i)] = true;
		const SettingDef &d = defs[size_t(i)];
		if (!ini_omitted(d, s.v[size_t(i)]))
			out += std::string(d.key) + "=" + ini_value(d, s.v[size_t(i)]) + "\n";
	}
	bool header = false;
	for (size_t i = 0; i < defs.size(); ++i)
	{
		if (done[i] || (defs[i].flags & (kStation | kNoFile)) || ini_omitted(defs[i], s.v[i]) || std::fabs(s.v[i] - defs[i].def) < 1e-9)
			continue;
		if (!header && out.find("# NIMBY 3D") == std::string::npos)
			out += "# NIMBY 3D settings (the panel in the game writes this file: F10)\n";
		header = true;
		out += std::string(defs[i].key) + "=" + ini_value(defs[i], s.v[i]) + "\n";
	}
	return out;
}

// ---- performance presets, from the most to the least the graphics card has to do
struct PresetValue { const char *key; double v[5]; };
constexpr int kPresets = 5;
inline const char *preset_name(int p, Lang lang)
{
	static const char *names[2][kPresets] = { { "Ultra", "High", "Medium", "Low", "Minimal" }, { "最高", "高", "中", "低", "最低" } };
	return names[int(lang)][p];
}
inline const std::vector<PresetValue> &preset_values()
{
	static const std::vector<PresetValue> p = {
		//                         ultra  high   medium low    minimal
		{ "clouds",        { 2,     1,     1,     0,     0 } },
		{ "shadows",       { 0.65,  0.65,  0.65,  0,     0 } },
		{ "ao",            { 1,     1,     0.5,   0,     0 } },
		{ "reflections",   { 1,     1,     0,     0,     0 } },
		{ "glow",          { 1,     1,     1,     0.5,   0 } },
		{ "textures",      { 1,     1,     1,     0.6,   0 } },
		{ "soft_edges",    { 1,     1,     0,     0,     0 } },
		{ "bld_range",     { 8000,  5000,  3500,  2500,  1500 } },
		{ "ground_detail", { 1.0,   1.5,   2.0,   3.0,   4.0 } },
		{ "trees",         { 1,     1,     1,     1,     0 } },
		{ "roads",         { 1,     1,     1,     1,     0 } },
		{ "traffic",       { 1,     1,     1,     0,     0 } },
		{ "boats",         { 1,     1,     1,     0,     0 } },
		{ "level_land",    { 1,     1,     1,     0,     0 } },
	};
	return p;
}
inline void apply_preset(Settings &s, int p)
{
	for (const PresetValue &pv : preset_values())
		s.set(pv.key, pv.v[p]);
}
// which preset the settings are at (-1: none of them)
inline int preset_of(const Settings &s)
{
	for (int p = 0; p < kPresets; ++p)
	{
		bool all = true;
		for (const PresetValue &pv : preset_values())
			all = all && std::fabs(s.get(pv.key) - pv.v[p]) < 1e-6;
		if (all)
			return p;
	}
	return -1;
}
} // namespace n3d
