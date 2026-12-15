# Skyline Menu

In-game menu for GTA VI (Xbox Series build **1.0.2.1** only) running under LARP on Linux (Wine / Proton).
No game files are included.

<img src="images/menu.png" alt="The menu, Player tab" height="430"> <img src="images/chams.png" alt="Chams: purple in sight, pink behind cover, with weak spots" height="430">

*Right: chams coloured by visibility, with weak spots.*

<img src="images/silent-aim.webp" alt="Silent aim hitting people behind a closed garage door" width="840">

*Silent aim with Through Walls, shooting people behind a closed garage door.*

## Features

- **Player:** god mode, infinite stamina and Focus, no ragdoll, invisible, heal, never wanted, wanted level, ignored by police or everyone, outfits and fitness levels (both experimental)
- **Vehicle:** spawn any of 289 vehicles with a preview, stored vehicles, god mode, repair, unlock, remove tracker, speed, boost
- **Combat:** silent aim with bone priority, also through walls, no spread, no recoil, infinite ammo, no reload, one-hit kills, explosive rounds
- **Chams and ESP:** real body shape through walls, coloured by type, health or visibility, weak spots, glow, fill and outline settings, distance, dangerous animals
- **View:** first person, separate field of view on foot and in vehicles, custom crosshair
- **World:** teleport to waypoint, time, weather
- **Story:** money, Jason and Lucia's relationship, criminal profiles
- **Radio:** your own music with playlists, also as a station in the car radio
- **Settings:** hotkeys for any item (keyboard or controller), menu size and colour, GPU snapshot

## Build

Needs `cmake`, `ninja` and `mingw-w64` (with C++23).

```
./build.sh
```

## Install

Close the game, then:

```
./install.sh <LARP mods folder> <GTA VI game folder>
```

LARP loads DLLs from the `mods` folder next to `larp.exe` or one folder above it.

## Use

Open the menu with **F4**, or **RB + D-pad left** on a controller. Switch tabs with Q / E or LB / RB.

Music for Skyline Radio goes into `<game folder>/skyline/music/` (MP3, FLAC, WAV).

## Credits

- [VISE](https://github.com/letilav0/VISE) (MIT) and [openRAGE gta6-natives](https://github.com/openRAGE-org/gta6-natives) (CC0): native database, see `db/NOTICE.md`
- Kerosene by ACDevkit (MIT): research several features follow
- Save Garage by NotHGM: outfit and fitness research
- Dear ImGui, Zydis, miniaudio, nlohmann/json, Barlow font: licences in `third_party/`
