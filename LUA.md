# Skyline Lua scripting

Skyline runs Lua 5.4 scripts that add your own speedometer styles. A script gets the car's speed, revs, gears and
gauges, and draws with them.

Before 0.5.1 scripts could do more than that (menu items, natives, memory). Scripts are now only for speedometers, which
keeps them simple and light. A script that still uses the rest stops with a message; its speedometer style works again
once those parts are taken out.

## Getting started

1. Put a `.lua` file in Skyline's `scripts` folder: `.pengvin/data/skyline/scripts` in the mods folder. The folder is
   created the first time Skyline runs.
2. It loads by itself within a second. Saving the file reloads it; deleting it unloads it.
3. Pick its style in **Vehicle → Speedometer → Style**, after the built-in ones.

**Vehicle → Speedometer → Lua Styles** lists the scripts, and why one has stopped. **Reload Scripts** there reloads all
of them.

`scripts/example.lua` in this repository is a full one to start from.

## speedo

`speedo.style(name, fn)` adds a style; a script can add more than one. The name has up to 40 characters. While the
style is picked and the player is in a vehicle, `fn(s)` is called every frame. Draw it with `draw.*` anywhere on the
screen: Skyline moves the whole drawing to the place set under **Vehicle → Speedometer → Position X / Y**, like the
built-in styles.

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
| `s.show` | `{nitro, fuel, boost}`: `true` when the player shows that gauge (**Vehicle → Speedometer → Display**) and the vehicle has it |
| `s.colours` | the speedometer colours in use, `0xRRGGBBAA`: `main` (scale, rim), `second` (needle, highlights), `revs` (lit revs), `redline`, `numbers`, `nitro`, `fuel`, `boost`, `face` (background). With **Colours = Custom** they are the player's pickers |
| `s.size` | **Vehicle → Speedometer → Size** as a factor (1 = 100 %): multiply your sizes by it |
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

`draw.*` works inside a style's function only. Positions and sizes are in a 1920 x 1080 screen, scaled to the real one.
Colours are `0xRRGGBBAA` (`0xFF0000FF` = red, `0x00000080` = half-transparent black); without a colour, white.

| Function | |
|---|---|
| `draw.text(text, x, y, size = 20, colour)` | Text with its top left at x, y. |
| `draw.rect(x, y, w, h, colour, rounding = 0)` | A filled rectangle. |
| `draw.frame(x, y, w, h, colour, thickness = 1, rounding = 0)` | A rectangle outline. |
| `draw.line(x1, y1, x2, y2, colour, thickness = 1)` | A line. |
| `draw.circle(x, y, radius, colour, filled = true, thickness = 1)` | A circle. |

## skyline

| Function | |
|---|---|
| `skyline.log(...)` | Writes to the log. `print` does the same. |
| `skyline.time()` | Seconds, as a number with a fraction, for animations. Only differences between two calls mean anything. |

## How scripts run

- Each script has its own Lua state; scripts don't share globals. The file's top level runs once when it loads.
- An error stops the script. The error and its line show on the Lua Styles page, as a notification and in the log
  (`.pengvin/logs/skyline.log`, lines starting with `lua`). Fix the file and save it to start it again.
- A slow script slows the game down: it runs inside the game's frame. A script is stopped when loading or drawing one
  frame takes longer than 1 second, or when it uses more than 256 MB. One string can be 1 MB long at most.
- One frame of a style can hold 4,000 shapes and 20,000 characters of text, 500 per `draw.text`; the rest isn't drawn.
- Of Lua's standard libraries there are `string`, `table`, `math`, `utf8`, the basic functions, and `time`, `clock`,
  `date` and `difftime` of `os`. There are no files, modules (`require`), coroutines or `load`.
