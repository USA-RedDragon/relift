local script_path = os.getenv("ORACLE_SCRIPT")
local out_path = os.getenv("ORACLE_OUT")
local out = assert(io.open(out_path, "w"))

local cpu, prog, io_space, root, screen
local taps = {}

local function now_ns()
    local t = manager.machine.time
    return t.seconds * 1000000000 + t.attoseconds // 1000000000
end

local function wait_until(t)
    local n = now_ns()
    if t > n then
        emu.wait(emu.attotime.from_nsec(t - n))
    end
end

local function item(dev, name)
    local i = dev.items["0/" .. name]
    if not i then
        return -1
    end
    return emu.item(i):read(0)
end

local state_names = { "m_irq", "m_mask", "m_nmi_mask", "m_nmi_data", "m_cassette_data", "m_mode", "m_port_ec", "m_wait",
    "m_cpl" }

local function state_line(tag)
    local parts = {}
    for _, n in ipairs(state_names) do
        parts[#parts + 1] = string.format("%d", item(root, n))
    end
    out:write(string.format("%s %d %s %d %d %d\n", tag, now_ns(), table.concat(parts, " "), item(cpu, "m_irq_state"),
        item(cpu, "m_nmi_state"), item(cpu, "m_wait_state")))
end

local function field_for(row, bit)
    local port = manager.machine.ioport.ports[":LINE" .. row]
    if not port then
        return nil
    end
    for _, f in pairs(port.fields) do
        if f.mask == (1 << bit) then
            return f
        end
    end
    return nil
end

local function pixels()
    local s, w, h = screen:pixels()
    out:write(string.format("P %d %d %d\n", now_ns(), w, h))
    for y = 0, h - 1 do
        local row = {}
        for x = 0, w - 1, 4 do
            local n = 0
            for b = 0, 3 do
                n = n << 1
                if x + b < w then
                    local o = (y * w + x + b) * 4 + 1
                    local px = string.unpack("<I4", s, o)
                    if (px & 0xFFFFFF) ~= 0 then
                        n = n | 1
                    end
                end
            end
            row[#row + 1] = string.format("%x", n)
        end
        out:write(table.concat(row), "\n")
    end
end

local function poll(dur, step, names)
    local last = {}
    local function snap()
        local v = {}
        for i, n in ipairs(names) do
            if n == "cass" then
                local d = string.unpack("<d", emu.item(root.items["0/m_old_cassette_val"]):read_block(0, 8))
                v[i] = d > 0.2 and 1 or (d < -0.2 and -1 or 0)
            elseif n:sub(1, 4) == "cpu." then
                v[i] = item(cpu, n:sub(5))
            else
                v[i] = item(root, n)
            end
        end
        return v
    end
    last = snap()
    out:write(string.format("POLL %d %d %d %s\n", now_ns(), dur, step, table.concat(names, " ")))
    local t_end = now_ns() + dur
    while now_ns() < t_end do
        wait_until(now_ns() + step)
        local v = snap()
        for i, n in ipairs(names) do
            if v[i] ~= last[i] then
                out:write(string.format("E %d %s %d %d\n", now_ns(), n, last[i], v[i]))
            end
        end
        last = v
    end
    out:write(string.format("ENDPOLL %d\n", now_ns()))
end

local function hex(s)
    return tonumber(s, 16)
end

local function step(w)
    local k = w[1]
    if k == "mw" then
        prog:write_u8(hex(w[2]), hex(w[3]))
        out:write(string.format("MW %d %04X %02X\n", now_ns(), hex(w[2]), hex(w[3])))
    elseif k == "mr" then
        local v = prog:read_u8(hex(w[2]))
        out:write(string.format("MR %d %04X %02X\n", now_ns(), hex(w[2]), v))
    elseif k == "mrange" then
        local a, b = hex(w[2]), hex(w[3])
        local stride = w[4] and hex(w[4]) or 1
        local t = now_ns()
        local vals = {}
        for x = a, b, stride do
            vals[#vals + 1] = string.format("%02X", prog:read_u8(x))
        end
        out:write(string.format("MRANGE %d %04X %04X %X %s\n", t, a, b, stride, table.concat(vals)))
    elseif k == "mfill" then
        local a, b = hex(w[2]), hex(w[3])
        local seed = hex(w[4])
        for x = a, b do
            prog:write_u8(x, (x * 7 + seed + (x >> 8)) & 0xFF)
        end
        out:write(string.format("MFILL %d %04X %04X %02X\n", now_ns(), a, b, seed))
    elseif k == "ow" then
        io_space:write_u8(hex(w[2]), hex(w[3]))
        out:write(string.format("OW %d %02X %02X\n", now_ns(), hex(w[2]), hex(w[3])))
    elseif k == "ir" then
        local v = io_space:read_u8(hex(w[2]))
        out:write(string.format("IR %d %02X %02X\n", now_ns(), hex(w[2]), v))
    elseif k == "idle" then
        wait_until(now_ns() + tonumber(w[2]))
    elseif k == "at" then
        wait_until(tonumber(w[2]))
    elseif k == "key" then
        local f = field_for(tonumber(w[2]), tonumber(w[3]))
        if f then
            f:set_value(tonumber(w[4]))
        end
        out:write(string.format("K %d %d %d %d %s\n", now_ns(), tonumber(w[2]), tonumber(w[3]), tonumber(w[4]),
            f and "ok" or "none"))
    elseif k == "state" then
        state_line("S")
    elseif k == "pix" then
        pixels()
    elseif k == "poll" then
        local names = {}
        for i = 4, #w do
            names[#names + 1] = w[i]
        end
        poll(tonumber(w[2]), tonumber(w[3]), names)
    elseif k == "tapio" then
        taps[#taps + 1] = io_space:install_read_tap(0x00, 0xFF, "rio", function(off, data, mask)
            out:write(string.format("TIR %d %02X %02X\n", now_ns(), off & 0xFF, data))
        end)
        taps[#taps + 1] = io_space:install_write_tap(0x00, 0xFF, "wio", function(off, data, mask)
            out:write(string.format("TOW %d %02X %02X\n", now_ns(), off & 0xFF, data))
        end)
    elseif k == "tapmem" then
        local a, b = hex(w[2]), hex(w[3])
        taps[#taps + 1] = prog:install_read_tap(a, b, "rmem", function(off, data, mask)
            out:write(string.format("TMR %d %04X %02X\n", now_ns(), off, data))
        end)
        taps[#taps + 1] = prog:install_write_tap(a, b, "wmem", function(off, data, mask)
            out:write(string.format("TMW %d %04X %02X\n", now_ns(), off, data))
        end)
    elseif k == "load" then
        local a = hex(w[2])
        local bytes = w[3]
        for i = 1, #bytes, 2 do
            prog:write_u8(a + (i - 1) // 2, tonumber(bytes:sub(i, i + 1), 16))
        end
        out:write(string.format("LOAD %d %04X %s\n", now_ns(), a, bytes))
    elseif k == "tape" then
        out:write(string.format("TAPE %d\n", now_ns()))
    elseif k == "config" then
        local port = manager.machine.ioport.ports[":CONFIG"]
        for _, f in pairs(port.fields) do
            if f.mask == hex(w[2]) then
                f.user_value = hex(w[3])
            end
        end
        out:write(string.format("CFG %d %02X %02X\n", now_ns(), hex(w[2]), hex(w[3])))
    elseif k == "note" then
        out:write("N " .. table.concat(w, " ", 2) .. "\n")
    end
end

local function setup()
    cpu = manager.machine.devices[":maincpu"]
    root = manager.machine.devices[":"]
    prog = cpu.spaces["program"]
    io_space = cpu.spaces["io"]
    screen = manager.machine.screens[":screen"]
    out:write(string.format("I %s %d\n", manager.machine.system.name, now_ns()))
end

local function main()
    setup()
    for line in assert(io.open(script_path)):lines() do
        local words = {}
        for x in line:gmatch("%S+") do
            words[#words + 1] = x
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
