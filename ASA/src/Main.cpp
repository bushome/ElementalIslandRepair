// ElementalIslandRepair - keeps Dragontopia's Elemental Island on schedule and its countdown truthful.
//
// The island plans its shutdowns from the day number plus the time of day, and shows players an
// estimate of the real time left. This plugin
//   1. keeps SetTimeOfDay from moving the day number (except across midnight), so syncing the clock
//      doesn't skip the island's schedule ahead;
//   2. replaces the countdown sent to players with one based on how fast the clock really runs;
//   3. announces when the island opens, when it is about to charge and when it has charged;
//   4. optionally does the shield's once-a-second check in place of the game, without going through
//      every wild creature in range (ShieldCheck.h).
//
// Everything runs on the game thread (hooks, the one-second timer and commands), so the state needs
// no locking. The game's rules decide when the island charges; the plugin never changes its state.

#include "API/ARK/Ark.h"
#include <json.hpp>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ClockLogic.h"
#include "PluginGuards.h"
#include "ShieldCheck.h"

#ifndef PROJECT_NAME
#define PROJECT_NAME "ElementalIslandRepair"
#endif

namespace
{
	using namespace ElementalIslandRepair;

	const char* const kReloadCommand = "ElementalIslandRepair.Reload";
	const char* const kStatusCommand = "ElementalIslandRepair.Status";
	const char* const kCalibrateCommand = "ElementalIslandRepair.Calibrate";
	const char* const kCompareCommand = "ElementalIslandRepair.CompareShield";

	// ------------------------------------------------------------------------------------------
	// The island's variables on the map's day cycle manager (a Blueprint class), by reflection
	// ------------------------------------------------------------------------------------------

	FName ReflectionName(const wchar_t* name)
	{
		FName result{};
		NativeCall<void, const wchar_t*, EFindName>(&result, "FName.FName(wchar_t*,EFindName)", name, FNAME_Add);
		return result;
	}

	// Offset of a property of the given size, or -1 if the class has no such property.
	int PropertyOffset(UClass* cls, const wchar_t* name, int size)
	{
		FProperty* property = cls->FindPropertyByName(ReflectionName(name));
		if (property == nullptr || property->ElementSizeField() != size || property->ArrayDimField() != 1)
			return -1;
		const int offset = property->Offset_InternalField();
		return offset >= 0 && offset + size <= cls->PropertiesSizeField() ? offset : -1;
	}

	struct IslandLayout
	{
		UClass* cls = nullptr; // only compared, never dereferenced
		int state = -1;
		int state_end = -1;
		int schedule_end_game = -1;
		int last_game_time = -1;
		int frequency = -1;
		int debug_override = -1;

		[[nodiscard]] bool Found() const
		{
			return state >= 0 && state_end >= 0 && schedule_end_game >= 0 && last_game_time >= 0 &&
				frequency >= 0 && debug_override >= 0;
		}
	};

	template <class T>
	T& At(UObject* object, int offset)
	{
		return *reinterpret_cast<T*>(reinterpret_cast<char*>(object) + offset);
	}

	// ------------------------------------------------------------------------------------------
	// State
	// ------------------------------------------------------------------------------------------

	struct PluginState
	{
		DWORD game_thread = 0;
		Settings settings;
		IslandLayout layout;
		TWeakObjectPtr<ADayCycleManager> clock;
		DayPin pin;
		RateMeter meter;
		ClockProfile profile;
		std::array<float, 3> scales{}; // day cycle, day time and night time speed settings
		std::string map;
		SavedSpeeds saved;             // what clock_speed.json holds
		int seconds_to_save = 0;
		Countdown countdown;
		Announcer announcer;
		int logged_state = -1;
		int command_depth = 0;
		bool net_hook_ready = false;
		ShieldCheck shield;            // hands the check back to the game when destroyed
		bool shield_failed = false;    // it was handed back after an error; Reload tries again

		// Destroyed first, in reverse order.
		PluginGuards::HookGuard game_mode_hook;
		PluginGuards::HookGuard cheat_hook;
		PluginGuards::HookGuard net_hook;
		std::vector<PluginGuards::Registration> registrations;
	};

	std::unique_ptr<PluginState> g_state; // built in Plugin_Init, reset in Plugin_Unload

	struct Game
	{
		ADayCycleManager* clock = nullptr;
		AShooterGameState* state = nullptr;
		double now = 0.0;

		explicit operator bool() const { return clock != nullptr && state != nullptr; }
	};

	Game FindGame(PluginState& plugin)
	{
		UWorld* world = AsaApi::GetApiUtils().GetWorld();
		if (world == nullptr || AsaApi::GetApiUtils().GetStatus() != AsaApi::ServerStatus::Ready)
			return {};

		Game game;
		game.state = static_cast<AShooterGameState*>(world->GameStateField().Get());
		game.clock = plugin.clock.Get();
		if (game.clock == nullptr)
		{
			game.clock = UPrimalGlobals::GetDayCycleManager(world);
			if (game.clock != nullptr)
				plugin.clock = GetWeakReference(game.clock);
		}
		if (!game)
			return {};
		game.now = static_cast<double>(game.state->GetServerWorldTimeSeconds());

		UClass* cls = game.clock->ClassPrivateField();
		if (cls != plugin.layout.cls)
		{
			IslandLayout layout;
			layout.cls = cls;
			layout.state = PropertyOffset(cls, L"EnergyState", sizeof(int));
			layout.state_end = PropertyOffset(cls, L"StateEndServerTime", sizeof(double));
			layout.schedule_end_game = PropertyOffset(cls, L"ScheduleEndGameTime", sizeof(double));
			layout.last_game_time = PropertyOffset(cls, L"LastGameTime", sizeof(double));
			layout.frequency = PropertyOffset(cls, L"ShutdownFrequencyMultiplier", sizeof(double));
			layout.debug_override = PropertyOffset(cls, L"bDebugOverrideActive", sizeof(bool));
			plugin.layout = layout;
			if (layout.Found())
				Log::GetLog()->info("Elemental Island found on this map");
			else
				Log::GetLog()->warn("Elemental Island not found on this map (or the game changed it): only the day guard is active");
		}
		return game;
	}

	Rates DayLayout(ADayCycleManager* clock)
	{
		Rates rates;
		rates.day_start = clock->DayTimeStartField();
		rates.day_end = clock->DayTimeEndField();
		return rates;
	}

	Rates MeasuredRates(const PluginState& plugin, const Game& game)
	{
		const double day_scale = game.state->DayTimeSpeedScaleField();
		const double night_scale = game.state->NightTimeSpeedScaleField();
		const double ratio = day_scale > 0.0 && night_scale > 0.0 ? night_scale / day_scale : 1.0;
		return plugin.meter.Get(DayLayout(game.clock), ratio);
	}

	// Whether the island is running its normal cycle (not absent, held open or in a debug state).
	bool CycleRunning(const PluginState& plugin, const Game& game)
	{
		const IslandLayout& layout = plugin.layout;
		if (!layout.Found() || At<double>(game.clock, layout.frequency) <= 0.0 ||
			At<bool>(game.clock, layout.debug_override))
			return false;
		const int state = At<int>(game.clock, layout.state);
		return state >= Charged && state <= Closing;
	}

	std::string ClockText(const Game& game)
	{
		const int seconds = static_cast<int>(game.clock->CurrentTimeField());
		char text[48];
		std::snprintf(text, sizeof text, "day %d, %02d:%02d", game.state->DayNumberField(), seconds / 3600 % 24, seconds / 60 % 60);
		return text;
	}

	// ------------------------------------------------------------------------------------------
	// Day number guard
	// ------------------------------------------------------------------------------------------

	// Sets the day, and tells the island its clock reading is current. Without that the island can
	// take a one-day difference for a late midnight and stay a day ahead.
	void SetDay(PluginState& plugin, const Game& game, int day, double seconds)
	{
		game.state->DayNumberField() = day;
		if (plugin.layout.Found())
			At<double>(game.clock, plugin.layout.last_game_time) = (day - 1) * kDay + seconds;
	}

	struct BeforeCommand
	{
		int day = 0;
		double seconds = 0.0;
	};

	std::optional<BeforeCommand> BeforeSetTime()
	{
		PluginState* plugin = g_state.get();
		if (plugin == nullptr || plugin->game_thread != GetCurrentThreadId())
			return std::nullopt;
		// The console command calls the game mode's version, so only the outer call counts.
		if (plugin->command_depth++ > 0 || !plugin->settings.guard_day)
			return std::nullopt;
		return PluginGuards::Guarded("SetTimeOfDay (before)", [&]() -> std::optional<BeforeCommand>
		{
			const Game game = FindGame(*plugin);
			if (!game)
				return std::nullopt;
			return BeforeCommand{game.state->DayNumberField(), game.clock->CurrentTimeField()};
		}, []() -> std::optional<BeforeCommand> { return std::nullopt; });
	}

	void AfterSetTime(const std::optional<BeforeCommand>& before, const FString* time)
	{
		PluginState* plugin = g_state.get();
		if (plugin == nullptr || plugin->game_thread != GetCurrentThreadId())
			return;
		if (plugin->command_depth > 0)
			--plugin->command_depth;
		if (!before || time == nullptr)
			return;
		PluginGuards::Guarded("SetTimeOfDay (after)", [&]
		{
			const Game game = FindGame(*plugin);
			const std::string text = time->ToString();
			const std::optional<double> target = ParseTimeOfDay(text);
			if (!game)
				return;
			if (!target)
			{
				Log::GetLog()->warn("SetTimeOfDay \"{}\" wasn't understood; the day number was left alone", text);
				return;
			}
			const int game_day = game.state->DayNumberField();
			const int day = ResolveDay(before->day, before->seconds, *target);
			// The clock variables follow a frame later; setting them now keeps day and time in step.
			game.clock->CurrentTimeField() = static_cast<float>(*target);
			game.clock->LastCurrentTimeField() = static_cast<float>(*target);
			SetDay(*plugin, game, day, *target);
			plugin->pin.Start(day, *target, game.now);
			plugin->meter.Reset();
			plugin->profile.Skip();
			Log::GetLog()->info("SetTimeOfDay {}: clock was at {:.0f}s on day {}; the game set day {}, kept at day {}",
				text, before->seconds, before->day, game_day, day);
		}, [] {});
	}

	DECLARE_HOOK(AShooterGameMode_SetTimeOfDay, void, AShooterGameMode*, const FString*);
	DECLARE_HOOK(UShooterCheatManager_SetTimeOfDay, void, UShooterCheatManager*, const FString*);

	void Hook_AShooterGameMode_SetTimeOfDay(AShooterGameMode* _this, const FString* time)
	{
		const auto before = BeforeSetTime();
		AShooterGameMode_SetTimeOfDay_original(_this, time);
		AfterSetTime(before, time);
	}

	void Hook_UShooterCheatManager_SetTimeOfDay(UShooterCheatManager* _this, const FString* time)
	{
		const auto before = BeforeSetTime();
		UShooterCheatManager_SetTimeOfDay_original(_this, time);
		AfterSetTime(before, time);
	}

	// ------------------------------------------------------------------------------------------
	// Before each network send: hold the day, correct the countdown
	// ------------------------------------------------------------------------------------------

	void HoldDay(PluginState& plugin, const Game& game)
	{
		if (!plugin.pin.Active())
			return;
		const double seconds = game.clock->CurrentTimeField();
		const std::optional<int> day = plugin.pin.Expected(seconds, game.now);
		const int shown = game.state->DayNumberField();
		if (!day || shown == *day)
			return;
		SetDay(plugin, game, *day, seconds);
		Log::GetLog()->info("The game moved to day {} after SetTimeOfDay; put back to day {}", shown, *day);
	}

	void CorrectCountdown(PluginState& plugin, const Game& game)
	{
		if (!plugin.settings.correct_countdown || !CycleRunning(plugin, game))
		{
			plugin.countdown.Reset();
			return;
		}
		const Rates rates = MeasuredRates(plugin, game);
		if (!rates.Valid())
			return; // the clock speed isn't measured yet (first seconds after a start)

		const IslandLayout& layout = plugin.layout;
		double& shown_end = At<double>(game.clock, layout.state_end);
		const double end = plugin.countdown.Update(game.now, At<double>(game.clock, layout.last_game_time),
			At<double>(game.clock, layout.schedule_end_game), rates);
		if (shown_end != end)
			shown_end = end;
	}

	DECLARE_HOOK(UWorld_BroadcastTickFlush, void, UWorld*, float);

	void Hook_UWorld_BroadcastTickFlush(UWorld* _this, float delta)
	{
		PluginState* plugin = g_state.get();
		if (plugin != nullptr && plugin->game_thread == GetCurrentThreadId())
		{
			PluginGuards::Guarded("Network send", [&]
			{
				if (_this != AsaApi::GetApiUtils().GetWorld())
					return;
				if (const Game game = FindGame(*plugin))
				{
					HoldDay(*plugin, game);
					CorrectCountdown(*plugin, game);
				}
			}, [] {});
		}
		UWorld_BroadcastTickFlush_original(_this, delta);
	}

	// ------------------------------------------------------------------------------------------
	// Measured speeds, kept between restarts so the countdown is right from the start
	// ------------------------------------------------------------------------------------------

	std::string PluginPath(const char* file)
	{
		return AsaApi::Tools::GetCurrentDir() + "/ArkApi/Plugins/" PROJECT_NAME "/" + file;
	}

	SavedSpeeds LoadSpeeds()
	{
		std::ifstream file(PluginPath("clock_speed.json"));
		if (!file.is_open())
			return {}; // nothing saved yet
		try
		{
			return ParseSpeeds(nlohmann::json::parse(file));
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->warn("clock_speed.json ignored, the clock will be measured again: {}", error.what());
			return {};
		}
	}

	// Checked once a minute; writes only when the speeds changed. A failure costs nothing but the
	// head start after the next restart.
	void SaveSpeeds(PluginState& plugin)
	{
		if (--plugin.seconds_to_save > 0)
			return;
		plugin.seconds_to_save = 60;
		const SavedSpeeds current{plugin.map, plugin.scales, plugin.meter.Day(), plugin.meter.Night()};
		if (!current.Usable() || !current.DiffersFrom(plugin.saved))
			return;
		plugin.saved = current; // even if writing fails, so a full disk isn't retried every minute
		try
		{
			const std::filesystem::path path(PluginPath("clock_speed.json"));
			const std::filesystem::path temporary(PluginPath("clock_speed.json.tmp"));
			{
				std::ofstream file(temporary, std::ios::trunc);
				file.exceptions(std::ios::failbit | std::ios::badbit);
				file << ToJson<nlohmann::json>(current).dump(2) << '\n';
			}
			std::filesystem::rename(temporary, path); // replaces the old file in one step
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->warn("clock_speed.json could not be saved: {}", error.what());
		}
	}

	std::string CurrentMap()
	{
		UWorld* world = AsaApi::GetApiUtils().GetWorld();
		if (world == nullptr)
			return {};
		FString name;
		world->GetMapName(&name);
		return name.ToString();
	}

	// ------------------------------------------------------------------------------------------
	// Once a second: measure the clock, announce, log
	// ------------------------------------------------------------------------------------------

	void Announce(const Settings& settings, const std::string& message, int minutes)
	{
		if (message.empty())
			return;
		// Passed as an argument, never as the format string, so braces can't upset the formatter.
		const std::wstring text = AsaApi::Tools::Utf8Decode(WithMinutes(message, minutes));
		AsaApi::GetApiUtils().SendChatMessageToAll(FString(AsaApi::Tools::Utf8Decode(settings.sender)), L"{}", text.c_str());
	}

	void UpdateShield(PluginState& plugin, const Game& game)
	{
		if (!plugin.settings.fast_shield)
		{
			plugin.shield.Release();
			return;
		}
		if (plugin.shield_failed || !plugin.shield.Ready())
			return;
		const bool was_active = plugin.shield.Active();
		const bool ok = PluginGuards::Guarded("Shield check", [&]
		{
			plugin.shield.Run(game.clock);
			return true;
		}, [] { return false; });
		if (!ok)
		{
			plugin.shield_failed = true;
			plugin.shield.Release();
			Log::GetLog()->error("General.FastShieldCheck is off until the config is reloaded; the game does the shield check itself");
		}
		else if (!was_active)
			Log::GetLog()->info("Shield check taken over from the game");
	}

	void OnTimer()
	{
		PluginState* plugin = g_state.get();
		if (plugin == nullptr)
			return;
		const Game game = FindGame(*plugin);
		if (!game)
			return;

		// Measurements made with other speed settings no longer apply.
		const std::array<float, 3> scales{game.state->DayCycleSpeedScaleField(),
			game.state->DayTimeSpeedScaleField(), game.state->NightTimeSpeedScaleField()};
		if (scales != plugin->scales)
		{
			plugin->scales = scales;
			plugin->meter = {};
			plugin->profile.Clear();
			plugin->map = CurrentMap();
			if (plugin->saved.AppliesTo(plugin->map, scales))
			{
				plugin->meter.Restore(plugin->saved.day, plugin->saved.night);
				Log::GetLog()->info("Clock speed restored from the last run");
			}
		}
		plugin->meter.Observe(game.now, game.clock->CurrentTimeField(), DayLayout(game.clock));
		plugin->profile.Observe(game.now, game.clock->CurrentTimeField());
		SaveSpeeds(*plugin);
		if (!plugin->net_hook_ready)
		{
			HoldDay(*plugin, game);
			CorrectCountdown(*plugin, game);
		}
		if (!plugin->layout.Found())
			return;
		UpdateShield(*plugin, game);

		const int state = At<int>(game.clock, plugin->layout.state);
		if (state != plugin->logged_state)
		{
			if (plugin->settings.log_changes)
				Log::GetLog()->info("Elemental Island: {} -> {} at {}", StateName(plugin->logged_state), StateName(state), ClockText(game));
			plugin->logged_state = state;
		}

		const Rates rates = MeasuredRates(*plugin, game);
		if (!CycleRunning(*plugin, game) || !rates.Valid())
		{
			plugin->announcer.Reset();
			return;
		}
		const double left = RealSeconds(At<double>(game.clock, plugin->layout.last_game_time),
			At<double>(game.clock, plugin->layout.schedule_end_game), rates);
		const Settings& settings = plugin->settings;
		const Announcement news = plugin->announcer.Update(state, left, settings.warning_minutes);
		if (!settings.warnings)
			return;
		switch (news.kind)
		{
		case Announcement::Opened: Announce(settings, settings.message_open, news.minutes); break;
		case Announcement::Warning: Announce(settings, settings.message_warning, news.minutes); break;
		case Announcement::ChargedNow: Announce(settings, settings.message_charged, 0); break;
		default: break;
		}
	}

	// ------------------------------------------------------------------------------------------
	// Config and commands
	// ------------------------------------------------------------------------------------------

	Settings LoadSettings()
	{
		const std::string path = PluginPath("config.json");
		std::ifstream file(path);
		if (!file.is_open())
			throw std::runtime_error("cannot open " + path);
		return ParseSettings(nlohmann::json::parse(file, nullptr, true, true)); // comments allowed
	}

	std::string Reload()
	{
		if (!g_state)
			return "ElementalIslandRepair: not running";
		try
		{
			g_state->settings = LoadSettings();
			g_state->shield_failed = false;
			Log::GetLog()->info("Config loaded");
			if (g_state->settings.fast_shield && !g_state->shield.Ready())
				return "ElementalIslandRepair: config reloaded, but FastShieldCheck was turned on after the plugin loaded; reload the plugin itself to use it";
			return "ElementalIslandRepair: config reloaded";
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->error("Config reload failed, old settings kept: {}", error.what());
			return std::string("ElementalIslandRepair: reload failed, old settings kept - ") + error.what();
		}
	}

	std::string Status()
	{
		if (!g_state)
			return "ElementalIslandRepair: not running";
		const Game game = FindGame(*g_state);
		if (!game)
			return "ElementalIslandRepair: the world isn't ready yet";

		const Rates rates = MeasuredRates(*g_state, game);
		std::string text = "ElementalIslandRepair: " + ClockText(game);
		char line[160];
		if (rates.Valid())
		{
			std::snprintf(line, sizeof line, "; full day %.2f real hours", RealSeconds(0.0, kDay, rates) / 3600.0);
			text += line;
		}
		else
			text += "; measuring the clock speed";

		const IslandLayout& layout = g_state->layout;
		if (!layout.Found())
			return text + "; no Elemental Island on this map";
		text += "; " + g_state->shield.Describe();
		text += std::string("; island ") + StateName(At<int>(game.clock, layout.state));
		if (!CycleRunning(*g_state, game))
			return text + " (cycle not running)";
		std::snprintf(line, sizeof line, ", %.1f real minutes left (players are sent %.1f)",
			RealSeconds(At<double>(game.clock, layout.last_game_time), At<double>(game.clock, layout.schedule_end_game), rates) / 60.0,
			(At<double>(game.clock, layout.state_end) - game.now) / 60.0);
		return text + line;
	}

	std::string CompareShield()
	{
		if (!g_state)
			return "ElementalIslandRepair: not running";
		const Game game = FindGame(*g_state);
		if (!game || !g_state->layout.Found())
			return "ElementalIslandRepair: no Elemental Island on this map, or the world isn't ready yet";
		const std::string text = "ElementalIslandRepair: " + PluginGuards::Guarded("CompareShield",
			[&] { return g_state->shield.Compare(game.clock); }, [] { return std::string("failed, see the log"); });
		Log::GetLog()->info("{}", text);
		return text;
	}

	std::string Calibrate()
	{
		if (!g_state)
			return "ElementalIslandRepair: not running";
		const Game game = FindGame(*g_state);
		if (!game)
			return "ElementalIslandRepair: the world isn't ready yet";

		const Rates layout = DayLayout(game.clock);
		const std::optional<CycleLength> cycle = g_state->profile.Measure(layout);
		if (!cycle)
			return "ElementalIslandRepair: needs to see some daylight and some night first";

		const Settings& settings = g_state->settings;
		char line[320];
		std::snprintf(line, sizeof line,
			"ElementalIslandRepair%s: measured %.0f%% of a day; daylight %.2f h, night %.2f h; wanted %.2f and %.2f. "
			"Set DayTimeSpeedScale=%.6f and NightTimeSpeedScale=%.6f, keep DayCycleSpeedScale=%.6f",
			cycle->coverage < 0.95 ? " (provisional)" : "", cycle->coverage * 100.0, cycle->daylight_hours,
			cycle->night_hours, settings.daylight_hours, settings.night_hours,
			game.state->DayTimeSpeedScaleField() * cycle->daylight_hours / settings.daylight_hours,
			game.state->NightTimeSpeedScaleField() * cycle->night_hours / settings.night_hours,
			game.state->DayCycleSpeedScaleField());
		std::string text = line;

		const std::vector<std::string> times = SyncTimes(settings.daylight_hours, settings.night_hours, layout);
		if (!times.empty())
		{
			text += ". Clock at each real hour of the cycle:";
			for (const std::string& time : times)
				text += " " + time;
		}
		Log::GetLog()->info("{}", text);
		return text;
	}

	template <std::string (*Run)()>
	void ConsoleHandler(APlayerController* controller, FString* /*command*/, bool /*write_to_log*/)
	{
		auto* player = static_cast<AShooterPlayerController*>(controller);
		if (player == nullptr || !player->bIsAdmin()())
			return;
		const std::wstring reply = AsaApi::Tools::Utf8Decode(Run());
		AsaApi::GetApiUtils().SendServerMessage(player, FColorList::Green, L"{}", reply.c_str());
	}

	template <std::string (*Run)()>
	void RconHandler(RCONClientConnection* connection, RCONPacket* packet, UWorld* /*world*/)
	{
		FString reply(Run());
		connection->SendMessageW(packet->Id, 0, &reply);
	}

	// Installs a hook the plugin can run without: logs and returns an empty guard if it fails.
	template <class Detour, class Original>
	PluginGuards::HookGuard TryHook(const char* name, Detour detour, Original** original)
	{
		try
		{
			return PluginGuards::HookGuard(name, detour, original);
		}
		catch (const std::exception& error)
		{
			Log::GetLog()->warn("{}", error.what());
			return {};
		}
	}
} // namespace

extern "C" __declspec(dllexport) void Plugin_Init()
{
	Log::Get().Init(PROJECT_NAME);

	auto state = std::make_unique<PluginState>();
	state->game_thread = GetCurrentThreadId();
	try
	{
		state->settings = LoadSettings();
	}
	catch (const std::exception& error)
	{
		Log::GetLog()->error("Config not loaded, using the built-in defaults: {}", error.what());
	}
	state->saved = LoadSpeeds();
	if (state->settings.fast_shield)
		state->shield.RequireSymbols();

	state->game_mode_hook = TryHook("AShooterGameMode.SetTimeOfDay(FString&)",
		&Hook_AShooterGameMode_SetTimeOfDay, &AShooterGameMode_SetTimeOfDay_original);
	state->cheat_hook = TryHook("UShooterCheatManager.SetTimeOfDay(FString&)",
		&Hook_UShooterCheatManager_SetTimeOfDay, &UShooterCheatManager_SetTimeOfDay_original);
	if (!state->game_mode_hook.Installed() && !state->cheat_hook.Installed())
		Log::GetLog()->error("SetTimeOfDay can't be watched: it will still move the day number");

	state->net_hook = TryHook("UWorld.BroadcastTickFlush(float)",
		&Hook_UWorld_BroadcastTickFlush, &UWorld_BroadcastTickFlush_original);
	state->net_hook_ready = state->net_hook.Installed();
	if (!state->net_hook_ready)
		Log::GetLog()->warn("Correcting the countdown once a second instead; it may flicker for players");

	auto& registrations = state->registrations;
	registrations.push_back(PluginGuards::ConsoleCommand(kReloadCommand, &ConsoleHandler<&Reload>));
	registrations.push_back(PluginGuards::RconCommand(kReloadCommand, &RconHandler<&Reload>));
	registrations.push_back(PluginGuards::ConsoleCommand(kStatusCommand, &ConsoleHandler<&Status>));
	registrations.push_back(PluginGuards::RconCommand(kStatusCommand, &RconHandler<&Status>));
	registrations.push_back(PluginGuards::ConsoleCommand(kCalibrateCommand, &ConsoleHandler<&Calibrate>));
	registrations.push_back(PluginGuards::RconCommand(kCalibrateCommand, &RconHandler<&Calibrate>));
	registrations.push_back(PluginGuards::ConsoleCommand(kCompareCommand, &ConsoleHandler<&CompareShield>));
	registrations.push_back(PluginGuards::RconCommand(kCompareCommand, &RconHandler<&CompareShield>));
	registrations.push_back(PluginGuards::TimerCallback("ElementalIslandRepair.Timer", &OnTimer));

	g_state = std::move(state);
}

extern "C" __declspec(dllexport) void Plugin_Unload()
{
	g_state.reset();
}
