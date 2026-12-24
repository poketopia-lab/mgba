-- Poketopia Stadium Data Lab UI Sprite Generator (Aseprite CLI Lua script)
--
-- Generates editable .aseprite source files and runtime RGBA PNG assets for
-- the 720x480 Stadium-style HPT3 (Status Editor) & HPT4 (Move Editor) overlays,
-- sharing the exact PR #35 Scheme C visual language (White/Ice + Jet Obsidian +
-- Poketopia Emerald #1E9E76 + Gold #F6C038 + Stadium Crimson #E62845).
--
-- Usage (Windows Aseprite CLI):
--   aseprite.exe -b --script-param out_src=<dir> --script-param out_png=<dir> --script gen_editor_sprites.lua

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

local function drawLine(img, x0, y0, x1, y1, col)
  local dx = math.abs(x1 - x0)
  local dy = math.abs(y1 - y0)
  local steps = math.max(dx, dy, 1)
  for i = 0, steps do
    local t = i / steps
    local px = math.floor(x0 + (x1 - x0) * t + 0.5)
    local py = math.floor(y0 + (y1 - y0) * t + 0.5)
    put(img, px, py, col)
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

local function saveSprite(spr, nameBase)
  spr:saveAs(sep(outSrc, nameBase .. ".aseprite"))
  spr:saveCopyAs(sep(outPng, nameBase .. ".png"))
  spr:close()
end

-- =========================================================================
-- 1. Editor Top Header Bar (720x42) & Footer Strip (720x26)
-- =========================================================================
do
  local spr = Sprite(720, 42, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 41 do
    local t = py / 41.0
    local rowCol = mixColor(hex(0x212836), hex(0x11151E), t)
    for px = 0, 719 do
      local col = rowCol
      local diag = px + py * 2
      if diag % 36 >= 30 and diag % 36 <= 33 then
        col = mixColor(col, hex(0x323D52), 0.45)
      end
      -- Left subtle emerald energy wash behind title emblem
      if px < 180 then
        local e = (1.0 - px / 180.0) * 0.22
        col = mixColor(col, hex(0x1E9E76), e)
      end
      put(img, px, py, col)
    end
  end
  -- Left slanted emerald accent pillar
  for py = 0, 38 do
    local w = 7 - math.floor(py / 10)
    for px = 0, w do
      put(img, px, py, (px == w) and hex(0x4AD4A6) or hex(0x1E9E76))
    end
  end
  -- Metallic rim lines + Poketopia emerald/gold stadium stripe
  fillRect(img, 0, 0, 720, 1, hex(0x404D66))
  fillRect(img, 0, 38, 720, 1, hex(0x0B0E14))
  fillRect(img, 0, 39, 480, 2, hex(0x1E9E76))
  fillRect(img, 480, 39, 14, 2, hex(0xF6C038))
  fillRect(img, 494, 39, 226, 2, hex(0x2E8A70))
  fillRect(img, 0, 41, 720, 1, hex(0x0B0E14))
  saveSprite(spr, "editor_header_bg")
end

do
  local spr = Sprite(720, 26, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 25 do
    local t = py / 25.0
    local rowCol = mixColor(hex(0x1B212D), hex(0x10141C), t)
    for px = 0, 719 do
      local col = rowCol
      local diag = px + py * 2
      if diag % 40 >= 35 and diag % 40 <= 37 then
        col = mixColor(col, hex(0x2A3447), 0.40)
      end
      put(img, px, py, col)
    end
  end
  fillRect(img, 0, 0, 720, 1, hex(0x0B0E14))
  fillRect(img, 0, 1, 520, 1, hex(0x1E9E76))
  fillRect(img, 520, 1, 16, 1, hex(0xF6C038))
  fillRect(img, 536, 1, 184, 1, hex(0x3B465C))
  saveSprite(spr, "editor_footer_bg")
end

-- =========================================================================
-- 2. Main Stadium Chassis Panels: Left Summary Card (296x398) &
--    Right Editor Panel (402x366) with chamfered corners & metallic bevels
-- =========================================================================
local function makeChassisCard(w, h, chamferTL, chamferBR, topStripeCol, nameBase)
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image

  local cShadow = hex(0x070A10, 130)
  local cObsid  = hex(0x161A22, 255)
  local cBevel  = hex(0x364154, 255)
  local cWhite  = hex(0xFFFFFF, 255)
  local cIce    = hex(0xF2F6FA, 255)
  local cShade  = hex(0xE3EAF2, 255)
  local cStripe = hex(0xEAF0F6, 255)
  local cGold   = hex(0xF6C038, 255)

  local function rowSpan(py, pad)
    local lx = pad
    local rx = w - 3 - pad
    if py < chamferTL + pad then
      local cut = (chamferTL + pad) - py
      lx = math.max(lx, cut)
    end
    local distBot = (h - 3) - py
    if distBot < chamferBR + pad then
      local cut = (chamferBR + pad) - distBot
      rx = math.min(rx, (w - 3) - cut)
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

  -- Outer jet-obsidian chassis
  for py = 0, h - 3 do
    local lx, rx = rowSpan(py, 0)
    for px = lx, rx do
      put(img, px, py, cObsid)
    end
  end

  -- 1px metallic inner rim
  for py = 1, h - 4 do
    local lx, rx = rowSpan(py, 1)
    for px = lx, rx do
      if py == 1 or py == h - 4 or px == lx or px == rx then
        put(img, px, py, cBevel)
      end
    end
  end

  -- Crisp white/ice interior with subtle vertical gradient and speed-stripes
  for py = 2, h - 5 do
    local lx, rx = rowSpan(py, 2)
    local t = (py - 2) / math.max(1, h - 7)
    local baseCol = mixColor(cWhite, cIce, t)
    if py >= h - 9 then
      baseCol = mixColor(baseCol, cShade, 0.7)
    end
    for px = lx, rx do
      local col = baseCol
      local diag = px + py
      if diag % 34 >= 28 and diag % 34 <= 31 and py < 95 then
        col = cStripe
      end
      if py == 2 then
        col = cWhite
      end
      put(img, px, py, col)
    end
  end

  -- Top stadium accent bar (3px emerald + gold notch)
  for py = 2, 4 do
    local lx, rx = rowSpan(py, 2)
    for px = lx, rx do
      local col = topStripeCol
      if px >= rx - 22 and px <= rx - 8 then
        col = cGold
      end
      put(img, px, py, col)
    end
  end

  -- Bottom obsidian lip
  for py = h - 6, h - 4 do
    local lx, rx = rowSpan(py, 1)
    for px = lx, rx do
      put(img, px, py, (py == h - 6) and cBevel or cObsid)
    end
  end

  saveSprite(spr, nameBase)
end

makeChassisCard(296, 398, 10, 10, hex(0x1E9E76), "editor_left_card")
makeChassisCard(402, 366, 0,  10, hex(0x1E9E76), "editor_right_panel")

-- =========================================================================
-- 3. Dark-Glass Hexagonal Stat Radar Backdrop (152x152)
--    Outer radius R=66, centered at (76, 76), top vertex = HP
-- =========================================================================
do
  local w, h = 152, 152
  local cx, cy = 76.0, 76.0
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image

  -- Helper: point-in-regular-hexagon test (vertex-up orientation)
  -- For a vertex-up regular hexagon of circumradius R:
  --   |dx| <= R * sqrt(3)/2
  --   |dx| * sqrt(3)/2 + |dy| * 0.5 <= R * sqrt(3)/2  =>  |dx|*0.8660254 + |dy|*0.5 <= R*0.8660254
  -- Wait: simpler normalized hex radius metric:
  --   hDist(dx, dy) = max(|dx| / 0.8660254, (|dx| * 0.5 / 0.8660254 + |dy|)) -- let's check:
  --   At (0, -R): max(0, R) = R.
  --   At (R*sqrt(3)/2, -R/2): max(R, R/2 + R/2) = R. EXACT!
  local SQRT3_2 = 0.8660254037844386
  local function hexNorm(dx, dy)
    local ax = math.abs(dx)
    local ay = math.abs(dy)
    local a = ax / SQRT3_2
    local b = (ax * 0.5) / SQRT3_2 + ay
    return math.max(a, b)
  end

  local cRimOut  = hex(0x161A22, 255)
  local cRimMid  = hex(0x1E9E76, 255)
  local cRimHi   = hex(0x4AD4A6, 255)
  local cBgTop   = hex(0x1D2534, 245)
  local cBgBot   = hex(0x121722, 248)
  local cRing    = hex(0x36465E, 210)
  local cRing50  = hex(0x2B7A63, 210)
  local cSpoke   = hex(0x2D3B50, 190)
  local cStud    = hex(0xF6C038, 255)

  local R = 66.0
  for py = 0, h - 1 do
    for px = 0, w - 1 do
      local dx = (px + 0.5) - cx
      local dy = (py + 0.5) - cy
      local hr = hexNorm(dx, dy)
      if hr <= R + 3.8 then
        if hr > R + 1.6 then
          put(img, px, py, cRimOut)
        elseif hr > R - 0.6 then
          put(img, px, py, (dy < 0) and cRimHi or cRimMid)
        else
          local t = (py - (cy - R)) / (2.0 * R)
          t = math.max(0.0, math.min(1.0, t))
          local col = mixColor(cBgTop, cBgBot, t)
          -- Subtle inner diagonal radar sheen
          if ((px + py) % 18 == 0) then
            col = mixColor(col, hex(0x2B384F, 245), 0.35)
          end
          -- Concentric rings at 25%, 50%, 75%
          local f = hr / R
          if math.abs(f - 0.50) < 0.017 then
            col = cRing50
          elseif math.abs(f - 0.25) < 0.014 or math.abs(f - 0.75) < 0.014 then
            col = cRing
          end
          put(img, px, py, col)
        end
      end
    end
  end

  -- 6 radial spokes from center to each vertex + gold corner micro-studs
  for k = 0, 5 do
    local ang = -math.pi / 2.0 + k * (math.pi / 3.0)
    local vx = math.floor(cx + R * math.cos(ang) + 0.5)
    local vy = math.floor(cy + R * math.sin(ang) + 0.5)
    drawLine(img, math.floor(cx), math.floor(cy), vx, vy, cSpoke)
    -- Small metallic vertex stud right on outer rim
    fillRect(img, vx - 1, vy - 1, 3, 3, cRimOut)
    put(img, vx, vy, cStud)
  end
  -- Center crosshair dot
  fillRect(img, 75, 75, 3, 3, hex(0x4AD4A6, 220))

  saveSprite(spr, "radar_hex_bg")
end

-- =========================================================================
-- 4. Slanted Stadium Tabs: 4-tab (98x28) & 3-tab Category (130x28)
-- =========================================================================
local function makeTabPair(w, h, sheetName, idleName, activeName)
  local sheet = Sprite(w, h, ColorMode.RGB)
  local slant = 7

  local function drawTab(active)
    local spr = Sprite(w, h, ColorMode.RGB)
    local img = spr.cels[1].image
    local cOut   = hex(0x11151E)
    local cTop   = active and hex(0xFFE07A) or hex(0x293244)
    local cBot   = active and hex(0xE8A71A) or hex(0x181E29)
    local cHi    = active and hex(0xFFF5C4) or hex(0x44526B)
    local cTrim  = active and hex(0xF06824) or hex(0x1E9E76)

    for py = 0, h - 1 do
      local t = py / math.max(1, h - 1)
      local lx = math.floor(slant * (1.0 - t) + 0.5)
      local rx = w - 1 - math.floor(slant * t + 0.5)
      for px = lx, rx do
        local onBorder = (py == 0 or py == h - 1 or px == lx or px == rx)
        if onBorder then
          put(img, px, py, cOut)
        elseif py == 1 then
          put(img, px, py, cHi)
        elseif py >= h - 3 then
          put(img, px, py, cTrim)
        else
          local col = mixColor(cTop, cBot, (py - 1) / math.max(1, h - 4))
          put(img, px, py, col)
        end
      end
    end
    return spr
  end

  local sprIdle = drawTab(false)
  sprIdle:saveCopyAs(sep(outPng, idleName .. ".png"))
  sheet.cels[1].image:drawImage(sprIdle.cels[1].image, Point(0, 0))
  sprIdle:close()

  local sprAct = drawTab(true)
  sprAct:saveCopyAs(sep(outPng, activeName .. ".png"))
  sheet:newEmptyFrame()
  sheet:newCel(sheet.layers[1], 2, sprAct.cels[1].image:clone(), Point(0, 0))
  sprAct:close()

  sheet:saveAs(sep(outSrc, sheetName .. ".aseprite"))
  sheet:close()
end

makeTabPair(98, 28, "editor_tabs", "editor_tab_idle", "editor_tab_active")
makeTabPair(130, 28, "editor_cat_tabs", "editor_tab_cat_idle", "editor_tab_cat_active")

-- =========================================================================
-- 5. SwSh-style Slanted Active Move Slot Cards for HPT4 (274x62: normal/focus)
-- =========================================================================
local function makeMoveSlotCard(focused, nameBase, sheet, frameIdx)
  local w, h = 274, 62
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local cOut = focused and hex(0xF06824, 255) or hex(0x161A22, 255)
  local cIn  = focused and hex(0xF6C038, 255) or hex(0xFFFFFF, 195)
  local cHi  = hex(0xFFFFFF, focused and 170 or 120)
  local cSh  = hex(0x0B0E14, 95)

  local function cornerInset(py)
    local d = math.min(py, h - 1 - py)
    if d == 0 then return 7
    elseif d == 1 then return 4
    elseif d == 2 then return 2
    elseif d == 3 then return 1
    else return 0 end
  end

  local bw = focused and 3 or 2
  for py = 0, h - 1 do
    local ins = cornerInset(py)
    local lx, rx = ins, w - 1 - ins
    for px = lx, rx do
      local onOuter = (py < bw or py >= h - bw or px < lx + bw or px > rx - bw)
      if onOuter then
        put(img, px, py, cOut)
      elseif py == bw then
        put(img, px, py, cHi)
      elseif py == h - bw - 1 then
        put(img, px, py, cSh)
      end
      -- Diagonal `/` zone cut at ~74% width (top x=204 -> bottom x=188)
      local slashX = 204 - math.floor((py * 16) / (h - 1) + 0.5)
      if not onOuter and (px == slashX or px == slashX + 1) then
        put(img, px, py, (px == slashX) and cIn or hex(0x161A22, 225))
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
  local slotSheet = Sprite(274, 62, ColorMode.RGB)
  makeMoveSlotCard(false, "move_slot_card", slotSheet, 1)
  makeMoveSlotCard(true,  "move_slot_focus", slotSheet, 2)
  slotSheet:saveAs(sep(outSrc, "move_slot_cards.aseprite"))
  slotSheet:close()
end

-- =========================================================================
-- 6. Beveled Stadium Stat Meter Tracks (136x14 & 268x12) with 25/50/75 ticks
-- =========================================================================
local function makeBarTrack(w, h, nameBase)
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local cOut  = hex(0x161A22)
  local cInT  = hex(0x1C2330)
  local cInB  = hex(0x283244)
  local cTick = hex(0x47566E, 180)
  local cRim  = hex(0x52627C)

  for py = 0, h - 1 do
    local d = math.min(py, h - 1 - py)
    local ins = (d == 0) and 2 or ((d == 1) and 1 or 0)
    for px = ins, w - 1 - ins do
      if py == 0 or py == h - 1 or px == ins or px == w - 1 - ins then
        put(img, px, py, cOut)
      elseif py == h - 2 then
        put(img, px, py, cRim)
      else
        local t = py / math.max(1, h - 1)
        put(img, px, py, mixColor(cInT, cInB, t))
      end
    end
  end
  -- Subtle 25%, 50%, 75% tick dividers inside track
  for _, frac in ipairs({ 0.25, 0.50, 0.75 }) do
    local tx = math.floor(2 + (w - 4) * frac + 0.5)
    for py = 2, h - 3 do
      put(img, tx, py, cTick)
    end
  end
  saveSprite(spr, nameBase)
end

makeBarTrack(136, 14, "stat_bar_frame")
makeBarTrack(268, 12, "total_bar_frame")

-- =========================================================================
-- 7. Tab Icons — 4 crisp 14x14 icons (EV / IV-Lv / Traits / Gimmick)
-- =========================================================================
do
  local tabIcons = {
    {
      name = "tab_icon_ev",
      rows = {
        ".........###..",
        "........####..",
        ".......#####..",
        ".........###..",
        "....###..###..",
        "....###..###..",
        "....###..###..",
        ".##.###..###..",
        ".##.###..###..",
        ".##.###..###..",
        ".##.###..###..",
        "##############",
        "##############",
        "..............",
      },
      cmap = { ["#"] = hex(0xFFFFFF) },
    },
    {
      name = "tab_icon_iv",
      rows = {
        "......##......",
        ".....####.....",
        "....##WW##....",
        "...##WWWW##...",
        "..##WW##WW##..",
        ".##WW####WW##.",
        "##WW######WW##",
        "##WW######WW##",
        ".##WW####WW##.",
        "..##WW##WW##..",
        "...##WWWW##...",
        "....##WW##....",
        ".....####.....",
        "......##......",
      },
      cmap = { ["#"] = hex(0x6BE8FF), ["W"] = hex(0xFFFFFF) },
    },
    {
      name = "tab_icon_traits",
      rows = {
        "......##......",
        "......##......",
        ".....####.....",
        "....######....",
        "..##########..",
        "##############",
        "..##########..",
        "....######....",
        ".....####.....",
        "......##...#..",
        "......##..###.",
        "..........###.",
        "...........#..",
        "..............",
      },
      cmap = { ["#"] = hex(0xFFFFFF) },
    },
    {
      name = "tab_icon_gimmick",
      rows = {
        "......##......",
        "....######....",
        "...##WWWW##...",
        "..##W####W##..",
        ".##W##WW##W##.",
        "##W##WWWW##W##",
        "##W##WWWW##W##",
        ".##W##WW##W##.",
        "..##W####W##..",
        "...##WWWW##...",
        "....######....",
        "......##......",
        "..............",
        "..............",
      },
      cmap = { ["#"] = hex(0xFF7098), ["W"] = hex(0xFFFFFF) },
    },
  }

  local sheet = Sprite(14, 14, ColorMode.RGB)
  for idx, def in ipairs(tabIcons) do
    local spr = Sprite(14, 14, ColorMode.RGB)
    local img = spr.cels[1].image
    -- 1px dark shadow underneath for readability on both Gold active & Obsidian idle tabs
    local shMap = {}
    for k, _ in pairs(def.cmap) do shMap[k] = hex(0x161A22, 220) end
    drawBitmap(img, 0, 1, def.rows, shMap)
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
  sheet:saveAs(sep(outSrc, "editor_tab_icons.aseprite"))
  sheet:close()
end

-- =========================================================================
-- 8. Utility Micro-Icons (14x14): Lock, Shiny Star, Friendship Heart,
--    Gender Male Badge, Gender Female Badge
-- =========================================================================
do
  local miscIcons = {
    {
      name = "icon_lock",
      rows = {
        "....######....",
        "...##OOOO##...",
        "..##O....O##..",
        "..##O....O##..",
        "..##O....O##..",
        ".############.",
        ".#GGGGGGGGGG#.",
        ".#GGGG##GGGG#.",
        ".#GGG####GGG#.",
        ".#GGGG##GGGG#.",
        ".#GGGG##GGGG#.",
        ".#DDDDDDDDDD#.",
        ".############.",
        "..............",
      },
      cmap = {
        ["#"] = hex(0x161A22),
        ["O"] = hex(0xCBD5E1),
        ["G"] = hex(0xF6C038),
        ["D"] = hex(0xC98A12),
      },
    },
    {
      name = "icon_shiny",
      rows = {
        "......##......",
        "......##......",
        ".....#WW#.....",
        "....#WWWW#....",
        "...#WWYYWW#...",
        ".##WWYYYYWW##.",
        "##WWYYYYYYWW##",
        ".##WWYYYYWW##.",
        "...#WWYYWW#...",
        "....#WWWW#....",
        ".....#WW#.....",
        "......##......",
        "......##......",
        "..............",
      },
      cmap = {
        ["#"] = hex(0x161A22),
        ["Y"] = hex(0xF6C038),
        ["W"] = hex(0xFFF6C2),
      },
    },
    {
      name = "icon_heart",
      rows = {
        "..............",
        "..###....###..",
        ".#RRR#..#RRR#.",
        "#RWWWR##RRRRR#",
        "#RWWRRRRRRRRR#",
        "#RRRRRRRRRRRR#",
        "#RRRRRRRRRRDD#",
        ".#RRRRRRRRDD#.",
        "..#RRRRRRDD#..",
        "...#RRRRDD#...",
        "....#RRDD#....",
        ".....#DD#.....",
        "......##......",
        "..............",
      },
      cmap = {
        ["#"] = hex(0x161A22),
        ["R"] = hex(0xF43F6E),
        ["W"] = hex(0xFFC2D4),
        ["D"] = hex(0xBE184B),
      },
    },
    {
      name = "icon_gender_m",
      rows = {
        "....######....",
        "..##BBBBBB##..",
        ".#BBBBBBBBBB#.",
        ".#BBBBBBWWWW#.",
        "#BBBBBBBBWWWB#",
        "#BBBBBBBWWBWB#",
        "#BBBWWWWBWWBB#",
        "#BBWBBBBWBBBB#",
        "#BBWBBBBWBBBB#",
        "#BBWBBBBWBBBB#",
        ".#BBWWWWBBBB#.",
        ".#BBBBBBBBBB#.",
        "..##BBBBBB##..",
        "....######....",
      },
      cmap = {
        ["#"] = hex(0x161A22),
        ["B"] = hex(0x2F7CF6),
        ["W"] = hex(0xFFFFFF),
      },
    },
    {
      name = "icon_gender_f",
      rows = {
        "....######....",
        "..##RRRRRR##..",
        ".#RRRWWWWWRR#.",
        ".#RRWWBBBBWWR#",
        "#RRRWRRRRRWRR#",
        "#RRRWRRRRRWRR#",
        "#RRRRWWWWWRRR#",
        "#RRRRRRWRRRRR#",
        "#RRRRWWWWWRRR#",
        "#RRRRRRWRRRRR#",
        ".#RRRRRWRRRR#.",
        ".#RRRRRRRRRR#.",
        "..##RRRRRR##..",
        "....######....",
      },
      cmap = {
        ["#"] = hex(0x161A22),
        ["R"] = hex(0xE84C78),
        ["B"] = hex(0xE84C78),
        ["W"] = hex(0xFFFFFF),
      },
    },
  }

  local sheet = Sprite(14, 14, ColorMode.RGB)
  for idx, def in ipairs(miscIcons) do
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
  sheet:saveAs(sep(outSrc, "editor_misc_icons.aseprite"))
  sheet:close()
end

-- =========================================================================
-- 9. Compact Circular Type Icons — 20 types (18x18, ROM enum Type 1..20)
--    Pixel-crisp 1x badges for dense HPT3 summary & HPT4 24px candidate rows
-- =========================================================================
local typeSpecs = {
  [1]  = 0x929482, -- normal
  [2]  = 0xCC3329, -- fighting
  [3]  = 0x6B96E8, -- flying
  [4]  = 0xA242B0, -- poison
  [5]  = 0xD1963E, -- ground
  [6]  = 0xB09C44, -- rock
  [7]  = 0x8CB020, -- bug
  [8]  = 0x6A4E9E, -- ghost
  [9]  = 0x69889E, -- steel
  [10] = 0x45736E, -- mystery
  [11] = 0xE85A24, -- fire
  [12] = 0x2F85E8, -- water
  [13] = 0x42AD44, -- grass
  [14] = 0xE2AE12, -- electric
  [15] = 0xE8467A, -- psychic
  [16] = 0x42C2D4, -- ice
  [17] = 0x5248E0, -- dragon
  [18] = 0x4B3D38, -- dark
  [19] = 0xE26EB0, -- fairy
  [20] = 0x3596A8, -- stellar
}

-- 10x10 crisp white silhouettes centered inside 18x18 disc at (+4, +4)
local typeSmGlyphs = {
  [1] = { -- Normal
    "..######..",
    ".##....##.",
    "##..##..##",
    "##.####.##",
    "##.####.##",
    "##.####.##",
    "##.####.##",
    "##..##..##",
    ".##....##.",
    "..######..",
  },
  [2] = { -- Fighting
    "..........",
    ".##.##.#..",
    ".########.",
    "#########.",
    "##########",
    "##########",
    ".########.",
    "..######..",
    "..######..",
    "...####...",
  },
  [3] = { -- Flying
    "......###.",
    "....#####.",
    "..#######.",
    ".#######..",
    "########..",
    "#########.",
    ".######...",
    "..######..",
    "...####...",
    "..........",
  },
  [4] = { -- Poison
    "...####...",
    "..######..",
    "..##..##..",
    "...####...",
    ".##.##.##.",
    "##......##",
    "##.####.##",
    ".#.####.#.",
    "..######..",
    "...####...",
  },
  [5] = { -- Ground
    "....##....",
    "...####...",
    "..######..",
    ".########.",
    "####..####",
    "##########",
    "..........",
    ".########.",
    "##########",
    "..........",
  },
  [6] = { -- Rock
    "..#####...",
    ".#######..",
    ".######.#.",
    "..####.###",
    ".###..####",
    "#####.###.",
    "#####..#..",
    ".####.###.",
    "..##.####.",
    "..........",
  },
  [7] = { -- Bug
    ".#......#.",
    "..######..",
    ".########.",
    "#..####..#",
    ".###..###.",
    ".###..###.",
    ".###..###.",
    "..##..##..",
    "..##..##..",
    "..........",
  },
  [8] = { -- Ghost
    "..######..",
    ".########.",
    "##########",
    "##..##..##",
    "##########",
    "##########",
    "##..##..##",
    ".##....##.",
    "..######..",
    "..........",
  },
  [9] = { -- Steel
    "..######..",
    ".########.",
    "###....###",
    "##......##",
    "##......##",
    "##......##",
    "##......##",
    "###....###",
    ".########.",
    "..######..",
  },
  [10] = { -- ???
    "..######..",
    ".##....##.",
    ".......##.",
    ".....###..",
    "....###...",
    "....##....",
    "..........",
    "....##....",
    "....##....",
    "..........",
  },
  [11] = { -- Fire
    "....##....",
    "...####...",
    "..#####.#.",
    ".#########",
    "##########",
    "###..#####",
    "###..#####",
    ".###.####.",
    "..######..",
    "...####...",
  },
  [12] = { -- Water
    "....##....",
    "...####...",
    "..######..",
    ".########.",
    "##########",
    "##########",
    "##.#######",
    "###.#####.",
    ".#######..",
    "..#####...",
  },
  [13] = { -- Grass
    "......###.",
    "....#####.",
    "..#######.",
    ".#####.##.",
    "####..###.",
    "###..###..",
    "##..###...",
    ".#####....",
    ".##.......",
    "#.........",
  },
  [14] = { -- Electric
    "....####..",
    "...####...",
    "..####....",
    ".########.",
    ".########.",
    "....####..",
    "...####...",
    "..####....",
    "..###.....",
    "..#.......",
  },
  [15] = { -- Psychic
    "..######..",
    ".##....##.",
    "##.####.##",
    "#.######.#",
    "#.##..##.#",
    "#.##..##.#",
    "#.######.#",
    "##.####.##",
    ".##....##.",
    "..######..",
  },
  [16] = { -- Ice
    "....##....",
    "..######..",
    ".#..##..#.",
    ".########.",
    "##########",
    "##########",
    ".########.",
    ".#..##..#.",
    "..######..",
    "....##....",
  },
  [17] = { -- Dragon
    ".#....#...",
    "###..###..",
    "########..",
    ".###..###.",
    "####..###.",
    "###...###.",
    ".###..##..",
    "..####....",
    "...#####..",
    "..........",
  },
  [18] = { -- Dark
    "...#####..",
    ".#######..",
    ".####.....",
    "###.......",
    "###.......",
    "###.......",
    "###.......",
    ".####.....",
    ".#######..",
    "...#####..",
  },
  [19] = { -- Fairy
    "....##....",
    ".#..##..#.",
    "...####...",
    "..######..",
    "##########",
    "##########",
    "..######..",
    "...####...",
    ".#..##..#.",
    "....##....",
  },
  [20] = { -- Stellar
    "....##....",
    ".#.####.#.",
    "..######..",
    ".###..###.",
    "####..####",
    "####..####",
    ".###..###.",
    "..######..",
    ".#.####.#.",
    "....##....",
  },
}

do
  local smSheet = Sprite(18, 18, ColorMode.RGB)
  for t = 1, 20 do
    local baseCol = hex(typeSpecs[t], 255)
    local hiCol   = mixColor(baseCol, hex(0xFFFFFF), 0.28)
    local loCol   = mixColor(baseCol, hex(0x10141C), 0.28)
    local rimOut  = hex(0x161A22)
    local rimIn   = hex(0xFFFFFF)
    local shCol   = mixColor(baseCol, hex(0x0B0E14), 0.45)

    local spr = Sprite(18, 18, ColorMode.RGB)
    local img = spr.cels[1].image
    local cx, cy = 9.0, 9.0

    for py = 0, 17 do
      for px = 0, 17 do
        local dx = (px + 0.5) - cx
        local dy = (py + 0.5) - cy
        local d = math.sqrt(dx * dx + dy * dy)
        if d <= 8.8 then
          if d > 7.7 then
            put(img, px, py, rimOut)
          elseif d > 6.8 then
            if t == 20 then
              local ang = (math.atan(dy, dx) + math.pi) / (2 * math.pi)
              local pal = { 0xFF5E78, 0xF6C038, 0x4AD4A6, 0x4EC4FF, 0xB878FF, 0xFF5E78 }
              local idx = math.floor(ang * 5) + 1
              local frac = (ang * 5) - math.floor(ang * 5)
              put(img, px, py, mixColor(hex(pal[idx]), hex(pal[idx + 1]), frac))
            else
              put(img, px, py, rimIn)
            end
          else
            local col = baseCol
            if dy < -1.5 then col = hiCol
            elseif dy > 3.5 then col = loCol end
            put(img, px, py, col)
          end
        end
      end
    end

    local g = typeSmGlyphs[t]
    drawBitmap(img, 4, 5, g, { ["#"] = shCol })
    drawBitmap(img, 4, 4, g, { ["#"] = hex(0xFFFFFF) })

    spr:saveCopyAs(sep(outPng, string.format("type_sm_%02d.png", t)))
    if t == 1 then
      smSheet.cels[1].image:drawImage(img, Point(0, 0))
    else
      smSheet:newEmptyFrame()
      smSheet:newCel(smSheet.layers[1], t, img:clone(), Point(0, 0))
    end
    spr:close()
  end
  smSheet:saveAs(sep(outSrc, "type_icons_sm.aseprite"))
  smSheet:close()
end
