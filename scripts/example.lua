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

-- A speedometer style of our own: Vehicle > Speedometer Style > "Example Bar"
speedo.style("Example Bar", function(s)
    local k = s.size
    local w = 300 * k
    draw.rect(0, 0, w, 60 * k, 0x000000B0, 6 * k)
    draw.rect(0, 52 * k, w * math.min(s.rpm / s.max_rpm, 1), 8 * k, s.accent)
    draw.text(string.format("%d %s", math.floor(s.speed + 0.5), s.unit), 12 * k, 8 * k, 34 * k)
    if s.gear then
        draw.text(s.gear == 0 and "R" or tostring(s.gear), w - 40 * k, 8 * k, 34 * k, s.accent)
    end
end)
