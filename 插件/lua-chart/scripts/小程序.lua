-- 自绘搜索小程序：在搜索框输入 @图表:小程序.lua 进入
-- 输入框回车或点「搜索」→ search.run 走宿主搜索链 → on_search 重新画结果
-- 长页面: draw.content(总高) 声明整页高度 → 宿主出右侧滚动条 (滚轮/拖动/翻页键);
--   滚动时收到 on_event{type="scroll"}，按 view.scrollY 只画可见行 (网页式虚拟滚动);
--   指针事件 ev.x/ev.y 也是内容坐标 (视口 y + scrollY)，与绘制坐标同一套。
cond = cond or ""
hoverX = hoverX or -1
hoverY = hoverY or -1
msg = msg or ""
lastTotal = 0
lastTop = {}
lastList = lastList or {}
lastSel = lastSel or 0

local ROW_H = 26
local LIST_MAX = 500

local function btnRect(view)
  local bw = math.max(160, math.min(360, view.width - 260))
  local bx, by = 70 + bw + 10, 84
  if bx + 84 > view.width - 16 then bx = 24; by = 126 end
  return bx, by, 84, 34
end

local function listTop()
  return 202 + math.max(#lastTop, 1) * 26 + 24
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local top = listTop()
  local contentH = top + #lastList * ROW_H + 48
  draw.content(contentH)   -- 声明整页高度: 超视口宿主出滚动条, 坐标 1:1 不缩放
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "Lua 搜索小程序 · 结果 " .. lastTotal .. " 个 · 列表 " .. #lastList .. " 行", { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "回车 / 点搜索 重搜 · 点击行预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  -- 可见视口背景 (内容坐标 sy..sy+h)
  draw.rect(0, sy, w, h, { color = "bg1" })

  -- 顶部搜索/统计区 (随页面滚动; 滚出视口由宿主裁剪)
  draw.text(24, 20, "Lua 搜索小程序", { size = "row", color = "text" })
  draw.text(24, 50, "示例 @图表:小程序.lua · 输入条件回车或点「搜索」重新搜索 · 向下滚动看长列表", { size = "dim", color = "textDim" })

  draw.text(24, 92, "条件", { size = "dim", color = "textDim" })
  local iw = math.max(160, math.min(360, w - 260))
  draw.input{ id = "q", x = 70, y = 84, w = iw, h = 34,
              value = cond, placeholder = "例如 *.mp4 / 大小>1G / @分类:视频" }

  local bx, by, bw, bh = btnRect(view)
  local hot = hoverX >= bx and hoverX <= bx + bw and hoverY >= by and hoverY <= by + bh
  draw.rect(bx, by, bw, bh, { color = hot and "accent2" or "accent", radius = 8 })
  draw.text(bx + bw / 2, by + 9, "搜索", { size = "dim", color = "text", align = "center" })

  draw.text(24, 140, cond ~= "" and ("当前条件：" .. cond) or "当前条件：(空 = 全库)", { size = "dim", color = "textDim" })
  draw.text(24, 168, "本轮结果：" .. lastTotal .. " 个文件", { size = "row", color = "text" })
  local y = 202
  local maxv = lastTop[1] and lastTop[1].n or 1
  for _, it in ipairs(lastTop) do
    local bw2 = math.max(2, (w - 260) * it.n / maxv)
    draw.rect(150, y + 3, bw2, 16, { color = "accent", radius = 4 })
    draw.text(24, y + 1, "." .. it.k, { size = "dim", color = "textDim" })
    draw.text(156 + bw2, y + 1, tostring(it.n), { size = "dim", color = "text" })
    y = y + 26
  end

  -- 长列表: 只画视口内可见行 (内容坐标, 滚动由宿主平移)
  if #lastList == 0 then
    draw.text(24, top, "（没有可列出的文件）", { size = "dim", color = "textDim" })
  else
    local firstIdx = math.max(1, math.floor((sy - top) / ROW_H) + 1)
    local lastIdx = math.min(#lastList, math.ceil((sy + h - top) / ROW_H))
    for i = firstIdx, lastIdx do
      local it = lastList[i]
      local ry = top + (i - 1) * ROW_H
      if lastSel == i then
        draw.rect(16, ry, w - 44, ROW_H - 2, { color = "accent", alpha = 0.16, radius = 4 })
      elseif i % 2 == 0 then
        draw.rect(16, ry, w - 44, ROW_H - 2, { color = "panel2", radius = 4 })
      end
      draw.text(24, ry + 4, i .. ". " .. it.name, { size = "dim", color = "text" })
      draw.text(w - 150, ry + 4, it.sizeText, { size = "dim", color = "textDim" })
    end
  end
  -- 视口底部固定提示条 (内容坐标 sy + h = 视口底; 铺底遮住滚过下面的行文字)
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, msg ~= "" and msg or ("共 " .. #lastList .. " 行 · 滚轮/拖动滚动条查看"), { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  lastTotal = files.count()
  files.progress("正在统计文件类型…")
  msg = "搜索完成：" .. lastTotal .. " 个文件"
  lastSel = 0
  local counts = {}
  lastList = {}
  local firstRows = {}
  -- 全量统计扩展名 + 记下前 LIST_MAX 个非目录行的行号 (原生批量列扫, 不逐行建表)
  local CHUNK = 16384
  local done = 0
  while done < lastTotal do
    local b = files.batch(done, CHUNK, "isdir,ext")
    local n = b.n
    if n <= 0 then break end
    local isdir = b.isdir
    local exts = b.ext
    for j = 1, n do
      if not isdir[j] then
        local e = exts[j]
        local k = e ~= "" and string.lower(e) or "(无扩展名)"
        counts[k] = (counts[k] or 0) + 1
        if #firstRows < LIST_MAX then
          firstRows[#firstRows + 1] = done + j - 1
        end
      end
    end
    done = done + n
  end
  for _, idx in ipairs(firstRows) do
    local f = files.get(idx)
    lastList[#lastList + 1] = { id = f.id, name = f.name, sizeText = fmt.size(f.size) }
  end
  lastTop = {}
  for k, v in pairs(counts) do lastTop[#lastTop + 1] = { k = k, n = v } end
  table.sort(lastTop, function(a, b) return a.n > b.n end)
  while #lastTop > 6 do table.remove(lastTop) end
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then
    render(view, draw)   -- 滚动: 按新的 view.scrollY 重画可见行
    return
  end
  if ev.type == "input" and ev.id == "q" then
    cond = ev.value
    render(view, draw)
    return
  end
  if ev.type == "input_submit" and ev.id == "q" then
    cond = ev.value
    msg = "正在搜索：" .. cond
    if not pcall(search.run, cond) then msg = "搜索失败" end
    render(view, draw)
    return
  end
  if ev.type == "move" then
    hoverX, hoverY = ev.x, ev.y
    render(view, draw)
    return
  end
  if ev.type == "click" then
    hoverX, hoverY = ev.x, ev.y
    local bx, by, bw, bh = btnRect(view)
    if ev.x >= bx and ev.x <= bx + bw and ev.y >= by and ev.y <= by + bh then
      msg = "正在搜索：" .. cond
      if not pcall(search.run, cond) then msg = "搜索失败" end
    elseif #lastList > 0 and ev.y >= listTop() then
      local idx = math.floor((ev.y - listTop()) / ROW_H) + 1
      if idx >= 1 and idx <= #lastList then
        lastSel = idx
        msg = "选中 #" .. idx .. "：" .. lastList[idx].name
        files.select(lastList[idx].id)   -- 像点选列表行一样: 写选中集 + 刷新预览面板
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    msg = "收到右键 @ (" .. math.floor(ev.x) .. ", " .. math.floor(ev.y) .. ")"
    render(view, draw)
    return
  end
  if ev.type == "input_blur" and ev.id == "q" then
    cond = ev.value
    return
  end
end
