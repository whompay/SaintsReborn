-- Clothes fix (built in): new bone weights for a few models whose clothes or hair
-- hang on the wrong part of the skeleton. clothes.bin is worked out from the
-- player's own game files during setup (tools/clothesfix) and only exists there;
-- without it nothing changes. Each row replaces 8 bytes of one vertex (four
-- weights, four bones). A model that isn't the expected one (changed by a mod) is
-- left alone.
local STREAM = "cmesh_stream.vpp_xbox2"
if not wml.setting("clothes_and_hair", true) then return end
local f = io.open(wml.mod_folder .. "/clothes.bin", "rb")
local list = f and f:read("a")
if f then f:close() end
if not list or list:sub(1, 4) ~= "CLTH" then wml.log("clothes.bin is missing, nothing changed") return end

local count, at = string.unpack(">I4", list, 5)
for _ = 1, count do
  local name, size, rows, sum
  name, size, rows, sum, at = string.unpack(">s2I4I4I4", list, at)
  local data = wml.packfile_read(STREAM, name)
  local out, from, s = {}, 1, 0
  local fits = data and #data == size
  if fits then
    for i = 0, rows - 1 do
      local place = string.unpack(">I4", list, at + i * 12) + 1
      local a, b = string.unpack(">I4I4", data, place)
      s = ((s * 31 + a) & 0xFFFFFFFF) * 31 + b & 0xFFFFFFFF
      out[#out + 1] = data:sub(from, place - 1)
      out[#out + 1] = list:sub(at + i * 12 + 4, at + i * 12 + 11)
      from = place + 8
    end
    out[#out + 1] = data:sub(from)
  end
  at = at + rows * 12
  if fits and s == sum then
    wml.packfile_write(STREAM, name, table.concat(out))
    wml.log(name .. ": " .. rows .. " vertices changed")
  else
    wml.log(name .. " isn't the model expected, left alone")
  end
end
