R"lua(
-- Embedded by HudQuery.inc. Does not replace a server's WAffinityHUD function.
function RoAffinitiesQuery(index, width)
    local function number(value, fallback, low, high)
        if type(value) ~= "number" or value ~= value or value < low or value > high then return fallback end
        return math.floor(value)
    end
    local function path(value)
        if type(value) ~= "string" or #value > 259 or string.find(value, "%z") then return "" end
        return value
    end
    if type(WAffinityHUD) == "function" then
        local ok, a, b, c, d, e = pcall(WAffinityHUD, index, width)
        if ok and type(a) == "number" and type(b) == "number" and type(c) == "number" and type(d) == "number" then
            return number(a, 0, -4096, 4096), number(b, 0, -4096, 4096), number(c, 0, -4096, 4096), number(d, 0, -4096, 4096), path(e)
        end
    end
    local c = type(AffinityHUD) == "table" and AffinityHUD or {}
    local height = number(c.height, 54, 44, 256)
    if index == -1 then return 0, 0, 0, 0, path(c.locked_image) end
    if index == -2 then return 0, 0, 0, 0, path(c.slot_image) end
    if index == -3 then return 0, 0, 0, 0, path(c.title or "Afinidades") end
    if index == 0 then
        local flags = 0
        if c.draw_squares ~= false then flags = flags + 1 end
        if c.show_title ~= false then flags = flags + 2 end
        return height, flags, number(c.background_x, 0, -1024, 1024), number(c.background_y, 0, -256, 256), path(c.background)
    end
    if index < 1 or index > 6 then return 0, 20, 0, 0, "" end
    local gap = number(c.gap, 10, 0, 128)
    local start = number(c.slot_x, math.floor((width - (6 * 24 + 5 * gap)) / 2), 0, 4096)
    local slot = type(c.slots) == "table" and c.slots[index] or nil
    local x = start + (index - 1) * (24 + gap)
    local y = number(c.slot_y, 20, 0, height - 24)
    if type(slot) == "table" then
        x = number(slot.x, x, 0, 4096)
        y = number(slot.y, y, 0, height - 24)
    end
    return x, y, 0, 0, ""
end

)lua"
