// The sounds of the 3D view, made as they play (nothing recorded, nothing to load): trains
// (the rumble of the wheels, the click of every axle over a rail joint, the whine of the motors,
// brakes squealing as a train stops, the chime of the doors), road traffic (the hiss of the
// streets around and the engines of the nearest cars and buses), and the place itself (the hum
// of a city, wind that rises with height and weather, rain, water lapping, birds by day and
// crickets on warm nights where there is vegetation).
//
// Pure C++ so it can be tested offline. The render thread fills a SoundScene every frame with
// what is near the listener (distances in real metres, left-right from -1 to 1); the audio
// thread hands it to the mixer and asks it for samples. Every source follows the scene smoothly
// (its loudness, place and speed glide), so a frame that comes late is not heard.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace n3d
{
constexpr int kSoundRate = 44100;

struct SoundCar { uint32_t id = 0; float dist = 1e4f, pan = 0, speed = 0; uint8_t kind = 0; }; // a road vehicle: 0 car, 1 van, 2 bus, 3 lorry
struct SoundRail { uint32_t id = 0; float dist = 1e4f, pan = 0, speed = 0, length = 20; bool motor = false; }; // a car of a train
struct SoundEvent { uint8_t kind = 0; float dist = 0, pan = 0; }; // 0: a train's doors chime

struct SoundScene
{
	float master = 0;          // 0..1: everything (the add-on fades it in and out)
	float traffic = 0;         // the streets around: 0 none .. 1 a busy city's roar
	float traffic_pan = 0;
	SoundCar cars[6];
	int n_cars = 0;
	SoundRail rail[16];
	int n_rail = 0;
	float city = 0;            // how built up the place is, 0..1
	float veg = 0;             // how much vegetation, 0..1
	float water = 0;           // how much water, 0..1
	float wind = 0;            // 0..1
	float rain = 0;            // 0..1
	float day = 1;             // daylight 0..1
	float warm = 1;            // how warm the season is, 0..1 (crickets)
	SoundEvent events[4];
	int n_events = 0;
	uint32_t serial = 0;       // counts up with every new scene (events are taken once)
};

namespace snd
{
inline float equal_l(float pan) { return std::cos((std::clamp(pan, -1.f, 1.f) + 1.f) * 0.785398f); }
inline float equal_r(float pan) { return std::sin((std::clamp(pan, -1.f, 1.f) + 1.f) * 0.785398f); }
// loudness at a distance: the inverse distance law from `ref` metres, never louder than at `ref`
inline float at_distance(float d, float ref) { return ref / std::max(d, ref); }
// a one-pole low-pass's coefficient for a cut-off in Hz
inline float lp_coef(float hz) { return 1.f - std::exp(-6.2831853f * std::min(hz, 18000.f) / float(kSoundRate)); }
struct OnePole { float y = 0; float lp(float x, float a) { y += a * (x - y); return y; } };
// a resonant band-pass (state-variable filter)
struct Svf
{
	float lo = 0, band = 0;
	float run(float x, float f, float q)
	{
		lo += f * band;
		const float hi = x - lo - q * band;
		band += f * hi;
		return band;
	}
};
inline float svf_f(float hz) { return 2.f * std::sin(3.14159265f * std::min(hz, 8000.f) / float(kSoundRate)); }
} // namespace snd

class SoundMixer
{
public:
	SoundMixer() { seed_ = 0x1234567u; }

	// The latest scene (from the render thread, through the add-on's lock).
	void take(const SoundScene &s)
	{
		if (s.serial != last_serial_)
		{
			for (int i = 0; i < s.n_events && n_pending_ < 8; ++i)
				pending_[n_pending_++] = s.events[i];
			last_serial_ = s.serial;
		}
		scene_ = s;
		if (first_)
		{
			// the first scene is where everything starts, not where it glides from
			first_ = false;
			master_ = 0; traffic_ = s.traffic; traffic_pan_ = s.traffic_pan; city_ = s.city; veg_ = s.veg; water_ = s.water;
			wind_ = s.wind; rain_ = s.rain; day_ = s.day; warm_ = s.warm;
		}
	}

	// `frames` stereo frames, interleaved left, right, into `out` (-1..1).
	void render(float *out, int frames)
	{
		const float dt = float(frames) / float(kSoundRate);
		const float k = 1.f - std::exp(-dt / 0.25f); // a quarter of a second to follow the scene
		glide(master_, scene_.master, k);
		glide(traffic_, scene_.traffic, k); glide(traffic_pan_, scene_.traffic_pan, k);
		glide(city_, scene_.city, k); glide(veg_, scene_.veg, k); glide(water_, scene_.water, k);
		glide(wind_, scene_.wind, k); glide(rain_, scene_.rain, k); glide(day_, scene_.day, k); glide(warm_, scene_.warm, k);
		update_rail(dt);
		update_cars(dt);
		start_events();
		const float a_traffic = snd::lp_coef(900.f), a_city = snd::lp_coef(220.f), a_water = snd::lp_coef(420.f), a_rumble = snd::lp_coef(180.f), a_rain = snd::lp_coef(2500.f);
		// the shared beds: their levels this buffer, and how they lie left and right
		const float t_l = traffic_ * 0.30f * snd::equal_l(traffic_pan_ * 0.5f), t_r = traffic_ * 0.30f * snd::equal_r(traffic_pan_ * 0.5f);
		float roll_l = 0, roll_r = 0, tyre_l = 0, tyre_r = 0;
		for (auto &kv : rail_)
		{
			const RailVoice &v = kv.second;
			const float g = v.gain * std::min(1.f, v.speed / 12.f) * 0.55f;
			roll_l += g * v.pl; roll_r += g * v.pr;
		}
		for (auto &kv : cars_)
		{
			const CarVoice &v = kv.second;
			const float g = v.gain * std::min(1.f, v.speed / 14.f) * (v.kind >= 2 ? 0.30f : 0.20f);
			tyre_l += g * v.pl; tyre_r += g * v.pr;
		}
		for (int f = 0; f < frames; ++f)
		{
			const float w = white(), pk = pink(w), br = brown(w);
			float l = 0, r = 0;
			// the streets around
			const float tr = traffic_lp_.lp(pk, a_traffic) * (0.75f + 0.25f * slow(lfo_t_, 0.11f));
			l += tr * t_l; r += tr * t_r;
			// tyres of the nearest vehicles
			const float ty = tyre_bp_.run(pk, snd::svf_f(1400.f), 1.2f);
			l += ty * tyre_l; r += ty * tyre_r;
			// the city's hum
			const float ch = city_lp_.lp(br, a_city) * city_ * 0.35f * (1.f - 0.5f * wind_);
			l += ch; r += ch;
			// trains rolling
			const float ru = rumble_lp_.lp(br, a_rumble) * 1.6f + 0.25f * rumble_bp_.run(w, snd::svf_f(420.f), 1.5f);
			l += ru * roll_l; r += ru * roll_r;
			// wind: a band of noise that sweeps with the gusts, a little whistle on top
			const float gust = 0.55f + 0.45f * slow(lfo_w_, 0.07f);
			const float wb = wind_bp_.run(w, snd::svf_f(260.f + 420.f * gust), 0.9f) * wind_ * gust * 0.16f;
			l += wb * (0.85f + 0.15f * slow(lfo_wp_, 0.05f)); r += wb * (0.85f - 0.15f * slow(lfo_wp_, 0.05f));
			// rain: the hiss and the drops
			if (rain_ > 0.01f)
			{
				const float hiss = (w - rain_lp_.lp(w, a_rain)) * rain_ * 0.10f;
				l += hiss; r += hiss * 0.95f;
				if (rand01() < rain_ * 0.004f)
					drop_ = std::max(drop_, 0.25f * rain_ * (0.4f + 0.6f * rand01())), drop_pan_ = rand01() * 2.f - 1.f;
			}
			if (drop_ > 1e-4f)
			{
				const float d = drop_bp_.run(w * drop_, snd::svf_f(3200.f), 0.6f);
				l += d * snd::equal_l(drop_pan_); r += d * snd::equal_r(drop_pan_);
				drop_ *= 0.995f;
			}
			// water lapping
			if (water_ > 0.01f)
			{
				const float lap = water_lp_.lp(br, a_water) * water_ * 0.45f * (0.5f + 0.5f * std::max(0.f, slow(lfo_s_, 0.16f)));
				l += lap; r += lap * 0.9f;
			}
			// the trains' own voices: axles over the joints, motors, brakes
			for (auto &kv : rail_)
				kv.second.sample(w, l, r, *this);
			// engines of the nearest vehicles
			for (auto &kv : cars_)
				kv.second.sample(l, r);
			// birds and crickets
			nature(l, r);
			// chimes
			for (Chime &c : chimes_)
				c.sample(l, r);
			l *= master_; r *= master_;
			// a soft limit: nothing harsh when everything sounds at once
			out[f * 2] = std::tanh(l * 1.3f) / 1.3f;
			out[f * 2 + 1] = std::tanh(r * 1.3f) / 1.3f;
		}
	}

	int voices() const { return int(rail_.size() + cars_.size()); }
	int clicks = 0;     // axle clicks started (for tests and the log)
	int chirps = 0;     // birds' notes started
	int chimes_played = 0;

private:
	struct RailVoice
	{
		float gain = 0, pl = 0.7f, pr = 0.7f, speed = 0, prev_speed = 0, decel = 0, length = 20;
		float target_gain = 0, target_pan = 0, target_speed = 0, pan = 0, dist = 1e4f;
		bool motor = false, seen = true;
		double s = 0;               // metres it has run (for the joints)
		float click = 0, thump = 0; // what an axle's knock has left ringing
		snd::Svf click_bp;
		snd::OnePole thump_lp, air;
		float clack_hz = 1600;
		double motor_phase = 0, squeal_phase = 0;
		float squeal_hz = 3000;
		void sample(float w, float &l, float &r, SoundMixer &m)
		{
			// The joints are 25 m apart; each car's four axles cross them in turn (two by two at its
			// bogies). A knock: a sharp band of noise and a dull thump.
			const double step = double(speed) / kSoundRate;
			const double s0 = s, s1 = s + step;
			s = s1;
			if (speed > 0.5f && gain > 1e-3f)
			{
				const float b = length * 0.36f;
				const float offs[4] = { -b - 1.25f, -b + 1.25f, b - 1.25f, b + 1.25f };
				for (float o : offs)
					if (std::floor((s0 + o) / 25.0) != std::floor((s1 + o) / 25.0))
					{
						const float a = std::min(1.f, speed / 9.f);
						click += a;
						thump += a;
						++m.clicks;
					}
			}
			const float knock = click_bp.run(w * click, snd::svf_f(clack_hz), 0.35f) * 0.9f + thump_lp.lp(thump * (w > 0 ? 1.f : -1.f), snd::lp_coef(110.f)) * 1.4f;
			click *= 0.9965f; // ~6 ms
			thump *= 0.9985f;
			float v = knock;
			// the motors' whine, rising with the speed (only cars that have motors)
			if (motor && speed > 0.3f)
			{
				const float f = 70.f + speed * 24.f;
				motor_phase += f / kSoundRate;
				motor_phase -= std::floor(motor_phase);
				const float ph = float(motor_phase) * 6.2831853f;
				const float amt = std::min(1.f, speed / 3.f) * (1.f - std::min(1.f, std::max(0.f, (speed - 30.f) / 15.f)));
				v += (std::sin(ph) + 0.35f * std::sin(3.f * ph)) * 0.05f * amt;
			}
			// brakes squeal as a train slows to a stop
			if (decel > 0.25f && speed > 0.4f && speed < 7.f)
			{
				squeal_phase += (squeal_hz + 40.f * std::sin(float(s) * 3.f)) / kSoundRate;
				squeal_phase -= std::floor(squeal_phase);
				v += std::sin(float(squeal_phase) * 6.2831853f) * 0.035f * std::min(1.f, decel) * (1.f - speed / 7.f);
			}
			// far off the air takes the high notes
			v = air.lp(v, snd::lp_coef(16000.f / (1.f + dist / 120.f)));
			l += v * gain * pl;
			r += v * gain * pr;
		}
	};
	struct CarVoice
	{
		float gain = 0, pl = 0.7f, pr = 0.7f, speed = 0, pan = 0, dist = 1e4f;
		float target_gain = 0, target_pan = 0, target_speed = 0;
		uint8_t kind = 0;
		bool seen = true;
		double phase = 0;
		snd::OnePole lp, air;
		void sample(float &l, float &r)
		{
			if (gain < 1e-4f)
				return;
			// an engine: a buzz at its firing rate, rounded off
			const float f = (kind >= 2 ? 24.f : 34.f) + speed * (kind >= 2 ? 1.6f : 2.6f);
			phase += f / kSoundRate;
			phase -= std::floor(phase);
			const float saw = float(phase) * 2.f - 1.f;
			float v = lp.lp(saw, snd::lp_coef(kind >= 2 ? 220.f : 320.f)) * (kind >= 2 ? 0.30f : 0.16f);
			v = air.lp(v, snd::lp_coef(12000.f / (1.f + dist / 80.f)));
			l += v * gain * pl;
			r += v * gain * pr;
		}
	};
	struct Chime
	{
		float t = 1e9f, gain = 0, pl = 0.7f, pr = 0.7f;
		void start(float g, float pan) { t = 0; gain = g; pl = snd::equal_l(pan); pr = snd::equal_r(pan); }
		void sample(float &l, float &r)
		{
			if (t > 3.f)
				return;
			// "ding-dong": E5 then C5, each ringing down
			float v = 0;
			const float e1 = std::exp(-t * 2.2f);
			v += std::sin(t * 6.2831853f * 659.25f) * e1 + 0.25f * std::sin(t * 6.2831853f * 1318.5f) * e1 * e1;
			if (t > 0.48f)
			{
				const float u = t - 0.48f, e2 = std::exp(-u * 2.0f);
				v += std::sin(u * 6.2831853f * 523.25f) * e2 + 0.25f * std::sin(u * 6.2831853f * 1046.5f) * e2 * e2;
			}
			v *= 0.12f * gain;
			l += v * pl; r += v * pr;
			t += 1.f / kSoundRate;
		}
	};
	struct Chirp
	{
		float t = 1e9f, len = 0.1f, f0 = 4000, f1 = 3000, vib = 30, gain = 0, pl = 0.7f, pr = 0.7f;
		double phase = 0;
		int left = 0; // notes still to come in its song
		float gap = 0;
	};

	static void glide(float &v, float target, float k) { v += (target - v) * k; }
	float rand01() { seed_ ^= seed_ << 13; seed_ ^= seed_ >> 17; seed_ ^= seed_ << 5; return float(seed_ & 0xffffff) / float(0x1000000); }
	float white() { return rand01() * 2.f - 1.f; }
	float pink(float w)
	{
		p0_ = 0.99765f * p0_ + w * 0.0990460f;
		p1_ = 0.96300f * p1_ + w * 0.2965164f;
		p2_ = 0.57000f * p2_ + w * 1.0526913f;
		return (p0_ + p1_ + p2_ + w * 0.1848f) * 0.22f;
	}
	float brown(float w) { br_ = (br_ + 0.02f * w) / 1.02f; return br_ * 3.5f; }
	// a slow wandering value in -1..1
	float slow(float &state, float hz)
	{
		state += hz / kSoundRate;
		if (state > 1e6f) state = 0;
		return 0.6f * std::sin(state * 6.2831853f) + 0.4f * std::sin(state * 6.2831853f * 2.31f + 1.7f);
	}

	void update_rail(float dt)
	{
		for (auto &kv : rail_)
			kv.second.seen = false;
		for (int i = 0; i < scene_.n_rail; ++i)
		{
			const SoundRail &s = scene_.rail[i];
			auto it = rail_.find(s.id);
			if (it == rail_.end())
			{
				if (rail_.size() >= 24)
					continue;
				RailVoice v;
				const uint32_t h = s.id * 2654435761u;
				v.s = double(h % 997u) * 0.37;
				v.clack_hz = 1300.f + float((h >> 10) % 900u);
				v.squeal_hz = 2700.f + float((h >> 3) % 1100u);
				v.speed = v.prev_speed = v.target_speed = s.speed;
				v.pan = v.target_pan = s.pan;
				it = rail_.emplace(s.id, v).first;
			}
			RailVoice &v = it->second;
			v.seen = true;
			v.target_gain = snd::at_distance(s.dist, 12.f);
			v.target_pan = s.pan;
			v.target_speed = s.speed;
			v.length = s.length;
			v.motor = s.motor;
			v.dist = s.dist;
		}
		const float k = 1.f - std::exp(-dt / 0.15f), ks = 1.f - std::exp(-dt / 0.5f);
		for (auto it = rail_.begin(); it != rail_.end();)
		{
			RailVoice &v = it->second;
			if (!v.seen)
				v.target_gain = 0;
			glide(v.gain, v.target_gain, k);
			glide(v.pan, v.target_pan, k);
			v.prev_speed = v.speed;
			glide(v.speed, v.target_speed, ks);
			glide(v.decel, std::max(0.f, (v.prev_speed - v.speed) / std::max(dt, 1e-4f)), k);
			v.pl = snd::equal_l(v.pan); v.pr = snd::equal_r(v.pan);
			if (!v.seen && v.gain < 1e-3f)
				it = rail_.erase(it);
			else
				++it;
		}
	}
	void update_cars(float dt)
	{
		for (auto &kv : cars_)
			kv.second.seen = false;
		for (int i = 0; i < scene_.n_cars; ++i)
		{
			const SoundCar &s = scene_.cars[i];
			auto it = cars_.find(s.id);
			if (it == cars_.end())
			{
				if (cars_.size() >= 10)
					continue;
				CarVoice v;
				v.phase = double((s.id * 2654435761u) % 1000u) / 1000.0;
				v.pan = v.target_pan = s.pan;
				v.speed = s.speed;
				it = cars_.emplace(s.id, v).first;
			}
			CarVoice &v = it->second;
			v.seen = true;
			v.target_gain = snd::at_distance(s.dist, 8.f);
			v.target_pan = s.pan;
			v.target_speed = s.speed;
			v.kind = s.kind;
			v.dist = s.dist;
		}
		const float k = 1.f - std::exp(-dt / 0.2f);
		for (auto it = cars_.begin(); it != cars_.end();)
		{
			CarVoice &v = it->second;
			if (!v.seen)
				v.target_gain = 0;
			glide(v.gain, v.target_gain, k);
			glide(v.pan, v.target_pan, k);
			glide(v.speed, v.target_speed, k);
			v.pl = snd::equal_l(v.pan); v.pr = snd::equal_r(v.pan);
			if (!v.seen && v.gain < 1e-3f)
				it = cars_.erase(it);
			else
				++it;
		}
	}
	void start_events()
	{
		for (int i = 0; i < n_pending_; ++i)
		{
			const SoundEvent &e = pending_[i];
			if (e.kind == 0)
				for (Chime &c : chimes_)
					if (c.t > 3.f)
					{
						c.start(snd::at_distance(e.dist, 15.f), e.pan);
						++chimes_played;
						break;
					}
		}
		n_pending_ = 0;
	}
	// Birds by day where there is vegetation: short notes swept up or down with a trill, in songs
	// of a few notes; crickets on warm nights: a trill of 4.5 kHz in pulses.
	void nature(float &l, float &r)
	{
		const float birds = veg_ * day_ * (1.f - rain_) * (1.f - 0.6f * wind_) * (1.f - 0.7f * city_);
		if (birds > 0.02f && rand01() < birds * 1.5f / kSoundRate)
			for (Chirp &c : chirps_)
				if (c.t > c.len && c.left == 0)
				{
					c.t = 0;
					c.len = 0.05f + 0.13f * rand01();
					c.f0 = 2500.f + 3000.f * rand01();
					c.f1 = c.f0 + (rand01() - 0.5f) * 3000.f;
					c.vib = 18.f + 30.f * rand01();
					c.gain = (0.02f + 0.04f * rand01()) * std::min(1.f, birds * 1.5f);
					const float pan = rand01() * 2.f - 1.f;
					c.pl = snd::equal_l(pan); c.pr = snd::equal_r(pan);
					c.left = int(rand01() * 5.f);
					c.gap = 0.04f + 0.1f * rand01();
					++chirps;
					break;
				}
		for (Chirp &c : chirps_)
		{
			if (c.t <= c.len)
			{
				const float u = c.t / c.len;
				const float f = c.f0 + (c.f1 - c.f0) * u + 220.f * std::sin(c.t * 6.2831853f * c.vib);
				c.phase += f / kSoundRate;
				c.phase -= std::floor(c.phase);
				const float env = std::sin(3.14159265f * u);
				const float v = std::sin(float(c.phase) * 6.2831853f) * env * c.gain;
				l += v * c.pl; r += v * c.pr;
			}
			else if (c.left > 0 && c.t > c.len + c.gap)
			{
				// the next note of its song, a little lower or higher
				--c.left;
				c.t = 0;
				const float shift = (rand01() - 0.5f) * 900.f;
				c.f0 += shift; c.f1 += shift;
				c.len = 0.04f + 0.10f * rand01();
				continue;
			}
			if (c.t < 1e8f)
				c.t += 1.f / kSoundRate;
		}
		const float crickets = veg_ * (1.f - day_) * warm_ * (1.f - rain_) * (1.f - 0.8f * city_);
		if (crickets > 0.02f)
		{
			cricket_t_ += 1.f / kSoundRate;
			for (int k = 0; k < 3; ++k)
			{
				// each its own pace: three pulses at 33 a second, every 0.45 to 0.6 s
				const float period = 0.45f + 0.07f * k;
				const float tt = std::fmod(cricket_t_ + 0.17f * k, period);
				const float pulse = tt < 0.09f ? std::max(0.f, std::sin(tt * 6.2831853f * 33.f)) : 0.f;
				cricket_phase_[k] += (4300.f + 250.f * k) / kSoundRate;
				cricket_phase_[k] -= std::floor(cricket_phase_[k]);
				const float v = std::sin(float(cricket_phase_[k]) * 6.2831853f) * pulse * crickets * 0.018f;
				const float pan = k == 0 ? -0.6f : (k == 1 ? 0.5f : 0.f);
				l += v * snd::equal_l(pan); r += v * snd::equal_r(pan);
			}
		}
	}

	SoundScene scene_;
	uint32_t last_serial_ = 0;
	bool first_ = true;
	SoundEvent pending_[8];
	int n_pending_ = 0;
	std::unordered_map<uint32_t, RailVoice> rail_;
	std::unordered_map<uint32_t, CarVoice> cars_;
	Chime chimes_[3];
	Chirp chirps_[4];
	float master_ = 0, traffic_ = 0, traffic_pan_ = 0, city_ = 0, veg_ = 0, water_ = 0, wind_ = 0, rain_ = 0, day_ = 1, warm_ = 1;
	float lfo_t_ = 0, lfo_w_ = 0.3f, lfo_wp_ = 0.6f, lfo_s_ = 0.1f;
	float cricket_t_ = 0, cricket_phase_[3] = {};
	float drop_ = 0, drop_pan_ = 0;
	uint32_t seed_;
	float p0_ = 0, p1_ = 0, p2_ = 0, br_ = 0;
	snd::OnePole traffic_lp_, city_lp_, water_lp_, rumble_lp_, rain_lp_;
	snd::Svf tyre_bp_, rumble_bp_, wind_bp_, drop_bp_;
};
} // namespace n3d
