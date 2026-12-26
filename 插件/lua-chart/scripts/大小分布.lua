-- 大小分布：@图表:大小分布.lua
-- 对数分桶直方图 + 悬停提示 + 点击柱形下钻最大文件 + 点击文件触发预览
sz_metric = sz_metric or "文件数"
sz_sel = sz_sel or 0
sz_hover = sz_hover or 0
sz_selRow = sz_selRow or 0
sz_total = sz_total or 0
sz_scanned = sz_scanned or 0
sz_files = sz_files or 0
sz_sum = sz_sum or 0
sz_buckets = sz_buckets or {}
sz_msg = sz_msg or ""

local RANGE = {
  { name = "<10KB", hi = 10 * 1024 },
  { name = "10-100K", hi = 100 * 1024 },
  { name = "0.1-1MB", hi = 1024 * 1024 },
  { name = "1-10MB", hi = 10 * 1024 * 1024 },
  { name = "10-100M", hi = 100 * 1024 * 1024 },
  { name = "0.1-1GB", hi = 1024 * 1024 * 1024 },
  { name = "1-10GB", hi = 10 * 1024 * 1024 * 1024 },
  { name = ">10GB", hi = math.huge },
}
local NB = #RANGE
local H1, H2, H3, H4, H5, H6, H7 = 10 * 1024, 100 * 1024, 1024 * 1024,
  10 * 1024 * 1024, 100 * 1024 * 1024, 1024 * 1024 * 1024, 10 * 1024 * 1024 * 1024
local function bySizeDesc(a, c) return a.size > c.size end

local fit = fmt.clip

local function chartGeom(view)
  local w = view.width
  return 74, math.max(160, w - 40), 150, 330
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
  local bs = sz_buckets
  local sel = bs[sz_sel]
  local topList = sel and sel.top or {}
  local listTop = 400
  local contentH = listTop + math.max(#topList, 1) * 24 + 64
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, fit("大小分布 · 文件 " .. sz_files .. " 个 · 合计 " .. fmt.size(sz_sum) .. " · 全量 " .. sz_scanned .. " / " .. sz_total .. " 项", math.max(80, hw - 260)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "悬停看统计 · 点击柱形下钻 · 点文件预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "文件大小分布", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:大小分布.lua · 全量对数分桶直方图（files.batch 原生批量扫描）；点击柱形下钻，点击文件触发预览", { size = "dim", color = "textDim" })

  draw.text(24, 86, "指标", { size = "dim", color = "textDim" })
  draw.select{ id = "sz_metric", x = 76, y = 78, w = 150, h = 30,
               value = sz_metric, options = { "文件数", "占用大小" } }
  if w >= 700 then
    draw.text(246, 86, "悬停看桶统计 · 点击柱形下钻 · 右键取消", { size = "dim", color = "textDim" })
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
    draw.text((left + right) / 2, top + chartH / 2 - 8, "（等待统计…）", { size = "dim", color = "textDim", align = "center" })
  else
    local n = #bs
    local step = (right - left) / n
    local barW = math.max(10, math.min(64, step * 0.58))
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
      if v > 0 then
        local valTxt = (sz_metric == "文件数") and tostring(b.n) or fmt.size(b.size)
        draw.text(cx, by - 16, valTxt, { size = "tiny", color = isSel and "text" or "textDim", align = "center" })
      end
      draw.text(cx, bottom + 8, b.name, { size = "tiny", color = isSel and "accent2" or "textDim", align = "center" })
      if isHov then hovBarX, hovBarY = cx, by end
    end
    if sz_hover >= 1 and sz_hover <= n then
      local b = bs[sz_hover]
      local tw, th = 196, 64
      local tx = math.max(8, math.min(w - tw - 8, hovBarX - tw / 2))
      local ty = math.max(top, hovBarY - th - 16)
      draw.rect(tx, ty, tw, th, { color = "panel", radius = 8 })
      draw.rect(tx + 0.5, ty + 0.5, tw - 1, th - 1, { color = "borderStrong", fill = false, width = 1, radius = 8 })
      draw.text(tx + 12, ty + 8, b.name .. " · " .. b.n .. " 个文件", { size = "dim", color = "text" })
      draw.text(tx + 12, ty + 30, "合计 " .. fmt.size(b.size), { size = "dim", color = "textDim" })
      draw.text(tx + 12, ty + 48, "占文件数 " .. string.format("%.1f%%", b.n * 100 / math.max(1, sz_files)), { size = "tiny", color = "textDim" })
    end
  end

  draw.line(24, listTop - 40, w - 24, listTop - 40, { color = "border", width = 1 })
  if sel then
    draw.text(24, listTop - 28, "选中 " .. sel.name .. " · " .. sel.n .. " 个文件 · 合计 " .. fmt.size(sel.size) ..
              " · 最大前 " .. #sel.top .. " 个", { size = "dim", color = "text" })
    local namePx = math.max(80, w - 200)
    for i, f in ipairs(topList) do
      local ry = listTop + (i - 1) * 24
      if sz_selRow == i then
        draw.rect(16, ry, w - 40, 22, { color = "accent", alpha = 0.16, radius = 4 })
      elseif i % 2 == 0 then
        draw.rect(16, ry, w - 40, 22, { color = "panel2", radius = 4 })
      end
      draw.text(24, ry + 3, string.format("%2d. %s", i, fit(f.name, namePx)), { size = "dim", color = "text" })
      draw.text(w - 24, ry + 3, fmt.size(f.size), { size = "dim", color = "textDim", align = "right" })
    end
  else
    draw.text(24, listTop, "点击上方任意柱形，下钻该大小区间的最大文件列表", { size = "dim", color = "textDim" })
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, sz_msg ~= "" and sz_msg or "滚轮查看 · 点击柱形下钻 · 点击文件触发预览", { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  sz_total = files.count()
  files.progress("正在统计文件大小分布…")
  local bs = {}
  for i = 1, NB do bs[i] = { name = RANGE[i].name, n = 0, size = 0, top = {}, minTop = -1 } end
  local filesN, sum = 0, 0
  -- 全量扫描: files.batch 原生批量取 isdir/size 两列 (C++ 直接遍历结果集),
  -- 不再逐行 files.get 建表; 超 ~120ms 插件自动画进度占位 (默认 5 秒超时内完成)
  local CHUNK = 16384
  local done = 0
  while done < sz_total do
    local b = files.batch(done, CHUNK, "isdir,size")
    local n = b.n
    if n <= 0 then break end
    local isdir = b.isdir
    local sizes = b.size
    for j = 1, n do
      if not isdir[j] then
        local size = sizes[j]
        filesN = filesN + 1
        sum = sum + size
        local bi
        if size < H1 then bi = 1
        elseif size < H2 then bi = 2
        elseif size < H3 then bi = 3
        elseif size < H4 then bi = 4
        elseif size < H5 then bi = 5
        elseif size < H6 then bi = 6
        elseif size < H7 then bi = 7
        else bi = 8 end
        local bk = bs[bi]
        bk.n = bk.n + 1
        bk.size = bk.size + size
        local top = bk.top
        if #top < 20 then
          top[#top + 1] = { idx = done + j - 1, size = size }
          if #top == 20 then
            table.sort(top, bySizeDesc)
            bk.minTop = top[20].size
          end
        elseif size > bk.minTop then
          top[#top + 1] = { idx = done + j - 1, size = size }
          if #top >= 40 then
            table.sort(top, bySizeDesc)
            while #top > 20 do table.remove(top) end
            bk.minTop = top[20].size
          end
        end
      end
    end
    done = done + n
  end
  sz_scanned = done
  for _, bk in ipairs(bs) do
    table.sort(bk.top, bySizeDesc)
    while #bk.top > 10 do table.remove(bk.top) end
    for _, cand in ipairs(bk.top) do
      local f = files.get(cand.idx)
      cand.id = f.id
      cand.name = f.name
    end
    bk.minTop = nil
  end
  sz_buckets = bs
  sz_files = filesN
  sz_sum = sum
  sz_hover = 0
  sz_sel = 0
  sz_selRow = 0
  sz_msg = "统计完成：" .. done .. " 项（文件 " .. filesN .. " 个）"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "change" and ev.id == "sz_metric" then
    sz_metric = ev.value
    sz_msg = "指标切换：" .. ev.value
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local hov = 0
    local left, right, top, bottom = chartGeom(view)
    if #sz_buckets > 0 and ev.y >= top - 12 and ev.y <= bottom + 24 then
      hov = bucketAt(view, ev.x)
    end
    if hov ~= sz_hover then sz_hover = hov; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if sz_hover ~= 0 then sz_hover = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local left, right, top, bottom = chartGeom(view)
    if #sz_buckets > 0 and ev.y >= top - 12 and ev.y <= bottom + 24 then
      local idx = bucketAt(view, ev.x)
      if idx > 0 then
        if sz_sel == idx then
          sz_sel = 0
          sz_msg = "取消选中 " .. sz_buckets[idx].name
        else
          sz_sel = idx
          sz_hover = idx
          sz_selRow = 0
          local b = sz_buckets[idx]
          sz_msg = "选中 " .. b.name .. "：" .. b.n .. " 个文件 · " .. fmt.size(b.size)
        end
      end
    elseif sz_sel > 0 and ev.y >= 400 then
      local idx = math.floor((ev.y - 400) / 24) + 1
      local topList = sz_buckets[sz_sel].top
      if idx >= 1 and idx <= #topList then
        sz_selRow = idx
        sz_msg = "选中 " .. topList[idx].name .. " · " .. fmt.size(topList[idx].size)
        files.select(topList[idx].id)
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    sz_sel = 0
    sz_hover = 0
    sz_selRow = 0
    sz_msg = "已取消柱形下钻"
    render(view, draw)
    return
  end
end
