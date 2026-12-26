-- Lua 搜索小程序：@图表:小程序.lua
-- 输入条件回车/点搜索走宿主搜索链；结果列表按引擎索引实时虚表绘制（系统图标 + 悬停 + 选中）
app_cond = app_cond or ""
app_hover = app_hover or 0
app_sel = app_sel or -1
app_total = app_total or 0
app_msg = app_msg or ""
app_btnHot = app_btnHot or false

local TOOLBAR_H = 62
local ROW_H = 30
local TOP = 70
local PAD_X = 14

local function tableCols(view)
  local w = view.width
  local sizeW, timeW = 86, 132
  if w < 560 then sizeW, timeW = 72, 110 end
  local nameX = PAD_X + 30
  local nameW = math.max(70, w - nameX - PAD_X - sizeW - timeW - 22)
  local sizeX = nameX + nameW + 8
  local timeX = sizeX + sizeW + 8
  return nameX, nameW, sizeX, sizeW, timeX, timeW
end

local function searchButton(view)
  local bx = view.width - PAD_X - 78
  return bx, 16, 78, 32
end

local function doSearch()
  local q = (app_cond or "")
  q = string.gsub(q, "^%s*(.-)%s*$", "%1")
  if q == "" then
    app_msg = "请输入搜索条件（如 *.mp4 / @分类:视频）"
    return false
  end
  local ok, err = pcall(search.run, q)
  if not ok then
    app_msg = "搜索失败：" .. tostring(err)
    return false
  end
  app_msg = "已按条件重搜：" .. q
  return true
end

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local contentH = math.min(1e9, TOP + math.max(app_total, 1) * ROW_H + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "搜索小程序 · 共 " .. fmt.num(app_total) .. " 项 · 实时读取",
                     { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "回车或点「搜索」重搜 · 点击结果行预览",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  local nameX, nameW, sizeX, sizeW, timeX, timeW = tableCols(view)
  local bx, by, bw, bh = searchButton(view)

  if app_total <= 0 then
    draw.text(w / 2, math.max(TOP + 60, h / 2), "（没有结果）",
              { size = "dim", color = "textDim", align = "center" })
  else
    local first = math.max(1, math.floor((sy - TOP) / ROW_H) + 1)
    local last = math.min(app_total, math.ceil((sy + h - TOP) / ROW_H) + 1)
    for i = first, last do
      local f = files.get(i - 1, "id,name,ext,size,mtime")
      if not f then break end
      local ry = TOP + (i - 1) * ROW_H - sy
      local selected = (app_sel == f.id)
      local hot = (app_hover == i)
      if selected then
        draw.rect(8, ry, w - 16, ROW_H - 2, { color = "accent", alpha = 0.18, radius = 6 })
        draw.rect(8.5, ry + 0.5, w - 17, ROW_H - 3,
                  { color = "accent", fill = false, width = 1.2, radius = 6 })
      elseif hot then
        draw.rect(8, ry, w - 16, ROW_H - 2, { color = "accent", alpha = 0.09, radius = 6 })
        draw.rect(8.5, ry + 0.5, w - 17, ROW_H - 3,
                  { color = "borderStrong", fill = false, width = 1, radius = 6 })
      elseif i % 2 == 0 then
        draw.rect(8, ry, w - 16, ROW_H - 2, { color = "panel2", alpha = 0.55, radius = 6 })
      end
      draw.icon(f.id, 16, ry + 5, 20)
      draw.text(nameX, ry + 6, fmt.clip(f.name or "", math.max(40, nameW - 4)),
                { size = "dim", color = selected and "accent" or "text" })
      draw.text(sizeX + sizeW, ry + 6, fmt.size(f.size or 0),
                { size = "dim", color = "textDim", align = "right" })
      draw.text(timeX, ry + 6, fmt.time(f.mtime or 0),
                { size = "dim", color = "textDim" })
    end
  end

  -- 固定顶部搜索条（最后画，盖住滚上来的行）
  draw.rect(0, 0, w, TOOLBAR_H, { color = "panel" })
  draw.line(0, TOOLBAR_H - 0.5, w, TOOLBAR_H - 0.5, { color = "border", width = 1 })
  local inputW = math.max(120, w - PAD_X * 2 - bw - 10)
  draw.input{ id = "q", x = PAD_X, y = 16, w = inputW, h = 32, value = app_cond,
              placeholder = "例如 *.mp4 / @分类:视频，回车搜索" }
  draw.rect(bx, by, bw, bh, { color = app_btnHot and "accent2" or "accent", radius = 8 })
  draw.text(bx + bw / 2, by + 8, "搜索", { size = "dim", color = "#FFFFFF", align = "center" })
  if w >= 560 then
    draw.text(PAD_X, 46, fmt.clip(app_msg ~= "" and app_msg or "输入条件走引擎搜索；下方列表实时读取全部结果",
                                  math.max(80, w - PAD_X * 2)),
              { size = "tiny", color = "textDim" })
  end
end

function on_search(files, view, draw)
  app_total = files.count()
  app_hover = 0
  app_sel = -1
  if app_msg == "" then app_msg = "共 " .. fmt.num(app_total) .. " 项" end
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then
    if app_hover ~= 0 then app_hover = 0 end
    render(view, draw, files)
    return
  end
  local bx, by, bw, bh = searchButton(view)
  if ev.type == "input" and ev.id == "q" then
    app_cond = ev.value or ""
    return
  end
  if ev.type == "input_submit" and ev.id == "q" then
    app_cond = ev.value or app_cond
    doSearch()
    render(view, draw, files)
    return
  end
  if ev.type == "move" then
    local btn = (ev.x >= bx and ev.x <= bx + bw and ev.y >= by and ev.y <= by + bh)
    if btn ~= app_btnHot then
      app_btnHot = btn
      render(view, draw, files)
    elseif ev.y < TOOLBAR_H then
      if app_hover ~= 0 then app_hover = 0; render(view, draw, files) end
    elseif ev.y >= TOP then
      local idx = math.floor(((ev.y or 0) + (view.scrollY or 0) - TOP) / ROW_H) + 1
      if idx > app_total then idx = 0 end
      if idx ~= app_hover then app_hover = idx; render(view, draw, files) end
    end
    return
  end
  if ev.type == "leave" then
    if app_hover ~= 0 or app_btnHot then
      app_hover = 0; app_btnHot = false
      render(view, draw, files)
    end
    return
  end
  if ev.type == "click" then
    if ev.x >= bx and ev.x <= bx + bw and ev.y >= by and ev.y <= by + bh then
      doSearch()
    elseif (ev.y or 0) >= TOOLBAR_H then
      local cy = (ev.y or 0) + (view.scrollY or 0)
      if cy >= TOP then
        local idx = math.floor((cy - TOP) / ROW_H) + 1
        if idx >= 1 and idx <= app_total then
          local f = files.get(idx - 1, "id")
          if f then
            app_sel = f.id
            files.select(f.id)
          end
        else
          app_sel = -1
        end
      end
    end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    app_sel = -1
    render(view, draw, files)
    return
  end
end