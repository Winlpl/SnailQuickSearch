-- 琥珀编目：@图表:琥珀编目.lua
-- 暖色编辑风格的精密文件清单（默认列表的替代样式）：实时虚拟列表按引擎结果顺序只取可见行
-- 交互：滚轮/拖动实时浏览全部结果，点行选中并刷新右侧预览，双击打开，右键菜单

amber_hover = amber_hover or 0
amber_total = amber_total or -1

local PAD = 16
local ROW_H = 46
local ROW_STEP = 51
local HDR_Y = 104
local HDR_H = 30
local HDR_GAP = 8
local TABLE_TOP = HDR_Y + HDR_H + HDR_GAP
local LIVE_FIELDS = "id,name,folder,size,mtime,isdir,ext,rating"
local BADGE = { jpeg = "JPG", html = "HTM", docx = "DOC", xlsx = "XLS", pptx = "PPT", webp = "WEB", tiff = "TIF", mpeg = "MPG" }
local function badgeText(isDir, ext)
  if isDir then return "DIR" end
  local e = string.lower(ext or "")
  if e == "" then return "BIN" end
  return BADGE[e] or string.upper(string.sub(e, 1, 3))
end
local SIZE_REF = 4 * 1024 * 1024 * 1024

local CAT_COLOR = {
  ["视频"] = "#BE123C", ["图片"] = "#047857", ["文档"] = "#1D4ED8",
  ["音频"] = "#7E22CE", ["压缩包"] = "#B45309", ["程序"] = "#0E7490", ["其他"] = "#475569",
  ["文件夹"] = "#92400E",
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

local function tableCols(view)
  local w = view.width
  local showRate = w >= 760
  local rowX = PAD
  local rowW = w - PAD * 2
  local contentL = rowX + 12
  local contentR = rowX + rowW - 12
  local sizeW = 74
  local timeW = (w >= 500) and 102 or 80
  local rateW = 48
  local rateLeft, rateRight = contentR, contentR
  if showRate then rateLeft = contentR - rateW end
  local timeRight = showRate and (rateLeft - 10) or contentR
  local timeLeft = timeRight - timeW
  local sizeRight = timeLeft - 12
  local sizeLeft = sizeRight - sizeW
  local iconX = contentL
  local iconW = 32
  local nameX = iconX + iconW + 10
  local nameW = math.max(50, sizeLeft - 10 - nameX)
  return {
    showRate = showRate, rowX = rowX, rowW = rowW, contentL = contentL, contentR = contentR,
    iconX = iconX, iconW = iconW, iconH = 30,
    nameX = nameX, nameW = nameW,
    sizeLeft = sizeLeft, sizeRight = sizeRight, sizeW = sizeW,
    timeLeft = timeLeft, timeRight = timeRight, timeW = timeW,
    rateLeft = rateLeft, rateRight = rateRight,
  }
end

local function rowAt(view, y, total)
  local sy = view.scrollY or 0
  local hy = HDR_Y - sy
  if hy < 0 then hy = 0 end
  if y >= hy and y <= hy + HDR_H then return 0 end
  local cy = sy + y
  if cy < TABLE_TOP then return 0 end
  local idx = math.floor((cy - TABLE_TOP) / ROW_STEP) + 1
  if idx >= 1 and idx <= total then return idx end
  return 0
end

local function render(view, draw)
  local w, h = view.width, view.height or 0
  local sy = view.scrollY or 0
  local selSet = files.selectedSet and files.selectedSet() or {}
  local n = math.max(0, amber_total)
  local c = tableCols(view)
  local innerW = w - PAD * 2
  local naturalH = TABLE_TOP + math.max(1, n) * ROW_STEP + 30
  local contentH = math.max(naturalH, h)

  draw.viewport(contentH)
  draw.rect(0, 0, w, h, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    draw.header.rect(0, 0, hw, hh, { color = "#1C1917" })
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "#F59E0B", alpha = 0.55, width = 1 })
    draw.header.rect(12, hh / 2 - 5, 3, 10, { color = "#F59E0B", radius = 1.5 })
    local hy = math.max(1, math.floor((hh - 15) / 2))
    draw.header.text(24, hy, fit("琥珀编目 · 全部 " .. fmt.num(n) .. " 项 · 实时读取", math.max(100, hw - 250)),
                     { size = "dim", color = "#FEF3C7" })
    if hw >= 480 then
      draw.header.text(hw - 14, hy, "滚轮浏览 · 点行预览 · 双击打开 · 右键菜单", { size = "tiny", color = "#C7B8A5", align = "right" })
    end
  end

  -- ── 暖色刊头（随内容滚动；滚出视口后不再绘制，避免压在滚动行上）────────
  local heroX, heroY, heroH = PAD, 14 - sy, 76
  if heroY + heroH > 0 then
    draw.rect(heroX, heroY, innerW, heroH, { color = "#1C1917", radius = 14 })
    draw.rect(heroX + 16, heroY + 17, 3, 42, { color = "#F59E0B", radius = 1.5 })
    draw.text(heroX + 30, heroY + 11, "AMBER INDEX", { size = "tiny", color = "#FBBF24" })
    draw.text(heroX + 30, heroY + 28, "琥珀编目", { size = "row", color = "#F8FAFC" })
    local subTxt = "全部 " .. fmt.num(n) .. " 项结果 · 随滚动实时读取，只画可见行"
    if innerW < 560 then
      subTxt = "全部 " .. fmt.num(n) .. " 项 · 实时取可见行"
    end
    local subMax = innerW >= 560 and (innerW - 250) or (innerW - 52)
    draw.text(heroX + 30, heroY + 51, fit(subTxt, math.max(80, subMax)), { size = "tiny", color = "#D6C7B2" })
    if innerW >= 560 then
      draw.text(heroX + innerW - 16, heroY + 22, "引擎结果实时读取",
                { size = "dim", color = "#FDE68A", align = "right" })
      draw.text(heroX + innerW - 16, heroY + 45, "共 " .. fmt.num(n) .. " 项",
                { size = "tiny", color = "#B8A795", align = "right" })
    end
  end

  -- ── 文件行（只画视口内可见区；每个索引现取引擎结果）────────
  if n == 0 then
    local ey = TABLE_TOP - sy + 6
    draw.rect(PAD, ey, innerW, 96, { color = "panel", radius = 12 })
    draw.rect(PAD + 0.5, ey + 0.5, innerW - 1, 95, { color = "border", fill = false, width = 1, radius = 12 })
    draw.circle(PAD + 42, ey + 48, 16, { color = "#F59E0B", alpha = 0.16 })
    draw.circle(PAD + 42, ey + 48, 5, { color = "#F59E0B", alpha = 0.85 })
    draw.text(PAD + 72, ey + 28, "没有搜索结果", { size = "row", color = "text" })
    draw.text(PAD + 72, ey + 50, "换一个关键词或去掉筛选条件再试", { size = "tiny", color = "textDim" })
  else
    local first = math.max(1, math.floor((sy - TABLE_TOP) / ROW_STEP) + 1)
    local last = math.min(n, math.ceil((sy + h - TABLE_TOP) / ROW_STEP) + 2)
    for i = first, last do
      local f = files.get(i - 1, LIVE_FIELDS)
      if f then
        local ry = TABLE_TOP + (i - 1) * ROW_STEP - sy
        local selected = (selSet[f.id] == true)
        local hov = (i == amber_hover)
        local rowW = c.rowW
        draw.rect(c.rowX, ry, rowW, ROW_H, { color = hov and "panel2" or "panel", radius = 10 })
        if selected then
          draw.rect(c.rowX, ry, rowW, ROW_H, { color = "#F59E0B", alpha = 0.12, radius = 10 })
          draw.rect(c.rowX + 0.5, ry + 0.5, rowW - 1, ROW_H - 1, { color = "#F59E0B", alpha = 0.85, fill = false, width = 1.3, radius = 10 })
          draw.rect(c.rowX + 1, ry + 10, 3, ROW_H - 20, { color = "#F59E0B", radius = 1.5 })
        elseif hov then
          draw.rect(c.rowX + 0.5, ry + 0.5, rowW - 1, ROW_H - 1, { color = "borderStrong", alpha = 0.8, fill = false, width = 1, radius = 10 })
        else
          draw.rect(c.rowX + 0.5, ry + 0.5, rowW - 1, ROW_H - 1, { color = "border", alpha = 0.8, fill = false, width = 1, radius = 10 })
        end

        local ext = string.lower(f.ext or "")
        local isDir = f.isdir and true or false
        local cat = isDir and "文件夹" or (EXT_CAT[ext] or "其他")
        local catCol = CAT_COLOR[cat] or CAT_COLOR["其他"]
        draw.rect(c.iconX, ry + 8, c.iconW, c.iconH, { color = catCol, alpha = 0.16, radius = 8 })
        draw.icon(f.id, c.iconX + 1, ry + 8, 30)

        local kw = files.matches and files.matches(f.id) or nil
        draw.text(c.nameX, ry + 5, fit(f.name or "", c.nameW),
                  { size = "dim", color = "text", highlight = kw and kw.name or nil })
        draw.text(c.nameX, ry + 24, fit((f.folder and f.folder ~= "") and f.folder or "未知目录", c.nameW),
                  { size = "tiny", color = "textDim", highlight = kw and kw.folder or nil })

        if isDir then
          draw.text(c.sizeRight, ry + 15, "—", { size = "dim", color = "textFaint", align = "right" })
        else
          local size = f.size or 0
          draw.text(c.sizeRight, ry + 5, fmt.size(size), { size = "dim", color = "textDim", align = "right" })
          local barW = c.sizeW
          draw.rect(c.sizeLeft, ry + 29, barW, 4, { color = "border", alpha = 0.45, radius = 2 })
          local frac = math.log(1 + size) / math.log(1 + SIZE_REF)
          if frac < 0 then frac = 0 elseif frac > 1 then frac = 1 end
          frac = frac ^ 2
          if frac > 0 then
            draw.rect(c.sizeLeft, ry + 29, math.min(barW, math.max(3, barW * frac)), 4, { color = "#F59E0B", alpha = 0.9, radius = 2 })
          end
        end

        draw.text(c.timeLeft, ry + 6, fmt.time(f.mtime or 0, "%Y-%m-%d"), { size = "tiny", color = "textDim" })
        draw.text(c.timeLeft, ry + 24, fmt.time(f.mtime or 0, "%H:%M"), { size = "tiny", color = "textFaint" })

        if c.showRate then
          local rating = f.rating or 0
          if rating > 0 and rating <= 100 then
            draw.text(c.rateRight, ry + 15, "★ " .. string.format("%.1f", rating / 10),
                      { size = "dim", color = "#F59E0B", align = "right" })
          else
            draw.text(c.rateRight, ry + 15, "—", { size = "dim", color = "textFaint", align = "right" })
          end
        end
      end
    end
  end

  -- ── 吸顶列头（滚过刊头后钉在视口顶部；钉住后放固定层，滚动等待期不随旧帧位移）──
  local hy = HDR_Y - sy
  if hy <= 0 then
    hy = 0
    draw.fixed()
  end
  draw.rect(0, hy, w, HDR_H + 2, { color = "bg1" })
  draw.rect(PAD, hy, innerW, HDR_H, { color = "panel2", radius = 9 })
  draw.rect(PAD + 0.5, hy + 0.5, innerW - 1, HDR_H - 1, { color = "border", fill = false, width = 1, radius = 9 })
  draw.text(c.nameX, hy + 7, "名称", { size = "tiny", color = "textDim" })
  draw.text(c.sizeRight, hy + 7, "大小", { size = "tiny", color = "textDim", align = "right" })
  draw.text(c.timeLeft, hy + 7, "修改时间", { size = "tiny", color = "textDim" })
  if c.showRate then
    draw.text(c.rateRight, hy + 7, "评分", { size = "tiny", color = "textDim", align = "right" })
  end
  draw.line(c.sizeLeft - 6, hy + 9, c.sizeLeft - 6, hy + HDR_H - 9, { color = "border", alpha = 0.8, width = 1 })
  draw.line(c.timeLeft - 6, hy + 9, c.timeLeft - 6, hy + HDR_H - 9, { color = "border", alpha = 0.8, width = 1 })
  draw.rect(PAD + 8, hy + 11, 3, 10, { color = "#F59E0B", radius = 1.5 })
end

function on_search(files, view, draw)
  amber_total = files.count()
  amber_hover = 0
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  local n = math.max(0, amber_total)
  if ev.type == "scroll" or ev.type == "resize" then
    amber_hover = 0
    render(view, draw)
    return
  end
  if ev.type == "move" then
    local idx = rowAt(view, ev.y or 0, n)
    if idx ~= amber_hover then
      amber_hover = idx
      render(view, draw)
    end
    return
  end
  if ev.type == "leave" then
    if amber_hover ~= 0 then
      amber_hover = 0
      render(view, draw)
    end
    return
  end
  if ev.type == "click" then
    local idx = rowAt(view, ev.y or 0, n)
    if idx > 0 then
      local f = files.get(idx - 1, LIVE_FIELDS)
      if f then
        amber_hover = idx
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