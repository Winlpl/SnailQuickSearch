-- 常用表单组件演示：搜索框输入 @图表:组件.lua 进入
-- 组件: 输入框(可输入/只读不可输入) / 下拉框(不可输入/可输入) / 复选框 / 开关 / 单选组 / 滑块 / 数字框
-- 事件: 输入框 -> input/input_submit/input_blur; 其余控件改值 -> change
--       (ev.id / ev.value / ev.index / ev.checked)
vals = vals or { name = "", ro = "只读文本（不可输入）", sort = "按名称", kw = "*.mp4",
                 onlydir = false, auto = true, mode = "视频", size = 60, num = 10 }
msg = msg or ""

local ROW = 42
local CTL_X = 200   -- 标签列宽 (大字号下「下拉框（不可输入）」也放得下)

local function render(view, draw)
  local w, h = view.width, view.height
  -- 宽度自适应: 控件列宽按 view.width 算; 单列排布 + draw.content 矮窗自动出滚动条
  local ctlW = math.max(160, math.min(300, w - CTL_X - 28))
  local y = 74
  local sumY = y + 9 * ROW + 6
  local contentH = sumY + 132 + 44
  draw.content(contentH)
  draw.rect(0, 0, w, contentH, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "表单组件示例 · 输入 / 下拉 / 复选 / 开关 / 单选 / 滑块 / 数字框", { size = "dim", color = "text" })
    if hw >= 520 then
      draw.header.text(hw - 14, hy, "改控件值实时刷新下方汇总", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end
  draw.text(24, 18, "常用表单组件", { size = "row", color = "text" })
  draw.text(24, 46, "@图表:组件.lua · 输入框 / 下拉框 / 复选 / 开关 / 单选 / 滑块 / 数字框", { size = "dim", color = "textDim" })

  draw.text(24, y + 8, "输入框（可输入）", { size = "dim", color = "textDim" })
  draw.input{ id = "name", x = CTL_X, y = y, w = ctlW, h = 30, value = vals.name, placeholder = "输入文字..." }
  y = y + ROW

  draw.text(24, y + 8, "输入框（只读）", { size = "dim", color = "textDim" })
  draw.input{ id = "ro", x = CTL_X, y = y, w = ctlW, h = 30, value = vals.ro, readonly = true }
  y = y + ROW

  draw.text(24, y + 8, "下拉框（不可输入）", { size = "dim", color = "textDim" })
  draw.select{ id = "sort", x = CTL_X, y = y, w = ctlW, h = 30,
               value = vals.sort, options = { "按名称", "按大小", "按时间" } }
  y = y + ROW

  draw.text(24, y + 8, "下拉框（可输入）", { size = "dim", color = "textDim" })
  draw.select{ id = "kw", x = CTL_X, y = y, w = ctlW, h = 30,
               value = vals.kw, options = { "*.mp4", "*.jpg", "*.lnk" }, editable = true }
  y = y + ROW

  draw.text(24, y + 5, "复选框", { size = "dim", color = "textDim" })
  draw.checkbox{ id = "onlydir", x = CTL_X, y = y + 3, w = ctlW, h = 24,
                 label = "只看文件夹", value = vals.onlydir and "1" or "0" }
  y = y + ROW

  draw.text(24, y + 7, "开关", { size = "dim", color = "textDim" })
  draw.toggle{ id = "auto", x = CTL_X, y = y + 4, w = 46, h = 22, value = vals.auto and "1" or "0" }
  draw.text(CTL_X + 58, y + 8, "自动搜索", { size = "dim", color = "textDim" })
  y = y + ROW

  draw.text(24, y + 8, "数字框", { size = "dim", color = "textDim" })
  draw.spin{ id = "num", x = CTL_X, y = y, w = 140, h = 30,
             value = tostring(vals.num), min = 0, max = 999, step = 1, decimals = 0 }
  y = y + ROW

  local sliderW = math.max(120, math.min(260, w - CTL_X - 96))
  draw.text(24, y + 8, "滑块", { size = "dim", color = "textDim" })
  draw.slider{ id = "size", x = CTL_X, y = y + 3, w = sliderW, h = 24,
               value = tostring(vals.size), min = 0, max = 100, step = 5 }
  draw.text(CTL_X + sliderW + 14, y + 8, tostring(vals.size), { size = "dim", color = "text" })
  y = y + ROW

  draw.text(24, y + 7, "单选组（横排）", { size = "dim", color = "textDim" })
  draw.radio{ id = "mode", x = CTL_X, y = y + 2, w = math.min(380, w - CTL_X - 24), h = 26,
              options = { "全部", "视频", "图片" }, value = vals.mode, horizontal = true }

  -- 当前值汇总
  draw.rect(24, sumY, math.max(120, w - 48), 132, { color = "panel2", radius = 8 })
  draw.text(40, sumY + 10, "当前值", { size = "dim", color = "textDim" })
  draw.text(40, sumY + 36, "name = " .. (vals.name ~= "" and vals.name or "(空)"), { size = "dim", color = "text" })
  draw.text(40, sumY + 58, "sort = " .. vals.sort .. "    kw = " .. vals.kw, { size = "dim", color = "text" })
  draw.text(40, sumY + 80, "onlydir = " .. tostring(vals.onlydir) .. "    auto = " .. tostring(vals.auto), { size = "dim", color = "text" })
  draw.text(40, sumY + 102, "mode = " .. vals.mode .. "    size = " .. vals.size .. "    num = " .. vals.num, { size = "dim", color = "text" })
  draw.text(24, sumY + 140, msg ~= "" and msg or "改任意控件值 → on_event{type=\"change\"} 实时刷新上方汇总", { size = "dim", color = "textDim" })
end

function on_search(files, view, draw)
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "input" and ev.id == "name" then
    vals.name = ev.value
    render(view, draw)
    return
  end
  if ev.type == "input_submit" and ev.id == "name" then
    vals.name = ev.value
    msg = "提交输入：" .. ev.value
    render(view, draw)
    return
  end
  if ev.type == "change" then
    if ev.id == "sort" then vals.sort = ev.value
    elseif ev.id == "kw" then vals.kw = ev.value
    elseif ev.id == "onlydir" then vals.onlydir = ev.checked
    elseif ev.id == "auto" then vals.auto = ev.checked
    elseif ev.id == "mode" then vals.mode = ev.value
    elseif ev.id == "size" then vals.size = tonumber(ev.value) or vals.size
    elseif ev.id == "num" then vals.num = tonumber(ev.value) or vals.num
    end
    msg = "change: " .. ev.id .. " = " .. tostring(ev.value)
    render(view, draw)
    return
  end
end
