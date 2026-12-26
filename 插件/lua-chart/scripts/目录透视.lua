-- 目录透视：@图表:目录透视.lua
-- 按所在目录聚合当前结果：目录占用/文件数排行；点击目录展开最大文件；点击文件触发预览
dt_raw = dt_raw or {}
dt_view = dt_view or {}
dt_rows = dt_rows or {}
dt_kw = dt_kw or ""
dt_sortMode = dt_sortMode or "按占用"
dt_minFiles = dt_minFiles or 0
dt_expanded = dt_expanded or {}
dt_hover = dt_hover or 0
dt_sel = dt_sel or ""
dt_total = dt_total or 0
dt_fileCount = dt_fileCount or 0
dt_sumSize = dt_sumSize or 0
dt_filteredN = dt_filteredN or 0
dt_msg = dt_msg or ""

local LIST_TOP = 224

local fit = fmt.clip

local function applyFilter()
  local k = string.lower(dt_kw)
  local out = {}
  for _, g in ipairs(dt_raw) do
    local ok = true
    if g.count < dt_minFiles then ok = false end
    if ok and k ~= "" and string.find(string.lower(g.folder), k, 1, true) == nil then ok = false end
    if ok then out[#out + 1] = g end
  end
  if dt_sortMode == "按文件数" then
    table.sort(out, function(a, b)
      if a.count ~= b.count then return a.count > b.count end
      return a.size > b.size
    end)
  elseif dt_sortMode == "按路径" then
    table.sort(out, function(a, b) return string.lower(a.folder) < string.lower(b.folder) end)
  else
    table.sort(out, function(a, b)
      if a.size ~= b.size then return a.size > b.size end
      return a.count > b.count
    end)
  end
  dt_filteredN = #out
  while #out > 200 do table.remove(out) end
  dt_view = out
end

local function buildRows()
  local rows = {}
  for _, g in ipairs(dt_view) do
    rows[#rows + 1] = { kind = "group", g = g, h = 30 }
    if dt_expanded[g.folder] then
      for ii, it in ipairs(g.top) do
        rows[#rows + 1] = { kind = "item", g = g, it = it, key = g.folder .. "\n" .. ii, h = 24 }
      end
      if g.count > #g.top then
        rows[#rows + 1] = { kind = "more", g = g, extra = g.count - #g.top, h = 22 }
      end
    end
  end
  return rows
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local rows = buildRows()
  local y = LIST_TOP
  for _, r in ipairs(rows) do
    r.y = y
    y = y + r.h
  end
  local contentH = math.max(y + 96, 340)
  dt_rows = rows
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, fit("目录透视 · 目录 " .. dt_filteredN .. " 个 · 文件 " .. dt_fileCount .. " 个 · 合计 " .. fmt.size(dt_sumSize), math.max(80, hw - 240)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点目录展开 · 点文件预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "目录透视", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:目录透视.lua · 按目录聚合当前结果；点击目录展开最大文件，点击文件触发预览", { size = "dim", color = "textDim" })

  local inputW = math.max(150, math.min(300, w - 110))
  draw.text(24, 86, "路径", { size = "dim", color = "textDim" })
  draw.input{ id = "dt_kw", x = 80, y = 78, w = inputW, h = 30, value = dt_kw, placeholder = "目录路径包含…" }
  draw.text(24, 126, "排序", { size = "dim", color = "textDim" })
  draw.select{ id = "dt_sort", x = 80, y = 118, w = 140, h = 30, value = dt_sortMode,
               options = { "按占用", "按文件数", "按路径" } }
  local sliderW = math.max(110, math.min(220, w - 200))
  draw.text(24, 166, "至少", { size = "dim", color = "textDim" })
  draw.slider{ id = "dt_min", x = 76, y = 162, w = sliderW, h = 24,
               value = tostring(dt_minFiles), min = 0, max = 50, step = 5 }
  draw.text(76 + sliderW + 12, 166, dt_minFiles == 0 and "不限" or (tostring(dt_minFiles) .. " 个"), { size = "dim", color = "text" })

  draw.text(24, 194, "目录 " .. dt_filteredN .. " / " .. #dt_raw .. " 个 · 文件 " .. dt_fileCount ..
            " 个 · 合计 " .. fmt.size(dt_sumSize) .. " · 总结果 " .. dt_total .. " 项", { size = "dim", color = "text" })
  draw.line(24, 214, w - 24, 214, { color = "border", width = 1 })

  if #rows == 0 then
    draw.text(24, LIST_TOP + 8, "（没有符合条件的目录）", { size = "dim", color = "textDim" })
  else
    local visTop, visBot = sy - 40, sy + h + 40
    for i, r in ipairs(rows) do
      if r.y + r.h >= visTop and r.y <= visBot then
        local ry = r.y
        local hot = (dt_hover == i)
        if r.kind == "group" then
          local g = r.g
          local expanded = dt_expanded[g.folder] == true
          if hot or expanded then
            draw.rect(16, ry, w - 40, r.h - 2, { color = "panel2", radius = 6 })
          end
          draw.rect(26, ry + 14, 10, 2, { color = expanded and "accent" or "textDim", radius = 1 })
          if not expanded then
            draw.rect(30, ry + 10, 2, 10, { color = "textDim", radius = 1 })
          end
          draw.text(44, ry + 6, fit(g.folder ~= "" and g.folder or "(未知目录)", math.max(80, w - 300)), { size = "dim", color = "text" })
          draw.text(w - 200, ry + 6, g.count .. " 个", { size = "dim", color = "textDim" })
          draw.text(w - 24, ry + 6, fmt.size(g.size), { size = "dim", color = "accent", align = "right" })
        elseif r.kind == "item" then
          local it = r.it
          if hot then draw.rect(16, ry, w - 40, r.h - 1, { color = "panel2", radius = 4 }) end
          if dt_sel == r.key then
            draw.rect(16, ry, w - 40, r.h - 1, { color = "accent", alpha = 0.14, radius = 4 })
          end
          draw.text(56, ry + 4, fit(it.name, math.max(80, w - 290)), { size = "dim", color = dt_sel == r.key and "text" or "textDim" })
          draw.text(w - 190, ry + 4, fmt.size(it.size), { size = "dim", color = "textDim" })
          draw.text(w - 24, ry + 4, string.sub(fmt.time(it.mtime), 1, 10), { size = "dim", color = "textDim", align = "right" })
        else
          draw.text(56, ry + 4, "… 另有 " .. r.extra .. " 个文件未列出（每目录最多列 10 个）", { size = "tiny", color = "textDim" })
        end
      end
    end
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, dt_msg ~= "" and dt_msg or "点击目录展开/收起 · 点击文件触发预览 · 右键收起全部", { size = "dim", color = "textDim" })
end

local function rowAt(y)
  for i, r in ipairs(dt_rows) do
    if y >= r.y and y < r.y + r.h then return i end
  end
  return 0
end

function on_search(files, view, draw)
  dt_total = files.count()
  local limit = math.min(dt_total, 20000)
  local map, order = {}, {}
  local filesN, sum = 0, 0
  for i = 0, limit - 1 do
    local f = files.get(i)
    if not f.isdir then
      filesN = filesN + 1
      sum = sum + f.size
      local folder = f.folder ~= "" and f.folder or "(未知目录)"
      local g = map[folder]
      if not g then
        g = { folder = folder, count = 0, size = 0, top = {} }
        map[folder] = g
        order[#order + 1] = g
      end
      g.count = g.count + 1
      g.size = g.size + f.size
      local top = g.top
      top[#top + 1] = { id = f.id, name = f.name, size = f.size, mtime = f.mtime }
      if #top > 40 then
        table.sort(top, function(a, b) return a.size > b.size end)
        while #top > 20 do table.remove(top) end
      end
    end
  end
  for _, g in ipairs(order) do
    table.sort(g.top, function(a, b) return a.size > b.size end)
    while #g.top > 10 do table.remove(g.top) end
  end
  dt_raw = order
  dt_fileCount = filesN
  dt_sumSize = sum
  dt_expanded = {}
  dt_hover = 0
  dt_sel = ""
  dt_msg = "搜索完成：" .. dt_total .. " 项，聚合出 " .. #order .. " 个目录"
  applyFilter()
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "input" and ev.id == "dt_kw" then
    dt_kw = ev.value
    dt_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "dt_sort" then dt_sortMode = ev.value
    elseif ev.id == "dt_min" then dt_minFiles = tonumber(ev.value) or dt_minFiles
    end
    dt_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local i = rowAt(ev.y)
    if i ~= dt_hover then dt_hover = i; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if dt_hover ~= 0 then dt_hover = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local i = rowAt(ev.y)
    if i > 0 then
      local r = dt_rows[i]
      if r.kind == "group" then
        dt_expanded[r.g.folder] = not dt_expanded[r.g.folder]
        dt_msg = (dt_expanded[r.g.folder] and "展开 " or "收起 ") .. r.g.folder
      elseif r.kind == "item" then
        dt_sel = r.key or ""
        dt_msg = "选中：" .. r.it.name .. " · " .. fmt.size(r.it.size)
        files.select(r.it.id)   -- 点击文件: 写选中集 + 刷新预览面板
      end
      dt_hover = i
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    dt_expanded = {}
    dt_sel = ""
    dt_hover = 0
    dt_msg = "已收起全部目录"
    render(view, draw)
    return
  end
end
