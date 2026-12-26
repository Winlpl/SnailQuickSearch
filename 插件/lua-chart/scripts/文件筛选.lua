-- 文件筛选：@图表:文件筛选.lua
-- 引擎条件驱动的实时虚拟列表：关键词/分类/大小交给引擎重搜，列表按结果索引现取可见行
fs_kw = fs_kw or ""
fs_cat = fs_cat or "全部"
fs_min = fs_min or "不限"
fs_hover = fs_hover or 0
fs_sel = fs_sel or -1
fs_total = fs_total or 0
fs_msg = fs_msg or ""

local CATS = { "全部", "视频", "图片", "文档", "音频", "压缩包", "程序", "快捷方式", "文件夹" }
local MINS = { "不限", "≥10MB", "≥100MB", "≥1GB" }
local MIN_CAP = {
  ["≥10MB"] = "@大小:>10MB",
  ["≥100MB"] = "@大小:>100MB",
  ["≥1GB"] = "@大小:>1GB",
}
local ROW_H = 30
local TOOLBAR_H = 92
local COLHDR_H = 26
local ROWS_TOP = TOOLBAR_H + COLHDR_H

local function trim(s)
  return (string.gsub(s or "", "^%s*(.-)%s*$", "%1"))
end

local function tableCols(view)
  local w = view.width
  local sizeW, timeW, rateW = 84, 130, 46
  if w < 560 then sizeW, timeW, rateW = 70, 112, 40 end
  local nameX = 44
  local nameW = math.max(70, w - nameX - 14 - sizeW - timeW - rateW - 20)
  local sizeX = nameX + nameW + 8
  local timeX = sizeX + sizeW + 8
  local rateX = timeX + timeW + 6
  return nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW
end

local function applySearch()
  local parts = {}
  local k = trim(fs_kw)
  if k ~= "" then parts[#parts + 1] = k end
  if fs_cat ~= "全部" then parts[#parts + 1] = "@分类:" .. fs_cat end
  if MIN_CAP[fs_min] then parts[#parts + 1] = MIN_CAP[fs_min] end
  if #parts == 0 then
    fs_msg = "请填写关键词或选择分类/大小条件"
    return false
  end
  local chain = table.concat(parts, " ")
  local ok, err = pcall(search.run, chain)
  if not ok then
    fs_msg = "筛选失败：" .. tostring(err)
    return false
  end
  fs_msg = "已按引擎条件重搜：" .. chain
  return true
end

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local contentH = math.min(1e9, ROWS_TOP + math.max(fs_total, 1) * ROW_H + 16)
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "文件筛选 · 共 " .. fmt.num(fs_total) .. " 项 · 条件由引擎执行",
                     { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "输入关键词回车 · 切换分类/大小即时重搜",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  local nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW = tableCols(view)

  if fs_total <= 0 then
    draw.text(w / 2, math.max(ROWS_TOP + 40, h / 2), "（没有结果）",
              { size = "dim", color = "textDim", align = "center" })
  else
    local first = math.max(1, math.floor((sy - ROWS_TOP) / ROW_H) + 1)
    local last = math.min(fs_total, math.ceil((sy + h - ROWS_TOP) / ROW_H) + 1)
    for i = first, last do
      local f = files.get(i - 1, "id,name,ext,size,mtime,rating")
      if not f then break end
      local ry = ROWS_TOP + (i - 1) * ROW_H - sy
      local selected = (fs_sel == f.id)
      local hot = (fs_hover == i)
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
      local rating = f.rating or 0
      local hasScore = (rating > 0 and rating <= 100)
      draw.text(rateX + rateW, ry + 6, hasScore and string.format("%.1f", rating / 10) or "-",
                { size = "dim", color = hasScore and "warn" or "textFaint", align = "right" })
    end
  end

  -- 吸顶列头
  draw.rect(0, TOOLBAR_H, w, COLHDR_H, { color = "panel2" })
  draw.line(0, TOOLBAR_H + COLHDR_H - 0.5, w, TOOLBAR_H + COLHDR_H - 0.5, { color = "border", width = 1 })
  draw.text(16, TOOLBAR_H + 4, "名称", { size = "dim", color = "textDim" })
  draw.text(sizeX + sizeW, TOOLBAR_H + 4, "大小", { size = "dim", color = "textDim", align = "right" })
  draw.text(timeX, TOOLBAR_H + 4, "修改时间", { size = "dim", color = "textDim" })
  draw.text(rateX + rateW, TOOLBAR_H + 4, "评分", { size = "dim", color = "textDim", align = "right" })

  -- 固定筛选工具条 (放在最后画，盖住滚上来的行)
  draw.rect(0, 0, w, TOOLBAR_H, { color = "panel" })
  draw.line(0, TOOLBAR_H - 0.5, w, TOOLBAR_H - 0.5, { color = "border", width = 1 })
  local inputW = math.max(150, math.min(320, w - 28))
  draw.input{ id = "fs_kw", x = 14, y = 10, w = inputW, h = 30, value = fs_kw,
              placeholder = "关键词或 *.ext，回车应用筛选" }
  if w >= 470 then
    draw.text(math.min(w - 14, 14 + inputW + 12), 17,
              fmt.clip(fs_msg ~= "" and fs_msg or "条件交给引擎，结果实时呈现", math.max(60, w - (14 + inputW + 26))),
              { size = "dim", color = "textDim" })
  end
  draw.select{ id = "fs_cat", x = 14, y = 50, w = 126, h = 30, value = fs_cat, options = CATS }
  draw.select{ id = "fs_min", x = 148, y = 50, w = 116, h = 30, value = fs_min, options = MINS }
  if w >= 360 then
    draw.text(276, 57, "条件变更即重搜；点击行选中并预览", { size = "dim", color = "textDim" })
  end
end

function on_search(files, view, draw)
  fs_total = files.count()
  fs_hover = 0
  fs_sel = -1
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then
    if fs_hover ~= 0 then fs_hover = 0 end
    render(view, draw, files)
    return
  end
  if ev.type == "input" and ev.id == "fs_kw" then
    fs_kw = ev.value or ""
    return   -- 输入过程只记值，不重搜/不重建列表
  end
  if ev.type == "input_submit" and ev.id == "fs_kw" then
    fs_kw = ev.value or fs_kw
    applySearch()
    render(view, draw, files)
    return
  end
  if ev.type == "change" then
    if ev.id == "fs_cat" then fs_cat = ev.value or fs_cat
    elseif ev.id == "fs_min" then fs_min = ev.value or fs_min end
    applySearch()
    render(view, draw, files)
    return
  end
  if ev.type == "move" then
    local cy = (ev.y or 0) + (view.scrollY or 0)
    local idx = 0
    if (ev.y or 0) >= ROWS_TOP then
      idx = math.floor((cy - ROWS_TOP) / ROW_H) + 1
      if idx > fs_total then idx = 0 end
    end
    if idx ~= fs_hover then fs_hover = idx; render(view, draw, files) end
    return
  end
  if ev.type == "leave" then
    if fs_hover ~= 0 then fs_hover = 0; render(view, draw, files) end
    return
  end
  if ev.type == "click" then
    if (ev.y or 0) < ROWS_TOP then return end
    local cy = (ev.y or 0) + (view.scrollY or 0)
    if cy >= ROWS_TOP then
      local idx = math.floor((cy - ROWS_TOP) / ROW_H) + 1
      if idx >= 1 and idx <= fs_total then
        local f = files.get(idx - 1, "id")
        if f then
          fs_sel = f.id
          files.select(f.id)
        end
      end
    end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    fs_sel = -1
    render(view, draw, files)
    return
  end
end