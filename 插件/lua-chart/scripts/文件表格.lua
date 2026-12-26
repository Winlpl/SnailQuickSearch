-- 文件表格：@图表:文件表格.lua
-- 可排序表格：点列头切换排序（列头吸顶），关键词/分类过滤，点击行选中并触发预览
tb_kw = tb_kw or ""
tb_cat = tb_cat or "全部"
tb_sortKey = tb_sortKey or "size"
tb_sortAsc = tb_sortAsc or false
tb_records = tb_records or {}
tb_view = tb_view or {}
tb_total = tb_total or 0
tb_hover = tb_hover or 0
tb_sel = tb_sel or ""
tb_msg = tb_msg or ""

local CATS = { "全部", "视频", "图片", "文档", "音频", "压缩包", "程序", "其他" }
local EXT_CAT = {}
local function addExts(cat, list)
  for e in string.gmatch(list, "%S+") do EXT_CAT[e] = cat end
end
addExts("视频", "mp4 mkv avi mov wmv flv webm m4v ts rmvb mpg mpeg 3gp")
addExts("图片", "jpg jpeg png gif bmp webp svg ico tif tiff psd heic raw cr2 nef")
addExts("文档", "pdf doc docx xls xlsx ppt pptx txt md rtf odt csv epub wps")
addExts("音频", "mp3 wav flac aac ogg m4a wma ape mid midi")
addExts("压缩包", "zip rar 7z tar gz bz2 xz iso cab tgz")
addExts("程序", "exe msi bat cmd com scr dll sys ps1 vbs jar apk ipa app dmg deb rpm sh")

local HDR_Y = 162
local TABLE_TOP = 196
local ROW_H = 28
local COL_NAMES = { name = "名称", size = "大小", mtime = "修改时间", rating = "评分" }

local fit = fmt.clip

local function tableCols(view)
  local w = view.width
  local sizeW, timeW, rateW = 86, 132, 54
  if w < 560 then sizeW, timeW, rateW = 76, 116, 46 end
  local nameX = 20
  local nameW = math.max(80, w - 64 - sizeW - timeW - rateW)
  local sizeX = nameX + nameW + 8
  local timeX = sizeX + sizeW + 8
  local rateX = timeX + timeW + 8
  return nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW
end

local function applyFilter()
  local k = string.lower(tb_kw)
  local out = {}
  for _, r in ipairs(tb_records) do
    local ok = true
    if tb_cat ~= "全部" and r.cat ~= tb_cat then ok = false end
    if ok and k ~= "" and string.find(string.lower(r.name), k, 1, true) == nil then ok = false end
    if ok then out[#out + 1] = r end
  end
  local key = tb_sortKey
  table.sort(out, function(a, b)
    local va, vb
    if key == "name" then va, vb = string.lower(a.name), string.lower(b.name)
    elseif key == "mtime" then va, vb = a.mtime, b.mtime
    elseif key == "rating" then va, vb = a.rating, b.rating
    else va, vb = a.size, b.size end
    if va == vb then return a.id < b.id end
    if tb_sortAsc then return va < vb end
    return va > vb
  end)
  tb_view = out
end

local function sortByKey(key)
  if tb_sortKey == key then
    tb_sortAsc = not tb_sortAsc
  else
    tb_sortKey = key
    tb_sortAsc = (key == "name")
  end
  applyFilter()
  tb_msg = "排序：" .. (COL_NAMES[key] or key) .. (tb_sortAsc and " ↑" or " ↓")
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local n = #tb_view
  local contentH = TABLE_TOP + math.max(n, 1) * ROW_H + 64
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    local sortTxt = (COL_NAMES[tb_sortKey] or tb_sortKey) .. (tb_sortAsc and " ↑" or " ↓")
    draw.header.text(14, hy, fit("文件表格 · 匹配 " .. n .. " / " .. #tb_records .. " 条 · 总结果 " .. tb_total .. " 项 · 排序 " .. sortTxt, math.max(80, hw - 240)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点列头排序 · 点行选中并预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "文件表格", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:文件表格.lua · 关键词/分类过滤 + 点列头排序（表头吸顶）+ 点击行选中并触发预览", { size = "dim", color = "textDim" })

  local inputW = math.max(150, math.min(300, w - 110))
  draw.text(24, 86, "关键词", { size = "dim", color = "textDim" })
  draw.input{ id = "tb_kw", x = 84, y = 78, w = inputW, h = 30, value = tb_kw, placeholder = "文件名包含…" }
  draw.text(24, 126, "分类", { size = "dim", color = "textDim" })
  draw.select{ id = "tb_cat", x = 84, y = 118, w = 120, h = 30, value = tb_cat, options = CATS }

  local nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW = tableCols(view)
  local visTop, visBot = sy, sy + h
  local first = math.max(1, math.floor((visTop - TABLE_TOP) / ROW_H) + 1)
  local last = math.min(n, math.ceil((visBot - TABLE_TOP) / ROW_H) + 1)
  if n == 0 then
    draw.text(24, TABLE_TOP + 8, "（没有匹配的文件）", { size = "dim", color = "textDim" })
  else
    for i = first, last do
      local r = tb_view[i]
      local ry = TABLE_TOP + (i - 1) * ROW_H
      if r.key == tb_sel then
        draw.rect(12, ry, w - 24, ROW_H - 1, { color = "accent", alpha = 0.16, radius = 4 })
      elseif i == tb_hover then
        draw.rect(12, ry, w - 24, ROW_H - 1, { color = "panel2", radius = 4 })
      elseif i % 2 == 0 then
        draw.rect(12, ry, w - 24, ROW_H - 1, { color = "panel2", alpha = 0.55, radius = 4 })
      end
      draw.text(nameX, ry + 5, fit(r.name, nameW - 8), { size = "dim", color = "text" })
      draw.text(sizeX + sizeW, ry + 5, fmt.size(r.size), { size = "dim", color = "textDim", align = "right" })
      draw.text(timeX, ry + 5, string.sub(fmt.time(r.mtime), 1, 16), { size = "dim", color = "textDim" })
      draw.text(rateX + rateW, ry + 5, r.rating > 0 and string.format("%.1f", r.rating / 10) or "-",
                { size = "dim", color = r.rating > 0 and "warn" or "textFaint", align = "right" })
    end
  end

  -- 吸顶列头 (最后画盖住滚上来的行; 未滚动时停在 HDR_Y, 滚过它后钉在视口顶)
  local hy = math.max(HDR_Y, sy)
  draw.rect(0, hy, w, 30, { color = "panel2" })
  draw.line(0, hy + 29.5, w, hy + 29.5, { color = "border", width = 1 })
  local asc = tb_sortAsc and " ↑" or " ↓"
  local function label(key)
    return COL_NAMES[key] .. (tb_sortKey == key and asc or "")
  end
  draw.text(nameX, hy + 6, label("name"), { size = "dim", color = tb_sortKey == "name" and "accent" or "textDim" })
  draw.text(sizeX + sizeW, hy + 6, label("size"), { size = "dim", color = tb_sortKey == "size" and "accent" or "textDim", align = "right" })
  draw.text(timeX, hy + 6, label("mtime"), { size = "dim", color = tb_sortKey == "mtime" and "accent" or "textDim" })
  draw.text(rateX + rateW, hy + 6, label("rating"), { size = "dim", color = tb_sortKey == "rating" and "accent" or "textDim", align = "right" })

  draw.rect(0, sy + h - 28, w, 28, { color = "bg1" })
  draw.text(24, sy + h - 23, tb_msg ~= "" and tb_msg or "点列头排序 · 点行选中并触发预览 · 滚轮浏览", { size = "dim", color = "textDim" })
end

local function headerY(view)
  return math.max(HDR_Y, view.scrollY or 0)
end

local function sortKeyAt(view, x)
  local nameX, nameW, sizeX, sizeW, timeX, timeW, rateX, rateW = tableCols(view)
  if x >= nameX - 4 and x <= nameX + nameW then return "name" end
  if x >= sizeX - 4 and x <= sizeX + sizeW then return "size" end
  if x >= timeX - 4 and x <= timeX + timeW then return "mtime" end
  if x >= rateX - 4 and x <= rateX + rateW then return "rating" end
  return ""
end

function on_search(files, view, draw)
  tb_total = files.count()
  local n = math.min(tb_total, 4000)
  local recs = {}
  for i = 0, n - 1 do
    local f = files.get(i)
    if not f.isdir then
      local ext = string.lower(f.ext or "")
      recs[#recs + 1] = {
        id = f.id,
        key = f.path ~= "" and f.path or tostring(f.id),
        name = f.name,
        cat = EXT_CAT[ext] or "其他",
        size = f.size,
        mtime = f.mtime,
        rating = f.rating or 0,
      }
    end
  end
  tb_records = recs
  tb_hover = 0
  tb_sel = ""
  applyFilter()
  tb_msg = "搜索完成：" .. tb_total .. " 项，采集前 " .. #recs .. " 个文件"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "input" and ev.id == "tb_kw" then
    tb_kw = ev.value
    tb_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "change" and ev.id == "tb_cat" then
    tb_cat = ev.value
    tb_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local hov = 0
    local hy = headerY(view)
    if ev.y >= hy and ev.y <= hy + 30 then
      hov = 0
    elseif ev.y >= TABLE_TOP and ev.y < TABLE_TOP + #tb_view * ROW_H then
      hov = math.floor((ev.y - TABLE_TOP) / ROW_H) + 1
    end
    if hov ~= tb_hover then tb_hover = hov; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if tb_hover ~= 0 then tb_hover = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local hy = headerY(view)
    if ev.y >= hy and ev.y <= hy + 30 then
      local key = sortKeyAt(view, ev.x)
      if key ~= "" then sortByKey(key) end
      render(view, draw)
      return
    end
    if ev.y >= TABLE_TOP then
      local idx = math.floor((ev.y - TABLE_TOP) / ROW_H) + 1
      if idx >= 1 and idx <= #tb_view then
        local r = tb_view[idx]
        tb_sel = r.key
        tb_msg = "选中 #" .. idx .. "：" .. r.name .. " (" .. fmt.size(r.size) .. ")"
        files.select(r.id)
        render(view, draw)
        return
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    tb_sel = ""
    tb_msg = "已取消选中"
    render(view, draw)
    return
  end
end
