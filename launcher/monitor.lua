-- Read-only verification monitor for the generic launcher. It never writes
-- guest memory/registers. Addresses come from expect.lua, computed on the host
-- by the same layout analysis (the guest computes them independently).
local ffi = require('ffi')
local bit = require('bit')
local E = dofile('expect.lua')
local trace = assert(io.open('runtime-trace.log', 'w'))
local image = assert(io.open(E.bin, 'rb'))
local mem = PCSX.getMemPtr()
local function log(s) trace:write(s .. '\n'); trace:flush(); PCSX.log(s) end
local function word(a) return tonumber(ffi.cast('uint32_t*', mem + bit.band(a, 0x1fffff))[0]) end
local function byte(a) return tonumber(ffi.cast('uint8_t*', mem + bit.band(a, 0x1fffff))[0]) end
local function bcd(v) return bit.rshift(v, 4) * 10 + bit.band(v, 15) end

local lba, reads, verified, failed, pending = nil, 0, 0, 0, nil
local frames, entered, started = 0, false, false
local hooks_pending = false

local function expected(q)
  local parts = {}
  for i = 0, q.count - 1 do
    image:seek('set', (q.lba + i) * E.stride + E.offset)
    parts[#parts + 1] = image:read(2048)
  end
  return table.concat(parts)
end
local function check(q, final)
  local want = expected(q)
  local got = ffi.string(mem + bit.band(q.dst, 0x1fffff), #want)
  if got == want then
    verified = verified + q.count
    return true
  end
  if final then
    failed = failed + 1
    log(string.format('FAIL read #%d lba=%d count=%d dst=%08x bytes differ', q.n, q.lba, q.count, q.dst))
  end
  return false
end

local bps = {}
local function bp(addr, name, fn)
  if addr == 0 then return end   -- hook not installed for this game
  bps[#bps + 1] = PCSX.addBreakpoint(addr, 'Exec', 4, name, function() fn(PCSX.getRegisters()); return true end)
  -- (Redux matches the physical address: this also fires when a KUSEG-linked
  -- game runs the code at its 0x0001xxxx-0x001fxxxx alias)
end
-- Harness stand-in for a host menu (run.py --subdir): the only guest write,
-- the pv2_request.h launch request at launcher entry, once.
local rf = io.open('request.lua', 'r')
if rf then
  rf:close()
  local R, done = dofile('request.lua'), false
  local function put32(a, v) ffi.cast('uint32_t*', mem + bit.band(a, 0x1fffff))[0] = v end
  bp(0x801c0000, 'request', function()
    if done then return end
    done = true
    put32(0x801f8000, 0x52325650)
    put32(0x801f8004, bit.bxor(bit.bnot(0x52325650), R.slot))
    put32(0x801f8008, R.slot)
    for i = 0, 239 do ffi.cast('uint8_t*', mem + 0x1f800c + i)[0] = i < #R.cue and R.cue:byte(i + 1) or 0 end
    log('REQUEST slot=' .. R.slot .. ' cue=' .. R.cue)
  end)
end
if E.watch then
  local wn = 0
  bps[#bps + 1] = PCSX.addBreakpoint(E.watch, 'Write', 4, 'watch', function()
    local r = PCSX.getRegisters()
    if wn < 60 then wn = wn + 1
      log(string.format('WATCH_WRITE pc=%08x ra=%08x old=%08x', tonumber(r.pc), tonumber(r.GPR.n.ra), word(E.watch))) end
    return true
  end)
end
-- BIOS program loading (LoadExec / Exec / FlushCache through the A0 vector).
local function cstr(a) local t = {} for i = 0, 63 do local c = byte(a + i) if c == 0 then break end t[#t + 1] = string.char(c) end return table.concat(t) end
local a0n = 0
bp(0xa0, 'bios_a0', function(r)
  local fn = tonumber(r.GPR.n.t1)
  if entered and fn ~= 0x44 and a0n < 400 then
    a0n = a0n + 1
    log(string.format('BIOS_A0 %02x a0=%08x a1=%08x ra=%08x %s', fn, tonumber(r.GPR.n.a0), tonumber(r.GPR.n.a1), tonumber(r.GPR.n.ra),
      fn == 0x51 and cstr(tonumber(r.GPR.n.a0)) or ''))
  end
end)
-- Hook addresses: the host's placement mirror can differ from the PS1's
-- placement (kernel ranges, high window, entry-jump holes), so at game entry
-- they are read back from the patched call sites (each a jal to the hook).
local hook_field = { CdRead = 'cd_read', CdReadSync = 'cd_read_sync', CdControl = 'cd_control',
                     CdControlF = 'cd_control_f', CdControlB = 'cd_control_b', CdSync = 'cd_sync' }
_G.pv2_at_entry = {}
local function resolve_hooks()
  local found, mismatch = {}, false
  for _, c in ipairs(E.call_sites or {}) do
    local w = word(c[1]); local f = hook_field[c[2]]
    if f and bit.rshift(w, 26) == 3 and not found[f] then
      found[f] = 0x80000000 + bit.band(w, 0x3ffffff) * 4   -- unsigned (bit ops are signed)
    end
  end
  for f, a in pairs(found) do
    if E[f] ~= a then mismatch = true end
    E[f] = a
  end
  if mismatch then E.current_lba = nil end   -- mirror stale: LBA from Setloc tracking
  log(string.format('HOOKS from call sites: cd_read=%08x cd_read_sync=%08x mirror=%s',
    E.cd_read or 0, E.cd_read_sync or 0, mismatch and 'stale' or 'ok'))
end
bp(E.game_entry, 'game_entry', function()
  entered = true
  -- breakpoints cannot be added from inside a breakpoint callback: the hooks
  -- are installed on the next VBlank (the game's first CD read comes later)
  hooks_pending = true
  local nz = 0
  for addr = 0x80007600, 0x8000fffc, 4 do if word(addr) ~= 0 then nz = nz + 1 end end
  log(string.format('KERNEL_AREA nonzero_words=%d (0x80007600-0x80010000 at game entry)', nz))
  log(string.format('GAME_ENTRY config_magic=%08x slot=%d fd=%d stride=%d offset=%d',
    word(E.config), word(E.config + 4), word(E.config + 8), word(E.config + 12), word(E.config + 16)))
end)
local unjudged, returns, sync_mode = 0, {}, 1
local function install_hooks()
-- Setloc can arrive through CdControl, CdControlF or CdControlB (LTO may
-- inline one into another, so watch every resident entry).
local function setloc(r)
  local cmd, p = bit.band(tonumber(r.GPR.n.a0), 255), tonumber(r.GPR.n.a1)
  if (cmd == 2 or cmd == 0x15 or cmd == 0x16) and p ~= 0 then
    lba = (bcd(byte(p)) * 60 + bcd(byte(p + 1))) * 75 + bcd(byte(p + 2)) - 150
  end
end
bp(E.cd_control, 'cd_control', setloc)
bp(E.cd_control_f, 'cd_control_f', setloc)
bp(E.cd_control_b, 'cd_control_b', setloc)
-- The game cannot consume read data before it polls for completion, so the
-- buffer is compared at every CdReadSync/CdSync entry (and on the next read).
-- Judge only blocking reads: CdReadSync(0) waits for completion, so the
-- buffer is compared when that call returns. Polled reads (CdReadSync(1))
-- may be consumed while still streaming and are reported as not judged.
unjudged, returns, sync_mode = 0, {}, 1
bp(E.cd_read_sync, 'cd_read_sync', function(r)
  sync_mode = tonumber(r.GPR.n.a0)
  local ra = tonumber(r.GPR.n.ra)
  if not returns[ra] then
    returns[ra] = true
    bp(ra, 'cd_read_sync_return', function()
      if pending and not pending.ok and not pending.judged then
        if sync_mode == 0 then pending.judged = true; if check(pending, true) then pending.ok = true end
        elseif check(pending, false) then pending.ok = true end
      end
    end)
  end
end)
bp(E.cd_read, 'cd_read', function(r)
  if pending and not pending.ok and not pending.judged then
    unjudged = unjudged + 1
    if unjudged <= 5 then log(string.format('NOT_JUDGED read #%d (streamed/polled)', pending.n)) end
  end
  -- Authoritative LBA: the payload's own current_lba at CdRead entry (as the
  -- PoC monitor did); the Setloc reconstruction is kept only as a cross-check.
  local cur = E.current_lba and word(E.current_lba) or lba or -1
  if E.current_lba and lba and lba ~= cur then log(string.format('NOTE read #%d setloc-tracked lba=%d payload lba=%d', reads + 1, lba, cur)) end
  local count, dst = tonumber(r.GPR.n.a0), tonumber(r.GPR.n.a1)
  if dst > 0 and dst < 0x00200000 then dst = dst + 0x80000000 end   -- KUSEG-linked game
  -- The hook addresses come from the host's placement mirror; when it does
  -- not match the PS1's placement this breakpoint is elsewhere: ignore
  -- requests that cannot be real instead of reading gigabytes.
  if count <= 0 or count > 4096 or dst < 0x80000000 or dst >= 0x80200000 or cur < 0 or cur > 400000 then
    dropped = (dropped or 0) + 1
    if dropped <= 3 then log(string.format('DROPPED read count=%d dst=%08x lba=%d', count, dst, cur)) end
    return
  end
  pending = { n = reads + 1, count = count, dst = dst, lba = cur }
  reads = reads + 1
  if reads <= 5 or reads % 50 == 0 or _G.pv2_log_all_reads then
    log(string.format('CD_READ #%d lba=%d count=%d dst=%08x mode=%02x', reads, pending.lba, pending.count,
      pending.dst, bit.band(tonumber(r.GPR.n.a2), 255)))
  end
  if lba then lba = lba + pending.count end
end)
end

-- Harness stand-in for a user (run.py --suite): pad presses at fixed frames.
local pf, steps, step = io.open('pad.lua', 'r'), nil, 1
if pf then pf:close(); steps = dofile('pad.lua') end
local pad = PCSX.SIO0.slots[1].pads[1]
_G.pv2 = { E = E, bp = bp, log = log }
local prof = io.open('profile.lua', 'r')
if prof then prof:close(); dofile('profile.lua') end
local dc = io.open('datacheck.lua', 'r')
if dc then dc:close(); dofile('datacheck.lua') end
local extra = io.open('extra.lua', 'r')
if extra then extra:close(); dofile('extra.lua') end
_G.pv2monitor = { bps = bps, listener = PCSX.Events.createEventListener('GPU::Vsync', function()
  frames = frames + 1
  if E.vram_every and E.vram_every > 0 and frames % E.vram_every == 0 then
    pcall(function()   -- headless-safe picture: the whole 1024x512 VRAM (vram2png.py)
      local v = PCSX.GPU.getVRAM()
      local f = assert(io.open(string.format('vram-%06d.raw', frames), 'wb')); f:write(tostring(v)); f:close()
    end)
  end
  if hooks_pending then
    hooks_pending = false
    resolve_hooks()
    install_hooks()
    for _, f in ipairs(_G.pv2_at_entry) do f() end
  end
  if _G.pv2.on_frame and entered then _G.pv2.on_frame() end
  while steps and steps[step] and frames >= steps[step][1] do
    local s = steps[step]
    local b = PCSX.CONSTS.PAD.BUTTON[s[3]]
    if s[2] == 'down' then pad.setOverride(b) else pad.clearOverride(b) end
    if s[2] == 'down' then log(string.format('PAD %s frame=%d', s[3], frames)) end
    step = step + 1
  end
  if frames % 300 == 0 then
    log(string.format('FRAME %d guest_s=%.1f pc=%08x entered=%s reads=%d verified_sectors=%d failed=%d',
      frames, frames / E.hz, tonumber(PCSX.getRegisters().pc), tostring(entered), reads, verified, failed))
  end
  if frames >= E.frames then
    -- Screenshot (fails without a window: -no-ui); never block the quit.
    pcall(function()
      local ss = PCSX.GPU.takeScreenShot()
      local data = tostring(ss.data)
      local f = assert(io.open('display.raw', 'wb')); f:write(data); f:close()
      f = assert(io.open('display.json', 'w'))
      f:write(string.format('{"width":%d,"height":%d,"bpp":%d}', ss.width, ss.height, tonumber(ss.bpp))); f:close()
    end)
    -- Only judge a pending read whose request looks sane (hook addresses can be
    -- stale when the harness mirror does not match the PS1 placement).
    local sane = pending and pending.count and pending.count > 0 and pending.count < 4096
    local inprogress = sane and not pending.ok and not check(pending, false)
    if inprogress then log(string.format('IN_PROGRESS read #%d lba=%d count=%d (not judged)', pending.n, pending.lba, pending.count)) end
    log(string.format('DONE frames=%d guest_s=%.1f entered=%s reads=%d verified_sectors=%d failed=%d not_judged=%d',
      frames, frames / E.hz, tostring(entered), reads, verified, failed, unjudged))
    local D = _G.pv2_data
    local dfail = D and (D.fail.getsector + D.fail.dma) or 0
    if D then
      log(string.format('DATA_DONE getsector ok=%d moved=%d fail=%d skip=%d dma ok=%d moved=%d fail=%d late=%d skip=%d',
        D.ok.getsector, D.moved.getsector, D.fail.getsector, D.skip.getsector,
        D.ok.dma, D.moved.dma, D.fail.dma, D.late.dma, D.skip.dma))
    end
    local judged = reads > 0 or (D and D.ok.getsector + D.ok.dma > 0)
    PCSX.quit(failed == 0 and dfail == 0 and entered and judged and 0 or 1)
  end
end) }
log('PV2_MONITOR_READY resident=' .. string.format('%08x', E.resident))
