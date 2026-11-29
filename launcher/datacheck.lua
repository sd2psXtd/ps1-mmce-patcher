-- Data check for every CD read path (NEXT_SESSION item 58). Loaded by
-- monitor.lua. Read-only: it never writes guest memory or registers.
--
-- Entry points come from the game's own call sites (E.call_sites, the host
-- layout analysis): the JAL there targets the resident (MMCE run) or the
-- original libcd (optical run), so the same check runs on both. Events count
-- only when the call returns to one of those game call sites (ra - 8), which
-- keeps calls made inside the resident or inside libcd out of the model.
--
-- The drive model follows the commands the game issues, not resident state:
-- Setloc sets a target, ReadN/ReadS start there (or continue), each data-ready
-- event the game sees delivers the next sector. CdGetSector / dma_execute
-- deliveries are compared with the disc image at the modelled sector and
-- offset; CdRead stays with monitor.lua's own check.
local P = _G.pv2
local E, log = P.E, P.log
local ffi, bit = require('ffi'), require('bit')
local mem = PCSX.getMemPtr()
local image = assert(io.open(E.bin, 'rb'))
local function u32(v) return v < 0 and v + 4294967296 or v end
local function word(a) return u32(tonumber(ffi.cast('uint32_t*', mem + bit.band(a, 0x1ffffc))[0])) end
local function byte(a) return tonumber(ffi.cast('uint8_t*', mem + bit.band(a, 0x1fffff))[0]) end
local function bcd(v) return bit.rshift(v, 4) * 10 + bit.band(v, 15) end
local out = assert(io.open('data.log', 'w'))
-- events.log: one line per sector the game received (frame since game entry,
-- path, disc LBA) and per CdRead request, for bench/compare.py.
local ev = assert(io.open('events.log', 'w'))
local frame_no = 0
local function event(kind, lba, n) ev:write(string.format('%d %s %d %d\n', frame_no, kind, lba, n or 1)) end
local function dlog(s) out:write(s .. '\n'); out:flush() end

local D = { ok = {}, fail = {}, skip = {}, moved = {}, late = {} }
for _, p in ipairs({ 'getsector', 'dma' }) do D.ok[p], D.fail[p], D.skip[p], D.moved[p], D.late[p] = 0, 0, 0, 0, 0 end
_G.pv2_data = D
local mode, pos, target, reading, in_cdread = 0, nil, nil, false, false
local cur, off = nil, 0           -- sector being delivered, offset in its layout
local logged, traced = 0, 0   -- traced: DELIVER lines when _G.pv2_trace_deliveries (probe)

-- Sector layout for the current mode: raw offset of byte 0, delivered size.
local function layout()
  if E.stride == 2048 then return 0, 2048 end
  if bit.band(mode, 0x20) ~= 0 then return 12, 2340 end
  if bit.band(mode, 0x30) == 0x10 then return 24, 2328 end
  return E.offset, 2048
end
local function raw(lba)
  image:seek('set', lba * E.stride)
  return image:read(E.stride)
end
local function xa_audio(lba)
  if E.stride ~= 2352 or bit.band(mode, 0x40) == 0 then return false end
  local r = raw(lba)
  return r and #r >= 19 and bit.band(r:byte(19), 0x04) ~= 0
end

-- Where did the delivered bytes really come from? LBA +-64, any raw offset.
local function diagnose(lba, got)
  local key = got:sub(1, math.min(32, #got))
  if #key < 8 then return 'too short to locate' end
  for d = 0, 64 do
    for _, l in ipairs(d == 0 and { lba } or { lba - d, lba + d }) do
      if l >= 0 then
        local r = raw(l)
        local at = r and r:find(key, 1, true)
        if at then return string.format('found at lba=%d raw_off=%d', l, at - 1) end
      end
    end
  end
  if key == string.rep('\0', #key) then return 'zeros, not found nearby' end
  return 'not found within +-64 sectors'
end

-- Content index of the data track: first 16 user bytes of every sector -> LBAs
-- (a few per key). Built once at game entry.
local index, sectors = nil, 0
local function build_index()
  index = {}
  image:seek('end'); local total = math.floor(image:seek() / E.stride); image:seek('set', 0)
  local per = 256
  for first = 0, total - 1, per do
    local blk = image:read(E.stride * per)
    if not blk then break end
    for i = 0, math.floor(#blk / E.stride) - 1 do
      local k = blk:sub(i * E.stride + E.offset + 1, i * E.stride + E.offset + 16)
      local l = index[k]
      if not l then index[k] = { first + i } elseif #l < 8 then l[#l + 1] = first + i end
    end
  end
  sectors = total
  dlog(string.format('DATA_INDEX %d sectors', total))
end
local function msf_lba(s) return (bcd(s:byte(1)) * 60 + bcd(s:byte(2))) * 75 + bcd(s:byte(3)) - 150 end
local match = nil   -- disc sector the current delivery has been matched to
local async = nil   -- asynchronous transfer to judge once more at the next event

-- A delivery is judged at the call's return (the bytes are in RAM then).
local function deliver(path, dst, n)
  if dst < 0x00200000 then dst = dst + 0x80000000 end   -- KUSEG-linked game
  local base, size = layout()
  -- the mode only picks the first layout to try (libcd's CdRead reads 12 header
  -- bytes, then 2048, in 2340-byte mode whatever its mode argument says)
  if not index or n <= 0 or off + n > math.max(size, E.stride == 2352 and 2340 or 0) or
     dst < 0x80000000 or dst >= 0x80200000 then
    if _G.pv2_trace_deliveries and traced < 24 then traced = traced + 1
      dlog(string.format('SKIP %s dst=%08x n=%d off=%d size=%d index=%s', path, dst, n, off, size, tostring(index ~= nil))) end
    D.skip[path] = D.skip[path] + 1; off = off + math.max(n, 0); return nil
  end
  local job = { path = path, dst = dst, n = n, off = off, base = base, hint = cur, mode = mode, first = off == 0 or match == nil }
  if _G.pv2_trace_deliveries and traced < 12 then traced = traced + 1; dlog(string.format('DELIVER %s dst=%08x n=%d off=%d hint=%s sp=%08x', path, dst, n, off, tostring(cur), u32(tonumber(PCSX.getRegisters().GPR.n.sp)))) end
  off = off + n
  return job
end
local function equal_at(lba, rawoff, got)
  local r = lba and lba >= 0 and raw(lba)
  return r and r:sub(rawoff + 1, rawoff + #got) == got
end
local function judge(job)
  if not job then return end
  local got = ffi.string(mem + bit.band(job.dst, 0x1fffff), job.n)
  local function locate(rawoff)
    if not job.first and equal_at(match, rawoff, got) then return match end
    if rawoff == 12 and #got >= 4 and E.stride == 2352 then   -- header: the sector names itself
      local l = msf_lba(got)
      if equal_at(l, 12, got) then return l end
    end
    if rawoff == E.offset and #got >= 16 then
      local cands = index[got:sub(1, 16)] or {}
      table.sort(cands, function(a, b) return math.abs(a - (job.hint or a)) < math.abs(b - (job.hint or b)) end)
      for _, l in ipairs(cands) do if equal_at(l, rawoff, got) then return l end end
    end
    if job.hint and equal_at(job.hint, rawoff, got) then return job.hint end
  end
  local rawoff = job.base + job.off
  local found = locate(rawoff)
  if not found and E.stride == 2352 then   -- the other layout (2048 from the user offset / 2340 from 12)
    local alt = (job.base == 12 and E.offset or 12) + job.off
    found = locate(alt)
    if found then rawoff = alt end
  end
  -- The drive's sector buffer can be read again from its start (some
  -- StCdInterrupt versions DMA the 8-word header, then re-arm the buffer and
  -- read header + rest: Tomb Raider II): the chunk anywhere in the current
  -- (or hinted) sector counts, and the offset continues from there.
  if not found and #got >= 16 then
    for _, l in ipairs({ match or -1, job.hint or -1 }) do
      local r = l >= 0 and raw(l)
      local at = r and r:find(got, 1, true)
      if at then
        found, rawoff = l, at - 1
        if job.sync_now then off = rawoff - job.base + job.n end
        break
      end
    end
  end
  if found then
    if job.first or found ~= match then event(job.path, found) end
    match = found
    D.ok[job.path] = D.ok[job.path] + 1
    if job.hint and found ~= job.hint and job.first then D.moved[job.path] = D.moved[job.path] + 1 end
    return
  end
  if job.retry then job.retry = nil; job.was_async = true; async = job; return end   -- not landed yet: once more later
  -- An asynchronous transfer unmatched at both checks: Redux's CD DMA had not
  -- landed when the game itself looked (seen on the original NFS III disc at
  -- stream starts). Logged as late, not a failure; synchronous ones are strict.
  local kind = job.was_async and 'late' or 'fail'
  D[kind][job.path] = D[kind][job.path] + 1
  if logged < 20 then
    logged = logged + 1
    local hex = function(x) return (x:sub(1, 16):gsub('.', function(c) return string.format('%02x', c:byte()) end)) end
    local near, diff = job.hint or match, '-'
    local r = near and raw(near)
    if r then
      local want = r:sub(rawoff + 1, rawoff + #got)
      for i = 1, #got do
        if got:byte(i) ~= want:byte(i) then
          local last = i
          for k = #got, i, -1 do if got:byte(k) ~= want:byte(k) then last = k; break end end
          diff = string.format('%d..%d got=%s want=%s', i - 1, last - 1, hex(got:sub(i)), hex(want:sub(i)))
          break
        end
      end
    end
    local s = string.format('DATA_' .. kind:upper() .. ' %s hint_lba=%s raw_off=%d n=%d mode=%02x dst=%08x diff=%s (%s)',
      job.path, tostring(job.hint), rawoff, job.n, job.mode, job.dst, diff, diagnose(job.hint or match or 0, got))
    dlog(s); log(s)
  end
end

-- New sector: a data-ready event the game sees.
local flush_async_ref
local function data_ready()
  if flush_async_ref then flush_async_ref() end
  off, match = 0, nil
  if in_cdread then return end
  if not reading or not pos then cur = nil; return end
  while xa_audio(pos) do pos = pos + 1 end
  cur, pos = pos, pos + 1
end

-- Breakpoints cannot be added inside a breakpoint callback: queue them.
local queue, armed = {}, {}
local function arm(addr, name, fn)
  if addr == 0 or armed[addr] then return end
  armed[addr] = true
  queue[#queue + 1] = { addr, name, fn }
end
local sites = {}
for _, c in ipairs(E.call_sites or {}) do sites[c[1]] = true end
local function from_game(r)   -- KUSEG-linked games return to the KUSEG alias
  local ra = u32(tonumber(r.GPR.n.ra))
  if ra < 0x00200000 then ra = ra + 0x80000000 end
  return sites[ra - 8]
end

local returns = {}   -- ra -> pending job (one in flight per return address)
local function on_return(ra, path)
  arm(ra, path .. '_ret', function() local j = returns[ra]; returns[ra] = nil; judge(j) end)
end

local handlers = {}
local function control(r)
  if not from_game(r) then return end
  local cmd, p = bit.band(tonumber(r.GPR.n.a0), 255), u32(tonumber(r.GPR.n.a1))
  in_cdread = false
  -- libcd issues Setloc first when ReadN/ReadS/SeekL/SeekP/Play get a parameter
  if (cmd == 2 or cmd == 6 or cmd == 0x1b or cmd == 0x15 or cmd == 0x16 or cmd == 3) and p ~= 0 then
    target = (bcd(byte(p)) * 60 + bcd(byte(p + 1))) * 75 + bcd(byte(p + 2)) - 150
  end
  if cmd == 2 and p ~= 0 then
    target = (bcd(byte(p)) * 60 + bcd(byte(p + 1))) * 75 + bcd(byte(p + 2)) - 150
  elseif cmd == 0x0e and p ~= 0 then mode = byte(p)
  elseif cmd == 6 or cmd == 0x1b then
    if target then pos, target = target, nil end
    reading, cur = pos ~= nil, nil
  elseif cmd == 0x15 or cmd == 0x16 then
    if target then pos, target = target, nil end
  elseif cmd == 8 or cmd == 9 then reading, cur = false, nil
  end
end
handlers.CdControl, handlers.CdControlF, handlers.CdControlB = control, control, control
handlers.CdRead = function(r)
  if not from_game(r) then return end
  local count = tonumber(r.GPR.n.a0)
  mode = bit.band(tonumber(r.GPR.n.a2), 255)
  local start = target or pos
  target = nil
  if start and count > 0 and count < 4096 then pos = start + count; event('cdread', start, count) end
  in_cdread, reading, cur = true, false, nil
end
local callbacks = {}
handlers.CdReadyCallback = function(r)   -- any caller (the stream library registers its own)
  local fn = u32(tonumber(r.GPR.n.a0))
  if fn > 0 and fn < 0x00200000 then fn = fn + 0x80000000 end   -- KUSEG alias, same RAM
  if fn >= 0x80000000 and fn < 0x80200000 and not callbacks[fn] then
    callbacks[fn] = true
    arm(fn, 'ready_cb', function(c) if tonumber(c.GPR.n.a0) == 1 then data_ready() end end)
  end
end
handlers.CdReady = function(r)
  if not from_game(r) then return end
  local ra = u32(tonumber(r.GPR.n.ra))
  arm(ra, 'cd_ready_ret', function(c) if tonumber(c.GPR.n.v0) == 1 then data_ready() end end)
end
local function get_sector(r)
  if not from_game(r) then return end
  local ra = u32(tonumber(r.GPR.n.ra))
  returns[ra] = deliver('getsector', u32(tonumber(r.GPR.n.a0)), tonumber(r.GPR.n.a1) * 4)
  if returns[ra] then returns[ra].sync_now = true end
  on_return(ra, 'getsector')
end
handlers.CdGetSector, handlers.CdGetSector2 = get_sector, get_sector
-- An asynchronous transfer (sync argument 0) has not landed when the call
-- returns: if it does not match there, it is judged once more at the next
-- event (next transfer, data-ready, VBlank), before the game reuses it.
local function flush_async() local j = async; async = nil; judge(j) end
flush_async_ref = flush_async
handlers.dma_execute = function(r)
  if not from_game(r) or tonumber(r.GPR.n.a0) ~= 3 then return end
  flush_async()
  local _, size = layout()
  if size == 2340 and off == 0 then off = 12 end  -- header bytes read from the data register
  local sp = u32(tonumber(r.GPR.n.sp))
  local job = deliver('dma', u32(tonumber(r.GPR.n.a1)), tonumber(r.GPR.n.a3) * 4)
  if job and word(sp + 20) == 0 then job.retry = true elseif job then job.sync_now = true end
  local ra = u32(tonumber(r.GPR.n.ra))
  returns[ra] = job
  on_return(ra, 'dma')
end

-- One breakpoint per distinct call-site target and name (JAL decoded from RAM:
-- the resident's entry in an MMCE run, libcd's in an optical one).
local armed_targets = {}
local function arm_sites(list, label)
  local n = 0
  for _, c in ipairs(list) do
    sites[c[1]] = true
    local h, w = handlers[c[2]], word(c[1])
    if h and bit.rshift(w, 26) == 3 then
      local t = 0x80000000 + bit.band(w, 0x3ffffff) * 4
      local key = c[2] .. t
      if not armed_targets[key] then armed_targets[key] = true; P.bp(t, 'data_' .. c[2], h); n = n + 1 end
    end
  end
  dlog(string.format('DATA_CHECK armed %s: %d new entries', label, n))
end
_G.pv2_at_entry[#_G.pv2_at_entry + 1] = function()
  arm_sites(E.call_sites or {}, 'boot EXE')
  build_index()
end
-- Modules (other PS-X EXEs on the disc, from run.py): armed on the VBlank after
-- their entry PC runs with the module's own code there (entry words compared,
-- JAL words skipped: the launcher patches those), so boot code that happens to
-- sit at the same address does not arm anything.
local module_queue = {}
for _, m in ipairs(E.modules or {}) do
  P.bp(m.pc, 'module_entry', function()
    for i, w in ipairs(m.words) do
      local v = word(m.pc + 4 * (i - 1))
      if w ~= 0 and v ~= w then return end
    end
    module_queue[#module_queue + 1] = m
  end)
end
local prev_mod = P.on_frame
P.on_frame = function()
  if prev_mod then prev_mod() end
  for _, m in ipairs(module_queue) do arm_sites(m.sites, 'module ' .. m.name) end
  module_queue = {}
end
local prev = P.on_frame
local frames = 0
P.on_frame = function()
  if prev then prev() end
  frames = frames + 1
  frame_no = frames
  if frames % 60 == 0 then ev:flush() end
  flush_async()
  for _, q in ipairs(queue) do P.bp(q[1], q[2], q[3]) end
  queue = {}
  if frames % 300 == 0 then
    local s = string.format('DATA getsector ok=%d moved=%d fail=%d skip=%d dma ok=%d moved=%d fail=%d late=%d skip=%d',
      D.ok.getsector, D.moved.getsector, D.fail.getsector, D.skip.getsector, D.ok.dma, D.moved.dma, D.fail.dma, D.late.dma, D.skip.dma)
    dlog(s); log(s)
  end
end
