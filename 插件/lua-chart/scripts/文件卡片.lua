-- 文件卡片：@图表:文件卡片.lua
-- 响应式卡片网格（按窗口宽度自动分列）+ 悬停高亮 + 点击底部详情 + 虚拟滚动
card_records = card_records or {}
card_view = card_view or {}
card_kw = card_kw or ""
card_sort = card_sort or "最大文件"
card_cat = card_cat or "全部"
card_sel = card_sel or ""
card_hover = card_hover or 0
card_total = card_total or 0
card_msg = card_msg or ""

local MAX_CARDS = 400
local CATS = { "全部", "视频", "图片", "文档", "音频", "压缩包", "程序", "其他" }
local SORTS = { "最大文件", "最近修改", "名称↑", "评分↓" }
local CAT_COLOR = {
  ["视频"] = "#e5484d", ["图片"] = "#22c55e", ["文档"] = "#3b82f6", ["音频"] = "#a855f7",
  ["压缩包"] = "#f59e0b", ["程序"] = "#06b6d4", ["其他"] = "#64748b",
}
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

local fit = fmt.clip

local function gridGeom(view)
  local w = view.width
  local pad, gap = 24, 12
  local cols = math.max(1, math.floor((w - pad * 2 + gap) / 212))
  local cardW = math.floor((w - pad * 2 - (cols - 1) * gap) / cols)
  local cardH = 86
  local gridTop = (w < 440) and 228 or 194
  return pad, gap, cols, cardW, cardH, gridTop
end

local function applyFilter()
  local k = string.lower(card_kw)
  local out = {}
  for _, r in ipairs(card_records) do
    local ok = true
    if card_cat ~= "全部" and r.cat ~= card_cat then ok = false end
    if ok and k ~= "" and string.find(string.lower(r.name), k, 1, true) == nil then ok = false end
    if ok then out[#out + 1] = r end
  end
  if card_sort == "最近修改" then
    table.sort(out, function(a, b) return a.mtime > b.mtime end)
  elseif card_sort == "名称↑" then
    table.sort(out, function(a, b) return string.lower(a.name) < string.lower(b.name) end)
  elseif card_sort == "评分↓" then
    table.sort(out, function(a, b)
      if a.rating ~= b.rating then return a.rating > b.rating end
      return a.size > b.size
    end)
  else
    table.sort(out, function(a, b) return a.size > b.size end)
  end
  card_view = out
end

local function cardAt(view, x, y)
  local pad, gap, cols, cardW, cardH, gridTop = gridGeom(view)
  local showN = math.min(#card_view, MAX_CARDS)
  if y < gridTop then return 0 end
  local ri = math.floor((y - gridTop) / (cardH + gap))
  local ci = math.floor((x - pad) / (cardW + gap))
  if ci < 0 or ci >= cols then return 0 end
  local cx = x - (pad + ci * (cardW + gap))
  local cy = y - (gridTop + ri * (cardH + gap))
  if cx < 0 or cx > cardW or cy < 0 or cy > cardH then return 0 end
  local idx = ri * cols + ci + 1
  if idx < 1 or idx > showN then return 0 end
  return idx
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local pad, gap, cols, cardW, cardH, gridTop = gridGeom(view)
  local totalView = #card_view
  local showN = math.min(totalView, MAX_CARDS)
  local rowCount = math.ceil(showN / cols)
  local gridBottom = gridTop + rowCount * (cardH + gap)
  local barH = 76
  local contentH = math.max(gridBottom + barH + 16, 320)
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, fit("文件卡片 · 共 " .. card_total .. " 项 · 匹配 " .. totalView .. " · 显示前 " .. showN .. " 张", math.max(80, hw - 220)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点击卡片选中并预览", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "文件卡片", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:文件卡片.lua · 响应式卡片网格（宽度自适应分列）+ 悬停高亮 + 点击底部详情", { size = "dim", color = "textDim" })

  local inputW = math.max(150, math.min(300, w - 110))
  draw.text(24, 86, "关键词", { size = "dim", color = "textDim" })
  draw.input{ id = "card_kw", x = 84, y = 78, w = inputW, h = 30, value = card_kw, placeholder = "文件名包含…" }

  local narrow = w < 440
  draw.text(24, 126, "分类", { size = "dim", color = "textDim" })
  draw.select{ id = "card_cat", x = 84, y = 118, w = math.min(120, math.max(90, w - 110)), h = 30,
               value = card_cat, options = CATS }
  if narrow then
    draw.select{ id = "card_sort", x = 84, y = 158, w = 150, h = 30, value = card_sort, options = SORTS }
  else
    draw.select{ id = "card_sort", x = 218, y = 118, w = 150, h = 30, value = card_sort, options = SORTS }
  end
  local summaryY = narrow and 200 or 164
  draw.text(24, summaryY, "共 " .. card_total .. " 项 · 匹配 " .. totalView .. " · 显示前 " .. showN .. " 张", { size = "dim", color = "textDim" })

  if showN == 0 then
    draw.text(24, gridTop + 8, "（没有匹配的文件）", { size = "dim", color = "textDim" })
  else
    local firstRow = math.max(0, math.floor((sy - gridTop) / (cardH + gap)))
    local lastRow = math.min(rowCount - 1, math.floor((sy + h - gridTop) / (cardH + gap)) + 1)
    for ri = firstRow, lastRow do
      local y = gridTop + ri * (cardH + gap)
      for ci = 0, cols - 1 do
        local idx = ri * cols + ci + 1
        if idx > showN then break end
        local r = card_view[idx]
        local x = pad + ci * (cardW + gap)
        local hot = (card_hover == idx)
        local selected = (card_sel ~= "" and card_sel == r.key)
        draw.rect(x, y, cardW, cardH, { color = "panel2", radius = 10 })
        if hot or selected then
          draw.rect(x, y, cardW, cardH, { color = "accent", alpha = selected and 0.18 or 0.10, radius = 10 })
          draw.rect(x + 0.5, y + 0.5, cardW - 1, cardH - 1,
                    { color = selected and "accent" or "borderStrong", fill = false,
                      width = selected and 1.6 or 1.0, radius = 10 })
        end
        local bcol = CAT_COLOR[r.cat] or CAT_COLOR["其他"]
        draw.rect(x + 12, y + 14, 44, 44, { color = bcol, radius = 8 })
        local badge = r.ext ~= "" and string.upper(r.ext) or "FILE"
        if #badge > 4 then badge = string.sub(badge, 1, 4) end
        draw.text(x + 34, y + 29, badge, { size = "tiny", color = "#ffffff", align = "center" })
        if r.rating > 0 then
          draw.text(x + cardW - 10, y + 12, "评分 " .. math.floor((r.rating + 5) / 10),
                    { size = "tiny", color = "warn", align = "right" })
        end
        local nameMax = cardW - 78
        if r.rating > 0 then nameMax = cardW - 124 end
        draw.text(x + 64, y + 12, fit(r.name, math.max(50, nameMax)), { size = "dim", color = "text" })
        draw.text(x + 64, y + 34, fmt.size(r.size), { size = "dim", color = "textDim" })
        draw.text(x + 64, y + 54, string.sub(fmt.time(r.mtime), 1, 16), { size = "tiny", color = "textDim" })
      end
    end
  end

  local by = sy + h - barH
  draw.rect(0, by, w, barH, { color = "panel", radius = 0 })
  draw.line(0, by, w, by, { color = "border", width = 1 })
  local rec
  if card_sel ~= "" then
    for _, r in ipairs(card_records) do
      if r.key == card_sel then rec = r; break end
    end
  end
  if rec then
    draw.text(24, by + 8, fit(rec.name, math.max(80, w - 48)), { size = "dim", color = "text" })
    draw.text(24, by + 30, fit(rec.folder ~= "" and rec.folder or "(未知目录)", math.max(80, w - 48)), { size = "dim", color = "textDim" })
    local meta = fmt.size(rec.size) .. " · " .. fmt.time(rec.mtime) .. " · " .. rec.cat
    if rec.rating > 0 then meta = meta .. " · 评分 " .. math.floor((rec.rating + 5) / 10) end
    draw.text(24, by + 52, meta, { size = "dim", color = "textDim" })
  else
    draw.text(24, by + 28, card_msg ~= "" and card_msg or "点击卡片查看详情 · 滚轮浏览更多 · 右键取消选中", { size = "dim", color = "textDim" })
  end
end

function on_search(files, view, draw)
  card_total = files.count()
  local n = math.min(card_total, 4000)
  local recs = {}
  for i = 0, n - 1 do
    local f = files.get(i)
    if not f.isdir then
      local ext = string.lower(f.ext or "")
      recs[#recs + 1] = {
        id = f.id,
        name = f.name,
        ext = ext,
        cat = EXT_CAT[ext] or "其他",
        size = f.size,
        mtime = f.mtime,
        rating = f.rating or 0,
        folder = f.folder,
        key = f.path ~= "" and f.path or tostring(f.id),
      }
    end
  end
  card_records = recs
  card_view = recs
  card_hover = 0
  applyFilter()
  card_msg = "搜索完成：" .. card_total .. " 项，采集前 " .. #recs .. " 个文件"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "input" and ev.id == "card_kw" then
    card_kw = ev.value
    card_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "card_sort" then card_sort = ev.value
    elseif ev.id == "card_cat" then card_cat = ev.value
    end
    card_hover = 0
    applyFilter()
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local idx = cardAt(view, ev.x, ev.y)
    if idx ~= card_hover then card_hover = idx; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if card_hover ~= 0 then card_hover = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local idx = cardAt(view, ev.x, ev.y)
    if idx > 0 then
      local r = card_view[idx]
      card_sel = r.key
      card_msg = "选中：" .. r.name
      files.select(r.id)   -- 像点选列表行一样: 写选中集 + 刷新预览面板
    else
      card_sel = ""
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    card_sel = ""
    card_msg = "已取消选中"
    render(view, draw)
    return
  end
end
