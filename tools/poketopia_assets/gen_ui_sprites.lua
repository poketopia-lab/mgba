-- Poketopia HPT8 Stadium UI Sprite Generator (Aseprite CLI Lua script)
--
-- Generates editable .aseprite source files and runtime RGBA PNG assets for
-- the 720x480 Stadium-style HPT8 Battle HUD (Scheme C: White / Obsidian /
-- Stadium Crimson / Poketopia Emerald / Gold).
--
-- Usage (Windows Aseprite CLI):
--   aseprite.exe -b --script-param out_src=<dir> --script-param out_png=<dir> --script gen_ui_sprites.lua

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
  return Color{ r = math.floor(r + 0.5), g = math.floor(g + 0.5), b = math.floor(b + 0.5), a = math.floor((a or 255) + 0.5) }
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

local function fillCircle(img, cx, cy, r, col)
  local r2 = r * r
  for py = math.floor(cy - r - 1), math.ceil(cy + r + 1) do
    for px = math.floor(cx - r - 1), math.ceil(cx + r + 1) do
      local dx = (px + 0.5) - cx
      local dy = (py + 0.5) - cy
      if dx * dx + dy * dy <= r2 then
        put(img, px, py, col)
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
-- 1. Stadium HD Healthbar Plates (4 variants: Player/Opp x Single/Double)
--    Scheme C: Pure White/Ice (#FFFFFF/#F3F6F9) + Jet Obsidian (#161A22)
--              + Stadium Crimson (#E62845) / Poketopia Emerald (#1E9E76)
-- =========================================================================
local function makeHealthbarPlate(w, h, isOpp, nameBase)
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local slant = (h >= 52) and 12 or 10

  local cShadow  = hex(0x0B0E14, 145)
  local cObsid   = hex(0x161A22, 255)
  local cBevelD  = hex(0x2A3242, 255)
  local cWhite   = hex(0xFFFFFF, 255)
  local cIce     = hex(0xF1F5F9, 255)
  local cShade   = hex(0xE2E8F0, 255)
  local cStripe  = hex(0xE8EEF5, 255)
  local cAccent  = isOpp and hex(0xE62845, 255) or hex(0x1E9E76, 255)
  local cAccentD = isOpp and hex(0x9E162B, 255) or hex(0x116349, 255)
  local cAccentH = isOpp and hex(0xFF5E78, 255) or hex(0x4AD4A6, 255)
  local cGold    = hex(0xF6C038, 255)

  local function rowSpan(py, pad)
    local t = py / math.max(1, h - 1)
    local lx, rx
    if isOpp then
      -- Flat left edge, slanted right edge (top wider than bottom: `/` shape)
      lx = pad
      rx = (w - 3 - pad) - math.floor(slant * t + 0.5)
    else
      -- Slanted left edge (top indented, bottom wider: `/` shape), flat right edge
      lx = pad + math.floor(slant * (1.0 - t) + 0.5)
      rx = (w - 3 - pad)
    end
    return lx, rx
  end

  -- Soft pixel drop shadow (+2, +2)
  for py = 0, h - 3 do
    local lx, rx = rowSpan(py, 0)
    for px = lx + 2, rx + 2 do
      put(img, px, py + 2, cShadow)
    end
  end

  -- Outer jet-black metallic stadium chassis
  for py = 0, h - 3 do
    local lx, rx = rowSpan(py, 0)
    for px = lx, rx do
      put(img, px, py, cObsid)
    end
  end

  -- Inner crisp white/ice plate body with subtle gradient & diagonal stadium speed-line
  for py = 2, h - 5 do
    local lx, rx = rowSpan(py, 2)
    local t = (py - 2) / math.max(1, h - 7)
    local baseCol = mixColor(cWhite, cIce, t)
    if py >= h - 7 then
      baseCol = cShade
    end
    for px = lx, rx do
      local col = baseCol
      -- Subtle diagonal metallic speed-lines in upper-mid right/left corner
      local diag = px + py
      if (isOpp and (diag % 28 >= 22 and diag % 28 <= 25) and px > rx - 62)
      or ((not isOpp) and (diag % 28 >= 22 and diag % 28 <= 25) and px < lx + 62) then
        col = cStripe
      end
      -- Top bright specular rim
      if py == 2 then
        col = cWhite
      elseif py == 3 then
        col = mixColor(cWhite, baseCol, 0.4)
      end
      put(img, px, py, col)
    end
  end

  -- Bold 7px faction accent bar on flat outer edge + diagonal notch trim
  for py = 2, h - 5 do
    local lx, rx = rowSpan(py, 2)
    local t = (py - 2) / math.max(1, h - 7)
    local barCol = (t < 0.18) and cAccentH or ((t > 0.82) and cAccentD or cAccent)
    if isOpp then
      for px = lx, lx + 6 do put(img, px, py, barCol) end
      put(img, lx + 7, py, cObsid)
      -- Thin accent glint along slanted inner edge
      put(img, rx - 1, py, cAccent)
      put(img, rx, py, cObsid)
    else
      for px = rx - 6, rx do put(img, px, py, barCol) end
      put(img, rx - 7, py, cObsid)
      put(img, lx + 1, py, cAccent)
      put(img, lx, py, cObsid)
    end
  end

  -- Bottom obsidian metallic lip (stadium base bar)
  for py = h - 5, h - 4 do
    local lx, rx = rowSpan(py, 1)
    for px = lx, rx do
      put(img, px, py, (py == h - 5) and cBevelD or cObsid)
    end
  end

  -- Corner gold micro-notch accent (Champions/PBR stadium polish)
  if isOpp then
    local lx, _ = rowSpan(2, 2)
    fillRect(img, lx, 2, 7, 2, cGold)
  else
    local _, rx = rowSpan(2, 2)
    fillRect(img, rx - 6, 2, 7, 2, cGold)
  end

  saveSprite(spr, nameBase)
end

makeHealthbarPlate(294, 56, false, "hp_plate_player_single")
makeHealthbarPlate(294, 56, true,  "hp_plate_opp_single")
makeHealthbarPlate(290, 48, false, "hp_plate_player_double")
makeHealthbarPlate(290, 48, true,  "hp_plate_opp_double")

-- =========================================================================
-- 2. Circular Type Icons — 20 types (26x26, ROM enum Type 1..20)
--    Type-colored circle + crisp white silhouette + bright metallic rim badge
-- =========================================================================
local typeSpecs = {
  [1]  = { hex = 0x929482, name = "normal" },
  [2]  = { hex = 0xCC3329, name = "fighting" },
  [3]  = { hex = 0x6B96E8, name = "flying" },
  [4]  = { hex = 0xA242B0, name = "poison" },
  [5]  = { hex = 0xD1963E, name = "ground" },
  [6]  = { hex = 0xB09C44, name = "rock" },
  [7]  = { hex = 0x8CB020, name = "bug" },
  [8]  = { hex = 0x6A4E9E, name = "ghost" },
  [9]  = { hex = 0x69889E, name = "steel" },
  [10] = { hex = 0x45736E, name = "mystery" },
  [11] = { hex = 0xE85A24, name = "fire" },
  [12] = { hex = 0x2F85E8, name = "water" },
  [13] = { hex = 0x42AD44, name = "grass" },
  [14] = { hex = 0xE2AE12, name = "electric" },
  [15] = { hex = 0xE8467A, name = "psychic" },
  [16] = { hex = 0x42C2D4, name = "ice" },
  [17] = { hex = 0x5248E0, name = "dragon" },
  [18] = { hex = 0x4B3D38, name = "dark" },
  [19] = { hex = 0xE26EB0, name = "fairy" },
  [20] = { hex = 0x3596A8, name = "stellar" },
}

-- 14x14 crisp white silhouettes (centered inside 26x26 badge at offset +6, +6)
local typeGlyphs = {
  -- 1 Normal: concentric geometric ring + center dot
  [1] = {
    "....######....",
    "..##########..",
    ".####....####.",
    ".###......###.",
    "###..####..###",
    "###.######.###",
    "###.######.###",
    "###.######.###",
    "###.######.###",
    "###..####..###",
    ".###......###.",
    ".####....####.",
    "..##########..",
    "....######....",
  },
  -- 2 Fighting: clenched fist
  [2] = {
    "..............",
    "..##.##.##....",
    ".##########...",
    ".##########.#.",
    ".###########..",
    ".############.",
    ".############.",
    "..###########.",
    "..##########..",
    "...########...",
    "...########...",
    "...########...",
    "....######....",
    "..............",
  },
  -- 3 Flying: swept wing
  [3] = {
    ".........####.",
    "......#######.",
    "....#########.",
    "..##########..",
    ".##########...",
    "#########.....",
    "############..",
    "##########....",
    ".#######......",
    "..#########...",
    "...#######....",
    "....#####.....",
    ".....###......",
    "..............",
  },
  -- 4 Poison: bubbling toxic cluster
  [4] = {
    ".....####.....",
    "....######....",
    "....##..##....",
    "....######....",
    "..#..####..#..",
    ".###......###.",
    ".###.####.###.",
    "..#.######.#..",
    "....######....",
    ".###.####.###.",
    "####......####",
    "####.####.####",
    ".##..####..##.",
    "..............",
  },
  -- 5 Ground: jagged peaks + strata
  [5] = {
    "..............",
    "......##......",
    ".....####.....",
    "....######....",
    "...########...",
    "..##########..",
    ".###.####.###.",
    "####.####.####",
    "##############",
    "..............",
    ".############.",
    "##############",
    "..............",
    "..............",
  },
  -- 6 Rock: faceted crystal/boulder trio
  [6] = {
    "....#####.....",
    "...#######....",
    "..#########...",
    ".##########...",
    ".########..#..",
    "..######..###.",
    "....###..#####",
    "..####..######",
    ".######.#####.",
    "#######..###..",
    "#######.......",
    ".#####..####..",
    "..###..######.",
    "..............",
  },
  -- 7 Bug: horned beetle silhouette
  [7] = {
    "..##......##..",
    "...##....##...",
    "....######....",
    "...########...",
    ".#..######..#.",
    "..##########..",
    "..####..####..",
    ".#####..#####.",
    ".#####..#####.",
    "..####..####..",
    "..####..####..",
    "...###..###...",
    "....##..##....",
    "..............",
  },
  -- 8 Ghost: smiling phantom
  [8] = {
    "....######....",
    "..##########..",
    ".############.",
    ".############.",
    "###..####..###",
    "###..####..###",
    "##############",
    "##############",
    "###..####..###",
    ".###......###.",
    "..##########..",
    "...########...",
    "....######....",
    "..............",
  },
  -- 9 Steel: heavy hex bolt
  [9] = {
    "....######....",
    "...########...",
    "..##########..",
    ".############.",
    "#####....#####",
    "####......####",
    "####......####",
    "####......####",
    "####......####",
    "#####....#####",
    ".############.",
    "..##########..",
    "...########...",
    "....######....",
  },
  -- 10 ???: question mark
  [10] = {
    "...########...",
    "..##########..",
    ".####....####.",
    ".###......###.",
    "..........###.",
    "........####..",
    "......#####...",
    ".....#####....",
    ".....####.....",
    ".....####.....",
    "..............",
    ".....####.....",
    ".....####.....",
    "..............",
  },
  -- 11 Fire: roaring flame
  [11] = {
    "......##......",
    ".....####.....",
    ".....#####....",
    "....######..#.",
    "...########.##",
    "..############",
    ".#############",
    ".####..#######",
    "#####...######",
    "#####...######",
    ".#####..#####.",
    "..##########..",
    "...########...",
    ".....####.....",
  },
  -- 12 Water: crisp droplet with inner crescent cut
  [12] = {
    "......##......",
    ".....####.....",
    ".....####.....",
    "....######....",
    "...########...",
    "..##########..",
    ".############.",
    ".############.",
    "##############",
    "###..#########",
    "####..########",
    ".#####..#####.",
    "..##########..",
    "....######....",
  },
  -- 13 Grass: sleek diagonal veined leaf
  [13] = {
    ".........####.",
    "......#######.",
    "....#########.",
    "...##########.",
    "..########.##.",
    ".#######..###.",
    ".######..####.",
    "######..#####.",
    "#####..#####..",
    "####..#####...",
    ".##..#####....",
    "..#######.....",
    ".###..........",
    "##............",
  },
  -- 14 Electric: bold lightning bolt
  [14] = {
    "......######..",
    ".....######...",
    "....######....",
    "...######.....",
    "..######......",
    ".###########..",
    ".###########..",
    "......######..",
    ".....######...",
    "....######....",
    "...######.....",
    "..######......",
    "..####........",
    "..##..........",
  },
  -- 15 Psychic: concentric mystic eye / wave
  [15] = {
    "....######....",
    "..##########..",
    ".###......###.",
    "###..####..###",
    "##..######..##",
    "##.##....##.##",
    "##.##.##.##.##",
    "##.##.##.##.##",
    "##.##....##.##",
    "##..######..##",
    "###..####..###",
    ".###......###.",
    "..##########..",
    "....######....",
  },
  -- 16 Ice: 6-point frost crystal
  [16] = {
    "......##......",
    "....######....",
    "..#...##...#..",
    ".###..##..###.",
    ".####.##.####.",
    "...########...",
    "##############",
    "##############",
    "...########...",
    ".####.##.####.",
    ".###..##..###.",
    "..#...##...#..",
    "....######....",
    "......##......",
  },
  -- 17 Dragon: coiled horned crest
  [17] = {
    "..##.....##...",
    ".####...####..",
    ".###########..",
    "..##########..",
    ".######..####.",
    "#######..#####",
    "#####....#####",
    "#####...######",
    ".#####..#####.",
    "..#####.......",
    "...######.....",
    "....########..",
    ".....######...",
    "..............",
  },
  -- 18 Dark: sharp crescent moon
  [18] = {
    ".....#####....",
    "...########...",
    "..######......",
    ".#####........",
    ".####.........",
    "####..........",
    "####..........",
    "####..........",
    "####..........",
    ".####.........",
    ".#####........",
    "..######......",
    "...########...",
    ".....#####....",
  },
  -- 19 Fairy: 4-point radiant star + sparkles
  [19] = {
    "......##......",
    "......##......",
    "..#..####..#..",
    "....######....",
    "...########...",
    "..##########..",
    "##############",
    "##############",
    "..##########..",
    "...########...",
    "....######....",
    "..#..####..#..",
    "......##......",
    "......##......",
  },
  -- 20 Stellar: 8-point prismatic tera crystal
  [20] = {
    "......##......",
    ".#...####...#.",
    "..##.####.##..",
    "...########...",
    "..####..####..",
    ".####.##.####.",
    "#####.##.#####",
    "#####.##.#####",
    ".####.##.####.",
    "..####..####..",
    "...########...",
    "..##.####.##..",
    ".#...####...#.",
    "......##......",
  },
}

local typeSheet = Sprite(26, 26, ColorMode.RGB)
for t = 1, 20 do
  local spec = typeSpecs[t]
  local baseCol = hex(spec.hex, 255)
  local hiCol   = mixColor(baseCol, hex(0xFFFFFF, 255), 0.30)
  local loCol   = mixColor(baseCol, hex(0x10141C, 255), 0.28)
  local rimOut  = hex(0x161A22, 255)
  local rimIn   = hex(0xFFFFFF, 255)
  local shCol   = mixColor(baseCol, hex(0x0B0E14, 255), 0.48)

  local spr = Sprite(26, 26, ColorMode.RGB)
  local img = spr.cels[1].image
  local cx, cy = 13.0, 13.0

  for py = 0, 25 do
    for px = 0, 25 do
      local dx = (px + 0.5) - cx
      local dy = (py + 0.5) - cy
      local d = math.sqrt(dx * dx + dy * dy)
      if d <= 12.8 then
        if d > 11.7 then
          put(img, px, py, rimOut)
        elseif d > 10.5 then
          if t == 20 then
            -- Prismatic rim for Stellar type
            local ang = (math.atan(dy, dx) + math.pi) / (2 * math.pi)
            local palette = { 0xFF5E78, 0xF6C038, 0x4AD4A6, 0x4EC4FF, 0xB878FF, 0xFF5E78 }
            local idx = math.floor(ang * 5) + 1
            local frac = (ang * 5) - math.floor(ang * 5)
            put(img, px, py, mixColor(hex(palette[idx]), hex(palette[idx + 1]), frac))
          else
            put(img, px, py, rimIn)
          end
        else
          local col = baseCol
          if dy < -2.0 then
            col = hiCol
          elseif dy > 5.5 then
            col = loCol
          end
          put(img, px, py, col)
        end
      end
    end
  end

  local g = typeGlyphs[t]
  -- 1px subtle drop shadow under white silhouette for crisp contrast
  drawBitmap(img, 6, 7, g, { ["#"] = shCol })
  drawBitmap(img, 6, 6, g, { ["#"] = hex(0xFFFFFF, 255) })

  spr:saveCopyAs(sep(outPng, string.format("type_%02d.png", t)))

  -- Copy into multi-frame editable type_icons.aseprite
  if t > 1 then
    typeSheet:newEmptyFrame()
    typeSheet:newCel(typeSheet.layers[1], t, img:clone(), Point(0, 0))
  else
    typeSheet.cels[1].image:drawImage(img, Point(0, 0))
  end
  spr:close()
end
typeSheet:saveAs(sep(outSrc, "type_icons.aseprite"))
typeSheet:close()

-- =========================================================================
-- 3. Move Category Icons — 3 types (24x16)
--    Physical: Red-Orange spiky burst
--    Special:  Indigo concentric rings
--    Status:   Silver-Gray yin-yang emblem
-- =========================================================================
local function makeCategoryCapsule(img, bgTop, bgBot)
  local cOut = hex(0x161A22, 255)
  local cRim = hex(0xFFFFFF, 210)
  for py = 0, 15 do
    local d = math.min(py, 15 - py)
    local ins = (d == 0) and 3 or ((d == 1) and 1 or 0)
    for px = ins, 23 - ins do
      if py == 0 or py == 15 or px == ins or px == 23 - ins then
        put(img, px, py, cOut)
      elseif py == 1 or px == ins + 1 or px == 23 - ins - 1 then
        put(img, px, py, mixColor(bgTop, cRim, 0.35))
      else
        local t = (py - 1) / 13.0
        put(img, px, py, mixColor(bgTop, bgBot, t))
      end
    end
  end
end

local catSheet = Sprite(24, 16, ColorMode.RGB)
-- Frame 1: Physical (spiky gold/yellow burst over crimson-orange)
do
  local spr = Sprite(24, 16, ColorMode.RGB)
  local img = spr.cels[1].image
  makeCategoryCapsule(img, hex(0xE84628), hex(0xA81E14))
  local burst = {
    "....#....#....#.....",
    ".....##..#..##......",
    "..##..#######..##...",
    "....###########.....",
    ".#####..###..#####..",
    "...####.###.####....",
    "....###########.....",
    "..##..#######..##...",
    ".....##..#..##......",
    "....#....#....#.....",
  }
  drawBitmap(img, 2, 3, burst, { ["#"] = hex(0xFFE052) })
  -- Bright white hot center
  fillRect(img, 10, 6, 4, 4, hex(0xFFFFFF))
  spr:saveCopyAs(sep(outPng, "cat_physical.png"))
  catSheet.cels[1].image:drawImage(img, Point(0, 0))
  spr:close()
end

-- Frame 2: Special (concentric rings over deep indigo)
do
  local spr = Sprite(24, 16, ColorMode.RGB)
  local img = spr.cels[1].image
  makeCategoryCapsule(img, hex(0x3668D4), hex(0x1E3A8A))
  local rings = {
    ".....########.....",
    "...##........##...",
    "..#...######...#..",
    ".#..##......##..#.",
    ".#.#...####...#.#.",
    ".#.#..##..##..#.#.",
    ".#.#...####...#.#.",
    ".#..##......##..#.",
    "..#...######...#..",
    "...##........##...",
    ".....########.....",
  }
  drawBitmap(img, 3, 2, rings, { ["#"] = hex(0xD8F3FF) })
  fillRect(img, 11, 7, 2, 2, hex(0xFFFFFF))
  spr:saveCopyAs(sep(outPng, "cat_special.png"))
  catSheet:newEmptyFrame()
  catSheet:newCel(catSheet.layers[1], 2, img:clone(), Point(0, 0))
  spr:close()
end

-- Frame 3: Status (silver-gray yin-yang)
do
  local spr = Sprite(24, 16, ColorMode.RGB)
  local img = spr.cels[1].image
  makeCategoryCapsule(img, hex(0x8896A6), hex(0x525F6E))
  local yy = {
    "....######....",
    "..##WWWWWW##..",
    ".#WWWWWWWWDD#.",
    ".#WWWWWWDDDD#.",
    "#WWWWDDWWDDDD#",
    "#WWWWWWDDDDDD#",
    "#WWWWWWDDDDDD#",
    "#WWWWWWDDWWDD#",
    ".#WWWWDDDDDD#.",
    ".#WWDDDDDDDD#.",
    "..##DDDDDD##..",
    "....######....",
  }
  drawBitmap(img, 5, 2, yy, {
    ["#"] = hex(0x1E242E),
    ["W"] = hex(0xFFFFFF),
    ["D"] = hex(0x363F4D),
  })
  spr:saveCopyAs(sep(outPng, "cat_status.png"))
  catSheet:newEmptyFrame()
  catSheet:newCel(catSheet.layers[1], 3, img:clone(), Point(0, 0))
  spr:close()
end
catSheet:saveAs(sep(outSrc, "category_icons.aseprite"))
catSheet:close()

-- =========================================================================
-- 4. Gimmick Icons — 4 types (24x24): Mega, Z-Move, Dynamax, Terastal
-- =========================================================================
local gimSheet = Sprite(24, 24, ColorMode.RGB)
local function drawGimmickBadgeBase(img, rimCol, bgTop, bgBot)
  for py = 0, 23 do
    for px = 0, 23 do
      local dx = (px + 0.5) - 12.0
      local dy = (py + 0.5) - 12.0
      local d = math.sqrt(dx * dx + dy * dy)
      if d <= 11.6 then
        if d > 10.6 then
          put(img, px, py, hex(0x161A22))
        elseif d > 9.4 then
          put(img, px, py, rimCol)
        else
          local t = py / 23.0
          put(img, px, py, mixColor(bgTop, bgBot, t))
        end
      end
    end
  end
end

-- 4a: Mega Evolution (iridescent DNA helix)
do
  local spr = Sprite(24, 24, ColorMode.RGB)
  local img = spr.cels[1].image
  drawGimmickBadgeBase(img, hex(0xFFFFFF), hex(0x2A1F4D), hex(0x151226))
  local dna = {
    "..RR......BB..",
    "...RR....BB...",
    "....RRGGGB....",
    ".....RYYB.....",
    "......GG......",
    ".....BYYR.....",
    "....BGGGRR....",
    "...BB....RR...",
    "...BB....RR...",
    "....BGGGRR....",
    ".....BYYR.....",
    "......GG......",
    ".....RYYB.....",
    "....RRGGGB....",
  }
  drawBitmap(img, 5, 5, dna, {
    ["R"] = hex(0xFF4D79),
    ["B"] = hex(0x3CC8FF),
    ["G"] = hex(0x4EE89A),
    ["Y"] = hex(0xFFE04A),
  })
  spr:saveCopyAs(sep(outPng, "gimmick_mega.png"))
  gimSheet.cels[1].image:drawImage(img, Point(0, 0))
  spr:close()
end

-- 4b: Z-Move (radiant golden Z-crystal diamond)
do
  local spr = Sprite(24, 24, ColorMode.RGB)
  local img = spr.cels[1].image
  drawGimmickBadgeBase(img, hex(0xFFE47A), hex(0x52340A), hex(0x2B1904))
  local zc = {
    "......YY......",
    ".....YWWY.....",
    "....YWWWWY....",
    "...YWWZZWWY...",
    "..YWWZZZZWWY..",
    ".YWWZZWWZZWWY.",
    "YWWZZZZWWZZWWY",
    "YWWZZWWZZZZWWY",
    ".YWWZZWWZZWWY.",
    "..YWWZZZZWWY..",
    "...YWWZZWWY...",
    "....YWWWWY....",
    ".....YWWY.....",
    "......YY......",
  }
  drawBitmap(img, 5, 5, zc, {
    ["Y"] = hex(0xF6C038),
    ["W"] = hex(0xFFF6C2),
    ["Z"] = hex(0xE07A12),
  })
  spr:saveCopyAs(sep(outPng, "gimmick_zmove.png"))
  gimSheet:newEmptyFrame()
  gimSheet:newCel(gimSheet.layers[1], 2, img:clone(), Point(0, 0))
  spr:close()
end

-- 4c: Dynamax (official SwSh bold white X-cross over crimson-magenta orb + red diamond,
--     referenced directly from emerald-poketopia/graphics/battle_interface/dynamax_trigger.png)
do
  local spr = Sprite(24, 24, ColorMode.RGB)
  local img = spr.cels[1].image
  drawGimmickBadgeBase(img, hex(0xFF5E8E), hex(0x3A0E24), hex(0x190612))
  local dmax = {
    "....MRWWRM....",
    ".WW.MRWWRM.WW.",
    "..MWWRWWRWWM..",
    "..RPVWWWWVPR..",
    ".PRRVWWWWVRRP.",
    "..RRMVWWVMRR..",
    ".MMWWWVVWWWMM.",
    ".VWWWWVVWWRWV.",
    ".WWWWVMMVRWRW.",
    ".WWWWVMMVWWRW.",
    "WWWVMMMMMMVWWW",
    ".W...VMMV...W.",
  }
  drawBitmap(img, 5, 6, dmax, {
    ["W"] = hex(0xFFFFFF),
    ["R"] = hex(0xFF5A78),
    ["P"] = hex(0xFF3864),
    ["M"] = hex(0xC84290),
    ["V"] = hex(0x88327A),
  })
  spr:saveCopyAs(sep(outPng, "gimmick_dynamax.png"))
  gimSheet:newEmptyFrame()
  gimSheet:newCel(gimSheet.layers[1], 3, img:clone(), Point(0, 0))
  spr:close()
end

-- 4d: Terastal (official SV 6-pointed crystalline Tera Jewel starburst,
--     referenced directly from emerald-poketopia/graphics/battle_interface/tera_trigger.png)
do
  local spr = Sprite(24, 24, ColorMode.RGB)
  local img = spr.cels[1].image
  drawGimmickBadgeBase(img, hex(0x9EF5FF), hex(0x16324F), hex(0x0B192C))
  local tera = {
    "......BB......",
    "......WW......",
    "......WW......",
    ".....CBBc.....",
    "CCB..BBBB..BCC",
    ".CSDSBSSBDSCS.",
    "..WBDDCCDDWB..",
    "...WBSWWSBW...",
    "...WBSWWSBW...",
    "..WBDDCCDDWB..",
    ".CSDSBSSBDSCS.",
    "CCB..BBBB..BCC",
    ".....CBBc.....",
    "......WW......",
    "......WW......",
    "......BB......",
  }
  drawBitmap(img, 5, 4, tera, {
    ["W"] = hex(0xF0FAFF),
    ["C"] = hex(0x9CE8FF),
    ["c"] = hex(0x9CE8FF),
    ["B"] = hex(0x63A8FF),
    ["S"] = hex(0x4378CC),
    ["D"] = hex(0x2B4DA3),
  })
  spr:saveCopyAs(sep(outPng, "gimmick_tera.png"))
  gimSheet:newEmptyFrame()
  gimSheet:newCel(gimSheet.layers[1], 4, img:clone(), Point(0, 0))
  spr:close()
end
gimSheet:saveAs(sep(outSrc, "gimmick_icons.aseprite"))
gimSheet:close()

-- =========================================================================
-- 5. Party Status Pokeball Icons — 4 states (14x14)
--    alive / status / fainted / empty
-- =========================================================================
local ballSheet = Sprite(14, 14, ColorMode.RGB)
local ballStates = {
  { name = "ball_alive",   top = 0xE62845, topHi = 0xFF7088, bot = 0xF3F6F9, botSh = 0xCBD5E1, band = 0x161A22, btn = 0xFFFFFF, empty = false },
  { name = "ball_status",  top = 0xF59E0B, topHi = 0xFDE047, bot = 0xFEF3C7, botSh = 0xEAB308, band = 0x161A22, btn = 0xFFFFFF, empty = false },
  { name = "ball_fainted", top = 0x525B6B, topHi = 0x6B7587, bot = 0x3A414E, botSh = 0x2B313C, band = 0x161A22, btn = 0x8B95A6, empty = false },
  { name = "ball_empty",   top = 0x2A3242, topHi = 0x3A4459, bot = 0x1D2330, botSh = 0x161A22, band = 0x3A4459, btn = 0x2A3242, empty = true },
}

for idx, st in ipairs(ballStates) do
  local spr = Sprite(14, 14, ColorMode.RGB)
  local img = spr.cels[1].image
  local cx, cy = 7.0, 7.0
  for py = 0, 13 do
    for px = 0, 13 do
      local dx = (px + 0.5) - cx
      local dy = (py + 0.5) - cy
      local d = math.sqrt(dx * dx + dy * dy)
      if st.empty then
        if d <= 6.2 and d >= 4.4 then
          put(img, px, py, hex(0x5A677D, 210))
        elseif d < 4.4 then
          put(img, px, py, hex(0x161A22, 135))
        end
        if math.abs(dy) < 0.7 and d < 4.8 and d > 1.8 then
          put(img, px, py, hex(0x475369, 175))
        end
      else
        if d <= 6.6 then
          if d > 5.5 then
            put(img, px, py, hex(st.band))
          elseif math.abs(dy) <= 0.9 then
            put(img, px, py, hex(st.band))
          elseif dy < 0 then
            local col = (dx < -1.0 and dy < -1.5) and hex(st.topHi) or hex(st.top)
            put(img, px, py, col)
          else
            local col = (dy > 3.2) and hex(st.botSh) or hex(st.bot)
            put(img, px, py, col)
          end
        end
      end
    end
  end
  if not st.empty then
    fillCircle(img, 7.0, 7.0, 2.3, hex(st.band))
    fillCircle(img, 7.0, 7.0, 1.3, hex(st.btn))
  else
    fillCircle(img, 7.0, 7.0, 1.5, hex(0x5A677D, 190))
  end

  spr:saveCopyAs(sep(outPng, st.name .. ".png"))
  if idx > 1 then
    ballSheet:newEmptyFrame()
    ballSheet:newCel(ballSheet.layers[1], idx, img:clone(), Point(0, 0))
  else
    ballSheet.cels[1].image:drawImage(img, Point(0, 0))
  end
  spr:close()
end
ballSheet:saveAs(sep(outSrc, "pokeballs.aseprite"))
ballSheet:close()

-- =========================================================================
-- 6. Top Stadium Bar, Large Pokeball Watermark, Slanted Move Card Overlays,
--    and Unified Button Chip Sprites
-- =========================================================================

-- 6a. Top Stadium Bar (720x27)
do
  local spr = Sprite(720, 27, ColorMode.RGB)
  local img = spr.cels[1].image
  for py = 0, 26 do
    local t = py / 26.0
    local rowCol = mixColor(hex(0x202632), hex(0x12161E), t)
    for px = 0, 719 do
      local col = rowCol
      -- Subtle stadium speed stripes
      local diag = px + py * 2
      if diag % 36 >= 30 and diag % 36 <= 33 then
        col = mixColor(col, hex(0x2F384A), 0.45)
      end
      put(img, px, py, col)
    end
  end
  -- Top subtle sheen, bottom crimson/emerald/white stadium trim
  fillRect(img, 0, 0, 720, 1, hex(0x3A4559))
  fillRect(img, 0, 24, 360, 2, hex(0x1E9E76))
  fillRect(img, 360, 24, 360, 2, hex(0xE62845))
  fillRect(img, 352, 24, 16, 2, hex(0xF6C038))
  fillRect(img, 0, 26, 720, 1, hex(0x0B0E14))
  saveSprite(spr, "top_bar_bg")
end

-- 6b. Large Geometric Pokeball Watermark (140x140, white alpha graphic)
do
  local spr = Sprite(140, 140, ColorMode.RGB)
  local img = spr.cels[1].image
  local cx, cy = 70.0, 70.0
  local cW = hex(0xFFFFFF, 255)
  for py = 0, 139 do
    for px = 0, 139 do
      local dx = (px + 0.5) - cx
      local dy = (py + 0.5) - cy
      local d = math.sqrt(dx * dx + dy * dy)
      -- Tilted -18 deg for dynamic stadium energy
      local rad = -0.314
      local rx = dx * math.cos(rad) - dy * math.sin(rad)
      local ry = dx * math.sin(rad) + dy * math.cos(rad)
      local inRing = (d <= 66.0 and d >= 44.0)
      local inBandGap = (math.abs(ry) <= 6.5)
      local inCenterRing = (d <= 22.0 and d >= 11.0)
      local inCenterDot = (d <= 7.0)
      if (inRing and not inBandGap) or inCenterRing or inCenterDot then
        put(img, px, py, cW)
      end
    end
  end
  saveSprite(spr, "watermark_pokeball")
end

-- 6c. SwSh-style 2-zone Slanted Move Card Frame Overlays (248x53: normal + focus)
local function makeMoveCardFrame(focused, nameBase)
  local w, h = 248, 53
  local spr = Sprite(w, h, ColorMode.RGB)
  local img = spr.cels[1].image
  local cOut = focused and hex(0xF06824, 255) or hex(0x161A22, 255)
  local cIn  = focused and hex(0xF6C038, 255) or hex(0xFFFFFF, 190)
  local cHi  = hex(0xFFFFFF, focused and 160 or 110)
  local cSh  = hex(0x0B0E14, 95)

  local function cornerInset(py)
    local d = math.min(py, h - 1 - py)
    if d == 0 then return 8
    elseif d == 1 then return 5
    elseif d == 2 then return 3
    elseif d == 3 then return 2
    elseif d == 4 then return 1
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
      -- Diagonal `/` zone divider gleam at ~72% width (top x=178 -> bottom x=164)
      local slashX = 178 - math.floor((py * 14) / (h - 1) + 0.5)
      if not onOuter and (px == slashX or px == slashX + 1) then
        put(img, px, py, (px == slashX) and cIn or hex(0x161A22, 220))
      end
    end
  end
  saveSprite(spr, nameBase)
end

makeMoveCardFrame(false, "move_card_frame")
makeMoveCardFrame(true,  "move_card_focus")

-- 6d. Unified Stadium Button Chip Discs (16x16: default + pressed)
local function makeChipDisc(pressed, nameBase)
  local spr = Sprite(16, 16, ColorMode.RGB)
  local img = spr.cels[1].image
  local cOut  = pressed and hex(0xF6C038) or hex(0xFFFFFF)
  local cFill = pressed and hex(0x2B2314) or hex(0x161A22)
  local cHi   = pressed and hex(0xFFE07A) or hex(0x3B4457)
  for py = 0, 15 do
    for px = 0, 15 do
      local dx = (px + 0.5) - 8.0
      local dy = (py + 0.5) - 8.0
      local d = math.sqrt(dx * dx + dy * dy)
      if d <= 7.6 then
        if d > 6.4 then
          put(img, px, py, cOut)
        elseif dy < -4.2 then
          put(img, px, py, cHi)
        else
          put(img, px, py, cFill)
        end
      end
    end
  end
  saveSprite(spr, nameBase)
end

makeChipDisc(false, "chip_round_bg")
makeChipDisc(true,  "chip_round_pressed")
