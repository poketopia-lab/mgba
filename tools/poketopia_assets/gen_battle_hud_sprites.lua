-- Poketopia Battle HUD (HPT8 + HPT5) Rich Stadium UI Sprite Generator (Aseprite CLI Lua)
--
-- Generates editable .aseprite source files and 52 runtime RGBA PNG assets for
-- the 720x480 Scheme C Poketopia Stadium Battle HUD refresh (HPT8 full-time HUD
-- & command dock + HPT5 [ZL] battle field state overlay).
-- Kept completely separate from gen_ui_sprites.lua and gen_editor_sprites.lua
-- to avoid multi-session conflicts and preserve existing 93 UI PNGs untouched.
--
-- Usage (Windows Aseprite CLI):
--   "C:\Program Files\Aseprite v1.3.18.2 (x64)\aseprite.exe" -b \
--     --script-param out_src=<dir> --script-param out_png=<dir> \
--     --script gen_battle_hud_sprites.lua

local outSrc = app.params["out_src"]
local outPng = app.params["out_png"]
if not outSrc or outSrc == "" then error("Missing --script-param out_src") end
if not outPng or outPng == "" then error("Missing --script-param out_png") end

local function sep(base, name)
  if base:sub(-1) == "\\" or base:sub(-1) == "/" then
    return base .. name
  end
  return base .. "\\" .. name
end

local function rgba(r, g, b, a)
  return Color{
    r = math.max(0, math.min(255, math.floor(r + 0.5))),
    g = math.max(0, math.min(255, math.floor(g + 0.5))),
    b = math.max(0, math.min(255, math.floor(b + 0.5))),
    a = math.max(0, math.min(255, math.floor((a or 255) + 0.5))),
  }
end

local function hex(h, a)
  local r = math.floor(h / 65536) % 256
  local g = math.floor(h / 256) % 256
  local b = h % 256
  return rgba(r, g, b, a or 255)
end

local function mixColor(c1, c2, t)
  local u = 1.0 - t
  return rgba(
    c1.red * u + c2.red * t,
    c1.green * u + c2.green * t,
    c1.blue * u + c2.blue * t,
    c1.alpha * u + c2.alpha * t
  )
end

local function put(img, x, y, col)
  if x >= 0 and y >= 0 and x < img.width and y < img.height then
    if col.alpha == 255 then
      img:drawPixel(x, y, col)
    elseif col.alpha > 0 then
      local dst = Color(img:getPixel(x, y))
      local sa = col.alpha / 255.0
      local da = dst.alpha / 255.0
      local oa = sa + da * (1.0 - sa)
      if oa > 0 then
        local r = (col.red * sa + dst.red * da * (1.0 - sa)) / oa
        local g = (col.green * sa + dst.green * da * (1.0 - sa)) / oa
        local b = (col.blue * sa + dst.blue * da * (1.0 - sa)) / oa
        img:drawPixel(x, y, rgba(r, g, b, oa * 255.0))
      end
    end
  end
end

local function fillRect(img, x, y, w, h, col)
  for py = y, y + h - 1 do
    for px = x, x + w - 1 do
      put(img, px, py, col)
    end
  end
end

local function drawBitmap(img, ox, oy, rows, colorMap)
  for r = 1, #rows do
    local line = rows[r]
    for c = 1, #line do
      local ch = line:sub(c, c)
      local col = colorMap[ch]
      if col then
        put(img, ox + c - 1, oy + r - 1, col)
      end
    end
  end
end

local function roundedInset(row, h, radius)
  local d = math.min(row, h - 1 - row)
  if radius >= 8 then
    local t = { [0] = 8, [1] = 5, [2] = 3, [3] = 2, [4] = 1 }
    return t[d] or 0
  elseif radius >= 6 then
    local t = { [0] = 6, [1] = 3, [2] = 2, [3] = 1 }
    return t[d] or 0
  else
    local t = { [0] = 4, [1] = 2, [2] = 1 }
    return t[d] or 0
  end
end

local function saveSprite(spr, nameBase)
  spr:saveAs(sep(outSrc, nameBase .. ".aseprite"))
  spr:saveCopyAs(sep(outPng, nameBase .. ".png"))
  spr:close()
end

-- =========================================================================
-- 1. Sculpted Stadium HD Healthbar Plates v2 (4 PNGs)
--    Aligned to exact DrawBattleHdHealthbarPlate() inner coordinates so
--    the recessed metallic HP gauge socket surrounds the live HP bar cleanly.
-- =========================================================================
local function makeRichHealthbarPlate(w, h, isOpp, nameBase)
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local isDouble = (h < 52)
  local slant = isDouble and 10 or 12

  local cShadow   = hex(0x070A10, 155)
  local cObsid    = hex(0x161A22, 255)
  local cSteelRim = hex(0x46546C, 255)
  local cBevelD   = hex(0x283244, 255)
  local cWhite    = hex(0xFFFFFF, 255)
  local cPearl    = hex(0xF3F7FB, 255)
  local cIceBot   = hex(0xDCE5F0, 255)
  local cStripe   = hex(0xE4ECF5, 255)
  local cAccent   = isOpp and hex(0xE62845, 255) or hex(0x1E9E76, 255)
  local cAccentHi = isOpp and hex(0xFF7088, 255) or hex(0x5AE2B4, 255)
  local cAccentLo = isOpp and hex(0x8C1226, 255) or hex(0x0E5A42, 255)
  local cGold     = hex(0xF6C038, 255)
  local cGoldHi   = hex(0xFFF0A6, 255)

  local function rowSpan(py, pad)
    local t = py / math.max(1, h - 3)
    local lx, rx
    if isOpp then
      lx = pad
      rx = (w - 3 - pad) - math.floor(slant * t + 0.5)
    else
      lx = pad + math.floor(slant * (1.0 - t) + 0.5)
      rx = (w - 3 - pad)
    end
    return lx, rx
  end

  -- Soft drop shadow (+2, +2)
  for py = 0, h - 3 do
    local lx, rx = rowSpan(py, 0)
    for px = lx + 2, rx + 2 do
      put(img, px, py + 2, cShadow)
    end
  end

  -- Outer jet-obsidian stadium chassis
  for py = 0, h - 3 do
    local lx, rx = rowSpan(py, 0)
    for px = lx, rx do
      put(img, px, py, cObsid)
    end
  end

  -- 1px chamfered metallic inner rim
  for py = 1, h - 4 do
    local lx, rx = rowSpan(py, 1)
    for px = lx, rx do
      if py == 1 or py == h - 4 or px == lx or px == rx then
        put(img, px, py, (py == 1) and cSteelRim or cBevelD)
      end
    end
  end

  -- Layered pearl/ice metallic body with diagonal brushed stadium sheen
  local splitRow = isDouble and 23 or 26
  for py = 2, h - 5 do
    local lx, rx = rowSpan(py, 2)
    local t = (py - 2) / math.max(1, h - 7)
    local baseCol
    if py < splitRow then
      baseCol = mixColor(cWhite, cPearl, t * 1.4)
    else
      baseCol = mixColor(cPearl, cIceBot, (py - splitRow) / math.max(1, h - 5 - splitRow))
    end
    for px = lx, rx do
      local col = baseCol
      -- Subtle brushed metallic diagonal speed-lines
      local diag = px + py
      if diag % 24 >= 18 and diag % 24 <= 20 then
        col = mixColor(col, cStripe, 0.70)
      end
      -- Top crisp specular rim
      if py == 2 then
        col = cWhite
      elseif py == 3 then
        col = mixColor(cWhite, col, 0.5)
      elseif py == splitRow then
        -- Hairline metallic groove separating Name row from HP row
        col = mixColor(col, hex(0xB8C7D9), 0.55)
      elseif py == splitRow + 1 then
        col = mixColor(col, cWhite, 0.65)
      end
      put(img, px, py, col)
    end
  end

  -- Recessed metallic HP gauge housing pocket matching DrawBattleHdHealthbarPlate()
  local innerL = isOpp and 14 or 18
  local innerR = isOpp and (w - 18) or (w - 14)
  local row2Y  = h - (isDouble and 15 or 18)
  local hpReserve = isOpp and 38 or 66
  local barX = innerL + 26
  local barW = math.max(70, innerR - barX - hpReserve)
  local barY = row2Y - 5
  local barH = 10

  -- Sculpted outer metallic recess around [HP badge + bar track]
  local trayX = innerL - 2
  local trayY = barY - 2
  local trayW = (barX + barW + 2) - trayX
  local trayH = barH + 4
  fillRect(img, trayX, trayY, trayW, trayH, hex(0xCBD7E6))
  fillRect(img, trayX + 1, trayY + 1, trayW - 2, trayH - 2, hex(0x202736))
  fillRect(img, trayX + 1, trayY + trayH - 1, trayW - 2, 1, cWhite)
  fillRect(img, trayX, trayY, trayW, 1, hex(0x9FB0C4))

  -- Faceted 7px faction accent pillar on flat outer edge + bright inner slant trim
  for py = 2, h - 5 do
    local lx, rx = rowSpan(py, 2)
    local t = (py - 2) / math.max(1, h - 7)
    local barCol = (t < 0.22) and cAccentHi or ((t > 0.78) and cAccentLo or cAccent)
    if isOpp then
      for px = lx, lx + 6 do
        local c = barCol
        if px == lx then c = cAccentHi elseif px == lx + 6 then c = cAccentLo end
        put(img, px, py, c)
      end
      put(img, lx + 7, py, cObsid)
      put(img, lx + 8, py, cWhite)
      -- Inner slanted crystal trim
      put(img, rx - 2, py, cAccentHi)
      put(img, rx - 1, py, cAccent)
      put(img, rx, py, cObsid)
    else
      for px = rx - 6, rx do
        local c = barCol
        if px == rx - 6 then c = cAccentHi elseif px == rx then c = cAccentLo end
        put(img, px, py, c)
      end
      put(img, rx - 7, py, cObsid)
      put(img, rx - 8, py, cWhite)
      -- Inner slanted crystal trim
      put(img, lx + 2, py, cAccentHi)
      put(img, lx + 1, py, cAccent)
      put(img, lx, py, cObsid)
    end
  end

  -- Bottom obsidian metallic lip + thin faction energy strip
  for py = h - 5, h - 4 do
    local lx, rx = rowSpan(py, 1)
    for px = lx, rx do
      put(img, px, py, (py == h - 5) and cBevelD or cObsid)
    end
  end

  -- Corner gold chamfered notch
  if isOpp then
    local lx, _ = rowSpan(2, 2)
    fillRect(img, lx, 2, 7, 3, cGold)
    fillRect(img, lx, 2, 7, 1, cGoldHi)
    -- Small metallic corner rivet on bottom-right slant
    local _, rxB = rowSpan(h - 7, 4)
    put(img, rxB - 2, h - 7, cSteelRim)
  else
    local _, rx = rowSpan(2, 2)
    fillRect(img, rx - 6, 2, 7, 3, cGold)
    fillRect(img, rx - 6, 2, 7, 1, cGoldHi)
    local lxB, _ = rowSpan(h - 7, 4)
    put(img, lxB + 2, h - 7, cSteelRim)
  end

  saveSprite(spr, nameBase)
end

makeRichHealthbarPlate(294, 56, false, "hp_plate_rich_player_single")
makeRichHealthbarPlate(294, 56, true,  "hp_plate_rich_opp_single")
makeRichHealthbarPlate(290, 48, false, "hp_plate_rich_player_double")
makeRichHealthbarPlate(290, 48, true,  "hp_plate_rich_opp_double")

-- =========================================================================
-- 2. HPT8 Rich Top Bar (720x27) & Footer Strip (720x24)
-- =========================================================================
do
  local spr = Sprite(720, 27, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 26 do
    local t = py / 26.0
    local rowCol = mixColor(hex(0x232B3A), hex(0x11151E), t)
    for px = 0, 719 do
      local col = rowCol
      local diag = px + py * 2
      if diag % 28 >= 22 and diag % 28 <= 24 then
        col = mixColor(col, hex(0x344057), 0.45)
      end
      if px < 190 then
        col = mixColor(col, hex(0x1E9E76), (1.0 - px / 190.0) * 0.16)
      elseif px > 530 then
        col = mixColor(col, hex(0xE62845), ((px - 530) / 190.0) * 0.16)
      end
      put(img, px, py, col)
    end
  end
  fillRect(img, 0, 0, 720, 1, hex(0x46546E))
  fillRect(img, 0, 23, 720, 1, hex(0x0B0E14))
  fillRect(img, 0, 24, 350, 2, hex(0x1E9E76))
  fillRect(img, 350, 24, 20, 2, hex(0xF6C038))
  fillRect(img, 370, 24, 350, 2, hex(0xE62845))
  fillRect(img, 0, 26, 720, 1, hex(0x080B10))
  saveSprite(spr, "battle_top_bar_rich")
end

do
  local spr = Sprite(720, 24, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 23 do
    local t = py / 23.0
    local rowCol = mixColor(hex(0x1C2230), hex(0x0E121A), t)
    for px = 0, 719 do
      local col = rowCol
      local diag = px + py * 2
      if diag % 32 >= 27 and diag % 32 <= 29 then
        col = mixColor(col, hex(0x2D374A), 0.40)
      end
      put(img, px, py, col)
    end
  end
  fillRect(img, 0, 0, 720, 1, hex(0x0B0E14))
  fillRect(img, 0, 1, 350, 1, hex(0x1E9E76))
  fillRect(img, 350, 1, 20, 1, hex(0xF6C038))
  fillRect(img, 370, 1, 350, 1, hex(0xE62845))
  saveSprite(spr, "battle_footer_rich")
end

-- =========================================================================
-- 3. HPT8 Acting Context Strip (210x53) & Move Gimmick Console (188x111)
-- =========================================================================
do
  local w, h = 210, 53
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 6)
    local lx, rx = ins, w - 1 - ins
    local t = py / (h - 1)
    for px = lx, rx do
      local onOut = (py == 0 or py == h - 1 or px == lx or px == rx)
      local onRim = (py == 1 or py == h - 2 or px == lx + 1 or px == rx - 1)
      if onOut then
        put(img, px, py, hex(0x0B0E14))
      elseif onRim then
        put(img, px, py, (py == 1) and hex(0x4E5E78) or hex(0x2A3447))
      else
        local col = mixColor(hex(0x1E2634, 244), hex(0x131822, 248), t)
        if (px + py) % 22 >= 18 and (px + py) % 22 <= 19 then
          col = mixColor(col, hex(0x2D394E, 245), 0.45)
        end
        put(img, px, py, col)
      end
    end
  end
  -- Left glowing emerald energy bar
  fillRect(img, 2, 6, 3, h - 12, hex(0x1E9E76))
  fillRect(img, 2, 6, 1, h - 12, hex(0x5AE2B4))
  -- Subtle recessed socket for 24x24 held item icon at (8, 14)
  fillRect(img, 7, 13, 26, 26, hex(0x0F131C))
  fillRect(img, 8, 14, 24, 24, hex(0x18202E))
  fillRect(img, 7, 13, 26, 1, hex(0x36445C))
  fillRect(img, 7, 38, 26, 1, hex(0x36445C))
  -- Mid hairline separator between item line & ability line
  fillRect(img, 36, 26, w - 44, 1, hex(0x2C374C))
  -- Top-right gold notch
  fillRect(img, w - 18, 2, 10, 2, hex(0xF6C038))
  saveSprite(spr, "battle_ctx_strip")
end

do
  local w, h = 188, 111
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 6)
    local lx, rx = ins, w - 1 - ins
    local t = py / (h - 1)
    for px = lx, rx do
      local onOut = (py <= 1 or py >= h - 2 or px <= lx + 1 or px >= rx - 1)
      if onOut then
        put(img, px, py, (py == 1 or px == lx + 1) and hex(0x46546E) or hex(0x0C1018))
      elseif py < 23 then
        local col = mixColor(hex(0x2A3448), hex(0x1B2230), py / 22.0)
        put(img, px, py, col)
      else
        local col = mixColor(hex(0x1A212E, 246), hex(0x111620, 250), t)
        if (px + py) % 24 >= 20 and (px + py) % 24 <= 21 then
          col = mixColor(col, hex(0x283347, 248), 0.40)
        end
        put(img, px, py, col)
      end
    end
  end
  -- Header accent trim (emerald + gold)
  fillRect(img, 2, 22, 126, 1, hex(0x1E9E76))
  fillRect(img, 128, 22, 14, 1, hex(0xF6C038))
  fillRect(img, 142, 22, w - 144, 1, hex(0x42506A))
  -- Divider above matchup lines (y=70)
  fillRect(img, 8, 70, w - 16, 1, hex(0x323E54))
  fillRect(img, 8, 71, w - 16, 1, hex(0x0E121B))
  saveSprite(spr, "battle_gimmick_panel")
end

-- =========================================================================
-- 4. Glowing Gimmick Armed Halo Ring (28x28) — fits behind any 24x24 gimmick icon
-- =========================================================================
do
  local spr = Sprite(28, 28, ColorMode.RGB)
  local img = spr.cels[1].image
  local cx, cy = 14.0, 14.0
  for py = 0, 27 do
    for px = 0, 27 do
      local dx = (px + 0.5) - cx
      local dy = (py + 0.5) - cy
      local d = math.sqrt(dx * dx + dy * dy)
      if d >= 9.5 and d <= 13.8 then
        local ang = (math.atan(dy, dx) + math.pi) / (2 * math.pi)
        local pal = { 0xFFF3A8, 0xF6C038, 0xFF7B3A, 0xF6C038, 0xFFF3A8 }
        local idx = math.floor(ang * 4) + 1
        local frac = (ang * 4) - math.floor(ang * 4)
        local base = mixColor(hex(pal[idx]), hex(pal[idx + 1]), frac)
        local a = 255
        if d > 12.2 then
          a = math.floor(255 * (1.0 - (d - 12.2) / 1.6))
        elseif d < 10.6 then
          a = math.floor(220 * ((d - 9.5) / 1.1))
        end
        put(img, px, py, rgba(base.red, base.green, base.blue, a))
      end
    end
  end
  -- Four crisp cardinal spark glints
  fillRect(img, 13, 0, 2, 3, hex(0xFFFFFF, 240))
  fillRect(img, 13, 25, 2, 3, hex(0xFFFFFF, 240))
  fillRect(img, 0, 13, 3, 2, hex(0xFFFFFF, 240))
  fillRect(img, 25, 13, 3, 2, hex(0xFFFFFF, 240))
  saveSprite(spr, "battle_gimmick_halo")
end

-- =========================================================================
-- 5. Upgraded SwSh 2-Zone Slanted Move Card Overlays (248x53 normal & focus)
-- =========================================================================
local function makeRichMoveCardOverlay(focused, nameBase, sheet, frameIdx)
  local w, h = 248, 53
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local cOut  = focused and hex(0xF06824, 255) or hex(0x161A22, 255)
  local cGold = hex(0xF6C038, 255)
  local cHi   = hex(0xFFFFFF, focused and 185 or 140)
  local cSh   = hex(0x0B0E14, 110)
  local bw    = focused and 3 or 2

  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 8)
    local lx, rx = ins, w - 1 - ins
    local slashX = 178 - math.floor((py * 14) / (h - 1) + 0.5)
    for px = lx, rx do
      local onOuter = (py < bw or py >= h - bw or px < lx + bw or px > rx - bw)
      if onOuter then
        local col = cOut
        if focused and (py == 1 or py == h - 2 or px == lx + 1 or px == rx - 2) then
          col = cGold
        end
        put(img, px, py, col)
      else
        -- Top glossy stadium rim across left zone
        if py == bw and px < slashX then
          put(img, px, py, cHi)
        elseif py == bw + 1 and px < slashX then
          put(img, px, py, hex(0xFFFFFF, 75))
        elseif py == h - bw - 1 then
          put(img, px, py, cSh)
        elseif py >= bw + 2 and py <= h - bw - 2 then
          -- Diagonal specular sheen streak on left zone
          local d = px + py
          if px > 34 and px < slashX - 8 and (d % 44 >= 36 and d % 44 <= 39) then
            put(img, px, py, hex(0xFFFFFF, focused and 52 or 34))
          end
        end
        -- Crisp metallic '/' divider blade between move zone and PP cap
        if px == slashX - 1 then
          put(img, px, py, focused and hex(0xFFF3B0, 235) or hex(0xFFFFFF, 210))
        elseif px == slashX then
          put(img, px, py, focused and cGold or hex(0x52627C, 240))
        elseif px == slashX + 1 then
          put(img, px, py, hex(0x0B0E14, 245))
        end
      end
    end
  end

  spr:saveCopyAs(sep(outPng, nameBase .. ".png"))
  if frameIdx == 1 then
    sheet.cels[1].image:drawImage(img, Point(0, 0))
  else
    sheet:newEmptyFrame()
    sheet:newCel(sheet.layers[1], frameIdx, img:clone(), Point(0, 0))
  end
  spr:close()
end

do
  local sheet = Sprite(248, 53, ColorMode.RGB)
  makeRichMoveCardOverlay(false, "battle_move_card_rich", sheet, 1)
  makeRichMoveCardOverlay(true,  "battle_move_card_focus_rich", sheet, 2)
  sheet:saveAs(sep(outSrc, "battle_move_cards_rich.aseprite"))
  sheet:close()
end

-- =========================================================================
-- 6. HPT8 Target Select Cards (232x53 normal & focused)
-- =========================================================================
local function makeTargetCard(focused, nameBase, sheet, frameIdx)
  local w, h = 232, 53
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local cOut  = focused and hex(0xF06824) or hex(0x161A22)
  local cRim  = focused and hex(0xF6C038) or hex(0x46546C)
  local cTop  = focused and hex(0xFFFBE6) or hex(0xFFFFFF)
  local cBot  = focused and hex(0xFDECC0) or hex(0xE5EDF6)
  local bw    = focused and 3 or 2

  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 6)
    local lx, rx = ins, w - 1 - ins
    local t = py / (h - 1)
    for px = lx, rx do
      local onOuter = (py < bw or py >= h - bw or px < lx + bw or px > rx - bw)
      if onOuter then
        local col = cOut
        if focused and (py == 1 or py == h - 2 or px == lx + 1 or px == rx - 2) then
          col = cRim
        end
        put(img, px, py, col)
      else
        local col = mixColor(cTop, cBot, t)
        if (px + py) % 24 >= 19 and (px + py) % 24 <= 21 then
          col = mixColor(col, hex(0xFFFFFF), 0.35)
        end
        if py == bw then col = hex(0xFFFFFF) end
        put(img, px, py, col)
      end
    end
  end

  -- Recessed 36x36 icon socket at (10, 8)
  fillRect(img, 10, 8, 36, 36, hex(0xD8E2EE))
  fillRect(img, 11, 9, 34, 34, focused and hex(0xFFF3CF) or hex(0xEEF4FA))
  fillRect(img, 10, 8, 36, 1, hex(0xA4B5C8))
  -- Focused tactical corner brackets on right edge
  if focused then
    fillRect(img, w - 16, 6, 8, 2, hex(0xF06824))
    fillRect(img, w - 10, 6, 2, 8, hex(0xF06824))
    fillRect(img, w - 16, h - 8, 8, 2, hex(0xF06824))
    fillRect(img, w - 10, h - 14, 2, 8, hex(0xF06824))
  end

  spr:saveCopyAs(sep(outPng, nameBase .. ".png"))
  if frameIdx == 1 then
    sheet.cels[1].image:drawImage(img, Point(0, 0))
  else
    sheet:newEmptyFrame()
    sheet:newCel(sheet.layers[1], frameIdx, img:clone(), Point(0, 0))
  end
  spr:close()
end

do
  local sheet = Sprite(232, 53, ColorMode.RGB)
  makeTargetCard(false, "battle_target_card", sheet, 1)
  makeTargetCard(true,  "battle_target_card_focus", sheet, 2)
  sheet:saveAs(sep(outSrc, "battle_target_cards.aseprite"))
  sheet:close()
end

-- =========================================================================
-- 7. HPT8 Surrender Confirmation Modal Chassis (416x204)
-- =========================================================================
do
  local w, h = 416, 204
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 8)
    local lx, rx = ins, w - 1 - ins
    for px = lx, rx do
      local onOut = (py < 3 or py >= h - 3 or px < lx + 3 or px > rx - 3)
      if onOut then
        local col = hex(0x11151E)
        if py == 2 or py == h - 3 or px == lx + 2 or px == rx - 3 then
          col = hex(0x47556C)
        end
        put(img, px, py, col)
      elseif py < 40 then
        local col = mixColor(hex(0x252D3D), hex(0x161A22), (py - 3) / 36.0)
        if (px + py * 2) % 30 >= 24 and (px + py * 2) % 30 <= 26 then
          col = mixColor(col, hex(0x364258), 0.45)
        end
        put(img, px, py, col)
      elseif py >= h - 28 then
        put(img, px, py, mixColor(hex(0x212836), hex(0x141822), (py - (h - 28)) / 25.0))
      else
        local t = (py - 40) / (h - 68)
        local col = mixColor(hex(0xFFFFFF), hex(0xE8EEF5), t)
        if (px + py) % 34 >= 29 and (px + py) % 34 <= 31 and py < 96 then
          col = mixColor(col, hex(0xDDE6F0), 0.65)
        end
        put(img, px, py, col)
      end
    end
  end
  -- Left slanted crimson warning accent on header
  for py = 3, 39 do
    local rx = 20 - math.floor(((py - 3) * 8) / 36 + 0.5)
    for px = 3, rx do
      put(img, px, py, (px == rx) and hex(0xFF6E84) or hex(0xE62845))
    end
  end
  -- Header bottom crimson + gold warning stripe
  fillRect(img, 3, 39, 320, 2, hex(0xE62845))
  fillRect(img, 323, 39, 18, 2, hex(0xF6C038))
  fillRect(img, 341, 39, w - 344, 2, hex(0x9E182E))
  -- Footer top bevel line
  fillRect(img, 3, h - 28, w - 6, 1, hex(0x3B475C))
  saveSprite(spr, "battle_dialog_chassis")
end

-- =========================================================================
-- 8. HPT5 Dedicated Stadium Header (720x42), Footer (720x26),
--    Battler Cards (342x91 x3), Detail Panel (696x114)
-- =========================================================================
do
  local spr = Sprite(720, 42, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 41 do
    local t = py / 41.0
    local rowCol = mixColor(hex(0x232B3A), hex(0x11151E), t)
    for px = 0, 719 do
      local col = rowCol
      local diag = px + py * 2
      if diag % 34 >= 28 and diag % 34 <= 31 then
        col = mixColor(col, hex(0x344057), 0.45)
      end
      if px < 220 then
        col = mixColor(col, hex(0x1E9E76), (1.0 - px / 220.0) * 0.22)
      elseif px > 500 then
        col = mixColor(col, hex(0xE62845), ((px - 500) / 220.0) * 0.22)
      end
      put(img, px, py, col)
    end
  end
  for py = 0, 38 do
    local w = 7 - math.floor(py / 10)
    for px = 0, w do
      put(img, px, py, (px == w) and hex(0x5AE2B4) or hex(0x1E9E76))
    end
    for px = 719 - w, 719 do
      put(img, px, py, (px == 719 - w) and hex(0xFF7088) or hex(0xE62845))
    end
  end
  fillRect(img, 0, 0, 720, 1, hex(0x46546E))
  fillRect(img, 0, 38, 720, 1, hex(0x0B0E14))
  fillRect(img, 0, 39, 350, 2, hex(0x1E9E76))
  fillRect(img, 350, 39, 20, 2, hex(0xF6C038))
  fillRect(img, 370, 39, 350, 2, hex(0xE62845))
  fillRect(img, 0, 41, 720, 1, hex(0x080B10))
  saveSprite(spr, "hpt5_header_bg")
end

do
  local spr = Sprite(720, 26, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 25 do
    local t = py / 25.0
    local rowCol = mixColor(hex(0x1C2230), hex(0x0E121A), t)
    for px = 0, 719 do
      local col = rowCol
      if (px + py * 2) % 38 >= 33 and (px + py * 2) % 38 <= 35 then
        col = mixColor(col, hex(0x2D374A), 0.40)
      end
      put(img, px, py, col)
    end
  end
  fillRect(img, 0, 0, 720, 1, hex(0x0B0E14))
  fillRect(img, 0, 1, 350, 1, hex(0x1E9E76))
  fillRect(img, 350, 1, 20, 1, hex(0xF6C038))
  fillRect(img, 370, 1, 350, 1, hex(0xE62845))
  saveSprite(spr, "hpt5_footer_bg")
end

local function makeHpt5MonCard(mode, nameBase, sheet, frameIdx)
  -- mode: "player", "opp", "focus"
  local w, h = 342, 91
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image

  local isOpp   = (mode == "opp")
  local isFocus = (mode == "focus")
  local cOut    = isFocus and hex(0xF06824) or hex(0x161A22)
  local cRim    = isFocus and hex(0xF6C038) or (isOpp and hex(0x8C2A3E) or hex(0x236854))
  local cTop    = isFocus and hex(0xFFFFFF) or (isOpp and hex(0xFFF7F9) or hex(0xF5FBF8))
  local cBot    = isFocus and hex(0xF6F0E0) or (isOpp and hex(0xEFE2E6) or hex(0xE2EEE9))
  local cAcc    = isFocus and hex(0xF06824) or (isOpp and hex(0xE62845) or hex(0x1E9E76))
  local bw      = isFocus and 2 or 1

  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 6)
    local lx, rx = ins, w - 1 - ins
    local t = py / (h - 1)
    for px = lx, rx do
      local onOuter = (py < bw or py >= h - bw or px < lx + bw or px > rx - bw)
      if onOuter then
        put(img, px, py, cOut)
      elseif py == bw or px == lx + bw or px == rx - bw - 1 then
        put(img, px, py, cRim)
      else
        local col = mixColor(cTop, cBot, t)
        if (px + py) % 28 >= 23 and (px + py) % 28 <= 25 and px > 74 then
          col = mixColor(col, hex(0xFFFFFF), 0.35)
        end
        put(img, px, py, col)
      end
    end
  end

  -- Left vertical faction energy bar
  fillRect(img, 2, 5, 4, h - 10, cAcc)

  -- Recessed dark-glass 64x64 sprite pedestal socket at (8, 13)
  fillRect(img, 7, 12, 66, 66, hex(0x161A22))
  for sy = 0, 63 do
    local st = sy / 63.0
    local scol = mixColor(hex(0x232B3A), hex(0x141A24), st)
    for sx = 0, 63 do
      local c = scol
      -- Subtle holographic elliptical glow near bottom of socket
      local dx = (sx - 31.5) / 26.0
      local dy = (sy - 51.0) / 10.0
      local d2 = dx * dx + dy * dy
      if d2 < 1.0 then
        local gcol = isFocus and hex(0xF6C038) or (isOpp and hex(0xE62845) or hex(0x1E9E76))
        c = mixColor(c, gcol, (1.0 - d2) * 0.42)
      end
      if sy % 4 == 0 then
        c = mixColor(c, hex(0x0D1118), 0.16)
      end
      put(img, 8 + sx, 13 + sy, c)
    end
  end
  fillRect(img, 8, 13, 64, 1, cAcc)
  fillRect(img, 8, 76, 64, 1, hex(0x46546C))

  -- Recessed HP bar housing at (78, 28, 140, 10)
  fillRect(img, 77, 27, 142, 12, hex(0xC2CEDE))
  fillRect(img, 78, 28, 140, 10, hex(0x161A22))
  fillRect(img, 77, 38, 142, 1, hex(0xFFFFFF))

  -- Subtle divider line above stat/volatile chips (y=63)
  fillRect(img, 78, 63, w - 86, 1, hex(0xCFD9E6))

  spr:saveCopyAs(sep(outPng, nameBase .. ".png"))
  if frameIdx == 1 then
    sheet.cels[1].image:drawImage(img, Point(0, 0))
  else
    sheet:newEmptyFrame()
    sheet:newCel(sheet.layers[1], frameIdx, img:clone(), Point(0, 0))
  end
  spr:close()
end

do
  local sheet = Sprite(342, 91, ColorMode.RGB)
  makeHpt5MonCard("player", "hpt5_mon_card_player", sheet, 1)
  makeHpt5MonCard("opp",    "hpt5_mon_card_opp",    sheet, 2)
  makeHpt5MonCard("focus",  "hpt5_mon_card_focus",  sheet, 3)
  sheet:saveAs(sep(outSrc, "hpt5_mon_cards.aseprite"))
  sheet:close()
end

do
  local w, h = 696, 114
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, h - 1 do
    local ins = roundedInset(py, h, 6)
    local lx, rx = ins, w - 1 - ins
    for px = lx, rx do
      local onOut = (py < 2 or py >= h - 2 or px < lx + 2 or px > rx - 2)
      if onOut then
        put(img, px, py, (py == 1) and hex(0x46546C) or hex(0x121620))
      elseif py < 23 then
        local col = mixColor(hex(0x252D3D), hex(0x161A22), (py - 2) / 20.0)
        if (px + py * 2) % 34 >= 29 and (px + py * 2) % 34 <= 31 then
          col = mixColor(col, hex(0x344057), 0.42)
        end
        put(img, px, py, col)
      else
        local t = (py - 23) / (h - 25)
        local col = mixColor(hex(0xFFFFFF), hex(0xEAF0F6), t)
        if (px + py) % 38 >= 33 and (px + py) % 38 <= 35 then
          col = mixColor(col, hex(0xE0E8F2), 0.55)
        end
        put(img, px, py, col)
      end
    end
  end
  -- Header metallic separator & vertical pane divider at x=357
  fillRect(img, 2, 23, w - 4, 1, hex(0x1E9E76))
  fillRect(img, 357, 27, 1, h - 33, hex(0xCBD6E4))
  fillRect(img, 358, 27, 1, h - 33, hex(0xFFFFFF))
  saveSprite(spr, "hpt5_detail_panel")
end

-- =========================================================================
-- 9. Shared 14x14 Battle Micro-Icon Sheet Helper
-- =========================================================================
local function exportIconSheet(sheetName, defs)
  local sheet = Sprite(14, 14, ColorMode.RGB)
  for idx, def in ipairs(defs) do
    local spr = Sprite(14, 14, ColorMode.RGB)
    local img = spr.cels[1].image
    drawBitmap(img, 0, 0, def.rows, def.cmap)
    spr:saveCopyAs(sep(outPng, def.name .. ".png"))
    if idx == 1 then
      sheet.cels[1].image:drawImage(img, Point(0, 0))
    else
      sheet:newEmptyFrame()
      sheet:newCel(sheet.layers[1], idx, img:clone(), Point(0, 0))
    end
    spr:close()
  end
  sheet:saveAs(sep(outSrc, sheetName .. ".aseprite"))
  sheet:close()
end

-- 9a. Status Ailment Icons — 8 types (14x14)
exportIconSheet("battle_status_icons", {
  {
    name = "status_slp",
    rows = {
      "....######....",
      "..##BBBBBB##..",
      ".#BBWWWWWWBB#.",
      ".#BBBBBWWBBB#.",
      "#BBBBWWBBBBBB#",
      "#BBBWWWWWWBBB#",
      "#BBBBBBBBBBBB#",
      "#BBBBBWWWWBBB#",
      "#BBBBBBBWWBBB#",
      "#BBBBBBWWBBBB#",
      ".#BBBBWWWWBB#.",
      ".#BBBBBBBBBB#.",
      "..##BBBBBB##..",
      "....######....",
    },
    cmap = { ["#"] = hex(0x161A22), ["B"] = hex(0x5B6982), ["W"] = hex(0xE8F1FF) },
  },
  {
    name = "status_psn",
    rows = {
      "....######....",
      "..##PPPPPP##..",
      ".#PPPLLLPPPP#.",
      ".#PPLWWLLPPP#.",
      "#PPPLLLLPPPPP#",
      "#PPPPPPPPPLLP#",
      "#PPLLLPPPLWLP#",
      "#PLWLLPPPPLLP#",
      "#PPLLLPPPPPPP#",
      "#PPPPPPPLLLPP#",
      ".#PPPPPPLWLP#.",
      ".#PPPPPPPLPP#.",
      "..##PPPPPP##..",
      "....######....",
    },
    cmap = { ["#"] = hex(0x161A22), ["P"] = hex(0x8C38A8), ["L"] = hex(0xD57CEB), ["W"] = hex(0xFFF0FF) },
  },
  {
    name = "status_tox",
    rows = {
      "....######....",
      "..##DDDDDD##..",
      ".#DDMMMMMMDD#.",
      ".#DMMWWWWMMD#.",
      "#DDMDDDDDDMDD#",
      "#DDMDWDDWDMDD#",
      "#DDMDDDDDDMDD#",
      "#DDDMDDDDMDDD#",
      "#DDDDMMMMDDDD#",
      "#DDMMDDDDMMDD#",
      ".#DDMWDDWMDD#.",
      ".#DDDDDDDDDD#.",
      "..##DDDDDD##..",
      "....######....",
    },
    cmap = { ["#"] = hex(0x161A22), ["D"] = hex(0x521866), ["M"] = hex(0xC94CE8), ["W"] = hex(0xFFE8FF) },
  },
  {
    name = "status_brn",
    rows = {
      ".....####.....",
      "....#RRRR#....",
      "...#RROORR#...",
      "..#RROYYORR#..",
      ".#RRROYYORRR#.",
      ".#RROYYYYORR#.",
      "#RROYYWWYYORR#",
      "#RROYYWWYYORR#",
      "#RROYYYYYYORR#",
      "#RRROYYYYORRR#",
      ".#RRRROORRRR#.",
      "..#RRRRRRRR#..",
      "...##RRRR##...",
      ".....####.....",
    },
    cmap = { ["#"] = hex(0x161A22), ["R"] = hex(0xD9381E), ["O"] = hex(0xFF7B24), ["Y"] = hex(0xFFE052), ["W"] = hex(0xFFFFFF) },
  },
  {
    name = "status_par",
    rows = {
      ".....######...",
      "....#YYYYY#...",
      "...#YYWWY#....",
      "..#YYWWY#.....",
      ".#YYWWY#####..",
      ".#YYYYYYYYY#..",
      ".######YYWY#..",
      ".....#YYWY#...",
      "....#YYWY#....",
      "...#YYWY#.....",
      "..#YYWY#......",
      "..#YYY#.......",
      "..####........",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["Y"] = hex(0xF6C038), ["W"] = hex(0xFFFCE0) },
  },
  {
    name = "status_frz",
    rows = {
      ".....####.....",
      "....#CCCC#....",
      "...#CCWWCC#...",
      "..#CCWWWWCC#..",
      ".#CCWWCCWWCC#.",
      "#CCWWCCCCWWCC#",
      "#CWWCCWWCCWWC#",
      "#CWWCCWWCCWWC#",
      "#CCWWCCCCWWCC#",
      ".#CCWWCCWWCC#.",
      "..#CCWWWWCC#..",
      "...#CCWWCC#...",
      "....#CCCC#....",
      ".....####.....",
    },
    cmap = { ["#"] = hex(0x161A22), ["C"] = hex(0x3AC2DC), ["W"] = hex(0xE8FCFF) },
  },
  {
    name = "status_frb",
    rows = {
      "......##......",
      ".....#BB#.....",
      "..#.#BWWB#.#..",
      ".#BB#BWWB#BB#.",
      "..#BBBWWBBB#..",
      "...#BBWWBB#...",
      "####BWWWWB####",
      "#BBBWWWWWWBBB#",
      "####BWWWWB####",
      "...#BBWWBB#...",
      "..#BBBWWBBB#..",
      ".#BB#BWWB#BB#.",
      "..#.#BWWB#.#..",
      ".....####.....",
    },
    cmap = { ["#"] = hex(0x161A22), ["B"] = hex(0x3B7CE0), ["W"] = hex(0xD8F3FF) },
  },
  {
    name = "status_fnt",
    rows = {
      "....######....",
      "..##GGGGGG##..",
      ".#GGGGGGGGGG#.",
      ".#GWWGGGGWWG#.",
      "#GGWWGGGGWWGG#",
      "#GGGWWGGWWGGG#",
      "#GGGGWWWWGGGG#",
      "#GGGGWWWWGGGG#",
      "#GGGWWGGWWGGG#",
      "#GGWWGGGGWWGG#",
      ".#GWWGGGGWWG#.",
      ".#GGGGGGGGGG#.",
      "..##GGGGGG##..",
      "....######....",
    },
    cmap = { ["#"] = hex(0x161A22), ["G"] = hex(0x525B6B), ["W"] = hex(0xE2E8F0) },
  },
})

-- 9b. Weather Icons — 9 types (14x14, covering all 10 weather codes 1..10)
exportIconSheet("battle_weather_icons", {
  {
    name = "weather_rain",
    rows = {
      "......##......",
      ".....#BB#.....",
      "....#BWWB#....",
      "....#BBBB#....",
      "..#..####..#..",
      ".#BB#....#BB#.",
      "#BWWB#..#BWWB#",
      "#BBBB#..#BBBB#",
      ".####.##.####.",
      ".....#BB#.....",
      "....#BWWB#....",
      "....#BBBB#....",
      ".....####.....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["B"] = hex(0x3A92F0), ["W"] = hex(0xC2EAFF) },
  },
  {
    name = "weather_heavy_rain",
    rows = {
      "....######....",
      "..##CCCCCC##..",
      ".#CCWWWWWWCC#.",
      "#CCWWWWWWWWCC#",
      "#CCCCCCCCCCCC#",
      ".############.",
      "..#B#.#B#.#B#.",
      ".#BW#.#BW#.#B#",
      ".#BB#.#BB#.#B#",
      "..##..#B#..##.",
      ".#B#.#BW#.#B#.",
      ".#BW##BB#.#BW#",
      "..##..##...##.",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["C"] = hex(0x4A6080), ["W"] = hex(0xA4BDD8), ["B"] = hex(0x38C6FF) },
  },
  {
    name = "weather_sun",
    rows = {
      "......##......",
      "..#..#YY#..#..",
      ".#Y#..##..#Y#.",
      "...#.####.#...",
      "....#YYYY#....",
      ".##.#YWWY#.##.",
      "#YY##YWWY##YY#",
      "###.#YWWY#.###",
      "....#YYYY#....",
      "...#.####.#...",
      ".#Y#..##..#Y#.",
      "..#..#YY#..#..",
      "......##......",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["Y"] = hex(0xFFA024), ["W"] = hex(0xFFF08A) },
  },
  {
    name = "weather_harsh_sun",
    rows = {
      ".....####.....",
      ".##..#RR#..##.",
      ".#R#.#OO#.#R#.",
      "..###OOOO###..",
      "..#OOYYYYOO#..",
      "###OYYWWYYO###",
      "#ROYYWWWWYYOR#",
      "###OYYWWYYO###",
      "..#OOYYYYOO#..",
      "..###OOOO###..",
      ".#R#.#OO#.#R#.",
      ".##..#RR#..##.",
      ".....####.....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["R"] = hex(0xE62845), ["O"] = hex(0xFF6B1A), ["Y"] = hex(0xFFE052), ["W"] = hex(0xFFFFFF) },
  },
  {
    name = "weather_sand",
    rows = {
      "..............",
      "..##########..",
      ".#SSSSSSSSSS#.",
      ".#SSWWWWWWWW#.",
      "..#########S#.",
      ".#########.S#.",
      "#SSSSSSSSSS##.",
      "#SSWWWWWWWW#..",
      ".##########...",
      "..########....",
      ".#SSSSSSSS#...",
      ".#SSWWWWW#....",
      "..#######.....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["S"] = hex(0xD4A244), ["W"] = hex(0xF8E2A4) },
  },
  {
    name = "weather_hail",
    rows = {
      "....#####.....",
      "...#CWWWC#....",
      "...#CWWCC#....",
      "....#####.....",
      ".#####...####.",
      "#CWWWC#.#CWWC#",
      "#CWWCC#.#CWCC#",
      ".#####...####.",
      ".....#####....",
      "....#CWWWC#...",
      "....#CWWCC#...",
      ".###.#####....",
      "#CWC#.........",
      ".###..........",
    },
    cmap = { ["#"] = hex(0x161A22), ["C"] = hex(0x52C8E8), ["W"] = hex(0xF0FDFF) },
  },
  {
    name = "weather_snow",
    rows = {
      "......##......",
      "....##WW##....",
      "..#.#WWWW#.#..",
      ".#WW#CWWC#WW#.",
      "..#WWCWWCWW#..",
      "...#CCCCCC#...",
      "####CWWWWC####",
      "#WWWWWWWWWWWW#",
      "####CWWWWC####",
      "...#CCCCCC#...",
      "..#WWCWWCWW#..",
      ".#WW#CWWC#WW#.",
      "..#.#WWWW#.#..",
      "....######....",
    },
    cmap = { ["#"] = hex(0x161A22), ["C"] = hex(0x6BD8F5), ["W"] = hex(0xFFFFFF) },
  },
  {
    name = "weather_fog",
    rows = {
      "..............",
      "..............",
      "..##########..",
      ".#WWWWWWWWWW#.",
      ".#GGGGGGGGGG#.",
      "..##########..",
      ".##########...",
      "#WWWWWWWWWW#..",
      "#GGGGGGGGGG#..",
      ".##########...",
      "..##########..",
      ".#WWWWWWWWWW#.",
      "..##########..",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["W"] = hex(0xDCE6F2), ["G"] = hex(0x8FA2B8) },
  },
  {
    name = "weather_winds",
    rows = {
      "...########...",
      ".##EEEEEEEE##.",
      "#EEWWWWWWWWEE#",
      "#EW########WE#",
      "#EW#.####.#WE#",
      "#EW##EWWEE#WE#",
      "#EW#EW##WE#WE#",
      "#EW#EW##WE#WE#",
      "#EW#EEWWE##WE#",
      "#EW#.####.#WE#",
      "#EE########EE#",
      ".##EEEEEEEE##.",
      "...########...",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["E"] = hex(0x1E9E76), ["W"] = hex(0x78F5CA) },
  },
})

-- 9c. Terrain & Global Room Icons — 6 types (14x14)
exportIconSheet("battle_field_icons", {
  {
    name = "terrain_grass",
    rows = {
      "........#####.",
      "......##GGGGG#",
      "....##GGGWWGG#",
      "...#GGGWWGGGG#",
      "..#GGWWGGGGGG#",
      ".#GWWGGGGGG#..",
      ".#GGGGGGG##...",
      "#GGGGGG##.....",
      "#GGGGG#.......",
      "#GGGG#........",
      ".#GG#.........",
      ".#G#..........",
      "##............",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["G"] = hex(0x38B852), ["W"] = hex(0xAEFF9E) },
  },
  {
    name = "terrain_misty",
    rows = {
      "......##......",
      ".....#WW#.....",
      "..#.#PWWP#.#..",
      ".#W##PPPP##W#.",
      ".#PWWPPPPWWP#.",
      "#PPPPWWWWPPPP#",
      "#PPPWWWWWWPPP#",
      "#PPPPWWWWPPPP#",
      ".#PWWPPPPWWP#.",
      ".#W##PPPP##W#.",
      "..#.#PWWP#.#..",
      ".....#WW#.....",
      "......##......",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["P"] = hex(0xEB72B6), ["W"] = hex(0xFFE8F6) },
  },
  {
    name = "terrain_electric",
    rows = {
      "....######....",
      "...#YYYYYY#...",
      "..#YYWWYYY#...",
      ".#YYWWYY###...",
      "#YYWWYYYYYY#..",
      "#YYYYYYYYYY#..",
      ".######YYWY#..",
      ".....#YYWY#...",
      "....#YYWY#....",
      "...#YYWY#.....",
      "..#YYWY#......",
      "..#YYY#.......",
      "...###........",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["Y"] = hex(0xF6C038), ["W"] = hex(0xFFFFFF) },
  },
  {
    name = "terrain_psychic",
    rows = {
      "....######....",
      "..##PPPPPP##..",
      ".#PPWWWWWWPP#.",
      "#PPWWPPPPWWPP#",
      "#PWWPWWWWPWWP#",
      "#PWPWWPPWWPWP#",
      "#PWPWPWWPWPWP#",
      "#PWPWPWWPWPWP#",
      "#PWPWWPPWWPWP#",
      "#PWWPWWWWPWWP#",
      "#PPWWPPPPWWPP#",
      ".#PPWWWWWWPP#.",
      "..##PPPPPP##..",
      "....######....",
    },
    cmap = { ["#"] = hex(0x161A22), ["P"] = hex(0xE84688), ["W"] = hex(0xFFD6EA) },
  },
  {
    name = "field_trickroom",
    rows = {
      ".############.",
      "#PPWWPPWWPPWW#",
      "#PPWWPPWWPPWW#",
      "#WWPPWWPPWWPP#",
      "#WWPPWWPPWWPP#",
      "#PPWWPPWWPPWW#",
      "#PPWWPPWWPPWW#",
      "#WWPPWWPPWWPP#",
      "#WWPPWWPPWWPP#",
      "#PPWWPPWWPPWW#",
      "#PPWWPPWWPPWW#",
      "#WWPPWWPPWWPP#",
      ".############.",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["P"] = hex(0x7448C4), ["W"] = hex(0xE8D8FF) },
  },
  {
    name = "field_gravity",
    rows = {
      "....######....",
      "....#BBBB#....",
      "....#BWWB#....",
      "....#BWWB#....",
      ".####BWWB####.",
      "#BBBBWWWWBBBB#",
      ".#BBBWWWWBBB#.",
      "..#BBWWWWBB#..",
      "...#BWWWWB#...",
      "....#WWWW#....",
      ".....#WW#.....",
      ".############.",
      ".#BBBBBBBBBB#.",
      "..##########..",
    },
    cmap = { ["#"] = hex(0x161A22), ["B"] = hex(0x526AD4), ["W"] = hex(0xD4E2FF) },
  },
})

-- 9d. Side Condition & Entry Hazard Icons — 9 types (14x14)
exportIconSheet("battle_side_icons", {
  {
    name = "side_reflect",
    rows = {
      "..##########..",
      ".#OOOOOOOOOO#.",
      "#OOWWWWWWWWOO#",
      "#OOWOOOOOOWOO#",
      "#OOWOYYYYOWOO#",
      "#OOWOYYYYOWOO#",
      "#OOWOYYYYOWOO#",
      "#OOWOYYYYOWOO#",
      ".#OOWOYYOWOO#.",
      ".#OOOWWWWO0O#.",
      "..#OOOOOOOO#..",
      "...#OOOOOO#...",
      "....######....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["O"] = hex(0xE88218), ["0"] = hex(0xE88218), ["Y"] = hex(0xFFE066), ["W"] = hex(0xFFF6D6) },
  },
  {
    name = "side_lightscreen",
    rows = {
      "..##########..",
      ".#BBBBBBBBBB#.",
      "#BBWWWWWWWWBB#",
      "#BBWBBBBBBWBB#",
      "#BBWBCCCCBWBB#",
      "#BBWBCCCCBWBB#",
      "#BBWBCCCCBWBB#",
      "#BBWBCCCCBWBB#",
      ".#BBWBCCBWBB#.",
      ".#BBBWWWWBBB#.",
      "..#BBBBBBBB#..",
      "...#BBBBBB#...",
      "....######....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["B"] = hex(0x2F85E8), ["C"] = hex(0x7CE6FF), ["W"] = hex(0xE8FAFF) },
  },
  {
    name = "side_veil",
    rows = {
      ".....####.....",
      "....#CCCC#....",
      "...#CWWWWC#...",
      "..#CWEEEEWC#..",
      ".#CWEEWWEEWC#.",
      "#CWEEWWWWEEWC#",
      "#CWWWPWWPWWWC#",
      "#CWEEWWWWEEWC#",
      ".#CWEEWWEEWC#.",
      "..#CWEEEEWC#..",
      "...#CWWWWC#...",
      "....#CCCC#....",
      ".....####.....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["C"] = hex(0x42C8E0), ["E"] = hex(0x6CF2C4), ["P"] = hex(0xF6C038), ["W"] = hex(0xFFFFFF) },
  },
  {
    name = "side_tailwind",
    rows = {
      "..............",
      "....########..",
      "..##EEEEEEEE#.",
      ".#EEWWWWWWWW#.",
      "#EE########E#.",
      ".##########E#.",
      "..#EEEEEEEE##.",
      ".#EEWWWWWW#...",
      "#EE########...",
      ".##########...",
      "...#EEEEEE#...",
      "..#EEWWWW#....",
      "...######.....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["E"] = hex(0x1E9E76), ["W"] = hex(0x9EFCE0) },
  },
  {
    name = "side_rock",
    rows = {
      "....#####.....",
      "...#RRRRR#....",
      "..#RRWWWRR#...",
      "..#RRRRRRR#...",
      ".#.#RRRRR#.#..",
      "#RR#######RR#.",
      "#RWWR###RWWR#.",
      "#RRRR###RRRR#.",
      ".####RRR####..",
      "....#RWR#.....",
      "...#RRRRR#....",
      "...#RRRRR#....",
      "....#####.....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["R"] = hex(0xA6844E), ["W"] = hex(0xE6CF9E) },
  },
  {
    name = "side_spikes",
    rows = {
      "......##......",
      ".....#WW#.....",
      ".....#SS#.....",
      "....#SSSS#....",
      "..#.#SSSS#.#..",
      ".#W##SSSS##W#.",
      ".#SSSSSSSSSS#.",
      "#SSWWSSSSWWSS#",
      "#SSSSSSSSSSSS#",
      ".#SSSSSSSSSS#.",
      "..#SS####SS#..",
      ".#SS#....#SS#.",
      "..##......##..",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["S"] = hex(0xB8925A), ["W"] = hex(0xF6E6C8) },
  },
  {
    name = "side_tspikes",
    rows = {
      "......##......",
      ".....#WW#.....",
      ".....#PP#.....",
      "....#PPPP#....",
      "..#.#PPPP#.#..",
      ".#W##PPPP##W#.",
      ".#PPPPPPPPPP#.",
      "#PPWWPPPPWWPP#",
      "#PPPPPPPPPPPP#",
      ".#PPPPPPPPPP#.",
      "..#PP####PP#..",
      ".#PP#....#PP#.",
      "..##......##..",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["P"] = hex(0x9C44B8), ["W"] = hex(0xF4B8FF) },
  },
  {
    name = "side_web",
    rows = {
      ".#....##....#.",
      "..#..#WW#..#..",
      "...##WWWW##...",
      "..#WW#WW#WW#..",
      ".#WW##WW##WW#.",
      "##WWWWWWWWWW##",
      "#WWWW#WW#WWWW#",
      "##WWWWWWWWWW##",
      ".#WW##WW##WW#.",
      "..#WW#WW#WW#..",
      "...##WWWW##...",
      "..#..#WW#..#..",
      ".#....##....#.",
      "..............",
    },
    cmap = { ["#"] = hex(0x2E4A18), ["W"] = hex(0xE6FAD2) },
  },
  {
    name = "side_ward",
    rows = {
      "....######....",
      "..##EEEEEE##..",
      ".#EEWWWWWWEE#.",
      ".#EWWEEEEWWE#.",
      "#EWWEEWWEEWWE#",
      "#EWEWWEEWWEWE#",
      "#EWEWEWWEWEWE#",
      "#EWEWWEEWWEWE#",
      "#EWWEEWWEEWWE#",
      ".#EWWEEEEWWE#.",
      ".#EEWWWWWWEE#.",
      "..##EEEEEE##..",
      "....######....",
      "..............",
    },
    cmap = { ["#"] = hex(0x161A22), ["E"] = hex(0x4AB89E), ["W"] = hex(0xD8FFF6) },
  },
})

print("Poketopia Battle HUD sprites generated successfully (52 PNGs).")
