// The settings panel the add-on puts over the game (F10, or a click on the status square): every
// setting of nimby3d.ini on seven pages, performance presets for slower computers. It is painted
// with GDI into a bitmap that the add-on lays on the screen, in the look of the game's own windows
// (the game's Noto Sans font, its greys and yellows, its interface scale) and in the game's
// language. The add-on hands it the mouse events that fall on it. Windows only, no Direct3D.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include "settings.h"

namespace n3d
{
struct PanelEvent
{
	enum Type : uint8_t { move, down, up, wheel, close } type = move;
	int x = 0, y = 0, delta = 0; // client pixels of the game's window; the wheel's turn in WHEEL_DELTA units
};

inline std::wstring widen(const std::string &s)
{
	if (s.empty())
		return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
	std::wstring w(size_t(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
	return w;
}

// the panel's own words
enum PanelText
{
	kTxTitle, kTxOn, kTxOff, kTxPresets, kTxCustom, kTxRestart, kTxDefaults, kTxComputerDate, kTxAuto, kTxSaved,
	kTxApplied, kTxRestartNote, kTxFrame, kTxPresetHint, kTxClose, kTxCurrent, kTxStationHere, kTxNoStation, kTxPage0
};
inline const char *panel_text(int id, Lang lang)
{
	static const char *t[][2] = {
		{ "NIMBY 3D settings", "NIMBY 3D 设置" },
		{ "On", "开" },
		{ "Off", "关" },
		{ "Presets for your computer", "按电脑性能选一档" },
		{ "custom", "自定义" },
		{ "restart the game", "重启游戏生效" },
		{ "Defaults for this page", "本页恢复默认" },
		{ "The computer's date", "用电脑的日期" },
		{ "Auto", "自动" },
		{ "Saved to nimby3d.ini", "已保存到 nimby3d.ini" },
		{ "Changes apply at once", "改动立即生效" },
		{ "Items marked in red take effect when the game restarts", "标红的项目重启游戏后生效" },
		{ "Frame %.1f ms (%.0f fps), of which the 3D add-on %.1f ms", "每帧 %.1f 毫秒（%.0f 帧/秒），其中三维插件 %.1f 毫秒" },
		{ "A slow computer: start from Low or Minimal, then turn single items back on below.", "电脑带不动：先选“低”或“最低”，再在下面单独打开想要的项目。" },
		{ "F10 or Esc closes", "F10 或 Esc 关闭" },
		{ "Now:", "当前：" },
		{ "In the middle of the view: %s", "视野中心的车站：%s" },
		{ "No station of yours near the middle of the view: move the view onto one to set it on its own.", "视野中心附近没有你的车站：把视野移到一个车站上，就能单独设置它。" },
		// the pages
		{ "Performance", "性能" },
		{ "Picture", "画面" },
		{ "World", "世界" },
		{ "Railway", "铁路" },
		{ "Stations", "车站" },
		{ "Controls", "操作" },
		{ "Time & sound", "时间与声音" },
		{ "Keys", "快捷键" },
	};
	return t[id][int(lang)];
}
inline const char *month_name(int m, Lang lang)
{
	static const char *en[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	static const char *zh[] = { "1月", "2月", "3月", "4月", "5月", "6月", "7月", "8月", "9月", "10月", "11月", "12月" };
	return (lang == Lang::zh ? zh : en)[(m + 11) % 12];
}
inline const std::vector<std::pair<const char *, const char *>> &panel_keys(Lang lang)
{
	static const std::vector<std::pair<const char *, const char *>> en = {
		{ "F8", "3D on and off" },
		{ "Middle button drag", "Turn and tilt the view; drag back up to return to 2D" },
		{ "Right button drag, WASD", "Pan (the view follows the 3D picture)" },
		{ "Wheel", "Zoom about the ground under the cursor" },
		{ "Ctrl+F8", "Terrain exaggeration 1, 2, 3, 5 times" },
		{ "Shift+F8", "Show or hide what is underground" },
		{ "Ctrl+Shift+F8", "Weather: auto, clear, cloudy, overcast, rain, storm" },
		{ "F9 (hold)", "Run the time forward, with Shift backward (only when the game clock cannot be read)" },
		{ "Ctrl+F9", "Station markers" },
		{ "Ctrl+Shift+F9", "Sound on and off" },
		{ "F10", "This panel" },
		{ "Ctrl+F10", "First person: stand on the ground in the middle of the view; again: back" },
		{ "First person: WASD, Shift, Space", "Walk, run with Shift, jump with Space (the game's pause key is kept from it then)" },
		{ "First person: C or Shift+F10", "Third person: the camera behind your figure (nimby3d_avatar.vrm)" },
		{ "First person: R", "Get on the car beside you, and off again" },
		{ "F12 (Steam)", "Screenshot; the frame's data is saved with it" },
		{ "Square at the bottom left", "Click it for this panel. Red: finding the place; green: found; cyan: 3D; orange: 3D, place unknown" },
	};
	static const std::vector<std::pair<const char *, const char *>> zh = {
		{ "F8", "开关三维" },
		{ "按住中键拖动", "转动和俯仰视角；往上拖回到俯视即回到二维" },
		{ "右键拖动、WASD", "平移（按三维画面的方向）" },
		{ "滚轮", "以光标下的地面为中心缩放" },
		{ "Ctrl+F8", "地形夸张 1、2、3、5 倍" },
		{ "Shift+F8", "显示或隐藏地下" },
		{ "Ctrl+Shift+F8", "天气：自动、晴、多云、阴、雨、暴雨" },
		{ "F9（按住）", "时间快进，加 Shift 倒退（只在读不到游戏时钟时）" },
		{ "Ctrl+F9", "车站标记" },
		{ "Ctrl+Shift+F9", "开关声音" },
		{ "F10", "本设置面板" },
		{ "Ctrl+F10", "第一人称：站在视野中心的地面上；再按一次回去" },
		{ "第一人称：WASD、Shift、空格", "走路，按住 Shift 跑，空格跳（这时游戏收不到空格，不会暂停）" },
		{ "第一人称：C 或 Shift+F10", "第三人称：镜头在你的人物（nimby3d_avatar.vrm）身后" },
		{ "第一人称：R", "上旁边的车，再按一次下车" },
		{ "F12（Steam）", "截图，同时保存这一帧的数据" },
		{ "左下角的小方块", "点它打开本面板。红：正在定位；绿：已定位；青：三维；橙：三维但位置未知" },
	};
	return lang == Lang::zh ? zh : en;
}

class SettingsPanel
{
public:
	bool open = false;
	int page = 0;
	Lang lang = Lang::en;
	double frame_ms = 0, addon_ms = 0; // shown on the performance page
	std::string station_name;          // the station in the middle of the view (the stations page), UTF-8; empty: none
	std::string gpu_line;              // what the graphics card spends on the 3D picture, the largest parts (UTF-8)
	bool saved = false;                // the file holds what is shown
	bool restart_pending = false;      // a setting that needs a restart was changed
	bool dirty = true;                 // to be painted again

	SettingsPanel() = default;
	SettingsPanel(const SettingsPanel &) = delete;
	SettingsPanel &operator=(const SettingsPanel &) = delete;
	~SettingsPanel() { release(); }

	// The game's fonts, loaded for this process only (a missing file: the system's fonts instead).
	void load_fonts(const std::wstring &dir)
	{
		if (fonts_loaded_)
			return;
		fonts_loaded_ = true;
		for (const wchar_t *f : { L"NotoSans-Regular.ttf", L"NotoSans-Medium.ttf", L"NotoSansSC-Regular.otf" })
			game_fonts_ += AddFontResourceExW((dir + L"\\" + f).c_str(), FR_PRIVATE, nullptr) > 0 ? 1 : 0;
	}
	int game_fonts() const { return game_fonts_; }

	// The game's window: its client size in pixels and how many pixels a point of the game's
	// interface takes (the interface scale, 1.5 at 150 %).
	void place(int client_w, int client_h, double ui)
	{
		ui = ui < 0.75 ? 0.75 : (ui > 4 ? 4 : ui);
		const int w = int(std::lround(kW * ui));
		const int h = std::max(int(std::lround(260 * ui)), std::min(int(std::lround(kMaxH * ui)), client_h - int(std::lround(90 * ui))));
		if (w != w_ || h != h_ || std::fabs(ui - k_) > 1e-3 || client_w != cw_ || client_h != ch_)
		{
			k_ = ui; w_ = w; h_ = h; cw_ = client_w; ch_ = client_h;
			dirty = true;
			fonts_k_ = -1; // fonts for the new scale
		}
		// where it stands: centred under the toolbar, moved by the title bar's drags, kept on the window
		x0_ = (cw_ - w_) / 2 + move_x_;
		y0_ = int(std::lround(64 * k_)) + move_y_;
		x0_ = std::max(0, std::min(x0_, cw_ - w_));
		y0_ = std::max(0, std::min(y0_, ch_ - h_));
	}
	RECT rect() const { return { x0_, y0_, x0_ + w_, y0_ + h_ }; }
	bool contains(int x, int y) const { return open && x >= x0_ && y >= y0_ && x < x0_ + w_ && y < y0_ + h_; }
	bool capturing() const { return drag_ != kNone; }
	const uint32_t *pixels() const { return bits_; }
	int width() const { return w_; }
	int height() const { return h_; }

	// A mouse event (client pixels). Returns true when a setting changed.
	bool handle(const PanelEvent &e, Settings &s)
	{
		if (e.type == PanelEvent::close)
		{
			open = false;
			drag_ = kNone;
			return false;
		}
		if (!open || !ready())
			return false;
		const int px = e.x - x0_, py = e.y - y0_;
		layout(s);
		bool changed = false;
		switch (e.type)
		{
		case PanelEvent::move:
			if (drag_ == kMoving)
			{
				move_x_ += e.x - drag_x_; move_y_ += e.y - drag_y_;
				drag_x_ = e.x; drag_y_ = e.y;
				place(cw_, ch_, k_);
				dirty = true;
			}
			else if (drag_ == kSliding)
				changed = slide(s, slider_of(drag_setting_), px);
			else
			{
				const int h = hit(px, py);
				const int code = h >= 0 ? items_[size_t(h)].code() : -1;
				if (code != hover_)
				{
					hover_ = code;
					dirty = true;
				}
			}
			break;
		case PanelEvent::down:
		{
			const int h = hit(px, py);
			if (h < 0)
				break;
			const Item it = items_[size_t(h)];
			changed = press(s, it, px, e);
			break;
		}
		case PanelEvent::up:
			if (drag_ != kNone)
				dirty = true;
			drag_ = kNone;
			break;
		case PanelEvent::wheel:
			if (py >= content_top() && py < content_bottom())
			{
				scroll_[page] -= float(e.delta) / float(WHEEL_DELTA) * 64.f * float(k_);
				clamp_scroll();
				dirty = true;
			}
			break;
		default:
			break;
		}
		if (changed)
		{
			saved = false;
			dirty = true;
		}
		return changed;
	}

	// Paints the panel into its bitmap (if anything changed).
	void paint(const Settings &s)
	{
		if (!ready())
			return;
		layout(s);
		HDC dc = dc_;
		fill(dc, { 0, 0, w_, h_ }, kBg);
		// title bar
		const int th = px(kTitleH);
		fill(dc, { 0, 0, w_, th }, kTitleBg);
		text(dc, { px(12), 0, w_ - px(60), th }, panel_text(kTxTitle, lang), f_title_, kInk, DT_LEFT);
		// the pages' tabs, then the page, then the foot
		for (const Item &it : items_)
		{
			if (it.content)
				continue;
			paint_item(dc, s, it, 0);
		}
		const int top = content_top(), bottom = content_bottom();
		HRGN clip = CreateRectRgn(0, top, w_, bottom);
		SelectClipRgn(dc, clip);
		const int sc = int(scroll_[page]);
		for (const Item &it : items_)
			if (it.content && it.r.bottom - sc > top && it.r.top - sc < bottom)
				paint_item(dc, s, it, sc);
		SelectClipRgn(dc, nullptr);
		DeleteObject(clip);
		// scroll bar
		if (content_h_ > bottom - top)
		{
			const int bw = px(5), track = bottom - top - px(8);
			const int bh = std::max(px(24), int(double(track) * double(bottom - top) / double(content_h_)));
			const int by = top + px(4) + int(double(track - bh) * double(scroll_[page]) / double(std::max(1, content_h_ - (bottom - top))));
			fill(dc, { w_ - bw - px(4), by, w_ - px(4), by + bh }, kScroll);
		}
		// foot
		const int fy = h_ - px(kFootH);
		fill(dc, { 0, fy, w_, fy + 1 }, kLine);
		const char *note = restart_pending ? panel_text(kTxRestartNote, lang) : panel_text(saved ? kTxSaved : kTxApplied, lang);
		text(dc, { px(12), fy, w_ - px(190), h_ }, note, f_hint_, restart_pending ? kRed : kGrey, DT_LEFT);
		// frame
		frame(dc, { 0, 0, w_, h_ }, kBorder, std::max(1, px(1.5)));
		GdiFlush();
		// opaque: GDI leaves alpha at 0
		for (int i = 0; i < w_ * h_; ++i)
			bits_[i] |= 0xFF000000u;
		dirty = false;
	}

	// Where an item is, in client pixels of the game's window (scrolled into view first); for tests.
	bool locate(Settings &s, int kind, int a, int b, int &x, int &y)
	{
		if (!ready())
			return false;
		layout(s);
		for (const Item &it : items_)
			if (int(it.kind) == kind && it.a == a && it.b == b)
			{
				int top = it.r.top, bottom = it.r.bottom;
				if (it.content)
				{
					const int view = content_bottom() - content_top();
					if (top - int(scroll_[page]) < content_top() || bottom - int(scroll_[page]) > content_bottom())
						scroll_[page] = float(top - content_top() - view / 3);
					clamp_scroll();
					top -= int(scroll_[page]);
					bottom -= int(scroll_[page]);
				}
				x = x0_ + (it.r.left + it.r.right) / 2;
				y = y0_ + (top + bottom) / 2;
				return true;
			}
		return false;
	}
	float scroll() const { return scroll_[page]; }
	enum Kind { kClose, kTitle, kTab, kPreset, kReset, kToggle, kSlider, kSeg, kStep, kAutoDate, kAutoZone, kLabel, kHint, kKeyName, kKeyText, kStats, kSep, kNoteText };

private:
	// sizes in points of the game's interface
	static constexpr double kW = 520, kMaxH = 760, kTitleH = 32, kTabH = 30, kFootH = 30, kPad = 14, kCtrlW = 210, kSliderW = 112, kRowGap = 10;
	// colours of the game's windows (0x00BBGGRR)
	static constexpr COLORREF kBg = RGB(232, 231, 229), kTitleBg = RGB(214, 213, 209), kBorder = RGB(58, 58, 58), kInk = RGB(17, 17, 17),
		kGrey = RGB(96, 96, 96), kLine = RGB(204, 203, 199), kYellow = RGB(254, 230, 130), kYellowHover = RGB(255, 240, 176),
		kGold = RGB(214, 197, 119), kButtonEdge = RGB(96, 80, 36), kWhite = RGB(250, 250, 248), kRed = RGB(176, 52, 32),
		kTrack = RGB(186, 185, 180), kScroll = RGB(160, 159, 155);

	struct Item
	{
		Kind kind;
		RECT r;      // panel pixels; content items in content coordinates (before scrolling)
		int a = 0;   // the setting, page, preset...
		int b = 0;   // choice, step...
		bool content = false;
		std::wstring s;
		int code() const { return int(kind) * 10000000 + (a + 1) * 1000 + (b + 500); }
	};
	enum Drag { kNone, kMoving, kSliding };

	double k_ = 1;
	int w_ = 0, h_ = 0, cw_ = 0, ch_ = 0, x0_ = 0, y0_ = 0, move_x_ = 0, move_y_ = 0;
	HDC dc_ = nullptr;
	HBITMAP bmp_ = nullptr, old_bmp_ = nullptr;
	uint32_t *bits_ = nullptr;
	int bw_ = 0, bh_ = 0;
	HFONT f_title_ = nullptr, f_body_ = nullptr, f_hint_ = nullptr, f_tab_ = nullptr;
	double fonts_k_ = -1;
	Lang fonts_lang_ = Lang::en;
	bool fonts_loaded_ = false;
	int game_fonts_ = 0;
	std::vector<Item> items_;
	std::map<std::wstring, std::vector<std::wstring>> wraps_; // lines of wrapped texts, by text, width and font
	int content_h_ = 0, tabs_rows_ = 1;
	float scroll_[kPanelPages] = {};
	int hover_ = -1;
	Drag drag_ = kNone;
	// the setting whose slider is dragged (not its item's place in items_: the items are made again at
	// every event, and the performance page's line of what the graphics card spends, new twice a
	// second, can put another setting's slider at that place in the middle of a drag)
	int drag_x_ = 0, drag_y_ = 0, drag_setting_ = -1;

	int px(double points) const { return int(std::lround(points * k_)); }
	int content_top() const { return px(kTitleH) + tabs_rows_ * px(kTabH) + px(6); }
	int content_bottom() const { return h_ - px(kFootH); }
	void clamp_scroll()
	{
		const float most = float(std::max(0, content_h_ - (content_bottom() - content_top())));
		scroll_[page] = std::max(0.f, std::min(scroll_[page], most));
	}

	void release()
	{
		if (dc_)
		{
			SelectObject(dc_, old_bmp_);
			DeleteDC(dc_);
			dc_ = nullptr;
		}
		if (bmp_) DeleteObject(bmp_);
		bmp_ = nullptr;
		bits_ = nullptr;
		for (HFONT *f : { &f_title_, &f_body_, &f_hint_, &f_tab_ })
			if (*f) { DeleteObject(*f); *f = nullptr; }
	}
	HFONT make_font(double points, int weight, bool title)
	{
		const wchar_t *face = lang == Lang::zh ? L"Noto Sans SC" : (title ? L"Noto Sans Medium" : L"Noto Sans");
		const wchar_t *fallback = lang == Lang::zh ? L"Microsoft YaHei UI" : L"Segoe UI";
		HFONT f = CreateFontW(-px(points), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
		// a face the system does not have comes back as some other: then the fallback
		wchar_t got[LF_FACESIZE] = {};
		HGDIOBJ old = SelectObject(dc_, f);
		GetTextFaceW(dc_, LF_FACESIZE, got);
		SelectObject(dc_, old);
		if (_wcsicmp(got, face) != 0)
		{
			DeleteObject(f);
			f = CreateFontW(-px(points), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, fallback);
		}
		return f;
	}
	bool ready()
	{
		if (w_ <= 0 || h_ <= 0)
			return false;
		if (dc_ == nullptr)
			dc_ = CreateCompatibleDC(nullptr);
		if (dc_ == nullptr)
			return false;
		if (bw_ != w_ || bh_ != h_ || bmp_ == nullptr)
		{
			if (bmp_)
			{
				SelectObject(dc_, old_bmp_);
				DeleteObject(bmp_);
			}
			BITMAPINFO bi = {};
			bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
			bi.bmiHeader.biWidth = w_;
			bi.bmiHeader.biHeight = -h_; // top-down
			bi.bmiHeader.biPlanes = 1;
			bi.bmiHeader.biBitCount = 32;
			bi.bmiHeader.biCompression = BI_RGB;
			void *bits = nullptr;
			bmp_ = CreateDIBSection(dc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
			if (bmp_ == nullptr)
				return false;
			bits_ = static_cast<uint32_t *>(bits);
			old_bmp_ = static_cast<HBITMAP>(SelectObject(dc_, bmp_));
			bw_ = w_; bh_ = h_;
			dirty = true;
		}
		if (fonts_k_ != k_ || fonts_lang_ != lang || f_body_ == nullptr)
		{
			for (HFONT *f : { &f_title_, &f_body_, &f_hint_, &f_tab_ })
				if (*f) { DeleteObject(*f); *f = nullptr; }
			f_title_ = make_font(15.5, lang == Lang::zh ? FW_SEMIBOLD : FW_MEDIUM, true);
			f_body_ = make_font(13.5, FW_NORMAL, false);
			f_hint_ = make_font(11.5, FW_NORMAL, false);
			f_tab_ = make_font(13, FW_NORMAL, false);
			fonts_k_ = k_;
			fonts_lang_ = lang;
			wraps_.clear();
			dirty = true;
		}
		SetBkMode(dc_, TRANSPARENT);
		return true;
	}

	// ---- drawing
	static void fill(HDC dc, RECT r, COLORREF c)
	{
		SetDCBrushColor(dc, c);
		FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
	}
	static void frame(HDC dc, RECT r, COLORREF c, int t)
	{
		fill(dc, { r.left, r.top, r.right, r.top + t }, c);
		fill(dc, { r.left, r.bottom - t, r.right, r.bottom }, c);
		fill(dc, { r.left, r.top, r.left + t, r.bottom }, c);
		fill(dc, { r.right - t, r.top, r.right, r.bottom }, c);
	}
	static void text(HDC dc, RECT r, const std::wstring &s, HFONT f, COLORREF c, UINT align)
	{
		HGDIOBJ old = SelectObject(dc, f);
		SetTextColor(dc, c);
		DrawTextW(dc, s.c_str(), int(s.size()), &r, align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
		SelectObject(dc, old);
	}
	static void text(HDC dc, RECT r, const char *s, HFONT f, COLORREF c, UINT align) { text(dc, r, widen(s), f, c, align); }
	int measure(const std::wstring &s, HFONT f) const
	{
		HGDIOBJ old = SelectObject(dc_, f);
		SIZE sz = {};
		GetTextExtentPoint32W(dc_, s.c_str(), int(s.size()), &sz);
		SelectObject(dc_, old);
		return sz.cx;
	}
	int line_h(HFONT f) const
	{
		HGDIOBJ old = SelectObject(dc_, f);
		TEXTMETRICW tm = {};
		GetTextMetricsW(dc_, &tm);
		SelectObject(dc_, old);
		return tm.tmHeight;
	}
	// Lines of at most `width` pixels: broken at spaces, and between any two Chinese characters
	// (but not before a closing mark).
	std::vector<std::wstring> wrap(const std::wstring &t, HFONT f, int width)
	{
		const std::wstring key = t + L'|' + std::to_wstring(width) + L'|' + std::to_wstring(reinterpret_cast<uintptr_t>(f));
		const auto known = wraps_.find(key);
		if (known != wraps_.end())
			return known->second;
		std::vector<std::wstring> lines;
		const auto cjk = [](wchar_t c) { return c >= 0x2E80; };
		const auto closing = [](wchar_t c) { return c != 0 && wcschr(L"，。、；：！？）」』》%", c) != nullptr; };
		const auto opening = [](wchar_t c) { return c != 0 && wcschr(L"（「『《", c) != nullptr; };
		// where each character ends, from the start of the text
		std::vector<int> ends(t.size() + 1, 0);
		{
			HGDIOBJ old = SelectObject(dc_, f);
			SIZE sz = {};
			if (!t.empty()) // (no count of what fits asked for: then every character's end is given)
				GetTextExtentExPointW(dc_, t.c_str(), int(t.size()), 0, nullptr, ends.data(), &sz);
			SelectObject(dc_, old);
		}
		const auto span = [&](size_t a, size_t b) { return (b > 0 ? ends[b - 1] : 0) - (a > 0 ? ends[a - 1] : 0); };
		size_t start = 0;
		while (start < t.size())
		{
			size_t brk = std::wstring::npos, i = start;
			for (; i < t.size(); ++i)
			{
				if (span(start, i + 1) > width && i > start)
					break;
				const wchar_t c = t[i], n = i + 1 < t.size() ? t[i + 1] : 0;
				if (c == L' ' || ((cjk(c) || cjk(n)) && !closing(n) && !opening(c) && n != 0))
					brk = i + 1;
			}
			if (i >= t.size())
			{
				lines.push_back(t.substr(start));
				break;
			}
			const size_t end = brk != std::wstring::npos && brk > start ? brk : i;
			std::wstring l = t.substr(start, end - start);
			while (!l.empty() && l.back() == L' ') l.pop_back();
			lines.push_back(l);
			start = end;
			while (start < t.size() && t[start] == L' ') ++start;
		}
		wraps_[key] = lines;
		return lines;
	}
	void button(HDC dc, RECT r, const std::wstring &label, bool active, bool hovered, HFONT f) const
	{
		fill(dc, r, active ? kGold : (hovered ? kYellowHover : kYellow));
		frame(dc, r, kButtonEdge, std::max(1, px(1)));
		text(dc, r, label, f, kInk, DT_CENTER);
	}

	// ---- what is where (rebuilt for every paint and event: cheap)
	void add(Kind kind, RECT r, int a, int b, bool content, std::wstring s = std::wstring())
	{
		Item it;
		it.kind = kind; it.r = r; it.a = a; it.b = b; it.content = content; it.s = std::move(s);
		items_.push_back(std::move(it));
	}
	std::wstring value_text(const SettingDef &d, double v) const
	{
		wchar_t buf[64];
		if (strcmp(d.key, "ground_slots") == 0)
			swprintf(buf, 64, L"%d · %d MB", int(v), int(std::lround(v * 1.5)));
		else if (d.flags & kPercent)
			swprintf(buf, 64, L"%d%%", int(std::lround(v * 100)));
		else if (d.flags & kHeight)
			swprintf(buf, 64, lang == Lang::zh ? L"%.1f 米" : L"%.1f m", v);
		else if (d.flags & kMetres)
			swprintf(buf, 64, lang == Lang::zh ? L"%.1f 公里" : L"%.1f km", v / 1000.0);
		else if (d.flags & kDegrees)
			swprintf(buf, 64, L"%d°", int(std::lround(v)));
		else if (d.flags & kTimes)
			swprintf(buf, 64, L"%.1f×", v);
		else
			swprintf(buf, 64, L"%.2f", v);
		return buf;
	}
	void layout(const Settings &s)
	{
		items_.clear();
		const int pad = px(kPad);
		// title: close button and the bar to move it by
		const int th = px(kTitleH);
		add(kClose, { w_ - px(38), px(5), w_ - px(8), th - px(5) }, 0, 0, false, L"✕");
		add(kTitle, { 0, 0, w_ - px(40), th }, 0, 0, false);
		// tabs, wrapped onto a second row if the language's names do not fit
		{
			std::vector<int> widths;
			int total = 0;
			for (int p = 0; p < kPanelPages; ++p)
			{
				widths.push_back(measure(widen(panel_text(kTxPage0 + p, lang)), f_tab_) + px(18));
				total += widths.back() + px(4);
			}
			const int avail = w_ - 2 * pad;
			tabs_rows_ = total > avail ? 2 : 1;
			int x = pad, y = th + px(4), row = 0;
			const int per_row = tabs_rows_ == 2 ? (kPanelPages + 1) / 2 : kPanelPages;
			for (int p = 0; p < kPanelPages; ++p)
			{
				if (p == per_row && row == 0)
				{
					row = 1; x = pad; y += px(kTabH);
				}
				int wdt = widths[size_t(p)];
				if (tabs_rows_ == 1)
					wdt += (avail - total) / kPanelPages; // spread out over the whole width
				add(kTab, { x, y, x + wdt, y + px(kTabH) - px(5) }, p, 0, false, widen(panel_text(kTxPage0 + p, lang)));
				x += wdt + px(4);
			}
		}
		if (page != kPanelPages - 1) // (the keys have nothing to put back)
			add(kReset, { w_ - px(180), h_ - px(kFootH) + px(4), w_ - px(10), h_ - px(4) }, 0, 0, false, widen(panel_text(kTxDefaults, lang)));
		// the page
		const int top = content_top();
		int y = top + px(4);
		const int cx = w_ - pad - px(kCtrlW) - px(8); // the controls' column
		const int lw = cx - pad - px(10);              // the labels' column
		const int lh = line_h(f_body_), hh = line_h(f_hint_);
		if (page == 0)
		{
			add(kLabel, { pad, y, w_ - pad, y + lh }, -1, 0, true, widen(panel_text(kTxPresets, lang)));
			y += lh + px(6);
			const int bw = (w_ - 2 * pad - px(4) * (kPresets - 1)) / kPresets;
			for (int p = 0; p < kPresets; ++p)
				add(kPreset, { pad + p * (bw + px(4)), y, pad + p * (bw + px(4)) + bw, y + px(26) }, p, 0, true, widen(preset_name(p, lang)));
			y += px(26) + px(6);
			add(kStats, { pad, y, w_ - pad, y + hh }, 0, 0, true);
			y += hh + px(2);
			if (!gpu_line.empty())
				for (const std::wstring &l : wrap(widen(gpu_line), f_hint_, w_ - 2 * pad))
				{
					add(kHint, { pad, y, w_ - pad, y + hh }, 0, 0, true, l);
					y += hh;
				}
			for (const std::wstring &l : wrap(widen(panel_text(kTxPresetHint, lang)), f_hint_, w_ - 2 * pad))
			{
				add(kHint, { pad, y, w_ - pad, y + hh }, 0, 0, true, l);
				y += hh;
			}
			y += px(8);
			add(kSep, { pad, y, w_ - pad, y + 1 }, 0, 0, true);
			y += px(4);
		}
		if (page == kStationPage && station_name.empty())
		{
			// (the station's own settings come after the settings for all stations)
		}
		if (page == kPanelPages - 1)
		{
			// the keys
			const int kw = px(160);
			for (const auto &kv : panel_keys(lang))
			{
				int yk = y + px(6), yy = y + px(6);
				for (const std::wstring &l : wrap(widen(kv.first), f_body_, kw))
				{
					add(kKeyName, { pad, yk, pad + kw, yk + lh }, 0, 0, true, l);
					yk += lh;
				}
				for (const std::wstring &l : wrap(widen(kv.second), f_body_, w_ - 2 * pad - kw - px(12)))
				{
					add(kKeyText, { pad + kw + px(12), yy, w_ - pad, yy + lh }, 0, 0, true, l);
					yy += lh;
				}
				y = std::max(yk, yy) + px(6);
				add(kSep, { pad, y, w_ - pad, y + 1 }, 0, 0, true);
				y += 1;
			}
		}
		else
		{
			const auto &defs = setting_defs();
			const uint8_t bit = uint8_t(1u << page);
			for (size_t i = 0; i < defs.size(); ++i)
			{
				const SettingDef &d = defs[i];
				if ((d.pages & bit) == 0 || ((d.flags & kStation) && station_name.empty()))
					continue;
				if ((d.flags & kStation) && strcmp(d.key, "this_station_base") == 0)
				{
					// the station's name over its own settings
					y += px(6);
					add(kSep, { pad, y, w_ - pad, y + 1 }, 0, 0, true);
					y += px(8);
					char buf[512];
					snprintf(buf, sizeof(buf), panel_text(kTxStationHere, lang), station_name.c_str());
					add(kLabel, { pad, y, w_ - pad, y + lh }, -2, 0, true, widen(buf));
					y += lh + px(2);
				}
				const double v = s.v[i];
				const int y0 = y + px(kRowGap) / 2;
				// the name (and the restart mark), the explanation under it
				std::wstring name = widen(d.name[int(lang)]);
				add(kLabel, { pad, y0, pad + lw, y0 + lh }, int(i), 0, true, name);
				int yl = y0 + lh;
				if (d.flags & kRestart)
				{
					add(kNoteText, { pad, yl, pad + lw, yl + hh }, int(i), 0, true, widen(panel_text(kTxRestart, lang)));
					yl += hh;
				}
				if (d.hint[0][0])
					for (const std::wstring &l : wrap(widen(d.hint[int(lang)]), f_hint_, lw))
					{
						add(kHint, { pad, yl, pad + lw, yl + hh }, int(i), 0, true, l);
						yl += hh;
					}
				// the control
				const int ch = px(24);
				int yc = y0 + (lh - ch) / 2;
				const int cw = px(kCtrlW);
				switch (d.kind)
				{
				case SetKind::toggle:
					add(kToggle, { cx, yc, cx + px(90), yc + ch }, int(i), 0, true);
					break;
				case SetKind::slider:
					add(kSlider, { cx, yc, cx + px(kSliderW), yc + ch }, int(i), 0, true, value_text(d, v));
					break;
				case SetKind::choice:
				case SetKind::pick:
				{
					const int n = choice_count(d);
					if (d.kind == SetKind::pick)
					{
						// what was found at run time (the shader packs): a list under the name, the whole
						// width of the panel, one row each, the one in use filled
						const int gap = px(3);
						int yr = yl + px(6);
						for (int c = 0; c < n; ++c, yr += ch + gap)
							add(kSeg, { pad, yr, w_ - pad, yr + ch }, int(i), c, true, widen(choice_label(d, lang, c)));
						yl = yr - gap;
					}
					else if (n <= 3)
					{
						const int bw = (cw - px(3) * (n - 1)) / n;
						for (int c = 0; c < n; ++c)
							add(kSeg, { cx + c * (bw + px(3)), yc, cx + c * (bw + px(3)) + bw, yc + ch }, int(i), c, true, widen(choice_label(d, lang, c)));
					}
					else
					{
						add(kStep, { cx, yc, cx + px(28), yc + ch }, int(i), -1, true, L"‹");
						add(kStep, { cx + cw - px(28), yc, cx + cw, yc + ch }, int(i), 1, true, L"›");
						add(kKeyText, { cx + px(30), yc, cx + cw - px(30), yc + ch }, int(i), 99, true, widen(choice_label(d, lang, choice_of(d, v))));
					}
					break;
				}
				case SetKind::date:
				case SetKind::zone:
				{
					const bool date = d.kind == SetKind::date;
					const bool autom = date ? v == 0 : v == kZoneAuto;
					add(date ? kAutoDate : kAutoZone, { cx, yc, cx + cw, yc + ch }, int(i), 0, true, widen(panel_text(date ? kTxComputerDate : kTxAuto, lang)));
					if (!autom)
					{
						yc += ch + px(6);
						wchar_t buf[64];
						if (date)
						{
							const int m = int(v) / 100, dd = int(v) % 100;
							if (lang == Lang::zh) swprintf(buf, 64, L"%d月%d日", m, dd);
							else swprintf(buf, 64, L"%ls %d", widen(month_name(m, lang)).c_str(), dd);
							add(kStep, { cx, yc, cx + px(28), yc + ch }, int(i), -100, true, L"«");
							add(kStep, { cx + px(31), yc, cx + px(59), yc + ch }, int(i), -1, true, L"‹");
							add(kStep, { cx + cw - px(59), yc, cx + cw - px(31), yc + ch }, int(i), 1, true, L"›");
							add(kStep, { cx + cw - px(28), yc, cx + cw, yc + ch }, int(i), 100, true, L"»");
							add(kKeyText, { cx + px(60), yc, cx + cw - px(60), yc + ch }, int(i), 99, true, buf);
						}
						else
						{
							const int half = int(std::lround(std::fabs(v) * 2.0));
							if (half % 2) swprintf(buf, 64, L"UTC%lc%d:30", v < 0 ? L'−' : L'+', half / 2);
							else swprintf(buf, 64, L"UTC%lc%d", v < 0 ? L'−' : L'+', half / 2);
							add(kStep, { cx, yc, cx + px(28), yc + ch }, int(i), -1, true, L"‹");
							add(kStep, { cx + cw - px(28), yc, cx + cw, yc + ch }, int(i), 1, true, L"›");
							add(kKeyText, { cx + px(30), yc, cx + cw - px(30), yc + ch }, int(i), 99, true, buf);
						}
					}
					yl = std::max(yl, yc + ch);
					break;
				}
				}
				y = std::max(yl, yc + ch) + px(kRowGap) / 2;
				add(kSep, { pad, y, w_ - pad, y + 1 }, 0, 0, true);
				y += 1;
			}
			if (page == kStationPage && station_name.empty())
			{
				y += px(8);
				for (const std::wstring &l : wrap(widen(panel_text(kTxNoStation, lang)), f_hint_, w_ - 2 * pad))
				{
					add(kHint, { pad, y, w_ - pad, y + hh }, 0, 0, true, l);
					y += hh;
				}
			}
		}
		content_h_ = y + px(10) - top;
		clamp_scroll();
	}
	// the item under a point of the panel (content items scrolled), -1 for none
	int hit(int x, int y) const
	{
		const int sc = int(scroll_[page]);
		const bool in_content = y >= content_top() && y < content_bottom();
		for (int i = int(items_.size()) - 1; i >= 0; --i)
		{
			const Item &it = items_[size_t(i)];
			switch (it.kind)
			{
			case kLabel: case kHint: case kKeyName: case kKeyText: case kStats: case kSep: case kNoteText:
				// a click on a toggle's name flips it too
				if (!(it.kind == kLabel && it.a >= 0 && setting_defs()[size_t(it.a)].kind == SetKind::toggle))
					continue;
				break;
			default:
				break;
			}
			if (it.content && !in_content)
				continue;
			const int yy = it.content ? y + sc : y;
			if (x >= it.r.left && x < it.r.right && yy >= it.r.top && yy < it.r.bottom)
				return i;
		}
		return -1;
	}
	// the item of setting `a`'s slider as the items are now, -1 if it has none (another page)
	int slider_of(int a) const
	{
		for (size_t i = 0; i < items_.size(); ++i)
			if (items_[i].kind == kSlider && items_[i].a == a)
				return int(i);
		return -1;
	}
	bool slide(Settings &s, int item, int x)
	{
		if (item < 0 || item >= int(items_.size()))
			return false;
		const Item &it = items_[size_t(item)];
		if (it.kind != kSlider || it.a < 0 || size_t(it.a) >= setting_defs().size())
			return false;
		const SettingDef &d = setting_defs()[size_t(it.a)];
		const int x0 = it.r.left + px(6), x1 = it.r.right - px(6);
		double t = double(x - x0) / double(std::max(1, x1 - x0));
		t = t < 0 ? 0 : (t > 1 ? 1 : t);
		double v = d.lo + t * (d.hi - d.lo);
		v = d.lo + std::round((v - d.lo) / d.step) * d.step;
		v = Settings::clamp_value(d, v);
		if (std::fabs(v - s.v[size_t(it.a)]) < 1e-9)
			return false;
		s.v[size_t(it.a)] = v;
		note_change(d);
		return true;
	}
	void note_change(const SettingDef &d)
	{
		if (d.flags & kRestart)
			restart_pending = true;
	}
	bool press(Settings &s, const Item &it, int x, const PanelEvent &e)
	{
		const auto &defs = setting_defs();
		switch (it.kind)
		{
		case kClose:
			open = false;
			return false;
		case kTitle:
			drag_ = kMoving;
			drag_x_ = e.x; drag_y_ = e.y;
			return false;
		case kTab:
			page = it.a;
			hover_ = -1;
			dirty = true;
			return false;
		case kPreset:
			apply_preset(s, it.a);
			return true;
		case kReset:
		{
			bool any = false;
			if (page == 0)
			{
				apply_preset(s, 1);
				any = true;
			}
			const uint8_t bit = uint8_t(1u << page);
			for (size_t i = 0; i < defs.size(); ++i)
				if ((defs[i].pages & bit) != 0 && s.v[i] != defs[i].def)
				{
					s.v[i] = defs[i].def;
					note_change(defs[i]);
					any = true;
				}
			return any;
		}
		case kLabel:
		case kToggle:
		{
			const SettingDef &d = defs[size_t(it.a)];
			s.v[size_t(it.a)] = s.v[size_t(it.a)] != 0 ? 0 : 1;
			note_change(d);
			return true;
		}
		case kSlider:
		{
			// the slider's setting, for the drag that follows (its item found again at each move)
			drag_setting_ = it.a;
			drag_ = kSliding;
			return slide(s, slider_of(drag_setting_), x);
		}
		case kSeg:
		{
			const SettingDef &d = defs[size_t(it.a)];
			const double v = d.kind == SetKind::pick ? double(it.b) : d.values[it.b];
			if (s.v[size_t(it.a)] == v)
				return false;
			s.v[size_t(it.a)] = v;
			note_change(d);
			return true;
		}
		case kStep:
		{
			const SettingDef &d = defs[size_t(it.a)];
			double &v = s.v[size_t(it.a)];
			if (d.kind == SetKind::choice)
			{
				const int n = choice_count(d);
				v = d.values[(choice_of(d, v) + it.b + n) % n];
			}
			else if (d.kind == SetKind::pick)
			{
				const int n = choice_count(d);
				v = double((choice_of(d, v) + it.b + n) % n);
			}
			else if (d.kind == SetKind::zone)
				v = std::max(-12.0, std::min(14.0, v + 0.5 * it.b));
			else if (d.kind == SetKind::date)
			{
				static const int days[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
				int m = int(v) / 100, dd = int(v) % 100;
				if (it.b == 100 || it.b == -100)
					m = (m - 1 + (it.b > 0 ? 1 : 11)) % 12 + 1;
				else
				{
					dd += it.b;
					if (dd < 1) { m = (m + 10) % 12 + 1; dd = days[m - 1]; }
					else if (dd > days[m - 1]) { m = m % 12 + 1; dd = 1; }
				}
				dd = std::min(dd, days[m - 1]);
				v = m * 100 + dd;
			}
			note_change(d);
			return true;
		}
		case kAutoDate:
		{
			double &v = s.v[size_t(it.a)];
			if (v == 0)
			{
				SYSTEMTIME st;
				GetLocalTime(&st);
				v = st.wMonth * 100 + st.wDay;
			}
			else
				v = 0;
			return true;
		}
		case kAutoZone:
		{
			double &v = s.v[size_t(it.a)];
			if (v == kZoneAuto)
			{
				// start from the computer's own zone
				TIME_ZONE_INFORMATION tz = {};
				const DWORD r = GetTimeZoneInformation(&tz);
				const long bias = tz.Bias + (r == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : 0);
				v = std::round(-double(bias) / 30.0) / 2.0;
			}
			else
				v = kZoneAuto;
			return true;
		}
		default:
			return false;
		}
	}
	void paint_item(HDC dc, const Settings &s, const Item &it, int sc)
	{
		RECT r = it.r;
		if (it.content)
		{
			r.top -= sc;
			r.bottom -= sc;
		}
		const bool hovered = it.code() == hover_ && drag_ == kNone;
		const auto &defs = setting_defs();
		switch (it.kind)
		{
		case kClose:
			fill(dc, r, hovered ? RGB(200, 80, 60) : kTitleBg);
			text(dc, r, it.s, f_body_, hovered ? kWhite : kInk, DT_CENTER);
			break;
		case kTitle:
			break;
		case kTab:
			button(dc, r, it.s, page == it.a, hovered, f_tab_);
			break;
		case kPreset:
			button(dc, r, it.s, preset_of(s) == it.a, hovered, f_body_);
			break;
		case kReset:
			button(dc, r, it.s, false, hovered, f_hint_);
			break;
		case kLabel:
		{
			std::wstring t = it.s;
			if (it.a < 0 && preset_of(s) < 0)
				t += L"   " + widen(panel_text(kTxCurrent, lang)) + L" " + widen(panel_text(kTxCustom, lang));
			text(dc, r, t, f_body_, kInk, DT_LEFT);
			break;
		}
		case kHint:
			text(dc, r, it.s, f_hint_, kGrey, DT_LEFT);
			break;
		case kNoteText:
			text(dc, r, it.s, f_hint_, kRed, DT_LEFT);
			break;
		case kKeyName:
			text(dc, r, it.s, f_body_, kInk, DT_LEFT);
			break;
		case kKeyText:
			text(dc, r, it.s, f_body_, kInk, it.b == 99 ? DT_CENTER : DT_LEFT);
			break;
		case kStats:
		{
			char buf[256];
			const double ms = frame_ms > 0.1 ? frame_ms : 0.1;
			snprintf(buf, sizeof(buf), panel_text(kTxFrame, lang), frame_ms, 1000.0 / ms, addon_ms);
			text(dc, r, buf, f_hint_, kGrey, DT_LEFT);
			break;
		}
		case kSep:
			fill(dc, r, kLine);
			break;
		case kToggle:
		case kAutoDate:
		case kAutoZone:
		{
			const double v = s.v[size_t(it.a)];
			const bool on = it.kind == kToggle ? v != 0 : (it.kind == kAutoDate ? v == 0 : v == kZoneAuto);
			const int b = px(17);
			RECT box = { r.left, (r.top + r.bottom - b) / 2, r.left + b, (r.top + r.bottom + b) / 2 };
			fill(dc, box, hovered ? RGB(255, 252, 236) : kWhite);
			frame(dc, box, RGB(60, 60, 60), std::max(1, px(1)));
			if (on)
			{
				HPEN pen = CreatePen(PS_SOLID, std::max(2, px(2)), kInk);
				HGDIOBJ old = SelectObject(dc, pen);
				const int m = px(4);
				MoveToEx(dc, box.left + m, box.top + m, nullptr); LineTo(dc, box.right - m, box.bottom - m);
				MoveToEx(dc, box.right - m - 1, box.top + m, nullptr); LineTo(dc, box.left + m - 1, box.bottom - m);
				SelectObject(dc, old);
				DeleteObject(pen);
			}
			const std::wstring label = it.kind == kToggle ? widen(panel_text(on ? kTxOn : kTxOff, lang)) : it.s;
			text(dc, { box.right + px(8), r.top, r.right, r.bottom }, label, f_body_, kInk, DT_LEFT);
			break;
		}
		case kSlider:
		{
			const SettingDef &d = defs[size_t(it.a)];
			const double v = s.v[size_t(it.a)];
			const int x0 = r.left + px(6), x1 = r.right - px(6), cy = (r.top + r.bottom) / 2;
			const double t = (v - d.lo) / std::max(1e-9, d.hi - d.lo);
			const int kx = x0 + int(std::lround(t * double(x1 - x0)));
			fill(dc, { x0, cy - px(2), x1, cy + px(2) }, kTrack);
			fill(dc, { x0, cy - px(2), kx, cy + px(2) }, kGold);
			const RECT knob = { kx - px(6), cy - px(10), kx + px(6), cy + px(10) };
			fill(dc, knob, hovered || drag_ == kSliding ? kYellowHover : kYellow);
			frame(dc, knob, kButtonEdge, std::max(1, px(1)));
			text(dc, { r.right + px(4), r.top, r.right + px(kCtrlW - kSliderW), r.bottom }, it.s, f_body_, kInk, DT_RIGHT);
			break;
		}
		case kSeg:
		{
			const SettingDef &sd = defs[size_t(it.a)];
			const bool on = sd.kind == SetKind::pick ? choice_of(sd, s.v[size_t(it.a)]) == it.b : std::fabs(sd.values[it.b] - s.v[size_t(it.a)]) < 1e-9;
			if (sd.kind == SetKind::pick)
			{
				// a row of a list: its name from the left
				fill(dc, r, on ? kGold : (hovered ? kYellowHover : kYellow));
				frame(dc, r, kButtonEdge, std::max(1, px(1)));
				text(dc, { r.left + px(10), r.top, r.right - px(8), r.bottom }, it.s, f_hint_, kInk, DT_LEFT);
			}
			else
				button(dc, r, it.s, on, hovered, f_hint_);
			break;
		}
		case kStep:
			button(dc, r, it.s, false, hovered, f_body_);
			break;
		}
	}
};
} // namespace n3d
