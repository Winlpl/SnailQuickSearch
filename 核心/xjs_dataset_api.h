/*
 * xjs_dataset_api.h — 插件数据集协议 (dataset/1)
 * ============================================================================
 * 目的: 让"有数据的插件"用同一种 JSON 消息对外提供可发现的数据集与只读查询,
 * 供 MCP 服务桥接成 MCP 工具, 也供未来的 AI 插件通过宿主插件消息桥 (msg.send) 直接调用。
 *
 * 传输:
 *   msg.send(targetPluginId, JSON payload, buf, cap)  (XJS_API_MSG_SEND, 宿主 UI 线程同步)
 *   回复为 UTF-8 JSON 对象; 建议 < 1MB (宿主 msg.send 调用缓冲 1MB)。
 *
 * 请求通用形状 (英文键为主; 插件可兼容中文别名):
 *   发现: {"api":"dataset/1","action":"list"}                      -> 返回本插件全部数据集 schema
 *         {"api":"dataset/1","action":"list","dataset":"processes"} -> 只返回指定数据集 schema
 *   查询: {"api":"dataset/1","action":"query","dataset":"processes",
 *          "limit":50,"offset":0,"range":60,"since":0,"until":0,
 *          "filter":"","pid":0,"process":"","path":"","scope":"","kind":0,
 *          "sort":"total_bytes","order":"desc","step":0}
 *         (除 dataset 外都可省略; 各数据集在 schema 的 supports/filters/sorts 里声明自己认哪些)
 *
 * 成功回复 (list):
 *   {"ok":true,"api":"dataset/1","plugin":"disk-activity","plugin_version":"1.17.1",
 *    "server_time":1730000000,"datasets":[{ "name","title","description","granularity",
 *    "fields":[{name,type,unit,desc}], "filters":[...], "sorts":[...], "default_sort":"field desc",
 *    "default_limit","max_limit","default_range_sec","max_range_sec","examples":[{...}] }]}
 *
 * 成功回复 (query):
 *   {"ok":true,"api":"dataset/1","plugin":"disk-activity","dataset":"processes","title":"...",
 *    "server_time":1730000000,"fields":[...],"total":N,"count":M,"offset":0,"limit":50,
 *    "truncated":false,"rows":[{...}],"meta":{...}}
 *   - total = 过滤后的总行数; count = 本次返回行数; truncated = 还有下一页
 *   - meta 可含: sort_applied/order_applied (实际排序回显), sum_read_bytes/sum_write_bytes/sum_total_bytes
 *     (过滤后全部匹配行的合计, 不受分页影响), window_from/window_to 或 range_sec, coverage_limited/note,
 *     limit_clamped/limit_applied, ledger_* 容量信息等; 各数据集在 schema 里声明字段/过滤/排序
 *     (disk-activity overview 另含 background_record / recording_now / background_tick_at 反映后台采集状态)
 *   - 所有数值均为真实统计/单位换算 (字节→B/s 按窗口秒数均摊), 不编造
 *
 * 失败回复 (始终是正常 JSON, 方便调用方判断):
 *   {"ok":false,"api":"dataset/1","plugin":"disk-activity",
 *    "error":{"code":"bad_request|unknown_dataset|unsupported_api|unsupported_sort|unsupported_param|...","message":"..."}}
 *
 * 约束:
 *   - 只读查询: 不得修改用户数据/界面状态/触发落盘。
 *   - 有界返回: 每个数据集都必须有 max_limit, 大结果分页; 时间序列按步长聚合到最多几百点。
 *   - 声明与实际一致: sorts/filters 不支持的字段要点名报错, 不静默忽略 (避免调用方误判)。
 *   - 时间一律 Unix 秒 (since/until 若传入毫秒由提供方归一); 速率单位 B/s; 字节单位 bytes。
 */
#ifndef XJS_DATASET_API_H
#define XJS_DATASET_API_H

#define XJS_DATASET_API_VERSION      "dataset/1"
#define XJS_DATASET_DEFAULT_PLUGIN   "disk-activity"

/* 常用请求/回复键名 (仅文档与实现保持一致用; 消息体仍按 JSON 字段名解析) */
#define XJS_DS_KEY_API          "api"
#define XJS_DS_KEY_ACTION       "action"
#define XJS_DS_KEY_PLUGIN       "plugin"
#define XJS_DS_KEY_PLUGIN_VER   "plugin_version"
#define XJS_DS_KEY_DATASET      "dataset"
#define XJS_DS_KEY_LIMIT        "limit"
#define XJS_DS_KEY_OFFSET       "offset"
#define XJS_DS_KEY_RANGE        "range"
#define XJS_DS_KEY_SINCE        "since"
#define XJS_DS_KEY_UNTIL        "until"
#define XJS_DS_KEY_FILTER       "filter"
#define XJS_DS_KEY_PID          "pid"
#define XJS_DS_KEY_PROCESS      "process"
#define XJS_DS_KEY_PATH         "path"
#define XJS_DS_KEY_SCOPE        "scope"
#define XJS_DS_KEY_KIND         "kind"
#define XJS_DS_KEY_SORT         "sort"
#define XJS_DS_KEY_ORDER        "order"
#define XJS_DS_KEY_STEP         "step"
#define XJS_DS_KEY_ROWS         "rows"
#define XJS_DS_KEY_TOTAL        "total"
#define XJS_DS_KEY_COUNT        "count"
#define XJS_DS_KEY_TRUNCATED    "truncated"
#define XJS_DS_KEY_META         "meta"
#define XJS_DS_KEY_ERROR        "error"
#define XJS_DS_ACTION_LIST      "list"
#define XJS_DS_ACTION_QUERY     "query"

#endif /* XJS_DATASET_API_H */