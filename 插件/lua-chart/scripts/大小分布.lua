-- 大小分布：@图表:大小分布.lua
-- 全量 8 档大小分桶（宿主原生扫描，不采样）+ 悬停提示 + 点击柱形下钻 + 点击文件预览 + 双击打开 + 右键菜单
sz_metric = sz_metric or "文件数"
sz_buckets = sz_buckets or {}
sz_sel = sz_sel or 0
sz_hover = sz_hover or 0
sz_hoverRow = sz_hoverRow or 0
sz_total = sz_total or 0
sz_files = sz_files or 0
sz_sum = sz_sum or 0
sz_msg = sz_msg or ""
sz_listTop = sz_listTop or 0
sz_geom = sz_geom or nil

local ROW_H = 28
local fit = fmt.clip

local function chartGeom(view)
  local w = view.width
  local left = 70
  local right = math.max(left + 140, w - 26)
  return left, right, 76, 264
end

local function bucketAt(view, x)
  local left, right = chartGeom(view)
  local n = #sz_buckets
  if n == 0 or x < left or x > right then return 0 end
  local step = (right - left) / n
  local i = math.floor((x - left) / step) + 1
  if i < 1 then i = 1 elseif i > n then i = n end
  return i
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local selSet = files and files.selectedSet and files.selectedSet() or {}
  draw.rect(0, -3000, w, 10000, { color = "bg1" })
  local bs = sz_buckets
  local sel = bs[sz_sel]

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy,
      fit("大小分布 · 共 " .. fmt.num(sz_total) .. " 项 · 文件 " .. fmt.num(sz_files) ..
          " 个 · 合计 " .. fmt.size(sz_sum), math.max(80, hw - 260)),
      { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点击柱形下钻 · 单击预览 · 双击打开 · 右键菜单",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  draw.text(20, 14, "指标", { size = "dim", color = "textDim" })
  draw.select{ id = "sz_metric", x = 66, y = 8, w = 136, h = 30,
               value = sz_metric, options = { "文件数", "占用大小" } }
  if w >= 560 then
    draw.text(218, 16, "切换指标看文件数 / 占用大小；柱形可点击下钻", { size = "dim", color = "textDim" })
  end

  local left, right, top, bottom = chartGeom(view)
  local chartH = bottom - top
  local maxv = 1
  for _, b in ipairs(bs) do
    local v = (sz_metric == "文件数") and b.n or b.size
    if v > maxv then maxv = v end
  end
  for k = 0, 2 do
    local gy = top + chartH * k / 2
    draw.line(left, gy, right, gy, { color = "border", width = 1, alpha = 0.7 })
    local val = maxv * (2 - k) / 2
    local txt = (sz_metric == "文件数") and string.format("%d", math.floor(val + 0.5)) or fmt.size(math.floor(val))
    draw.text(left - 8, gy - 7, txt, { size = "tiny", color = "textDim", align = "right" })
  end
  if #bs == 0 then
    draw.text((left + right) / 2, top + chartH / 2 - 8, "（当前结果为空）",
              { size = "dim", color = "textDim", align = "center" })
  else
    local n = #bs
    local step = (right - left) / n
    local barW = math.max(12, math.min(64, step * 0.58))
    local hovBarX, hovBarY = 0, 0
    for i, b in ipairs(bs) do
      local cx = left + (i - 0.5) * step
      local v = (sz_metric == "文件数") and b.n or b.size
      local bhgt = chartH * v / maxv
      if bhgt < 1 and v > 0 then bhgt = 1 end
      local bx = cx - barW / 2
      local by = bottom - bhgt
      local isSel = (i == sz_sel)
      local isHov = (i == sz_hover)
      local col = isSel and "accent2" or "accent"
      draw.rect(bx, by, barW, bhgt, { color = col, alpha = (isSel or isHov) and 1.0 or 0.78, radius = 4 })
      if isHov and not isSel then
        draw.rect(bx + 0.5, by + 0.5, barW - 1, math.max(4, bhgt - 1),
                  { color = "borderStrong", fill = false, width = 1, radius = 4 })
      end
      if v > 0 then
        local valTxt = (sz_metric == "文件数") and fmt.num(b.n) or fmt.size(b.size)
        draw.text(cx, by - 16, valTxt, { size = "tiny", color = isSel and "text" or "textDim", align = "center" })
      end
      draw.text(cx, bottom + 8, b.name, { size = "tiny", color = isSel and "accent2" or "textDim", align = "center" })
      if isHov then hovBarX, hovBarY = cx, by end
    end
    if sz_hover >= 1 and sz_hover <= n then
      local b = bs[sz_hover]
      local tw, th = 202, 68
      local tx = math.max(8, math.min(w - tw - 8, hovBarX - tw / 2))
      local ty = math.max(top, hovBarY - th - 16)
      draw.rect(tx, ty, tw, th, { color = "panel", radius = 8 })
      draw.rect(tx + 0.5, ty + 0.5, tw - 1, th - 1, { color = "borderStrong", fill = false, width = 1, radius = 8 })
      draw.text(tx + 12, ty + 8, b.name .. " · " .. fmt.num(b.n) .. " 个文件", { size = "dim", color = "text" })
      draw.text(tx + 12, ty + 30, "合计 " .. fmt.size(b.size), { size = "dim", color = "textDim" })
      draw.text(tx + 12, ty + 48, "占文件数 " .. string.format("%.1f%%", b.n * 100 / math.max(1, sz_files)),
                { size = "tiny", color = "textDim" })
    end
  end

  local listTop = bottom + 62
  sz_listTop = listTop
  draw.line(20, listTop - 32, w - 20, listTop - 32, { color = "border", width = 1 })
  if sel then
    draw.text(20, listTop - 24,
              "选中 " .. sel.name .. " · " .. fmt.num(sel.n) .. " 个文件 · 合计 " .. fmt.size(sel.size),
              { size = "dim", color = "text" })
    local topList = sel.top or {}
    for i, f in ipairs(topList) do
      local ry = listTop + (i - 1) * ROW_H
      local selected = (selSet[f.id] == true)
      local hot = (sz_hoverRow == i)
      if selected then
        draw.rect(10, ry, w - 20, ROW_H - 2, { color = "accent", alpha = 0.18, radius = 6 })
        draw.rect(10.5, ry + 0.5, w - 21, ROW_H - 3,
                  { color = "accent", fill = false, width = 1.2, radius = 6 })
      elseif hot then
        draw.rect(10, ry, w - 20, ROW_H - 2, { color = "accent", alpha = 0.09, radius = 6 })
        draw.rect(10.5, ry + 0.5, w - 21, ROW_H - 3,
                  { color = "borderStrong", fill = false, width = 1, radius = 6 })
      elseif i % 2 == 0 then
        draw.rect(10, ry, w - 20, ROW_H - 2, { color = "panel2", alpha = 0.55, radius = 6 })
      end
      draw.icon(f.id, 18, ry + 4, 20)
      local kw = files.matches and files.matches(f.id) or nil
      draw.text(44, ry + 5, string.format("%d. %s", i, fit(f.name or "", math.max(60, w - 190))),
                { size = "dim", color = selected and "accent" or "text",
                  highlight = kw and kw.name or nil })
      draw.text(w - 22, ry + 5, fmt.size(f.size or 0), { size = "dim", color = "textDim", align = "right" })
    end
  else
    draw.text(20, listTop, "点击上方任意柱形，下钻该大小区间的最大文件列表",
              { size = "dim", color = "textDim" })
  end

  local contentH = math.max(listTop + (sel and #(sel.top or {}) or 0) * ROW_H + 52, 340)
  draw.content(contentH)
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(20, sy + h - 24, sz_msg ~= "" and sz_msg or "滚轮查看 · 点击柱形下钻 · 单击预览 · 双击打开 · 右键菜单",
            { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  local s = files.summary()
  sz_total = s.total
  sz_files = s.files
  sz_sum = s.sum
  sz_buckets = s.sizes or {}
  -- 每桶最大 10 个：现取名称与 ID（只 80 次，轻量）
  for _, bk in ipairs(sz_buckets) do
    for _, cand in ipairs(bk.top or {}) do
      local f = files.get(cand.idx, "id,name,size")
      if f then
        cand.id = f.id
        cand.name = f.name
        cand.size = f.size
      end
    end
  end
  sz_hover = 0
  sz_sel = 0
  sz_hoverRow = 0
  sz_msg = "全量统计完成：" .. fmt.num(sz_total) .. " 项（文件 " .. fmt.num(sz_files) .. " 个）"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  if ev.type == "scroll" or ev.type == "resize" then render(view, draw); return end
  if ev.type == "change" and ev.id == "sz_metric" then
    sz_metric = ev.value
    sz_msg = "指标切换：" .. ev.value
    render(view, draw)
    return
  end
  local left, right, top, bottom = chartGeom(view)
  if ev.type == "move" then
    local hov, hovRow = 0, 0
    if #sz_buckets > 0 and ev.y >= top - 12 and ev.y <= bottom + 26 then
      hov = bucketAt(view, ev.x)
    elseif sz_sel > 0 and sz_listTop > 0 then
      local idx = math.floor((ev.y - sz_listTop) / ROW_H) + 1
      local topList = sz_buckets[sz_sel] and sz_buckets[sz_sel].top or {}
      if idx >= 1 and idx <= #topList then hovRow = idx end
    end
    if hov ~= sz_hover or hovRow ~= sz_hoverRow then
      sz_hover, sz_hoverRow = hov, hovRow
      render(view, draw)
    end
    return
  end
  if ev.type == "leave" then
    if sz_hover ~= 0 or sz_hoverRow ~= 0 then
      sz_hover, sz_hoverRow = 0, 0
      render(view, draw)
    end
    return
  end
  if ev.type == "click" then
    if #sz_buckets > 0 and ev.y >= top - 12 and ev.y <= bottom + 26 then
      local idx = bucketAt(view, ev.x)
      if idx > 0 then
        local hadIds = files.selected and files.selected() or {}
        if #hadIds > 0 then pcall(files.select, hadIds, "移除") end
        if sz_sel == idx then
          sz_sel = 0
          sz_msg = "收起 " .. sz_buckets[idx].name
        else
          sz_sel = idx
          sz_hover = idx
          sz_hoverRow = 0
          local b = sz_buckets[idx]
          sz_msg = "选中 " .. b.name .. "：" .. fmt.num(b.n) .. " 个文件 · " .. fmt.size(b.size)
        end
      end
    elseif sz_sel > 0 and ev.y >= sz_listTop then
      local idx = math.floor((ev.y - sz_listTop) / ROW_H) + 1
      local topList = sz_buckets[sz_sel] and sz_buckets[sz_sel].top or {}
      if idx >= 1 and idx <= #topList then
        local it = topList[idx]
        sz_msg = "选中 " .. (it.name or "") .. " · " .. fmt.size(it.size or 0)
        if it.id then
          if ev.ctrl then
            local cur = files.selectedSet and files.selectedSet() or {}
            pcall(files.select, it.id, cur[it.id] and "移除" or "追加")
          else
            pcall(files.select, it.id)
          end
        end
      else
        local ids = files.selected and files.selected() or {}
        if #ids > 0 then pcall(files.select, ids, "移除") end
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    if sz_sel > 0 and sz_listTop > 0 and ev.y >= sz_listTop then
      local idx = math.floor((ev.y - sz_listTop) / ROW_H) + 1
      local topList = sz_buckets[sz_sel] and sz_buckets[sz_sel].top or {}
      if idx >= 1 and idx <= #topList then
        local it = topList[idx]
        if it.id and files.menu then pcall(files.menu, it.id, ev.x, ev.y) end
        render(view, draw)
        return
      end
    end
    -- 柱形区 / 空白处右键：不改变现有选中
    return
  end
  if ev.type == "dblclick" then
    if sz_sel > 0 and sz_listTop > 0 and ev.y >= sz_listTop then
      local idx = math.floor((ev.y - sz_listTop) / ROW_H) + 1
      local topList = sz_buckets[sz_sel] and sz_buckets[sz_sel].top or {}
      if idx >= 1 and idx <= #topList then
        local it = topList[idx]
        if it.id and files.open then pcall(files.open, it.id) end
      end
    end
    return
  end
end