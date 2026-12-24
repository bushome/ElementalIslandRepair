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

Status: version 1.4, first release. Tested on a test server through a full open and charge cycle, with scheduled clock syncs.

| Folder | Game | Server API (submodule) |
|---|---|---|
| [`ASA`](ASA/README.md) | ARK: Survival Ascended | [AsaApi](https://github.com/bushome/AsaApi) at `ASA/extern/AsaApi` |

There is no ASE version: Dragontopia and Elemental Island only exist in ARK: Survival Ascended.
