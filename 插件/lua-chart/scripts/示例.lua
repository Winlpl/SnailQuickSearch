-- 示例：按扩展名统计当前结果，画横向条形图；每个文件在行内画大小条
-- 本脚本每窗口常驻一份 Lua 状态机：顶层只执行一次，全局变量跨搜索保留
runs = (runs or 0) + 1   -- 第几次统计（演示全局状态保存）

function on_search(files, view, draw)
  -- 1) 统计：只扫前 2 万行（空搜索全库几百万行时自动截断，需要全量就调大 limit / 超时）
  local n = files.count()
  local limit = math.min(n, 20000)
  local total = 0
  local counts, hits = {}, {}
  local items = {}
  local maxSize = 0
  for i = 0, limit - 1 do
    local f = files.get(i, "id,ext,size,isdir")   -- 只取所需字段，比全字段读取更快
    if not f.isdir then
      total = total + 1
      local k = f.ext ~= "" and string.lower(f.ext) or "(无扩展名)"
      if not counts[k] then counts[k] = 0; hits[#hits + 1] = k end
      counts[k] = counts[k] + 1
      if f.size > 0 then
        items[#items + 1] = { id = f.id, size = f.size }
        if f.size > maxSize then maxSize = f.size end
      end
    end
  end

  -- 2) 整块图表：Top 10 横向条形图（坐标单位 DIP，原点 = 列表区左上角）
  table.sort(hits, function(a, b) return counts[a] > counts[b] end)
  local top = math.min(#hits, 10)
  local maxv = top > 0 and counts[hits[1]] or 1
  local w, h = view.width, view.height
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "示例图表 · 按扩展名 Top " .. top .. " · 第 " .. runs .. " 次", { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "行内细条 = 文件大小占比", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  local rh = math.min(32, math.max(18, (h - 48) / math.max(top, 1)))
  draw.text(12, 10,
            "第 " .. runs .. " 次统计 · 扫描 " .. limit .. " / " .. n .. " · 文件 " .. total,
            { size = "row", color = "text" })
  for i = 1, top do
    local k = hits[i]
    local y = 38 + (i - 1) * rh
    local bw = math.max(2, (w - 190) * counts[k] / maxv)
    draw.rect(130, y + 4, bw, math.max(6, rh - 12), { color = "accent", radius = 4 })
    draw.text(12, y + math.floor(rh / 2) - 8, k, { size = "dim", color = "textDim" })
    draw.text(136 + bw, y + math.floor(rh / 2) - 8, tostring(counts[k]),
              { size = "dim", color = "text" })
  end

  -- 3) 行内嵌图：文件大小相对最大值的细条（画在每行底部）
  if maxSize > 0 then
    local rw, rh2 = view.rowWidth, view.rowHeight
    for _, it in ipairs(items) do
      local r = draw.row(it.id)
      local bw = math.max(2, (rw - 16) * it.size / maxSize)
      r:rect(8, rh2 - 7, bw, 3, { color = "accent", alpha = 0.65, radius = 1.5 })
    end
  end
end
