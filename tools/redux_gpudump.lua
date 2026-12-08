-- GPU dumps in PCSX-Redux. Load with -dofile, call with -exec:
--   Record(path, start, count): starts Redux's dump recorder at vblank START (counted from boot), stops after COUNT
--     vsyncs, writes Redux's own VRAM then to PATH.vram and quits. Runs beside a driver script (driver run's extra args).
--   Play(path, dir, first, last): plays the dump in Redux's dump player and writes VRAM after each vsync FIRST..LAST
--     to DIR/vram-V.bin (LAST 0: the last vsync of the dump; FIRST 0: LAST only), then quits.
local ffi = require('ffi')

local function writeVram(path, vram)
    local file = assert(io.open(path, 'wb'))
    -- Redux keeps 2 MiB; VRAM is the first 1024x512 pixels.
    file:write(ffi.string(vram.data, math.min(vram.size, 1024 * 512 * 2)))
    file:close()
end

function Record(path, start, count)
    local vsyncs = 0
    RecordListener = PCSX.Events.createEventListener('GPU::Vsync', function()
        vsyncs = vsyncs + 1
        if vsyncs == start then
            PCSX.GPU.startDump(path)
        elseif vsyncs > start and PCSX.GPU.getDumpFrames() >= count then
            PCSX.GPU.stopDump()
            writeVram(path .. '.vram', PCSX.GPU.getVRAM())
            print(string.format('gpudump: recorded %d vsyncs from vblank %d into %s', count, start, path))
            PCSX.quit(0)
        end
    end)
end

function Play(path, dir, first, last)
    local player = PCSX.GPU.DumpPlayer
    if not player.load(path) then
        print('gpudump: cannot load ' .. path)
        PCSX.quit(1)
        return
    end
    local frames = player.getFrameCount()
    if last == 0 or last > frames then last = frames end
    if first == 0 then first = last end
    for vsync = 1, last do
        if not player.step() then break end
        if vsync >= first then writeVram(string.format('%s/vram-%d.bin', dir, vsync), player.getVRAM()) end
    end
    print(string.format('gpudump: played %s, %d vsyncs, wrote %d-%d', path, frames, first, last))
    PCSX.quit(0)
end
