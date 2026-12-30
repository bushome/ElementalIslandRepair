// ClockLogic.h - the game-free half of ElementalIslandRepair: config parsing, day resolution, clock rate
// measurement, the corrected countdown and the warning schedule. No game or Windows headers, so
// tests/logic_tests.cpp can run it anywhere.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace ElementalIslandRepair
{
	inline constexpr double kDay = 86400.0;

	// Values of the island's EnergyState variable.
	enum State : int { Charged = 0, Opening = 1, Open = 2, Closing = 3 };

	inline const char* StateName(int state)
	{
		switch (state)
		{
		case Charged: return "charged";
		case Opening: return "opening";
		case Open: return "open";
		case Closing: return "closing";
		default: return "inactive";
		}
	}

	// ---------------------------------------------------------------------------------------------
	// Config
	// ---------------------------------------------------------------------------------------------

	struct Settings
	{
		bool guard_day = true;
		bool correct_countdown = true;
		bool log_changes = true;
		bool fast_shield = false;    // do the shield's once-a-second check in place of the game
		bool warnings = true;
		std::vector<int> warning_minutes{15, 5, 1};
		std::string sender = "Elemental Island";
		std::string message_open;
		std::string message_warning;
		std::string message_charged;
		double daylight_hours = 4.0; // wanted real hours, used by the Calibrate command only
		double night_hours = 2.0;
	};

	// Json is nlohmann::json; a template so this header doesn't pick which copy is included.
	template <class Json>
	Settings ParseSettings(const Json& root)
	{
		if (!root.is_object())
			throw std::runtime_error("the top level must be an object");
		const auto section = [&](const char* name) -> Json
		{
			if (!root.contains(name))
				return Json::object();
			if (!root.at(name).is_object())
				throw std::runtime_error(std::string(name) + " must be an object");
			return root.at(name);
		};

		Settings s;
		const Json general = section("General");
		s.guard_day = general.value("GuardDayNumber", s.guard_day);
		s.correct_countdown = general.value("CorrectCountdown", s.correct_countdown);
		s.log_changes = general.value("LogStateChanges", s.log_changes);
		s.fast_shield = general.value("FastShieldCheck", s.fast_shield);

		const Json warnings = section("Warnings");
		s.warnings = warnings.value("Enabled", s.warnings);
		s.sender = warnings.value("Sender", s.sender);
		s.warning_minutes = warnings.value("MinutesBeforeCharge", s.warning_minutes);
		s.message_open = warnings.value("OpenMessage", s.message_open);
		s.message_warning = warnings.value("WarningMessage", s.message_warning);
		s.message_charged = warnings.value("ChargedMessage", s.message_charged);
		for (const int minutes : s.warning_minutes)
			if (minutes < 1)
				throw std::runtime_error("MinutesBeforeCharge entries must be 1 or more");
		std::sort(s.warning_minutes.begin(), s.warning_minutes.end());

		const Json calibration = section("Calibration");
		s.daylight_hours = calibration.value("DaylightHours", s.daylight_hours);
		s.night_hours = calibration.value("NightHours", s.night_hours);
		if (!(s.daylight_hours > 0.0) || !(s.night_hours > 0.0))
			throw std::runtime_error("DaylightHours and NightHours must be above 0");
		return s;
	}

	inline std::string WithMinutes(std::string text, int minutes)
	{
		const std::string key = "{minutes}";
		const std::string value = std::to_string(minutes);
		for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
			text.replace(at, key.size(), value);
		return text;
	}

	// ---------------------------------------------------------------------------------------------
	// Day number
	// ---------------------------------------------------------------------------------------------

	// "16:00" or "16:00:30" -> seconds since midnight; nothing if it isn't a time of day.
	inline std::optional<double> ParseTimeOfDay(const std::string& text)
	{
		int parts[3] = {0, 0, 0};
		int count = 0;
		size_t at = text.find_first_not_of(" \t\"");
		if (at == std::string::npos)
			return std::nullopt;
		size_t end = text.find_last_not_of(" \t\"\r\n") + 1;
		while (true)
		{
			if (count == 3)
				return std::nullopt;
			int digits = 0;
			for (; at < end && text[at] >= '0' && text[at] <= '9'; ++at, ++digits)
				parts[count] = parts[count] * 10 + (text[at] - '0');
			if (digits < 1 || digits > 2)
				return std::nullopt;
			++count;
			if (at == end)
				break;
			if (text[at++] != ':')
				return std::nullopt;
		}
		if (count < 2 || parts[0] > 23 || parts[1] > 59 || parts[2] > 59)
			return std::nullopt;
		return parts[0] * 3600.0 + parts[1] * 60.0 + parts[2];
	}

	// The day a clock change should land on: whichever one moves the clock least. 23:55 -> 00:00 is
	// tomorrow, 00:05 -> 00:00 is today, 00:05 -> 23:55 is yesterday.
	inline int ResolveDay(int day, double from, double to)
	{
		const double change = to - from;
		if (change < -kDay / 2)
			return day + 1;
		if (change > kDay / 2)
			return (std::max)(1, day - 1);
		return day;
	}

	// Holds the day for a few seconds after a clock change, in case the game moves it a little
	// later instead of inside the command. A real midnight in that time still counts.
	class DayPin
	{
	public:
		void Start(int day, double seconds, double now, double hold = 3.0)
		{
			day_ = day;
			last_seconds_ = seconds;
			until_ = now + hold;
			active_ = true;
		}

		void Stop() { active_ = false; }
		[[nodiscard]] bool Active() const { return active_; }

		// The day the game should show now, or nothing when the hold is over.
		std::optional<int> Expected(double seconds, double now)
		{
			if (!active_)
				return std::nullopt;
			if (now > until_)
			{
				active_ = false;
				return std::nullopt;
			}
			if (seconds < last_seconds_ - kDay / 2)
				++day_;
			last_seconds_ = seconds;
			return day_;
		}

	private:
		int day_ = 1;
		double last_seconds_ = 0.0;
		double until_ = 0.0;
		bool active_ = false;
	};

	// ---------------------------------------------------------------------------------------------
	// Clock speed
	// ---------------------------------------------------------------------------------------------

	// In-game seconds per real second, for each half of the day, and when daytime starts and ends.
	struct Rates
	{
		double day = 0.0;
		double night = 0.0;
		double day_start = 18900.0;
		double day_end = 73440.0;

		[[nodiscard]] bool Valid() const { return day > 0.0 && night > 0.0 && day_start < day_end; }
		[[nodiscard]] bool IsDay(double seconds) const { return seconds >= day_start && seconds < day_end; }
	};

	// Real seconds the clock needs to run from one absolute game time to another.
	inline double RealSeconds(double from, double to, const Rates& rates)
	{
		if (!rates.Valid() || to <= from)
			return 0.0;
		const auto since_zero = [&](double time)
		{
			const double days = std::floor(time / kDay);
			const double t = time - days * kDay;
			const auto partial = [&](double at)
			{
				const double before = (std::min)(at, rates.day_start);
				const double daylight = std::clamp(at, rates.day_start, rates.day_end) - rates.day_start;
				const double after = (std::max)(at, rates.day_end) - rates.day_end;
				return (before + after) / rates.night + daylight / rates.day;
			};
			return days * partial(kDay) + partial(t);
		};
		return since_zero(to) - since_zero(from);
	}

	// Measures the clock as it runs, so the countdown follows whatever the server's day length
	// settings, the map and the tick rate really produce. Until one half of the day has been
	// measured it is estimated from the other with night_to_day.
	class RateMeter
	{
	public:
		static constexpr double kWindow = 20.0;

		void Reset() { have_start_ = false; }

		// Starts from speeds measured earlier; new measurements then refine them.
		void Restore(double day, double night)
		{
			day_ = day;
			night_ = night;
			last_rate_ = (std::max)(day, night);
		}

		// 0 until that half of the day has been measured (or restored).
		[[nodiscard]] double Day() const { return day_; }
		[[nodiscard]] double Night() const { return night_; }

		void Observe(double now, double seconds, const Rates& layout)
		{
			const bool is_day = layout.IsDay(seconds);
			const double real = now - start_now_;
			const double game = seconds - start_seconds_;
			// Restart the window on a day/night change, midnight or any jump of the clock.
			if (!have_start_ || is_day != start_is_day_ || real < 0.0 || game < 0.0 ||
				(last_rate_ > 0.0 && game > last_rate_ * real * 3.0 + 120.0))
			{
				Begin(now, seconds, is_day);
				return;
			}
			if (real < kWindow)
				return;
			const double rate = game / real;
			if (rate > 0.0)
			{
				double& stored = is_day ? day_ : night_;
				stored = stored > 0.0 ? stored * 0.7 + rate * 0.3 : rate;
				last_rate_ = stored;
			}
			Begin(now, seconds, is_day);
		}

		[[nodiscard]] Rates Get(Rates layout, double night_to_day) const
		{
			const double ratio = night_to_day > 0.0 ? night_to_day : 1.0;
			layout.day = day_ > 0.0 ? day_ : night_ / ratio;
			layout.night = night_ > 0.0 ? night_ : day_ * ratio;
			return layout;
		}

	private:
		void Begin(double now, double seconds, bool is_day)
		{
			start_now_ = now;
			start_seconds_ = seconds;
			start_is_day_ = is_day;
			have_start_ = true;
		}

		double day_ = 0.0;
		double night_ = 0.0;
		double last_rate_ = 0.0;
		double start_now_ = 0.0;
		double start_seconds_ = 0.0;
		bool start_is_day_ = false;
		bool have_start_ = false;
	};

	// The measured speeds as kept between restarts. They only apply to the map and the speed settings
	// they were measured with.
	struct SavedSpeeds
	{
		std::string map;
		std::array<float, 3> scales{}; // day cycle, day time and night time speed settings
		double day = 0.0;              // in-game seconds per real second
		double night = 0.0;

		[[nodiscard]] bool Usable() const
		{
			return !map.empty() && day > 0.0 && day < 10000.0 && night > 0.0 && night < 10000.0;
		}

		[[nodiscard]] bool AppliesTo(const std::string& other_map, const std::array<float, 3>& other_scales) const
		{
			if (!Usable() || map != other_map)
				return false;
			for (size_t i = 0; i < scales.size(); ++i)
				if (std::abs(scales[i] - other_scales[i]) > 1e-5f)
					return false;
			return true;
		}

		// Whether other is worth writing over this: another map, other settings, or over 0.5% off.
		[[nodiscard]] bool DiffersFrom(const SavedSpeeds& other) const
		{
			return !AppliesTo(other.map, other.scales) || std::abs(day - other.day) > day * 0.005 ||
				std::abs(night - other.night) > night * 0.005;
		}
	};

	template <class Json>
	Json ToJson(const SavedSpeeds& speeds)
	{
		return Json{{"Map", speeds.map}, {"SpeedScales", speeds.scales}, {"Day", speeds.day}, {"Night", speeds.night}};
	}

	// Throws if the file doesn't have the expected values.
	template <class Json>
	SavedSpeeds ParseSpeeds(const Json& root)
	{
		SavedSpeeds speeds;
		speeds.map = root.at("Map").template get<std::string>();
		speeds.scales = root.at("SpeedScales").template get<std::array<float, 3>>();
		speeds.day = root.at("Day").template get<double>();
		speeds.night = root.at("Night").template get<double>();
		if (!speeds.Usable())
			throw std::runtime_error("the values are out of range");
		return speeds;
	}

	// ---------------------------------------------------------------------------------------------
	// Calibration
	// ---------------------------------------------------------------------------------------------

	struct CycleLength
	{
		double daylight_hours = 0.0; // real hours
		double night_hours = 0.0;
		double coverage = 0.0;       // share of the in-game day that was measured, 0 to 1
	};

	// Records the clock speed in three-minute slices of the in-game day. Maps don't all change
	// speed at sunrise and sunset, so one rate for each half isn't exact enough to calibrate with.
	class ClockProfile
	{
	public:
		static constexpr double kSlice = 180.0;
		static constexpr size_t kSlices = 480;

		void Clear() { slices_ = {}; have_last_ = false; }
		void Skip() { have_last_ = false; } // the clock was moved: don't count the jump

		void Observe(double now, double seconds)
		{
			const double real = now - last_now_;
			const double game = seconds - last_seconds_;
			if (have_last_ && real > 0.0 && real < 30.0 && game > 0.0 && game < 60.0 * real + 60.0)
			{
				Slice& slice = slices_[(std::min)(static_cast<size_t>(last_seconds_ / kSlice), kSlices - 1)];
				slice.game += game;
				slice.real += real;
			}
			last_now_ = now;
			last_seconds_ = seconds;
			have_last_ = true;
		}

		// Slices not seen yet count as the average of their half; nothing until both halves have data.
		[[nodiscard]] std::optional<CycleLength> Measure(const Rates& layout) const
		{
			Slice total[2];
			size_t seen = 0;
			for (size_t i = 0; i < kSlices; ++i)
			{
				Slice& half = total[layout.IsDay((i + 0.5) * kSlice) ? 0 : 1];
				half.game += slices_[i].game;
				half.real += slices_[i].real;
				if (slices_[i].real > 0.0)
					++seen;
			}
			if (total[0].real <= 0.0 || total[1].real <= 0.0)
				return std::nullopt;

			double hours[2] = {0.0, 0.0};
			for (size_t i = 0; i < kSlices; ++i)
			{
				const int half = layout.IsDay((i + 0.5) * kSlice) ? 0 : 1;
				const Slice& from = slices_[i].real > 0.0 ? slices_[i] : total[half];
				hours[half] += kSlice * from.real / from.game / 3600.0;
			}
			return CycleLength{hours[0], hours[1], static_cast<double>(seen) / kSlices};
		}

	private:
		struct Slice
		{
			double game = 0.0;
			double real = 0.0;
		};
		std::array<Slice, kSlices> slices_{};
		double last_now_ = 0.0;
		double last_seconds_ = 0.0;
		bool have_last_ = false;
	};

	// The time of day at each full real hour of the wanted cycle, starting from midnight. Empty when
	// the cycle isn't a whole number of hours that fits evenly into 24, as no daily schedule repeats.
	inline std::vector<std::string> SyncTimes(double daylight_hours, double night_hours, const Rates& layout)
	{
		const double cycle = daylight_hours + night_hours;
		const int hours = static_cast<int>(std::lround(cycle));
		if (hours < 1 || std::abs(cycle - hours) > 1e-6 || 24 % hours != 0)
			return {};
		Rates wanted = layout;
		const double daylight = layout.day_end - layout.day_start;
		wanted.day = daylight / (daylight_hours * 3600.0);
		wanted.night = (kDay - daylight) / (night_hours * 3600.0);

		std::vector<std::string> times;
		for (int hour = 0; hour < hours; ++hour)
		{
			double low = 0.0, high = kDay;
			for (int step = 0; step < 50; ++step)
			{
				const double middle = (low + high) / 2.0;
				(RealSeconds(0.0, middle, wanted) < hour * 3600.0 ? low : high) = middle;
			}
			const int minutes = static_cast<int>(std::lround(high / 60.0)) % 1440;
			char text[16];
			std::snprintf(text, sizeof text, "%02d:%02d", minutes / 60, minutes % 60);
			times.emplace_back(text);
		}
		return times;
	}

	// ---------------------------------------------------------------------------------------------
	// Countdown
	// ---------------------------------------------------------------------------------------------

	// The island rewrites its end time once a second. Call this just before each network send; it
	// returns the value players should get. The target only moves when it is off by over a second,
	// so the countdown runs smoothly.
	class Countdown
	{
	public:
		void Reset() { have_ = false; }
		[[nodiscard]] bool HasValue() const { return have_; }
		[[nodiscard]] double End() const { return end_; }

		// game_now / game_end: the island's own clock reading and when its state ends.
		double Update(double now, double game_now, double game_end, const Rates& rates)
		{
			if (have_ && game_now == last_game_now_ && game_end == last_game_end_)
				return end_;
			const double target = now + RealSeconds(game_now, game_end, rates);
			if (!have_ || game_end != last_game_end_ || std::abs(target - end_) > 1.0)
				end_ = target;
			last_game_now_ = game_now;
			last_game_end_ = game_end;
			have_ = true;
			return end_;
		}

	private:
		double end_ = 0.0;
		double last_game_now_ = 0.0;
		double last_game_end_ = 0.0;
		bool have_ = false;
	};

	// ---------------------------------------------------------------------------------------------
	// Warnings
	// ---------------------------------------------------------------------------------------------

	struct Announcement
	{
		enum Kind { None, Opened, Warning, ChargedNow } kind = None;
		int minutes = 0;
	};

	// Call about once a second with the island's state and the real seconds left in it.
	class Announcer
	{
	public:
		void Reset() { state_ = -1; }

		Announcement Update(int state, double seconds_left, const std::vector<int>& minutes)
		{
			const int previous = state_;
			const double previous_left = left_;
			state_ = state;
			left_ = seconds_left;
			if (previous < 0)
				return {}; // just started: say nothing about a state already under way
			if (state != previous)
			{
				if (state == Open)
					return {Announcement::Opened, static_cast<int>(seconds_left / 60.0)};
				if (state == Charged)
					return {Announcement::ChargedNow, 0};
				return {};
			}
			if (state != Open)
				return {};
			for (const int mark : minutes) // ascending, so the most urgent one wins
				if (previous_left > mark * 60.0 && seconds_left <= mark * 60.0)
					return {Announcement::Warning, mark};
			return {};
		}

	private:
		int state_ = -1;
		double left_ = 0.0;
	};
}
