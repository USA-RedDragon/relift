local script_path = os.getenv("ORACLE_SCRIPT")
local out_path = os.getenv("ORACLE_OUT")
local board = os.getenv("ORACLE_BOARD")
local out = assert(io.open(out_path, "w"))
local PHASE = 3
local OFFSET = 62

local cpu, space, fdc, items, floppy, fitems
local base, rbase, poll, fill = 0, nil, 250, 0x4E
local inv = os.getenv("ORACLE_BOARD") == "rm380z" and 0xFF or 0x00

local function now_ns()
    local t = manager.machine.time
    return t.seconds * 1000000000 + t.nsec
end

local function now_ps()
    local t = manager.machine.time
    return t.seconds * 1000000000000 + t.attoseconds // 1000000
end

local function item(name)
    local i = items["0/" .. name]
    if not i then
        return -1
    end
    return emu.item(i):read(0)
end

local function fitem(name)
    local i = fitems and fitems["0/" .. name]
    if not i then
        return -1
    end
    return emu.item(i):read(0)
end

local function wait_until(t)
    local n = now_ns()
    if t > n then
        emu.wait(emu.attotime.from_nsec(t - n))
    end
end

local watch = {}

local function next_poll(t)
    for _, w in ipairs(watch) do
        if t >= w[1] and t < w[2] then
            return t
        end
    end
    local k = (t - PHASE + poll - 1) // poll
    local g = k * poll + PHASE
    for _, w in ipairs(watch) do
        if t < w[1] and g > w[1] then
            return w[1]
        end
    end
    return g
end

local function reg_w(reg, v)
    v = v ~ inv
    space:write_u8(base + reg, v)
    out:write(string.format("W %d %d %02X %d\n", now_ns(), reg, v, now_ps()))
end

local function reg_r(reg)
    local v = space:read_u8((rbase or base) + reg)
    out:write(string.format("R %d %d %02X %d\n", now_ns(), reg, v, now_ps()))
    return v
end

local function pat(k, n)
    local d = {}
    for i = 0, n - 1 do
        d[#d + 1] = (k * 37 + i * 13 + 1) & 0xFF
    end
    return d
end

local function hexbytes(s)
    local d = {}
    for i = 1, #s, 2 do
        d[#d + 1] = tonumber(s:sub(i, i + 1), 16)
    end
    return d
end

local function run_cmd(cmd, wdata, limit)
    local t0 = next_poll(now_ns())
    wait_until(t0 + OFFSET)
    out:write(string.format("B %d %d %d\n", now_ns(), poll, t0 % poll))
    reg_w(0, cmd)
    local drq, intrq = item("drq"), item("intrq")
    local st = item("status")
    out:write(string.format("E %d %d %d %02X\n", now_ns(), drq, intrq, st))
    local wi = 1
    local deadline = now_ns() + limit
    while true do
        wait_until(next_poll(now_ns() + 1))
        local d, i, s = item("drq"), item("intrq"), item("status")
        if d ~= drq or i ~= intrq or s ~= st then
            out:write(string.format("E %d %d %d %02X\n", now_ns(), d, i, s))
            drq, intrq, st = d, i, s
        end
        if d == 1 then
            if wdata then
                local v = wdata[wi] or fill
                wi = wi + 1
                reg_w(3, v)
            else
                reg_r(3)
            end
            drq = item("drq")
            st = item("status")
        end
        if i == 1 or now_ns() > deadline then
            break
        end
    end
    out:write(string.format("F %d cyl=%d\n", now_ns(), fitem("m_cyl")))
end

local function step(words)
    local k = words[1]
    if k == "poll" then
        poll = tonumber(words[2])
    elseif k == "watch" then
        watch[#watch + 1] = { tonumber(words[2]), tonumber(words[3]) }
    elseif k == "fill" then
        fill = tonumber(words[2], 16)
    elseif k == "w" then
        reg_w(tonumber(words[2]), tonumber(words[3], 16))
    elseif k == "r" then
        reg_r(tonumber(words[2]))
    elseif k == "idle" then
        wait_until(now_ns() + tonumber(words[2]))
    elseif k == "cmd" then
        run_cmd(tonumber(words[2], 16), nil, tonumber(words[3] or "3000000000"))
    elseif k == "cmdw" then
        local spec = words[3]
        local data
        local a, b = spec:match("^pat:(%d+):(%d+)$")
        if a then
            data = pat(tonumber(a), tonumber(b))
        else
            data = {}
            for part in spec:gmatch("[^,]+") do
                local n, hx = part:match("^(%d+)x(%x+)$")
                if n then
                    for _ = 1, tonumber(n) do
                        for _, v in ipairs(hexbytes(hx)) do
                            data[#data + 1] = v
                        end
                    end
                else
                    for _, v in ipairs(hexbytes(part)) do
                        data[#data + 1] = v
                    end
                end
            end
        end
        run_cmd(tonumber(words[2], 16), data, tonumber(words[4] or "3000000000"))
    end
end

local function setup()
    cpu = manager.machine.devices[":maincpu"]
    for tag, dev in pairs(manager.machine.devices) do
        local it = dev.items
        if it["0/sub_state"] and it["0/cmd_buffer"] then
            fdc = dev
        end
    end
    for tag, dev in pairs(manager.machine.devices) do
        if tag:sub(1, #fdc.tag + 3) == fdc.tag .. ":0:" and dev.items["0/m_cyl"] then
            floppy = dev
        end
    end
    items = fdc.items
    if floppy then
        fitems = floppy.items
    end
    out:write(string.format("I fdc=%s floppy=%s\n", fdc.tag, floppy and floppy.tag or "none"))
    if board == "ampro" then
        space = cpu.spaces["io"]
        space:write_u8(0x00, 0x01)
        base = 0xC0
        rbase = 0xC4
    elseif board == "kaypro" then
        space = cpu.spaces["io"]
        base = 0x10
        space:write_u8(0x14, 0x16 | (os.getenv("ORACLE_FM") and 0x20 or 0x00))
    elseif board == "rm380z" then
        space = cpu.spaces["io"]
        base = 0xC0
        space:write_u8(0xC4, 0x01)
    elseif board == "osborne" then
        space = cpu.spaces["program"]
        space:write_u8(0x2C01, 0x00)
        space:write_u8(0x2C00, 0xFF)
        space:write_u8(0x2C01, 0x04)
        space:write_u8(0x2C00, os.getenv("ORACLE_FM") and 0x01 or 0x00)
        space:write_u8(0x2C03, 0x00)
        space:write_u8(0x2C02, 0xFF)
        space:write_u8(0x2C03, 0x04)
        space:write_u8(0x2C02, 0x40)
        base = 0x2100
    end
    out:write(string.format("M %d\n", now_ns()))
    out:write(string.format("D rev_start %d %d rev_time %d %d stopped %d\n", fitem("m_revolution_start_time.seconds"),
        fitem("m_revolution_start_time.attoseconds"), fitem("m_rev_time.seconds"), fitem("m_rev_time.attoseconds"),
        fitem("m_stopped_position")))
end

local function align_ns()
    local frac = manager.machine.time.attoseconds % 1000000000
    if frac ~= 0 then
        emu.wait(emu.attotime(0, 1000000000 - frac))
    end
end

local function main()
    align_ns()
    setup()
    for line in assert(io.open(script_path)):lines() do
        local words = {}
        for w in line:gmatch("%S+") do
            words[#words + 1] = w
        end
        if #words > 0 and words[1]:sub(1, 1) ~= "#" then
            step(words)
        end
        out:flush()
    end
    out:write(string.format("X %d\n", now_ns()))
    out:close()
    manager.machine:exit()
end

local started = false
sub = emu.add_machine_frame_notifier(function()
    if started then
        return
    end
    started = true
    local co = coroutine.create(function()
        local ok, err = pcall(main)
        if not ok then
            out:write("error " .. tostring(err) .. "\n")
            out:close()
            manager.machine:exit()
        end
    end)
    local ok, err = coroutine.resume(co)
    if not ok then
        out:write("error " .. tostring(err) .. "\n")
        out:close()
        manager.machine:exit()
    end
end)
