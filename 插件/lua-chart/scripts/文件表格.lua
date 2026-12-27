-- 文件表格：@图表:文件表格.lua
-- 实时虚拟明细表：按引擎结果索引现取可见行，真实系统图标 + 顶部字段表头 + 悬停/选中高亮 + 单击预览 + 双击打开 + 右键菜单
-- 用户设置页：插件详情页「脚本设置 · 文件表格.lua」可调行高、隔行底色（执行前压入全局 config / 同名全局变量）

settings = {
  { key = "rowHeight", type = "slider", label = "行高", desc = "每行文件占用的高度，数值越大越宽松。", default = 30, min = 24, max = 56, step = 2 },
  { key = "zebra", type = "switch", label = "隔行底色", desc = "给偶数行铺一层浅底色，长列表更容易对齐。", default = true },
}

tb_total = tb_total or 0
tb_hover = tb_hover or 0

local TOP = 6
local PAD_X = 14

local function currentRowH()
  local h = tonumber(config and config.rowHeight) or 30
  if h < 24 then h = 24 elseif h > 56 then h = 56 end
  return math.floor(h)
end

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
  local rh = currentRowH()
  local showZebra = not (config and config.zebra == false)
  local selSet = files.selectedSet and files.selectedSet() or {}
  local contentH = math.min(1e9, TOP + math.max(tb_total, 1) * rh + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW = tableCols(view)
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.rect(0, 0, hw, hh, { color = "panel2" })
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
    draw.header.text(nameX, hy, "名称", { size = "dim", color = "textDim" })
    draw.header.text(sizeX + sizeW, hy, "大小", { size = "dim", color = "textDim", align = "right" })
    draw.header.text(timeX, hy, "修改时间", { size = "dim", color = "textDim" })
    draw.header.text(rateX + rateW, hy, "评分", { size = "dim", color = "textDim", align = "right" })
  end

  local rowsTop = TOP

  if tb_total <= 0 then
    draw.text(w / 2, math.max(60, h / 2), "（没有结果）",
              { size = "dim", color = "textDim", align = "center" })
  else
    local first = math.max(1, math.floor((sy - rowsTop) / rh) + 1)
    local last = math.min(tb_total, math.ceil((sy + h - rowsTop) / rh) + 1)
    for i = first, last do
      local f = files.get(i - 1, "id,name,ext,size,mtime,rating")
      if not f then break end
      local ry = rowsTop + (i - 1) * rh - sy
      local selected = selSet[f.id] == true
      local hot = (tb_hover == i)
      if selected then
        draw.rect(8, ry, w - 16, rh - 2, { color = "accent", alpha = 0.18, radius = 6 })
        draw.rect(8.5, ry + 0.5, w - 17, rh - 3,
                  { color = "accent", fill = false, width = 1.2, radius = 6 })
      elseif hot then
        draw.rect(8, ry, w - 16, rh - 2, { color = "accent", alpha = 0.09, radius = 6 })
        draw.rect(8.5, ry + 0.5, w - 17, rh - 3,
                  { color = "borderStrong", fill = false, width = 1, radius = 6 })
      elseif showZebra and i % 2 == 0 then
        draw.rect(8, ry, w - 16, rh - 2, { color = "panel2", alpha = 0.55, radius = 6 })
      end

      local iy = ry + math.floor((rh - 20) / 2)
      draw.icon(f.id, 16, iy, 20)
      local kw = files.matches and files.matches(f.id) or nil
      local nameCol = selected and "accent" or "text"
      local ty = ry + math.floor((rh - 18) / 2)
      draw.text(nameX, ty, fmt.clip(f.name or "", math.max(40, nameW - 4)),
                { size = "dim", color = nameCol, highlight = kw and kw.name or nil })
      draw.text(sizeX + sizeW, ty, fmt.size(f.size or 0),
                { size = "dim", color = "textDim", align = "right" })
      draw.text(timeX, ty, fmt.time(f.mtime or 0),
                { size = "dim", color = "textDim" })
      local rating = f.rating or 0
      local score = (rating > 0 and rating <= 100) and string.format("%.1f", rating / 10) or "-"
      draw.text(rateX + rateW, ty, score,
                { size = "dim", color = (rating > 0 and rating <= 100) and "warn" or "textFaint",
                  align = "right" })
    end
  end
end

function on_search(files, view, draw)
  tb_total = files.count()
  tb_hover = 0
  render(view, draw, files)
end

local function rowAt(ev, view)
  local rowsTop = TOP
  if (ev.y or 0) < rowsTop then return 0 end
  local cy = (ev.y or 0) + (view.scrollY or 0)
  local idx = math.floor((cy - rowsTop) / currentRowH()) + 1
  if idx < 1 or idx > tb_total then return 0 end
  return idx
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  if ev.type == "scroll" or ev.type == "resize" then
    if tb_hover ~= 0 then tb_hover = 0 end
    render(view, draw, files)
    return
  end
  local sy = view.scrollY or 0
  local rowsTop = TOP
  local rh = currentRowH()
  if ev.type == "move" then
    if (ev.y or 0) < rowsTop then
      if tb_hover ~= 0 then tb_hover = 0; render(view, draw, files) end
      return
    end
    local cy = (ev.y or 0) + sy
    if cy < rowsTop or cy >= rowsTop + tb_total * rh then
      if tb_hover ~= 0 then tb_hover = 0; render(view, draw, files) end
      return
    end
    local idx = math.floor((cy - rowsTop) / rh) + 1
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
    local idx = rowAt(ev, view)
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
    local idx = rowAt(ev, view)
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
    local idx = rowAt(ev, view)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f and files.open then pcall(files.open, f.id) end
    end
    return
  end
end