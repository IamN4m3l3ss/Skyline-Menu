<p align="center"><img src="images/logo-wide.png" alt="Skyline mod menu" width="100%"></p>

<p align="center">
  <b>An in-game mod menu for <a href="https://radicle.network/nodes/seed.pipapo.org/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b">PengVIn</a>.</b><br>
  <a href="https://github.com/IamN4m3l3ss/Skyline-Menu/releases/latest"><b>Download</b></a> · <a href="#install">Install</a> · <a href="#use">Use</a> · <a href="LUA.md">Lua scripts</a> · <a href="THEMES.md">Themes</a>
</p>

> Alpha: things can break between versions. Back up your saves.

## Chams

<img src="images/listing/chams.jpg" alt="Chams: the real body shape through a wall, purple in sight, pink behind cover, yellow weak spots" width="100%">

The real body shape of the people around you, drawn through walls. Coloured by type, by health, or by whether you can
see them. Weak spots, glow, fill and outline can be set.

## Skyline Station

Your own music as a station on the car's radio wheel. It plays through the game's own radio, so it fades and mixes like
the other stations, and the wheel shows the song's name and cover. MP3, FLAC and WAV; each folder is a playlist; a
10-band EQ. On foot, Skyline Radio plays the same music by itself.

## Speedometers

<img src="images/listing/Skyline-Speedometers.webp" alt="Six speedometer styles: Sport, Street, Minimal, Race Dash, Classic, Tuner" width="100%">

Six styles. The rev needle uses the car's real rev limiter and shift points; turbo, nitro and fuel gauges show up when
the car has them. Size, position, glow, shadows and every colour can be changed, and Lua scripts can add styles.

## Car customization

Parts, paint, wraps, finishes, rims, tyres, stances, neon and interior: what the game's own shops sell for the car you're
in, plus any colour from a picker. On a car you own, changes go into the game's own record of that car. Any car can be
saved to My Cars with all its parts and spawned whenever you like.

## Vehicles

<img src="images/listing/in-game.jpg" alt="Stored vehicles with a live preview of the car" width="100%">

Spawn any of 289 vehicles with a live preview. Your stored vehicles come back with every part fitted.

## Make it yours

<img src="images/listing/scripts-themes.jpg" alt="A Lua script next to the menu in different colours" width="100%">

**Lua scripts** go into the `scripts` folder and load by themselves. They can call natives, add items and pages to the
Scripts tab, draw on screen and add speedometer styles. Lua itself is limited to files inside the scripts folder, no
programs and no native libraries, but a script can change the game's memory: only run scripts you trust. See
[LUA.md](LUA.md) and `scripts/example.lua`.

**Themes** go into the `themes` folder and are picked in Settings: colours, a banner picture, fonts and layout.
See [THEMES.md](THEMES.md).

## Every tab

<img src="images/listing/menu-1.png" alt="Player, Vehicle and Combat tabs" width="100%">
<img src="images/listing/menu-2.png" alt="View, World and Radio tabs" width="100%">

## Features

- **Player:** god mode, infinite stamina and Focus, no ragdoll, invisible, heal, armour, never wanted, wanted level,
  ignored by police or everyone, noclip, super jump, run and swim speed, fitness stats and levels, outfits
- **Vehicle:** customization, My Cars, spawner with preview, stored vehicles, repair, refuel, flip upright, unlock, remove tracker, god mode,
  bulletproof tyres, stay on bike, infinite fuel and nitro, speed, drift mode, horn boost, vehicle fly
- **Combat:** weapon spawner, infinite ammo, no reload, silent aim with body part priority (also through walls),
  trigger bot, no spread, no recoil, rapid fire, one-hit kills, explosive rounds
- **View:** first person (also in vehicles), field of view per view, ped ESP and chams, crosshair
- **World:** teleport to waypoint, saved places, back to last spot, pedestrian and traffic density, time, weather
- **Story:** wallet and bank, Jason and Lucia's relationship, criminal profiles
- **Radio:** Skyline Radio and Skyline Station, playlists, shuffle, EQ
- **Settings:** hotkeys for any item and for opening the menu (keyboard or controller), menu size, position, colours
  and themes

## Install

**From PengVIn's mod browser:** Skyline is in the community catalog. To get it straight from here instead, add
`https://github.com/IamN4m3l3ss/Skyline-Menu` as a source on the **Mods** page.

**By hand:**

1. Download `Skyline-PengVIn.zip` from [Releases](https://github.com/IamN4m3l3ss/Skyline-Menu/releases/latest).
2. Put the `skyline` folder from it into PengVIn's mods folder.
3. Turn Skyline on in the launcher, on the **Mods** page.

To update, replace the `skyline` folder. Your settings are kept.

## Use

| | Keyboard | Controller |
| --- | --- | --- |
| Open the menu | F9 | RB + D-pad right |
| Switch tabs | Q / E | LB / RB |
| Give an item a hotkey | F8 | Y |

The open keys can be changed in Settings.

Skyline keeps its files in `.pengvin/data/skyline` in the mods folder: `music` (one folder per playlist), `scripts`,
`themes` and `settings`. Its log is `.pengvin/logs/skyline.log`.

## Next to other mods

At start Skyline compares every game function it uses with the bytes it expects. If one differs (another game version,
or another mod's patch), the features that need it switch off with the reason in the log, and the rest keep working.
Its hooks go through PengVIn's shared detours, so other mods can hook the same functions. Skyline Station is added next
to the game's stations and next to stations other mods add, without replacing any.

## Build

Needs GCC 13+ (or Clang 17+), CMake, Ninja and the Vulkan headers, 1.4.346 or newer. If your system's package is older,
get them from [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) and set
`export VULKAN_SDK=<folder>` before building.

```sh
./build.sh        # build/Skyline-PengVIn.zip
./build.sh dev    # build-dev/out: skyline.so + skyline.core.so (reloaded while the game runs)
```

## Credits

- [VISE](https://github.com/letilav0/VISE) (MIT) and [openRAGE natives](https://github.com/openRAGE-org/gta6-natives) (CC0):
  native database, see `db/NOTICE.md`
- [Kerosene](https://github.com/ACDevkit/Kerosene) and [ViceHook](https://github.com/ACDevkit/vicehook) by ACDevkit (MIT):
  research several features follow, such as vehicle spawning, outfits and money
- [first-person-native](https://github.com/ChuangHoward902/gta6-fov-wheel) by ChuangHoward902 (MIT): the first person switch
- [gta6master](https://github.com/oakboat/gta6master) by oakboat (MIT): the relationship and criminal profiles
- [gta6-mod-sdk](https://github.com/KillianG/gta6-mod-sdk) by KillianG (MIT) and
  [Worldsmith](https://git.gtahub.st/WorldSmith/WorldSmithTrainerVI) (GPL-3.0): how the wallet and payments work, through
  Kerosene's notes
- [Save Garage](https://github.com/NotHGM/save-garage) by NotHGM (GPL-3.0): outfit and item ids, how fitness levels are saved, and
  how bought car parts are stored
- [Custom Radio](https://github.com/Atitla/pengvin-custom-radio) by Atitla (GPL-3.0),
  [Desktop Radio](https://github.com/Moosky73/desktop-radio) by Moosky73 (GPL-3.0) and Nubston Radio Manager: how a station
  gets onto the radio wheel
- Dear ImGui, Zydis, miniaudio, nlohmann/json, Lua, stb_image, Barlow font: licences in `third_party/`

From the GPL projects Skyline uses facts only (ids, layouts, how the game behaves), no code.

## Licence

[MIT](LICENSE). Third-party parts keep their own licences.
