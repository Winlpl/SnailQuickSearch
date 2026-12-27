-- 搜索语法速查：@图表:搜索语法速查.lua
-- 单击语法块 = search.set(语法, false) 只写入搜索框不执行；双击 = search.run(语法) 立即搜索；右键看说明
sv_hover = sv_hover or 0
sv_last = sv_last or ""
sv_msg = sv_msg or ""
sv_total = sv_total or 0

local GROUPS = {
  { title = "通配符与关键词", items = {
    { "*.mp4", "按扩展名匹配 mp4 文件" },
    { "*.jpg", "按扩展名匹配 jpg 图片" },
    { "*.pdf", "按扩展名匹配 pdf 文档" },
    { "*.lnk", "按扩展名匹配快捷方式" },
    { "关键词", "直接输入文字匹配文件名/路径" },
  } },
  { title = "@分类 胶囊", items = {
    { "@分类:视频", "视频类文件" },
    { "@分类:图片", "图片类文件" },
    { "@分类:文档", "文档类文件" },
    { "@分类:音频", "音频类文件" },
    { "@分类:压缩包", "压缩包文件" },
    { "@分类:程序", "可执行程序类" },
    { "@分类:快捷方式", "快捷方式文件" },
    { "@分类:文件夹", "仅文件夹" },
  } },
  { title = "@修改时间 胶囊", items = {
    { "@修改时间:今天", "今天修改过" },
    { "@修改时间:昨天", "昨天修改过" },
    { "@修改时间:最近7天", "最近 7 天修改过" },
    { "@修改时间:本月", "本月修改过" },
  } },
  { title = "@大小 胶囊", items = {
    { "@大小:空文件", "0 字节空文件" },
    { "@大小:<10MB", "小于 10 MB" },
    { "@大小:<100MB", "小于 100 MB" },
    { "@大小:>100MB", "大于 100 MB" },
    { "@大小:>1GB", "大于 1 GB" },
  } },
  { title = "@属性 胶囊", items = {
    { "@属性:隐藏", "隐藏文件/文件夹" },
    { "@属性:只读", "只读文件" },
  } },
}
local TOTAL_CHIPS = 0
for _, g in ipairs(GROUPS) do TOTAL_CHIPS = TOTAL_CHIPS + #g.items end

local fit = fmt.clip

local textPx = fmt.width

-- 流式布局: 每个语法块的矩形 (内容坐标) + 分组标题位置 + 总内容高
local function buildLayout(view)
  local w = view.width
  local pad, gap, chipH = 24, 10, 30
  local items, titles = {}, {}
  local y = 96
  for _, g in ipairs(GROUPS) do
    titles[#titles + 1] = { title = g.title, x = pad, y = y }
    y = y + 28
    local x = pad
    for _, c in ipairs(g.items) do
      local cw = math.max(64, math.min(textPx(c[1]) + 24, math.max(80, w - pad * 2)))
      if x + cw > w - pad and x > pad then
        x = pad
        y = y + chipH + 8
      end
      items[#items + 1] = { x = x, y = y, w = cw, h = chipH, tok = c[1], desc = c[2] }
      x = x + cw + gap
    end
    y = y + chipH + 24
  end
  return items, titles, y + 36
end

local function chipAt(view, x, y)
  local items = buildLayout(view)
  for i, it in ipairs(items) do
    if x >= it.x and x <= it.x + it.w and y >= it.y and y <= it.y + it.h then return i end
  end
  return 0
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local items, titles, contentH = buildLayout(view)
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, fit("搜索语法速查 · " .. TOTAL_CHIPS .. " 条 · 单击填框（不执行）· 双击立即搜索", math.max(80, hw - 130)), { size = "dim", color = "text" })
    if hw >= 560 then
      draw.header.text(hw - 14, hy, "右键看说明", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "搜索语法速查", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:搜索语法速查.lua · 单击语法块只填入搜索框（search.set 不执行）；双击立即搜索（search.run）", { size = "dim", color = "textDim" })

  for _, t in ipairs(titles) do
    draw.text(t.x, t.y, t.title, { size = "dim", color = "accent" })
  end
  local hoverIt = nil
  for i, it in ipairs(items) do
    local hot = (sv_hover == i)
    local last = (sv_last == it.tok)
    draw.rect(it.x, it.y, it.w, it.h, { color = hot and "accent" or (last and "accent2" or "panel2"), alpha = hot and 0.28 or (last and 0.22 or 1.0), radius = 8 })
    if hot or last then
      draw.rect(it.x + 0.5, it.y + 0.5, it.w - 1, it.h - 1, { color = hot and "accent" or "accent2", fill = false, width = 1, radius = 8 })
    end
    draw.text(it.x + it.w / 2, it.y + 7, it.tok, { size = "dim", color = "text", align = "center" })
    if hot then hoverIt = it end
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  local foot
  if hoverIt then
    foot = hoverIt.tok .. " —— " .. hoverIt.desc .. " · 单击填框 / 双击立即搜索"
  else
    foot = sv_msg ~= "" and sv_msg or "单击语法块只填入搜索框 · 双击立即搜索 · 右键看说明"
  end
  draw.text(24, sy + h - 24, fit(foot, math.max(80, w - 48)), { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  sv_total = files.count()
  sv_msg = "搜索完成：" .. sv_total .. " 个文件"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  if ev.type == "scroll" or ev.type == "resize" then render(view, draw); return end
  if ev.type == "move" then
    local i = chipAt(view, ev.x, ev.y)
    if i ~= sv_hover then sv_hover = i; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if sv_hover ~= 0 then sv_hover = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local i = chipAt(view, ev.x, ev.y)
    if i > 0 then
      local items = buildLayout(view)
      local tok = items[i].tok
      sv_last = tok
      sv_hover = i
      sv_msg = "已填入搜索框（未执行）：" .. tok
      local ok, err = pcall(search.set, tok, false)
      if not ok then sv_msg = "填入失败：" .. tostring(err) end
    end
    render(view, draw)
    return
  end
  if ev.type == "dblclick" then
    local i = chipAt(view, ev.x, ev.y)
    if i > 0 then
      local items = buildLayout(view)
      local tok = items[i].tok
      sv_last = tok
      sv_hover = i
      sv_msg = "已执行搜索：" .. tok
      local ok, err = pcall(search.run, tok)
      if not ok then sv_msg = "搜索失败：" .. tostring(err) end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    local i = chipAt(view, ev.x, ev.y)
    if i > 0 then
      local items = buildLayout(view)
      sv_msg = items[i].tok .. " —— " .. items[i].desc
    end
    render(view, draw)
    return
  end
end
