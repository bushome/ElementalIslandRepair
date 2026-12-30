# ElementalIslandRepair (ASA)

An [AsaApi](https://github.com/bushome/AsaApi) plugin for ARK: Survival Ascended servers running Dragontopia.

## What it does

- **Day guard:** `SetTimeOfDay` adds a day every time it runs, and the island counts days, so each clock sync
  skips its schedule ahead. With the plugin the time changes and the day stays put. Crossing midnight still
  counts: of today, yesterday and tomorrow, the plugin picks the day that moves the clock least.
- **Countdown:** the game's own estimate ignores the server's day length settings. The plugin measures how
  fast the clock really runs, by day and by night, and sends players the real time left.
- **Warnings:** chat messages when the shield drops, before the island starts charging, and once it has charged.

- **Shield check (optional, off):** once a second the game looks for everyone inside the shield, about 18 ms on
  a busy map, nearly all of it spent on wild creatures, which can't be charged. With `FastShieldCheck` the
  plugin does that check instead and only asks for players and tamed creatures.

It never changes the island's state: the game still decides when the island opens and charges. On maps
without the island only the day guard does anything.

The measured speeds are kept in `clock_speed.json` in the plugin's folder, so the countdown is right as soon
as the server is up. The first time, or after a change of map or speed settings, the plugin needs about 20
seconds to measure the clock, and estimates day from night (or night from day) until it has seen both.

## Build

**Shared API checkout (optional):** the project builds against `extern\AsaApi` by default. To use one shared
AsaApi checkout instead, set the MSBuild property `AsaApiDir` to that folder, for example in a
`Directory.Build.props` above the repo.

Visual Studio 2026 with "Desktop development with C++" (v145 toolset). Initialise the submodule, build
`AsaApi.sln` (**Release / x64**) so `out_lib\AsaApi.lib` exists, then build `ElementalIslandRepair.sln`
(**Release / x64**). The result is `out\ElementalIslandRepair\`.

## Install

**VC++ runtime:** built with the v145 toolset and `_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR`, the same as AsaApi.
If the server reports a missing `msvcp140.dll` entry point, update the runtime DLLs in
`ShooterGame\Binaries\Win64` (see [ASABinaries](https://github.com/bushome/ASABinaries)).

Copy `out\ElementalIslandRepair` to `ShooterGame\Binaries\Win64\ArkApi\Plugins\` and start the server. To update a
running server, drop in `ElementalIslandRepair.dll.arkapi`.

## config.json

Comments are allowed. `config.commented.json` holds the same values with an explanation of each.

| Setting | Default | Meaning |
|---|---|---|
| `General.GuardDayNumber` | `true` | Keep `SetTimeOfDay` from adding a day. |
| `General.CorrectCountdown` | `true` | Send players the real time left. |
| `General.LogStateChanges` | `true` | Log each island state change with the in-game day and time. |
| `General.FastShieldCheck` | `false` | Do the shield's once-a-second check in place of the game. Turning it on needs the plugin itself reloaded; `false` and a config reload hands it back to the game. |
| `Warnings.Enabled` | `true` | Send the chat messages. |
| `Warnings.Sender` | `Elemental Island` | Sender name. |
| `Warnings.MinutesBeforeCharge` | `[15, 5, 1]` | Real minutes before charging starts. |
| `Warnings.OpenMessage`, `WarningMessage`, `ChargedMessage` | | Texts; `{minutes}` is the real minutes left. `""` turns one off. |
| `Calibration.DaylightHours`, `NightHours` | `4.0`, `2.0` | Wanted real hours, used by `Calibrate` only. |

## Commands

RCON, or the in-game console as an admin.

| Command | What it does |
|---|---|
| `ElementalIslandRepair.Reload` | Reloads the config. If it has a mistake, the old settings stay. |
| `ElementalIslandRepair.Status` | In-game day and time, measured day length, who does the shield check and what it costs, island state and time left. |
| `ElementalIslandRepair.CompareShield` | With `FastShieldCheck` on: runs the game's full search and the plugin's side by side, without charging anyone, and reports the time of each and anyone the plugin's would miss (should be 0). Causes a short hiccup. |
| `ElementalIslandRepair.Calibrate` | Measured daylight and night, and the speed settings that give the wanted cycle. |

## Calibrating the day length

Works on any map with a normal day cycle; the island isn't needed.

1. Let the server run through one full in-game day with its usual load.
2. Run `ElementalIslandRepair.Calibrate`. It says `provisional` until 95% of the day has been measured.
3. Put the two values it prints in that map's `GameUserSettings.ini` and restart.
4. Repeat once to check. Every map needs its own values.

It also prints the time the clock should show at each real hour of the cycle, for scheduled `SetTimeOfDay`
commands. Measurements start over after a restart or when the speed settings change.

## Troubleshooting

| Log line | Meaning |
|---|---|
| `SetHook failed for ...SetTimeOfDay...` | One of the two watched functions is unavailable. The other is usually enough. |
| `SetHook failed for UWorld.BroadcastTickFlush` | The countdown is corrected once a second instead and may flicker. |
| `General.FastShieldCheck is off until the config is reloaded` | The line above it says why. The game does its own check again. |
| `Elemental Island not found on this map` | Not Dragontopia, or a game update renamed the island's variables. |

## Tests

`tests\logic_tests.cpp` tests `src\ClockLogic.h` without the game; the build line is at the top of the file.
