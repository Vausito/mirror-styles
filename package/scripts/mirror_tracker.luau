-- Mirror Styles tracker: notes every salon / barber hairstyle, beard or makeup the character owns
-- (the game itself only keeps the one being worn). Changes nothing in the game.
-- Owned styles are saved in scripts\.data\mirror_tracker.json; plugins\mirror.asi adds them to the
-- safehouse mirror.
local STYLES = require("mirror_candidates")

local PLAYER_PED = "PLAYER::PLAYER_PED_ID"
local INVENTORY_OF = "0x5C09919CEC2DCB5D" -- (ped) -> inventory id
local ITEM_QUANTITY = "0x0368842118780FA2" -- _INVENTORY_GET_ITEM_QUANTITY_WITH_ITEMID(inv, item, false)

local owned = {
    lucia = vise.storage.get("lucia") or {},
    jason = vise.storage.get("jason") or {},
}
local i = 1
local wait = 0
local announced = false

vise.on_tick(function(dt)
    wait -= dt
    if wait > 0 or not vise.native.available() then return end
    wait = 2 -- every 2 s, 25 styles: full pass in ~20 s
    local ok, ped = pcall(vise.native.call, PLAYER_PED, "->h")
    if not ok or not vise.native.handle_valid(ped) then return end
    local ok2, inv = pcall(vise.native.call, INVENTORY_OF, "h->i32", ped)
    if not ok2 or inv == nil or inv == -1 then return end
    if not announced then
        announced = true
        vise.log(string.format("[mirror-tracker] active (inventory %d, %d styles watched)", inv, #STYLES))
    end
    for _ = 1, 25 do
        local s = STYLES[i]
        i = if i >= #STYLES then 1 else i + 1
        local key = string.format("%08X", s.id)
        if not owned[s.who][key] then
            local ok3, q = pcall(vise.native.call, ITEM_QUANTITY, "i32,u32,b->i32", inv, s.id, false)
            if ok3 and type(q) == "number" and q > 0 then
                owned[s.who][key] = true
                vise.storage.set(s.who, owned[s.who])
                vise.log(string.format("[mirror-tracker] owned: %s %s", s.who, key))
            elseif not ok3 then
                vise.log("[mirror-tracker] error: " .. tostring(q))
                wait = 30
                return
            end
        end
    end
end)
