-- 文件筛选：@图表:文件筛选.lua
-- 组件 (输入框/下拉框/复选框/滑块) + 脚本内过滤排序 + draw.content 虚拟滚动长列表
kw = kw or ""
sortMode = sortMode or "大小↓"
minMB = minMB or 0
onlyExt = onlyExt or false
records = records or {}
viewRows = viewRows or {}
selId = selId or -1
total = total or 0
msg = msg or ""
local ROW = 26
local LIST_TOP = 276

local function applyFilter()
  viewRows = {}
  local k = string.lower(kw)
  local extOnly = nil
  if #k >= 3 and string.sub(k, 1, 2) == "*." then extOnly = string.sub(k, 3) end
  for _, r in ipairs(records) do
    local ok = true
    if minMB > 0 and r.size < minMB * 1048576 then ok = false end
    if ok and onlyExt and r.ext == "" then ok = false end
    if ok and k ~= "" then
      if extOnly then
        ok = (r.ext == extOnly)
      else
        ok = string.find(string.lower(r.name), k, 1, true) ~= nil
      end
    end
    if ok then viewRows[#viewRows + 1] = r end
  end
  if sortMode == "大小↓" then
    table.sort(viewRows, function(a, b) return a.size > b.size end)
  elseif sortMode == "大小↑" then
    table.sort(viewRows, function(a, b) return a.size < b.size end)
  else
    table.sort(viewRows, function(a, b) return string.lower(a.name) < string.lower(b.name) end)
  end
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local contentH = LIST_TOP + math.max(#viewRows, 1) * ROW + 40
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "文件筛选 · 匹配 " .. #viewRows .. " / " .. #records .. " 条 · 总结果 " .. total, { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点击行选中并预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "文件筛选", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:文件筛选.lua · 组件 + 脚本内过滤排序 + 虚拟滚动长列表", { size = "dim", color = "textDim" })

  local ctlW = math.max(160, math.min(280, w - 130))
  draw.text(24, 86, "关键词", { size = "dim", color = "textDim" })
  draw.input{ id = "kw", x = 100, y = 78, w = ctlW, h = 30, value = kw, placeholder = "文件名包含；*.mp4 按扩展名" }
  draw.text(24, 126, "排序", { size = "dim", color = "textDim" })
  draw.select{ id = "sort", x = 100, y = 118, w = 160, h = 30, value = sortMode, options = { "大小↓", "大小↑", "名称↑" } }
  draw.checkbox{ id = "onlyExt", x = 100, y = 158, w = 220, h = 24, label = "只看带扩展名的", value = onlyExt and "1" or "0" }
  local sliderW = math.max(120, math.min(240, w - 200))
  draw.text(24, 198, "最小大小", { size = "dim", color = "textDim" })
  draw.slider{ id = "min", x = 100, y = 194, w = sliderW, h = 24, value = tostring(minMB), min = 0, max = 100, step = 5 }
  draw.text(100 + sliderW + 12, 198, tostring(minMB) .. " MB", { size = "dim", color = "text" })

  draw.text(24, 238, "筛选结果：" .. #viewRows .. " / " .. #records .. " 条（总结果 " .. total .. "）", { size = "dim", color = "text" })
  draw.line(24, LIST_TOP - 12, w - 24, LIST_TOP - 12, { color = "border", width = 1 })
  if #viewRows == 0 then
    draw.text(24, LIST_TOP, "（没有匹配的文件）", { size = "dim", color = "textDim" })
  else
    local first = math.max(1, math.floor((sy - LIST_TOP) / ROW) + 1)
    local last = math.min(#viewRows, math.ceil((sy + h - LIST_TOP) / ROW))
    for i = first, last do
      local r = viewRows[i]
      local ry = LIST_TOP + (i - 1) * ROW
      if r.id == selId then
        draw.rect(16, ry, w - 40, ROW - 2, { color = "accent", alpha = 0.16, radius = 4 })
      elseif i % 2 == 0 then
        draw.rect(16, ry, w - 40, ROW - 2, { color = "panel2", radius = 4 })
      end
      draw.text(24, ry + 4, string.format("%4d. %s", i, r.name), { size = "dim", color = "text" })
      if w >= 520 then
        draw.text(w - 220, ry + 4, r.ext ~= "" and ("." .. r.ext) or "-", { size = "dim", color = "textDim" })
      end
      draw.text(math.max(24, w - 130), ry + 4, fmt.size(r.size), { size = "dim", color = "textDim" })
    end
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, msg ~= "" and msg or ("共 " .. #viewRows .. " 条匹配 · 滚轮查看"), { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  total = files.count()
  records = {}
  local n = math.min(total, 20000)
  for i = 0, n - 1 do
    local f = files.get(i)
    if not f.isdir then
      records[#records + 1] = { id = f.id, name = f.name, ext = f.ext ~= "" and string.lower(f.ext) or "", size = f.size }
      if #records >= 2000 then break end
    end
  end
  applyFilter()
  selId = -1
  msg = "搜索完成：" .. total .. " 个文件，采集前 " .. #records .. " 条供筛选"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "input" and ev.id == "kw" then
    kw = ev.value
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "sort" then sortMode = ev.value
    elseif ev.id == "onlyExt" then onlyExt = ev.checked
    elseif ev.id == "min" then minMB = tonumber(ev.value) or minMB
    end
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "click" then
    if ev.y >= LIST_TOP then
      local idx = math.floor((ev.y - LIST_TOP) / ROW) + 1
      if idx >= 1 and idx <= #viewRows then
        local r = viewRows[idx]
        selId = r.id
        msg = "点选 #" .. idx .. "：" .. r.name .. " (" .. fmt.size(r.size) .. ")"
        files.select(r.id)   -- 像点选列表行一样: 写选中集 + 刷新预览面板
        render(view, draw)
        return
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    msg = "右键 @ (" .. math.floor(ev.x) .. ", " .. math.floor(ev.y) .. ")"
    render(view, draw)
    return
  end
end
