// Where the mods are on the disk, and what their files look like from outside (stock_reload.h,
// StockSeen): the game's own trains (resources\trains), each Workshop item
// (steamapps\workshop\content\<the game's id>\<item>, beside steamapps\common\<the game>) and each
// of the player's own mods (<Saved Games>\Weird and Wry\NIMBY Rails\mods\<mod>). A mod's list is its
// mod.txt, its models are in its nimby3d folder. One look goes through the folders and asks of each
// mod's list its size and time, and of its nimby3d folder its files' names, sizes and times: two
// calls a mod, nothing opened or read, so that looking every two seconds costs nothing to speak of
// with hundreds of items subscribed (tests/test_reload.cpp times it). Every mod is asked every
// time: the time a mod's own folder was last written, which going through the folder above it would
// tell of all of them at once, is no short cut - the disk brings that up to date only when the
// folder is next opened, not when a file is made in it. Windows only.
#pragma once

#include <windows.h>

#include <string>
#include <unordered_set>
#include <vector>

#include "stock_reload.h"

namespace n3d
{
constexpr wchar_t kWorkshopOfGame[] = L"\\..\\..\\workshop\\content\\1134710\\"; // from the game's folder

struct ModPlace
{
	std::string mod;   // its folder's name as UTF-8 (a Workshop item's number); empty: the game's own
	uint8_t where = 0; // 0 the game, 1 the Workshop, 2 local
	std::wstring list; // its mod.txt (empty: its path is longer than a path may be)
	std::wstring pack; // its nimby3d folder, a backslash at its end
};
struct ModPlaces
{
	std::vector<ModPlace> mods;       // in the order they are read: the game, the Workshop's, the local ones
	std::vector<std::string> doubles; // local folders with the name of a Workshop item: one name, one mod, so not read
	int failed = 0;                   // folders that could not be gone through (the memory ran out over one)
	int workshop = 0, local = 0;      // how many of each
};

// A folder's name as UTF-8, empty if it cannot be had. (Into MAX_PATH bytes, unchecked, a name of
// 87 Chinese characters - three bytes each - did not fit: nothing ended it, and what was read as the
// mod's name ran on past the buffer.)
inline std::string utf8_name(const wchar_t *name)
{
	char buf[MAX_PATH * 4];
	const int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, buf, int(sizeof(buf)), nullptr, nullptr);
	return n > 1 ? std::string(buf, size_t(n) - 1) : std::string();
}

// The mods there are now. `game`: the game's folder; `local_dir`: the player's own mods' (empty: none).
// A mod is known by its folder's name; one name, one mod. (A local folder with the name of a Workshop
// item - a copy of it, to be worked on - was read as that item a second time: every unit twice, none of
// them to be told from its double, and no car of either drawn as what it is.) Whatever goes wrong over
// one folder (the memory running out over its name or its paths) leaves that one out: `failed`.
inline ModPlaces find_mods(const std::wstring &game, const std::wstring &local_dir)
{
	ModPlaces out;
	// (a path too long for the game's own calls is not read as whatever a cut path would name)
	const auto fits = [](const std::wstring &path) { return path.size() < MAX_PATH; };
	try
	{
		ModPlace own;
		own.list = game + L"\\resources\\trains\\mod.txt";
		if (!fits(own.list))
			own.list.clear();
		// models for the game's own trains: resources\trains\nimby3d\manifest.json, its source "builtin"
		own.pack = game + L"\\resources\\trains\\nimby3d\\";
		out.mods.push_back(std::move(own));
	}
	catch (...)
	{
		++out.failed;
	}
	std::unordered_set<std::string> names;
	{
		WIN32_FIND_DATAW fd;
		const std::wstring root = game + kWorkshopOfGame;
		HANDLE h = fits(root + L"*") ? FindFirstFileExW((root + L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH) : INVALID_HANDLE_VALUE;
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || fd.cFileName[0] == L'.')
					continue;
				try
				{
					ModPlace m;
					m.mod = utf8_name(fd.cFileName);
					m.where = 1;
					m.list = root + fd.cFileName + L"\\mod.txt";
					if (m.mod.empty() || !fits(m.list))
						continue;
					m.pack = root + fd.cFileName + L"\\nimby3d\\";
					names.insert(m.mod);
					out.mods.push_back(std::move(m));
					++out.workshop;
				}
				catch (...)
				{
					++out.failed;
				}
			} while (FindNextFileW(h, &fd));
			FindClose(h);
		}
	}
	if (!local_dir.empty())
	{
		WIN32_FIND_DATAW fd;
		HANDLE h = fits(local_dir + L"\\*") ? FindFirstFileExW((local_dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH) : INVALID_HANDLE_VALUE;
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
					continue;
				try
				{
					// (a folder is a mod when it has a list)
					ModPlace m;
					m.where = 2;
					m.list = local_dir + L"\\" + fd.cFileName + L"\\mod.txt";
					if (!fits(m.list) || GetFileAttributesW(m.list.c_str()) == INVALID_FILE_ATTRIBUTES)
						continue;
					m.mod = utf8_name(fd.cFileName);
					if (m.mod.empty())
						continue;
					if (!names.insert(m.mod).second)
					{
						out.doubles.push_back(m.mod);
						continue;
					}
					m.pack = local_dir + L"\\" + fd.cFileName + L"\\nimby3d\\";
					out.mods.push_back(std::move(m));
					++out.local;
				}
				catch (...)
				{
					++out.failed;
				}
			} while (FindNextFileW(h, &fd));
			FindClose(h);
		}
	}
	return out;
}

// A file's size and the time it was written as one number; 0 if it is not there (or is a folder).
inline uint64_t file_seen(const std::wstring &path, uint64_t *bytes = nullptr)
{
	WIN32_FILE_ATTRIBUTE_DATA fa = {};
	if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
		return 0;
	const uint64_t size = (uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
	const uint64_t time = (uint64_t(fa.ftLastWriteTime.dwHighDateTime) << 32) | fa.ftLastWriteTime.dwLowDateTime;
	if (bytes != nullptr)
		*bytes = size;
	const uint64_t h = seen_mix(seen_mix(kSeenStart, size), time);
	return h != 0 ? h : 1;
}

// The files of a folder (`folder`: a backslash at its end; not those of folders in it) as one number:
// their names, sizes and the times they were written, in whatever order the disk gives them; 0 if the
// folder is not there or holds no file. `manifest`: whether one of them is manifest.json.
inline uint64_t folder_seen(const std::wstring &folder, bool &manifest)
{
	manifest = false;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileExW((folder + L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	uint64_t sum = 0, files = 0, entries = 0;
	do
	{
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
			continue;
		uint64_t e = kSeenStart;
		for (const wchar_t *c = fd.cFileName; *c != 0; ++c)
			e = seen_mix(e, uint64_t(*c));
		e = seen_mix(e, (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
		e = seen_mix(e, (uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime);
		sum += e; // (added up: the order the disk gives them in does not matter)
		manifest = manifest || _wcsicmp(fd.cFileName, L"manifest.json") == 0;
		++files;
		// (a folder of more files than any pack has: the first of them are what is watched)
	} while (++entries < 65536 && FindNextFileW(h, &fd));
	FindClose(h);
	if (files == 0)
		return 0;
	const uint64_t out = seen_mix(seen_mix(kSeenStart, sum), files);
	return out != 0 ? out : 1;
}

// One look at the mods `places` names and at nimby3d_vehicles.txt (`borrow_list`: its path).
inline StockSeen look_at_mods(const ModPlaces &places, const std::wstring &borrow_list)
{
	StockSeen seen;
	seen.mods.reserve(places.mods.size());
	for (const ModPlace &p : places.mods)
	{
		ModSeen m;
		m.mod = p.mod;
		m.where = p.where;
		m.list_sig = file_seen(p.list, &m.list_bytes);
		m.list = m.list_sig != 0;
		m.pack_sig = folder_seen(p.pack, m.manifest);
		seen.mods.push_back(std::move(m));
	}
	seen.other_sig = file_seen(borrow_list);
	for (const std::string &name : places.doubles)
		seen.doubles_sig += seen_mix(kSeenStart, name); // (added up: in whatever order the disk gives them)
	return seen;
}
} // namespace n3d
