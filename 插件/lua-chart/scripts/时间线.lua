-- 时间线：@图表:时间线.lua
-- 演示 draw.polyline 折线图 + 悬停提示 + 点击时段筛选 + 多条件筛选（时间字段/粒度/范围/类型/大小/评分/属性）+ 指标切换 + draw.content 长页面滚动
tl_metric = tl_metric or "文件数"
tl_field = tl_field or "修改时间"
tl_gran = tl_gran or "按月"
tl_rangeIdx = tl_rangeIdx or 1
tl_type = tl_type or "全部"
tl_size = tl_size or "全部"
tl_rating = tl_rating or "全部"
tl_attr = tl_attr or "全部"
tl_sel = tl_sel or ""
tl_hover = tl_hover or ""
tl_runs = (tl_runs or 0) + 1
tl_buckets = tl_buckets or {}
tl_all = tl_all or {}
tl_total = tl_total or 0
tl_scanned = tl_scanned or 0
tl_matched = tl_matched or 0
tl_matchedSize = tl_matchedSize or 0
tl_timeValid = tl_timeValid or 0
tl_noTime = tl_noTime or 0
tl_hoverRow = tl_hoverRow or 0
tl_msg = tl_msg or ""
tl_geom = tl_geom or nil

local METRIC_OPTS = { "文件数", "占用大小", "平均大小" }
local FIELD_OPTS = { "修改时间", "创建时间", "访问时间" }
local GRAN_OPTS = { "按月", "按周", "按年", "按天" }
local TYPE_OPTS = { "全部", "视频", "图片", "文档", "音频", "压缩包", "程序", "其他" }
local SIZE_OPTS = { "全部", "空文件", "<1MB", "1-10MB", "10-100MB", "100MB-1GB", "≥1GB" }
local RATING_OPTS = { "全部", "≥3星", "≥4星", "5星" }
local ATTR_OPTS = { "全部", "只读", "隐藏", "系统", "存档" }

local FIELD_KEY = { ["修改时间"] = "mtime", ["创建时间"] = "ctime", ["访问时间"] = "atime" }
local RANGE_COUNTS = {
  ["按月"] = { 12, 24, 36 },
  ["按周"] = { 12, 26, 52 },
  ["按年"] = { 5, 10, 20 },
  ["按天"] = { 30, 90, 180 },
}
local RANGE_UNIT = { ["按月"] = "个月", ["按周"] = "周", ["按年"] = "年", ["按天"] = "天" }

local CAT_BY_EXT = {}
local function addExts(cat, list)
  for e in string.gmatch(list, "%S+") do CAT_BY_EXT[e] = cat end
end
addExts("视频", "mp4 mkv avi mov wmv flv webm m4v ts rmvb mpg mpeg 3gp")
addExts("图片", "jpg jpeg png gif bmp webp svg ico tif tiff psd heic raw cr2 nef")
addExts("文档", "pdf doc docx xls xlsx ppt pptx txt md rtf odt csv epub wps")
addExts("音频", "mp3 wav flac aac ogg m4a wma ape mid midi")
addExts("压缩包", "zip rar 7z tar gz bz2 xz iso cab tgz")
addExts("程序", "exe msi bat cmd com scr dll sys ps1 vbs jar apk ipa app dmg deb rpm sh")

local function rangeLabels(gran)
  local c = RANGE_COUNTS[gran] or RANGE_COUNTS["按月"]
  local u = RANGE_UNIT[gran] or "期"
  return { "最近" .. c[1] .. u, "最近" .. c[2] .. u, "最近" .. c[3] .. u, "全部" }
end

local function textW(s)
  local used = 0
  for ch in string.gmatch(s, "[%z\1-\127\194-\244][\128-\191]*") do
    used = used + ((#ch == 1) and 7 or 13)
  end
  return used
end

local fit = fmt.clip

local function bySizeDesc(a, b) return a.size > b.size end

-- 本地时区下由 UTC 天数算公历 (civil_from_days 整数算法；day 已含 fmt.timeOffset() 本地偏移)
local function civilFromDays(days)
  local z = days + 719468
  local era = math.floor(z / 146097)
  local doe = z - era * 146097
  local yoe = math.floor((doe - math.floor(doe / 1460) + math.floor(doe / 36524) - math.floor(doe / 146096)) / 365)
  local y = yoe + era * 400
  local doy = doe - (365 * yoe + math.floor(yoe / 4) - math.floor(yoe / 100))
  local mp = math.floor((5 * doy + 2) / 153)
  local d = doy - math.floor((153 * mp + 2) / 5) + 1
  local m = mp + (mp < 10 and 3 or -9)
  if m <= 2 then y = y + 1 end
  return y, m, d
end

-- 返回 bucket 排序码、完整标签、坐标轴短标签
local function bucketOf(day, gran)
  local y, m, d = civilFromDays(day)
  if gran == "按年" then
    local label = string.format("%04d", y)
    return y, label, label
  elseif gran == "按周" then
    -- 1970-01-01 为周四；+3 天后按 7 天切分，使周一为每周第一天
    local wk = math.floor((day + 3) / 7)
    local wd = wk * 7 - 3
    local wy, wm, wd2 = civilFromDays(wd)
    local label = string.format("%04d-%02d-%02d", wy, wm, wd2)
    return wk, label, string.format("%02d-%02d", wm, wd2)
  elseif gran == "按天" then
    local label = string.format("%04d-%02d-%02d", y, m, d)
    return day, label, string.format("%02d-%02d", m, d)
  else
    local mc = y * 12 + (m - 1)
    local label = string.format("%04d-%02d", y, m)
    return mc, label, string.sub(label, 3)
  end
end

local function metricValue(m)
  if tl_metric == "占用大小" then return m.size end
  if tl_metric == "平均大小" then return m.n > 0 and (m.size / m.n) or 0 end
  return m.n
end

local function metricText(v)
  if tl_metric == "文件数" then return string.format("%d", math.floor(v + 0.5)) end
  return fmt.size(math.floor(v))
end

local function computeGeom(view, filterBottom)
  local w = view.width
  local left = 64
  local right = math.max(left + 100, w - 36)
  local top = filterBottom + 34
  local chartH = 156
  local bottom = top + chartH
  local listTop = bottom + 78
  return { left = left, right = right, top = top, bottom = bottom, listTop = listTop }
end

local function pointX(i, n, left, right)
  if n <= 1 then return (left + right) / 2 end
  return left + (i - 1) * (right - left) / (n - 1)
end

local function nearestBucket(view, x, geom)
  local n = #tl_buckets
  if n == 0 or not geom then return 0 end
  local best, bestD = 0, 1e9
  for i = 1, n do
    local d = math.abs(pointX(i, n, geom.left, geom.right) - x)
    if d < bestD then bestD = d; best = i end
  end
  return best
end

local function activeFilterText()
  local parts = {}
  if tl_field ~= "修改时间" then parts[#parts + 1] = tl_field end
  if tl_gran ~= "按月" then parts[#parts + 1] = tl_gran end
  if tl_type ~= "全部" then parts[#parts + 1] = tl_type end
  if tl_size ~= "全部" then parts[#parts + 1] = tl_size end
  if tl_rating ~= "全部" then parts[#parts + 1] = tl_rating end
  if tl_attr ~= "全部" then parts[#parts + 1] = tl_attr end
  if #parts == 0 then return "" end
  return " · 筛选 " .. table.concat(parts, "/")
end

local function buildView()
  local all = tl_all
  local keepN = 0
  if tl_rangeIdx == 4 then
    keepN = #all
  else
    local counts = RANGE_COUNTS[tl_gran] or RANGE_COUNTS["按月"]
    keepN = counts[tl_rangeIdx] or counts[1]
  end
  local start = math.max(1, #all - keepN + 1)
  local out = {}
  for i = start, #all do
    local g = all[i]
    local top = g.top
    table.sort(top, bySizeDesc)
    while #top > 10 do table.remove(top) end
    for _, cand in ipairs(top) do
      if not cand.id and files then
        local f = files.get(cand.idx)
        if f then
          cand.id = f.id
          cand.name = f.name
        end
      end
    end
    out[#out + 1] = g
  end
  tl_buckets = out
  local keep = false
  for _, g in ipairs(out) do
    if g.key == tl_sel then keep = true end
  end
  if not keep then tl_sel = "" end
  tl_hover = ""
end

local function clearHostSel()
  local ids = files and files.selected and files.selected() or {}
  if #ids > 0 then pcall(files.select, ids, "移除") end
end

local function render(view, draw)
  local w, h = view.width, view.height
  local sy = view.scrollY or 0
  local selSet = files and files.selectedSet and files.selectedSet() or {}
  local ms = tl_buckets
  local n = #ms
  local sel, selIdx = nil, 0
  for i = 1, n do
    if ms[i].key == tl_sel then sel = ms[i]; selIdx = i end
  end

  -- 多条件筛选条：按可用宽度自动换行；几何写入 tl_geom 供事件命中复用
  local rl = rangeLabels(tl_gran)
  local ridx = math.max(1, math.min(4, tonumber(tl_rangeIdx) or 1))
  tl_rangeIdx = ridx
  local items = {
    { label = "指标", id = "tl_metric", w = 100, value = tl_metric, options = METRIC_OPTS },
    { label = "时间字段", id = "tl_field", w = 100, value = tl_field, options = FIELD_OPTS },
    { label = "粒度", id = "tl_gran", w = 78, value = tl_gran, options = GRAN_OPTS },
    { label = "范围", id = "tl_range", w = 112, value = rl[ridx], options = rl },
    { label = "类型", id = "tl_type", w = 84, value = tl_type, options = TYPE_OPTS },
    { label = "大小", id = "tl_size", w = 100, value = tl_size, options = SIZE_OPTS },
    { label = "评分", id = "tl_rating", w = 78, value = tl_rating, options = RATING_OPTS },
    { label = "属性", id = "tl_attr", w = 78, value = tl_attr, options = ATTR_OPTS },
  }
  local fx, fy = 24, 18
  local CTRL_H, ROW_STEP, GAP = 30, 36, 12
  local filterBottom = fy + CTRL_H
  for _, it in ipairs(items) do
    local lw = textW(it.label)
    local itemW = lw + 6 + it.w
    if fx > 24 and fx + itemW > w - 16 then
      fx = 24
      fy = fy + ROW_STEP
    end
    draw.text(fx, fy + 8, it.label, { size = "dim", color = "textDim" })
    draw.select{ id = it.id, x = fx + lw + 6, y = fy, w = it.w, h = CTRL_H,
                 value = it.value, options = it.options }
    fx = fx + itemW + GAP
    if fy + CTRL_H > filterBottom then filterBottom = fy + CTRL_H end
  end

  local geom = computeGeom(view, filterBottom)
  tl_geom = geom
  local left, right, top, bottom, listTop = geom.left, geom.right, geom.top, geom.bottom, geom.listTop

  local rowsN = sel and #sel.top or 0
  local LIST_ROW_H = 28
  local contentH = listTop + math.max(rowsN, 1) * LIST_ROW_H + 64
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })

  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    local rtext = rl[ridx]
    local head = "时间线 · 第 " .. tl_runs .. " 次 · 按" .. tl_field .. " · " .. tl_gran .. " · " .. rtext ..
                 " · 指标 " .. tl_metric .. activeFilterText()
    draw.header.text(14, hy, fit(head, math.max(80, hw - 220)), { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "点击时段下钻 · 单击预览 · 双击打开 · 右键菜单", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  local chartH = bottom - top
  local maxv = 0
  for _, m in ipairs(ms) do
    local v = metricValue(m)
    if v > maxv then maxv = v end
  end
  if maxv <= 0 then maxv = 1 end
  for k = 0, 2 do
    local gy = top + chartH * k / 2
    draw.line(left, gy, right, gy, { color = "border", width = 1, alpha = 0.7 })
    local val = maxv * (2 - k) / 2
    draw.text(left - 8, gy - 7, metricText(val), { size = "tiny", color = "textDim", align = "right" })
  end

  if n == 0 then
    local emptyMsg
    if tl_total == 0 then
      emptyMsg = "（当前搜索结果为空）"
    elseif tl_matched == 0 then
      if tl_field ~= "修改时间" and tl_timeValid == 0 and tl_noTime > 0 then
        emptyMsg = "（没有带「" .. tl_field .. "」的文件；若索引未启用该字段，请在 设置 → 索引 中开启并重建）"
      else
        emptyMsg = "（当前筛选条件下没有匹配的文件）"
      end
    else
      emptyMsg = "（当前范围内没有可显示的时段）"
    end
    draw.text((left + right) / 2, (top + bottom) / 2 - 8, emptyMsg,
              { size = "dim", color = "textDim", align = "center" })
  else
    local pts, xs, ys = {}, {}, {}
    for i, m in ipairs(ms) do
      local v = metricValue(m)
      local px = pointX(i, n, left, right)
      local py = bottom - chartH * v / maxv
      xs[i], ys[i] = px, py
      pts[#pts + 1] = px
      pts[#pts + 1] = py
    end
    if n >= 2 then
      draw.polyline(pts, { color = "accent", width = 2 })
    end
    local hovIdx = 0
    for i = 1, n do if ms[i].key == tl_hover then hovIdx = i end end
    if selIdx > 0 then
      draw.line(xs[selIdx], top, xs[selIdx], bottom, { color = "accent2", width = 1, alpha = 0.7 })
    end
    if hovIdx > 0 and hovIdx ~= selIdx then
      draw.line(xs[hovIdx], top, xs[hovIdx], bottom, { color = "borderStrong", width = 1, alpha = 0.8 })
    end
    for i = 1, n do
      local isSel = (i == selIdx)
      local isHov = (i == hovIdx)
      if isSel then
        draw.circle(xs[i], ys[i], 5, { color = "accent2", fill = true })
      elseif isHov then
        draw.circle(xs[i], ys[i], 4, { color = "accent", fill = true })
      else
        draw.circle(xs[i], ys[i], 3, { color = "accent", fill = true })
      end
    end
    local labelMax = math.max(1, math.floor((right - left) / 44))
    local skip = math.max(1, math.ceil(n / labelMax))
    for i, m in ipairs(ms) do
      if (i - 1) % skip == 0 or i == n then
        draw.text(xs[i], bottom + 8, m.axis, { size = "tiny", color = "textDim", align = "center" })
      end
    end
    if hovIdx > 0 then
      local m = ms[hovIdx]
      local tw, th = 214, 82
      local tx = math.max(8, math.min(w - tw - 8, xs[hovIdx] - tw / 2))
      local ty = math.max(top, ys[hovIdx] - th - 14)
      draw.rect(tx, ty, tw, th, { color = "panel", radius = 8 })
      draw.rect(tx + 0.5, ty + 0.5, tw - 1, th - 1, { color = "borderStrong", fill = false, width = 1, radius = 8 })
      draw.text(tx + 12, ty + 8, m.label .. " · " .. m.n .. " 个文件", { size = "dim", color = "text" })
      draw.text(tx + 12, ty + 28, "合计 " .. fmt.size(m.size), { size = "dim", color = "textDim" })
      draw.text(tx + 12, ty + 46, "均值 " .. fmt.size(math.floor(m.size / math.max(1, m.n))), { size = "tiny", color = "textDim" })
      draw.text(tx + 12, ty + 62, "最大 " .. fmt.size(m.maxSize or 0), { size = "tiny", color = "textDim" })
    end
  end

  draw.line(24, listTop - 40, w - 24, listTop - 40, { color = "border", width = 1 })
  if sel then
    draw.text(24, listTop - 28,
              "选中 " .. sel.label .. " · " .. sel.n .. " 个文件 · 合计 " .. fmt.size(sel.size) ..
              " · 该时段最大文件 Top " .. #sel.top,
              { size = "dim", color = "text" })
    local namePx = math.max(80, w - 200)
    for i, f in ipairs(sel.top) do
      local ry = listTop + (i - 1) * LIST_ROW_H
      local isSel = (selSet[f.id] == true)
      local isHov = (tl_hoverRow == i)
      if isSel then
        draw.rect(12, ry, w - 32, LIST_ROW_H - 2, { color = "accent", alpha = 0.18, radius = 6 })
        draw.rect(12.5, ry + 0.5, w - 33, LIST_ROW_H - 3,
                  { color = "accent", fill = false, width = 1.2, radius = 6 })
      elseif isHov then
        draw.rect(12, ry, w - 32, LIST_ROW_H - 2, { color = "accent", alpha = 0.09, radius = 6 })
        draw.rect(12.5, ry + 0.5, w - 33, LIST_ROW_H - 3,
                  { color = "borderStrong", fill = false, width = 1, radius = 6 })
      elseif i % 2 == 0 then
        draw.rect(12, ry, w - 32, LIST_ROW_H - 2, { color = "panel2", alpha = 0.55, radius = 6 })
      end
      draw.icon(f.id, 20, ry + 4, 20)
      local kw = files.matches and files.matches(f.id) or nil
      draw.text(48, ry + 5, string.format("%2d. %s", i, fit(f.name or "", namePx)),
                { size = "dim", color = isSel and "accent" or "text",
                  highlight = kw and kw.name or nil })
      draw.text(w - 24, ry + 5, fmt.size(f.size), { size = "dim", color = "textDim", align = "right" })
    end
  else
    draw.text(24, listTop, "点击上方任意时段，查看该时段的最大文件列表", { size = "dim", color = "textDim" })
  end
  draw.rect(0, sy + h - 30, w, 30, { color = "bg1" })
  draw.text(24, sy + h - 24, tl_msg ~= "" and tl_msg or "悬停看数值 · 点击时段下钻 · 单击预览 · 双击打开 · 右键菜单 · 滚轮查看",
            { size = "dim", color = "textDim" })
end

local function runStats(view, draw)
  local total = files.count()
  tl_total = total
  files.progress("正在统计时间线（按" .. tl_field .. "）…")
  local map, ordered = {}, {}
  local dayBucket = {}
  local fkey = FIELD_KEY[tl_field] or "mtime"
  local wantExt = (tl_type ~= "全部")
  local wantRating = (tl_rating ~= "全部")
  local wantAttr = (tl_attr ~= "全部")
  local fields = "isdir,size," .. fkey
  if wantRating then fields = fields .. ",rating" end
  if wantAttr then fields = fields .. ",attr" end
  if wantExt then fields = fields .. ",ext" end

  local sizeLo, sizeHi, sizeZero = nil, nil, false
  if tl_size == "空文件" then
    sizeZero = true
  elseif tl_size == "<1MB" then
    sizeHi = 1048576
  elseif tl_size == "1-10MB" then
    sizeLo, sizeHi = 1048576, 10485760
  elseif tl_size == "10-100MB" then
    sizeLo, sizeHi = 10485760, 104857600
  elseif tl_size == "100MB-1GB" then
    sizeLo, sizeHi = 104857600, 1073741824
  elseif tl_size == "≥1GB" then
    sizeLo = 1073741824
  end
  local ratingMin = 0
  if tl_rating == "≥3星" then ratingMin = 3
  elseif tl_rating == "≥4星" then ratingMin = 4
  elseif tl_rating == "5星" then ratingMin = 5 end
  local attrBit = 0
  if tl_attr == "只读" then attrBit = 1
  elseif tl_attr == "隐藏" then attrBit = 2
  elseif tl_attr == "系统" then attrBit = 4
  elseif tl_attr == "存档" then attrBit = 32 end
  local typeCat = tl_type

  local matched, matchedSize, timeValid, noTime = 0, 0, 0, 0
  local TZ_OFF = fmt.timeOffset()   -- 本地时区偏移毫秒（替代写死 UTC+8 的 28800000，跨时区正确）
  local CHUNK = 65536
  local done = 0
  while done < total do
    local b = files.batch(done, CHUNK, fields)
    local n = b.n
    if n <= 0 then break end
    local isdir = b.isdir
    local sizes = b.size
    local times = b[fkey]
    local ratings = b.rating
    local attrs = b.attr
    local exts = b.ext
    for j = 1, n do
      if not isdir[j] then
        local t = times and times[j] or 0
        if t and t > 0 then
          timeValid = timeValid + 1
          local size = sizes[j]
          local ok = true
          if sizeZero then
            if size ~= 0 then ok = false end
          elseif sizeHi and size >= sizeHi then
            ok = false
          end
          if ok and sizeLo and size < sizeLo then ok = false end
          if ok and ratingMin > 0 then
            local rv = ratings and ratings[j] or 0
            if rv < ratingMin then ok = false end
          end
          if ok and attrBit > 0 then
            local av = attrs and attrs[j] or 0
            if math.floor((av % (attrBit * 2)) / attrBit) ~= 1 then ok = false end
          end
          if ok and wantExt then
            local ext = string.lower(exts and exts[j] or "")
            local cat = CAT_BY_EXT[ext]
            if typeCat == "其他" then
              if cat ~= nil then ok = false end
            elseif cat ~= typeCat then
              ok = false
            end
          end
          if ok then
            matched = matched + 1
            matchedSize = matchedSize + size
            local day = math.floor((t + TZ_OFF) / 86400000)
            local bk = dayBucket[day]
            if not bk then
              local code, label, axis = bucketOf(day, tl_gran)
              bk = { code = code, key = label, label = label, axis = axis }
              dayBucket[day] = bk
            end
            local g = map[bk.key]
            if not g then
              g = { code = bk.code, key = bk.key, label = bk.label, axis = bk.axis,
                    n = 0, size = 0, maxSize = 0, top = {}, minTop = -1 }
              map[bk.key] = g
              ordered[#ordered + 1] = g
            end
            g.n = g.n + 1
            g.size = g.size + size
            if size > g.maxSize then g.maxSize = size end
            local top = g.top
            if #top < 20 then
              top[#top + 1] = { idx = done + j - 1, size = size }
              if #top == 20 then
                table.sort(top, bySizeDesc)
                g.minTop = top[20].size
              end
            elseif size > g.minTop then
              top[#top + 1] = { idx = done + j - 1, size = size }
              if #top >= 40 then
                table.sort(top, bySizeDesc)
                while #top > 20 do table.remove(top) end
                g.minTop = top[20].size
              end
            end
          end
        else
          noTime = noTime + 1
        end
      end
    end
    done = done + n
  end

  tl_scanned = done
  tl_matched = matched
  tl_matchedSize = matchedSize
  tl_timeValid = timeValid
  tl_noTime = noTime
  table.sort(ordered, function(a, b) return a.code < b.code end)
  for _, g in ipairs(ordered) do
    g.minTop = nil
    table.sort(g.top, bySizeDesc)
    while #g.top > 10 do table.remove(g.top) end
  end
  tl_all = ordered
  buildView()
  tl_msg = "统计完成：匹配 " .. matched .. " 项 / 全量 " .. total .. " 项" ..
           (noTime > 0 and ("（" .. noTime .. " 项无" .. tl_field .. "）") or "")
  render(view, draw)
end

function on_search(files, view, draw)
  tl_hoverRow = 0
  tl_hover = ""
  runStats(view, draw)
end

function on_event(ev, view, draw)
  if ev.scope and ev.scope ~= "block" then return end
  if ev.type == "scroll" or ev.type == "resize" then
    if tl_hover ~= "" or tl_hoverRow ~= 0 then tl_hover = ""; tl_hoverRow = 0 end
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "tl_metric" then
      tl_metric = ev.value
      tl_msg = "指标切换：" .. ev.value
      render(view, draw)
      return
    end
    if ev.id == "tl_range" then
      local rl = rangeLabels(tl_gran)
      local found = 0
      for i = 1, #rl do
        if rl[i] == ev.value then found = i; break end
      end
      if found > 0 then tl_rangeIdx = found end
      buildView()
      tl_msg = "范围切换：" .. ev.value
      render(view, draw)
      return
    end
    if ev.id == "tl_field" then tl_field = ev.value
    elseif ev.id == "tl_gran" then tl_gran = ev.value
    elseif ev.id == "tl_type" then tl_type = ev.value
    elseif ev.id == "tl_size" then tl_size = ev.value
    elseif ev.id == "tl_rating" then tl_rating = ev.value
    elseif ev.id == "tl_attr" then tl_attr = ev.value
    else return end
    clearHostSel()
    tl_msg = "筛选切换：" .. ev.value
    runStats(view, draw)
    return
  end
  local geom = tl_geom or computeGeom(view, 144)
  if ev.type == "move" then
    local hov = ""
    if #tl_buckets > 0 and ev.y >= geom.top - 12 and ev.y <= geom.bottom + 24 then
      local idx = nearestBucket(view, ev.x, geom)
      if idx > 0 then hov = tl_buckets[idx].key end
    end
    local hovRow = 0
    if tl_sel ~= "" and ev.y >= geom.listTop - 4 then
      local idx = math.floor((ev.y - geom.listTop) / 28) + 1
      for _, f in ipairs(tl_buckets) do
        if f.key == tl_sel then
          if idx >= 1 and idx <= #f.top then hovRow = idx end
          break
        end
      end
    end
    if hov ~= tl_hover or hovRow ~= tl_hoverRow then
      tl_hover, tl_hoverRow = hov, hovRow
      render(view, draw)
    end
    return
  end
  if ev.type == "leave" then
    if tl_hover ~= "" or tl_hoverRow ~= 0 then
      tl_hover = ""; tl_hoverRow = 0; render(view, draw)
    end
    return
  end
  if ev.type == "click" then
    if #tl_buckets > 0 and ev.y >= geom.top - 12 and ev.y <= geom.bottom + 24 then
      local idx = nearestBucket(view, ev.x, geom)
      local m = tl_buckets[idx]
      if m then
        clearHostSel()
        tl_hoverRow = 0
        if tl_sel == m.key then
          tl_sel = ""
          tl_msg = "收起时段 " .. m.label
        else
          tl_sel = m.key
          tl_hover = m.key
          tl_msg = "选中 " .. m.label .. "：" .. m.n .. " 个文件 · " .. fmt.size(m.size)
        end
      end
    elseif tl_sel ~= "" and ev.y >= geom.listTop - 4 then
      -- 点击下方时段文件清单 → 像列表行一样选中并触发预览（Ctrl 多选 / 空白清空）
      for _, f in ipairs(tl_buckets) do
        if f.key == tl_sel then
          local idx = math.floor((ev.y - geom.listTop) / 28) + 1
          if idx >= 1 and idx <= #f.top then
            tl_hoverRow = idx
            local it = f.top[idx]
            tl_msg = "选中 " .. (it.name or "") .. " · " .. fmt.size(it.size)
            if it.id then
              if ev.ctrl then
                local cur = files.selectedSet and files.selectedSet() or {}
                pcall(files.select, it.id, cur[it.id] and "移除" or "追加")
              else
                pcall(files.select, it.id)
              end
            end
          else
            clearHostSel()
          end
          break
        end
      end
    end
    render(view, draw)
    return
  end
  if ev.type == "right_click" then
    if tl_sel ~= "" and ev.y >= geom.listTop - 4 then
      for _, f in ipairs(tl_buckets) do
        if f.key == tl_sel then
          local idx = math.floor((ev.y - geom.listTop) / 28) + 1
          if idx >= 1 and idx <= #f.top then
            local it = f.top[idx]
            if it.id and files.menu then pcall(files.menu, it.id, ev.x, ev.y) end
            render(view, draw)
          end
          return
        end
      end
      return
    end
    if tl_sel ~= "" then
      tl_sel = ""
      tl_hover = ""
      tl_hoverRow = 0
      clearHostSel()
      tl_msg = "已取消时段筛选"
      render(view, draw)
    end
    return
  end
  if ev.type == "dblclick" then
    if tl_sel ~= "" and ev.y >= geom.listTop - 4 then
      for _, f in ipairs(tl_buckets) do
        if f.key == tl_sel then
          local idx = math.floor((ev.y - geom.listTop) / 28) + 1
          if idx >= 1 and idx <= #f.top then
            local it = f.top[idx]
            if it.id and files.open then pcall(files.open, it.id) end
          end
          break
        end
      end
    end
    return
  end
end
