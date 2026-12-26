-- 重名文件：@图表:重名文件.lua
-- 找出同名文件（不同目录），统计可回收空间；组件过滤/排序 + 点击组展开副本 + 虚拟滚动
dup_raw = dup_raw or {}
dup_view = dup_view or {}
dup_rows = dup_rows or {}
dup_kw = dup_kw or ""
dup_sortMode = dup_sortMode or "浪费最多"
dup_minCount = dup_minCount or 2
dup_sameSize = dup_sameSize or false
dup_expanded = dup_expanded or {}
dup_hover = dup_hover or 0
dup_sel = dup_sel or ""
dup_total = dup_total or 0
dup_filteredN = dup_filteredN or 0
dup_waste = dup_waste or 0
dup_msg = dup_msg or ""

local LIST_TOP = 224

local fit = fmt.clip

local function applyFilter()
  local k = string.lower(dup_kw)
  local filtered, waste = {}, 0
  for _, g in ipairs(dup_raw) do
    local ok = true
    if g.count < dup_minCount then ok = false end
    if ok and dup_sameSize and not g.sameSize then ok = false end
    if ok and k ~= "" and string.find(string.lower(g.name), k, 1, true) == nil then ok = false end
    if ok then
      filtered[#filtered + 1] = g
      waste = waste + g.wasted
    end
  end
  if dup_sortMode == "重复最多" then
    table.sort(filtered, function(a, b)
      if a.count ~= b.count then return a.count > b.count end
      return a.wasted > b.wasted
    end)
  elseif dup_sortMode == "名称↑" then
    table.sort(filtered, function(a, b) return string.lower(a.name) < string.lower(b.name) end)
  else
    table.sort(filtered, function(a, b)
      if a.wasted ~= b.wasted then return a.wasted > b.wasted end
      return a.count > b.count
    end)
  end
  dup_filteredN = #filtered
  dup_waste = waste
  while #filtered > 200 do table.remove(filtered) end
  dup_view = filtered
end

local function buildRows()
  local rows = {}
  for _, g in ipairs(dup_view) do
    rows[#rows + 1] = { kind = "group", g = g, h = 30 }
    if dup_expanded[g.name] then
      for ii, it in ipairs(g.items) do
        rows[#rows + 1] = { kind = "item", g = g, it = it, key = g.name .. "\n" .. ii, h = 24 }
      end
      if g.count > #g.items then
        rows[#rows + 1] = { kind = "more", g = g, extra = g.count - #g.items, h = 22 }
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
  dup_rows = rows
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, fit("重名文件 · 重复组 " .. dup_filteredN .. " / " .. #dup_raw .. " · 可回收 " .. fmt.size(dup_waste), math.max(80, hw - 220)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点组展开 · 点副本预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "重名文件", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:重名文件.lua · 同名文件分组，统计可回收空间；点击组展开目录", { size = "dim", color = "textDim" })

  local inputW = math.max(150, math.min(300, w - 110))
  draw.text(24, 86, "名称", { size = "dim", color = "textDim" })
  draw.input{ id = "dup_kw", x = 80, y = 78, w = inputW, h = 30, value = dup_kw, placeholder = "文件名包含…" }
  draw.text(24, 126, "排序", { size = "dim", color = "textDim" })
  draw.select{ id = "dup_sort", x = 80, y = 118, w = 140, h = 30, value = dup_sortMode,
               options = { "浪费最多", "重复最多", "名称↑" } }
  draw.checkbox{ id = "dup_same", x = 236, y = 122, w = math.max(100, math.min(190, w - 252)), h = 24,
                 label = "仅大小相同", value = dup_sameSize and "1" or "0" }
  local sliderW = math.max(110, math.min(220, w - 210))
  draw.text(24, 166, "至少份数", { size = "dim", color = "textDim" })
  draw.slider{ id = "dup_min", x = 92, y = 162, w = sliderW, h = 24,
               value = tostring(dup_minCount), min = 2, max = 10, step = 1 }
  draw.text(92 + sliderW + 12, 166, tostring(dup_minCount) .. " 份", { size = "dim", color = "text" })

  draw.text(24, 194, "重复组 " .. dup_filteredN .. " / " .. #dup_raw .. " 组 · 可回收 " .. fmt.size(dup_waste) ..
            " · 总结果 " .. dup_total .. " 项", { size = "dim", color = "text" })
  draw.line(24, 214, w - 24, 214, { color = "border", width = 1 })

  if #rows == 0 then
    draw.text(24, LIST_TOP + 8, "（没有符合条件的重复组）", { size = "dim", color = "textDim" })
  else
    local visTop, visBot = sy - 40, sy + h + 40
    for i, r in ipairs(rows) do
      if r.y + r.h >= visTop and r.y <= visBot then
        local ry = r.y
        local hot = (dup_hover == i)
        if r.kind == "group" then
          local g = r.g
          local expanded = dup_expanded[g.name] == true
          if hot or expanded then
            draw.rect(16, ry, w - 40, r.h - 2, { color = "panel2", radius = 6 })
          end
          draw.rect(26, ry + 14, 10, 2, { color = expanded and "accent" or "textDim", radius = 1 })
          if not expanded then
            draw.rect(30, ry + 10, 2, 10, { color = "textDim", radius = 1 })
          end
          draw.text(44, ry + 6, fit(g.name, math.max(80, w - 290)), { size = "dim", color = "text" })
          draw.text(w - 210, ry + 6, g.count .. " 份", { size = "dim", color = "textDim" })
          draw.text(w - 24, ry + 6, "可回收 " .. fmt.size(g.wasted), { size = "dim", color = "warn", align = "right" })
        elseif r.kind == "item" then
          local it = r.it
          if hot then draw.rect(16, ry, w - 40, r.h - 1, { color = "panel2", radius = 4 }) end
          if dup_sel == r.key then
            draw.rect(16, ry, w - 40, r.h - 1, { color = "accent", alpha = 0.14, radius = 4 })
          end
          draw.text(56, ry + 4, fit((it.folder ~= "" and it.folder) or "(未知目录)", math.max(80, w - 270)),
                    { size = "dim", color = dup_sel == r.key and "text" or "textDim" })
          draw.text(w - 190, ry + 4, fmt.size(it.size), { size = "dim", color = "textDim" })
          draw.text(w - 24, ry + 4, string.sub(fmt.time(it.mtime), 1, 10), { size = "dim", color = "textDim", align = "right" })
        else
          draw.text(56, ry + 4, "… 另有 " .. r.extra .. " 份未列出（每组最多列 10 份）", { size = "tiny", color = "textDim" })
        end
      end
    end
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, dup_msg ~= "" and dup_msg or "点击组展开/收起副本 · 右键收起全部", { size = "dim", color = "textDim" })
end

local function rowAt(y)
  for i, r in ipairs(dup_rows) do
    if y >= r.y and y < r.y + r.h then return i end
  end
  return 0
end

function on_search(files, view, draw)
  dup_total = files.count()
  local limit = math.min(dup_total, 20000)
  local map, order = {}, {}
  for i = 0, limit - 1 do
    local f = files.get(i)
    if not f.isdir and f.name ~= "" then
      local key = string.lower(f.name)
      local g = map[key]
      if not g then
        g = { name = f.name, count = 0, sum = 0, maxSize = 0, sameSize = true, firstSize = f.size, items = {} }
        map[key] = g
        order[#order + 1] = g
      end
      g.count = g.count + 1
      g.sum = g.sum + f.size
      if f.size > g.maxSize then g.maxSize = f.size end
      if f.size ~= g.firstSize then g.sameSize = false end
      if #g.items < 10 then
        g.items[#g.items + 1] = { id = f.id, folder = f.folder, size = f.size, mtime = f.mtime }
      end
    end
  end
  local raw = {}
  for _, g in ipairs(order) do
    if g.count >= 2 then
      g.wasted = g.sum - g.maxSize
      raw[#raw + 1] = g
    end
  end
  dup_raw = raw
  dup_expanded = {}
  dup_hover = 0
  dup_sel = ""
  dup_msg = "搜索完成：" .. dup_total .. " 项，发现 " .. #raw .. " 个同名组"
  applyFilter()
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "input" and ev.id == "dup_kw" then
    dup_kw = ev.value
    dup_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "dup_sort" then dup_sortMode = ev.value
    elseif ev.id == "dup_same" then dup_sameSize = ev.checked
    elseif ev.id == "dup_min" then dup_minCount = tonumber(ev.value) or dup_minCount
    end
    dup_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local i = rowAt(ev.y)
    if i ~= dup_hover then dup_hover = i; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if dup_hover ~= 0 then dup_hover = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local i = rowAt(ev.y)
    if i > 0 then
      local r = dup_rows[i]
      if r.kind == "group" then
        dup_expanded[r.g.name] = not dup_expanded[r.g.name]
        dup_msg = (dup_expanded[r.g.name] and "展开 " or "收起 ") .. r.g.name
      elseif r.kind == "item" then
        dup_sel = r.key or ""
        dup_msg = "选中副本：" .. r.g.name
        files.select(r.it.id)   -- 像点选列表行一样: 写选中集 + 刷新预览面板
      end
      dup_hover = i
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    dup_expanded = {}
    dup_sel = ""
    dup_hover = 0
    dup_msg = "已收起全部组"
    render(view, draw)
    return
  end
end
