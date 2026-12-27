/*
 * api_mcp.cpp — Model Context Protocol 服务端 + 两份"给 AI 看的说明"的生成器
 * ============================================================================
 * 为什么要有这一层: 接口给谁用决定了它该长成什么样。脚本要 curl 一行一条 (REST), 而 AI 客户端
 * (Claude Desktop / Cursor / VS Code / Qoder / 各类 agent) 说的是 MCP —— 一份标准 JSON-RPC,
 * 客户端自己拉 tools/list 就知道有哪些工具、参数怎么填, 不用人肉抄提示词。
 *
 * 一条 JSON-RPC 请求进来, 三种版本口径都要接得住:
 *   2024-11-05 … 2025-11-25: initialize 握手 → notifications/initialized → 各方法;
 *                            服务端**不发** Mcp-Session-Id = 无状态 (规范允许), 每条 POST 自带上下文。
 *   2026-07-28: 会话与握手撤掉, 版本写在请求的 _meta 与 MCP-Protocol-Version 头里, 新增 server/discover;
 *               每个 result 对象都要补 resultType/ttlMs/cacheScope (Stamp2026 统一盖戳) —— 新客户端
 *               (实测 ZCode) 对缺 resultType 的 tools/call、resources/read 结果直接判 InvalidResult 拒收,
 *               不只 tools/list 一处。
 * 两个版本族的方法名与形状 (tools/list、tools/call、resources/…) 是一样的, 差别只在握手与那几个
 * 缓存字段, 所以这里按"请求里报的版本"决定回不回那几项, 老客户端不会撞上看不见的字段。
 *
 * tools/call 直接打到 api_ops.cpp 的同一张表 (RunOp), 参数先经 NormalizeKeys 折算 (对外主键英文,
 *   中文键原样也收): 闸门、参数拼错点名、宿主 API 缺失点名 —— 与 REST 一条不差, **不做第二份实现**。
 * 成功回包 = structuredContent (真 JSON 对象) + 同一份的 text 内容块 (老客户端 fallback);
 *   截图折成原生 image 内容块, base64 不再塞文本。工具的 标题/分组/端点 挂在 tools/list 的 title 与 _meta。
 *
 * 无会话隔离: 不发 Mcp-Session-Id, 多个客户端共用同一份界面状态, 谁后写谁赢 —— 按**单客户端串行**用。
 * 无服务端推送: GET /mcp = 405, 所以不声明 logging、不推 notifications/progress。
 *   给客户端的「取消之前的搜索」= set_search 把 text 设为空串 (清空整链并按空词重搜), 这条写进
 *   instructions 与 doc/api; 协议层的 notifications/cancelled 仍由 CancelScope + QueryCancel* 兜着。
 *
 * "AI 可以获取说明"落在两处, 同一份生成器:
 *   · MCP 资源 resources/read → snailsearch://doc/{api,syntax,sql,lua} 与 state/live
 *   · REST GET /api?format=md 与 GET /doc?篇=…
 * 引擎的 SQL/Lua 规范不在本文件里抄一份 —— xjs_Query_GetPrompt 现取 (事实源在引擎)。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "xjs_mcp_platform.h"          /* 必须先于引擎头 (与本插件其他编译单元同一前导顺序) */
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <mutex>

#include "xunjieso.h"
#include "api_common.h"

/* 引擎文本 API 回的是内部缓冲: 当场拷走 (与 api_ops.cpp 同一纪律, 各 TU 自己一份小助手) */
static std::string EngOr(const char* s, const char* fallback)
{
    const std::string v = s ? std::string(s) : std::string();
    return v.empty() ? std::string(fallback) : v;
}

static std::string B(bool v) { return v ? "true" : "false"; }

/* ==================== 回包键名: 在 MCP 边界统一折算成英文 ====================
 * 为什么在边界折算, 而不是改每个 handler: REST 与 GET /api 目录从 1.x 起就是中文键, 老脚本不能破;
 * 而 MCP 客户端不该为程序化消费维护两套命名 (2.2.0 复测: search_files 回包英文四件套 + 中文六件套)。
 * handler 继续只产中文主键, tools/call 出去前在**这一处**把整棵 JSON 的键递归折算; REST 一字节不动。
 * 表覆盖: 插件三个 TU 的回包键 + 宿主扩展 API 回包键 + 引擎 SQL 表格/搜索设置的键; 英文名两两不同,
 * 换名不会把两个字段并成一个。**新增中文回包键必须在这里登记** —— 未登记的会记插件日志
 * (每个键只报一次)并原样留在回包里: 既不静默改名, 也不丢数据。值一律不动。 */
static const struct { const char* cn; const char* en; } kKeyMap[] = {
    { "ID已失效跳过", "skipped_invalid_ids" },
    { "SQL排序", "sql_order_by" },
    { "USN会话", "usn_session" },
    { "USN编号", "usn_number" },
    { "下一步", "next_step" },
    { "下标", "subscript" },
    { "且", "and_op" },
    { "主窗", "is_main" },
    { "主键", "primary_key" },
    { "从", "from" },
    { "代码", "code" },
    { "令牌", "token" },
    { "任务栏图标", "tray_icon" },
    { "作者", "author" },
    { "侧栏宽度", "sidebar_width" },
    { "侧栏", "sidebar" },
    { "搜索框", "search_box" },
    { "状态栏", "statusbar" },
    { "列表", "list" },
    { "侧栏项", "sidebar_items" },
    { "侧栏标题", "sidebar_heads" },
    { "标题栏按钮", "title_buttons" },
    { "客户区偏移", "client_offset" },
    { "客户区屏幕", "client_origin" },   /* window.state: 客户区原点全局屏幕坐标 (虚拟鼠标换算) */
    { "屏幕矩形", "screen_rect" },
    { "亚行偏移", "subrow_offset" },
    { "行区", "row_area" },
    { "区域", "area" },
    { "行高", "row_height" },
    { "表头", "header" },
    { "首行", "first_row" },
    { "编辑中", "editing_index" },
    { "宽", "width" },
    { "高", "height" },
    { "折叠", "folded" },
    { "胶囊", "chips" },
    { "组标识", "group_id" },
    { "组标题", "group_title" },
    { "项标识", "item_key" },
    { "项标题", "item_title" },
    { "插件标识", "plugin_id" },
    { "矩形", "rect" },
    { "关闭矩形", "close_rect" },
    { "菜单矩形", "menu_rect" },
    { "选中", "selected" },
    { "修改时间", "mtime" },
    { "值", "value" },
    { "值清单", "values" },
    { "偏移", "offset" },
    { "做了", "performed" },
    { "允许操作的目录", "allowed_dirs" },
    { "全局", "global" },
    { "全局设置", "global_settings" },
    { "关键词偏移", "keyword_offset" },
    { "关键词长度", "keyword_length" },
    { "内存", "memory" },
    { "内存字节", "memory_bytes" },
    { "内容", "content" },
    { "写操作", "write_action" },
    { "出错位置", "error_offset" },
    { "分类", "filter" },
    { "分类统计", "category_stats" },
    { "分组", "groups" },
    { "分组数", "group_count" },
    { "列", "columns" },
    { "创建时间", "ctime" },
    { "删搜索词首尾空", "trim_query" },
    { "别名", "alias" },
    { "到", "to" },
    { "剪切", "cut" },
    { "动作", "action_kind" },
    { "匹配全角", "match_fullwidth" },
    { "匹配关键词", "matched_keywords" },
    { "区分大小写", "case_sensitive" },
    { "升序", "ascending" },
    { "协议", "protocol" },
    { "单次条数上限", "limit_max" },
    { "单次返回条数上限", "max_limit" },
    { "危险动作确认", "confirm_dangerous" },
    { "参数", "params" },
    { "参数键名", "param_keys" },
    { "双击Ctrl目标", "double_ctrl_target" },
    { "取到", "fetched" },
    { "变化类型", "change_type" },
    { "可排序列", "sortable_columns" },
    { "可见", "visible" },
    { "可选字段", "optional_fields" },
    { "名称", "name" },
    { "启用", "enabled" },
    { "命令", "command" },
    { "回复", "reply" },
    { "回执", "receipt" },
    { "图标32_png_base64", "icon32_png_base64" },
    { "增删", "chip_op" },
    { "失焦行为", "deactivate_behavior" },
    { "字段", "fields" },
    { "字段开关", "field_switches" },
    { "字段数量", "column_count" },
    { "字段未开启", "disabled_fields" },
    { "字段不认识", "unknown_fields" },
    { "字节", "bytes" },
    { "存在", "exists" },
    { "宽度", "width" },
    { "屏幕像素", "screen_rect" },
    { "已加载", "loaded" },
    { "已开启字段", "enabled_fields" },
    { "已执行", "executed" },
    { "已写", "written_keys" },          /* 2026-11-11: set_plugin_config 回执 */
    { "需重启生效", "needs_restart" },   /* 2026-11-11: plugin_enable 回执 (DLL 比加载时新) */
    { "建目录", "mkdir" },
    { "引擎状态", "engine_state" },
    { "当前条件", "current_query" },
    { "待取图标", "pending_icons" },
    { "待同步条数", "pending_sync" },
    { "徽标", "badge" },
    { "总数量", "total_rows" },
    { "成员数量", "member_count" },
    { "或", "or_op" },
    { "截图落盘", "allow_screenshot_save" },
    { "打开", "open" },
    { "详情插件", "detail_plugin" },     /* 2026-11-11: market_window state 回执 */
    { "扫描进度", "scan_progress" },
    { "拼音完整匹配", "pinyin_full_match" },
    { "简繁互搜", "simptrad" },
    { "英文混合缩写", "engabbrev" },
    { "同音别字容错", "homophone" },
    { "后缀", "suffix" },
    { "排序", "sort" },
    { "排序列", "sort_column" },
    { "排序升序", "sort_ascending" },
    { "排序字段", "sort_field" },
    { "排序来源", "sort_source" },
    { "排除目录", "excluded_dirs" },
    { "插件", "plugins" },
    { "搜索模式", "search_mode" },
    { "搜索设置", "search_settings" },
    { "搜索词", "query_text" },
    { "搜索词为空时显示所有文件", "show_all_when_empty" },
    { "操作", "action" },
    { "操作数", "action_count" },
    { "支持全拼", "allow_full_pinyin" },
    { "支持星号", "allow_asterisk" },
    { "支持问号", "allow_question_mark" },
    { "支持首拼", "allow_initials" },
    { "改磁盘", "allow_disk_write" },
    { "改磁盘类", "disk_write_ops" },
    { "数据库版本", "db_version" },
    { "文件", "file" },
    { "文件ID", "file_id" },
    { "文件名", "file_name" },
    { "文件大小", "file_size" },
    { "文件夹", "folder_name" },
    { "文件属性", "file_attrs" },
    { "文件总数", "total_files" },
    { "文件总数含目录", "total_files_including_dirs" },
    { "文件数", "file_count" },
    { "文件评分", "file_rating" },
    { "文字", "text" },
    { "文本", "text_body" },
    { "方向", "order" },
    { "时间显示方式", "time_format" },
    { "是否目录", "is_dir" },
    { "显示侧栏", "show_sidebar" },
    { "控制按钮", "ctrl_style" },
    { "显示控制按钮", "show_controls" },
    { "显示状态栏", "show_statusbar" },
    { "显示筛选框", "show_filterbar" },
    { "最大值", "max" },
    { "最大化", "maximized" },
    { "最小值", "min" },
    { "最小化", "minimized" },
    { "服务", "service" },
    { "未命中", "unmatched" },
    { "条件", "q" },
    { "条数", "limit" },
    { "条目", "rows" },
    { "来源", "source" },
    { "查询", "query" },
    { "查询链", "query_chain" },
    { "标识", "id" },
    { "标题", "title" },
    { "档", "dim" },
    { "档案槽", "profile_slot" },
    { "模式", "modes" },
    { "模板", "template" },
    { "正在扫描", "scanning" },
    { "正在搜索", "searching" },
    { "正在空闲", "idle" },
    { "正在加载", "loading" },
    { "正在保存", "saving" },
    { "状态名", "state_name" },
    { "同步运行", "sync_running" },
    { "同步监控盘", "sync_monitored_drives" },
    { "盘变化监听", "drive_watch" },
    { "引擎版本", "engine_version" },
    { "加载保存性能", "perf_load_save" },
    { "遍历性能", "perf_scan" },
    { "同步性能", "perf_sync" },
    { "每窗设置", "window_settings" },
    { "求和", "sum" },
    { "焦点行", "focus_row" },
    { "片段", "snippet" },
    { "片段截断", "snippet_truncated" },
    { "版本", "version" },
    { "现在的值", "current_value" },
    { "用法", "usage" },
    { "界面操作", "allow_ui_ops" },
    { "界面操作类", "ui_ops" },
    { "皮肤", "skin" },
    { "盘符", "drives" },
    { "盘类型", "drive_type" },
    { "目录", "folders" },
    { "目录数", "dir_count" },
    { "目标", "target" },
    { "看这里", "see" },
    { "示例", "example" },
    { "窗口", "windows" },
    { "窗口已开", "window_open" },
    { "窗口名称", "window_name" },
    { "窗口操作", "window_action" },
    { "窗口矩形", "window_rect" },
    { "端口", "port" },
    { "端点", "endpoint" },
    { "筛选分类", "filter_categories" },
    { "简介", "summary" },
    { "篇", "doc" },
    { "类型", "type" },
    { "索引", "index" },
    { "结果形态", "result_shape" },
    { "结果数", "result_count" },
    { "结果行数", "result_rows" },
    { "绘制引擎", "render_engine" },
    { "统计", "stats" },
    { "统计列清单", "lua_stat_columns" },
    { "置顶", "always_on_top" },
    { "聚合", "is_aggregate" },
    { "聚合值", "aggregate_values" },
    { "聚合行数", "aggregate_rows" },
    { "自描述", "self_description" },
    { "范围", "scope" },
    { "蜗牛快搜", "snailsearch" },
    { "行", "row" },
    { "行号", "row_index" },
    { "表格", "table" },
    { "要改磁盘开关", "requires_disk_write" },
    { "要界面操作开关", "requires_ui_ops" },
    { "视图", "view" },
    { "计数", "count" },
    { "设置", "settings" },
    { "访问时间", "atime" },
    { "语义", "semantics" },
    { "语言", "language" },
    { "说明", "note" },
    { "滚动", "scroll" },
    { "最大滚动", "max_scroll" },
    { "直达详情", "detail_plugin" },
    { "起始", "start_row" },
    { "路径", "path" },
    { "载荷", "payload" },
    { "还有更多", "has_more" },
    { "选中数", "selected_count" },
    { "选中集", "selection" },
    { "递归", "recursive" },
    { "递归子目录", "recursive_subdirs" },
    { "链", "ms" },
    { "错误", "error" },                 /* 2026-11-11: plugin_enable / configSet 回执 (原因文本) */
    { "错误键", "error_key" },           /* 2026-11-11: set_plugin_config 整批拒绝时点名 */
    { "错误信息", "error_message" },
    { "错误类型", "error_type" },
    { "配置", "config" },                /* 2026-11-11: get_plugin_config 回执 */
    { "原因", "reason" },                /* 2026-11-11: configSet 校验/落盘失败原因 */
    { "键整数", "key_int" },
    { "键文本", "key_text" },
    { "问", "question" },
    { "闸门", "gates" },
    { "限制", "row_limit" },
    { "页", "page" },
    { "页名", "page_names" },
    { "托盘", "in_tray" },               /* get_window_state: 窗口是否在托盘 */
    { "筛选框位置", "filter_bar_position" }, /* get_window_state: 筛选框停靠 */
    { "一句话错误", "one_line_error" },   /* get_window_state: 一句话解析错误 */
    { "一句话错误种类", "one_line_error_kind" },
    { "页面缩放", "page_zoom" },
    { "项", "entries" },
    { "预览", "preview" },
    { "预览宽度", "preview_width" },
    { "默认选中", "default_selection" },
    { "鼠标打开", "mouse_open" },
    { "数据位置", "data_in" },
    /* GIF 录屏 (record_gif_start / record_gif_stop) 的回执键, 照同一条折算通道 */
    { "会话成立", "session_started" },
    { "目标窗", "target_window" },
    { "画质", "quality" },
    { "输出宽", "output_width" },
    { "帧率", "fps" },
    { "最大秒数", "max_seconds" },
    { "保存路径", "save_path" },
    { "钳位说明", "clamp_notes" },
    { "秒数钳位", "max_seconds_clamped" },
    { "结束方式", "end_reason" },
    { "自动结束", "auto_ended" },
    { "实际时长", "duration_seconds" },
    { "采集帧数", "captured_frames" },
    { "去重跳过数", "dedup_skipped" },
    { "跳帧数", "skipped_frames" },
    { "跳帧原因", "skip_reason" },
    { "实际写入帧数", "written_frames" },
    { "GIF录屏落盘", "allow_gif_save" },
    { "最大录制秒数", "max_record_seconds" },
    /* ui_menu / window.layout 的菜单探针与操作回包（2026-12-27） */
    { "菜单", "menu" },
    { "面板", "panel" },
    { "不激活", "no_activate" },
    { "活动", "active_window" },
    { "根宽", "root_width" },
    { "视口高", "viewport_height" },
    { "过滤", "menu_filter" },
    { "开", "filter_on" },
    { "词", "filter_text" },
    { "可见行", "visible_rows" },
    { "全部行", "all_rows" },
    { "快捷键", "shortcut" },
    { "禁用", "disabled" },
    { "分隔", "separator" },
    { "标题行", "header_row" },
    { "子菜单", "has_submenu" },
    { "子项数量", "submenu_count" },
    { "悬停", "hovered" },
    { "可点", "clickable" },
    { "行内按钮", "row_buttons" },
    { "编辑", "edit_button" },
    { "删除", "delete_button" },
    { "删除待确认", "delete_confirming" },
    { "子菜单项", "submenu_items" },
    { "子打开", "submenu_open" },
    { "子父", "submenu_parent" },
    { "子面板", "submenu_panel" },
    { "子悬停", "submenu_hovered" },
    { "子滚动", "submenu_scroll" },
    { "子最大滚动", "submenu_max_scroll" },
    { "子项", "submenu_entries" },
    { "下级", "deeper" },
    { "按钮", "button" },
    { "已关闭", "closed" },
    { "已点击", "clicked" },
    { "已展开", "expanded" },
    { "确认中", "confirming" },
    /* virtual_mouse 状态/快照回包（2026-12-27） */
    { "开启", "on" },
    { "移动中", "moving" },
    { "点击中", "clicking" },
    { "剩余毫秒", "remaining_ms" },
    { "时长毫秒", "duration_ms" },
    { "曲线", "curve" },
    { "起点", "from_point" },
    { "终点", "to_point" },
    { "控制点", "control_points" },
    { "缩放比例", "scale" },
    { "等待毫秒", "wait_ms" },
    { "物理矩形", "physical_rect" },
    { "逻辑矩形", "logical_rect" },
    { "格式", "format" },
    { "像素", "pixels_base64" },
};

static const std::map<std::string, std::string>& KeyEnMap()
{
    static const std::map<std::string, std::string> m = [] {
        std::map<std::string, std::string> x;
        for (const auto& e : kKeyMap) x[e.cn] = e.en;
        return x;
    }();
    return m;
}

static void WarnUnknownKey(const std::string& k)
{
    static std::mutex mx;
    static std::set<std::string> seen;
    std::lock_guard<std::mutex> lk(mx);
    if (seen.insert(k).second)
        DlLog(2, "MCP 回包有未登记的中文键, 请在 kKeyMap 补英文名: " + k);
}

static bool HasNonAscii(const std::string& s)
{
    for (unsigned char c : s) if (c >= 0x80) return true;
    return false;
}

/* 只换 `"键":` 里的键记号, 其它字节一个不动。
 * 为什么不"解析成 picojson 再序列化": 它把数字一律存成 double, FILETIME / USN 编号 / 大文件尺寸
 * 这类 int64 会被折掉低位, 键序还会被 std::map 重排 —— 与「绝不编数」和"回包形状稳定"都冲突。
 * 这里按 JSON 词法扫: 一个带引号的记号只有后面 (可隔空白) 跟冒号才算键, 所以字符串**值**里
 * 出现同名的中文词不会被误改; 引号内的转义按 JSON 规则跳过。 */
static std::string McpEnglishKeys(const std::string& json)
{
    std::string out;
    out.reserve(json.size());
    const auto& m = KeyEnMap();
    size_t i = 0;
    while (i < json.size()) {
        if (json[i] == '"') {
            size_t j = i + 1;
            bool esc = false;
            while (j < json.size()) {
                if (esc) { esc = false; ++j; continue; }
                if (json[j] == '\\') { esc = true; ++j; continue; }
                if (json[j] == '"') break;
                ++j;
            }
            if (j < json.size()) {
                size_t k = j + 1;
                while (k < json.size() && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' || json[k] == '\n')) ++k;
                if (k < json.size() && json[k] == ':') {
                    const std::string key = json.substr(i + 1, j - i - 1);
                    std::string nk;
                    if (HasNonAscii(key)) {
                        auto it = m.find(key);
                        if (it != m.end()) nk = it->second;
                        else WarnUnknownKey(key);
                    }
                    /* 没换名的 (英文键、或表里没登记的中文键) 连引号一起原样搬过去:
                       键里若带 \uXXXX 之类转义, 重新 JStr 会把反斜杠再转义一次 = 悄悄改了键名。 */
                    out += nk.empty() ? json.substr(i, j - i + 1) : JStr(nk);
                    i = j + 1;
                    continue;
                }
            }
        }
        out += json[i++];
    }
    return out;
}

/* 分类表与可排序列挂在结果对象上: 临时建一个问完就毁 (这两张表不需要先跑查询) */
static bool DocEnumerate(std::string* filters, std::string* sorts)
{
    if (!g_engine) return false;
    xjs_result* r = xjs_result_Create(g_engine);
    if (!r) return false;                       /* 扫描/加载中建不出来 = 这次说明里少这两段 */
    *filters = EngOr(xjs_result_GetAllFilter(r), "[]");
    *sorts = EngOr(xjs_result_GetAllSortFieldArray(r), "[]");
    xjs_result_Destroy(r);
    return true;
}

/* ==================== JSON-RPC 骨架 ==================== */
static const char* const kOldVersions[] = { "2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25" };
static const char* const kNewVersion = "2026-07-28";

static std::string RpcIdOf(const picojson::value& idv)
{
    if (idv.is<picojson::null>()) return "null";
    if (idv.is<double>()) {
        char b[40];
#ifdef _MSC_VER
        sprintf_s(b, sizeof(b), "%lld", (long long)idv.get<double>());
#else
        std::snprintf(b, sizeof(b), "%lld", (long long)idv.get<double>());
#endif
        return b;
    }
    if (idv.is<std::string>()) return JStr(idv.get<std::string>());
    return "null";
}

static std::string RpcResult(const std::string& idJson, const std::string& resultJson)
{
    return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":" + resultJson + "}";
}

static std::string RpcError(const std::string& idJson, int code, const std::string& msg)
{
    return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"error\":{\"code\":" + std::to_string(code) +
           ",\"message\":" + JStr(msg) + "}}";
}

/* 请求里报的版本: 头 > _meta > initialize.params > 缺省 (按老口径回, 最保守) */
static bool VersionSupported(const std::string& v)
{
    if (v == kNewVersion) return true;
    for (auto s : kOldVersions) if (v == s) return true;
    return false;
}

static std::string SupportedVersionsJson()
{
    std::string j = "[\"" + std::string(kNewVersion) + "\"";
    for (auto v : kOldVersions) j += ",\"" + std::string(v) + "\"";
    return j + "]";
}

/* 只有确实认识的那一版才按新口径盖戳。旧写法 compare(0,4,"2026")>=0 会把 "2099-01-01" 也当新版,
   等于给一个不存在的协议发缓存字段 —— 认版本靠白名单精确比对, 不靠年份前缀猜。 */
static bool IsNewStyle(const std::string& v) { return v == kNewVersion; }

/* 2026-07-28 口径统一盖戳: 每个 result 对象自带 resultType=complete (缺了 = 新客户端整包拒收,
 * 不只 tools/list —— tools/call、resources/read 同罪, 实测 ZCode 报 "missing required resultType")。
 * 缓存两件套随 tools/list 的既有形状 (ttlMs=0 = 这份结果别缓存, cacheScope=private)。
 * 老版本族一字节不动 (老桥接口径"缺 resultType 即 complete"), 只有 IsNewStyle(want) 为真才补。
 * 只处理闭合的 JSON 对象 (尾字符必是 '}'): 空对象 {} 补完是 {"resultType":…}, 非空对象先补逗号。 */
static std::string Stamp2026(const std::string& want, const std::string& j)
{
    if (!IsNewStyle(want)) return j;
    if (j.empty() || j.back() != '}') return j;   /* 不是闭合对象就不动 (分发层到不了这种形状) */
    std::string out = j.substr(0, j.size() - 1);
    if (!out.empty() && out.back() != '{') out += ',';
    out += "\"resultType\":\"complete\",\"ttlMs\":0,\"cacheScope\":\"private\"}";
    return out;
}

/* ==================== tools/list 与 tools/call ==================== */
static std::string ToolAnnotations(const OpDef& op)
{
    /* MCP 工具注解: 让客户端自己分清"只读 / 会改东西 / 会打开外部程序", 决定是否弹确认 */
    const bool danger = (op.flags & OP_DANGER) != 0;
    const bool write = (op.flags & OP_WRITE) != 0;
    std::string j = "\"annotations\":{\"title\":" + JStr(op.title) +
                    ",\"readOnlyHint\":" + B(!write) +
                    ",\"destructiveHint\":" + B(danger) +
                    ",\"idempotentHint\":" + B(!write) +
                    ",\"openWorldHint\":" + B(!strcmp(op.name, "open_item") || !strcmp(op.name, "run_url")) + "}";
    return j;
}

/* MCP 的 inputSchema 只列英文主键: 有些函数调用通道要求参数名匹配 ^[a-zA-Z_][a-zA-Z0-9_]*$,
   中文键会被整包拒收, 模型也更常把 q/limit/window 映射对。中文键仍是合法别名 (NormalizeKeys 收),
   所以每条 description 尾巴点明它。REST 目录与文档保持中文主键不动 —— 那边没有字符集限制, 且既有
   脚本不能破。折算表只有 kAliasTable 一份, 这里不抄第二份。 */
static std::string McpSchemaJson(const char* schema)
{
    picojson::value v;
    if (!picojson::parse(v, schema).empty() || !v.is<picojson::object>()) return schema;
    picojson::object o = v.get<picojson::object>();
    auto pi = o.find("properties");
    if (pi != o.end() && pi->second.is<picojson::object>()) {
        picojson::object props;
        for (const auto& kv : pi->second.get<picojson::object>()) {
            const std::string en = CanonEnKey(kv.first.c_str());
            picojson::value d = kv.second;
            if (en != kv.first && d.is<picojson::object>()) {
                picojson::object po = d.get<picojson::object>();
                std::string desc;
                auto di = po.find("description");
                if (di != po.end() && di->second.is<std::string>()) desc = di->second.get<std::string>();
                if (!desc.empty()) desc += " ";
                desc += "（亦收中文键「" + kv.first + "」）";
                po["description"] = picojson::value(desc);
                d = picojson::value(po);
            }
            props[en] = d;
        }
        o["properties"] = picojson::value(props);
    }
    auto ri = o.find("required");
    if (ri != o.end() && ri->second.is<picojson::array>()) {
        picojson::array req;
        for (const auto& e : ri->second.get<picojson::array>())
            req.push_back(e.is<std::string>() ? picojson::value(CanonEnKey(e.get<std::string>().c_str())) : e);
        o["required"] = picojson::value(req);
    }
    return picojson::value(o).serialize();
}

static std::string ToolsListJson()
{
    std::string j = "{\"tools\":[";
    for (int i = 0; i < kOpsCount; i++) {
        const OpDef& op = kOps[i];
        if (i) j += ",";
        /* 工具之间有重叠 (set_search / modes_manage apply / run_url 都能改搜索), 但合并就是破坏性改名。
           改为: 顶层 title 给客户端显示, _meta.分组 让它按七组归类, 语义差写进各自 description 互相指路。 */
        j += "{\"name\":" + JStr(op.name) + ",\"title\":" + JStr(op.title) +
             ",\"description\":" + JStr(op.title + std::string(" — ") + op.desc) +
             ",\"inputSchema\":" + McpSchemaJson(op.schema);
        /* 只有写了真结构的那几条才声明 outputSchema (与 structuredContent 成对)。
           没写的宁可缺字段, 也不挂一张空壳让客户端以为能校验 —— 与不虚标 logging 同一条纪律。 */
        if (op.outputSchema && *op.outputSchema) j += std::string(",\"outputSchema\":") + op.outputSchema;
        j += "," + ToolAnnotations(op) +
             ",\"_meta\":{\"端点\":" + JStr(op.path) + ",\"分组\":" + JStr(op.group) + "}}";
    }
    j += "]}";
    return j;
}

/* 工具执行的回包。成功: 同一份 JSON 既进 structuredContent (客户端不必再解析一遍转义串) 也留一份
   text (不认结构化内容的老客户端照样读得到); 截图的 base64 从两处都摘掉, 折成原生 image 内容块 ——
   一张 96KB 的 PNG 塞进文本就是 12 万字符 ≈ 3 万 token, 而客户端还看不见那张图。
   失败: isError + 人话原因 (闸门拒绝也算, 模型要看见缺哪条开关)。 */
static std::string ToolCallResult(int status, const std::string& body, const std::string& err)
{
    if (status >= 400)
        return "{\"content\":[{\"type\":\"text\",\"text\":" + JStr(err.empty() ? std::string("失败") : err) +
               "}],\"isError\":true}";
    picojson::value v;
    const bool obj = !body.empty() && picojson::parse(v, body).empty() && v.is<picojson::object>();
    std::string img;
    std::string raw = body.empty() ? std::string("{}") : body;
    if (obj) {
        picojson::object o = v.get<picojson::object>();
        auto si = o.find("shot");
        if (si != o.end() && si->second.is<picojson::object>()) {
            picojson::object so = si->second.get<picojson::object>();
            auto bi = so.find("base64");
            if (bi != so.end() && bi->second.is<std::string>()) {
                img = bi->second.get<std::string>();
                so.erase(bi);
                so["说明"] = picojson::value(std::string("PNG 已作为 image 内容块随本结果给出, 不在文本里"));
                o["shot"] = picojson::value(so);
                raw = picojson::value(o).serialize();   /* 只有摘了图才需要重排, 其余原样透传 */
            }
        }
    }
    /* 回包键名统一英文: 只在这一处折算, structuredContent 与 text 共用同一份结果。
       REST 走的是 RunOp 的原始 out, 不经过这里, 中文键一字节不动。 */
    /* 回包即使因尾字节/个别客户端序列化差异没通过 JSON 解析，只要形状像对象/数组也做词法折算：
       否则整包中文键会漏到 MCP 客户端（macOS 实测过 valid JSON 却解析失败的那条路径）。 */
    const bool jsonish = !raw.empty() && (raw.front() == '{' || raw.front() == '[');
    const std::string payload = (obj || jsonish) ? McpEnglishKeys(raw) : raw;
    std::string j = "{\"content\":[{\"type\":\"text\",\"text\":" + JStr(payload) + "}";
    if (!img.empty()) j += ",{\"type\":\"image\",\"data\":" + JStr(img) + ",\"mimeType\":\"image/png\"}";
    j += "]";
    if (obj) j += ",\"structuredContent\":" + payload;
    return j + "}";
}

static std::string RunTool(const OpDef& op, const picojson::object& args, int* status)
{
    Args a;
    a.o = NormalizeKeys(&op, args, false);   /* MCP 没有路由参数, 英文主键全折算成 handler 读的中文键 */
    std::string out, err;
    const int st = RunOp(&op, a, &out, &err);
    *status = st;
    return ToolCallResult(st, out, err);
}

/* ==================== 资源: 让 AI 能自己取说明 ==================== */
struct ResDef { const char* uri; const char* name; const char* mime; const char* desc; bool sized; };
static const ResDef kResources[] = {
    { "snailsearch://doc/api", "MCP 服务说明", "text/markdown",
      "这个 MCP 服务能干什么: 全部操作、参数、闸门开关与 curl 示例 (与 tools/list 同一张表生成)。全文很长, "
      "加 ?section=<小节标题或序号> 只读一节, ?section=toc 取小节目录", true },
    { "snailsearch://doc/api/toc", "接口说明小节目录", "text/markdown",
      "接口说明的小节清单 (标题 + 序号 + 字节数), 用来挑 ?section= 的值 —— 比一次读全文省上下文", true },
    { "snailsearch://doc/syntax", "检索语法与当前可用字段", "text/markdown",
      "怎么写查询: 通配符/正则/SQL/Lua 的可用字段、筛选分类、排序列、搜索设置 —— 全部现采自本机索引", true },
    { "snailsearch://doc/sql", "SQL 搜索指南", "text/markdown",
      "引擎内置的 SQL 能力参考 (语法支持/表结构/示例), 由引擎现给, 不是抄写本", true },
    { "snailsearch://doc/lua", "Lua 提示词合集", "text/markdown",
      "引擎内置的 Lua 过滤(-3)与执行(-4)两套脚本规范合集, 写脚本前取一次即可", true },
    { "snailsearch://doc/filter", "文件分类词典", "application/json",
      "当前生效的文件分类词典 (扩展名→分类, 与 @分类: 和 search_files 的 filter 参数同一份事实源)", true },
    { "snailsearch://state/live", "当前实况", "application/json",
      "索引规模/引擎状态/所有窗口与它们的搜索词、结果数、选中集 (一次调用看全)", false },
};
static const int kResCount = (int)(sizeof(kResources) / sizeof(kResources[0]));

static std::string LiveStateJson()
{
    Args a;
    std::string stats, wins, e;
    const OpDef* opS = FindOp("get_stats");
    const OpDef* opW = FindOp("list_windows");
    int st = 500;
    if (opS) st = RunOp(opS, a, &stats, &e);
    if (opW && st == 200) RunOp(opW, a, &wins, &e);
    std::string j = "{\"索引\":" + (stats.empty() ? std::string("{}") : stats);
    if (!wins.empty()) j += ",\"窗口\":" + wins;
    j += ",\"闸门\":{\"界面操作\":" + B(g_opsAllow) + ",\"改磁盘\":" + B(g_diskAllow) +
         ",\"截图落盘\":" + B(g_shotSaveAllow) + ",\"GIF录屏落盘\":" + B(g_gifSaveAllow) +
         ",\"危险动作确认\":" + B(g_confirmWrites) +
         ",\"最大录制秒数\":" + std::to_string(g_gifMaxSec) + "}}";
    return j;
}

/* ---- 长文档按 "## " 小节切 (MCP ?section= 与 REST &section= 共用) ---- */
static char AsciiLower(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }
static std::string AsciiLowerStr(std::string s)
{
    for (auto& c : s) c = AsciiLower(c);
    return s;
}

std::string McpDocSection(const std::string& full, const std::string& section, std::string* err)
{
    if (section.empty()) return full;
    struct Sec { std::string title; size_t begin; size_t end; };
    std::vector<Sec> secs;
    size_t pos = 0;
    while (pos < full.size()) {
        size_t e = full.find('\n', pos);
        if (e == std::string::npos) e = full.size();
        const std::string line = full.substr(pos, e - pos);
        if (line.size() >= 3 && line[0] == '#' && line[1] == '#' && line[2] == ' ') {
            if (!secs.empty()) secs.back().end = pos;
            Sec s;
            s.title = line.substr(3);
            while (!s.title.empty() && (s.title.back() == '\r' || s.title.back() == ' ')) s.title.pop_back();
            s.begin = pos;
            s.end = full.size();
            secs.push_back(s);
        }
        pos = e + 1;
    }
    if (secs.empty()) {
        if (err) *err = "这份说明没有 ## 小节, 不能按 section 取; 不给 section 就读全文";
        return "";
    }
    const std::string key = AsciiLowerStr(section);
    if (key == "toc") {
        std::string m = "# 说明小节目录\n\n用 `?section=<序号>` 或 `?section=<标题>` 只读一节。\n\n";
        for (size_t i = 0; i < secs.size(); i++)
            m += std::to_string(i + 1) + ". " + secs[i].title + " (" +
                 std::to_string((long long)(secs[i].end - secs[i].begin)) + " 字节)\n";
        return m;
    }
    int idx = -1;
    bool numeric = !key.empty();
    for (char c : key) if (c < '0' || c > '9') { numeric = false; break; }
    if (numeric) {
        long v = 0;
        for (char c : key) { v = v * 10 + (c - '0'); if (v > 100000) { v = 100000; break; } }
        idx = (int)v - 1;
        if (idx < 0 || idx >= (int)secs.size()) idx = -1;
    } else {
        for (size_t i = 0; i < secs.size(); i++)
            if (AsciiLowerStr(secs[i].title) == key) { idx = (int)i; break; }
        if (idx < 0)
            for (size_t i = 0; i < secs.size(); i++)
                if (AsciiLowerStr(secs[i].title).find(key) != std::string::npos) { idx = (int)i; break; }
    }
    if (idx < 0) {
        if (err) {
            *err = "没有这个小节: " + section + " (可用: ";
            for (size_t i = 0; i < secs.size(); i++) {
                if (i) *err += ", ";
                *err += std::to_string(i + 1) + "=" + secs[i].title;
            }
            *err += ")";
        }
        return "";
    }
    return full.substr(secs[idx].begin, secs[idx].end - secs[idx].begin);
}

/* URI 上的 ?section= 摘出来, 剩下的才是资源基址。URL 百分号编码走 UrlDecode (标题里有空格也认)。 */
static std::string SplitUri(const std::string& uri, std::string* section)
{
    section->clear();
    const size_t q = uri.find('?');
    if (q == std::string::npos) return uri;
    const std::string query = uri.substr(q + 1);
    size_t p = 0;
    while (p < query.size()) {
        size_t amp = query.find('&', p);
        if (amp == std::string::npos) amp = query.size();
        const std::string one = query.substr(p, amp - p);
        const size_t eq = one.find('=');
        if (eq != std::string::npos && one.substr(0, eq) == "section")
            *section = UrlDecode(one.substr(eq + 1));
        p = amp + 1;
    }
    return uri.substr(0, q);
}

static std::string ResourceText(const std::string& uri, std::string* mime)
{
    if (uri == "snailsearch://doc/api") { *mime = "text/markdown"; return McpApiDocMarkdown(); }
    if (uri == "snailsearch://doc/api/toc") {
        *mime = "text/markdown";
        return McpDocSection(McpApiDocMarkdown(), "toc", nullptr);
    }
    if (uri == "snailsearch://doc/syntax") { *mime = "text/markdown"; return McpSyntaxDoc(); }
    if (uri == "snailsearch://doc/sql") { *mime = "text/markdown"; const char* t = xjs_Query_GetPrompt(3); return t ? t : ""; }
    if (uri == "snailsearch://doc/lua") { *mime = "text/markdown"; const char* t = xjs_Query_GetPrompt(2); return t ? t : ""; }
    if (uri == "snailsearch://doc/filter") { *mime = "application/json"; return EngOr(xjs_filter_GetFilterJSON(g_engine), "{}"); }
    if (uri == "snailsearch://state/live") { *mime = "application/json"; return LiveStateJson(); }
    return "";
}

static std::string ResourcesListJson()
{
    std::string j = "{\"resources\":[";
    for (int i = 0; i < kResCount; i++) {
        const ResDef& r = kResources[i];
        if (i) j += ",";
        j += "{\"uri\":" + JStr(r.uri) + ",\"name\":" + JStr(r.name) + ",\"mimeType\":" + JStr(r.mime) +
             ",\"description\":" + JStr(r.desc);
        /* size = 真生成一遍量出来的 UTF-8 字节数。旧版拿 desc 的长度充数 (报 118, 实际两万多),
           客户端按它决定要不要读 = 被骗。state/live 每次现采、大小随窗口数变, 索性不报 size ——
           报一个立刻过期的数比不报更坏。 */
        if (r.sized) {
            std::string mime;
            j += ",\"size\":" + std::to_string((long long)ResourceText(r.uri, &mime).size());
        }
        j += "}";
    }
    j += "]}";
    return j;
}

/* ==================== 握手/发现 ==================== */
static std::string ServerInfoJson()
{
    return "{\"name\":\"snail-quick-search-mcp-service\",\"title\":\"蜗牛快搜 MCP 服务\",\"version\":" +
           JStr(XJS_MCP_VERSION) + "}";
}

static std::string CapabilitiesJson()
{
    /* 不声明 logging: 本服务没有服务端推送通道 (GET /mcp = 405, 一条 notifications/message 也发不出),
       声明了却永远不发 = 客户端白等一个不存在的能力。日志走宿主插件日志。 */
    return "{\"tools\":{\"listChanged\":false},\"resources\":{\"subscribe\":false,\"listChanged\":false}}";
}

/* initialize 每次都把这段塞进客户端的系统提示, 所以它有硬预算: **≤200 字**。
   长版指导 (逐工具语义、坑位、curl 示例) 全在资源 snailsearch://doc/api 里, 这里只留"下一步去哪"
   与几条最容易踩的语义差 (整链替换 vs 单颗胶囊; 临时范围用 @路径 胶囊 vs 改用户设置)。 */
static std::string InstructionsText()
{
    return "蜗牛快搜本机索引与界面接口。回包英文键，中文参数亦收。先读 snailsearch://doc/api/toc，再按 ?section= 取一节。"
           "set_search 缺省整链替换，text 空串=取消搜索（含慢查询）；toggle_chip 只改一颗胶囊。"
           "临时范围用 @路径:，别动用户设置。gates 自查五道闸；动界面前 get_window_state；录屏到点收尾；单客户端串行。";
}

static std::string InitializeResult(const std::string& want)
{
    /* 协商不是回声: 客户端报的版本认识就照它回; 不认识 (未来串/拼错/空) 一律回服务端自己最新那版,
       由客户端决定接不接受 —— 规范口径。旧写法原样回 "2099-01-01" = 宣称支持一个不存在的协议。 */
    const std::string ver = want.empty() ? std::string("2025-06-18")
                          : VersionSupported(want) ? want : std::string(kNewVersion);
    std::string j = "{\"protocolVersion\":" + JStr(ver) + ",\"capabilities\":" + CapabilitiesJson() +
                    ",\"serverInfo\":" + ServerInfoJson() + ",\"instructions\":" + JStr(InstructionsText());
    if (IsNewStyle(ver)) j += ",\"supportedVersions\":" + SupportedVersionsJson();
    j += "}";
    return j;
}

static std::string DiscoverResult()
{
    return "{\"resultType\":\"complete\",\"ttlMs\":0,\"cacheScope\":\"private\""
           ",\"_meta\":{\"io.modelcontextprotocol/serverInfo\":" + ServerInfoJson() + "}" +
           ",\"supportedVersions\":" + SupportedVersionsJson() + ",\"capabilities\":" + CapabilitiesJson() +
           ",\"instructions\":" + JStr(InstructionsText()) + "}";
}

/* ==================== 分发 ==================== */
/* 一条 tools/call 在跑期间把 requestId 登记进取消表: 客户端超时后发 notifications/cancelled,
   RunQuery 的轮询看见标志就 CancelSearch —— 不登记的话引擎那条查询还在跑, 下一次调用还得排队等它。
   RAII: 正常返回也好中途 return 也好, 表里都不留指向已析构栈对象的指针。
   进度不推 (无服务端推送通道), 所以这里只做取消, 不发 notifications/progress。 */
struct CancelScope {
    std::string id;
    std::atomic<bool> flag{false};
    explicit CancelScope(const std::string& i) : id(i) { QueryCancelBegin(id, &flag); }
    ~CancelScope() { QueryCancelEnd(id); }
};

static void HandleOne(const picojson::object& req, const std::string& protoHeader,
                      std::string* resp, int* httpStatus, bool* isNotification)
{
    *resp = std::string();
    *httpStatus = 200;
    *isNotification = false;
    auto at = [&req](const char* k) -> const picojson::value* {
        auto it = req.find(k);
        return it == req.end() ? nullptr : &it->second;
    };
    std::string method;
    if (const picojson::value* v = at("method"); v && v->is<std::string>()) method = v->get<std::string>();
    const picojson::value* idv = at("id");
    const std::string idJson = idv ? RpcIdOf(*idv) : std::string();
    /* 版本: 头优先, 再看请求自己的 _meta (2026 口径), 最后按 initialize.params 里的报值 */
    std::string want = protoHeader;
    const picojson::value* pm = at("params");
    if (want.empty() && pm && pm->is<picojson::object>()) {
        const picojson::object& po = pm->get<picojson::object>();
        auto mi = po.find("_meta");
        if (mi != po.end() && mi->second.is<picojson::object>()) {
            auto vi = mi->second.get<picojson::object>().find("io.modelcontextprotocol/protocolVersion");
            if (vi != mi->second.get<picojson::object>().end() && vi->second.is<std::string>())
                want = vi->second.get<std::string>();
        }
        auto pv = po.find("protocolVersion");
        if (want.empty() && pv != po.end() && pv->second.is<std::string>()) want = pv->second.get<std::string>();
    }

    if (method.empty()) {
        *resp = RpcError(idJson.empty() ? "null" : idJson, -32600, "不是合法的 JSON-RPC 请求 (缺 method)");
        return;
    }
    if (idv == nullptr) {
        /* 通知一律 202 空体, 但 notifications/cancelled 要真做事: 它指向的那条 tools/call 可能正在
           跑长查询, 置位后 RunQuery 下一圈就 CancelSearch。其余 (initialized/progress/…) 收下即可。 */
        if (method == "notifications/cancelled" && pm && pm->is<picojson::object>()) {
            const picojson::object& po = pm->get<picojson::object>();
            auto ri = po.find("requestId");
            if (ri != po.end()) QueryCancelMark(RpcIdOf(ri->second));   /* 查不到 = 那条已结束, 正常 */
        }
        *isNotification = true;
        *httpStatus = 202;
        return;
    }
    const std::string id = idJson;

    if (method == "initialize") { *resp = RpcResult(id, InitializeResult(want)); return; }
    if (method == "server/discover") { *resp = RpcResult(id, DiscoverResult()); return; }
    if (method == "ping") { *resp = RpcResult(id, Stamp2026(want, "{}")); return; }
    if (method == "logging/setLevel") {
        *resp = RpcError(id, -32601, "本服务没有服务端推送通道 (GET /mcp = 405), 发不出 notifications/message, "
                                     "所以不声明也不支持 logging/setLevel —— 插件日志走宿主的插件日志口");
        return;
    }
    if (method == "tools/list") {
        *resp = RpcResult(id, Stamp2026(want, ToolsListJson()));
        return;
    }
    if (method == "resources/list") {
        *resp = RpcResult(id, Stamp2026(want, ResourcesListJson()));
        return;
    }
    if (method == "resources/templates/list") { *resp = RpcResult(id, Stamp2026(want, "{\"resourceTemplates\":[]}")); return; }
    if (method == "prompts/list") { *resp = RpcResult(id, Stamp2026(want, "{\"prompts\":[]}")); return; }
    if (method == "resources/read") {
        std::string uri;
        if (pm && pm->is<picojson::object>()) {
            auto it = pm->get<picojson::object>().find("uri");
            if (it != pm->get<picojson::object>().end() && it->second.is<std::string>()) uri = it->second.get<std::string>();
        }
        std::string mime = "text/plain";
        std::string section;
        std::string text = ResourceText(SplitUri(uri, &section), &mime);
        if (!section.empty() && !text.empty()) {
            std::string serr;
            text = McpDocSection(text, section, &serr);
            if (text.empty()) { *resp = RpcError(id, -32002, serr); return; }
        }
        if (mime == "application/json") text = McpEnglishKeys(text);   /* state/live 同样只出英文键 */
        if (text.empty()) { *resp = RpcError(id, -32002, "没有这个资源: " + uri + " (可用的见 resources/list)"); return; }
        *resp = RpcResult(id, Stamp2026(want, "{\"contents\":[{\"uri\":" + JStr(uri) + ",\"mimeType\":" + JStr(mime) +
                                         ",\"text\":" + JStr(text) + "}]}"));
        return;
    }
    if (method == "tools/call") {
        std::string name;
        picojson::object args;
        if (pm && pm->is<picojson::object>()) {
            const picojson::object& po = pm->get<picojson::object>();
            auto ni = po.find("name");
            if (ni != po.end() && ni->second.is<std::string>()) name = ni->second.get<std::string>();
            auto ai = po.find("arguments");
            if (ai != po.end() && ai->second.is<picojson::object>()) args = ai->second.get<picojson::object>();
        }
        if (name.empty()) { *resp = RpcError(id, -32602, "tools/call 要给 name"); return; }
        const OpDef* op = FindOp(name.c_str());
        /* 工具名不存在 = 参数错, 按规范回 JSON-RPC -32602; 旧版回 result+isError 会让客户端以为
           "调用成功了只是业务失败", 于是拿着一段人话当数据继续跑。 */
        if (!op) { *resp = RpcError(id, -32602, "没有这个工具: " + name + " (清单见 tools/list)"); return; }
        CancelScope cxl(id);
        int st = 500;
        const std::string r = RunTool(*op, args, &st);
        (void)st;   /* 工具层的业务失败走 isError, HTTP 一律 200 (规范口径) */
        *resp = RpcResult(id, Stamp2026(want, r));   /* isError 结果也是 result 对象, 同样要盖戳 */
        return;
    }
    *resp = RpcError(id, -32601, "本服务不支持这个方法: " + method + " (支持 initialize|server/discover|ping|"
                                 "tools/list|tools/call|resources/list|resources/read|prompts/list)");
}

void McpHandle(const std::string& body, const std::string& protoHeader, std::string* resp,
               int* httpStatus, std::string* contentType)
{
    *contentType = "application/json";
    picojson::value v;
    const std::string perr = picojson::parse(v, body);
    if (!perr.empty()) {
        *httpStatus = 400;
        *resp = RpcError("null", -32700, "JSON 解析失败: " + perr);
        return;
    }
    if (v.is<picojson::array>()) {
        /* 批量 (老客户端会一次发多条): 逐条处理, 通知不占位 */
        std::string out = "[";
        int firstStatus = 202;
        bool any = false;
        for (auto& e : v.get<picojson::array>()) {
            if (!e.is<picojson::object>()) continue;
            std::string one;
            int st = 200;
            bool note = false;
            HandleOne(e.get<picojson::object>(), protoHeader, &one, &st, &note);
            if (note) continue;
            if (any) out += ",";
            out += one;
            any = true;
            if (firstStatus == 202) firstStatus = st;
        }
        out += "]";
        if (!any) { *httpStatus = 202; *resp = ""; return; }
        *httpStatus = firstStatus == 202 ? 200 : firstStatus;
        *resp = out;
        return;
    }
    if (!v.is<picojson::object>()) {
        *httpStatus = 400;
        *resp = RpcError("null", -32600, "不是 JSON-RPC 对象");
        return;
    }
    std::string one;
    bool note = false;
    HandleOne(v.get<picojson::object>(), protoHeader, &one, httpStatus, &note);
    if (note) { *resp = ""; return; }
    *resp = one;
}

/* ==================== 说明生成 (REST /api?format=md 与 MCP 资源同一份) ==================== */
std::string McpApiDocMarkdown()
{
    std::string m;
    m += "# 蜗牛快搜 MCP 服务 (插件 v" XJS_MCP_VERSION ")\n\n";
    m += "本机 HTTP JSON + 标准 MCP 服务端。三层能力: **数据** (读真实索引)、**屏幕现状** (哪扇窗在搜什么、选中了什么)、"
         "**操作** (点文件、打开、预览、改查询、改设置、管窗口、删改文件)。\n\n";
    m += "## 怎么接\n\n";
    m += "| 用途 | 地址 |\n|---|---|\n";
    m += "| MCP (Streamable HTTP) | `POST http://127.0.0.1:" + std::to_string(g_port) + "/mcp` |\n";
    m += "| MCP (只支持 stdio 的客户端) | 命令 `mcp-stdio.exe`，可选 `--port " + std::to_string(g_port) +
         " --token xxx` (换行分隔 JSON-RPC 转发到上面的 /mcp) |\n";
    m += "| 脚本 REST | `GET/POST http://127.0.0.1:" + std::to_string(g_port) + "/<端点>` |\n";
    m += "| 机器可读目录 | `GET /api` (Markdown: `GET /api?format=md`) |\n";
    m += "| 说明正文 | `GET /doc?篇=api\\|syntax\\|sql\\|lua\\|filter` (加 `&section=<序号或标题>` 只读一节, `&section=toc` 出目录) |\n\n";
    m += "MCP 客户端配置示例 (JSON):\n\n```json\n{\"mcpServers\":{\"蜗牛快搜\":{\"url\":\"http://127.0.0.1:" +
         std::to_string(g_port) + "/mcp\"}}}\n```\n\n只支持 stdio 的客户端:\n\n```json\n{\"mcpServers\":{\"蜗牛快搜\":{\"command\":\"C:\\\\...\\\\plugins\\\\mcp-service\\\\mcp-stdio.exe\"}}}\n```\n\n";
    m += "## 闸门 (拒绝会说缺哪一条)\n\n";
    m += "- 只监听 `127.0.0.1`；带 `Origin` 的请求必须是本机来源；配了「令牌」则每个请求要带 `X-Token` 头。\n";
    m += "- REST 写操作 (表里标 `写`) 必须 `POST` 且带请求头 `X-Action: 1`；MCP 侧等价的那道闸 = `POST /mcp` 必须带 "
         "`Content-Type: application/json` (缺了回 415) —— 浏览器跨站发不出这两种请求，网页驱动不进来。\n";
    m += "- `「允许界面操作」` (当前" + std::string(g_opsAllow ? "**已开**" : "**已关**") + ")：选中/滚动/打开/预览/查询/设置/窗口/Toast 等。\n";
    m += "- `「允许改磁盘」` (当前" + std::string(g_diskAllow ? "**已开**" : "**关**") + ")：`file_op` 的删除/改名/移动/复制/建目录 与 `clipboard_files` 把文件放上剪贴板。\n";
    m += "- `「允许截图落盘」` (当前" + std::string(g_shotSaveAllow ? "**已开**" : "**关**") + ")：只管 `shot=file`。与「允许改磁盘」是两把分开的闸 —— "
         "截的是画面不是用户文件。开了也只写 `.png` (别的扩展名会被换掉)，且**不覆盖已存在的文件**；REST 还要带 `X-File-Save: 1`。\n";
    m += "- `「允许 GIF 录屏落盘」` (当前" + std::string(g_gifSaveAllow ? "**已开**" : "**关**") + ")：只管 `record_gif_start`。这是第五道闸，"
         "与「允许截图落盘」「允许改磁盘」各自独立 —— 录的是一段时间的连续画面，比单帧截图敏感，所以默认关。"
         "开着也只写 `.gif`、不覆盖已存在的文件，且父目录必须已经存在。\n";
    m += "- `「最大录制秒数」` (当前 " + std::to_string(g_gifMaxSec) + " 秒)：AI 忘了喊停时的自动天花板；"
         "`record_gif_start` 给的 `最大秒数` 超过它就钳到它并在回执明说，到点由录制线程自己收尾落盘。\n";
    m += "- `「危险动作要确认」` (当前" + std::string(g_confirmWrites ? "**已开**" : "**已关**") + ")：开着时 `file_op` 五种动作与 `open_item` 打开可执行/脚本类文件，"
         "都会弹宿主询问框把**归一后的真实路径**摆给用户，他点「执行」才动手；取消 = 什么都没发生，回 403。关掉它 = `file_op` 不再问，"
         "而可执行类文件变成**直接拒**(黑名单是底线，不是可关的提醒)。\n";
    m += "- `「允许操作的目录」` (当前" + std::string(g_opDirs.empty() ? "**空 = 不限目录**" : "**" + std::to_string(g_opDirs.size()) + " 条**") +
         ")：非空时 `file_op` 的每条源路径与目标都必须落在清单里 (一行一条，大小写不敏感，按归一后的绝对路径做前缀比对)。"
         "它不解 junction/符号链接，那种越界由询问框兜。\n";
    m += "- 开关都在 设置-插件-MCP 服务 (插件商城详情页) 里，改完即时生效。\n\n";
    m += "## MCP 协议口径\n\n";
    m += "- **版本协商不是回声**：`initialize` 报的版本在支持清单里 (`";
    m += SupportedVersionsJson();
    m += "`) 就照它回；不认识的一律回本服务端最新那版，由客户端决定接不接受。\n";
    m += "- **结果形态**：成功回包同时给 `structuredContent` (真 JSON 对象，不用再解析一遍转义串) 与一份同样内容的 `text` 块；"
         "截图走原生 `{\"type\":\"image\",\"data\":…,\"mimeType\":\"image/png\"}` 内容块，base64 不再塞进文本。业务失败 = `isError:true` + 人话原因；"
         "工具名不存在 = JSON-RPC `-32602`。\n";
    m += "- **参数键名**：`inputSchema` 只列英文主键 (`q`/`type`/`limit`/`window`/`text`…)，中文键仍是合法别名，每条参数说明里点明了它对应哪个中文键。"
         "REST 目录与本文的参数表继续用中文主键。\n";
    m += "- **回包键名全英文**：MCP 的 `structuredContent` 与 text 块递归折算成英文键 (`说明`→`note`、"
         "`表格`→`table`、`字段未开启`→`disabled_fields`、`结果形态`→`result_shape`…)，值不动。**REST 回包仍是中文键**。"
         "宿主/引擎回传的嵌套 JSON (窗口状态、SQL 表格、搜索设置) 一并折算。\n";
    m += "- **返回结构可校验**：`get_stats` / `search_files` / `list_windows` / `get_settings` / `plugin_windows` / "
         "`plugin_window_open` / `plugin_window_close` / `plugin_window_capture` / `plugin_window_input` 九条在 `tools/list` 里带 `outputSchema` "
         "(与 `structuredContent` 成对，字段就是上面的英文键)。其余工具不声明 —— 宁可缺，也不挂一张空壳 schema 假装能校验。\n";
    m += "- **items 与 table 互斥，且 table 只对 sql/multi 有效**：`search_files(table=true)` 且引擎确实给出 `行`/`分组` 时，"
         "本批数据只在 `table` 给一份，`items` 恒空并附 `data_in:\"table\"`，`count` 仍是本批行数。"
         "`wildcard`/`regex`/`lua` 传 `table=true`，或引擎这趟没给出表格数据时，**不回全零空壳** —— "
         "`table:null`、`data_in:\"items\"`，结果照常在 `items`。想逐条目读就别要 table。\n";
    m += "- **长说明分段读**：`doc/api` 全文很长，先读 `snailsearch://doc/api/toc` 取小节目录，再 `resources/read` 传 "
         "`snailsearch://doc/api?section=<序号或标题>` 只取一节 (`?section=toc` 同目录)；REST 是 `GET /doc?篇=api&section=…`。\n";
    m += "- **闸门能自查**：`get_settings` (与 `get_stats`) 的 `gates` 直接给五道闸当前值 + `allowed_dirs` + `limit_max` + `max_record_seconds`，"
         "AI 不用靠撞一次 403 才知道自己能不能删文件/存截图/录 GIF。\n";
    m += "- **没有会话隔离**：不发 `Mcp-Session-Id`，多个客户端共用同一份界面状态，谁后写谁赢 —— 请按**单客户端串行**使用。"
         "`DELETE /mcp` 回 405 (无会话可终止)。\n";
    m += "- **不推服务端消息 · 怎么取消搜索**：`GET /mcp` 回 405，所以不声明 `logging` 能力 (`logging/setLevel` 回 `-32601`)，"
         "也不推 `notifications/progress`；慢查询是一次性返回。**要取消之前的搜索（含还在跑的慢查询），`set_search` 把 `text` 设为空串**："
         "宿主清空整条查询链并按空词重搜，上一次搜索就此作废 —— 不用等 `timeout` (默认 30000)，也不必发 `notifications/cancelled`。\n";
    m += "- **条数被收敛会明说**：`条数` 超过插件设置「单次返回条数上限」(当前 " + std::to_string(g_limitMax) +
         ") 时，回包带 `limit_clamped:{requested,applied,max}` —— 不是索引里只有这么多，要更多就翻页 (`偏移`)。\n\n";
    m += "## 操作清单\n\n";
    m += "| 名称 | 分组 | 端点 | 干什么 | 写 | 要哪个开关 |\n|---|---|---|---|---|---|\n";
    for (int i = 0; i < kOpsCount; i++) {
        const OpDef& op = kOps[i];
        m += std::string("| `") + op.name + "` | " + op.group + " | `" + op.path + "` | " + op.title + " | " +
             ((op.flags & OP_WRITE) ? "是" : "否") + " | " +
             ((op.flags & OP_DANGER) ? "允许改磁盘" : ((op.flags & OP_OPS) ? "允许界面操作" : "—")) + " |\n";
    }
    m += "\n## 逐个操作的参数与示例\n\n";
    for (int i = 0; i < kOpsCount; i++) {
        const OpDef& op = kOps[i];
        m += std::string("### ") + op.name + " — " + op.title + "\n\n" + op.desc + "\n\n";
        /* schema 摊平成一张参数表 (properties 的键 = 白名单, 与校验同一份事实源) */
        picojson::value sv;
        if (picojson::parse(sv, op.schema).empty() && sv.is<picojson::object>()) {
            const picojson::object& so = sv.get<picojson::object>();
            std::vector<std::string> required;
            auto ri = so.find("required");
            if (ri != so.end() && ri->second.is<picojson::array>())
                for (auto& e : ri->second.get<picojson::array>())
                    if (e.is<std::string>()) required.push_back(e.get<std::string>());
            auto pi = so.find("properties");
            if (pi != so.end() && pi->second.is<picojson::object>()) {
                m += "| 参数 (REST/中文) | MCP 键 | 类型 | 必填 | 说明 |\n|---|---|---|---|---|\n";
                for (auto& kv : pi->second.get<picojson::object>()) {
                    bool req = false;
                    for (auto& r : required) if (r == kv.first) req = true;
                    std::string type, d;
                    if (kv.second.is<picojson::object>()) {
                        const picojson::object& po = kv.second.get<picojson::object>();
                        auto ti = po.find("type");
                        if (ti != po.end() && ti->second.is<std::string>()) type = ti->second.get<std::string>();
                        auto en = po.find("enum");
                        if (en != po.end() && en->second.is<picojson::array>()) {
                            type += "(";
                            bool first = true;
                            for (auto& e : en->second.get<picojson::array>()) {
                                if (!e.is<std::string>()) continue;
                                type += (first ? "" : "|") + e.get<std::string>();
                                first = false;
                            }
                            type += ")";
                        }
                        auto di = po.find("description");
                        if (di != po.end() && di->second.is<std::string>()) d = di->second.get<std::string>();
                    }
                    m += "| `" + kv.first + "` | `" + CanonEnKey(kv.first.c_str()) + "` | " + type + " | " +
                         (req ? "**必填**" : "") + " | " + d + " |\n";
                }
                m += "\n";
            }
        }
        m += std::string("示例: `curl ") + ((op.flags & OP_WRITE) ? "-X POST " : "") + "\"http://127.0.0.1:" +
             std::to_string(g_port) + op.path + op.example + "\"`\n\n";
        if (op.flags & OP_WRITE) m += "(写操作要加 `-H \"X-Action: 1\"`；JSON 体用 `-d '{…}'` + `-H \"Content-Type: application/json\"`)\n\n";
    }
    m += "## 给 AI 的使用建议\n\n";
    m += "1. **别猜字段**：先 `list_fields` 看索引里开了什么。没开的字段查不到，硬编会得出假数字——接口对没开的字段给 `null` 并单列 `字段未开启`；"
         "不认识的字段名（如 `content`，正文不是索引字段，搜正文用 SQL 的 `FileContent` 列）也给 `null` 并单列 `字段不认识`。\n";
    m += "2. **别抄语法**：写 SQL 前取资源 `snailsearch://doc/sql`，写 Lua 前取 `snailsearch://doc/lua`（引擎现给的事实源，不是我抄的）。\n";
    m += "3. **枚举值现取不猜**：设置页名 = `settings_window` 操作=页名 现取；皮肤名/语言码 = `list_catalog`；搜索模式 id = `list_modes`；可用字段与筛选分类 = `list_fields`；插件 id 与其启用态 = `list_plugins`，某插件的配置键名 = `get_plugin_config`（写配置/启停都先取，别猜）。\n";
    m += "4. **`set_search` 是整链替换，空串是取消键**：先摘光旧胶囊再落词——连续设不同条件不会叠成 AND 恒空；"
         "`文字` 给空串 = 清空整链 = **取消之前的搜索**（想中止慢查询就传空串，不必等 `timeout`）；确实要往现链追加才给 `追加:true`。"
         "整条链的人话形用 `get_chain` 读回，塞回 `set_search` 能原样重建。\n";
    m += "5. **动界面要说，改设置要慎重**：`select_items`/`open_item`/`set_search` 会真的改变用户屏幕；先 `get_window_state` 看清现状，改完用 `show_toast` 给一句人话反馈。**临时限定搜索范围请用 `@路径:XXXX` 胶囊**（写进 `set_search` 文字走整链替换，或调 `set_scope`）——它只是搜索框里的临时标签，随查询走、**不动用户设置**；撤销时用 `set_scope` 的 `目录:[]`（只摘 `@路径` 胶囊，保留分类/时间/文件名等其它条件），别用 `set_search` 空串把整条链清掉。**别为临时需求去改持久的『搜索范围』设置**（`run_url` 的 `scope=` 配置参数）：那与设置页同一事实源、随档案落盘跨重启长期生效，会持续限制此后所有搜索直到显式改回，等于替用户改了设置。`set_settings` 改的同样是落盘长期生效的持久态，动前先征得用户同意、临时调整用完还原。改磁盘的动作默认关着。\n";
    m += "6. **截图有三处，全程后台不激活窗口**：`take_screenshot` 缺省截搜索窗（托盘/最小化/被遮挡都能截，不抢前台焦点——可见窗由宿主后台取帧，隐藏/最小化窗宿主若支持临时亮相就抓完原样还原）；`目标:\"设置窗\"` 截设置窗单例（先 `settings_window` 打开）；`目标:\"商城窗\"` 截插件商城窗单例（先 `market_window` 打开，plugin_enable/set_plugin_config 改完截一眼给用户看结果）。数据与证据一发拿齐：`/stats`、`/search` 等端点加 `&shot=1`。MCP 侧图走原生 `image` 内容块，落盘要另开「允许截图落盘」(单帧截图那一道闸)；"
         "**连续录像走 `record_gif_start`，是另一道闸「允许 GIF 录屏落盘」，恒回文件路径不内嵌图片**。\n";
    m += "7. **聚合查询别当普通结果读**：SQL 带 `COUNT/SUM/GROUP BY` 时 MCP 回包 `total:null`、`items:[]` —— 那个「命中总数」没有意义。"
         "看 `result_shape`、`group_count`、`aggregate_rows` 与 `table.groups`/`table.aggregate_values`；`group_count=0 且 aggregate_rows>0` = 纯聚合。"
         "普通 (`wildcard`/`regex`/`lua`) 查询传 `table=true` 会被忽略：`table:null`、数据仍在 `items` —— 表格只对 `sql`/`multi` 有意义。\n";
    m += "8. **排序状态看来源**：`get_window_result` 给 `sort_source`。SQL `ORDER BY` 与 Lua 执行模式的行序由查询/脚本决定，"
         "此时 `sort_column`/`sort_ascending` 是 `null`，真顺序在 `sql_order_by` 数组里 —— 别把默认排序列当成现状。\n";
    m += "9. **一次一个客户端 · 取消**：没有会话隔离，两个 agent 同时动同一扇窗会互相盖掉。"
         "想取消上一次搜索（含挂住的慢查询）就 `set_search` 传 `text:\"\"` —— 空搜索词就是取消；不必等 `timeout`。服务端不推进度。\n";
    m += "10. **键名与上下文**：MCP 回包键名全英文（REST 仍是中文，本文参数表用的是 REST 中文主键）；"
         "长说明先读 `doc/api/toc` 再按 `?section=` 取一节；动手前用 `get_settings` 的 `gates` 自查五道闸。\n";
    m += "11. **录操作演示用 `record_gif_start` / `record_gif_stop`**：start 立即回执并后台录，到 `最大秒数` 自己收尾，"
         "不必守约喊 stop；`record_gif_stop` 是提前取件，到点后才来会如实说「录制已在 N 秒自动结束」并给同款文件信息。"
         "**GIF 恒回文件路径，绝不 base64 内嵌** (几 MB 的录像会烧穿上下文)。静态画面期间不写新帧、文件不长大"
         "(大小跟着画面变化次数走)；录制中窗口被隐藏会跳帧并在回执注明。目标窗在托盘/最小化/隐藏时会直接拒绝，"
         "先用 `window_command` 的 show 唤起；录制过程不激活窗口、不抢前台、不逐帧闪现。同一时刻只让一个会话录。\n";
    m += "12. **隐私打码 `mask` / `打码`（图要出这个进程就带上）**：截图与录像会把用户自己的东西一起带出去 —— "
         "「名称」列是文件名；「文件夹」列是上级目录（一条就等于把整个盘的目录结构摊开）；"
         "「搜索框」里是刚搜的关键词（往往就是文件名或路径片段）；「侧栏」是目录树与盘符；"
         "「预览」直接把文件正文显示在画面里；「状态栏」是底部的统计与提示。\n"
         "   - `打码: true` = 常用档：名称 + 文件夹 + 搜索框 + 侧栏目录树 —— 最容易漏的四处；不确定就写它。\n"
         "   - **列名任意中文、由你自己给**（没有固定名单）：`打码: [\"名称\",\"文件夹\",\"侧栏\"]`；"
         "单个写字符串也行，多项可用逗号串 `\"名称,文件夹\"`。列是用户在界面上配置、改名、增删的，"
         "你说得出名字就能遮（用户自己加的「标签」这类列照样认）。\n"
         "   - **「名称」= 搜索结果里那一条的文件名（目录就是目录名），与「文件名」「目录名称」等价**；"
         "「文件夹」= 所在目录（说 路径/目录 也一样）。匹配很宽松：列标题、字段键、同义说法、包含关系都命中 —— "
         "`大小` 命中「文件大小」，`时间` 命中「修改时间」。**一律写中文**（字段键恒中文，界面切成英文也不影响）。\n"
         "   - 拿不准列名 → 先调 `get_window_layout`：回包 `list.columns` 给出每个可见列的 标题 + 字段，照抄一个即可。\n"
         "   - 面板项（不随视图变）：搜索框 / 侧栏 / 预览 / 状态栏。\n"
         "   - 档位：`\"全部\"`（或 all）= 所有可见列 + 四个面板；`\"全部列\"` = 只遮所有可见列；"
         "`\"整窗\"` = 客户区整块遮死（最保险，但画面不可读）。\n"
         "   - 遮法：逐像素马赛克（块内平均色）—— 看得出有几行、哪行被选中，字一个都认不出；"
         "**只动像素，不动回执里的 `path`/`name` 数据**（那是调用方自己要的检索结果）。\n"
         "   - 列矩形按当前视图的真实几何取：被隐藏的列自动跳过；图标/详情视图没有列几何，自动退回整块遮列表区。\n"
         "   - 缺省不打码。名字一个都对不上 = 报错并列出「当前可见的列」（绝不静默放过）；"
         "只对上部分 = 照遮 + 回执点名哪几个没遮。\n"
         "   - 录像在 start 时取一次几何、之后逐帧打码；录制中窗口尺寸变了（拖窗/最大化）会从那一刻起改为整窗打码并如实回报。\n";
    m += "13. **菜单全部走 `ui_menu`，不要截图认字或手算坐标**：搜索窗右键/☰/模式/历史/筛选/列/胶囊/侧栏、设置窗、商城窗、托盘菜单以及 Qt QMenu 原生弹层都在它的覆盖内。"
         "用 `window_input` 右键或点击标题栏按钮打开菜单后，`ui_menu` 操作=查 拿 `menu.entries`（标题/下标/可点/命令/行内按钮/子菜单项完整语义树）；"
         "操作=点击 配 `路径`（下标数组 [8,1] 或标题数组 [\"打开方式\",\"记事本\"]）直接触发；子菜单父项会自动展开；"
         "自定义模式行的行尾 ✎/✕ 用 `按钮=编辑/删除`（删除首击只进确认态）。先查再点，重名标题会提示改用下标。\n";
    m += "14. **演示/录屏要看到鼠标走 `virtual_mouse`**：它是宿主提供的全局视觉虚拟鼠标（置顶透明、点击穿透、不抢焦点），"
         "只画箭头指针与点击脉冲，不移动系统真实指针、不注入真实输入。常用顺序：`virtual_mouse(操作=开启, x=…, y=…)` → "
         "`virtual_mouse(操作=移动, x=…, y=…, 坐标=client|screen|window)`（默认三次贝塞尔曲线+缓动，自动时长 220~900ms；可给 从x/从y 或 时长）→ "
         "`virtual_mouse(操作=点击)`；真实点击仍用 `window_input`。`等待` 默认 true 会等动画完成再回包（不阻塞界面），"
         "所以紧接着 `take_screenshot` / `record_gif_start` 能直接看到光标；截图和 GIF 会自动把虚拟鼠标合成进画面。用完可 `操作=关闭`。\n";
    return m;
}

/* 检索语法 + 本机实况: AI 写查询条件时真正需要的那一页 (字段/分类/排序列全现采) */
std::string McpSyntaxDoc()
{
    std::string m = "# 蜗牛快搜 检索语法 (字段与分类=本机现采)\n\n";
    m += "两种入口，一条实现：**① 界面那条链**（`set_search`/`toggle_chip`/`set_scope`，用户看得见）；"
         "**② 直接查**（`search_files`，插件私有结果对象，不打扰用户）。\n\n";
    m += "## 一、通配符/关键词（默认档）\n\n";
    m += "- 空格 = **且**；`|` = **或**；`*`/`?` 通配（可在设置里关掉）。\n";
    m += "- 例：`报告 2024`、`*.log|*.txt`、`微信`（子串包含即命中）。\n\n";
    m += "## 二、条件链胶囊 `@档:值`（写进 `set_search` 的 文字 里）\n\n";
    m += "`@分类:视频 @修改时间:昨天 报告` —— 一颗胶囊内多值用 `|` = 或；同档只保留一颗（两颗会 AND 成恒空）。";
    m += "常见档：`分类` `扩展名` `文件名` `路径` `修改时间` `创建时间` `访问时间` `大小` `属性` `评分` `别名` `首字母` `排序` `分组` `统计` `一句话`。";
    m += "时间档吃人话（`昨天`/`本周`/`3天前`/`2024年5月`）；大小档吃 `>100M`/`10-100M`。\n\n";
    m += "## 三、SQL（`类型=sql`，必须是完整 SELECT）\n\n";
    m += "表名 `alltable`；列名不区分大小写，中文别名也能写。**全部 27 列**（与引擎表结构同源，别凭记忆猜）：\n"
         "`ID/ParentID/FileNumber/Path/FName/FNameNoExt/Ext/ParentName/ParentPath/RootDir/AnyParent/FileType/IsDir/"
         "Depth/ChildFileCount/ChildDirCount/TreeFileCount/TreeDirCount/TreeItemCount/Size/CreateTime/ModTime/"
         "AccessTime/Score/Fattr/Alias/FileContent`。\n"
         "注意没有 `Name/ModifyTime/Attributes/Rating/Content/FDrive/FDir` 这些列（文件名=`FName`、修改时间=`ModTime`、"
         "属性=`Fattr`、评分=`Score`、正文=`FileContent`）；列名写错时引擎报的是「不支持 PG SQL 特性：第一阶段只支持SELECT *…」，"
         "**先怀疑列名不存在**，不是语法限制。完整语法/别名/限制取资源 `snailsearch://doc/sql`（引擎现给的事实源）。\n"
         "字符串常量一律**单引号**（`WHERE Path LIKE 'D:\\目录\\%'`，双引号会报编译失败）；"
         "不支持 `DISTINCT`（会被静默忽略，接口已改为直接拒绝），去重计数用 `GROUP BY` + `group_count`。\n"
         "可选列的开关状态**以下面这份实况为准**：\n\n";
    /* ---- 实况: 已开启字段 / 分类 / 可排序列 / 搜索设置, 全部现问引擎 ---- */
    if (g_engine) {
        m += "\n```json\n\"已开启字段\": " + EngOr(xjs_db_GetEnabledFields(g_engine), "[]") + "\n```\n\n";
        m += "> 开关为假的可选字段（文件大小/修改时间/文件评分/别名/文件属性/创建时间/访问时间）在 SQL 与结果里都不可用；"
             "去哪开：设置-索引。\n\n";
    }
    std::string filters = "[]", sorts = "[]";
    if (DocEnumerate(&filters, &sorts)) {
        m += "筛选分类（`@分类:` 与 `search_files` 的 分类 参数吃的值）:\n\n```json\n" + filters + "\n```\n\n";
        m += "可排序列:\n\n```json\n" + sorts + "\n```\n\n";
    }
    m += "## 四、Lua（`类型=lua` 逐文件谓词 / `类型=lua_exec` 脚本即程序）\n\n";
    m += "取资源 `snailsearch://doc/lua` 拿规范全文再写（本文件不抄第二份）。要点：过滤模式每个文件返回布尔，"
         "执行模式自己遍历 db 表并 `return` ID 数组；统计列用 `ai.row`/`row` 系列接口产出，结果里 `统计列清单` 会列出列名。\n\n";
    m += "## 五、多重搜索（`类型=multi`）\n\n";
    m += "`[{\"搜索模式\":\"通配符\",\"搜索词\":\"报告\"},{\"搜索模式\":\"SQL\",\"搜索词\":\"SELECT ...\"}]` "
         "—— 逐段收窄（后一段在前一段的结果里再筛），段序就是语义，不受「链段优先级」重排。\n\n";
    m += "## 六、内容搜索（搜正文）\n\n";
    m += "SQL 里引用 `FileContent` 列即触发读正文（很慢）：`SELECT FName FROM alltable WHERE FileContent ~ '关键词'`；"
         "`search_files` 加 `片段=true` 会附命中那一行的上下文与命中词。要快就缩小 `范围`。\n\n";
    m += "## 七、给 AI 的坑位提醒\n\n";
    m += "- 索引数据 = 扫描那一刻的快照 + USN 实时同步；刚删的文件可能还在库里，看 `get_file` 的 `exists` 判磁盘实况。"
         "`total` 随同步实时漂移，引用数字要带时点，别把两个时刻的数混着算占比。\n";
    m += "- 窗口的搜索模式是**状态**，会保留到下次显式切换：窗停在 sql 模式时 `set_search` 给通配符词会被当 SQL 跑（0 条）。"
         "驱动界面前先 `get_window_state` 看清，必要时显式传 `mode`。\n";
    m += "- `search_files` 的 `total` 是命中总数，`items` 只是本批；翻页用 `偏移`，别重复发同一条查询。`条数` 超上限会带 `limit_clamped` 明说被收敛到多少。\n";
    m += "- **聚合是另一种形状**：SQL 带 `COUNT/SUM/GROUP BY` 时 `total=null`、`items=[]`（引擎给的那一行是样本，不是命中条目），"
         "答案在 `table.groups`（有 GROUP BY）或 `table.aggregate_values`（纯聚合）里，另给 `group_count`/`aggregate_rows` 帮你分清这两种。"
         "**`items` 与 `table` 互斥，且 table 只对 sql/multi 有效**：引擎确实给出表格行时本批数据只在 table 给一份、"
         "`items` 恒空（MCP 另给 `data_in:\"table\"`，REST 给 `数据位置`）；`wildcard`/`regex`/`lua` 要了 `table=true` 或引擎这趟没给表格时"
         "一律 `表格:null` + `data_in:\"items\"`，**绝不回全零空壳**（那会被读成 0 行）。要逐条目读就别要 table。\n";
    m += "- 中文参数在 URL 上要百分号编码（`curl -G --data-urlencode` 最省事）；用 POST + JSON 体可以完全不碰这件事。\n";
    return m;
}
