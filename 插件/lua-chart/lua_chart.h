#pragma once
/*
 * lua_chart.h — 「Lua 图表」插件内部契约（lua_chart.cpp ↔ lua_vm.cpp）
 *
 * 职责切分：
 *   lua_chart.cpp  插件导出面 / 窗口几何查询 / 单 worker 线程 / 每窗常驻 VM /
 *                  已发布指令缓存 / list.paint 回放
 *   lua_vm.cpp     单状态机 Lua 沙箱 / files·view·draw 绑定 / 指令收集 / 限额
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "../../核心/xjs_plugin_sdk.h"

struct xjs_result;
struct xjs_engine;

namespace lc {

enum class CmdKind : uint8_t { Rect, Line, Polyline, Circle, Pie, Text, Input, Control, ClipPush, ClipPop, Icon };

/* 颜色：语义色 (宿主皮肤槽位) 或字面 0xAARRGGBB（换肤时语义色随皮肤刷新，不重跑脚本） */
struct CmdColor {
    bool semantic = true;
    uint8_t slot = 0;
    uint32_t argb = 0xFF000000u;
};

struct CmdStyle {
    CmdColor color;
    float alpha = 1.0f;
    float width = 1.0f;
    float radius = 0.0f;
    bool fill = true;
    bool closed = false;    /* polyline: style.closed=true 闭合首尾点（透传 ops->Polyline closed） */
    uint8_t fontSlot = 1;   /* 0 tiny / 1 dim / 2 row */
    uint8_t align = 0;      /* 0 left / 1 center / 2 right */
};

struct Cmd {
    CmdKind kind = CmdKind::Rect;
    float a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;   /* 几何参数（DIP，见各函数） */
    std::vector<float> pts;                          /* polyline: x0,y0,x1,y1,... */
    std::string text;                                /* 文字 / Input/Control: id */
    std::string value;                               /* Input/Control: value 文本 */
    bool valueSet = false;                           /* Input/Control: 脚本显式传了 value (含空串); 未传 = 不覆盖控件 */
    std::string placeholder;                         /* Input: 占位文本 */
    std::string label;                               /* Control: 文本标签 */
    std::string options;                             /* Control: 选项 JSON */
    int ctrl = 0;                                    /* Control: XJS_CONTROL_* */
    int iconFileId = -1;                             /* Icon: 引擎文件 ID */
    int flags = 0;                                   /* Input/Control: bit0 只读 / bit1 无边框 / bit2 禁用 / bit3 可输入 / bit4 横排 */
    CmdStyle style;
};

/* 一轮统计产出的完整绘制数据（不可变快照；worker 写 -> UI 绘制读）。 */
struct ChartData {
    float blockW = 0, blockH = 0;   /* 生成时整块画布 DIP 尺寸（未声明内容高时回放按当前 Bounds 等比缩放） */
    float rowW = 0, rowH = 0;       /* 生成时行画布 DIP 尺寸 */
    double contentH = 0;            /* draw.content/draw.viewport 声明的内容总高 DIP（>0 = 整页模式: 不缩放, 超视口由宿主出滚动条） */
    double genScrollY = 0;          /* 生成快照时的 geom.scrollY（UI 用它把旧快照临时对齐到当前滚动位置防跳位） */
    bool viewport = false;          /* 视口虚拟长页 (draw.viewport): 宿主不预平移, 指令坐标已按视口本地绘制 */
    std::vector<Cmd> block;
    std::vector<Cmd> header;                          /* draw.header.* 顶部表头带指令 (坐标 1:1 DIP) */
    std::unordered_map<int, std::vector<Cmd>> rows;   /* fileId → 行指令 */
    std::string error;                                 /* 非空 = 脚本错误/超时 */
};

struct Geometry {
    float viewW = 0, viewH = 0;     /* 整块画布 (列表行区) */
    float rowW = 0, rowH = 0;       /* 行画布 */
    float headW = 0, headH = 0;     /* 顶部表头带 (整块图表视图下供 draw.header); 宽同列表宽 */
    double scrollY = 0;             /* 整块自绘页当前滚动偏移 (DIP; 对应 Lua view.scrollY; double 支持百万行内容) */
};

/* 每窗口常驻 Lua 状态机（只归 worker 线程所有） */
struct WinVm {
    lua_State* L = nullptr;
    void* luamem = nullptr;         /* LuaMem*（自定义分配器计数） */
    uint64_t token = 0;             /* 所属窗口令牌 (search.run 等回调要用) */
    std::string scriptName;
    std::string source;             /* 脚本源码（一次性脚本每轮重跑顶层要用） */
    uint64_t scriptStamp = 0;
    bool hasOnSearch = false;
    bool hasOnEvent = false;

    /* 本次运行上下文（VmRun 开始时装，结束清） */
    xjs_result* result = nullptr;
    xjs_engine* eng = nullptr;
    int count = 0;
    std::vector<Cmd>* block = nullptr;
    std::vector<Cmd>* header = nullptr;   /* draw.header.* 目标; nullptr = 不在绘制上下文中 */
    std::unordered_map<int, std::vector<Cmd>>* rows = nullptr;
    int cmdTotal = 0;
    int clipDepth = 0;              /* 本轮 draw.clip 未配对 draw.unclip 的层数（结束自动补齐防污染宿主画布） */
    double contentH = 0;            /* draw.content/draw.viewport 声明的内容总高 (持久保留: 未重新声明沿用上值, 传 0 切回缩放) */
    bool viewport = false;          /* 是否视口虚拟长页 (draw.viewport 设置, draw.content 清除) */
    std::chrono::steady_clock::time_point deadline;
    const std::atomic<bool>* cancel = nullptr;
    /* 原生批量扫描 (files.batch) 进度上报: 本轮起始时刻 + 上次上报时刻 + 已扫最大行数 + 标题 */
    std::chrono::steady_clock::time_point jobStart;
    std::chrono::steady_clock::time_point lastProgress;
    long long progressDone = 0;
    std::string progressLabel;       /* files.progress(label) 设置, 空 = 默认标题 */
};

/* 限额（超限抛 Lua 错误，不静默丢） */
inline constexpr int kMaxCmdTotal = 200000;
inline constexpr int kMaxRowFiles = 50000;
inline constexpr int kMaxPolyPoints = 4096;
inline constexpr int kMaxTextBytes = 1024;
inline constexpr size_t kMaxMemBytes = 128ull * 1024 * 1024;

/* 交互事件 (宿主 list.paint.input 归一化后喂给脚本 on_event) */
struct EventInput {
    int kind = 0;
    int scope = 0;
    int rowIndex = -1;
    int rowFileId = -1;
    float x = 0, y = 0;
    int button = 0;
    int wheelDelta = 0;
    int mods = 0;
    double scrollY = 0;             /* BLOCK 自绘页当前滚动偏移 (SCROLL 事件 = 滚动后新偏移) */
    double contentH = 0;            /* BLOCK 自绘页内容总高 */
    int index = -1;                 /* CHANGE: select/radio 选项下标 */
    int checked = -1;               /* CHANGE: checkbox/toggle/radio 是否选中 (0/1) */
    std::string inputId;
    std::string value;
};

bool VmCreate(WinVm* vm, const std::string& source, const std::string& chunkName,
              std::string* err, int timeoutMs, const std::atomic<bool>* cancel);
void VmClose(WinVm* vm);
/* 执行一轮统计：成功返回 true（指令写入 out.block/rows）；失败 out.error 带原因。 */
bool VmRun(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
           const std::atomic<bool>* cancel, ChartData* out);
/* 执行一轮交互回调 on_event(ev, view, draw)：脚本没定义 on_event 时直接返回 true (不产指令)。 */
bool VmRunEvent(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
                const std::atomic<bool>* cancel, const EventInput& ev, ChartData* out);
/* search.run / search.set 的宿主实现注入（由 lua_chart.cpp 提供, 内部 ui.post 回 UI 线程调 chainSet） */
using SearchRunner = bool (*)(void* user, uint64_t token, const std::string& chain,
                              bool execute, std::string* err);
void SetSearchRunner(SearchRunner fn, void* user);
/* files.select(idOrIds[, op]) 的宿主实现注入（由 lua_chart.cpp 提供, 内部 ui.post 回 UI 线程调 window.select:
   与鼠标点选列表行同一落点 -> 写引擎选中集 / 刷新预览面板 / 整窗重绘; idsJson 为整数数组 JSON） */
using SelectRunner = bool (*)(void* user, uint64_t token, const std::string& idsJson,
                              const std::string& op, std::string* err);
void SetSelectRunner(SelectRunner fn, void* user);
/* files.batch 长扫描进度上报注入（由 lua_chart.cpp 提供）: 超过 ~120ms 的扫描按节流把已扫行数带回,
   插件在自绘画布上画进度占位并 Repaint; done/total = 结果集行数 */
using ProgressRunner = void (*)(void* user, uint64_t token, const std::string& label,
                                long long done, long long total);
void SetProgressRunner(ProgressRunner fn, void* user);

} // namespace lc
