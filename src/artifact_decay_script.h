#pragma once

namespace artifactdecay {

// Executed inside a protected call on the game's Lua thread. The private
// registry entry and the two scoped observers never enter the save data.
inline constexpr char observer[] = R"lua(
local registryKey = ...
local getinfo = debug and debug.getinfo
local key = "degen_arts_names"
local regionFlag = "virogdenye_artov"
local action = "arhara_dialog.prepare_degen_after_time()"
local seen = setmetatable({}, {__mode = "k"})
local wrapped = {}

local function deadline(timer)
    if not timer or type(timer.get) ~= "function" then return end
    local row = timer:get(key)
    if row == nil then return false end
    if type(row) ~= "table" or row[1] ~= key or row[3] ~= action
        or type(row[2]) ~= "number" then return end
    return row
end

local function before()
    local timer = rawget(_G, "Timer")
    return timer, deadline(timer)
end

local function after(timer, old, cause)
    if not timer or timer ~= rawget(_G, "Timer") or old ~= false then return end
    local row = deadline(timer)
    if row then seen[row] = cause end
end

local function result(timer, old, cause, ...)
    if old == false then pcall(after, timer, old, cause) end
    return ...
end

local function observe(module, name, cause)
    local original = rawget(module, name)
    if not getinfo or type(original) ~= "function" or original == wrapped[name] then return end
    local source = getinfo(original, "S").source
    if not source or not string.lower(source):match("^@.*[/\\]arhara_dialog%.script$")
        and string.lower(source) ~= "@arhara_dialog.script" then return end
    local function wrapper(...)
        local ok, timer, old = pcall(before)
        if not ok then return original(...) end
        return result(timer, old, cause, original(...))
    end
    rawset(module, name, wrapper)
    wrapped[name] = wrapper
end

local function sample_timer(region)
    local timer = rawget(_G, "Timer")
    local game = rawget(_G, "game")
    if type(game) ~= "table" or type(game.milliseconds) ~= "function" then
        return 0, nil, nil, nil, region
    end
    local ok, row = pcall(deadline, timer)
    if not ok or row == nil then return 0, nil, nil, nil, region end
    -- Do not autoload any game scripts. Until the source function can be
    -- observed, a pending timer can still be displayed with unknown origin.
    local module = rawget(_G, "arhara_dialog")
    if type(module) == "table" then
        observe(module, "radar_udalyem_art", 1)
        observe(module, "prepare_degen_after_time", 2)
    end
    if not row then return 1, nil, nil, nil, region, timer end
    local now = game.milliseconds()
    if type(now) ~= "number" then return 0, nil, nil, nil, region end
    return 2, row[2], now, seen[row] or 0, region, timer
end

local function position(actor, binder)
    local level = rawget(_G, "level")
    if binder.started or type(level) ~= "table" or type(level.name) ~= "function" or
        type(level.present) ~= "function" or not level.present() or
        type(level.main_input_receiver) ~= "function" or level.main_input_receiver() then return end
    local point = actor:position()
    return level.name(), point.x, point.y, point.z
end

local function sample(binder, wantBoundary)
    local db = rawget(_G, "db")
    local actor = type(db) == "table" and rawget(db, "actor")
    local object = binder.object
    if not actor or not object or actor:id() ~= object:id() or not actor:alive() then return 0 end
    -- Stock sr_idle grants this infoportion on entry and clears it on exit,
    -- regardless of whether the entry action schedules anything.
    local region
    local hasInfo = rawget(_G, "has_info")
    if type(hasInfo) == "function" then
        local ok, inside = pcall(hasInfo, regionFlag)
        if ok and type(inside) == "boolean" then region = inside end
    end
    local state, due, clock, cause, inside, timer = sample_timer(region)
    if wantBoundary then
        local ok, map, x, y, z = pcall(position, actor, binder)
        if ok then return state, due, clock, cause, inside, timer, map, x, y, z end
    end
    return state, due, clock, cause, inside, timer
end

if debug and type(debug.getregistry) == "function" then
    debug.getregistry()[registryKey] = sample
end
return sample
)lua";

} // namespace artifactdecay
