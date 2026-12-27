-- 目录透视：@图表:目录透视.lua
-- 全量目录占用聚合（宿主原生扫描，不采样）：展示占用最大的 120 个目录并可展开最大文件
-- 顶部可在 Top 目录中按路径筛选/排序；子文件行带系统图标 + 悬停/选中高亮 + 单击预览 + 双击打开 + 右键菜单
dx_data = dx_data or nil
dx_q = dx_q or ""
dx_sort = dx_sort or "按占用"
dx_expanded = dx_expanded or {}
dx_rows = dx_rows or {}
dx_totalH = dx_totalH or 0
dx_hover = dx_hover or 0
dx_msg = dx_msg or ""
dx_rendered = dx_rendered or false

local BAR_H = 50
local ROW_G = 32
local ROW_F = 30
local SORTS = { "按占用", "按文件数", "按目录名" }
local fit = fmt.clip

local function shortDir(path, maxChars)
  -- 保留末级目录主名，前缀以 … 省略
  local name = string.match(path, "([^\\/]+)[\\/]*$") or path
  if #name == 0 then name = path end
  local out, n = {}, 0
  for ch in string.gmatch(name, "[%z\1-\127\194-\244][\128-\191]*") do
    n = n + 1
    if n > maxChars then return "…" .. table.concat(out) end
    out[#out + 1] = ch
  end
  return name
end

local function rebuildRows()
  local groups = dx_data and dx_data.groups or {}
  local q = string.lower(dx_q or "")
  local list = {}
  for _, g in ipairs(groups) do
    if q == "" or string.find(string.lower(g.folder or ""), q, 1, true) then
      list[#list + 1] = g
    end
  end
  if dx_sort == "按文件数" then
    table.sort(list, function(a, b)
      if a.count ~= b.count then return a.count > b.count end
      return a.size > b.size
    end)
  elseif dx_sort == "按目录名" then
    table.sort(list, function(a, b) return string.lower(a.folder or "") < string.lower(b.folder or "") end)
  else
    table.sort(list, function(a, b)
      if a.size ~= b.size then return a.size > b.size end
      return a.count > b.count
    end)
  end
  local rows = {}
  local y = BAR_H + 12
  for _, g in ipairs(list) do
    local expanded = dx_expanded[g.folder] == true
    rows[#rows + 1] = { kind = "g", g = g, y = y, h = ROW_G, open = expanded }
    y = y + ROW_G
    if expanded then
      for _, f in ipairs(g.top or {}) do
        rows[#rows + 1] = { kind = "f", f = f, g = g, y = y, h = ROW_F }
        y = y + ROW_F
      end
    end
  end
  dx_rows = rows
  dx_totalH = y + 12
  dx_rendered = true
end

local function rowAt(cy)
  local rows = dx_rows
  local lo, hi = 1, #rows
  while lo <= hi do
    local mid = math.floor((lo + hi) / 2)
    local r = rows[mid]
    if cy < r.y then hi = mid - 1
    elseif cy >= r.y + r.h then lo = mid + 1
    else return mid end
  end
  return 0
end

local function render(view, draw, files)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  local contentH = math.max(dx_totalH, h - 4)
  if contentH > 1e9 then contentH = 1e9 end
  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local groups = dx_data and dx_data.groups or {}
  local d = dx_data or { total = 0, files = 0, sum = 0 }
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy,
      fmt.clip("目录透视 · 全量 " .. fmt.num(d.dirs or #groups) .. " 个目录 · 占用 Top " .. #groups ..
              " · 文件 " .. fmt.num(d.files) .. " 个 · 合计 " .. fmt.size(d.sum or 0),
              math.max(80, hw - 270)),
      { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点击目录展开最大文件 · 文件双击打开 · 右键菜单",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  local top = BAR_H + 12
  if #dx_rows == 0 then
    draw.text(w / 2, top + 40, (#groups == 0) and "（当前结果没有目录）" or "（没有匹配的目录）",
              { size = "dim", color = "textDim", align = "center" })
  else
    for idx, r in ipairs(dx_rows) do
      local ry = r.y - sy
      if ry + r.h < BAR_H or ry > h then
        -- 不可见
      elseif r.kind == "g" then
        local g = r.g
        local hot = (dx_hover == idx)
        if hot then
          draw.rect(8, ry, w - 16, r.h - 2, { color = "accent", alpha = 0.10, radius = 6 })
          draw.rect(8.5, ry + 0.5, w - 17, r.h - 3,
                    { color = "borderStrong", fill = false, width = 1, radius = 6 })
        elseif r.open then
          draw.rect(8, ry, w - 16, r.h - 2, { color = "panel2", alpha = 0.9, radius = 6 })
        elseif idx % 2 == 0 then
          draw.rect(8, ry, w - 16, r.h - 2, { color = "panel2", alpha = 0.45, radius = 6 })
        end
        draw.text(16, ry + 7, r.open and "▾" or "▸", { size = "dim", color = "accent2" })
        local gkw = nil
        if g.top and g.top[1] and files.matches then gkw = files.matches(g.top[1].id).folder end
        draw.text(36, ry + 7, fit(shortDir(g.folder or "", 60), math.max(80, w - 260)),
                  { size = "dim", color = r.open and "accent2" or "text",
                    highlight = gkw })
        draw.text(w - 150, ry + 7, fmt.num(g.count) .. " 个", { size = "dim", color = "textDim", align = "right" })
        draw.text(w - 18, ry + 7, fmt.size(g.size or 0), { size = "dim", color = "textDim", align = "right" })
      else
        local f = r.f
        local selected = (selSet[f.id] == true)
        local hot = (dx_hover == idx)
        if selected then
          draw.rect(26, ry, w - 34, r.h - 2, { color = "accent", alpha = 0.18, radius = 6 })
          draw.rect(26.5, ry + 0.5, w - 35, r.h - 3,
                    { color = "accent", fill = false, width = 1.2, radius = 6 })
        elseif hot then
          draw.rect(26, ry, w - 34, r.h - 2, { color = "accent", alpha = 0.09, radius = 6 })
          draw.rect(26.5, ry + 0.5, w - 35, r.h - 3,
                    { color = "borderStrong", fill = false, width = 1, radius = 6 })
        end
        draw.icon(f.id, 36, ry + 5, 20)
        local rightW = 0
        if w >= 520 then
          draw.text(w - 18, ry + 5, fmt.time(f.mtime or 0),
                    { size = "dim", color = "textDim", align = "right" })
          rightW = 134
        end
        draw.text(w - 26 - rightW, ry + 5, fmt.size(f.size or 0),
                  { size = "dim", color = "textDim", align = "right" })
        local fkw = files.matches and files.matches(f.id) or nil
        draw.text(64, ry + 5, fit(f.name or "", math.max(60, w - 64 - 26 - rightW - 92)),
                  { size = "dim", color = selected and "accent" or "text",
                    highlight = fkw and fkw.name or nil })
      end
    end
  end

  -- 固定顶部工具条（最后画，盖住滚上来的行；放固定层，滚动等待新帧时不跟着位移）
  draw.fixed()
  draw.rect(0, 0, w, BAR_H, { color = "panel" })
  draw.line(0, BAR_H - 0.5, w, BAR_H - 0.5, { color = "border", width = 1 })
  local sortW = 116
  local inputW = math.max(130, w - 28 - sortW - 10)
  draw.input{ id = "dx_q", x = 14, y = 10, w = inputW, h = 30, value = dx_q,
              placeholder = "在占用 Top " .. #(dx_data and dx_data.groups or {}) .. " 目录中筛选路径" }
  draw.select{ id = "dx_sort", x = 14 + inputW + 10, y = 10, w = sortW, h = 30,
               value = dx_sort, options = SORTS }
  if w >= 560 then
    draw.text(18, BAR_H + 2, "", { size = "tiny", color = "textDim" })
  end
end

function on_search(files, view, draw)
  dx_data = files.folders()
  dx_expanded = {}
  dx_hover = 0
  dx_q = ""
  dx_msg = "全量目录聚合完成"
  rebuildRows()
  render(view, draw, files)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  if ev.type == "scroll" or ev.type == "resize" then
    if dx_hover ~= 0 then dx_hover = 0 end
    render(view, draw, files)
    return
  end
  if ev.type == "input" and ev.id == "dx_q" then
    dx_q = ev.value or ""
    dx_hover = 0
    rebuildRows()
    render(view, draw, files)
    return
  end
  if ev.type == "change" and ev.id == "dx_sort" then
    dx_sort = ev.value or dx_sort
    dx_hover = 0
    rebuildRows()
    render(view, draw, files)
    return
  end
  local cy = (ev.y or 0) + (view.scrollY or 0)
  local inBar = (ev.y or 0) < BAR_H
  if ev.type == "move" then
    local idx = 0
    if not inBar and cy >= BAR_H + 12 then idx = rowAt(cy) end
    if idx ~= dx_hover then
      dx_hover = idx
      render(view, draw, files)
    end
    return
  end
  if ev.type == "leave" then
    if dx_hover ~= 0 then dx_hover = 0; render(view, draw, files) end
    return
  end
  if ev.type == "click" then
    if not inBar and cy >= BAR_H + 12 then
      local idx = rowAt(cy)
      if idx > 0 then
        local r = dx_rows[idx]
        if r.kind == "g" then
          dx_expanded[r.g.folder] = not dx_expanded[r.g.folder] and true or nil
          rebuildRows()
          dx_hover = 0
        else
          if ev.ctrl then
            local cur = files.selectedSet and files.selectedSet() or {}
            pcall(files.select, r.f.id, cur[r.f.id] and "移除" or "追加")
          else
            pcall(files.select, r.f.id)
          end
        end
      else
        local ids = files.selected and files.selected() or {}
        if #ids > 0 then pcall(files.select, ids, "移除") end
      end
    end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    if not inBar and cy >= BAR_H + 12 then
      local idx = rowAt(cy)
      if idx > 0 then
        local r = dx_rows[idx]
        if r.kind == "f" and r.f then
          if files.menu then pcall(files.menu, r.f.id, ev.x, ev.y) end
          render(view, draw, files)
        end
      end
    end
    return
  end
  if ev.type == "dblclick" then
    if not inBar and cy >= BAR_H + 12 then
      local idx = rowAt(cy)
      if idx > 0 then
        local r = dx_rows[idx]
        -- 目录行的单击已经负责展开/收起；双击不再重复切换，避免“展开后又收起”
        if r.kind == "f" and r.f and files.open then
          pcall(files.open, r.f.id)
        end
      end
    end
    return
  end
end