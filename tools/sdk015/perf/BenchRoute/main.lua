-- Benchmark route for comparing builds (tools/sdk015/perf/BenchRoute; bench_run.ps1 copies it into a test
-- folder). Every step is timed in wall seconds from the first update with the player in the world (os.clock is
-- wall time with the MSVC C runtime), so each build shows the same thing at the same time whatever its frame rate:
--   idle_at      "BENCH idle": the save's own spot (the autobench crib)
--   teleport_at  the player is put at spot, facing kept (the SR Tweak Menu's teleport: load the world there with
--                82510520, then the script teleport 82481000)
--   turn_at      "BENCH turn": the camera turns turn_deg_s degrees a second for turn_s seconds, then "BENCH done"
--   teleport2_at with nav2 set: the game's own script teleport to that navpoint (another district, outside a store)
--   turn2_at     "BENCH turn2": the same turn there for turn_s seconds, then "BENCH done2"
-- bench_run.ps1 starts its measurements on these log lines.
local PLAYER = 0x8309ABEC
local LUA_STATE, LUA_DOSTRING = 0x8370F8C4, 0x824F1C70   -- the game's lua_State*, and (L, const char*) -> 0 ok
local CAMERA = 0x827D9778                  -- the third-person camera; +104 / +112: view direction x, z
local SCRATCH, BUF = 0x6000, 0x1000        -- as SR Tweak Menu's game.lua
local rd32, rdf, wr32, wrf = wml.read_u32, wml.read_f32, wml.write_u32, wml.write_f32

local function number(name, default)
  return tonumber(wml.setting(name) or "") or default
end
local spot = {}
for v in string.gmatch(wml.setting("spot") or "", "[-%d%.]+") do spot[#spot + 1] = tonumber(v) end
local idle_at, teleport_at = number("idle_at", 10), number("teleport_at", 45)
local turn_at, turn_s, turn_deg_s = number("turn_at", 65), number("turn_s", 60), number("turn_deg_s", 12)
local nav2 = wml.setting("nav2") or ""
local teleport2_at, turn2_at = number("teleport2_at", 135), number("turn2_at", 160)

-- step: 0 waiting, 1 idle logged, 2 teleported, 3 turning, 4 done, 5 teleported again, 6 turning again, 7 done
local start, last, step = nil, nil, 0
local next_heading = 0
local next_timing, frames = 0, 0

-- The game's frame timer (sub_8262FFE0): the raw frame time from the hardware clock, the clamped one everything
-- reads, and the clamp's minimum and maximum (a minimum of 1/30 s holds the game at 30 unless the frame takes longer
-- by the guest's clock). Logged every 10 s with the frames this hook saw, to tell a run held at 30 from a slow one.
local function timing(t)
  wml.log(string.format("BENCH timing %.1f frames %d dt raw %.4f clamped %.4f min %.4f max %.4f", t, frames,
    rdf(0x827AA6C8), rdf(0x827AA61C), rdf(0x827AA6D8), rdf(0x827AA6DC)))
  frames = 0
end

-- The camera's heading in degrees, logged every 10 s while turning (the proof that the view turns).
local function heading()
  return math.deg(math.atan(rdf(CAMERA + 104), rdf(CAMERA + 112)))
end

-- Calls a game function from the update hook, as SR Tweak Menu's G.call: r1 lowered for the callee, r3.. = args.
local function call(ctx, fn, args)
  local r1 = ctx:r(1)
  local saved = {}
  for i = 3, 10 do saved[i] = ctx:r(i) end
  for i, v in ipairs(args) do ctx:set_r(2 + i, v & 0xFFFFFFFF) end
  ctx:set_r(1, r1 - SCRATCH)
  ctx:call(fn)
  local r3 = ctx:r(3) & 0xFFFFFFFF
  ctx:set_r(1, r1)
  for i = 3, 10 do ctx:set_r(i, saved[i]) end
  return r3
end

-- The game's own script teleport to a navpoint (as SR Tweak Menu's teleport_nav), string in the scratch area.
local function teleport_nav(ctx, nav)
  local L = rd32(LUA_STATE)
  if L == 0 then return false end
  local code = string.format('teleport("#PLAYER#", "%s")', nav)
  local buf = ctx:r(1) - BUF + 0x400
  for i = 1, #code do wml.write_u8(buf + i - 1, string.byte(code, i)) end
  wml.write_u8(buf + #code, 0)
  return call(ctx, LUA_DOSTRING, { L, buf }) == 0
end

local function teleport(ctx, p)
  local x, y, z = spot[1], spot[2], spot[3]
  local buf = ctx:r(1) - BUF + 3 * 0x400
  local pos, rows = buf, buf + 16
  wrf(pos, x); wrf(pos + 4, y + 0.5); wrf(pos + 8, z); wrf(pos + 12, 0)
  for i = 0, 32, 4 do wr32(rows + i, rd32(p + 32 + i)) end
  call(ctx, 0x82510520, { pos, 0, 0 })
  call(ctx, 0x82481000, { p, pos, rows })
  wrf(p + 404, x); wrf(p + 408, y + 0.5); wrf(p + 412, z)
end

wml.hook(0x82209E30, function(ctx)
  ctx:call_original()
  if step >= 7 or (step == 4 and nav2 == "") then return end
  local p = rd32(PLAYER)
  if p == 0 or rd32(p + 72) ~= 1 or not (rdf(p + 1912) > 0) or wml.read_u8(0x8370E9F6) ~= 0 then return end
  local now = os.clock()
  if not start then
    start, last = now, now
    wml.log(string.format("BENCH world %.1f", now))
  end
  local t = now - start
  frames = frames + 1
  if t >= next_timing then
    next_timing = next_timing + 10
    timing(t)
  end
  if step == 0 and t >= idle_at then
    step = 1
    wml.log(string.format("BENCH idle %.1f", t))
  elseif step == 1 and t >= teleport_at and spot[3] then
    step = 2
    teleport(ctx, p)
    wml.log(string.format("BENCH teleported %.1f to %.1f %.1f %.1f", t, spot[1], spot[2], spot[3]))
  elseif step == 2 and t >= turn_at then
    step = 3
    next_heading = t + 10
    wml.log(string.format("BENCH turn %.1f heading %.0f", t, heading()))
  elseif step == 3 then
    local stop = math.min(now, start + turn_at + turn_s)
    wml.turn_camera(math.rad(turn_deg_s) * (stop - last))
    if t >= next_heading then
      next_heading = next_heading + 10
      wml.log(string.format("BENCH heading %.1f %.0f", t, heading()))
    end
    if now >= start + turn_at + turn_s then
      step = 4
      wml.log(string.format("BENCH done %.1f", t))
    end
  elseif step == 4 and t >= teleport2_at then
    step = 5
    local ok = teleport_nav(ctx, nav2)
    wml.log(string.format("BENCH teleported2 %.1f to %s (%s)", t, nav2, ok and "ok" or "failed"))
  elseif step == 5 and t >= turn2_at then
    step = 6
    next_heading = t + 10
    wml.log(string.format("BENCH turn2 %.1f heading %.0f", t, heading()))
  elseif step == 6 then
    local stop = math.min(now, start + turn2_at + turn_s)
    wml.turn_camera(math.rad(turn_deg_s) * (stop - last))
    if t >= next_heading then
      next_heading = next_heading + 10
      wml.log(string.format("BENCH heading %.1f %.0f", t, heading()))
    end
    if now >= start + turn2_at + turn_s then
      step = 7
      wml.log(string.format("BENCH done2 %.1f", t))
    end
  end
  last = now
end)
