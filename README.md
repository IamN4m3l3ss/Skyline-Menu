# Skyline Menu (Alpha)

In-game mod menu. Works on its own, with [VISE](https://github.com/letilav0/VISE), and on [PengVIn](https://radicle.network/nodes/seed.pipapo.org/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b).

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

Download one zip from [Releases](https://github.com/IamN4m3l3ss/Skyline-Menu/releases/latest) and close the game.

### Just the menu: `Skyline-with-modloader.zip`

1. In the game folder, rename `Bink2Scarlett.dll` to `Bink2ScarlettHooked.dll`. You only do this once.
2. Put everything from the zip into the game folder.

Other `.dll` and `.asi` mods go into the `mods` folder too.

### With VISE: `Skyline.zip`

Put everything from the zip into VISE's `plugins` folder.

Does what you start the game with have its own `mods` folder? Then you can use this zip there too.

### On PengVIn: `Skyline-PengVIn.zip`

1. Put the `skyline` folder into PengVIn's mods folder.
2. Turn Skyline on in the launcher, on the **Mods** page.

This one is new and has no chams.

### Update

Replace the files with the new ones, your settings are kept. Never use two of these at the same time.

## Use

| | Keyboard | Controller |
| --- | --- | --- |
| Open the menu | F4 (PengVIn: F9) | RB + D-pad left (PengVIn: right) |
| Switch tabs | Q / E | LB / RB |
| Give an item a hotkey | F3 (PengVIn: F8) | Y |

You can change the open keys in Settings. If VISE's menu uses the same ones, Skyline picks others and tells you.

Music for Skyline Radio (MP3, FLAC, WAV) goes into `skyline/music`, or pick a folder in the Radio tab.

## Build

Needs `cmake`, `ninja` and `mingw-w64` (with C++23), or for PengVIn just GCC.

```
./build.sh release
./build.sh pengvin
```

The zips end up in `build-stable/release/` and `build-pengvin/`. `./build.sh` alone builds the debug version, for working on Skyline itself. Where everything is: [src/README.md](src/README.md).

## Credits

- [VISE](https://github.com/letilav0/VISE) (MIT) and [openRAGE natives](https://github.com/openRAGE-org/gta6-natives) (CC0): native database, see `db/NOTICE.md`
- Kerosene by ACDevkit (MIT): research several features follow
- Save Garage by NotHGM: outfit and fitness research
- Dear ImGui, Zydis, miniaudio, nlohmann/json, Barlow font: licences in `third_party/`
