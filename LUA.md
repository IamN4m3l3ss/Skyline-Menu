# Skyline Lua scripting

Skyline runs Lua 5.4 scripts. A script can call any game native, read and write the game's memory, add its own items
and pages to the menu, and draw on the screen. It gets no direct way to the rest of your computer (see How scripts run).

## Getting started

1. Put a `.lua` file in the `scripts` folder inside Skyline's folder (the one that holds `settings` and `logs`).
   The folder is created the first time Skyline runs.
2. It loads by itself within a second. Saving the file reloads it; deleting it unloads it.
3. Its menu items show up on the **Scripts** tab, under the script's name. **Reload Scripts** there reloads all of them.

`scripts/example.lua` in this repository shows most of what is below.

```lua
local show = menu.toggle("Show Speed", false)

skyline.on_tick(function()
    if not show:get() then return end
    local ped = skyline.player_ped()
    local speed = native.float("ENTITY::GET_ENTITY_SPEED", ped) * 3.6
    draw.text(string.format("%.0f km/h", speed), 40, 1000, 28, 0xFFFFFFFF)
end)
```

## How scripts run

- Each script has its own Lua state; scripts don't share globals.
- The file's top level runs once when it loads. Use it to build menu items and register callbacks.
- `skyline.on_tick(fn)` callbacks run once every game frame, on the game's script thread. Natives can only be called
  there, so natives work in the top level, in tick callbacks, in threads and in menu callbacks. All of these run on
  that thread.
- Menu callbacks run on the next frame after the player uses the item.
- An error stops the script. The error and its line show on the Scripts tab, as a notification and in the log
  (`logs/skyline.log`, lines starting with `lua`). Fix the file and save it to start it again.
- A slow script slows the game down: everything runs inside the game's frame. Don't loop for long without
  `skyline.wait`.
- A script is stopped with an error when loading, a menu callback, or all its work in one frame (tick callbacks and
  threads) takes longer than 1 second, or when it uses more than 256 MB, `mem.alloc` included. One long call into a library function, such as a heavy
  `string.find` pattern, is only stopped once it returns.
- Lua's standard libraries are there with these limits:
  - `io.open` and `io.lines` open files inside the scripts folder only (relative names, no `..`).
  - `require("name")` loads `name.lua` from the scripts folder (`require("lib.util")` loads `lib/util.lua`).
  - `os` has only `time`, `clock`, `date` and `difftime`; `debug` only `traceback`.
  - No running programs, no native libraries, no `dofile` / `loadfile`, and `load` takes text only (no bytecode).
- These limits prevent accidents; they are not a security boundary. A script can write the game's memory, and with it
  what the game runs. Only run scripts you trust.

## skyline

| Function | |
|---|---|
| `skyline.log(...)` | Writes to the log. `print` does the same. |
| `skyline.notify(text)` | A notification at the top right. |
| `skyline.on_tick(fn)` | Calls `fn()` every frame. Can be called more than once. |
| `skyline.thread(fn)` | Runs `fn` as a coroutine, so it can wait. Starts on the next frame. |
| `skyline.wait(ms)` | Inside a thread: pauses it for `ms` milliseconds (`0` = until the next frame). |
| `skyline.player_ped()` | The player's ped handle. |
| `skyline.player_vehicle()` | The vehicle the player is in, or an invalid handle. |
| `skyline.joaat(text)` | The game's hash of a string (models, weapons, bones ...). |
| `skyline.time()` | Seconds, as a number with a fraction. Only differences between two calls mean anything. |
| `skyline.frame()` | The game's frame count. |

```lua
menu.action("Count Down", function()
    skyline.thread(function()
        for i = 3, 1, -1 do
            skyline.notify(tostring(i))
            skyline.wait(1000)
        end
        skyline.notify("Go")
    end)
end)
```

## native

Natives are called by name: `"ENTITY::GET_ENTITY_COORDS"`, just `"GET_ENTITY_COORDS"`, or the hash as a string
(`"0x6C660BB25792A0F9"`). The list, with each native's argument count, is `db/natives.json`.

The function you pick says how to read the result:

| Function | Returns |
|---|---|
| `native.call(name, ...)` / `native.int(...)` | an integer (32-bit, signed) |
| `native.float(name, ...)` | a number |
| `native.bool(name, ...)` | `true` / `false` |
| `native.handle(name, ...)` | an entity / ped / vehicle handle |
| `native.vec3(name, ...)` | `{x =, y =, z =}` |
| `native.string(name, ...)` | a string, or `nil` |
| `native.u64(name, ...)` | the raw 64-bit result (hashes, pointers) |
| `native.void(name, ...)` | nothing |
| `native.exists(name)` | whether the native is known |

Arguments:

| Lua value | Passed as |
|---|---|
| integer (`5`, `0x1F`) | an integer |
| number with a fraction (`5.0`, `0.5`) | a float |
| `true` / `false` | a bool |
| a string | a pointer to the text |
| a handle | the handle (takes 2 argument slots) |
| `{x =, y =, z =}` | a vector (takes 2 argument slots) |
| `nil` | 0 |

**Floats need a decimal point.** `5` is an integer in Lua and arrives as one; write `5.0` where the native wants a
float.

The number of argument slots is checked against the database: a wrong count is an error and the native is not called.
Handles and vectors count as 2.

```lua
local ped = skyline.player_ped()
local pos = native.vec3("ENTITY::GET_ENTITY_COORDS", ped, true)
local health = native.int("ENTITY::GET_ENTITY_HEALTH", ped)
local model = skyline.joaat("sultan")
```

Natives that write results through a pointer get memory from `mem.alloc`:

```lua
local out = mem.alloc(16)
if native.bool("SOME_NATIVE_WITH_AN_OUT_ARG", ped, out) then
    local value = mem.read(out, "f32")
end
```

**Natives are not made safe.** Skyline only checks the argument count. A native given a wrong handle, or one that
doesn't check what it reads, can crash the game. Try new natives somewhere you don't mind losing progress.

## Handles

Handles are values of their own. `tostring(h)` shows them, `a == b` compares them, and `h:valid()` is false for the
empty handle (for example `skyline.player_vehicle()` on foot). A valid handle can still belong to an entity that no
longer exists: check with `ENTITY::DOES_ENTITY_EXIST` when you keep handles across frames.

## mem

Addresses are integers.

| Function | |
|---|---|
| `mem.read(addr, type)` | Reads a value, or `nil` if the memory can't be read. |
| `mem.write(addr, type, value)` | Writes a value. Returns `true` if it was written. |
| `mem.string(addr, max = 256)` | Reads a zero-terminated string, or `nil`. |
| `mem.alloc(size)` | Zeroed memory for the script (up to 1 MiB each). Freed when the script unloads. |
| `mem.base()` | The address the game's executable is loaded at. |

Types: `u8 i8 u16 i16 u32 i32 u64 i64 f32 f64 ptr`.

Reads are safe: a bad address gives `nil`. Writes go only to the game's memory and the script's own `mem.alloc` blocks;
anywhere else `mem.write` stops the script with an error. On PengVIn versions before mod interface 1.6 only the data
inside the game's own image counts as the game's memory. The same goes for an address passed to a native. Make the
block at least as big as what the native writes there. Writing to the wrong place in the game can still crash it or break
a save.

## menu

Items go on the Scripts tab, under the script's name. Every item function returns the item; `item:get()` reads its
value and `item:set(value)` changes it.

| Function | Callback gets |
|---|---|
| `menu.action(label, fn, description)` | nothing |
| `menu.toggle(label, default, fn, description)` | `true` / `false` |
| `menu.number(label, min, max, step, default, fn, description)` | the integer |
| `menu.slider(label, min, max, step, default, fn, description)` | the number |
| `menu.list(label, {options}, default, fn, description)` | the option's position, from 1 |
| `menu.divider(label)` | (a heading) |
| `menu.page(title)` | returns a new page |
| `menu.submenu(label, page, description)` | (opens the page) |

Items are on the Scripts tab only; scripts can't add items to the other tabs.

Everything after the label (after the options for `list`, after `max` for `number` and `slider`) can be left out. The callback and description can be `nil`.

A page has the same functions, called with a colon:

```lua
local weather = menu.page("My Weather")
menu.submenu("Weather", weather)
weather:list("Type", { "Clear", "Rain", "Storm" }, 1, function(i) skyline.log("picked", i) end)
weather:action("Apply", function() ... end)
```

Scripts can have 32 pages between them. Item values are not saved when the game closes: keep them in a file with
Lua's `io` if you need them.

## speedo

Scripts can add their own speedometer styles. They show up in **Vehicle → Speedometer Style** after the built-in
ones, and the player picks them like any other.

`speedo.style(name, fn)` registers a style. While it is picked and the player is in a vehicle, `fn(s)` is called every
frame. Draw it with `draw.*` anywhere on the screen: Skyline moves the whole drawing to the place set under
**Vehicle → Speedometer → Position X / Y**, like the built-in styles.

`s` has:

| Field | |
|---|---|
| `s.speed` | in the unit the player chose |
| `s.unit` | `"KM/H"` or `"MPH"` |
| `s.kmh` | `true` for km/h |
| `s.speed_ms` | metres per second |
| `s.rpm` | engine RPM |
| `s.max_rpm` | the top of the scale the built-in styles use (the next 1000 above the limiter) |
| `s.limiter` | the engine's rev limiter in rpm (nil if unknown) |
| `s.upshift` | the rpm the gearbox shifts up at, full throttle (nil if unknown) |
| `s.redline` | the rpm where the built-in styles turn red (the upshift point, else just under the limiter) |
| `s.throttle` | the engine's throttle, -1 (engine braking) to 1 (floored); nil if unknown |
| `s.gear` | the gear, `0` = reverse; `nil` when unknown |
| `s.gear_text` | the gear as the built-in styles show it: `"R"`, `"N"`, `"1"`, ...; nil when unknown |
| `s.gears` | how many gears the vehicle has (0 if unknown) |
| `s.bike` | `true` on a motorcycle |
| `s.fuel` | fuel left, 0 to 1; `nil` without a tank |
| `s.nitro` | nitro left, 0 to 1; `nil` without nitro |
| `s.nitro_on` | `true` while nitro burns |
| `s.induction` | `"turbo"` or `"supercharger"` when one is fitted, else nil |
| `s.boost` | boost, -1 (vacuum) to 1. The game keeps no boost pressure: it is worked out from the throttle and the revs |
| `s.show` | `{nitro, fuel, boost}`: `true` when the player shows that gauge (**Speedometer → Gauges**) and the vehicle has it |
| `s.colours` | the speedometer colours in use, `0xRRGGBBAA`: `main` (scale, rim), `second` (needle, highlights), `revs` (lit revs), `redline`, `numbers`, `nitro`, `fuel`, `boost`, `face` (background). With **Colours = Custom** they are the player's pickers |
| `s.size` | **Speedometer Size** as a factor (1 = 100 %): multiply your sizes by it |
| `s.accent`, `s.accent2` | the menu's colours, `0xRRGGBBAA` |

```lua
speedo.style("Bar", function(s)
    local k, c = s.size, s.colours
    local w = 300 * k
    draw.rect(0, 0, w, 60 * k, c.face, 6 * k)
    local f = math.min(s.rpm / s.max_rpm, 1)
    draw.rect(0, 52 * k, w * f, 8 * k, s.rpm >= s.redline and c.redline or c.revs)
    draw.text(string.format("%d %s", math.floor(s.speed + 0.5), s.unit), 12 * k, 8 * k, 34 * k, c.numbers)
    draw.text(s.gear_text or "-", w - 40 * k, 8 * k, 34 * k, c.second)
end)
```

A fuller one, with a stepped rev bar, shift flash and the nitro / fuel / boost bars, is the "Example Bar" in
`scripts/example.lua`.

Values come straight from the game, every frame. Smooth them in the script if you want the needle to glide.

## draw

Positions and sizes are in a 1920 x 1080 screen, scaled to the real one. Colours are `0xRRGGBBAA`
(`0xFF0000FF` = red, `0x00000080` = half-transparent black); without a colour, white.

| Function | |
|---|---|
| `draw.text(text, x, y, size = 20, colour)` | Text with its top left at x, y. |
| `draw.rect(x, y, w, h, colour, rounding = 0)` | A filled rectangle. |
| `draw.frame(x, y, w, h, colour, thickness = 1, rounding = 0)` | A rectangle outline. |
| `draw.line(x1, y1, x2, y2, colour, thickness = 1)` | A line. |
| `draw.circle(x, y, radius, colour, filled = true, thickness = 1)` | A circle. |

Drawing belongs in an `on_tick` callback: each frame shows what the scripts drew in their last tick.

To mark something in the world, get its screen position from the game:

```lua
local out = mem.alloc(8)
skyline.on_tick(function()
    local pos = native.vec3("ENTITY::GET_ENTITY_COORDS", skyline.player_ped(), true)
    if native.bool("GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD", pos, out, out + 4) then
        draw.circle(mem.read(out, "f32") * 1920, mem.read(out + 4, "f32") * 1080, 6, 0x00FF00FF)
    end
end)
```
