-- 重名文件：@图表:重名文件.lua
-- 输入文件名回车，用引擎检索全部同名副本；结果按引擎索引实时虚表绘制（不采样）
-- 系统图标 + 名称/所在目录/大小/修改时间 + 悬停高亮 + 选中态 + 点击预览
dup_q = dup_q or ""
dup_total = dup_total or 0
dup_hover = dup_hover or 0
dup_sel = dup_sel or -1
dup_btnHot = dup_btnHot or false
dup_msg = dup_msg or ""

local BAR_H = 56
local ROW_H = 34
local TOP = 64
local PAD_X = 14

local function btnRect(view)
  local bw = 72
  return view.width - PAD_X - bw, 13, bw, 30
end

local function doSearch()
  local q = string.gsub(dup_q or "", "^%s*(.-)%s*$", "%1")
  if q == "" then
    dup_msg = "请输入要查找的文件名（如 report.pdf / *.mp4）"
    return false
  end
  local ok, err = pcall(search.run, q)
  if not ok then
    dup_msg = "搜索失败：" .. tostring(err)
    return false
  end
  dup_msg = "已按引擎搜索：" .. q
  return true
end

local function colLayout(view)
  local w = view.width
  local sizeW = 84
  local timeW = (w >= 640) and 132 or 0
  local nameW = math.max(110, math.min(280, math.floor((w - 100) * 0.36)))
  local folderX = 46 + nameW + 12
  local folderW = math.max(60, w - folderX - sizeW - timeW - 22)
  local sizeX = w - 18 - timeW - 8
  local timeX = w - 18
  return nameW, folderX, folderW, sizeX, sizeW, timeX, timeW
end

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local contentH = math.min(1e9, TOP + math.max(dup_total, 1) * ROW_H + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy,
      fmt.clip("重名文件 · 共 " .. fmt.num(dup_total) .. " 项 · 输入文件名查找全部同名副本",
               math.max(80, hw - 180)),
      { size = "dim", color = "text" })
    if hw >= 480 then
      draw.header.text(hw - 14, hy, "回车或点「搜索」执行引擎检索 · 点击行预览",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  local nameW, folderX, folderW, sizeX, sizeW, timeX, timeW = colLayout(view)

  if dup_total <= 0 then
    draw.text(w / 2, math.max(TOP + 60, h / 2), "（没有结果）",
              { size = "dim", color = "textDim", align = "center" })
  else
    local first = math.max(1, math.floor((sy - TOP) / ROW_H) + 1)
    local last = math.min(dup_total, math.ceil((sy + h - TOP) / ROW_H) + 1)
    for i = first, last do
      local f = files.get(i - 1, "id,name,folder,ext,size,mtime")
      if not f then break end
      local ry = TOP + (i - 1) * ROW_H - sy
      local selected = (dup_sel == f.id)
      local hot = (dup_hover == i)
      if selected then
        draw.rect(8, ry, w - 16, ROW_H - 3, { color = "accent", alpha = 0.18, radius = 7 })
        draw.rect(8.5, ry + 0.5, w - 17, ROW_H - 4,
                  { color = "accent", fill = false, width = 1.2, radius = 7 })
      elseif hot then
        draw.rect(8, ry, w - 16, ROW_H - 3, { color = "accent", alpha = 0.09, radius = 7 })
        draw.rect(8.5, ry + 0.5, w - 17, ROW_H - 4,
                  { color = "borderStrong", fill = false, width = 1, radius = 7 })
      elseif i % 2 == 0 then
        draw.rect(8, ry, w - 16, ROW_H - 3, { color = "panel2", alpha = 0.55, radius = 7 })
      end
      draw.icon(f.id, 16, ry + 6, 22)
      draw.text(46, ry + 8, fmt.clip(f.name or "", math.max(60, nameW)),
                { size = "dim", color = selected and "accent" or "text" })
      draw.text(folderX, ry + 8, fmt.clip(f.folder or "", math.max(40, folderW)),
                { size = "dim", color = "textDim" })
      draw.text(sizeX, ry + 8, fmt.size(f.size or 0),
                { size = "dim", color = "textDim", align = "right" })
      if timeW > 0 then
        draw.text(timeX, ry + 8, fmt.time(f.mtime or 0),
                  { size = "dim", color = "textDim", align = "right" })
      end
    end
  end

  -- 固定顶部检索条
  draw.rect(0, 0, w, BAR_H, { color = "panel" })
  draw.line(0, BAR_H - 0.5, w, BAR_H - 0.5, { color = "border", width = 1 })
  local bx, by, bw, bh = btnRect(view)
  local inputW = math.max(120, w - PAD_X * 2 - bw - 10)
  draw.input{ id = "dup_q", x = PAD_X, y = 13, w = inputW, h = 30, value = dup_q,
              placeholder = "输入文件名 / *.ext，回车查找同名副本" }
  draw.rect(bx, by, bw, bh, { color = dup_btnHot and "accent2" or "accent", radius = 8 })
  draw.text(bx + bw / 2, by + 7, "搜索", { size = "dim", color = "#FFFFFF", align = "center" })
  if w >= 560 then
    draw.text(PAD_X, 42, fmt.clip(dup_msg ~= "" and dup_msg or "同一文件名会全部列出，便于比较目录与大小",
                                  math.max(80, w - PAD_X * 2)),
              { size = "tiny", color = "textDim" })
  end
end

function on_search(files, view, draw)
  dup_total = files.count()
  dup_hover = 0
  dup_sel = -1
  if dup_msg == "" then dup_msg = "共 " .. fmt.num(dup_total) .. " 项" end
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then
    if dup_hover ~= 0 then dup_hover = 0 end
    render(view, draw, files)
    return
  end
  if ev.type == "input" and ev.id == "dup_q" then
    dup_q = ev.value or ""
    return
  end
  if ev.type == "input_submit" and ev.id == "dup_q" then
    dup_q = ev.value or dup_q
    doSearch()
    render(view, draw, files)
    return
  end
  local bx, by, bw, bh = btnRect(view)
  if ev.type == "move" then
    local btn = (ev.x >= bx and ev.x <= bx + bw and ev.y >= by and ev.y <= by + bh)
    local idx = 0
    if not btn and (ev.y or 0) >= TOP then
      idx = math.floor(((ev.y or 0) + (view.scrollY or 0) - TOP) / ROW_H) + 1
      if idx > dup_total then idx = 0 end
    end
    if btn ~= dup_btnHot or idx ~= dup_hover then
      dup_btnHot, dup_hover = btn, idx
      render(view, draw, files)
    end
    return
  end
  if ev.type == "leave" then
    if dup_hover ~= 0 or dup_btnHot then
      dup_hover, dup_btnHot = 0, false
      render(view, draw, files)
    end
    return
  end
  if ev.type == "click" then
    if ev.x >= bx and ev.x <= bx + bw and ev.y >= by and ev.y <= by + bh then
      doSearch()
    elseif (ev.y or 0) >= TOP then
      local cy = (ev.y or 0) + (view.scrollY or 0)
      local idx = math.floor((cy - TOP) / ROW_H) + 1
      if idx >= 1 and idx <= dup_total then
        local f = files.get(idx - 1, "id")
        if f then
          dup_sel = f.id
          files.select(f.id)
        end
      else
        dup_sel = -1
      end
    elseif ev.x < bx or ev.x > bx + bw or ev.y < by or ev.y > by + bh then
      -- 点击工具条空白不处理
    end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    dup_sel = -1
    render(view, draw, files)
    return
  end
end