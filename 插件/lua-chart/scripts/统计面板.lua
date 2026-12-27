-- 统计面板：@图表:统计面板.lua
-- 全量聚合概览（宿主 C++ 原生扫描，不采样）：扩展名占比、评分分布、目录占用 Top、最大文件榜
st_data = st_data or nil
st_big = st_big or {}
st_hover = st_hover or 0
st_hoverExt = st_hoverExt or 0
st_msg = st_msg or ""
st_bigY = st_bigY or 0
st_bigRowH = 30
st_extHits = st_extHits or {}

local COLORS = { "accent", "accent2", "ok", "warn", "err", "hl", "#8b5cf6", "#06b6d4", "#64748b" }
local fit = fmt.clip

local function clipChars(s, maxChars)
  local out, n = {}, 0
  for ch in string.gmatch(s, "[%z\1-\127\194-\244][\128-\191]*") do
    n = n + 1
    if n > maxChars then return table.concat(out) .. "…" end
    out[#out + 1] = ch
  end
  return s
end

local function shortDir(p)
  local m = string.match(p, "([^\\/]+)[\\/]*$")
  return clipChars(m or p, 20)
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  draw.rect(0, -4000, w, 14000, { color = "bg1" })
  st_extHits = {}
  local st = st_data or {
    total = 0, files = 0, dirs = 0, sum = 0,
    exts = {}, ratings = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, dirsTop = {},
  }

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy,
      fit("统计面板 · 全量 " .. fmt.num(st.total) .. " 项 · 文件 " .. fmt.num(st.files) ..
          " 个 · 目录 " .. fmt.num(st.dirs) .. " 个 · 合计 " .. fmt.size(st.sum),
          math.max(80, hw - 220)),
      { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "悬停高亮 · 点击最大文件预览 · 双击打开 · 右键菜单",
                       { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  -- 概览指标卡
  local cards = {
    { label = "结果总数", val = fmt.num(st.total), col = "text" },
    { label = "文件数", val = fmt.num(st.files), col = "accent" },
    { label = "目录数", val = fmt.num(st.dirs), col = "accent2" },
    { label = "文件总大小", val = fmt.size(st.sum), col = "warn" },
  }
  local nCard = #cards
  local cardGap = 10
  local cardW = math.floor((w - 36 - (nCard - 1) * cardGap) / nCard)
  local y = 14
  for i, c in ipairs(cards) do
    local cx = 18 + (i - 1) * (cardW + cardGap)
    draw.rect(cx, y, cardW, 58, { color = "panel2", radius = 10 })
    draw.rect(cx + 0.5, y + 0.5, cardW - 1, 57, { color = "border", fill = false, width = 1, radius = 10 })
    draw.text(cx + 12, y + 9, c.label, { size = "tiny", color = "textDim" })
    draw.text(cx + 12, y + 27, fit(c.val, cardW - 20), { size = "row", color = c.col })
  end
  y = y + 74

  -- 扩展名占比环形饼图 + 图例
  local exts = st.exts or {}
  local topExt, otherN, otherSize = {}, 0, 0
  for i, e in ipairs(exts) do
    if i <= 8 then topExt[#topExt + 1] = { k = e.k, n = e.n, size = e.size }
    else otherN = otherN + e.n; otherSize = otherSize + (e.size or 0) end
  end
  if otherN > 0 then topExt[#topExt + 1] = { k = "其他", n = otherN, size = otherSize } end
  local extTotal = 0
  for _, e in ipairs(topExt) do extTotal = extTotal + e.n end
  local pieR = 68
  local pcx, pcy = 18 + pieR + 6, y + pieR + 8
  if #topExt > 0 then
    local start = -90
    for i, e in ipairs(topExt) do
      local sweep = 360 * e.n / math.max(1, extTotal)
      local col = COLORS[(i - 1) % #COLORS + 1]
      draw.pie(pcx, pcy, pieR, start, sweep, { color = col, alpha = 0.92 })
      start = start + sweep
    end
  else
    draw.circle(pcx, pcy, pieR, { color = "border" })
  end
  draw.circle(pcx, pcy, pieR * 0.46, { color = "bg1" })
  draw.text(pcx, pcy - 15, fmt.num(st.files), { size = "dim", color = "text", align = "center" })
  draw.text(pcx, pcy + 6, "文件", { size = "tiny", color = "textDim", align = "center" })

  local legendX = pcx + pieR + 24
  local legendY = y + 4
  local legendCols = 1
  local legendW = math.max(130, w - legendX - 18)
  if legendW >= 360 then legendCols = 2 end
  local colW = math.floor(legendW / legendCols)
  local ly = legendY
  for i, e in ipairs(topExt) do
    local col = COLORS[(i - 1) % #COLORS + 1]
    local colIdx = (i - 1) % legendCols
    local rowIdx = math.floor((i - 1) / legendCols)
    local lx = legendX + colIdx * colW
    local yy = legendY + rowIdx * 24
    local hot = (st_hoverExt == i)
    st_extHits[#st_extHits + 1] = { x = lx - 4, y = yy - 2, w = colW - 6, h = 22, idx = i }
    if hot then
      draw.rect(lx - 4, yy - 2, colW - 6, 22, { color = "accent", alpha = 0.10, radius = 5 })
    end
    draw.rect(lx, yy + 4, 11, 11, { color = col, radius = 3 })
    draw.text(lx + 17, yy + 1, "." .. e.k, { size = "dim", color = "text" })
    draw.text(lx + colW - 12, yy + 1,
              fmt.num(e.n) .. " · " .. string.format("%.1f%%", e.n * 100 / math.max(1, extTotal)),
              { size = "tiny", color = "textDim", align = "right" })
  end
  if legendCols == 1 then ly = legendY + #topExt * 24 end
  y = math.max(pcy + pieR + 22, ly + 18)

  -- 评分分布柱状图
  draw.text(18, y, "评分分布", { size = "dim", color = "text" })
  y = y + 24
  local bx, bw, bh = 18, math.max(160, w - 36), 88
  draw.rect(bx, y, bw, bh, { color = "panel", radius = 8 })
  draw.line(bx + 26, y + bh - 22, bx + bw - 12, y + bh - 22, { color = "border", width = 1 })
  local ratings = st.ratings or {}
  local maxR = 1
  for _, n in ipairs(ratings) do if n > maxR then maxR = n end end
  local colW = (bw - 44) / 10
  for i = 1, 10 do
    local n = ratings[i] or 0
    local x = bx + 22 + (i - 1) * colW
    local hgt = math.max(2, (bh - 30) * n / maxR)
    draw.rect(x, y + bh - 22 - hgt, colW - 6, hgt, { color = "accent", alpha = 0.85, radius = 3 })
    draw.text(x + (colW - 6) / 2, y + bh - 18, tostring(i * 10 - 5),
              { size = "tiny", color = "textDim", align = "center" })
  end
  y = y + bh + 20

  -- 目录占用 Top
  local dirs = st.dirsTop or {}
  local topDirs = {}
  for i = 1, math.min(#dirs, 12) do topDirs[#topDirs + 1] = dirs[i] end
  draw.text(18, y, "目录占用 Top " .. #topDirs, { size = "dim", color = "text" })
  y = y + 24
  local maxD = 1
  for _, d in ipairs(topDirs) do if d.size > maxD then maxD = d.size end end
  local barX = 210
  local barW = math.max(60, w - barX - 110)
  for i, d in ipairs(topDirs) do
    draw.text(18, y + 1, i .. ". " .. shortDir(d.folder), { size = "tiny", color = "textDim" })
    draw.rect(barX, y + 5, math.max(3, barW * d.size / maxD), 12, { color = "accent2", alpha = 0.8, radius = 4 })
    draw.text(barX + barW + 8, y + 1, fmt.size(d.size), { size = "tiny", color = "textDim" })
    y = y + 22
  end
  y = y + 14

  -- 最大文件榜（真实图标 + 悬停 + 选中）
  draw.text(18, y, "最大文件 Top " .. #st_big, { size = "dim", color = "text" })
  y = y + 26
  st_bigY = y
  if #st_big == 0 then
    draw.text(18, y, "（没有文件）", { size = "dim", color = "textDim" })
    y = y + 28
  else
    for i, f in ipairs(st_big) do
      local ry = y + (i - 1) * st_bigRowH
      local selected = (selSet[f.id] == true)
      local hot = (st_hover == i)
      if selected then
        draw.rect(10, ry, w - 20, st_bigRowH - 2, { color = "accent", alpha = 0.18, radius = 6 })
        draw.rect(10.5, ry + 0.5, w - 21, st_bigRowH - 3,
                  { color = "accent", fill = false, width = 1.2, radius = 6 })
      elseif hot then
        draw.rect(10, ry, w - 20, st_bigRowH - 2, { color = "accent", alpha = 0.09, radius = 6 })
        draw.rect(10.5, ry + 0.5, w - 21, st_bigRowH - 3,
                  { color = "borderStrong", fill = false, width = 1, radius = 6 })
      elseif i % 2 == 0 then
        draw.rect(10, ry, w - 20, st_bigRowH - 2, { color = "panel2", alpha = 0.55, radius = 6 })
      end
      draw.icon(f.id, 18, ry + 5, 20)
      local kw = files.matches and files.matches(f.id) or nil
      draw.text(44, ry + 6, fmt.clip(i .. ". " .. (f.name or ""), math.max(80, w - 180)),
                { size = "dim", color = selected and "accent" or "text",
                  highlight = kw and kw.name or nil })
      draw.text(w - 22, ry + 6, fmt.size(f.size or 0),
                { size = "dim", color = "textDim", align = "right" })
    end
    y = y + #st_big * st_bigRowH
  end

  local contentH = math.max(y + 28, 340)
  draw.content(contentH)
  -- 背景已提前提供视口底色；顶部空白区域再铺一次，避免未绘区域露旧帧
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(18, sy + h - 24, st_msg ~= "" and st_msg or "全量聚合由宿主原生扫描完成 · 滚轮查看完整面板",
            { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  local s = files.summary()
  st_data = s
  st_big = {}
  for _, it in ipairs(s.big or {}) do
    local f = files.get(it.idx, "name")
    st_big[#st_big + 1] = { id = it.id, name = f and f.name or "", size = it.size }
  end
  st_hover = 0
  st_hoverExt = 0
  st_msg = "全量统计完成：" .. fmt.num(s.total) .. " 项，文件 " .. fmt.num(s.files) .. " 个"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  if ev.type == "scroll" or ev.type == "resize" then render(view, draw); return end
  if ev.type == "move" then
    local hov, hovExt = 0, 0
    for _, r in ipairs(st_extHits) do
      if ev.x >= r.x and ev.x <= r.x + r.w and ev.y >= r.y and ev.y <= r.y + r.h then hovExt = r.idx; break end
    end
    if ev.y >= st_bigY and st_bigY > 0 and #st_big > 0 then
      local idx = math.floor((ev.y - st_bigY) / st_bigRowH) + 1
      if idx >= 1 and idx <= #st_big then hov = idx end
    end
    if hov ~= st_hover or hovExt ~= st_hoverExt then
      st_hover, st_hoverExt = hov, hovExt
      render(view, draw)
    end
    return
  end
  if ev.type == "leave" then
    if st_hover ~= 0 or st_hoverExt ~= 0 then
      st_hover, st_hoverExt = 0, 0
      render(view, draw)
    end
    return
  end
  if ev.type == "click" then
    if st_bigY > 0 and #st_big > 0 and ev.y >= st_bigY then
      local idx = math.floor((ev.y - st_bigY) / st_bigRowH) + 1
      if idx >= 1 and idx <= #st_big then
        local it = st_big[idx]
        st_msg = "选中：" .. it.name .. " · " .. fmt.size(it.size)
        if ev.ctrl then
          local cur = files.selectedSet and files.selectedSet() or {}
          pcall(files.select, it.id, cur[it.id] and "移除" or "追加")
        else
          pcall(files.select, it.id)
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
    if st_bigY > 0 and #st_big > 0 and ev.y >= st_bigY then
      local idx = math.floor((ev.y - st_bigY) / st_bigRowH) + 1
      if idx >= 1 and idx <= #st_big then
        local it = st_big[idx]
        if files.menu then pcall(files.menu, it.id, ev.x, ev.y) end
        render(view, draw)
      end
    end
    return
  end
  if ev.type == "dblclick" then
    if st_bigY > 0 and #st_big > 0 and ev.y >= st_bigY then
      local idx = math.floor((ev.y - st_bigY) / st_bigRowH) + 1
      if idx >= 1 and idx <= #st_big then
        local it = st_big[idx]
        if files.open then pcall(files.open, it.id) end
      end
    end
    return
  end
end