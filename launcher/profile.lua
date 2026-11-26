local ffi = require('ffi')
local bit = require('bit')
-- Read-path profile (run.py --profile): which CD calls the game makes, how
-- long each takes (CPU cycles, entry to return) and how much of every
-- emulated frame they consume. Read-only. Loaded by monitor.lua.
local P = _G.pv2
local E, bp = P.E, P.bp
local out = assert(io.open('profile.log', 'w'))
local function log(s) out:write(s .. '\n'); out:flush() end
local cyc = function() return tonumber(PCSX.getCPUCycles()) end
local frame_cycles = 33868800 / E.hz
local function fns_now() return { cd_read = E.cd_read, cd_read_sync = E.cd_read_sync, cd_sync = E.cd_sync,
              cd_control = E.cd_control, cd_control_b = E.cd_control_b, cd_control_f = E.cd_control_f } end
local stat, frame, open, rets = {}, {}, {}, {}
local function key(name, mode) return mode and (name .. '(' .. mode .. ')') or name end
table.insert(_G.pv2_at_entry, function()   -- real hook addresses known at entry
for name, addr in pairs(fns_now()) do
  if addr ~= 0 then
    bp(addr, 'prof_' .. name, function(r)
      local ra = tonumber(r.GPR.n.ra)
      local mode = (name == 'cd_read_sync' or name == 'cd_sync') and tonumber(r.GPR.n.a0) or nil
      open[#open + 1] = { name = key(name, mode), t = cyc(), ra = ra, sp = tonumber(r.GPR.n.sp) }
      if not rets[ra] then
        rets[ra] = true
        bp(ra, 'prof_ret', function(r2)
          local sp = tonumber(r2.GPR.n.sp)
          for i = #open, 1, -1 do
            local o = open[i]
            if o.ra == ra and o.sp == sp then
              table.remove(open, i)
              local d = cyc() - o.t
              local s = stat[o.name] or { n = 0, total = 0, max = 0, over_frame = 0 }
              stat[o.name] = s
              s.n, s.total = s.n + 1, s.total + d
              if d > s.max then s.max = d end
              if d > frame_cycles then s.over_frame = s.over_frame + 1 end
              if #open == 0 then frame.busy = (frame.busy or 0) + d end
              frame.calls = (frame.calls or 0) + 1
              break
            end
          end
        end)
      end
    end)
  end
end
end)
-- Game-side pacing (payload independent): VBlanks between successive calls
-- of the game's VSync wait helper. More than the usual count = dropped frame.
local pace, last_v = {}, nil
if E.vsync_fn and E.vsync_fn ~= 0 then
  local mem = PCSX.getMemPtr()
  bp(E.vsync_fn, 'prof_vsync', function()
    local v = tonumber(ffi.cast('int32_t*', mem + bit.band(E.vsync_counter, 0x1fffff))[0])
    if last_v then local d = math.min(v - last_v, 9); pace[d] = (pace[d] or 0) + 1 end
    last_v = v
  end)
end
local thunk_hits, thunk_frames = 0, 0
if E.idle_thunk and E.idle_thunk ~= 0 then
  bp(E.idle_thunk, 'prof_idle', function() thunk_hits = thunk_hits + 1; frame.idle = true end)
end
local hist, frames, quiet = { 0, 0, 0, 0, 0 }, 0, 0
P.on_frame = function()
  frames = frames + 1
  local b = (frame.busy or 0) / frame_cycles
  if not frame.calls then quiet = quiet + 1
  elseif b < 0.1 then hist[1] = hist[1] + 1 elseif b < 0.25 then hist[2] = hist[2] + 1
  elseif b < 0.5 then hist[3] = hist[3] + 1 elseif b < 1 then hist[4] = hist[4] + 1 else hist[5] = hist[5] + 1 end
  if frame.idle then thunk_frames = thunk_frames + 1 end
  frame = {}
  if frames % (E.hz * 30) == 0 then
    log(string.format('PROFILE frames=%d no_cd_calls=%d busy<10%%=%d 10-25%%=%d 25-50%%=%d 50-100%%=%d >frame=%d',
      frames, quiet, hist[1], hist[2], hist[3], hist[4], hist[5]))
    local t = {}
    for d = 0, 9 do if pace[d] then t[#t + 1] = d .. ':' .. pace[d] end end
    log('PROFILE pacing vblanks_between_vsync_calls ' .. table.concat(t, ' '))
    log(string.format('PROFILE idle thunk hits=%d frames_with_idle=%d', thunk_hits, thunk_frames))
    if E.idle_stats and E.idle_stats ~= 0 then
      local mem = PCSX.getMemPtr()
      local w = function(i) return tonumber(ffi.cast('uint32_t*', mem + bit.band(E.idle_stats + 4 + 4 * i, 0x1fffff))[0]) end
      log(string.format('PROFILE idle steps=%d skipped_near_vblank=%d unanchored=%d no_clock=%d step_max_lines=%d t1_mode=%04x',
        w(0), w(1), w(2), w(3), w(4), w(5)))
      log(string.format('PROFILE irq ticks=%d spinning=%d steps=%d', w(6), w(7), w(8)))
      if w(6) > 0 then log(string.format('PROFILE idle waits=%d avg_entry_line=%.1f avg_frames_since_anchor=%.2f',
        w(6), w(7) / w(6), w(8) / w(6))) end
    end
    for name, s in pairs(stat) do
      log(string.format('PROFILE   %-16s n=%6d avg=%7.2fms max=%7.2fms over_frame=%d', name, s.n,
        s.total / s.n / 33868.8, s.max / 33868.8, s.over_frame))
    end
  end
end
