-- 家庭媒体库：@图表:家庭媒体库.lua
-- 温暖家庭相册风格：总览首页（全库媒体分类 + 格式分布 + 占用目录）+ 照片 / 视频 / 音乐沉浸式画廊
-- 全部按引擎结果索引实时读取可见卡片，真实系统图标 + 悬停/选中高亮 + 单击预览 + 双击打开 + 右键菜单；无采样、无内嵌搜索框

hm_kind = hm_kind or "总览"     -- 总览 / 照片 / 视频 / 音乐 / 全部（混合媒体）
hm_mode = hm_mode or "home"     -- home / gallery / loading
hm_total = hm_total or 0
hm_hover = hm_hover or 0        -- 画廊卡片 / 首页分类卡索引
hm_tabHover = hm_tabHover or ""
hm_sum = hm_sum or nil
hm_stats = hm_stats or nil
hm_err = hm_err or ""

local TAB_H = 48
local PAD = 14

-- 温暖象牙底 + 陶土橘 / 松石绿，与琥珀、极光、琉璃三套主题区分开
local BG = "#F5F0E6"
local PANEL = "#FFFCF5"
local PANEL_HOVER = "#FFFFFF"
local BORDER = "#E3D8C6"
local BORDER_HOVER = "#C9B89E"
local TEXT = "#2E2A24"
local TEXT_DIM = "#7B7264"
local TEXT_FAINT = "#A69C8C"
local INK = "#132C2A"
local TEAL = "#28746C"
local TEAL_DARK = "#123B38"
local CORAL = "#D9643E"
local GOLD = "#C9983D"
local VIOLET = "#5865C9"

local KIND_COLOR = { ["照片"] = CORAL, ["视频"] = VIOLET, ["音乐"] = TEAL, ["其他"] = "#9C8F7B" }
local KIND_SOFT  = { ["照片"] = "#FBE5DE", ["视频"] = "#E5E8F8", ["音乐"] = "#DDF1EC", ["其他"] = "#EFE9DE" }
local KIND_GLYPH = { ["照片"] = "照", ["视频"] = "影", ["音乐"] = "乐" }
local KIND_SUBTITLE = {
  ["照片"] = "家庭相册",
  ["视频"] = "家庭录像",
  ["音乐"] = "家庭歌单",
}
local KIND_DESC  = {
  ["照片"] = "照片与截图",
  ["视频"] = "短片与录像",
  ["音乐"] = "歌曲与录音",
}

-- 分类后缀与引擎 @分类:图片/视频/音频 的词典保持同一口径（核心/xjs_nl_host.cpp），
-- 首页分类统计与侧栏分类计数一致；.ts 等代码后缀不算视频。
local PHOTO_EXT, VIDEO_EXT, AUDIO_EXT = {}, {}, {}
for e in string.gmatch("bmp gif jpg jpeg png ico tiff psd svg webp pcx tga exif fpx cdr pcd dxf ufo eps ai hdri raw wmf flic emf", "%S+") do PHOTO_EXT[e] = true end
for e in string.gmatch("avi mp4 mov wmv flv mkv rmvb 3gp asf m4v vob m2ts webm f4v m4p mpeg mpg divx xvid m2t m2v mts mpv ogv rm qt h3d nsv", "%S+") do VIDEO_EXT[e] = true end
for e in string.gmatch("aac ape cda cue flac m4a mp3 ncm ogg wav wma", "%S+") do AUDIO_EXT[e] = true end

local TABS = { "总览", "照片", "视频", "音乐" }
local TAB_CHAIN = { ["总览"] = "", ["照片"] = "@分类:图片", ["视频"] = "@分类:视频", ["音乐"] = "@分类:音频" }

local fit = fmt.clip
local render

local function extKind(ext)
  ext = string.lower(ext or "")
  if PHOTO_EXT[ext] then return "照片" end
  if VIDEO_EXT[ext] then return "视频" end
  if AUDIO_EXT[ext] then return "音乐" end
  return "其他"
end

local function kindColor(kind)
  return KIND_COLOR[kind] or KIND_COLOR["其他"]
end

local function kindSoft(kind)
  return KIND_SOFT[kind] or KIND_SOFT["其他"]
end

local function tabWidth(view)
  local w = view.width
  local startX = (w >= 620) and 148 or 12
  local avail = math.max(120, w - startX - 16)
  return math.min(76, math.max(48, math.floor((avail - (#TABS - 1) * 6) / #TABS))), startX
end

local function tabAt(view, x, y)
  if y < 0 or y > TAB_H then return nil end
  local tw, x0 = tabWidth(view)
  for i, name in ipairs(TABS) do
    local tx = x0 + (i - 1) * (tw + 6)
    if x >= tx and x <= tx + tw then return name end
  end
  return nil
end

local function catRectLayout(view)
  local w = view.width
  local innerW = w - PAD * 2
  local cols = math.max(1, math.min(3, math.floor((innerW + 12) / (215 + 12))))
  local cardW = math.floor((innerW - (cols - 1) * 12) / cols)
  local heroY = TAB_H + 14
  local HERO_H = 148
  local headY = heroY + HERO_H + 20
  local cardsY = headY + 28
  local cardH = (cols == 1) and 132 or 146
  local rows = math.ceil(3 / cols)
  return heroY, HERO_H, headY, cardsY, cardW, cardH, cols, rows
end

local function gridGeom(view)
  local w = view.width
  local cols = math.max(1, math.floor((w - PAD * 2 + 12) / (218 + 12)))
  local cardW = math.floor((w - PAD * 2 - (cols - 1) * 12) / cols)
  return cols, cardW
end

local function galleryTops(view)
  local w, h = view.width, view.height
  local heroY = TAB_H + 12
  local HERO_H = 92
  local titleY = heroY + HERO_H + 12
  local gridTop = titleY + 26
  return heroY, HERO_H, titleY, gridTop
end

local CARD_H = 112
local CARD_GAP = 12

local function idxAt(view, x, y)
  if y < TAB_H then return 0 end
  local _, _, _, gridTop = galleryTops(view)
  local gridY = y + (view.scrollY or 0)
  if gridY < gridTop then return 0 end
  local cols, cardW = gridGeom(view)
  local ly = gridY - gridTop
  local ri = math.floor(ly / (CARD_H + CARD_GAP))
  local inRow = ly - ri * (CARD_H + CARD_GAP)
  if inRow < 0 or inRow > CARD_H then return 0 end
  local ci = math.floor((x - PAD) / (cardW + CARD_GAP))
  if ci < 0 or ci >= cols then return 0 end
  local cx = x - (PAD + ci * (cardW + CARD_GAP))
  if cx < 0 or cx > cardW then return 0 end
  local idx = ri * cols + ci + 1
  if idx < 1 or idx > hm_total then return 0 end
  return idx
end

-- 首页分类卡命中（与 render 同一套几何）
local function catCardAt(view, x, y)
  local heroY, HERO_H, headY, cardsY, cardW, cardH, cols, rows = catRectLayout(view)
  local sy = view.scrollY or 0
  local cy = y + sy
  if cy < cardsY then return "" end
  local kinds = { "照片", "视频", "音乐" }
  for i, kind in ipairs(kinds) do
    local ci = (i - 1) % cols
    local ri = math.floor((i - 1) / cols)
    local cx = PAD + ci * (cardW + 12)
    local ry = cardsY + ri * (cardH + 12)
    if x >= cx and x <= cx + cardW and cy >= ry and cy <= ry + cardH then return kind end
  end
  return ""
end

-- 从 files.summary() 算媒体三类计数/占用与格式排行（全量，不采样）
local function summarizeMedia(sum)
  local cats = {
    ["照片"] = { n = 0, size = 0 },
    ["视频"] = { n = 0, size = 0 },
    ["音乐"] = { n = 0, size = 0 },
    ["其他"] = { n = 0, size = 0 },
  }
  local formats = {}
  if sum and sum.exts then
    for _, e in ipairs(sum.exts) do
      local k = tostring(e.k or "")
      local kind = extKind(k)
      local n = tonumber(e.n) or 0
      local size = tonumber(e.size) or 0
      local c = cats[kind]
      c.n = c.n + n
      c.size = c.size + size
      if kind ~= "其他" and k ~= "(无扩展名)" then
        formats[#formats + 1] = { k = k, kind = kind, n = n, size = size }
      end
    end
  end
  table.sort(formats, function(a, b)
    if a.n ~= b.n then return a.n > b.n end
    return a.k < b.k
  end)
  return { cats = cats, formats = formats, sum = sum or { total = 0, files = 0, sum = 0, dirsTop = {} } }
end

local function mediaStatsLine(stats)
  local parts = {}
  for _, f in ipairs(stats.formats) do
    if #parts >= 4 then break end
    local total = (stats.sum and stats.sum.files) or 0
    local pct = fmt.pct(f.n, math.max(1, total), 1):gsub("%.0%%", "%%")
    parts[#parts + 1] = string.upper(f.k) .. " " .. pct
  end
  if #parts == 0 then return "等待媒体文件" end
  return "主要格式 " .. table.concat(parts, " · ")
end

-- 发出分类搜索（不在页面上放输入框，分类只走胶囊链）
local function openKind(kind, view, draw)
  local chain = TAB_CHAIN[kind]
  if chain == nil then return end
  local prevKind, prevMode = hm_kind, hm_mode
  hm_kind, hm_mode, hm_hover, hm_err = kind, "loading", 0, ""
  render(view, draw, files)
  local ok, err = pcall(search.run, chain)
  if not ok then
    hm_kind, hm_mode = prevKind, prevMode
    hm_err = "打开失败：" .. tostring(err)
    render(view, draw, files)
  end
end

local function drawNav(view, draw)
  local w, h = view.width, view.height
  local tw, x0 = tabWidth(view)
  draw.rect(0, 0, w, TAB_H + 1, { color = BG })
  draw.line(0, TAB_H - 0.5, w, TAB_H - 0.5, { color = BORDER, width = 1 })
  draw.line(0, TAB_H + 0.5, w, TAB_H + 0.5, { color = "#FFFFFF", alpha = 0.6, width = 1 })

  -- 品牌：松石绿圆角标 + 家
  local bx = 12
  draw.rect(bx, 9, 30, 30, { color = TEAL_DARK, radius = 10 })
  draw.circle(bx + 22, 15, 4, { color = GOLD, alpha = 0.85 })
  draw.text(bx + 15, 15, "家", { size = "row", color = "#FFF8EC", align = "center" })
  if w >= 620 then
    draw.text(bx + 40, 16, "家庭媒体库", { size = "row", color = TEXT })
  end

  for i, name in ipairs(TABS) do
    local tx = x0 + (i - 1) * (tw + 6)
    local selected = (hm_mode == "gallery" or hm_mode == "loading") and (hm_kind == name)
      or (hm_mode == "home" and name == "总览")
    local hot = (hm_tabHover == name)
    local col = KIND_COLOR[name] or TEAL
    if selected then
      draw.rect(tx, 9, tw, 30, { color = col, radius = 15 })
      draw.text(tx + tw / 2, 16, name, { size = "dim", color = "#FFFFFF", align = "center" })
    else
      draw.rect(tx, 9, tw, 30, { color = hot and "#FFFFFF" or PANEL, radius = 15 })
      draw.rect(tx + 0.5, 9.5, tw - 1, 29, { color = hot and col or BORDER, fill = false, width = 1, radius = 15 })
      draw.text(tx + tw / 2, 16, name, { size = "dim", color = hot and col or TEXT_DIM, align = "center" })
    end
  end

  if hm_mode == "home" then
    if w >= 720 then
      draw.text(w - 16, 17, "全库媒体一览", { size = "dim", color = TEXT_FAINT, align = "right" })
    end
  else
    local countTxt = fmt.num(hm_total) .. " 项"
    if w >= 700 then
      draw.text(w - 16, 17, (hm_kind == "全部" and "全部媒体" or hm_kind) .. " · " .. countTxt,
                { size = "dim", color = TEXT_DIM, align = "right" })
    elseif w >= 520 then
      draw.text(w - 16, 17, countTxt, { size = "dim", color = TEXT_DIM, align = "right" })
    end
  end
end

local function drawHome(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local stats = hm_stats
  local sum = stats.sum
  local heroY, HERO_H, headY, cardsY, cardW, cardH, cols, rows = catRectLayout(view)
  local innerW = w - PAD * 2

  -- 内容区整体高度
  local formatsY = cardsY + rows * (cardH + 12) + 18
  local formatsH = 46 + math.min(6, math.max(1, #stats.formats)) * 30 + 12
  local dirs = sum.dirsTop or {}
  local dirCount = math.min(6, #dirs)
  local dirsY = formatsY + formatsH + 14
  local dirsH = 46 + math.max(1, dirCount) * 32 + 12
  local contentH = math.max(h, dirsY + dirsH + 22)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = BG })

  -- ── 首页大横幅（米白底上的深松石绿卡片）──────────────────────
  local hy = heroY - sy
  if hy + HERO_H > TAB_H then
    draw.rect(PAD, hy, innerW, HERO_H, { color = TEAL_DARK, radius = 18 })
    draw.rect(PAD + 0.5, hy + 0.5, innerW - 1, HERO_H - 1, { color = "#2E5E58", alpha = 0.55, fill = false, width = 1, radius = 18 })
    -- 右侧装饰：叠放的相片卡 + 光晕圆
    local dx = PAD + innerW - 118
    draw.circle(dx + 48, hy + 48, 64, { color = "#F3C677", alpha = 0.08 })
    draw.circle(dx + 82, hy + 108, 46, { color = CORAL, alpha = 0.12 })
    draw.rect(dx + 10, hy + 28, 64, 82, { color = "#F8F1E4", alpha = 0.16, radius = 8 })
    draw.rect(dx + 26, hy + 18, 64, 82, { color = "#F8F1E4", alpha = 0.24, radius = 8 })
    draw.rect(dx + 42, hy + 30, 62, 80, { color = "#FFF8EC", radius = 8 })
    draw.circle(dx + 54, hy + 42, 5, { color = GOLD })
    draw.rect(dx + 50, hy + 54, 46, 40, { color = "#E8DCC7", radius = 5 })
    draw.circle(dx + 66, hy + 68, 6, { color = "#B8C9BE" })
    draw.line(dx + 52, hy + 92, dx + 92, hy + 92, { color = "#D9C9AE", width = 3 })
    draw.circle(dx + 92, hy + 86, 7, { color = CORAL, alpha = 0.85 })

    local tx = PAD + 22
    draw.text(tx, hy + 18, "FAMILY MEDIA LIBRARY", { size = "tiny", color = "#8FD3C6" })
    draw.text(tx, hy + 34, "家庭媒体库", { size = "row", color = "#FFF9EE" })
    draw.text(tx, hy + 62, "照片、视频与音乐，一处收好", { size = "dim", color = "#D6ECE4" })
    local statTxt = "当前索引 " .. fmt.num(sum.total or sum.files or 0) .. " 项 · 媒体 " ..
      fmt.num(stats.cats["照片"].n + stats.cats["视频"].n + stats.cats["音乐"].n) ..
      " 项 · 合计 " .. fmt.size(sum.sum or 0)
    draw.text(tx, hy + 86, fit(statTxt, math.max(100, innerW - 160)), { size = "tiny", color = "#A9D2C8" })

    -- 分类小胶囊（纯展示，与下方分类卡一致）
    local chipX = tx
    local chipY = hy + 110
    for _, kind in ipairs({ "照片", "视频", "音乐" }) do
      local c = stats.cats[kind]
      local label = kind .. " " .. fmt.num(c.n) .. " · " .. fmt.size(c.size)
      local cw = math.min(156, math.max(88, 36 + #label * 6))
      if chipX + cw < PAD + innerW - 138 then
        draw.rect(chipX, chipY, cw, 24, { color = "#FFFFFF", alpha = 0.10, radius = 12 })
        draw.circle(chipX + 12, chipY + 12, 4, { color = kindColor(kind) })
        draw.text(chipX + 21, chipY + 4, label, { size = "tiny", color = "#E9F5F0" })
        chipX = chipX + cw + 8
      end
    end
  end

  -- ── 分类卡标题 ──────────────────────────────────────────────
  local secY = headY - sy
  if secY > TAB_H - 30 and secY < h then
    draw.text(PAD + 2, secY, "选择分类", { size = "row", color = TEXT })
    draw.text(w - PAD - 2, secY + 3, "点击分类进入沉浸式画廊 · 全部由引擎全量索引实时呈现",
              { size = "tiny", color = TEXT_FAINT, align = "right" })
  end

  -- ── 三张分类卡 ──────────────────────────────────────────────
  local kinds = { "照片", "视频", "音乐" }
  for i, kind in ipairs(kinds) do
    local ci = (i - 1) % cols
    local ri = math.floor((i - 1) / cols)
    local cx = PAD + ci * (cardW + 12)
    local cy = cardsY + ri * (cardH + 12) - sy
    if cy + cardH > TAB_H and cy < h then
      local c = stats.cats[kind]
      local col = kindColor(kind)
      local hot = (hm_hover == i)
      local soft = kindSoft(kind)
      draw.rect(cx, cy, cardW, cardH, { color = hot and PANEL_HOVER or PANEL, radius = 16 })
      if hot then
        draw.rect(cx, cy, cardW, cardH, { color = col, alpha = 0.07, radius = 16 })
      end
      draw.rect(cx + 0.5, cy + 0.5, cardW - 1, cardH - 1,
                { color = hot and col or BORDER, fill = false, width = hot and 1.6 or 1, radius = 16 })
      -- 左侧色条
      draw.rect(cx + 1, cy + 22, 4, cardH - 44, { color = col, alpha = hot and 0.95 or 0.7, radius = 2 })

      -- 图标块
      local ix, iy = cx + 16, cy + 16
      draw.rect(ix, iy, 44, 44, { color = soft, radius = 12 })
      draw.circle(ix + 34, iy + 10, 4, { color = col, alpha = 0.35 })
      draw.text(ix + 22, iy + 11, KIND_GLYPH[kind] or "媒", { size = "row", color = col, align = "center" })

      local tx = ix + 54
      local textW = math.max(60, cardW - (tx - cx) - 14)
      draw.text(tx, cy + 16, kind, { size = "row", color = TEXT })
      draw.text(tx, cy + 41, fit(KIND_DESC[kind] or "", textW), { size = "tiny", color = TEXT_DIM })

      -- 数量与占用
      draw.text(cx + 16, cy + 74, fmt.num(c.n), { size = "row", color = col })
      local nStr = tostring(c.n)
      local numW = math.max(24, #nStr * 8 + 18)
      draw.text(cx + 16 + numW, cy + 81, (kind == "照片" and "张" or (kind == "音乐" and "首" or "段")) .. " · " .. fmt.size(c.size),
                { size = "tiny", color = TEXT_DIM })

      -- 底部进入提示
      draw.line(cx + 16, cy + cardH - 32, cx + cardW - 16, cy + cardH - 32, { color = BORDER, alpha = 0.7, width = 1 })
      draw.text(cx + 16, cy + cardH - 23, (hot and "进入" or "打开") .. kind .. "画廊 →",
                { size = "tiny", color = hot and col or TEXT_DIM })
      draw.text(cx + cardW - 16, cy + cardH - 23, fit(c.pct or "", textW), { size = "tiny", color = TEXT_FAINT, align = "right" })
    end
  end

  -- ── 媒体格式分布 ────────────────────────────────────────────
  local fy = formatsY - sy
  if fy + formatsH > TAB_H and fy < h then
    draw.rect(PAD, fy, innerW, formatsH, { color = PANEL, radius = 16 })
    draw.rect(PAD + 0.5, fy + 0.5, innerW - 1, formatsH - 1, { color = BORDER, fill = false, width = 1, radius = 16 })
    draw.rect(PAD + 16, fy + 16, 4, 16, { color = TEAL, radius = 2 })
    draw.text(PAD + 28, fy + 15, "媒体格式分布", { size = "row", color = TEXT })
    draw.text(PAD + innerW - 16, fy + 19, "全量扩展名聚合 · 按文件数排序", { size = "tiny", color = TEXT_FAINT, align = "right" })

    local list = stats.formats
    if #list == 0 then
      draw.text(PAD + 16, fy + 48, "当前结果中还没有媒体文件，点上方分类进入对应画廊", { size = "dim", color = TEXT_DIM })
    else
      local maxN = 1
      for i = 1, math.min(6, #list) do if list[i].n > maxN then maxN = list[i].n end end
      local rowY = fy + 44
      for i = 1, math.min(6, #list) do
        local f = list[i]
        local col = kindColor(f.kind)
        local rx = PAD + 16
        draw.circle(rx + 4, rowY + 13, 4, { color = col })
        draw.text(rx + 16, rowY + 4, string.upper(f.k), { size = "dim", color = TEXT })
        draw.text(rx + 68, rowY + 5, f.kind, { size = "tiny", color = col })

        local barX = rx + 112
        local rightW = 190
        local barW = math.max(60, innerW - 16 - 112 - rightW - 24)
        draw.rect(barX, rowY + 9, barW, 8, { color = BG, radius = 4 })
        local bw = math.max(4, barW * (f.n / maxN))
        draw.rect(barX, rowY + 9, bw, 8, { color = col, alpha = 0.82, radius = 4 })
        draw.text(PAD + innerW - 16, rowY + 4, fmt.num(f.n) .. " 个 · " .. fmt.size(f.size),
                  { size = "tiny", color = TEXT_DIM, align = "right" })
        rowY = rowY + 30
      end
    end
  end

  -- ── 占用 Top 目录 ───────────────────────────────────────────
  local dy = dirsY - sy
  if dy + dirsH > TAB_H and dy < h then
    draw.rect(PAD, dy, innerW, dirsH, { color = PANEL, radius = 16 })
    draw.rect(PAD + 0.5, dy + 0.5, innerW - 1, dirsH - 1, { color = BORDER, fill = false, width = 1, radius = 16 })
    draw.rect(PAD + 16, dy + 16, 4, 16, { color = CORAL, radius = 2 })
    draw.text(PAD + 28, dy + 15, "占用最大的目录", { size = "row", color = TEXT })
    draw.text(PAD + innerW - 16, dy + 19, "全量聚合 · 取占用 Top 6", { size = "tiny", color = TEXT_FAINT, align = "right" })

    if dirCount == 0 then
      draw.text(PAD + 16, dy + 48, "暂无目录占用数据", { size = "dim", color = TEXT_DIM })
    else
      local maxSize = 1
      for i = 1, dirCount do
        local sz = tonumber(dirs[i].size) or 0
        if sz > maxSize then maxSize = sz end
      end
      local rowY = dy + 44
      for i = 1, dirCount do
        local d = dirs[i]
        local sz = tonumber(d.size) or 0
        local pathTxt = tostring(d.folder or "")
        local bx = PAD + 16
        draw.text(bx, rowY + 4, fmt.clip(pathTxt, math.max(100, innerW - 240)), { size = "dim", color = TEXT })
        local barX = bx + math.max(140, innerW - 240 - 40)
        -- 目录行右侧：大小 + 细进度条
        local rightW = 150
        local barW = 74
        draw.rect(w - PAD - rightW, rowY + 9, barW, 6, { color = BG, radius = 3 })
        draw.rect(w - PAD - rightW, rowY + 9, math.max(3, barW * (sz / maxSize)), 6, { color = TEAL, alpha = 0.75, radius = 3 })
        draw.text(w - PAD - 16, rowY + 4, fmt.size(sz) .. " · " .. fmt.num(d.count or 0) .. " 项",
                  { size = "tiny", color = TEXT_DIM, align = "right" })
        rowY = rowY + 32
      end
    end
  end

  if hm_err ~= "" then
    draw.text(PAD + 2, h - 22, hm_err, { size = "tiny", color = CORAL })
  end
end

local function drawGallery(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  local cols, cardW = gridGeom(view)
  local heroY, HERO_H, titleY, gridTop = galleryTops(view)
  local rows = math.ceil(math.max(hm_total, 1) / cols)
  local contentH = math.min(1e9, gridTop + rows * (CARD_H + CARD_GAP) + 18)
  if contentH < h then contentH = h end
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = BG })

  local kcol = (hm_kind == "全部") and TEAL or kindColor(hm_kind)
  local ksoft = (hm_kind == "全部") and "#DDF1EC" or kindSoft(hm_kind)
  local innerW = w - PAD * 2
  local stats = hm_stats

  -- ── 画廊页头横幅 ────────────────────────────────────────────
  local hy = heroY - sy
  if hy + HERO_H > TAB_H then
    draw.rect(PAD, hy, innerW, HERO_H, { color = TEAL_DARK, radius = 16 })
    draw.rect(PAD + 0.5, hy + 0.5, innerW - 1, HERO_H - 1, { color = kcol, alpha = 0.45, fill = false, width = 1, radius = 16 })
    draw.circle(PAD + innerW - 42, hy + 18, 52, { color = kcol, alpha = 0.12 })
    draw.circle(PAD + innerW - 86, hy + 78, 34, { color = GOLD, alpha = 0.10 })

    -- 左侧类别标识
    draw.rect(PAD + 16, hy + 20, 52, 52, { color = "#FFFFFF", alpha = 0.10, radius = 14 })
    draw.rect(PAD + 16, hy + 20, 52, 52, { color = kcol, alpha = 0.22, radius = 14 })
    draw.text(PAD + 42, hy + 37, KIND_GLYPH[hm_kind] or "媒", { size = "row", color = "#FFF8EC", align = "center" })

    local tx = PAD + 82
    local title = (hm_kind == "全部") and "全部媒体" or hm_kind
    local titleTxt = title
    if hm_kind ~= "全部" and KIND_SUBTITLE[hm_kind] then
      titleTxt = title .. " · " .. KIND_SUBTITLE[hm_kind]
    end
    draw.text(tx, hy + 17, "FAMILY COLLECTION", { size = "tiny", color = "#8FD3C6" })
    draw.text(tx, hy + 32, fit(titleTxt, math.max(80, innerW - 150)), { size = "row", color = "#FFF9EE" })

    local sum = stats and stats.sum or { files = 0, sum = 0 }
    local unit = (hm_kind == "照片") and "张" or ((hm_kind == "音乐") and "首" or "项")
    local sub = "共 " .. fmt.num(hm_total) .. " " .. unit .. " · " .. fmt.size(sum.sum or 0)
    if (sum.files or 0) > 0 then
      sub = sub .. " · 平均 " .. fmt.size(math.floor((sum.sum or 0) / sum.files))
    end
    draw.text(tx, hy + 60, fit(sub, math.max(100, innerW - 150)), { size = "tiny", color = "#A9D2C8" })
    if stats then
      draw.text(tx, hy + 76, fit(mediaStatsLine(stats), math.max(100, innerW - 150)), { size = "tiny", color = "#84BDB2" })
    end
  end

  -- ── 列表标题（随内容滚动，不是吸顶）───────────────────────
  local ty = titleY - sy
  if ty + 22 > TAB_H and ty < h then
    draw.text(PAD + 2, ty, (hm_kind == "全部") and "全部媒体" or ("全部" .. hm_kind),
              { size = "dim", color = TEXT })
    draw.text(w - PAD - 2, ty + 1, "单击选中预览 · 双击打开 · 右键菜单 · 滚轮浏览全部",
              { size = "tiny", color = TEXT_FAINT, align = "right" })
  end

  if hm_total <= 0 then
    local ey = gridTop - sy + 6
    if ey < h then
      draw.rect(PAD, ey, innerW, 112, { color = PANEL, radius = 16 })
      draw.rect(PAD + 0.5, ey + 0.5, innerW - 1, 111, { color = BORDER, fill = false, width = 1, radius = 16 })
      draw.circle(PAD + 40, ey + 56, 18, { color = ksoft })
      draw.circle(PAD + 40, ey + 56, 5, { color = kcol })
      draw.text(PAD + 72, ey + 36, "这个分类暂时没有文件", { size = "row", color = TEXT })
      draw.text(PAD + 72, ey + 62, "换一个分类，或直接在顶部搜索框里换个关键词", { size = "dim", color = TEXT_DIM })
    end
    return
  end

  -- ── 实时虚拟卡片网格 ────────────────────────────────────────
  local firstRow = math.max(0, math.floor((sy - gridTop) / (CARD_H + CARD_GAP)))
  local lastRow = math.min(rows - 1, math.floor((sy + h - gridTop) / (CARD_H + CARD_GAP)) + 1)
  for ri = firstRow, lastRow do
    local y = gridTop + ri * (CARD_H + CARD_GAP) - sy
    if y + CARD_H > TAB_H and y < h then
      for ci = 0, cols - 1 do
        local idx = ri * cols + ci + 1
        if idx > hm_total then break end
        local f = files.get(idx - 1, "id,name,folder,ext,size,mtime,rating,isdir")
        if f then
          local ext = string.lower(f.ext or "")
          local fk = extKind(ext)
          local fcol = kindColor(fk)
          local fsoft = kindSoft(fk)
          local x = PAD + ci * (cardW + CARD_GAP)
          local hot = (hm_hover == idx)
          local selected = (selSet[f.id] == true)

          draw.rect(x, y, cardW, CARD_H, { color = hot and PANEL_HOVER or PANEL, radius = 14 })
          if selected then
            draw.rect(x, y, cardW, CARD_H, { color = kcol, alpha = 0.10, radius = 14 })
            draw.rect(x + 0.5, y + 0.5, cardW - 1, CARD_H - 1,
                      { color = kcol, fill = false, width = 1.7, radius = 14 })
          elseif hot then
            draw.rect(x, y, cardW, CARD_H, { color = fcol, alpha = 0.06, radius = 14 })
            draw.rect(x + 0.5, y + 0.5, cardW - 1, CARD_H - 1,
                      { color = fcol, fill = false, width = 1.3, radius = 14 })
          else
            draw.rect(x + 0.5, y + 0.5, cardW - 1, CARD_H - 1,
                      { color = BORDER, fill = false, width = 1, radius = 14 })
          end

          -- 封面块 + 真实系统图标
          local ix, iy = x + 12, y + 13
          draw.rect(ix, iy, 58, 58, { color = fsoft, radius = 13 })
          draw.circle(ix + 49, iy + 9, 3.5, { color = fcol, alpha = 0.4 })
          draw.icon(f.id, ix + 8, iy + 8, 42)

          -- 格式徽标
          local badge = (ext ~= "" and #ext <= 5) and string.upper(ext) or (f.isdir and "DIR" or "FILE")
          local bw = math.max(32, #badge * 7 + 12)
          local bxx = x + cardW - bw - 10
          draw.rect(bxx, y + 12, bw, 18, { color = fsoft, radius = 9 })
          draw.text(bxx + bw / 2, y + 15, badge, { size = "tiny", color = fcol, align = "center" })

          -- 名称（给右上角格式徽标让位；命中关键词同原生列表高亮）
          local tx = x + 80
          local nameW = math.max(30, cardW - 98 - bw)
          local kw = files.matches and files.matches(f.id) or nil
          draw.text(tx, y + 14, fmt.clip(f.name or "", nameW),
                    { size = "dim", color = selected and kcol or TEXT, highlight = kw and kw.name or nil })

          -- 类型 · 大小
          local kindLabel = (fk == "其他") and (f.isdir and "文件夹" or "文件") or (fk .. " · " .. (ext ~= "" and string.upper(ext) or "文件"))
          draw.text(tx, y + 38, fit(kindLabel .. " · " .. fmt.size(f.size or 0), math.max(40, cardW - 92)),
                    { size = "tiny", color = TEXT_DIM })

          -- 所在目录
          local folder = (f.folder and f.folder ~= "") and f.folder or "未知目录"
          draw.text(tx, y + 58, fmt.clip(folder, math.max(40, cardW - 92)),
                    { size = "tiny", color = TEXT_FAINT, highlight = kw and kw.folder or nil })

          -- 底部分隔与时间 / 评分
          draw.line(x + 12, y + CARD_H - 28, x + cardW - 12, y + CARD_H - 28, { color = BORDER, alpha = 0.6, width = 1 })
          draw.text(x + 12, y + CARD_H - 20, fmt.time(f.mtime or 0, "%Y-%m-%d %H:%M"),
                    { size = "tiny", color = TEXT_FAINT })
          local rating = f.rating or 0
          if rating > 0 and rating <= 100 then
            draw.text(x + cardW - 12, y + CARD_H - 20, "★ " .. string.format("%.1f", rating / 10),
                      { size = "tiny", color = GOLD, align = "right" })
          end
        end
      end
    end
  end
end

-- 顶部原生列头带：填充当前库/分类、数量占用与交互提示，避免整条空白
local function drawHeader(view, draw)
  local hh = view.headerHeight or 0
  if hh <= 0 then return end
  local hw = view.headerWidth or view.width
  local accent = (hm_mode ~= "home" and KIND_COLOR[hm_kind]) or TEAL
  draw.header.rect(0, 0, hw, hh, { color = "#EFE7D8" })
  draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = BORDER, width = 1 })
  draw.header.rect(12, hh / 2 - 5, 3, 10, { color = accent, radius = 1.5 })
  local hy = math.max(1, math.floor((hh - 15) / 2))

  local left, right = "", ""
  if hm_mode == "loading" then
    local label = (hm_kind == "总览") and "全库总览" or hm_kind
    left = "家庭媒体库 · 正在整理" .. label .. "…"
    right = "已交给引擎重新检索"
  elseif hm_mode == "home" then
    local stats = hm_stats
    local mediaN, mediaSize = 0, 0
    if stats then
      for _, k in ipairs({ "照片", "视频", "音乐" }) do
        mediaN = mediaN + stats.cats[k].n
        mediaSize = mediaSize + stats.cats[k].size
      end
    end
    left = "家庭媒体库 · 全库总览 · 媒体 " .. fmt.num(mediaN) .. " 项 / " .. fmt.size(mediaSize)
    if hw >= 620 and stats then
      right = "照片 " .. fmt.num(stats.cats["照片"].n) ..
              " · 视频 " .. fmt.num(stats.cats["视频"].n) ..
              " · 音乐 " .. fmt.num(stats.cats["音乐"].n)
    end
  else
    local label = (hm_kind == "全部") and "全部媒体" or hm_kind
    local sizeTxt = ""
    if hm_stats then
      local c = hm_stats.cats[hm_kind]
      if hm_kind ~= "全部" and c and c.size and c.size > 0 then
        sizeTxt = " / " .. fmt.size(c.size)
      end
    end
    left = "家庭媒体库 · " .. label .. " · 共 " .. fmt.num(hm_total) .. " 项" .. sizeTxt
    if hw >= 540 then
      right = "单击选中预览 · 双击打开 · 右键菜单"
    end
  end

  if right ~= "" then
    draw.header.text(hw - 14, hy, right, { size = "tiny", color = TEXT_DIM, align = "right" })
    left = fit(left, math.max(80, hw - 34 - fmt.width(right)))
  else
    left = fit(left, math.max(80, hw - 38))
  end
  draw.header.text(24, hy, left, { size = "dim", color = INK })
end

local function drawLoading(view, draw)
  local w, h = view.width, view.height
  draw.viewport(math.max(h, h))
  draw.rect(0, 0, w, h, { color = BG })
  local cx, cy = w / 2, h / 2 - 10
  local col = kindColor(hm_kind)
  draw.circle(cx, cy, 34, { color = col, alpha = 0.12 })
  draw.circle(cx, cy, 24, { color = col, alpha = 0.18, fill = false, width = 2 })
  draw.circle(cx, cy, 10, { color = col, alpha = 0.85 })
  local label = (hm_kind == "总览") and "全库总览" or hm_kind
  draw.text(cx, cy + 48, "正在整理" .. label .. "…", { size = "row", color = TEXT, align = "center" })
  draw.text(cx, cy + 76, "已交给引擎重新检索，完成后自动呈现", { size = "dim", color = TEXT_DIM, align = "center" })
end

render = function(view, draw, files)
  local w, h = view.width, view.height
  drawHeader(view, draw)
  if hm_mode == "loading" then
    drawLoading(view, draw)
  elseif hm_mode == "home" then
    drawHome(view, draw)
  else
    drawGallery(view, draw, files)
  end
  -- 顶部页签独立固定层：滚动等待新帧时旧内容预平移，页签保持不动不闪烁
  draw.fixed()
  drawNav(view, draw)
end

function on_search(files, view, draw)
  -- 搜索只刷新数据，不替用户改页签：当前选中的分类（总览 / 照片 / 视频 / 音乐）跨搜索保留，
  -- 只有用户自己点顶部页签才会切换（openKind），避免输入关键词时画面突然跳到别的分类。
  hm_total = files.count()
  hm_hover = 0
  hm_err = ""
  hm_mode = (hm_kind == "总览") and "home" or "gallery"

  if hm_total <= 0 then
    hm_sum = nil
    hm_stats = summarizeMedia(nil)
  else
    hm_sum = files.summary()
    hm_stats = summarizeMedia(hm_sum)
    -- 分类占比（照片/视频/音乐 在媒体总量中的占比）
    local mediaTotal = hm_stats.cats["照片"].n + hm_stats.cats["视频"].n + hm_stats.cats["音乐"].n
    for _, kind in ipairs({ "照片", "视频", "音乐" }) do
      if mediaTotal > 0 then
        hm_stats.cats[kind].pct = "媒体占比 " .. fmt.pct(hm_stats.cats[kind].n, mediaTotal, 0)
      else
        hm_stats.cats[kind].pct = ""
      end
    end
  end
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  local files = files
  if ev.type == "scroll" or ev.type == "resize" then
    if hm_hover ~= 0 then hm_hover = 0 end
    render(view, draw, files)
    return
  end

  if ev.type == "move" then
    local tab = tabAt(view, ev.x or 0, ev.y or 0)
    if tab then
      local changed = (hm_tabHover ~= tab)
      hm_tabHover = tab
      local cardChanged = false
      if hm_hover ~= 0 then hm_hover = 0; cardChanged = true end
      if changed or cardChanged then render(view, draw, files) end
      return
    end
    if hm_tabHover ~= "" then hm_tabHover = "" end

    if (ev.y or 0) < TAB_H then
      if hm_hover ~= 0 then hm_hover = 0; render(view, draw, files) end
      return
    end

    if hm_mode == "home" then
      local idx = 0
      local k = catCardAt(view, ev.x or 0, ev.y or 0)
      if k == "照片" then idx = 1 elseif k == "视频" then idx = 2 elseif k == "音乐" then idx = 3 end
      if idx ~= hm_hover then hm_hover = idx; render(view, draw, files) end
      return
    elseif hm_mode == "gallery" then
      local idx = idxAt(view, ev.x or 0, ev.y or 0)
      if idx ~= hm_hover then hm_hover = idx; render(view, draw, files) end
      return
    end
    return
  end

  if ev.type == "leave" then
    if hm_hover ~= 0 or hm_tabHover ~= "" then
      hm_hover = 0; hm_tabHover = ""
      render(view, draw, files)
    end
    return
  end

  if ev.type == "click" then
    local tab = tabAt(view, ev.x or 0, ev.y or 0)
    if tab then
      local current = (hm_mode == "home" and tab == "总览") or ((hm_mode == "gallery" or hm_mode == "loading") and hm_kind == tab)
      if not current then openKind(tab, view, draw) end
      return
    end
    if (ev.y or 0) < TAB_H then return end

    if hm_mode == "home" then
      local k = catCardAt(view, ev.x or 0, ev.y or 0)
      if k ~= "" then openKind(k, view, draw) end
      return
    elseif hm_mode == "gallery" then
      local idx = idxAt(view, ev.x or 0, ev.y or 0)
      if idx > 0 then
        local f = files.get(idx - 1, "id")
        if f then
          if ev.ctrl then
            local cur = files.selectedSet and files.selectedSet() or {}
            pcall(files.select, f.id, cur[f.id] and "移除" or "追加")
          else
            pcall(files.select, f.id)
          end
        end
      else
        local ids = files.selected and files.selected() or {}
        if #ids > 0 then pcall(files.select, ids, "移除") end
      end
      render(view, draw, files)
      return
    end
    return
  end

  if ev.type == "right_click" then
    if (ev.y or 0) < TAB_H then return end
    if hm_mode == "gallery" then
      local idx = idxAt(view, ev.x or 0, ev.y or 0)
      if idx > 0 then
        local f = files.get(idx - 1, "id")
        if f then
          if files.menu then pcall(files.menu, f.id, ev.x, ev.y) end
          render(view, draw, files)
        end
      end
    end
    return
  end

  if ev.type == "dblclick" then
    if (ev.y or 0) < TAB_H then return end
    if hm_mode == "gallery" then
      local idx = idxAt(view, ev.x or 0, ev.y or 0)
      if idx > 0 then
        local f = files.get(idx - 1, "id")
        if f and files.open then pcall(files.open, f.id) end
      end
    end
    return
  end
end