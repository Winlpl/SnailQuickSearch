-- 统计面板：@图表:统计面板.lua
-- 演示 draw.pie/circle/line/rect/text + draw.content 长页面滚动
stats = stats or nil
statsSelBig = statsSelBig or 0
runs = (runs or 0) + 1
local COLORS = { "accent", "accent2", "ok", "warn", "err", "hl", "#8b5cf6", "#06b6d4" }

-- UTF-8 安全截断 (避免长路径把右侧数值挤出画布)
local function clip(s, maxChars)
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
  return clip(m or p, 18)
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local st = stats or { total = 0, files = 0, exts = {}, extTotal = 0, dirs = {}, big = {}, ratings = { 0,0,0,0,0,0,0,0,0,0 } }
  local contentH = 900
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "统计面板 · 第 " .. runs .. " 次 · 共 " .. st.total .. " 项 / 文件 " .. st.files .. " 个", { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "滚轮浏览 · 点击最大文件榜触发预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "统计面板 · 第 " .. runs .. " 次", { size = "row", color = "text" })
  draw.text(24, 46, "共 " .. st.total .. " 项，其中文件 " .. st.files .. " 个", { size = "dim", color = "textDim" })

  -- 扩展名占比环形饼图
  local cx, cy, r = 140, 190, 86
  if #st.exts > 0 then
    local start = -90
    for i, e in ipairs(st.exts) do
      local sweep = 360 * e.n / math.max(1, st.extTotal)
      draw.pie(cx, cy, r, start, sweep, { color = COLORS[(i - 1) % #COLORS + 1], alpha = 0.9 })
      start = start + sweep
    end
  else
    draw.circle(cx, cy, r, { color = "border" })
  end
  draw.circle(cx, cy, r * 0.42, { color = "bg1" })
  draw.text(cx, cy - 8, tostring(st.files), { size = "dim", color = "text", align = "center" })
  draw.text(cx, cy + 10, "文件", { size = "tiny", color = "textDim", align = "center" })
  local ly = 122
  for i, e in ipairs(st.exts) do
    local col = COLORS[(i - 1) % #COLORS + 1]
    draw.rect(270, ly + 4, 12, 12, { color = col, radius = 3 })
    draw.text(290, ly + 1, "." .. e.k, { size = "dim", color = "text" })
    draw.text(360, ly + 1, tostring(e.n) .. "  (" .. string.format("%.1f%%", e.n * 100 / math.max(1, st.extTotal)) .. ")", { size = "dim", color = "textDim" })
    ly = ly + 24
  end

  -- 评分分布柱状图
  local bx, by, bw, bh = math.max(470, w - 350), 130, 310, 100
  if bx + bw <= w - 16 then
    draw.text(bx, by - 22, "评分分布", { size = "dim", color = "textDim" })
    draw.line(bx, by + bh, bx + bw, by + bh, { color = "border", width = 1 })
    local maxR = 1
    for _, n in ipairs(st.ratings) do if n > maxR then maxR = n end end
    local colW = (bw - 30) / 10
    for i, n in ipairs(st.ratings) do
      local x = bx + 10 + (i - 1) * colW
      local hh = math.max(2, (bh - 18) * n / maxR)
      draw.rect(x, by + bh - hh, colW - 6, hh, { color = "accent", alpha = 0.85, radius = 3 })
      draw.text(x + (colW - 6) / 2, by + bh + 4, tostring(i * 10 - 5), { size = "tiny", color = "textDim", align = "center" })
    end
  end

  -- 目录占用 Top 横条
  local y = 300
  draw.text(24, y, "目录占用 Top " .. #st.dirs, { size = "row", color = "text" })
  y = y + 30
  local maxD = 1
  for _, d in ipairs(st.dirs) do if d.size > maxD then maxD = d.size end end
  local barW = math.max(60, w - 420)
  for i, d in ipairs(st.dirs) do
    draw.text(24, y + 2, i .. ". " .. d.short, { size = "dim", color = "text" })
    draw.rect(230, y + 4, math.max(4, barW * d.size / maxD), 14, { color = "accent", alpha = 0.75, radius = 4 })
    draw.text(240 + barW, y + 2, fmt.size(d.size), { size = "dim", color = "textDim" })
    y = y + 26
  end

  -- 最大文件榜
  y = math.max(y + 14, 480)
  draw.text(24, y, "最大文件 Top " .. #st.big, { size = "row", color = "text" })
  y = y + 30
  for i, f in ipairs(st.big) do
    if statsSelBig == i then
      draw.rect(16, y - 2, math.max(120, w - 40), 22, { color = "accent", alpha = 0.16, radius = 4 })
    end
    draw.text(24, y, i .. ". " .. f.short, { size = "dim", color = "text" })
    draw.text(math.max(24, w - 150), y, fmt.size(f.size), { size = "dim", color = "textDim" })
    y = y + 24
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, "滚轮 / 滚动条查看完整面板", { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  local total = files.count()
  local n = math.min(total, 20000)
  local counts, exts = {}, {}
  local dirsMap, dirs = {}, {}
  local ratings = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
  local big, bigMin, filesN, extTotal = {}, 0, 0, 0
  for i = 0, n - 1 do
    local f = files.get(i)
    if not f.isdir then
      filesN = filesN + 1
      local k = f.ext ~= "" and string.lower(f.ext) or "(无)"
      if not counts[k] then counts[k] = 0; exts[#exts + 1] = k end
      counts[k] = counts[k] + 1
      extTotal = extTotal + 1
      local r = math.floor((f.rating or 0) / 10) + 1
      if r < 1 then r = 1 elseif r > 10 then r = 10 end
      ratings[r] = ratings[r] + 1
      local dk = (f.folder ~= "" and f.folder) or "(未知)"
      if not dirsMap[dk] then dirsMap[dk] = 0; dirs[#dirs + 1] = dk end
      dirsMap[dk] = dirsMap[dk] + f.size
      if #big < 10 or f.size > bigMin then
        big[#big + 1] = { id = f.id, name = f.name, size = f.size }
        table.sort(big, function(a, b) return a.size > b.size end)
        while #big > 10 do table.remove(big) end
        bigMin = big[#big].size
      end
    end
  end
  table.sort(exts, function(a, b) return counts[a] > counts[b] end)
  local topExt = {}
  for i = 1, math.min(#exts, 8) do topExt[#topExt + 1] = { k = exts[i], n = counts[exts[i]] } end
  table.sort(dirs, function(a, b) return dirsMap[a] > dirsMap[b] end)
  local topDir = {}
  for i = 1, math.min(#dirs, 8) do topDir[#topDir + 1] = { short = shortDir(dirs[i]), size = dirsMap[dirs[i]] } end
  for _, f in ipairs(big) do f.short = clip(f.name, 30) end
  stats = { total = total, files = filesN, exts = topExt, extTotal = extTotal, dirs = topDir, big = big, ratings = ratings }
  statsSelBig = 0
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "click" then
    if stats and #stats.big > 0 then
      local ys = math.max(300 + 30 + #stats.dirs * 26 + 14, 480) + 30
      if ev.y >= ys then
        local idx = math.floor((ev.y - ys) / 24) + 1
        if idx >= 1 and idx <= #stats.big then
          statsSelBig = idx
          files.select(stats.big[idx].id)   -- 点击最大文件榜: 像列表行一样选中并触发预览
        end
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "scroll" then render(view, draw); return end
end
