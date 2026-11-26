-- Read-only harness: waits for the guest report's DONE flag, dumps the raw
-- report bytes and exits. It never writes guest memory or registers.
local ffi = require('ffi')
local bit = require('bit')
local report = tonumber(os.getenv('P3_REPORT'), 16)
local out = os.getenv('P3_OUT')
local bytes = 14 * 4 + 8 * 8 * 4 + 32
local mem = PCSX.getMemPtr()
local frames = 0
local function word(a) return tonumber(ffi.cast('uint32_t*', mem + bit.band(a, 0x1fffff))[0]) end
_G.p3listener = PCSX.Events.createEventListener('GPU::Vsync', function()
  frames = frames + 1
  if word(report + 8) == 0x454e4f44 then
    local f = assert(io.open(out, 'wb'))
    f:write(ffi.string(mem + bit.band(report, 0x1fffff), bytes))
    f:close()
    PCSX.log(string.format('P3_DONE frames=%d', frames))
    PCSX.quit(0)
  elseif frames > 3000 then
    PCSX.log('P3_TIMEOUT'); PCSX.quit(3)
  end
end)
PCSX.log('P3_MONITOR_READY')
