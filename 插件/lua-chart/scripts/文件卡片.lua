-- 文件卡片：@图表:文件卡片.lua
-- 实时虚拟卡片网格：按引擎结果索引现取可见项，真实系统图标 + 悬停/选中高亮 + 单击预览 + 双击打开 + 右键菜单
card_total = card_total or 0
card_hover = card_hover or 0

local PAD, GAP, CARD_H, TOP = 18, 12, 88, 14
local MIN_CARD_W = 205

local function gridGeom(view)
  local w = view.width
  local cols = math.max(1, math.floor((w - PAD * 2 + GAP) / MIN_CARD_W))
  local cardW = math.floor((w - PAD * 2 - (cols - 1) * GAP) / cols)
  return cols, cardW
end

local function idxAt(view, x, y)
  local cols, cardW = gridGeom(view)
  local cy = (y + (view.scrollY or 0)) - TOP
  if cy < 0 then return 0 end
  local ri = math.floor(cy / (CARD_H + GAP))
  local inRow = cy - ri * (CARD_H + GAP)
  if inRow < 0 or inRow > CARD_H then return 0 end
  local ci = math.floor((x - PAD) / (cardW + GAP))
  if ci < 0 or ci >= cols then return 0 end
  local cx = x - (PAD + ci * (cardW + GAP))
  if cx < 0 or cx > cardW then return 0 end
  local idx = ri * cols + ci + 1
  if idx < 1 or idx > card_total then return 0 end
  return idx
end

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  local cols, cardW = gridGeom(view)
  local rows = math.ceil(card_total / cols)
  local contentH = math.min(1e9, TOP + rows * (CARD_H + GAP) + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "文件卡片 · 共 " .. fmt.num(card_total) .. " 项 · 实时读取",
                     { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "单击选中预览 · 双击打开 · 右键菜单",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  if card_total <= 0 then
    draw.text(w / 2, math.max(40, h / 2 - 12), "（没有结果）",
              { size = "dim", color = "textDim", align = "center" })
    return
  end

  local firstRow = math.max(0, math.floor((sy - TOP) / (CARD_H + GAP)))
  local lastRow = math.min(rows - 1, math.floor((sy + h - TOP) / (CARD_H + GAP)) + 1)
  for ri = firstRow, lastRow do
    local y = TOP + ri * (CARD_H + GAP) - sy
    for ci = 0, cols - 1 do
      local idx = ri * cols + ci + 1
      if idx > card_total then break end
      local f = files.get(idx - 1, "id,name,folder,ext,size,mtime,isdir,rating")
      if not f then break end
      local x = PAD + ci * (cardW + GAP)
      local hot = (card_hover == idx)
      local selected = selSet[f.id] == true

      draw.rect(x, y, cardW, CARD_H, { color = "panel2", radius = 12 })
      if hot or selected then
        draw.rect(x, y, cardW, CARD_H,
                  { color = "accent", alpha = selected and 0.20 or 0.10, radius = 12 })
        draw.rect(x + 0.5, y + 0.5, cardW - 1, CARD_H - 1,
                  { color = selected and "accent" or "borderStrong", fill = false,
                    width = selected and 1.8 or 1.1, radius = 12 })
        if selected then
          draw.rect(x + 1, y + 18, 3, CARD_H - 36, { color = "accent", radius = 1.5 })
        end
      else
        draw.rect(x + 0.5, y + 0.5, cardW - 1, CARD_H - 1,
                  { color = "border", fill = false, width = 1, radius = 12 })
      end

      -- 真实系统文件图标（宿主异步取图；未就绪先出占位图，随后自动刷新）
      local ix, iy = x + 14, y + math.floor((CARD_H - 42) / 2)
      draw.rect(ix - 3, iy - 3, 48, 48, { color = "panel", alpha = 0.55, radius = 10 })
      draw.icon(f.id, ix, iy, 42)

      local tx = x + 68
      local textW = cardW - 68 - 12
      local ext = string.lower(f.ext or "")
      local rating = f.rating or 0
      local hasScore = (rating > 0 and rating <= 100)
      if hasScore then textW = cardW - 68 - 60 end

      local kw = files.matches and files.matches(f.id) or nil
      local nameCol = selected and "accent" or (hot and "text" or "text")
      draw.text(tx, y + 13, fmt.clip(f.name or "", math.max(40, textW)),
                { size = "dim", color = nameCol, highlight = kw and kw.name or nil })

      local kind = "文件"
      if f.isdir then
        kind = "文件夹"
      elseif ext ~= "" then
        kind = string.upper(ext) .. " 文件"
      end
      draw.text(tx, y + 36, fmt.clip(fmt.size(f.size or 0) .. " · " .. kind, math.max(40, cardW - 80)),
                { size = "dim", color = "textDim" })

      draw.text(tx, y + 58, fmt.time(f.mtime or 0),
                { size = "tiny", color = "textDim" })

      if hasScore then
        draw.text(x + cardW - 12, y + 13, "★ " .. string.format("%.1f", rating / 10),
                  { size = "tiny", color = "warn", align = "right" })
      end
    end
  end
end

function on_search(files, view, draw)
  card_total = files.count()
  card_hover = 0
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  local files = files
  if ev.type == "scroll" or ev.type == "resize" then
    if card_hover ~= 0 then card_hover = 0 end
    render(view, draw, files)
    return
  end
  if ev.type == "move" then
    local idx = idxAt(view, ev.x, ev.y)
    if idx ~= card_hover then
      card_hover = idx
      render(view, draw, files)
    end
    return
  end
  if ev.type == "leave" then
    if card_hover ~= 0 then
      card_hover = 0
      render(view, draw, files)
    end
    return
  end
  if ev.type == "click" then
    local idx = idxAt(view, ev.x, ev.y)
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
  if ev.type == "right_click" then
    local idx = idxAt(view, ev.x, ev.y)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f then
        if files.menu then pcall(files.menu, f.id, ev.x, ev.y) end
        render(view, draw, files)
      end
    end
    return
  end
  if ev.type == "dblclick" then
    local idx = idxAt(view, ev.x, ev.y)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f and files.open then pcall(files.open, f.id) end
    end
    return
  end
end