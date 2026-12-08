-- Card call log for run.sh (needs -debugger -dofile): each libmcrd call with its arguments, return value and, for
-- MemCardSync, the command and result it wrote. Repeats of the same line are counted. Output: card.txt in the run dir.
local ffi = require('ffi')
local OUT = 'card.txt'

local function readWord(addr)
    local mem = ffi.cast('uint32_t *', PCSX.getMemPtr())
    return mem[bit.rshift(bit.band(addr, 0x7fffff), 2)]
end

local function readString(addr)
    local mem = ffi.cast('uint8_t *', PCSX.getMemPtr())
    local s, a = {}, bit.band(addr, 0x7fffff)
    for i = 0, 31 do
        local c = mem[a + i]
        if c == 0 then break end
        s[#s + 1] = string.char(c)
    end
    return table.concat(s)
end

local file = io.open(OUT, 'w')
local last, repeats = nil, 0
local function log(s)
    if s == last then
        repeats = repeats + 1
        return
    end
    if repeats > 0 then file:write(string.format('  (x%d)\n', repeats + 1)) end
    file:write(s .. '\n')
    file:flush()
    last, repeats = s, 0
end

local function signed(v)
    v = tonumber(v)
    return v >= 0x80000000 and v - 0x100000000 or v
end

-- name, address, argument formatter (a0-a3 and the stack arguments), formatter of the outputs after the return
local funcs = {
    {'MemCardStart', 0x80099858},
    {'MemCardStop', 0x800998c8},
    {'MemCardExist', 0x80099908, function(g) return string.format('chan=%d', g.a0) end},
    {'MemCardAccept', 0x80099c8c, function(g) return string.format('chan=%d', g.a0) end},
    {'MemCardFormat', 0x8009aefc, function(g) return string.format('chan=%d', g.a0) end},
    {'MemCardCreateFile', 0x8009ae00, function(g) return string.format('chan=%d name=%s blocks=%d', g.a0, readString(g.a1), g.a2) end},
    {'MemCardReadFile', 0x8009a634, function(g)
        return string.format('chan=%d name=%s ofs=%d bytes=%d', g.a0, readString(g.a1), g.a3, readWord(g.sp + 16)) end},
    {'MemCardWriteFile', 0x8009a854, function(g)
        return string.format('chan=%d name=%s ofs=%d bytes=%d', g.a0, readString(g.a1), g.a3, readWord(g.sp + 16)) end},
    {'MemCardGetDirentry', 0x8009aa74, function(g)
        return string.format('chan=%d name=%s ofs=%d max=%d', g.a0, readString(g.a1), readWord(g.sp + 16), readWord(g.sp + 20)) end,
        function(a) return string.format(' files=%d', signed(readWord(a.a3))) end},
    {'MemCardSync', 0x8009ace4, function(g) return string.format('mode=%d', g.a0) end,
        function(a)
            local cmd = a.a1 ~= 0 and signed(readWord(a.a1)) or '-'
            local res = a.a2 ~= 0 and signed(readWord(a.a2)) or '-'
            return string.format(' cmd=%s result=%s', cmd, res)
        end},
    {'_card_info', 0x8009b0cc, function(g) return string.format('chan=%d', g.a0) end},
    {'_card_load', 0x8009b0dc, function(g) return string.format('chan=%d', g.a0) end},
}

CardBps = {}
local returns = {}  -- return address -> {sp -> pending call}

local function onReturn(ra)
    return function()
        local g = PCSX.getRegisters().GPR.n
        local calls = returns[ra]
        local call = calls and calls[tonumber(g.sp)]
        if call then
            calls[tonumber(g.sp)] = nil
            log(string.format('%s(%s) = %d%s ra=%08x', call.name, call.args, signed(g.v0),
                call.after and call.after(call.regs) or '', ra))
        end
        return true
    end
end

for _, f in ipairs(funcs) do
    local name, addr, args, after = f[1], f[2], f[3], f[4]
    CardBps[#CardBps + 1] = PCSX.addBreakpoint(addr, 'Exec', 4, 'card ' .. name, function()
        local g = PCSX.getRegisters().GPR.n
        local ra = tonumber(g.ra)
        if not returns[ra] then
            returns[ra] = {}
            CardBps[#CardBps + 1] = PCSX.addBreakpoint(ra, 'Exec', 4, 'card return', onReturn(ra))
        end
        returns[ra][tonumber(g.sp)] = {name = name, args = args and args(g) or '', after = after,
            regs = {a1 = tonumber(g.a1), a2 = tonumber(g.a2), a3 = tonumber(g.a3)}}
        return true
    end)
end
log('card: loaded')
