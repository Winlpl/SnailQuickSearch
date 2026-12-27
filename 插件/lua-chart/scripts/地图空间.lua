-- 地图空间：@图表:地图空间.lua
-- 嵌套目录矩形树图：files.tree() 全量按路径聚合（不采样），每层目录方块内部递归绘制子目录/文件占用
-- 单击目录块原地放大（返回可逐级回退）；文件方块支持悬停/选中/多选、关键词高亮、双击打开、右键原生菜单
-- “其余”块不再只是合并黑块：点击后用公共 API files.dirChildren（宿主 result.dirChildren）展成真实条目列表，
-- 每个文件夹可点进去看内容、每个文件可单击选中 / 双击打开 / 右键菜单

mk_data = mk_data or nil
mk_root = mk_root or nil
mk_focus = mk_focus or nil
mk_stack = mk_stack or {}
mk_hover = mk_hover or 0
mk_layout = mk_layout or nil
mk_layout_key = mk_layout_key or ""
mk_rest = mk_rest or nil
mk_rest_hover = mk_rest_hover or 0
mk_rest_hot = mk_rest_hot or ""
mk_rest_notice = mk_rest_notice or nil
mk_tool_hot = mk_tool_hot or ""
mk_map_notice = mk_map_notice or nil
mk_dir_cache = mk_dir_cache or {}
-- 上次 on_search 时的宿主数据版本（用于判断 data 事件是增量可忽略还是整代重建）
mk_data_epoch = mk_data_epoch or nil
mk_data_rev = mk_data_rev or nil
-- 目录树增量缓存：只缓存当前可见树（≤2400 节点）+ 路径索引；全索引结果下按 ev.changes 原地加减，
-- 不再每次文件同步都重扫整个结果集（6 百万项时一次全量重算要十几秒）。
mk_inc_mode = mk_inc_mode or false
mk_all_files_mode = mk_all_files_mode or false
mk_dir_index = mk_dir_index or {}
mk_file_by_id = mk_file_by_id or {}
mk_pending_reconcile = mk_pending_reconcile or false
mk_pending_since = mk_pending_since or 0
mk_reconcile_due = mk_reconcile_due or 0
mk_reconcile_timer = mk_reconcile_timer or false
mk_last_data_ts = mk_last_data_ts or 0
-- 预览面板“当前范围占用前列”的行命中区（由 drawPreviewInspector 每帧写入，事件按它命中）
mk_preview_rows = mk_preview_rows or {}
mk_preview_hover = mk_preview_hover or 0
mk_preview_hover_hit = mk_preview_hover_hit or 0
-- 点击预览条目后对应地图方块的闪烁定位状态
mk_flash_hit = mk_flash_hit or 0
mk_flash_on = mk_flash_on or false
mk_flash_left = mk_flash_left or 0
mk_flash_seq = mk_flash_seq or 0

-- 配色全部走宿主皮肤语义色名（style.color）：宿主每帧按当前窗口皮肤解析，
-- 换肤时页头、工具条、树图方块、其余页与预览详情卡都会自动跟随，不再写死米色。
local PAPER = "bg1"
local CARD = "panel"
local CARD_BORDER = "border"
local INK = "text"
local MUTED = "textDim"
local SOFT = "panel2"
local ACCENT = "accent"
local ACCENT_DARK = "accent"
local FOCUS_HDR = "accentSoft"
local HDR_BG = "panel2"
local HDR_BORDER = "border"
local HDR_INK = "text"
local HDR_MUTED = "textDim"
local TRACK = "driveTrack"
local ON_ACCENT = "bg1"
local BTN_BACK = { x = 16, y = 7, w = 92, h = 30 }

-- 文件方块配色取自当前皮肤的强调/状态色（皮肤少色时循环使用）
local PALETTE = { "accent", "accent2", "hl", "ok", "warn", "err" }

local function shortDir(path, maxChars)
  local p = path or ""
  local clean = string.gsub(p, "[\\/]+$", "")
  local name = string.match(clean, "([^\\/]+)$") or clean
  if name == "" then name = p end
  if maxChars and maxChars > 0 then
    local out, n = {}, 0
    for ch in string.gmatch(name, "[%z\1-\127\194-\244][\128-\191]*") do
      n = n + 1
      if n > maxChars then return "…" .. table.concat(out) end
      out[#out + 1] = ch
    end
  end
  return name
end

local function extLower(name)
  local m = string.match(name or "", "%.([^%.\\/]+)$")
  return m and string.lower(m) or ""
end

-- files.matches(id).name/.folder 是命中词列表（table，传给 highlight 用）；拼成文字前先转成可读字符串
local function matchWordsText(v)
  if type(v) == "table" then
    local out = {}
    for _, w in ipairs(v) do
      local s = tostring(w)
      if s ~= "" then out[#out + 1] = s end
    end
    return table.concat(out, "、")
  end
  if v == nil then return "" end
  return tostring(v)
end

local function clipMid(s, maxPx)
  if not s or s == "" then return s or "" end
  if maxPx <= 0 then return "" end
  local fullW = fmt.width(s)
  if fullW <= maxPx then return s end
  local ellW = fmt.width("…")
  local chars = {}
  for ch in string.gmatch(s, "[%z\1-\127\194-\244][\128-\191]*") do
    chars[#chars + 1] = ch
  end
  local n = #chars
  if n <= 1 then return "…" end
  local budgetR = maxPx * 0.62
  local suffix, rw = {}, 0
  for i = n, 1, -1 do
    local cw = fmt.width(chars[i])
    if rw + cw > budgetR then break end
    table.insert(suffix, 1, chars[i])
    rw = rw + cw
  end
  local budgetL = maxPx - rw - ellW
  local prefix, lw = {}, 0
  if budgetL > 0 then
    for i = 1, n do
      local cw = fmt.width(chars[i])
      if lw + cw > budgetL then break end
      prefix[#prefix + 1] = chars[i]
      lw = lw + cw
    end
  end
  if #prefix == 0 and #suffix == 0 then return fmt.clip(s, maxPx) end
  if #prefix == 0 then return "…" .. table.concat(suffix) end
  if #suffix == 0 then return table.concat(prefix) .. "…" end
  return table.concat(prefix) .. "…" .. table.concat(suffix)
end


local function joinPath(folder, name)
  if not folder or folder == "" then return name or "" end
  local last = string.sub(folder, -1)
  if last == "\\" or last == "/" then return folder .. (name or "") end
  local sep = string.find(folder, "\\", 1, true) and "\\" or "/"
  return folder .. sep .. (name or "")
end

-- squarified treemap：items[i].value 已按降序排好，结果写回 items[i].x/y/w/h
local function squarify(items, x, y, w, h)
  local n = #items
  if n == 0 or w <= 0 or h <= 0 then return end
  local total = 0
  for i = 1, n do total = total + (items[i].value or 0) end
  if total <= 0 then return end
  local scale = w * h / total
  local areas = {}
  for i = 1, n do
    local a = (items[i].value or 0) * scale
    if a <= 0 then a = 0.0001 end
    areas[i] = a
  end
  local rx, ry, rw, rh = x, y, w, h
  local i = 1
  while i <= n and rw > 0.001 and rh > 0.001 do
    local short = math.min(rw, rh)
    local rowStart = i
    local rowSum = 0
    local bestRatio = nil
    local maxA, minA = 0, math.huge
    while i <= n do
      local a = areas[i]
      local newSum = rowSum + a
      local hi = math.max(maxA, a)
      local lo = math.min(minA, a)
      local ratio = math.max(short * short * hi / (newSum * newSum),
                             newSum * newSum / (short * short * lo))
      if rowSum <= 0 or ratio <= bestRatio then
        rowSum = newSum
        maxA, minA = hi, lo
        bestRatio = ratio
        i = i + 1
      else
        break
      end
    end
    local rowEnd = i - 1
    if rw >= rh then
      local colW = rowSum / rh
      if colW > rw then colW = rw end
      local cy = ry
      for k = rowStart, rowEnd do
        local cellH
        if k == rowEnd then
          cellH = math.max(0, ry + rh - cy)
        else
          cellH = colW > 0 and areas[k] / colW or 0
        end
        local it = items[k]
        it.x, it.y, it.w, it.h = rx, cy, colW, cellH
        cy = cy + cellH
      end
      rx = rx + colW
      rw = rw - colW
    else
      local rowH = rowSum / rw
      if rowH > rh then rowH = rh end
      local cx = rx
      for k = rowStart, rowEnd do
        local cellW
        if k == rowEnd then
          cellW = math.max(0, rx + rw - cx)
        else
          cellW = rowH > 0 and areas[k] / rowH or 0
        end
        local it = items[k]
        it.x, it.y, it.w, it.h = cx, ry, cellW, rowH
        cx = cx + cellW
      end
      ry = ry + rowH
      rh = rh - rowH
    end
  end
end

local function isSynthetic(node)
  return node and node.kind == "dir" and (node.folder or "") == ""
end

local function nodeName(node)
  if not node then return "" end
  if node.kind == "dir" then
    if node.name and node.name ~= "" then return node.name end
    return shortDir(node.folder or "", 28)
  end
  return node.name or ""
end

local function parentShare(rec, focus)
  local parent = rec and rec.parentNode
  local base = (parent and parent.size) or (focus and focus.size) or 0
  local sz = 0
  if rec then
    if rec.kind == "rest" then
      sz = rec.restSize or 0
      if sz < 0 then sz = 0 end
    else
      sz = math.max(0, (rec.node and rec.node.size) or 0)
    end
  end
  if base <= 0 then return 0 end
  return sz / base
end

-- files.tree() 自带小结果集全文件模式（结果 <=400 行时每目录保留全部直属文件，不截 Top10），
-- 不再在脚本里另写一份建树逻辑；原生插件走同一个宿主 result.dirTree / 公共实现。
local function nodeChildren(node)
  local list = {}
  local kids = node and node.children or {}
  for _, child in ipairs(kids) do
    local sz = child.size or 0
    list[#list + 1] = {
      node = child, kind = child.kind, size = sz,
      value = math.max(sz, 1), name = child.name or "",
    }
  end
  local rs = node and node.restSize or 0
  if rs < 0 then rs = 0 end
  local rc = node and node.restCount or 0
  if rs > 0 or rc > 0 then
    list[#list + 1] = {
      kind = "rest", rest = true, parentNode = node, size = rs, restSize = rs, restCount = rc,
      value = math.max(rs, 1), name = "其余",
    }
  end
  table.sort(list, function(a, b)
    if a.value ~= b.value then return a.value > b.value end
    return (a.name or "") < (b.name or "")
  end)
  local realRank = 0
  for _, it in ipairs(list) do
    if it.kind == "rest" then
      it.rank = 0
      it.color = "textDim"
    else
      realRank = realRank + 1
      it.rank = realRank
      it.color = PALETTE[((realRank - 1) % #PALETTE) + 1]
    end
  end
  return list
end

local function buildChildLayout(parentNode, x, y, w, h, depth, hits)
  local items = nodeChildren(parentNode)
  local out = {}
  if #items == 0 or w <= 1 or h <= 1 then return out end

  -- “其余”是折叠入口而不是磁盘条目：不再参与树图面积竞争，单独收成目录底部的一条紧凑入口；
  -- 真正显示的目录/文件按占用比例铺满剩余空间，避免出现一个巨大的“其余”块压过最大文件。
  local real, restItem = {}, nil
  for _, it in ipairs(items) do
    if it.kind == "rest" then restItem = it else real[#real + 1] = it end
  end
  local asBar = false
  local barH = 0
  local barOneLine = false
  local barGap = 1
  if restItem and #real > 0 and w >= 50 and h >= 30 then
    -- 折叠条尽量收成单行（项数 · 占用大小 · 占比），只有宽度不够时才退成两行；
    -- 全部折叠条都保留项数/大小/占比三项信息，又尽量少占画面高度。
    local countTxt = "其余 " .. fmt.num(restItem.restCount or 0) .. " 项"
    local szTxt = fmt.size(restItem.restSize or 0)
    local pctTxt = fmt.pct(restItem.restSize or 0, math.max(1, (parentNode and parentNode.size) or 0), 1)
    local needW = fmt.width(countTxt) + fmt.width(szTxt) + fmt.width(pctTxt) + 28
    if w >= needW then
      barH = 16
      barOneLine = true
    elseif h >= 46 then
      barH = 26
    else
      barH = 15
      barOneLine = true
    end
    if h - barH - barGap >= 12 then asBar = true end
  end
  if asBar then
    squarify(real, x, y, w, h - barH - barGap)
  else
    squarify(items, x, y, w, h)
  end
  local laid = asBar and real or items
  for _, it in ipairs(laid) do
    local tw, th = it.w or 0, it.h or 0
    if tw > 0.5 and th > 0.5 then
      local gap = (tw < 9 or th < 9) and 0.5 or 1.2
      local dx, dy = it.x + gap / 2, it.y + gap / 2
      local dw, dh = math.max(1, tw - gap), math.max(1, th - gap)
      local rec = {
        kind = it.kind, node = it.node, parentNode = parentNode,
        rest = it.rest, restSize = it.restSize, restCount = it.restCount,
        x = dx, y = dy, w = dw, h = dh, depth = depth, rank = it.rank,
        color = it.color, size = it.size or 0, children = {},
      }
      hits[#hits + 1] = rec
      rec.hitIndex = #hits
      if it.kind == "dir" and it.node then
        local nd = it.node
        local kids = nd.children or {}
        local hasRest = (nd.restSize or 0) > 0 or (nd.restCount or 0) > 0
        -- 除正常方块外，窄而高的较大目录（例如“电影”“WoNiu”）也展开成小块，
        -- 避免大片彩色方块内部空白；面积足够大才展开，防止全是碎块看不清。
        local canExpand = (dw >= 88 and dh >= 64)
                       or (dw >= 54 and dh >= 96 and dw * dh >= 5600)
        -- 不设固定层级上限：只要方块仍足够大就继续展开内部，深层大目录也能看到实际文件占用。
        if canExpand and (#kids > 0 or hasRest) then
          rec.expanded = true
          local hh = (dh >= 120) and 17 or 14
          rec.headH = hh
          local pad = 2
          local inx, iny = dx + pad, dy + hh + pad
          local inw, inh = math.max(8, dw - pad * 2), math.max(8, dh - hh - pad * 2)
          rec.inner = { x = inx, y = iny, w = inw, h = inh }
          rec.children = buildChildLayout(nd, inx, iny, inw, inh, depth + 1, hits)
        else
          rec.expanded = false
        end
      end
      out[#out + 1] = rec
    end
  end
  if asBar then
    local by = y + h - barH
    local rr = {
      kind = "rest", rest = true, parentNode = parentNode,
      restSize = restItem.restSize, restCount = restItem.restCount,
      x = x, y = by, w = w, h = barH, depth = depth,
      rank = restItem.rank, color = "textDim", size = restItem.size or 0,
      bar = true, oneLine = barOneLine, children = {},
    }
    hits[#hits + 1] = rr
    rr.hitIndex = #hits
    out[#out + 1] = rr
  end
  return out
end

-- 公共 API result.dirChildren 的脚本入口：按目录取全部直属子项（按占用排序，真实可辨识/可点击）。
-- 同一次搜索内缓存，避免反复点同一个“其余”重复全量扫描。
local function fetchDirChildren(folder, offset, limit)
  local off, lim = offset or 0, limit or 20000
  local key = tostring(folder or "") .. "|" .. tostring(off) .. "|" .. tostring(lim)
  local cached = mk_dir_cache[key]
  if cached then return cached end
  if not (files and files.dirChildren) then
    return nil, "当前宿主未提供 files.dirChildren 接口"
  end
  local ok, res = pcall(files.dirChildren, folder or "", off, lim)
  if not ok then return nil, tostring(res) end
  if type(res) ~= "table" then return nil, "未取到目录子项" end
  mk_dir_cache[key] = res
  return res
end

local function makeFullDirNode(item, res)
  local children = {}
  local shownSize, shownFiles = 0, 0
  for _, it in ipairs((res and res.items) or {}) do
    if it.kind == "dir" then
      children[#children + 1] = {
        kind = "dir", name = it.name or "", folder = it.folder or "",
        size = it.size or 0, count = it.count or 0,
        restSize = 0, restCount = 0, children = {},
      }
      shownSize = shownSize + (it.size or 0)
      shownFiles = shownFiles + (it.count or 0)
    elseif it.kind == "file" and it.id then
      children[#children + 1] = {
        kind = "file", id = it.id, name = it.name or "",
        size = it.size or 0, mtime = it.mtime or 0,
      }
      shownSize = shownSize + (it.size or 0)
      shownFiles = shownFiles + 1
    end
  end
  local totalChildren = tonumber(res and res.count) or #children
  local hasHidden = totalChildren > #children
  local restSize = hasHidden and math.max(0, (item.size or 0) - shownSize) or 0
  local restCount = hasHidden and math.max(0, (item.count or 0) - shownFiles) or 0
  return {
    kind = "dir", name = item.name or "", folder = item.folder or "",
    size = item.size or 0, count = item.count or 0,
    restSize = restSize, restCount = restCount, children = children,
  }
end

local function loadFullDirNode(item)
  if not item or not item.folder then return nil, "目录路径为空" end
  -- 地图最多直接铺 400 个直属子项，避免超大目录一次塞入过多方块；剩下部分仍以“其余”块展示
  local res, err = fetchDirChildren(item.folder, 0, 400)
  if not res then return nil, err or "展开目录失败" end
  return makeFullDirNode(item, res)
end

local function ensureLayout(view, files)
  local w, h = view.width, view.height
  local focus = mk_focus or (mk_data and mk_data.tree) or
                { kind = "dir", name = "", folder = "", size = 0, count = 0, children = {}, restSize = 0, restCount = 0 }
  mk_focus = focus
  local focusKey = (focus.folder or "") .. "|" .. tostring(focus.size or 0) .. "|" .. tostring(focus.count or 0)
  -- 预览面板打开时，详情卡改在预览面板里画（不再占用地图底部高度）；未打开保持底部详情卡。
  local previewMode = view.previewOpen == true
                      and (view.previewWidth or 0) >= 40 and (view.previewHeight or 0) >= 40
  local key = string.format("%d|%d|%s|%s|%d", math.floor(w + 0.5), math.floor(h + 0.5), focusKey,
                            previewMode and "pv1" or "pv0", #mk_stack)
  if mk_layout and mk_layout_key == key then return mk_layout end

  -- 地图铺满整个内容区（不再留外圈留白），把边距全部让给树图。
  local pad = 0
  local showToolbar = #mk_stack > 0
  local mapX, mapY = 0, showToolbar and 38 or 0
  local inspectH = (h >= 590) and 100 or 82
  local reserveInspect = not previewMode
  local mapW = math.max(220, w)
  local mapH = math.max(150, h - mapY - (reserveInspect and (inspectH + 4) or 0))
  local inspY = mapY + mapH + 4
  local layout = {
    w = w, h = h, focus = focus, showToolbar = showToolbar, previewMode = previewMode,
    map = { x = mapX, y = mapY, w = mapW, h = mapH },
    insp = reserveInspect and { x = 0, y = inspY, w = math.max(220, w), h = inspectH } or nil,
    hits = {}, tree = {},
    focusHead = nil,
    summaryRight = "",
  }

  local inner
  if not isSynthetic(focus) then
    local fh = { x = mapX + 2, y = mapY + 2, w = math.max(20, mapW - 4), h = 24 }
    layout.focusHead = fh
    inner = { x = mapX + 2, y = mapY + 28, w = math.max(16, mapW - 4), h = math.max(16, mapH - 30) }
  else
    inner = { x = mapX + 2, y = mapY + 2, w = math.max(16, mapW - 4), h = math.max(16, mapH - 4) }
  end

  layout.tree = buildChildLayout(focus, inner.x, inner.y, inner.w, inner.h, 1, layout.hits)
  if (focus.size or 0) > 0 or (focus.count or 0) > 0 then
    layout.summaryRight = fmt.size(focus.size or 0) .. " · " .. fmt.num(focus.count or 0) .. " 个文件"
  elseif mk_data and (mk_data.files or 0) == 0 then
    layout.summaryRight = "暂无文件"
  else
    layout.summaryRight = fmt.size(focus.size or 0) .. " · 0 个文件"
  end

  mk_layout = layout
  mk_layout_key = key
  return layout
end

local function hitAt(layout, x, y)
  local hits = layout and layout.hits or {}
  for i = #hits, 1, -1 do
    local h = hits[i]
    if x >= h.x and x < h.x + h.w and y >= h.y and y < h.y + h.h then return i end
  end
  return 0
end

local function inRect(x, y, r)
  return x >= r.x and y <= r.y + r.h and x <= r.x + r.w and y >= r.y
end

local function tileHot(rec)
  if mk_hover == rec.hitIndex then return true end
  if (mk_preview_hover_hit or 0) == rec.hitIndex then return true end
  return mk_flash_on and mk_flash_hit == rec.hitIndex
end

local function tileFlash(rec)
  return mk_flash_on and mk_flash_hit == rec.hitIndex
end

-- 预览“当前范围占用前列”每行对应的地图顶层方块 hitIndex (rest 行对应折叠条/其余方块)
local function findTopHit(layout, it, restRow)
  local hits = layout and layout.hits or {}
  local focus = mk_focus
  for _, h in ipairs(hits) do
    if h.depth == 1 and h.parentNode == focus then
      if restRow then
        if h.kind == "rest" then return h.hitIndex or 0 end
      elseif h.kind ~= "rest" and h.node == it.node then
        return h.hitIndex or 0
      end
    end
  end
  return 0
end

local function resetPreviewFx()
  mk_preview_rows = {}
  mk_preview_hover = 0
  mk_preview_hover_hit = 0
  mk_flash_hit = 0
  mk_flash_on = false
  mk_flash_left = 0
  mk_flash_seq = (mk_flash_seq or 0) + 1
end

-- 顶栏右侧动作按钮：仅在有上级可返回、且当前焦点是真实目录时显示“复制路径 / 定位目录”
local function topbarActionGeom(view)
  if #mk_stack == 0 then return nil end
  local focus = mk_focus
  local folder = (focus and focus.folder) or ""
  if isSynthetic(focus) or folder == "" then return nil end
  local w = view.width or 0
  if w < 260 then return nil end
  local compact = w < 540
  local copyLabel = compact and "复制" or "复制路径"
  local revealLabel = compact and "定位" or "定位目录"
  local y, h = 7, 30
  local right = w - 16
  local copyW = math.max(compact and 46 or 60, fmt.width(copyLabel) + 18)
  local revealW = math.max(compact and 46 or 60, fmt.width(revealLabel) + 18)
  local reveal = { x = right - revealW, y = y, w = revealW, h = h }
  local copy = { x = reveal.x - 8 - copyW, y = y, w = copyW, h = h }
  return {
    copy = copy, reveal = reveal,
    copyLabel = copyLabel, revealLabel = revealLabel,
  }
end

-- 顶栏热区：back / copy / reveal 或空串；restMode 下只响应固定工具栏的返回按钮
local function topbarHotAt(view, x, y, restMode)
  if (restMode or #mk_stack > 0) and inRect(x, y, BTN_BACK) then return "back" end
  if restMode then return "" end
  local actions = topbarActionGeom(view)
  if actions then
    if inRect(x, y, actions.copy) then return "copy" end
    if inRect(x, y, actions.reveal) then return "reveal" end
  end
  return ""
end

local function drawBackButton(draw, hot)
  local r = BTN_BACK
  draw.rect(r.x, r.y, r.w, r.h, { color = hot and "accentSoft" or CARD, radius = r.h / 2 })
  draw.rect(r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1,
            { color = hot and ACCENT or CARD_BORDER, fill = false,
              width = hot and 1.5 or 1.0, radius = r.h / 2 })
  draw.text(r.x + r.w / 2, r.y + 6, "← 返回",
            { size = "dim", color = hot and ACCENT_DARK or INK, align = "center" })
end

local function drawToolButton(draw, r, label, hot)
  draw.rect(r.x, r.y, r.w, r.h, { color = hot and "accentSoft" or CARD, radius = r.h / 2 })
  draw.rect(r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1,
            { color = hot and ACCENT or CARD_BORDER, fill = false,
              width = hot and 1.5 or 1.0, radius = r.h / 2 })
  draw.text(r.x + r.w / 2, r.y + 6, label,
            { size = "dim", color = hot and ACCENT_DARK or INK, align = "center" })
end

local function setMapNotice(text)
  mk_map_notice = { text = text, expires = fmt.clock() + 2.5 }
end

local function drawHeader(view, draw, layout)
  local w = view.width
  local hh = view.headerHeight or 0
  if hh <= 0 then return end
  local hw = view.headerWidth or w
  draw.header.rect(0, 0, hw, hh, { color = HDR_BG })
  draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = HDR_BORDER, width = 1 })
  draw.header.rect(12, hh / 2 - 5, 3, 10, { color = ACCENT, radius = 1.5 })
  local hy = math.max(2, math.floor((hh - 18) / 2))
  local left
  local focus = mk_focus
  if isSynthetic(focus) then
    left = "地图空间 · 目录层级占用"
  else
    left = "地图空间 · " .. shortDir((focus and focus.folder) or "", 28)
  end
  draw.header.text(24, hy, fmt.clip(left, math.max(80, hw - 250)), { size = "dim", color = HDR_INK })
  if hw >= 460 then
    draw.header.text(hw - 14, hy, fmt.clip(layout.summaryRight or "", math.max(80, hw - 240)),
                     { size = "dim", color = HDR_MUTED, align = "right" })
  end
end

local function drawToolbar(view, draw, layout)
  if not layout.showToolbar then return end
  local w = view.width
  local actions = topbarActionGeom(view)
  local bx = 18
  if #mk_stack > 0 then
    drawBackButton(draw, mk_tool_hot == "back")
    draw.text(BTN_BACK.x + BTN_BACK.w + 10, 15, "›", { size = "dim", color = "textFaint" })
    bx = BTN_BACK.x + BTN_BACK.w + 24
  else
    draw.rect(18, 13, 4, 18, { color = ACCENT, radius = 2 })
    bx = 30
  end
  local focus = mk_focus
  local crumb = isSynthetic(focus) and "全部目录" or ((focus and focus.folder) or "")
  local crumbRight = actions and (actions.copy.x - 12) or (w - 16)
  draw.text(bx, 15, fmt.clip(crumb, math.max(60, crumbRight - bx)),
            { size = "dim", color = ACCENT_DARK })
  if actions then
    drawToolButton(draw, actions.copy, actions.copyLabel, mk_tool_hot == "copy")
    drawToolButton(draw, actions.reveal, actions.revealLabel, mk_tool_hot == "reveal")
  end
end

local REST_TOP = 58
local REST_SUMMARY_H = 92
local REST_ROW_H = 54
local REST_STEP = 60
local REST_PAD = 16
local REST_BTN_H = 24
local REST_BTN_Y = 33

local function restRowsTop()
  return REST_TOP + REST_SUMMARY_H + 12
end

local function restCardGeom(view, rest)
  local sy = view.scrollY or 0
  local cx = REST_PAD
  local cw = math.max(120, view.width - REST_PAD * 2)
  local cy = REST_TOP - sy
  local folder = (rest and rest.folder) or ""
  local hasFolder = folder ~= "" and folder ~= "全部目录"
  local compact = cw < 540
  local copyW = compact and 56 or 86
  local revealW = compact and 64 or 102
  local right = cx + cw - 14
  local reveal = { x = right - revealW, y = cy + REST_BTN_Y, w = revealW, h = REST_BTN_H }
  local copy = { x = reveal.x - 8 - copyW, y = reveal.y, w = copyW, h = REST_BTN_H }
  local px = cx + 12
  local path = nil
  if hasFolder then
    local pw = math.max(0, copy.x - 10 - px)
    path = { x = px, y = cy + REST_BTN_Y - 1, w = pw, h = REST_BTN_H + 6 }
  end
  return {
    cx = cx, cy = cy, cw = cw, folder = folder, hasFolder = hasFolder,
    copy = copy, reveal = reveal, path = path, compact = compact,
    copyLabel = compact and "复制" or "复制路径",
    revealLabel = compact and "定位" or "定位文件夹",
  }
end

local function restHotAt(view, rest, x, y)
  if not rest or y < 48 then return "" end   -- 顶部固定工具栏盖住内容区，不响应其下的热区
  local g = restCardGeom(view, rest)
  if not g.hasFolder then return "" end
  if g.path and inRect(x, y, g.path) then return "path" end
  if inRect(x, y, g.copy) then return "copy" end
  if inRect(x, y, g.reveal) then return "reveal" end
  return ""
end

local function setRestNotice(text)
  mk_rest_notice = { text = text, expires = fmt.clock() + 2.5 }
end

local function restRowAt(view, x, y)
  local rest = mk_rest
  local items = rest and rest.items or {}
  if #items == 0 then return 0 end
  local w = view.width
  if x < REST_PAD or x > w - REST_PAD then return 0 end
  local cy = y + (view.scrollY or 0)
  local top = restRowsTop()
  if cy < top then return 0 end
  local rel = cy - top
  local idx = math.floor(rel / REST_STEP) + 1
  local within = rel - (idx - 1) * REST_STEP
  if idx < 1 or idx > #items or within < 0 or within > REST_ROW_H then return 0 end
  return idx
end

local function drawRestHeader(view, draw, rest)
  local hh = view.headerHeight or 0
  if hh <= 0 then return end
  local hw = view.headerWidth or view.width
  draw.header.rect(0, 0, hw, hh, { color = HDR_BG })
  draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = HDR_BORDER, width = 1 })
  draw.header.rect(12, hh / 2 - 5, 3, 10, { color = ACCENT, radius = 1.5 })
  local hy = math.max(2, math.floor((hh - 18) / 2))
  local title = (rest and rest.title ~= "") and rest.title or "全部目录"
  local left = "地图空间 · " .. title .. " · 其余小项"
  local right = fmt.size((rest and rest.restSize) or 0) .. " · " ..
                fmt.num((rest and rest.restCount) or 0) .. " 个文件"
  draw.header.text(24, hy, fmt.clip(left, math.max(100, hw - 240)), { size = "dim", color = HDR_INK })
  if hw >= 460 then
    draw.header.text(hw - 14, hy, fmt.clip(right, 200), { size = "dim", color = HDR_MUTED, align = "right" })
  end
end

local function drawRestToolbar(view, draw, rest)
  local w = view.width
  draw.rect(0, 0, w, 48, { color = PAPER })
  draw.line(0, 47.5, w, 47.5, { color = CARD_BORDER, width = 1 })
  drawBackButton(draw, mk_tool_hot == "back")
  local tx = BTN_BACK.x + BTN_BACK.w + 14
  local title = (rest and rest.title ~= "") and rest.title or "全部目录"
  local left = "其余小项 · " .. title
  local right = "单击文件夹进入 · 文件选中 / 双击打开 / 右键菜单"
  local reserve = (w >= 760) and 330 or 0
  draw.text(tx, 15, fmt.clip(left, math.max(80, w - tx - 24 - reserve)),
            { size = "dim", color = ACCENT_DARK })
  if w >= 760 then
    draw.text(w - 16, 17, fmt.clip(right, 320), { size = "tiny", color = MUTED, align = "right" })
  end
end

local function drawRestRow(draw, it, idx, rest, x, y, rw, hot, sel, files, maxSize)
  local isFile = (it.kind == "file")
  local radius = 9
  local tile = isFile and PALETTE[((idx - 1) % #PALETTE) + 1] or ACCENT
  if hot or sel then
    draw.rect(x, y + 1, rw, REST_ROW_H, { color = "bg2", alpha = 0.09, radius = radius })
  end
  draw.rect(x, y, rw, REST_ROW_H,
            { color = sel and "accentSoft" or (hot and "panel2" or CARD), radius = radius })
  -- 行内占用填充：宽度按当前页最大条目归一化，像条形图一样直观比较各子项占用
  local rowShare = (maxSize or 0) > 0 and ((it.size or 0) / maxSize) or 0
  rowShare = math.max(0, math.min(1, rowShare))
  if rowShare > 0 then
    local fillA = (theme and theme.dark) and 0.20 or 0.10
    draw.rect(x, y, math.max(2, rw * rowShare), REST_ROW_H,
              { color = tile, alpha = fillA, radius = radius })
  end
  draw.rect(x + 0.5, y + 0.5, rw - 1, REST_ROW_H - 1,
            { color = sel and ACCENT or (hot and "accent2" or CARD_BORDER),
              fill = false, width = (sel or hot) and 1.5 or 1.0, radius = radius })
  local bx, by = x + 10, y + 10
  draw.rect(bx, by, 34, 34, { color = tile, alpha = isFile and 0.14 or 0.16, radius = 8 })
  if isFile and it.id then
    draw.icon(it.id, bx + 5, by + 5, 24)
  else
    draw.rect(bx + 6, by + 14, 22, 14, { color = ACCENT, alpha = 0.55, radius = 3 })
    draw.rect(bx + 6, by + 10, 12, 7, { color = ACCENT, alpha = 0.75, radius = 2 })
    draw.rect(bx + 6, by + 9, 22, 4, { color = ACCENT, alpha = 0.60, radius = 2 })
  end
  local tx = x + 54
  local rightW = math.min(170, math.max(72, rw * 0.24))
  local nameMax = math.max(60, rw - 54 - rightW - 12)
  local name = isFile and (it.name or "") or (it.name ~= "" and it.name or shortDir(it.folder or "", 28))
  local kw = (isFile and files and files.matches and it.id) and files.matches(it.id) or nil
  draw.text(tx, y + 8, clipMid(name, nameMax),
            { size = "dim", color = INK, highlight = kw and kw.name or nil })
  draw.text(x + rw - 14, y + 8, fmt.size(it.size or 0),
            { size = "dim", color = sel and ACCENT_DARK or ACCENT, align = "right" })
  local share = fmt.pct(it.size or 0, math.max(1, rest.restSize or 0), 1)
  local sub
  if isFile then
    local ext = extLower(it.name)
    local extTxt = ext ~= "" and string.upper(ext) or "文件"
    sub = string.format("%s 文件 · 修改于 %s · 占其余 %s", extTxt, fmt.time(it.mtime or 0), share)
  else
    sub = string.format("文件夹 · 含 %s 个文件 · 占其余 %s", fmt.num(it.count or 0), share)
  end
  draw.text(tx, y + 29, fmt.clip(sub, math.max(60, rw - 54 - 14)), { size = "tiny", color = MUTED })
  if sel then
    local cx, cy = x + rw - 12, y + REST_ROW_H - 13
    draw.circle(cx, cy, 4.5, { color = ACCENT })
    draw.line(cx - 2.5, cy, cx - 0.5, cy + 2, { color = ON_ACCENT, width = 1.4 })
    draw.line(cx - 0.5, cy + 2, cx + 2.5, cy - 2.5, { color = ON_ACCENT, width = 1.4 })
  end
end

local function drawRestBtn(draw, r, label, hot)
  draw.rect(r.x, r.y, r.w, r.h, { color = hot and "accentSoft" or CARD, radius = 6 })
  draw.rect(r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1,
            { color = hot and ACCENT or CARD_BORDER, fill = false, width = hot and 1.4 or 1.0, radius = 6 })
  draw.text(r.x + r.w / 2, r.y + 5, label,
            { size = "tiny", color = hot and ACCENT_DARK or INK, align = "center" })
end

local function drawRestPage(view, draw, files)
  local rest = mk_rest
  local w, h = view.width, view.height
  drawRestHeader(view, draw, rest)
  local items = rest.items or {}
  local top = restRowsTop()
  local contentH = math.max(h, top + #items * REST_STEP + 24)
  draw.viewport(contentH)
  draw.rect(0, 0, w, math.max(h, contentH), { color = PAPER })
  local sy = view.scrollY or 0

  -- 顶部说明卡：把“其余”到底是什么讲清楚（来源目录 / 直接操作 / 实际直接条目数 / 汇总占用）
  local sumY = REST_TOP - sy
  if sumY + REST_SUMMARY_H > 48 and sumY < h then
    local g = restCardGeom(view, rest)
    local cx, cw = g.cx, g.cw
    draw.rect(cx, sumY, cw, REST_SUMMARY_H, { color = CARD, radius = 12 })
    draw.rect(cx + 0.5, sumY + 0.5, cw - 1, REST_SUMMARY_H - 1,
              { color = CARD_BORDER, fill = false, width = 1, radius = 12 })
    draw.rect(cx + 1, sumY + 12, 4, REST_SUMMARY_H - 24, { color = ACCENT, radius = 2 })
    local title = string.format("其余小项 · 共 %s 个文件", fmt.num(rest.restCount or 0))
    local totalTxt = fmt.size(rest.restSize or 0)
    local totalW = fmt.width(totalTxt)
    draw.text(cx + 18, sumY + 11, fmt.clip(title, math.max(80, cw - 32 - totalW - 110)),
              { size = "row", color = INK })
    draw.text(cx + cw - 16, sumY + 13, totalTxt,
              { size = "row", color = ACCENT_DARK, align = "right" })
    if mk_rest_notice and fmt.clock() < (mk_rest_notice.expires or 0) then
      draw.text(cx + cw - 16 - totalW - 14, sumY + 14, fmt.clip(mk_rest_notice.text or "", 160),
                { size = "tiny", color = ACCENT_DARK, align = "right" })
    end

    -- 来源目录：整段可点击 = 把该目录并入搜索链的 @路径: 胶囊并立即按此目录搜索
    if g.hasFolder then
      local hoverPath = (mk_rest_hot == "path")
      local label = "来源目录："
      local labelW = fmt.width(label)
      local pathX, pathY = cx + 18, sumY + 38
      local maxTextW = math.max(0, (g.path and g.path.w or 0) - 12)
      local avail = maxTextW - labelW
      local suffix, suffixW = "＋按此目录筛选", fmt.width("＋按此目录筛选")
      local showSuffix = avail >= fmt.width(g.folder) + suffixW + 8
      if not showSuffix and avail >= 110 then
        suffix = "＋筛选"
        suffixW = fmt.width(suffix)
        showSuffix = avail >= fmt.width(g.folder) + suffixW + 8
      end
      if showSuffix then avail = avail - suffixW - 8 end
      local folderTxt = fmt.clip(g.folder, math.max(40, avail))
      if hoverPath and g.path then
        draw.rect(g.path.x, g.path.y, g.path.w, REST_BTN_H, { color = ACCENT, alpha = 0.09, radius = 7 })
      end
      draw.text(pathX, pathY, label, { size = "tiny", color = MUTED })
      draw.text(pathX + labelW, pathY, folderTxt, { size = "tiny", color = hoverPath and ACCENT or ACCENT_DARK })
      if hoverPath then
        draw.line(pathX + labelW, pathY + 16, pathX + labelW + fmt.width(folderTxt), pathY + 16,
                  { color = ACCENT, width = 1 })
      end
      if showSuffix then
        draw.text(pathX + labelW + fmt.width(folderTxt) + 6, pathY, suffix,
                  { size = "tiny", color = hoverPath and ACCENT_DARK or ACCENT })
      end
      drawRestBtn(draw, g.copy, g.copyLabel, mk_rest_hot == "copy")
      drawRestBtn(draw, g.reveal, g.revealLabel, mk_rest_hot == "reveal")
    else
      draw.text(cx + 18, sumY + 38, "来源目录：全部目录", { size = "tiny", color = MUTED })
    end

    local line = string.format("共 %s 个直接子项（%s 个文件夹 / %s 个文件）· 按占用从大到小排列",
      fmt.num(#items), fmt.num(rest.dirsShown or 0), fmt.num(rest.filesShown or 0))
    draw.text(cx + 18, sumY + 64, fmt.clip(line, cw - 32), { size = "tiny", color = ACCENT_DARK })
  end

  if #items == 0 then
    local msg = rest.error or "该目录没有未展开的其余子项"
    draw.text(w / 2, top + 60 - sy, msg, { size = "dim", color = MUTED, align = "center" })
  else
    local selSet = files and files.selectedSet and files.selectedSet() or {}
    local first = math.floor((sy - top) / REST_STEP) + 1
    if first < 1 then first = 1 end
    local last = math.ceil((sy + h - top) / REST_STEP)
    if last > #items then last = #items end
    local rw = math.max(120, w - REST_PAD * 2)
    local maxSize = 0
    for _, it in ipairs(items) do
      local sz = it.size or 0
      if sz > maxSize then maxSize = sz end
    end
    for i = first, last do
      local y = top + (i - 1) * REST_STEP - sy
      local it = items[i]
      local hot = (mk_rest_hover == i)
      local sel = it.kind == "file" and it.id and selSet[it.id] == true or false
      drawRestRow(draw, it, i, rest, REST_PAD, y, rw, hot, sel, files, maxSize)
    end
    if rest.hasMore then
      local fy = top + #items * REST_STEP + 4 - sy
      draw.text(w / 2, fy, "该目录直属子项超过 20000 个，当前只列出一页", { size = "tiny", color = MUTED, align = "center" })
    end
  end

  -- 固定工具栏盖在内容层上方：滚动时标题/返回按钮不动，无闪烁
  draw.fixed()
  drawRestToolbar(view, draw, rest)
end

local function drawRestTile(draw, rec)
  local x, y, w, h = rec.x, rec.y, rec.w, rec.h
  local hot = tileHot(rec)
  local flash = tileFlash(rec)
  local restSize = rec.restSize or 0
  local restShare = parentShare(rec, mk_focus)
  local szTxt = fmt.size(restSize)
  local pctTxt = fmt.pct(restShare, 1, 1)
  if rec.bar then
    -- 紧凑折叠入口：所有折叠条统一显示「其余 N 项 · 占用大小 · 占比」。
    -- 大部分宽度足够时收成单行 16px（比旧版两行 32px 少占一半高度），
    -- 同时用整条宽度内按占比填充的浅色条表现“其余”在该目录里的份额。
    local rc = rec.restCount or 0
    local numTxt = fmt.num(rc)
    local rad = math.min(4, h / 2)
    local share = math.max(0, math.min(1, restShare or 0))
    draw.rect(x, y, w, h, { color = "textDim", alpha = 0.05, radius = rad })
    if share > 0 then
      local fillW = math.max(2, w * share)
      draw.rect(x, y, fillW, h, { color = hot and ACCENT or "textDim",
                alpha = flash and 0.28 or (hot and 0.20 or 0.13), radius = rad })
    end
    if hot then
      draw.rect(x + 0.5, y + 0.5, math.max(0.5, w - 1), math.max(0.5, h - 1),
                { color = ACCENT, alpha = flash and 1.0 or 0.75, fill = false,
                  width = flash and 2.2 or 1.2, radius = rad })
    else
      draw.rect(x + 0.5, y + 0.5, math.max(0.5, w - 1), math.max(0.5, h - 1),
                { color = "border", alpha = 0.55, fill = false, width = 1, radius = rad })
    end
    local twoLine = (rec.oneLine == false) or (rec.oneLine == nil and h >= 24 and w >= 60)
    if not twoLine then
      local pctW = fmt.width(pctTxt)
      local leftTxt = "其余 " .. numTxt .. " 项 · " .. szTxt
      if fmt.width(leftTxt) + pctW + 18 > w then
        leftTxt = "余 " .. numTxt .. " 项 · " .. szTxt
      end
      if fmt.width(leftTxt) + pctW + 16 > w then
        leftTxt = "余" .. numTxt .. "项·" .. szTxt
      end
      local ty = y + math.max(1, math.floor((h - 12) / 2))
      draw.text(x + 7, ty, fmt.clip(leftTxt, math.max(16, w - pctW - 18)),
                { size = "tiny", color = hot and ACCENT_DARK or "textDim" })
      draw.text(x + w - 7, ty, pctTxt,
                { size = "tiny", color = ACCENT_DARK, align = "right" })
    else
      local rightTxt = pctTxt
      local pctW = fmt.width(rightTxt)
      local countTxt = "其余 " .. numTxt .. " 项"
      if fmt.width(countTxt) + pctW + 20 > w then
        countTxt = "余" .. numTxt .. "项"
      end
      if fmt.width(countTxt) + pctW + 20 > w then
        countTxt = numTxt .. "项"
      end
      draw.text(x + 7, y + 1, fmt.clip(countTxt, math.max(16, w - pctW - 20)),
                { size = "tiny", color = hot and ACCENT_DARK or "textDim" })
      draw.text(x + w - 7, y + 1, rightTxt,
                { size = "tiny", color = ACCENT_DARK, align = "right" })
      draw.text(x + 7, y + 13, fmt.clip(szTxt, math.max(20, w - 14)),
                { size = "tiny", color = MUTED })
    end
    return
  end
  local radius = (w >= 12 and h >= 12) and 5 or 2
  local restFillA = (theme and theme.dark) and 0.20 or 0.15
  draw.rect(x, y, w, h, { color = hot and ACCENT or rec.color,
              alpha = flash and 0.40 or (hot and 0.28 or restFillA), radius = radius })
  draw.rect(x + 0.5, y + 0.5, math.max(0.5, w - 1), math.max(0.5, h - 1),
            { color = hot and ACCENT or "borderStrong", alpha = hot and 1.0 or 0.50, fill = false,
              width = flash and 2.2 or (hot and 1.6 or 1.0), radius = radius })
  if w >= 44 and h >= 20 then
    local avail = w - 12
    local rc = rec.restCount or 0
    local label = "其余"
    if rc > 0 then
      local full = "其余 " .. fmt.num(rc) .. " 项"
      local short = "其余 " .. fmt.num(rc)
      if fmt.width(full) <= avail then label = full
      elseif fmt.width(short) <= avail then label = short end
    end
    draw.text(x + 6, y + 5, label, { size = "tiny", color = hot and ACCENT_DARK or "textDim" })
    if h >= 34 and w >= 54 then
      local pctW = fmt.width(pctTxt)
      draw.text(x + 6, y + 21, fmt.clip(szTxt, math.max(10, avail - pctW - 4)),
                { size = "tiny", color = MUTED })
      draw.text(x + w - 6, y + 21, pctTxt,
                { size = "tiny", color = ACCENT_DARK, align = "right" })
    end
    if h >= 50 and w >= 68 then
      local hint = (w >= 112 and fmt.width("点击查看明细 ›") <= avail) and "点击查看明细 ›" or "查看 ›"
      if fmt.width(hint) <= avail then
        draw.text(x + 6, y + 36, hint, { size = "tiny", color = hot and ACCENT_DARK or "textFaint" })
      end
    end
  end
end

local function drawFileTile(draw, rec, files, selSet)
  local f = rec.node
  local x, y, w, h = rec.x, rec.y, rec.w, rec.h
  local flash = tileFlash(rec)
  local hot = tileHot(rec)
  local selected = (f and f.id and selSet[f.id] == true) or false
  local radius = (w >= 12 and h >= 12) and 5 or 2
  if hot and not flash then
    draw.rect(x, y + 2, w, h, { color = "bg2", alpha = 0.10, radius = radius })
  end
  local fillA = (flash or hot or selected) and (theme and theme.dark and 0.44 or 0.40)
                 or (theme and theme.dark and 0.26 or 0.20)
  draw.rect(x, y, w, h, { color = flash and ACCENT or rec.color, alpha = fillA, radius = radius })
  draw.rect(x + 0.5, y + 0.5, math.max(0.5, w - 1), math.max(0.5, h - 1),
            { color = flash and ACCENT or rec.color, alpha = (hot or selected) and 1.0 or 0.50,
              fill = false, width = flash and 2.4 or ((hot or selected) and 1.7 or 1.0), radius = radius })
  if selected and w >= 22 and h >= 22 then
    local cx, cy = x + w - 10, y + 10
    draw.circle(cx, cy, 4.5, { color = ACCENT })
    draw.line(cx - 2.5, cy, cx - 0.5, cy + 2, { color = ON_ACCENT, width = 1.4 })
    draw.line(cx - 0.5, cy + 2, cx + 2.5, cy - 2.5, { color = ON_ACCENT, width = 1.4 })
  end
  if w >= 100 and h >= 44 then
    if f and f.id then draw.icon(f.id, x + 10, y + 10, 20) end
    local tx = x + 36
    local avail = w - 46
    local kw = files and files.matches and files.matches(f.id) or nil
    draw.text(tx, y + 9, clipMid(f.name or "", avail),
              { size = "dim", color = INK, highlight = kw and kw.name or nil })
    local sizeTxt = fmt.size(f.size or 0)
    if avail >= 96 then
      sizeTxt = sizeTxt .. " · " .. fmt.time(f.mtime or 0, "%m-%d")
    end
    draw.text(tx, y + 29, fmt.clip(sizeTxt, avail), { size = "tiny", color = MUTED })
    if h >= 88 and avail >= 70 then
      local pn = rec.parentNode
      local pname = (pn and nodeName(pn)) or "当前目录"
      if pname == "" then pname = "当前目录" end
      draw.text(tx, y + 49, fmt.clip("占 " .. pname .. " " .. fmt.pct(f.size or 0, (pn and pn.size) or 0, 1), avail),
                { size = "tiny", color = MUTED })
    end
  elseif w >= 38 and h >= 22 then
    local avail = w - 12
    local kw = files and files.matches and files.matches(f.id) or nil
    draw.text(x + 6, y + 5, clipMid(f.name or "", avail),
              { size = "tiny", color = INK, highlight = kw and kw.name or nil })
    if h >= 32 then
      draw.text(x + 6, y + 20, fmt.clip(fmt.size(f.size or 0), avail),
                { size = "tiny", color = MUTED })
    end
  end
end

local function drawDirTile(draw, rec, files, selSet)
  local nd = rec.node
  local x, y, w, h = rec.x, rec.y, rec.w, rec.h
  local flash = tileFlash(rec)
  local hot = tileHot(rec)
  local color = rec.color
  local radius = (w >= 14 and h >= 14) and 6 or 2
  if rec.expanded then
    draw.rect(x, y, w, h, { color = color, alpha = flash and 0.24 or (hot and 0.16 or 0.07), radius = radius })
    local hh = rec.headH or 18
    draw.rect(x + 1, y + 1, math.max(1, w - 2), hh,
              { color = color, alpha = flash and 0.46 or (hot and 0.32 or 0.22), radius = math.min(5, hh / 2) })
    draw.rect(x + 0.5, y + 0.5, math.max(0.5, w - 1), math.max(0.5, h - 1),
              { color = flash and ACCENT or color, alpha = (flash or hot) and 1.0 or 0.70, fill = false,
                width = flash and 2.4 or (hot and 1.7 or 1.1), radius = radius })
    draw.rect(x + 6, y + 4, 3, math.max(3, hh - 8), { color = color, alpha = 0.95, radius = 1.5 })
    local tx = x + 13
    local avail = math.max(10, w - 18)
    local label
    if isSynthetic(nd) then label = "全部目录" else label = nodeName(nd) end
    local szTxt = fmt.size((nd and nd.size) or 0)
    local hy = y + math.max(1, math.floor((hh - 12) / 2))
    if avail >= 112 then
      draw.text(tx, hy, fmt.clip(label, avail - fmt.width(szTxt) - 12),
                { size = "tiny", color = INK })
      draw.text(x + w - 7, hy, szTxt, { size = "tiny", color = ACCENT_DARK, align = "right" })
    else
      draw.text(tx, hy, fmt.clip(label, avail), { size = "tiny", color = INK })
    end
    for _, c in ipairs(rec.children or {}) do
      if c.kind == "dir" then
        drawDirTile(draw, c, files, selSet)
      elseif c.kind == "rest" then
        drawRestTile(draw, c)
      else
        drawFileTile(draw, c, files, selSet)
      end
    end
  else
    if hot and not flash then
      draw.rect(x, y + 2, w, h, { color = "bg2", alpha = 0.10, radius = radius })
    end
    draw.rect(x, y, w, h, { color = flash and ACCENT or color,
              alpha = flash and 0.42 or (hot and 0.32 or 0.18), radius = radius })
    draw.rect(x + 0.5, y + 0.5, math.max(0.5, w - 1), math.max(0.5, h - 1),
              { color = flash and ACCENT or color, alpha = hot and 1.0 or 0.55, fill = false,
                width = flash and 2.4 or (hot and 1.6 or 1.0), radius = radius })
    if w >= 46 and h >= 22 then
      draw.rect(x + 7, y + 7, 3, math.min(12, math.max(5, h - 14)),
                { color = color, alpha = 0.95, radius = 1.5 })
      local avail = w - 18
      local label = nodeName(nd)
      draw.text(x + 14, y + 5, fmt.clip(label, avail), { size = "tiny", color = INK })
      if h >= 38 and w >= 58 then
        local szTxt = fmt.size((nd and nd.size) or 0)
        local withCnt = szTxt .. " · " .. fmt.num((nd and nd.count) or 0) .. " 个文件"
        local second = ""
        if fmt.width(withCnt) <= avail then second = withCnt
        elseif fmt.width(szTxt) <= avail then second = szTxt end
        if second ~= "" then
          draw.text(x + 14, y + 20, second, { size = "tiny", color = MUTED })
        end
      end
    end
  end
end

local function drawMap(view, draw, layout, files, selSet)
  local m = layout.map
  local fullBleed = (m.x <= 0.5) and (m.w >= (layout.w or 0) - 0.5)
  if fullBleed then
    draw.rect(m.x, m.y, m.w, m.h, { color = CARD })
  else
    draw.rect(m.x, m.y, m.w, m.h, { color = CARD, radius = 12 })
    draw.rect(m.x + 0.5, m.y + 0.5, m.w - 1, m.h - 1,
              { color = CARD_BORDER, fill = false, width = 1, radius = 12 })
  end

  local fh = layout.focusHead
  if fh then
    local focus = mk_focus or {}
    draw.rect(fh.x, fh.y, fh.w, fh.h, { color = FOCUS_HDR, radius = 8 })
    draw.rect(fh.x + 8, fh.y + 5, 3, fh.h - 10, { color = ACCENT, radius = 1.5 })
    local title = nodeName(focus)
    if isSynthetic(focus) then title = "全部目录" end
    draw.text(fh.x + 18, fh.y + 5, fmt.clip(title, math.max(60, fh.w - 210)),
              { size = "dim", color = INK })
    draw.text(fh.x + fh.w - 10, fh.y + 6,
              fmt.clip(fmt.size((focus and focus.size) or 0) .. " · " .. fmt.num((focus and focus.count) or 0) .. " 个文件", 200),
              { size = "tiny", color = ACCENT_DARK, align = "right" })
  end

  local tree = layout.tree or {}
  if #tree == 0 then
    local inner = (layout.hits and layout.hits[1]) and layout.hits[1] or nil
    local cx, cy = m.x + m.w / 2, m.y + m.h / 2 - 18
    draw.circle(cx, cy, 26, { color = SOFT })
    draw.circle(cx, cy, 26, { color = "borderStrong", fill = false, width = 1.5 })
    draw.line(cx - 10, cy + 2, cx - 2, cy - 7, { color = ACCENT, width = 2 })
    draw.line(cx - 2, cy - 7, cx + 3, cy - 1, { color = ACCENT, width = 2 })
    draw.line(cx + 3, cy - 1, cx + 10, cy + 6, { color = ACCENT, width = 2 })
    local msg = "暂无可显示的子项"
    if mk_data and (mk_data.files or 0) == 0 then
      msg = "当前结果没有可统计的文件"
    elseif mk_focus and not isSynthetic(mk_focus) then
      msg = "该目录没有可显示的子项"
    end
    draw.text(cx, cy + 40, msg, { size = "dim", color = MUTED, align = "center" })
    return
  end

  for _, rec in ipairs(tree) do
    if rec.kind == "dir" then
      drawDirTile(draw, rec, files, selSet)
    elseif rec.kind == "rest" then
      drawRestTile(draw, rec)
    else
      drawFileTile(draw, rec, files, selSet)
    end
  end
end

local function drawInspector(view, draw, layout, files, selSet)
  local ins = layout.insp
  local fullW = (ins.x <= 0.5) and (ins.w >= (layout.w or 0) - 0.5)
  if fullW then
    draw.rect(ins.x, ins.y, ins.w, ins.h, { color = CARD })
  else
    draw.rect(ins.x, ins.y, ins.w, ins.h, { color = CARD, radius = 10 })
    draw.rect(ins.x + 0.5, ins.y + 0.5, ins.w - 1, ins.h - 1,
              { color = CARD_BORDER, fill = false, width = 1, radius = 10 })
  end

  local hits = layout.hits or {}
  if #hits == 0 then
    draw.text(ins.x + 16, ins.y + ins.h / 2 - 8,
              (mk_focus and not isSynthetic(mk_focus)) and "单击目录头返回上一级或选择其它范围" or "选择目录或文件方块查看详情",
              { size = "dim", color = MUTED })
    return
  end

  local activeRec = nil
  if mk_hover >= 1 and hits[mk_hover] then activeRec = hits[mk_hover] end
  if not activeRec then
    for _, h in ipairs(hits) do
      if h.kind == "file" and h.node and h.node.id and selSet[h.node.id] then
        activeRec = h
        break
      end
    end
  end
  if not activeRec then
    for _, h in ipairs(hits) do
      if h.depth == 1 then activeRec = h; break end
    end
  end
  if not activeRec then activeRec = hits[1] end
  if not activeRec then return end

  local compact = ins.h < 98
  local barX, barY, barW = ins.x + 16, ins.y + ins.h - 12, ins.w - 32
  local focus = mk_focus
  local parent = activeRec.parentNode

  if activeRec.kind == "rest" then
    local share = parentShare(activeRec, focus)
    local tip = activeRec.bar and "点击底部折叠条查看明细" or "点击方块查看明细"
    draw.rect(ins.x + 1, ins.y + 10, 3, ins.h - 20, { color = activeRec.color, radius = 1.5 })
    draw.text(ins.x + 16, ins.y + 9, "其余小项（" .. tip .. "）", { size = "dim", color = INK })
    draw.text(ins.x + ins.w - 14, ins.y + 9, fmt.size(activeRec.restSize or 0),
              { size = "dim", color = ACCENT_DARK, align = "right" })
    draw.text(ins.x + 16, compact and (ins.y + 31) or (ins.y + 34),
              fmt.clip((parent and parent.folder) or "", ins.w - 30), { size = "tiny", color = MUTED })
    local pname = (parent and nodeName(parent)) or "当前目录"
    if pname == "" then pname = "当前目录" end
    draw.text(ins.x + 16, compact and (ins.y + 47) or (ins.y + 55),
              fmt.clip(string.format("共 %s 个文件未展开为独立方块 · 点一下看全部条目 · 占「%s」%s",
                fmt.num(activeRec.restCount or 0), pname, fmt.pct(share, 1, 1)), ins.w - 30),
              { size = "tiny", color = MUTED })
    draw.rect(barX, barY, barW, 4, { color = TRACK, radius = 2 })
    draw.rect(barX, barY, math.max(2, barW * math.max(0, math.min(1, share))), 4,
              { color = activeRec.color, alpha = 0.92, radius = 2 })
    return
  end

  if activeRec.kind == "dir" and activeRec.node then
    local nd = activeRec.node
    local share = parentShare(activeRec, focus)
    draw.rect(ins.x + 1, ins.y + 10, 3, ins.h - 20, { color = activeRec.color, radius = 1.5 })
    draw.text(ins.x + 16, ins.y + 9, fmt.clip(nodeName(nd), ins.w - 280),
              { size = "dim", color = INK })
    draw.text(ins.x + ins.w - 14, ins.y + 9,
              fmt.size(nd.size or 0) .. " · " .. fmt.num(nd.count or 0) .. " 个文件",
              { size = "dim", color = ACCENT_DARK, align = "right" })
    draw.text(ins.x + 16, compact and (ins.y + 31) or (ins.y + 34),
              fmt.clip(nd.folder or "全部目录", ins.w - 30), { size = "tiny", color = MUTED })
    local pname = (parent and nodeName(parent)) or ""
    if pname == "" then pname = "全部目录" end
    local dirsN, filesN = 0, 0
    for _, k in ipairs(nd.children or {}) do
      if k.kind == "dir" then dirsN = dirsN + 1 else filesN = filesN + 1 end
    end
    local restTxt = ""
    if (nd.restCount or 0) > 0 then
      restTxt = " · 其余 " .. fmt.num(nd.restCount) .. " 个文件"
    end
    draw.text(ins.x + 16, compact and (ins.y + 47) or (ins.y + 55),
              string.format("下级显示 %d 个目录 / %d 个文件%s · 占「%s」%s",
                dirsN, filesN, restTxt, pname, fmt.pct(share, 1, 1)),
              { size = "tiny", color = MUTED })
    if not compact then
      local topChild = nd.children and nd.children[1]
      if topChild then
        if topChild.kind == "file" and topChild.id then
          draw.icon(topChild.id, ins.x + 16, ins.y + 70, 16)
          draw.text(ins.x + 38, ins.y + 70,
                    "最大子项：" .. fmt.clip(topChild.name or "", ins.w - 230),
                    { size = "tiny", color = INK })
        else
          draw.text(ins.x + 16, ins.y + 70,
                    "最大子目录：" .. fmt.clip(nodeName(topChild), ins.w - 230),
                    { size = "tiny", color = INK })
        end
        draw.text(ins.x + ins.w - 14, ins.y + 70, fmt.size(topChild.size or 0),
                  { size = "tiny", color = MUTED, align = "right" })
      end
    end
    draw.rect(barX, barY, barW, 4, { color = TRACK, radius = 2 })
    draw.rect(barX, barY, math.max(2, barW * math.max(0, math.min(1, share))), 4,
              { color = activeRec.color, alpha = 0.92, radius = 2 })
    return
  end

  local f = activeRec.node or {}
  local share = parentShare(activeRec, focus)
  draw.rect(ins.x + 1, ins.y + 10, 3, ins.h - 20, { color = activeRec.color, radius = 1.5 })
  if f.id then draw.icon(f.id, ins.x + 14, ins.y + 8, 24) end
  local kw = files and files.matches and files.matches(f.id) or nil
  draw.text(ins.x + 46, ins.y + 9, clipMid(f.name or "", ins.w - 220),
            { size = "dim", color = INK, highlight = kw and kw.name or nil })
  draw.text(ins.x + ins.w - 14, ins.y + 9, fmt.size(f.size or 0),
            { size = "dim", color = ACCENT_DARK, align = "right" })
  local fullPath = joinPath((parent and parent.folder) or "", f.name or "")
  draw.text(ins.x + 16, compact and (ins.y + 31) or (ins.y + 34),
            fmt.clip(fullPath, ins.w - 30), { size = "tiny", color = MUTED })
  local ext = extLower(f.name)
  local extTxt = ext ~= "" and string.upper(ext) or "文件"
  local pname = (parent and nodeName(parent)) or "当前目录"
  if pname == "" then pname = "当前目录" end
  draw.text(ins.x + 16, compact and (ins.y + 47) or (ins.y + 55),
            string.format("修改于 %s · 类型 %s · 占「%s」%s",
              fmt.time(f.mtime or 0), extTxt, pname, fmt.pct(share, 1, 1)),
            { size = "tiny", color = MUTED })
  draw.rect(barX, barY, barW, 4, { color = TRACK, radius = 2 })
  draw.rect(barX, barY, math.max(2, barW * math.max(0, math.min(1, share))), 4,
            { color = activeRec.color, alpha = 0.92, radius = 2 })
end

-- 预览面板里的空间详情卡（竖版）：预览面板打开时详情卡改在这里显示，不再占地图底部高度。
-- gd = draw.preview（画布 = 预览内容区，坐标 1:1 DIP）；除当前条目详情外，再列当前范围占用前列填充面板。
local function drawPreviewInspector(view, gd, layout, files, selSet)
  mk_preview_rows = {}
  local W, H = view.previewWidth or 0, view.previewHeight or 0
  if W < 100 or H < 140 then return end
  local m = 12
  local cx, cy, cw, ch = m, m, W - m * 2, H - m * 2
  gd.rect(cx, cy, cw, ch, { color = CARD, radius = 12 })
  gd.rect(cx + 0.5, cy + 0.5, cw - 1, ch - 1,
          { color = CARD_BORDER, fill = false, width = 1, radius = 12 })
  local x0 = cx + 16
  local right = cx + cw - 16
  local innerW = cw - 32

  local hits = layout.hits or {}
  if #hits == 0 then
    gd.text(x0, cy + 22, "选择目录或文件方块查看详情", { size = "dim", color = MUTED })
    gd.text(x0, cy + 48, "悬停地图方块可在此预览占用信息", { size = "tiny", color = MUTED })
    return
  end

  local activeRec = nil
  if mk_hover >= 1 and hits[mk_hover] then activeRec = hits[mk_hover] end
  if not activeRec then
    for _, h in ipairs(hits) do
      if h.kind == "file" and h.node and h.node.id and selSet[h.node.id] then
        activeRec = h
        break
      end
    end
  end
  if not activeRec then
    for _, h in ipairs(hits) do
      if h.depth == 1 then activeRec = h; break end
    end
  end
  if not activeRec then activeRec = hits[1] end
  if not activeRec then return end

  local kind = activeRec.kind
  local f = activeRec.node or {}
  local nd = activeRec.node
  local parent = activeRec.parentNode
  local focus = mk_focus
  local share = math.max(0, math.min(1, parentShare(activeRec, focus) or 0))
  local parentName = (parent and nodeName(parent)) or "当前范围"
  if parentName == "" then parentName = "当前范围" end
  local title, subtitle, kindTag, bigSize, countN
  if kind == "rest" then
    title = "其余小项"
    kindTag = "其余小项"
    bigSize = activeRec.restSize or 0
    countN = activeRec.restCount or 0
    subtitle = string.format("%s 个文件未展开为独立方块", fmt.num(countN))
  elseif kind == "dir" and nd then
    title = nodeName(nd)
    if title == "" then title = "全部目录" end
    kindTag = "目录"
    bigSize = nd.size or 0
    countN = nd.count or 0
    subtitle = nd.folder or "全部目录"
    if subtitle == "" then subtitle = "全部目录" end
  else
    title = f.name or ""
    kindTag = "文件"
    bigSize = f.size or 0
    subtitle = joinPath((parent and parent.folder) or "", f.name or "")
    if subtitle == "" then subtitle = title end
  end

  local y = cy + 14
  gd.text(x0, y, kindTag, { size = "tiny", color = MUTED })
  y = y + 20
  local titleX = x0
  if kind == "file" and f.id then
    gd.icon(f.id, x0, y, 28)
    titleX = x0 + 38
  else
    gd.rect(x0, y + 3, 22, 22, { color = activeRec.color or ACCENT, alpha = 0.9, radius = 6 })
    titleX = x0 + 32
  end
  local sizeTxt = fmt.size(bigSize)
  local sizeW = math.max(44, fmt.width(sizeTxt) + 8)
  gd.text(titleX, y + 3, fmt.clip(title, math.max(40, right - titleX - sizeW - 8)),
          { size = "dim", color = INK })
  gd.text(right, y + 3, sizeTxt, { size = "dim", color = ACCENT_DARK, align = "right" })
  y = y + 34
  gd.text(x0, y, clipMid(subtitle, innerW), { size = "tiny", color = MUTED })
  y = y + 22
  gd.line(x0, y, right, y, { color = CARD_BORDER, width = 1 })
  y = y + 12

  local tiles
  if kind == "file" then
    local ext = extLower(title)
    tiles = {
      { "大小", sizeTxt },
      { "类型", ext ~= "" and string.upper(ext) or "文件" },
      { "占比", fmt.pct(share, 1, 1) },
    }
  else
    tiles = {
      { "大小", sizeTxt },
      { "文件数", fmt.num(countN or 0) },
      { "占比", fmt.pct(share, 1, 1) },
    }
  end
  local gap = 8
  local tileW = math.floor((innerW - gap * 2) / 3)
  local tileH = 52
  if tileW >= 36 then
    for i, t in ipairs(tiles) do
      local tx = x0 + (i - 1) * (tileW + gap)
      gd.rect(tx, y, tileW, tileH, { color = SOFT, radius = 8 })
      gd.text(tx + 9, y + 7, t[1], { size = "tiny", color = MUTED })
      gd.text(tx + 9, y + 26, fmt.clip(t[2], math.max(16, tileW - 18)),
              { size = "dim", color = INK })
    end
    y = y + tileH + 12
  end

  gd.text(x0, y, "占「" .. fmt.clip(parentName, math.max(40, innerW - 70)) .. "」",
          { size = "tiny", color = MUTED })
  gd.text(right, y, fmt.pct(share, 1, 1), { size = "tiny", color = ACCENT_DARK, align = "right" })
  y = y + 18
  gd.rect(x0, y, innerW, 5, { color = TRACK, radius = 2.5 })
  gd.rect(x0, y, math.max(2, innerW * share), 5,
          { color = activeRec.color or ACCENT, alpha = 0.92, radius = 2.5 })
  y = y + 17

  local function infoRow(label, value)
    if y + 22 > cy + ch - 30 then return end
    gd.text(x0, y, label, { size = "tiny", color = MUTED })
    local lw = fmt.width(label) + 12
    gd.text(right, y, fmt.clip(value, math.max(40, innerW - lw)),
            { size = "tiny", color = INK, align = "right" })
    y = y + 24
  end
  if kind == "file" then
    infoRow("修改时间", fmt.time(f.mtime or 0))
    local dirTxt = (parent and parent.folder) or ""
    if dirTxt == "" then dirTxt = "全部目录" end
    infoRow("所在目录", dirTxt)
    local kw = files and files.matches and files.matches(f.id) or nil
    if kw then
      local hitTxt = matchWordsText(kw.name)
      if hitTxt == "" then hitTxt = matchWordsText(kw.folder) end
      if hitTxt ~= "" then infoRow("搜索命中", hitTxt) end
    end
  elseif kind == "dir" and nd then
    local dirsN, filesN = 0, 0
    for _, k in ipairs(nd.children or {}) do
      if k.kind == "dir" then dirsN = dirsN + 1 else filesN = filesN + 1 end
    end
    infoRow("下级显示", string.format("%d 个目录 / %d 个文件", dirsN, filesN))
    if (nd.restCount or 0) > 0 or (nd.restSize or 0) > 0 then
      infoRow("其余未展开", fmt.num(nd.restCount or 0) .. " 个文件 · " .. fmt.size(nd.restSize or 0))
    else
      infoRow("其余未展开", "无")
    end
    local topChild = nd.children and nd.children[1]
    if topChild then
      local nm = topChild.kind == "dir" and nodeName(topChild) or (topChild.name or "")
      if nm == "" then nm = "全部目录" end
      infoRow("最大子项", nm .. " · " .. fmt.size(topChild.size or 0))
    end
  else
    local dirTxt = (parent and parent.folder) or ""
    if dirTxt == "" then dirTxt = "全部目录" end
    infoRow("所属目录", dirTxt)
    infoRow("说明", "未展开为独立方块的其余小项")
    infoRow("查看方式", activeRec.bar and "点击地图底部折叠条查看全部条目" or "点击地图方块查看全部条目")
  end

  if y + 24 > cy + ch - 30 then return end
  gd.line(x0, y, right, y, { color = CARD_BORDER, width = 1 })
  y = y + 12
  gd.text(x0, y, "当前范围占用前列", { size = "tiny", color = MUTED })
  local focusLabel = "全部目录"
  if focus and not isSynthetic(focus) then
    focusLabel = shortDir(focus.folder or "", 18)
    if focusLabel == "" then focusLabel = nodeName(focus) end
  end
  if focusLabel == "" then focusLabel = "全部目录" end
  gd.text(right, y, fmt.clip(focusLabel, math.max(40, innerW - 110)),
          { size = "tiny", color = ACCENT_DARK, align = "right" })
  y = y + 22

  local rowH = 32
  local avail = math.floor(((cy + ch - 32) - y) / rowH)
  if avail > 0 and focus then
    local items = nodeChildren(focus)
    local real, restItem = {}, nil
    for _, it in ipairs(items) do
      if it.kind == "rest" then restItem = it else real[#real + 1] = it end
    end
    local maxRows = math.min(8, avail)
    local rowsShown, hidden = 0, 0
    local total = math.max(1, focus.size or 0)
    local function drawRow(it, restRow)
      local color = it.color or ACCENT
      local nm, sz
      if restRow then
        nm = string.format("其余未展开 (%s 个文件)", fmt.num(it.restCount or 0))
        sz = it.restSize or 0
      else
        nm = it.kind == "dir" and nodeName(it.node) or ((it.node and it.node.name) or "")
        if nm == "" then nm = "全部目录" end
        sz = it.size or (it.node and it.node.size) or 0
      end
      local frac = math.max(0, math.min(1, sz / total))
      local rowIdx = #mk_preview_rows + 1
      local rowHot = (mk_preview_hover == rowIdx)
      local rowTarget = findTopHit(layout, it, restRow)
      if rowHot then
        gd.rect(x0 - 6, y + 1, innerW + 12, rowH - 2, { color = "accentSoft", radius = 6 })
        gd.rect(x0 - 6, y + 8, 2, rowH - 16, { color = ACCENT, radius = 1 })
      end
      gd.rect(x0, y + 4, 8, 8, { color = color, radius = 2 })
      gd.text(x0 + 14, y, fmt.clip(nm, math.max(40, innerW - 96)),
              { size = "tiny", color = rowHot and ACCENT_DARK or (restRow and MUTED or INK) })
      gd.text(right, y, fmt.size(sz), { size = "tiny", color = MUTED, align = "right" })
      gd.rect(x0 + 14, y + 18, innerW - 14, 3, { color = TRACK, radius = 1.5 })
      gd.rect(x0 + 14, y + 18, math.max(1.5, (innerW - 14) * frac), 3,
              { color = color, alpha = rowHot and 1.0 or 0.9, radius = 1.5 })
      mk_preview_rows[rowIdx] = {
        x = x0 - 6, y = y, w = innerW + 12, h = rowH,
        hitIndex = rowTarget, index = rowIdx, item = it, restRow = restRow,
      }
      y = y + rowH
      rowsShown = rowsShown + 1
    end
    for i, it in ipairs(real) do
      if i <= maxRows then drawRow(it, false) else hidden = hidden + 1 end
    end
    if restItem then
      if rowsShown < maxRows then drawRow(restItem, true) else hidden = hidden + 1 end
    end
    if hidden > 0 and y + 14 <= cy + ch - 28 then
      gd.text(x0 + 14, y, string.format("另有 %d 项未列出", hidden), { size = "tiny", color = MUTED })
    end
  end
  if y + 14 <= cy + ch - 16 then
    gd.text(x0, cy + ch - 26, "悬停条目高亮对应方块 · 点击条目闪烁定位",
            { size = "tiny", color = MUTED })
  end
end

local function render(view, draw, files)
  if mk_rest then
    drawRestPage(view, draw, files)
    return
  end
  local w, h = view.width, view.height
  local layout = ensureLayout(view, files)
  local selSet = files and files.selectedSet and files.selectedSet() or {}
  local hasSel = next(selSet) ~= nil

  draw.viewport(math.max(1, h))
  draw.rect(0, -2000, w, 12000, { color = PAPER })
  drawHeader(view, draw, layout)
  drawToolbar(view, draw, layout)
  drawMap(view, draw, layout, files, selSet)
  if mk_map_notice and fmt.clock() < (mk_map_notice.expires or 0) then
    local m = layout.map
    local notice = fmt.clip(mk_map_notice.text or "", math.max(80, m.w - 48))
    if notice ~= "" then
      local bw = fmt.width(notice) + 28
      local bx = math.max(m.x + 8, m.x + (m.w - bw) / 2)
      local by = m.y + 12
      draw.rect(bx, by, bw, 26, { color = "accentSoft", radius = 13 })
      draw.rect(bx + 0.5, by + 0.5, bw - 1, 25,
                { color = ACCENT, fill = false, width = 1, radius = 13 })
      draw.text(bx + bw / 2, by + 7, notice, { size = "tiny", color = ACCENT_DARK, align = "center" })
    end
  end
  if layout.previewMode then
    -- 预览面板打开：详情卡移到预览面板绘制（画满面板高度）；
    -- 已有选中文件时不输出 draw.preview.*，让原生预览接管显示选中文件详情。
    if not hasSel and draw.preview then
      drawPreviewInspector(view, draw.preview, layout, files, selSet)
    else
      mk_preview_rows = {}
      mk_preview_hover = 0
      mk_preview_hover_hit = 0
    end
  elseif layout.insp then
    mk_preview_rows = {}
    mk_preview_hover = 0
    mk_preview_hover_hit = 0
    drawInspector(view, draw, layout, files, selSet)
  end
end

local function resetView()
  mk_hover = 0
  mk_tool_hot = ""
  mk_map_notice = nil
  mk_layout = nil
  mk_layout_key = ""
  resetPreviewFx()
end

local function previewRowAt(x, y)
  for i, r in ipairs(mk_preview_rows or {}) do
    if x >= r.x and x < r.x + r.w and y >= r.y and y < r.y + r.h then return i, r end
  end
  return 0, nil
end

local function previewSetHover(idx, row)
  local hit = row and (row.hitIndex or 0) or 0
  if mk_preview_hover == idx and mk_preview_hover_hit == hit then return false end
  mk_preview_hover = idx
  mk_preview_hover_hit = hit
  return true
end

local function previewStartFlash(hit)
  if hit <= 0 then return end
  mk_flash_hit = hit
  mk_flash_on = true
  mk_flash_left = 6
  mk_flash_seq = (mk_flash_seq or 0) + 1
  if ui and ui.after then
    ui.after(90, "mkflash:" .. tostring(mk_flash_seq))
  else
    mk_flash_on = false
    mk_flash_left = 0
    mk_flash_hit = 0
  end
end

local function handlePreviewEvent(ev, view, draw, files)
  if mk_rest then return end
  local x, y = ev.x or 0, ev.y or 0
  if ev.type == "move" then
    local idx, row = previewRowAt(x, y)
    if previewSetHover(idx, row) then render(view, draw, files) end
    return
  end
  if ev.type == "leave" then
    if mk_preview_hover ~= 0 or mk_preview_hover_hit ~= 0 then
      mk_preview_hover = 0
      mk_preview_hover_hit = 0
      render(view, draw, files)
    end
    return
  end
  if ev.type == "click" or ev.type == "dblclick" then
    local idx, row = previewRowAt(x, y)
    if idx > 0 and row then
      previewSetHover(idx, row)
      previewStartFlash(row.hitIndex or 0)
      render(view, draw, files)
    elseif mk_preview_hover ~= 0 then
      mk_preview_hover = 0
      mk_preview_hover_hit = 0
      render(view, draw, files)
    end
    return
  end
end

-- 告诉宿主本脚本只关心地图当前根目录下的变化（宿主据此过滤/合并，只在必要时推送 data 事件）；
-- 根是虚拟总览（没有真实目录路径）时关注全部。旧宿主没有 files.watch 时自动忽略。
local function applyWatch(files)
  if not (files and files.watch) then return end
  local rootFolder = (mk_root and mk_root.folder) or ""
  if rootFolder ~= "" then
    pcall(files.watch, rootFolder)
  else
    pcall(files.watch, "*")
  end
end

local mkBuildIndexes

function on_search(files, view, draw)
  mk_data = files.tree()
  mk_root = mk_data and mk_data.tree or nil
  mk_all_files_mode = mk_data ~= nil and (tonumber(mk_data.total) or 0) <= 400
  mk_inc_mode = (files and files.fullResult and files.fullResult()) == true
  mkBuildIndexes()
  mk_pending_reconcile = false
  mk_pending_since = 0
  mk_reconcile_due = 0
  mk_reconcile_timer = false
  mk_stack = {}
  mk_rest = nil
  mk_rest_hover = 0
  mk_rest_hot = ""
  mk_rest_notice = nil
  mk_tool_hot = ""
  mk_map_notice = nil
  mk_dir_cache = {}
  resetView()

  local focus = mk_root
  -- 结果全部落在同一条目录链（例如直接搜某文件夹路径）时，自动落到容纳子项的那层目录
  while focus and focus.kind == "dir" do
    local kids = focus.children or {}
    local restN = focus.restSize or 0
    if #kids == 1 and kids[1].kind == "dir" and restN <= 0 then
      focus = kids[1]
    else
      break
    end
  end
  mk_focus = focus or mk_root
  mk_data_epoch = nil
  mk_data_rev = nil
  if files.version then
    local okv, v = pcall(files.version)
    if okv and v then
      mk_data_epoch = v.epoch
      mk_data_rev = v.revision
    end
  end
  applyWatch(files)
  render(view, draw, files)
end

local function openRestView(rec, files, view, draw)
  local parent = rec and rec.parentNode
  if not parent then return end
  resetPreviewFx()
  local folder = parent.folder or ""
  local res, err = fetchDirChildren(folder, 0, 20000)
  local shownDirs, shownFiles = {}, {}
  for _, c in ipairs(parent.children or {}) do
    if c.kind == "dir" then shownDirs[c.folder or ""] = true
    elseif c.kind == "file" and c.id then shownFiles[c.id] = true end
  end
  local restItems, dirsShown, filesShown, sumShown = {}, 0, 0, 0
  if res then
    for _, it in ipairs(res.items or {}) do
      local hidden = false
      if it.kind == "dir" then
        hidden = not shownDirs[it.folder or ""]
      elseif it.kind == "file" and it.id then
        hidden = not shownFiles[it.id]
      end
      if hidden then
        restItems[#restItems + 1] = it
        if it.kind == "dir" then dirsShown = dirsShown + 1 else filesShown = filesShown + 1 end
        sumShown = sumShown + (it.size or 0)
      end
    end
  end
  local title = nodeName(parent)
  if title == "" then title = "全部目录" end
  mk_rest = {
    parent = parent, folder = folder, title = title,
    items = restItems, dirsShown = dirsShown, filesShown = filesShown,
    restSize = rec.restSize or sumShown, restCount = rec.restCount or 0,
    hasMore = res and res.hasMore and true or false,
    error = err,
  }
  mk_rest_hover = 0
  mk_rest_hot = ""
  mk_rest_notice = nil
  mk_tool_hot = ""
  mk_map_notice = nil
  mk_hover = 0
  resetPreviewFx()
  render(view, draw, files)
end

local function enterDirNode(nd, files, view, draw)
  if not nd then return end
  mk_stack[#mk_stack + 1] = mk_focus
  mk_focus = nd
  mk_rest = nil
  mk_rest_hover = 0
  mk_rest_hot = ""
  mk_rest_notice = nil
  mk_tool_hot = ""
  mk_map_notice = nil
  mk_hover = 0
  resetView()
  render(view, draw, files)
end

local function openRestFolder(it, files, view, draw)
  local full, err = loadFullDirNode(it)
  if full then
    -- 记住“从其余列表进入”的上下文：在文件夹里按返回时回到其余列表，而不是直接跳回父目录地图
    mk_stack[#mk_stack + 1] = {
      mk_rest_back = true,
      focus = mk_focus,
      rest = mk_rest,
    }
    mk_focus = full
    mk_rest = nil
    mk_rest_hover = 0
    mk_rest_hot = ""
    mk_rest_notice = nil
    mk_tool_hot = ""
    mk_map_notice = nil
    mk_hover = 0
    resetView()
    render(view, draw, files)
  else
    if mk_rest then mk_rest.error = err end
    render(view, draw, files)
  end
end

-- 数据变化事件（宿主在文件同步合并节流后推送）：
-- 优先按 ev.changes 原地增量更新当前可见树（缓存只存可见节点与路径索引，计算量随变化条数而不是总文件数增长）；
-- 全量溢出/整代重置/大目录改名等无法增量处理的情况，挂起后在同步静默 2.5 秒时只重建一次，避免风暴期反复全量聚合。
local function mkPathUnder(path, folder)
  if folder == "" then return true end
  local p = string.lower(string.gsub(path or "", "/", "\\"))
  local f = string.lower(string.gsub(folder or "", "/", "\\"))
  f = string.gsub(f, "\\+$", "")
  if f == "" then return true end
  if p == f then return true end
  return string.sub(p, 1, #f + 1) == f .. "\\"
end

-- ===== 目录树增量缓存（小范围计算，不再每条同步都重扫全结果集） =====
-- 只在“全索引结果”（files.fullResult()==true）时启用：每条变化必在结果里，可直接按路径/大小加减；
-- 带筛选的查询回退到 files.tree()（小结果立即重建，大结果等同步静默后只重建一次）。
local MK_MAX_CHILDREN = 16
local MK_FAST_REBUILD_ROWS = 50000
local MK_RECONCILE_QUIET_MS = 2500
local MK_RECONCILE_MAX_WAIT_MS = 12000   -- 持续同步风暴不静默时的兜底：最多等这么久就对账一次，避免地图永远冻结

local function mkNowMs()
  if fmt and fmt.now then
    local ok, v = pcall(fmt.now)
    if ok and v then return tonumber(v) or 0 end
  end
  return os.time() * 1000
end

local function mkEnsureReconcileTimer(delayMs)
  if not (ui and ui.after) then return false end
  if mk_reconcile_timer then return true end
  mk_reconcile_timer = true
  local d = math.floor(tonumber(delayMs) or MK_RECONCILE_QUIET_MS)
  if d < 50 then d = 50 elseif d > 60000 then d = 60000 end
  ui.after(d, "mkreconcile")
  return true
end

local function mkTouchDataActivity()
  mk_last_data_ts = mkNowMs()
  mk_reconcile_due = mk_last_data_ts + MK_RECONCILE_QUIET_MS
  if mk_pending_reconcile then mkEnsureReconcileTimer(MK_RECONCILE_QUIET_MS) end
end

local function mkMarkReconcile()
  if not mk_pending_reconcile then
    mk_pending_reconcile = true
    mk_pending_since = mkNowMs()
  end
  mkTouchDataActivity()
end

local function mkReconcileDueAt()
  local due = mk_reconcile_due or 0
  local maxDue = (mk_pending_since or 0) + MK_RECONCILE_MAX_WAIT_MS
  if maxDue > 0 and (due <= 0 or maxDue < due) then due = maxDue end
  return due
end

local function mkNormPath(p)
  local s = string.lower(string.gsub(p or "", "/", "\\"))
  while #s > 1 and string.sub(s, -1) == "\\" do s = string.sub(s, 1, #s - 1) end
  return s
end

local function mkRawParentName(path)
  local p = string.gsub(path or "", "/", "\\")
  while #p > 1 and string.sub(p, -1) == "\\" do p = string.sub(p, 1, #p - 1) end
  local pos = nil
  for i = #p, 1, -1 do
    if string.sub(p, i, i) == "\\" then pos = i; break end
  end
  if not pos then return "", p end
  local name = string.sub(p, pos + 1)
  if name == "" then return "", p end
  local folder = string.sub(p, 1, pos - 1)
  while #folder > 1 and string.sub(folder, -1) == "\\" do folder = string.sub(folder, 1, #folder - 1) end
  if folder == "" then folder = "\\" end
  return folder, name
end

local function mkParentFolder(path)
  local raw = mkRawParentName(path)
  return mkNormPath(raw), raw
end

local function mkSortChildren(nd)
  local kids = nd and nd.children
  if not kids or #kids < 2 then return end
  table.sort(kids, function(a, b)
    local as, bs = tonumber(a.size) or 0, tonumber(b.size) or 0
    if as ~= bs then return as > bs end
    local af, bf = a.kind == "file", b.kind == "file"
    if af ~= bf then return not af end
    if af then return (tonumber(a.id) or 0) < (tonumber(b.id) or 0) end
    return mkNormPath(a.folder or "") < mkNormPath(b.folder or "")
  end)
end

local mk_sort_dirty = nil
local mk_deleted_file_ids = nil
local mk_deleted_dir_prefixes = nil
local function mkMarkSort(nd)
  if nd and mk_sort_dirty then mk_sort_dirty[nd] = true end
end

local function mkFlushSort()
  if not mk_sort_dirty then return end
  local dirty = mk_sort_dirty
  mk_sort_dirty = nil
  for nd in pairs(dirty) do mkSortChildren(nd) end
end

local function mkBumpAncestors(nd, dSize, dCount)
  local n = nd
  local guard = 0
  while n and guard < 64 do
    n.size = math.max(0, (tonumber(n.size) or 0) + (dSize or 0))
    n.count = math.max(0, (tonumber(n.count) or 0) + (dCount or 0))
    if n._parent then mkMarkSort(n._parent) end
    n = n._parent
    guard = guard + 1
  end
end

mkBuildIndexes = function()
  mk_dir_index = {}
  mk_file_by_id = {}
  if not mk_root or mk_root.kind ~= "dir" then return end
  local function walk(nd, parent)
    nd._parent = parent
    local fk = (nd.folder or "") == "" and "" or mkNormPath(nd.folder or "")
    mk_dir_index[fk] = nd
    for _, c in ipairs(nd.children or {}) do
      if c.kind == "dir" then
        walk(c, nd)
      elseif c.kind == "file" then
        c._parent = nd
        if c.id then mk_file_by_id[c.id] = { node = c, parent = nd } end
      end
    end
  end
  walk(mk_root, nil)
end

local function mkFindDeepestDir(pf)
  local f = pf or ""
  local guard = 0
  while guard < 64 do
    local nd = mk_dir_index[f]
    if nd then return nd end
    if f == "" then break end
    local parent = mkParentFolder(f)
    if parent == f then break end
    f = parent
    guard = guard + 1
  end
  return mk_dir_index[""]
end

local function mkFindVisibleFile(D, id, rawName)
  if id then
    local ent = mk_file_by_id[id]
    if ent and ent.parent == D then return ent.node, D end
  end
  if rawName and rawName ~= "" then
    local ln = string.lower(rawName)
    for _, c in ipairs(D.children or {}) do
      if c.kind == "file" and string.lower(c.name or "") == ln then return c, D end
    end
  end
  return nil, nil
end

local function mkTryInsertVisibleFile(D, id, rawName, newSize, deltaSize, deltaCount, oldHiddenSize)
  local kids = D.children
  if not kids then kids = {}; D.children = kids end
  local fileCap = mk_all_files_mode and MK_MAX_CHILDREN or 10
  local fileN, minIdx, minSize = 0, nil, nil
  for i, c in ipairs(kids) do
    if c.kind == "file" then
      fileN = fileN + 1
      local s = tonumber(c.size) or 0
      if not minIdx or s < (minSize or 0) or
         (s == (minSize or 0) and (tonumber(c.id) or 0) > (tonumber(kids[minIdx].id) or 0)) then
        minIdx, minSize = i, s
      end
    end
  end
  local replaceIdx = nil
  if #kids >= MK_MAX_CHILDREN or fileN >= fileCap then
    if not minIdx or newSize <= (minSize or 0) then return false end
    replaceIdx = minIdx
  end
  if replaceIdx then
    local old = kids[replaceIdx]
    table.remove(kids, replaceIdx)
    if old.id and mk_file_by_id[old.id] and mk_file_by_id[old.id].node == old then
      mk_file_by_id[old.id] = nil
    end
    D.restSize = math.max(0, (D.restSize or 0) + (tonumber(old.size) or 0))
    D.restCount = math.max(0, (D.restCount or 0) + 1)
  end
  if oldHiddenSize ~= nil and oldHiddenSize >= 0 then
    D.restSize = math.max(0, (D.restSize or 0) - oldHiddenSize)
    D.restCount = math.max(0, (D.restCount or 0) - 1)
  end
  local node = { kind = "file", id = id, name = rawName or "", size = newSize, mtime = 0 }
  kids[#kids + 1] = node
  if id then mk_file_by_id[id] = { node = node, parent = D } end
  mkMarkSort(D)
  mkBumpAncestors(D, deltaSize, deltaCount)
  mk_data.sum = math.max(0, (mk_data.sum or 0) + deltaSize)
  mk_data.files = math.max(0, (mk_data.files or 0) + deltaCount)
  return true
end

local function mkUpsertFile(id, path, sizeAfter, sizeBefore, isCreate)
  sizeAfter = tonumber(sizeAfter)
  sizeBefore = tonumber(sizeBefore)
  if sizeAfter == nil or sizeAfter < 0 or path == "" then return false, true end
  local rawFolder, rawName = mkRawParentName(path)
  local pf = mkNormPath(rawFolder)
  local D = mkFindDeepestDir(pf)
  if not D then return false, false end
  id = tonumber(id)
  if id then
    local ent = mk_file_by_id[id]
    if ent then
      if ent.parent ~= D then return false, true end
      local node = ent.node
      local old = tonumber(node.size) or 0
      local delta = sizeAfter - old
      node.size = sizeAfter
      if rawName ~= "" then node.name = rawName end
      mkMarkSort(D)
      if delta ~= 0 then
        mkBumpAncestors(D, delta, 0)
        mk_data.sum = math.max(0, (mk_data.sum or 0) + delta)
      end
      return true, false
    end
  end
  local direct = (mkNormPath(D.folder or "") == pf)
  if direct and rawName ~= "" then
    local seen = mkFindVisibleFile(D, nil, rawName)
    if seen then
      local old = tonumber(seen.size) or 0
      local delta = sizeAfter - old
      seen.size = sizeAfter
      if id and not seen.id then
        seen.id = id
        mk_file_by_id[id] = { node = seen, parent = D }
      end
      mkMarkSort(D)
      if delta ~= 0 then
        mkBumpAncestors(D, delta, 0)
        mk_data.sum = math.max(0, (mk_data.sum or 0) + delta)
      end
      return true, false
    end
  end
  local oldHiddenSize = (not isCreate and sizeBefore ~= nil and sizeBefore >= 0) and sizeBefore or nil
  local deltaCount = isCreate and 1 or 0
  local deltaSize = isCreate and sizeAfter
                    or ((sizeBefore ~= nil and sizeBefore >= 0) and (sizeAfter - sizeBefore) or nil)
  if deltaSize == nil then return false, true end
  if direct and mkTryInsertVisibleFile(D, id, rawName, sizeAfter, deltaSize, deltaCount, oldHiddenSize) then
    return true, false
  end
  D.restSize = math.max(0, (D.restSize or 0) + deltaSize)
  D.restCount = math.max(0, (D.restCount or 0) + deltaCount)
  mkBumpAncestors(D, deltaSize, deltaCount)
  mk_data.sum = math.max(0, (mk_data.sum or 0) + deltaSize)
  mk_data.files = math.max(0, (mk_data.files or 0) + deltaCount)
  return true, false
end

local function mkDeleteFile(id, path, sizeHint)
  id = tonumber(id)
  if id and mk_deleted_file_ids and mk_deleted_file_ids[id] then return false, false end
  if path ~= "" and mk_deleted_dir_prefixes then
    for prefix in pairs(mk_deleted_dir_prefixes) do
      -- 同批里目录已先被删掉，但又出现没带在 deletedIds（或已截断）的子项删除事件：
      -- 无法确认旧树是否已扣过，交给静默后的全量对账，绝不能猜着再扣一次。
      if mkPathUnder(path, prefix) then return false, true end
    end
  end
  local rawFolder, rawName = mkRawParentName(path)
  local pf = mkNormPath(rawFolder)
  local D = mkFindDeepestDir(pf)
  local node, parent = nil, nil
  if id then
    local ent = mk_file_by_id[id]
    if ent then node, parent = ent.node, ent.parent end
  end
  if not node and D and path ~= "" and rawName ~= "" and mkNormPath(D.folder or "") == pf then
    local got, gp = mkFindVisibleFile(D, nil, rawName)
    if got then node, parent = got, gp end
  end
  if node and parent then
    local sz = tonumber(node.size) or tonumber(sizeHint) or 0
    if sz < 0 then sz = 0 end
    local kids = parent.children or {}
    for i, c in ipairs(kids) do
      if c == node then table.remove(kids, i); break end
    end
    if node.id and mk_file_by_id[node.id] and mk_file_by_id[node.id].node == node then
      mk_file_by_id[node.id] = nil
    end
    mkMarkSort(parent)
    mkBumpAncestors(parent, -sz, -1)
    mk_data.sum = math.max(0, (mk_data.sum or 0) - sz)
    mk_data.files = math.max(0, (mk_data.files or 0) - 1)
    return true, false
  end
  if not D then return false, false end
  local sz = tonumber(sizeHint)
  if sz == nil or sz < 0 then return false, true end
  D.restSize = math.max(0, (D.restSize or 0) - sz)
  D.restCount = math.max(0, (D.restCount or 0) - 1)
  mkBumpAncestors(D, -sz, -1)
  mk_data.sum = math.max(0, (mk_data.sum or 0) - sz)
  mk_data.files = math.max(0, (mk_data.files or 0) - 1)
  return true, false
end

local function mkRemoveVisibleDir(nd)
  local parent = nd and nd._parent
  if not parent then return false end
  if mk_deleted_dir_prefixes and nd.folder and nd.folder ~= "" then
    mk_deleted_dir_prefixes[mkNormPath(nd.folder)] = true
  end
  local sz = tonumber(nd.size) or 0
  local cnt = tonumber(nd.count) or 0
  local removed = {}
  local function unindex(n)
    removed[n] = true
    mk_dir_index[mkNormPath(n.folder or "")] = nil
    for _, c in ipairs(n.children or {}) do
      if c.kind == "dir" then
        unindex(c)
      elseif c.kind == "file" then
        if c.id then
          if mk_deleted_file_ids then mk_deleted_file_ids[c.id] = true end
          if mk_file_by_id[c.id] and mk_file_by_id[c.id].node == c then mk_file_by_id[c.id] = nil end
        end
      end
    end
  end
  unindex(nd)
  local kids = parent.children or {}
  for i, c in ipairs(kids) do
    if c == nd then table.remove(kids, i); break end
  end
  mkMarkSort(parent)
  mkBumpAncestors(parent, -sz, -cnt)
  mk_data.sum = math.max(0, (mk_data.sum or 0) - sz)
  mk_data.files = math.max(0, (mk_data.files or 0) - cnt)
  if mk_focus and removed[mk_focus] then
    local nf = parent
    while nf and removed[nf] do nf = nf._parent end
    mk_focus = nf or mk_root
    while #mk_stack > 0 do
      local top = mk_stack[#mk_stack]
      local node = (type(top) == "table" and (top.focus or top)) or nil
      if node and (removed[node] or node == mk_focus) then table.remove(mk_stack)
      else break end
    end
  end
  return true
end

local function mkApplyOneChange(ch, rootFolder)
  local typ = ch.type or ""
  if typ == "" or typ == "reset" then return false, true end
  local path = ch.path or ""
  local oldPath = ch.oldPath or ""
  local isDir = ch.isDir == true
  local function inRoot(p)
    if p == "" then return false end
    if rootFolder == "" then return true end
    return mkPathUnder(p, rootFolder)
  end
  if typ == "create" or typ == "modify" then
    if isDir then return false, false end
    if path == "" then return false, true end
    if not inRoot(path) then return false, false end
    return mkUpsertFile(ch.id, path, ch.sizeAfter, ch.sizeBefore, typ == "create")
  elseif typ == "delete" then
    if isDir then
      if path == "" then return false, true end
      if not inRoot(path) then return false, false end
      -- 引擎会随目录删除附带子树里（最多 256 个）被删 ID、可能还有截断标记：先全部记进
      -- “本批已随目录删除处理”集合，避免同一批后续的子项删除事件再按大小/数量扣一次。
      if mk_deleted_file_ids and ch.deletedIds then
        for _, rawId in ipairs(ch.deletedIds) do
          local did = tonumber(rawId)
          if did then mk_deleted_file_ids[did] = true end
        end
      end
      local nd = mk_dir_index[mkNormPath(path)]
      if nd then
        if nd == mk_root then return false, true end
        if mkRemoveVisibleDir(nd) then return true, false end
      end
      local delCnt = tonumber(ch.deletedCount) or 0
      local szBefore = tonumber(ch.sizeBefore) or 0
      if delCnt <= 1 and szBefore <= 0 then return false, false end
      return false, true
    else
      if path == "" then return false, true end
      if not inRoot(path) then return false, false end
      return mkDeleteFile(ch.id, path, ch.sizeBefore)
    end
  elseif typ == "rename" then
    if isDir then
      if path == "" or oldPath == "" then return false, true end
      if not inRoot(path) and not inRoot(oldPath) then return false, false end
      return false, true
    else
      if path == "" or oldPath == "" then return false, true end
      local oldIn, newIn = inRoot(oldPath), inRoot(path)
      if not oldIn and not newIn then return false, false end
      local szBefore = tonumber(ch.sizeBefore)
      local szAfter = tonumber(ch.sizeAfter)
      local id = tonumber(ch.id)
      local okAny, needFull = false, false
      if oldIn then
        local oldSz = (szBefore ~= nil and szBefore >= 0) and szBefore or szAfter
        local ok, nf = mkDeleteFile(id, oldPath, oldSz)
        if ok then okAny = true end
        if nf then needFull = true end
      end
      if newIn then
        local newSz = (szAfter ~= nil and szAfter >= 0) and szAfter or szBefore
        local ok, nf = mkUpsertFile(id, path, newSz, -1, true)
        if ok then okAny = true end
        if nf then needFull = true end
      end
      return okAny, needFull
    end
  end
  return false, false
end

local function mkApplyChanges(changes, rootFolder)
  mk_sort_dirty = {}
  mk_deleted_file_ids = {}
  mk_deleted_dir_prefixes = {}
  local appliedN, needFull = 0, false
  for _, ch in ipairs(changes or {}) do
    local ok, nf = mkApplyOneChange(ch, rootFolder)
    if ok then appliedN = appliedN + 1 end
    if nf then needFull = true end
  end
  mkFlushSort()
  mk_sort_dirty = nil
  mk_deleted_file_ids = nil
  mk_deleted_dir_prefixes = nil
  return appliedN, needFull
end

local function rebuildFromData(files)
  local oldFocusFolder = (mk_focus and mk_focus.folder) or ""
  local stackFolders = {}
  for _, n in ipairs(mk_stack or {}) do
    if type(n) == "table" and not n.mk_rest_back then
      stackFolders[#stackFolders + 1] = n.folder or ""
    else
      break
    end
  end
  mk_data = files.tree()
  mk_root = mk_data and mk_data.tree or nil
  mk_all_files_mode = mk_data ~= nil and (tonumber(mk_data.total) or 0) <= 400
  if files and files.fullResult then mk_inc_mode = files.fullResult() == true end
  mkBuildIndexes()
  mk_pending_reconcile = false
  mk_pending_since = 0
  mk_reconcile_due = 0
  mk_dir_cache = {}
  mk_stack = {}
  mk_focus = mk_root
  mk_rest = nil
  mk_rest_hover = 0
  mk_rest_hot = ""
  mk_rest_notice = nil
  mk_hover = 0
  mk_tool_hot = ""
  mk_map_notice = nil

  local function findDir(folder)
    if not mk_root then return nil end
    if (mk_root.folder or "") == (folder or "") then return mk_root end
    local todo = { mk_root }
    while #todo > 0 do
      local n = table.remove(todo)
      for _, c in ipairs(n.children or {}) do
        if c.kind == "dir" then
          if (c.folder or "") == (folder or "") then return c end
          todo[#todo + 1] = c
        end
      end
    end
    return nil
  end

  for _, folder in ipairs(stackFolders) do
    local nd = findDir(folder)
    if not nd then break end
    mk_stack[#mk_stack + 1] = nd
  end
  local newFocus = findDir(oldFocusFolder)
  if not newFocus then
    -- 当前焦点目录已不存在：回退到仍存在的最近上级
    local parent = table.remove(mk_stack)
    newFocus = parent or mk_root
  end
  mk_focus = newFocus or mk_root
  applyWatch(files)
  resetView()
end

local function handleDataEvent(ev, files, view, draw)
  local changes = ev.changes or {}
  local epochChanged = (mk_data_epoch ~= nil and ev.epoch ~= nil and ev.epoch ~= mk_data_epoch)
  if ev.epoch ~= nil then mk_data_epoch = ev.epoch end
  if ev.revision ~= nil then mk_data_rev = ev.revision end
  local full = (ev.full == true) or epochChanged or (ev.reason == "reset")
  if not full then
    for _, c in ipairs(changes) do
      if c.type == "reset" then full = true; break end
    end
  end
  local rootFolder = (mk_root and mk_root.folder) or ""
  local relevant = false
  if full then
    relevant = true
  elseif #changes > 0 then
    if rootFolder == "" then
      relevant = true
    else
      for _, c in ipairs(changes) do
        if mkPathUnder(c.path or "", rootFolder) or
           ((c.oldPath or "") ~= "" and mkPathUnder(c.oldPath or "", rootFolder)) then
          relevant = true
          break
        end
      end
    end
  end
  if not relevant then return false end
  mkTouchDataActivity()
  -- 已挂起等待静默对账时不再往旧树上叠增量（前一整批 full/needFull 尚未补齐，继续加会漂移）；定时器到点统一重建
  if mk_pending_reconcile then return false end
  if not files or not files.tree then return false end
  local canDefer = (ui and ui.after) ~= nil
  local fastRows = mk_data ~= nil and (tonumber(mk_data.total) or 0) <= MK_FAST_REBUILD_ROWS
  if full then
    -- 日志溢出/整代重置：同步风暴里会连续出现，不能每次立刻全量聚合；
    -- 小结果集或旧宿主直接重建，大结果集挂起，等最后一波变化静默 2.5 秒后只对账一次。
    if fastRows or not canDefer then
      rebuildFromData(files)
      render(view, draw, files)
      return true
    end
    mkMarkReconcile()
    return false
  end
  if #changes == 0 then return false end
  if not mk_inc_mode then
    if fastRows or not canDefer then
      rebuildFromData(files)
      render(view, draw, files)
      return true
    end
    mkMarkReconcile()
    return false
  end
  if mk_rest then
    -- “其余”明细页正开着：增量缓存会让列表过期，不打断当前页，静默后整建一次
    if canDefer then
      mkMarkReconcile()
      return false
    end
    rebuildFromData(files)
    render(view, draw, files)
    return true
  end
  local appliedN, needFull = mkApplyChanges(changes, rootFolder)
  if needFull then
    if canDefer then
      mkMarkReconcile()
    else
      rebuildFromData(files)
      render(view, draw, files)
      return true
    end
  end
  if appliedN > 0 then
    mk_dir_cache = {}
    resetView()
    render(view, draw, files)
    return true
  end
  return false
end

function on_event(ev, view, draw)
  local files = files
  if ev.type == "data" then
    handleDataEvent(ev, files, view, draw)
    return
  end
  if ev.type == "timer" then
    if ev.id == "mkreconcile" then
      mk_reconcile_timer = false
      if mk_pending_reconcile then
        local wait = mkReconcileDueAt() - mkNowMs()
        if wait > 0 then
          mkEnsureReconcileTimer(wait + 20)
        else
          mk_pending_reconcile = false
          mk_pending_since = 0
          mk_reconcile_due = 0
          if files and files.tree then
            rebuildFromData(files)
            render(view, draw, files)
          end
        end
      end
      return
    end
    local want = "mkflash:" .. tostring(mk_flash_seq or 0)
    if ev.id == want and mk_flash_hit > 0 then
      mk_flash_left = (mk_flash_left or 0) - 1
      if mk_flash_left <= 0 then
        mk_flash_left = 0
        mk_flash_on = false
        mk_flash_hit = 0
      else
        mk_flash_on = not mk_flash_on
        if ui and ui.after then ui.after(90, want) end
      end
      render(view, draw, files)
    end
    return
  end
  if ev.scope == "preview" then
    handlePreviewEvent(ev, view, draw, files)
    return
  end
  if ev.scope and ev.scope ~= "block" then return end
  if mk_rest then
    local rest = mk_rest
    if ev.type == "resize" or ev.type == "scroll" or ev.type == "skin" then
      render(view, draw, files)
      return
    end
    if ev.type == "move" then
      local x, y = ev.x or 0, ev.y or 0
      local th = topbarHotAt(view, x, y, true)
      local hot = restHotAt(view, rest, x, y)
      local idx = (th == "back" or hot ~= "") and 0 or restRowAt(view, x, y)
      local expired = mk_rest_notice and fmt.clock() >= (mk_rest_notice.expires or 0)
      if expired then mk_rest_notice = nil end
      if th ~= mk_tool_hot or hot ~= mk_rest_hot or idx ~= mk_rest_hover or expired then
        mk_tool_hot = th
        mk_rest_hot = hot
        mk_rest_hover = idx
        render(view, draw, files)
      end
      return
    end
    if ev.type == "leave" then
      if mk_rest_hover ~= 0 or mk_rest_hot ~= "" or mk_tool_hot ~= "" then
        mk_rest_hover = 0
        mk_rest_hot = ""
        mk_tool_hot = ""
        render(view, draw, files)
      end
      return
    end
    if ev.type == "click" then
      local x, y = ev.x or 0, ev.y or 0
      if inRect(x, y, BTN_BACK) then
        mk_rest = nil
        mk_rest_hover = 0
        mk_rest_hot = ""
        mk_rest_notice = nil
        mk_tool_hot = ""
        mk_map_notice = nil
        mk_hover = 0
        render(view, draw, files)
        return
      end
      local hot = restHotAt(view, rest, x, y)
      if hot ~= "" then
        local folder = rest.folder or ""
        if hot == "copy" then
          local ok = folder ~= "" and ui and ui.copyText and ui.copyText(folder)
          setRestNotice(ok and "已复制路径" or "复制失败")
          render(view, draw, files)
          return
        elseif hot == "reveal" then
          local ok = folder ~= "" and ui and ui.revealPath and ui.revealPath(folder)
          if not ok then setRestNotice("定位失败，目录可能已不存在") end
          render(view, draw, files)
          return
        elseif hot == "path" then
          if folder ~= "" then
            local ok = pcall(search.folders, folder)
            if not ok then
              setRestNotice("无法按此目录搜索")
              render(view, draw, files)
            end
          end
          return
        end
      end
      local idx = restRowAt(view, x, y)
      if idx > 0 then
        local it = rest.items[idx]
        if it.kind == "dir" then
          openRestFolder(it, files, view, draw)
          return
        elseif it.kind == "file" and it.id then
          if ev.ctrl then
            local cur = files.selectedSet and files.selectedSet() or {}
            pcall(files.select, it.id, cur[it.id] and "移除" or "追加")
          else
            pcall(files.select, it.id)
          end
          render(view, draw, files)
          return
        end
      end
      return
    end
    if ev.type == "right_click" then
      local idx = restRowAt(view, ev.x or 0, ev.y or 0)
      if idx > 0 then
        local it = rest.items[idx]
        if it.kind == "file" and it.id and files.menu then
          pcall(files.menu, it.id, ev.x, ev.y)
          render(view, draw, files)
        end
      end
      return
    end
    if ev.type == "dblclick" then
      local idx = restRowAt(view, ev.x or 0, ev.y or 0)
      if idx > 0 then
        local it = rest.items[idx]
        if it.kind == "dir" then
          openRestFolder(it, files, view, draw)
        elseif it.kind == "file" and it.id and files.open then
          pcall(files.open, it.id)
          render(view, draw, files)
        end
      end
      return
    end
    return
  end
  local layout = ensureLayout(view, files)
  if ev.type == "resize" or ev.type == "scroll" or ev.type == "skin" then
    if ev.type == "resize" then
      mk_preview_rows = {}
      mk_preview_hover = 0
      mk_preview_hover_hit = 0
    end
    render(view, draw, files)
    return
  end
  if ev.type == "move" then
    local x, y = ev.x or 0, ev.y or 0
    local th = topbarHotAt(view, x, y, false)
    local hit = (th ~= "") and 0 or hitAt(layout, x, y)
    local expired = mk_map_notice and fmt.clock() >= (mk_map_notice.expires or 0)
    if expired then mk_map_notice = nil end
    local hadPreviewHover = (mk_preview_hover ~= 0 or mk_preview_hover_hit ~= 0)
    if hadPreviewHover then
      mk_preview_hover = 0
      mk_preview_hover_hit = 0
    end
    if hit ~= mk_hover or th ~= mk_tool_hot or expired or hadPreviewHover then
      mk_hover = hit
      mk_tool_hot = th
      render(view, draw, files)
    end
    return
  end
  if ev.type == "leave" then
    if mk_hover ~= 0 or mk_tool_hot ~= "" or mk_preview_hover ~= 0 or mk_preview_hover_hit ~= 0 then
      mk_hover = 0
      mk_tool_hot = ""
      mk_preview_hover = 0
      mk_preview_hover_hit = 0
      render(view, draw, files)
    end
    return
  end
  if ev.type == "click" then
    local x, y = ev.x or 0, ev.y or 0
    local th = topbarHotAt(view, x, y, false)
    if th == "back" then
      local top = table.remove(mk_stack)
      if type(top) == "table" and top.mk_rest_back then
        mk_focus = top.focus
        mk_rest = top.rest
        mk_rest_hover = 0
        mk_rest_hot = ""
        mk_rest_notice = nil
        mk_tool_hot = ""
        mk_map_notice = nil
        mk_hover = 0
        resetView()
      else
        mk_focus = top
        resetView()
      end
      render(view, draw, files)
      return
    elseif th == "copy" or th == "reveal" then
      local folder = (mk_focus and mk_focus.folder) or ""
      if folder ~= "" then
        if th == "copy" then
          local ok = ui and ui.copyText and ui.copyText(folder)
          setMapNotice(ok and "已复制路径" or "复制失败")
        else
          local ok = ui and ui.revealPath and ui.revealPath(folder)
          if not ok then setMapNotice("定位失败，目录可能已不存在") end
        end
      end
      render(view, draw, files)
      return
    end
    if layout.showToolbar and y < 48 then return end
    local hit = hitAt(layout, x, y)
    if hit > 0 then
      local rec = layout.hits[hit]
      if rec.kind == "dir" and rec.node then
        local nd = rec.node
        if #(nd.children or {}) == 0 and
           (nd.folder or "") ~= "" and (nd.count or 0) > 0 then
          local full = loadFullDirNode(nd)
          if full then nd = full end
        end
        enterDirNode(nd, files, view, draw)
        return
      elseif rec.kind == "file" and rec.node and rec.node.id then
        if ev.ctrl then
          local cur = files.selectedSet and files.selectedSet() or {}
          pcall(files.select, rec.node.id, cur[rec.node.id] and "移除" or "追加")
        else
          pcall(files.select, rec.node.id)
        end
        render(view, draw, files)
        return
      elseif rec.kind == "rest" then
        openRestView(rec, files, view, draw)
        return
      end
    end
    local ids = files.selected and files.selected() or {}
    if #ids > 0 then pcall(files.select, ids, "移除") end
    render(view, draw, files)
    return
  end
  if ev.type == "right_click" then
    local hit = hitAt(layout, ev.x or 0, ev.y or 0)
    if hit > 0 then
      local rec = layout.hits[hit]
      if rec.kind == "file" and rec.node and rec.node.id and files.menu then
        pcall(files.menu, rec.node.id, ev.x, ev.y)
        render(view, draw, files)
        return
      end
    end
    return
  end
  if ev.type == "dblclick" then
    local hit = hitAt(layout, ev.x or 0, ev.y or 0)
    if hit > 0 then
      local rec = layout.hits[hit]
      if rec.kind == "file" and rec.node and rec.node.id and files.open then
        pcall(files.open, rec.node.id)
        render(view, draw, files)
        return
      end
    end
  end
end