-- VotV True Netplay (game-side Lua script): reports VEmu consoles running here and displays another player's
-- console on its TV. Talks to VotV-TrueNetplay/dlls/main.dll through two JSONL files in %LOCALAPPDATA%\VotV\VEmuNetplay.
-- Works both standalone and automatically paired with VotV Folder Sync.

local VERSION = "0.2.0-test.1"
local DIR = os.getenv("VOTV_NETPLAY_DATA") or ((os.getenv("LOCALAPPDATA") or ".") .. "\\VotV\\VEmuNetplay")
local IN, OUT, LOG = DIR .. "\\emu-in.jsonl", DIR .. "\\emu-out.jsonl", DIR .. "\\netplay-lua.log"

local function log(msg)
    local f = io.open(LOG, "ab")
    if f then f:write(os.date("%H:%M:%S "), msg, "\n"); f:close() end
end

---------------------------------------------------------------- finding objects
local slowFirst = FindFirstOf
local kept = {}
local function keep(name, fetch, wait)
    local k = kept[name]
    if k and k.o and k.o:IsValid() and k.o:GetFullName() == k.full then return k.o end
    if k and k.retry and os.clock() < k.retry then return nil end
    local o = fetch()
    if o and o:IsValid() then kept[name] = { o = o, full = o:GetFullName() }; return o end
    kept[name] = { retry = os.clock() + (wait or 2) }
end
local function FindFirstOf(name) return keep(name, function() return slowFirst(name) end) end
local function statics() return keep("statics", function() return StaticFindObject("/Script/Engine.Default__GameplayStatics") end) end
local function FindAllOf(name)
    local pc = FindFirstOf("PlayerController")
    local cls = pc and (keep("class " .. name, function() return StaticFindObject("/Game/objects/" .. name:sub(1, -3) .. "." .. name) end, 0)
        or keep("class? " .. name, function()
            local any = slowFirst(name)
            local c = any and any:IsValid() and any:GetClass()
            while c and c:IsValid() and c:GetFName():ToString() ~= name do c = c:GetSuperStruct() end
            return c
        end))
    local out, list = {}, {}
    if cls then statics():GetAllActorsOfClass(pc, cls, out) end
    for i = 1, #out do list[i] = out[i]:get() end
    return list
end

---------------------------------------------------------------- JSON
local function encode(v)
    local t = type(v)
    if t == "nil" then return "null" end
    if t == "boolean" then return v and "true" or "false" end
    if t == "number" then
        if math.type(v) == "integer" then return string.format("%d", v) end
        if v ~= v or v == math.huge or v == -math.huge then return "0" end
        return string.format("%.9g", v)
    end
    if t == "string" then
        return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"'
    end
    local parts = {}
    if v[1] ~= nil then
        for i = 1, #v do parts[#parts + 1] = encode(v[i]) end
        return "[" .. table.concat(parts, ",") .. "]"
    end
    for k, x in pairs(v) do parts[#parts + 1] = encode(tostring(k)) .. ":" .. encode(x) end
    return "{" .. table.concat(parts, ",") .. "}"
end

local function decode(s)
    local i = 1
    local function ws() i = s:find("[^ \t\r\n]", i) or #s + 1 end
    local value
    local function str()
        local out = {}
        i = i + 1
        while true do
            local c = s:sub(i, i)
            if c == "" then error("unterminated string") end
            if c == '"' then i = i + 1; return table.concat(out) end
            if c == "\\" then
                local e = s:sub(i + 1, i + 1)
                if e == "u" then out[#out + 1] = utf8.char(tonumber(s:sub(i + 2, i + 5), 16)); i = i + 6
                else out[#out + 1] = ({ n = "\n", t = "\t", r = "\r", b = "\b", f = "\f" })[e] or e; i = i + 2 end
            else out[#out + 1] = c; i = i + 1 end
        end
    end
    function value()
        ws()
        local c = s:sub(i, i)
        if c == "{" then
            local o = {}; i = i + 1; ws()
            if s:sub(i, i) == "}" then i = i + 1; return o end
            while true do
                ws(); local k = str(); ws(); i = i + 1
                o[k] = value(); ws()
                local d = s:sub(i, i); i = i + 1
                if d == "}" then return o end
            end
        elseif c == "[" then
            local a = {}; i = i + 1; ws()
            if s:sub(i, i) == "]" then i = i + 1; return a end
            while true do
                a[#a + 1] = value(); ws()
                local d = s:sub(i, i); i = i + 1
                if d == "]" then return a end
            end
        elseif c == '"' then return str()
        elseif s:sub(i, i + 3) == "true" then i = i + 4; return true
        elseif s:sub(i, i + 4) == "false" then i = i + 5; return false
        elseif s:sub(i, i + 3) == "null" then i = i + 4; return nil
        end
        local num = s:match("^-?[%d%.eE+-]+", i)
        if not num then error("bad json at " .. i) end
        i = i + #num
        return math.tointeger(tonumber(num)) or tonumber(num)
    end
    return value()
end

---------------------------------------------------------------- file bridge
local inOffset = 0
local function readInbox()
    local f = io.open(IN, "rb")
    if not f then return {} end
    local size = f:seek("end")
    if size < inOffset then inOffset = 0 end
    f:seek("set", inOffset)
    local data = f:read("a") or ""
    f:close()
    local msgs, consumed = {}, 0
    for line in data:gmatch("([^\n]*)\n") do
        consumed = consumed + #line + 1
        local ok, m = pcall(decode, line)
        if ok and type(m) == "table" then msgs[#msgs + 1] = m else log("bad inbox line: " .. line:sub(1, 120)) end
    end
    inOffset = inOffset + consumed
    return msgs
end

local outbox = {}
local function emit(msg) outbox[#outbox + 1] = encode(msg) end
local function flush()
    if #outbox == 0 then return end
    local f = io.open(OUT, "ab")
    if f then f:write(table.concat(outbox, "\n"), "\n"); f:close() end
    outbox = {}
end

---------------------------------------------------------------- helpers
local function pawn()
    local pc = FindFirstOf("PlayerController")
    local p = pc and pc:IsValid() and pc.Pawn
    if p and p:IsValid() and not p:GetFullName():find("/Game/maps/preLoad", 1, true) then return p end
end

local function byKey(class, key)
    if not key or key == "" or key == "None" then return nil end
    for _, a in ipairs(FindAllOf(class) or {}) do if a:IsValid() and a.Key:ToString() == key then return a end end
end

local function setTag(actor, want, on)
    local ok, changed = pcall(function()
        local list, present = {}, false
        actor.Tags:ForEach(function(_, e)
            local name = e:get():ToString()
            if name == want then
                present = true
                if on then list[#list + 1] = FName(name) end
            else
                list[#list + 1] = FName(name)
            end
        end)
        if on == present then return false end
        if on then list[#list + 1] = FName(want) end
        actor.Tags = list
        return true
    end)
    return ok and changed
end

local function text(v)
    local ok, s = pcall(function() return v:ToString() end)
    return ok and type(s) == "string" and s or ""
end

---------------------------------------------------------------- emulator (VEmu consoles)
-- Never load VEmu's device classes from here: VEmu remembers the class object once, and stops seeing every console
-- in this game if that class is unloaded again. Finding a loaded class is safe.
local EMU_BASE = "/Game/Mods/LibretroCpp/Actors/BP_LibretroDeviceBase.BP_LibretroDeviceBase_C"
local EMU_DISPENSER = "/Game/Mods/LibretroCpp/Actors/BP_CartridgeDispenser"
local EMU_NEAR, EMU_FAR = 2500, 3000
local tickNo = 0
local emu = { sent = "", rescan = nil, roms = {}, cores = {}, hooked = nil, cons = {}, view = nil, viewSent = "", net = nil, back = nil }

local function watchLoads(cls)
    local at = cls:GetAddress()
    if emu.hooked == at then return end
    emu.hooked = at
    local ok, err = pcall(RegisterHook, EMU_BASE .. ":LoadCartridge", function(self, core, rom)
        local fine, name, path, with = pcall(function() return self:get():GetFullName(), rom:get():ToString(), core:get():ToString() end)
        if fine then emu.roms[name], emu.cores[name] = path, with end
    end)
    log(ok and "emu: watching cartridge loads" or ("emu: cannot watch cartridge loads: " .. tostring(err)))
end

local function consoles()
    local cls = keep("emu class", function() return StaticFindObject(EMU_BASE) end, 2)
    if cls then watchLoads(cls) end
    local pc = cls and FindFirstOf("PlayerController")
    local out, list = {}, {}
    if pc then statics():GetAllActorsOfClass(pc, cls, out) end
    for i = 1, #out do list[i] = out[i]:get() end
    return list
end

local function emuRescan(cons)
    local r = emu.rescan
    if not r or tickNo < r.due or #cons == 0 then return end
    local cdo = StaticFindObject(EMU_DISPENSER .. ".Default__BP_CartridgeDispenser_C")
    if cdo and cdo:IsValid() then
        cdo:RescanManifest()
        r.calls = r.calls + 1
        log("emu: asked VEmu to reread its ROM folder")
    else
        local reg = StaticFindObject("/Script/AssetRegistry.Default__AssetRegistryHelpers")
        pcall(function()
            return reg:GetAsset({ PackageName = FName(EMU_DISPENSER), AssetName = FName("BP_CartridgeDispenser_C"),
                ObjectPath = FName(EMU_DISPENSER .. ".BP_CartridgeDispenser_C") })
        end)
    end
    if r.calls >= 2 then emu.rescan = nil else r.due = tickNo + 7 end
end

local function emuStop()
    local v = emu.view
    emu.view = nil
    if not v then return end
    pcall(function()
        if not v.tv:IsValid() then return end
        local mat = v.tv.dynmat
        if mat and mat:IsValid() then
            if v.tex and v.tex:IsValid() then mat:SetTextureParameterValue(FName("tex"), v.tex) end
            for name, value in pairs(v.was) do mat:SetScalarParameterValue(FName(name), value) end
        end
        if v.tagged then setTag(v.tv, "VEmu.AVInput", false) end
    end)
end

local function emuViewTick()
    local p = pawn()
    local at = p:K2_GetActorLocation()
    local best, bestD, miss = nil, nil, 0
    local bits = { [0] = 1, [1] = 2, [2] = 4, [3] = 8 }
    for owner, c in pairs(emu.cons) do
        local tv = byKey("prop_tv2_C", c.tv)
        if tv then
            local l = tv:K2_GetActorLocation()
            local d = math.sqrt((l.X - at.X) ^ 2 + (l.Y - at.Y) ^ 2 + (l.Z - at.Z) ^ 2)
            local limit = (emu.view and emu.view.owner == owner) and EMU_FAR or EMU_NEAR
            if d <= limit and (not bestD or d < bestD) then best, bestD = { owner = owner, tv = tv, c = c }, d end
        elseif c.tv ~= "" and c.tv ~= "None" and bits[owner] then
            miss = miss + bits[owner]
        end
    end
    local v = emu.view
    if v and (not best or best.owner ~= v.owner or not v.tv:IsValid() or v.tv:GetAddress() ~= best.tv:GetAddress()) then
        emuStop()
        v = nil
    end
    local tex, vol = 0, 0
    if best then
        local mat = best.tv.dynmat
        if not v then
            v = { owner = best.owner, tv = best.tv, was = {} }
            emu.view = v
            -- Tell SmartTV+ (if installed) that a console is driving this screen so it stops re-applying its channel.
            if setTag(best.tv, "VEmu.AVInput", true) then v.tagged = true end
            pcall(function() v.tex = mat:K2_GetTextureParameterValue(FName("tex")) end)
            for _, name in ipairs({ "static", "active", "disconnected" }) do
                pcall(function() v.was[name] = mat:K2_GetScalarParameterValue(FName(name)) end)
            end
            log("emu: watching the console of player " .. best.owner)
        end
        local c = best.c
        if c.w and (not (v.rt and v.rt:IsValid()) or v.w ~= c.w or v.h ~= c.h) then
            local krl = keep("krl", function() return StaticFindObject("/Script/Engine.Default__KismetRenderingLibrary") end)
            v.rt = krl:CreateRenderTarget2D(p, c.w, c.h, 2, { R = 0, G = 0, B = 0, A = 1 }, false) -- 2 = RTF_RGBA8
            v.w, v.h = c.w, c.h
        end
        if v.rt and v.rt:IsValid() then
            mat:SetTextureParameterValue(FName("tex"), v.rt)
            mat:SetScalarParameterValue(FName("static"), 0)
            mat:SetScalarParameterValue(FName("active"), 1)
            mat:SetScalarParameterValue(FName("disconnected"), 0)
            tex = v.rt:GetAddress()
        end
        vol = math.floor(math.max(0, 1 - bestD / EMU_FAR) * 20 + 0.5) / 20
    end
    local sig = (best and best.owner or -1) .. "|" .. tex .. "|" .. vol .. "|" .. miss
    if sig ~= emu.viewSent then
        emu.viewSent = sig
        emit({ t = "emuView", owner = best and best.owner or -1, tex = tex, vol = vol, miss = miss })
    end
end

local function emuPlay(on)
    local pc, p = FindFirstOf("PlayerController"), pawn()
    if not (pc and p) then return end
    if on then p:DisableInput(pc) else p:EnableInput(pc) end
    log("emu: " .. (on and "playing along, walking controls off" or "stopped playing, walking controls back"))
end

local function emuNetTick(con, rom, tv)
    if emu.back and con then
        local slot = emu.back
        emu.back = nil
        pcall(function() con:LoadState(slot, {}) end)
        log("emu: asked VEmu to load the state kept in slot " .. slot)
    end
    local n = emu.net
    if not n then return end
    if not n.con then
        if con and rom ~= "" then
            n.con, n.rom, n.tv, n.at = con, rom, tv, tickNo + 5
            if n.keep then pcall(function() con:SaveState(n.keep, {}) end) end
            n.had = {}
            pcall(function()
                n.had.cart, n.had.id = con.InsertedCartridge, con.InsertedRomId:ToString()
                n.had.rom, n.had.core = text(con.InsertedRomPath), text(con.InsertedCorePath)
                n.had.bad, n.had.seed = text(con.InsertedCorruptPath), con.InsertedCorruptSeed
            end)
            pcall(function() con:EjectCartridge() end)
            log("emu: netplay asked; taking the cartridge out to load it through the netplay core")
        elseif tickNo > n.by then
            emu.net = nil
        end
    elseif tickNo >= n.at then
        emu.net = nil
        if not n.con:IsValid() then return end
        local ok, err = pcall(function() n.con:LoadCartridge(n.core, n.rom, {}) end)
        local h = n.had
        if ok and h and h.rom and h.rom ~= "" and h.cart and h.cart:IsValid() then
            local told, why = pcall(function()
                n.con.InsertedCartridge, n.con.InsertedRomId = h.cart, FName(h.id)
                n.con.InsertedRomPath, n.con.InsertedCorePath = h.rom, h.core
                if h.seed ~= nil then n.con.InsertedCorruptPath, n.con.InsertedCorruptSeed = h.bad, h.seed end
            end)
            if not told then log("emu: could not tell the console its cartridge again: " .. tostring(why)) end
        end
        pcall(function() n.con:SetPoweredOn(true) end)
        local set = n.tv ~= "" and byKey("prop_tv2_C", n.tv)
        if set then pcall(function() n.con:BindTVCord(set) end) end
        log(ok and "emu: game loaded through the netplay core" or ("emu: could not load through the netplay core: " .. tostring(err)))
    end
end

local function emuTick()
    local ok, err = pcall(emuViewTick)
    if not ok then log("emu view error: " .. tostring(err)) end
    local cons = consoles()
    local k, rom, tv, tex, core, mine = "", "", "", 0, "", nil
    for _, con in ipairs(cons) do
        if con:IsValid() and con.bCartridgeLoaded and not con.bCoreCrashed then
            local frame = con.LastFrame
            k, rom, tv = text(con.Key), text(con.InsertedRomPath), text(con.BoundTVKey)
            if rom == "" then rom = emu.roms[con:GetFullName()] or "" end
            core = emu.cores[con:GetFullName()] or text(con.InsertedCorePath)
            tex = frame:IsValid() and frame:GetAddress() or 0
            mine = con
            break
        end
    end
    local sig = k .. "|" .. rom .. "|" .. tv .. "|" .. tex .. "|" .. core
    if sig ~= emu.sent then
        emu.sent = sig
        emit({ t = "emu", k = k, rom = rom, tv = tv, tex = tex, core = core })
    end
    emuNetTick(mine, rom, tv)
    emuRescan(cons)
end

local function tick()
    local msgs = readInbox()
    for _, m in ipairs(msgs) do
        if m.t == "emuRescan" then
            emu.rescan = { due = tickNo, calls = 0 }
        elseif m.t == "emuCon" then
            if type(m.owner) == "number" then
                local old = emu.cons[m.owner]
                emu.cons[m.owner] = m.on and type(m.tv) == "string" and { tv = m.tv, w = old and old.w, h = old and old.h } or nil
            end
        elseif m.t == "emuSize" then
            local c = emu.cons[m.owner]
            if c and type(m.w) == "number" and type(m.h) == "number" then c.w, c.h = m.w, m.h end
        elseif m.t == "emuPlay" then
            pcall(emuPlay, m.on == true)
        elseif m.t == "emuNet" then
            if type(m.core) == "string" then emu.net = { core = m.core, keep = type(m.keep) == "number" and m.keep or nil, by = tickNo + 3 } end
        elseif m.t == "emuNetBack" then
            if type(m.slot) == "number" then emu.back = m.slot end
        end
    end
    tickNo = tickNo + 1
    if not pawn() then return end
    local ok, err = pcall(emuTick)
    if not ok then log("emu error: " .. tostring(err)) end
end

local slowTicks = 0
local function step()
    local started = os.clock()
    local ok, err = pcall(tick)
    if not ok then log("tick error: " .. tostring(err)) end
    pcall(flush)
    local took = (os.clock() - started) * 1000
    if took > 50 then
        slowTicks = slowTicks + 1
        if slowTicks <= 5 or slowTicks % 60 == 0 then log(string.format("slow tick: %.0f ms (%d so far)", took, slowTicks)) end
    end
    return false
end

if LoopInGameThreadWithDelay then
    LoopInGameThreadWithDelay(1000, step)
else
    log("LoopInGameThreadWithDelay unavailable; falling back to LoopAsync")
    local busy = false
    LoopAsync(1000, function()
        if not busy then
            busy = true
            ExecuteInGameThread(function() step(); busy = false end)
        end
        return false
    end)
end

-- Lab only: VOTV_NETPLAY_TEST loads selftest.lua (not shipped) for standalone lab tests without Folder Sync.
if os.getenv("VOTV_NETPLAY_TEST") then
    NetplayInternals = {
        DIR = DIR, log = log, pawn = pawn, encode = encode, decode = decode,
        FindAllOf = FindAllOf, FindFirstOf = FindFirstOf, emu = emu,
    }
    local here = (debug.getinfo(1, "S").source:match("^@(.*[\\/])") or "")
    local ok, err = pcall(dofile, here .. "selftest.lua")
    log(ok and "netplay selftest loaded" or ("netplay selftest failed to load: " .. tostring(err)))
end

log("VotV True Netplay Lua " .. VERSION .. " loaded; bridge " .. DIR)
