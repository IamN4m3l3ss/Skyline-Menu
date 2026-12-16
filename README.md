# Skyline Menu (Alpha)

In-game mod menu, a plugin for [VISE](https://github.com/letilav0/VISE). It works next to other VISE mods.

<img src="images/menu.png" alt="The menu, Player tab" height="430"> <img src="images/chams.png" alt="Chams: purple in sight, pink behind cover, with weak spots" height="430">

*Right: chams coloured based of visibility, with weak spots.*

<img src="images/silent-aim.webp" alt="Silent aim hitting people behind a closed garage door" width="840">

*Silent aim + Wallbang.*

## Features

- **Player:** god mode, infinite stamina and Focus, no ragdoll, invisible, heal, never wanted, wanted level, ignored by police or everyone, fitness stats and levels, outfits (experimental)
- **Vehicle:** spawn any of 289 vehicles with a preview, stored vehicles, god mode, repair, unlock, remove tracker, speed, boost
- **Combat:** silent aim with bone priority, also through walls, no spread, no recoil, infinite ammo, no reload, one-hit kills, explosive rounds
- **Chams and ESP:** real body shape through walls, coloured by type, health or visibility, weak spots, glow, fill and outline settings, distance, dangerous animals
- **View:** first person, separate field of view on foot and in vehicles, custom crosshair
- **World:** teleport to waypoint, time, weather
- **Story:** money, Jason and Lucia's relationship, criminal profiles
- **Radio:** your own music with playlists, also as a station in the car radio
- **Settings:** hotkeys for any item and for the menu itself (keyboard or controller), menu size and colour

## Install

Download `Skyline.zip` from [Releases](https://github.com/IamN4m3l3ss/Skyline-Menu/releases).

1. Install [VISE](https://github.com/letilav0/VISE/releases).
2. Close the game.
3. Put everything from `Skyline.zip` into VISE's `plugins` folder.

For a new version of Skyline, repeat step 3.

**Coming from v0.1.0?** Delete `mods/skyline.dll` in the game folder first. To keep your settings, move the folder `mods/skyline` into VISE's `plugins` folder.

## Use

Open the menu with **F4**, or **RB + D-pad left** on a controller. If VISE's own menu uses the same buttons, Skyline picks others and tells you. You can change them in Settings. Switch tabs with Q / E or LB / RB.

Music for Skyline Radio goes into `plugins/skyline/music/` (MP3, FLAC, WAV).

## Build

Needs `cmake`, `ninja` and `mingw-w64` (with C++23).

```
./build.sh release
```

This makes `Skyline.zip` in `build-stable/release/`. `./build.sh` alone builds the debug version, for working on Skyline itself. Where everything is: [src/README.md](src/README.md).

[modloader](modloader/README.md) is the mod loader Skyline used before, kept for whoever can use it.

## Credits

- [VISE](https://github.com/letilav0/VISE) (MIT) and [openRAGE natives](https://github.com/openRAGE-org/gta6-natives) (CC0): native database, see `db/NOTICE.md`
- Kerosene by ACDevkit (MIT): research several features follow
- Save Garage by NotHGM: outfit and fitness research
- Dear ImGui, Zydis, miniaudio, nlohmann/json, Barlow font: licences in `third_party/`
