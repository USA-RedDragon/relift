local io_open = io.open
local scenario_path = os.getenv("ORACLE_SCENARIO")
local out_path = os.getenv("ORACLE_OUT")

local MSR = 0x2FFD
local DATA = 0x3FFD
local STUB = 0x8080
local LOOP = 0x8000
local LASTCMD = 0x8F00
local DONE = 0x8F01
local COUNT = 0x8F02
local DIR = 0x8F03
local BUF = 0x9000

local loop_code = {
    0x01, 0xFD, 0x3F, 0x3A, 0x00, 0x8F, 0xED, 0x79, 0x21, 0x00, 0x90, 0x06, 0x2F,
    0x3A, 0x03, 0x8F, 0xB7, 0x20, 0x14,
    0xED, 0x78, 0xF2, 0x13, 0x80, 0xE6, 0x20, 0x28, 0x1E, 0x06, 0x3F, 0xED, 0x78,
    0x77, 0x23, 0x06, 0x2F, 0xC3, 0x13, 0x80,
    0xED, 0x78, 0xF2, 0x27, 0x80, 0xE6, 0x20, 0x28, 0x0A, 0x06, 0x3F, 0x7E, 0xED,
    0x79, 0x23, 0x06, 0x2F, 0x18, 0xED,
    0x22, 0x02, 0x8F, 0x3E, 0x01, 0x32, 0x01, 0x8F, 0x18, 0xFE,
}
local stub_code = { 0xF3, 0x31, 0x00, 0x8E, 0x18, 0xFE }
local Z80_HZ = 3546900
local CAL = 0x8100
local cal_code = {
    0x01, 0xFD, 0x2F, 0x11, 0x00, 0x00, 0x13, 0xED, 0x78, 0xE6, 0xC0, 0xFE, 0xC0, 0x20, 0xF7,
    0xED, 0x53, 0x02, 0x8F, 0x3E, 0x01, 0x32, 0x01, 0x8F, 0x18, 0xFE,
}

local cpu, prog, iosp
local out = assert(io_open(out_path, "w"))
local step_no = 0

local step_ns = 0

local function now_ns()
    local t = manager.machine.time
    return t.seconds * 1000000000 + t.nsec
end

local function hex(list)
    local t = {}
    for i, v in ipairs(list) do
        t[i] = string.format("%02X", v)
    end
    return table.concat(t, " ")
end

local function fnv(bytes)
    local h = 0x811C9DC5
    for _, b in ipairs(bytes) do
        h = ((h ~ b) * 0x01000193) & 0xFFFFFFFF
    end
    return h
end

local function wait(n)
    for _ = 1, n do
        coroutine.yield()
    end
end

local function msr()
    return iosp:read_u8(MSR)
end

local function put_bytes(bytes)
    for _, b in ipairs(bytes) do
        local tries = 0
        while (msr() & 0xC0) ~= 0x80 do
            tries = tries + 1
            if tries > 500 then
                return false
            end
            coroutine.yield()
        end
        step_ns = now_ns()
        iosp:write_u8(DATA, b)
    end
    return true
end

local function results()
    local res = {}
    local idle = 0
    while true do
        local m = msr()
        if (m & 0xC0) == 0xC0 then
            res[#res + 1] = iosp:read_u8(DATA)
        elseif m == 0x80 then
            break
        else
            idle = idle + 1
            if idle > 600 then
                res[#res + 1] = 0x1000
                break
            end
            coroutine.yield()
        end
    end
    return res
end

local function sis()
    put_bytes({ 0x08 })
    return results()
end

local function parse_hex(words, from)
    local bytes = {}
    for i = from, #words do
        bytes[#bytes + 1] = tonumber(words[i], 16)
    end
    return bytes
end

local function pat(k, n)
    local d = {}
    for i = 0, n - 1 do
        d[#d + 1] = (k * 37 + i * 13 + 1) & 0xFF
    end
    return d
end

local function make_data(spec)
    local kind, a, b, c = spec:match("^(%a+):?([^:]*):?([^:]*):?([^:]*)$")
    if kind == "lin" then
        local d = {}
        for i = 0, tonumber(a) - 1 do
            d[#d + 1] = (i * 3 + 0x55) & 0xFF
        end
        return d
    elseif kind == "pat" then
        return pat(tonumber(a), tonumber(b))
    elseif kind == "patflip" then
        local d = pat(tonumber(a), tonumber(b))
        local idx = tonumber(c) + 1
        d[idx] = d[idx] ~ 0xFF
        return d
    elseif kind == "ids" then
        local d = {}
        for word in a:gmatch("[^,]+") do
            for j = 1, #word, 2 do
                d[#d + 1] = tonumber(word:sub(j, j + 1), 16)
            end
        end
        return d
    end
    return {}
end

local function exec(bytes, data)
    for i = 1, #bytes - 1 do
        if not put_bytes({ bytes[i] }) then
            return -1, {}, { 0x1001 }
        end
    end
    for i, v in ipairs(data or {}) do
        prog:write_u8(BUF + i - 1, v)
    end
    prog:write_u8(DIR, data and 1 or 0)
    prog:write_u8(DONE, 0)
    while (msr() & 0xC0) ~= 0x80 do
        coroutine.yield()
    end
    step_ns = now_ns()
    cpu.state["BC"].value = 0x3FFD
    cpu.state["PC"].value = LOOP + 8
    iosp:write_u8(DATA, bytes[#bytes])
    local frames = 0
    while prog:read_u8(DONE) == 0 do
        frames = frames + 1
        if frames > 600 then
            return -1, {}, { 0x1002 }
        end
        coroutine.yield()
    end
    local n = (prog:read_u8(COUNT) | (prog:read_u8(COUNT + 1) << 8)) - BUF
    local got = {}
    if data == nil then
        for i = 0, math.min(n, 0x3000) - 1 do
            got[#got + 1] = prog:read_u8(BUF + i)
        end
    end
    return n, got, results()
end

local function log(kind, n, h, res)
    step_no = step_no + 1
    out:write(string.format("%d %s n=%d h=%08X r=%s t=%d\n", step_no, kind, n, h, hex(res), step_ns))
    out:flush()
end

local function run_step(line)
    local words = {}
    for w in line:gmatch("%S+") do
        words[#words + 1] = w
    end
    local kind = words[1]
    step_ns = now_ns()
    if kind == nil then
        return
    elseif kind == "drain" then
        local guard = 0
        while true do
            local r = sis()
            if r[1] == 0x80 or guard > 8 then
                break
            end
            guard = guard + 1
        end
    elseif kind == "spec" then
        put_bytes(parse_hex(words, 2))
        log("spec", 0, 0, {})
    elseif kind == "sis" then
        log("sis", 0, 0, sis())
    elseif kind == "cmd" then
        put_bytes(parse_hex(words, 2))
        log("cmd", 0, 0, results())
    elseif kind == "seek" then
        put_bytes(parse_hex(words, 2))
        local frames = 0
        while (msr() & 0x1F) ~= 0 and frames < 300 do
            frames = frames + 1
            coroutine.yield()
        end
        log("seek", 0, 0, sis())
    elseif kind == "cal" then
        local bytes = parse_hex(words, 2)
        for i = 1, #bytes - 1 do
            put_bytes({ bytes[i] })
        end
        prog:write_u8(DONE, 0)
        while (msr() & 0xC0) ~= 0x80 do
            coroutine.yield()
        end
        step_ns = now_ns()
        cpu.state["PC"].value = CAL
        iosp:write_u8(DATA, bytes[#bytes])
        local frames = 0
        while prog:read_u8(DONE) == 0 and frames < 600 do
            frames = frames + 1
            coroutine.yield()
        end
        local n = prog:read_u8(COUNT) | (prog:read_u8(COUNT + 1) << 8)
        log("cal", n, Z80_HZ, results())
    elseif kind == "rd" then
        local n, got, res = exec(parse_hex(words, 2), nil)
        log("rd", n, fnv(got), res)
    elseif kind == "wr" then
        local data = make_data(words[2])
        local n, _, res = exec(parse_hex(words, 3), data)
        log("wr", n, fnv(data), res)
    end
end

local function main()
    wait(200)
    cpu = manager.machine.devices[":maincpu"]
    prog = cpu.spaces["program"]
    iosp = cpu.spaces["io"]
    for i, v in ipairs(stub_code) do
        prog:write_u8(STUB + i - 1, v)
    end
    for i, v in ipairs(loop_code) do
        prog:write_u8(LOOP + i - 1, v)
    end
    for i, v in ipairs(cal_code) do
        prog:write_u8(CAL + i - 1, v)
    end
    cpu.state["PC"].value = STUB
    wait(2)
    local bank678 = prog:read_u8(0x5B67)
    iosp:write_u8(0x1FFD, bank678 | 0x08)
    out:write(string.format("0 motor t=%d\n", now_ns()))
    wait(75)
    for line in assert(io_open(scenario_path)):lines() do
        run_step(line)
        wait(2)
    end
    out:close()
    manager.machine:exit()
end

local co = coroutine.create(main)
sub = emu.add_machine_frame_notifier(function()
    if coroutine.status(co) ~= "dead" then
        local ok, err = coroutine.resume(co)
        if not ok then
            out:write("error " .. tostring(err) .. "\n")
            out:close()
            manager.machine:exit()
        end
    end
end)
