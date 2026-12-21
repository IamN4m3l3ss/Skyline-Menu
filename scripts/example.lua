-- Example Skyline script. Put .lua files in skyline/scripts; they load by themselves and reload when saved.
-- Everything here is described in LUA.md.

local showCoords = menu.toggle("Show Position", false)
local size = menu.slider("Text Size", 12, 40, 2, 20)

menu.action("Where Am I?", function()
    local ped = skyline.player_ped()
    local pos = native.vec3("ENTITY::GET_ENTITY_COORDS", ped, true)
    skyline.notify(string.format("%.1f, %.1f, %.1f", pos.x, pos.y, pos.z))
end)

-- A page of its own, opened from the Scripts tab
local more = menu.page("Example Page")
menu.submenu("More", more)
more:list("Unit", { "km/h", "mph" }, 1, function(i) skyline.log("unit", i) end)
more:action("Count To Three", function()
    skyline.thread(function()  -- wait() only works inside a thread
        for i = 1, 3 do
            skyline.notify(tostring(i))
            skyline.wait(1000)
        end
    end)
end)

skyline.on_tick(function()
    if not showCoords:get() then return end
    local ped = skyline.player_ped()
    local pos = native.vec3("ENTITY::GET_ENTITY_COORDS", ped, true)
    local speed = native.float("ENTITY::GET_ENTITY_SPEED", ped) * 3.6
    draw.rect(20, 1000, 330, 56, 0x000000A0, 8)
    draw.text(string.format("%.1f  %.1f  %.1f", pos.x, pos.y, pos.z), 32, 1006, size:get(), 0xFFFFFFFF)
    draw.text(string.format("%.0f km/h", speed), 32, 1030, size:get() * 0.8, 0xC8A0FFFF)
end)

skyline.log("example loaded")

-- A speedometer style of our own: Vehicle > Speedometer Style > "Example Bar". It uses the speedometer's colours
-- (Vehicle > Speedometer > Colours, all of them with Custom), so the pickers work for it too.
local function alpha(c, a) return (c & 0xFFFFFF00) | a end -- a colour with another opacity (0..255)
local shownRpm = 0

speedo.style("Example Bar", function(s)
    local k, c = s.size, s.colours
    local w, h = 340 * k, 96 * k
    shownRpm = shownRpm + (s.rpm - shownRpm) * 0.35 -- values come raw every frame: glide a little

    -- the panel: the face colour, a thin rim in the main colour
    draw.rect(0, 0, w, h, alpha(c.face, 0xD0), 10 * k)
    draw.frame(0, 0, w, h, alpha(c.main, 0x90), 1.5 * k, 10 * k)

    -- speed big on the left, the unit beside it
    local sp = string.format("%d", math.floor(s.speed + 0.5))
    draw.text(sp, 14 * k, 6 * k, 46 * k, c.numbers)
    draw.text(s.unit, (22 + #sp * 25) * k, 30 * k, 16 * k, c.main) -- about 25 px a digit at size 46

    -- the gear in a box on the right (R red, the redline colour)
    local gx = w - 58 * k
    draw.frame(gx, 10 * k, 44 * k, 44 * k, c.main, 2 * k, 6 * k)
    local gear = s.gear_text or "-"
    draw.text(gear, gx + 13 * k, 12 * k, 38 * k, gear == "R" and c.redline or c.second)

    -- rev bar: 30 steps; unlit in main, lit in revs, red from the redline on; all of it flashes at the shift point
    local n, x0, bw = 30, 14 * k, (w - 26 * k) / 30
    local f = math.min(shownRpm / s.max_rpm, 1)
    local shift = s.upshift or s.redline
    local flash = shownRpm >= shift and (math.floor(skyline.time() * 8) % 2 == 0)
    for i = 0, n - 1 do
        local at = (i + 0.5) / n
        local hot = at * s.max_rpm >= s.redline
        local col = alpha(c.main, 0x30)
        if at <= f then col = hot and c.redline or c.revs end
        if flash then col = c.redline end
        draw.rect(x0 + i * bw, 60 * k, bw - 2 * k, 10 * k, col, 2 * k)
    end

    -- nitro, fuel and boost: small round bars, only those the player shows and the vehicle has
    local bars = {}
    if s.show.nitro then bars[#bars + 1] = {"N2O", s.nitro, c.nitro} end
    if s.show.fuel then bars[#bars + 1] = {"FUEL", s.fuel, s.fuel < 0.15 and c.redline or c.fuel} end
    if s.show.boost then -- 0 boost at a third, as on the built-in gauges
        local b = s.boost < 0 and (1 + s.boost) / 3 or 1 / 3 + s.boost * 2 / 3
        bars[#bars + 1] = {s.induction == "supercharger" and "SC" or "TURBO", b, c.boost}
    end
    local slot = (w - 28 * k) / math.max(#bars, 1)
    for i, b in ipairs(bars) do
        local x = 14 * k + (i - 1) * slot
        draw.text(b[1], x, 76 * k, 12 * k, alpha(c.numbers, 0xB0))
        local bx, bl = x + 42 * k, slot - 52 * k
        draw.rect(bx, 81 * k, bl, 6 * k, alpha(b[3], 0x38), 3 * k)
        draw.rect(bx, 81 * k, math.max(6 * k, bl * math.min(math.max(b[2], 0), 1)), 6 * k, b[3], 3 * k)
    end
end)
