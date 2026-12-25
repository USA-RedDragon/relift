local scenario_path = os.getenv("ORACLE_SCENARIO")
local out_path = os.getenv("ORACLE_OUT")
local kind = os.getenv("ORACLE_KIND")

local out = assert(io.open(out_path, "w"))
local step_no = 0
local cpu, prog, iosp

local function now_ns()
    local t = manager.machine.time
    return math.floor(t.seconds * 1000000000 + t.attoseconds / 1000000000)
end

local function info(text)
    out:write("# " .. text .. "\n")
    out:flush()
end

local function log(op, a, b)
    step_no = step_no + 1
    out:write(string.format("%d %s %s %s %d\n", step_no, op, tostring(a), tostring(b), now_ns()))
    out:flush()
end

local function set_state(name, value)
    local ok, err = pcall(function()
        cpu.state[name].value = value
    end)
    if not ok then
        info("state " .. name .. " failed: " .. tostring(err))
    end
    return ok
end

local function select_cpu(tag)
    cpu = manager.machine.devices[tag]
    if cpu == nil then
        info("no cpu " .. tag)
        error("no cpu " .. tag)
    end
    prog = cpu.spaces["program"]
    iosp = cpu.spaces["io"]
end

local function install_x86_handlers()
    for v = 0, 255 do
        local handler = 0x1000 + 8 * v
        prog:write_u8(v * 4, handler & 0xFF)
        prog:write_u8(v * 4 + 1, handler >> 8)
        prog:write_u8(v * 4 + 2, 0)
        prog:write_u8(v * 4 + 3, 0)
        local counter = 0x800 + v
        local code = { 0xFE, 0x06, counter & 0xFF, counter >> 8, 0xCF }
        for i, b in ipairs(code) do
            prog:write_u8(handler + i - 1, b)
        end
        prog:write_u8(counter, 0)
    end
    local loops = { 0xFA, 0xEB, 0xFE }
    for i, b in ipairs(loops) do
        prog:write_u8(0x500 + i - 1, b)
    end
    local sti = { 0xFB, 0xEB, 0xFE }
    for i, b in ipairs(sti) do
        prog:write_u8(0x510 + i - 1, b)
    end
end

local function park(mode, arg)
    if mode == "x86" then
        install_x86_handlers()
        set_state("CS", 0)
        set_state("DS", 0)
        set_state("SS", 0)
        set_state("SP", 0x400)
        local ip = arg == "sti" and 0x510 or 0x500
        if not set_state("IP", ip) then
            set_state("PC", ip)
        end
        info("parked x86 at " .. string.format("%X", ip))
    elseif mode == "z80" then
        local base = tonumber(arg)
        prog:write_u8(base, 0xF3)
        prog:write_u8(base + 1, 0x18)
        prog:write_u8(base + 2, 0xFE)
        set_state("PC", base)
        info("parked z80 at " .. string.format("%X", base))
    end
end

local function hexs(bytes)
    local t = {}
    for i, v in ipairs(bytes) do
        t[i] = string.format("%02X", v)
    end
    return table.concat(t)
end

local function run_step(words)
    local op = words[1]
    if op == nil or op:sub(1, 1) == "#" or op == "note" then
        return
    elseif op == "cpu" then
        select_cpu(words[2])
    elseif op == "park" then
        park(words[2], words[3])
    elseif op == "t" then
        emu.wait(tonumber(words[2]) * 1e-9)
        log("t", words[2], 0)
    elseif op == "tk" then
        if tonumber(words[2]) > 0 then emu.wait(emu.attotime(0, tonumber(words[2]) * 838095238095)) end
        log("t", words[2], 0)
    elseif op == "align" then
        local period = 838095238095
        local t = manager.machine.time
        local atto = t.seconds * 1000000000000000000 + t.attoseconds
        local k = math.floor(atto / period)
        local target = (k + 1) * period + period // 2
        local d = target - atto
        emu.wait(emu.attotime(d // 1000000000000000000, d % 1000000000000000000))
        log("t", 0, 0)
    elseif op == "ra" then
        local lo = iosp:read_u8(0x40)
        local hi = iosp:read_u8(0x40)
        local t = manager.machine.time
        info(string.format("ra %d %d.%018d", lo | (hi << 8), t.seconds, t.attoseconds))
    elseif op == "w" then
        local port, v = tonumber(words[2]), tonumber(words[3])
        iosp:write_u8(port, v)
        log("w", port, v)
        emu.wait(emu.attotime(0, 1))
    elseif op == "r" then
        local port = tonumber(words[2])
        log("r", port, iosp:read_u8(port))
    elseif op == "rc" then
        local ch, rw = tonumber(words[2]), tonumber(words[3])
        local port = 0x40 + ch
        local v
        if rw == 3 then
            local lo = iosp:read_u8(port)
            local hi = iosp:read_u8(port)
            v = lo | (hi << 8)
        elseif rw == 1 then
            v = iosp:read_u8(port)
        else
            v = iosp:read_u8(port) << 8
        end
        log("rc", ch, v)
    elseif op == "mw" then
        local a, v = tonumber(words[2]), tonumber(words[3])
        prog:write_u8(a, v)
        log("mw", a, v)
    elseif op == "mr" then
        local a = tonumber(words[2])
        log("mr", a, prog:read_u8(a))
    elseif op == "mfill" then
        local a, n, v = tonumber(words[2]), tonumber(words[3]), tonumber(words[4])
        for i = 0, n - 1 do
            prog:write_u8(a + i, v)
        end
        log("mfill", a, n)
    elseif op == "mdump" then
        local a, n = tonumber(words[2]), tonumber(words[3])
        local bytes = {}
        for i = 0, n - 1 do
            bytes[#bytes + 1] = prog:read_u8(a + i)
        end
        log("mdump", a, hexs(bytes))
    else
        info("unknown op " .. op)
    end
end

local function main()
    emu.wait(0.05)
    local first = true
    for line in assert(io.open(scenario_path)):lines() do
        local words = {}
        for w in line:gmatch("%S+") do
            words[#words + 1] = w
        end
        local ok, err = pcall(run_step, words)
        if not ok then
            info("step failed: " .. line .. ": " .. tostring(err))
        end
    end
    info("done at " .. now_ns())
    out:close()
    manager.machine:exit()
end

local co = coroutine.create(main)
local ok, err = coroutine.resume(co)
if not ok then
    info("main failed: " .. tostring(err))
    out:close()
    manager.machine:exit()
end
