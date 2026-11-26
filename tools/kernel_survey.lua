-- Kernel RAM survey (investigation only, read-only towards the guest).
-- From the game's first instruction (boot EXE pc0) until the end, record
-- which 64-byte blocks of 0x80000000-0x8000FFFF the CPU reads, writes or
-- executes, plus blocks changed by anything else (DMA), by comparing a
-- snapshot taken at game start. Also logs BIOS A0/B0/C0 calls by number.
-- Config: survey_cfg.lua returns { entry = pc0, frames = n }.
local ffi = require('ffi')
local bit = require('bit')
local C = dofile('survey_cfg.lua')
local mem = PCSX.getMemPtr()
local BLOCK, SIZE = 64, 0x10000
local nblocks = SIZE / BLOCK
local touched = { Read = {}, Write = {}, Exec = {} }
local snapshot, started, frames = nil, false, 0
local calls = {}
local bps = {}

local function mark(kind)
  local t = touched[kind]
  return function(address, width)
    local a = bit.band(address, 0x1fffff)
    if a < SIZE then
      local first, last = math.floor(a / BLOCK), math.floor((a + width - 1) / BLOCK)
      for b = first, math.min(last, nblocks - 1) do t[b] = true end
    end
    return true
  end
end

local function count_call(table_id)
  return function()
    local r = PCSX.getRegisters()
    local key = string.format('%s:%02x', table_id, bit.band(tonumber(r.GPR.n.t1), 0xff))
    calls[key] = (calls[key] or 0) + 1
    return true
  end
end

local function start()
  started = true
  snapshot = ffi.new('uint8_t[?]', SIZE)
  ffi.copy(snapshot, mem, SIZE)
  for _, kind in ipairs({ 'Read', 'Write', 'Exec' }) do
    bps[#bps + 1] = PCSX.addBreakpoint(0x80000000, kind, SIZE, 'survey', mark(kind))
  end
  bps[#bps + 1] = PCSX.addBreakpoint(0xa0, 'Exec', 4, 'a0', count_call('A0'))
  bps[#bps + 1] = PCSX.addBreakpoint(0xb0, 'Exec', 4, 'b0', count_call('B0'))
  bps[#bps + 1] = PCSX.addBreakpoint(0xc0, 'Exec', 4, 'c0', count_call('C0'))
end

local function finish()
  local out = assert(io.open('survey.json', 'w'))
  local function bits(t)
    local s = {}
    for b = 0, nblocks - 1 do s[#s + 1] = t[b] and '1' or '0' end
    return table.concat(s)
  end
  local changed = {}
  for b = 0, nblocks - 1 do
    for i = b * BLOCK, b * BLOCK + BLOCK - 1 do
      if mem[i] ~= snapshot[i] then changed[b] = true; break end
    end
  end
  local zero = {}
  for b = 0, nblocks - 1 do
    zero[b] = true
    for i = b * BLOCK, b * BLOCK + BLOCK - 1 do
      if snapshot[i] ~= 0 then zero[b] = false; break end
    end
  end
  local names = {}
  for k, v in pairs(calls) do names[#names + 1] = string.format('"%s":%d', k, v) end
  table.sort(names)
  out:write(string.format('{"block":%d,"frames":%d,"read":"%s","write":"%s","exec":"%s","changed":"%s","zero":"%s","calls":{%s}}\n',
    BLOCK, frames, bits(touched.Read), bits(touched.Write), bits(touched.Exec), bits(changed), bits(zero),
    table.concat(names, ',')))
  out:close()
  PCSX.quit(0)
end

bps[#bps + 1] = PCSX.addBreakpoint(C.entry, 'Exec', 4, 'game_entry', function()
  if not started then start() end
  return true
end)

_G.kernel_survey = { bps = bps, listener = PCSX.Events.createEventListener('GPU::Vsync', function()
  if not started then return end
  frames = frames + 1
  if frames >= C.frames then finish() end
end) }
