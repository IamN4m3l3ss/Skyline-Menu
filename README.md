# Skyline Menu (Alpha)

In-game mod menu. Works with [VISE](https://github.com/letilav0/VISE) next to your other VISE mods, or without it.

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

Close the game and pick **one** of these. The downloads are in [Releases](https://github.com/IamN4m3l3ss/Skyline-Menu/releases).

| You use | Download | Put everything from it into |
| --- | --- | --- |
| [VISE](https://github.com/letilav0/VISE/releases) | `Skyline.zip` | VISE's `plugins` folder |
| Something with its own `mods` folder | `Skyline.zip` | that `mods` folder |
| Neither | `Skyline-with-modloader.zip` | the game folder, see below |

**With the mod loader:** first rename `Bink2Scarlett.dll` in the game folder to `Bink2ScarlettHooked.dll` (only once), then put in the files from the zip. Other `.dll` and `.asi` mods go into the `mods` folder too. More: [modloader](modloader/README.md).

For a new version of Skyline, replace the files.

**Coming from v0.1.0?** Delete `mods/skyline.dll`, the file is called `skyline.asi` now. Your settings are in the `skyline` folder next to it: keep the two together.

## Use

Open the menu with **F4**, or **RB + D-pad left** on a controller. If VISE's own menu uses the same buttons, Skyline picks others and tells you. You can change them in Settings. Switch tabs with Q / E or LB / RB.

Music for Skyline Radio goes into the `music` folder in the `skyline` folder (MP3, FLAC, WAV).

## Build

Needs `cmake`, `ninja` and `mingw-w64` (with C++23).

```
./build.sh release
```

This makes both zips in `build-stable/release/`. `./build.sh` alone builds the debug version, for working on Skyline itself. Where everything is: [src/README.md](src/README.md).

## Credits

- [VISE](https://github.com/letilav0/VISE) (MIT) and [openRAGE natives](https://github.com/openRAGE-org/gta6-natives) (CC0): native database, see `db/NOTICE.md`
- Kerosene by ACDevkit (MIT): research several features follow
- Save Garage by NotHGM: outfit and fitness research
- Dear ImGui, Zydis, miniaudio, nlohmann/json, Barlow font: licences in `third_party/`
