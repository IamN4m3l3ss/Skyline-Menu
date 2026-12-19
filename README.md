<p align="center"><img src="images/listing/banner.png" alt="Skyline mod menu" width="100%"></p>

<p align="center">
  <b>An in-game mod menu.</b> Works from a <code>mods</code> folder, with <a href="https://github.com/letilav0/VISE">VISE</a>, and on <a href="https://radicle.network/nodes/seed.pipapo.org/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b">PengVIn</a>.<br>
  <a href="https://github.com/IamN4m3l3ss/Skyline-Menu/releases/latest"><b>Download</b></a> · <a href="#install">Install</a> · <a href="LUA.md">Lua scripts</a> · <a href="THEMES.md">Themes</a>
</p>

> Alpha: things can break between versions. Back up your saves.

## Chams and aim

<img src="images/listing/chams.jpg" alt="Chams: the real body shape through a wall, purple in sight, pink behind cover, yellow weak spots" width="100%">

<img src="images/silent-aim.webp" alt="Silent aim hitting people behind a closed garage door" width="100%">

*Silent aim with wallbang: the shot finds the bone you pick, through cover.*

## Vehicles and HUD

<img src="images/listing/in-game.jpg" alt="Stored vehicles with a live preview of the car" width="100%">

<img src="images/listing/speedometers.jpg" alt="Six speedometer styles: Modern, Street, Minimal, Race Dash, Classic, Neon Ring" width="100%">

## Make it yours

<img src="images/listing/scripts-themes.jpg" alt="A Lua script next to the menu in three themes" width="100%">

Lua scripts go into `skyline/scripts` and load by themselves. They can call any native, add their own items and pages
to the Scripts tab, draw on screen and add speedometer styles: [LUA.md](LUA.md), example in `scripts/example.lua`.

Themes go into `skyline/themes` and are picked in Settings: colours, a banner picture, fonts and layout.
[THEMES.md](THEMES.md), examples in `themes/`.

## Every tab

<img src="images/listing/menu-1.png" alt="Player, Vehicle and Combat tabs" width="100%">
<img src="images/listing/menu-2.png" alt="View, World and Radio tabs" width="100%">

## Features

- **Player:** god mode, infinite stamina and Focus, no ragdoll, invisible, heal, never wanted, wanted level, ignored by police or everyone, fitness stats and levels, outfits (experimental)
- **Vehicle:** spawn any of 289 vehicles with a preview, stored vehicles, god mode, repair, refuel, flip upright, unlock, remove tracker, infinite fuel and nitro, speed, boost
- **Combat:** silent aim with bone priority, also through walls, no spread, no recoil, infinite ammo, no reload, one-hit kills, explosive rounds
- **Chams and ESP:** real body shape through walls, coloured by type, health or visibility, weak spots, glow, fill and outline settings, distance, dangerous animals
- **View:** first person, separate field of view on foot and in vehicles, custom crosshair
- **World:** teleport to waypoint, time, weather
- **Story:** money, Jason and Lucia's relationship, criminal profiles
- **Radio:** your own music with playlists, also as a station in the car radio with song name and cover
- **HUD:** speedometer with RPM and gear, six styles, size and position
- **Settings:** hotkeys for any item and for the menu itself (keyboard or controller), menu size, colour and themes
- **Scripts:** Lua scripts with their own menu items, drawing and speedometer styles ([LUA.md](LUA.md))
- **Themes:** your own colours, banner picture, fonts and layout ([THEMES.md](THEMES.md))

## Install

Download one zip from [Releases](https://github.com/IamN4m3l3ss/Skyline-Menu/releases/latest) and close the game.

### In a `mods` folder: `Skyline.zip`

Put everything from the zip into the `mods` folder of what you start the game with.

### With VISE: `Skyline-VISE.zip`

Put everything from the zip into VISE's `plugins` folder.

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
- Dear ImGui, Zydis, miniaudio, nlohmann/json, Lua, stb_image, Barlow font: licences in `third_party/`

## License

[MIT](LICENSE). Third-party parts keep their own licences.
