```
 _____ _                           _        _   _____     _                 _  ______                 _
|  ___| |                         | |      | | |_   _|   | |               | | | ___ \               (_)
| |__ | | ___ _ __ ___   ___ _ __ | |_ __ _| |   | | ___ | | __ _ _ __   __| | | |_/ /___ _ __   __ _ _ _ __
|  __|| |/ _ \ '_ ` _ \ / _ \ '_ \| __/ _` | |   | |/ __|| |/ _` | '_ \ / _` | |    // _ \ '_ \ / _` | | '__|
| |___| |  __/ | | | | |  __/ | | | || (_| | |  _| |\__ \| | (_| | | | | (_| | | |\ \  __/ |_) | (_| | | |
\____/|_|\___|_| |_| |_|\___|_| |_|\__\__,_|_|  \___/___/|_|\__,_|_| |_|\__,_| \_| \_\___| .__/ \__,_|_|_|
                                                                                         | |
              _.-""""-._                                                                 |_|
            .'   shield  '.
           /      /\       \
          |   ___/  \___    |
     ~~~~~~~~~~~~~~~~~~~~~~~~~~~~
```

Server plugin for the Dragontopia map. It keeps Elemental Island's shutdowns on schedule when the server
clock is synced with `SetTimeOfDay`, sends players an accurate countdown, and warns them in chat before
the island charges.

Status: version 1.6 adds the optional `FastShieldCheck` (off by default). It was tested on a Dragontopia test
server on 2026-12-30 (UTC), including handing the check back to the game, but not yet through a charge. Version 1.4
was verified on a live Dragontopia server on 2026-12-24 (UTC) through a full open and charge cycle, with hourly
clock syncs, including across midnight.

**Last maintenance release before the server API's fmt/spdlog update.** Version 1.6 works on every API version and
fork that uses the old spdlog 0.16 / fmt 4.1, and stays available under Releases. The updated API is planned to keep
loading plugins built for the old one. Once the next version of this plugin is out, 1.6 is marked as deprecated and
gets no more patches.

| Folder | Game | Server API (submodule) |
|---|---|---|
| [`ASA`](ASA/README.md) | ARK: Survival Ascended | [AsaApi](https://github.com/bushome/AsaApi) at `ASA/extern/AsaApi` |

There is no ASE version: Dragontopia and Elemental Island only exist in ARK: Survival Ascended.
