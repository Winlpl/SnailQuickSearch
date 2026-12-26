/*
 * lua_vm.cpp — 「Lua 图表」的 Lua 沙箱与脚本绑定
 *
 * 单线程单状态机：一个 lua_State 承载一次脚本从加载到统计的全过程，统计状态（counts 等表）
 * 就是这次运行里的普通 Lua 值 —— 每窗口常驻 VM（lua_chart.cpp 管生命周期），不跨线程。
 *
 * 脚本 API：
 *   files.count() / files.get(i[, fields]) / files.each(fn[, fields])  当前结果集只读视图（行号 0 起）；
 *      fields 可选逗号分隔字段名（省略=全字段；指定后只读所需列，统计更快）
 *   files.batch(start, count, fields)              原生批量列扫: 返回 { n, start, total, <field>=数组 }，
 *      字段逗号分隔 id/index/isdir/size/mtime/ctime/atime/attr/rating/name/folder/ext/path (只取所需列, 全量 600 万行秒级)
 *   files.progress(label)                          (可选) 进度占位标题; 缺省“正在运行 <脚本名>…”; 任意脚本跑超 ~120ms 自动显示进度
 *   files.select(fileIdOrIds[, op])                像点选列表行一样选中并触发预览（支持单个 ID 或 ID 数组；op=替换/追加/移除）
 *   f 字段: id/index/name/path/folder/size/mtime/ctime/atime/attr/rating/isdir/ext
 *   view: width/height/rowWidth/rowHeight/headerWidth/headerHeight/scrollY（DIP；每轮由宿主几何刷新）
 *   fmt.size(n) / fmt.time(ms[, format]) / fmt.now() / fmt.clock() / fmt.timeOffset() /
 *   fmt.num(n[, decimals]) / fmt.pct(part,total[,decimals]) / fmt.clip(s,maxPx) / fmt.width(s)
 *   draw.rect/line/polyline/circle/pie/text/clip/unclip(...)  整块图表指令（clip/unclip 局部裁剪，漏写 unclip 自动补齐）
 *   draw.row(fileId):rect(...) 等                  行级指令（坐标原点 = 行矩形左上）
 *       行句柄支持 d:rect(...) 冒号调用与 d.rect(...) 点调用两种写法
 *   style: { color="accent|#RRGGBB|#AARRGGBB|…", alpha=0..1, fill=bool, width, radius, closed=bool,
 *            size="tiny|dim|row", align="left|center|right" }
 *
 * 安全边界：沙箱只开 base(去 load/dofile/loadfile/require)/string/table/math/utf8；
 *   分配器 128MB 上限；指令数 hook 每 10k 条检查超时/取消；指令/文本/折线点上限超限抛错。
 */
#include "lua_chart.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include "xunjieso.h"

namespace lc {
namespace {

struct LuaMem {
    size_t used = 0;
    size_t limit = kMaxMemBytes;
};

void* LuaAlloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    LuaMem* m = static_cast<LuaMem*>(ud);
    if (nsize == 0) {
        if (ptr) {
            m->used -= osize;
            std::free(ptr);
        }
        return nullptr;
    }
    if (!ptr) {
        if (m->used + nsize > m->limit) return nullptr;
        void* np = std::malloc(nsize);
        if (np) m->used += nsize;
        return np;
    }
    if (nsize > osize && m->used + (nsize - osize) > m->limit) return nullptr;
    void* np = std::realloc(ptr, nsize);
    if (np) m->used = m->used - osize + nsize;
    return np;
}

/* 长任务进度节流上报 (定义在文件后部): 任何脚本跑超 ~120ms 都自动画进度, 不依赖是否用 files.batch */
void TickProgress(WinVm* vm);

void LuaHook(lua_State* L, lua_Debug*) {
    WinVm* vm = *static_cast<WinVm**>(lua_getextraspace(L));
    if (!vm) return;
    if (vm->cancel && vm->cancel->load(std::memory_order_relaxed))
        luaL_error(L, "统计已取消");
    if (vm->deadline.time_since_epoch().count() != 0 &&
        std::chrono::steady_clock::now() > vm->deadline)
        luaL_error(L, "脚本超时");
    TickProgress(vm);
}

WinVm* VmOf(lua_State* L) {
    return static_cast<WinVm*>(lua_touserdata(L, lua_upvalueindex(1)));
}

void SetTableFn(lua_State* L, WinVm* vm, int tableIdx, const char* name, lua_CFunction fn) {
    tableIdx = lua_absindex(L, tableIdx);
    lua_pushlightuserdata(L, vm);
    lua_pushcclosure(L, fn, 1);
    lua_setfield(L, tableIdx, name);
}

/* ---------------- style / color ---------------- */

struct ColorName { const char* name; uint8_t slot; };
const ColorName kColorNames[] = {
    {"accent", 0}, {"accent2", 1}, {"text", 2}, {"textDim", 3}, {"textFaint", 4},
    {"panel", 5}, {"panel2", 6}, {"border", 7}, {"borderStrong", 8}, {"ok", 9},
    {"err", 10}, {"warn", 11}, {"hl", 12}, {"driveTrack", 13}, {"bg1", 14},
    {"bg2", 15}, {"accentSoft", 16}, {"zebra", 17},
};

bool ParseHexColor(const char* s, uint32_t* out) {
    if (!s || s[0] != '#') return false;
    const size_t n = std::strlen(s);
    if (n != 7 && n != 9) return false;
    uint32_t v = 0;
    for (size_t i = 1; i < n; ++i) {
        const char c = s[i];
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        if (d < 0) return false;
        v = (v << 4) | uint32_t(d);
    }
    *out = (n == 7) ? (0xFF000000u | v) : v;
    return true;
}

float CheckFinite(lua_State* L, int idx, const char* what) {
    if (!lua_isnumber(L, idx)) luaL_error(L, "参数 %s 必须是数字", what);
    const double v = lua_tonumber(L, idx);
    if (!(v == v) || v > 1e9 || v < -1e9) luaL_error(L, "参数 %s 不是有效数字", what);
    return float(v);
}

CmdStyle ParseStyle(lua_State* L, int idx) {
    CmdStyle st;
    if (lua_isnoneornil(L, idx)) return st;
    if (!lua_istable(L, idx)) luaL_error(L, "style 参数必须是表");
    idx = lua_absindex(L, idx);

    lua_getfield(L, idx, "color");
    if (!lua_isnil(L, -1)) {
        const char* cs = luaL_checkstring(L, -1);
        if (cs[0] == '#') {
            uint32_t argb = 0;
            if (!ParseHexColor(cs, &argb)) luaL_error(L, "颜色格式非法: %s", cs);
            st.color.semantic = false;
            st.color.argb = argb;
        } else {
            int slot = -1;
            for (int i = 0; i < int(sizeof(kColorNames) / sizeof(kColorNames[0])); ++i)
                if (std::strcmp(cs, kColorNames[i].name) == 0) { slot = kColorNames[i].slot; break; }
            if (slot < 0) luaL_error(L, "未知颜色名: %s", cs);
            st.color.semantic = true;
            st.color.slot = uint8_t(slot);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "alpha");
    if (!lua_isnil(L, -1)) {
        if (!lua_isnumber(L, -1)) luaL_error(L, "alpha 必须是数字");
        const double a = lua_tonumber(L, -1);
        if (!(a >= 0.0 && a <= 1.0)) luaL_error(L, "alpha 必须在 0~1 之间");
        st.alpha = float(a);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "fill");
    if (!lua_isnil(L, -1)) {
        if (!lua_isboolean(L, -1)) luaL_error(L, "fill 必须是布尔值");
        st.fill = lua_toboolean(L, -1) != 0;
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "width");
    if (!lua_isnil(L, -1)) {
        if (!lua_isnumber(L, -1)) luaL_error(L, "width 必须是数字");
        const double w = lua_tonumber(L, -1);
        if (!(w > 0.0)) luaL_error(L, "width 必须大于 0");
        st.width = float(w);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "radius");
    if (!lua_isnil(L, -1)) {
        if (!lua_isnumber(L, -1)) luaL_error(L, "radius 必须是数字");
        const double r = lua_tonumber(L, -1);
        if (!(r >= 0.0)) luaL_error(L, "radius 不能为负");
        st.radius = float(r);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "size");
    if (!lua_isnil(L, -1)) {
        const char* zs = luaL_checkstring(L, -1);
        if (std::strcmp(zs, "tiny") == 0) st.fontSlot = 0;
        else if (std::strcmp(zs, "dim") == 0) st.fontSlot = 1;
        else if (std::strcmp(zs, "row") == 0) st.fontSlot = 2;
        else luaL_error(L, "size 只接受 tiny/dim/row");
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "align");
    if (!lua_isnil(L, -1)) {
        const char* es = luaL_checkstring(L, -1);
        if (std::strcmp(es, "left") == 0) st.align = 0;
        else if (std::strcmp(es, "center") == 0) st.align = 1;
        else if (std::strcmp(es, "right") == 0) st.align = 2;
        else luaL_error(L, "align 只接受 left/center/right");
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "closed");
    if (!lua_isnil(L, -1)) {
        if (!lua_isboolean(L, -1)) luaL_error(L, "closed 必须是布尔值");
        st.closed = lua_toboolean(L, -1) != 0;
    }
    lua_pop(L, 1);
    return st;
}

/* AddCommand 的 fileId 哨兵: -2 = 顶部表头带 (draw.header.*), -1 = 整块画布, >=0 = 行级画布 */
constexpr int kHeaderCanvas = -2;

void AddCommand(lua_State* L, WinVm* vm, int fileId, Cmd&& cmd) {
    if (!vm->block || !vm->rows || !vm->header) luaL_error(L, "draw 只能在 on_search / on_event 内调用");
    if (++vm->cmdTotal > kMaxCmdTotal)
        luaL_error(L, "绘图指令超过上限 (%d)", kMaxCmdTotal);
    if (fileId == kHeaderCanvas) {
        vm->header->push_back(std::move(cmd));
    } else if (fileId >= 0) {
        if (vm->rows->find(fileId) == vm->rows->end() &&
            int(vm->rows->size()) >= kMaxRowFiles)
            luaL_error(L, "行级绘图涉及的文件超过上限 (%d)", kMaxRowFiles);
        (*vm->rows)[fileId].push_back(std::move(cmd));
    } else {
        vm->block->push_back(std::move(cmd));
    }
}

/* ---------------- draw 指令实现 ---------------- */

void DoRect(lua_State* L, WinVm* vm, int fid, int base) {
    Cmd cmd;
    cmd.kind = CmdKind::Rect;
    cmd.a = CheckFinite(L, base + 0, "x");
    cmd.b = CheckFinite(L, base + 1, "y");
    cmd.c = CheckFinite(L, base + 2, "w");
    cmd.d = CheckFinite(L, base + 3, "h");
    cmd.style = ParseStyle(L, base + 4);
    AddCommand(L, vm, fid, std::move(cmd));
}

void DoLine(lua_State* L, WinVm* vm, int fid, int base) {
    Cmd cmd;
    cmd.kind = CmdKind::Line;
    cmd.a = CheckFinite(L, base + 0, "x1");
    cmd.b = CheckFinite(L, base + 1, "y1");
    cmd.c = CheckFinite(L, base + 2, "x2");
    cmd.d = CheckFinite(L, base + 3, "y2");
    cmd.style = ParseStyle(L, base + 4);
    cmd.style.fill = false;
    AddCommand(L, vm, fid, std::move(cmd));
}

void DoPolyline(lua_State* L, WinVm* vm, int fid, int base) {
    luaL_checktype(L, base, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, base);
    if (n < 2 || (n & 1)) luaL_error(L, "polyline 需要偶数个坐标 (x,y 成对)");
    const lua_Integer pc = n / 2;
    if (pc > kMaxPolyPoints) luaL_error(L, "折线点数超过上限 (%d)", kMaxPolyPoints);
    Cmd cmd;
    cmd.kind = CmdKind::Polyline;
    cmd.pts.reserve(size_t(n));
    for (lua_Integer k = 1; k <= n; ++k) {
        lua_geti(L, base, k);
        if (!lua_isnumber(L, -1)) luaL_error(L, "polyline 坐标必须是数字");
        const double v = lua_tonumber(L, -1);
        if (!(v == v) || v > 1e9 || v < -1e9) luaL_error(L, "polyline 坐标不是有效数字");
        cmd.pts.push_back(float(v));
        lua_pop(L, 1);
    }
    cmd.style = ParseStyle(L, base + 1);
    cmd.style.fill = false;
    AddCommand(L, vm, fid, std::move(cmd));
}

void DoCircle(lua_State* L, WinVm* vm, int fid, int base) {
    Cmd cmd;
    cmd.kind = CmdKind::Circle;
    cmd.a = CheckFinite(L, base + 0, "cx");
    cmd.b = CheckFinite(L, base + 1, "cy");
    cmd.c = CheckFinite(L, base + 2, "r");
    if (cmd.c <= 0) luaL_error(L, "circle 半径必须大于 0");
    cmd.style = ParseStyle(L, base + 3);
    AddCommand(L, vm, fid, std::move(cmd));
}

void DoPie(lua_State* L, WinVm* vm, int fid, int base) {
    Cmd cmd;
    cmd.kind = CmdKind::Pie;
    cmd.a = CheckFinite(L, base + 0, "cx");
    cmd.b = CheckFinite(L, base + 1, "cy");
    cmd.c = CheckFinite(L, base + 2, "r");
    if (cmd.c <= 0) luaL_error(L, "pie 半径必须大于 0");
    cmd.d = CheckFinite(L, base + 3, "startDeg");
    cmd.e = CheckFinite(L, base + 4, "sweepDeg");
    cmd.style = ParseStyle(L, base + 5);
    AddCommand(L, vm, fid, std::move(cmd));
}

void DoText(lua_State* L, WinVm* vm, int fid, int base) {
    Cmd cmd;
    cmd.kind = CmdKind::Text;
    cmd.a = CheckFinite(L, base + 0, "x");
    cmd.b = CheckFinite(L, base + 1, "y");
    size_t len = 0;
    const char* s = luaL_checklstring(L, base + 2, &len);
    if (len > size_t(kMaxTextBytes)) luaL_error(L, "文本超过上限 (%d 字节)", kMaxTextBytes);
    cmd.text.assign(s, len);
    cmd.style = ParseStyle(L, base + 3);
    AddCommand(L, vm, fid, std::move(cmd));
}

/* draw.icon(fileId, x, y, size) / 行作用柄 d:icon(x, y, size): 系统文件图标 (DIP)。 */
void DoIconOn(lua_State* L, WinVm* vm, int canvas, int fid, int base) {
    if (fid < 0) luaL_error(L, "icon 需要有效的文件 ID");
    Cmd cmd;
    cmd.kind = CmdKind::Icon;
    cmd.a = CheckFinite(L, base + 0, "icon x");
    cmd.b = CheckFinite(L, base + 1, "icon y");
    cmd.c = CheckFinite(L, base + 2, "icon size");
    if (cmd.c <= 0 || cmd.c > 256) luaL_error(L, "icon 尺寸必须在 0~256 之间");
    cmd.iconFileId = fid;
    AddCommand(L, vm, canvas, std::move(cmd));
}

int LDrawIcon(lua_State* L) {
    if (!lua_isnumber(L, 1)) luaL_error(L, "draw.icon(fileId, x, y, size) 需要整数文件 ID");
    const lua_Integer fid = luaL_checkinteger(L, 1);
    if (fid < 0 || fid > 0x7FFFFFFF) luaL_error(L, "draw.icon 文件 ID 无效");
    DoIconOn(L, VmOf(L), -1, int(fid), 2);
    return 0;
}

void DoInput(lua_State* L, WinVm* vm, int fid, int base) {
    if (!lua_istable(L, base)) luaL_error(L, "draw.input 需要表参数 { id=, x=, y=, w=, h= }");
    base = lua_absindex(L, base);
    Cmd cmd;
    cmd.kind = CmdKind::Input;
    lua_getfield(L, base, "id");
    if (!lua_isstring(L, -1)) luaL_error(L, "input.id 必须是字符串");
    size_t idLen = 0;
    const char* idStr = lua_tolstring(L, -1, &idLen);
    if (idLen == 0 || idLen > 64) luaL_error(L, "input.id 长度必须在 1~64 字节");
    cmd.text.assign(idStr, idLen);
    lua_pop(L, 1);
    lua_getfield(L, base, "x"); cmd.a = lua_isnumber(L, -1) ? CheckFinite(L, lua_gettop(L), "input.x") : 0.0f; lua_pop(L, 1);
    lua_getfield(L, base, "y"); cmd.b = lua_isnumber(L, -1) ? CheckFinite(L, lua_gettop(L), "input.y") : 0.0f; lua_pop(L, 1);
    lua_getfield(L, base, "w");
    if (!lua_isnumber(L, -1)) luaL_error(L, "input.w 必须是数字");
    cmd.c = CheckFinite(L, lua_gettop(L), "input.w");
    lua_pop(L, 1);
    lua_getfield(L, base, "h");
    if (!lua_isnumber(L, -1)) luaL_error(L, "input.h 必须是数字");
    cmd.d = CheckFinite(L, lua_gettop(L), "input.h");
    lua_pop(L, 1);
    if (cmd.c <= 0 || cmd.d <= 0) luaL_error(L, "input 的宽高必须大于 0");
    lua_getfield(L, base, "value");
    if (lua_isstring(L, -1)) {
        size_t n = 0;
        const char* s = lua_tolstring(L, -1, &n);
        if (n > 512) luaL_error(L, "input.value 超过上限 (512 字节)");
        cmd.value.assign(s, n);
        cmd.valueSet = true;
    } else if (!lua_isnil(L, -1)) {
        luaL_error(L, "input.value 必须是字符串");
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "placeholder");
    if (lua_isstring(L, -1)) {
        size_t n = 0;
        const char* s = lua_tolstring(L, -1, &n);
        if (n > 512) luaL_error(L, "input.placeholder 超过上限 (512 字节)");
        cmd.placeholder.assign(s, n);
    } else if (!lua_isnil(L, -1)) {
        luaL_error(L, "input.placeholder 必须是字符串");
    }
    lua_pop(L, 1);
    lua_getfield(L, base, "readonly");
    if (lua_isboolean(L, -1) && lua_toboolean(L, -1)) cmd.flags |= 1;
    lua_pop(L, 1);
    lua_getfield(L, base, "frameless");
    if (lua_isboolean(L, -1) && lua_toboolean(L, -1)) cmd.flags |= 2;
    lua_pop(L, 1);
    AddCommand(L, vm, fid, std::move(cmd));
}

void DoDrawOp(lua_State* L, WinVm* vm, int fid, int op, int base) {
    switch (op) {
    case 0: DoRect(L, vm, fid, base); break;
    case 1: DoLine(L, vm, fid, base); break;
    case 2: DoPolyline(L, vm, fid, base); break;
    case 3: DoCircle(L, vm, fid, base); break;
    case 4: DoPie(L, vm, fid, base); break;
    case 5: DoText(L, vm, fid, base); break;
    case 6: DoInput(L, vm, fid, base); break;
    default: luaL_error(L, "未知绘图指令");
    }
}

int LDrawRect(lua_State* L) { DoRect(L, VmOf(L), -1, 1); return 0; }
int LDrawLine(lua_State* L) { DoLine(L, VmOf(L), -1, 1); return 0; }
int LDrawPolyline(lua_State* L) { DoPolyline(L, VmOf(L), -1, 1); return 0; }
int LDrawCircle(lua_State* L) { DoCircle(L, VmOf(L), -1, 1); return 0; }
int LDrawPie(lua_State* L) { DoPie(L, VmOf(L), -1, 1); return 0; }
int LDrawText(lua_State* L) { DoText(L, VmOf(L), -1, 1); return 0; }
int LDrawInput(lua_State* L) { DoInput(L, VmOf(L), -1, 1); return 0; }

/* draw.content(h): 声明整块自绘页内容总高 (DIP)。>0 时宿主按内容坐标 1:1 绘制并出滚动条,
   不再按视口缩放; 不调用 = 旧行为 (整页缩放适配)。 */
int LDrawContent(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (!lua_isnumber(L, 1)) luaL_error(L, "draw.content(h) 需要内容总高 (数字, DIP)");
    const lua_Number h = lua_tonumber(L, 1);
    if (!(h >= 0 && h <= 1000000)) luaL_error(L, "draw.content 高度必须在 0~1000000 之间");
    vm->contentH = h;
    vm->viewport = false;
    return 0;
}

/* draw.viewport(h): 声明视口虚拟长页 (DIP, 支持到 1e9)。宿主仍出滚动条, 但绘制坐标恒为
   视口本地坐标 (原点 = 列表区左上, 不随滚动偏移平移); 脚本配合 view.scrollY 只画可见区,
   用于百万行/数亿像素的实时虚表, 避免 float 大坐标精度丢失。 */
int LDrawViewport(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (!lua_isnumber(L, 1)) luaL_error(L, "draw.viewport(h) 需要内容总高 (数字, DIP)");
    const lua_Number h = lua_tonumber(L, 1);
    if (!(h >= 0 && h <= 1000000000)) luaL_error(L, "draw.viewport 高度必须在 0~1000000000 之间");
    vm->contentH = h;
    vm->viewport = h > 0;
    return 0;
}

/* draw.clip(x,y,w,h) / draw.unclip(): 透传宿主裁剪栈（仅整块画布；漏写 unclip 由 FinishRun 自动补齐） */
constexpr int kMaxClipDepth = 32;

int LDrawClip(lua_State* L) {
    WinVm* vm = VmOf(L);
    Cmd cmd;
    cmd.kind = CmdKind::ClipPush;
    cmd.a = CheckFinite(L, 1, "clip x");
    cmd.b = CheckFinite(L, 2, "clip y");
    cmd.c = CheckFinite(L, 3, "clip w");
    cmd.d = CheckFinite(L, 4, "clip h");
    if (cmd.c <= 0 || cmd.d <= 0) luaL_error(L, "draw.clip 的宽高必须大于 0");
    if (vm->clipDepth >= kMaxClipDepth)
        luaL_error(L, "draw.clip 嵌套超过上限 (%d 层)", kMaxClipDepth);
    AddCommand(L, vm, -1, std::move(cmd));
    vm->clipDepth++;
    return 0;
}

int LDrawUnclip(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (vm->clipDepth <= 0) luaL_error(L, "draw.unclip 没有配对的 draw.clip");
    Cmd cmd;
    cmd.kind = CmdKind::ClipPop;
    AddCommand(L, vm, -1, std::move(cmd));
    vm->clipDepth--;
    return 0;
}

/* ---------------- 常用表单控件 (draw.select/checkbox/radio/toggle/slider/spin) ---------------- */

std::string JsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else {
                o.push_back(char(c));
            }
        }
    }
    return o;
}

std::string NumText(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}

void DoControl(lua_State* L, WinVm* vm, int fid, int base, int kind) {
    base = lua_absindex(L, base);
    Cmd cmd;
    cmd.kind = CmdKind::Control;
    cmd.ctrl = kind;
    lua_getfield(L, base, "id");
    if (!lua_isstring(L, -1)) luaL_error(L, "控件 id 必须是字符串");
    size_t idLen = 0;
    const char* idStr = lua_tolstring(L, -1, &idLen);
    if (idLen == 0 || idLen > 64) luaL_error(L, "控件 id 长度必须在 1~64 字节");
    cmd.text.assign(idStr, idLen);
    lua_pop(L, 1);
    lua_getfield(L, base, "x");
    cmd.a = lua_isnumber(L, -1) ? CheckFinite(L, lua_gettop(L), "控件 x") : 0.0f;
    lua_pop(L, 1);
    lua_getfield(L, base, "y");
    cmd.b = lua_isnumber(L, -1) ? CheckFinite(L, lua_gettop(L), "控件 y") : 0.0f;
    lua_pop(L, 1);
    lua_getfield(L, base, "w");
    if (!lua_isnumber(L, -1)) luaL_error(L, "控件 w 必须是数字");
    cmd.c = CheckFinite(L, lua_gettop(L), "控件 w");
    lua_pop(L, 1);
    lua_getfield(L, base, "h");
    if (!lua_isnumber(L, -1)) luaL_error(L, "控件 h 必须是数字");
    cmd.d = CheckFinite(L, lua_gettop(L), "控件 h");
    lua_pop(L, 1);
    if (cmd.c <= 0 || cmd.d <= 0) luaL_error(L, "控件宽高必须大于 0");

    lua_getfield(L, base, "value");
    if (lua_isstring(L, -1)) {
        size_t n = 0;
        const char* s = lua_tolstring(L, -1, &n);
        if (n > 512) luaL_error(L, "控件 value 超过上限 (512 字节)");
        cmd.value.assign(s, n);
        cmd.valueSet = true;
    } else if (lua_isboolean(L, -1)) {
        cmd.value = lua_toboolean(L, -1) ? "1" : "0";
        cmd.valueSet = true;
    } else if (lua_isnumber(L, -1)) {
        cmd.value = NumText(lua_tonumber(L, -1));
        cmd.valueSet = true;
    } else if (!lua_isnil(L, -1)) {
        luaL_error(L, "控件 value 必须是字符串/数字/布尔");
    }
    lua_pop(L, 1);

    lua_getfield(L, base, "label");
    if (lua_isstring(L, -1)) {
        size_t n = 0;
        const char* s = lua_tolstring(L, -1, &n);
        if (n > 512) luaL_error(L, "控件 label 超过上限 (512 字节)");
        cmd.label.assign(s, n);
    } else if (!lua_isnil(L, -1)) {
        luaL_error(L, "控件 label 必须是字符串");
    }
    lua_pop(L, 1);

    int flags = 0;
    const struct { const char* name; int bit; } kBools[] = {
        {"readonly", 1}, {"frameless", 2}, {"disabled", 4}, {"editable", 8}, {"horizontal", 16}
    };
    for (const auto& b : kBools) {
        lua_getfield(L, base, b.name);
        if (lua_isboolean(L, -1)) {
            if (lua_toboolean(L, -1)) flags |= b.bit;
        } else if (!lua_isnil(L, -1)) {
            lua_pop(L, 1);
            luaL_error(L, "控件 %s 必须是布尔值", b.name);
        }
        lua_pop(L, 1);
    }
    cmd.flags = flags;

    if (kind == XJS_CONTROL_SELECT || kind == XJS_CONTROL_RADIO) {
        lua_getfield(L, base, "options");
        if (!lua_istable(L, -1)) luaL_error(L, "下拉框/单选组需要 options 数组");
        const lua_Integer n = luaL_len(L, -1);
        if (n <= 0) luaL_error(L, "控件 options 不能为空");
        if (n > 256) luaL_error(L, "控件 options 项数不能超过 256");
        std::string js = "[";
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, -1, i);
            size_t sl = 0;
            const char* sv = lua_tolstring(L, -1, &sl);
            if (!sv || sl > 256) luaL_error(L, "options 每项必须是字符串/数字且不超过 256 字节");
            std::string item(sv, sl);
            if (!cmd.valueSet && i == 1) cmd.value = item;   /* 没给 value 默认选第一项 (不算显式 value, 不强制回写) */
            if (i > 1) js += ",";
            js += "\"" + JsonEscape(item) + "\"";
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        js += "]";
        cmd.options = js;
    } else if (kind == XJS_CONTROL_SLIDER || kind == XJS_CONTROL_SPIN) {
        auto readNum = [&](const char* name, double def) -> double {
            lua_getfield(L, base, name);
            const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : def;
            lua_pop(L, 1);
            return v;
        };
        double mn = readNum("min", 0.0);
        double mx = readNum("max", 100.0);
        double st = readNum("step", 1.0);
        double dec = readNum("decimals", 0.0);
        if (!(st > 0)) st = 1.0;
        cmd.options = "{\"min\":" + NumText(mn) + ",\"max\":" + NumText(mx) +
                      ",\"step\":" + NumText(st) + ",\"decimals\":" + NumText(dec) + "}";
    }
    AddCommand(L, vm, fid, std::move(cmd));
}

int LDrawSelect(lua_State* L) { DoControl(L, VmOf(L), -1, 1, XJS_CONTROL_SELECT); return 0; }
int LDrawCheckbox(lua_State* L) { DoControl(L, VmOf(L), -1, 1, XJS_CONTROL_CHECKBOX); return 0; }
int LDrawRadio(lua_State* L) { DoControl(L, VmOf(L), -1, 1, XJS_CONTROL_RADIO); return 0; }
int LDrawToggle(lua_State* L) { DoControl(L, VmOf(L), -1, 1, XJS_CONTROL_TOGGLE); return 0; }
int LDrawSlider(lua_State* L) { DoControl(L, VmOf(L), -1, 1, XJS_CONTROL_SLIDER); return 0; }
int LDrawSpin(lua_State* L) { DoControl(L, VmOf(L), -1, 1, XJS_CONTROL_SPIN); return 0; }

/* 行作用柄方法：upvalue 1 = WinVm*，2 = fileId，3 = opcode（0..7，7 = icon）。
   支持 d:rect(...)（arg1 = 句柄表）与 d.rect(...)（arg1 = 首参）两种调用。 */
int LRowMethod(lua_State* L) {
    WinVm* vm = VmOf(L);
    const int fid = int(lua_tointeger(L, lua_upvalueindex(2)));
    const int op = int(lua_tointeger(L, lua_upvalueindex(3)));
    int base = 1;
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "__row_handle");
        const bool self = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        if (self) base = 2;
    }
    if (op == 7) {
        DoIconOn(L, vm, fid, fid, base);
        return 0;
    }
    DoDrawOp(L, vm, fid, op, base);
    return 0;
}

int LDrawRow(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (!lua_isnumber(L, 1)) luaL_error(L, "draw.row(fileId) 需要整数文件 ID");
    const lua_Integer fid = luaL_checkinteger(L, 1);
    if (fid < 0) luaL_error(L, "draw.row(fileId) 文件 ID 无效");
    lua_newtable(L);
    const int tbl = lua_absindex(L, -1);
    struct Method { const char* name; int op; };
    static const Method kMethods[] = {
        {"rect", 0}, {"line", 1}, {"polyline", 2}, {"circle", 3}, {"pie", 4}, {"text", 5},
        {"input", 6}, {"icon", 7},
    };
    for (const Method& m : kMethods) {
        lua_pushlightuserdata(L, vm);
        lua_pushinteger(L, fid);
        lua_pushinteger(L, m.op);
        lua_pushcclosure(L, &LRowMethod, 3);
        lua_setfield(L, tbl, m.name);
    }
    lua_pushboolean(L, 1);
    lua_setfield(L, tbl, "__row_handle");
    return 1;
}

/* ---------------- files 绑定 ---------------- */

enum FKind { F_ID, F_INDEX, F_ISDIR, F_SIZE, F_MTIME, F_CTIME, F_ATIME, F_ATTR, F_RATING,
             F_NAME, F_FOLDER, F_EXT, F_PATH, F_COUNT };
const char* const kFieldNames[F_COUNT] = {
    "id", "index", "isdir", "size", "mtime", "ctime", "atime", "attr", "rating",
    "name", "folder", "ext", "path",
};

/* 解析逗号分隔字段列表 → 掩码（files.get/each 与 files.batch 共用同一字段口径与校验）。
   defFields = nullptr 表示省略参数时默认全字段；返回选中字段数。 */
int ParseFieldMask(lua_State* L, int idx, const char* apiName, const char* defFields,
                   bool mask[F_COUNT]) {
    for (int i = 0; i < F_COUNT; ++i) mask[i] = false;
    std::string fs;
    if (lua_isnoneornil(L, idx)) {
        if (!defFields) {
            for (int i = 0; i < F_COUNT; ++i) mask[i] = true;
            return F_COUNT;
        }
        fs = defFields;
    } else {
        fs = luaL_checkstring(L, idx);
    }
    int wantN = 0;
    size_t pos = 0;
    while (pos <= fs.size()) {
        const size_t comma = fs.find(',', pos);
        const size_t end = comma == std::string::npos ? fs.size() : comma;
        size_t a = pos, b = end;
        while (a < b && (fs[a] == ' ' || fs[a] == '\t')) ++a;
        while (b > a && (fs[b - 1] == ' ' || fs[b - 1] == '\t')) --b;
        if (b > a) {
            const std::string part = fs.substr(a, b - a);
            int k = -1;
            for (int i = 0; i < F_COUNT; ++i)
                if (part == kFieldNames[i]) { k = i; break; }
            if (k < 0) luaL_error(L, "%s 未知字段: %s", apiName, part.c_str());
            if (!mask[k]) { mask[k] = true; ++wantN; }
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (wantN == 0) luaL_error(L, "%s 至少需要一个字段", apiName);
    return wantN;
}

void PushRowFields(lua_State* L, WinVm* vm, int tbl, int rowIndex, const bool mask[F_COUNT]) {
    tbl = lua_absindex(L, tbl);
    if (rowIndex + 1 > vm->progressDone) vm->progressDone = rowIndex + 1;   /* 通用进度: 已扫到第几行 */
    const int fid = vm->result ? xjs_result_GetFileId(vm->result, rowIndex) : -1;
    const bool valid = fid >= 0 && vm->eng != nullptr;
    auto pushStr = [&](const char* key, const char* s) {
        lua_pushstring(L, s ? s : "");
        lua_setfield(L, tbl, key);
    };
    if (mask[F_ID]) { lua_pushinteger(L, fid); lua_setfield(L, tbl, "id"); }
    if (mask[F_INDEX]) { lua_pushinteger(L, rowIndex); lua_setfield(L, tbl, "index"); }
    if (mask[F_NAME]) pushStr("name", valid ? xjs_db_GetName(vm->eng, fid) : "");
    if (mask[F_PATH]) pushStr("path", valid ? xjs_db_GetPath(vm->eng, fid) : "");
    if (mask[F_FOLDER]) pushStr("folder", valid ? xjs_db_GetParentDirectory(vm->eng, fid) : "");
    if (mask[F_EXT]) pushStr("ext", valid ? xjs_db_GetFileExt(vm->eng, fid) : "");
    if (mask[F_SIZE]) { lua_pushinteger(L, valid ? xjs_db_GetFileSize(vm->eng, fid) : 0); lua_setfield(L, tbl, "size"); }
    if (mask[F_MTIME]) { lua_pushinteger(L, valid ? xjs_db_GetModifyTime(vm->eng, fid) : 0); lua_setfield(L, tbl, "mtime"); }
    if (mask[F_CTIME]) { lua_pushinteger(L, valid ? xjs_db_GetCreateTime(vm->eng, fid) : 0); lua_setfield(L, tbl, "ctime"); }
    if (mask[F_ATIME]) { lua_pushinteger(L, valid ? xjs_db_GetAccessTime(vm->eng, fid) : 0); lua_setfield(L, tbl, "atime"); }
    if (mask[F_ATTR]) { lua_pushinteger(L, valid ? xjs_db_GetFileAttributes(vm->eng, fid) : 0); lua_setfield(L, tbl, "attr"); }
    if (mask[F_RATING]) { lua_pushinteger(L, valid ? xjs_db_GetRating(vm->eng, fid) : 0); lua_setfield(L, tbl, "rating"); }
    if (mask[F_ISDIR]) { lua_pushboolean(L, valid && xjs_db_IsDir(vm->eng, fid)); lua_setfield(L, tbl, "isdir"); }
}

int LFilesCount(lua_State* L) {
    WinVm* vm = VmOf(L);
    lua_pushinteger(L, vm->count);
    return 1;
}

int LFilesGet(lua_State* L) {
    WinVm* vm = VmOf(L);
    const lua_Integer i = luaL_checkinteger(L, 1);
    if (i < 0 || i >= vm->count) return 0;   /* nil */
    bool mask[F_COUNT];
    ParseFieldMask(L, 2, "files.get", nullptr, mask);
    lua_newtable(L);
    PushRowFields(L, vm, lua_gettop(L), int(i), mask);
    return 1;
}

/* C 侧批量循环每段自查超时/取消：不依赖 Lua 指令计数 hook（回调为 C 函数或灌表纯 C 段时 hook 不会触发） */
void CheckRunLimits(lua_State* L, WinVm* vm) {
    if (vm->cancel && vm->cancel->load(std::memory_order_relaxed))
        luaL_error(L, "统计已取消");
    if (vm->deadline.time_since_epoch().count() != 0 &&
        std::chrono::steady_clock::now() > vm->deadline)
        luaL_error(L, "脚本超时");
}

int LFilesEach(lua_State* L) {
    WinVm* vm = VmOf(L);
    luaL_checktype(L, 1, LUA_TFUNCTION);
    bool mask[F_COUNT];
    ParseFieldMask(L, 2, "files.each", nullptr, mask);
    if (vm->count <= 0) return 0;
    lua_newtable(L);
    const int tbl = lua_absindex(L, -1);
    for (int i = 0; i < vm->count; ++i) {
        if ((i & 1023) == 0) { CheckRunLimits(L, vm); TickProgress(vm); }
        PushRowFields(L, vm, tbl, i, mask);
        lua_pushvalue(L, 1);     /* function */
        lua_pushvalue(L, tbl);   /* f 表（复用：只读快照，回调内不要保存它） */
        if (lua_pcall(L, 1, 0, 0) != LUA_OK) return lua_error(L);
    }
    return 0;
}

/* ---------------- fmt 绑定 ---------------- */

int LFmtSize(lua_State* L) {
    const long long n = static_cast<long long>(luaL_checknumber(L, 1));
    char buf[64];
    if (n < 1024) {
        std::snprintf(buf, sizeof(buf), "%lld B", n);
    } else {
        static const char* const kUnits[] = {"KB", "MB", "GB", "TB", "PB"};
        double d = double(n);
        int u = -1;
        while (d >= 1024.0 && u < 4) {
            d /= 1024.0;
            ++u;
        }
        std::snprintf(buf, sizeof(buf), "%.1f %s", d, kUnits[u]);
    }
    lua_pushstring(L, buf);
    return 1;
}

int LFmtTime(lua_State* L) {
    const double dm = luaL_checknumber(L, 1);
    if (!(dm > 0.0) || dm > 9.0e18) {
        lua_pushstring(L, "-");
        return 1;
    }
    /* 索引里磁盘卷条目的修改时间可能是微秒 (16 位): 超过公元 3000 年毫秒上界就按微秒折算,
       否则 localtime_s 会失败留下全零 tm, 再交给 strftime 会触发 CRT invalid_parameter 终止进程。 */
    double msd = dm;
    if (msd > 32535215999000.0) msd /= 1000.0;
    const long long ms = static_cast<long long>(msd + 0.5);
    if (ms <= 0) {
        lua_pushstring(L, "-");
        return 1;
    }
    size_t flen = 0;
    const char* fmtStr = luaL_optlstring(L, 2, "%Y-%m-%d %H:%M", &flen);
    if (flen > 63) luaL_error(L, "fmt.time 格式串过长 (上限 63 字节)");
    /* UCRT 的 strftime 遇到不认识的 % 转换符 (或非法多字节) 会直接走 invalid_parameter 终止进程;
       这里先做白名单校验, 不合法的格式回退默认格式, 保证任何脚本输入都不会把宿主带崩。 */
    static const char kAllowed[] = "aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYzZ%";
    bool fmtOk = (flen > 0);
    if (fmtOk) {
        for (size_t i = 0; i < flen; ++i) {
            const unsigned char ch = static_cast<unsigned char>(fmtStr[i]);
            if (ch >= 0x80 || (ch < 0x20 && ch != '\t')) { fmtOk = false; break; }
            if (ch != '%') continue;
            if (i + 1 >= flen) { fmtOk = false; break; }
            const unsigned char sp = static_cast<unsigned char>(fmtStr[++i]);
            if (sp == '%') continue;
            if (sp == 0 || std::strchr(kAllowed, static_cast<int>(sp)) == nullptr) { fmtOk = false; break; }
        }
    }
    const char* useFmt = fmtOk ? fmtStr : "%Y-%m-%d %H:%M";
    const size_t useLen = fmtOk ? flen : std::strlen(useFmt);
    std::string f(useFmt, useLen);
    const std::time_t sec = static_cast<std::time_t>(ms / 1000);
    std::tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &sec) != 0) {
        lua_pushstring(L, "-");
        return 1;
    }
#else
    if (localtime_r(&sec, &tmv) == nullptr) {
        lua_pushstring(L, "-");
        return 1;
    }
#endif
    if (tmv.tm_mon < 0 || tmv.tm_mon > 11 || tmv.tm_mday < 1 || tmv.tm_mday > 31 ||
        tmv.tm_hour < 0 || tmv.tm_hour > 23 || tmv.tm_min < 0 || tmv.tm_min > 59 ||
        tmv.tm_sec < 0 || tmv.tm_sec > 60) {
        lua_pushstring(L, "-");
        return 1;
    }
    char buf[256];
    buf[0] = '\0';
    const size_t n = std::strftime(buf, sizeof(buf), f.c_str(), &tmv);
    lua_pushlstring(L, buf, n);
    return 1;
}

/* fmt.now(): 当前 Unix 毫秒时间戳（13 位，与 f.mtime 同尺度） */
int LFmtNow(lua_State* L) {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    lua_pushinteger(L, static_cast<lua_Integer>(ms));
    return 1;
}

/* fmt.clock(): 单调时钟秒数（高精度计时，测脚本各段耗时用） */
int LFmtClock(lua_State* L) {
    const double s = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    lua_pushnumber(L, s);
    return 1;
}

/* fmt.timeOffset(): 当前本地时区相对 UTC 的偏移（毫秒，含当前夏令时；替代脚本手写 UTC+8 常数） */
int LFmtTimeOffset(lua_State* L) {
    const std::time_t t = std::time(nullptr);
    std::tm lt{}, gt{};
#ifdef _WIN32
    localtime_s(&lt, &t);
    gmtime_s(&gt, &t);
#else
    localtime_r(&t, &lt);
    gmtime_r(&t, &gt);
#endif
    const double sec = std::difftime(std::mktime(&lt), std::mktime(&gt));
    lua_pushinteger(L, static_cast<lua_Integer>(sec * 1000.0));
    return 1;
}

/* fmt.num(n[, decimals]): 千分位数字格式化（默认取整；decimals 0..6） */
int LFmtNum(lua_State* L) {
    const double v = luaL_checknumber(L, 1);
    const lua_Integer dec = luaL_optinteger(L, 2, 0);
    if (dec < 0 || dec > 6) luaL_error(L, "fmt.num decimals 必须在 0~6 之间");
    if (!std::isfinite(v)) luaL_error(L, "fmt.num 需要有限数字");
    char tmp[128];
    std::snprintf(tmp, sizeof(tmp), "%.*f", int(dec), v);
    const std::string s(tmp);
    const size_t dot = s.find('.');
    const std::string ip = s.substr(0, dot);
    const std::string fp = (dot == std::string::npos) ? "" : s.substr(dot);
    const bool neg = !ip.empty() && ip[0] == '-';
    const std::string digits = neg ? ip.substr(1) : ip;
    std::string out;
    out.reserve(s.size() + 8);
    if (neg) out.push_back('-');
    const int n = int(digits.size());
    for (int i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out.push_back(',');
        out.push_back(digits[size_t(i)]);
    }
    out += fp;
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

/* fmt.pct(part, total[, decimals]): 百分比字符串（默认 1 位小数，如 "38.2%"；total<=0 返回 "0%"） */
int LFmtPct(lua_State* L) {
    const double part = luaL_checknumber(L, 1);
    const double total = luaL_checknumber(L, 2);
    const lua_Integer dec = luaL_optinteger(L, 3, 1);
    if (dec < 0 || dec > 4) luaL_error(L, "fmt.pct decimals 必须在 0~4 之间");
    if (!(total > 0)) { lua_pushstring(L, "0%"); return 1; }
    char b[64];
    std::snprintf(b, sizeof(b), "%.*f%%", int(dec), part * 100.0 / total);
    lua_pushstring(L, b);
    return 1;
}

/* UTF-8 码点步进（与脚本原 gmatch 字节口径一致） */
size_t NextUtf8Len(const std::string& s, size_t i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if (c < 0x80) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > s.size()) len = 1;
    return len;
}

/* fmt.width(s): 估算文本像素宽（ASCII 7px、非 ASCII 13px，与内置脚本估算口径一致） */
int LFmtWidth(lua_State* L) {
    size_t n = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    const std::string str(s, n);
    long long px = 0;
    for (size_t i = 0; i < str.size();) {
        const size_t len = NextUtf8Len(str, i);
        px += (len == 1) ? 7 : 13;
        i += len;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(px));
    return 1;
}

/* fmt.clip(s, maxPx): UTF-8 安全按估算像素宽截断，超出部分以省略号收尾 */
int LFmtClip(lua_State* L) {
    size_t n = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    const float maxPx = CheckFinite(L, 2, "maxPx");
    const std::string str(s, n);
    size_t used = 0;
    for (size_t i = 0; i < str.size();) {
        const size_t len = NextUtf8Len(str, i);
        const size_t cw = (len == 1) ? 7 : 13;
        if (double(used + cw) > double(maxPx)) {
            std::string out = str.substr(0, i);
            out += "\xE2\x80\xA6";
            lua_pushlstring(L, out.data(), out.size());
            return 1;
        }
        used += cw;
        i += len;
    }
    lua_pushlstring(L, str.data(), str.size());
    return 1;
}

/* ---------------- search 绑定 (search.run / search.set) ---------------- */

SearchRunner g_searchRunner = nullptr;
void* g_searchUser = nullptr;

int DoSearchCall(lua_State* L, WinVm* vm, bool defaultExecute) {
    if (!g_searchRunner) luaL_error(L, "search 不可用 (宿主未提供搜索接口)");
    size_t len = 0;
    const char* s = luaL_checklstring(L, 1, &len);
    bool exec = defaultExecute;
    if (!lua_isnoneornil(L, 2)) exec = lua_toboolean(L, 2) != 0;
    std::string err;
    if (!g_searchRunner(g_searchUser, vm->token, std::string(s, len), exec, &err))
        luaL_error(L, "search 失败: %s", err.c_str());
    return 0;
}

int LSearchRun(lua_State* L) { return DoSearchCall(L, VmOf(L), true); }
int LSearchSet(lua_State* L) { return DoSearchCall(L, VmOf(L), false); }   /* search.set 默认只填不搜 */

/* ---------------- files.select 绑定 (像点选列表行一样选中并触发预览) ---------------- */

SelectRunner g_selectRunner = nullptr;
void* g_selectUser = nullptr;

int LFilesSelect(lua_State* L) {
    WinVm* vm = VmOf(L);
    std::string idsJson = "[";
    if (lua_isnumber(L, 1)) {
        const lua_Integer fid = luaL_checkinteger(L, 1);
        if (fid < 0) luaL_error(L, "files.select(fileId) 文件 ID 无效");
        idsJson += std::to_string(static_cast<long long>(fid));
    } else if (lua_istable(L, 1)) {
        const lua_Integer n = luaL_len(L, 1);
        if (n <= 0) luaL_error(L, "files.select 数组不能为空");
        if (n > 100000) luaL_error(L, "files.select 一次最多选中 100000 项");
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, 1, i);
            if (!lua_isnumber(L, -1)) luaL_error(L, "files.select 数组里必须全是文件 ID 数字");
            const lua_Integer fid = lua_tointeger(L, -1);
            lua_pop(L, 1);
            if (fid < 0) luaL_error(L, "files.select 文件 ID 无效");
            if (i > 1) idsJson.push_back(',');
            idsJson += std::to_string(static_cast<long long>(fid));
        }
    } else {
        luaL_error(L, "files.select 第一个参数需要文件 ID 或 ID 数组");
    }
    idsJson.push_back(']');
    const char* op = luaL_optstring(L, 2, "替换");
    static const char* const kOps[] = {"替换", "追加", "移除", "replace", "add", "remove"};
    bool okOp = false;
    for (const char* k : kOps) if (std::strcmp(op ? op : "", k) == 0) okOp = true;
    if (!okOp) luaL_error(L, "files.select 的 op 只支持 替换/追加/移除 (replace/add/remove)");
    if (!g_selectRunner) luaL_error(L, "files.select 不可用 (宿主未提供 window.select 接口)");
    std::string err;
    if (!g_selectRunner(g_selectUser, vm->token, idsJson, std::string(op ? op : ""), &err))
        luaL_error(L, "files.select 失败: %s", err.c_str());
    return 0;
}

/* ---------------- files.batch / files.progress: 原生批量列扫 + 长扫描进度 ---------------- */

ProgressRunner g_progressRunner = nullptr;
void* g_progressUser = nullptr;

/* 通用进度上报: LuaHook 每 N 条指令调一次; files.get/each/batch 只维护 progressDone (已扫最大行号)。
   任何脚本跑超 ~120ms 自动显示进度 (不依赖是否调用 files.batch / files.progress), 之后每 ~80ms 节流一次。 */
void TickProgress(WinVm* vm) {
    if (!vm || !vm->result || vm->count <= 0) return;
    if (vm->jobStart.time_since_epoch().count() == 0) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - vm->jobStart < std::chrono::milliseconds(120)) return;
    if (vm->lastProgress.time_since_epoch().count() != 0 &&
        now - vm->lastProgress < std::chrono::milliseconds(80)) return;
    vm->lastProgress = now;
    if (!g_progressRunner) return;
    long long done = vm->progressDone;
    if (done < 0) done = 0;
    if (done > vm->count) done = vm->count;
    std::string label = vm->progressLabel;
    if (label.empty())
        label = vm->scriptName.empty() ? "正在统计结果…" : ("正在运行 " + vm->scriptName + "…");
    g_progressRunner(g_progressUser, vm->token, label, done, vm->count);
}

/* files.progress(label): 设置长扫描进度占位的标题 (空 = 默认“正在统计结果…”) */
int LFilesProgress(lua_State* L) {
    WinVm* vm = VmOf(L);
    const char* s = luaL_optstring(L, 1, "");
    vm->progressLabel = s ? s : "";
    return 0;
}

/* files.batch 大段行的并行取数上下文 (走引擎 xjs_result_ParallelForEach 并行行回调,
   C++ 线程填独立槽位, 不碰 Lua 状态 -> Lua 仍是单线程状态机；回调期间引擎持读锁,
   工作线程的只读导出走 TLS 快速路径；字符串 getter 的返回缓冲也是 TLS，逐行立即拷贝)。 */
struct ParallelBatchRow {
    long long id = 0;
    long long index = 0;
    long long size = 0;
    long long mtime = 0;
    long long ctime = 0;
    long long atime = 0;
    long long attr = 0;
    long long rating = 0;
    unsigned char isdir = 0;
    std::string name;
    std::string folder;
    std::string ext;
    std::string path;
};

struct ParallelBatchCtx {
    std::vector<ParallelBatchRow>* rows = nullptr;
    int start = 0;
    bool wantId = false, wantIndex = false, wantIsDir = false;
    bool wantSize = false, wantMtime = false, wantCtime = false, wantAtime = false;
    bool wantAttr = false, wantRating = false;
    bool wantName = false, wantFolder = false, wantExt = false, wantPath = false;
};

int XJS_CALL ParallelBatchRowCb(xjs_engine* eng, xjs_result*, int index, int fileId, void* ud) {
    auto* c = static_cast<ParallelBatchCtx*>(ud);
    ParallelBatchRow& r = (*c->rows)[static_cast<size_t>(index - c->start)];
    if (c->wantId) r.id = fileId;
    if (c->wantIndex) r.index = index;
    if (c->wantIsDir) r.isdir = xjs_db_IsDir(eng, fileId) ? 1 : 0;
    if (c->wantSize) r.size = static_cast<long long>(xjs_db_GetFileSize(eng, fileId));
    if (c->wantMtime) r.mtime = static_cast<long long>(xjs_db_GetModifyTime(eng, fileId));
    if (c->wantCtime) r.ctime = static_cast<long long>(xjs_db_GetCreateTime(eng, fileId));
    if (c->wantAtime) r.atime = static_cast<long long>(xjs_db_GetAccessTime(eng, fileId));
    if (c->wantAttr) r.attr = static_cast<long long>(xjs_db_GetFileAttributes(eng, fileId));
    if (c->wantRating) r.rating = static_cast<long long>(xjs_db_GetRating(eng, fileId));
    if (c->wantName) { const char* s = xjs_db_GetName(eng, fileId); r.name = s ? s : ""; }
    if (c->wantFolder) { const char* s = xjs_db_GetParentDirectory(eng, fileId); r.folder = s ? s : ""; }
    if (c->wantExt) { const char* s = xjs_db_GetFileExt(eng, fileId); r.ext = s ? s : ""; }
    if (c->wantPath) { const char* s = xjs_db_GetPath(eng, fileId); r.path = s ? s : ""; }
    return 0;
}

/* files.batch(start, count, fields):
   原生批量取一列段, 返回 { n, start, total, <field>=数组 } (数组 1 基, 对应结果行 start+j-1)。
   fields 逗号分隔: id/index/isdir/size/mtime/ctime/atime/attr/rating/name/folder/ext/path (未知字段报错)。
   行数够大时走引擎 xjs_result_ParallelForEach 并行回调取数 (含字符串列；结果按 index 落各槽位,
   最后单线程灌回 Lua 表); 小段走串行 CopyFileIdsByRange + getter。
   不经 Lua 逐行建表/拷贝全部字段 -> 全量 600 万行从 ~23s 降到秒级。 */
int LFilesBatch(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (!vm->result) luaL_error(L, "files.batch 只能在 on_search / on_event 内调用");
    const lua_Integer start = luaL_checkinteger(L, 1);
    if (start < 0) luaL_error(L, "files.batch(start, count, fields) start 不能为负");
    const lua_Integer count = luaL_optinteger(L, 2, 16384);
    if (count <= 0) luaL_error(L, "files.batch count 必须大于 0");
    if (count > 65536) luaL_error(L, "files.batch 单批最多 65536 行");
    bool want[F_COUNT] = {};
    const int wantN = ParseFieldMask(L, 3, "files.batch", "id,isdir,size", want);

    const int total = vm->count;
    if (!lua_checkstack(L, 16 + 2 * wantN)) luaL_error(L, "Lua 栈空间不足");
    lua_createtable(L, 0, 12);
    const int tbl = lua_absindex(L, -1);
    lua_pushinteger(L, start); lua_setfield(L, tbl, "start");
    lua_pushinteger(L, total); lua_setfield(L, tbl, "total");
    if (total <= 0 || start >= total) {
        lua_pushinteger(L, 0); lua_setfield(L, tbl, "n");
        return 1;
    }
    if (!vm->eng) luaL_error(L, "结果集不可读（引擎不可用）");
    lua_Integer take = lua_Integer(total) - start;
    if (count < take) take = count;
    int n = int(take);

    int arrIdx[F_COUNT] = {0};
    for (int k = 0; k < F_COUNT; ++k) {
        if (!want[k]) continue;
        lua_createtable(L, n, 0);
        arrIdx[k] = lua_absindex(L, -1);
    }

    bool 已并行填充 = false;
    if (n >= 2048) {
        /* 纯数值大段：引擎并行行回调逐行取列（各线程写各自槽位），再由当前线程单线程灌回 Lua 表。
         * 必须恰好覆盖本段全部 n 行才采用并行结果；若期间结果开始新搜索/行数变动导致未覆盖满，回退原串行读取。 */
        static thread_local std::vector<ParallelBatchRow> buf;
        buf.assign(static_cast<size_t>(n), ParallelBatchRow{});
        ParallelBatchCtx ctx;
        ctx.rows = &buf;
        ctx.start = int(start);
        ctx.wantId = want[F_ID];
        ctx.wantIndex = want[F_INDEX];
        ctx.wantIsDir = want[F_ISDIR];
        ctx.wantSize = want[F_SIZE];
        ctx.wantMtime = want[F_MTIME];
        ctx.wantCtime = want[F_CTIME];
        ctx.wantAtime = want[F_ATIME];
        ctx.wantAttr = want[F_ATTR];
        ctx.wantRating = want[F_RATING];
        ctx.wantName = want[F_NAME];
        ctx.wantFolder = want[F_FOLDER];
        ctx.wantExt = want[F_EXT];
        ctx.wantPath = want[F_PATH];
        const int called = xjs_result_ParallelForEach(vm->eng, vm->result, 0, &ParallelBatchRowCb, &ctx,
                                                      int(start), n);
        if (called == n) {
            已并行填充 = true;
            for (int j = 0; j < n; ++j) {
                if ((j & 1023) == 0) { CheckRunLimits(L, vm); TickProgress(vm); }
                const ParallelBatchRow& r = buf[size_t(j)];
                const int li = j + 1;
                for (int k = 0; k < F_COUNT; ++k) {
                    if (!want[k]) continue;
                    switch (k) {
                    case F_ID: lua_pushinteger(L, static_cast<lua_Integer>(r.id)); break;
                    case F_INDEX: lua_pushinteger(L, static_cast<lua_Integer>(r.index)); break;
                    case F_ISDIR: lua_pushboolean(L, r.isdir != 0); break;
                    case F_SIZE: lua_pushinteger(L, static_cast<lua_Integer>(r.size)); break;
                    case F_MTIME: lua_pushinteger(L, static_cast<lua_Integer>(r.mtime)); break;
                    case F_CTIME: lua_pushinteger(L, static_cast<lua_Integer>(r.ctime)); break;
                    case F_ATIME: lua_pushinteger(L, static_cast<lua_Integer>(r.atime)); break;
                    case F_ATTR: lua_pushinteger(L, static_cast<lua_Integer>(r.attr)); break;
                    case F_RATING: lua_pushinteger(L, static_cast<lua_Integer>(r.rating)); break;
                    case F_NAME: lua_pushlstring(L, r.name.data(), r.name.size()); break;
                    case F_FOLDER: lua_pushlstring(L, r.folder.data(), r.folder.size()); break;
                    case F_EXT: lua_pushlstring(L, r.ext.data(), r.ext.size()); break;
                    case F_PATH: lua_pushlstring(L, r.path.data(), r.path.size()); break;
                    default: lua_pushnil(L); break;
                    }
                    lua_rawseti(L, arrIdx[k], li);
                }
            }
        }
    }
    if (!已并行填充) {
        std::vector<int> ids(static_cast<size_t>(n));
        const int got = xjs_result_CopyFileIdsByRange(vm->result, int(start), ids.data(), n);
        if (got <= 0) n = 0; else n = got;
        for (int j = 0; j < n; ++j) {
            if ((j & 1023) == 0) { CheckRunLimits(L, vm); TickProgress(vm); }
            const int fid = ids[size_t(j)];
            const int li = j + 1;
            for (int k = 0; k < F_COUNT; ++k) {
                if (!want[k]) continue;
                switch (k) {
                case F_ID: lua_pushinteger(L, fid); break;
                case F_INDEX: lua_pushinteger(L, start + j); break;
                case F_ISDIR: lua_pushboolean(L, xjs_db_IsDir(vm->eng, fid) != 0); break;
                case F_SIZE: lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetFileSize(vm->eng, fid))); break;
                case F_MTIME: lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetModifyTime(vm->eng, fid))); break;
                case F_CTIME: lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetCreateTime(vm->eng, fid))); break;
                case F_ATIME: lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetAccessTime(vm->eng, fid))); break;
                case F_ATTR: lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetFileAttributes(vm->eng, fid))); break;
                case F_RATING: lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetRating(vm->eng, fid))); break;
                case F_NAME: { const char* s = xjs_db_GetName(vm->eng, fid); lua_pushstring(L, s ? s : ""); break; }
                case F_FOLDER: { const char* s = xjs_db_GetParentDirectory(vm->eng, fid); lua_pushstring(L, s ? s : ""); break; }
                case F_EXT: { const char* s = xjs_db_GetFileExt(vm->eng, fid); lua_pushstring(L, s ? s : ""); break; }
                case F_PATH: { const char* s = xjs_db_GetPath(vm->eng, fid); lua_pushstring(L, s ? s : ""); break; }
                default: lua_pushnil(L); break;
                }
                lua_rawseti(L, arrIdx[k], li);
            }
        }
    }
    for (int k = 0; k < F_COUNT; ++k) {
        if (!want[k]) continue;
        lua_pushvalue(L, arrIdx[k]);
        lua_setfield(L, tbl, kFieldNames[k]);
    }
    lua_pushinteger(L, n); lua_setfield(L, tbl, "n");
    lua_settop(L, tbl);   /* 弹出数组临时引用, 只留结果表 */
    const long long endRow = static_cast<long long>(start) + n;
    if (endRow > vm->progressDone) vm->progressDone = endRow;
    return 1;
}

/* ---------------- 原生全量聚合: files.summary() / files.folders() ----------------
   6 百万行在 Lua 里逐行建表会超时/爆内存；这里在 C++ 侧按 65536 行并行取列后单线程聚合，
   结果一次性灌回 Lua 表。全量扫描，不采样。 */
struct AggItem {
    int id = -1;
    int idx = -1;               /* 0 基结果行号 (Lua 可再 files.get(idx, "name") 取名称) */
    long long size = 0;
};

void KeepAggTop(std::vector<AggItem>& v, const AggItem& it, size_t cap) {
    if (v.size() < cap) {
        v.push_back(it);
        if (v.size() == cap)
            std::sort(v.begin(), v.end(), [](const AggItem& a, const AggItem& b) { return a.size > b.size; });
    } else if (!v.empty() && it.size > v.back().size) {
        v.back() = it;
        size_t k = v.size() - 1;
        while (k > 0 && v[k].size > v[k - 1].size) {
            std::swap(v[k], v[k - 1]);
            --k;
        }
    }
}

void KeepAggTopFixed(AggItem* arr, unsigned char& n, const AggItem& it, unsigned char cap) {
    if (n < cap) {
        arr[n++] = it;
        if (n == cap)
            std::sort(arr, arr + n, [](const AggItem& a, const AggItem& b) { return a.size > b.size; });
    } else if (n > 0 && it.size > arr[cap - 1].size) {
        arr[cap - 1] = it;
        for (unsigned char k = cap - 1; k > 0 && arr[k].size > arr[k - 1].size; --k)
            std::swap(arr[k], arr[k - 1]);
    }
}

void PushAggItems(lua_State* L, const std::vector<AggItem>& v) {
    lua_createtable(L, int(v.size()), 0);
    for (size_t i = 0; i < v.size(); ++i) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, static_cast<lua_Integer>(v[i].id)); lua_setfield(L, -2, "id");
        lua_pushinteger(L, static_cast<lua_Integer>(v[i].idx)); lua_setfield(L, -2, "idx");
        lua_pushinteger(L, static_cast<lua_Integer>(v[i].size)); lua_setfield(L, -2, "size");
        lua_rawseti(L, -2, lua_Integer(i + 1));
    }
}

/* 取 [start, start+n) 的行到 out；大段走引擎并行回调，失败回退串行。返回实际行数。 */
bool FetchAggRows(WinVm* vm, int start, int n, bool wantSize, bool wantExt, bool wantRating,
                  bool wantFolder, bool wantId, std::vector<ParallelBatchRow>& out) {
    out.assign(static_cast<size_t>(n), ParallelBatchRow{});
    if (n >= 2048) {
        ParallelBatchCtx ctx;
        ctx.rows = &out;
        ctx.start = start;
        ctx.wantId = wantId;
        ctx.wantIsDir = true;
        ctx.wantSize = wantSize;
        ctx.wantRating = wantRating;
        ctx.wantExt = wantExt;
        ctx.wantFolder = wantFolder;
        const int called = xjs_result_ParallelForEach(vm->eng, vm->result, 0, &ParallelBatchRowCb, &ctx,
                                                      start, n);
        if (called == n) return true;
    }
    std::vector<int> ids(static_cast<size_t>(n));
    const int got = xjs_result_CopyFileIdsByRange(vm->result, start, ids.data(), n);
    if (got <= 0) {
        out.clear();
        return false;
    }
    out.resize(static_cast<size_t>(got));
    for (int j = 0; j < got; ++j) {
        const int fid = ids[size_t(j)];
        ParallelBatchRow& r = out[size_t(j)];
        if (wantId) r.id = fid;
        r.isdir = xjs_db_IsDir(vm->eng, fid) ? 1 : 0;
        if (wantSize) r.size = static_cast<long long>(xjs_db_GetFileSize(vm->eng, fid));
        if (wantRating) r.rating = static_cast<long long>(xjs_db_GetRating(vm->eng, fid));
        if (wantExt) { const char* s = xjs_db_GetFileExt(vm->eng, fid); r.ext = s ? s : ""; }
        if (wantFolder) { const char* s = xjs_db_GetParentDirectory(vm->eng, fid); r.folder = s ? s : ""; }
    }
    return true;
}

/* files.summary(): 全量聚合扩展名、评分分布、8 档大小分桶(带每桶最大 10 个)、
   目录占用 Top 20、最大文件 Top 10。返回 { total, files, dirs, sum, exts, ratings, sizes, dirsTop, big }。 */
int LFilesSummary(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (!vm->result || !vm->eng) luaL_error(L, "files.summary 只能在 on_search / on_event 内调用（且引擎可用）");
    const int total = vm->count;
    vm->progressLabel = "正在全量统计当前结果…";

    struct ExtStat { long long n = 0, size = 0; };
    struct Bucket { long long n = 0, size = 0; std::vector<AggItem> top; };
    static const char* const kBucketNames[8] = {
        "<10KB", "10-100K", "0.1-1MB", "1-10MB", "10-100M", "0.1-1GB", "1-10GB", ">10GB"
    };
    const long long kH[7] = { 10LL * 1024, 100LL * 1024, 1024LL * 1024, 10LL * 1024 * 1024,
                              100LL * 1024 * 1024, 1024LL * 1024 * 1024, 10LL * 1024 * 1024 * 1024 };

    long long filesN = 0, sum = 0;
    long long ratings[10] = {};
    std::unordered_map<std::string, ExtStat> extMap;
    std::unordered_map<std::string, ExtStat> dirMap;
    Bucket buckets[8];
    std::vector<AggItem> big;

    const int CHUNK = 65536;
    std::vector<ParallelBatchRow> rows;
    int done = 0;
    while (done < total) {
        int n = total - done;
        if (n > CHUNK) n = CHUNK;
        if (!FetchAggRows(vm, done, n, true, true, true, true, true, rows)) break;
        const int got = int(rows.size());
        if (got <= 0) break;
        for (int j = 0; j < got; ++j) {
            const ParallelBatchRow& r = rows[size_t(j)];
            if (r.isdir) continue;
            const long long size = r.size;
            ++filesN;
            sum += size;
            std::string ext = r.ext;
            for (char& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
            if (ext.empty()) ext = "(无扩展名)";
            ExtStat& es = extMap[ext];
            ++es.n;
            es.size += size;

            int bin = int(r.rating / 10) + 1;
            if (bin < 1) bin = 1; else if (bin > 10) bin = 10;
            ++ratings[bin - 1];

            std::string dir = r.folder.empty() ? "(未知目录)" : r.folder;
            ExtStat& ds = dirMap[dir];
            ++ds.n;
            ds.size += size;

            int bi = 7;
            for (int k = 0; k < 7; ++k) {
                if (size < kH[k]) { bi = k; break; }
            }
            ++buckets[bi].n;
            buckets[bi].size += size;
            KeepAggTop(buckets[bi].top, AggItem{int(r.id), done + j, size}, 10);
            KeepAggTop(big, AggItem{int(r.id), done + j, size}, 10);
        }
        done += got;
        if (done > vm->progressDone) vm->progressDone = done;
        TickProgress(vm);
        CheckRunLimits(L, vm);
    }

    lua_createtable(L, 0, 9);
    const int root = lua_absindex(L, -1);
    lua_pushinteger(L, total); lua_setfield(L, root, "total");
    lua_pushinteger(L, static_cast<lua_Integer>(filesN)); lua_setfield(L, root, "files");
    lua_pushinteger(L, static_cast<lua_Integer>(dirMap.size())); lua_setfield(L, root, "dirs");
    lua_pushinteger(L, static_cast<lua_Integer>(sum)); lua_setfield(L, root, "sum");

    std::vector<std::pair<std::string, ExtStat>> exts(extMap.begin(), extMap.end());
    std::sort(exts.begin(), exts.end(), [](const auto& a, const auto& b) {
        if (a.second.n != b.second.n) return a.second.n > b.second.n;
        return a.first < b.first;
    });
    lua_createtable(L, int(exts.size()), 0);
    for (size_t i = 0; i < exts.size(); ++i) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, exts[i].first.data(), exts[i].first.size()); lua_setfield(L, -2, "k");
        lua_pushinteger(L, static_cast<lua_Integer>(exts[i].second.n)); lua_setfield(L, -2, "n");
        lua_pushinteger(L, static_cast<lua_Integer>(exts[i].second.size)); lua_setfield(L, -2, "size");
        lua_rawseti(L, -2, lua_Integer(i + 1));
    }
    lua_setfield(L, root, "exts");

    lua_createtable(L, 10, 0);
    for (int i = 0; i < 10; ++i) {
        lua_pushinteger(L, static_cast<lua_Integer>(ratings[i]));
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, root, "ratings");

    lua_createtable(L, 8, 0);
    for (int i = 0; i < 8; ++i) {
        lua_createtable(L, 0, 4);
        lua_pushstring(L, kBucketNames[i]); lua_setfield(L, -2, "name");
        lua_pushinteger(L, static_cast<lua_Integer>(buckets[i].n)); lua_setfield(L, -2, "n");
        lua_pushinteger(L, static_cast<lua_Integer>(buckets[i].size)); lua_setfield(L, -2, "size");
        PushAggItems(L, buckets[i].top); lua_setfield(L, -2, "top");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, root, "sizes");

    std::vector<std::pair<std::string, ExtStat>> dirs(dirMap.begin(), dirMap.end());
    std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) {
        if (a.second.size != b.second.size) return a.second.size > b.second.size;
        return a.first < b.first;
    });
    const int topDir = int(dirs.size()) < 20 ? int(dirs.size()) : 20;
    lua_createtable(L, topDir, 0);
    for (int i = 0; i < topDir; ++i) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, dirs[i].first.data(), dirs[i].first.size()); lua_setfield(L, -2, "folder");
        lua_pushinteger(L, static_cast<lua_Integer>(dirs[i].second.n)); lua_setfield(L, -2, "count");
        lua_pushinteger(L, static_cast<lua_Integer>(dirs[i].second.size)); lua_setfield(L, -2, "size");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, root, "dirsTop");

    PushAggItems(L, big); lua_setfield(L, root, "big");
    return 1;
}

/* files.folders(): 全量按目录聚合，返回占用最大的 120 个目录（全量目录数另回 dirs），
   每组带占用最大的 10 个文件；固定数组存 Top，避免几十万目录各分配 vector。 */
int LFilesFolders(lua_State* L) {
    WinVm* vm = VmOf(L);
    if (!vm->result || !vm->eng) luaL_error(L, "files.folders 只能在 on_search / on_event 内调用（且引擎可用）");
    const int total = vm->count;
    vm->progressLabel = "正在全量聚合目录占用…";

    struct FolderAcc {
        long long count = 0, size = 0;
        AggItem top[10];
        unsigned char topN = 0;
    };
    std::unordered_map<std::string, FolderAcc> map;
    const int CHUNK = 65536;
    std::vector<ParallelBatchRow> rows;
    long long filesN = 0, sum = 0;
    int done = 0;
    while (done < total) {
        int n = total - done;
        if (n > CHUNK) n = CHUNK;
        if (!FetchAggRows(vm, done, n, true, false, false, true, true, rows)) break;
        const int got = int(rows.size());
        if (got <= 0) break;
        for (int j = 0; j < got; ++j) {
            const ParallelBatchRow& r = rows[size_t(j)];
            if (r.isdir) continue;
            const long long size = r.size;
            ++filesN;
            sum += size;
            std::string dir = r.folder.empty() ? "(未知目录)" : r.folder;
            FolderAcc& g = map[dir];
            ++g.count;
            g.size += size;
            KeepAggTopFixed(g.top, g.topN, AggItem{int(r.id), done + j, size}, 10);
        }
        done += got;
        if (done > vm->progressDone) vm->progressDone = done;
        TickProgress(vm);
        CheckRunLimits(L, vm);
    }

    std::vector<std::pair<const std::string*, const FolderAcc*>> order;
    order.reserve(map.size());
    for (const auto& kv : map) order.emplace_back(&kv.first, &kv.second);
    const size_t kShown = 120;
    const size_t take = order.size() < kShown ? order.size() : kShown;
    auto bySize = [](const auto& a, const auto& b) {
        if (a.second->size != b.second->size) return a.second->size > b.second->size;
        return *a.first < *b.first;
    };
    if (take > 0) {
        std::partial_sort(order.begin(), order.begin() + take, order.end(), bySize);
    }

    lua_createtable(L, 0, 6);
    const int root = lua_absindex(L, -1);
    lua_pushinteger(L, total); lua_setfield(L, root, "total");
    lua_pushinteger(L, static_cast<lua_Integer>(filesN)); lua_setfield(L, root, "files");
    lua_pushinteger(L, static_cast<lua_Integer>(sum)); lua_setfield(L, root, "sum");
    lua_pushinteger(L, static_cast<lua_Integer>(map.size())); lua_setfield(L, root, "dirs");
    lua_pushinteger(L, static_cast<lua_Integer>(take)); lua_setfield(L, root, "shown");
    lua_createtable(L, int(take), 0);
    for (size_t i = 0; i < take; ++i) {
        if ((i & 15) == 0) CheckRunLimits(L, vm);
        const FolderAcc& g = *order[i].second;
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, order[i].first->data(), order[i].first->size()); lua_setfield(L, -2, "folder");
        lua_pushinteger(L, static_cast<lua_Integer>(g.count)); lua_setfield(L, -2, "count");
        lua_pushinteger(L, static_cast<lua_Integer>(g.size)); lua_setfield(L, -2, "size");
        lua_createtable(L, int(g.topN), 0);
        for (unsigned char k = 0; k < g.topN; ++k) {
            const AggItem& it = g.top[k];
            const char* nm = xjs_db_GetName(vm->eng, it.id);
            lua_createtable(L, 0, 4);
            lua_pushinteger(L, static_cast<lua_Integer>(it.id)); lua_setfield(L, -2, "id");
            lua_pushstring(L, nm ? nm : ""); lua_setfield(L, -2, "name");
            lua_pushinteger(L, static_cast<lua_Integer>(it.size)); lua_setfield(L, -2, "size");
            lua_pushinteger(L, static_cast<lua_Integer>(xjs_db_GetModifyTime(vm->eng, it.id)));
            lua_setfield(L, -2, "mtime");
            lua_rawseti(L, -2, lua_Integer(k + 1));
        }
        lua_setfield(L, -2, "top");
        lua_rawseti(L, -2, lua_Integer(i + 1));
    }
    lua_setfield(L, root, "groups");
    return 1;
}

/* ---------------- VM 生命周期 ---------------- */

void RegisterBindings(lua_State* L, WinVm* vm) {
    lua_newtable(L);
    const int filesIdx = lua_absindex(L, -1);
    SetTableFn(L, vm, filesIdx, "count", &LFilesCount);
    SetTableFn(L, vm, filesIdx, "get", &LFilesGet);
    SetTableFn(L, vm, filesIdx, "each", &LFilesEach);
    SetTableFn(L, vm, filesIdx, "select", &LFilesSelect);
    SetTableFn(L, vm, filesIdx, "batch", &LFilesBatch);
    SetTableFn(L, vm, filesIdx, "summary", &LFilesSummary);
    SetTableFn(L, vm, filesIdx, "folders", &LFilesFolders);
    SetTableFn(L, vm, filesIdx, "progress", &LFilesProgress);
    lua_setglobal(L, "files");

    lua_newtable(L);
    const int fmtIdx = lua_absindex(L, -1);
    SetTableFn(L, vm, fmtIdx, "size", &LFmtSize);
    SetTableFn(L, vm, fmtIdx, "time", &LFmtTime);
    SetTableFn(L, vm, fmtIdx, "now", &LFmtNow);
    SetTableFn(L, vm, fmtIdx, "clock", &LFmtClock);
    SetTableFn(L, vm, fmtIdx, "timeOffset", &LFmtTimeOffset);
    SetTableFn(L, vm, fmtIdx, "num", &LFmtNum);
    SetTableFn(L, vm, fmtIdx, "pct", &LFmtPct);
    SetTableFn(L, vm, fmtIdx, "clip", &LFmtClip);
    SetTableFn(L, vm, fmtIdx, "width", &LFmtWidth);
    lua_setglobal(L, "fmt");

    lua_newtable(L);
    lua_pushnumber(L, 0); lua_setfield(L, -2, "width");
    lua_pushnumber(L, 0); lua_setfield(L, -2, "height");
    lua_pushnumber(L, 0); lua_setfield(L, -2, "rowWidth");
    lua_pushnumber(L, 0); lua_setfield(L, -2, "rowHeight");
    lua_pushnumber(L, 0); lua_setfield(L, -2, "headerWidth");
    lua_pushnumber(L, 0); lua_setfield(L, -2, "headerHeight");
    lua_pushnumber(L, 0); lua_setfield(L, -2, "scrollY");
    lua_setglobal(L, "view");

    lua_newtable(L);
    const int drawIdx = lua_absindex(L, -1);
    SetTableFn(L, vm, drawIdx, "rect", &LDrawRect);
    SetTableFn(L, vm, drawIdx, "line", &LDrawLine);
    SetTableFn(L, vm, drawIdx, "polyline", &LDrawPolyline);
    SetTableFn(L, vm, drawIdx, "circle", &LDrawCircle);
    SetTableFn(L, vm, drawIdx, "pie", &LDrawPie);
    SetTableFn(L, vm, drawIdx, "text", &LDrawText);
    SetTableFn(L, vm, drawIdx, "icon", &LDrawIcon);
    SetTableFn(L, vm, drawIdx, "input", &LDrawInput);
    SetTableFn(L, vm, drawIdx, "select", &LDrawSelect);
    SetTableFn(L, vm, drawIdx, "checkbox", &LDrawCheckbox);
    SetTableFn(L, vm, drawIdx, "radio", &LDrawRadio);
    SetTableFn(L, vm, drawIdx, "toggle", &LDrawToggle);
    SetTableFn(L, vm, drawIdx, "slider", &LDrawSlider);
    SetTableFn(L, vm, drawIdx, "spin", &LDrawSpin);
    SetTableFn(L, vm, drawIdx, "content", &LDrawContent);
    SetTableFn(L, vm, drawIdx, "viewport", &LDrawViewport);
    SetTableFn(L, vm, drawIdx, "clip", &LDrawClip);
    SetTableFn(L, vm, drawIdx, "unclip", &LDrawUnclip);
    SetTableFn(L, vm, drawIdx, "row", &LDrawRow);
    /* draw.header.*: 顶部表头带 (整块图表视图下原列头位置; 只绘制不收事件, 坐标 1:1 DIP) */
    {
        struct HeaderMethod { const char* name; int op; };
        static const HeaderMethod kHeaderMethods[] = {
            {"rect", 0}, {"line", 1}, {"polyline", 2}, {"circle", 3}, {"pie", 4}, {"text", 5},
        };
        lua_newtable(L);
        const int headIdx = lua_absindex(L, -1);
        for (const HeaderMethod& m : kHeaderMethods) {
            lua_pushlightuserdata(L, vm);
            lua_pushinteger(L, kHeaderCanvas);
            lua_pushinteger(L, m.op);
            lua_pushcclosure(L, &LRowMethod, 3);
            lua_setfield(L, headIdx, m.name);
        }
        lua_setfield(L, drawIdx, "header");
    }
    lua_setglobal(L, "draw");

    lua_newtable(L);
    const int searchIdx = lua_absindex(L, -1);
    SetTableFn(L, vm, searchIdx, "run", &LSearchRun);
    SetTableFn(L, vm, searchIdx, "set", &LSearchSet);
    lua_setglobal(L, "search");
}

/* 每次运行/事件前的公共准备：上下文、view 表、结果集只读视图、超时/取消、输出缓冲复位 */
void PrepareRun(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
                const std::atomic<bool>* cancel, ChartData* out) {
    lua_State* L = vm->L;
    vm->result = result;
    vm->eng = result ? xjs_result_GetXjsEngine(result) : nullptr;
    vm->count = (result && xjs_result_IsEffective(result)) ? xjs_result_GetCount(result) : 0;
    vm->block = &out->block;
    vm->header = &out->header;
    vm->rows = &out->rows;
    vm->cmdTotal = 0;
    vm->clipDepth = 0;
    /* contentH 作为 VM 持久布局状态保留：on_event 未重调 draw.content 时沿用上次高度，
       脚本可显式 draw.content(0) 切回整页缩放模式。 */
    vm->lastProgress = std::chrono::steady_clock::time_point{};
    vm->progressDone = 0;
    vm->deadline = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : 5000);
    vm->cancel = cancel;
    out->blockW = geom.viewW;
    out->blockH = geom.viewH;
    out->rowW = geom.rowW;
    out->rowH = geom.rowH;
    out->genScrollY = geom.scrollY;
    out->contentH = vm->contentH;
    out->viewport = vm->viewport;
    out->block.clear();
    out->header.clear();
    out->rows.clear();
    out->error.clear();

    lua_getglobal(L, "view");
    if (lua_istable(L, -1)) {
        lua_pushnumber(L, geom.viewW); lua_setfield(L, -2, "width");
        lua_pushnumber(L, geom.viewH); lua_setfield(L, -2, "height");
        lua_pushnumber(L, geom.rowW); lua_setfield(L, -2, "rowWidth");
        lua_pushnumber(L, geom.rowH); lua_setfield(L, -2, "rowHeight");
        lua_pushnumber(L, geom.headW); lua_setfield(L, -2, "headerWidth");
        lua_pushnumber(L, geom.headH); lua_setfield(L, -2, "headerHeight");
        lua_pushnumber(L, geom.scrollY); lua_setfield(L, -2, "scrollY");
    }
    lua_pop(L, 1);
}

void FinishRun(WinVm* vm, ChartData* out) {
    if (out && out->error.empty()) {
        if (vm->clipDepth > 0) {
            /* 脚本漏写 unclip：自动补齐 ClipPop，避免裁剪状态泄漏污染宿主后续行绘制 */
            Cmd pop;
            pop.kind = CmdKind::ClipPop;
            for (int i = 0; i < vm->clipDepth; ++i) out->block.push_back(pop);
        }
        out->contentH = vm->contentH;
        out->viewport = vm->viewport;
    }
    vm->clipDepth = 0;
    vm->block = nullptr;
    vm->header = nullptr;
    vm->rows = nullptr;
    vm->result = nullptr;
    vm->eng = nullptr;
    vm->count = 0;
    vm->cancel = nullptr;
    vm->deadline = std::chrono::steady_clock::time_point{};
}

void CaptureError(lua_State* L, ChartData* out) {
    const char* m = lua_tostring(L, -1);
    out->error = m ? m : "脚本执行失败";
    lua_pop(L, 1);
    /* 出错时本轮绘制作废，避免半套指令画出来 */
    out->block.clear();
    out->header.clear();
    out->rows.clear();
    out->contentH = 0;
    out->viewport = false;
}

const char* InputKindName(int kind) {
    switch (kind) {
    case XJS_LIST_INPUT_ENTER: return "enter";
    case XJS_LIST_INPUT_LEAVE: return "leave";
    case XJS_LIST_INPUT_MOVE: return "move";
    case XJS_LIST_INPUT_DOWN: return "down";
    case XJS_LIST_INPUT_UP: return "up";
    case XJS_LIST_INPUT_CLICK: return "click";
    case XJS_LIST_INPUT_DBLCLICK: return "dblclick";
    case XJS_LIST_INPUT_RIGHT_DOWN: return "right_down";
    case XJS_LIST_INPUT_RIGHT_UP: return "right_up";
    case XJS_LIST_INPUT_RIGHT_CLICK: return "right_click";
    case XJS_LIST_INPUT_WHEEL: return "wheel";
    case XJS_LIST_INPUT_EDIT: return "input";
    case XJS_LIST_INPUT_SUBMIT: return "input_submit";
    case XJS_LIST_INPUT_BLUR: return "input_blur";
    case XJS_LIST_INPUT_SCROLL: return "scroll";
    case XJS_LIST_INPUT_CHANGE: return "change";
    case XJS_LIST_INPUT_RESIZE: return "resize";
    default: return "unknown";
    }
}

} // namespace

void VmClose(WinVm* vm) {
    if (!vm) return;
    if (vm->L) {
        lua_close(vm->L);
        vm->L = nullptr;
    }
    if (vm->luamem) {
        delete static_cast<LuaMem*>(vm->luamem);
        vm->luamem = nullptr;
    }
    vm->scriptName.clear();
    vm->source.clear();
    vm->scriptStamp = 0;
    vm->hasOnSearch = false;
    vm->hasOnEvent = false;
    vm->progressLabel.clear();
    vm->progressDone = 0;
    vm->result = nullptr;
    vm->eng = nullptr;
    vm->count = 0;
    vm->block = nullptr;
    vm->header = nullptr;
    vm->rows = nullptr;
    vm->cmdTotal = 0;
    vm->clipDepth = 0;
    vm->cancel = nullptr;
    vm->deadline = std::chrono::steady_clock::time_point{};
}

bool VmCreate(WinVm* vm, const std::string& source, const std::string& chunkName,
              std::string* err, int timeoutMs, const std::atomic<bool>* cancel) {
    if (!vm) return false;
    const std::string& src = source;
    if (src.size() > 512 * 1024) {
        if (err) *err = "脚本文件过大 (上限 512KB)";
        return false;
    }
    LuaMem* mem = new LuaMem();
    mem->limit = kMaxMemBytes;
    lua_State* L = lua_newstate(&LuaAlloc, mem);
    if (!L) {
        delete mem;
        if (err) *err = "创建 Lua 状态机失败";
        return false;
    }
    vm->L = L;
    vm->luamem = mem;
    vm->source = src;
    vm->scriptName.clear();
    vm->scriptStamp = 0;
    vm->hasOnSearch = false;
    vm->hasOnEvent = false;
    vm->result = nullptr;
    vm->eng = nullptr;
    vm->count = 0;
    vm->block = nullptr;
    vm->header = nullptr;
    vm->rows = nullptr;
    vm->cmdTotal = 0;
    vm->clipDepth = 0;
    vm->cancel = cancel;
    vm->deadline = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : 5000);
    *static_cast<WinVm**>(lua_getextraspace(L)) = vm;

    /* 沙箱库：base/table/string/math/utf8；不装 io/os/package/debug/coroutine */
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1); lua_pop(L, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1); lua_pop(L, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1); lua_pop(L, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1); lua_pop(L, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1); lua_pop(L, 1);
    lua_pushnil(L); lua_setglobal(L, "dofile");
    lua_pushnil(L); lua_setglobal(L, "loadfile");
    lua_pushnil(L); lua_setglobal(L, "load");
    lua_pushnil(L); lua_setglobal(L, "require");

    RegisterBindings(L, vm);
    lua_sethook(L, &LuaHook, LUA_MASKCOUNT, 10000);

    /* 执行脚本顶层：定义函数 / 初始化跨搜索保留的全局表。
       给顶层挂一套临时指令缓冲：允许一次性脚本（不定义 on_search）在顶层直接调 draw.*，
       其顶层试画出的指令丢弃，正式结果由随后每轮 VmRun 执行源码产生。 */
    std::vector<Cmd> topBlock, topHeader;
    std::unordered_map<int, std::vector<Cmd>> topRows;
    vm->block = &topBlock;
    vm->header = &topHeader;
    vm->rows = &topRows;
    vm->cmdTotal = 0;
    vm->clipDepth = 0;
    if (luaL_loadbufferx(L, src.data(), src.size(), chunkName.c_str(), "t") != LUA_OK) {
        const char* m = lua_tostring(L, -1);
        if (err) *err = m ? m : "脚本编译失败";
        lua_pop(L, 1);
        VmClose(vm);
        return false;
    }
    const int topRc = lua_pcall(L, 0, 0, 0);
    vm->block = nullptr;
    vm->header = nullptr;
    vm->rows = nullptr;
    vm->cmdTotal = 0;
    vm->clipDepth = 0;
    if (topRc != LUA_OK) {
        const char* m = lua_tostring(L, -1);
        if (err) *err = m ? m : "脚本执行失败";
        lua_pop(L, 1);
        VmClose(vm);
        return false;
    }
    /* 顶层加载不计入统计进度，清掉顶层期间装的取消/超时上下文 */
    vm->cancel = nullptr;
    vm->deadline = std::chrono::steady_clock::time_point{};
    lua_getglobal(L, "on_search");
    vm->hasOnSearch = lua_isfunction(L, -1) != 0;
    lua_pop(L, 1);
    lua_getglobal(L, "on_event");
    vm->hasOnEvent = lua_isfunction(L, -1) != 0;
    lua_pop(L, 1);
    return true;
}

bool VmRun(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
           const std::atomic<bool>* cancel, ChartData* out) {
    if (!vm || !vm->L || !out) {
        if (out) out->error = "Lua 未加载";
        return false;
    }
    lua_State* L = vm->L;
    PrepareRun(vm, result, geom, timeoutMs, cancel, out);

    int rc = LUA_OK;
    if (vm->hasOnSearch) {
        lua_getglobal(L, "on_search");
        lua_getglobal(L, "files");
        lua_getglobal(L, "view");
        lua_getglobal(L, "draw");
        rc = lua_pcall(L, 3, 0, 0);
    } else if (luaL_loadbufferx(L, vm->source.data(), vm->source.size(),
                                (vm->scriptName.empty() ? "lua-chart" : vm->scriptName).c_str(), "t") != LUA_OK) {
        rc = LUA_ERRSYNTAX;
    } else {
        rc = lua_pcall(L, 0, 0, 0);
    }
    if (rc != LUA_OK) CaptureError(L, out);
    FinishRun(vm, out);
    return rc == LUA_OK;
}

bool VmRunEvent(WinVm* vm, xjs_result* result, const Geometry& geom, int timeoutMs,
                const std::atomic<bool>* cancel, const EventInput& ev, ChartData* out) {
    if (!vm || !vm->L || !out) {
        if (out) out->error = "Lua 未加载";
        return false;
    }
    lua_State* L = vm->L;
    PrepareRun(vm, result, geom, timeoutMs, cancel, out);

    lua_getglobal(L, "on_event");
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);   /* 脚本没定义 on_event：事件静默忽略 (不产新指令) */
        FinishRun(vm, out);
        return true;
    }
    /* on_event(ev, view, draw) */
    lua_newtable(L);
    lua_pushstring(L, InputKindName(ev.kind)); lua_setfield(L, -2, "type");
    lua_pushstring(L, ev.scope == XJS_PAINT_SCOPE_ROW ? "row" : "block"); lua_setfield(L, -2, "scope");
    lua_pushnumber(L, ev.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, ev.y); lua_setfield(L, -2, "y");
    lua_pushinteger(L, ev.rowIndex); lua_setfield(L, -2, "row");
    lua_pushinteger(L, ev.rowFileId); lua_setfield(L, -2, "fileId");
    lua_pushinteger(L, ev.button); lua_setfield(L, -2, "button");
    lua_pushinteger(L, ev.wheelDelta); lua_setfield(L, -2, "wheel");
    lua_pushinteger(L, ev.mods); lua_setfield(L, -2, "mods");
    lua_pushboolean(L, (ev.mods & XJS_LIST_MOD_SHIFT) != 0); lua_setfield(L, -2, "shift");
    lua_pushboolean(L, (ev.mods & XJS_LIST_MOD_CTRL) != 0); lua_setfield(L, -2, "ctrl");
    lua_pushboolean(L, (ev.mods & XJS_LIST_MOD_ALT) != 0); lua_setfield(L, -2, "alt");
    lua_pushboolean(L, (ev.mods & XJS_LIST_MOD_META) != 0); lua_setfield(L, -2, "meta");
    lua_pushnumber(L, ev.scrollY); lua_setfield(L, -2, "scrollY");
    lua_pushnumber(L, ev.contentH); lua_setfield(L, -2, "contentH");
    lua_pushinteger(L, ev.index); lua_setfield(L, -2, "index");
    lua_pushboolean(L, ev.checked > 0 ? 1 : 0); lua_setfield(L, -2, "checked");
    if (!ev.inputId.empty()) {
        lua_pushlstring(L, ev.inputId.data(), ev.inputId.size()); lua_setfield(L, -2, "id");
    }
    if (!ev.value.empty() || ev.kind == XJS_LIST_INPUT_EDIT ||
        ev.kind == XJS_LIST_INPUT_SUBMIT || ev.kind == XJS_LIST_INPUT_BLUR) {
        lua_pushlstring(L, ev.value.data(), ev.value.size()); lua_setfield(L, -2, "value");
    }
    lua_getglobal(L, "view");
    lua_getglobal(L, "draw");
    const int rc = lua_pcall(L, 3, 0, 0);
    if (rc != LUA_OK) CaptureError(L, out);
    FinishRun(vm, out);
    return rc == LUA_OK;
}

void SetSearchRunner(SearchRunner fn, void* user) {
    g_searchRunner = fn;
    g_searchUser = user;
}

void SetSelectRunner(SelectRunner fn, void* user) {
    g_selectRunner = fn;
    g_selectUser = user;
}

void SetProgressRunner(ProgressRunner fn, void* user) {
    g_progressRunner = fn;
    g_progressUser = user;
}

} // namespace lc
