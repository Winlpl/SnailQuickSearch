-- 文件表格：@图表:文件表格.lua
-- 实时虚拟明细表：按引擎结果索引现取可见行，真实系统图标 + 吸顶列头 + 悬停/选中高亮 + 点击预览
tb_total = tb_total or 0
tb_hover = tb_hover or 0
tb_sel = tb_sel or -1

local HEADER_H = 30
local ROW_H = 30
local TOP = 8
local PAD_X = 14

local function tableCols(view)
  local w = view.width
  local sizeW, timeW, rateW = 86, 132, 52
  if w < 560 then sizeW, timeW, rateW = 72, 112, 44 end
  local iconW = 30
  local nameX = PAD_X + iconW
  local nameW = math.max(70, w - nameX - PAD_X - sizeW - timeW - rateW - 20)
  local sizeX = nameX + nameW + 8
  local timeX = sizeX + sizeW + 8
  local rateX = timeX + timeW + 6
  return nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW
end

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local contentH = math.min(1e9, TOP + HEADER_H + math.max(tb_total, 1) * ROW_H + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "文件表格 · 共 " .. fmt.num(tb_total) .. " 项 · 实时读取",
                     { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点击行选中并预览 · 右键取消",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  local nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW = tableCols(view)
  local rowsTop = TOP + HEADER_H

  if tb_total <= 0 then
    draw.text(w / 2, math.max(60, h / 2), "（没有结果）",
              { size = "dim", color = "textDim", align = "center" })
  else
    local first = math.max(1, math.floor((sy - rowsTop) / ROW_H) + 1)
    local last = math.min(tb_total, math.ceil((sy + h - rowsTop) / ROW_H) + 1)
    for i = first, last do
      local f = files.get(i - 1, "id,name,ext,size,mtime,rating")
      if not f then break end
      local ry = rowsTop + (i - 1) * ROW_H - sy
      local selected = (tb_sel == f.id)
      local hot = (tb_hover == i)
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
      local nameCol = selected and "accent" or "text"
      draw.text(nameX, ry + 6, fmt.clip(f.name or "", math.max(40, nameW - 4)),
                { size = "dim", color = nameCol })
      draw.text(sizeX + sizeW, ry + 6, fmt.size(f.size or 0),
                { size = "dim", color = "textDim", align = "right" })
      draw.text(timeX, ry + 6, fmt.time(f.mtime or 0),
                { size = "dim", color = "textDim" })
      local rating = f.rating or 0
      local score = (rating > 0 and rating <= 100) and string.format("%.1f", rating / 10) or "-"
      draw.text(rateX + rateW, ry + 6, score,
                { size = "dim", color = (rating > 0 and rating <= 100) and "warn" or "textFaint",
                  align = "right" })
    end
  end

  -- 吸顶列头 (视口坐标固定在最上方，盖住滚上来的行)
  draw.rect(0, TOP, w, HEADER_H, { color = "panel2" })
  draw.line(0, TOP + HEADER_H - 0.5, w, TOP + HEADER_H - 0.5, { color = "border", width = 1 })
  draw.rect(0, TOP - 8, w, 8, { color = "bg1" })
  draw.text(PAD_X + 2, TOP + 6, "名称", { size = "dim", color = "textDim" })
  draw.text(sizeX + sizeW, TOP + 6, "大小", { size = "dim", color = "textDim", align = "right" })
  draw.text(timeX, TOP + 6, "修改时间", { size = "dim", color = "textDim" })
  draw.text(rateX + rateW, TOP + 6, "评分", { size = "dim", color = "textDim", align = "right" })
end

function on_search(files, view, draw)
  tb_total = files.count()
  tb_hover = 0
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then
    if tb_hover ~= 0 then tb_hover = 0 end
    render(view, draw, files)
    return
  end
  local sy = view.scrollY or 0
  local rowsTop = TOP + HEADER_H
  if ev.type == "move" then
    if (ev.y or 0) < rowsTop then
      if tb_hover ~= 0 then tb_hover = 0; render(view, draw, files) end
      return
    end
    local cy = (ev.y or 0) + sy
    if cy < rowsTop or cy >= rowsTop + tb_total * ROW_H then
      if tb_hover ~= 0 then tb_hover = 0; render(view, draw, files) end
      return
    end
    local idx = math.floor((cy - rowsTop) / ROW_H) + 1
    if idx > tb_total then idx = 0 end
    if idx ~= tb_hover then tb_hover = idx; render(view, draw, files) end
    return
  end
  if ev.type == "leave" then
    if tb_hover ~= 0 then tb_hover = 0; render(view, draw, files) end
    return
  end
  if ev.type == "click" then
    if (ev.y or 0) < rowsTop then return end
    local cy = (ev.y or 0) + sy
    if cy >= rowsTop then
      local idx = math.floor((cy - rowsTop) / ROW_H) + 1
      if idx >= 1 and idx <= tb_total then
        local f = files.get(idx - 1, "id")
        if f then
          tb_sel = f.id
          files.select(f.id)
        end
      end
    end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    tb_sel = -1
    render(view, draw, files)
    return
  end
end