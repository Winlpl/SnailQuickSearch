-- 琉璃画廊：@图表:琉璃画廊.lua
-- 视觉系卡片画廊（默认网格样式的替代样式）：实时虚拟网格只取可见卡片，底部详情停靠栏
-- 交互：滚轮/拖动实时浏览全部结果，悬停高亮，点击卡片选中并刷新右侧预览，双击打开，右键菜单

glass_hover = glass_hover or 0
glass_sel_idx = glass_sel_idx or 0
glass_total = glass_total or 0

local PAD = 16
local CARD_H = 158
local CARD_GAP = 12
local DOCK_H = 62
local GRID_TOP = 64
local LIVE_FIELDS = "id,name,folder,size,mtime,isdir,ext,rating"
local BADGE = { jpeg = "JPG", html = "HTM", docx = "DOC", xlsx = "XLS", pptx = "PPT", webp = "WEB", tiff = "TIF", mpeg = "MPG" }
local function badgeText(isDir, ext)
  if isDir then return "DIR" end
  local e = string.lower(ext or "")
  if e == "" then return "BIN" end
  return BADGE[e] or string.upper(string.sub(e, 1, 3))
end
local SIZE_REF = 4 * 1024 * 1024 * 1024

local COVER = {
  ["视频"] = "#7F1D1D", ["图片"] = "#065F46", ["文档"] = "#1E3A8A",
  ["音频"] = "#581C87", ["压缩包"] = "#78350F", ["程序"] = "#164E63", ["其他"] = "#334155",
  ["文件夹"] = "#78350F",
}
local SOFT = {
  ["视频"] = "#FCA5A5", ["图片"] = "#6EE7B7", ["文档"] = "#93C5FD",
  ["音频"] = "#D8B4FE", ["压缩包"] = "#FCD34D", ["程序"] = "#67E8F9", ["其他"] = "#CBD5E1",
  ["文件夹"] = "#FDE68A",
}
local EXT_CAT = {}
local function addExts(cat, list)
  for e in string.gmatch(list, "%S+") do EXT_CAT[e] = cat end
end
addExts("视频", "mp4 mkv avi mov wmv flv webm m4v ts rmvb mpg mpeg 3gp")
addExts("图片", "jpg jpeg png gif bmp webp svg ico tif tiff psd heic raw cr2 nef")
addExts("文档", "pdf doc docx xls xlsx ppt pptx txt md rtf odt csv epub wps")
addExts("音频", "mp3 wav flac aac ogg m4a wma ape mid midi")
addExts("压缩包", "zip rar 7z tar gz bz2 xz iso cab tgz")
addExts("程序", "exe msi bat cmd com scr dll sys ps1 vbs jar apk ipa app dmg deb rpm sh")

local fit = fmt.clip

local function gridGeom(w)
  local minW = (w >= 760) and 210 or ((w >= 500) and 180 or 158)
  local cols = math.max(1, math.floor((w - PAD * 2 + CARD_GAP) / (minW + CARD_GAP)))
  local cardW = math.floor((w - PAD * 2 - (cols - 1) * CARD_GAP) / cols)
  return cols, cardW
end

local function cardAt(view, x, y, total)
  local w = view.width
  local h = view.height or 0
  if y >= h - DOCK_H then return 0 end
  local sy = view.scrollY or 0
  local cy = sy + y
  if cy < GRID_TOP then return 0 end
  local cols, cardW = gridGeom(w)
  local ri = math.floor((cy - GRID_TOP) / (CARD_H + CARD_GAP))
  local ci = math.floor((x - PAD) / (cardW + CARD_GAP))
  if ci < 0 or ci >= cols then return 0 end
  local lx = x - (PAD + ci * (cardW + CARD_GAP))
  local ly = cy - (GRID_TOP + ri * (CARD_H + CARD_GAP))
  if lx < 0 or lx > cardW or ly < 0 or ly > CARD_H then return 0 end
  local idx = ri * cols + ci + 1
  if idx < 1 or idx > total then return 0 end
  return idx
end

local function drawDock(view, draw, selSet)
  local w, h = view.width, view.height or 0
  local dockY = h - DOCK_H
  draw.rect(0, dockY, w, DOCK_H, { color = "panel" })
  draw.line(0, dockY, w, dockY, { color = "border", width = 1 })
  local rec = nil
  if glass_sel_idx > 0 then
    local cand = files.get(glass_sel_idx - 1, LIVE_FIELDS)
    if cand and selSet and selSet[cand.id] then rec = cand end
  end
  if rec then
    local ext = string.lower(rec.ext or "")
    local isDir = rec.isdir and true or false
    local cat = isDir and "文件夹" or (EXT_CAT[ext] or "其他")
    local coverCol = COVER[cat] or COVER["其他"]
    local softCol = SOFT[cat] or SOFT["其他"]
    draw.rect(14, dockY + 12, 3, DOCK_H - 24, { color = softCol, radius = 1.5 })
    local tx, ty = 26, dockY + math.floor((DOCK_H - 34) / 2)
    draw.rect(tx, ty, 34, 34, { color = coverCol, alpha = 0.55, radius = 9 })
    draw.icon(rec.id, tx + 2, ty + 2, 30)
    local metaW = math.min(260, math.max(120, math.floor(w * 0.38)))
    local nameW = math.max(60, w - 72 - 16 - metaW - 14)
    local rkw = files.matches and files.matches(rec.id) or nil
    draw.text(72, dockY + 10, fit(rec.name or "", nameW),
              { size = "dim", color = "text", highlight = rkw and rkw.name or nil })
    draw.text(72, dockY + 28, fit((rec.folder and rec.folder ~= "") and rec.folder or "未知目录", nameW),
              { size = "tiny", color = "textDim", highlight = rkw and rkw.folder or nil })
    local meta1 = (isDir and "文件夹" or fmt.size(rec.size or 0)) .. " · " .. fmt.time(rec.mtime or 0, "%Y-%m-%d %H:%M")
    local rating = rec.rating or 0
    if rating > 0 and rating <= 100 then meta1 = meta1 .. " · ★ " .. string.format("%.1f", rating / 10) end
    draw.text(w - 16, dockY + 10, fit(meta1, metaW), { size = "dim", color = "textDim", align = "right" })
    draw.text(w - 16, dockY + 29, "已选中 · 右侧预览已联动", { size = "tiny", color = softCol, align = "right" })
  else
    draw.circle(31, dockY + DOCK_H / 2, 12, { color = "#8B5CF6", alpha = 0.16 })
    draw.circle(31, dockY + DOCK_H / 2, 4, { color = "#8B5CF6", alpha = 0.9 })
    draw.text(52, dockY + 22, fit("实时读取当前结果 · 点击卡片预览 · 双击打开 · 右键菜单", math.max(80, w - 72)),
              { size = "tiny", color = "textDim" })
  end
end

local function render(view, draw)
  local w, h = view.width, view.height or 0
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  local cols, cardW = gridGeom(w)
  local n = math.max(0, glass_total)
  local rowCount = math.ceil(n / cols)
  local innerW = w - PAD * 2
  local naturalH = GRID_TOP + math.max(1, rowCount) * (CARD_H + CARD_GAP) + DOCK_H + 8
  local contentH = math.max(naturalH, h)

  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    draw.header.rect(0, 0, hw, hh, { color = "#171129" })
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "#A78BFA", alpha = 0.55, width = 1 })
    draw.header.rect(12, hh / 2 - 5, 3, 10, { color = "#A78BFA", radius = 1.5 })
    local hy = math.max(1, math.floor((hh - 15) / 2))
    draw.header.text(24, hy,
                     fit("琉璃画廊 · 全部 " .. fmt.num(n) .. " 项 · 实时读取", math.max(100, hw - 250)),
                     { size = "dim", color = "#EDE9FE" })
    if hw >= 480 then
      draw.header.text(hw - 14, hy, "点卡片预览 · 双击打开 · 右键菜单", { size = "tiny", color = "#A5B4FC", align = "right" })
    end
  end

  -- ── 页面标题（随内容滚动；滚出视口后不再绘制，避免压在卡片上）────────
  local ty = 14 - sy
  if ty + 52 > 0 then
    draw.rect(18, ty, 3, 34, { color = "#8B5CF6", radius = 1.5 })
    draw.text(30, ty - 2, "琉璃画廊", { size = "row", color = "text" })
    local sub = "把全部搜索结果陈列成一面会呼吸的画廊 · 随滚动实时取可见卡片"
    local subMax = w >= 680 and (innerW - 250) or (innerW - 44)
    draw.text(30, ty + 18, fit(sub, math.max(80, subMax)), { size = "tiny", color = "textDim" })
    if w >= 680 then
      draw.text(w - PAD, ty - 1, "全部 " .. fmt.num(n) .. " 项", { size = "dim", color = "textDim", align = "right" })
      draw.text(w - PAD, ty + 17, "引擎结果实时读取 · 滚动即取", { size = "tiny", color = "textFaint", align = "right" })
    end
  end

  -- ── 卡片网格（只画视口内可见区；每张卡现取引擎结果）────────
  if n == 0 then
    local ey = GRID_TOP - sy + 4
    draw.rect(PAD, ey, innerW, 128, { color = "panel", radius = 14 })
    draw.rect(PAD + 0.5, ey + 0.5, innerW - 1, 127, { color = "border", fill = false, width = 1, radius = 14 })
    draw.circle(PAD + 46, ey + 64, 18, { color = "#8B5CF6", alpha = 0.16 })
    draw.circle(PAD + 46, ey + 64, 5, { color = "#8B5CF6", alpha = 0.85 })
    draw.text(PAD + 78, ey + 42, "没有搜索结果", { size = "row", color = "text" })
    draw.text(PAD + 78, ey + 66, "换一个关键词或去掉筛选条件再试", { size = "tiny", color = "textDim" })
  else
    local firstRow = math.max(0, math.floor((sy - GRID_TOP) / (CARD_H + CARD_GAP)))
    local lastRow = math.min(rowCount - 1, math.floor((sy + h - GRID_TOP) / (CARD_H + CARD_GAP)) + 1)
    for ri = firstRow, lastRow do
      local ry = GRID_TOP + ri * (CARD_H + CARD_GAP) - sy
      for ci = 0, cols - 1 do
        local idx = ri * cols + ci + 1
        if idx > n then break end
        local f = files.get(idx - 1, LIVE_FIELDS)
        if f then
          local x = PAD + ci * (cardW + CARD_GAP)
          local hov = (idx == glass_hover)
          local selected = (selSet[f.id] == true)
          draw.rect(x, ry, cardW, CARD_H, { color = hov and "panel2" or "panel", radius = 14 })
          if selected then
            draw.rect(x, ry, cardW, CARD_H, { color = "#8B5CF6", alpha = 0.11, radius = 14 })
            draw.rect(x + 0.5, ry + 0.5, cardW - 1, CARD_H - 1, { color = "#8B5CF6", alpha = 0.9, fill = false, width = 1.6, radius = 14 })
            draw.rect(x + 1, ry + 18, 3, CARD_H - 36, { color = "#8B5CF6", radius = 1.5 })
          elseif hov then
            draw.rect(x + 0.5, ry + 0.5, cardW - 1, CARD_H - 1, { color = "accent", alpha = 0.55, fill = false, width = 1, radius = 14 })
          else
            draw.rect(x + 0.5, ry + 0.5, cardW - 1, CARD_H - 1, { color = "border", fill = false, width = 1, radius = 14 })
          end

          local ext = string.lower(f.ext or "")
          local isDir = f.isdir and true or false
          local cat = isDir and "文件夹" or (EXT_CAT[ext] or "其他")
          local coverCol = COVER[cat] or COVER["其他"]
          local softCol = SOFT[cat] or SOFT["其他"]
          local cx, cy, cw, ch = x + 6, ry + 6, cardW - 12, 72
          draw.rect(cx, cy, cw, ch, { color = coverCol, radius = 10 })
          if cw > 92 then
            local rr = math.min(40, ch * 0.55)
            draw.circle(cx + cw - 16 - rr, cy + ch - 8 - rr, rr, { color = "#FFFFFF", alpha = 0.07 })
            draw.circle(cx + cw - 30, cy + 24, math.min(21, cw * 0.13), { color = softCol, alpha = 0.22, fill = false, width = 1.2 })
            draw.circle(cx + cw - 20, cy + 16, 3, { color = softCol, alpha = 0.6 })
            draw.line(cx + 8, cy + ch - 8, cx + math.min(cw - 54, 104), cy + 8, { color = "#FFFFFF", alpha = 0.07, width = 1 })
          end
          local tx, ty, tw, th = cx + 10, cy + 14, 44, 42
          draw.rect(tx, ty, tw, th, { color = "#FFFFFF", alpha = 0.12, radius = 10 })
          draw.rect(tx + 0.5, ty + 0.5, tw - 1, th - 1, { color = "#FFFFFF", alpha = 0.22, fill = false, width = 1, radius = 10 })
          draw.icon(f.id, tx + 4, ty + 3, 36)

          local pillW = fmt.width(cat) + 14
          local px, py = cx + cw - 8 - pillW, cy + 6
          draw.rect(px, py, pillW, 18, { color = "#000000", alpha = 0.28, radius = 9 })
          draw.text(px + pillW / 2, py + 3, cat, { size = "tiny", color = "#FFFFFF", align = "center" })
          local rating = f.rating or 0
          if rating > 0 and rating <= 100 then
            draw.text(cx + cw - 10, cy + ch - 19, "★ " .. string.format("%.1f", rating / 10),
                      { size = "tiny", color = "#FDE68A", align = "right" })
          end

          local kw = files.matches and files.matches(f.id) or nil
          draw.text(x + 12, ry + 84, fit(f.name or "", cardW - 24),
                    { size = "dim", color = "text", highlight = kw and kw.name or nil })
          draw.text(x + 12, ry + 102, fit((f.folder and f.folder ~= "") and f.folder or "未知目录", cardW - 24),
                    { size = "tiny", color = "textDim", highlight = kw and kw.folder or nil })

          draw.text(x + 12, ry + 124, isDir and "文件夹" or fmt.size(f.size or 0), { size = "tiny", color = "textDim" })
          local timeTxt = fmt.time(f.mtime or 0, cardW < 190 and "%m-%d" or "%m-%d %H:%M")
          draw.text(x + cardW - 12, ry + 124, timeTxt, { size = "tiny", color = "textFaint", align = "right" })

          local barW = cardW - 24
          draw.rect(x + 12, ry + 146, barW, 3, { color = "border", alpha = 0.42, radius = 1.5 })
          if not isDir then
            local size = f.size or 0
            local frac = math.log(1 + size) / math.log(1 + SIZE_REF)
            if frac < 0 then frac = 0 elseif frac > 1 then frac = 1 end
            frac = frac ^ 2
            if frac > 0 then
              draw.rect(x + 12, ry + 146, math.min(barW, math.max(3, barW * frac)), 3, { color = softCol, alpha = 0.9, radius = 1.5 })
            end
          end
        end
      end
    end
  end

  -- 底部信息 dock 放固定层：滚动等待新帧时卡片预平移，dock 保持不动不闪烁
  draw.fixed()
  drawDock(view, draw, selSet)
end

function on_search(files, view, draw)
  glass_total = files.count()
  glass_hover = 0
  glass_sel_idx = 0
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  local n = math.max(0, glass_total)
  if ev.type == "scroll" or ev.type == "resize" then
    glass_hover = 0
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local idx = cardAt(view, ev.x or 0, ev.y or 0, n)
    if idx ~= glass_hover then
      glass_hover = idx
      render(view, draw)
    end
    return
  end
  if ev.type == "leave" then
    if glass_hover ~= 0 then
      glass_hover = 0
      render(view, draw)
    end
    return
  end
  if ev.type == "click" then
    local idx = cardAt(view, ev.x or 0, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, LIVE_FIELDS)
      if f then
        glass_hover = idx
        if ev.ctrl then
          local cur = files.selectedSet and files.selectedSet() or {}
          pcall(files.select, f.id, cur[f.id] and "移除" or "追加")
        else
          pcall(files.select, f.id)
        end
        local cur = files.selectedSet and files.selectedSet() or {}
        if cur[f.id] then glass_sel_idx = idx elseif glass_sel_idx == idx then glass_sel_idx = 0 end
        render(view, draw)
      end
    else
      local ids = files.selected and files.selected() or {}
      if #ids > 0 then pcall(files.select, ids, "移除") end
      glass_sel_idx = 0
      render(view, draw)
    end
    return
  end
  if ev.type == "right_click" then
    local idx = cardAt(view, ev.x or 0, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f then
        if files.menu then pcall(files.menu, f.id, ev.x, ev.y) end
        local cur = files.selectedSet and files.selectedSet() or {}
        if cur[f.id] then glass_sel_idx = idx elseif glass_sel_idx == idx then glass_sel_idx = 0 end
        render(view, draw)
      end
    end
    return
  end
  if ev.type == "dblclick" then
    local idx = cardAt(view, ev.x or 0, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f and files.open then pcall(files.open, f.id) end
    end
    return
  end
end