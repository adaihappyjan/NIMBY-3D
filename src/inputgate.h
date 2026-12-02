// When the add-on may touch what the mouse and the keyboard tell the game.
//
// While the 3D view is up, the window hook translates mouse positions over the map (see
// "camera-relative input" in addon.cpp) and keeps a click from the game when the ground under
// it is not in the game's flat view. All of that rests on two things the render thread knows:
// the view of the frame being shown, and where the game's own interface is on screen. Both are
// only known for frames in which the game drew its map. It does not always: at its highest
// speed the game replaces the map with a notice and keeps only the speed buttons alive, and
// while a save loads there is no map either. A view left over from the last 3D frame would then
// send every click on those buttons somewhere else, or keep it from the game altogether, with no
// way for the player to slow the game down again or to save.
//
// So the rule is: nothing is translated and nothing is kept back unless the frame on screen
// was drawn in 3D and the interface's place was read from frames of that same stretch. Any
// doubt, and the game gets its input exactly as Windows delivered it. Pure C++.
#pragma once
#include <cstdint>

namespace n3d
{
enum MouseAction : int { mouse_pass = 0, mouse_remap = 1, mouse_swallow = 2 };

struct InputGate
{
	// A view older than this is not the view on screen: frames have stopped coming (a load, a stall).
	static constexpr uint64_t kStaleMs = 500;

	bool view = false;      // the last frame presented was drawn in 3D
	bool cover = false;     // where the interface is has been read since the view came up
	uint64_t view_ms = 0;   // when that frame was presented

	// At every present. `drawn_3d`: the frame that ended was drawn in 3D. `cover_read`: its
	// interface draws were looked at (they are only every few frames).
	void present(bool drawn_3d, bool cover_read, uint64_t now_ms)
	{
		if (!drawn_3d)
		{
			view = false;
			cover = false; // windows may open and close while nobody is looking
			return;
		}
		view = true;
		view_ms = now_ms;
		cover = cover || cover_read;
	}
	// Whether mouse positions may be translated at all right now.
	bool live(uint64_t now_ms) const { return view && cover && now_ms - view_ms <= kStaleMs; }
};

// What to do with a mouse position. `live`: InputGate::live. `over_interface`: the cursor is
// over one of the game's windows. `mapped`: the ground under the cursor has a place in the
// game's flat view; `mapped_inside`: that place is in the window; `mapped_over_interface`: and
// one of the game's windows lies over it.
inline MouseAction mouse_action(bool live, bool over_interface, bool mapped, bool mapped_inside, bool mapped_over_interface)
{
	if (!live || over_interface || !mapped)
		return mouse_pass;
	if (!mapped_inside || mapped_over_interface)
		return mouse_swallow;
	return mouse_remap;
}

// Whether a pan key may be taken from the game (to be answered with compass keys). Never with
// Ctrl, Alt or the Windows key down: those are shortcuts, the game's or the system's.
inline bool take_pan_key(bool remapping, bool live, bool ctrl, bool alt, bool win)
{
	return remapping && live && !ctrl && !alt && !win;
}
} // namespace n3d
