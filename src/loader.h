// A background thread that reads tiles out of the game's map archives and prepares them:
// elevation tiles as arrays of heights, vector tiles as building meshes and street lamps.
// The render thread says every frame which tiles it wants; the most recently wanted and the
// ones nearest the view centre are done first, and requests nobody repeats are forgotten.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <exception>
#include <new>
#include <string>
#include <unordered_set>

#include "buildings.h"
#include "camera_core.h"

namespace n3d
{
struct TileId
{
	uint8_t kind = 0;   // 0 elevation, 1 buildings and lamps
	uint8_t z = 0;
	uint8_t detail = 0; // buildings: 0 all, 1 only the taller ones
	uint32_t x = 0, y = 0;
	uint64_t key() const { return (uint64_t(kind) << 62) | (uint64_t(z) << 56) | (uint64_t(x & 0xfffffff) << 28) | uint64_t(y & 0xfffffff); }
};

struct TileResult
{
	TileId id;
	int status = -1; // 1 loaded, 0 the archive has no such tile, -1 failed
	std::shared_ptr<std::vector<uint16_t>> heights;
	int px = 0;
	std::shared_ptr<TileMesh> mesh;
	double ms = 0;
	const void *rails = nullptr; // the railway it was read with (its buildings made room for it)
	std::string note;            // why it failed, when that was more than the archive having no such tile
};

const double kFarMinHeight = 12.0; // metres: what "only the taller ones" means

class TileLoader
{
public:
	std::atomic<int> loaded_dem{ 0 }, loaded_osm{ 0 }, failed{ 0 }, absent{ 0 };
	std::atomic<bool> has_dem{ false }, has_osm{ false };
	std::atomic<int> total_ms{ 0 };
	// of that: the buildings, the roads, and reading the roads of the tiles around
	static inline std::atomic<int> buildings_ms{ 0 }, roads_ms{ 0 }, around_ms{ 0 };

	bool running() const { return threads_[0] != nullptr; }

	bool start(const std::wstring &maps_dir)
	{
		if (threads_[0] != nullptr)
			return true;
		dir_ = maps_dir;
		InitializeSRWLock(&lock_);
		InitializeConditionVariable(&cv_);
		quit_ = false;
		// two readers: a tile's roads are worked out with the tiles around it (phase four), which
		// takes about twice as long as a tile alone did
		for (HANDLE &t : threads_)
			t = CreateThread(nullptr, 0, &TileLoader::entry, this, 0, nullptr);
		return threads_[0] != nullptr;
	}

	// Blocks until the thread has ended. Not to be called from DllMain.
	void stop()
	{
		if (threads_[0] == nullptr)
			return;
		AcquireSRWLockExclusive(&lock_);
		quit_ = true;
		ReleaseSRWLockExclusive(&lock_);
		WakeAllConditionVariable(&cv_);
		for (HANDLE &t : threads_)
			if (t != nullptr)
			{
				WaitForSingleObject(t, 5000);
				CloseHandle(t);
				t = nullptr;
			}
	}

	void set_frame(uint32_t frame) { frame_.store(frame); }

	// The player's railway on the ground, for the roads of the tiles read from now on to cross it.
	void set_rails(std::shared_ptr<const RailIndex> rails)
	{
		AcquireSRWLockExclusive(&lock_);
		rails_ = std::move(rails);
		ReleaseSRWLockExclusive(&lock_);
	}

	// `rank`: smaller is done sooner among tiles wanted in the same frame.
	void want(const TileId &id, uint32_t frame, float rank)
	{
		const uint64_t k = id.key();
		AcquireSRWLockExclusive(&lock_);
		if (busy_.count(k) == 0)
		{
			Pending &p = pending_[k];
			p.id = id;
			p.frame = frame;
			p.rank = rank;
		}
		ReleaseSRWLockExclusive(&lock_);
		WakeConditionVariable(&cv_);
	}

	bool poll(TileResult &out)
	{
		bool got = false;
		AcquireSRWLockExclusive(&lock_);
		if (!done_.empty())
		{
			out = std::move(done_.front());
			done_.pop_front();
			got = true;
		}
		ReleaseSRWLockExclusive(&lock_);
		return got;
	}

	size_t waiting()
	{
		AcquireSRWLockShared(&lock_);
		const size_t n = pending_.size();
		ReleaseSRWLockShared(&lock_);
		return n;
	}

	// nothing asked for, nothing being read, nothing waiting to be taken
	bool idle()
	{
		AcquireSRWLockShared(&lock_);
		const bool r = pending_.empty() && busy_.empty() && done_.empty();
		ReleaseSRWLockShared(&lock_);
		return r;
	}

	// The roads of a tile (its transportation layer alone), decoded once and kept a while on this
	// thread: each tile is a neighbour of eight. Null where the archive has no tile.
	static std::shared_ptr<const std::vector<VtLayer>> roads_of(PmReader &osm, uint32_t z, uint32_t x, uint32_t y)
	{
		thread_local std::unordered_map<uint64_t, std::shared_ptr<const std::vector<VtLayer>>> kept;
		thread_local std::deque<uint64_t> order;
		const uint64_t k = (uint64_t(z) << 56) | (uint64_t(x) << 28) | uint64_t(y);
		const auto it = kept.find(k);
		if (it != kept.end())
			return it->second;
		std::shared_ptr<const std::vector<VtLayer>> r;
		std::vector<uint8_t> bytes;
		auto layers = std::make_shared<std::vector<VtLayer>>();
		const char *wanted[] = { "transportation" };
		if (osm.tile(z, x, y, bytes) == 1 && mlt_decode(bytes.data(), bytes.size(), wanted, 1, *layers))
			r = layers;
		kept[k] = r;
		order.push_back(k);
		while (order.size() > 48)
		{
			kept.erase(order.front());
			order.pop_front();
		}
		return r;
	}

	// One tile, start to finish, on the calling thread (what the worker does; also for tests).
	static void load(PmReader &dem, PmReader &osm, const TileId &id, TileResult &r, const RailIndex *rails = nullptr)
	{
		r = TileResult();
		r.id = id;
		r.rails = rails;
		std::vector<uint8_t> bytes;
		if (id.kind == 0)
		{
			r.status = dem.tile(id.z, id.x, id.y, bytes);
			if (r.status != 1)
				return;
			auto h = std::make_shared<std::vector<uint16_t>>();
			int w = 0, hgt = 0;
			if (!decode_png_gray16(bytes.data(), bytes.size(), *h, w, hgt) || w != hgt)
			{
				r.status = -1;
				return;
			}
			r.px = w;
			r.heights = h;
			return;
		}
		r.status = osm.tile(id.z, id.x, id.y, bytes);
		if (r.status != 1)
			return;
		std::vector<VtLayer> layers;
		const char *wanted[] = { "building", "transportation", "landuse", "water", "poi" };
		if (!mlt_decode(bytes.data(), bytes.size(), wanted, id.detail == 0 ? 5 : 3, layers))
		{
			r.status = -1;
			return;
		}
		// real metres per tile unit at the tile's middle latitude
		const double n = double(uint64_t(1) << id.z);
		const double yc = kWorld * 0.5 - (double(id.y) + 0.5) / n * kWorld;
		const double lat = 2.0 * std::atan(std::exp(yc / 6378137.0)) - 1.5707963267948966;
		const double metres_per_unit = kWorld / n / 4096.0 * std::cos(lat);
		auto mesh = std::make_shared<TileMesh>();
		const auto ms_since = [](const std::chrono::steady_clock::time_point &t) { return int(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count() + 0.5); };
		auto t_b = std::chrono::steady_clock::now();
		build_tile_mesh(layers, metres_per_unit, id.detail ? kFarMinHeight : 0.0, *mesh, id.x, id.y, nullptr, rails);
		buildings_ms += ms_since(t_b);
		if (id.detail == 0)
		{
			const auto t_a = std::chrono::steady_clock::now();
			// the roads of the tiles around, for the network's heights (roads.h, RoadsAround)
			std::array<std::shared_ptr<const std::vector<VtLayer>>, 9> keep;
			RoadsAround around{};
			const int64_t side = int64_t(1) << id.z;
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx)
				{
					const int64_t x = int64_t(id.x) + dx, y = int64_t(id.y) + dy;
					if ((dx == 0 && dy == 0) || x < 0 || y < 0 || x >= side || y >= side)
						continue;
					keep[size_t((dy + 1) * 3 + (dx + 1))] = roads_of(osm, id.z, uint32_t(x), uint32_t(y));
					around[size_t((dy + 1) * 3 + (dx + 1))] = keep[size_t((dy + 1) * 3 + (dx + 1))].get();
				}
			around_ms += ms_since(t_a);
			const auto t_r = std::chrono::steady_clock::now();
			build_tile_roads(layers, metres_per_unit, mesh->roads, rails, id.x, id.y, &around);
			roads_ms += ms_since(t_r);
			build_tile_boats(layers, metres_per_unit, id.x, id.y, mesh->boats);
		}
		r.mesh = mesh;
	}

private:
	struct Pending { TileId id; uint32_t frame = 0; float rank = 0; };
	std::wstring dir_;
	std::array<HANDLE, 2> threads_{ { nullptr, nullptr } };
	SRWLOCK lock_ = SRWLOCK_INIT;
	CONDITION_VARIABLE cv_ = CONDITION_VARIABLE_INIT;
	bool quit_ = false;
	std::unordered_set<uint64_t> busy_; // the tiles being read now
	std::unordered_map<uint64_t, Pending> pending_;
	std::deque<TileResult> done_;
	std::shared_ptr<const RailIndex> rails_;
	std::atomic<uint32_t> frame_{ 0 };

	// The lock held for a scope: let go however the scope is left (an exception too, or the render
	// thread would wait on it for ever).
	struct Exclusive
	{
		SRWLOCK &l;
		explicit Exclusive(SRWLOCK &lock) : l(lock) { AcquireSRWLockExclusive(&l); }
		~Exclusive() { ReleaseSRWLockExclusive(&l); }
		Exclusive(const Exclusive &) = delete;
		Exclusive &operator=(const Exclusive &) = delete;
	};

	// Nothing may leave a thread's function: an exception there ends the game.
	static DWORD WINAPI entry(void *self)
	{
		try
		{
			static_cast<TileLoader *>(self)->run();
		}
		catch (...)
		{
		}
		return 0;
	}

	// One tile read on this thread: a tile that cannot be read (a std::bad_alloc or a length_error
	// from a corrupt one, say) fails alone, with why.
	static void load_safely(PmReader &dem, PmReader &osm, const TileId &id, TileResult &r, const RailIndex *rails)
	{
		const char *why = nullptr;
		try
		{
			load(dem, osm, id, r, rails);
			return;
		}
		catch (const std::bad_alloc &)
		{
			why = "out of memory reading it";
		}
		catch (const std::exception &)
		{
			why = "its data could not be read";
		}
		catch (...)
		{
			why = "it could not be read";
		}
		r = TileResult(); // (what it held is let go)
		r.id = id;
		r.rails = rails;
		r.status = -1;
		try
		{
			r.note = why;
		}
		catch (...)
		{
		}
	}

	void run()
	{
		PmReader dem, osm;
		try
		{
			has_dem = dem.open((dir_ + L"\\dem400.pmtiles").c_str());
		}
		catch (...)
		{
			dem.close();
			has_dem = false;
		}
		try
		{
			has_osm = osm.open((dir_ + L"\\osm400.pmtiles").c_str());
		}
		catch (...)
		{
			osm.close();
			has_osm = false;
		}
		for (;;)
		{
			TileId id;
			std::shared_ptr<const RailIndex> rails;
			{
				Exclusive hold(lock_);
				for (;;)
				{
					if (quit_)
						return;
					// forget what nobody has asked for lately, then take the freshest, nearest request
					const uint32_t now = frame_.load();
					const Pending *best = nullptr;
					for (auto it = pending_.begin(); it != pending_.end();)
					{
						if (now > it->second.frame + 120)
						{
							it = pending_.erase(it);
							continue;
						}
						if (best == nullptr || it->second.frame > best->frame || (it->second.frame == best->frame && it->second.rank < best->rank))
							best = &it->second;
						++it;
					}
					if (best != nullptr && done_.size() < 64)
					{
						id = best->id;
						busy_.insert(id.key());
						pending_.erase(id.key());
						rails = rails_;
						break;
					}
					SleepConditionVariableSRW(&cv_, &lock_, 50, 0);
				}
			}

			LARGE_INTEGER t0, t1, f;
			QueryPerformanceCounter(&t0);
			TileResult r;
			if ((id.kind == 0 && !has_dem) || (id.kind == 1 && !has_osm))
			{
				r.id = id;
				r.status = -1;
			}
			else
				load_safely(dem, osm, id, r, rails.get());
			QueryPerformanceCounter(&t1);
			QueryPerformanceFrequency(&f);
			r.ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
			total_ms += int(r.ms + 0.5);
			if (r.status == 1)
				++(id.kind == 0 ? loaded_dem : loaded_osm);
			else if (r.status == 0)
				++absent;
			else
				++failed;

			Exclusive hold(lock_);
			busy_.erase(id.key());
			// (no room for the result: the tile is asked for again, and read again)
			try
			{
				done_.push_back(std::move(r));
			}
			catch (...)
			{
			}
		}
	}
};
} // namespace n3d
