/*
 * api_ops.cpp — MCP 服务插件的操作表 (一张表 = REST 端点 + GET /api 目录 + MCP 工具)
 * ============================================================================
 * 每个操作一个小函数, 签名统一: int handler(const Args&, std::string* out, std::string* err)
 *   返回值 = HTTP 状态码 (200 成功 / 400 参数 / 403 闸门 / 500 失败 / 503 索引忙)
 *   out = JSON 值原文; err = 失败原因 (必须点名是哪一步、缺什么)
 *
 * 两条数据路, 口径不同, 别混:
 *   ① **插件私有结果对象** (g_res): 检索类操作在上面跑引擎查询, 全程 HTTP 线程, 不碰任何窗口、
 *      不打扰用户。同一时刻只跑一条 (排队), 发起后轮询 IsCompleted, 到点 CancelSearch ——
 *      一路 waitComplete 阻塞到底的话, 超时与"取消"都无处发力 (AI 插件同一条口径)。
 *   ② **窗口的结果对象** (window.state / window.selection): 读"用户屏幕上此刻的东西"。
 *      全部在 UI 线程的作业里读完再回包 —— 窗口随时会被关掉, 结果指针跨线程解引用是悬垂窗口。
 *
 * 界面动作 (选中/滚动/打开/预览/搜索框/胶囊/设置/窗口/Toast/侧栏/插件消息) 一律 UiPost 编组,
 *   作业里调的都是宿主 QueryApi 解析出来的函数指针 —— 那些函数本身就在用户手势的同一条路上,
 *   所以"外部点一行"与"用户点一行"在预览、状态栏、选中高亮上完全同形。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "xjs_mcp_platform.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#include "xunjieso.h"
#include "api_common.h"
#include "api_gif.h"
#include "api_mask.h"
#include "xjs_dataset_api.h"

/* ==================== 通用小口 ==================== */
static std::string JN(long long v) { return std::to_string(v); }
static std::string JB(bool v) { return v ? "true" : "false"; }
static int Ok(std::string* out, std::string body) { *out = std::move(body); return 200; }
static int Bad(std::string* err, const std::string& msg) { *err = msg; return 400; }
static int Denied(std::string* err, const std::string& msg) { *err = msg; return 403; }

/* 失败回包里混着两类事: 调用方把参数写错 (可改完重发) 与引擎/宿主暂时不可用 (可稍后重试)。
   前者必须回 400, 否则 MCP 客户端会把语法错当 503 自动重试, 形成无意义的重试风暴。
   宿主 API 的参数错误统一带 "参数非法"/"目标不存在"; 引擎的查询语法错由失败事件给
   SQL错误/正则错误/Lua错误/多重搜索错误。忙、超时、没引擎等仍走 503。 */
static bool LooksLikeRequestError(const std::string& msg)
{
    static const char* const k词[] = {
        "参数非法", "目标不存在", "SQL错误", "正则错误", "Lua错误", "Lua执行错误",
        "多重搜索错误", "查询条件为空", "missing required argument",
        "设置页名未识别", "设置窗输入载荷被宿主拒绝"
    };
    for (const char* w : k词)
        if (msg.find(w) != std::string::npos) return true;
    return false;
}

static int Busy(std::string* err, const std::string& msg)
{
    *err = msg;
    return LooksLikeRequestError(msg) ? 400 : 503;
}

/* 会改链/改文件/改设置的宿主 API 禁用两步取回 (HostBufCall 的"探大小+填缓冲"会把 handler
 * 完整执行两遍 —— 切换/删除/改名/添加模式这类非幂等操作直接翻车, 2026-11-08 全工具面测试实锤):
 * 这里单次调用 + 预置大缓冲。回包都是小 JSON, 1MB 远够; 万一真超限, PluginBufOut 按 cap 截断,
 * 调用方的 JSON 解析会失败报错 —— 比静默双执行好得多。只读 API 仍走 HostBufCall (两步无副作用)。 */
static int HostCallOnce(const std::function<int(char* buf, int cap)>& call, std::string* out)
{
    std::vector<char> b(1u << 20, 0);
    const int code = call(b.data(), (int)b.size());
    if (code >= 0 && out) out->assign(b.data(), code > 0 ? (size_t)code : 0);
    return code;
}

/* 引擎文本 API 返回内部缓冲: 一律当场拷进 std::string, 不留指针 */
static std::string EngStr(const char* s) { return s ? std::string(s) : std::string(); }
static std::string EngJsonOr(const char* s, const char* fallback)
{
    const std::string v = EngStr(s);
    return v.empty() ? std::string(fallback) : v;
}

/* 路径 → 索引ID。引擎按平台分隔符拆路径 (Windows 只认 '\', POSIX 只认 '/'),
 * 跨平台客户端常把另一端的分隔符原样传来; 直接查失败就换成本机分隔符再查一次。
 * 只影响索引寻址, 不改路径本身, 也不用于文件系统操作。 */
static int LookupIndexedPath(const std::string& path)
{
    if (!g_engine || path.empty()) return -1;
    const int direct = xjs_db_GetFileIdByPathIgnoreCase(g_engine, path.c_str());
    if (direct >= 0) return direct;
#ifdef _WIN32
    const char from = '/', to = '\\';
#else
    const char from = '\\', to = '/';
#endif
    if (path.find(from) == std::string::npos) return -1;
    std::string alt = path;
    for (char& c : alt) if (c == from) c = to;
    return xjs_db_GetFileIdByPathIgnoreCase(g_engine, alt.c_str());
}

static std::string StrArray(const std::vector<std::string>& xs)
{
    std::string j = "[";
    for (size_t i = 0; i < xs.size(); i++) { if (i) j += ","; j += JStr(xs[i]); }
    return j + "]";
}

static std::string PathsJson(const std::vector<std::string>& ps) { return StrArray(ps); }

static XjsWindowToken WindowTok(const Args& a) { return (XjsWindowToken)ArgAnyNum(a, "窗口", "window", 0); }

/* 条数收敛要**说出来**: 静默把 1000 砍成 500 再只给一句"还有更多", 调用方会以为索引里就这么多 */
struct LimitPick { int value; bool clamped; long long asked; };
static LimitPick PickLimit(const Args& a)
{
    LimitPick p;
    p.asked = ArgAnyNum(a, "条数", "limit", 50);
    long long v = p.asked;
    if (v < 1) v = 1;
    if (v > g_limitMax) v = g_limitMax;
    p.value = (int)v;
    p.clamped = (v != p.asked);
    return p;
}
/* 拼进 JSON 对象的一段 (带前导逗号); 没收敛 = 空串, 不加噪音 */
static std::string LimitNote(const LimitPick& p)
{
    if (!p.clamped) return std::string();
    const std::string why = p.asked < 1
        ? "\"条数 小于 1, 已按最小值 1 返回 —— 单次条数范围是 1.." + JN(g_limitMax) + "\""
        : "\"条数 被插件设置「单次返回条数上限」收敛了, 不是索引里只有这么多 —— "
          "要更多就翻页 (偏移), 或让用户在 设置-插件-MCP 服务 调高上限\"";
    return ",\"limit_clamped\":{\"requested\":" + JN(p.asked) + ",\"applied\":" + JN(p.value) +
           ",\"min\":1,\"max\":" + JN(g_limitMax) +
           ",\"说明\":" + why + "}";
}

/* 属性字母串, 与列表"属性"列同口径 (R只读 H隐藏 S系统 D目录 A归档 N正常) */
static std::string AttrText(int attrs)
{
    std::string s;
    if (attrs & FILE_ATTRIBUTE_READONLY) s += 'R';
    if (attrs & FILE_ATTRIBUTE_HIDDEN) s += 'H';
    if (attrs & FILE_ATTRIBUTE_SYSTEM) s += 'S';
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) s += 'D';
    if (attrs & FILE_ATTRIBUTE_ARCHIVE) s += 'A';
    if (s.empty()) s = 'N';
    return s;
}

/* 索引里没开的可选字段: 值给 null + 单列一份"字段未开启"清单, 绝不编 0/空硬凑 */
static bool FieldOn(const char* name) { return g_engine && xjs_db_IsFieldEnabled(g_engine, name) != FALSE; }

/* 字段名归一: 中英文别名一视同仁 (AI 会写 size 也会写"大小") */
static std::vector<std::string> FieldList(const Args& a, const char* def)
{
    const std::string raw = ArgAnyStr(a, "字段", "fields", def);
    std::vector<std::string> out;
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && (raw[i] == ',' || raw[i] == ';' || raw[i] == ' ' || raw[i] == '\t')) i++;
        size_t j = i;
        while (j < raw.size() && raw[j] != ',' && raw[j] != ';') j++;
        std::string f = raw.substr(i, j - i);
        while (!f.empty() && (f.back() == ' ' || f.back() == '\t')) f.pop_back();
        if (f == "大小") f = "size";
        else if (f == "路径") f = "path";
        else if (f == "名称" || f == "文件名") f = "name";
        else if (f == "修改时间") f = "mtime";
        else if (f == "创建时间") f = "ctime";
        else if (f == "访问时间") f = "atime";
        else if (f == "扩展名") f = "ext";
        else if (f == "类型" || f == "分类") f = "type";
        else if (f == "属性") f = "attrs";
        else if (f == "目录" || f == "是否目录") f = "dir";
        else if (f == "别名") f = "alias";
        else if (f == "评分") f = "rating";
        else if (f == "盘符") f = "drive";
        else if (f == "父目录") f = "parent";
        else if (f == "子项数" || f == "子项") f = "children";
        else if (f == "存在" || f == "在磁盘上") f = "exists";
        for (auto& c : f) c = (char)tolower((unsigned char)c);
        /* *_epoch 不是独立字段: 它随 mtime/ctime/atime 自动附给。显式点名时折回基字段并去重,
           否则走"不认识"分支补一个 null, JSON 重复键后值覆盖真值 (2026-11-09 报告实锤)。 */
        if (f == "mtime_epoch") f = "mtime";
        else if (f == "ctime_epoch") f = "ctime";
        else if (f == "atime_epoch") f = "atime";
        if (!f.empty() && std::find(out.begin(), out.end(), f) == out.end()) out.push_back(f);
        i = j;
    }
    if (out.empty()) { out.push_back("path"); }   /* 一条都不认也给得出身份, 别回一排空对象 */
    return out;
}

static void EmitField(std::string& j, int fid, const std::string& f, std::vector<std::string>* off,
                      std::vector<std::string>* unk)
{
    auto noteOff = [&j, &f, off](const char* engName) {
        if (off) {
            for (auto& s : *off) if (s == engName) return;
            off->push_back(engName);
        }
        j += ",\"" + f + "\":null";
    };
    if (f == "id" || f == "fileid") j += ",\"id\":" + JN(fid);
    else if (f == "path" || f == "fullpath") j += ",\"path\":" + JStr(EngStr(xjs_db_GetPath(g_engine, fid)));
    else if (f == "name" || f == "filename") j += ",\"name\":" + JStr(EngStr(xjs_db_GetName(g_engine, fid)));
    else if (f == "ext" || f == "extension") j += ",\"ext\":" + JStr(EngStr(xjs_db_GetFileExt(g_engine, fid)));
    else if (f == "size" || f == "bytes") {
        if (!FieldOn("文件大小")) noteOff("文件大小");
        else j += ",\"size\":" + JN(xjs_db_GetFileSize(g_engine, fid));
    } else if (f == "mtime" || f == "modified") {
        if (!FieldOn("修改时间")) noteOff("修改时间");
        else {
            const long long t = xjs_db_GetModifyTime(g_engine, fid);
            j += ",\"mtime\":\"" + MsToTimeText(t) + "\",\"mtime_epoch\":" + JN(MsToEpochSec(t));
        }
    } else if (f == "ctime" || f == "created") {
        if (!FieldOn("创建时间")) noteOff("创建时间");
        else {
            const long long t = xjs_db_GetCreateTime(g_engine, fid);
            j += ",\"ctime\":\"" + MsToTimeText(t) + "\",\"ctime_epoch\":" + JN(MsToEpochSec(t));
        }
    } else if (f == "atime" || f == "accessed") {
        if (!FieldOn("访问时间")) noteOff("访问时间");
        else {
            const long long t = xjs_db_GetAccessTime(g_engine, fid);
            j += ",\"atime\":\"" + MsToTimeText(t) + "\",\"atime_epoch\":" + JN(MsToEpochSec(t));
        }
    } else if (f == "attrs" || f == "attributes") {
        if (!FieldOn("文件属性")) noteOff("文件属性");
        else {
            const int at = xjs_db_GetFileAttributes(g_engine, fid);
            j += ",\"attrs\":" + JN(at) + ",\"attr_text\":" + JStr(AttrText(at));
        }
    } else if (f == "dir" || f == "isdir") j += ",\"dir\":" + JB(xjs_db_IsDir(g_engine, fid) != FALSE);
    else if (f == "type" || f == "filetype") {
        j += ",\"type_code\":" + JN(xjs_db_GetFileType(g_engine, fid)) +
             ",\"type\":" + JStr(EngStr(xjs_db_GetFileTypeStr(g_engine, fid)));
    } else if (f == "alias") {
        if (!FieldOn("别名")) noteOff("别名");
        else {
            const std::string al = EngStr(xjs_db_GetAlias(g_engine, fid));
            j += ",\"alias\":" + (al.empty() ? std::string("null") : JStr(al));
        }
    } else if (f == "rating" || f == "score") {
        if (!FieldOn("文件评分")) noteOff("文件评分");
        else j += ",\"rating\":" + JN(xjs_db_GetRating(g_engine, fid));
    } else if (f == "drive") j += ",\"drive\":" + JN(xjs_db_GetDriveLetter(g_engine, fid));
    else if (f == "parent" || f == "dirpath") j += ",\"parent\":" + JStr(EngStr(xjs_db_GetParentDirectory(g_engine, fid)));
    else if (f == "parentid") j += ",\"parent_id\":" + JN(xjs_db_GetParentDirectoryId(g_engine, fid));
    else if (f == "children") {
        j += ",\"children_files\":" + JN(xjs_db_GetChildrenCount(g_engine, fid, 3)) +
             ",\"children_dirs\":" + JN(xjs_db_GetChildrenCount(g_engine, fid, 4));
    } else if (f == "subtree") {   /* 整棵子树: 引擎侧一趟, 比调用方自己递归便宜得多 */
        j += ",\"subtree_files\":" + JN(xjs_db_GetChildrenCount(g_engine, fid, 0)) +
             ",\"subtree_dirs\":" + JN(xjs_db_GetChildrenCount(g_engine, fid, 1));
    } else if (f == "exists") {
        const std::wstring p = Utf8ToW(EngStr(xjs_db_GetPath(g_engine, fid)));
        j += ",\"exists\":" + JB(!p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES);
    } else if (f == "broken") j += ",\"broken\":" + JB(xjs_db_IsFileIdBroken(g_engine, fid) != FALSE);
    else {
        /* 不认识的字段名: 值给 null 但必须点名 —— 静默 null 会被当成"索引里这个字段是空的"
           (2026-11-09 复测: fields=content 回 null 却不在 字段未开启 里, 与文档承诺不符)。 */
        if (unk) {
            bool dup = false;
            for (const auto& s : *unk) if (s == f) { dup = true; break; }
            if (!dup) unk->push_back(f);
        }
        j += ",\"" + f + "\":null";
    }
}

static std::string FidBlock(int fid, const std::vector<std::string>& fs, std::vector<std::string>* off,
                            std::vector<std::string>* unk)
{
    std::string j = "{\"id\":" + JN(fid);
    for (auto& f : fs) {
        if (f == "id") continue;
        EmitField(j, fid, f, off, unk);   /* 每个分支自带前导逗号, 这里别再加 (重复 = 双逗号坏 JSON) */
    }
    return j + "}";
}

/* ==================== 私有结果对象: 检索 (HTTP 线程, 不碰窗口) ==================== */
static xjs_result* g_res = nullptr;
/* 私有结果对象全局共享，所有创建/查询/读取/销毁都串行在这把递归锁下 */
static std::recursive_mutex g_resMx;

/* 内容片段与失败原因: 引擎只在命中/失败那一刻把数据推给回调 (不留存), 所以自己攒一张小表。
   回调在 TBB 工作线程被调 → 只拷字节 + 上小锁, 不干别的 (引擎读锁内, 禁止阻塞)。 */
struct Snip { std::string text; int off = 0; int len = 0; int line = -1; };
static std::mutex g_cbMx;
static std::map<int, Snip> g_snips;
static std::string g_failJson;
static bool g_snipOn = false;
static bool g_snipFull = false;
static const size_t kSnipCap = 4000;

static int XJS_CALL SnipCb(void*, xjs_engine*, xjs_result*, int, int fileId, const char* snippetUtf8,
                           int snippetLen, int keywordOffset, int keywordLen, int lineNumber)
{
    if (!snippetUtf8 || snippetLen <= 0) return 0;
    std::lock_guard<std::mutex> lk(g_cbMx);
    if (!g_snipOn || g_snips.size() >= kSnipCap) { g_snipFull = true; return 0; }
    Snip s;
    s.text.assign(snippetUtf8, (size_t)snippetLen);
    s.off = keywordOffset;
    s.len = keywordLen;
    s.line = lineNumber;
    g_snips[fileId] = std::move(s);
    return 0;
}

static int XJS_CALL FailedCb(void*, xjs_engine*, xjs_result*, int, const char* errorJson)
{
    std::lock_guard<std::mutex> lk(g_cbMx);
    g_failJson = errorJson ? errorJson : "";
    return 0;
}

/* 建对象 + 挂回调。结果对象必须在引擎空闲态建: 建库/扫描中建出来的会被永久定成文件名序 (SDK 红线) */
static bool EnsurePrivateResult(std::string* err)
{
    std::lock_guard<std::recursive_mutex> lk(g_resMx);
    if (g_res && xjs_result_IsEffective(g_res)) return true;
    if (!g_engine) { if (err) *err = "引擎句柄不可用"; return false; }
    const int st = xjs_db_GetEngineState(g_engine);
    if (st != 0) {
        if (err) *err = "引擎忙 (状态 " + JN(st) + ": 正在加载/保存/扫描), 稍后再试";
        return false;
    }
    g_res = xjs_result_Create(g_engine);
    if (!g_res) { if (err) *err = "结果对象创建失败: " + EngineLastMsg(); return false; }
    xjs_result_SetCallback(g_res, XJS_RESULT_EVENT_SNIPPET, (const void*)&SnipCb, nullptr);
    xjs_result_SetCallback(g_res, XJS_RESULT_EVENT_FAILED, (const void*)&FailedCb, nullptr);
    xjs_result_SetSnippetLimit(g_res, 600);
    return true;
}

void OpsCleanup()
{
    std::lock_guard<std::recursive_mutex> lk(g_resMx);
    if (g_res) {
        if (g_engine) xjs_result_Destroy(g_res);   /* 内部异步删除线程执行 */
        g_res = nullptr;
    }
}

/* ==================== 客户端取消 (notifications/cancelled) ====================
 * 本服务没有推送通道, progress 发不出去; 但"客户端撤销"是它**发过来**的, 收得住。
 * 一条 tools/call 正在跑长查询时客户端超时撤销, 不真取消的话引擎那条还在跑, 下一次调用还得排队。
 * 登记 requestId → 标志地址 (标志本体活在调用栈上, 所以结束必须摘登记, 否则就是悬垂指针);
 * 跑查询的那条 HTTP 线程自己留一份 thread_local 指针, 轮询每圈看一眼。 */
static std::mutex g_cxlMx;
static std::map<std::string, std::atomic<bool>*> g_cxl;
static thread_local std::atomic<bool>* t_cxl = nullptr;
static const char* const kCancelled = "查询已被客户端取消 (notifications/cancelled)";

void QueryCancelBegin(const std::string& idJson, std::atomic<bool>* flag)
{
    std::lock_guard<std::mutex> lk(g_cxlMx);
    g_cxl[idJson] = flag;
    t_cxl = flag;
}

void QueryCancelEnd(const std::string& idJson)
{
    std::lock_guard<std::mutex> lk(g_cxlMx);
    g_cxl.erase(idJson);
    t_cxl = nullptr;
}

void QueryCancelMark(const std::string& idJson)
{
    std::lock_guard<std::mutex> lk(g_cxlMx);
    auto it = g_cxl.find(idJson);
    if (it != g_cxl.end()) it->second->store(true);   /* 查不到 = 那条已经跑完了, 无需取消 */
}

/* SQL GROUP BY 结果对象在非紧凑态会把每个组成员展开成一行字段值：
   626 万行两列分组实测 SQL输出约 478 MiB。MCP 聚合查询只读 分组/聚合值，
   与宿主窗口一致按本轮查询设置紧凑输出；每轮都显式设置并复位投影开关，
   避免上一轮分组查询的紧凑态残留到普通 SQL。 */
static bool IsGroupByQuery(const std::string& q)
{
    std::string s = q;
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s.find("group by") != std::string::npos;
}

/* 异步发起 + 轮询等完成 (到点取消 / 客户端撤销也取消)。同一结果对象串行: 后来的排队等, 不并发跑两条查询 */
static bool RunQuery(const std::string& q, int kt, const std::string& scopeJson, DWORD timeoutMs,
                     bool wantSnippets, std::string* err)
{
    err->clear();
    if (q.empty()) { *err = "查询条件为空"; return false; }
    std::lock_guard<std::recursive_mutex> resLk(g_resMx);
    if (!EnsurePrivateResult(err)) return false;
    bool ok = false;
    do {
        /* 排队期间就被撤销了 = 别再发起 (引擎那条查询一跑起来就是几秒到几十秒的白工) */
        if (t_cxl && t_cxl->load()) { *err = kCancelled; break; }
        {
            std::lock_guard<std::mutex> lk(g_cbMx);
            g_snips.clear();
            g_failJson.clear();
            g_snipFull = false;
            g_snipOn = wantSnippets;
        }
        const bool compactGroup = IsGroupByQuery(q);
        xjs_result_SetSQLCompactGroupOutput(g_res, compactGroup ? TRUE : FALSE);
        xjs_result_SetSQLCompactGroupNoProjection(g_res, FALSE);
        const int fp = xjs_result_Query(g_res, q.c_str(), kt, scopeJson.empty() ? nullptr : scopeJson.c_str(), FALSE);
        if (fp < 0) { *err = "查询发起失败: " + EngineLastMsg(); break; }
        const DWORD t0 = GetTickCount();
        bool timedOut = false, cancelled = false;
        while (!xjs_result_IsCompleted(g_res, fp)) {
            if (t_cxl && t_cxl->load()) { cancelled = true; break; }
            if (GetTickCount() - t0 > timeoutMs) { timedOut = true; break; }
            Sleep(15);
        }
        if (cancelled) {
            xjs_result_CancelSearch(g_res, fp, TRUE);
            *err = kCancelled;
            break;
        }
        if (timedOut) {
            xjs_result_CancelSearch(g_res, fp, TRUE);
            *err = "查询超过 " + JN((long long)(timeoutMs / 1000)) + " 秒已取消 (内容搜索很慢: 缩小 范围/条件, 或加大 超时毫秒)";
            break;
        }
        std::string failed;
        { std::lock_guard<std::mutex> lk(g_cbMx); failed = g_failJson; }
        if (!failed.empty()) { *err = "搜索失败: " + failed; break; }   /* 正则/SQL 编译失败只报这个事件 */
        ok = true;
    } while (false);
    return ok;
}

/* 通配符/正则/SQL/Lua/多重 —— 引擎的 keyword_type 数字 */
static int KeywordType(const std::string& t)
{
    std::string s = t;
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    if (s == "regex" || s == "re" || s == "正则") return XJS_KEYWORD_REGEX;
    if (s == "sql") return XJS_KEYWORD_SQL;
    if (s == "lua" || s == "lua_filter" || s == "过滤") return XJS_KEYWORD_LUA;
    if (s == "lua_exec" || s == "exec" || s == "执行") return XJS_KEYWORD_LUA_EXEC;
    if (s == "multi" || s == "chain" || s == "多重" || s == "链") return XJS_KEYWORD_MULTI;
    if (s == "wildcard" || s == "wild" || s == "通配符" || s.empty()) return XJS_KEYWORD_WILDCARD;
    return -99;
}

/* ==================== 只读: 索引与引擎实况 ==================== */
/* 插件自己的五道闸 + 目录白名单 + 条数上限 + 录制天花板 = AI 判断"我现在能不能做这件事"的唯一事实源。
   旧版 闸门 只给三项, 想知道「允许截图落盘」「允许 GIF 录屏落盘」「危险动作要确认」
   「允许操作的目录」只能靠撞一次错误; get_stats 与 get_settings 共用这一份生成, 不写第二张表。 */
static std::string GatesJson()
{
    std::string dirs = "[";
    for (size_t i = 0; i < g_opDirs.size(); i++) {
        if (i) dirs += ",";
        dirs += JStr(W2Utf8(g_opDirs[i]));
    }
    dirs += "]";
    return "{\"界面操作\":" + JB(g_opsAllow) +
           ",\"改磁盘\":" + JB(g_diskAllow) +
           ",\"截图落盘\":" + JB(g_shotSaveAllow) +
           ",\"GIF录屏落盘\":" + JB(g_gifSaveAllow) +
           ",\"危险动作确认\":" + JB(g_confirmWrites) +
           ",\"允许操作的目录\":" + dirs +
           ",\"单次条数上限\":" + JN(g_limitMax) +
           ",\"最大录制秒数\":" + JN(g_gifMaxSec) + "}";
}

static int OpStats(const Args& a, std::string* out, std::string* err)
{
    (void)a;
    if (!g_engine) return Busy(err, "引擎句柄不可用");
    const int 状态 = xjs_db_GetEngineState(g_engine);
    static const char* const k状态名[] = {"空闲", "加载", "保存", "扫描", "同步", "搜索"};
    const char* 状态名 = (状态 >= 0 && 状态 <= 5) ? k状态名[状态] : "未知";
    const std::string j = "{\"文件总数\":" + JN(xjs_db_GetFileCount(g_engine)) +
        ",\"文件总数含目录\":" + JN(xjs_db_GetFileCount(g_engine)) +
        ",\"文件ID槽位总数\":" + JN(xjs_db_GetFileCountEX(g_engine)) +
        ",\"内存\":" + JStr(EngStr(xjs_db_GetMemorySizeString(g_engine))) +
        ",\"内存字节\":" + JN(xjs_db_GetMemorySize(g_engine)) +
        ",\"引擎状态\":" + JN(状态) +
        ",\"状态名\":" + JStr(状态名) +
        ",\"正在空闲\":" + JB(状态 == XJS_DB_STATE_IDLE) +
        ",\"正在加载\":" + JB(状态 == XJS_DB_STATE_LOADING) +
        ",\"正在保存\":" + JB(状态 == XJS_DB_STATE_SAVING) +
        ",\"正在扫描\":" + JB(状态 == XJS_DB_STATE_SCANNING) +
        ",\"正在搜索\":" + JB(xjs_IsSearching(g_engine) != FALSE) +
        ",\"扫描进度\":" + std::to_string(xjs_db_GetScanProgress(g_engine)) +
        ",\"数据库版本\":" + std::to_string(xjs_db_GetDatabaseVersion(g_engine)) +
        ",\"待同步条数\":" + JN(xjs_sync_GetPendingCount(g_engine)) +
        ",\"同步运行\":" + JB(xjs_sync_IsRunning(g_engine) != FALSE) +
        ",\"同步监控盘\":" + EngJsonOr(xjs_sync_GetActiveDrives(g_engine), "[]") +
        ",\"同步登记盘\":" + EngJsonOr(xjs_sync_GetMonitoredDrives(g_engine), "[]") +
        ",\"盘同步状态\":" + EngJsonOr(xjs_sync_GetDriveStatusJson(g_engine), "[]") +
        ",\"盘变化监听\":" + JB(xjs_sync_IsDriveWatch(g_engine) != FALSE) +
        ",\"待取图标\":" + JN(xjs_icon_GetPendingCount(g_engine)) +
        ",\"已开启字段\":" + EngJsonOr(xjs_db_GetEnabledFields(g_engine), "[]") +
        ",\"盘符\":" + EngJsonOr(xjs_db_GetDrivesJson(g_engine, 0), "[]") +
        ",\"排除目录\":" + EngJsonOr(xjs_db_GetExcludedDirs(g_engine), "[]") +
        ",\"引擎版本\":" + JStr(EngStr(xjs_GetVersion())) +
        ",\"加载保存性能\":" + JStr(EngStr(xjs_db_GetPerformanceText(g_engine, XJS_PERF_FORMAT_TEXT))) +
        ",\"遍历性能\":" + JStr(EngStr(xjs_db_GetScanPerformanceText(g_engine, XJS_PERF_FORMAT_TEXT))) +
        ",\"同步性能\":" + JStr(EngStr(xjs_sync_GetPerformanceText(g_engine, XJS_PERF_FORMAT_TEXT))) +
        ",\"闸门\":" + GatesJson() +
        ",\"用法\":\"机器实况看这里; 检索用 search_files; 屏幕现状看 get_window_state; 全清单 GET /api\"}";
    return Ok(out, j);
}

/* 分类表 / 可排序列 / 搜索设置 = 结果对象上的元数据, 建一个私有的问一趟即可 (不跑查询) */
static int OpFields(const Args& a, std::string* out, std::string* err)
{
    (void)a;
    std::lock_guard<std::recursive_mutex> lk(g_resMx);
    std::string qe;
    if (!EnsurePrivateResult(&qe)) return Busy(err, qe);
    std::string j = "{\"已开启字段\":" + EngJsonOr(xjs_db_GetEnabledFields(g_engine), "[]") +
        ",\"可选字段\":[\"文件大小\",\"修改时间\",\"文件评分\",\"别名\",\"文件属性\",\"创建时间\",\"访问时间\"]" +
        ",\"字段开关\":{\"文件大小\":" + JB(FieldOn("文件大小")) + ",\"修改时间\":" + JB(FieldOn("修改时间")) +
        ",\"文件评分\":" + JB(FieldOn("文件评分")) + ",\"别名\":" + JB(FieldOn("别名")) +
        ",\"文件属性\":" + JB(FieldOn("文件属性")) + ",\"创建时间\":" + JB(FieldOn("创建时间")) +
        ",\"访问时间\":" + JB(FieldOn("访问时间")) + "}" +
        ",\"筛选分类\":" + EngJsonOr(xjs_result_GetAllFilter(g_res), "[]") +
        ",\"可排序列\":" + EngJsonOr(xjs_result_GetAllSortFieldArray(g_res), "[]") +
        ",\"搜索设置\":" + EngJsonOr(xjs_result_GetSearchSettings(g_res), "{}") +
        ",\"说明\":\"开关为假的字段: SQL/Lua 里不能引用, 检索结果里给 null; 分类名是 @分类: 与 search_files 的 分类 参数吃的值\"}";
    return Ok(out, j);
}

static int OpFile(const Args& a, std::string* out, std::string* err)
{
    if (!g_engine) return Busy(err, "引擎句柄不可用");
    int fid = (int)ArgAnyNum(a, "文件ID", "id", -1);
    const std::string path = ArgAnyStr(a, "路径", "path", "");
    if (fid < 0 && !path.empty()) fid = LookupIndexedPath(path);
    if (fid < 0) return Bad(err, path.empty() ? "要给 文件ID 或 路径" : ("这个路径不在索引里: " + path));
    if (!xjs_db_IsFileIdValid(g_engine, fid)) return Bad(err, "文件ID 无效 (库变了? 重新 search_files 拿新 ID)");
    const std::vector<std::string> all = {
        "path", "name", "ext", "size", "mtime", "ctime", "atime", "attrs", "dir", "type",
        "alias", "rating", "drive", "parent", "children", "subtree", "exists", "broken"
    };
    const std::vector<std::string> want = ArgAnyStr(a, "字段", "fields", "").empty() ? all : FieldList(a, "");
    std::vector<std::string> off, unk;
    /* 先取块再拼清单: 同一表达式里 FidBlock 与 StrArray(off/unk) 的求值顺序 unspecified
       (MSVC 从右往左 = 清单先读空表), 与"实参内联求值顺序"那条红线同族。 */
    const std::string block = FidBlock(fid, want, &off, &unk);
    std::string j = "{\"文件\":" + block + ",\"字段未开启\":" + StrArray(off) +
                    ",\"字段不认识\":" + StrArray(unk);
    /* 图标 (PNG, 引擎侧有缓存): 显式要才给, 免得每条目都带几 KB base64 */
    if (ArgAnyFlag(a, "图标", "icon", false)) {
        std::lock_guard<std::recursive_mutex> lk(g_resMx);
        std::string qe;
        if (!EnsurePrivateResult(&qe)) return Busy(err, qe);
        int len = 0;
        const void* png = xjs_result_GetFileIco(g_res, fid, -1, 32, &len, nullptr);
        if (png && len > 0)
            j += ",\"图标32_png_base64\":" + JStr(B64Encode((const char*)png, (size_t)len));
        else
            j += ",\"图标32_png_base64\":null";
    }
    return Ok(out, j + "}");
}

static int OpChildren(const Args& a, std::string* out, std::string* err)
{
    if (!g_engine) return Busy(err, "引擎句柄不可用");
    int fid = (int)ArgAnyNum(a, "文件ID", "id", -1);
    const std::string path = ArgAnyStr(a, "路径", "path", "");
    if (fid < 0 && !path.empty()) fid = LookupIndexedPath(path);
    if (fid < 0) {
        if (!path.empty())
            return Bad(err, "路径不在索引里 (目录可能未索引/已删除): " + path);
        if (a.Has("文件ID") || a.Has("id"))
            return Bad(err, "文件ID 不在索引里: " + std::to_string((int)ArgAnyNum(a, "文件ID", "id", -1)));
        return Bad(err, "要给 文件ID 或 路径");
    }
    if (!xjs_db_IsDir(g_engine, fid)) return Bad(err, "这个条目不是目录");
    const bool rec = ArgAnyFlag(a, "递归", "recursive", false);
    const LimitPick lim = PickLimit(a);
    const int limit = lim.value;
    const long long offsetRaw = ArgAnyNum(a, "偏移", "offset", 0);
    if (offsetRaw < 0) return Bad(err, "偏移不能为负数");
    if (offsetRaw > 2147483647LL - limit - 1) return Bad(err, "偏移超出范围");
    const int offset = (int)offsetRaw;
    long long childTotal = -1;
    if (offset > 0) {
        childTotal = rec ? xjs_db_GetChildrenCount(g_engine, fid, XJS_CHILDREN_TREE_ALL)
                         : (long long)xjs_db_GetChildrenCount(g_engine, fid, XJS_CHILDREN_DIRECT_FILES)
                           + xjs_db_GetChildrenCount(g_engine, fid, XJS_CHILDREN_DIRECT_DIRS);
        if (offset >= childTotal) {
            return Ok(out, "{\"目录\":" + JStr(EngStr(xjs_db_GetPath(g_engine, fid))) + ",\"递归\":" + JB(rec) +
                           ",\"取到\":0,\"还有更多\":false,\"字段未开启\":[],\"字段不认识\":[]" +
                           LimitNote(lim) + ",\"items\":[]}");
        }
    }
    const long long want = (long long)offset + limit + 1;
    const size_t bufSize = (size_t)(childTotal > 0 && want > childTotal ? childTotal : want);
    std::vector<int> buf(bufSize);
    const int got = xjs_db_GetChildrenIds(g_engine, fid, rec ? TRUE : FALSE, buf.data(), (int)buf.size());
    const auto fs = FieldList(a, "name,dir,size,mtime,ext");
    std::vector<std::string> off, unk;
    std::string items = "[";
    int n = 0;
    for (int i = offset; i < got && n < limit; i++) {
        const int c = buf[(size_t)i];
        if (c < 0 || !xjs_db_IsFileIdValid(g_engine, c)) continue;
        if (n) items += ",";
        items += FidBlock(c, fs, &off, &unk);
        n++;
    }
    items += "]";
    return Ok(out, "{\"目录\":" + JStr(EngStr(xjs_db_GetPath(g_engine, fid))) + ",\"递归\":" + JB(rec) +
                   ",\"取到\":" + JN(n) + ",\"还有更多\":" + JB(got > (long long)offset + limit) +
                   ",\"字段未开启\":" + StrArray(off) + ",\"字段不认识\":" + StrArray(unk) + LimitNote(lim) + ",\"items\":" + items + "}");
}

/* ==================== 检索 ==================== */
/* 范围参数归一成引擎的 SearchFilterConfig 形状 ({"搜索范围":[{"路径","递归子目录"}]}):
   引擎只认这份中文键, 且路径不存在时**静默忽略整个范围回全库** (2026-11-09 实测: 文档承诺的
   [{"path","recursive"}] 写法原样透传 = 任何写法都不生效)。所以这里收 对象数组/纯路径数组/单路径,
   逐条验"绝对路径且磁盘上真是目录", 验不过整条拒绝 —— 宁可报错也不回一份冒充"目录级"的全库数。
   已按引擎形状给的 (带 搜索范围 键) 也收, 同样逐条验。 */
static bool NormalizeScope(const std::string& raw, std::string* engineJson, std::string* normalized, std::string* err)
{
    picojson::value v;
    const bool okJson = picojson::parse(v, raw).empty();
    if (okJson && v.is<picojson::object>()) {
        auto it = v.get<picojson::object>().find("搜索范围");
        if (it != v.get<picojson::object>().end() && it->second.is<picojson::array>()) v = it->second;
        else { *err = "范围 要给路径数组, 或引擎形状 {\"搜索范围\":[{\"路径\":\"D:\\\\x\",\"递归子目录\":true}]}"; return false; }
    }
    picojson::array entries;
    if (okJson && v.is<picojson::array>()) entries = v.get<picojson::array>();
    else {
        /* JSON 字符串取它的值; 解析不动 = REST 查询串里的裸路径, 原样当单条收 */
        const std::string one = (okJson && v.is<std::string>()) ? v.get<std::string>() : raw;
        if (one.empty()) { *err = "范围 要给路径数组, 如 [{\"路径\":\"D:\\\\x\",\"递归子目录\":true}] 或 [\"D:\\\\x\"]"; return false; }
        entries.push_back(picojson::value(one));
    }
    if (entries.empty()) { *err = "范围 是空数组 = 没有范围; 不限范围就别给这个参数"; return false; }
    std::string ej = "{\"搜索范围\":[";
    std::string nj = "[";
    for (size_t i = 0; i < entries.size(); i++) {
        const picojson::value& e = entries[i];
        std::string path;
        bool rec = true;
        if (e.is<std::string>()) path = e.get<std::string>();
        else if (e.is<picojson::object>()) {
            const picojson::object& o = e.get<picojson::object>();
            for (const char* k : { "路径", "path" }) {
                auto it = o.find(k);
                if (it != o.end() && it->second.is<std::string>()) { path = it->second.get<std::string>(); break; }
            }
            for (const char* k : { "递归子目录", "递归", "recursive" }) {
                auto it = o.find(k);
                if (it == o.end()) continue;
                if (it->second.is<bool>()) rec = it->second.get<bool>();
                else if (it->second.is<double>()) rec = it->second.get<double>() != 0;
                else if (it->second.is<std::string>()) {
                    const std::string s = it->second.get<std::string>();
                    rec = !(s == "0" || s == "false" || s == "否");
                }
                break;
            }
        }
        if (path.empty()) { *err = "范围 第 " + JN((long long)i + 1) + " 条没有路径 (要 路径/path 键或纯字符串)"; return false; }
        const std::wstring full = NormalizePath(Utf8ToW(path));
#ifdef _WIN32
        const bool absolute = full.size() >= 3 && full[1] == L':' &&
                              (full[2] == L'\\' || full[2] == L'/');
#else
        const bool absolute = !full.empty() && full[0] == L'/';
#endif
        if (!absolute) {
            *err = "范围 的路径要是绝对路径: " + path;
            return false;
        }
        const DWORD at = GetFileAttributesW(full.c_str());
        if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) {
            *err = "范围 的目录不存在 (引擎会静默忽略它回全库, 所以这里直接拒): " + path;
            return false;
        }
        const std::string p8 = W2Utf8(full);
        if (i) { ej += ","; nj += ","; }
        ej += "{\"路径\":" + JStr(p8) + ",\"递归子目录\":" + JB(rec) + "}";
        nj += "{\"路径\":" + JStr(p8) + ",\"递归子目录\":" + JB(rec) + "}";
    }
    *engineJson = ej + "]}";
    *normalized = nj + "]";
    return true;
}


static int OpSearch(const Args& a, std::string* out, std::string* err)
{
    if (!g_engine) return Busy(err, "引擎句柄不可用");
    const std::string type = ArgAnyStr(a, "类型", "type", "wildcard");
    const int kt = KeywordType(type);
    if (kt == -99) return Bad(err, "类型 只认 wildcard|regex|sql|lua|lua_exec|multi (中英都认)");
    std::string q = ArgAnyStr(a, "条件", "q", "");
    if (q.empty()) q = ArgAnyStr(a, "查询", "query", "");
    /* 链不进 multi 档绝不静默当普通词搜 (2026-11-11 全工具面实测实锤: ms 给了、类型漏了,
       结果按字面量 q 跑通配符 —— 回的是错结果还不吭声): 要么类型=multi, 要么明说怎么改 */
    const std::string msGiven = ArgAnyJson(a, "链", "ms", "");
    if (kt == XJS_KEYWORD_MULTI) {
        /* 缺省必须空串: 第二参是"缺省值"不是别名 —— 曾写成"ms", 没给链时把字面量"ms"当查询静默搜错 */
        std::string ms = msGiven;
        if (ms.empty()) ms = q;
        if (ms.empty())
            return Bad(err, "类型=multi 要给 链 (阶段数组), 形如 [{\"搜索模式\":\"通配符\",\"搜索词\":\"报告\"}]");
        q = ms;
    } else if (!msGiven.empty()) {
        return Bad(err, "给了 链 (ms) 但 类型 不是 multi —— 普通档不认阶段数组, 请补 类型=multi 重发 "
                        "(或者你要的就是普通搜索: 把 链 去掉, 条件 里写关键词)");
    } else if (kt != XJS_KEYWORD_SQL && kt != XJS_KEYWORD_LUA && kt != XJS_KEYWORD_LUA_EXEC &&
               q.size() > 2 && q[0] == '[' && q.find("\"搜索模式\"") != std::string::npos) {
        return Bad(err, "条件 看着是多重搜索的阶段数组 —— 请补 类型=multi 重发 (普通档会把整段 JSON 当关键词字面量)");
    }
    if (q.empty()) return Bad(err, "missing required argument: q (条件)");
    const std::string scopeRaw = ArgAnyJson(a, "范围", "scope", "");
    std::string scope, scopeApplied;
    if (!scopeRaw.empty()) {
        if (kt == XJS_KEYWORD_LUA_EXEC)
            return Bad(err, "Lua 执行 (lua_exec) 不支持搜索范围 (引擎口径): 去掉 范围, 或在脚本里自己按路径筛");
        std::string serr;
        if (!NormalizeScope(scopeRaw, &scope, &scopeApplied, &serr)) return Bad(err, serr);
    }
    const LimitPick lim = PickLimit(a);
    const int limit = lim.value;
    const long long offsetRaw = ArgAnyNum(a, "偏移", "offset", 0);
    if (offsetRaw < 0) return Bad(err, "偏移不能为负数");
    if (offsetRaw > 2147483647LL) return Bad(err, "偏移超出范围 (最大 2147483647)");
    const int offset = (int)offsetRaw;
    const long long timeoutRaw = ArgAnyNum(a, "超时毫秒", "timeout", 30000);
    if (timeoutRaw <= 0) return Bad(err, "超时毫秒必须大于 0");
    if (timeoutRaw > 4294967295LL) return Bad(err, "超时毫秒超出范围 (最大 4294967295)");
    const DWORD timeoutMs = (DWORD)timeoutRaw;
    const bool wantSnip = ArgAnyFlag(a, "片段", "snippet", false);
    const bool wantStats = ArgAnyFlag(a, "统计", "stats", false);
    const bool wantTable = ArgAnyFlag(a, "表格", "table", kt == XJS_KEYWORD_SQL);
    const auto fs = FieldList(a, "path,dir,size,mtime,ext");
    const std::string filter = ArgAnyStr(a, "分类", "filter", "");

    /* 分类筛选: 私有结果对象跨请求复用, 分类**每次查询都要显式置** —— 不传 = 复位「全部」。
       旧版只在传了 分类 时才设, 上一次的档会粘到后续所有查询上 (2026-11-09 实测: filter=图片 之后
       不传 filter 的 q=* 也只回图片, 整库统计整体缩到那一类且回包看不出)。 */
    /* 私有结果对象从设分类→查询→读取结果/表格全程独占，避免并发请求改掉同一对象 */
    std::lock_guard<std::recursive_mutex> resLk(g_resMx);
    std::string qerr;
    if (!EnsurePrivateResult(&qerr)) return Busy(err, qerr);
    std::string fj = "[\"全部\"]";
    if (!filter.empty()) {
        picojson::value fv;
        if (picojson::parse(fv, filter).empty() && fv.is<picojson::array>()) {
            /* 数组元素必须是分类名字符串：混进数字/对象不能静默丢掉，否则回包
               filter_applied 与调用方 JSON 不一致。 */
            for (const auto& v : fv.get<picojson::array>()) {
                if (!v.is<std::string>())
                    return Bad(err, "分类 JSON 数组的元素只能是字符串分类名");
            }
            fj = filter;
        }
        else {
            /* "图片、视频" / "图片,视频" / 单名 一律归一成 JSON 数组 */
            std::vector<std::string> parts;
            size_t i = 0;
            const std::string s = filter;
            while (i < s.size()) {
                while (i < s.size() && (s[i] == ',' || s[i] == ';' || s[i] == ' ')) i++;
                size_t j = i;
                while (j < s.size() && s[j] != ',' && s[j] != ';') j++;
                std::string one = s.substr(i, j - i);
                /* UTF-8 的「、」= E3 80 81: 按字节切掉 */
                std::string norm;
                for (size_t k = 0; k < one.size();) {
                    if (k + 2 < one.size() && (unsigned char)one[k] == 0xE3 && (unsigned char)one[k + 1] == 0x80 &&
                        (unsigned char)one[k + 2] == 0x81) { norm += '\x01'; k += 3; continue; }
                    norm += one[k++];
                }
                size_t p = 0;
                while (p <= norm.size()) {
                    size_t sp = norm.find('\x01', p);
                    if (sp == std::string::npos) sp = norm.size();
                    std::string piece = norm.substr(p, sp - p);
                    while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) piece.pop_back();
                    if (!piece.empty()) parts.push_back(piece);
                    p = sp + 1;
                }
                i = j;
            }
            fj = PathsJson(parts);
        }
    }
    /* 分类名逐项校验：引擎 SetSelectedFilter 对未知名字会回落「全部」（宿主人手点分类
       永远不会传错名，这个回落是兼容旧接口用的）。MCP 是机器输入，拼错必须 400，
       否则 分类=火星文件 会静默变成全库查询。 */
    {
        picojson::value 请求值;
        picojson::value 全部值;
        std::vector<std::string> 请求名;
        if (picojson::parse(请求值, fj).empty() && 请求值.is<picojson::array>()) {
            for (const auto& v : 请求值.get<picojson::array>())
                if (v.is<std::string>()) 请求名.push_back(v.get<std::string>());
        }
        if (!请求名.empty() &&
            picojson::parse(全部值, EngJsonOr(xjs_result_GetAllFilter(g_res), "[]")).empty() &&
            全部值.is<picojson::array>()) {
            std::vector<std::string> 可用名;
            for (const auto& v : 全部值.get<picojson::array>()) {
                if (v.is<picojson::object>() && v.get("名称").is<std::string>())
                    可用名.push_back(v.get("名称").get<std::string>());
            }
            for (const auto& 名 : 请求名) {
                if (名 == "全部") continue;
                if (std::find(可用名.begin(), 可用名.end(), 名) == 可用名.end()) {
                    std::string 可用;
                    for (const auto& n : 可用名) { if (!可用.empty()) 可用 += "、"; 可用 += n; }
                    return Bad(err, "未知分类: " + 名 + "；可用分类: " + 可用);
                }
            }
        }
    }
    const BOOL set = xjs_result_SetSelectedFilter(g_res, fj.c_str());
    if (!set) return Bad(err, "分类设不上 (名字不在筛选表里?): " + fj + " 可用清单见 list_fields 的 筛选分类");

    if (!RunQuery(q, kt, scope, timeoutMs, wantSnip, &qerr)) return Busy(err, qerr);

    /* SQL 聚合 (含不带 GROUP BY 的纯聚合 COUNT/SUM): 结果不是"一批文件", 是数或分组。
       引擎结果数组那一格此时摆的是**样本行**, 当成命中文件回出去会让人以为搜到了那个文件
       (2026-11-08 评审实锤: total=1 + 一个无关文件 + 真数值藏在 表格.聚合值 里)。
       所以聚合态: total=null (没有"命中文件数"这个语义), items 恒空, 数值一律走 表格
       (引擎现成的 行/分组 两套形状, 分组里自带 聚合值/计数/求和/成员数量)。
       判据与宿主列表同源 = IsSQLAggregate (宿主 XjsRowCountOfResult 用的也是它)。 */
    const bool agg = xjs_result_IsSQLAggregate(g_res) != 0;
    const int total = agg ? 0 : xjs_result_GetCount(g_res);
    const int elapsed = xjs_result_GetElapsed(g_res);
    /* 同一批数据以前 items 与 表格 各写一遍 (500 行时半份响应体是重复的)。现在二者互斥:
       表格里有数据就只在 table 给, items 恒空并点名数据位置; 引擎这趟没给出表格时**回退**给 items
       —— 去重不能以丢结果为代价。聚合态恒走表格 (它本来就没有命中文件)。
       2026-11-08 v2.3.1 复测: 引擎 GetSQLJson 只认 SQL/多段查询, wildcard/regex/lua 传 table=true
       会回一份"列头齐全但 行/分组 全空"的全零壳; 以前照单全收 → items 与空壳双份一起回, 调用方
       会把它读成"0 行"。现在这类类型连问都不问, 明确给 表格:null; 即便是 SQL, 引擎这趟没给出
       行/分组 也不摆空壳。**底线: 要么给真数据, 要么给 null, 绝不回全零空壳。** */
    const bool tableApplies = (kt == XJS_KEYWORD_SQL || kt == XJS_KEYWORD_MULTI);
    const bool tableRequested = wantTable || agg;
    const bool wantTableJson = tableRequested && (tableApplies || agg);
    std::string tableJson;
    if (wantTableJson) tableJson = EngJsonOr(xjs_result_GetSQLJson(g_res, offset, limit), "{}");
    /* 光看 "不是 {}" 不够: 引擎可能回一份列头齐全但 行/分组 都空的表, 那时把 items 砍掉就等于吞了结果。
       真判据 = 表格里确实有行或分组。 */
    bool tableHasRows = false;
    picojson::value tv;
    if (picojson::parse(tv, tableJson).empty() && tv.is<picojson::object>()) {
        const picojson::object& to = tv.get<picojson::object>();
        for (const char* k : { "行", "分组" }) {
            auto it = to.find(k);
            if (it != to.end() && it->second.is<picojson::array>() && !it->second.get<picojson::array>().empty())
                tableHasRows = true;
        }
    }
    const bool rowsInTable = agg || tableHasRows;
    std::vector<std::string> off, unk;
    std::string items = rowsInTable ? "[]" : "[";
    int n = 0, skipped = 0;
    const int endIdx = (offset + limit > total || offset > total) ? total : offset + limit;
    for (int i = offset; i < endIdx; i++) {
        const int fid = xjs_result_GetFileId(g_res, i);
        if (fid < 0 || !xjs_db_IsFileIdValid(g_engine, fid)) { skipped++; continue; }
        if (!rowsInTable) {          /* 表格模式不生成逐条目文本, 也不去取片段 (那都是重复劳动) */
            std::string one = "{\"index\":" + JN(i);
            for (auto& f : fs) { if (f == "id") continue; EmitField(one, fid, f, &off, &unk); }
            if (wantSnip) {
                std::lock_guard<std::mutex> lk(g_cbMx);
                auto it = g_snips.find(fid);
                if (it != g_snips.end()) {
                    one += ",\"snippet\":" + JStr(it->second.text);
                    if (it->second.len > 0 && it->second.off >= 0 &&
                        (size_t)it->second.off + (size_t)it->second.len <= it->second.text.size())
                        one += ",\"snippet_hit\":" + JStr(it->second.text.substr((size_t)it->second.off, (size_t)it->second.len));
                    one += ",\"snippet_line\":" + JN(it->second.line);
                }
            }
            if (n) items += ",";
            items += one + "}";
        }
        n++;
    }
    if (!rowsInTable) items += "]";

    std::string j = "{\"total\":" + (agg ? std::string("null") : JN(total)) +
                    ",\"elapsed\":" + JN(elapsed) + ",\"count\":" + JN(n) +
                    ",\"offset\":" + JN(offset) + ",\"类型\":" + JStr(type) +
                    /* 生效的范围/分类回显: 调用方不必猜"这次到底按什么查的" (范围没给 = null) */
                    ",\"scope_applied\":" + (scopeApplied.empty() ? std::string("null") : scopeApplied) +
                    ",\"filter_applied\":" + EngJsonOr(xjs_result_GetSelectedFilter(g_res), "[\"全部\"]") +
                    ",\"ID已失效跳过\":" + JN(skipped) +
                    ",\"字段未开启\":" + StrArray(off) +
                    ",\"字段不认识\":" + StrArray(unk) +
                    ",\"还有更多\":" + JB(endIdx < total) + ",\"items\":" + items;
    /* 数据位置每次都给, 别让调用方去猜: 表格有数据 → table, 否则一律 items。 */
    j += std::string(",\"数据位置\":") + JStr(std::string(rowsInTable ? "table" : "items"));
    if (agg) {
        j += ",\"结果形态\":\"SQL聚合\",\"分组数\":" + JN(xjs_result_GetSQLGroupCount(g_res)) +
             ",\"聚合行数\":" + JN(xjs_result_GetSQLRowCount(g_res));
    }
    if (wantStats) {
        j += ",\"分类统计\":" + EngJsonOr(xjs_result_GetFileTypeStats(g_res), "[]");
        j += ",\"匹配关键词\":" + EngJsonOr(xjs_result_GetMatchKeywords(g_res, ""), "[]");
    }
    if (wantTableJson && rowsInTable) {
        /* SQL/聚合查询的输出用引擎现成的表格序列化 (行/分组两套形状一次给全, 不必逐列问) */
        j += ",\"表格\":" + tableJson;
    } else if (tableRequested) {
        /* 要么真数据、要么 null: 全零空壳最坏, 会被读成"这次 0 行 / 没数据"。 */
        j += ",\"表格\":null";
    }
    if (kt == XJS_KEYWORD_LUA || kt == XJS_KEYWORD_LUA_EXEC)
        j += ",\"统计列清单\":" + EngJsonOr(xjs_result_GetLuaKeyArray(g_res), "[]");
    if (g_snipFull) j += ",\"片段截断\":\"片段条数超过上限, 只保留了前一部分\"";
    j += LimitNote(lim);
    j += agg ? ",\"说明\":\"这是 SQL 聚合: total=null (没有命中文件数这个语义), items 恒空 —— "
               "引擎在聚合态给的是样本行, 摆出来会被误当成命中文件。数值看 表格: 带 GROUP BY 时是 分组 数组"
               " (每组 键文本/计数/求和/聚合值/成员数量), 纯聚合时是 行 数组 (一行数)。分组数=0 且 聚合行数>0 = 纯聚合。\"}"
             : rowsInTable
               ? ",\"说明\":\"table=true 时 items 恒空 (同一批数据不写两遍): 本批行全在 表格, count=本批行数, "
                 "数据位置=table; 翻页加 偏移; 要逐条目读就把 表格 关掉\"}"
               : tableRequested
                 ? ",\"说明\":\"表格 只对 sql/multi 查询有效 (或引擎本次没给出表格数据), 已忽略: 表格=null; "
                   "本批结果全在 items, 数据位置=items; 翻页加 偏移; 慢查询加 超时毫秒; 想取消上一次搜索就把 set_search 的 文字 设为空串\"}"
                 : ",\"说明\":\"total=命中总数, items=本批条数; 翻页加 偏移; 慢查询加 超时毫秒; 想取消上一次搜索就把 set_search 的 文字 设为空串\"}";
    return Ok(out, j);
}

/* ==================== UI 线程读: 屏幕上此刻的东西 ==================== */
static bool UiWinStateJson(XjsWindowToken token, std::string* s, std::string* err)
{
    if (!g_fnWinState) { *err = "window.state 需要更新的宿主"; return false; }
    return UiPost("window.state", [token, s](std::string* o, std::string* er) -> int {
        (void)s;
        const int code = HostBufCall([&](char* b, int c) { return g_fnWinState(g_ctx, (XjsWindowToken)token, b, c); }, o);
        if (code < 0) { *er = std::string("window.state: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), s, err);
}

static bool UiWinSelectionJson(XjsWindowToken token, int cap, std::string* s, std::string* err)
{
    if (!g_fnWinSel) { *err = "window.selection 需要更新的宿主"; return false; }
    return UiPost("window.selection", [token, cap](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_fnWinSel(g_ctx, (XjsWindowToken)token, cap, b, c); }, o);
        if (code < 0) { *er = std::string("window.selection: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), s, err);
}

static bool UiChainJson(XjsWindowToken token, std::string* s, std::string* err)
{
    if (!g_fnHostedChain) { *err = "hosted.chain 需要更新的宿主"; return false; }
    return UiPost("hosted.chain", [token](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_fnHostedChain(g_ctx, (XjsWindowToken)token, b, c); }, o);
        if (code < 0) { *er = std::string("hosted.chain: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), s, err);
}

/* 对象合并: {"a":1} + {"b":2} → {"a":1,"b":2} (extra 里的同名键覆盖 base)。
 * **必须真解析再合**, 不能掐头去尾拼文本: 宿主的 windows.enum 与 window.state 两份回包都带
 * 令牌/名称/主窗/档案槽, 文本拼接会拼出重复键 —— 宽松解析器只留最后一个, 严格解析器
 * (serde/部分 MCP SDK) 直接抛异常整包拒收 (2026-11-08 评审实锤)。picojson 的 object 是 std::map,
 * 序列化天然键唯一。任一侧解析不动就原样退回另一侧, 不编半套。 */
static std::string MergeObj(const std::string& base, const std::string& extra)
{
    picojson::value bv, ev;
    const bool baseOk = !base.empty() && picojson::parse(bv, base).empty() && bv.is<picojson::object>();
    const bool extraOk = !extra.empty() && picojson::parse(ev, extra).empty() && ev.is<picojson::object>();
    if (!extraOk) return base;
    if (!baseOk) return extra;
    picojson::object o = bv.get<picojson::object>();
    for (const auto& kv : ev.get<picojson::object>()) o[kv.first] = kv.second;
    return picojson::value(o).serialize();
}

static int OpWindows(const Args& a, std::string* out, std::string* err)
{
    const bool deep = ArgAnyFlag(a, "详细", "detail", true);
    if (!g_fnWinEnum) return Bad(err, "这条要宿主的 windows.enum 扩展 API, 当前宿主太旧");
    std::string list, e;
    const bool ok = UiPost("windows.enum", [&](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_fnWinEnum(g_ctx, b, c); }, o);
        if (code < 0) { *er = std::string("windows.enum: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &list, &e);
    if (!ok) return Busy(err, e);
    /* 两个单例辅助窗也进"所有窗口"清单 (2026-11-11): 没开也列 (打开:false); 它们不收令牌,
       操作各走 settings_window / market_window。state 都是宿主 UI 线程 API, 单独编组 (lambda
       只引全局, 无局部引用可悬垂)。 */
    std::string setState, mktState;
    if (g_fnSetWin) {
        std::string s2, e2;
        if (UiPost("settings.window state", [](std::string* o, std::string* er) -> int {
            const int code = HostCallOnce([&](char* b, int c) { return g_fnSetWin(g_ctx, "state", nullptr, b, c); }, o);
            if (code < 0) { *er = std::string("settings.window: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &s2, &e2))
            setState = s2;
    }
    if (g_fnMkWin) {
        std::string s2, e2;
        if (UiPost("market.window state", [](std::string* o, std::string* er) -> int {
            const int code = HostCallOnce([&](char* b, int c) { return g_fnMkWin(g_ctx, "state", nullptr, b, c); }, o);
            if (code < 0) { *er = std::string("market.window: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &s2, &e2))
            mktState = s2;
    }
    std::string arr = "[";
    picojson::value lv;
    if (picojson::parse(lv, list).empty() && lv.is<picojson::array>()) {
        int n = 0;
        for (auto& wv : lv.get<picojson::array>()) {
            if (!wv.is<picojson::object>()) continue;
            long long tok = 0;
            auto ti = wv.get<picojson::object>().find("令牌");
            if (ti != wv.get<picojson::object>().end() && ti->second.is<double>()) tok = (long long)ti->second.get<double>();
            std::string one = wv.serialize();
            if (deep) {
                std::string st, se;
                if (UiWinStateJson((XjsWindowToken)tok, &st, &se)) one = MergeObj(one, st);
                std::string ch, ce;
                if (UiChainJson((XjsWindowToken)tok, &ch, &ce))
                    one = MergeObj(one, "{\"查询链\":" + ch + "}");   /* 搜索词字段只有框内文字, 不含胶囊 */
            }
            one = MergeObj(one, "{\"类型\":\"搜索窗\"}");
            if (n) arr += ",";
            arr += one;
            n++;
        }
    } else {
        arr = list;   /* 解析不动就原样透出, 不编一个空表 */
    }
    if (!setState.empty()) {
        if (arr.size() > 1) arr += ",";
        arr += MergeObj(setState, "{\"名称\":\"设置窗\",\"类型\":\"设置窗\"}");
    }
    if (!mktState.empty()) {
        if (arr.size() > 1) arr += ",";
        arr += MergeObj(mktState, "{\"名称\":\"插件商城\",\"类型\":\"商城窗\"}");
    }
    arr += "]";
    return Ok(out, "{\"窗口\":" + arr + ",\"说明\":\"令牌 0 = 主窗; 其余窗的令牌只能从这里取 (窗口参数都收令牌), 别自己编;"
                   " 类型=设置窗/商城窗 是单例辅助窗, 不收令牌 (开着与否在 打开 字段, 操作走 settings_window/market_window)\"}");
}

/* get_window_layout: 把宿主 window.layout 的原始回包直接给出去 (与打码取的是同一份几何)。
   存在的理由 = "打码要 AI 自己给列名": 但列是用户配置出来的, AI 猜不到, 得有个地方先看。 */
static int OpLayout(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    std::string raw, e;
    if (!MaskLayoutRawJson(tok, &raw, &e)) return Busy(err, e);
    return Ok(out, raw.empty() ? "{}" : raw);
}

static int OpState(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    std::string st, e;
    if (!UiWinStateJson(tok, &st, &e)) return Busy(err, e);
    std::string merged = st;
    std::string sel, se;
    if (UiWinSelectionJson(tok, 50, &sel, &se)) merged = MergeObj(merged, "{\"选中集\":" + sel + "}");
    std::string ch, ce;
    if (UiChainJson(tok, &ch, &ce)) merged = MergeObj(merged, "{\"查询链\":" + ch + "}");
    merged = MergeObj(merged, "{\"说明\":\"屏幕现状: 搜索词/结果数/选中数/视图/预览/矩形都在这里; 结果集内容用 get_window_result\"}");
    return Ok(out, merged.empty() ? "{}" : merged);
}

/* 排序态的事实源按"这一轮到底谁在排"分 (2026-11-08 评审: SQL 写着 ORDER BY Size DESC、列表真按大小排,
 * 回包却说 排序列=文件评分/降序 —— 那是 GetSortField 的**默认值**, 与屏幕无关, 属于编状态):
 *   有 SQL ORDER BY → 列序由它决定, 排序列/排序升序给 null, 另给 SQL排序 数组 (列名与方向现问引擎)。
 *                     判据用"排序列数>0"而不是查询类型: 多重搜索最后一段是 SQL 时类型回 MULTI, 照样按它排。
 *   SQL 没写 ORDER BY / Lua 执行(-4) → 引擎序或脚本自定义序, 同样 null (没有"哪一列"这回事)。
 *   Lua 过滤(-3) → 本轮真按统计列排过时 GetSortField/GetSortway 回显的就是那一列与其方向 (SDK 明写), 照给。
 *   通配符/正则 → 就是列表列排序, 那两个接口是事实源。正则与通配符同档 (评审把它与 SQL 并列, 按 SDK 分开)。 */
static std::string SortStateJson(xjs_result* r)
{
    const int nc = xjs_result_GetSQLSortColumnCount(r);
    if (nc > 0) {
        std::string cols = "[";
        for (int i = 0; i < nc; i++) {
            if (i) cols += ",";
            cols += "{\"列\":" + JStr(EngStr(xjs_result_GetSQLSortColumnName(r, i))) +
                    ",\"升序\":" + JB(xjs_result_GetSQLSortDescending(r, i) == 0) + "}";
        }
        cols += "]";
        return "\"排序来源\":\"SQL ORDER BY\",\"排序列\":null,\"排序升序\":null,\"SQL排序\":" + cols;
    }
    const int st = xjs_result_GetSearchType(r);
    if (st == XJS_SEARCH_TYPE_SQL)
        return "\"排序来源\":\"SQL (没写 ORDER BY, 引擎序)\",\"排序列\":null,\"排序升序\":null";
    if (st == XJS_SEARCH_TYPE_LUA_EXEC)
        return "\"排序来源\":\"Lua 脚本自定义 (行序由脚本决定)\",\"排序列\":null,\"排序升序\":null";
    return "\"排序来源\":" + JStr(st == XJS_SEARCH_TYPE_LUA ? "Lua 统计列" : "列表列排序") +
           ",\"排序列\":" + JStr(EngStr(xjs_result_GetSortField(r))) +
           ",\"排序升序\":" + JB(xjs_result_GetSortway(r) != FALSE);
}

/* 宿主窗口的选中集（UI 线程直读）。/result 的选中标记必须与用户屏幕上同一份状态：
   引擎结果对象的选中表在本宿主里不跟列表选中集同步，直接读它会永远回 0。
   cap 限制只取前 N 个 ID，避免 Ctrl+A 几百万行时再复制一份大表；总数仍回完整值。 */
static bool HostSelectionSnapshot(XjsWindowToken token, int cap, std::vector<int>* ids,
                                  int* total, std::string* err)
{
    if (!g_fnWinSel) return false;
    std::string raw;
    /* 选中集是只读快照：单次给 1MB 缓冲，避开 HostBufCall 的“探大小 + 填缓冲”双跑
       （双跑会把 SelectionJson 整份构造两次，Ctrl+A 时白付一次分配）。 */
    const int code = HostCallOnce([&](char* b, int c) {
        return g_fnWinSel(g_ctx, token, cap, b, c);
    }, &raw);
    if (code < 0) {
        if (err) *err = std::string("window.selection: ") + HostErrText(code);
        return false;
    }
    picojson::value v;
    if (picojson::parse(v, raw).empty() && v.is<picojson::object>()) {
        const picojson::object& o = v.get<picojson::object>();
        auto it = o.find("选中数");
        *total = (it != o.end() && it->second.is<double>()) ? (int)it->second.get<double>() : -1;
        auto ai = o.find("文件ID");
        if (ai != o.end() && ai->second.is<picojson::array>()) {
            for (const auto& ev : ai->second.get<picojson::array>())
                if (ev.is<double>()) ids->push_back((int)ev.get<double>());
        }
        return *total >= 0;
    }
    if (err) *err = "window.selection 回包不是 JSON 对象";
    return false;
}

/* 某窗此刻的结果集 (与用户看到的行序一致): 指针与读取都在 UI 线程的作业里 */
static int OpWindowResult(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnWinResult) return Bad(err, "window.result 需要更新的宿主");
    if (!g_engine) return Busy(err, "引擎句柄不可用");
    const XjsWindowToken tok = WindowTok(a);
    const LimitPick lim = PickLimit(a);
    const int limit = lim.value;
    const long long offsetRaw = ArgAnyNum(a, "偏移", "offset", 0);
    if (offsetRaw < 0) return Bad(err, "偏移不能为负数");
    if (offsetRaw > 2147483647LL) return Bad(err, "偏移超出范围 (最大 2147483647)");
    const int offset = (int)offsetRaw;
    const auto fs = FieldList(a, "name,dir,size,mtime,ext");
    const bool wantSnip = ArgAnyFlag(a, "片段", "snippet", false);   /* true = 每行附内容搜索命中片段 (hosted 窗的宿主片段表) */
    std::string body, e;
    /* 作业按值捕获: UiPost 超时后作业仍可能在 UI 线程走到 (只是被标撤销), 引用捕获就是悬垂栈 */
    const bool ok = UiPost("window.result", [tok, limit, offset, fs, wantSnip, lim](std::string* o, std::string* er) -> int {
        xjs_result* r = g_fnWinResult(g_ctx, (XjsWindowToken)tok);
        if (!r || !xjs_result_IsEffective(r)) { *er = "这个窗口还没有结果对象 (或已关闭)"; return -1; }
        const int total = xjs_result_GetCount(r);
        std::vector<int> hostSelIds;
        int hostSelTotal = -1;
        std::string hostSelErr;
        const bool hostSelOk = HostSelectionSnapshot((XjsWindowToken)tok, 20000, &hostSelIds, &hostSelTotal, &hostSelErr);
        std::sort(hostSelIds.begin(), hostSelIds.end());
        const bool hostSelComplete = hostSelOk && hostSelTotal >= 0 &&
                                     hostSelTotal <= (int)hostSelIds.size();
        const int sel = hostSelOk ? hostSelTotal : xjs_result_GetSelectedCount(r);
        const int elapsed = xjs_result_GetElapsed(r);
        std::string items = "[";
        int n = 0, skipped = 0;
        std::vector<std::string> off, unk;
        const long long endRaw = (long long)offset + limit;
        const int endIdx = endRaw > total ? total : (int)endRaw;
        for (int i = offset; i < endIdx; i++) {
            const int fid = xjs_result_GetFileId(r, i);
            if (fid < 0 || !xjs_db_IsFileIdValid(g_engine, fid)) { skipped++; continue; }
            std::string one = "{\"index\":" + std::to_string(i);
            for (auto& f : fs) { if (f == "id") continue; EmitField(one, fid, f, &off, &unk); }
            const bool selected = hostSelComplete
                                    ? std::binary_search(hostSelIds.begin(), hostSelIds.end(), fid)
                                    : (hostSelTotal == 0 ? false : xjs_result_IsSelected(r, fid) != FALSE);
            one += ",\"selected\":" + std::string(selected ? "true" : "false");
            if (wantSnip && g_fnWinSnippet) {   /* 片段 = 引擎不留存、宿主按文件ID记的表 (没有 = null) */
                std::string sn;
                if (HostBufCall([&](char* b, int c) { return g_fnWinSnippet(g_ctx, (XjsWindowToken)tok, fid, b, c); }, &sn) == 0 &&
                    !sn.empty() && sn != "{}")
                    one += ",\"片段\":" + sn;
            }
            if (n) items += ",";
            items += one + "}";
            n++;
        }
        items += "]";
        std::string j = "{\"结果数\":" + std::to_string(total) + ",\"选中数\":" + std::to_string(sel) +
                        ",\"选中集完整\":" + JB(hostSelComplete) +
                        ",\"elapsed\":" + std::to_string(elapsed) + ",\"取到\":" + std::to_string(n) +
                        ",\"偏移\":" + std::to_string(offset) + ",\"还有更多\":" + JB(endIdx < total) +
                        ",\"ID已失效跳过\":" + std::to_string(skipped) + ",\"字段未开启\":" + StrArray(off) +
                        ",\"字段不认识\":" + StrArray(unk) +
                        ",\"当前条件\":" + JStr(EngStr(xjs_result_GetKeyword(r))) + "," +
                        SortStateJson(r) +
                        ",\"分类\":" + EngJsonOr(xjs_result_GetSelectedFilter(r), "[]") +
                        ",\"表格\":" + EngJsonOr(xjs_result_GetSQLJson(r, offset, limit), "{}") +
                        LimitNote(lim) + ",\"items\":" + items + "}";
        *o = j;
        return 0;
    }, UiTimeoutFor(OP_UI), &body, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, body);
}

static int OpSelection(const Args& a, std::string* out, std::string* err)
{
    const LimitPick lim = PickLimit(a);
    const int cap = lim.value;
    std::string sel, e;
    if (!UiWinSelectionJson(WindowTok(a), cap, &sel, &e)) return Busy(err, e);
    /* 选中集只有 ID, 补上路径/名称 (调用方最常问的就是"是哪几个文件") */
    std::string items = "[";
    std::vector<std::string> off, unk;
    picojson::value v;
    int n = 0;
    if (picojson::parse(v, sel).empty() && v.is<picojson::object>()) {
        auto it = v.get<picojson::object>().find("文件ID");
        if (it != v.get<picojson::object>().end() && it->second.is<picojson::array>()) {
            const auto fs = FieldList(a, "path,dir,size");
            for (auto& ev : it->second.get<picojson::array>()) {
                if (!ev.is<double>()) continue;
                const int fid = (int)ev.get<double>();
                if (n) items += ",";
                items += FidBlock(fid, fs, &off, &unk);
                n++;
            }
        }
    }
    items += "]";
    std::string merged = MergeObj(sel.empty() ? "{}" : sel,
                                  "{\"条目\":" + items + ",\"字段未开启\":" + StrArray(off) +
                                  ",\"字段不认识\":" + StrArray(unk) + LimitNote(lim) + "}");
    return Ok(out, merged);
}

static int OpGetSettings(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnSetGet) return Bad(err, "这条要宿主的 settings.get 扩展 API, 当前宿主太旧");
    const XjsWindowToken tok = WindowTok(a);
    std::string s, e;
    const bool ok = UiPost("settings.get", [tok](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_fnSetGet(g_ctx, (XjsWindowToken)tok, b, c); }, o);
        if (code < 0) { *er = std::string("settings.get: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &s, &e);
    if (!ok) return Busy(err, e);
    std::string j = "{\"每窗设置\":" + (s.empty() ? std::string("{}") : s);
    std::string g;
    if (g_fnGlobGet) {
        std::string ge;
        const bool gok = UiPost("settings.global.get", [&](std::string* o, std::string* er) -> int {
            const int code = HostBufCall([&](char* b, int c) { return g_fnGlobGet(g_ctx, b, c); }, o);
            if (code < 0) { *er = "settings.global.get 不可用"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &g, &ge);
        if (!gok) g.clear();
    }
    if (!g.empty()) j += ",\"全局设置\":" + g;
    /* 闸门是插件侧的, 不在宿主 settings.get 里 —— 显式附上, AI 改设置前就能自查边界 */
    j += ",\"闸门\":" + GatesJson() + "}";
    return Ok(out, j);
}

static int OpModes(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnModesList) return Bad(err, "这条要宿主的 modes.list 扩展 API, 当前宿主太旧");
    const XjsWindowToken tok = WindowTok(a);
    std::string s, e;
    const bool ok = UiPost("modes.list", [tok](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_fnModesList(g_ctx, (XjsWindowToken)tok, b, c); }, o);
        if (code < 0) { *er = std::string("modes.list: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &s, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"模式\":" + (s.empty() ? std::string("[]") : s) +
                   ",\"说明\":\"标识 = modes_manage 的 标识 参数; 来源 用户|插件:<id>\"}");
}

static int OpPlugins(const Args& a, std::string* out, std::string* err)
{
    (void)a;
    if (!g_fnPluginsList) return Bad(err, "这条要宿主的 plugins.list 扩展 API, 当前宿主太旧");
    std::string s, e;
    const bool ok = UiPost("plugins.list", [&](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_fnPluginsList(g_ctx, b, c); }, o);
        if (code < 0) { *er = std::string("plugins.list: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &s, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"插件\":" + (s.empty() ? std::string("[]") : s) +
                   ",\"来源\":\"EXE 插件注册表 plugins.list (每次调用现取, 不缓存)\""
                   ",\"说明\":\"启用/已加载 两列都真才收 msg.send; 本服务不维护插件清单\"}");
}

static int OpCatalog(const Args& a, std::string* out, std::string* err)
{
    (void)a; (void)err;
    std::string skins = "[]", langs = "[]", e;
    if (g_fnSkinsList)
        UiPost("skins.list", [&](std::string* o, std::string* er) -> int {
            const int code = HostBufCall([&](char* b, int c) { return g_fnSkinsList(g_ctx, b, c); }, o);
            if (code < 0) { *er = "skins.list 不可用"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &skins, &e);
    if (g_fnLangsList)
        UiPost("langs.list", [&](std::string* o, std::string* er) -> int {
            const int code = HostBufCall([&](char* b, int c) { return g_fnLangsList(g_ctx, b, c); }, o);
            if (code < 0) { *er = "langs.list 不可用"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &langs, &e);
    return Ok(out, "{\"皮肤\":" + skins + ",\"语言\":" + langs +
                   ",\"说明\":\"换肤/换语言用 set_settings (键 皮肤/语言), 名字必须取自这里\"}");
}

static int OpChain(const Args& a, std::string* out, std::string* err)
{
    std::string s, e;
    if (!UiChainJson(WindowTok(a), &s, &e)) return Busy(err, e);
    return Ok(out, MergeObj(s.empty() ? "{}" : s, "{\"说明\":\"把 文本 塞回 set_search 就原样长出这一串胶囊\"}"));
}

static int OpClipGet(const Args& a, std::string* out, std::string* err)
{
    (void)a;
    if (!g_host || g_host->size < offsetof(XjsPluginHost, ClipboardGetText) + sizeof(void*) ||
        !g_host->ClipboardGetText)
        return Bad(err, "宿主没有剪贴板读取口");
    std::string s, e;
    const bool ok = UiPost("clipboard.get", [&](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) { return g_host->ClipboardGetText(g_ctx, b, c); }, o);
        if (code < 0) { *er = std::string("剪贴板读取失败: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &s, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"文本\":" + JStr(s) + "}");
}

static int OpDoc(const Args& a, std::string* out, std::string* err)
{
    const std::string which = ArgAnyStr(a, "篇", "doc", "api");
    std::string text;
    if (which == "api") text = McpApiDocMarkdown();
    else if (which == "api/toc") text = McpDocSection(McpApiDocMarkdown(), "toc", nullptr);
    else if (which == "syntax") text = McpSyntaxDoc();
    else if (which == "sql") text = EngStr(xjs_Query_GetPrompt(3));
    else if (which == "lua") text = EngStr(xjs_Query_GetPrompt(2));
    else if (which == "filter") text = EngStr(xjs_filter_GetFilterJSON(g_engine));
    else return Bad(err, "篇 只认 api|api/toc|syntax|sql|lua|filter");
    return Ok(out, "{\"篇\":" + JStr(which) + ",\"字节\":" + JN((long long)text.size()) + ",\"内容\":" + JStr(text) + "}");
}

static int OpShot(const Args& a, std::string* out, std::string* err)
{
    /* 与 shot= 参数同一实现, 独立成一条便于 MCP 调用 (工具调用没有 URL 参数) */
    std::string body = "{}", se;
    Args fa = a;
    if (!fa.Has("shot")) fa.o["shot"] = picojson::value(std::string("1"));
    AppendShotJson(fa, &body, &se, true);
    if (body.find("\"shot\":null") != std::string::npos) {
        /* 闸门没开是“拒绝执行”, 不是“索引忙”: 与 file_op/clipboard_files/gif-start 同回 403,
           否则调用方会把 503 当成可重试的忙等。shot_path 参数/写入错误仍按 400 报。 */
        if (se.find("截图落盘") != std::string::npos) return Denied(err, se);
        if (se.find("shot_path") != std::string::npos) return Bad(err, se);
        return Busy(err, se.empty() ? "截图失败" : se);
    }
    return Ok(out, body);
}

/* ==================== 界面写操作 ==================== */
static int OpSetSearch(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    const std::string text = ArgAnyStr(a, "文字", "text", "");
    const std::string mode = ArgAnyStr(a, "模式", "mode", "");
    const bool execute = ArgAnyFlag(a, "执行", "execute", true);
    const bool append = ArgAnyFlag(a, "追加", "append", false);
    const bool hasText = a.Has("文字") || a.Has("text");   /* 空串是合法值 (清空整链), 与"没给"要分清 */
    if (!hasText && mode.empty()) return Bad(err, "要给 文字 或 模式 (文字给空串 = 清空整链并重搜)");
    if (append) {
        /* 追加 = 旧的"往框里打字"语义 (SearchSetText): 链上旧胶囊全存活 —— 外部 AI 连续 set
           不同条件会 AND 成恒空, 所以缺省改成了整链替换, 这条留给确实要往现链加一颗的场景 */
        if (!hasText || text.empty()) return Bad(err, "追加模式要给非空 文字 (追加 = 往现链上打字; 清空/换一条用缺省的整链替换)");
        if (!g_host || g_host->size < offsetof(XjsPluginHost, SearchSetText) + sizeof(void*) || !g_host->SearchSetText)
            return Bad(err, "宿主没有搜索框置词口");
        std::string e;
        const bool ok = UiPost("SearchSetText", [tok, text, mode, execute](std::string*, std::string* er) -> int {
            const int code = g_host->SearchSetText(g_ctx, (XjsWindowToken)tok,
                                                   text.c_str(),
                                                   mode.empty() ? nullptr : mode.c_str(),
                                                   execute ? 1 : 0);
            if (code != XJS_PLUGIN_OK) { *er = std::string("置词失败: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"语义\":\"追加\",\"文字\":" + JStr(text) + ",\"模式\":" + JStr(mode) +
                       ",\"已执行\":" + JB(execute) +
                       ",\"说明\":\"链上旧胶囊全保留 —— 连续两次追加不同条件会 AND 成恒空, 要换一条请用缺省的替换\"}");
    }
    /* 缺省 = 整链替换 (search.chainSet): 先摘光旧胶囊再落词, 每次调用 = 从零摆一条新链 */
    if (!g_fnChainSet) return Bad(err, "整链替换要宿主的 search.chainSet 扩展 API, 当前宿主太旧 (临时对策: 参数加 追加:true 走旧置词口)");
    std::string e;
    const bool ok = UiPost("search.chainSet", [tok, text, mode, execute](std::string*, std::string* er) -> int {
        const int code = g_fnChainSet(g_ctx, (XjsWindowToken)tok,
                                      text.empty() ? nullptr : text.c_str(),
                                      mode.empty() ? nullptr : mode.c_str(),
                                      execute ? 1 : 0);
        if (code != XJS_PLUGIN_OK) { *er = std::string("置链失败: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    std::string note;
    if (text.empty()) {
        note = execute ? "空搜索词 = 已取消之前的搜索 (整链清空并按空词重搜); 想中止慢查询就传空串, 不必等超时"
                       : "搜索框已清空, 但 执行=false 没有重搜 —— 要取消之前的搜索请补 执行:true";
    } else {
        note = "链上旧胶囊已全部摘除; 文字可写整条链 (@分类:视频 @修改时间:昨天 报告); 想取消搜索就把 文字 设为空串";
    }
    return Ok(out, "{\"ok\":true,\"语义\":\"整链替换\",\"文字\":" + JStr(text) + ",\"模式\":" + JStr(mode) +
                   ",\"已执行\":" + JB(execute) + ",\"说明\":" + JStr(note) + "}");
}

/* 设置窗的开/切页/关/查 (2026-11-08): 此前 MCP 够不到这扇窗。设置**值**本身走 set_settings /
 * get_settings (窗口设置与全局设置), 这里只管这扇窗: 打开/直达某页/关闭/查现状/列页名。 */
static int OpSettingsWindow(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnSetWin) return Bad(err, "设置窗操作要宿主的 settings.window 扩展 API, 当前宿主太旧");
    std::string op = ArgAnyStr(a, "操作", "action", "open");
    if (op == "打开") op = "open";
    else if (op == "切页") op = "page";
    else if (op == "关闭") op = "close";
    else if (op == "查") op = "state";
    else if (op == "页名") op = "pages";
    else if (op == "点击") op = "click";
    else if (op == "滚轮") op = "wheel";
    else if (op == "移动") op = "move";
    else if (op == "输入") op = "type";
    else if (op == "按键") op = "key";
    else if (op == "布局") op = "layout";
    if (op != "open" && op != "page" && op != "close" && op != "state" && op != "pages" &&
        op != "click" && op != "wheel" && op != "move" && op != "type" && op != "key" &&
        op != "layout")
        return Bad(err, "操作 只认 打开(open)|切页(page)|关闭(close)|查(state)|页名(pages)|布局(layout)|点击(click)|滚轮(wheel)|移动(move)|输入(type)|按键(key)");
    const std::string page = ArgAnyStr(a, "页", "page", "");
    std::string wireOp = op;
    std::string payload = page;
    if (op == "click" || op == "wheel" || op == "move" || op == "type" || op == "key") {
        const int x = (int)ArgAnyNum(a, "x", "x", -1);
        const int y = (int)ArgAnyNum(a, "y", "y", -1);
        const int delta = (int)ArgAnyNum(a, "增量", "delta", -120);
        const std::string text = ArgAnyStr(a, "文字", "text", "");
        const std::string key = ArgAnyStr(a, "按键", "key", "");
        if (op == "click" || op == "wheel" || op == "move") {
            if (x < 0 || y < 0)
                return Bad(err, "点击/滚轮/移动 要给客户区坐标 x,y (逻辑像素, 左上原点)");
        }
        if (op == "type" && text.empty()) return Bad(err, "输入 要给 文字");
        if (op == "key" && key.empty()) return Bad(err, "按键 要给 键名 (Esc/Enter/Tab/Up/Down/Left/Right/F1..F12 等)");
        wireOp = "input";
        if (op == "click")
            payload = "{\"op\":\"click\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}";
        else if (op == "move")
            payload = "{\"op\":\"move\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}";
        else if (op == "wheel")
            payload = "{\"op\":\"wheel\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) +
                      ",\"delta\":" + std::to_string(delta) + "}";
        else if (op == "key")
            payload = "{\"op\":\"key\",\"key\":" + JStr(key) + "}";
        else
            payload = "{\"op\":\"type\",\"text\":" + JStr(text) + "}";
    }
    std::string s, e;
    const std::string opLocal = wireOp, payloadLocal = payload;
    const bool ok = UiPost("settings.window", [opLocal, payloadLocal](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnSetWin(g_ctx, opLocal.c_str(),
                              payloadLocal.empty() ? nullptr : payloadLocal.c_str(), b, c);
        }, o);
        if (code < 0) {
            if (code == XJS_PLUGIN_ERR_ARG && (opLocal == "open" || opLocal == "page"))
                *er = "设置页名未识别: " + payloadLocal + " —— 先调 操作=页名 现取可用名, 别猜";
            else if (code == XJS_PLUGIN_ERR_ARG && opLocal == "input")
                *er = "设置窗输入载荷被宿主拒绝 (坐标/动作/键名不对)";
            else if (code == XJS_PLUGIN_ERR_NOTFOUND && opLocal == "input")
                *er = "设置窗没有打开 —— 先用 操作=打开/切页 打开，再注入";
            else
                *er = std::string("settings.window: ") + HostErrText(code);
            return code;
        }
        return 0;
    }, UiTimeoutFor(OP_UI), &s, &e);
    if (!ok) return Busy(err, e);
    if (op == "pages" && !s.empty() && s.front() == '[') s = "{\"页名\":" + s + "}";
    if (s.empty())   /* open/page/close 无回包体: 补一条确认 (state/pages 的 JSON 直接透出) */
        s = "{\"ok\":true,\"操作\":" + JStr(op) +
            (op == "open" || op == "page" ? ",\"页\":" + JStr(page) : std::string()) + "}";
    std::string note;
    if (op == "open")
        note = "设置窗已打开/前置；页名用短名，不确定先 操作=页名 现取。设置**值**走 set_settings / get_settings；这里只管这扇窗与 MCP 事件注入。";
    else if (op == "click" || op == "wheel" || op == "move" || op == "type" || op == "key")
        note = "MCP 测试专用: 事件只注入设置窗内部 Qt 事件队列, 不移动真实鼠标、不抢前台; x,y 是客户区逻辑像素; 滚动后可用 操作=查 核对 滚动/最大滚动";
    else if (op == "layout")
        note = "控件矩形: 客户区逻辑像素, 控件数组按当前页从上到下; 行控件带 标题/值/行类型, 选择型行还带 选项/当前选项, 可直接取中心点给 点击/滚轮/移动";
    else if (op == "pages")
        note = "页名 = 当前语言下的 15 个分类短名, 顺序即下标; 打开/切页把其中任一项原样传给 页";
    else
        note = "设置窗状态: 滚动/最大滚动 用于核对内容是否被固定页头正确裁剪";
    return Ok(out, MergeObj(s, "{\"说明\":" + JStr(note) + "}"));
}

static int OpToggleChip(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnHostedToggle) return Bad(err, "这条要宿主的 hosted.toggle 扩展 API, 当前宿主太旧");
    const XjsWindowToken tok = WindowTok(a);
    const std::string dim = ArgAnyStr(a, "档", "dim", "");
    const std::string val = ArgAnyStr(a, "值", "value", "");
    const std::string opS = ArgAnyStr(a, "增删", "op", "切换");
    int op = 0;
    if (opS == "切换" || opS == "toggle") op = 0;
    else if (opS == "加" || opS == "add") op = 1;
    else if (opS == "去" || opS == "remove") op = 2;
    else if (opS == "替换" || opS == "set") op = 3;
    else if (opS == "查" || opS == "query") op = 4;
    else return Bad(err, "增删 只认 切换|加|去|替换|查");
    if (dim.empty()) return Bad(err, "要给 档 (如 分类/扩展名/路径/修改时间/大小/属性/排序)");
    std::string vals, e;
    const bool ok = UiPost("hosted.toggle", [tok, dim, val, op](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnHostedToggle(g_ctx, (XjsWindowToken)tok, dim.c_str(), val.c_str(), op, b, c);
        }, o);
        if (code < 0) {
            *er = std::string("hosted.toggle: ") + HostErrText(code) +
                  " —— 这个档不存在 或 这个值在该档读不懂 (档与有效值见 list_fields)";
            return code;
        }
        return 0;
    }, UiTimeoutFor(OP_UI), &vals, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"档\":" + JStr(dim) + ",\"增删\":" + JStr(opS) +
                   ",\"现在的值\":" + (vals.empty() ? std::string("[]") : vals) +
                   ",\"说明\":\"一颗胶囊内 | = 或 (同档多值合并成一颗, 不会变成两颗 AND 恒空); 改了链就即时重跑并记历史\"}");
}

static int OpSetScope(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnHostedFolders) return Bad(err, "这条要宿主的 hosted.folders 扩展 API, 当前宿主太旧");
    const XjsWindowToken tok = WindowTok(a);
    /* 缺省键 = 参数没写; 显式空数组 = 清空查询链上的 @路径 胶囊 (MCP-003)。
       不能用 ps.empty() 一并判错, 否则调用方没有“只撤临时范围、保留其它胶囊”的入口。
       null / 数组里夹 null / 空串 / 数字都不能当成空数组清链 —— 那是坏参数, 不是撤销意图。 */
    if (!a.Has("目录") && !a.Has("folders"))
        return Bad(err, "要给 目录 (一组绝对路径); 目录=[] = 清空查询链上的 @路径 胶囊");
    auto 目录值 = a.o.find("目录");
    if (目录值 == a.o.end()) 目录值 = a.o.find("folders");
    bool 显式空数组 = false;
    if (目录值 != a.o.end()) {
        const picojson::value& v = 目录值->second;
        if (v.is<picojson::null>()) return Bad(err, "目录 要给数组; 清空请用 []，null 不等于空数组");
        if (v.is<picojson::array>()) {
            const picojson::array& arr = v.get<picojson::array>();
            显式空数组 = arr.empty();
            for (const auto& one : arr) {
                if (!one.is<std::string>())
                    return Bad(err, "目录 里的条目要给绝对路径字符串; 清空请用 []");
                if (one.get<std::string>().empty())
                    return Bad(err, "目录 里不能放空路径; 清空请用 []");
            }
        } else if (v.is<std::string>()) {
            if (v.get<std::string>().empty())
                return Bad(err, "目录 不能给空串; 清空请用 []");
        } else {
            return Bad(err, "目录 要给数组或逗号分隔的路径文本; 清空请用 []");
        }
    }
    const std::vector<std::string> ps = ArgAnyIds(a, "目录", "folders");
    /* 只有显式 [] 才代表清空。空串、全空白、全是逗号分隔符都不算“用户要撤销范围”，
       否则误传一个空值就会悄悄摘掉链上的 @路径 胶囊。 */
    if (ps.empty() && !显式空数组)
        return Bad(err, "目录 解析后为空; 清空请显式传 []");
    const std::string pj = PathsJson(ps);
    const bool 清空 = 显式空数组;
    std::string e;
    const bool ok = UiPost("hosted.folders", [tok, pj](std::string*, std::string* er) -> int {
        const int code = g_fnHostedFolders(g_ctx, (XjsWindowToken)tok, pj.c_str());
        if (code != XJS_PLUGIN_OK) {
            *er = code == XJS_PLUGIN_ERR_NOTFOUND
                      ? "hosted.folders: 参数非法 —— 一个有效目录都没有 (路径不存在或不是目录); 链未改"
                      : std::string("hosted.folders: ") + HostErrText(code);
            return code;
        }
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    if (清空)
        return Ok(out, "{\"ok\":true,\"目录数\":0,\"清空\":true,"
                       "\"说明\":\"已移除查询链上的 @路径 胶囊并按剩余链重搜; 分类/时间/文件名等其它胶囊保留\"}");
    return Ok(out, "{\"ok\":true,\"目录数\":" + JN((long long)ps.size()) +
                   ",\"说明\":\"并成一颗 @路径: 胶囊 = 用户右键「搜索此文件夹」/Shift+Enter 的同一落点, 已重搜; 这是搜索框临时标签, 不改用户的搜索范围设置, 但随查询链存活 (此后该窗搜索都限定在这些目录直到改链/清空) —— 临时限定用完记得还原\"}");
}

/* ==================== 插件管理 (2026-11-11 四批: 启停/配置/商城窗) ====================
 * 插件管理 UI 现役在商城窗 (设置窗无插件页); 这组把"点开关/填配置/点卡片"翻译成语义化操作,
 * 配合 take_screenshot 目标=商城窗 让 AI 能看见自己改了什么。 */
static int OpPluginEnable(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginsSetEnable) return Bad(err, "这条要宿主的 plugins.setEnable 扩展 API, 当前宿主太旧");
    const std::string id = ArgAnyStr(a, "标识", "id", "");
    if (id.empty()) return Bad(err, "要给 标识 (插件 id = 目录名; 先 list_plugins 现取, 别猜)");
    if (!a.Has("启用") && !a.Has("enable")) return Bad(err, "要给 启用 (true=启用 / false=禁用; 显式给, 不做翻转)");
    const bool enable = ArgAnyFlag(a, "启用", "enable", true);
    const std::string idLocal = id;   /* 按值进作业: UiPost 超时后作业仍可能走, 悬垂引用 = 堆坏 */
    std::string res, e;
    const bool ok = UiPost("plugins.setEnable", [idLocal, enable](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnPluginsSetEnable(g_ctx, idLocal.c_str(), enable ? 1 : 0, b, c);
        }, o);
        if (code < 0) { *er = std::string("plugins.setEnable: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &res, &e);
    if (!ok) return Busy(err, e);
    const bool failed = res.find("\"ok\":false") != std::string::npos;
    const std::string note = failed
        ? "没改成: 原因在 错误 字段 (启用失败常见 = DLL 缺依赖/Init 出错), 注册表状态没被写坏"
        : "已即时生效并落盘, 商城窗开着会自己刷新。禁用的是别的插件 = 它的标签/侧栏/面板立刻下线;"
          " 禁用的是 MCP 服务自己 = 本服务的监听当场停 (OnDisabled), 这条回执多半也送不出去,"
          " 重新启用不会自动恢复监听 —— 要重启程序, 恢复后请在商城窗确认开关状态";
    return Ok(out, MergeObj(res, "{\"说明\":" + JStr(note) + "}"));
}

static int OpPluginCfgGet(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginsCfg) return Bad(err, "这条要宿主的 plugins.config 扩展 API, 当前宿主太旧");
    const std::string id = ArgAnyStr(a, "标识", "id", "");
    if (id.empty()) return Bad(err, "要给 标识 (插件 id; 先 list_plugins 现取)");
    const std::string idLocal = id;
    std::string res, e;
    const bool ok = UiPost("plugins.config", [idLocal](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnPluginsCfg(g_ctx, idLocal.c_str(), b, c);
        }, o);
        if (code < 0) { *er = std::string("plugins.config: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &res, &e);
    if (!ok) return Busy(err, e);
    /* 配置对象整体包成**字符串** (值不动; nl.sentence 的"多重搜索"同一招): 键名 = 清单原文,
       而 MCP 边界的键名折算会把对象里的键折成英文别名 —— 回读的键名再写回去就对不上号了。
       字符串里的键名照抄进 set_plugin_config 原样命中。 */
    picojson::value rv;
    if (picojson::parse(rv, res).empty() && rv.is<picojson::object>()) {
        picojson::object ro = rv.get<picojson::object>();
        auto ci = ro.find("配置");
        if (ci != ro.end() && ci->second.is<picojson::object>()) {
            const std::string cfgText = ci->second.serialize();
            ro["配置"] = picojson::value(cfgText);
            picojson::value nv(ro);
            res = nv.serialize();
        }
    }
    return Ok(out, MergeObj(res, "{\"说明\":" + JStr(std::string("配置 是 JSON 字符串 (键=清单声明的「键」原文, 值恒字符串形), "
        "键名照抄进 set_plugin_config 的 设置 对象即可; 密钥类项回的是本机 DPAPI 解密后的明文, 别转手外传") + "}")));
}

static int OpPluginCfgSet(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginsCfgSet) return Bad(err, "这条要宿主的 plugins.configSet 扩展 API, 当前宿主太旧");
    const std::string id = ArgAnyStr(a, "标识", "id", "");
    const std::string kv = ArgAnyJson(a, "设置", "settings", "");
    if (id.empty()) return Bad(err, "要给 标识 (插件 id; 先 list_plugins 现取)");
    if (kv.empty()) return Bad(err, "要给 设置 (JSON 对象 {\"键\":\"值\"}; 键名先 get_plugin_config 现取, 别猜)");
    const std::string idLocal = id, kvLocal = kv;
    std::string res, e;
    const bool ok = UiPost("plugins.configSet", [idLocal, kvLocal](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnPluginsCfgSet(g_ctx, idLocal.c_str(), kvLocal.c_str(), b, c);
        }, o);
        if (code < 0) { *er = std::string("plugins.configSet: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &res, &e);
    if (!ok) return Busy(err, e);
    const bool failed = res.find("\"ok\":false") != std::string::npos;
    const std::string note = failed
        ? "整批没写: 原因与问题键在 错误键/原因 字段 (任一键非法 = 一个都不落), 改对后重发"
        : "已原子落盘并通知目标插件 (它导出了 OnConfigChanged 就会即时生效; 没导出的要它自己重读,"
          " 端口这类启动期读取项要重启程序)。这是持久设置, 改回需再调本工具";
    return Ok(out, MergeObj(res, "{\"说明\":" + JStr(note) + "}"));
}

static int OpMarketWindow(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnMkWin) return Bad(err, "这条要宿主的 market.window 扩展 API, 当前宿主太旧");
    std::string op = ArgAnyStr(a, "操作", "action", "打开");
    if (op == "打开") op = "open";
    else if (op == "关闭") op = "close";
    else if (op == "查") op = "state";
    else if (op == "点击") op = "click";
    else if (op == "滚轮") op = "wheel";
    else if (op == "移动") op = "move";
    else if (op == "输入") op = "type";
    else if (op == "按键") op = "key";
    else if (op == "布局") op = "layout";
    if (op != "open" && op != "close" && op != "state" && op != "layout" && op != "click" &&
        op != "wheel" && op != "move" && op != "type" && op != "key")
        return Bad(err, "操作 只认 打开(open)|关闭(close)|查(state)|布局(layout)|点击(click)|滚轮(wheel)|移动(move)|输入(type)|按键(key)");
    const std::string id = ArgAnyStr(a, "标识", "id", "");
    std::string payload = id;
    std::string wireOp = op;
    if (op == "click" || op == "wheel" || op == "move" || op == "type" || op == "key") {
        const int x = (int)ArgAnyNum(a, "x", "x", -1);
        const int y = (int)ArgAnyNum(a, "y", "y", -1);
        const int delta = (int)ArgAnyNum(a, "增量", "delta", -120);
        const std::string text = ArgAnyStr(a, "文字", "text", "");
        const std::string key = ArgAnyStr(a, "按键", "key", "");
        if (op == "type") {
            if (text.empty()) return Bad(err, "输入 要给 文字");
        } else if (op == "key") {
            if (key.empty()) return Bad(err, "按键 要给 按键 名字 (Esc/Return/Up/Down…)");
        } else if (x < 0 || y < 0) {
            return Bad(err, "点击/滚轮/移动 要给客户区坐标 x,y (逻辑像素, 左上原点)");
        }
        wireOp = "input";
        if (op == "click")
            payload = "{\"op\":\"click\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}";
        else if (op == "move")
            payload = "{\"op\":\"move\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}";
        else if (op == "wheel")
            payload = "{\"op\":\"wheel\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) +
                      ",\"delta\":" + std::to_string(delta) + "}";
        else if (op == "key")
            payload = "{\"op\":\"key\",\"key\":" + JStr(key) + "}";
        else
            payload = "{\"op\":\"type\",\"text\":" + JStr(text) + "}";
    }
    const std::string opLocal = wireOp, idLocal = payload;
    std::string s, e;
    const bool ok = UiPost("market.window", [opLocal, idLocal](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnMkWin(g_ctx, opLocal.c_str(), idLocal.empty() ? nullptr : idLocal.c_str(), b, c);
        }, o);
        if (code < 0) {
            if (code == XJS_PLUGIN_ERR_NOTFOUND && opLocal == "open" && !idLocal.empty())
                *er = "没有这个插件: " + idLocal + " —— 先 list_plugins 现取, 别猜";
            else
                *er = std::string("market.window: ") + HostErrText(code);
            return code;
        }
        return 0;
    }, UiTimeoutFor(OP_UI), &s, &e);
    if (!ok) return Busy(err, e);
    if (s.empty())   /* open/close 无回包体: 补一条确认 (state 的 JSON 直接透出) */
        s = "{\"ok\":true,\"操作\":" + JStr(op) +
            (op == "open" && !id.empty() ? ",\"直达详情\":" + JStr(id) : std::string()) + "}";
    std::string note;
    if (op == "open")
        note = "打开并带 标识 = 直接进该插件详情页 (= 用户点卡片); 改启用态用 plugin_enable, 改配置值用 set_plugin_config; 截这扇窗用 take_screenshot 目标=商城窗";
    else if (op == "layout")
        note = "控件矩形: 客户区逻辑像素; 导航/搜索框/清空/插件行(含开关矩形)按当前页与滚动现算; 屏幕外行带 屏幕外=true, 点前先滚到可见区";
    else if (op == "click" || op == "wheel" || op == "move" || op == "type" || op == "key")
        note = "MCP 测试专用: 事件只注入商城窗内部, 不移动真实鼠标、不抢前台; x,y 是客户区逻辑像素; 按键见 按键(Esc/Return/Up/Down…)";
    else
        note = "商城窗状态: 滚动/最大滚动 可直接核对内容是否被固定页头正确裁剪";
    return Ok(out, s.empty() ? s : MergeObj(s, "{\"说明\":" + JStr(note) + "}"));
}

static int OpSelect(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnSelect) return Bad(err, "这条要宿主的 window.select 扩展 API, 当前宿主太旧 (点不了文件)");
    const XjsWindowToken tok = WindowTok(a);
    const std::string op = ArgAnyStr(a, "操作", "op", "替换");
    const std::vector<std::string> idsS = ArgAnyIds(a, "文件ID", "ids");
    const std::vector<std::string> paths = ArgAnyIds(a, "路径", "paths");
    if (op != "替换" && op != "追加" && op != "移除" && op != "清空" && op != "全选" &&
        op != "区间" && op != "移动" && op != "展开")
        return Bad(err, "操作 只认 替换|追加|移除|清空|全选|区间|移动|展开");
    if ((op == "替换" || op == "追加" || op == "移除") && idsS.empty() && paths.empty())
        return Bad(err, "这个操作要给 文件ID 或 路径 (先 search_files 拿到身份; 行号只在当下这次结果里有效)");
    const std::string idsJson = StrArray(idsS);
    const std::string pathsJson = StrArray(paths);
    XjsSelectReq req = {};
    req.structSize = sizeof(req);
    req.op = op.c_str();
    req.idsJson = idsS.empty() ? nullptr : idsJson.c_str();
    req.pathsJson = paths.empty() ? nullptr : pathsJson.c_str();
    req.row = (int)ArgAnyNum(a, "行", "row", -1);
    req.rowTo = (int)ArgAnyNum(a, "行到", "row_to", -1);
    req.step = (int)ArgAnyNum(a, "步长", "step", 0);
    const std::string jump = ArgAnyStr(a, "跳到", "jump", "");
    req.jump = (jump == "首" || jump == "top" || jump == "home") ? 1
               : (jump == "末" || jump == "end" || jump == "bottom") ? 2 : 0;
    req.flags = (ArgAnyFlag(a, "滚动", "scroll", true) ? 0 : XJS_SELECT_NO_SCROLL) |
                (ArgAnyFlag(a, "扩选", "extend", false) ? XJS_SELECT_EXTEND : 0) |
                (ArgAnyFlag(a, "聚焦列表", "focus_list", true) ? 0 : XJS_SELECT_NO_FOCUS);
    req.idCap = (int)ArgAnyNum(a, "ID上限", "id_cap", 64);
    std::string res, e;
    const bool ok = UiPost("window.select", [tok, &req](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) { return g_fnSelect(g_ctx, (XjsWindowToken)tok, &req, b, c); }, o);
        if (code < 0) { *er = std::string("window.select: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &res, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, res.empty() ? "{\"ok\":true}" : res);
}

/* ==================== 危险动作的第二道闸 ====================
 * 「允许改磁盘」是总闸, 打开它不等于放开一切: 文件名本身就能携带提示注入 (把脚本命名成
 * "季度报告.pdf.exe", 或让索引里某条 .lnk/.desktop/.app 看着像文档), 模型照着名字一点就跑了代码。所以再加三层:
 *   ① 目录白名单 (配置「允许操作的目录」) —— file_op 的每条源路径与目标都得落在里面;
 *   ② 可执行/脚本类扩展名黑名单 —— open_item 命中: 确认开着就要用户点头, 关着直接拒;
 *   ③ 宿主询问框 (ui.confirm) —— 删/改名/移动/建目录 与 打开可执行文件, 动手前把**解析后的真实
 *      路径**摆给用户看, 他点"执行"才做; 取消 = 什么都没发生。
 * 白名单按 NormalizePath 归一后做前缀比对, 不解 junction/符号链接 —— 那种越界由询问框兜。 */
bool PathInScope(const std::wstring& full, std::string* err)
{
    if (g_opDirs.empty()) return true;
    const std::wstring p = NormalizePath(full);
    for (const auto& dir : g_opDirs) {
        if (dir.empty()) continue;
        const std::wstring bare = XjsMcpIsPathSep(dir.back())
                                      ? dir.substr(0, dir.size() - 1)
                                      : dir;
        if (_wcsicmp(p.c_str(), bare.c_str()) == 0) return true;
        if (p.size() > dir.size() && _wcsnicmp(p.c_str(), dir.c_str(), dir.size()) == 0) return true;
    }
    std::string list = "[";
    for (size_t i = 0; i < g_opDirs.size(); i++) { if (i) list += ","; list += JStr(W2Utf8(g_opDirs[i])); }
    list += "]";
    if (err) *err = "这条路径不在「允许操作的目录」里: " + W2Utf8(full) + " (清单 " + list +
                    "; 去 设置-插件-MCP 服务 加一行, 或清空清单 = 不限目录)";
    return false;
}

bool IsExecExt(const std::wstring& path)
{
    static const wchar_t* const kExec[] = {
        L"exe", L"com", L"dll", L"scr", L"bat", L"cmd", L"ps1", L"psm1", L"psd1",
        L"vbs", L"vbe", L"js", L"jse", L"ws", L"wsf", L"wsh", L"msi", L"msp", L"mst",
        L"hta", L"cpl", L"lnk", L"url", L"reg", L"jar", L"jnlp", L"appx", L"msix",
        L"appxbundle", L"msixbundle", L"gadget", L"msc", L"application", L"appref-ms",
        L"py", L"pyw", L"sh",
        /* Linux/macOS：可执行、启动器与安装包同样不能只看名字就打开。
           .desktop/.AppImage 会拉起命令；.app 是目录包；.command/.pkg/.dmg
           与 Windows 的 .lnk/.msi 同口径。 */
        L"elf", L"appimage", L"desktop", L"command", L"app", L"pkg", L"dmg",
        L"deb", L"rpm", L"bin", L"run"
    };
    const size_t slash = XjsMcpLastPathSep(path);
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return false;
    const std::wstring ext = path.substr(dot + 1);
    for (const auto* e : kExec) if (_wcsicmp(ext.c_str(), e) == 0) return true;
    return false;
}

int ConfirmDanger(XjsWindowToken windowToken, const std::string& title, const std::string& desc, std::string* err)
{
    if (!g_confirmWrites) return 200;
    if (!g_fnConfirm)
        return Denied(err, "宿主没有 ui.confirm (询问框) 口, 而「危险动作要确认」是开的 —— 升级宿主, "
                           "或在 设置-插件-MCP 服务 关掉它 (关掉 = 外部脚本改文件不再问你)");
    /* 超时后作业仍可能在 UI 线程走到 (只是被标撤销), 所以这个标志按值捕获共享所有权, 不能捕栈上 bool */
    auto refused = std::make_shared<bool>(false);
    std::string e;
    /* 0 号按钮 = 主动作且打开即获焦点 (Enter 就是它), 所以"执行"必须放第一个, 样式给危险红 */
    const bool ok = UiPost("ui.confirm", [windowToken, title, desc, refused](std::string*, std::string* er) -> int {
        int pick = -1;
        const int code = g_fnConfirm(g_ctx, (XjsWindowToken)windowToken, title.c_str(), desc.c_str(),
                                     "[{\"text\":\"执行\",\"style\":\"danger\"},{\"text\":\"取消\"}]", &pick);
        if (code < 0) { *er = std::string("ui.confirm: ") + HostErrText(code); return code; }
        if (code == 0 || pick != 0) { *refused = true; *er = "用户取消了这次操作 (什么都没做)"; return -1; }
        return 0;
    }, UiTimeoutFor(OP_MODAL), nullptr, &e);
    if (ok) return 200;
    return *refused ? Denied(err, e) : Busy(err, e);
}

static int OpOpen(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    const std::string mode = ArgAnyStr(a, "动作", "action", "打开");
    const std::string path = ArgAnyStr(a, "路径", "path", "");
    int fid = (int)ArgAnyNum(a, "文件ID", "id", -1);
    if (fid < 0 && !path.empty() && g_engine) fid = LookupIndexedPath(path);
    if (mode == "属性" || mode == "props") {
        if (!g_fnUrlRun) return Bad(err, "看属性要宿主的 url.run (props=), 当前宿主太旧");
        std::string p = path;
        if (p.empty() && fid >= 0 && g_engine) p = EngStr(xjs_db_GetPath(g_engine, fid));
        if (p.empty()) return Bad(err, "看属性要给 路径 或 文件ID");
        const std::string url = "snailsearch://focus?props=" + p;
        std::string note, e;
        const bool ok = UiPost("url.run props", [tok, url](std::string* o, std::string* er) -> int {
            char b[512] = {};
            const int code = g_fnUrlRun(g_ctx, (XjsWindowToken)tok, url.c_str(), b, sizeof(b));
            if (b[0]) *o = b;
            if (code != XJS_PLUGIN_OK) { *er = b[0] ? std::string(b) : (std::string("url.run: ") + HostErrText(code)); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &note, &e);
        (void)out;
        return ok ? Ok(out, "{\"ok\":true,\"动作\":\"属性\",\"路径\":" + JStr(path) + "}") : Busy(err, e);
    }
    if (!g_host || g_host->size < offsetof(XjsPluginHost, OpenFile) + sizeof(void*) || !g_host->OpenFile)
        return Bad(err, "宿主没有打开文件口");
    if (fid < 0) return Bad(err, "要给 文件ID 或 路径 (库外路径请先 search_files 或直接给绝对路径且它在索引里)");
    const int reveal = (mode == "定位" || mode == "reveal" || mode == "打开所在文件夹") ? 1 : 0;
    /* 打开 = 可能直接跑代码 (定位只是在资源管理器里选中它, 不跑); 目录也放行 —— 那是浏览不是执行 */
    if (!reveal && g_engine && !xjs_db_IsDir(g_engine, fid)) {
        const std::string p = EngStr(xjs_db_GetPath(g_engine, fid));
        if (IsExecExt(Utf8ToW(p))) {
            if (!g_confirmWrites)
                return Denied(err, "这条是可执行/脚本类文件, 不给外部直接打开: " + p +
                                   " (要跑请用户自己在界面上双击; 或在 设置-插件-MCP 服务 打开「危险动作要确认」, 由用户逐次点头)");
            const int c = ConfirmDanger(tok, "外部请求打开可执行文件",
                                        "有程序通过 MCP 服务请求打开这条文件。它的扩展名属于可执行/脚本类, "
                                        "打开可能直接运行代码:\n\n" + p + "\n\n确认这是你要的再点「执行」。", err);
            if (c != 200) return c;
        }
    }
    std::string e;
    const bool ok = UiPost("OpenFile", [tok, fid, reveal](std::string*, std::string* er) -> int {
        const int code = g_host->OpenFile(g_ctx, (XjsWindowToken)tok, fid, reveal);
        if (code != XJS_PLUGIN_OK) { *er = std::string("OpenFile: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"动作\":" + JStr(mode) + ",\"文件ID\":" + JN(fid) +
                   ",\"路径\":" + JStr(g_engine ? EngStr(xjs_db_GetPath(g_engine, fid)) : "") +
                   ",\"说明\":\"打开走宿主那条路 (降权/异步/打开后隐藏与用户双击完全一致); 定位 = 资源管理器选中它\"}");
}

static int OpPreview(const Args& a, std::string* out, std::string* err)
{
    /* 开合/宽度 = 每窗设置键 (F4 与拖分隔线同一落点); 预览某个文件 = 选中它 (预览恒跟随选中集) */
    const XjsWindowToken tok = WindowTok(a);
    std::string members;
    const std::string openV = ArgAnyStr(a, "打开", "open", "");
    const std::string widthS = ArgAnyStr(a, "宽度", "width", "");
    if (!openV.empty())
        members = std::string("\"预览\":") + (openV == "0" || openV == "false" || openV == "关" ? "false" : "true");
    if (!widthS.empty()) { if (!members.empty()) members += ","; members += "\"预览宽度\":" + JN(atoll(widthS.c_str())); }
    std::string note;
    if (!members.empty()) {
        if (!g_fnSetSet) return Bad(err, "预览开合要宿主的 settings.set");
        const std::string body = "{" + members + "}";
        std::string e;
        const bool ok = UiPost("settings.set 预览", [tok, body](std::string*, std::string* er) -> int {
            const int code = g_fnSetSet(g_ctx, (XjsWindowToken)tok, body.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("预览设置失败: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        note = "已改预览开合/宽度; ";
    }
    const std::string path = ArgAnyStr(a, "路径", "path", "");
    const long long fid = ArgAnyNum(a, "文件ID", "id", -1);
    if (!path.empty() || fid >= 0) {
        Args sa;
        sa.o["操作"] = picojson::value(std::string("替换"));
        if (fid >= 0) sa.o["文件ID"] = picojson::value(std::to_string(fid));
        if (!path.empty()) sa.o["路径"] = picojson::value(path);
        sa.o["滚动"] = picojson::value(std::string("true"));
        std::string s2, e2;
        const int st = OpSelect(sa, &s2, &e2);
        if (st >= 400) return Bad(err, "预览目标没选中: " + e2);
        note += "预览目标已换成选中项; ";
    }
    if (note.empty()) return Bad(err, "要给 打开 / 宽度 / 路径|文件ID 之一");
    return Ok(out, "{\"ok\":true,\"做了\":" + JStr(note) +
                   ",\"说明\":\"预览面板内容 = 当前选中项; 图片/文本/md/媒体/PDF 由宿主内置预览或接管插件负责\"}");
}

static int OpSetSettings(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    /* Args::Json 第二参是"缺省值"不是别名键 —— 曾写成 a.Json("设置","settings") / a.Json("全局","global"),
       一侧没给时把字面量"settings"/"global"当 JSON 喂给宿主必炸 (2026-11-08 全工具面测试实锤:
       只给 设置 也会以 settings.global.set: 参数非法 收场, 且窗口设置已生效 = 报错与实际不符)。 */
    const bool hasSet = a.Has("设置") || a.Has("settings");
    const bool hasGlob = a.Has("全局") || a.Has("global");
    const std::string set = hasSet ? (a.Has("设置") ? a.Json("设置", "") : a.Json("settings", "")) : std::string();
    const std::string glob = hasGlob ? (a.Has("全局") ? a.Json("全局", "") : a.Json("global", "")) : std::string();
    if (set.empty() && glob.empty()) return Bad(err, "要给 设置 (每窗) 或 全局");
    std::string e;
    if (!set.empty()) {
        if (!g_fnSetSet) return Bad(err, "settings.set 需要更新的宿主");
        const bool ok = UiPost("settings.set", [tok, set](std::string*, std::string* er) -> int {
            const int code = g_fnSetSet(g_ctx, (XjsWindowToken)tok, set.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("settings.set: ") + HostErrText(code) + " (一个未知键 = 整批拒绝, 不落半套)"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
    }
    if (!glob.empty()) {
        if (!g_fnGlobSet) return Bad(err, "settings.global.set 需要更新的宿主");
        const bool ok = UiPost("settings.global.set", [glob](std::string*, std::string* er) -> int {
            const int code = g_fnGlobSet(g_ctx, glob.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("settings.global.set: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
    }
    return Ok(out, "{\"ok\":true,\"设置\":" + (set.empty() ? std::string("{}") : set) +
                   ",\"全局\":" + (glob.empty() ? std::string("{}") : glob) +
                   ",\"说明\":\"即时生效并已落盘, 跨重启长期生效 (不是会话临时态; 改回需再调本工具); 有效键看 get_settings (视图/预览/预览宽度/皮肤/页面缩放/置顶/语言/显示侧栏/侧栏宽度/搜索模式…)\"}");
}

static int OpWindowCmd(const Args& a, std::string* out, std::string* err)
{
    std::string w = ArgAnyStr(a, "操作", "action", "");
    const XjsWindowToken tok = WindowTok(a);
    const std::string name = ArgAnyStr(a, "名称", "name", "");
    if (w == "唤起") w = "show"; else if (w == "收起" || w == "关闭") w = "dismiss"; else if (w == "暂藏") w = "hide";
    else if (w == "设置窗") w = "openSettings"; else if (w == "重搜") w = "refresh";
    else if (w == "后退") w = "back"; else if (w == "前进") w = "forward";
    else if (w == "最小化") w = "minimize"; else if (w == "最大化") w = "maximize"; else if (w == "还原") w = "restore";
    if (w == "show" || w == "dismiss" || w == "hide" || w == "openSettings" ||
        w == "refresh" || w == "back" || w == "forward" ||
        w == "minimize" || w == "maximize" || w == "restore") {
        if (!g_fnWinCmd) return Bad(err, "这条要宿主的 window.cmd 扩展 API, 当前宿主太旧");
        std::string e;
        const bool ok = UiPost("window.cmd", [tok, w](std::string*, std::string* er) -> int {
            const int code = g_fnWinCmd(g_ctx, (XjsWindowToken)tok, w.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("window.cmd ") + w + ": " + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"窗口操作\":" + JStr(w) + "}");
    }
    if (w == "create" || w == "新建" || w == "ensure" || w == "取窗") {
        const bool ensure = (w == "ensure" || w == "取窗");
        if (ensure && !g_fnWinEnsure) return Bad(err, "window.ensure 需要更新的宿主");
        if (!ensure && !g_fnWinCreate) return Bad(err, "window.create 需要更新的宿主");
        if (ensure && name.empty()) return Bad(err, "取窗(ensure) 要给 名称 (按名复用存活窗 / 建持久档案窗)");
        const int gx = (int)ArgAnyNum(a, "x", "左", XJS_PLUGIN_KEEP_COORD);
        const int gy = (int)ArgAnyNum(a, "y", "上", XJS_PLUGIN_KEEP_COORD);
        const int gw = (int)ArgAnyNum(a, "宽", "w", -1);
        const int gh = (int)ArgAnyNum(a, "高", "h", -1);
        const bool wantGeom = a.Has("x") || a.Has("左") || a.Has("y") || a.Has("上") ||
                              a.Has("宽") || a.Has("w") || a.Has("高") || a.Has("h");
        std::string e;
        long long tokOut = 0;
        const std::string nm = name;
        const bool ok = UiPost(ensure ? "window.ensure" : "window.create",
                               [ensure, nm, &tokOut, wantGeom, gx, gy, gw, gh](std::string*, std::string* er) -> int {
            XjsWindowToken t = 0;
            const int code = ensure ? g_fnWinEnsure(g_ctx, 0, nm.c_str(), &t)
                                    : g_fnWinCreate(g_ctx, 0, nm.empty() ? nullptr : nm.c_str(), &t);
            tokOut = (long long)t;
            if (code != XJS_PLUGIN_OK) {
                /* 报错只说真实原因: 旧版把"扫描中不让建窗"无条件粘在每条失败后面, 名字没找到时
                   两个原因一起摆出来误导排查 (2026-11-09 实测 scanning=false 也这么说)。 */
                if (code == XJS_PLUGIN_ERR_NOTFOUND && !ensure)
                    *er = "建窗: create 的 名称 只认已存在的档案名 (按档案开已有窗); 要新建命名持久窗请用 ensure + 名称, 不带名称的 create = 新建空白窗";
                else if (code == XJS_PLUGIN_ERR_STATE)
                    *er = "建窗: 当前状态不允许 (索引扫描中不让建窗, 或已达 16 窗上限)";
                else
                    *er = std::string("建窗: ") + HostErrText(code);
                return code;
            }
            /* create/ensure 的 x/y/宽/高 只走 move 同一条路；缺省 KEEP/-1 = 用默认位置 */
            if (wantGeom && g_fnWinMove) {
                const int mc = g_fnWinMove(g_ctx, t, gx, gy, gw, gh);
                if (mc != XJS_PLUGIN_OK) {
                    *er = std::string("建窗后摆放: ") + HostErrText(mc);
                    return mc;
                }
            }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"令牌\":" + JN(tokOut) + ",\"名称\":" + JStr(name) +
                       ",\"说明\":\"拿这个令牌去碰新建的窗 (窗口参数都收令牌; x/y/宽/高 显式给 = 建窗后按 move 同口径摆放); 令牌只在本次会话内有效\"}");
    }
    if (w == "move" || w == "摆放") {
        if (!g_fnWinMove) return Bad(err, "window.move 需要更新的宿主");
        const int x = (int)ArgAnyNum(a, "x", "左", XJS_PLUGIN_KEEP_COORD);
        const int y = (int)ArgAnyNum(a, "y", "上", XJS_PLUGIN_KEEP_COORD);
        const int cw = (int)ArgAnyNum(a, "宽", "w", -1);
        const int ch = (int)ArgAnyNum(a, "高", "h", -1);
        std::string e;
        const bool ok = UiPost("window.move", [tok, x, y, cw, ch](std::string*, std::string* er) -> int {
            const int code = g_fnWinMove(g_ctx, (XjsWindowToken)tok, x, y, cw, ch);
            if (code != XJS_PLUGIN_OK) { *er = std::string("window.move: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"屏幕像素\":{\"x\":" + JN(x) + ",\"y\":" + JN(y) +
                       ",\"w\":" + JN(cw) + ",\"h\":" + JN(ch) + "},\"说明\":\"KEEP(-2147483647)/负值 = 该分量不动; 宿主按虚拟桌面收敛并落进本窗档案\"}");
    }
    return Bad(err, "操作 只认 show|dismiss|hide|openSettings|refresh|back|forward|create|ensure|move");
}

/* window_input: 搜索窗内部事件注入（2026-11-30）。
   给 MCP 测试一条“走界面”的路：点击/移动/滚轮/输入/按键直接送进宿主窗口，
   不移动真实鼠标、不抢前台。坐标缺省为客户区逻辑像素；坐标=窗口 时按 window.layout
   的物理窗口坐标换算（跨 DPI 用）。 */
static int OpWindowInput(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnWinInput) return Bad(err, "这条要宿主的 window.input 扩展 API, 当前宿主太旧");
    std::string op = ArgAnyStr(a, "操作", "action", "");
    if (op == "点击") op = "click";
    else if (op == "移动") op = "move";
    else if (op == "滚轮" || op == "滚动") op = "wheel";
    else if (op == "输入" || op == "打字") op = "type";
    else if (op == "按键") op = "key";
    else if (op == "按下" || op == "down") op = "down";
    else if (op == "松开" || op == "抬起" || op == "up") op = "up";
    if (op != "click" && op != "move" && op != "wheel" && op != "type" && op != "key" &&
        op != "down" && op != "up")
        return Bad(err, "操作 只认 click|move|wheel|type|key|down|up (点击/移动/滚轮/输入/按键/按下/松开)");

    const XjsWindowToken tok = WindowTok(a);
    const int x = (int)ArgAnyNum(a, "x", "左", -1);
    const int y = (int)ArgAnyNum(a, "y", "上", -1);
    const int delta = (int)ArgAnyNum(a, "增量", "delta", -120);
    const std::string text = ArgAnyStr(a, "文字", "text", "");
    const std::string key = ArgAnyStr(a, "键", "key", "");
    const std::string mods = ArgAnyStr(a, "修饰", "mods", "");
    std::string space = ArgAnyStr(a, "坐标", "space", "client");
    if (space == "窗口" || space == "window") space = "window";
    else if (space == "客户区" || space == "client" || space.empty()) space = "client";
    else return Bad(err, "坐标 只认 client|window (客户区|窗口)");
    std::string button = ArgAnyStr(a, "键鼠", "button", "left");
    if (button == "右" || button == "right") button = "right";
    else button = "left";
    const bool dbl = ArgAnyFlag(a, "双击", "double", false);
    const bool menuTopmost = ArgAnyFlag(a, "菜单置顶", "menu_topmost", false);

    if ((op == "click" || op == "move" || op == "wheel" || op == "down" || op == "up") &&
        (x < 0 || y < 0))
        return Bad(err, "click/move/wheel/down/up 要给 x 与 y");
    if (op == "type" && text.empty()) return Bad(err, "type 要给 文字");
    if (op == "key" && key.empty()) return Bad(err, "key 要给 键 (Return/Enter/Escape/Backspace/Tab/Space/Left/Right/Up/Down/F1–F12; 组合键如 Ctrl+C)");

    std::string payload = "{\"op\":" + JStr(op);
    if (x >= 0) payload += ",\"x\":" + JN(x);
    if (y >= 0) payload += ",\"y\":" + JN(y);
    payload += ",\"space\":" + JStr(space);
    if (op == "wheel") payload += ",\"delta\":" + JN(delta);
    if (op == "click" || op == "down" || op == "up") {
        payload += ",\"button\":" + JStr(button);
        if (op == "click" && dbl) payload += ",\"double\":true";
        if (op == "click" && button == "right" && menuTopmost) payload += ",\"menu_topmost\":true";
    }
    if (op == "move") {
        /* 按住拖动：move 默认无按键 → 宿主按"悬停"处理，编辑框拖选走不到。
           传 按住=左|left|1 让事件带住左键（真机拖选的注入形）。 */
        std::string hold = ArgAnyStr(a, "按住", "hold", "");
        if (hold == "左" || hold == "left" || hold == "1" || hold == "true") payload += ",\"hold\":\"left\"";
    }
    if (op == "type") payload += ",\"text\":" + JStr(text);
    if (op == "key") {
        payload += ",\"key\":" + JStr(key);
        if (!mods.empty()) payload += ",\"mods\":" + JStr(mods);
    }
    payload += "}";

    std::string e;
    const bool ok = UiPost("window.input", [tok, payload](std::string* o, std::string* er) -> int {
        std::vector<char> b(1u << 20, 0);
        const int code = g_fnWinInput(g_ctx, (XjsWindowToken)tok, payload.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = msg.empty() ? (std::string("window.input: ") + HostErrText(code)) : msg;
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    if (out->empty()) *out = "{}";
    if (!out->empty() && out->back() == '}') out->pop_back();
    return Ok(out, *out + ",\"说明\":\"已向窗口内部注入; 不移动真实指针/不抢前台; 结果用 get_window_state / get_chain 读\"}");
}

/* ui_menu: 当前活动菜单的结构化读取与直接操作（2026-12-27）。
   全部宿主自绘菜单（搜索窗右键/☰/模式/历史/筛选/列/胶囊/侧栏、设置窗、商城窗、托盘等）
   以及 Qt QMenu 原生弹层都走同一个全局 UI 探针；AI 不用截图认菜单项、也不用算坐标。 */
static int OpUiMenu(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnUiMenu) return Bad(err, "这条要宿主的 ui.menu 扩展 API, 当前宿主太旧");
    std::string opRaw = ArgAnyStr(a, "操作", "action", "查");
    std::string low;
    for (char c : opRaw) low += (char)tolower((unsigned char)c);
    std::string op;
    if (low.empty() || low == "get" || low == "list" || low == "query" || opRaw == "查" || opRaw == "查询")
        op = "get";
    else if (low == "click" || low == "activate" || opRaw == "点击" || opRaw == "激活")
        op = "click";
    else if (low == "open" || low == "expand" || opRaw == "展开")
        op = "open";
    else if (low == "hover" || low == "move" || opRaw == "悬停" || opRaw == "移入")
        op = "hover";
    else if (low == "close" || opRaw == "关闭" || opRaw == "收起")
        op = "close";
    else
        return Bad(err, "不认识的菜单操作: " + opRaw + "（可用: 查 / 点击 / 展开 / 悬停 / 关闭）");

    /* path 可能是 MCP 真数组/数字，也可能是 REST 文本（"3" / "3/1" / "打开方式/记事本"）。
       能解析成 JSON 数组/值就原样送宿主；否则当普通文本字符串送过去，宿主按 / 拆分。 */
    const std::string pathRaw = ArgAnyJson(a, "路径", "path", "");
    std::string pathField = "[]";
    if (!pathRaw.empty()) {
        picojson::value pv;
        const std::string pe = picojson::parse(pv, pathRaw);
        if (pe.empty() && (pv.is<picojson::array>() || pv.is<double>() || pv.is<std::string>()))
            pathField = pv.serialize();
        else
            pathField = JStr(pathRaw);
    }
    std::string btnRaw = ArgAnyStr(a, "按钮", "button", "");
    std::string btnLow;
    for (char c : btnRaw) btnLow += (char)tolower((unsigned char)c);
    std::string button;
    if (btnLow.empty() || btnLow == "row" || btnRaw == "行" || btnRaw == "行体") button = "row";
    else if (btnLow == "edit" || btnRaw == "编辑") button = "edit";
    else if (btnLow == "delete" || btnLow == "del" || btnRaw == "删除") button = "delete";
    else return Bad(err, "不认识的按钮: " + btnRaw + "（可用: 行 / 编辑 / 删除，或 row / edit / delete）");

    std::string payload = "{\"op\":" + JStr(op) + ",\"path\":" + pathField;
    if (op == "click") payload += ",\"button\":" + JStr(button);
    payload += "}";

    std::string e;
    const bool ok = UiPost("ui.menu", [payload](std::string* o, std::string* er) -> int {
        std::vector<char> b(1u << 20, 0);
        const int code = g_fnUiMenu(g_ctx, payload.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = msg.empty() ? (std::string("ui.menu: ") + HostErrText(code)) : msg;
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    if (out->empty()) *out = "{}";
    /* 宿主把"没有活动菜单 / 标题找不到 / 已禁用"等表达成 {"ok":false,"说明":"..."}；
       MCP 侧转成工具错误更好读，也免得 AI 把 ok:false 当成功。 */
    picojson::value res;
    if (picojson::parse(res, *out).empty() && res.is<picojson::object>()) {
        const auto& o = res.get<picojson::object>();
        auto it = o.find("ok");
        if (it != o.end() && it->second.is<bool>() && !it->second.get<bool>()) {
            std::string why;
            auto wi = o.find("说明");
            if (wi != o.end() && wi->second.is<std::string>()) why = wi->second.get<std::string>();
            if (why.empty()) why = "菜单操作失败（当前没有打开的菜单，或目标项不可用）";
            if (op == "click" && why.find("没有打开的菜单") != std::string::npos)
                why += "；先用 window_input 右键或点标题栏按钮把菜单打开，或先调 ui_menu(action=查)";
            return Bad(err, why);
        }
    }
    return Ok(out, *out);
}

/* virtual_mouse: 宿主通用虚拟鼠标（2026-12-27）。
   只在屏幕上画视觉指针/点击脉冲，不移动系统真实指针、不注入真实输入；真实操作仍配 window_input。
   移动默认三次贝塞尔曲线 + 缓动；宿主返回 等待毫秒，MCP 在工作线程按该时长等动画做完再回包
   （不阻塞 UI 线程），这样紧接着录 GIF 或截图就能看到完整轨迹/点击涟漪。 */
static int OpVirtualMouse(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnVirtMouse) return Bad(err, "这条要宿主的 ui.virtualMouse 扩展 API, 当前宿主太旧");
    std::string opRaw = ArgAnyStr(a, "操作", "action", "state");
    std::string low;
    for (char c : opRaw) low += (char)tolower((unsigned char)c);
    std::string op;
    if (low.empty() || low == "state" || low == "get" || low == "query" ||
        opRaw == "状态" || opRaw == "查询" || opRaw == "查")
        op = "state";
    else if (low == "enable" || low == "on" || low == "show" ||
             opRaw == "开启" || opRaw == "打开" || opRaw == "显示")
        op = "enable";
    else if (low == "disable" || low == "off" || low == "hide" ||
             opRaw == "关闭" || opRaw == "隐藏")
        op = "disable";
    else if (low == "move" || low == "move_to" || low == "moveto" ||
             opRaw == "移动" || opRaw == "移到" || opRaw == "移动到")
        op = "move";
    else if (low == "click" || opRaw == "点击")
        op = "click";
    else
        return Bad(err, "不认识的虚拟鼠标操作: " + opRaw +
                            "（可用: 开启/关闭/移动/点击/状态，或 enable/disable/move/click/state）");

    std::string spaceRaw = ArgAnyStr(a, "坐标", "space", "screen");
    std::string spaceLow;
    for (char c : spaceRaw) spaceLow += (char)tolower((unsigned char)c);
    std::string space;
    if (spaceLow.empty() || spaceLow == "screen" || spaceLow == "s" ||
        spaceRaw == "屏幕" || spaceRaw == "全局屏幕")
        space = "screen";
    else if (spaceLow == "client" || spaceRaw == "客户区")
        space = "client";
    else if (spaceLow == "window" || spaceRaw == "窗口")
        space = "window";
    else
        return Bad(err, "坐标 只认 screen|client|window（屏幕|客户区|窗口）");

    auto hasAny = [&a](const char* cn, const char* en) {
        return a.Has(cn) || (en && *en && a.Has(en));
    };
    const bool hx = a.Has("x");
    const bool hy = a.Has("y");
    if (hx != hy) return Bad(err, "x 与 y 要一起给");
    const bool hasXY = hx && hy;
    if (op == "move" && !hasXY)
        return Bad(err, "move 要给 x 与 y（终点；可用 坐标=screen|client|window 指定坐标系）");

    const bool hfx = hasAny("从x", "from_x");
    const bool hfy = hasAny("从y", "from_y");
    if (hfx != hfy) return Bad(err, "从x 与 从y 要一起给");
    const bool hasFrom = hfx && hfy;

    std::string payload = "{\"op\":" + JStr(op) + ",\"space\":" + JStr(space) +
                          ",\"window\":" + JN((long long)WindowTok(a));
    if (hasXY) {
        const long long x = a.Num("x", 0);
        const long long y = a.Num("y", 0);
        payload += ",\"x\":" + JN(x) + ",\"y\":" + JN(y);
    }
    if (op == "move") {
        if (hasFrom) {
            payload += ",\"from_x\":" + JN(ArgAnyNum(a, "从x", "from_x", 0)) +
                       ",\"from_y\":" + JN(ArgAnyNum(a, "从y", "from_y", 0));
        }
        if (hasAny("时长", "duration_ms"))
            payload += ",\"duration_ms\":" + JN(ArgAnyNum(a, "时长", "duration_ms", 0));
    }
    if (op == "click") {
        std::string button = ArgAnyStr(a, "键鼠", "button", "left");
        std::string bLow;
        for (char c : button) bLow += (char)tolower((unsigned char)c);
        if (bLow == "right" || button == "右") button = "right";
        else button = "left";
        payload += ",\"button\":" + JStr(button);
    }
    payload += "}";

    std::string e;
    const bool ok = UiPost("ui.virtualMouse", [payload](std::string* o, std::string* er) -> int {
        std::vector<char> b(1u << 20, 0);
        const int code = g_fnVirtMouse(g_ctx, payload.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = msg.empty() ? (std::string("ui.virtualMouse: ") + HostErrText(code)) : msg;
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    if (out->empty()) *out = "{}";

    long long waitMs = 0;
    picojson::value res;
    if (picojson::parse(res, *out).empty() && res.is<picojson::object>()) {
        const auto& o = res.get<picojson::object>();
        auto it = o.find("ok");
        if (it != o.end() && it->second.is<bool>() && !it->second.get<bool>()) {
            std::string why;
            auto wi = o.find("说明");
            if (wi != o.end() && wi->second.is<std::string>()) why = wi->second.get<std::string>();
            if (why.empty()) why = "虚拟鼠标操作失败";
            return Bad(err, why);
        }
        auto wm = o.find("等待毫秒");
        if (wm != o.end() && wm->second.is<double>())
            waitMs = (long long)wm->second.get<double>();
    }

    const bool wait = ArgAnyFlag(a, "等待", "wait", true);
    if (wait && waitMs > 0) {
        const long long ms = std::min<long long>(waitMs, 5000);
        std::this_thread::sleep_for(std::chrono::milliseconds(ms + 35));
    }

    std::string note = "虚拟鼠标只是屏幕上的视觉指针/点击脉冲，不移动真实指针、不注入真实输入；"
                       "需要真实点击/输入请再调 window_input。截图与 GIF 录屏会自动带上它";
    if (wait && waitMs > 0)
        note += "；已等待动画完成 " + std::to_string(std::min<long long>(waitMs, 5000)) + "ms";
    if (out->empty() || out->back() != '}')
        return Ok(out, *out);
    out->pop_back();
    return Ok(out, *out + ",\"说明\":" + JStr(note) + "}");
}

/* plugin_windows / plugin_window_capture / plugin_window_input: 窗口型插件 (清单 类型=app)
   自建的顶层窗口 (2026-11-30)。Qt 宿主按窗口动态属性 xjsPluginId 认领, 与搜索窗/设置窗/商城窗
   分开: 令牌是窗口指针十六进制串加进程内递增序号, 只在本次进程内有效。capture 走宿主 UI 线程 QWidget::grab,
   不激活窗口、不抢前台; input 与 window_input 同一套事件语义, 坐标是插件窗口客户区逻辑像素。 */
static int OpPluginWindows(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginWins) return Bad(err, "这条要宿主的 pluginwindow.list 扩展 API, 当前宿主太旧");
    const bool vis = ArgAnyFlag(a, "仅可见", "visible", false);
    const std::string req = std::string("{\"visible\":") + (vis ? "true" : "false") + "}";
    std::string e;
    const bool ok = UiPost("pluginwindow.list", [req](std::string* o, std::string* er) -> int {
        std::vector<char> b(1u << 20, 0);
        const int code = g_fnPluginWins(g_ctx, req.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = msg.empty() ? (std::string("pluginwindow.list: ") + HostErrText(code)) : msg;
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    /* 宿主给 {"windows":[...]}。REST 的平行键是 窗口，MCP 递归折算后也会叫 windows；
       若把整个对象再包进 窗口，会变成 structuredContent.windows.windows。这里先取出数组，
       让 REST/MCP 都只保留一层 windows/窗口。 */
    std::string arr = "[]";
    picojson::value pv;
    if (picojson::parse(pv, *out).empty()) {
        if (pv.is<picojson::array>()) {
            arr = pv.serialize();
        } else if (pv.is<picojson::object>()) {
            const auto& obj = pv.get<picojson::object>();
            auto it = obj.find("windows");
            if (it != obj.end() && it->second.is<picojson::array>()) arr = it->second.serialize();
        }
    }
    return Ok(out, "{\"窗口\":" + arr +
                   ",\"说明\":\"窗口型插件自建的顶层窗口; token 喂 plugin_window_capture / plugin_window_input\"}");
}

static int OpPluginWindowOpen(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginWinOpen) return Bad(err, "这条要宿主的 pluginwindow.open 扩展 API, 当前宿主太旧");
    const std::string id = ArgAnyStr(a, "插件标识", "id", "");
    if (id.empty()) return Bad(err, "要给 插件标识 (先调 list_plugins 查已启用插件; 接口文档里的插件名只是占位示例, 不代表本机存在)");
    const std::string cmd = ArgAnyStr(a, "命令", "cmd", "");
    const std::string path = ArgAnyStr(a, "路径", "path", "");
    std::string e;
    const bool ok = UiPost("pluginwindow.open", [id, cmd, path](std::string* o, std::string* er) -> int {
        std::string req = "{\"插件标识\":" + JStr(id);
        if (!cmd.empty()) req += ",\"命令\":" + JStr(cmd);
        if (!path.empty()) req += ",\"路径\":" + JStr(path);
        req += "}";
        std::vector<char> b(1u << 16, 0);
        const int code = g_fnPluginWinOpen(g_ctx, 0, req.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = (msg.empty() ? (std::string("pluginwindow.open: ") + HostErrText(code)) : msg) +
                  "；插件是否存在/已启用先调 list_plugins 现查（文档里的插件名只是占位示例）";
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    if (out->find("\"ok\":false") != std::string::npos)
        *out = MergeObj(*out, R"js({"提示":"插件是否存在/已启用先调 list_plugins 现查; 接口文档里的插件名只是占位示例, 不代表本机存在"})js");
    return Ok(out, *out);
}

static int OpPluginWindowClose(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginWinClose) return Bad(err, "这条要宿主的 pluginwindow.close 扩展 API, 当前宿主太旧");
    const std::string tok = ArgAnyStr(a, "令牌", "token", "");
    if (tok.empty()) return Bad(err, "要给 令牌 (先调 plugin_windows 取)");
    std::string e;
    const bool ok = UiPost("pluginwindow.close", [tok](std::string* o, std::string* er) -> int {
        std::vector<char> b(1u << 16, 0);
        const int code = g_fnPluginWinClose(g_ctx, tok.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = msg.empty() ? (std::string("pluginwindow.close: ") + HostErrText(code)) : msg;
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, *out);
}

static int OpPluginWindowCapture(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginWinCap) return Bad(err, "这条要宿主的 pluginwindow.capture 扩展 API, 当前宿主太旧");
    const std::string tok = ArgAnyStr(a, "令牌", "token", "");
    if (tok.empty()) return Bad(err, "要给 令牌 (先调 plugin_windows 取)");
    const bool native = ArgAnyFlag(a, "原生", "native", false);
    std::string e;
    const bool ok = UiPost("pluginwindow.capture", [tok, native](std::string* o, std::string* er) -> int {
        int w = 0, h = 0;
        std::string png;
        const int rc = HostBufCall([&](char* b, int cap) -> int {
            return g_fnPluginWinCap(g_ctx, tok.c_str(), &w, &h, b, cap);
        }, &png);
        if (rc < 0 || png.empty()) {
            *er = std::string("pluginwindow.capture: ") + HostErrText(rc);
            return rc < 0 ? rc : (int)XJS_PLUGIN_ERR_STATE;
        }
        const std::string b64 = B64Encode(png.data(), png.size());
        if (native)
            *o = "{\"宽\":" + std::to_string(w) + ",\"高\":" + std::to_string(h) +
                 ",\"shot\":{\"base64\":" + JStr(b64) + "}}";
        else
            *o = "{\"宽\":" + std::to_string(w) + ",\"高\":" + std::to_string(h) +
                 ",\"png_base64\":" + JStr(b64) + "}";
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, *out);
}

static int OpPluginWindowInput(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnPluginWinInput) return Bad(err, "这条要宿主的 pluginwindow.input 扩展 API, 当前宿主太旧");
    const std::string tok = ArgAnyStr(a, "令牌", "token", "");
    if (tok.empty()) return Bad(err, "要给 令牌 (先调 plugin_windows 取)");
    std::string op = ArgAnyStr(a, "操作", "action", "");
    if (op == "点击") op = "click";
    else if (op == "移动") op = "move";
    else if (op == "滚轮" || op == "滚动") op = "wheel";
    else if (op == "输入" || op == "打字") op = "type";
    else if (op == "按键") op = "key";
    else if (op == "双击") op = "dblclick";
    else if (op == "拖入" || op == "拖放" || op == "文件") op = "drop";
    else if (op == "按下") op = "down";
    else if (op == "松开" || op == "抬起") op = "up";
    else if (op == "拖拽" || op == "拖动") op = "drag";
    if (op != "click" && op != "move" && op != "wheel" && op != "type" && op != "key" &&
        op != "dblclick" && op != "drop" && op != "down" && op != "up" && op != "drag")
        return Bad(err, "操作 只认 click|move|wheel|type|key|dblclick|drop|down|up|drag (点击/移动/滚轮/输入/按键/双击/拖入/按下/松开/拖拽)");

    const int x = (int)ArgAnyNum(a, "x", "左", -1);
    const int y = (int)ArgAnyNum(a, "y", "上", -1);
    const int x2 = (int)ArgAnyNum(a, "到x", "x2", -1);
    const int y2 = (int)ArgAnyNum(a, "到y", "y2", -1);
    const int steps = (int)ArgAnyNum(a, "步数", "steps", 12);
    const bool held = ArgAnyFlag(a, "按住", "held", false);
    const int delta = (int)ArgAnyNum(a, "增量", "delta", -120);
    const std::string text = ArgAnyStr(a, "文字", "text", "");
    const std::string textFallback = ArgAnyStr(a, "文本", "content", "");
    const std::string key = ArgAnyStr(a, "键", "key", "");
    const std::string mods = ArgAnyStr(a, "修饰", "mods", "");
    std::string inputSpace = ArgAnyStr(a, "space", "坐标", "client");
    if (inputSpace.empty() || inputSpace == "client" || inputSpace == "客户区")
        inputSpace = "client";
    else if (inputSpace == "capture" || inputSpace == "screenshot" ||
             inputSpace == "截图" || inputSpace == "物理")
        inputSpace = "capture";
    else
        return Bad(err, "space 只认 client|capture (客户区|截图)");
    const std::vector<std::string> files = ArgAnyIds(a, "文件", "files");
    std::string button = ArgAnyStr(a, "键鼠", "button", "left");
    if (button == "右" || button == "right") button = "right";
    else button = "left";
    const bool dbl = ArgAnyFlag(a, "双击", "double", false);

    if ((op == "click" || op == "move" || op == "wheel" || op == "dblclick" ||
         op == "down" || op == "up" || op == "drag") && (x < 0 || y < 0))
        return Bad(err, "click/move/wheel/dblclick/down/up/drag 要给 x 与 y (客户区逻辑像素)");
    if (op == "drag" && (x2 < 0 || y2 < 0))
        return Bad(err, "drag 要给 到x 与 到y (拖到的客户区逻辑像素)");
    if (op == "type" && text.empty() && textFallback.empty()) return Bad(err, "type 要给 文字");
    if (op == "key" && key.empty()) return Bad(err, "key 要给 键 (Return/Enter/Escape/Backspace/Tab/Space/Left/Right/Up/Down/F1–F12; 组合键如 Ctrl+C)");
    if (op == "drop" && files.empty()) return Bad(err, "drop 要给 文件 (路径数组)");

    std::string payload = "{\"token\":" + JStr(tok) + ",\"op\":" + JStr(op);
    if (inputSpace == "capture") payload += ",\"space\":\"capture\"";
    if (x >= 0) payload += ",\"x\":" + JN(x);
    if (y >= 0) payload += ",\"y\":" + JN(y);
    if (op == "drag") {
        payload += ",\"x2\":" + JN(x2) + ",\"y2\":" + JN(y2) + ",\"steps\":" + JN(steps);
    }
    if (op == "move" && held) payload += ",\"held\":true";
    if (op == "wheel") payload += ",\"delta\":" + JN(delta);
    if (op == "click" || op == "dblclick" || op == "down" || op == "up" || op == "drag") {
        payload += ",\"button\":" + JStr(button);
        if (dbl) payload += ",\"double\":true";
    }
    if (op == "type") payload += ",\"text\":" + JStr(textFallback.empty() ? text : textFallback);
    if (op == "drop") payload += ",\"files\":" + StrArray(files);
    if (op == "key") {
        payload += ",\"key\":" + JStr(key);
        if (!mods.empty()) payload += ",\"mods\":" + JStr(mods);
    }
    payload += "}";

    std::string e;
    const bool ok = UiPost("pluginwindow.input", [payload](std::string* o, std::string* er) -> int {
        std::vector<char> b(1u << 20, 0);
        const int code = g_fnPluginWinInput(g_ctx, payload.c_str(), b.data(), (int)b.size());
        if (code < 0) {
            const std::string msg(b.data());
            *er = msg.empty() ? (std::string("pluginwindow.input: ") + HostErrText(code)) : msg;
            return code;
        }
        if (o) o->assign(b.data(), code > 0 ? (size_t)code : 0);
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    if (out->empty()) *out = "{}";
    if (!out->empty() && out->back() == '}') out->pop_back();
    return Ok(out, *out + ",\"说明\":\"已向插件窗口注入; 不移动真实指针/不抢前台; 用 plugin_window_capture 看结果\"}");
}

static int OpSortView(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    const std::string view = ArgAnyStr(a, "视图", "view", "");
    const std::string sort = ArgAnyStr(a, "排序", "sort", "");
    const std::string order = ArgAnyStr(a, "方向", "order", "");
    if (view.empty() && sort.empty()) return Bad(err, "要给 视图 (dense|list|details|medium|large) 或 排序 (列名)");
    if (!order.empty() && order != "asc" && order != "desc" && order != "升" && order != "降")
        return Bad(err, "方向 只认 asc|desc|升|降 (缺省 desc)");
    /* 排序列先验再动: url.run 那条路会把未校验的列名写进本窗档案默认排序, 引擎对未知名只是
       不排 —— 回包却宣称成功 (2026-11-09 实测 sort=xxx 回 ok:true)。合法值现问引擎, 不抄死表。 */
    if (!sort.empty()) {
        std::lock_guard<std::recursive_mutex> lk(g_resMx);
        std::string qe;
        if (!EnsurePrivateResult(&qe)) return Busy(err, qe);
        const std::string sorts = EngJsonOr(xjs_result_GetAllSortFieldArray(g_res), "[]");
        picojson::value sv;
        bool found = false;
        if (picojson::parse(sv, sorts).empty() && sv.is<picojson::array>())
            for (const auto& e : sv.get<picojson::array>())
                if (e.is<std::string>() && e.get<std::string>() == sort) { found = true; break; }
        if (!found)
            return Bad(err, "排序列不存在: " + sort + " (合法值现取 list_fields 的 可排序列, 如 文件名/文件大小/修改时间; 不收 SQL 英文列名)");
    }
    std::string e;
    if (!view.empty()) {
        if (!g_fnSetSet) return Bad(err, "视图切换要宿主的 settings.set");
        const std::string body = "{\"视图\":\"" + view + "\"}";
        const bool ok = UiPost("settings.set 视图", [tok, body](std::string*, std::string* er) -> int {
            const int code = g_fnSetSet(g_ctx, (XjsWindowToken)tok, body.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("视图切换失败: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
    }
    if (!sort.empty()) {
        /* 表头点击排序 = 同一条实现 (排序态在结果对象上, 不落配置文件) */
        if (!g_fnUrlRun) return Bad(err, "排序要宿主的 url.run 扩展 API, 当前宿主太旧");
        const std::string url = "snailsearch://search?sort=" + sort + "&order=" +
                                (order == "升" || order == "asc" ? "asc" : "desc") + "&force=all";
        const bool ok = UiPost("url.run sort", [tok, url](std::string*, std::string* er) -> int {
            char b[512] = {};
            const int code = g_fnUrlRun(g_ctx, (XjsWindowToken)tok, url.c_str(), b, sizeof(b));
            if (code != XJS_PLUGIN_OK) { *er = b[0] ? std::string(b) : (std::string("排序失败: ") + HostErrText(code)); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
    }
    return Ok(out, "{\"ok\":true,\"视图\":" + JStr(view) + ",\"排序\":" + JStr(sort) + ",\"方向\":" + JStr(order) +
                   ",\"可排序列\":\"名字看 list_fields 的 可排序列\"}");
}

static int OpClipText(const Args& a, std::string* out, std::string* err)
{
    const std::string text = ArgAnyStr(a, "文本", "text", "");
    if (!g_host || !g_host->ClipboardSetText) return Bad(err, "宿主没有剪贴板写入口");
    std::string e;
    const bool ok = UiPost("clipboard.set", [text](std::string*, std::string* er) -> int {
        const int code = g_host->ClipboardSetText(g_ctx, text.c_str());
        if (code != XJS_PLUGIN_OK) { *er = std::string("剪贴板写入失败: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"字节\":" + JN((long long)text.size()) + ",\"说明\":\"覆盖了用户剪贴板上的东西\"}");
}

static int OpClipFiles(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnClipFiles) return Bad(err, "这条要宿主的 clipboard.files 扩展 API, 当前宿主太旧");
    const XjsWindowToken tok = WindowTok(a);
    const std::string w = ArgAnyStr(a, "操作", "action", "复制");
    const int cut = (w == "剪切" || w == "cut") ? 1 : 0;
    /* 给了对象就先把选中集摆好 (与用户"选中再按 Ctrl+C"完全同序), 没给就沿用屏幕上现成的选中集 */
    const std::vector<std::string> idsS = ArgAnyIds(a, "文件ID", "ids");
    const std::vector<std::string> paths = ArgAnyIds(a, "路径", "paths");
    if (!idsS.empty() || !paths.empty()) {
        Args sa;
        sa.o["操作"] = picojson::value(std::string("替换"));
        if (!idsS.empty()) sa.o["文件ID"] = picojson::value(a.Json("文件ID", "ids"));
        if (!paths.empty()) sa.o["路径"] = picojson::value(a.Json("路径", "paths"));
        sa.o["滚动"] = picojson::value(std::string("false"));
        std::string s2, e2;
        if (OpSelect(sa, &s2, &e2) >= 400) return Bad(err, "选中失败: " + e2);
    }
    std::string res, e;
    const bool ok = UiPost("clipboard.files", [tok, cut](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) { return g_fnClipFiles(g_ctx, (XjsWindowToken)tok, cut, b, c); }, o);
        if (code < 0) { *er = std::string("clipboard.files: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &res, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, MergeObj(res.empty() ? "{}" : res,
                            "{\"说明\":\"CF_HDROP 上剪贴板 = 用户按 Ctrl+C/Ctrl+X; 粘贴进资源管理器即复制/移动, 目标目录归用户\"}"));
}

/* 没给路径时取某窗当前选中集的路径 (与用户右键那一下作用的对象一致) */
static bool SelectedPaths(XjsWindowToken tok, std::vector<std::string>* paths, std::string* err)
{
    if (!g_engine || !g_fnWinSel) return false;
    std::string sel, e;
    if (!UiWinSelectionJson(tok, 20000, &sel, &e)) { if (err) *err = e; return false; }
    picojson::value v;
    if (picojson::parse(v, sel).empty() && v.is<picojson::object>()) {
        auto it = v.get<picojson::object>().find("文件ID");
        if (it != v.get<picojson::object>().end() && it->second.is<picojson::array>()) {
            for (auto& ev : it->second.get<picojson::array>()) {
                if (!ev.is<double>()) continue;
                const int fid = (int)ev.get<double>();
                const std::string p = EngStr(xjs_db_GetPath(g_engine, fid));
                if (!p.empty()) paths->push_back(p);
            }
        }
    }
    return !paths->empty();
}

/* 询问框里摆给用户看的路径清单: 大批量只列前几条 + 总数 (框不该被一千行撑爆, 但条数必须如实) */
static std::string PathsForConfirm(const std::vector<std::string>& ps)
{
    const size_t show = ps.size() > 12 ? 12 : ps.size();
    std::string s;
    for (size_t i = 0; i < show; i++) { if (i) s += "\n"; s += ps[i]; }
    if (ps.size() > show) s += "\n… 另有 " + std::to_string(ps.size() - show) + " 条";
    return s + "\n(共 " + std::to_string(ps.size()) + " 条)";
}

static int OpFileOp(const Args& a, std::string* out, std::string* err)
{
    if (!g_host) return Bad(err, "宿主函数表不可用");
    const std::string w = ArgAnyStr(a, "操作", "action", "");
    const bool isMkdir = (w == "mkdir" || w == "建目录");
    const bool isDel   = (w == "delete" || w == "删除");
    const bool isRen   = (w == "rename" || w == "改名");
    const bool isMove  = (w == "move" || w == "移动");
    const bool isCopy  = (w == "copy" || w == "复制");
    if (!isMkdir && !isDel && !isRen && !isMove && !isCopy)
        return Bad(err, "操作 只认 delete|rename|move|copy|mkdir");
    std::vector<std::string> ps = ArgAnyIds(a, "路径", "paths");
    for (auto& s : ArgAnyIds(a, "文件ID", "ids")) {
        const std::string p = EngStr(xjs_db_GetPath(g_engine, atoi(s.c_str())));
        if (!p.empty()) ps.push_back(p);
    }
    std::string dest = ArgAnyStr(a, "目标", "dest", "");
    /* 询问框里摆的路径必须与真交给宿主的那条一字不差: 源与目标都先归一 */
    if (!dest.empty()) {
        const std::wstring d = NormalizePath(Utf8ToW(dest));
        if (!d.empty()) dest = W2Utf8(d);
    }
    const XjsWindowToken tok = WindowTok(a);
    if (isMkdir) {
        const std::wstring dp = Utf8ToW(dest);
        if (dp.empty()) return Bad(err, "要给 目标 (要建的目录完整路径)");
        if (!PathInScope(dp, err)) return 403;
        const int c = ConfirmDanger(tok, "外部请求新建目录",
                                    "有程序通过 MCP 服务请求新建这个目录:\n\n" + dest +
                                        "\n\n确认这是你要的再点「执行」。", err);
        if (c != 200) return c;
        const BOOL made = CreateDirectoryW(dp.c_str(), nullptr);
        return Ok(out, "{\"ok\":" + JB(made != FALSE) + ",\"建目录\":" + JStr(dest) +
                       ",\"说明\":\"已存在 = 假 (不是错误, 目录本来就在)\"}");
    }
    if (ps.empty()) {
        std::string se;
        if (!SelectedPaths(tok, &ps, &se))
            return Bad(err, "要给 路径 或 文件ID (没给就用当前窗选中集, 现在它是空的)" + (se.empty() ? std::string() : (": " + se)));
    }
    /* 白名单与询问框都用归一后的真实路径: 原始串里的 ".." 与相对段不能拿去比前缀 */
    for (auto& p : ps) {
        const std::wstring full = NormalizePath(Utf8ToW(p));
        if (!full.empty()) p = W2Utf8(full);
        if (!PathInScope(Utf8ToW(p), err)) return 403;
    }
    if (!dest.empty() && !PathInScope(Utf8ToW(dest), err)) return 403;
    /* 先验完"这条动作在这台宿主上到底做不做得成"再问用户 —— 让人点了头才发现缺参数/缺宿主口最难堪 */
    if (isDel && !g_host->DeleteToRecycle) return Bad(err, "宿主没有回收站删除口");
    if (isRen) {
        if (!g_host->RenameTo) return Bad(err, "宿主没有改名口");
        if (ps.size() != 1) return Bad(err, "改名一次只能一条 (多条请逐条, 或自己拼批处理)");
        if (dest.empty()) return Bad(err, "改名要给 目标 (新完整路径)");
    }
    if (isMove || isCopy) {
        if (!g_host->MoveCopyJson) return Bad(err, "宿主没有移动/复制口");
        if (dest.empty()) return Bad(err, "要给 目标 (目标目录)");
    }
    const std::string actText = isDel ? "删除到回收站" : isRen ? "改名" : isMove ? "移动" : "复制";
    std::string desc = "有程序通过 MCP 服务请求" + actText + "这些文件:\n\n" + PathsForConfirm(ps);
    if (!dest.empty()) desc += "\n\n目标: " + dest;
    desc += isDel ? "\n\n删除后它们会从原位置消失 (进回收站可恢复)。确认这是你要的再点「执行」。"
                  : "\n\n确认这是你要的再点「执行」。";
    const int c = ConfirmDanger(tok, "外部请求" + actText + "文件", desc, err);
    if (c != 200) return c;
    const std::string pj = PathsJson(ps);
    std::string res, e;
    if (isDel) {
        const bool ok = UiPost("DeleteToRecycle", [pj](std::string* o, std::string* er) -> int {
            const int code = HostCallOnce([&](char* b, int c) { return g_host->DeleteToRecycle(g_ctx, pj.c_str(), b, c); }, o);
            if (code < 0) { *er = std::string("删除失败: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &res, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"操作\":\"删除到回收站\",\"条数\":" + JN((long long)ps.size()) +
                       ",\"回执\":" + (res.empty() ? std::string("{}") : res) +
                       ",\"说明\":\"进回收站可恢复; 大批量请自己分批 (每条路径都会真的从原位置消失)\"}");
    }
    if (isRen) {
        const bool ok = UiPost("RenameTo", [pj, ps, dest](std::string* o, std::string* er) -> int {
            (void)pj;
            const int code = HostCallOnce([&](char* b, int c) { return g_host->RenameTo(g_ctx, ps[0].c_str(), dest.c_str(), b, c); }, o);
            if (code < 0) { *er = std::string("改名失败: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &res, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"操作\":\"改名\",\"从\":" + JStr(ps[0]) + ",\"到\":" + JStr(dest) +
                       ",\"回执\":" + (res.empty() ? std::string("{}") : res) +
                       ",\"下一步\":\"window_command 操作=refresh 让列表跟上新名字 (目标已存在 = 不覆盖, 直接拒)\"}");
    }
    if (isMove || isCopy) {
        const int copy = isCopy ? 1 : 0;
        const bool ok = UiPost("MoveCopyJson", [pj, dest, copy](std::string* o, std::string* er) -> int {
            const int code = HostCallOnce([&](char* b, int c) { return g_host->MoveCopyJson(g_ctx, pj.c_str(), dest.c_str(), copy, b, c); }, o);
            if (code < 0) { *er = std::string("移动/复制失败: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &res, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"操作\":" + JStr(w) + ",\"条数\":" + JN((long long)ps.size()) +
                       ",\"目标\":" + JStr(dest) + ",\"回执\":" + (res.empty() ? std::string("{}") : res) + "}");
    }
    /* 五种动作在函数头已穷举校验; 走到这里 = 判定表与分支对不上, 宁可报错也不猜着动用户的文件 */
    return Bad(err, "内部: 动作判定与分支不一致 (操作 只认 delete|rename|move|copy|mkdir)");
}

static int OpToast(const Args& a, std::string* out, std::string* err)
{
    if (!g_host || !g_host->Toast) return Bad(err, "宿主没有 Toast 口");
    const XjsWindowToken tok = WindowTok(a);
    const std::string text = ArgAnyStr(a, "文字", "text", "");
    if (text.empty()) return Bad(err, "要给 文字");
    std::string t = ArgAnyStr(a, "类型", "type", "info");
    for (auto& c : t) c = (char)tolower((unsigned char)c);
    int type = XJS_PLUGIN_TOAST_INFO;
    if (t == "ok" || t == "success" || t == "成功") type = XJS_PLUGIN_TOAST_SUCCESS;
    else if (t == "warn" || t == "warning" || t == "警告") type = XJS_PLUGIN_TOAST_WARN;
    else if (t == "error" || t == "err" || t == "错误") type = XJS_PLUGIN_TOAST_ERROR;
    std::string e;
    const bool ok = UiPost("Toast", [tok, text, type](std::string*, std::string* er) -> int {
        const int code = g_host->Toast(g_ctx, (XjsWindowToken)tok, text.c_str(), type);
        if (code != XJS_PLUGIN_OK) { *er = std::string("Toast: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"类型\":" + JStr(t) + ",\"说明\":\"宿主右下角自绘那一条, 不抢焦点\"}");
}

static int OpSidebar(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnSidebarSet) return Bad(err, "这条要宿主的 sidebar.set 扩展 API, 当前宿主太旧");
    std::string groups = a.Json("分组", "");   /* 缺省空串: 没给 = 推 [] 清空 (第二参不是别名键) */
    if (groups.empty()) groups = "[]";
    std::string e;
    const bool ok = UiPost("sidebar.set", [groups](std::string*, std::string* er) -> int {
        const int code = g_fnSidebarSet(g_ctx, groups.c_str());
        if (code != XJS_PLUGIN_OK) { *er = std::string("sidebar.set: ") + HostErrText(code) + " (语法错/形状不对 = 整批拒绝, 不落半套: 条目须是对象, 项 里每项要有非空 标题)"; return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"说明\":\"全量替换本插件的侧栏分组; 推 [] = 清空; 点击项回到本插件 OnCommand(标识)\"}");
}

static int OpPluginMsg(const Args& a, std::string* out, std::string* err)
{
    const std::string to = ArgAnyStr(a, "目标", "to", "");
    const std::string payload = a.Json("载荷", "");   /* 缺省空串: 没给载荷要报"要给 载荷", 不能拿字面量广播出去 */
    std::string e;
    if (!to.empty()) {
        if (!g_fnMsgSend) return Bad(err, "msg.send 需要更新的宿主");
        if (payload.empty()) return Bad(err, "给 目标 就要给 载荷");
        std::string reply;
        const bool ok = UiPost("msg.send", [to, payload](std::string* o, std::string* er) -> int {
            const int code = HostCallOnce([&](char* b, int c) { return g_fnMsgSend(g_ctx, to.c_str(), payload.c_str(), b, c); }, o);
            if (code < 0) { *er = std::string("msg.send: ") + HostErrText(code) + " (对方未启用/未加载/没导出收信口; 先调 list_plugins 查 标识/启用/已加载)"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI | OP_MODAL), &reply, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"回复\":" + (reply.empty() ? std::string("null") : reply) + "}");
    }
    if (!g_fnMsgBroadcast) return Bad(err, "msg.broadcast 需要更新的宿主");
    if (payload.empty()) return Bad(err, "要给 载荷");
    const bool ok = UiPost("msg.broadcast", [payload](std::string*, std::string* er) -> int {
        const int code = g_fnMsgBroadcast(g_ctx, payload.c_str());
        if (code != XJS_PLUGIN_OK) { *er = std::string("msg.broadcast: ") + HostErrText(code); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI | OP_MODAL), out, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"说明\":\"广播不收集回复, 也不达自己\"}");
}

/* ==================== 插件数据集桥 (dataset/1) ====================
 * 通用桥: 任何插件只要在 OnPluginMessage 实现 核心/xjs_dataset_api.h 的 dataset/1 协议
 * (list/query), 就能被 MCP 客户端 / AI 插件通过这两个工具发现与查询, 无需改 mcp-service。
 * 当前首个提供者: disk-activity (总览/实时榜/关联账本/异常提醒/时间序列共 9 个数据集)。
 * 只读, 不加 OP_OPS / OP_DANGER 闸门; 底层走宿主 msg.send (UI 线程同步)。 */
static std::string DsJsonArg(const Args& a, const char* key)
{
    return JStr(a.Str(key, ""));
}

static int DsCallPlugin(const std::string& target, const std::string& payload,
                        std::string* out, std::string* err)
{
    if (!g_fnMsgSend) return Bad(err, "数据集查询需要宿主的 msg.send 插件消息桥, 当前宿主太旧");
    std::string reply, e;
    const bool ok = UiPost("dataset/1", [target, payload](std::string* o, std::string* er) -> int {
        const int code = HostCallOnce([&](char* b, int c) {
            return g_fnMsgSend(g_ctx, target.c_str(), payload.c_str(), b, c);
        }, o);
        if (code < 0) {
            *er = "插件「" + target + "」没有返回数据集: " + HostErrText(code) +
                  " (需插件已启用/已加载并实现 dataset/1 接口; 先调 list_plugins 查状态与标识)";
            return code;
        }
        return 0;
    }, UiTimeoutFor(OP_UI | OP_MODAL), &reply, &e);
    if (!ok) return Busy(err, e);
    if (reply.empty()) return Bad(err, "插件「" + target + "」返回空回复 (可能未实现 dataset/1 协议, 或消息被忽略)");
    picojson::value v;
    const std::string pe = picojson::parse(v, reply);
    if (!pe.empty() || !v.is<picojson::object>())
        return Bad(err, "插件「" + target + "」数据集回复不是合法 JSON 对象: " + (pe.empty() ? reply.substr(0, 160) : pe));
    const picojson::object& o = v.get<picojson::object>();
    auto okIt = o.find("ok");
    if (okIt != o.end() && okIt->second.is<bool>() && !okIt->second.get<bool>()) {
        std::string code = "error";
        std::string msg = "插件「" + target + "」数据集请求失败";
        auto eIt = o.find("error");
        if (eIt != o.end() && eIt->second.is<picojson::object>()) {
            const picojson::object& eo = eIt->second.get<picojson::object>();
            auto cIt = eo.find("code");
            if (cIt != eo.end() && cIt->second.is<std::string>()) code = cIt->second.get<std::string>();
            auto mIt = eo.find("message");
            if (mIt != eo.end() && mIt->second.is<std::string>()) msg = mIt->second.get<std::string>();
        }
        *err = msg + " [" + code + "]";
        return (code == "unknown_dataset" || code == "unknown_plugin") ? 404 : 400;
    }
    *out = reply;
    return 200;
}

static int OpDatasetList(const Args& a, std::string* out, std::string* err)
{
    const std::string target = ArgAnyStr(a, "插件", "plugin", XJS_DATASET_DEFAULT_PLUGIN);
    if (target.empty()) return Bad(err, "插件 不能为空");
    const std::string only = ArgAnyStr(a, "数据集", "dataset", "");
    std::string payload = "{\"api\":" + JStr(XJS_DATASET_API_VERSION) +
                          ",\"action\":\"list\",\"plugin\":" + JStr(target);
    if (!only.empty()) payload += ",\"dataset\":" + JStr(only);
    payload += "}";
    return DsCallPlugin(target, payload, out, err);
}

static int OpDatasetQuery(const Args& a, std::string* out, std::string* err)
{
    const std::string target = ArgAnyStr(a, "插件", "plugin", XJS_DATASET_DEFAULT_PLUGIN);
    if (target.empty()) return Bad(err, "插件 不能为空");
    const std::string ds = ArgAnyStr(a, "数据集", "dataset", "");
    if (ds.empty()) return Bad(err, "要给 数据集 (如 processes / process_files / file_processes / alerts; 先调 list_datasets 看全部)");
    std::string p = "{\"api\":" + JStr(XJS_DATASET_API_VERSION) +
                    ",\"action\":\"query\",\"plugin\":" + JStr(target) + ",\"dataset\":" + JStr(ds);
    if (a.Has("条数")) p += ",\"limit\":" + JN(a.Num("条数", 0));
    if (a.Has("偏移")) p += ",\"offset\":" + JN(a.Num("偏移", 0));
    if (a.Has("范围秒")) p += ",\"range\":" + JN(a.Num("范围秒", 0));
    if (a.Has("步长")) p += ",\"step\":" + JN(a.Num("步长", 0));
    if (a.Has("进程号")) p += ",\"pid\":" + JN(a.Num("进程号", 0));
    if (a.Has("种类")) p += ",\"kind\":" + JN(a.Num("种类", 0));
    if (a.Has("起始时间")) p += ",\"since\":" + JN(a.Num("起始时间", 0));
    if (a.Has("结束时间")) p += ",\"until\":" + JN(a.Num("结束时间", 0));
    if (a.Has("筛选")) p += ",\"filter\":" + DsJsonArg(a, "筛选");
    if (a.Has("进程")) p += ",\"process\":" + DsJsonArg(a, "进程");
    if (a.Has("路径")) p += ",\"path\":" + DsJsonArg(a, "路径");
    if (a.Has("范围")) p += ",\"scope\":" + DsJsonArg(a, "范围");
    if (a.Has("排序")) p += ",\"sort\":" + DsJsonArg(a, "排序");
    if (a.Has("方向")) p += ",\"order\":" + DsJsonArg(a, "方向");
    p += "}";
    return DsCallPlugin(target, p, out, err);
}

static int OpModesManage(const Args& a, std::string* out, std::string* err)
{
    const XjsWindowToken tok = WindowTok(a);
    const std::string w = ArgAnyStr(a, "操作", "action", "");
    std::string e;
    if (w == "apply" || w == "执行") {
        if (!g_fnModesApply) return Bad(err, "modes.apply 需要更新的宿主");
        const std::string id = ArgAnyStr(a, "标识", "mode", "");
        const std::string input = ArgAnyStr(a, "输入", "input", "");
        if (id.empty()) return Bad(err, "执行模式要给 标识 (看 list_modes)");
        const bool ok = UiPost("modes.apply", [tok, id, input](std::string*, std::string* er) -> int {
            const int code = g_fnModesApply(g_ctx, (XjsWindowToken)tok, id.c_str(), input.empty() ? nullptr : input.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("modes.apply: ") + HostErrText(code); return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true,\"标识\":" + JStr(id) + "}");
    }
    if (w == "add" || w == "添加") {
        if (!g_fnModesAdd) return Bad(err, "modes.add 需要更新的宿主 (还要清单声明 searchModes 能力)");
        std::string def = a.Json("定义", "");   /* 缺省空串: 没给 定义 时走下面的 名称/类型/模板 组装 (第二参不是别名键) */
        if (def.empty()) {
            const std::string nm = ArgAnyStr(a, "名称", "name", "");
            const std::string tp = ArgAnyStr(a, "类型", "type", "wildcard");
            const std::string tpl = ArgAnyStr(a, "模板", "template", "");
            if (nm.empty() || tpl.empty()) return Bad(err, "加模式要给 名称 与 模板 (或直接给 定义 JSON)");
            def = "{\"名称\":" + JStr(nm) + ",\"类型\":" + JStr(tp) + ",\"模板\":" + JStr(tpl) + "}";
        }
        std::string idOut;
        const bool ok = UiPost("modes.add", [tok, def](std::string* o, std::string* er) -> int {
            const int code = HostCallOnce([&](char* b, int c) { return g_fnModesAdd(g_ctx, (XjsWindowToken)tok, def.c_str(), b, c); }, o);
            if (code < 0) { *er = std::string("modes.add: ") + HostErrText(code) + " (类型只认 wildcard|regex|sql|lua; 会话级不写配置文件)"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), &idOut, &e);
        if (!ok) return Busy(err, e);
        /* 宿主回的是对象 {"标识":"p:<插件id>:<序>"} —— 拆出字符串再包一层;
           直接拼会得到 "标识":{"标识":…} 双层嵌套, 调用方拿到的不是字符串没法回传 remove */
        std::string idStr = idOut;
        picojson::value iv;
        if (!idOut.empty() && picojson::parse(iv, idOut).empty() && iv.is<picojson::object>()) {
            auto ii = iv.get<picojson::object>().find("标识");
            if (ii != iv.get<picojson::object>().end() && ii->second.is<std::string>())
                idStr = JStr(ii->second.get<std::string>());
        }
        return Ok(out, "{\"ok\":true,\"标识\":" + (idStr.empty() ? std::string("null") : idStr) + "}");
    }
    if (w == "remove" || w == "删除") {
        if (!g_fnModesRemove) return Bad(err, "modes.remove 需要更新的宿主");
        const std::string id = ArgAnyStr(a, "标识", "mode", "");
        if (id.empty()) return Bad(err, "删除模式要给 标识");
        const bool ok = UiPost("modes.remove", [id](std::string*, std::string* er) -> int {
            const int code = g_fnModesRemove(g_ctx, id.c_str());
            if (code != XJS_PLUGIN_OK) { *er = std::string("modes.remove: ") + HostErrText(code) + " (只能删本插件自己 add 的运行时模式)"; return code; }
            return 0;
        }, UiTimeoutFor(OP_UI), out, &e);
        if (!ok) return Busy(err, e);
        return Ok(out, "{\"ok\":true}");
    }
    return Bad(err, "操作 只认 add|remove|apply");
}

static int OpUrl(const Args& a, std::string* out, std::string* err)
{
    if (!g_fnUrlRun) return Bad(err, "这条要宿主的 url.run 扩展 API, 当前宿主太旧");
    const XjsWindowToken tok = WindowTok(a);
    std::string url = ArgAnyStr(a, "命令", "url", "");
    if (url.empty()) return Bad(err, "要给 命令 (形如 snailsearch://search?q=…)");
    if (url.compare(0, 13, "snailsearch:/") != 0) url = "snailsearch://" + url;
    std::string note, e;
    const bool ok = UiPost("url.run", [tok, url](std::string* o, std::string* er) -> int {
        char b[1024] = {};
        const int code = g_fnUrlRun(g_ctx, (XjsWindowToken)tok, url.c_str(), b, sizeof(b));
        if (b[0]) *o = b;                                    /* 回执/拒绝原因 (force 含未知项 这类) */
        if (code != XJS_PLUGIN_OK) { *er = b[0] ? std::string(b) : (std::string("url.run: ") + HostErrText(code)); return code; }
        return 0;
    }, UiTimeoutFor(OP_UI), &note, &e);
    if (!ok) return Busy(err, e);
    return Ok(out, "{\"ok\":true,\"命令\":" + JStr(url) + ",\"回执\":" + JStr(note) +
                   ",\"说明\":\"配置类参数要自己写 force=… 才对已存在的窗生效; hotkey/addmode/delmode/run 一律拒\"}");
}

static int OpAlias(const Args& a, std::string* out, std::string* err)
{
    if (!g_engine) return Busy(err, "引擎句柄不可用");
    int fid = (int)ArgAnyNum(a, "文件ID", "id", -1);
    const std::string path = ArgAnyStr(a, "路径", "path", "");
    if (fid < 0 && !path.empty()) fid = LookupIndexedPath(path);
    if (fid < 0) return Bad(err, "要给 文件ID 或 路径");
    const std::string alias = ArgAnyStr(a, "别名", "alias", "");
    const BOOL ok = xjs_db_SetAlias(g_engine, fid, alias.empty() ? nullptr : alias.c_str());
    if (!ok) return Busy(err, "写别名失败: " + EngineLastMsg());
    return Ok(out, "{\"ok\":true,\"文件ID\":" + JN(fid) + ",\"别名\":" + (alias.empty() ? std::string("null") : JStr(alias)) +
                   ",\"说明\":\"空 别名 = 删掉这条; 要按别名搜得到还得开「别名」字段 (看 list_fields)\"}");
}

/* ==================== 操作表 ====================
 * 加一个操作 = 在这里加一行 + 写一个 handler。REST 端点、GET /api 目录、MCP 工具清单、
 * 「参数拼错」校验 (schema.properties 的键就是白名单) 全部由这一行自动长出来, 没有第二份清单。
 * 参数键恒中文, 英文别名成对写 (两个都收: 脚本里英文好写, 界面话术中文好读)。
 * 对外主键是英文 (MCP 的 inputSchema 由 CanonEnKey 现场折算), 中文键仍是合法别名 —— 见 NormalizeKeys。
 * group = 分组标题: 工具不合并 (合并就是破坏性改名), 靠它在 tools/list 的 _meta 里归类。 */
/* ---- 返回结构 (MCP outputSchema) ----
 * 键名一律是**英文回包键** (MCP 边界把中文键折算过, 见 api_mcp.cpp 的 McpEnglishKeys)。
 * 只给高频工具写真结构: 其余工具宁可不声明, 也不挂一张空壳 schema 让客户端以为能校验。
 * additionalProperties=true: 引擎/宿主后来多给的字段不算违约; nullable 的字段 (如聚合态 total)
 * 不写死 type, 免得客户端把合法的 null 判成 InvalidResult。 */
static const char kOutStats[] = R"js({"type":"object","additionalProperties":true,"properties":{
"total_files":{"type":"integer"},"total_files_including_dirs":{"type":"integer"},
"memory":{"type":"string"},"memory_bytes":{"type":"integer"},"engine_state":{"type":"integer"},
"state_name":{"type":"string"},"idle":{"type":"boolean"},"loading":{"type":"boolean"},"saving":{"type":"boolean"},
"scanning":{"type":"boolean"},"searching":{"type":"boolean"},"scan_progress":{"type":"number"},
"db_version":{"type":"integer"},"pending_sync":{"type":"integer"},"sync_running":{"type":"boolean"},
"sync_monitored_drives":{"type":"array"},"drive_watch":{"type":"boolean"},"pending_icons":{"type":"integer"},
"enabled_fields":{"type":"array"},"drives":{"type":"array"},"excluded_dirs":{"type":"array"},
"engine_version":{"type":"string"},"perf_load_save":{"type":"string"},"perf_scan":{"type":"string"},"perf_sync":{"type":"string"},
"gates":{"type":"object"},"usage":{"type":"string"}}})js";

static const char kOutSearch[] = R"js({"type":"object","additionalProperties":true,"properties":{
"total":{"description":"命中总数; SQL 聚合时为 null"},"elapsed":{"type":"integer"},
"count":{"type":"integer"},"offset":{"type":"integer"},"type":{"type":"string"},
"skipped_invalid_ids":{"type":"integer"},"disabled_fields":{"type":"array"},"unknown_fields":{"type":"array"},
"has_more":{"type":"boolean"},"items":{"type":"array","items":{"type":"object"}},
"table":{"type":["object","null"],"description":"sql/multi 的表格数据; 类型不适用或本次没有表格数据时为 null (绝不回全零空壳)"},"data_in":{"type":"string","enum":["table","items"],"description":"本批数据在哪: table=数据只在 table 且 items 为空; items=逐条目在 items"},"result_shape":{"type":"string"},
"group_count":{"type":"integer"},"aggregate_rows":{"type":"integer"},"note":{"type":"string"},
"limit_clamped":{"type":"object"}}})js";

static const char kOutWindows[] = R"js({"type":"object","additionalProperties":true,"properties":{
"windows":{"type":"array","items":{"type":"object","additionalProperties":true,"properties":{
"token":{"type":"number"},"name":{"type":"string"},"is_main":{"type":"boolean"},"type":{"type":"string"}}}},
"note":{"type":"string"}}})js";

static const char kOutPluginWindows[] = R"js({"type":"object","additionalProperties":true,"properties":{
"windows":{"type":"array","items":{"type":"object","additionalProperties":true,"properties":{
"token":{"type":"string"},"plugin":{"type":"string"},"title":{"type":"string"},
"visible":{"type":"boolean"},"minimized":{"type":"boolean"},"maximized":{"type":"boolean"},
"topmost":{"type":"boolean"},"x":{"type":"integer"},"y":{"type":"integer"},
"w":{"type":"integer"},"h":{"type":"integer"}}}},
"note":{"type":"string"}}})js";

static const char kOutPluginWindowOpen[] = R"js({"type":"object","additionalProperties":true,"properties":{
"ok":{"type":"boolean"},"token":{"type":"string"},"command":{"type":"string"},
"id":{"type":"string"},"window_open":{"type":"boolean"}}})js";

static const char kOutPluginWindowClose[] = R"js({"type":"object","additionalProperties":true,"properties":{
"ok":{"type":"boolean"},"plugin":{"type":"string"},"token":{"type":"string"}}})js";

static const char kOutPluginWindowCapture[] = R"js({"type":"object","additionalProperties":true,"properties":{
"width":{"type":"integer"},"height":{"type":"integer"},"png_base64":{"type":"string"}}})js";

static const char kOutPluginWindowInput[] = R"js({"type":"object","additionalProperties":true,"properties":{
"ok":{"type":"boolean"},"op":{"type":"string"},"note":{"type":"string"}}})js";

static const char kOutSettings[] = R"js({"type":"object","additionalProperties":true,"properties":{
"window_settings":{"type":"object"},"global_settings":{"type":"object"},"gates":{"type":"object"}}})js";

static const char kOutExit[] = R"js({"type":"object","properties":{
"ok":{"type":"boolean"},"force":{"type":"boolean"},"delay_ms":{"type":"number"},"note":{"type":"string"}}})js";

/* 退出进程。请求线程先回包, 600ms 后才真走 —— 不然 HTTP/MCP 响应来不及发出去。
   force=true: TerminateProcess 自杀, 不走 aboutToQuit, 数据库不落盘 (开发要"干净进程")。
   force=false: 与托盘「退出程序」同一条 (宿主 app.quit: 置退出标志 + 停事件循环),
                aboutToQuit 里 SaveOnExit 正常保存。 */
static int OpExit(const Args& a, std::string* out, std::string* /*err*/) {
    const bool force = ArgAnyFlag(a, "强制", "force", true);
    const char* note = force ? "600ms 后强制结束进程；不会保存数据库"
                             : "600ms 后正常退出；会保存数据库再关引擎";
    std::thread([force]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        if (force) {
#ifdef _WIN32
            ::TerminateProcess(::GetCurrentProcess(), 0);
#else
            ::_Exit(0);
#endif
            return;
        }
        std::string o, e;
        UiPost("app.quit", [](std::string* po, std::string* pe) -> int {
            if (!g_fnAppQuit) { *pe = "宿主没有 app.quit (版本太旧)"; return -1; }
            const int rc = g_fnAppQuit(g_ctx);
            if (rc != 0) { *pe = "宿主拒绝退出, 错误码 " + std::to_string(rc); return rc; }
            *po = "{\"ok\":true}";
            return 0;
        }, 1500, &o, &e);
        (void)o;
        (void)e;
    }).detach();
    *out = std::string("{\"ok\":true,\"force\":") + (force ? "true" : "false") +
           ",\"delay_ms\":600,\"note\":\"" + note + "\"}";
    return 200;
}

/* 宿主回包的 JSON 带 ok:false 时把 error 提出来, 让 MCP 这边如实报错 */
static bool HostJsonOk(const std::string& j, std::string* err) {
    picojson::value v;
    if (!picojson::parse(v, j).empty() || !v.is<picojson::object>()) return true;
    const auto& o = v.get<picojson::object>();
    auto it = o.find("ok");
    if (it == o.end() || !it->second.is<bool>() || it->second.get<bool>()) return true;
    auto e = o.find("error");
    *err = (e != o.end() && e->second.is<std::string>()) ? e->second.get<std::string>()
                                                         : "宿主拒绝执行";
    return false;
}

static int OpSaveDatabase(const Args&, std::string* out, std::string* err) {
    if (!g_fnSaveDb) { *err = "宿主没有 app.save_database (版本太旧)"; return 501; }
    char buf[8192] = {};
    const int rc = g_fnSaveDb(g_ctx, buf, sizeof(buf));
    if (rc < 0) { *err = "宿主保存调用失败, 错误码 " + std::to_string(rc); return 500; }
    *out = buf;
    std::string why;
    if (!HostJsonOk(*out, &why)) { *err = why; return 500; }
    return 200;
}

static int OpRebuildIndex(const Args& a, std::string* out, std::string* err) {
    if (!ArgAnyFlag(a, "确认", "confirm", false)) {
        *err = "重建索引会清空现有索引并删除库文件: 必须显式传 确认=true";
        return 400;
    }
    std::string drives = ArgAnyJson(a, "盘符", "drives", "[]");
    std::string fields = ArgAnyJson(a, "字段", "fields", "{}");
    if (drives.empty()) drives = "[]";
    if (fields.empty()) fields = "{}";
    const std::string opts = "{\"确认\":true,\"盘符\":" + drives + ",\"字段\":" + fields + "}";
    if (!g_fnRebuild) { *err = "宿主没有 app.rebuild_index (版本太旧)"; return 501; }
    const bool posted = UiPost("app.rebuild_index",
                               [opts](std::string* po, std::string* pe) -> int {
                                   if (!g_fnRebuild) { *pe = "宿主没有 app.rebuild_index"; return -1; }
                                   char buf[8192] = {};
                                   const int rc = g_fnRebuild(g_ctx, opts.c_str(), buf, sizeof(buf));
                                   if (rc < 0) {
                                       *pe = "宿主重建调用失败, 错误码 " + std::to_string(rc);
                                       return rc;
                                   }
                                   *po = buf;
                                   return 0;
                               }, 20000, out, err);
    if (!posted) return 503;
    std::string why;
    if (!HostJsonOk(*out, &why)) { *err = why; return 500; }
    return 200;
}

static int OpProcessInfo(const Args&, std::string* out, std::string* err) {
    if (!g_fnProcInfo) { *err = "宿主没有 app.process_info (版本太旧)"; return 501; }
    char buf[16384] = {};
    const int rc = g_fnProcInfo(g_ctx, buf, sizeof(buf));
    if (rc < 0) { *err = "宿主体检调用失败, 错误码 " + std::to_string(rc); return 500; }
    *out = buf;
    return 200;
}

#ifdef _WIN32
/* 延迟拉起自己: cmd/ping 当定时器, 不走 shell 拼接用户输入 (路径来自 GetModuleFileNameW) */
static bool LaunchSelfLater(int waitSeconds) {
    wchar_t exe[MAX_PATH] = {};
    if (!::GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    wchar_t comspec[MAX_PATH] = {};
    if (::GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH) == 0) return false;
    std::wstring dir(exe);
    const size_t cut = dir.find_last_of(L"\\/");
    if (cut != std::wstring::npos) dir.resize(cut);
    std::wstring cmd = L"\"" + std::wstring(comspec) + L"\" /c ping -n " +
                       std::to_wstring(waitSeconds + 1) + L" 127.0.0.1 >nul & start \"\" \"" +
                       std::wstring(exe) + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, dir.c_str(), &si, &pi))
        return false;
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return true;
}
#else
/* Linux/macOS 延迟拉起：fork 一个只做 exec 的子进程，先脱离会话、关掉继承的
   监听/库句柄，等旧进程退出后再 exec 新实例。子进程里只用 async-signal-safe 调用。 */
static bool LaunchSelfLater(int waitSeconds) {
    char exe[4096] = {};
#ifdef __APPLE__
    uint32_t size = sizeof(exe);
    if (_NSGetExecutablePath(exe, &size) != 0) return false;
    char resolved[4096] = {};
    if (!::realpath(exe, resolved)) return false;
    std::snprintf(exe, sizeof(exe), "%s", resolved);
#else
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0 || n >= static_cast<ssize_t>(sizeof(exe) - 1)) return false;
    exe[n] = '\0';
#endif

    char dir[4096] = {};
    std::snprintf(dir, sizeof(dir), "%s", exe);
    char* slash = std::strrchr(dir, '/');
    if (slash) *slash = '\0';
    else std::snprintf(dir, sizeof(dir), ".");

    int maxFd = 1024;
    struct rlimit rl = {};
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        const rlim_t cap = 65536;
        maxFd = int(rl.rlim_cur > cap ? cap : rl.rlim_cur);
    }

    const pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) {
        ::setsid();
        for (int fd = 3; fd < maxFd; ++fd) ::close(fd);
        if (dir[0]) ::chdir(dir);
        ::sleep(static_cast<unsigned>(waitSeconds));
        ::execl(exe, exe, static_cast<char*>(nullptr));
        ::_exit(127);
    }
    return true;
}
#endif

static int OpRestartApp(const Args& a, std::string* out, std::string* err) {
#ifdef _WIN32
    const bool force = ArgAnyFlag(a, "强制", "force", false);
    const int waitSec = force ? 3 : 5;
    if (!LaunchSelfLater(waitSec)) {
        *err = "重启引导启动失败 (cmd.exe / CreateProcess)";
        return 500;
    }
    std::thread([force]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        if (force) {
            ::TerminateProcess(::GetCurrentProcess(), 0);
            return;
        }
        std::string o, e;
        UiPost("app.quit", [](std::string* po, std::string* pe) -> int {
            if (!g_fnAppQuit) { *pe = "宿主没有 app.quit (版本太旧)"; return -1; }
            const int rc = g_fnAppQuit(g_ctx);
            if (rc != 0) { *pe = "宿主拒绝退出, 错误码 " + std::to_string(rc); return rc; }
            *po = "{\"ok\":true}";
            return 0;
        }, 1500, &o, &e);
        (void)o;
        (void)e;
    }).detach();
    *out = std::string("{\"ok\":true,\"force\":") + (force ? "true" : "false") +
           ",\"restart_in_s\":" + std::to_string(waitSec) +
           ",\"note\":\"当前进程随后退出, 新实例由延迟引导拉起\"}";
    return 200;
#else
    const bool force = ArgAnyFlag(a, "强制", "force", false);
    const int waitSec = force ? 3 : 5;
    if (!LaunchSelfLater(waitSec)) {
        *err = "重启引导启动失败 (fork/exec)";
        return 500;
    }
    std::thread([force]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        if (force) {
            ::_Exit(0);
            return;
        }
        std::string o, e;
        const bool posted = UiPost("app.quit", [](std::string* po, std::string* pe) -> int {
            if (!g_fnAppQuit) { *pe = "宿主没有 app.quit (版本太旧)"; return -1; }
            const int rc = g_fnAppQuit(g_ctx);
            if (rc != 0) { *pe = "宿主拒绝退出, 错误码 " + std::to_string(rc); return rc; }
            *po = "{\"ok\":true}";
            return 0;
        }, 1500, &o, &e);
        if (!posted) ::_Exit(0);   /* 没有界面通道就兜底硬退，避免新旧两个实例并存 */
        (void)o;
        (void)e;
    }).detach();
    *out = std::string("{\"ok\":true,\"force\":") + (force ? "true" : "false") +
           ",\"restart_in_s\":" + std::to_string(waitSec) +
           ",\"note\":\"当前进程随后退出, 新实例由延迟引导拉起\"}";
    return 200;
#endif
}

#ifdef _WIN32
static std::string LocalTimeText(const FILETIME& ft) {
    FILETIME local = {};
    SYSTEMTIME st = {};
    if (!::FileTimeToLocalFileTime(&ft, &local) || !::FileTimeToSystemTime(&local, &st)) return "";
    char b[32] = {};
    sprintf_s(b, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
              st.wMinute, st.wSecond);
    return b;
}
#endif

#ifndef _WIN32
/* Linux/macOS 崩溃报告目录：与宿主 应用/xjs_crash.cpp 的落盘路径保持同一口径。 */
static std::string PosixCrashDir() {
    const char* env = std::getenv("XJS_QT_CRASH_DIR");
    if (env && *env) return std::string(env);
#ifdef __APPLE__
    const char* home = std::getenv("HOME");
    if (!home || !*home) return std::string();
    return std::string(home) + "/Library/Logs/蜗牛快搜/crash";
#else
    const char* state = std::getenv("XDG_STATE_HOME");
    if (state && *state) return std::string(state) + "/蜗牛快搜/crash";
    const char* home = std::getenv("HOME");
    if (!home || !*home) return std::string();
    return std::string(home) + "/.local/state/蜗牛快搜/crash";
#endif
}

static void AppendUtf8(std::string* out, unsigned cp) {
    if (cp <= 0x7F) {
        out->push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

/* Windows 报告是 UTF-16LE+BOM；POSIX 宿主写 UTF-8。这里两种都认。 */
static std::string CrashTextFromBytes(const std::string& raw) {
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF &&
        static_cast<unsigned char>(raw[1]) == 0xFE) {
        std::string out;
        out.reserve(raw.size());
        size_t i = 2;
        while (i + 1 < raw.size()) {
            std::uint16_t u = static_cast<unsigned char>(raw[i]) |
                              (static_cast<std::uint16_t>(static_cast<unsigned char>(raw[i + 1])) << 8);
            i += 2;
            unsigned cp = 0xFFFD;
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < raw.size()) {
                std::uint16_t l = static_cast<unsigned char>(raw[i]) |
                                  (static_cast<std::uint16_t>(static_cast<unsigned char>(raw[i + 1])) << 8);
                i += 2;
                if (l >= 0xDC00 && l <= 0xDFFF)
                    cp = 0x10000 + ((static_cast<unsigned>(u) - 0xD800) << 10) +
                         (static_cast<unsigned>(l) - 0xDC00);
            } else if (u < 0xD800 || u > 0xDFFF) {
                cp = u;
            }
            AppendUtf8(&out, cp);
        }
        return out;
    }
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF)
        return raw.substr(3);
    return raw;
}

static std::string CrashFileTimeText(const std::filesystem::path& p) {
    std::error_code ec;
    const auto ft = std::filesystem::last_write_time(p, ec);
    if (ec) return std::string();
    const auto fileNow = std::filesystem::file_time_type::clock::now();
    const auto sysNow = std::chrono::system_clock::now();
    const auto tp = sysNow + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                   ft - fileNow);
    const std::time_t t = std::chrono::system_clock::to_time_t(tp);
    std::tm tmv = {};
    localtime_r(&t, &tmv);
    char b[32] = {};
    std::strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tmv);
    return std::string(b);
}

static bool ReadCrashFile(const std::filesystem::path& p, std::string* text,
                          bool* truncated, std::string* err) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec) { *err = "读不到崩溃报告大小: " + p.string(); return false; }
    const size_t cap = 256 * 1024;
    const size_t take = static_cast<size_t>((std::min)(static_cast<uint64_t>(sz),
                                                      static_cast<uint64_t>(cap)));
    std::ifstream f(p, std::ios::binary);
    if (!f) { *err = "打不开崩溃报告: " + p.string(); return false; }
    std::string raw(take, '\0');
    if (take > 0) f.read(raw.data(), static_cast<std::streamsize>(take));
    if (static_cast<size_t>(f.gcount()) < take) raw.resize(static_cast<size_t>(f.gcount()));
    *truncated = sz > take;
    *text = CrashTextFromBytes(raw);
    return true;
}
#endif

static int OpCrashReports(const Args& a, std::string* out, std::string* err) {
#ifdef _WIN32
    wchar_t dir[MAX_PATH] = {};
    DWORD n = ::GetEnvironmentVariableW(L"XJS_QT_CRASH_DIR", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) { *err = "取不到崩溃报告目录 (LOCALAPPDATA)"; return 500; }
        {
            std::wstring base(dir);
            base += L"\\蜗牛快搜\\crash";
            wcsncpy_s(dir, base.c_str(), _TRUNCATE);
        }
    }
    const std::string dirUtf8 = [&] {
        char u8[4096] = {};
        ::WideCharToMultiByte(CP_UTF8, 0, dir, -1, u8, sizeof(u8), nullptr, nullptr);
        return std::string(u8);
    }();
    const int want = (int)(std::max)(1, (std::min)(50, (int)ArgAnyNum(a, "条数", "limit", 10)));
    const std::string readName = ArgAnyStr(a, "读取", "read");
    const std::wstring pattern = std::wstring(dir) + L"\\snailqt_crash_*.txt";

    struct Rep { std::wstring name; unsigned long long size; FILETIME ft; };
    std::vector<Rep> reps;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = ::FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ULARGE_INTEGER sz = {};
            sz.LowPart = fd.nFileSizeLow;
            sz.HighPart = fd.nFileSizeHigh;
            reps.push_back({fd.cFileName, sz.QuadPart, fd.ftLastWriteTime});
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);
    }
    std::sort(reps.begin(), reps.end(), [](const Rep& x, const Rep& y) {
        return CompareFileTime(&x.ft, &y.ft) > 0;
    });

    std::string j = "{\"dir\":" + JStr(dirUtf8) + ",\"count\":" + std::to_string((int)reps.size()) +
                    ",\"reports\":[";
    const int shown = (std::min)((int)reps.size(), want);
    for (int i = 0; i < shown; ++i) {
        char nameU8[4096] = {};
        ::WideCharToMultiByte(CP_UTF8, 0, reps[i].name.c_str(), -1, nameU8, sizeof(nameU8), nullptr, nullptr);
        if (i) j += ",";
        j += "{\"name\":" + JStr(nameU8) + ",\"size\":" + std::to_string(reps[i].size) +
             ",\"mtime\":" + JStr(LocalTimeText(reps[i].ft)) + "}";
    }
    j += "]";

    if (!readName.empty()) {
        std::wstring wn(readName.begin(), readName.end());
        bool found = false;
        for (const Rep& r : reps) {
            if (_wcsicmp(r.name.c_str(), wn.c_str()) == 0) { found = true; break; }
        }
        if (!found) { *err = "没有这个崩溃报告: " + readName; return 404; }
        const std::wstring path = std::wstring(dir) + L"\\" + wn;
        HANDLE f = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) { *err = "打不开崩溃报告: " + readName; return 500; }
        LARGE_INTEGER sz = {};
        ::GetFileSizeEx(f, &sz);
        const unsigned long long cap = 256 * 1024;
        const unsigned long long take = std::min<unsigned long long>((unsigned long long)std::max<long long>(0, sz.QuadPart), cap);
        std::vector<char> raw((size_t)take);
        DWORD got = 0;
        ::ReadFile(f, raw.data(), (DWORD)raw.size(), &got, nullptr);
        ::CloseHandle(f);
        std::vector<char> u8((size_t)got * 3 + 8);
        int bytes = 0;
        if (got >= 2) {
            /* 崩溃报告 = UTF-16LE + BOM */
            bytes = ::WideCharToMultiByte(CP_UTF8, 0,
                                          reinterpret_cast<const wchar_t*>(raw.data() + 2),
                                          (int)((got - 2) / 2), u8.data(),
                                          (int)u8.size(), nullptr, nullptr);
        }
        j += ",\"text\":" + JStr(bytes > 0 ? std::string(u8.data(), (size_t)bytes) : "") +
             ",\"truncated\":" + ((sz.QuadPart > (long long)take) ? "true" : "false");
    }
    j += "}";
    *out = j;
    return 200;
#else
    const std::string dir = PosixCrashDir();
    if (dir.empty()) {
        *err = "取不到崩溃报告目录 (HOME/XDG_STATE_HOME)";
        return 500;
    }
    const int want = static_cast<int>((std::max)(1, (std::min)(
        50, static_cast<int>(ArgAnyNum(a, "条数", "limit", 10)))));
    const std::string readName = ArgAnyStr(a, "读取", "read");
    if (!readName.empty() &&
        (readName == "." || readName == ".." || readName.find('/') != std::string::npos)) {
        *err = "读取只接受崩溃报告文件名";
        return 400;
    }

    struct Rep {
        std::string name;
        uint64_t size;
        std::filesystem::file_time_type mtime;
        std::filesystem::path path;
    };
    std::vector<Rep> reps;
    std::error_code ec;
    std::filesystem::directory_iterator it(
        std::filesystem::path(dir),
        std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::directory_iterator end;
    if (!ec) {
        for (; it != end; it.increment(ec)) {
            if (ec) break;
            const std::filesystem::directory_entry& e = *it;
            std::error_code sec;
            if (e.symlink_status(sec).type() == std::filesystem::file_type::symlink) continue;
            if (!e.is_regular_file(sec)) continue;
            const std::string name = e.path().filename().string();
            if (name.rfind("snailqt_crash_", 0) != 0 ||
                name.size() < 4 || name.compare(name.size() - 4, 4, ".txt") != 0)
                continue;
            std::error_code fec;
            const auto sz = std::filesystem::file_size(e.path(), fec);
            if (fec) continue;
            const auto mt = std::filesystem::last_write_time(e.path(), fec);
            if (fec) continue;
            reps.push_back({name, static_cast<uint64_t>(sz), mt, e.path()});
        }
    }
    std::stable_sort(reps.begin(), reps.end(), [](const Rep& x, const Rep& y) {
        return x.mtime > y.mtime;
    });

    std::string j = "{\"dir\":" + JStr(dir) + ",\"count\":" +
                    std::to_string(static_cast<int>(reps.size())) + ",\"reports\":[";
    const int shown = static_cast<int>((std::min)(static_cast<int>(reps.size()), want));
    for (int i = 0; i < shown; ++i) {
        if (i) j += ",";
        j += "{\"name\":" + JStr(reps[i].name) + ",\"size\":" +
             std::to_string(reps[i].size) + ",\"mtime\":" +
             JStr(CrashFileTimeText(reps[i].path)) + "}";
    }
    j += "]";

    if (!readName.empty()) {
        bool found = false;
        for (const Rep& r : reps) {
            if (r.name == readName) { found = true; break; }
        }
        if (!found) { *err = "没有这个崩溃报告: " + readName; return 404; }
        std::string text;
        bool truncated = false;
        if (!ReadCrashFile(std::filesystem::path(dir) / readName, &text, &truncated, err))
            return 500;
        j += ",\"text\":" + JStr(text) +
             ",\"truncated\":" + (truncated ? "true" : "false");
    }
    j += "}";
    *out = j;
    return 200;
#endif
}

const OpDef kOps[] = {
{ "get_stats", "/stats", "索引与引擎实况", "数据检索",
  "蜗牛快搜本机索引的实况: 文件总数、内存占用、引擎状态(空闲/加载/保存/扫描/搜索, 带 状态名 与各态布尔)、扫描进度、同步运行/监控盘/待同步条数/盘变化监听、已开启字段、盘符、排除目录、当前闸门开关, 以及 加载保存/遍历/同步 三份分阶段性能统计文本。回答「这台机器有多少文件」「正在加载还是保存」「加载/保存耗时」「同步有没有在跑」这类问题先调它。",
  R"js({"type":"object","properties":{}})js",
  "", 0, OpStats, kOutStats },
{ "list_fields", "/fields", "可用字段与分类", "数据检索",
  "索引里到底存了哪些字段(开/关)、有哪些筛选分类、哪些列能排序、当前搜索设置(且/或/通配符开关)。写 SQL/Lua 前先问一次: 没开的字段不能引用。",
  R"js({"type":"object","properties":{}})js",
  "", 0, OpFields },
{ "search_files", "/search", "检索文件", "数据检索",
  "按条件检索本机索引, JSON 直出真实数据。类型: wildcard(通配符/关键词) | regex | sql | lua(过滤脚本) | lua_exec(脚本即程序) | multi(阶段数组逐段收窄)。可要字段(路径/大小/时间/属性/别名/评分…)、翻页(偏移+条数)、分类档、内容搜索命中片段(片段=true)、聚合表格(表格=true)、分类计数(统计=true)。绝不编数: 索引没开的字段给 null 并列进「字段未开启」, 不认识的字段名给 null 并列进「字段不认识」。条数超插件上限会带 limit_clamped 明说收敛到多少 (不是索引里只有这么多)。SQL 聚合 (COUNT/SUM/GROUP BY) 是另一种形状: total=null、items=[], 答案在 表格.分组/表格.聚合值, 另给 结果形态/分组数/聚合行数。表格=true 只对 sql/multi/聚合有意义: 表格里确有数据时 items 恒空并给 数据位置=table, 本批行只在 表格, 不重复给两遍; wildcard/regex/lua 或引擎本次没给出表格时忽略它并回 表格=null (绝不回全零空壳), 数据照常在 items 并给 数据位置=items。范围逐条校验 (不存在的目录直接拒, 绝不静默回全库), 分类每条查询独立 (不传=全部, 不粘上一条), 生效值在回包 scope_applied/filter_applied 回显。SQL 支持 SELECT DISTINCT 与 COUNT(DISTINCT)；想取消上一次搜索: set_search 的 文字 给空串。",
  R"js({"type":"object","properties":{"条件":{"type":"string","description":"搜索词/正则/SQL/Lua 脚本, 按 类型 解释"},"类型":{"type":"string","enum":["wildcard","regex","sql","lua","lua_exec","multi"],"description":"缺省 wildcard"},"链":{"type":"array","description":"类型=multi 的阶段数组: [{\"搜索模式\":\"通配符\",\"搜索词\":\"报告\"},…]"},"范围":{"type":["array","string","object"],"description":"搜索范围白名单: [{\"路径\":\"D:\\\\x\",\"递归子目录\":true}] (亦收 path/recursive 英文键、纯路径数组、单路径字符串、引擎形状 {\"搜索范围\":[…]}); 目录不存在整条拒绝 (不回冒充目录级的全库数); lua_exec 不支持; 回包 scope_applied 回显生效范围"},"分类":{"type":"string","description":"筛选分类名, 多个用顿号/逗号或数组; 每条查询独立, 不传 = 全部 (不粘上一条查询的分类); 回包 filter_applied 回显生效值"},"条数":{"type":"integer","description":"本批最多几条 (默认 50)"},"偏移":{"type":"integer","description":"从第几条起 (翻页)"},"字段":{"type":"string","description":"逗号清单: path,name,ext,size,mtime,ctime,atime,attrs,dir,type,alias,rating,drive,parent,children,subtree,exists; mtime/ctime/atime 自动附对应 *_epoch, 直接写 *_epoch 等价基字段"},"片段":{"type":"boolean","description":"附内容搜索命中片段+命中词"},"统计":{"type":"boolean","description":"附整个结果集的分类计数"},"表格":{"type":"boolean","description":"仅 sql/multi/聚合有效: 按 {字段,行|分组} 表格给出并清空 items; 其它类型会忽略并回 table:null (SQL 类型缺省 true)"},"超时毫秒":{"type":"integer","description":"到点取消查询, 默认 30000"}},"required":["条件"]})js",
  "?条件=报告&条数=20", 0, OpSearch, kOutSearch },
{ "get_file", "/file", "取单个条目档案", "数据检索",
  "一个文件/目录的全部字段一次给齐 (按 文件ID 或 绝对路径)。含是否在磁盘上、子项数、整棵子树统计、属性字母、分类、别名、评分。可选带真实图标 PNG(base64)。",
  R"js({"type":"object","properties":{"文件ID":{"type":"integer"},"路径":{"type":"string"},"字段":{"type":"string","description":"省略 = 全给"},"图标":{"type":"boolean","description":"true = 附 32px 图标 base64"}}})js",
  "?路径=D:\\报告.pdf", 0, OpFile },
{ "list_children", "/children", "列目录子项", "数据检索",
  "列某目录的子项 (走索引, 不读盘, 递归也是一趟)。要「这个文件夹里有什么/有多大」用它, 不要逐条 get_file。",
  R"js({"type":"object","properties":{"文件ID":{"type":"integer"},"路径":{"type":"string"},"递归":{"type":"boolean"},"条数":{"type":"integer"},"偏移":{"type":"integer"},"字段":{"type":"string"}}})js",
  "?路径=D:\\报告", 0, OpChildren },
{ "list_windows", "/windows", "列窗口", "屏幕现状",
  "本程序当前所有窗口: 搜索窗 (可同时开多扇; 令牌、名称=档案名不是系统标题、是否主窗、视图、搜索词、结果数、选中数、可见/最小化/最大化、屏幕矩形、整条查询链) + 设置窗与插件商城两个单例 (打开与否在 打开 字段, 不收令牌)。碰某扇搜索窗之前先在这里拿令牌; 窗口态动作 (关闭/最小化/最大化/还原/唤起) 走 window_command。",
  R"js({"type":"object","properties":{"详细":{"type":"boolean","description":"false = 只给令牌与名字, 快"}}})js",
  "", 0, OpWindows, kOutWindows },
{ "get_window_state", "/state", "看某一窗现在什么状况", "屏幕现状",
  "一扇窗的屏幕现状: 搜索词/整条链/结果数/选中集/视图/预览开合与宽度/窗口矩形/皮肤/语言。知道「用户现在看着什么」再决定要不要动它。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer","description":"窗口令牌, 0 = 主窗 (缺省)"}}})js",
  "", 0, OpState },
{ "get_window_layout", "/layout", "看界面几何与列 (打码前先看列名)", "屏幕现状",
  "搜索窗此刻的界面几何与列清单: 窗口尺寸/客户区偏移/视图(列表/详情/图标)/列表区与行区/行高/每个可见列的 字段+标题+矩形/搜索框/侧栏/预览/状态栏。"
  "**截图或录像要打码、又拿不准列名时先调它**: 回包 `list.columns` 里的 标题 是界面上看到的字、字段 是稳定键(恒中文)，两个都能直接写进 打码 参数。"
  "回包还带 `sidebar_items`(每个可见分组项的 组标识/项标识/标题/选中/矩形)、`sidebar_heads`(分组标题/折叠态/矩形) 与 `chips`(索引/档/值/矩形/关闭矩形/菜单矩形)、`title_buttons`(菜单/模式/历史/清空/筛选/更多/置顶/最小化/最大化/关闭 的矩形) —— "
  "要给 window_input 点侧栏快捷条件、折叠分组、点胶囊或点标题栏按钮时，照抄这里的矩形中心即可；坐标是窗口坐标·物理像素, 与截图/录像位图逐像素对齐 (客户区偏移已加进去)。"
  "任一菜单打开时（自绘菜单或 Qt QMenu 原生弹层）根上带 `菜单`：类型/根与子面板/每行的 标题/快捷键/选中/禁用/悬停/可点/命令/行内按钮(编辑/删除)/子菜单项(完整语义树，不必先展开)/矩形/屏幕矩形、滚动与过滤态。"
  "**读菜单、点菜单项不用再截图识别或算坐标**: 直接用 ui_menu（查/点击/展开/悬停/关闭，支持下标或标题路径）。"
  "几何只在这次调用那一刻有效 —— 滚动、拖列、换视图都会变, 别缓存; 要遮的那一刻重新取或直接交给 打码 参数。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer","description":"窗口令牌, 0 = 主窗 (缺省)"}}})js",
  "", 0, OpLayout },
{ "window_input", "/window-input", "搜索窗内部注入 (点击/输入, 测试)", "屏幕现状",
  "向**搜索窗内部**注入一次界面事件: click / move / wheel / type / key / down / up。事件经宿主窗口同一批鼠标键盘处理函数, "
  "所以「点侧栏快捷条件→插件 OnCommand→改链→重搜」「点胶囊进编辑态」「在搜索框打字→回车」都走真实界面路径; "
  "**不移动系统鼠标、不抢前台、不激活窗口**, 适合 MCP 自动化验收。"
  "右键弹出的自绘菜单缺省不置顶（不 raise/activate，不压前台游戏或别的应用）；仅测试需要菜单盖在最前时传 菜单置顶=true。"
  "down/up 可拆分按住与松开, 配合 move 注入滚动条 thumb 拖动和轨道长按连发; move 带 按住=左 = 按住左键拖动（编辑框/输入框拖选）; 用 up 收口, 不要只 down 不 up。"
  "坐标缺省为**客户区逻辑像素**; 先 get_window_layout 拿 `sidebar_items`/`chips` 矩形, 若矩形是物理窗口坐标就把 坐标 设为 window 让宿主按 DPI 换算。"
  "type 只往搜索框打字符, 不自动回车; 要提交再发 key=Return。"
  "注入后结果不会同步回包: 随后用 get_window_state / get_chain / get_window_result 读。",
  R"js({"type":"object","properties":{
    "窗口":{"type":"integer","description":"窗口令牌, 0 = 主窗 (缺省)"},
    "操作":{"type":"string","enum":["click","move","wheel","type","key","down","up","点击","移动","滚轮","输入","按键","按下","松开"],"description":"要注入的事件"},
    "x":{"type":"integer","description":"click/move/wheel/down/up: 横坐标"},
    "y":{"type":"integer","description":"click/move/wheel/down/up: 纵坐标"},
    "坐标":{"type":"string","enum":["client","window","客户区","窗口"],"description":"坐标空间; 缺省 client=客户区逻辑像素, window=window.layout 的物理窗口坐标"},
    "增量":{"type":"integer","description":"wheel 纵向增量, 缺省 -120 (向下)"},
    "键鼠":{"type":"string","enum":["left","right","左","右"],"description":"click/down/up 按键, 缺省 left"},
    "双击":{"type":"boolean","description":"click 连发两次 (双击)"},
    "菜单置顶":{"type":"boolean","description":"click 右键弹出的自绘菜单是否置顶; 缺省 false=不 raise/activate, 不压前台游戏或别的应用; 仅测试需要菜单盖在最前时传 true"},
    "文字":{"type":"string","description":"type 要输入的字符"},
    "键":{"type":"string","description":"key: Return/Enter/Escape/Backspace/Delete/Tab/Space/Left/Right/Up/Down/Home/End/PageUp/PageDown/F1–F12；组合键用 修饰 另给"},
    "修饰":{"type":"string","description":"key 的修饰键，+ 分隔：Ctrl/Shift/Alt/Meta（如 Ctrl+Shift）"},
    "按住":{"type":"string","enum":["left","左","1","true"],"description":"move 时按住左键移动（编辑框拖选等真机拖拽）"}
  },"required":["操作"]})js",
  "?op=window_input&action=click&x=120&y=80", OP_WRITE | OP_UI | OP_OPS, OpWindowInput },
{ "ui_menu", "/ui-menu", "看/点当前菜单 (全部菜单的 MCP 口)", "屏幕现状",
  "**操作任何菜单先调它，不要截图认菜单项、也不要靠坐标点击。** 全局活动菜单（不绑窗口）：覆盖宿主所有自绘菜单 —— "
  "搜索窗右键/☰/模式/历史/筛选/列/胶囊/侧栏/消息条、设置窗、商城窗、托盘菜单，以及 Qt QMenu 原生弹层（原生右键回退菜单、插件自己的 QMenu）。"
  "常用流程：1) 先用 window_input(键鼠=right, 菜单置顶 视需要) 或点击标题栏按钮把菜单打开；"
  "2) `action=查` 拿当前菜单快照：`menu.type`(自绘/Qt菜单)、`menu.entries[]` 每项含 `subscript`(下标)/`title`/`shortcut`/`disabled`/`selected`/`hovered`/`clickable`/`command`/`row_buttons`(行内 编辑/删除 按钮)/"
  "`has_submenu`/`submenu_items`(完整子菜单语义树，不用先展开就能规划多级路径)/`rect`/`screen_rect` 等，打开的子菜单几何在 `submenu_open`/`submenu_entries`/`deeper`；"
  "3) `action=点击` + `path` 直接触发，无需坐标：`path` 可给下标数组（如 `[3]`、`[8, 1]`，对应快照 `subscript`）或标题数组（如 `[\"打开方式\",\"记事本\"]`，精确→忽略大小写→唯一子串，重名会提示改用下标），也收 `\"3/1\"` 文本；"
  "菜单项是子菜单时自动展开并回新快照；自定义模式行的行尾 ✎/✕ 用 `button=编辑|删除`（删除首击只进确认态、再击同一行才真删）。"
  "`action=展开` 展开子菜单、`action=悬停` 高亮/级联、`action=关闭` 收起当前菜单（子菜单/根菜单）。"
  "自绘菜单走真实 onActivate 回调（先关菜单再回调，与用户点击一致），不移动系统鼠标、不抢前台；操作结果不会同步刷新其他面板，随后按需 get_window_state / get_window_layout 读。"
  "无活动菜单时 `action=查` 回 `menu:null`；目标找不到/已禁用/越界时回工具错误并带说明。",
  R"js({"type":"object","properties":{
    "操作":{"type":"string","enum":["查","点击","展开","悬停","关闭","get","click","open","hover","close"],"description":"缺省 查=get；点击=激活菜单项；展开=打开子菜单；悬停=移入高亮/级联；关闭=收起当前菜单"},
    "路径":{"type":["array","string","integer"],"description":"从根菜单到目标的路径：下标数组 [3] / [8,1]（对应快照 subscript，含分隔/标题行下标）或标题数组 [\"打开方式\",\"记事本\"]；也收 \"3/1\" 或 \"打开方式/记事本\" 文本。点击/展开/悬停时需要"},
    "按钮":{"type":"string","enum":["行","编辑","删除","row","edit","delete"],"description":"仅 点击：缺省 行=点菜单项本体；编辑/删除=点自定义模式行尾的 ✎/✕ 行内按钮（删除首击进确认态，再击同一行才真删）"}
  }})js",
  "?op=ui_menu&action=get", OP_WRITE | OP_UI | OP_OPS, OpUiMenu },
{ "virtual_mouse", "/virtual-mouse", "虚拟鼠标 (贝塞尔移动/点击脉冲, 演示录屏用)", "屏幕现状",
  "开关宿主的一个**视觉虚拟鼠标**覆盖窗（置顶透明、点击穿透、不抢焦点，可覆盖任意窗口）："
  "它不移动系统真实指针、不注入真实点击，只画箭头指针与点击涟漪，专供演示与录屏。"
  "**先 `操作=开启`（可给 x/y 初位置，缺省主屏中心），再 `操作=移动` 到目标（默认三次贝塞尔曲线 + 缓动，"
  "也可给 从x/从y 指定起点、时长 指定毫秒、或省略由宿主按距离自动 220~900ms），再 `操作=点击` 做点击脉冲；"
  "结束时 `操作=关闭`。`操作=状态` 查当前位置/是否移动中/曲线控制点；缺省是幂等查询。"
  "坐标缺省 = 全局屏幕逻辑像素（screen）；也可设 坐标=client（相对 窗口 令牌客户区逻辑像素）或 "
  "坐标=window（get_window_layout 的物理窗口坐标，宿主按 DPI 换算）。`窗口` 缺省 0=主窗。"
  "`等待` 默认 true：宿主移动/点击动画时长由工作线程等完再回包（不阻塞界面），紧接着截图或录 GIF 就能看到完整过程；"
  "设 false 则立即返回、动画在后台继续。"
  "**真实点击/打字仍要调用 window_input**；常规流程：virtual_mouse(开启/移动/点击) + window_input(点击) + "
  "record_gif_start / record_gif_stop —— GIF 每帧会自动把当前虚拟鼠标合成进画面（不需要截图认坐标）。",
  R"js({"type":"object","properties":{
    "操作":{"type":"string","enum":["开启","关闭","移动","点击","状态","enable","disable","move","click","state"],"description":"缺省 状态=state；开启/关闭控制覆盖窗；移动=贝塞尔曲线移到 x,y；点击=视觉点击脉冲 (实际点击配 window_input)"},
    "窗口":{"type":"integer","description":"窗口令牌, 0 = 主窗 (缺省)；仅 坐标=client/window 时作为换算参照"},
    "坐标":{"type":"string","enum":["screen","client","window","屏幕","客户区","窗口"],"description":"缺省 screen=全局屏幕逻辑像素 (DIP)；client=相对窗口客户区逻辑像素；window=window.layout 的物理窗口坐标"},
    "x":{"type":"integer","description":"目标/初始横坐标；移动必填，点击/开启可选，坐标系由 坐标 决定"},
    "y":{"type":"integer","description":"目标/初始纵坐标；移动必填，点击/开启可选"},
    "从x":{"type":"integer","description":"可选：移动起点横坐标 (缺省取当前虚拟指针位置；首次开启默认主屏中心)"},
    "从y":{"type":"integer","description":"可选：移动起点纵坐标"},
    "时长":{"type":"integer","description":"可选：移动持续时间毫秒 (0=瞬移；缺省按距离自动 220~900ms)"},
    "键鼠":{"type":"string","enum":["left","right","左","右"],"description":"仅 点击：脉冲颜色/按钮语义，缺省 left"},
    "等待":{"type":"boolean","description":"缺省 true：等移动/点击动画时长走完再回包；false 立即返回"}
  },"required":["操作"]})js",
  "?op=virtual_mouse&action=move&x=600&y=360", OP_WRITE | OP_UI | OP_OPS, OpVirtualMouse },
{ "plugin_windows", "/plugin-windows", "列插件自建窗口", "屏幕现状",
  "窗口型插件 (清单 类型=app) 自己开的顶层窗口: token/插件标识/标题/可见/最小化/最大化/置顶/屏幕矩形 (物理像素)。"
  "要验证任意窗口型插件时先在这里拿 token; 列表只反映本机实际已打开的窗口, 不代表某个插件一定存在或已启用。"
  "token 由插件窗口基类签发（插件id-窗口指针-序号，关窗后重开不会复用旧值），只在本次进程内有效。"
  "插件窗不占搜索窗令牌, 也不进 list_windows。",
  R"js({"type":"object","properties":{"仅可见":{"type":"boolean","description":"true = 只列当前可见的插件窗"}}})js",
  "", 0, OpPluginWindows, kOutPluginWindows },
{ "plugin_window_open", "/plugin-window-open", "打开插件窗口", "屏幕现状",
  "按插件标识触发插件自己的开窗命令（缺省 open-app）。插件是否存在/已启用先调 list_plugins 现查, 别按文档里的示例名假设；"
  "用户点状态栏对应插件槽位走的就是这条命令; MCP 不必先取状态栏槽位再点。宿主开完会复查插件窗口是否真的出现, 没出现则回 ok:false；"
  "成功时回 令牌 (MCP 层字段名 token), 可直接拿去 capture/input/close, 不必再调 plugin_windows。",
  R"js({"type":"object","properties":{"插件标识":{"type":"string","description":"插件 id，取自 list_plugins（文档示例名不代表本机存在/已启用）"},"命令":{"type":"string","description":"插件命令标识（兼容名；等价 cmd），缺省 open-app；给 路径 时缺省 open-dir"},"cmd":{"type":"string","description":"插件命令标识（英文名，与 命令/url 等价）。缺省 open-app；给 路径 时缺省 open-dir"},"路径":{"type":"string","description":"可选：交给插件 open-dir 的目录/文件路径，必须在索引内（宿主按路径取 fileId）；不在索引内会回 ok:false，可只传插件标识开默认视图；插件是否支持该路径由插件自己判断"}},"required":["插件标识"]})js",
  "?插件标识=插件id", OP_WRITE | OP_UI | OP_OPS, OpPluginWindowOpen, kOutPluginWindowOpen },
{ "plugin_window_close", "/plugin-window-close", "关闭插件窗口", "屏幕现状",
  "按 token 关闭任意窗口型插件自建的顶层窗口，等同于用户点窗口右上角 ×："
  "宿主只把 close 交给插件自己的收信口，不直接 w->close()；插件自己的 WM_DESTROY / 落盘清理照常执行。关闭后 token 立即失效，可再用 plugin_window_open 重开同一插件。",
  R"js({"type":"object","properties":{"令牌":{"type":"string","description":"plugin_windows 回的 token"}},"required":["令牌"]})js",
  "?令牌=7f8a2c1d", OP_WRITE | OP_UI | OP_OPS, OpPluginWindowClose, kOutPluginWindowClose },
{ "plugin_window_capture", "/plugin-window-capture", "截插件窗口 (PNG)", "屏幕现状",
  "把某个插件自建窗口的**客户区**截成 PNG (base64)。全程后台抓帧, 不激活窗口、不抢前台焦点: 由宿主 UI 线程把 capture 请求转给目标插件，插件在自己的 QWidget 上 grab, 宿主不直接抓帧；"
  "插件窗口一动不动, 不影响用户在别的程序里打字。回包给 宽/高 (物理像素); 默认 原生=false 给 png_base64, "
  "要 MCP 客户端直接看图就传 原生=true: PNG 折成原生 image 内容块, 文本与 structuredContent 不再塞 base64。"
  "要落盘由调用方自己解码写文件 (本操作不碰磁盘)。先调 plugin_windows 拿 token。",
  R"js({"type":"object","properties":{"令牌":{"type":"string","description":"plugin_windows 回的 token"},"native":{"type":"boolean","description":"true = 回 MCP 原生 image 内容块, 不回 png_base64; 缺省 false = 保持 png_base64"}},"required":["令牌"]})js",
  "?令牌=7f8a2c1d", OP_UI | OP_OPS, OpPluginWindowCapture, kOutPluginWindowCapture },
{ "plugin_window_input", "/plugin-window-input", "插件窗口内部注入 (测试)", "屏幕现状",
  "向**窗口型插件自建的顶层窗口**注入一次界面事件: click / dblclick / move / wheel / type / key / drop / down / up / drag。"
  "插件在自己的窗口上构造并 sendEvent 注入, 再走插件自己的 Win32 消息处理函数 (与原版同一批分支), "
  "**不移动系统鼠标、不抢前台、不激活窗口**, 适合 MCP 自动化验收任意窗口型插件（插件是否存在/已启用先 list_plugins）。"
  "drop 走窗口自己的 dragEnter/drop 处理链, 用于必须收文件的插件（以 list_plugins 为准）。"
  "down/up 按一次鼠标键; drag 从 (x,y) 按下、分步移动到 (到x,到y)、再松开, 适合框选。"
  "坐标缺省是插件窗口客户区逻辑像素 (左上原点), 与 plugin_window_capture 的位图按 DPI 对齐; "
  "150% 缩放时若直接拿截图物理坐标点, 显式传 space=capture 让宿主按截图实际宽/窗口逻辑宽折算, 缺省 client 不受影响。"
  "type 只打字符不自动回车, 要提交再发 key=Return。注入后结果不回包: 随后用 plugin_window_capture 看图确认。",
  R"js({"type":"object","properties":{
    "令牌":{"type":"string","description":"plugin_windows 回的 token"},
    "操作":{"type":"string","enum":["click","dblclick","move","wheel","type","key","drop","down","up","drag","点击","双击","移动","滚轮","输入","按键","拖入","文件","按下","松开","拖拽","拖动"],"description":"要注入的事件"},
    "space":{"type":"string","enum":["client","capture","客户区","截图"],"description":"坐标空间: 缺省 client=客户区逻辑像素; capture=plugin_window_capture 的物理位图坐标，按截图实际宽/窗口逻辑宽折算"},
    "x":{"type":"integer","description":"click/dblclick/move/wheel/drop/down/up/drag: 横坐标; drop 省略 = 窗口中心"},
    "y":{"type":"integer","description":"click/dblclick/move/wheel/drop/down/up/drag: 纵坐标; drop 省略 = 窗口中心"},
    "到x":{"type":"integer","description":"drag 拖到的横坐标"},
    "到y":{"type":"integer","description":"drag 拖到的纵坐标"},
    "步数":{"type":"integer","description":"drag 分几步移动, 缺省 12"},
    "按住":{"type":"boolean","description":"move 时按住 键鼠 指定的键, 用于 down + move + up 手工拖选"},
    "增量":{"type":"integer","description":"wheel 纵向增量, 缺省 -120 (向下)"},
    "键鼠":{"type":"string","enum":["left","right","左","右"],"description":"click/dblclick/down/up/drag 按键, 缺省 left; move 的 按住 也复用此键"},
    "双击":{"type":"boolean","description":"click 连发两次 (双击)"},
    "文字":{"type":"string","description":"type 要输入的字符; 亦可写 文本 或 content"},
    "文本":{"type":"string","description":"文字 的别名"},
    "文件":{"type":["array","string"],"description":"drop 要拖入的本地文件/目录路径数组; 也收逗号/换行分隔的路径文本"},
    "键":{"type":"string","description":"key: Return/Enter/Escape/Backspace/Delete/Tab/Space/Left/Right/Up/Down/Home/End/PageUp/PageDown/F1–F12；也收 Ctrl+C / Ctrl+Shift+Z 这类组合"},
    "修饰":{"type":"string","description":"key 的修饰键，+ 分隔：Ctrl/Shift/Alt/Meta（如 Ctrl+Shift）；写进 键 的组合时可不填"}
  },"required":["令牌","操作"]})js",
  "?令牌=7f8a2c1d&操作=click&x=120&y=80", OP_WRITE | OP_UI | OP_OPS, OpPluginWindowInput, kOutPluginWindowInput },
{ "get_window_result", "/result", "读某一窗的结果集", "屏幕现状",
  "列表里此刻正显示的那些行 (顺序=屏幕顺序): 行号、ID、路径与所请求字段、每行是否选中、排序状态、当前分类、状态栏那个总数。排序给 排序来源: SQL ORDER BY 时真顺序在 SQL排序 数组里而 排序列/排序升序 为 null (行序由查询决定, 不是列表列排序); Lua 执行模式同理 (脚本自定义序); 其余才给真实的列名与方向。片段=true 时每行附内容搜索的命中片段 (文本/关键词偏移/行号, 与界面片段带同源; 片段在搜索进行中逐条入表, 刚发起就取可能还没有; 该行没片段 = 不带)。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"条数":{"type":"integer"},"偏移":{"type":"integer"},"字段":{"type":"string"},"片段":{"type":"boolean","description":"true = 每行附内容搜索命中片段 (需窗口当前是搜正文的结果)"}}})js",
  "", 0, OpWindowResult },
{ "get_selection", "/selection", "读选中集", "屏幕现状",
  "某扇窗当前选中的文件 (ID + 路径 + 是否目录 + 大小)。删除/改名/复制之前先确认选中的到底是哪些。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"条数":{"type":"integer","description":"最多回传几条 (选中数恒全量)"},"字段":{"type":"string"}}})js",
  "", 0, OpSelection },
{ "get_settings", "/settings", "读设置", "外观与设置",
  "某一窗的每窗设置全集 + 进程级全局设置 + 插件五道闸的当前值 (界面操作/改磁盘/截图落盘/GIF录屏落盘/危险动作确认/允许操作的目录/单次条数上限/最大录制秒数)。写之前先读: 这里的键名就是 set_settings 吃的键名 (视图/预览/预览宽度/皮肤/页面缩放/置顶/显示侧栏/侧栏宽度/语言/搜索模式/失焦行为…); 想知道「我现在能不能删文件/能不能存截图/能不能录 GIF」看 gates, 不用撞错误。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"}}})js",
  "", 0, OpGetSettings, kOutSettings },
{ "get_chain", "/chain", "读查询链", "屏幕现状",
  "搜索框里整条查询链的人话形 (@分类:视频 @修改时间:昨天 报告)。把这个文本塞回 set_search 就能原样长出同一串胶囊 —— 存「常用查询」、跨窗复制都靠它。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"}}})js",
  "", 0, OpChain },
{ "list_modes", "/modes", "列搜索模式", "查询与胶囊",
  "该窗可见的全部搜索模式 (用户自定义 + 插件声明): 标识、名称、类型、模板、来源。modes_manage 的 标识 从这里取。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"}}})js",
  "", 0, OpModes },
{ "list_plugins", "/plugins", "列插件", "提示与集成",
  "插件注册表 (含禁用与清单错误项): 标识/名称/版本/是否启用/是否已加载。**每次调用都向 EXE 的 plugins.list 现取, 本服务不缓存、不写死、不猜测插件清单**; 要聊哪个插件、开窗、发消息、开关或改配置, 一律先在这里拿 标识与启用/已加载状态。"
  "**本清单是唯一事实源; 接口文档里的插件名只是占位示例, 不代表本机已安装或已启用。**",
  R"js({"type":"object","properties":{}})js",
  "", 0, OpPlugins },
{ "plugin_enable", "/plugin-enable", "启用或禁用一个插件", "提示与集成",
  "替用户拨商城窗里那颗启用开关: 即时生效 + 落盘, 不需要重启。启用 = 立即加载 DLL (失败回执给原因, 状态不写坏); 禁用 = 只关闸门, 它的搜索模式/托管标签/侧栏分组/面板立刻下线, 各窗自动重搜。**别禁用 mcp-service 自己**: 那会当场停掉这条通道且回执送不出去, 重新启用也不恢复监听, 只能重启程序; 确要关它请用户在商城窗手动操作。这是持久设置 —— 动之前先征得用户同意。",
  R"js({"type":"object","properties":{"标识":{"type":"string","description":"插件 id (目录名), 先 list_plugins 现取"},"启用":{"type":"boolean","description":"true=启用 / false=禁用; 显式给, 不做翻转"}},"required":["标识","启用"]})js",
  " -H 'X-Action: 1' -d '{\"标识\":\"插件id\",\"启用\":false}'", OP_WRITE | OP_UI | OP_OPS, OpPluginEnable },
{ "get_plugin_config", "/plugin-config", "读一个插件的配置", "提示与集成",
  "目标插件清单声明的全部配置项与当前生效值 (默认值已合并, 缺省没改过的也在)。**配置 以 JSON 字符串回** (键 = 清单「键」原文, 值恒字符串形) —— 键名照抄进 set_plugin_config 即可, 别自己翻译成英文。密钥类项回的是本机解密后的明文 —— 别把它写进日志或转手外传。",
  R"js({"type":"object","properties":{"标识":{"type":"string","description":"插件 id (目录名)"}},"required":["标识"]})js",
  "?标识=插件id", OP_UI | OP_OPS, OpPluginCfgGet },
{ "set_plugin_config", "/plugin-config", "改一个插件的配置", "提示与集成",
  "批量写目标插件的配置键值 (值一律字符串形, 布尔/整数也收, 会归一)。**任一键不认识或值非法 = 整批拒绝** (一个都不落), 回执点名问题键与原因 —— 先 get_plugin_config 现取键名, 别猜。全过 = 原子落盘 + 通知目标插件 (导出了 OnConfigChanged 的即时生效; 没导出/启动期读取的项如端口要重启程序)。这是持久设置 —— 动之前先征得用户同意。",
  R"js({"type":"object","properties":{"标识":{"type":"string","description":"插件 id (目录名)"},"设置":{"type":"object","description":"{\"键\":\"值\",…} 键名以 get_plugin_config 现取为准"}},"required":["标识","设置"]})js",
  " -H 'X-Action: 1' -d '{\"标识\":\"插件id\",\"设置\":{\"键\":\"值\"}}'", OP_WRITE | OP_UI | OP_OPS, OpPluginCfgSet },
{ "list_catalog", "/catalog", "列皮肤与语言", "外观与设置",
  "可换的皮肤名清单 + 可切的界面语言清单。改外观走 set_settings 的 皮肤/语言 键, 名字必须取自这里 (未知名会被整体拒绝)。",
  R"js({"type":"object","properties":{}})js",
  "", 0, OpCatalog },
{ "get_doc", "/text", "取说明正文", "提示与集成",
  "取文档全文: api=本接口清单 | api/toc=接口说明小节目录 | syntax=检索语法与当下可用字段/分类 (现采) | sql=引擎内置 SQL 指南 | lua=引擎内置 Lua 提示词合集 | filter=文件分类词典。写 SQL/Lua 前先取对应那篇, 别凭记忆猜语法。",
  R"js({"type":"object","properties":{"篇":{"type":"string","enum":["api","api/toc","syntax","sql","lua","filter"]}}})js",
  "?篇=syntax", 0, OpDoc },
{ "take_screenshot", "/shot", "截窗口画面", "屏幕现状",
  "把某一窗此刻的画面截下来 (PNG)。**全程后台抓帧, 不激活窗口、不抢前台焦点** (用户在别的程序里打字不受影响): 可见窗 (含被遮挡/在后台) 由宿主后台取帧, 窗口一动不动; 托盘/最小化/隐藏的窗宿主若支持临时亮相 (不激活) 就同步重绘一帧再抓, 抓完原样还原, 不支持则明确报错。shot=1 回 base64 (MCP 侧折成原生 image 内容块, 不塞进文本); 要落到文件用 shot=file + shot_path + 请求头 X-File-Save: 1, 需要插件设置「允许截图落盘」(默认关, 与「允许改磁盘」「允许 GIF 录屏落盘」是三道各管各的闸) —— 只写 .png 且不覆盖已存在的文件。**这是单帧截图; 要录一段操作演示用 record_gif_start / record_gif_stop (另一道闸, 恒回 .gif 文件路径, 不内嵌 base64)**。目标=设置窗 时截的是设置窗单例 (要先 settings_window 打开; 窗口 参数忽略); 目标=商城窗 截插件商城窗单例 (要先 market_window 打开, 看插件列表/详情页改动结果用)。**要发给外部/写进交付物时带 打码=true (mask 同名)**: 缺省图里带着用户的文件名与上级目录。「打码=true」= 名称+文件夹+搜索框+侧栏目录树 (最容易漏的四处); 想细挑就点名, 列名任意中文都认 (「名称」就是文件名/目录名, 与「文件名」「目录名称」等价; 见 get_window_layout 的列清单), 如 [\"名称\",\"文件夹\",\"搜索框\",\"侧栏\"]; 要全遮用 \"全部\", 要彻底不看内容用 \"整窗\"。打码只动像素, 回执里的路径/名称数据照旧真实。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"目标":{"type":"string","enum":["搜索窗","设置窗","商城窗"],"description":"缺省 搜索窗 (按 窗口 令牌); 设置窗/商城窗 = 截对应单例"},"shot":{"type":"string","enum":["1","file"],"description":"1=base64 内嵌 (默认), file=写文件"},"shot_path":{"type":"string","description":"shot=file 的保存路径"},"打码":{"type":["boolean","string","array"],"description":"隐私打码。\n**缺省不打码** —— 图/录像会带着用户真实文件名与上级目录；往外发、贴给别人、写进交付物时务必给。\n\n【三种写法 · 挑一种】\n① 打码: true —— 常用档，一次遮住最容易漏的四块：「名称」列 +「文件夹」列 +「搜索框」+「侧栏目录树」。不知道选什么就用这个。\n② 点名单项 —— 列名**任意中文、由你自己给**（不设白名单）：[\"名称\",\"文件夹\",\"侧栏\"] (数组) 或 \"名称,文件夹\" (逗号串) 或 \"侧栏\" (单个)；只遮点名的项。\n③ 档位 —— \"全部\"/all = 所有可见列 + 搜索框 + 侧栏 + 预览 + 状态栏；\"全部列\" = 只遮所有可见列；\"整窗\" = 客户区整块遮死 (最保险，但画面不可读)。\n\n【能遮什么 · 任意列名都收】\n· 任何一列：列是用户自己在界面上配置、改名、增删的，所以这里**没有固定名单** —— 你说得出中文列名就能遮。常用列：「名称」「文件夹」「别名」「大小」「评分」「修改时间」「创建时间」「访问时间」「属性」「统计结果」；用户自己加的列（如「标签」）同样认。\n· **「名称」= 搜索结果里那一条的文件名（目录就是目录名），与「文件名」「目录名称」是同一列**，三种说法完全等价。\n· 匹配规则：列标题、字段键、同义说法、包含关系都命中 —— \"大小\" 命中「文件大小」，\"时间\" 命中「修改时间」，\"目录\" 命中「文件夹」。**一律写中文**：字段键恒为中文，用户把界面切成英文也不影响。\n· 不确定有哪些列 → 先调 get_window_layout，回包的 `list.columns` 里给出每个可见列的 标题+字段，照抄一个名字即可。\n· 面板（不随视图变）：「搜索框」框里输入的关键词（往往就是文件名或路径片段）、「侧栏」左侧目录树与盘符（目录结构）、「预览」右侧预览面板的正文（直接露出文件内容）、「状态栏」底部提示与统计数字。\n\n【怎么遮 · 不影响什么】\n遮法 = 逐像素马赛克 (块内平均色): 还能看出有几行、哪块有内容、哪一行被选中，但一个字都认不出来。\n**只动图像像素，不动回执里的 path/name 数据** —— 那是调用方自己要的检索结果。\n按当前视图的真实列矩形遮：被隐藏的列自动跳过；图标/详情视图没有列几何，自动退回整块遮列表区。\n名字一个都对不上 = 直接报错并列出这扇窗「当前可见的列」，绝不静默当作没给；只对上部分 = 照遮 + 回执点名哪几个没遮。\n几何取自宿主 window.layout（与渲染同一套算法），所以遮罩与列严丝合缝；宿主太旧没这个 API 会报错拒绝，绝不\"假装遮了\"。设置窗/商城窗没有文件列表，给了也只回执说明、不遮像素。"}}})js",
  "", 0, OpShot },
{ "record_gif_start", "/gif-start", "开始录窗口 GIF", "屏幕现状",
  "把某扇窗的操作过程录成 GIF **文件** (只回文件路径, 绝不把几 MB 的录像 base64 塞进上下文)。"
  "start 立即回执并后台录制, 到 最大秒数 时录制线程**自动收尾落盘**, 不依赖你记得喊 stop; "
  "想提前取件就调 record_gif_stop。全程后台取帧 (Windows 直接抓窗口, Linux/macOS 编组到 UI 线程走宿主 capture), 不激活窗口、不抢前台焦点、不临时亮窗; "
  "托盘/最小化/隐藏的窗直接拒绝, 先用 window_command 的 show 唤起再录。"
  "**全程流式**: 每帧当场量化成帧级局部调色板 + LZW 编码追加写盘, 不攒帧; 画面没变时不写新帧, "
  "只把间隔累加到上一帧的延迟上 —— 静态期间文件不增长, 大小跟着「画面变化次数」走而不是时长。"
  "同一时刻进程内只允许一个录制会话 (已有会话会拒绝并给出现状)。必须先打开插件设置「允许 GIF 录屏落盘」"
  "(默认关, 与「允许截图落盘」「允许改磁盘」是分开的几道闸, 录像比单帧截图敏感)。"
  "保存路径强制 .gif、已存在或父目录不存在都拒绝、绝不覆盖。画质 1~10 对应输出最大宽 "
  "320/480/560/640/720/800/960/1080/1280/1600, 按窗口纵横比等比缩小且禁止放大; "
  "帧率 1~15 缺省 10; 最大秒数缺省取插件配置「最大录制秒数」, 超上限就地钳到上限并在回执明说, 下限 2 秒。"
  "start 这次调用本身被取消 (notifications/cancelled) 不影响已成立的录制会话。"
  "**录像里满是文件名与路径, 除非明确知道要原样画面, 否则带 打码=true**: 缺省不打码。"
  "「打码=true」= 名称+文件夹+搜索框+侧栏目录树; 也可点名如 [\"名称\",\"侧栏\"] (列名任意中文, "
  "「名称」就是文件名/目录名), 或用 \"全部\"/\"整窗\" (各项见 打码 参数说明)。"
  "打码在 start 时按当时的列表列矩形取一次几何, 之后逐帧马赛克; 录制中窗口尺寸变了 "
  "(用户拖窗/最大化) 会从那一刻起改为**整窗打码**并如实回报 (画面不可读, 但不漏文件名)。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer","description":"窗口令牌, 0 = 主窗 (缺省); 设置窗/商城窗忽略"},"目标":{"type":"string","enum":["搜索窗","设置窗","商城窗"],"description":"缺省 搜索窗"},"画质":{"type":"integer","description":"1~10, 缺省 6 → 输出最大宽 320/480/560/640/720/800/960/1080/1280/1600; 按窗口纵横比等比缩小, 禁止放大"},"帧率":{"type":"integer","description":"1~15, 缺省 10"},"最大秒数":{"type":"integer","description":"缺省取插件配置「最大录制秒数」; 超过上限钳到上限并在回执明说; 下限 2 秒; 到点自动收尾"},"保存路径":{"type":"string","description":"必填, 完整 .gif 文件路径 (别的扩展名会被换掉); 文件已存在 / 父目录不存在都拒绝, 绝不覆盖"},"打码":{"type":["boolean","string","array"],"description":"隐私打码。\n**缺省不打码** —— 图/录像会带着用户真实文件名与上级目录；往外发、贴给别人、写进交付物时务必给。\n\n【三种写法 · 挑一种】\n① 打码: true —— 常用档，一次遮住最容易漏的四块：「名称」列 +「文件夹」列 +「搜索框」+「侧栏目录树」。不知道选什么就用这个。\n② 点名单项 —— 列名**任意中文、由你自己给**（不设白名单）：[\"名称\",\"文件夹\",\"侧栏\"] (数组) 或 \"名称,文件夹\" (逗号串) 或 \"侧栏\" (单个)；只遮点名的项。\n③ 档位 —— \"全部\"/all = 所有可见列 + 搜索框 + 侧栏 + 预览 + 状态栏；\"全部列\" = 只遮所有可见列；\"整窗\" = 客户区整块遮死 (最保险，但画面不可读)。\n\n【能遮什么 · 任意列名都收】\n· 任何一列：列是用户自己在界面上配置、改名、增删的，所以这里**没有固定名单** —— 你说得出中文列名就能遮。常用列：「名称」「文件夹」「别名」「大小」「评分」「修改时间」「创建时间」「访问时间」「属性」「统计结果」；用户自己加的列（如「标签」）同样认。\n· **「名称」= 搜索结果里那一条的文件名（目录就是目录名），与「文件名」「目录名称」是同一列**，三种说法完全等价。\n· 匹配规则：列标题、字段键、同义说法、包含关系都命中 —— \"大小\" 命中「文件大小」，\"时间\" 命中「修改时间」，\"目录\" 命中「文件夹」。**一律写中文**：字段键恒为中文，用户把界面切成英文也不影响。\n· 不确定有哪些列 → 先调 get_window_layout，回包的 `list.columns` 里给出每个可见列的 标题+字段，照抄一个名字即可。\n· 面板（不随视图变）：「搜索框」框里输入的关键词（往往就是文件名或路径片段）、「侧栏」左侧目录树与盘符（目录结构）、「预览」右侧预览面板的正文（直接露出文件内容）、「状态栏」底部提示与统计数字。\n\n【怎么遮 · 不影响什么】\n遮法 = 逐像素马赛克 (块内平均色): 还能看出有几行、哪块有内容、哪一行被选中，但一个字都认不出来。\n**只动图像像素，不动回执里的 path/name 数据** —— 那是调用方自己要的检索结果。\n按当前视图的真实列矩形遮：被隐藏的列自动跳过；图标/详情视图没有列几何，自动退回整块遮列表区。\n名字一个都对不上 = 直接报错并列出这扇窗「当前可见的列」，绝不静默当作没给；只对上部分 = 照遮 + 回执点名哪几个没遮。\n几何取自宿主 window.layout（与渲染同一套算法），所以遮罩与列严丝合缝；宿主太旧没这个 API 会报错拒绝，绝不\"假装遮了\"。设置窗/商城窗没有文件列表，给了也只回执说明、不遮像素。"}},"required":["保存路径"]})js",
  " -H 'X-Action: 1' -d '{\"保存路径\":\"D:\\\\演示.gif\",\"画质\":6,\"帧率\":10,\"最大秒数\":30}'", OP_WRITE, GifStart },
{ "record_gif_stop", "/gif-stop", "结束录屏并取件", "屏幕现状",
  "停采集、补上 trailer 收尾, 回执给实际时长、采集帧数、去重跳过数、实际写入帧数、实际输出宽、帧率、"
  "文件大小和保存路径。无参数 (单会话, 不需要 id)。提前取件会等当前帧编码完再收尾 (容忍一个帧间隔 + "
  "编码耗时, 不为秒停牺牲落盘完整性)。若录制已到点自动结束, 会如实说明「录制已在 N 秒自动结束」"
  "并给同款文件信息 (最近一次结束的会话信息保留给晚到的 stop, 再往前的不追); "
  "既无进行中会话也无最近会话 = 人话报错。录制中窗口被隐藏导致的跳帧会注明帧数与原因; "
  "窗口句柄失效会提前收尾并在回执说明。",
  R"js({"type":"object","properties":{}})js",
  " -H 'X-Action: 1' -d '{}'", OP_WRITE, GifStop },
{ "read_clipboard", "/clipboard", "读剪贴板文字", "文件与剪贴板",
  "取剪贴板上的纯文本 (用户刚按 Ctrl+C 复制过路径时很有用)。",
  R"js({"type":"object","properties":{}})js",
  "", 0, OpClipGet },

{ "set_search", "/query", "改搜索框并搜索 (缺省整链替换)", "查询与胶囊",
  "把一条完整查询写进某一窗的搜索框并按需立即搜索。**缺省 = 整链替换**: 先摘掉链上全部旧胶囊再落词 —— 连续两次设不同条件不会再 AND 成恒空; **文字给空串 = 取消之前的搜索**: 清空整条查询链并按空词重搜, 上一次搜索 (含还在跑的慢查询) 就此作废 —— 想中止长查询就传空串, 不必等 超时毫秒。文字里可以写整条链: @分类:视频 @修改时间:昨天 报告 —— 宿主用与手打同一份切段判据长出胶囊。临时限定搜索范围就把 @路径:XXXX 写进文字 (随查询走的临时标签, 不改用户的『搜索范围』设置; 别为临时需求去改持久设置)。模式参数可切 wildcard|regex|sql|lua 或自定义模式名。确实要往现链上追加一颗才给 追加=true (= 旧的\"往框里打字\"语义, 旧胶囊全保留)。只改某一档胶囊的值用 toggle_chip (它保留链上其它一切), 别用整链替换去凑一颗。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"文字":{"type":"string","description":"整条查询, 含 @档:值 胶囊写法; 空串 = 清空整链 = 取消之前的搜索; 缺省 = 只换模式"},"模式":{"type":"string","description":"wildcard|regex|sql|lua 或自定义模式名"},"执行":{"type":"boolean","description":"false = 只填不搜 (默认 true)"},"追加":{"type":"boolean","description":"true = 往现链追加 (旧胶囊存活); 缺省 false = 整链替换"}}})js",
  " -H 'X-Action: 1' -d '{\"窗口\":0,\"文字\":\"@分类:视频 昨晚\"}'", OP_WRITE | OP_UI | OP_OPS, OpSetSearch },
{ "settings_window", "/settings-win", "设置窗操作 (打开/切页/关闭/查询/界面测试)", "外观与设置",
  "打开或前置设置窗口、直达某一页、关闭它、查它现在开没开在哪一页、取当前页控件矩形(布局)，或在窗内注入一次点击/滚轮/移动/输入/按键。设置**值**本身走 set_settings / get_settings (窗口设置与全局设置键值), 这里只管这扇窗本身。页名用中文短名, 不确定就先 操作=页名 现取 (不许猜)。**布局** 返回客户区逻辑坐标下的控件矩形与行标题/值，省去截图定位；表格编辑中根上带 `编辑单元格`（表格页/行/列/表头/文本/光标/选区），弹层打开时根上还带 `菜单`（活动自绘菜单的项/勾选/悬停/矩形）；**点击/滚轮/移动/输入/按键 是 MCP 测试专用**: 事件只注入设置窗内部 Qt 事件队列, 不移动真实鼠标、不抢前台; x,y 是客户区逻辑像素 (左上原点); 滚动后可用 操作=查 核对 滚动/最大滚动。",
  R"js({"type":"object","properties":{"操作":{"type":"string","enum":["打开","切页","关闭","查","页名","布局","点击","滚轮","移动","输入","按键"],"description":"缺省 打开; 布局=取当前页控件矩形; 点击/滚轮/移动/输入/按键 = MCP 测试注入, 不碰真实指针"},"页":{"type":"string","description":"分类中文短名 (打开/切页 用); 先 操作=页名 现取可用名"},"x":{"type":"integer","description":"客户区逻辑 x (点击/滚轮/移动)"},"y":{"type":"integer","description":"客户区逻辑 y (点击/滚轮/移动)"},"增量":{"type":"integer","description":"滚轮增量, 缺省 -120 = 向下; 120 = 向上"},"文字":{"type":"string","description":"输入: 要键入当前编辑框的文字 (先点表格单元格或规则/重建对话框输入框)"},"按键":{"type":"string","description":"按键: Esc/Enter/Tab/Backtab/Space/Backspace/Delete/Up/Down/Left/Right/Home/End/PageUp/PageDown/F1..F12"}}})js",
  " -H 'X-Action: 1' -d '{\"操作\":\"打开\",\"页\":\"外观\"}'", OP_WRITE | OP_UI | OP_OPS, OpSettingsWindow },
{ "market_window", "/market-win", "插件商城窗操作 (打开/直达详情/关闭/查询/界面测试)", "外观与设置",
  "打开/前置插件商城窗、直达某个插件的详情页 (= 用户点那张卡片)、关掉它、或查它现在开没开在哪个插件上。插件的启用开关与配置项都在这扇窗里: 操作前先打开它, 改完 take_screenshot 目标=商城窗 截图确认。启停与配置**值**本身走 plugin_enable / get_plugin_config / set_plugin_config (不靠点界面), 这里只管这扇窗与'用户亲眼看'的动线。**布局** 返回当前页控件矩形；弹层打开时根上还带 `菜单`（活动自绘菜单的项/勾选/悬停/矩形）。**点击/滚轮/移动/输入/按键 是 MCP 测试专用**: 事件只注入商城窗内部 Qt 事件队列, 不移动真实鼠标、不抢前台, 不占用用户的鼠标键盘; x,y 是客户区逻辑像素, 左上原点; 滚动后用 操作=查 核对 滚动/最大滚动。",
  R"js({"type":"object","properties":{"操作":{"type":"string","enum":["打开","关闭","查","布局","点击","滚轮","移动","输入","按键"],"description":"缺省 打开; 布局 = 当前页控件矩形; 点击/滚轮/移动/输入/按键 = MCP 测试注入, 不碰真实指针"},"标识":{"type":"string","description":"插件 id; 打开时给了 = 直达该插件详情页 (未知 id 会整条拒绝, 先 list_plugins 现取)"},"x":{"type":"integer","description":"客户区逻辑 x (点击/滚轮/移动)"},"y":{"type":"integer","description":"客户区逻辑 y (点击/滚轮/移动)"},"增量":{"type":"integer","description":"滚轮增量, 缺省 -120 = 向下; 120 = 向上"},"文字":{"type":"string","description":"输入: 要键入搜索框的文字 (会先自动聚焦搜索框)"},"按键":{"type":"string","description":"按键: 注入商城窗的按键名 (Escape/Return/Enter/Up/Down/Left/Right/Tab/Backspace/Delete/F1–F12; 单字符也可)"},"key":{"type":"string","description":"按键 的英文同义字段"}}})js",
  " -H 'X-Action: 1' -d '{\"操作\":\"点击\",\"x\":760,\"y\":32}'", OP_WRITE | OP_UI | OP_OPS, OpMarketWindow },
{ "toggle_chip", "/chip", "增删一颗胶囊的值", "查询与胶囊",
  "往某一档胶囊里加/去/换/查一个值 (分类/扩展名/路径/修改时间/大小/属性/排序/首字母…)。一颗胶囊内多个值用 | 连写 = 或, 所以连点两个分类是并集而不是两颗 AND 恒空。回包给处理后的值清单, 画选中态照它。**只动这一颗**: 链上其它胶囊与纯文字全保留 —— 要整条换掉用 set_search (它缺省整链替换), 两条别叠着调。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"档":{"type":"string","description":"档别名, 与手打 @档: 同一张识别表 (忽略大小写)"},"值":{"type":"string","description":"多值用 | 连写"},"增删":{"type":"string","enum":["切换","加","去","替换","查"],"description":"缺省 切换; 替换=整颗换掉, 查=只看不改"}},"required":["档"]})js",
  " -H 'X-Action: 1' -d '{\"档\":\"分类\",\"值\":\"视频\"}'", OP_WRITE | OP_UI | OP_OPS, OpToggleChip },
{ "set_scope", "/scope", "限定搜索到一组目录", "查询与胶囊",
  "以一组目录为本次搜索范围 (= 用户右键「搜索此文件夹」/Shift+Enter): 多目录用 | 并成一颗 @路径: 胶囊 (链上已有 @路径 胶囊则并入同一颗), 框内纯文字让位清空, 其它胶囊全保留, 随即重搜并记历史。**这是搜索框里的临时标签, 不动用户的『搜索范围』设置** —— 临时限定范围首选它 (或把 @路径:XXXX 写进 set_search 文字走整链替换), 别为临时需求去改持久设置。胶囊随查询链存活: 此后该窗搜索都限定在这些目录, 直到改链/清空, 用完记得还原。**目录=[] = 只撤临时范围**: 摘掉链上所有 @路径 胶囊并按剩余链重搜, 分类/时间/文件名等其它胶囊保留; 不要用 /query 空文字代替 (那会清整条链)。空串、空条目、只有分隔符的文本不是清空, 会回 400, 免得误传空值把范围条件悄悄摘掉。别用 追加 往已有路径胶囊的链上再拼一颗 @路径: —— 两颗会 AND 恒空。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"目录":{"type":"array","items":{"type":"string"},"description":"绝对路径数组; 不存在的条目跳过; 空数组 = 清空 @路径 胶囊并保留其它条件"}},"required":["目录"]})js",
  " -H 'X-Action: 1' -d '{\"目录\":[\"D:\\\\下载\"]}'", OP_WRITE | OP_UI | OP_OPS, OpSetScope },
{ "select_items", "/select", "点文件 / 滚动 / 展开", "列表与预览",
  "让用户屏幕上「选中这一行」: 替换|追加|移除|清空|全选 (按 文件ID 或 绝对路径)、区间 (行号)、移动 (步长/跳首末 = ↑↓ PgUp Home End)、展开 (SQL 聚合树的组行)。默认把目标行滚进视口并刷新预览面板 —— 与用户亲手点一下完全同形。回包给行号/焦点行/选中数/选中ID/首个目标的路径与名称。行号是当下显示序, 换一次排序就指到别的文件, 能给 ID 就给 ID。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"操作":{"type":"string","enum":["替换","追加","移除","清空","全选","区间","移动","展开"],"description":"缺省 替换"},"文件ID":{"type":"array","items":{"type":"integer"}},"路径":{"type":"array","items":{"type":"string"},"description":"按绝对路径寻址 (宿主现查索引换成 ID)"},"行":{"type":"integer","description":"区间/展开的首行 (0基)"},"行到":{"type":"integer"},"步长":{"type":"integer","description":"移动: ±行数, ±10≈翻页"},"跳到":{"type":"string","enum":["首","末"]},"扩选":{"type":"boolean","description":"移动时 = Shift+方向键那样从锚点扩选"},"滚动":{"type":"boolean","description":"缺省 true = 滚进视口"},"聚焦列表":{"type":"boolean","description":"缺省 true = 视同用户导航过列表 (Ctrl+A/C 归列表)"},"ID上限":{"type":"integer"}}})js",
  " -H 'X-Action: 1' -d '{\"路径\":[\"D:\\\\a.pdf\"]}'", OP_WRITE | OP_UI | OP_OPS, OpSelect },
{ "open_item", "/open", "打开 / 定位 / 属性", "列表与预览",
  "对某个条目做用户那三下: 打开 (= 双击/回车, 走关联程序, 含「继承管理员=关」时的降权打开)、定位 (= Ctrl+Enter 在资源管理器里选中它)、属性 (= Alt+Enter 系统属性框)。按 文件ID 或 绝对路径 寻址。**属性 这一下会等属性框关掉才回包** (系统模态, 用户不关就等到超时) —— 无人值守的自动化请避免用它, 或发了就准备好等。**打开可执行/脚本类扩展名 (exe/lnk/bat/ps1/scr/js/msi/reg…) 另有一道闸**: 「危险动作要确认」开着就弹宿主询问框要用户点头, 关着直接拒 (403) —— 文件名本身可能带着提示注入。目录与「定位」不受这道闸影响。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"文件ID":{"type":"integer"},"路径":{"type":"string"},"动作":{"type":"string","enum":["打开","定位","属性"],"description":"缺省 打开"}}})js",
  " -H 'X-Action: 1' -d '{\"动作\":\"定位\",\"路径\":\"D:\\\\a.pdf\"}'", OP_WRITE | OP_UI | OP_OPS, OpOpen },
{ "set_preview", "/preview", "预览面板开合与目标", "列表与预览",
  "开/关预览面板 (F4 同一条)、调预览宽度、或把预览目标换成某个文件 (= 选中它, 预览恒跟随选中集)。接管型预览面板 (如 AI 助手) 会正常让位/接管, 与用户点预览头一致。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"打开":{"type":"boolean"},"宽度":{"type":"integer","description":"像素 (宿主按可用宽收敛)"},"文件ID":{"type":"integer"},"路径":{"type":"string"}}})js",
  " -H 'X-Action: 1' -d '{\"打开\":true,\"宽度\":420}'", OP_WRITE | OP_UI | OP_OPS, OpPreview },
{ "set_settings", "/settings", "改设置 (即时生效+落盘)", "外观与设置",
  "写每窗设置或全局设置, 与设置页同一落点、改完立刻落盘。**改动跨重启长期生效, 不是会话临时态 —— 动持久设置前先征得用户同意, 临时调整用完考虑还原**。常用键: 视图, 预览, 预览宽度, 显示侧栏, 侧栏宽度, 皮肤, 页面缩放, 置顶, 语言, 搜索模式, 显示状态栏, 显示筛选框, 筛选框位置(0=不显示 1=标题栏 2=标题栏下方整条分类栏), 失焦行为, 鼠标打开, 默认选中; 全局: 双击Ctrl目标, 绘制引擎(重启生效)。一个未知键 = 整批拒绝, 不落半套。搜索范围不在本工具键里 (经 set_scope / run_url 改, 同样长期生效, 尤须慎重)。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"设置":{"type":"object","description":"每窗设置键值对"},"全局":{"type":"object","description":"进程级设置键值对"}}})js",
  " -H 'X-Action: 1' -d '{\"设置\":{\"皮肤\":\"dark\",\"视图\":\"details\"}}'", OP_WRITE | OP_UI | OP_OPS, OpSetSettings },
{ "window_command", "/window", "窗口动作与多窗口", "列表与预览",
  "某一窗: show 唤起 | dismiss 关闭/消失统一策略(=点关闭钮: 主窗藏托盘, 子窗真销毁) | minimize 最小化 | maximize 最大化 | restore 还原成普通尺寸 | hide 暂藏 | openSettings 开设置窗 | refresh 重新搜索(F5) | back/forward 搜索历史后退前进(Alt+←→)。不带窗口的: create 新建窗(名称=已存在的档案名, 空=新建空白窗) | ensure 按名取/建持久窗(新名字也建, 回传令牌) | move 按屏幕像素摆窗。",
  R"js({"type":"object","properties":{"操作":{"type":"string","enum":["show","dismiss","minimize","maximize","restore","hide","openSettings","refresh","back","forward","create","ensure","move"],"description":"中英文都认 (唤起/关闭|收起/最小化/最大化/还原/暂藏/设置窗/重搜/后退/前进/新建/取窗/摆放)"},"窗口":{"type":"integer"},"名称":{"type":"string","description":"create/ensure 的档案名: create 只认已存在的档案名 (空=新建空白窗); ensure 按名取/建 (新名字也建, 必填)"},"x":{"type":"integer"},"y":{"type":"integer"},"宽":{"type":"integer"},"高":{"type":"integer"}},"required":["操作"]})js",
  " -H 'X-Action: 1' -d '{\"操作\":\"ensure\",\"名称\":\"AI 专用窗\"}'", OP_WRITE | OP_UI | OP_OPS, OpWindowCmd },
{ "sort_view", "/view", "排序与视图", "列表与预览",
  "按列排序 (= 点表头; 排序态在结果对象上, 不落配置文件) 与切视图档位: **视图 只收英文码** dense(严密)|list(紧凑)|details(详情)|medium(中等)|large(大图标) —— 与 URL 协议 视图= 同一张表, 不认中文名。可排序列名问 list_fields (收中文列名如 文件大小, 不收 SQL 英文列名)。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"排序":{"type":"string","description":"列名 = list_fields 的 可排序列 里的值 (如 文件名/文件大小/修改时间), 未知名拒绝; 不收 SQL 英文列名"},"方向":{"type":"string","enum":["asc","desc","升","降"]},"视图":{"type":"string","enum":["dense","list","details","medium","large"],"description":"dense=严密 list=紧凑 details=详情 medium=中等 large=大图标"}}})js",
  " -H 'X-Action: 1' -d '{\"排序\":\"文件大小\",\"方向\":\"desc\"}'", OP_WRITE | OP_UI | OP_OPS, OpSortView },
{ "write_clipboard", "/clipboard", "写剪贴板文字", "文件与剪贴板",
  "把一段文字放上剪贴板 (= 用户右键「复制路径/复制名称」那一下), 会覆盖用户剪贴板上原有的东西。要复制文件本体用 clipboard_files。",
  R"js({"type":"object","properties":{"文本":{"type":"string"}},"required":["文本"]})js",
  " -H 'X-Action: 1' -d '{\"文本\":\"D:\\\\a.pdf\"}'", OP_WRITE | OP_UI | OP_OPS, OpClipText },
{ "clipboard_files", "/clipboard-files", "复制/剪切文件", "文件与剪贴板",
  "把文件以 CF_HDROP 放上剪贴板 (= Ctrl+C / Ctrl+X), 用户粘贴进资源管理器就是复制/移动。对象可给 文件ID/路径 (不给就用该窗当前选中集)。剪切还会在列表里灰显那一批。目标目录归用户, 本接口不代劳粘贴。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"操作":{"type":"string","enum":["复制","剪切"]},"文件ID":{"type":"array","items":{"type":"integer"}},"路径":{"type":"array","items":{"type":"string"}}}})js",
  " -H 'X-Action: 1' -d '{\"操作\":\"复制\",\"路径\":[\"D:\\\\a.pdf\"]}'", OP_WRITE | OP_UI | OP_OPS | OP_DANGER, OpClipFiles },
{ "show_toast", "/toast", "弹一句提示", "提示与集成",
  "在某一窗右下角弹一句 Toast (= 宿主自己那些提示同一条路)。类型 info|success|warn|error。改完界面给用户一句人话反馈, 别静默动手。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"文字":{"type":"string"},"类型":{"type":"string","enum":["info","success","warn","error"]}},"required":["文字"]})js",
  " -H 'X-Action: 1' -d '{\"文字\":\"已找到 128 个文件\"}'", OP_WRITE | OP_UI | OP_OPS, OpToast },
{ "set_sidebar", "/sidebar", "推侧栏分组", "提示与集成",
  "往左栏推本插件的分组模型 (全量替换; 推 [] = 清空)。项形状: {\"标识\",\"标题\",\"图标\",\"图标色\",\"徽标\",\"容量\",\"选中\"}。点击项会回到本插件的 OnCommand。",
  R"js({"type":"object","properties":{"分组":{"type":"array","description":"[{\"分组\":\"标题\",\"项\":[{\"标识\":\"x\",\"标题\":\"y\",\"徽标\":\"12\"}]}]}"}},"required":["分组"]})js",
  " -H 'X-Action: 1' -d '{\"分组\":[]}'", OP_WRITE | OP_UI | OP_OPS, OpSidebar },
{ "plugin_message", "/plugin-msg", "给别的插件发消息", "提示与集成",
  "点对点同步发给某个插件并拿回它的回复 (宿主中转, 发送方身份不可伪造); 不给 目标 就是广播 (不收回复)。载荷 ≤1MB 的 JSON。",
  R"js({"type":"object","properties":{"目标":{"type":"string","description":"插件标识 (先 list_plugins 查已启用; 文档示例名不代表本机存在)"},"载荷":{"type":"object"}}})js",
  " -H 'X-Action: 1' -d '{\"目标\":\"插件id\",\"载荷\":{\"问\":\"你在哪个窗\"}}'", OP_WRITE | OP_UI | OP_OPS, OpPluginMsg },
{ "list_datasets", "/datasets", "列出插件数据集", "数据集",
  "发现某个插件对外提供的数据集与完整 schema (字段/类型/单位/支持筛选/可排序字段/默认与最大条数/时间窗上限/示例), 只读。当前默认插件 disk-activity (磁盘活动) 提供 9 个数据集: overview 总览、processes 进程榜、directories 目录榜、files 文件榜、ledger_files 账本文件汇总、process_files 账本「进程→读写过哪些文件」、file_processes 账本「文件→哪些进程读写过」、alerts 异常行为提醒、timeseries 读写速率时间序列。底层走插件互操作 msg.send 的通用 dataset/1 协议, 其它插件实现同一协议后无需改本工具即可查询。",
  R"js({"type":"object","properties":{"插件":{"type":"string","description":"插件标识，缺省 disk-activity (磁盘活动)"},"数据集":{"type":"string","description":"可选: 只看某个数据集的 schema (如 processes)"}}})js",
  " -H 'X-Action: 1' -d '{\"插件\":\"disk-activity\"}'", OP_UI, OpDatasetList },
{ "query_dataset", "/dataset", "查询插件数据集", "数据集",
  "对 list_datasets 返回的只读数据集做一次查询, 返回 {ok,plugin,dataset,total,count,offset,limit,truncated,fields,rows,meta}。先调 list_datasets 看目标插件的数据集名称/字段名/单位/可排序字段/支持参数与示例; 未知参数或该数据集不支持的参数会明确报错。常用参数: dataset(必填); limit/offset 分页; range 时间窗秒数 (实时榜默认 60 最大 3600, 时间序列默认 60 最大 86400, 账本省略=全部保留记录); step 时间序列聚合步长秒; since/until Unix 秒历史窗口 (实时榜与账本); filter 路径/名称子串; pid 进程号; process 进程名子串; path 文件完整路径 (file_processes 必填); scope 目录/盘符前缀; kind 异常类型 0..5; sort+order (asc|desc, 字段须在数据集 sorts 内, 否则报错)。数据来自 ETW 实时统计/关联账本/异常快照, 全部有界返回; 账本受 65536 会话/12288 路径上限约束并如实报告在 meta。",
  R"js({"type":"object","properties":{"插件":{"type":"string","description":"插件标识，缺省 disk-activity"},"数据集":{"type":"string","description":"数据集名称 (先调 list_datasets 获取目标插件的数据集与 schema; 默认 disk-activity 提供 overview/processes/directories/files/ledger_files/process_files/file_processes/alerts/timeseries)"},"条数":{"type":"integer","description":"返回条数上限; 省略用数据集默认值, 超过 max_limit 会被压到上限并在 meta.limit_clamped 标出"},"偏移":{"type":"integer","description":"分页偏移, 缺省 0"},"范围秒":{"type":"integer","description":"统计时间窗秒数; 实时榜默认 60 上限 3600, 时间序列默认 60 上限 86400, 账本省略=全部保留记录"},"起始时间":{"type":"integer","description":"Unix 秒; 与 结束时间 组成历史窗口 (实时榜/账本支持)"},"结束时间":{"type":"integer","description":"Unix 秒; 缺省=当前"},"筛选":{"type":"string","description":"子串筛选: 进程榜匹配进程名/映像路径; 路径类匹配路径; 异常匹配标签/标题/描述/类型码"},"进程":{"type":"string","description":"进程名子串过滤 (processes/process_files/file_processes/alerts)"},"路径":{"type":"string","description":"路径匹配: file_processes 为必填的完整文件路径; 文件/目录/账本数据集为路径子串"},"范围":{"type":"string","description":"目录/盘符前缀过滤, 如 D:\\\\ 或 D:\\\\work"},"进程号":{"type":"integer","description":"精确 PID 过滤"},"种类":{"type":"integer","description":"alerts 类型: 0 句柄泄漏 / 1 读取后删除 / 2 跨目录删除 / 3 跨目录写入过多 / 4 批量改名 / 5 疑似勒索"},"排序":{"type":"string","description":"排序字段, 须属于该数据集 sorts; 支持 rd/wr/total 简写"},"方向":{"type":"string","enum":["asc","desc"],"description":"排序方向; 缺省按字段惯例 (数值降序, 名称/路径升序)"},"步长":{"type":"integer","description":"timeseries 聚合桶秒数; 省略自动选, 过大/过密会自动调整并在 meta 标出"}},"required":["数据集"]})js",
  " -H 'X-Action: 1' -d '{\"数据集\":\"processes\",\"条数\":10}'", OP_UI, OpDatasetQuery },
{ "modes_manage", "/modes", "搜索模式增删用", "查询与胶囊",
  "add 加一个运行时模式 (会话级, 不写配置文件) | remove 删自己加的 | apply 按模式执行搜索 (= 用户在药丸菜单点了它)。类型只认 wildcard|regex|sql|lua。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"操作":{"type":"string","enum":["add","remove","apply"]},"标识":{"type":"string","description":"remove/apply 吃的模式 id (看 list_modes)"},"名称":{"type":"string"},"类型":{"type":"string"},"模板":{"type":"string","description":"原样执行的查询"},"输入":{"type":"string","description":"apply 时预填的词"}},"required":["操作"]})js",
  " -H 'X-Action: 1' -d '{\"操作\":\"apply\",\"标识\":\"m1\"}'", OP_WRITE | OP_UI | OP_OPS, OpModesManage },
{ "run_url", "/url", "执行一条 URL 协议命令", "查询与胶囊",
  "把一条 snailsearch:// 当命令执行, 与外部投递同一份解析/应用实现 —— 界面能改的一切(外观/视图/缩放/排序/搜索范围/筛选/匹配开关/窗口尺寸位置/直达设置页/多段链 ms=)都在这里, 不必注册协议。**配置类参数 (force=all) 会落盘长期生效: 尤其 scope= 写的是持久的『搜索范围』设置 (与设置页同源、随档案持久化), 一旦设定持续限制此后所有搜索直到显式改回 —— 临时限定范围请改用 @路径:XXXX 胶囊 (set_search 文字 / set_scope), 别动用户设置; 真要改持久配置先征得用户同意**。四条差异: 目标窗=令牌(action/win/save/ql 忽略)、配置类参数要自己写 force=all、要用户确认的(hotkey/addmode/delmode)与 run(run= 参数或 snailsearch://run 动作) 一律拒。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"命令":{"type":"string","description":"snailsearch://… (缺前缀自动补)"}},"required":["命令"]})js",
  " -H 'X-Action: 1' -d '{\"命令\":\"snailsearch://search?q=*.log&view=details&force=view\"}'", OP_WRITE | OP_UI | OP_OPS, OpUrl },
{ "file_op", "/file-op", "文件动作 (改数据, 需开关)", "文件与剪贴板",
  "右键菜单那几项: delete 删除到回收站 | rename 改名(1 条 + 目标新路径) | move/copy 移动/复制到目标目录 | mkdir 建目录。对象给 路径/文件ID, 不给就用该窗当前选中集。三道闸: ① 插件设置「允许改磁盘」要开 (默认关); ② 配了「允许操作的目录」时源与目标都得落在清单里; ③「危险动作要确认」开着 (默认开) 就弹宿主询问框, 把归一后的真实路径摆给用户, 他点「执行」才动手 —— 取消 = 什么都没发生, 回 403。",
  R"js({"type":"object","properties":{"窗口":{"type":"integer"},"操作":{"type":"string","enum":["delete","rename","move","copy","mkdir"]},"路径":{"type":"array","items":{"type":"string"}},"文件ID":{"type":"array","items":{"type":"integer"}},"目标":{"type":"string","description":"delete/mkdir/rename=完整路径; move/copy=目标目录"}},"required":["操作"]})js",
  " -H 'X-Action: 1' -d '{\"操作\":\"delete\",\"路径\":[\"D:\\\\旧文件.txt\"]}'", OP_WRITE | OP_UI | OP_DANGER, OpFileOp },
{ "set_alias", "/alias", "设置别名", "文件与剪贴板",
  "给某个条目写别名 (右键「设置别名」同一条), 别名参与检索; 传空 = 删掉这条别名。要按别名搜得到还得开「别名」字段 (看 list_fields)。",
  R"js({"type":"object","properties":{"文件ID":{"type":"integer"},"路径":{"type":"string"},"别名":{"type":"string","description":"空 = 删除别名"}}})js",
  " -H 'X-Action: 1' -d '{\"路径\":\"D:\\\\项目\",\"别名\":\"工作区\"}'", OP_WRITE | OP_OPS, OpAlias },
{ "exit_app", "/exit", "退出整个程序", "程序控制",
  "让蜗牛快搜主进程退出, 省掉外部 taskkill 命令行。强制=true(缺省) = 600ms 后 TerminateProcess 自杀, **不保存数据库** (开发想要干净进程、下次冷启动复现问题就用这个); 强制=false = 与托盘「退出程序」同一条正常退出, aboutToQuit 里 SaveOnExit 落盘后关引擎。先回包再退出: 拿到 ok 后 600ms 进程才消失, 别立刻复用这条连接。",
  R"js({"type":"object","properties":{"强制":{"type":"boolean","description":"缺省 true: 直接结束进程, 不保存数据库; false: 正常退出并保存"}}})js",
  " -H 'X-Action: 1' -d '{\"强制\":true}'", OP_WRITE, OpExit, kOutExit },
{ "save_database", "/save-db", "立即保存数据库", "程序控制",
  "把当前内存索引立刻落盘 (与退出保存同一条 SaveSnapshot: 暂停同步→Save→恢复), 回包给耗时、库文件大小与 mtime。加载/扫描中拒绝, 不写半成品; 共享库窗口只读不代存。做破坏性试验前先存一份, 或改完数据想立刻落盘时用。",
  R"js({"type":"object","properties":{}})js",
  " -H 'X-Action: 1' -d '{}'", OP_WRITE, OpSaveDatabase },
{ "rebuild_index", "/rebuild", "重建索引 (会清库)", "程序控制",
  "**破坏性**: 与设置-索引页「重建索引」同一条: 停同步→销毁结果对象→清库→删旧库文件→按字段重放→异步扫描。必须先传 确认=true (防误清库)。盘符缺省 = 当前可索引盘 (显式卷根, 标准权限走目录递归); 字段缺省同重建卡: 评分/大小/修改/别名开, 创建/访问/属性关。调用先验路径再清库, 路径不存在直接拒; 返回后异步扫描, 用 get_stats 看 state/scan_progress。",
  R"js({"type":"object","properties":{"确认":{"type":"boolean","description":"必须 true, 否则拒绝"},"盘符":{"type":"array","items":{"type":"string"},"description":"卷根或目录; 缺省 = 当前可索引盘"},"字段":{"type":"object","description":"文件评分/文件大小/修改时间/创建时间/访问时间/文件属性/别名 的布尔开关"}},"required":["确认"]})js",
  " -H 'X-Action: 1' -d '{\"确认\":true}'", OP_WRITE | OP_UI | OP_OPS, OpRebuildIndex },
{ "get_process_info", "/process", "进程与宿主体检", "程序控制",
  "一次取齐: pid、平台、是否提权、运行时长、exe/cwd/命令行、软件版本与引擎版本、引擎状态与文件数、库路径/大小/mtime、工作集与私有内存、句柄数、线程数、崩溃报告目录; Windows 另有 GDI/USER 对象。Linux/macOS 的提权判定是 euid==0，内存/句柄/线程分别走 /proc 或 Mach/libproc。查内存/句柄泄漏、确认当前是不是管理员/root 进程、定位库文件用。",
  R"js({"type":"object","properties":{}})js",
  "", 0, OpProcessInfo },
{ "restart_app", "/restart", "退出并自动重启", "程序控制",
  "先拉起一个延迟引导，再退出当前进程: 强制=false(缺省) 走正常退出会保存数据库; 强制=true 不保存直接重启 (干净进程)。回包先给 ok, 约 5s 后才换进程; 新实例由引导在旧进程退出后启动。Windows 用 cmd+ping 定时；Linux/macOS 用 fork+exec，子进程先关掉继承的监听/库句柄再 exec，避免新实例抢不到端口。",
  R"js({"type":"object","properties":{"强制":{"type":"boolean","description":"缺省 false = 保存后重启; true = 不保存直接重启"}}})js",
  " -H 'X-Action: 1' -d '{\"强制\":false}'", OP_WRITE, OpRestartApp },
{ "crash_reports", "/crashes", "列崩溃报告", "程序控制",
  "列崩溃取证目录 (Windows %LOCALAPPDATA%\\蜗牛快搜\\crash; Linux $XDG_STATE_HOME/蜗牛快搜/crash 或 ~/.local/state/蜗牛快搜/crash; macOS ~/Library/Logs/蜗牛快搜/crash; XJS_QT_CRASH_DIR 可覆盖) 下的 snailqt_crash_*.txt, 按时间倒序; 传 读取=文件名 返回报告全文 (Windows UTF-16LE、POSIX UTF-8 自动识别, 超过 256KB 截断并标 truncated)。排查宿主崩溃、看崩溃阶段/栈用。",
  R"js({"type":"object","properties":{"条数":{"type":"integer","description":"最多列几条, 缺省 10"},"读取":{"type":"string","description":"报告文件名 (basename), 返回 text"}}})js",
  "", 0, OpCrashReports },
};
const int kOpsCount = (int)(sizeof(kOps) / sizeof(kOps[0]));

const OpDef* FindOp(const char* name)
{
    if (!name || !*name) return nullptr;
    for (int i = 0; i < kOpsCount; i++)
        if (!strcmp(kOps[i].name, name)) return &kOps[i];
    return nullptr;
}

const OpDef* FindOpByPath(const char* path, bool wantWrite)
{
    if (!path) return nullptr;
    const OpDef* fallback = nullptr;
    for (int i = 0; i < kOpsCount; i++) {
        const OpDef& op = kOps[i];
        const size_t n = strlen(op.path);
        if (strncmp(op.path, path, n) != 0) continue;
        if (path[n] != '\0' && path[n] != '/' && strcmp(path + n, ".json") != 0) continue;
        const bool isWrite = (op.flags & OP_WRITE) != 0;
        if (isWrite == wantWrite) return &op;
        if (!fallback) fallback = &op;    /* 只有一条时也要能命中 (GET 打写端点 → 由 HandleOp 报"请用 POST") */
    }
    return fallback;
}

/* 唯一的闸门落点: REST 与 MCP 都走这一条, 参数拼错、开关缺、宿主 API 缺, 三条路的说法一模一样 */
int RunOp(const OpDef* op, const Args& a, std::string* out, std::string* err)
{
    if (!op || !op->fn) { *err = "没有这个操作"; return 404; }
    if (!a.OnlyKnown(OpKeys(op), err)) return 400;
    if (!g_engine) { *err = "引擎句柄不可用 (程序还没起完?)"; return 503; }
    if ((op->flags & OP_OPS) && !g_opsAllow)
        return Denied(err, std::string("「") + op->name + "」属于界面操作, 但插件设置「允许界面操作」现在是关的 —— "
                           "在 设置-插件-MCP 服务 里打开它 (这条不动磁盘, 只动界面)");
    if ((op->flags & OP_DANGER) && !g_diskAllow)
        return Denied(err, std::string("「") + op->name + "」会改到文件本体或把文件放上剪贴板, 需要插件设置「允许改磁盘」"
                           "(默认关) —— 用户确认后在 设置-插件-MCP 服务 里打开");
    const std::string miss = MissingApiText(op, a);
    if (!miss.empty()) { *err = miss; return 503; }
    return op->fn(a, out, err);
}
