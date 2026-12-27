-- API 参考手册：@图表:API参考.lua
-- 插件内置 Lua API 交互速查页（与 1.6.4 版本绑定一致；点上方分类按钮切换主题，滚轮翻页）

api_cat = api_cat or "入门与视图"
api_hover = api_hover or 0

local CATS = { "入门与视图", "files 数据", "draw 绘图", "皮肤与主题", "表单控件", "on_event 事件", "fmt 工具", "search 与选中", "系统交互", "脚本设置" }

-- 每行: { "签名或标题", "说明 / 示例", 颜色(可选) }
local DOCS = {
  ["入门与视图"] = {
    { "脚本入口（三选一）", "" },
    { "function on_search(files, view, draw) ... end", "搜索完成时自动调用（每窗口常驻 VM，全局变量跨搜索保留）" },
    { "function on_event(ev, view, draw) ... end", "鼠标 / 键盘 / 控件改值 / 滚动 / 缩放时调用；不定义则忽略交互" },
    { "直接在顶层写 Lua（不定义 on_search）", "一次性脚本：每轮搜索自动重跑顶层，顶层可直接 draw.rect(...) 画图", "ok" },
    { "@图表:文件名.lua", "搜索框输入胶囊回车进入整块自绘页；文件放在 plugins/lua-chart/data/scripts/" },
    { "view 表字段（单位 DIP）", "" },
    { "view.width / view.height", "整块自绘画布宽高（列表整块区域，含右侧/底部滚动条带；窗口缩放自动重排）" },
    { "view.rowWidth / view.rowHeight", "单行画布的宽与高（用于 draw.row）" },
    { "view.headerWidth / view.headerHeight", "顶部原列头表头带尺寸（draw.header.* 用）" },
    { "view.scrollY", "整块自绘页当前滚动偏移（double）；普通整页内容坐标 y 已含偏移，draw.viewport 下自行配合视口坐标画可见区" },
    { "draw.header.* 顶部表头带", "" },
    { "draw.header.rect / line / polyline / circle / pie / text", "画在原列表列头位置，1:1 DIP；只绘制不收鼠标事件（圆角/右对齐均支持）" },
    { "view.previewOpen / previewWidth / previewHeight", "预览面板是否打开及内容区尺寸（面板标题栏下方 body，DIP）；未打开时宽度为 0" },
    { "draw.preview.* 预览面板内容区", "与 draw.* 同一套图元（rect/line/polyline/circle/pie/text/input/icon/select/checkbox/radio/toggle/slider/spin）；画布 = 面板内容区，坐标从内容区左上角起 1:1 DIP。只要本轮输出了任意 draw.preview.* 指令就接管内容区并跳过原生预览；一条都不画则保持原生预览。面板未打开/被 preview-panel 插件接管时不显示。接管期间画布内的悬停/点击/双击/右键/滚轮以 on_event 的 ev.scope=\"preview\" 回传（坐标同画布，标题栏/分隔条仍归宿主）；侧栏只绘制不收原始指针事件（控件浮层照常可用）。所有插件共用同一公共能力" },
    { "view.sidebarOpen / sidebarWidth / sidebarHeight", "侧栏是否展开及尺寸（DIP）；收起时宽度为 0" },
    { "draw.sidebar.* 侧栏内容区", "图元同 draw.preview.*；画布 = 侧栏整条，坐标从侧栏左上角起 1:1 DIP。输出任意指令即接管侧栏整块，否则保持原生侧栏；只绘制不收原始指针事件（控件浮层照常可用）" },
    { "安全与限制", "" },
    { "沙箱 / 超时 / 内存", "只开 base/table/string/math/utf8；默认单轮超时 5000ms（插件设置可调 100~60000）；内存上限 128MB" },
    { "不可用时脚本怎么处理", "io / os / load / require / dofile 被禁用；写文件、读文件请改用其它宿主插件接口" },
  },
  ["files 数据"] = {
    { "结果集访问（行号一律 0 起）", "" },
    { "n = files.count()", "当前结果集总行数（全库空搜索可达数百万，注意超时）" },
    { "f = files.get(i[, fields])", "取第 i 行；超界返回 nil。fields 可选如 \"id,ext,size\"，只取所需列明显更快", "ok" },
    { "files.each(function(f) ... end[, fields])", "遍历全部行；回调里的 f 表会复用（不要把它存进列表，要存自己拷贝）" },
    { "f 表字段（13 个）", "id, index(行号), name, path, folder, ext, size, mtime, ctime, atime, attr, rating, isdir" },
    { "时间字段单位", "mtime/ctime/atime 为 13 位 Unix 毫秒；attr 为文件属性位掩码；isdir 为布尔" },
    { "原生批量扫描（全量首选）", "" },
    { "b = files.batch(start[, count=16384[, fields=\"id,isdir,size\"]])", "返回 { n, start, total, <字段>=1基数组 }；单批 1~65536 行，行数 >=2048 走引擎多线程并行取数", "ok" },
    { "files.batch 示例", "for s=0,files.count()-1,16384 do local b=files.batch(s,16384,\"size,isdir,mtime\"); if b.n==0 then break end; ... end" },
    { "files.progress(label)", "可选：只自定义进度卡标题。任意脚本运行超约 120ms 会自动显示进度卡（无需脚本配合）：有处理进度时显示已处理/总数与百分比，纯计算脚本显示已等待时间与运行中光条；files.progress 不改也不会弱化等待提示" },
    { "原生全量聚合（1.2 新增，不采样）", "" },
    { "s = files.summary()", "C++ 原生全量扫描当前结果集：返回 total/files/dirs/sum、exts={{k,n,size}}、ratings[10]、sizes 八档 {{name,n,size,top={{id,idx,size}}}}、dirsTop、big=Top10；idx 为 0 起行号，用 files.get(idx,\"name\") 取名称", "ok" },
    { "g = files.folders()", "C++ 原生全量按目录聚合：返回 dirs(全量目录数)、shown(实际返回 120 组)、groups={{folder,count,size,top={{id,name,size,mtime}}}}，每组只带占用最大 Top10 文件，避免 Lua 爆内存", "ok" },
    { "t = files.tree()", "结果集全量目录层级树（不采样；走宿主公开 API result.dirTree，与所有原生插件同一实现）：返回 total/files/sum/dirs、tree={kind=\"dir\",name,folder,size,count,restSize,restCount,children}；结果 <=400 行时每目录完整保留全部直属文件；预算外小项精确并入 restSize/restCount，每层 children+rest 等于节点总值；原生插件可直接调 result.dirTree 或 include 插件/公共/xjs_result_tree.h", "ok" },
    { "files.fullResult()", "当前结果集是否就是整个索引（未加筛选条件；在 on_search 开始时判定并缓存，不随同步中的实时计数漂移）。全索引结果下每条同步变化必在结果里，脚本可缓存 files.tree() 的可见树并按 data 事件的 ev.changes 原地增减（只算变化路径，不再全量重扫）；带筛选的查询不要这么优化，回退 files.tree() 重建", "ok" },
    { "c = files.dirChildren(folder[, offset, limit])", "展开某目录的全部直属子项（走宿主公开 API result.dirChildren，与所有原生插件同一实现）：返回 total/files/sum/count/dirs/offset/hasMore/items={{kind=\"dir\",name,folder,size,count} 或 {kind=\"file\",id,name,size,mtime}}，按占用降序；用于把 files.tree() 里折叠的“其余”变成真实可点击条目", "ok" },
    { "v = files.version()", "宿主统一数据变更中心的当前版本 {epoch, revision}（任意线程可调）：epoch 变化代表整代重置（清库/重建/盘移除），revision 每次 settle 后的数据变化递增", "ok" },
    { "r = files.changesSince(epoch, revision[, max])", "拉取从该游标之后的数据变化（最多 max 条，默认 200，上限 1000）：返回 {epoch, from, revision, full, hasMore, changes=[{rev,type=\"create|delete|modify|rename|reset\",reason,path,oldPath,isDir,subtree,id,deletedCount,deletedIds,deletedIdsTruncated,sizeBefore,sizeAfter}]}；full=true 表示 epoch 变化/日志溢出/无法连续补齐，应按当前数据整体重建", "ok" },
    { "files.watch(pathOrPaths)", "声明本脚本关心的变化范围：单个目录/文件路径、路径表、\"*\" 或省略=全部（每次 on_search 开始默认全部；通常搜索完成后按当前结果根目录缩到最小范围）。宿主只在该范围内发生变化时才推送 data 事件并合并节流；因此无关目录的文件同步不会触发本脚本刷新", "ok" },
    { "自绘页动态刷新配方", "on_search 完成后调用 files.watch(当前根目录) 缩小订阅域并记下 files.version()；on_event 收到 ev.type=\"data\" 时，files.fullResult()==true 的脚本可缓存 files.tree() 的可见树并按 ev.changes 原地增减（只算变化路径，全量溢出/整代重置等挂起，等同步静默约 2.5 秒后再 files.tree() 对账一次（持续风暴最长约 12 秒兜底），挂起期间不叠增量，不要每次同步都全量重扫）；带筛选的查询回退重建。窗口隐藏/最小化期间宿主不跑脚本，恢复可见后自动补一次；不想依赖推送也可用 files.changesSince 补拉" },
    { "选中并预览文件", "" },
    { "files.select(fileId[, op])", "像鼠标点选列表行一样选中并刷新预览面板；op 默认 \"替换\"" },
    { "files.select({id1, id2, ...}, \"追加\")", "支持一次传 ID 数组批量选中；op 支持 \"替换\"/\"追加\"/\"移除\"（或 replace/add/remove）", "ok" },
    { "ids = files.selected([maxIds])", "读宿主当前选中文件 ID 数组（原生选中集是唯一事实源，和右侧预览/状态栏完全同步）", "ok" },
    { "set = files.selectedSet([maxIds])", "同上但返回 {[id]=true}，渲染高亮时直接 set[f.id] 判断", "ok" },
    { "m = files.matches(fileId)", "引擎本轮命中关键词：{name={...}, folder={...}, alias={...}}；把 m.name / m.folder 传给 draw.text 的 style.highlight 即与原生列表同色高亮命中子串", "ok" },
    { "ok = files.open(fileId) / files.reveal(fileId)", "像原生双击一样打开文件/打开所在路径（reveal 定位到文件夹并选中）", "ok" },
    { "ok = files.menu(fileId[, x, y])", "像原生右键一样弹出完整文件菜单（打开/打开方式/复制路径/属性等，含原生 shell 菜单）；x,y 省略用当前事件坐标；右键未选中项会先单选它、已选中项保留多选", "ok" },
    { "自绘页交互配方", "render 读 files.selectedSet() 画高亮；click 用 files.select(id)（ev.ctrl 时 \"追加\"/\"移除\"，空白处用 files.select(files.selected(), \"移除\")）；dblclick 调 files.open(id)；right_click 调 files.menu(f.id, ev.x, ev.y) 后重绘", "ok" },
  },
  ["draw 绘图"] = {
    { "基础图形（x/y/w/h 均为 DIP）", "" },
    { "draw.rect(x, y, w, h, style)", "矩形；style.radius 圆角，style.fill=false 时按 width 描边" },
    { "draw.line(x1, y1, x2, y2, style)", "线段（stroke 颜色用 style.color，线宽 style.width）" },
    { "draw.polyline({x1,y1,x2,y2,...}, style)", "折线；style.closed=true 闭合首尾点（画雷达图/多边形轮廓）", "ok" },
    { "draw.circle(cx, cy, r, style)", "圆；style.fill=false 画空心圆" },
    { "draw.pie(cx, cy, r, startDeg, sweepDeg, style)", "扇形；角度制逆时针（叠背景色小圆可画环形图）" },
    { "draw.text(x, y, text, style)", "文字；style.size=\"tiny|dim|row\"，style.align=\"left|center|right\"（x 为对齐锚点，y 为行顶）" },
    { "draw.text 命中关键词高亮", "style.highlight = \"666\" 或 {\"666\", ...}：命中子串用皮肤 hl 高亮色绘制（大小写不敏感、最长不重叠、整串单趟排版不拆基线）；通常传 files.matches(f.id).name / .folder", "ok" },
    { "draw.icon(fileId, x, y, size)", "绘制该文件的真实系统图标（引擎取图标缓存，PNG 解码平滑缩放）；size 自动归一到 16/32/48/64 档，异步加载完成后自动刷新", "ok" },
    { "局部裁剪（1.1 新增）", "" },
    { "draw.clip(x, y, w, h) ... draw.unclip()", "把后续绘制限制在矩形内（嵌套最多 32 层；漏写 unclip 本轮结束自动补齐）", "ok" },
    { "长页面滚动", "" },
    { "draw.content(contentHeight)", "声明内容总高 >0 开启整页 1:1 坐标 + 滚动条；声明后 on_event 重画省略它会自动沿用上值，传 0 切回缩放", "ok" },
    { "draw.viewport(contentHeight)", "视口虚拟长页（百万行实时虚表）：宿主出滚动条但不平移坐标，脚本按 view.scrollY 只画视口内可见行（坐标 = 视口本地）；内容高支持到 10 亿 DIP，坐标保持小数值避免 float 精度丢失", "ok" },
    { "draw.fixed([on])", "仅 draw.viewport 视口页可用（默认 true）：切到固定层，之后整块 draw.* 画在不随滚动预平移的覆盖层上，盖住滚动内容；放顶部页签 / 吸顶列头 / 底部工具条，等待新帧滚动时不位移、不露底、不闪烁。传 false 切回内容层", "ok" },
    { "实时虚表示例", "on_search 里只记 total=files.count()；render 里 local sy=view.scrollY，只对可见索引调用 files.get(i, \"id,name,folder,size,mtime,isdir,ext\")，点行再 files.select(f.id)", "ok" },
    { "style 表通用字段", "" },
    { "color / alpha / width / radius / fill", "color 支持语义色(accent, accent2, text, textDim, textFaint, panel, panel2, border, borderStrong, ok, err, warn, hl, driveTrack, bg1, bg2, accentSoft, zebra) 或 \"#RRGGBB\"/\"#AARRGGBB\"" },
    { "行内嵌图 draw.row(fileId)", "r = draw.row(f.id); r:rect(...) / r:text(...) / r:icon(x,y,size) 画在该行矩形内（行级不支持控件与 clip；r:icon 使用该行绑定的 fileId）" },
  },
  ["皮肤与主题"] = {
    { "让自绘界面跟随换肤（1.6.3 新增）", "" },
    { "语义色名（首选）", "style.color 写 accent/panel/text/border 等，宿主按当前皮肤每帧解析，换肤立即生效", "ok" },
    { "theme 全局表 · 表面与文字", "bg1 / bg2 / panel / panel2 / border / borderStrong / text / textDim / textFaint / snippet", "ok" },
    { "theme 全局表 · 强调与状态", "accent / accent2 / accentSoft / ok / okSoft / err / errSoft / warn / hl / hlBg", "ok" },
    { "theme 全局表 · 其他", "rowHover / timeBadge / menuBg / driveTrack / zebra" },
    { "颜色字符串格式", "不透明色为 #RRGGBB；带透明度（accentSoft/hlBg/zebra）为 #AARRGGBB", "ok" },
    { "theme.dark", "当前皮肤是否深色（按 bg1 明度判断），用于调整填充透明度与阴影", "ok" },
    { "换肤时自动通知", "收到 ev.type=\"skin\"：像 resize 一样用缓存重绘，不要重新全量扫描" },
    { "示例：配色随皮肤", "local a = theme.dark and 0.30 or 0.16; draw.rect(x, y, w, h, { color = \"accent\", alpha = a })", "ok" },
  },
  ["表单控件"] = {
    { "输入框（宿主真实输入控件，带 IME）", "" },
    { "draw.input{ id, x, y, w, h, value?, placeholder?, readonly?, frameless? }", "value 省略时保留用户输入（不打扰输入），显式传 value 在非焦点时同步" },
    { "下拉框 / 复选 / 开关 / 单选 / 滑块 / 数字框", "" },
    { "draw.select{ id, x, y, w, h, options={...}, value?, editable? }", "editable=true 变可输入下拉框" },
    { "draw.checkbox{ id, ..., label=, value= } / draw.toggle{ ... }", "value 传 true/false 或 \"1\"/\"0\"" },
    { "draw.radio{ id, ..., options={...}, value=, horizontal=true }", "单选组；horizontal=true 横排" },
    { "draw.slider{ id, ..., min=, max=, step=, value= }", "滑块；options 由 min/max/step 自动生成" },
    { "draw.spin{ id, ..., min=, max=, step=, decimals=, value= }", "数字框；decimals 指定小数位" },
    { "控件通用 flags", "readonly(只读) / frameless(无边框) / disabled(禁用灰显) / horizontal(横排)" },
    { "注意：声明式语义", "本帧没有再次声明的控件/输入框会被宿主自动隐藏；所以 on_event 里要调用统一的 render 重画控件" },
  },
  ["on_event 事件"] = {
    { "on_event(ev, view, draw)", "在 VM 线程执行；返回新指令替换当轮视图（出错时保留上一帧并在底部显示错误横幅）" },
    { "ev.type 取值", "enter / leave / move / down / up / click / dblclick / right_down / right_up / right_click / wheel / timer（ui.after 定时事件，ev.id=预约时传入的 id）/ data（宿主数据变化）" },
    { "输入与控件事件类型", "input(输入中) / input_submit(回车提交) / input_blur(失焦) / change(下拉/勾选/滑块等改值)" },
    { "滚动与缩放/换肤事件类型", "scroll（BLOCK 页滚动）/ resize（窗口尺寸变化）/ skin（皮肤切换）：优先发给 on_event，脚本应像 scroll 一样用已缓存的数据按新 view 重绘（不要在里面重新调用 files.tree/summary 等全量扫描）；resize 只有 on_event 未产生任何绘制时插件才回退重跑 on_search" },
    { "数据变化事件类型", "data：只在宿主收到文件同步/重建/盘移除变化、且命中本脚本 files.watch 声明的范围时推送（短时间窗合并、最小节流；插件自动翻页合并多批变化，避免被单页条数截断成 full；无关变化不推送；窗口隐藏/最小化时挂起，恢复可见后补一次）。字段：ev.epoch, ev.revision, ev.from, ev.full, ev.hasMore, ev.reason(\"sync\"|\"reset\"), ev.changes（同 files.changesSince 的变更项）。ev.full==true 或 epoch 变化 = 变更已无法连续补齐，需以 files.tree() 对齐当前数据；同步风暴期间不要立刻重建，先挂起，等静默后再重建一次", "ok" },
    { "ev 坐标与范围字段", "scope(\"block\"|\"preview\"|\"row\"), x, y（内容/预览画布坐标）, row（行号）, fileId, button(0左/1右/2中), wheel" },
    { "控件/输入附带字段", "id（控件或输入框 id）, value（文本）, index（选项下标）, checked（布尔）, scrollY, contentH" },
    { "按键修饰符（1.1 新增）", "ev.shift / ev.ctrl / ev.alt / ev.meta 为布尔值（也可读 ev.mods 位掩码：1/2/4/8）", "ok" },
    { "典型写法", "if ev.type==\"click\" and ev.scope==\"block\" then ... render(view, draw) end" },
  },
  ["fmt 工具"] = {
    { "文件大小 / 时间格式化", "" },
    { "fmt.size(bytes)", "1024 → \"1.0 KB\"（支持到 PB）" },
    { "fmt.time(ms[, format])", "本地时区格式化；默认 \"%Y-%m-%d %H:%M\"，可传 os.date 风格如 \"%Y-%m\"、\"%Y-%m-%d %H:%M:%S\"" },
    { "时间与计时（1.1 新增）", "" },
    { "fmt.now()", "当前 Unix 毫秒（13 位），与 f.mtime 同尺度，算\"最近 7 天\"：local t0 = fmt.now() - 7*86400000" },
    { "fmt.timeOffset()", "本地时区相对 UTC 的毫秒偏移（替代硬编码 UTC+8 常数 28800000）" },
    { "fmt.clock()", "单调时钟秒数（高精度），用于测统计代码耗时：local t0=fmt.clock() ... local cost=fmt.clock()-t0" },
    { "数字与百分比（1.1 新增）", "" },
    { "fmt.num(n[, decimals=0])", "千分位格式化：fmt.num(1234567) → \"1,234,567\"；fmt.num(1234.56, 1) → \"1,234.6\"" },
    { "fmt.pct(part, total[, decimals=1])", "百分比字符串：fmt.pct(382, 1000) → \"38.2%\"；total<=0 返回 \"0%\"" },
    { "文本宽度与截断（1.1 新增）", "" },
    { "fmt.width(s)", "估算像素宽（ASCII 7px、中文等非 ASCII 13px）" },
    { "fmt.clip(s, maxPx)", "UTF-8 安全按像素宽截断并加省略号，防长文件名/路径挤压右侧数值" },
  },
  ["search 与选中"] = {
    { "search.run(chain[, execute=true])", "替换整条搜索链并执行搜索（自动保留当前 @图表: 胶囊，除非 chain 自带 @图表:）" },
    { "search.set(chain[, execute=false])", "默认只把条件填进搜索框不立即执行（传 true 或直接用 search.run 立即搜）" },
    { "search.folders(path | {path1, path2})", "把目录并入搜索链的 @路径: 胶囊并立即整链重搜（与原生右键“搜索此文件夹”同一条路）：已有路径胶囊自动并入同一颗，其它条件保留，不会叠出两颗互相 AND 的路径条件", "ok" },
    { "切换另一个图表页", "search.run(\"@图表:大小分布.lua\") —— 自带 @图表 胶囊时会替换当前页脚本，不会叠加两颗", "ok" },
    { "files.select 与选中联动", "点击自绘页条目调 files.select(fileId) 触发预览；悬停/选中高亮一律读 files.selectedSet()；双击 files.open(id)；右键 files.menu(id, ev.x, ev.y) 弹原生文件菜单" },
    { "权限说明", "search.run / files.select / files.selected / files.selectedSet / files.open / files.reveal / files.menu 内部自动切回 UI 线程（单次超时 3s；已在执行中的调用会等完，原生菜单模态期间也不会悬垂）；频繁 move 里不要反复调 search.run" },
  },
  ["系统交互"] = {
    { "界面反馈与系统操作（1.6.2 新增）", "" },
    { "ok = ui.copyText(text)", "把任意文本写入系统剪贴板（复制路径、复制文件名等）；返回是否成功", "ok" },
    { "ok = ui.revealPath(path)", "在系统文件管理器里定位任意磁盘路径（文件夹 / 文件均可，不要求它已在当前结果集中）；返回是否成功", "ok" },
    { "ok = ui.after(ms[, id])", "安排一个定时事件：到点后以 ev.type=\"timer\"、ev.id=id 调 on_event（ms 1~60000，适合闪烁/延时刷新；页面退出或重新搜索后旧定时器自动失效，单次最多排 64 个）", "ok" },
    { "示例：复制路径 / 定位目录", "if ui.copyText(f.path) then ... end；ui.revealPath(f.folder)", "ok" },
    { "权限说明", "ui.* / search.folders 与 search.run 一样内部自动切回 UI 线程（单次超时 3s）；频繁 move 里不要反复调用" },
  },
  ["脚本设置"] = {
    { "脚本用户设置页（1.6.1 新增）", "" },
    { "settings = { {key=\"行高\", type=\"slider\", label=\"行高\", desc=\"…\", default=30, min=24, max=56, step=2}, ... }", "在脚本顶层声明全局 settings 表，插件详情页就会自动生成「脚本设置 · 脚本名」页面，用户改完即保存", "ok" },
    { "type 可选值", "text 文本 / textarea 多行 / number 整数 / slider 滑条 / switch 开关 / select 下拉 / segment 分段；select 与 segment 用 options={{label=\"标签\", value=\"值\"}, ...}" },
    { "config.键（全局表）", "每次执行脚本前（含顶层加载、on_search、on_event）插件自动把用户设置压入全局 config 表：开关为 true/false，整数与滑条为 number，其余为 string", "ok" },
    { "同名全局变量", "key 是合法 Lua 标识符且不与内置名冲突（如 rowHeight、zebra）时，同时直接压入同名全局变量，脚本可写 local h = rowHeight" },
    { "示例", "settings={{key=\"zebra\",type=\"switch\",label=\"隔行底色\",default=true}}；用 if config.zebra ~= false then ... end 或 if zebra then ... end 读取" },
    { "查看内置示例", "打开「@图表:文件表格.lua」，在插件详情页的「脚本设置 · 文件表格.lua」里调行高 / 隔行底色，再搜一次即可看到变化" },
  },
}

local CAT_COLOR = { accent = "accent", ok = "ok", err = "err", warn = "warn" }

local function findCatIdx()
  for i, c in ipairs(CATS) do if c == api_cat then return i end end
  api_cat = CATS[1]
  return 1
end

local function render(view, draw)
  local w = view.width
  draw.rect(0, -2000, w, 12000, { color = "bg1" })
  local hh = view.headerHeight or 0
  if hh > 0 then
    local hw = view.headerWidth or w
    local hy = math.max(2, math.floor((hh - 18) / 2))
    draw.header.text(14, hy, "Lua 图表插件 · API 速查手册（1.6.3）", { size = "dim", color = "text" })
    if hw >= 460 then
      draw.header.text(hw - 14, hy, "顶部按钮切换分类 · 滚轮向下翻阅", { size = "dim", color = "textDim", align = "right" })
    end
    draw.header.line(0, hh - 0.5, hw, hh - 0.5, { color = "border", width = 1 })
  end

  draw.text(20, 12, "API 参考手册", { size = "row", color = "text" })
  draw.text(140, 15, "搜索框输入 @图表:脚本名.lua 使用 · 脚本目录 plugins/lua-chart/data/scripts/",
            { size = "dim", color = "textDim" })

  local y = 40
  local x = 20
  local chipH = 28
  local cx = 20
  for i, name in ipairs(CATS) do
    local cw = fmt.width(name) + 26
    if cx + cw > w - 20 and cx > 20 then cx = 20; y = y + chipH + 8 end
    local active = (i == findCatIdx())
    draw.rect(cx, y, cw, chipH, { color = active and "accent" or "panel2", radius = 7 })
    draw.text(cx + cw / 2, y + 6, name, { size = "dim",
      color = active and "bg1" or (api_hover == i and "text" or "textDim"), align = "center" })
    cx = cx + cw + 8
  end

  local listTop = y + chipH + 16
  local rows = DOCS[api_cat] or {}
  local curY = listTop
  for _, item in ipairs(rows) do
    local sig, desc = item[1], item[2]
    local col = item[3] == "ok" and "ok" or "text"
    if desc == "" then
      curY = curY + 10
      draw.text(20, curY, sig, { size = "row", color = "accent" })
      curY = curY + 28
      draw.line(20, curY, w - 24, curY, { color = "border", width = 1 })
      curY = curY + 10
    else
      draw.rect(20, curY, w - 44, 58, { color = "panel", radius = 6 })
      draw.text(30, curY + 6, fmt.clip(sig, w - 72), { size = "dim", color = col })
      draw.text(30, curY + 30, fmt.clip(desc, w - 72), { size = "tiny", color = "textDim" })
      curY = curY + 66
    end
  end
  draw.content(curY + 24)
end

function on_search(files, view, draw)
  render(view, draw)
end

function on_event(ev, view, draw)
  if ev.type == "click" and ev.scope == "block" then
    -- 按与 render 相同的按钮几何判定命中
    local w = view.width
    local y, chipH, cx = 40, 28, 20
    for i, name in ipairs(CATS) do
      local cw = fmt.width(name) + 26
      if cx + cw > w - 20 and cx > 20 then cx = 20; y = y + chipH + 8 end
      if ev.x >= cx and ev.x <= cx + cw and ev.y >= y and ev.y <= y + chipH then
        api_cat = name
        render(view, draw)
        return
      end
      cx = cx + cw + 8
    end
  elseif ev.type == "move" and ev.scope == "block" then
    local hov = 0
    local w = view.width
    local y, chipH, cx = 40, 28, 20
    for i, name in ipairs(CATS) do
      local cw = fmt.width(name) + 26
      if cx + cw > w - 20 and cx > 20 then cx = 20; y = y + chipH + 8 end
      if ev.x >= cx and ev.x <= cx + cw and ev.y >= y and ev.y <= y + chipH then hov = i end
      cx = cx + cw + 8
    end
    if hov ~= api_hover then
      api_hover = hov
      render(view, draw)
    end
  end
end
