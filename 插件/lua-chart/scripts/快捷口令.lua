-- 快捷口令：@图表:快捷口令.lua
-- 点自绘按钮直接 search.run(条件) 重新搜索；悬停高亮；右键提示
presets = presets or {
  { "视频", "@分类:视频" },
  { "图片", "@分类:图片" },
  { "压缩包", "@分类:压缩包" },
  { "文档", "@分类:文档" },
  { "音频", "@分类:音频" },
  { "程序", "@分类:程序" },
  { "快捷方式", "*.lnk" },
  { "MP4", "*.mp4" },
}
cond = cond or ""
hover = hover or -1
msg = msg or ""
total = total or 0

local function btnAt(view, x, y)
  local bw, bh, gap = 150, 44, 12
  local cols = math.max(1, math.floor((view.width - 48 + gap) / (bw + gap)))
  for i = 1, #presets do
    local ci = (i - 1) % cols
    local ri = math.floor((i - 1) / cols)
    local bx = 24 + ci * (bw + gap)
    local by = 106 + ri * (bh + gap)
    if x >= bx and x <= bx + bw and y >= by and y <= by + bh then return i end
  end
  return -1
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local bw, bh, gap = 150, 44, 12
  local cols = math.max(1, math.floor((w - 48 + gap) / (bw + gap)))
  local rows = math.ceil(#presets / cols)
  local contentH = math.max(h, 140 + rows * (bh + gap) + 80)
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "快捷口令 · 本轮结果 " .. total .. " 个", { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点按钮 search.run 重搜 · 右键看当前条件", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "快捷口令", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:快捷口令.lua · 点按钮 search.run(条件) 重搜；当前条件：" .. (cond ~= "" and cond or "(无)"), { size = "dim", color = "textDim" })
  draw.text(24, 74, "本轮结果：" .. total .. " 个文件", { size = "dim", color = "text" })
  for i, p in ipairs(presets) do
    local ci = (i - 1) % cols
    local ri = math.floor((i - 1) / cols)
    local x = 24 + ci * (bw + gap)
    local y = 106 + ri * (bh + gap)
    local hot = (hover == i)
    draw.rect(x, y, bw, bh, { color = hot and "accent" or "panel2", radius = 8 })
    draw.text(x + bw / 2, y + 13, p[1], { size = "dim", color = hot and "bg1" or "text", align = "center" })
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, msg ~= "" and msg or "点按钮 → search.run(条件)；右键看当前条件", { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  total = files.count()
  msg = "搜索完成：" .. total .. " 个文件"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "move" then
    local i = btnAt(view, ev.x, ev.y)
    if i ~= hover then hover = i; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local i = btnAt(view, ev.x, ev.y)
    if i > 0 then
      cond = presets[i][2]
      hover = i
      msg = "正在搜索：" .. cond
      if not pcall(search.run, cond) then msg = "搜索失败" end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    msg = "右键：当前条件 " .. (cond ~= "" and cond or "(无)")
    render(view, draw)
    return
  end
  if ev.type == "scroll" then render(view, draw); return end
end
