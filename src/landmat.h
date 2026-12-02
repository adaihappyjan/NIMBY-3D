// The land's own covers: the classes of the map's land that the game's style paints in another
// class's colour although they are different land. A forest, a meadow, a cemetery and a swamp
// are one colour on the game's map; so are a field and an orchard, ice, a pier and a bridge's
// deck, a lawn, scrub and a fell, a footpath and a street. In the world's own chunks (ground.h)
// each of these is drawn in a colour of its own instead, a key a little way from the game's
// colour, far enough from every other colour of the map to be told apart, and the land's table in
// the shader (scene_hlsl.h, LAND_KEY) shows each as what it is: a forest grows trees, a meadow
// grass, a field no trees at all. The keys here and that table must agree (test_ground checks).
#pragma once

#include <cstdint>
#include <cstring>

namespace n3d
{
struct LandKey
{
	const char *layer;  // the tile's source layer
	const char *column; // "class" or "subclass"
	const char *values; // the column's values, separated by commas
	bool lines;         // also a line's first pass (paths, piers); otherwise fills only
	float r, g, b;      // the key
};

// subclasses are matched before classes (a forest is landcover class wood, subclass forest)
inline constexpr LandKey kLandKeys[] = {
	{ "landcover", "subclass", "forest", false, 0.658f, 0.750f, 0.600f },
	{ "landcover", "subclass", "meadow", false, 0.658f, 0.800f, 0.690f },
	{ "landcover", "subclass", "farmland,plant_nursery", false, 0.811f, 0.875f, 0.537f },
	{ "landcover", "subclass", "orchard", false, 0.721f, 0.835f, 0.487f },
	{ "landcover", "subclass", "swamp", false, 0.598f, 0.790f, 0.630f },
	{ "landcover", "subclass", "scrub", false, 0.623f, 0.823f, 0.486f },
	{ "landcover", "subclass", "fell", false, 0.483f, 0.823f, 0.486f },
	{ "landcover", "subclass", "ice_shelf,glacier", false, 0.991f, 0.878f, 0.829f },
	{ "landcover", "class", "farmland", false, 0.811f, 0.875f, 0.537f },
	{ "landcover", "class", "ice", false, 0.991f, 0.878f, 0.829f },
	{ "landuse", "class", "cemetery", false, 0.698f, 0.790f, 0.550f },
	{ "aeroway", "class", "aerodrome,heliport", false, 0.835f, 0.843f, 0.980f },
	{ "transportation", "subclass", "pedestrian,rest_area", false, 0.955f, 0.895f, 0.965f },
	{ "transportation", "class", "pier", true, 0.931f, 0.918f, 0.779f },
	{ "transportation", "class", "path,track", true, 0.899f, 0.949f, 0.989f },
	{ "transportation", "brunnel", "bridge", false, 0.911f, 0.978f, 0.839f },
};
inline constexpr int kLandKeyCount = int(sizeof(kLandKeys) / sizeof(kLandKeys[0]));

// The classes of the global land cover map (landcover.h, CGLS-LC100) as the map's own covers:
// the colour a texel of that class is drawn in (a key above, or the game's colour of that cover).
// False: none (water, the sea, not known), left to the map.
inline constexpr float kOpenForest[3] = { 0.750f, 0.755f, 0.615f }; // a key of its own: open forest (trees here and there)
inline bool land_class_colour(uint8_t cls, float &r, float &g, float &b)
{
	const auto set = [&](float x, float y, float z) { r = x; g = y; b = z; return true; };
	switch (cls)
	{
	case 20: return set(0.623f, 0.823f, 0.486f);  // shrubs: scrub
	case 30: return set(0.658f, 0.800f, 0.690f);  // herbaceous vegetation: meadow
	case 40: return set(0.811f, 0.875f, 0.537f);  // cultivated: farmland
	case 50: return set(0.780f, 0.770f, 0.730f);  // built up: the town's land
	case 60: return set(0.898f, 0.835f, 0.729f);  // bare, sparse vegetation: sand
	case 70: return set(0.991f, 0.878f, 0.829f);  // snow and ice: ice
	case 90: return set(0.380f, 0.800f, 0.655f);  // herbaceous wetland: wetland
	case 100: return set(0.483f, 0.823f, 0.486f); // moss and lichen: fell
	case 111: case 113: return set(0.658f, 0.750f, 0.600f);                     // closed needle-leaved forest: forest
	case 112: case 114: case 115: case 116: return set(0.754f, 0.849f, 0.591f); // closed broad-leaved, mixed forest: woods
	case 121: case 122: case 123: case 124: case 125: case 126: return set(kOpenForest[0], kOpenForest[1], kOpenForest[2]);
	default: return false; // 0 not known, 80 inland water, 200 sea
	}
}

// whether `value` is one of a key's comma-separated values
inline bool land_key_has(const LandKey &k, const char *value, size_t len)
{
	const char *p = k.values;
	while (*p != 0)
	{
		const char *e = std::strchr(p, ',');
		const size_t n = e != nullptr ? size_t(e - p) : std::strlen(p);
		if (n == len && std::memcmp(p, value, n) == 0)
			return true;
		if (e == nullptr)
			break;
		p = e + 1;
	}
	return false;
}
} // namespace n3d
