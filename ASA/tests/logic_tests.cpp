// Stand-alone tests for src/ClockLogic.h. No game, AsaApi DLL or Windows needed.
//   cl /std:c++20 /EHsc /I extern\AsaApi\AsaApi\Core\Public /I src tests\logic_tests.cpp && logic_tests.exe configs\config.json --shipped
// The optional argument is a config.json to validate; --shipped also checks the shipped values.

#include <fstream>
#include <iostream>
#include <string>

#include <json.hpp>

#include "ClockLogic.h"

using namespace ElementalIslandRepair;

static int g_failures = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::cerr << "FAILED line " << __LINE__ << ": " #c "\n"; } } while (false)

static bool Near(double a, double b, double by) { return std::abs(a - b) <= by; }

static void Times()
{
	CHECK(ParseTimeOfDay("16:00") == 57600.0);
	CHECK(ParseTimeOfDay(" 04:05:06 ") == 14706.0);
	CHECK(ParseTimeOfDay("00:00") == 0.0);
	for (const char* bad : {"", "16", "24:00", "12:60", "aa:bb", "12:", "1:2:3:4", "123:00"})
		CHECK(!ParseTimeOfDay(bad));
}

static void Days()
{
	CHECK(ResolveDay(10, 44040, 57600) == 10);  // 12:14 -> 16:00
	CHECK(ResolveDay(10, 58000, 57600) == 10);  // slightly back
	CHECK(ResolveDay(10, 86100, 0) == 11);      // 23:55 -> 00:00
	CHECK(ResolveDay(10, 300, 0) == 10);        // 00:05 -> 00:00
	CHECK(ResolveDay(10, 300, 86100) == 9);     // 00:05 -> 23:55
	CHECK(ResolveDay(1, 300, 86100) == 1);

	DayPin pin;
	CHECK(!pin.Expected(0, 0));
	pin.Start(10, 57600, 100);
	CHECK(pin.Expected(57604, 101) == 10);
	CHECK(!pin.Expected(57620, 104));
	CHECK(!pin.Active());
	pin.Start(10, 86398, 100);
	CHECK(pin.Expected(2, 101) == 11);          // a real midnight during the hold
	CHECK(pin.Expected(6, 102) == 11);
}

static void Speed()
{
	Rates rates{4.0, 4.0};
	CHECK(Near(RealSeconds(0, kDay, rates), 21600, 1e-6));
	CHECK(Near(RealSeconds(5 * kDay + 1000, 5 * kDay + 5000, rates), 1000, 1e-6));
	CHECK(RealSeconds(10, 5, rates) == 0.0);
	rates.night = 8.0;
	CHECK(Near(RealSeconds(73440, kDay + 18900, rates), 31860 / 8.0, 1e-6)); // one night
	CHECK(Near(RealSeconds(18900, 73440, rates), 54540 / 4.0, 1e-6));        // one day
	CHECK(Near(RealSeconds(0, 3 * kDay, rates), 3 * (54540 / 4.0 + 31860 / 8.0), 1e-6));

	RateMeter meter;
	const Rates layout;
	CHECK(!meter.Get(layout, 1.0).Valid());
	double clock = 43200;
	for (int t = 0; t <= 60; ++t, clock += 4) meter.Observe(t, clock, layout);
	CHECK(Near(meter.Get(layout, 1.0).day, 4.0, 1e-9));
	CHECK(Near(meter.Get(layout, 1.1).night, 4.4, 1e-9));
	clock += 7200; // a jump must not count as speed
	for (int t = 61; t <= 120; ++t, clock += 4) meter.Observe(t, clock, layout);
	CHECK(Near(meter.Get(layout, 1.0).day, 4.0, 1e-9));
}

// Plays the island's clock and its one-second refresh, and checks the countdown players get.
static void Island()
{
	const double interval = 3 * kDay, open = 1.5 * kDay;
	Rates rates{4.0, 4.0};
	Countdown countdown;
	const double start = 100 * interval + interval - open; // the moment it opens
	const double end = 101 * interval;
	double game_seen = start, largest_jump = 0, previous = 0;
	const double real_total = open / 4.0;
	for (double t = 0; t < real_total; t += 0.25)
	{
		if (std::fmod(t, 1.0) == 0.0) game_seen = start + t * 4.0;
		const double shown = countdown.Update(t, game_seen, end, rates);
		if (t > 0) largest_jump = (std::max)(largest_jump, std::abs(shown - previous));
		previous = shown;
		if (!Near(shown, real_total, 1.01)) { CHECK(false); break; }
	}
	CHECK(largest_jump < 0.01);

	// SetTimeOfDay every real hour: with the day resolved, the schedule never skips.
	int day = 304; double seconds = 43200 - 200; bool skipped = false;
	for (int hour = 0; hour < 48; ++hour)
	{
		const double target = std::fmod(43200.0 + hour * 14400.0, kDay);
		const double before = (day - 1) * kDay + seconds;
		day = ResolveDay(day, seconds, target); seconds = target;
		const double after = (day - 1) * kDay + seconds;
		if (std::abs(after - before) > 600) skipped = true;
		seconds += 14400 - 300 + (hour % 3) * 300; // drifts behind, level and ahead
		if (seconds >= kDay) { seconds -= kDay; ++day; }
	}
	CHECK(!skipped);
	CHECK(day == 304 + 8);
}

static void Messages()
{
	const std::vector<int> marks{1, 5, 15};
	Announcer a;
	CHECK(a.Update(Open, 3000, marks).kind == Announcement::None);   // already open at start
	CHECK(a.Update(Open, 901, marks).kind == Announcement::None);
	auto news = a.Update(Open, 899, marks);
	CHECK(news.kind == Announcement::Warning && news.minutes == 15);
	CHECK(a.Update(Open, 898, marks).kind == Announcement::None);
	news = a.Update(Open, 50, marks);
	CHECK(news.kind == Announcement::Warning && news.minutes == 1);  // most urgent wins
	CHECK(a.Update(Closing, 200, marks).kind == Announcement::None);
	CHECK(a.Update(Charged, 20000, marks).kind == Announcement::ChargedNow);
	CHECK(a.Update(Opening, 200, marks).kind == Announcement::None);
	news = a.Update(Open, 32160, marks);
	CHECK(news.kind == Announcement::Opened && news.minutes == 536);
	CHECK(WithMinutes("{minutes} and {minutes}", 5) == "5 and 5");
}

// After a restart at night, only night has been measured. Without the saved speeds daylight is a guess.
static void Restart()
{
	const Rates layout;
	const double ratio = 0.789180 / 0.805470;
	const std::array<float, 3> scales{0.371267f, 0.805470f, 0.789180f};
	const double from = 121 * kDay + 77100, to = 123 * kDay - 960; // day 122, 21:25 until the escape warning
	const Rates real{3.7875, 4.425};
	const double truth = RealSeconds(from, to, real);

	RateMeter fresh;
	double clock = 77100;
	for (int t = 0; t <= 60; ++t, clock += 4.425) fresh.Observe(t, clock, layout);
	CHECK(RealSeconds(from, to, fresh.Get(layout, ratio)) < truth - 1800); // over half an hour short

	const SavedSpeeds saved{"Dragontopia_WP", scales, 3.7875, 4.425};
	const SavedSpeeds loaded = ParseSpeeds(nlohmann::json::parse(ToJson<nlohmann::json>(saved).dump()));
	CHECK(loaded.AppliesTo("Dragontopia_WP", scales));
	CHECK(!saved.DiffersFrom(loaded));
	RateMeter restored;
	restored.Restore(loaded.day, loaded.night);
	CHECK(Near(RealSeconds(from, to, restored.Get(layout, ratio)), truth, 1.0));
	clock = 77100;
	for (int t = 0; t <= 60; ++t, clock += 4.425) restored.Observe(t, clock, layout);
	CHECK(Near(RealSeconds(from, to, restored.Get(layout, ratio)), truth, 5.0));

	CHECK(!loaded.AppliesTo("TheIsland_WP", scales));
	CHECK(!loaded.AppliesTo("Dragontopia_WP", {0.371267f, 0.805470f, 0.8f}));
	CHECK(!SavedSpeeds{}.AppliesTo("", {}));
	CHECK(SavedSpeeds({"Dragontopia_WP", scales, 3.9, 4.425}).DiffersFrom(loaded));
	CHECK(saved.DiffersFrom(SavedSpeeds{}));
	for (const char* bad : {"{}", R"({"Map":"M","SpeedScales":[1,1,1],"Day":0,"Night":4})", R"({"Map":"M","SpeedScales":[1],"Day":4,"Night":4})", "[]"})
	{
		bool threw = false;
		try { ParseSpeeds(nlohmann::json::parse(bad)); } catch (const std::exception&) { threw = true; }
		CHECK(threw);
	}
}

static void Calibration()
{
	// The clock measured on the test server: 3.76 game seconds a second by day, 4.86 by night.
	const Rates layout;
	const Rates real{3.7612, 4.857};
	ClockProfile profile;
	CHECK(!profile.Measure(layout));
	double clock = 57600, now = 0;
	const auto run = [&](double seconds)
	{
		for (double end = now + seconds; now < end; now += 1.0)
		{
			profile.Observe(now, clock);
			clock += real.IsDay(clock) ? real.day : real.night;
			if (clock >= kDay) clock -= kDay;
		}
	};
	run(3600);
	CHECK(!profile.Measure(layout));                  // daylight only
	run(3600);
	auto cycle = profile.Measure(layout);
	CHECK(cycle && cycle->coverage < 0.5);
	CHECK(cycle && Near(cycle->daylight_hours, 4.03, 0.01) && Near(cycle->night_hours, 1.82, 0.01));
	clock = 72000; profile.Skip();                    // a sync must not count
	run(22000);
	cycle = profile.Measure(layout);
	CHECK(cycle && cycle->coverage > 0.99);
	CHECK(cycle && Near(cycle->daylight_hours, 4.028, 0.005) && Near(cycle->night_hours, 1.822, 0.005));
	CHECK(cycle && Near(0.800004 * cycle->daylight_hours / 4.0, 0.806, 0.001));
	CHECK(cycle && Near(0.866650 * cycle->night_hours / 2.0, 0.790, 0.001));

	const std::vector<std::string> expected{"00:00", "04:26", "08:20", "12:07", "15:54", "19:42"};
	CHECK(SyncTimes(4, 2, layout) == expected);
	CHECK(SyncTimes(4, 1.5, layout).empty());
	CHECK(SyncTimes(4, 3, layout).empty());
}

int main(int argc, char** argv)
{
	Times(); Days(); Speed(); Island(); Messages(); Restart(); Calibration();
	bool threw = false;
	try { ParseSettings(nlohmann::json::parse(R"({"Warnings":{"MinutesBeforeCharge":[0]}})")); } catch (const std::exception&) { threw = true; }
	CHECK(threw);
	threw = false;
	try { ParseSettings(nlohmann::json::parse(R"({"General":{"GuardDayNumber":"yes"}})")); } catch (const std::exception&) { threw = true; }
	CHECK(threw);
	CHECK(!ParseSettings(nlohmann::json::parse("{}")).fast_shield);
	CHECK(ParseSettings(nlohmann::json::parse(R"({"General":{"FastShieldCheck":true}})")).fast_shield);
	if (argc > 1)
	{
		std::ifstream file(argv[1]);
		const Settings s = ParseSettings(nlohmann::json::parse(file, nullptr, true, true));
		if (argc > 2 && std::string(argv[2]) == "--shipped")
		{
			CHECK(s.guard_day && s.correct_countdown && s.log_changes && s.warnings && !s.fast_shield);
			CHECK((s.warning_minutes == std::vector<int>{1, 5, 15}));
			CHECK(s.daylight_hours == 4.0 && s.night_hours == 2.0);
			CHECK(!s.message_open.empty() && !s.message_warning.empty() && !s.message_charged.empty());
		}
	}
	std::cout << g_checks - g_failures << "/" << g_checks << " checks passed\n";
	return g_failures == 0 ? 0 : 1;
}
