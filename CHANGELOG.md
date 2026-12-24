# Changelog

## 0.5.1

Updating is recommended.

**Changed**

- The menu opens with **F4**, or **RB + D-pad left** on a controller (was F9 and RB + D-pad right). Buttons you picked
  yourself stay.
- When another mod seems to use these buttons, or one of your own hotkeys does, Skyline asks you to pick others or keep
  them.
- Lua scripts are now for speedometer styles only, which makes them simpler and lighter. Their page moved to Vehicle →
  Speedometer → Lua Styles. A script that also did other things stops with a message until those parts are taken out.
  See LUA.md.

**Fixed**

- My Cars: "Put On This Car" and saving a car as a new entry no longer change the entry the car came from.
- Customize: a car that can't be read for a moment is no longer taken for gone; it says so when something isn't saved,
  and why. Nothing is saved to your garage while the game is still fitting parts.
- My Cars and sets: the file before is kept as `.bak` and used when the file is damaged. A file that can't be read is
  never written over.
- Spawner: "Delete Previous" leaves a car alone that has become yours.
- Hotkeys on vehicles, places, weather, songs, playlists and presets work after a restart. Hotkeys on playlists, and on
  songs picked inside a playlist, have to be set once more.
- Themes: comments after a value work as in THEMES.md, and "Reload Theme" picks up a changed picture or font.
- Chams: no outdated outline right after a resolution change, and they come back when there was no room for a moment.
- Noclip and vehicle fly: the fall protection waits while the game is paused, and is never left on.
- Settings changed in the last second before closing the game are saved, and Skyline takes its hooks out when it closes.
- Themes only load files from the themes folder. Less logging.

**For developers**

- The same source gives the same zip. GitHub builds it for every tag, with its SHA-256.
