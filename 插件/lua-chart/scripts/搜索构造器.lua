-- 搜索构造器：@图表:搜索构造器.lua
-- 演示控件联动（分类单选 → 扩展名下拉选项随分类变化）+ 拼查询链
-- 「填入搜索框」= search.set(链, false) 只写入搜索框不执行；「立即搜索」= search.run(链) 执行
sb_cat = sb_cat or "全部"
sb_ext = sb_ext or "任意"
sb_time = sb_time or "不限"
sb_size = sb_size or "不限"
sb_kw = sb_kw or ""
sb_hoverBtn = sb_hoverBtn or 0
sb_msg = sb_msg or ""
sb_total = sb_total or 0
sb_runs = sb_runs or 0

local CATS = {
  { name = "全部", exts = { "任意" } },
  { name = "视频", exts = { "任意", "mp4", "mkv", "avi", "mov", "wmv" } },
  { name = "图片", exts = { "任意", "jpg", "png", "gif", "webp", "bmp" } },
  { name = "文档", exts = { "任意", "pdf", "docx", "xlsx", "pptx", "txt", "md" } },
  { name = "音频", exts = { "任意", "mp3", "flac", "wav", "aac", "m4a" } },
  { name = "压缩包", exts = { "任意", "zip", "rar", "7z", "tar", "gz" } },
  { name = "程序", exts = { "任意", "exe", "msi", "bat", "cmd", "dll" } },
  { name = "快捷方式", exts = { "任意", "lnk", "url" } },
}
local TIME_OPTS = { "不限", "今天", "昨天", "最近7天", "本月" }
local SIZE_OPTS = { "不限", "小于 10MB", "小于 100MB", "大于 100MB", "大于 1GB" }
local SIZE_MAP = {
  ["小于 10MB"] = "<10MB", ["小于 100MB"] = "<100MB",
  ["大于 100MB"] = ">100MB", ["大于 1GB"] = ">1GB",
}

local fit = fmt.clip

local function catNames()
  local out = {}
  for _, c in ipairs(CATS) do out[#out + 1] = c.name end
  return out
end

local function catExts()
  for _, c in ipairs(CATS) do
    if c.name == sb_cat then return c.exts end
  end
  return CATS[1].exts
end

local function buildChain()
  local parts = {}
  if sb_cat ~= "全部" then parts[#parts + 1] = "@分类:" .. sb_cat end
  if sb_ext ~= "任意" then parts[#parts + 1] = "*." .. sb_ext end
  if sb_time ~= "不限" then parts[#parts + 1] = "@修改时间:" .. sb_time end
  local sz = SIZE_MAP[sb_size]
  if sz then parts[#parts + 1] = "@大小:" .. sz end
  local kw = string.match(sb_kw, "^%s*(.-)%s*$")
  if kw and kw ~= "" then parts[#parts + 1] = kw end
  return table.concat(parts, " ")
end

local function btnRects(view)
  local w = view.width
  local x1, y1, w1, h1 = 24, 560, 152, 38
  local x2, w2 = x1 + w1 + 12, 128
  if x2 + w2 > w - 16 then
    w1 = math.max(96, math.floor((w - 66) / 2))
    w2 = w1
    x2 = x1 + w1 + 10
  end
  return x1, y1, w1, h1, x2, y1, w2, h1
end

local function btnAt(view, x, y)
  local x1, y1, w1, h1, x2, y2, w2, h2 = btnRects(view)
  if y >= y1 and y <= y1 + h1 then
    if x >= x1 and x <= x1 + w1 then return 1 end
    if x >= x2 and x <= x2 + w2 then return 2 end
  end
  return 0
end

local function render(view, draw)
  local w, h = view.width, view.height
  local contentH = 690
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    local hleft = "搜索构造器 · " .. sb_cat
    if sb_ext ~= "任意" then hleft = hleft .. " / *." .. sb_ext end
    if sb_time ~= "不限" then hleft = hleft .. " / " .. sb_time end
    if sb_size ~= "不限" then hleft = hleft .. " / " .. sb_size end
    draw.header.text(14, hy, fit(hleft, math.max(80, hw - 240)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "填框不执行 / 立即搜索执行", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "搜索构造器 · 第 " .. sb_runs .. " 次", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:搜索构造器.lua · 单选分类联动下拉选项 · 拼装查询链 · 填框 / 立即搜索", { size = "dim", color = "textDim" })

  draw.text(24, 86, "分类", { size = "dim", color = "textDim" })
  draw.radio{ id = "sb_cat", x = 100, y = 70, w = 160, h = 218,
              options = catNames(), value = sb_cat }

  draw.text(24, 310, "扩展名", { size = "dim", color = "textDim" })
  draw.select{ id = "sb_ext", x = 100, y = 302, w = 190, h = 30, value = sb_ext, options = catExts() }

  draw.text(24, 352, "修改时间", { size = "dim", color = "textDim" })
  draw.select{ id = "sb_time", x = 100, y = 344, w = 190, h = 30, value = sb_time, options = TIME_OPTS }

  draw.text(24, 394, "大小", { size = "dim", color = "textDim" })
  draw.select{ id = "sb_size", x = 100, y = 386, w = 190, h = 30, value = sb_size, options = SIZE_OPTS }

  local inputW = math.max(150, math.min(360, w - 130))
  draw.text(24, 436, "关键词", { size = "dim", color = "textDim" })
  draw.input{ id = "sb_kw", x = 100, y = 428, w = inputW, h = 30, value = sb_kw,
              placeholder = "文件名/搜索词（可留空，回车=立即搜索）" }

  local chain = buildChain()
  draw.rect(24, 476, w - 48, 68, { color = "panel2", radius = 8 })
  draw.text(36, 486, "查询链预览（将拼到 @图表 胶囊之后）", { size = "tiny", color = "textDim" })
  draw.text(36, 510, fit(chain ~= "" and chain or "(空 = 不限条件，查全部)", math.max(80, w - 72)),
            { size = "dim", color = "text" })

  local x1, y1, w1, h1, x2, y2, w2, h2 = btnRects(view)
  local hot1 = (sb_hoverBtn == 1)
  local hot2 = (sb_hoverBtn == 2)
  draw.rect(x1, y1, w1, h1, { color = hot1 and "accent" or "panel2", radius = 8 })
  if not hot1 then
    draw.rect(x1 + 0.5, y1 + 0.5, w1 - 1, h1 - 1, { color = "borderStrong", fill = false, width = 1, radius = 8 })
  end
  draw.text(x1 + w1 / 2, y1 + 11, "填入搜索框", { size = "dim", color = hot1 and "bg1" or "text", align = "center" })
  draw.rect(x2, y2, w2, h2, { color = hot2 and "accent2" or "accent", radius = 8 })
  draw.text(x2 + w2 / 2, y2 + 11, "立即搜索", { size = "dim", color = "bg1", align = "center" })

  draw.text(24, 620, "本轮结果：" .. sb_total .. " 个文件", { size = "dim", color = "text" })
  draw.text(24, 646, fit(sb_msg ~= "" and sb_msg or "填框 = search.set(链,false) 只写入搜索框不执行；立即搜索 = search.run(链) 执行",
                        math.max(80, w - 48)), { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  sb_total = files.count()
  sb_runs = sb_runs + 1
  sb_msg = "搜索完成：" .. sb_total .. " 个文件"
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "scroll" then render(view, draw); return end
  if ev.type == "input" and ev.id == "sb_kw" then
    sb_kw = ev.value
    render(view, draw)
    return
  end
  if ev.type == "input_submit" and ev.id == "sb_kw" then
    sb_kw = ev.value
    local chain = buildChain()
    sb_msg = "正在搜索：" .. (chain ~= "" and chain or "(空)")
    local ok, err = pcall(search.run, chain)
    if not ok then sb_msg = "搜索失败：" .. tostring(err) end
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "sb_cat" then
      sb_cat = ev.value
      sb_ext = "任意"
      sb_msg = "分类切换为「" .. sb_cat .. "」，扩展名选项已联动"
    elseif ev.id == "sb_ext" then
      sb_ext = ev.value
    elseif ev.id == "sb_time" then
      sb_time = ev.value
    elseif ev.id == "sb_size" then
      sb_size = ev.value
    end
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local b = btnAt(view, ev.x, ev.y)
    if b ~= sb_hoverBtn then sb_hoverBtn = b; render(view, draw) end
    return
  end
  if ev.type == "leave" then
    if sb_hoverBtn ~= 0 then sb_hoverBtn = 0; render(view, draw) end
    return
  end
  if ev.type == "click" then
    local b = btnAt(view, ev.x, ev.y)
    if b == 1 then
      local chain = buildChain()
      local ok, err = pcall(search.set, chain, false)
      if ok then
        sb_msg = "已填入搜索框（未执行）：" .. (chain ~= "" and chain or "(空 = 仅 @图表 胶囊)")
      else
        sb_msg = "填入失败：" .. tostring(err)
      end
      render(view, draw)
    elseif b == 2 then
      local chain = buildChain()
      sb_msg = "正在搜索：" .. (chain ~= "" and chain or "(空)")
      local ok, err = pcall(search.run, chain)
      if not ok then sb_msg = "搜索失败：" .. tostring(err) end
      render(view, draw)
    end
    return
  end
  if ev.type == "right_click" then
    sb_cat, sb_ext, sb_time, sb_size, sb_kw = "全部", "任意", "不限", "不限", ""
    sb_msg = "已重置筛选表单"
    render(view, draw)
    return
  end
end
