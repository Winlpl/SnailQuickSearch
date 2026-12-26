-- 示例：@图表:示例.lua
-- 最小实时虚表示例：按引擎结果索引现取可见行，系统图标 + 悬停高亮 + 选中态 + 点击预览
demo_total = demo_total or 0
demo_hover = demo_hover or 0
demo_sel = demo_sel or -1

local ROW_H = 34

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local contentH = math.min(1e9, 8 + math.max(demo_total, 1) * ROW_H + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "示例 · 共 " .. fmt.num(demo_total) .. " 项 · 按可见行实时读取",
                     { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "悬停高亮 · 点击行选中并预览",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  if demo_total <= 0 then
    draw.text(w / 2, h / 2, "（没有结果）", { size = "dim", color = "textDim", align = "center" })
    return
  end

  local timeW = (w >= 560) and 138 or 0
  local sizeW = 88
  local nameX = 50
  local nameW = math.max(60, w - nameX - sizeW - timeW - 36)
  local sizeX = w - 14 - timeW - 10
  local timeX = w - 14

  local first = math.max(1, math.floor((sy - 8) / ROW_H) + 1)
  local last = math.min(demo_total, math.ceil((sy + h - 8) / ROW_H) + 1)
  for i = first, last do
    local f = files.get(i - 1, "id,name,ext,size,mtime,isdir")
    if not f then break end
    local ry = 8 + (i - 1) * ROW_H - sy
    local selected = (demo_sel == f.id)
    local hot = (demo_hover == i)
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
    draw.text(nameX, ry + 8, fmt.clip(f.name or "", math.max(40, nameW)),
              { size = "dim", color = selected and "accent" or "text" })
    draw.text(sizeX, ry + 8, fmt.size(f.size or 0),
              { size = "dim", color = "textDim", align = "right" })
    if timeW > 0 then
      draw.text(timeX, ry + 8, fmt.time(f.mtime or 0),
                { size = "dim", color = "textDim", align = "right" })
    end
  end
end

function on_search(files, view, draw)
  demo_total = files.count()
  demo_hover = 0
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then
    if demo_hover ~= 0 then demo_hover = 0 end
    render(view, draw, files)
    return
  end
  local cy = (ev.y or 0) + (view.scrollY or 0)
  local idx = 0
  if cy >= 8 then
    idx = math.floor((cy - 8) / ROW_H) + 1
    if idx > demo_total then idx = 0 end
  end
  if ev.type == "move" then
    if idx ~= demo_hover then demo_hover = idx; render(view, draw, files) end
    return
  end
  if ev.type == "leave" then
    if demo_hover ~= 0 then demo_hover = 0; render(view, draw, files) end
    return
  end
  if ev.type == "click" then
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f then demo_sel = f.id; files.select(f.id) end
    else
      demo_sel = -1
    end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    demo_sel = -1
    render(view, draw, files)
    return
  end
end