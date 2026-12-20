# Skyline for PengVIn

This branch is Skyline rebuilt for [PengVIn](https://radicle.network/nodes/seed.pipapo.org/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b) only:
a new core and tooling, with the same menu, tabs, themes, speedometers and Lua scripting.
Features come over from `main` one at a time, each checked in the game first.

## Build

Needs gcc 13+ (or clang 17+), CMake and Ninja.

```sh
./build.sh        # build/Skyline-PengVIn.zip
./build.sh dev    # build-dev/out: skyline.so + skyline.core.so (loaded again when it changes)
```

## Install

Unpack the zip into PengVIn's mods folder and turn Skyline on on the **Mods** page.
Open the menu with F9, or RB + D-pad right on a controller.

## Writing scripts and themes

[LUA.md](LUA.md) and [THEMES.md](THEMES.md).

## Licence

MIT ([LICENSE](LICENSE)). Third-party licences are in `third_party/` and `db/`.
