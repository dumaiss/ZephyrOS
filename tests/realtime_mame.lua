-- license:BSD-3-Clause
-- The real-time workload on MAME's zephyr80mk2 (tests/realtime_mame.py):
-- West of House's build through the acceptance walkthrough,
-- driven by keys, with every DAC write captured.  Runs under the
-- emulator's harness.lua (Zephyr-80 Code/MODERN/Emulator/tests).
--
-- Files in HARNESS_DIR:
--   dac.bin     every write of the DAC port (E4h, any A15-A8): f64 emulated
--               seconds, u8 value, u16 the ring's level (samples) at it
--   phases.tsv  each phase's end: name, emulated s, when its last key went
--               down, the handler's underrun and drain page counters (-1
--               before the handler is installed), the probe's epoch, room,
--               commands, output hash, DAC writes so far, the ring's minimum
local H = harness
local C = H.vdp.console
local K = H.keyboard
local lio = io

if os.getenv("HARNESS_FONT") then C.load_font(os.getenv("HARNESS_FONT")) end

local P = "/> "
local PAGE = 0x2000
local PROBE = tonumber(os.getenv("RT_PROBE"))
local DAT = tonumber(os.getenv("RT_DAT_IMAGES"))
local WR_AT = tonumber(os.getenv("RT_WR_AT"))
local END_AT = tonumber(os.getenv("RT_END_AT"))
local COMMANDS = {}
for word in (os.getenv("RT_COMMANDS") or "look inventory north"):gmatch("%S+") do COMMANDS[#COMMANDS + 1] = word end
local sram = H.machine.memory.shares[":sram"]
H.check(sram, "no :sram share")

-- Physical memory through the SRAM share (80000h-FFFFFh).
local function phys(pa) return sram:read_u8(pa - 0x80000) end
local function common(addr) return phys(0x7F * PAGE + (addr - 0xE000)) end
local function common16(addr) return common(addr) | (common(addr + 1) << 8) end
-- Fixed nucleus entries 1-2 retain their boot SRAM pages in the system DAT.
local function fixed(addr) return phys((0x40 + (addr >> 13)) * PAGE + (addr & 0x1FFF)) end

-- WoH's probe: the process whose DAT image page shows 'WOH0' there.
local probe_pa
local function find_probe()
    for pid = 1, 15 do
        local page = fixed(DAT + 8 * pid + (PROBE >> 13))
        if page >= 0x40 and page < 0x80 then
            local pa = page * PAGE + (PROBE & 0x1FFF)
            if phys(pa) == 0x57 and phys(pa + 1) == 0x4F and phys(pa + 2) == 0x48 and phys(pa + 3) == 0x30 then
                return pa
            end
        end
    end
end
local function probe()
    if not probe_pa then probe_pa = find_probe() end
    if not probe_pa then return nil end
    local function b(n) return phys(probe_pa + n) end
    local function w(n) return b(n) | (b(n + 1) << 8) end
    if b(0) ~= 0x57 or b(3) ~= 0x30 then probe_pa = nil; return nil end
    return { waiting = b(4), epoch = w(5), room = w(7), commands = w(17),
             hash = w(23) | (w(25) << 16), title = b(31) }
end

-- Command lane traffic observed at the guest ports.  A completed host
-- request must have a CRC-valid matching reply; a paced-slot underrun can
-- corrupt the wire even when the guest writes a complete request.
local lane
if os.getenv("RT_LANE_LOG") == "1" then
    lane = assert(lio.open(H.dir .. "/lane.tsv", "w"))
    lane:write("event\ttime_s\ttype\tseq\tstatus\tdata\tcrc_ok\n")
    local function crc(bytes, first, last)
        local value = 0
        for i = first, last do
            value = value ~ (bytes[i] << 8)
            for _ = 1, 8 do
                value = ((value << 1) ~ ((value & 0x8000 ~= 0) and 0x1021 or 0)) & 0xFFFF
            end
        end
        return value
    end
    local tx, rx = {}, {}
    local function feed(bytes, value, event)
        bytes[#bytes + 1] = value
        while #bytes > 0 and bytes[1] ~= 0xA5 do table.remove(bytes, 1) end
        if #bytes >= 2 and bytes[2] ~= 0x5A then
            table.remove(bytes, 1)
            return
        end
        if #bytes < 4 then return end
        local length = bytes[3] | (bytes[4] << 8)
        if length < 3 or length > 29 then
            for i = #bytes, 1, -1 do bytes[i] = nil end
            return
        end
        local total = length + 6
        if #bytes < total then return end
        local data = {}
        for i = 8, total - 2 do data[#data + 1] = string.format("%02x", bytes[i]) end
        local valid = crc(bytes, 3, total - 2) == ((bytes[total - 1] << 8) | bytes[total])
        lane:write(string.format("%s\t%.7f\t%02x\t%02x\t%02x\t%s\t%d\n",
            event, H.now(), bytes[5], bytes[6], bytes[7], table.concat(data), valid and 1 or 0))
        lane:flush()
        for i = #bytes, 1, -1 do bytes[i] = nil end
    end
    H.keep(H.io:install_write_tap(0x0000, 0xffff, "rt-command-tx", function(offset, data)
        if offset & 0xff == 0x32 then feed(tx, data, "request") end
    end))
    H.keep(H.io:install_read_tap(0x0000, 0xffff, "rt-command-rx", function(offset, data)
        if offset & 0xff == 0x32 then feed(rx, data, "reply") end
    end))
end

-- The DAC stream, with the ring's level at each write.
local out = assert(lio.open(H.dir .. "/dac.bin", "wb"))
local buffer, writes, level_min = {}, 0, 1 << 30
local function level()
    local rd_lo, rd_hi = common(0xFC12), common(0xFC13)
    local wr, stop = common(WR_AT), common(END_AT)
    local pages = stop - 0xF0
    if pages <= 0 then return 0xFFFF end
    return (256 - rd_lo) + 256 * ((wr - rd_hi - 1) % pages)
end
H.keep(H.io:install_write_tap(0x0000, 0xffff, "rt-dac", function(offset, data)
    if offset & 0xff ~= 0xe4 then return end
    writes = writes + 1
    local l = level()
    if l < level_min then level_min = l end
    buffer[#buffer + 1] = string.pack("<dBH", H.now(), data, math.min(l, 0xFFFF))
    if #buffer >= 4096 then out:write(table.concat(buffer)); buffer = {} end
end))

local phases = assert(lio.open(H.dir .. "/phases.tsv", "w"))
phases:write("phase\temulated_s\tlast_key_s\tunder\tdrain\tepoch\troom\tcommands\thash\tdac_writes\tring_min\n")
local function installed() return common(0xFC10) == 0xF5 end   -- the handler's PUSH AF
local function mark(name, key)
    local s = probe() or { epoch = -1, room = -1, commands = -1, hash = 0 }
    local under = installed() and common16(0xFC04) or -1
    local drain = installed() and common16(0xFC06) or -1
    if under >= 0 then under = (under - drain) & 0xFFFF end
    phases:write(string.format("%s\t%.6f\t%.6f\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", name, H.now(),
        key or H.now(), under, drain, s.epoch, s.room, s.commands, s.hash, writes, level_min))
    phases:flush()
    level_min = 1 << 30
    H.trace("phase %s at %.3f emulated s", name, H.now())
end

H.case_body("realtime", function()
    C.wait(P, 60, "the KonaOS shell prompt on the card root")
    mark("shell")
    K.type("/fs/woh.exe /fs/WOH.KPR")
    local key = H.now()
    K.type("\r")
    H.wait(function() local s = probe(); return s and s.title == 1 end, 60, "the WoH title")
    mark("title", key)
    key = H.now()
    K.type(" ")
    H.wait(function() local s = probe(); return s and s.waiting == 1 and s.epoch >= 1 end, 120, "the first prompt")
    mark("startup", key)
    for i, command in ipairs(COMMANDS) do
        K.type(command)
        key = H.now()
        K.type("\r")
        H.wait(function() local s = probe(); return s and s.waiting == 1 and s.epoch >= i + 1 end, 120,
            "the prompt after " .. command)
        mark(command, key)
    end
    K.chord({ 0xE0, 0x14 })      -- Ctrl-Q: Left Control, Q
    C.wait("woh: finished", 30, "WoH's exit")
    mark("quit")
    if #buffer > 0 then out:write(table.concat(buffer)) end
    out:close()
    phases:close()
    if lane then lane:close() end
    return string.format("%d DAC writes", writes)
end)
