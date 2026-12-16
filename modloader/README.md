# Mod loader (archived)

Skyline doesn't use this anymore: it is a plugin for [VISE](https://github.com/letilav0/VISE) now. It works, and is here for whoever can use it.

Loads every `.dll` and `.asi` in the `mods` folder in the game folder.

```
<game folder>/
  Bink2Scarlett.dll         the mod loader
  Bink2ScarlettHooked.dll   the game's own file, renamed
  mods/
    SomeMod.dll
    OtherMod.asi
    modloader.log
```

## Install

Close the game, then run `./install.sh <game folder>`. Or by hand: rename the game's `Bink2Scarlett.dll` to
`Bink2ScarlettHooked.dll`, and copy the `Bink2Scarlett.dll` from here into the game folder.

`./install.sh <game folder> remove` undoes it.

## A mod doesn't work?

Look in `mods/modloader.log`. It has a line for each mod: `loaded`, or `FAILED` with the Windows error number (126 = the mod needs
a DLL that isn't there, 193 = not a 64-bit DLL, 1114 = the mod itself refused). If the game crashes at start, the last `loading` line
is the mod that did it.

## Making a mod

Any 64-bit DLL works; nothing to link to.

- Mods load in the order of their names, before the game's own code starts. Only files directly in `mods` are loaded, so put your data
  and other DLLs in a folder of your own there.
- `DllMain` runs on the game's first thread and holds up the start. Create a thread there and do your work in that.
- The game's exe may be loaded under another file name and at another address. Don't use `GetModuleHandle(NULL)`: look for the loaded
  module that exports `__XMemAllocationHooks__`.
- Check the game's code before you change it, so that a game update switches your mod off instead of crashing.
