-- 极光驾驶舱：@图表:极光驾驶舱.lua
-- 深色极光主题的实时虚拟长页（默认列表的替代样式）：按引擎顺序实时读取可见行，只绘制视口内条目
-- 交互：滚轮/拖动实时浏览全部结果，悬停高亮，点击行选中并刷新右侧预览，双击打开，右键菜单

aurora_hover = aurora_hover or 0
aurora_total = aurora_total or 0

local LIVE_FIELDS = "id,name,folder,size,mtime,isdir,ext,rating"
local BG = "#070E1B"
local PANEL = "#0C1A2E"
local PANEL_HOVER = "#12253D"
local BORDER = "#1C3554"
local CYAN = "#38BDF8"
local VIOLET = "#A78BFA"
local TEXT = "#E6F4FF"
local TEXT_DIM = "#8DB0D3"
local TEXT_FAINT = "#5C7EA3"

local PAD = 16
local HERO_H = 92
local ROWS_TOP = 14 + HERO_H + 12
local ROW_H = 56
local ROW_STEP = 64
local SIZE_REF = 4 * 1024 * 1024 * 1024

local COVER = {
  ["视频"] = "#7F1D1D", ["图片"] = "#065F46", ["文档"] = "#1E3A8A",
  ["音频"] = "#581C87", ["压缩包"] = "#78350F", ["程序"] = "#164E63", ["其他"] = "#334155",
  ["文件夹"] = "#78350F",
}
local SOFT = {
  ["视频"] = "#FCA5A5", ["图片"] = "#6EE7B7", ["文档"] = "#93C5FD",
  ["音频"] = "#D8B4FE", ["压缩包"] = "#FCD34D", ["程序"] = "#67E8F9", ["其他"] = "#CBD5E1",
  ["文件夹"] = "#FDE68A",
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

local BADGE = { jpeg = "JPG", html = "HTM", docx = "DOC", xlsx = "XLS", pptx = "PPT", webp = "WEB", tiff = "TIF", mpeg = "MPG" }
local function badgeText(isDir, ext)
  if isDir then return "DIR" end
  local e = string.lower(ext or "")
  if e == "" then return "BIN" end
  return BADGE[e] or string.upper(string.sub(e, 1, 3))
end

local fit = fmt.clip

local function rowAt(view, y, total)
  local sy = view.scrollY or 0
  local cy = sy + y
  if cy < ROWS_TOP then return 0 end
  local ri = math.floor((cy - ROWS_TOP) / ROW_STEP)
  local ly = cy - (ROWS_TOP + ri * ROW_STEP)
  if ly > ROW_H then return 0 end
  local idx = ri + 1
  if idx < 1 or idx > total then return 0 end
  return idx
end

local function render(view, draw)
  local w, h = view.width, view.height or 0
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  local n = math.max(0, aurora_total)
  local naturalH = ROWS_TOP + math.max(1, n) * ROW_STEP + 24
  local contentH = math.max(naturalH, h)

  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = BG })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    draw.header.rect(0, 0, hw, hh, { color = "#081426" })
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = CYAN, alpha = 0.55, width = 1 })
    draw.header.circle(14, hh / 2, 2.5, { color = CYAN })
    local hy = math.max(1, math.floor((hh - 15) / 2))
    draw.header.text(24, hy, fit("极光驾驶舱 · 全部 " .. fmt.num(n) .. " 项 · 实时读取", math.max(100, hw - 250)),
                     { size = "dim", color = "#D7F3FF" })
    if hw >= 480 then
      draw.header.text(hw - 14, hy, "滚轮浏览 · 点行预览 · 双击打开 · 右键菜单", { size = "tiny", color = "#7FB0D6", align = "right" })
    end
  end

  -- ── 极光横幅（随内容滚动，滚出视口后不再绘制）──────────────────────
  local innerW = math.max(200, w - PAD * 2)
  local heroY = 14 - sy
  if heroY + HERO_H > 0 then
    local hx = PAD
    draw.rect(hx, heroY, innerW, HERO_H, { color = "#0A1A30", radius = 16 })
    draw.rect(hx + 0.5, heroY + 0.5, innerW - 1, HERO_H - 1, { color = "#1D4166", fill = false, width = 1, radius = 16 })
    local showDeco = innerW >= 470
    local cx = hx + innerW - (showDeco and 172 or 38)
    local cy = heroY + HERO_H / 2
    local br = math.min(HERO_H / 2 - 8, showDeco and 32 or 24)
    draw.circle(cx, cy, br, { color = "#22D3EE", alpha = 0.18 })
    draw.circle(cx, cy, br * 0.66, { color = VIOLET, alpha = 0.26 })
    draw.circle(cx, cy, br * 0.34, { color = CYAN, alpha = 0.32 })
    draw.circle(cx, cy, br * 0.9, { color = "#A5F3FC", alpha = 0.25, fill = false, width = 1.2 })
    draw.circle(cx + br * 0.52, cy - br * 0.5, 2.5, { color = "#E0F2FE", alpha = 0.65 })
    if showDeco then
      draw.line(cx - br * 1.5, cy, cx + br * 1.3, cy, { color = CYAN, alpha = 0.16, width = 1 })
      draw.line(cx, cy - br * 1.3, cx, cy + br * 1.3, { color = CYAN, alpha = 0.16, width = 1 })
    end

    local tx = hx + 20
    draw.text(tx, heroY + 12, "AURORA FLIGHT DECK", { size = "tiny", color = "#7DD3FC" })
    draw.text(tx, heroY + 30, "一眼看清这批结果", { size = "row", color = "#F4FAFF" })
    local subMax = showDeco and (innerW - 222) or (innerW - 40)
    draw.text(tx, heroY + 57, fit("共 " .. fmt.num(n) .. " 项结果 · 滚动实时读取，只绘制视口内可见行", math.max(80, subMax)),
              { size = "tiny", color = TEXT_DIM })
    draw.text(tx, heroY + 73, "实时虚拟长页 · 点行预览 · 双击打开 · 右键菜单", { size = "tiny", color = TEXT_FAINT })
    if showDeco then
      draw.text(hx + innerW - 20, heroY + 18, "全部结果", { size = "tiny", color = TEXT_FAINT, align = "right" })
      draw.text(hx + innerW - 20, heroY + 35, fmt.num(n), { size = "row", color = "#F4FAFF", align = "right" })
      draw.text(hx + innerW - 20, heroY + 63, "实时直读", { size = "tiny", color = "#7DD3FC", align = "right" })
    end
  end

  -- ── 实时行（只取视口内可见行；每行直接 files.get 现取引擎结果）──────
  if n == 0 then
    local ey = ROWS_TOP - sy + 4
    draw.rect(PAD, ey, innerW, 118, { color = PANEL, radius = 14 })
    draw.rect(PAD + 0.5, ey + 0.5, innerW - 1, 117, { color = BORDER, fill = false, width = 1, radius = 14 })
    draw.circle(PAD + 44, ey + 59, 17, { color = CYAN, alpha = 0.16 })
    draw.circle(PAD + 44, ey + 59, 4.5, { color = CYAN, alpha = 0.85 })
    draw.text(PAD + 74, ey + 38, "没有搜索结果", { size = "row", color = TEXT })
    draw.text(PAD + 74, ey + 62, "换一个关键词或去掉筛选条件再试", { size = "tiny", color = TEXT_DIM })
  else
    local firstRow = math.max(0, math.floor((sy - ROWS_TOP) / ROW_STEP))
    local lastRow = math.min(n - 1, math.floor((sy + h - ROWS_TOP) / ROW_STEP) + 1)
    local nameW = math.max(80, innerW - 64 - 60 - 150)
    local metaW = math.max(72, math.min(132, math.floor(innerW * 0.17)))
    for ri = firstRow, lastRow do
      local idx = ri + 1
      local ry = ROWS_TOP + ri * ROW_STEP - sy
      if ry + ROW_H > 0 and ry < h then
        local f = files.get(ri, LIVE_FIELDS)
        if f then
          local ext = string.lower(f.ext or "")
          local isDir = f.isdir and true or false
          local cat = isDir and "文件夹" or (EXT_CAT[ext] or "其他")
          local coverCol = COVER[cat] or COVER["其他"]
          local softCol = SOFT[cat] or SOFT["其他"]
          local hov = (idx == aurora_hover)
          local selected = (selSet[f.id] == true)

          draw.rect(PAD, ry, innerW, ROW_H, { color = hov and PANEL_HOVER or PANEL, radius = 12 })
          if selected then
            draw.rect(PAD, ry, innerW, ROW_H, { color = CYAN, alpha = 0.10, radius = 12 })
            draw.rect(PAD + 0.5, ry + 0.5, innerW - 1, ROW_H - 1, { color = CYAN, alpha = 0.85, fill = false, width = 1.5, radius = 12 })
            draw.rect(PAD + 1, ry + 14, 3, ROW_H - 28, { color = CYAN, radius = 1.5 })
          elseif hov then
            draw.rect(PAD + 0.5, ry + 0.5, innerW - 1, ROW_H - 1, { color = CYAN, alpha = 0.45, fill = false, width = 1, radius = 12 })
          else
            draw.rect(PAD + 0.5, ry + 0.5, innerW - 1, ROW_H - 1, { color = BORDER, fill = false, width = 1, radius = 12 })
          end

          -- 序号（驾驶舱行号，等宽数字感）
          draw.text(PAD + 14, ry + 19, string.format("%06d", idx), { size = "tiny", color = TEXT_FAINT })

          -- 类别徽标
          local bx, by, bw, bh = PAD + 66, ry + 11, 42, 34
          draw.rect(bx, by, bw, bh, { color = coverCol, alpha = 0.35, radius = 9 })
          draw.rect(bx + 0.5, by + 0.5, bw - 1, bh - 1, { color = "#FFFFFF", alpha = 0.16, fill = false, width = 1, radius = 9 })
          draw.icon(f.id, bx + 5, by + 1, 32)

          -- 文件名与所在目录（命中关键词同原生列表高亮）
          local kw = files.matches and files.matches(f.id) or nil
          draw.text(bx + bw + 12, ry + 8, fit(f.name or "", nameW),
                    { size = "dim", color = TEXT, highlight = kw and kw.name or nil })
          draw.text(bx + bw + 12, ry + 27, fit((f.folder and f.folder ~= "") and f.folder or "未知目录", nameW),
                    { size = "tiny", color = TEXT_DIM, highlight = kw and kw.folder or nil })

          -- 右侧遥测：大小 / 时间 / 大小信号条
          local rx = PAD + innerW - 14
          local sizeTxt = isDir and "文件夹" or fmt.size(f.size or 0)
          draw.text(rx, ry + 8, sizeTxt, { size = "dim", color = softCol, align = "right" })
          draw.text(rx, ry + 27, fmt.time(f.mtime or 0, "%Y-%m-%d %H:%M"), { size = "tiny", color = TEXT_FAINT, align = "right" })
          local rating = f.rating or 0
          if not isDir and rating > 0 and rating <= 100 then
            draw.text(rx - metaW - 8, ry + 27, "★ " .. string.format("%.1f", rating / 10),
                      { size = "tiny", color = "#FDE68A", align = "right" })
          end
          if not isDir then
            local barW, barH = 46, 3
            local barX, barY = PAD + innerW - 14 - barW, ry + 45
            draw.rect(barX, barY, barW, barH, { color = "#1A3350", radius = 1.5 })
            local frac = math.log(1 + (f.size or 0)) / math.log(1 + SIZE_REF)
            if frac < 0 then frac = 0 elseif frac > 1 then frac = 1 end
            frac = frac ^ 2
            if frac > 0 then
              draw.rect(barX, barY, math.min(barW, math.max(2, barW * frac)), barH, { color = CYAN, alpha = 0.9, radius = 1.5 })
            end
          end
        end
      end
    end
  end

  local footY = ROWS_TOP + n * ROW_STEP - sy + 6
  if footY >= 0 and footY < h then
    draw.text(PAD + 4, footY, "已到末尾 · 共 " .. fmt.num(n) .. " 项 · 全部来自引擎实时结果", { size = "tiny", color = TEXT_FAINT })
  end
end

function on_search(files, view, draw)
  aurora_total = files.count()
  aurora_hover = 0
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  local n = math.max(0, aurora_total)
  if ev.type == "scroll" or ev.type == "resize" then
    aurora_hover = 0
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local idx = rowAt(view, ev.y or 0, n)
    if idx ~= aurora_hover then
      aurora_hover = idx
      render(view, draw)
    end
    return
  end
  if ev.type == "leave" then
    if aurora_hover ~= 0 then
      aurora_hover = 0
      render(view, draw)
    end
    return
  end
  if ev.type == "click" then
    local idx = rowAt(view, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, LIVE_FIELDS)
      if f then
        aurora_hover = idx
        if ev.ctrl then
          local cur = files.selectedSet and files.selectedSet() or {}
          pcall(files.select, f.id, cur[f.id] and "移除" or "追加")
        else
          pcall(files.select, f.id)
        end
        render(view, draw)
      end
    else
      local ids = files.selected and files.selected() or {}
      if #ids > 0 then pcall(files.select, ids, "移除") end
      render(view, draw)
    end
    return
  end
  if ev.type == "right_click" then
    local idx = rowAt(view, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f then
        if files.menu then pcall(files.menu, f.id, ev.x, ev.y) end
        render(view, draw)
      end
    end
    return
  end
  if ev.type == "dblclick" then
    local idx = rowAt(view, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, "id")
      if f and files.open then pcall(files.open, f.id) end
    end
    return
  end
end