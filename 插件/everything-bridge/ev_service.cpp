/*
 * ev_service.cpp — 「everything兼容服务」插件: 服务端接线 + IPC 收发 + 插件导出面
 *
 * 做什么 (第三方文件管理器 那类程序眼中的样子):
 *   ① 进程里常驻两只**顶层**窗: 服务窗 EVERYTHING_TASKBAR_NOTIFICATION (FindWindow
 *      找到它就认为 该协议 在跑), 以及搜索窗代理 "EVERYTHING" (SDK 里 500-518
 *      状态查询与 WM_COMMAND 菜单命令都发给后者)。必须是顶层窗: message-only 窗
 *      (HWND_MESSAGE) 不会被 FindWindow 枚举到。
 *   ② 服务窗接 EVERYTHING_WM_IPC 的版本/索引状态查询、WM_COPYDATA 的 QUERY/QUERY2
 *      (A/W 四型)、运行次数 (GET/SET/INC)、命令行; 启动时广播 EVERYTHING_IPC_CREATED。
 *   ③ 查询不占宿主 UI 线程: WndProc 只把请求深拷贝进队列即返回, 专用工作线程
 *      翻译语法 → 直连引擎跑一条独立结果对象 → 按 LIST/LIST2 打包 → SendMessageTimeout
 *      发回对方指定的 reply_hwnd。
 *
 * 硬纪律:
 *   - 引擎查询只碰插件自己 xjs_result_Create 出来的**私有结果对象**, 不改用户窗口
 *     的搜索词/搜索模式/结果集 (命令行请求除外, 那是用户主动要打开搜索窗)。
 *   - 回复按对方给的 reply_copydata_message 原样回填 dwData; 一次查询只回一次包。
 *   - 查询串/长度/偏移全部来自别的进程 = 外部输入, 一律按 cbData 做边界校验。
 *   - 两只窗都拦 WM_CLOSE: 外部程序发来的"退出"不能把服务窗关掉 (宿主关闭 = 隐藏托盘,
 *     更不该由第三方程序决定)。对方发的 EXIT / TRAY_EXIT 也只映射到"隐藏", 不真退出。
 *
 * 跨完整性 (UIPI): 本程序默认提权, 第三方文件管理器多半是中等完整性。低→高的
 * WM_COPYDATA 与 WM_COMMAND 默认被拦, 所以窗口建好后必须逐窗放行 (宿主自身的 URL
 * 协议通道也是这个口径)。高→低回包不受限。
 *
 * 禁用/重新启用: 宿主禁用插件不卸载 DLL、不重跑 Init (SDK 契约), 所以窗口**不销毁**,
 * 只把服务闸拨成关; 下一次窗口收到消息时探一次 config.get (它过宿主启用闸) 判断
 * 是否已经重新启用, 是则自己恢复并重新广播上线。不依赖"有没有 OnEnabled 回调"。
 *
 * 引擎限制 (做不了 / 故意不做, 详见 说明.md):
 *   全库重建/保存数据库/安装卸载快捷方式、文件列表(.efu)、书签、按运行次数与
 *   最近变更排序、忽略标点/空白/变音的文本归一化、退出宿主、作用于"对方选中项"
 *   的文件操作菜单命令。这些一律回 0 或如实回落, 绝不假装做成了。
 */
#include "ev_common.h"
#include "ev_internal.h"

#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"

#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <unordered_map>
#include <map>
#include <stdexcept>

#pragma comment(lib, "user32.lib")

namespace {

/* ==================== 进程级状态 ==================== */

XjsPluginCtx*             g_ctx     = NULL;
const XjsPluginHost*      g_host    = NULL;
XjsApiConfigGet           g_cfgGet  = NULL;
XjsApiSettingsGet         g_setGet  = NULL;
XjsApiSettingsSet         g_setSet  = NULL;
XjsApiWindowCmd           g_winCmd  = NULL;
XjsApiWindowCreate        g_winNew  = NULL;
XjsApiSettingsWindow      g_setWin  = NULL;
XjsApiNlSentence          g_nlSentence = NULL;  /* 宿主 @一句话 拆句器 (任意线程可调; 旧宿主 = NULL) */

HWND                      g_hwnd      = NULL;   /* 服务窗 */
HWND                      g_clientHwnd= NULL;   /* 搜索窗代理 */
UINT                      g_created   = 0;
HANDLE                    g_doneEv    = NULL;
xjs_engine*               g_engine    = NULL;
xjs_result*               g_res       = NULL;

volatile LONG             g_serviceOn = 1;      /* 0 = 插件被禁用 */
volatile LONG             g_服务窗就绪 = 0;
volatile LONG             g_stopping  = 0;
volatile LONG             g_failFp    = 0;      /* 编译失败的搜索指纹 (0 = 没有) */
volatile LONG             g_statQuery = 0;
volatile LONG             g_statReply = 0;
volatile LONG             g_statFail  = 0;
volatile LONG             g_statSentence = 0;   /* 走宿主 @一句话 拆句器成功回包的次数 */

/* 搜索窗状态 (WM_COMMAND 改, 查询入队时快照; 只影响后续查询) */
volatile LONG             g_clientFlags  = 0;   /* EVERYTHING_IPC_MATCH* */
volatile LONG             g_clientFilter = 0;   /* EVERYTHING_IPC_FILTER_* */
volatile LONG             g_clientSort   = EVERYTHING_IPC_SORT_NAME_ASCENDING;

std::thread               g_广播线程;
std::mutex                g_广播锁;
std::condition_variable   g_广播唤醒;
bool                      g_待广播 = false;

std::thread               g_worker;
std::mutex                g_qMx;
std::condition_variable   g_qCv;
std::deque<EvRequest>     g_q;
unsigned long long        g_seq       = 0;
std::unordered_map<HWND, unsigned long long> g_lastSeq;  /* 同一回复窗只认最后一次查询 */
std::wstring              g_lastError;      /* g_qMx 护 */
std::string               g_lastDiag;       /* 最近一次查询诊断 (UTF-8), g_qMx 护 */
std::string               g_lastFailJson;   /* 引擎 FAILED 回调给的 errorJson, g_qMx 护 */
std::deque<std::pair<std::wstring, int>> g_命令行队列;   /* 只在 UI 线程读写 */

/* ==================== IPC3 的"不重新搜索" (上一轮结果复用) ====================
   官方 SDK 的注释写得很死: Everything3_GetResults "不做新搜索也不做新排序",
   Everything3_Sort "不做新搜索"。真服务端那侧的结果列表是常驻的, 取视口只是读内存;
   我们每一轮的结果本来就物化在私有结果对象 g_res 里, 所以同一条查询换视口时
   不必再提交引擎 —— 实测差值是 1.5-1.8s/次 变成 ~2ms/次 (462 万行、按路径排序的浏览态)。

   判据只有一个: **实际提交给引擎的那条查询文本 (SQL 或多重搜索链) 与上一轮逐字相同**,
   且**名称序处置与上一轮一致** (见 RunEngineCore 的 sortKey: 对方点名名称序时本轮的目标序
   必须就是上一轮物化时那把序, 没点名则引擎序自上一轮起没人动过、顺序必然一致)。
   翻译写法、索引字段开关、搜索标志任何一处变了, 串就不同, 自然回到全量。
   结果对象被别的查询盖过 (指纹不再是这一轮) 也回到全量。
   条数漂移 (期间建了/删了文件) 时不拿旧目录数硬回, 同样回到全量 —— 宁可慢, 不谎报。

   这几个变量只被唯一工作线程读写 (两条路线共用它), 不需要锁。 */
std::string          g_lastRunSql;      /* 上一轮实际提交的查询文本 */
int                  g_lastRunType = 0; /* 上一轮的 keywordType */
unsigned long long   g_lastRunFp   = 0; /* 上一轮的搜索指纹 */
std::string          g_lastRunSort = "-"; /* 上一轮的名称序处置键 ("-" = 没动手, 引擎返回序) */
int                  g_lastRunTotal = 0;
int                  g_lastRunDirs  = -1;
bool                 g_lastRunValid = false;

/* ==================== 宿主小工具 ==================== */

void Log(int level, const std::string& s) {
    if (g_host && g_host->Log && g_ctx) g_host->Log(g_ctx, level, s.c_str());
}

void Toast(const std::wstring& w, int type) {
    if (g_host && g_host->Toast && g_ctx)
        g_host->Toast(g_ctx, 0, EvUtf16ToUtf8(w).c_str(), type);
}

bool IsSpace(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }
void BroadcastCreated();   /* 定义在服务窗一节; ServiceProbe 要用 */
LRESULT CALLBACK EvWndProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK EvClientWndProc(HWND, UINT, WPARAM, LPARAM);

void NoteError(const std::wstring& w) {
    { std::lock_guard<std::mutex> lk(g_qMx); g_lastError = w; }
    Log(2, EvUtf16ToUtf8(w));
}

/* 最近一次查询的诊断落盘 (覆盖写 %TEMP%\everything-bridge-diag.txt, UTF-8)。
   第三方程序说"搜不到/t条数为 0"时, 光看界面是查不出原因的: 到底是翻译出的 SQL
   有问题、还是引擎拒了、还是压根没跑。把每次回包前的诊断留一份, 一条命令就能定位。
   文件很小 (几 KB), 每次查询覆盖, 不留历史。 */
void DumpDiag(const std::string& text) {
    wchar_t tmp[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, tmp)) return;
    std::wstring p(tmp);
    p += L"everything-bridge-diag.txt";
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, text.data(), (DWORD)text.size(), &wr, NULL);
    CloseHandle(h);
}

/* 宿主输出口 (PluginBufOut) 在缓冲不够时**只写前 cap 字节**, 不报"还差多少" —— 用固定
   小缓冲读 JSON, 一旦超长就拿到半截串: 后半段的键全部读不到, 于是"记录查询日志"这类开关
   会静默变回默认值。所以一律两步读 (先 NULL 问长度, 再按长度要全)。 */
static bool ReadJsonApi(int (XJS_PLUGIN_CALL* fn)(XjsPluginCtx*, char*, int), std::string* out) {
    if (!fn || !g_ctx || !out) return false;
    out->clear();
    const int need = fn(g_ctx, NULL, 0);
    if (need < 0) return false;
    if (need == 0) return true;
    if (need > 64 * 1024) return false;        /* 明显异常: 当成读不到, 用默认值 */
    out->assign((size_t)need, '\0');
    const int got = fn(g_ctx, &(*out)[0], need);
    if (got < 0) { out->clear(); return false; }
    if (got < need) out->resize((size_t)got);
    return true;
}

EvConfig ReadConfig() {
    EvConfig c;
    if (!g_cfgGet || !g_ctx) return c;
    std::string j;
    if (!ReadJsonApi(g_cfgGet, &j)) { c.enabled = false; return c; }
    c.enabled       = EvJsonBool(j, "启用服务", true);
    c.maxItems      = EvJsonInt (j, "单次返回上限", 100000);
    c.timeoutMs     = EvJsonInt (j, "查询超时毫秒", 10000);
    c.excludeHidden = EvJsonBool(j, "排除系统与隐藏文件", false);
    c.nameSortByRating = EvJsonBool(j, "名称序改按评分", true);
    c.logQuery      = EvJsonBool(j, "记录查询日志", false);
    c.runHistory    = EvJsonBool(j, "记录运行次数", true);
    c.sentenceEnabled  = EvJsonBool(j, "启用一句话搜索", true);
    c.sentenceAtCjk    = EvJsonBool(j, "把@中文也当一句话", true);
    c.sentenceFallback = EvJsonBool(j, "一句话失败时回退普通语法", false);
    std::string pref;
    if (EvJsonString(j, "一句话触发前缀", &pref) && !pref.empty() && pref.size() <= 64)
        c.sentencePrefix = pref;
    std::string ver;
    if (EvJsonString(j, "上报版本", &ver) && (ver == "1.4" || ver == "1.5")) c.reportVersion = ver;
    c.pipeEnabled = EvJsonBool(j, "启用命名管道服务", true);
    if (c.maxItems > EV_HARD_MAX_ITEMS) c.maxItems = EV_HARD_MAX_ITEMS;
    if (c.timeoutMs > 120000) c.timeoutMs = 120000;
    return c;
}

std::string SettingsJson() {
    std::string out;
    if (!g_setGet || !g_ctx) return out;
    const int need = g_setGet(g_ctx, 0, NULL, 0);   /* 两步读, 理由同 ReadJsonApi */
    if (need <= 0 || need > 64 * 1024) return out;
    out.assign((size_t)need, '\0');
    const int got = g_setGet(g_ctx, 0, &out[0], need);
    if (got < 0) { out.clear(); return out; }
    if (got < need) out.resize((size_t)got);
    return out;
}

/* 引擎的可选字段没注册时, SQL 里那一列可能根本不存在 —— 状态查询如实回答,
   翻译层也会据此跳过依赖该列的条件。 */
EvFields Fields() {
    EvFields f;
    if (!g_engine) return f;
    f.size   = xjs_db_IsFieldEnabled(g_engine, "文件大小") != FALSE;
    f.create = xjs_db_IsFieldEnabled(g_engine, "创建时间") != FALSE;
    f.modify = xjs_db_IsFieldEnabled(g_engine, "修改时间") != FALSE;
    f.access = xjs_db_IsFieldEnabled(g_engine, "访问时间") != FALSE;
    f.attrs  = xjs_db_IsFieldEnabled(g_engine, "文件属性") != FALSE;
    f.rating = xjs_db_IsFieldEnabled(g_engine, "文件评分") != FALSE;
    return f;
}

/* 引擎的盘表里逐个 "盘符" 条目比对 (不用 EvJsonRaw: 它只取第一个同名键,
   这里要遍历数组的每一项)。写法上容忍 `"盘符":"C:"` 与 `"盘符": "C:"` 两种排版,
   也不依赖整份 JSON 的键顺序 —— 引擎换字段名或加空格时, 这里不该跟着坏。 */
bool DriveIndexed(int index) {
    if (!g_engine || index < 0 || index > 25) return false;
    const char* j = xjs_db_GetDrivesJson(g_engine, 0);
    if (!j || !*j) return false;
    const std::string s = j;                       /* 引擎给的是内部管理指针, 先拷 */
    const std::string key = "\"盘符\"";
    const wchar_t want = (wchar_t)('A' + index);
    for (size_t k = s.find(key); k != std::string::npos; k = s.find(key, k + key.size())) {
        size_t p = s.find(':', k + key.size());
        if (p == std::string::npos) break;
        ++p;
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
        if (p >= s.size() || s[p] != '"') continue;
        ++p;
        if (p < s.size() && (wchar_t)towupper((unsigned char)s[p]) == want &&
            p + 1 < s.size() && s[p + 1] == ':')
            return true;                           /* "C:" 命中 */
        ++p;
    }
    return false;
}

bool ServiceProbe() {
    if (InterlockedCompareExchange(&g_stopping, 0, 0) != 0 ||
        InterlockedCompareExchange(&g_服务窗就绪, 0, 0) == 0) return false;
    const bool enabled = ReadConfig().enabled;
    const LONG previous = InterlockedExchange(&g_serviceOn, enabled ? 1 : 0);
    if (enabled && previous == 0) BroadcastCreated();
    return enabled;
}

void BroadcastCreated() {
    {
        std::lock_guard<std::mutex> lk(g_广播锁);
        if (!g_created || InterlockedCompareExchange(&g_stopping, 0, 0) != 0) return;
        g_待广播 = true;
    }
    g_广播唤醒.notify_one();
}

BOOL CALLBACK 广播到窗口(HWND hwnd, LPARAM message) {
    if (InterlockedCompareExchange(&g_stopping, 0, 0) != 0 ||
        InterlockedCompareExchange(&g_serviceOn, 0, 0) == 0) return FALSE;
    DWORD_PTR result = 0;
    SendMessageTimeoutW(hwnd, (UINT)message, 0, 0,
                        SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 200, &result);
    return TRUE;
}

void 广播线程入口() {
    for (;;) {
        UINT message = 0;
        {
            std::unique_lock<std::mutex> lk(g_广播锁);
            g_广播唤醒.wait(lk, [] {
                return g_待广播 || InterlockedCompareExchange(&g_stopping, 0, 0) != 0;
            });
            if (InterlockedCompareExchange(&g_stopping, 0, 0) != 0) break;
            message = g_created;
            g_待广播 = false;
        }
        if (ReadConfig().enabled) {
            // 逐窗发送才能在退出时中断广播，且不占用查询线程。
            EnumWindows(广播到窗口, (LPARAM)message);
        }
    }
}

/* ==================== 运行次数账本 (插件自有, 不写引擎索引) ====================
   该协议的 GET/SET/INC RUN_COUNT 是同步 SendMessage 返回值, 没有回包。
   引擎没有"运行次数"字段, 所以这份账本存在插件私有存储里 (一个键、按行文本),
   与另一个同类协议程序的运行历史互不相干 —— 这点必须在文档里说清楚。
   格式: 每行 `次数 \t 最近改动Unix毫秒 \t 完整路径` (Windows 路径不含制表符)。 */
struct RunEntry { DWORD count = 0; long long lastMs = 0; };
std::mutex                       g_runsMx;
std::map<std::wstring, RunEntry> g_runs;
bool                             g_runsLoaded = false;

std::wstring RunsKey(const std::wstring& path) { return EvLower(path); }

void RunsLoadLocked() {
    g_runsLoaded = true;
    if (!g_host || !g_host->StorageGet || !g_ctx) return;
    const int need = g_host->StorageGet(g_ctx, "运行次数", NULL, 0);
    if (need <= 0 || need > 4 * 1024 * 1024) return;
    std::vector<char> buf((size_t)need + 1, 0);
    const int got = g_host->StorageGet(g_ctx, "运行次数", buf.data(), (int)buf.size() - 1);
    if (got <= 0) return;
    buf[(size_t)got] = '\0';
    std::string data(buf.data(), (size_t)got);
    size_t pos = 0;
    while (pos < data.size()) {
        const size_t eol = data.find('\n', pos);
        const size_t end = (eol == std::string::npos) ? data.size() : eol;
        const std::string line = data.substr(pos, end - pos);
        pos = (eol == std::string::npos) ? data.size() : eol + 1;
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        RunEntry e;
        e.count  = (DWORD)strtoul(line.substr(0, t1).c_str(), NULL, 10);
        e.lastMs = (long long)strtoll(line.substr(t1 + 1, t2 - t1 - 1).c_str(), NULL, 10);
        const std::wstring path = EvUtf8ToUtf16(line.substr(t2 + 1).c_str());
        if (!path.empty()) g_runs[RunsKey(path)] = e;
    }
}

void RunsSaveLocked() {
    if (!g_host || !g_host->StorageSet || !g_ctx) return;
    std::string data;
    for (const auto& kv : g_runs) {
        const std::wstring& p = kv.first;
        if (p.find(L'\t') != std::wstring::npos || p.find(L'\n') != std::wstring::npos) continue;
        data += std::to_string((unsigned long long)kv.second.count);
        data += '\t';
        data += std::to_string((long long)kv.second.lastMs);
        data += '\t';
        data += EvUtf16ToUtf8(p);
        data += '\n';
    }
    g_host->StorageSet(g_ctx, "运行次数", data.data(), (int)data.size());
}

void EnsureRuns() {
    if (!g_runsLoaded) RunsLoadLocked();   /* 调用方已持 g_runsMx */
}

RunEntry RunsGet(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(g_runsMx);
    EnsureRuns();
    auto it = g_runs.find(RunsKey(path));
    return (it == g_runs.end()) ? RunEntry() : it->second;
}

void RunsSet(const std::wstring& path, DWORD count, bool recordTime) {
    std::lock_guard<std::mutex> lk(g_runsMx);
    EnsureRuns();
    RunEntry& e = g_runs[RunsKey(path)];
    e.count = count;
    if (recordTime) e.lastMs = EvNowUnixMs();
    RunsSaveLocked();
}

DWORD RunsInc(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(g_runsMx);
    EnsureRuns();
    RunEntry& e = g_runs[RunsKey(path)];
    if (e.count < 0xFFFFFFFFu) ++e.count;
    e.lastMs = EvNowUnixMs();
    RunsSaveLocked();
    return e.count;
}

void RunsClear() {
    std::lock_guard<std::mutex> lk(g_runsMx);
    EnsureRuns();
    g_runs.clear();
    RunsSaveLocked();
}

void RunsFlush() {   /* SAVE_RUN_HISTORY: 只落盘, 不清内存 */
    std::lock_guard<std::mutex> lk(g_runsMx);
    EnsureRuns();
    RunsSaveLocked();
}

/* ==================== 服务窗 / 搜索窗代理 ==================== */

void AllowUipi(HWND h) {
    /* 低完整性进程发来的这几条默认会被 UIPI 丢弃, 逐窗放行 (宿主 URL 通道同口径) */
    ChangeWindowMessageFilterEx(h, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(h, WM_COMMAND,  MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(h, EV_WM_IPC,   MSGFLT_ALLOW, NULL);
}

bool EnsureWindow(bool quiet) {
    if (g_hwnd && IsWindow(g_hwnd)) return true;

    /* 名字只有一个, 两个同名服务并存会让 FindWindow 挑谁变得不确定 —— 那是
       最难排查的一类"明明启用了却没生效"。先看清有没有别家在跑。 */
    if (FindWindowW(EV_WNDCLASS, NULL)) {
        if (!quiet) Toast(L"检测到另一个同类协议服务窗口 (另一个同类程序可能还在运行)。为避免互相抢查询，兼容服务没有接管；请退出那个程序后在插件详情页点「重新启动服务」。",
                          XJS_PLUGIN_TOAST_WARN);
        return false;
    }

    WNDCLASSW wc;
    if (!GetClassInfoW(GetModuleHandleW(NULL), EV_WNDCLASS, &wc)) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc   = EvWndProc;
        wc.hInstance     = GetModuleHandleW(NULL);
        wc.lpszClassName = EV_WNDCLASS;
        if (!RegisterClassW(&wc)) return false;
    }

    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, EV_WNDCLASS, L"", 0,
                             0, 0, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_hwnd) { NoteError(L"服务窗创建失败"); return false; }
    AllowUipi(g_hwnd);
    {
        std::lock_guard<std::mutex> lk(g_广播锁);
        if (!g_created) g_created = RegisterWindowMessageW(EV_CREATED_MSG);
    }
    InterlockedExchange(&g_服务窗就绪, 1);
    return true;
}

/* 搜索窗代理: SDK 里 500-518 与 WM_COMMAND 都发给 FindWindow("EVERYTHING",0)。
   它不影响服务窗的查询通道; 建不出来只记日志, 不让整个插件加载失败。 */
bool EnsureClientWindow() {
    if (g_clientHwnd && IsWindow(g_clientHwnd)) return true;
    if (FindWindowW(EV_CLIENT_WNDCLASS, NULL)) return false;   /* 别抢同名窗 */

    WNDCLASSW wc;
    if (!GetClassInfoW(GetModuleHandleW(NULL), EV_CLIENT_WNDCLASS, &wc)) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc   = EvClientWndProc;
        wc.hInstance     = GetModuleHandleW(NULL);
        wc.lpszClassName = EV_CLIENT_WNDCLASS;
        if (!RegisterClassW(&wc)) return false;
    }
    g_clientHwnd = CreateWindowExW(WS_EX_TOOLWINDOW, EV_CLIENT_WNDCLASS, L"", 0,
                                   0, 0, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_clientHwnd) return false;
    AllowUipi(g_clientHwnd);
    return true;
}

/* ==================== 引擎: 私有结果对象 ==================== */

/* 完成/失败回调: 只做两件事 —— 记下失败指纹、把等待方叫醒。
   **事件本身不是"完成"的判据**: 上一轮查询超时取消后, 引擎仍可能把它的 COMPLETE/FAILED
   回调迟到地投过来; 若拿事件当判据, 下一轮会在结果还没换入时就醒来, GetCount() 回 0,
   于是给对方一个空结果 (偶发"明明能搜到却什么都没有")。真判据 = xjs_result_IsCompleted(fp),
   失败判据 = g_failFp == fp。迟到事件最多让等待方多花一个 5ms 片。 */
int XJS_CALL EvOnComplete(void*, xjs_engine*, xjs_result*, int, const char*, BOOL) {
    if (g_doneEv) SetEvent(g_doneEv);
    return 0;
}

int XJS_CALL EvOnFailed(void*, xjs_engine*, xjs_result*, int fp, const char* errJson) {
    InterlockedExchange(&g_failFp, (LONG)fp);
    {   /* 回调在引擎线程, 诊断字符串由 g_qMx 护 */
        std::lock_guard<std::mutex> lk(g_qMx);
        g_lastFailJson = errJson ? errJson : "";
    }
    if (g_doneEv) SetEvent(g_doneEv);
    return 0;
}

/* 结果对象必须在引擎空闲态建; 扫描中建出来的会被永久定成文件名序 (SDK 红线) */
bool EnsureResult() {
    if (!g_engine) return false;
    if (g_res && xjs_result_IsEffective(g_res)) return true;
    if (xjs_db_GetEngineState(g_engine) != 0) return false;
    g_res = xjs_result_Create(g_engine);
    if (!g_res) return false;
    xjs_result_SetCallback(g_res, XJS_RESULT_EVENT_COMPLETE, (const void*)&EvOnComplete, NULL);
    xjs_result_SetCallback(g_res, XJS_RESULT_EVENT_FAILED,   (const void*)&EvOnFailed,   NULL);
    return true;
}

/* ==================== 结果条目 ==================== */

struct EvItem {
    std::wstring name, path, full, ext;
    DWORD             flags = 0;
    long long         size  = 0;
    unsigned long long ftCreate = 0, ftModify = 0, ftAccess = 0;
    DWORD             attrs = 0;
    DWORD             runCount = 0;
    unsigned long long ftRun = 0, ftRecent = 0;
};

/* 引擎的时间字段 = 13 位 Unix 毫秒; 该协议 / Windows 要的是 FILETIME
   (1601-01-01 起的 100 纳秒数)。 */
unsigned long long ToFileTime(long long unixMs) {
    if (unixMs <= 0) return 0;
    const long long nt = unixMs + 11644473600000LL;
    if (nt <= 0) return 0;
    return (unsigned long long)nt * 10000ULL;
}

/* HIGHLIGHTED_* 字段的标记格式: `*text*` = 高亮, `**` = 字面星号。
   按翻译层收集的字面片段做大小写不敏感定位; 正则/复杂通配的高亮做不到逐字精确,
   这里只标确定的字面段, 不猜。 */
std::wstring Highlight(const std::wstring& text, const std::vector<std::wstring>& terms) {
    if (text.empty()) return L"";
    std::vector<unsigned char> mark(text.size(), 0);
    for (const std::wstring& t : terms) {
        if (t.empty()) continue;
        for (size_t i = 0; i + t.size() <= text.size(); ++i) {
            if (!EvEqNoCase(text, i, t)) continue;
            for (size_t k = 0; k < t.size(); ++k) mark[i + k] = 1;
        }
    }
    std::wstring out;
    size_t i = 0;
    while (i < text.size()) {
        if (!mark[i]) {
            if (text[i] == L'*') out += L"**"; else out += text[i];
            ++i;
            continue;
        }
        out += L'*';
        while (i < text.size() && mark[i]) {
            if (text[i] == L'*') out += L"**"; else out += text[i];
            ++i;
        }
        out += L'*';
    }
    return out;
}

/* 引擎返回的是内部缓冲, 每个字段取回立刻转成自己的 std::wstring。
   want 按对方的 request_flags 逐项省掉不必要的取数 (大结果集差别很大)。 */
EvItem CollectItem(int fileId, DWORD want, bool runHistory) {
    EvItem it;
    const DWORD kStrMask = EVERYTHING_IPC_QUERY2_REQUEST_NAME |
                           EVERYTHING_IPC_QUERY2_REQUEST_PATH |
                           EVERYTHING_IPC_QUERY2_REQUEST_FULL_PATH_AND_NAME |
                           EVERYTHING_IPC_QUERY2_REQUEST_EXTENSION |
                           EVERYTHING_IPC_QUERY2_REQUEST_HIGHLIGHTED_NAME |
                           EVERYTHING_IPC_QUERY2_REQUEST_HIGHLIGHTED_PATH |
                           EVERYTHING_IPC_QUERY2_REQUEST_HIGHLIGHTED_FULL_PATH_AND_NAME |
                           EVERYTHING_IPC_QUERY2_REQUEST_RUN_COUNT |
                           EVERYTHING_IPC_QUERY2_REQUEST_DATE_RUN |
                           EVERYTHING_IPC_QUERY2_REQUEST_DATE_RECENTLY_CHANGED;
    if (want & kStrMask) {
        it.name = EvUtf8ToUtf16(xjs_db_GetName(g_engine, fileId));
        it.path = EvTrimSep(EvUtf8ToUtf16(xjs_db_GetParentDirectory(g_engine, fileId)));
        it.full = EvUtf8ToUtf16(xjs_db_GetPath(g_engine, fileId));
        it.ext  = EvUtf8ToUtf16(xjs_db_GetFileExt(g_engine, fileId));
    }
    const bool isDir = xjs_db_IsDir(g_engine, fileId) != FALSE;
    if (isDir) it.flags |= EVERYTHING_IPC_FOLDER;
    if (isDir && xjs_db_GetDriveRootId(g_engine, fileId) == fileId)
        it.flags |= EVERYTHING_IPC_DRIVE;
    if (want & EVERYTHING_IPC_QUERY2_REQUEST_SIZE)
        it.size = xjs_db_GetFileSize(g_engine, fileId);
    if (want & EVERYTHING_IPC_QUERY2_REQUEST_DATE_CREATED)
        it.ftCreate = ToFileTime(xjs_db_GetCreateTime(g_engine, fileId));
    if (want & EVERYTHING_IPC_QUERY2_REQUEST_DATE_MODIFIED)
        it.ftModify = ToFileTime(xjs_db_GetModifyTime(g_engine, fileId));
    if (want & EVERYTHING_IPC_QUERY2_REQUEST_DATE_ACCESSED)
        it.ftAccess = ToFileTime(xjs_db_GetAccessTime(g_engine, fileId));
    if (want & EVERYTHING_IPC_QUERY2_REQUEST_ATTRIBUTES)
        it.attrs = EvAttrsOf((DWORD)xjs_db_GetFileAttributes(g_engine, fileId), isDir);

    if (runHistory && !it.full.empty()) {
        const RunEntry e = RunsGet(it.full);
        it.runCount = e.count;
        it.ftRun    = ToFileTime(e.lastMs);
        /* 账本里"这一条最近一次被改动"的时间 = 最近一次运行/次数变更, 语义如实 */
        it.ftRecent = it.ftRun;
    }
    return it;
}

/* ==================== 打包 ==================== */

void PutBytes(std::vector<BYTE>& b, const void* p, size_t n) {
    if (n > EV_MAX_REPLY_BYTES - b.size()) throw std::length_error("IPC reply exceeds byte limit");
    if (n == 0) return;
    const BYTE* q = (const BYTE*)p;
    b.insert(b.end(), q, q + n);
}

void PutDword(std::vector<BYTE>& b, DWORD v) { PutBytes(b, &v, 4); }
void PutU64  (std::vector<BYTE>& b, unsigned long long v) { PutBytes(b, &v, 8); }

/* LIST2 的数据区是**紧凑字节流 (pack(1)), 字段之间没有任何对齐填充**。
   SDK 的 _Everything_GetRequestData 读完一个字符串后直接
       p += sizeof(DWORD); p += (len + 1) * sizeof(TCHAR);
   就到下一字段, 既不跳填充、也不按 4 字节取整。
   早期这里在每个字符串末尾补了 0~3 字节做 4 字节对齐, 于是它后面的
   LARGE_INTEGER size / FILETIME 日期 / DWORD 属性全体错位 —— 外部程序里
   显示成几百 GB 的大小、1601/1/1 或 7289 年的日期、属性被判成文件夹
   (2026-11-09 用户实锤)。**禁止再加回任何对齐**: 名字长度是奇数时数据区
   本来就会落在非 4 倍数的偏移上, x86/x64 的未对齐读取是允许的。
   v1 走的是绝对 name_offset/path_offset, 紧凑写同样正确。 */
/* withLen = v2 的字符串项要写 "DWORD 字符数 + 串 + NUL"; v1 只要 "串 + NUL" */
void PutStr(std::vector<BYTE>& b, const std::wstring& w, bool wide, bool withLen) {
    if (wide) {
        if (withLen) PutDword(b, (DWORD)w.size());
        PutBytes(b, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    } else {
        const std::string a = EvUtf16ToAnsi(w);
        if (withLen) PutDword(b, (DWORD)a.size());
        PutBytes(b, a.c_str(), a.size() + 1);
    }
}

void PutHead(std::vector<BYTE>& b, size_t off, DWORD v) {
    if (off + 4 <= b.size()) memcpy(&b[off], &v, 4);
}

/* ---------- v1: EVERYTHING_IPC_LIST ---------- */

std::vector<BYTE> BuildList1(const EvRequest& req, const int* ids, int n, int total, int dirCount) {
    std::vector<BYTE> b;
    const size_t head = offsetof(EVERYTHING_IPC_LISTW, items);   /* A/W 同布局 */
    const size_t itemSize = sizeof(EVERYTHING_IPC_ITEMW);
    b.resize(head + (size_t)n * itemSize, 0);

    DWORD numFolders = 0, numFiles = 0;
    for (int i = 0; i < n; ++i) {
        /* v1 只要 name/path, 传 NAME 位让 CollectItem 去取字符串那几列 */
        EvItem it = CollectItem(ids[i], EVERYTHING_IPC_QUERY2_REQUEST_NAME, false);
        const size_t itemOff = head + (size_t)i * itemSize;
        const DWORD nameOff = (DWORD)b.size();
        PutStr(b, it.name, req.wide, false);
        const DWORD pathOff = (DWORD)b.size();
        PutStr(b, it.path, req.wide, false);
        PutHead(b, itemOff + 0, it.flags);
        PutHead(b, itemOff + 4, nameOff);
        PutHead(b, itemOff + 8, pathOff);
        if (it.flags & EVERYTHING_IPC_FOLDER) ++numFolders; else ++numFiles;
    }

    /* totfolders/totfiles 用引擎分类统计给出的**全量**目录数 (与 LIST2/管道路线同一个尺子)。
       真 1.5.0.1423b 实测: 即使只回 5 条, 这两个字段也是整批的 12 / 155906 ——
       之前"结果被截断就留 0"的写法比参考服务端少给了信息, 状态栏会显示 0 个文件夹。
       统计出口坏了 (dirCount<0) 时才退回"只按本包能确证的部分"。 */
    DWORD totFolders = 0, totFiles = 0;
    if (dirCount >= 0) {
        const int dirs = (dirCount > total) ? total : dirCount;
        totFolders = (DWORD)dirs;
        totFiles   = (DWORD)(total - dirs);
    } else if (n == total) {
        totFolders = numFolders;
        totFiles   = numFiles;
    }
    PutHead(b,  0, totFolders);
    PutHead(b,  4, totFiles);
    PutHead(b,  8, (DWORD)total);
    PutHead(b, 12, numFolders);
    PutHead(b, 16, numFiles);
    PutHead(b, 20, (DWORD)n);
    PutHead(b, 24, req.offset);
    return b;
}

/* ---------- v2: EVERYTHING_IPC_LIST2 ---------- */

std::vector<BYTE> BuildList2(const EvRequest& req, const int* ids, int n, int total,
                             const EvSql& sql, bool runLedger, DWORD replySort) {
    std::vector<BYTE> b;
    const size_t head = sizeof(EVERYTHING_IPC_LIST2);          /* 20, pack(1) */
    const size_t itemSize = sizeof(EVERYTHING_IPC_ITEM2);      /* 8 */
    b.resize(head + (size_t)n * itemSize, 0);

    /* 只回 SDK 认得的位; 高位裁掉, 否则客户端可能按未知位去偏移数据区 */
    const DWORD rf = req.requestFlags & EV_KNOWN_REQUEST_FLAGS;
    /* 配置项「记录运行次数」关掉 = 读写一律回 0 (与 OnRunCount 同一口径, 别一边回 0
       一边在 LIST2 里回旧账本里的次数)。 */
    const bool runs = runLedger &&
                      (rf & (EVERYTHING_IPC_QUERY2_REQUEST_RUN_COUNT |
                             EVERYTHING_IPC_QUERY2_REQUEST_DATE_RUN |
                             EVERYTHING_IPC_QUERY2_REQUEST_DATE_RECENTLY_CHANGED)) != 0;
    for (int i = 0; i < n; ++i) {
        EvItem it = CollectItem(ids[i], rf, runs);
        const size_t itemOff = head + (size_t)i * itemSize;
        const DWORD dataOff = (DWORD)b.size();

        /* 顺序必须与 SDK 的 _该协议_GetRequestData 完全一致:
           按 request_flags 从低位到高位逐项写, 一个都不能漏 (漏一个 = 后面全错位)。 */
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_NAME)
            PutStr(b, it.name, req.wide, true);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_PATH)
            PutStr(b, it.path, req.wide, true);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_FULL_PATH_AND_NAME)
            PutStr(b, it.full, req.wide, true);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_EXTENSION)
            PutStr(b, it.ext, req.wide, true);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_SIZE)
            PutU64(b, (unsigned long long)(it.size < 0 ? 0 : it.size));
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_DATE_CREATED)     PutU64(b, it.ftCreate);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_DATE_MODIFIED)    PutU64(b, it.ftModify);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_DATE_ACCESSED)    PutU64(b, it.ftAccess);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_ATTRIBUTES)       PutDword(b, it.attrs);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_FILE_LIST_FILE_NAME)
            PutStr(b, L"", req.wide, true);   /* 引擎没有文件列表(.efu)来源 */
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_RUN_COUNT)        PutDword(b, it.runCount);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_DATE_RUN)         PutU64(b, it.ftRun);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_DATE_RECENTLY_CHANGED) PutU64(b, it.ftRecent);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_HIGHLIGHTED_NAME)
            PutStr(b, Highlight(it.name, sql.terms), req.wide, true);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_HIGHLIGHTED_PATH)
            PutStr(b, Highlight(it.path, sql.terms), req.wide, true);
        if (rf & EVERYTHING_IPC_QUERY2_REQUEST_HIGHLIGHTED_FULL_PATH_AND_NAME)
            PutStr(b, Highlight(it.full, sql.terms), req.wide, true);

        PutHead(b, itemOff + 0, it.flags);
        PutHead(b, itemOff + 4, dataOff);
    }

    PutHead(b,  0, (DWORD)total);
    PutHead(b,  4, (DWORD)n);
    PutHead(b,  8, req.offset);
    PutHead(b, 12, rf);
    PutHead(b, 16, replySort);   /* 真排成了写那个档的编号; 排不成/排的是评分时写占位值 */
    return b;
}

/* 空结果: 版本/条数结构照给, 只是 numitems = 0。用来回"翻译失败 / 引擎忙 /
   被同窗的新查询取代", 免得同步等回包的客户端永远挂在消息泵里。 */
std::vector<BYTE> BuildEmpty(const EvRequest& req) {
    if (req.version == 2) {
        std::vector<BYTE> b(sizeof(EVERYTHING_IPC_LIST2), 0);
        PutHead(b,  8, req.offset);
        PutHead(b, 12, req.requestFlags & EV_KNOWN_REQUEST_FLAGS);
        PutHead(b, 16, EV_REPLY_SORT);
        return b;
    }
    std::vector<BYTE> b(offsetof(EVERYTHING_IPC_LISTW, items), 0);
    PutHead(b, 24, req.offset);
    return b;
}

/* ==================== 回包 / 请求队列 ==================== */

bool IsStale(const EvRequest& req) {
    /* 管道路线没有 reply 窗: 每条连接自己串行等回包, 不存在"同一回复窗新查询顶掉旧的" */
    if (req.pipe) return false;
    std::lock_guard<std::mutex> lk(g_qMx);
    auto it = g_lastSeq.find(req.replyHwnd);
    return it != g_lastSeq.end() && it->second != req.seq;
}

void SendReply(const EvRequest& req, const std::vector<BYTE>& buf) {
    if (InterlockedCompareExchange(&g_stopping, 0, 0) == 0 &&
        req.replyHwnd && IsWindow(req.replyHwnd)) {
        COPYDATASTRUCT cds = {};
        cds.dwData = (ULONG_PTR)req.replyId;
        cds.cbData = (DWORD)buf.size();
        cds.lpData = buf.empty() ? NULL : (void*)buf.data();
        DWORD_PTR res = 0;
        const LRESULT ok = SendMessageTimeoutW(req.replyHwnd, WM_COPYDATA,
                                               (WPARAM)g_hwnd, (LPARAM)&cds,
                                               SMTO_ABORTIFHUNG, 3000, &res);
        if (ok) InterlockedIncrement(&g_statReply);
        else    InterlockedIncrement(&g_statFail);
    }
    /* SDK 客户端每次查询都新建并销毁 reply 窗, 这张表不清就会无限涨。
       自己这条完成后把登记摘掉 (过期请求不匹配, 由最后那条来摘)。 */
    {
        std::lock_guard<std::mutex> lk(g_qMx);
        auto it = g_lastSeq.find(req.replyHwnd);
        if (it != g_lastSeq.end() && it->second == req.seq) g_lastSeq.erase(it);
    }
}

void PushRequest(EvRequest&& req) {
    {
        std::lock_guard<std::mutex> lk(g_qMx);
        if (InterlockedCompareExchange(&g_stopping, 0, 0) != 0) return;
        req.seq         = ++g_seq;
        req.tickEnqueue = EvPerfNow();
        if (!req.pipe) {
            /* 查询入队那一刻把搜索窗状态拷进请求: 之后 WM_COMMAND 改的是后续查询。
               IPC3 自带 flags/排序, 不吃搜索窗代理那份 1.4 菜单状态。 */
            req.clientFlags  = (DWORD)InterlockedCompareExchange(&g_clientFlags, 0, 0);
            req.clientFilter = (DWORD)InterlockedCompareExchange(&g_clientFilter, 0, 0);
            req.clientSort   = (DWORD)InterlockedCompareExchange(&g_clientSort, 0, 0);
            g_lastSeq[req.replyHwnd] = req.seq;
        }
        g_q.push_back(std::move(req));
    }
    g_qCv.notify_one();
}

/* 一次查询的诊断快照: 局部对象析构时统一写到 g_lastDiag。
   不管从哪个分支 return 都能留下当时的全部信息, 供「复制诊断」按钮取用。 */
struct DiagRecorder {
    std::string text;
    ~DiagRecorder() {
        std::lock_guard<std::mutex> lk(g_qMx);
        g_lastDiag = text;
    }
};

/* ==================== 一句话搜索 (宿主 nl.sentence) ====================
 * 对方发来的查询命中「触发前缀」时, 不再走本插件自己的 兼容语法翻译, 而是把整句
 * 交给宿主的 @一句话 拆句器: 拿回胶囊数组 + 引擎多重搜索 JSON + 错误信息, 用后者直接跑引擎。
 * 这么做的价值 = 同一个进程里、同一套本地规则, 外部程序也能说「帮我找一下昨天的文件」。
 * API 任意线程可调 (纯解析), 查询工作线程直接同步调, 不编组回 UI 线程。
 * 读不懂 / 一条条件都没生成 = 回空结果并把错误写进诊断, **绝不改跑全库** (那是把"没读懂"
 * 偷偷答成"所有文件")。 */
struct EvSentenceResult {
    bool queryable = false;   /* 可查询: 至少一段可执行条件 */
    bool full      = false;   /* 成功: 整句全读懂且每颗都成型 */
    bool hasErr    = false;
    int  kind      = 0;
    std::string multi;        /* 直接喂 XJS_KEYWORD_MULTI 的 JSON 串 */
    std::string errName, errText, errDesc;
    std::string chainText;    /* 整链人话形 */
    std::string caps;         /* 各胶囊的人话形 (诊断展示) */
    int condCount = 0, stageCount = 0;
    std::string raw;
};

/* 从一个 JSON 串里把某个字符串键的所有出现收集出来 (胶囊数组里的 "人话形" 用)。
   只做读取, 不实现完整 JSON; 转义反转与 EvJsonString 同口径。 */
static void EvCollectKeyStrings(const std::string& j, const char* key, std::vector<std::string>* out) {
    const std::string pat = std::string("\"") + key + "\"";
    size_t p = 0;
    for (;;) {
        const size_t k = j.find(pat, p);
        if (k == std::string::npos) break;
        size_t c = j.find(':', k + pat.size());
        if (c == std::string::npos) break;
        ++c;
        while (c < j.size() && (j[c] == ' ' || j[c] == '\t')) ++c;
        if (c < j.size() && j[c] == '"') {
            ++c;
            std::string v;
            while (c < j.size() && j[c] != '"') {
                if (j[c] == '\\' && c + 1 < j.size()) {
                    ++c;
                    switch (j[c]) {
                        case 'n': v += '\n'; break;
                        case 't': v += '\t'; break;
                        case 'r': v += '\r'; break;
                        default:  v += j[c]; break;
                    }
                    ++c;
                } else v += j[c++];
            }
            out->push_back(v);
            p = c + 1;
        } else p = k + pat.size();
    }
}

/* 两段式读 API 回包。旧宿主没有这个 API / 返回异常长度 = 干净失败, 由调用方回空结果。 */
static bool ParseSentence(const std::wstring& sentence, EvSentenceResult* out) {
    if (!out || !g_nlSentence || !g_ctx) return false;
    const std::string u8 = EvUtf16ToUtf8(sentence);
    const int need = g_nlSentence(g_ctx, u8.c_str(), NULL, 0);
    if (need <= 0 || need > 4 * 1024 * 1024) return false;
    std::string buf((size_t)need + 1, '\0');
    const int got = g_nlSentence(g_ctx, u8.c_str(), &buf[0], (int)buf.size());
    if (got <= 0 || got >= (int)buf.size()) return false;
    buf.resize((size_t)got);
    out->raw = buf;
    out->queryable = EvJsonBoolRaw(buf, "可查询", false);
    out->full      = EvJsonBoolRaw(buf, "成功", false);
    out->hasErr    = EvJsonBoolRaw(buf, "有无", false);
    std::string n;
    if (EvJsonRaw(buf, "种类", &n))     out->kind = atoi(n.c_str());
    if (EvJsonRaw(buf, "条件数", &n))   out->condCount = atoi(n.c_str());
    if (EvJsonRaw(buf, "成型数", &n))   out->stageCount = atoi(n.c_str());
    EvJsonString(buf, "名称", &out->errName);
    EvJsonString(buf, "文本", &out->errText);
    EvJsonString(buf, "说明", &out->errDesc);
    EvJsonString(buf, "整链人话形", &out->chainText);
    EvJsonString(buf, "多重搜索", &out->multi);
    std::vector<std::string> caps;
    EvCollectKeyStrings(buf, "人话形", &caps);
    for (const std::string& c : caps) {
        if (!out->caps.empty()) out->caps += " ";
        out->caps += c;
    }
    return true;
}

/* 一句话路径的"翻译结果": 用宿主给出的多重搜索链原样提交, 不改其中任何一段
   (链里若带 @排序: 那颗是用户自己说的条件, 归拆句器与引擎管, 插件不插手)。
   协议没有评分/多重链实际序的排序号, 回包排序号照旧写占位值。 */
static EvSql SentenceSql(const EvSentenceResult& sr) {
    EvSql s;
    s.ok = true;
    s.sql = sr.multi;
    return s;
}

/* 工作线程: 一条查询 = 一次语法翻译 (或一句话拆句) + 一次引擎查询 + 一次回包。
   串行是刻意的: 私有结果对象一次只能跑一条搜索 (mcp-service 插件同一条口径)。 */
/* 对方有没有点名「名称序」: 1.4 路线 = QUERY 的 sort_type (0 = v1 没给, 用搜索窗状态
   快照; 仍 0 按名称升序), IPC3 路线 = 排序数组首项是 Name (空数组 = 没点名)。
   只有名称序参与「名称序改按评分」的处置, 其余排序号照旧不执行。 */
/* 对方这一轮点名要按哪一档排。窗口路线取 QUERY2.sort_type (没给才用搜索窗状态,
   两者都没有时按名称升序 —— 与主程序默认浏览同口径); 管道路线取排序数组第一键
   (引擎排序数组只有一个键, 其余键忽略)。管道没给排序数组 = 没点名, 回 false。 */
static bool EvRequestedSort(const EvRequest& req, DWORD* winSort, DWORD* pipeProp, bool* asc) {
    if (req.pipe) {
        if (req.pipe->sorts.empty()) return false;
        *winSort  = 0;
        *pipeProp = req.pipe->sorts[0].id;
        *asc      = req.pipe->sorts[0].ascending;
        return true;
    }
    DWORD st = (req.sortType != 0) ? req.sortType : req.clientSort;
    if (st == 0) st = EVERYTHING_IPC_SORT_NAME_ASCENDING;
    *winSort  = st;
    *pipeProp = 0;
    *asc      = (st % 2 == 1);   /* SORT_* 成对: 奇=升序, 偶=降序 */
    return true;
}

/* ==================== 引擎查询核心 (两条传输路线共用) ====================
   翻译/拆句 → 跑引擎 → 等完成 → 裁出本段 ID。窗口消息 (LIST/LIST2) 与命名管道 (IPC3)
   都经这里, 不各写一份: 同一个私有结果对象 g_res 必须串行使用, 超时口径/
   诊断/一句话通路也只该有一处。打包与回包留给各自的路线。
   diag 是追加式的诊断文本, 调用方负责落盘与写进 g_lastDiag。 */
void RunEngineCore(const EvRequest& req, const EvConfig& cfg, ev::CoreResult* out, std::string* diag) {
    InterlockedIncrement(&g_statQuery);
    out->offset = req.offset;
    EvStages st(req, diag);

    EvTranslateCtx tc;
    tc.cfg = cfg;
    tc.ipcFlags = req.flags | req.clientFlags;
    tc.filter = req.clientFilter;
    tc.fields = Fields();

    char rfHex[32], rfUsedHex[32];
    snprintf(rfHex, sizeof(rfHex), "0x%08X", (unsigned)req.requestFlags);
    snprintf(rfUsedHex, sizeof(rfUsedHex), "0x%08X",
             (unsigned)(req.requestFlags & EV_KNOWN_REQUEST_FLAGS));
    *diag = "原文: " + EvUtf16ToUtf8(req.text) + "\n";
    if (req.pipe) {
        char pf[32];
        snprintf(pf, sizeof(pf), "0x%08X", (unsigned)req.pipe->flags);
        const char* kind = req.pipe->cmd == 22 ? "GET_RESULTS (对方期望: 不再搜索、不再排序, 只取视口)"
                         : req.pipe->cmd == 23 ? "SORT (对方期望: 不重新搜索, 只重排上次那批)"
                         : "SEARCH (新搜索)";
        *diag += std::string("协议: IPC3 (命名管道, 协议 1.5) 命令=") + kind +
                 " | search_flags=" + pf +
                 " | 视口 offset=" + std::to_string((unsigned long long)req.pipe->viewportOffset) +
                 " count=" + std::to_string((unsigned long long)req.pipe->viewportCount) + "\n";
        /* 列名与排序项要逐个写出来: "5 列"这种数字看不出对方是不是点了「子项数量」这类
           现算列 (引擎侧是 O(子树) 的每行成本), 而那正好是"回包慢"的头号嫌疑。 */
        *diag += "  请求属性 " + std::to_string((unsigned long long)req.pipe->props.size()) + " 列:";
        for (const EvPipeProp& pr : req.pipe->props) {
            const EvPipePropDef* d = EvPipePropDefOf(pr.id);
            *diag += " " + std::to_string((unsigned long long)pr.id) +
                     "[" + (d ? d->canonical : "?") + "]" +
                     (pr.flags ? "/" + std::to_string((unsigned long long)pr.flags) : "");
        }
        *diag += "\n";
        *diag += "  对方请求排序 " + std::to_string((unsigned long long)req.pipe->sorts.size()) + " 项:";
        for (const EvPipeSort& s : req.pipe->sorts) {
            const EvPipePropDef* d = EvPipePropDefOf(s.id);
            *diag += " " + std::to_string((unsigned long long)s.id) +
                     "[" + (d ? d->canonical : "?") + "]" + (s.ascending ? "升" : "降");
        }
        *diag += " (点名的排序, 处置见下方「顺序」行)\n";
    } else {
        *diag += "协议: v" + std::to_string(req.version) + (req.wide ? "W" : "A") +
            " | 对方请求排序=" + std::to_string((unsigned long long)req.sortType) +
            (req.sortType == 0 ? std::string(" (QUERY 未带, 取搜索窗状态 ") +
                                 std::to_string((unsigned long long)req.clientSort) + ")" : std::string()) +
            " | search_flags=" + std::to_string((unsigned long long)tc.ipcFlags) +
            " | request_flags=" + rfHex + " (回包 " + rfUsedHex + ")\n";
        /* 未知高位 (含 1.5 那个只在注释里出现、公开 SDK 至今未定义位值的
           EVERYTHING_IPC_QUERY2_REQUEST_TYPE_NAME) 一律裁掉, 并把裁后的值回填进 LIST2。
           官方 v2 客户端是按**回包里的** request_flags 逐字段跳数据区的
           (Everything.c 的 _Everything_GetRequestData), 所以裁位不会让它错位 ——
           它只是拿不到那个字段。这条由 evtest 的"未知高位不错位"用例锁住。 */
        if (req.requestFlags & ~EV_KNOWN_REQUEST_FLAGS)
            *diag += "request_flags 未知高位已裁掉 (回包写裁后的值, 客户端按回包值跳字段, 不会错位)\n";
    }
    *diag += std::string("索引字段: 大小=") + (tc.fields.size   ? "开" : "未开") +
        " 修改=" + (tc.fields.modify ? "开" : "未开") +
        " 创建=" + (tc.fields.create ? "开" : "未开") +
        " 访问=" + (tc.fields.access ? "开" : "未开") +
        " 属性=" + (tc.fields.attrs  ? "开" : "未开") +
        " 评分=" + (tc.fields.rating ? "开" : "未开") +
        " | 名称序改按评分=" + (cfg.nameSortByRating ? "开" : "关") + "\n";

    auto fail = [&](const char* reason) {
        out->ok = false;
        out->failReason = reason;
        *diag += std::string("状态: ") + reason + "\n";
    };

    /* 私有结果对象必须在引擎空闲态才建得出来, 建不出来就直接回空包。 */
    if (!EnsureResult()) {
        NoteError(L"引擎正忙或结果对象创建失败 (索引尚未就绪?)");
        fail("引擎忙或结果对象创建失败");
        return;
    }

    if (cfg.logQuery) {
        Log(0, std::string(req.pipe ? "IPC3 query: " : "IPC query v") +
               (req.pipe ? std::string() : std::to_string(req.version) + (req.wide ? "W" : "A")) +
               ": " + EvUtf16ToUtf8(req.text));
    }

    /* ---- 命中一句话触发前缀: 走宿主拆句器, 不再走本插件的 兼容语法翻译 ----
       触发壳前面 (第三方文件管理器会把目录限定 `<"D:\目录"> ` 拼在查询最前) 的语法条件单独翻出来,
       拼在一句话链头: [限定段…] + [一句话链…] —— 链是逐段 AND, 所以一句话必须写在
       查询末尾 (触发壳吃掉其后整段)。 */
    std::wstring sentence, scopeText;
    const bool viaSentence = EvSentenceTrigger(req.text, cfg, &sentence, &scopeText);
    bool hasScope = false;
    EvSql scopeSql;
    if (viaSentence) {
        for (wchar_t c : scopeText) {
            if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n') { hasScope = true; break; }
        }
        if (hasScope) {
            scopeSql = EvTranslate(scopeText, tc);
            if (!scopeSql.ok) {
                NoteError(L"查询语法读不懂: " + scopeText);
                fail("触发壳前面的语法条件读不懂, 回空结果");
                return;
            }
        }
    }
    EvSentenceResult sr;
    bool useSentence = false;
    if (viaSentence) {
        if (!ParseSentence(sentence, &sr)) {
            NoteError(L"宿主没有提供一句话拆句接口 (需要更新主程序)");
            fail("宿主未提供 nl.sentence, 一句话查询回空结果");
            return;
        }
        *diag += "一句话原文: " + EvUtf16ToUtf8(sentence) + "\n";
        *diag += std::string("拆句: 成功=") + (sr.full ? "是" : "否") +
                     " 可查询=" + (sr.queryable ? "是" : "否") +
                     " 条件数=" + std::to_string((long long)sr.condCount) +
                     " 成型数=" + std::to_string((long long)sr.stageCount) + "\n";
        if (!sr.caps.empty())      *diag += "生成胶囊: " + sr.caps + "\n";
        if (!sr.chainText.empty()) *diag += "整链人话形: " + sr.chainText + "\n";
        if (sr.hasErr)
            *diag += "拆句错误: [" + sr.errName + "] " + sr.errText + " — " + sr.errDesc + "\n";
        /* 可查询 但多重搜索串为空 = 拆句器自相矛盾, 同样按"没有可用条件"处理,
           否则会拿一个空串去跑 XJS_KEYWORD_MULTI。 */
        const bool usable = sr.queryable && !sr.multi.empty();
        if (sr.queryable && sr.multi.empty())
            *diag += "状态: 拆句器回了可查询但多重搜索串为空, 按没有可用条件处理\n";
        if (!usable && !cfg.sentenceFallback) {
            fail("一句话没生成可执行条件, 回空结果 (不猜、不改跑全库)");
            return;
        }
        useSentence = usable;
        if (!useSentence)
            *diag += "状态: 拆句没有可用条件, 按配置回退到 兼容语法翻译 (用剥掉触发壳后的句子)\n";
    }

    /* 回退翻译必须用**剥掉触发壳**的句子: 拿原串去翻译时 `@一句话:` 这一段会被当成
       一个字面文件名词, 于是回退必然搜不到东西 (等于把兜底做成静默空结果)。
       触发壳前面还有语法限定时, 回退串 = 限定 + 句子 (即剥掉触发壳后的整条原文)。 */
    std::wstring fallbackText;
    const std::wstring* srcText = &req.text;
    if (viaSentence && !useSentence) {
        fallbackText = scopeText;
        if (!fallbackText.empty() && fallbackText.back() != L' ' && fallbackText.back() != L'\t' &&
            fallbackText.back() != L'\r' && fallbackText.back() != L'\n')
            fallbackText += L' ';
        fallbackText += sentence;
        srcText = &fallbackText;
    }
    const EvSql sql = useSentence ? SentenceSql(sr) : EvTranslate(*srcText, tc);
    out->sql = sql;
    out->viaSentence = useSentence;
    if (!sql.ok) {
        NoteError(L"查询语法读不懂: " + *srcText);
        fail("整条查询语法读不懂, 回空结果");
        return;
    }
    out->fullSql = useSentence ? sr.multi : std::string();
    int keywordType = useSentence ? XJS_KEYWORD_MULTI : XJS_KEYWORD_SQL;
    if (useSentence && hasScope) {
        /* 触发壳前的语法限定段拼进链头。段对象拼装收口在 EvChainStagesOf (与
           EvBuildSubmit 同一个点); 一句话链不是 JSON 数组开头时不硬拼, 按拆句器
           原样提交并在诊断里说明。 */
        std::string stages;
        EvChainStagesOf(scopeSql, &stages);
        if (stages.empty()) {
            *diag += "限定段: 触发壳前的语法条件没有可执行段, 不拼\n";
        } else if (out->fullSql.size() > 1 && out->fullSql[0] == '[') {
            out->fullSql = "[" + stages + out->fullSql.substr(1);
            if (!scopeSql.native.empty())
                *diag += "限定段: " + std::to_string((unsigned long long)scopeSql.native.size()) +
                         " 条 (触发壳前的语法条件, 已拼进链头)\n";
        } else {
            *diag += "限定段: 一句话链不是 JSON 数组, 限定段未拼入 (按拆句器原样提交)\n";
        }
    }
    if (!useSentence) {
        /* 三条提交路线 (原生段链 / 预筛+精筛链 / 单条 SQL) 收口在 EvBuildSubmit,
           离线夹具 test/trans_test.exe 打的就是同一个函数打印的同一份文本。 */
        if (EvBuildSubmit(sql, &out->fullSql)) keywordType = XJS_KEYWORD_MULTI;
        if (!sql.native.empty())
            *diag += "原生段: " + std::to_string((unsigned long long)sql.native.size()) +
                     " 条 (文本条件走引擎通配符/正则档, SQL 段只留其余条件)\n";
        else if (!sql.preFilter.empty())
            *diag += "预筛段: " + sql.preFilter + " (收窄后交给 SQL 段精筛)\n";
    }
    if (useSentence)  InterlockedIncrement(&g_statSentence);
    if (cfg.logQuery) {
        Log(0, std::string(useSentence ? "  -> 多重搜索链: " : "  -> ") + out->fullSql);
        if (!sql.skipped.empty()) Log(1, "  跳过(不猜): " + sql.skipped);
    }
    *diag += (useSentence ? "多重搜索链: " : "翻译: ") + out->fullSql + "\n";

    /* ---- 目标序决策 (映射表在 ev_common.h, 与 IS_FAST_SORT / IS_PROPERTY_FAST_SORT 同源) ----
       引擎能排的档都排 (单键 SetSortField, 不挂 ORDER BY、不做文件夹优先):
       名称档另有「名称序改按评分」三态 —— 开=开 且 评分字段已开 → 文件评分降序
       (高分在前, 与主程序列表默认序一致); 其余情况按文件名真排, 方向跟对方要的走。
       其余档查映射表, 依赖的索引字段没开就不动引擎序 (宁可少排, 不假装排了)。
       一句话链原样提交, 排序归链与引擎, 不插手。
       sortKey 同时进 g_lastRunSort: 22/23 复用判据要用它确认"这轮的顺序就是上轮物化的那把"。 */
    std::string sortField;       /* 空 = 不动引擎序 */
    bool        sortAsc = true;
    std::string orderNote;       /* 先存变量再拼进诊断 —— 临时串的 c_str() 是悬垂 (AGENTS 红线) */
    out->replySort = EV_REPLY_SORT;
    out->pipeSorts.clear();
    if (useSentence) {
        orderNote = "一句话链原样提交, 排序归链与引擎, 引擎返回序";
    } else {
        DWORD winSort = 0, pipeProp = 0;
        bool  asc = true;
        if (!EvRequestedSort(req, &winSort, &pipeProp, &asc)) {
            orderNote = "对方没点名排序, 引擎返回序";
        } else {
            const bool isName = req.pipe ? (pipeProp == EV3_PROP_NAME)
                                         : (winSort == EVERYTHING_IPC_SORT_NAME_ASCENDING ||
                                            winSort == EVERYTHING_IPC_SORT_NAME_DESCENDING);
            const EvSortFieldDef* def = req.pipe ? EvPipeSortFieldOf(pipeProp) : EvSortFieldOf(winSort);
            if (isName && cfg.nameSortByRating && tc.fields.rating) {
                sortField = "文件评分";
                sortAsc   = false;
                orderNote = "名称序→改按文件评分降序 (名称序改按评分=开, 高分在前)";
                /* 协议没有评分号: 窗口回占位值; 管道回显对方要的名称键 (实际序是评分) */
                if (req.pipe) out->pipeSorts.push_back({ EV3_PROP_NAME, asc });
            } else if (def && EvSortFieldUsable(def, tc.fields)) {
                sortField = def->engineField;
                sortAsc   = asc;
                orderNote = std::string("按引擎排序字段 ") + def->engineField + (asc ? " 升序" : " 降序");
                if (req.pipe) out->pipeSorts.push_back({ pipeProp, asc });
                else          out->replySort = winSort;   /* 真排成了, 回包写真实编号 */
            } else {
                orderNote = def ? "依赖的索引字段未开, 不排序, 引擎返回序"
                                : "引擎没有这一档的排序字段, 不排序, 引擎返回序";
            }
        }
    }
    const std::string sortKey = sortField.empty() ? "-" : sortField + (sortAsc ? "/升" : "/降");
    *diag += "顺序: " + orderNote +
             " | 回包 sort_type=" + std::to_string((unsigned long long)out->replySort) + "\n";
    if (!sql.skipped.empty()) *diag += "跳过(不猜): " + sql.skipped + "\n";

    st.Mark("翻译+建对象");

    /* ---- 这一轮的查询文本与上一轮逐字相同、结果还物化在 g_res 里 → 换视口不再提交引擎 ----
       只对管道路线的 22 (GetResults) / 23 (Sort) 生效: 官方 SDK 的注释写死了这两条
       "不做新搜索"; 7 (Search) 照旧每次真跑。判据 = 实际提交的文本 + 目标序一致:
       本轮点了名 (sortKey != "-") 时, 目标序必须就是上一轮物化那把, 否则顺序会变,
       重新搜索; 没点名 (sortKey == "-") 时引擎序自上一轮起没人动过, 物化顺序就是本轮顺序。
       翻译/字段开关变了同样落到下面走全量。 */
    bool reused = false;
    if (req.pipe && req.pipe->cmd != EV3_CMD_SEARCH && g_lastRunValid &&
        g_lastRunType == keywordType && g_lastRunSql == out->fullSql &&
        xjs_result_IsEffective(g_res) &&
        (unsigned long long)xjs_result_GetFingerprint(g_res) == g_lastRunFp) {
        if (sortKey != "-" && g_lastRunSort != sortKey) {
            *diag += "状态: 目标序与上一轮物化时不同 (" +
                     std::string(g_lastRunSort == "-" ? "引擎返回序" : g_lastRunSort) + " → " +
                     std::string(sortKey == "-" ? "引擎返回序" : sortKey) + "), 不能复用, 这一轮重新搜索\n";
        } else {
            const int cur = xjs_result_GetCount(g_res);
            if (cur == g_lastRunTotal) {
                out->total    = cur > 0 ? cur : 0;
                out->dirCount = g_lastRunDirs;
                reused        = true;
                *diag += "状态: 命令 " + std::to_string((unsigned long long)req.pipe->cmd) +
                         " 与上一轮是同一条查询且顺序处置一致, 直接复用已物化的结果集 (未再提交引擎)\n";
            } else {
                *diag += "状态: 期间结果集条数漂了 (" + std::to_string((long long)g_lastRunTotal) +
                         " → " + std::to_string((long long)cur) + "), 这一轮重新搜索\n";
            }
        }
    }

    if (!reused) {
        /* 目标序落到引擎排序数组 (SetSortField: 立即重排数组, 当前结果不变, 本次搜索起生效;
           并发约定内部取引擎写锁, 此刻本工作线程没有在途搜索, 不会自己堵自己)。
           状态判重: 与当前一致就零动作; 当前状态读不到 (理论上不至于) 就直接设, 交给 SDK 拒不拒。 */
        if (!sortField.empty()) {
            const char* curField = xjs_result_GetSortField(g_res);
            const bool  curAsc   = xjs_result_GetSortway(g_res) != FALSE;
            if (!curField || std::strcmp(curField, sortField.c_str()) != 0 || curAsc != sortAsc) {
                xjs_result_SetSortField(g_res, sortField.c_str(), sortAsc ? TRUE : FALSE);
                *diag += std::string("排序数组: ") + (curField ? curField : "?") +
                         (curField ? (curAsc ? "/升" : "/降") : "") + " → " + sortField +
                         (sortAsc ? "/升" : "/降") + " (SetSortField, 本次搜索起生效)\n";
            }
        }
        ResetEvent(g_doneEv);
        InterlockedExchange(&g_failFp, 0);
        const int fp = xjs_result_Query(g_res, out->fullSql.c_str(), keywordType, NULL, FALSE);
        if (fp < 0) {
            NoteError(L"引擎拒绝本次查询 (数据库忙/遍历中)");
            fail("引擎拒绝本次查询 (数据库忙/遍历中)");
            return;
        }

        /* 等完成: 判据见 EvOnComplete 上方注释 (事件只是唤醒提示, 结果是否可读以
           IsCompleted(本次指纹) 为准)。超时后取消并回空包, 不挂住对方的搜索线程。 */
        bool done = false;
        bool failed = false;
        bool stopped = false;
        const double started = EvPerfNow();
        const DWORD budget = (DWORD)((cfg.timeoutMs > 0) ? cfg.timeoutMs : 10000);
        for (;;) {
            /* 失败先判: FAILED 回调先写 g_failFp 再叫醒, 而编译失败时不会再有 COMPLETE ——
               先看指纹能少一次"把编译失败当成功、回一个空结果"的窗口。 */
            if (InterlockedCompareExchange(&g_stopping, 0, 0) != 0) { stopped = true; break; }
            if (InterlockedCompareExchange(&g_failFp, 0, 0) == fp) { failed = true; break; }
            if (xjs_result_IsCompleted(g_res, fp)) { done = true; break; }
            const double elapsed = EvPerfNow() - started;
            if (elapsed >= budget) break;
            const DWORD remaining = (DWORD)(budget - elapsed);
            WaitForSingleObject(g_doneEv, remaining < 5 ? remaining : 5);
            ResetEvent(g_doneEv);      /* 迟到事件只影响这一个片, 不跨轮残留 */
        }
        if (!done && !failed) {
            xjs_result_CancelSearch(g_res, fp, TRUE);
            if (!stopped) NoteError(L"查询超时, 已取消");
            fail(stopped ? "服务停止, 查询已取消" : "查询超时已取消");
            return;
        }
        st.Mark("搜索");
        st.engineMs = xjs_result_GetElapsed(g_res);
        if (failed || InterlockedCompareExchange(&g_failFp, 0, 0) == fp) {
            NoteError(L"SQL 编译失败: " + EvUtf8ToUtf16(out->fullSql.c_str()));
            {
                std::lock_guard<std::mutex> lk(g_qMx);
                if (!g_lastFailJson.empty()) *diag += "引擎错误: " + g_lastFailJson + "\n";
            }
            fail("SQL/正则编译失败 (多半是正则写法不被 PCRE2 接受), 回空结果");
            return;
        }

        const int total = xjs_result_GetCount(g_res);
        out->total = total > 0 ? total : 0;

        /* IPC3 的结果列表把总数拆成"文件夹数 / 文件数"两个数回 (官方客户端把两者相加当 total),
           窗口消息路线没有这个需求。这里用引擎现成的分类统计一次拿全, 不再扫一遍结果集:
           文件夹是内置分类里固定的一项 (类型 255、名称「文件夹」), 它的数量就是本批里的目录数。
           引擎那份 JSON 里的数字是**裸值** (不带引号), 所以取值走 EvJsonRaw 而不是 EvJsonString。
           拿不到就把目录数记 0 并写进诊断, 不猜。 */
        out->dirCount = -1;
        if (out->total > 0) {
            const char* statsRaw = xjs_result_GetFileTypeStats(g_res);
            const std::string stats = statsRaw ? statsRaw : "";
            size_t p = 0;
            while ((p = stats.find('{', p)) != std::string::npos) {
                const size_t e = stats.find('}', p);
                if (e == std::string::npos) break;
                const std::string one = stats.substr(p, e - p + 1);
                std::string type, name, num;
                EvJsonRaw(one, "类型", &type);
                EvJsonRaw(one, "数量", &num);
                EvJsonString(one, "名称", &name);
                if (type == "255" || name == "文件夹") {
                    out->dirCount = (int)strtol(num.c_str(), NULL, 10);
                    break;
                }
                p = e;
            }
            if (out->dirCount < 0) *diag += "分类统计里没找到「文件夹」项, 目录数按未知处理\n";
        } else {
            out->dirCount = 0;
        }
        st.Mark("分类统计");

        /* 记下这一轮: 后面那条"不重新搜索"的命令就靠这几个数复用 */
        g_lastRunSql   = out->fullSql;
        g_lastRunType  = keywordType;
        g_lastRunFp    = (unsigned long long)(unsigned)fp;
        g_lastRunSort  = sortKey;
        g_lastRunTotal = out->total;
        g_lastRunDirs  = out->dirCount;
        g_lastRunValid = true;
    } else {
        st.Mark("复用上一轮");
    }

    int want = 0;
    if (req.maxResults > 0 && (unsigned long long)req.offset < (unsigned long long)out->total) {
        unsigned long long room = (unsigned long long)out->total - req.offset;
        unsigned long long cap  = (unsigned long long)cfg.maxItems;
        if (req.maxResults != EVERYTHING_IPC_ALLRESULTS && req.maxResults < cap)
            cap = req.maxResults;
        want = (int)(room < cap ? room : cap);
    }
    if (want > 0) {
        out->ids.resize((size_t)want, 0);
        const int got = xjs_result_CopyFileIdsByRange(g_res, (int)req.offset, out->ids.data(), want);
        if (got <= 0) out->ids.clear();
        else if (got < want) out->ids.resize((size_t)got);
    }
    st.Mark("取ID");
    out->ok = true;
}

/* ==================== A 路线: 窗口消息回包 ==================== */
void RunQuery(const EvRequest& req, const EvConfig& cfg) {
    ev::CoreResult core;
    std::string diagText;
    RunEngineCore(req, cfg, &core, &diagText);
    DiagRecorder diag;
    diag.text = diagText;

    /* 所有回包都走这里: 先把诊断落盘, 再发。排查"对方搜不到"只能靠它。 */
    auto finish = [&](const std::vector<BYTE>& b) {
        DumpDiag(diag.text);
        SendReply(req, b);
    };

    if (!core.ok) {
        finish(BuildEmpty(req));
        return;
    }
    const EvSql& sql = core.sql;
    const int tot = core.total;
    const int packed = (int)core.ids.size();

    std::vector<BYTE> buf;
    if (packed <= 0) {
        if (req.version == 1) {
            buf = BuildList1(req, nullptr, 0, tot, core.dirCount);
        } else {
            buf = BuildEmpty(req);
            PutHead(buf, 0, (DWORD)tot);
        }
    } else {
        buf = (req.version == 2) ? BuildList2(req, core.ids.data(), packed, tot, sql, cfg.runHistory, core.replySort)
                                 : BuildList1(req, core.ids.data(), packed, tot, core.dirCount);
    }

    /* 「大小/日期/属性不对」时的分岔依据: 把引擎里那几个真实值也摆出来。
       如果这里正常而对方显示几百 GB / 1601 年, 就是 LIST2 字段布局错位;
       如果这里本身就是 0, 那是索引字段没开。 */
    if (packed > 0 && g_engine) {
        const EvItem it = CollectItem(core.ids[0],
            EVERYTHING_IPC_QUERY2_REQUEST_SIZE | EVERYTHING_IPC_QUERY2_REQUEST_DATE_MODIFIED |
            EVERYTHING_IPC_QUERY2_REQUEST_ATTRIBUTES, false);
        char attrHex[32];
        snprintf(attrHex, sizeof(attrHex), "0x%08X", (unsigned)it.attrs);
        diag.text += "首条引擎数据: size=" + std::to_string((long long)it.size) +
                     " 字节 | 修改时间(FILETIME)=" +
                     std::to_string((unsigned long long)it.ftModify) +
                     " | 属性=" + attrHex +
                     " | 文件夹=" + ((it.flags & EVERYTHING_IPC_FOLDER) ? "是" : "否") + "\n";
    }
    diag.text += "LIST2 数据区: 紧凑字节流, 字符串后无对齐填充 (与 SDK 逐字段跳法一致)\n";

    /* 该协议的契约: 同一 reply 窗只处理一条查询, 新查询会顶掉旧的。
       过期查询照样回一个空包 (不挂住对方), 但绝不把旧结果当新结果灌回去。 */
    int reported = packed;
    if (IsStale(req)) {
        buf = BuildEmpty(req);
        reported = 0;
        diag.text += "状态: 被同一回复窗的新查询顶掉, 回空包\n";
    } else {
        diag.text += "状态: 成功\n";
    }
    diag.text += "结果: 命中 " + std::to_string((long long)tot) +
                 " 条 / 回包 " + std::to_string((long long)reported) + " 条\n";
    finish(buf);
}

void WorkerMain() {
    for (;;) {
        EvRequest req;
        {
            std::unique_lock<std::mutex> lk(g_qMx);
            g_qCv.wait(lk, [] {
                return !g_q.empty() || InterlockedCompareExchange(&g_stopping, 0, 0) != 0;
            });
            if (InterlockedCompareExchange(&g_stopping, 0, 0) != 0) break;
            req = std::move(g_q.front());
            g_q.pop_front();
        }
        if (req.commandLine) continue;       /* 已在 UI 线程落地 */
        try {
            if (!req.pipe && IsStale(req)) {
                SendReply(req, BuildEmpty(req));
                continue;
            }
            if (req.pipe) {
                ev::PipeServeQuery(req);
                continue;
            }
            const EvConfig cfg = ReadConfig();
            if (!cfg.enabled) {
                SendReply(req, BuildEmpty(req));
                continue;
            }
            RunQuery(req, cfg);
        } catch (const std::length_error&) {
            NoteError(L"IPC 回包超过 128 MiB，本次查询已拒绝");
            SendReply(req, BuildEmpty(req));
        } catch (const std::bad_alloc&) {
            NoteError(L"IPC 查询内存不足，本次查询已拒绝");
            SendReply(req, BuildEmpty(req));
        }
    }
}

/* ==================== WM_COPYDATA 解析 ==================== */

/* 头部 A/W 布局一致 (5 个 DWORD), 用 W 版读; 搜索串按 wide 决定按 wchar 还是 char 取。 */
bool FillHead(const EVERYTHING_IPC_QUERYW* q, bool wide, EvRequest* req) {
    req->flags      = q->search_flags;
    req->offset     = q->offset;
    req->maxResults = q->max_results;
    req->replyId    = q->reply_copydata_message;
    (void)wide;
    return true;
}

HWND PickReply(WPARAM wp, DWORD replyHwnd32) {
    HWND h = (HWND)(DWORD_PTR)(DWORD)replyHwnd32;
    if (IsWindow(h)) return h;
    h = (HWND)wp;                 /* SDK 把完整 64 位回复窗也放在 wParam 里 */
    return IsWindow(h) ? h : NULL;
}

/* COMMAND_LINE_UTF8 的文本是 UTF-8 字节, 不是 WCHAR; 别按宽字符读 */
std::wstring CopyDataUtf8(const COPYDATASTRUCT* cds, size_t byteOff) {
    if (!cds || !cds->lpData || cds->cbData <= byteOff) return L"";
    const char* s = (const char*)cds->lpData + byteOff;
    const size_t avail = cds->cbData - byteOff;
    size_t len = 0;
    while (len < avail && s[len]) ++len;
    return EvUtf8ToUtf16(s, (int)len);
}

/* 从 cbData 里按给定字节偏移读一个 NUL 结尾串 (外部输入, 严格按边界) */
std::wstring CopyDataString(const COPYDATASTRUCT* cds, size_t byteOff, bool wide) {
    if (!cds || !cds->lpData || cds->cbData <= byteOff) return L"";
    const BYTE* p = (const BYTE*)cds->lpData + byteOff;
    const size_t avail = cds->cbData - byteOff;
    const size_t unit = wide ? sizeof(WCHAR) : sizeof(CHAR);
    const size_t n = avail / unit;
    size_t len = 0;
    if (wide) {
        const WCHAR* s = (const WCHAR*)p;
        while (len < n && s[len]) ++len;
        return std::wstring(s, len);
    }
    const CHAR* s = (const CHAR*)p;
    while (len < n && s[len]) ++len;
    return EvAnsiToUtf16(s, (int)len);
}

bool ParseQuery1(const COPYDATASTRUCT* cds, WPARAM wp, bool wide, EvRequest* req) {
    const size_t unit = wide ? sizeof(WCHAR) : sizeof(CHAR);
    const size_t head = offsetof(EVERYTHING_IPC_QUERYW, search_string);
    if (!cds || !cds->lpData || cds->cbData < head + unit) return false;
    const BYTE* p = (const BYTE*)cds->lpData;
    const EVERYTHING_IPC_QUERYW* q = (const EVERYTHING_IPC_QUERYW*)p;
    *req = EvRequest();
    req->version = 1;
    req->wide = wide;
    req->requestFlags = 0;
    req->sortType = 0;         /* v1 没有排序字段, 由搜索窗状态决定 */
    FillHead(q, wide, req);
    req->replyHwnd = PickReply(wp, q->reply_hwnd);
    if (!req->replyHwnd) return false;
    req->text = CopyDataString(cds, head, wide);
    return true;
}

bool ParseQuery2(const COPYDATASTRUCT* cds, WPARAM wp, bool wide, EvRequest* req) {
    const size_t unit = wide ? sizeof(WCHAR) : sizeof(CHAR);
    const size_t head = sizeof(EVERYTHING_IPC_QUERY2);       /* 28, pack(1) */
    if (!cds || !cds->lpData || cds->cbData < head + unit) return false;
    const BYTE* p = (const BYTE*)cds->lpData;
    const EVERYTHING_IPC_QUERY2* q = (const EVERYTHING_IPC_QUERY2*)p;
    *req = EvRequest();
    req->version = 2;
    req->wide = wide;
    req->flags = q->search_flags;
    req->offset = q->offset;
    req->maxResults = q->max_results;
    req->requestFlags = q->request_flags & EV_KNOWN_REQUEST_FLAGS;
    req->sortType = q->sort_type;
    req->replyId = q->reply_copydata_message;
    req->replyHwnd = PickReply(wp, q->reply_hwnd);
    if (!req->replyHwnd) return false;
    req->text = CopyDataString(cds, head, wide);
    return true;
}

/* GET/SET/INC RUN_COUNT: 同步返回, 不回包 (SDK 的 _该协议_SendCopyData 直接取 LRESULT)。
   kind: 0=GET 返回次数, 1=SET 返回 TRUE, 2=INC 返回新次数。 */
LRESULT OnRunCount(const COPYDATASTRUCT* cds, bool wide, int kind) {
    const EvConfig cfg = ReadConfig();
    const size_t unit = wide ? sizeof(WCHAR) : sizeof(CHAR);
    const size_t head = (kind == 1) ? sizeof(EVERYTHING_IPC_RUN_HISTORY) : 0;
    if (!cds || !cds->lpData || cds->cbData < head + unit) return 0;
    const std::wstring path = CopyDataString(cds, head, wide);
    if (path.empty()) return 0;
    if (!cfg.runHistory) return 0;       /* 用户关掉了记账 = 一律 0, 不偷偷写盘 */
    if (kind == 0) return (LRESULT)RunsGet(path).count;
    if (kind == 1) {
        const BYTE* p = (const BYTE*)cds->lpData;
        DWORD count = 0;
        memcpy(&count, p, sizeof(DWORD));
        RunsSet(path, count, true);
        return 1;
    }
    return (LRESULT)RunsInc(path);
}

/* 该协议 命令行 (WM_COPYDATA dwData=0): 把对方的搜索词填进本程序搜索窗并唤起。
   只在 UI 线程落地, 别在工作线程碰宿主界面 API。 */
void HandleCommandLine() {
    if (g_命令行队列.empty()) return;
    const auto [line, show] = std::move(g_命令行队列.front());
    g_命令行队列.pop_front();
    if (!ServiceProbe()) return;

    /* 按空格切词, 引号内不切。认 -search/-s/-newwindow/-matchcase/-matchpath/
       -regex/-wholeword/-filter/-sort; 其余 "-" 开关忽略, 剩词当搜索词。 */
    std::vector<std::wstring> words;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && IsSpace(line[i])) ++i;
        if (i >= line.size()) break;
        std::wstring w;
        if (line[i] == L'"') {
            ++i;
            while (i < line.size() && line[i] != L'"') w += line[i++];
            if (i < line.size()) ++i;
        } else {
            while (i < line.size() && !IsSpace(line[i])) w += line[i++];
        }
        words.push_back(w);
    }

    std::wstring kw;
    bool newWindow = false;
    DWORD flags = 0;
    DWORD clearFlags = 0;      /* -noprefix / -nosuffix: 命令行也要能把手动打开的开关关回去 */
    for (size_t k = 0; k < words.size(); ++k) {
        const std::wstring w = EvLower(words[k]);
        if (w.empty()) continue;
        if (w[0] != L'-') {
            if (!kw.empty()) kw += L" ";
            kw += words[k];
            continue;
        }
        if (w == L"-search" || w == L"-s") {
            if (k + 1 < words.size()) {
                ++k;
                if (!kw.empty()) kw += L" ";
                kw += words[k];
            }
        } else if (w == L"-newwindow") {
            newWindow = true;
        } else if (w == L"-matchcase")     { flags |= EVERYTHING_IPC_MATCHCASE; }
        else if (w == L"-matchpath")       { flags |= EVERYTHING_IPC_MATCHPATH; }
        else if (w == L"-regex")           { flags |= EVERYTHING_IPC_REGEX; }
        else if (w == L"-wholeword")       { flags |= EVERYTHING_IPC_MATCHWHOLEWORD; }
        /* 1.5 的前缀/后缀: 翻译层真支持, 所以叠加进开关, IsMatchPrefix/Suffix 才问得到 1。
           1.4 那四个开关有 WM_COMMAND 的 40111-40115 disable 号可以关回去, 前缀后缀没有 ——
           命令行必须自带一对 no, 否则一旦被打开就再也关不掉 (搜索窗状态是进程级的)。 */
        else if (w == L"-prefix")          { flags |= EVERYTHING_IPC_MATCHPREFIX; }
        else if (w == L"-suffix")          { flags |= EVERYTHING_IPC_MATCHSUFFIX; }
        else if (w == L"-noprefix")        { clearFlags |= EVERYTHING_IPC_MATCHPREFIX; }
        else if (w == L"-nosuffix")        { clearFlags |= EVERYTHING_IPC_MATCHSUFFIX; }
        /* 忽略标点/空白: 引擎没有文本归一化能力, **不接受这个开关**。接受了就等于
           IsIgnorePunctuation 回 1 而结果没折叠, 对方会以为支持。记一笔再忽略。 */
        else if (w == L"-ignore-punctuation" || w == L"-ignore-whitespace") {
            Log(1, "命令行开关 " + EvUtf16ToUtf8(w) + " 不支持 (引擎无文本归一化), 已忽略");
        }
        else if (w == L"-filter" || w == L"-sort") {
            ++k;   /* 值我们记到搜索窗状态里, 没给值就跳过 */
            if (k < words.size() && w == L"-filter") {
                const std::wstring f = EvLower(words[k]);
                DWORD id = 0xFFFFFFFFu;        /* 未识别 = 不动现有过滤器 (别悄悄清成"全部") */
                if (f == L"everything" || f == L"all") id = 0;
                else if (f == L"audio") id = 1;
                else if (f == L"compressed" || f == L"archive") id = 2;
                else if (f == L"document" || f == L"doc") id = 3;
                else if (f == L"executable" || f == L"exe") id = 4;
                else if (f == L"folder") id = 5;
                else if (f == L"picture" || f == L"image") id = 6;
                else if (f == L"video") id = 7;
                if (id != 0xFFFFFFFFu) InterlockedExchange(&g_clientFilter, (LONG)id);
            }
            if (k < words.size() && w == L"-sort") {
                const std::wstring s = EvLower(words[k]);
                DWORD sort = 0;
                if      (s == L"name")                          sort = 1;
                else if (s == L"path")                          sort = 3;
                else if (s == L"size")                          sort = 6;
                else if (s == L"extension" || s == L"ext")      sort = 7;
                else if (s == L"type")                          sort = 9;
                else if (s == L"modified" || s == L"date-modified")   sort = 14;
                else if (s == L"created"  || s == L"date-created")    sort = 12;
                else if (s == L"accessed" || s == L"date-accessed")   sort = 24;
                else if (s == L"attributes")                    sort = 15;
                else if (s == L"run-count")                     sort = 20;
                if (sort) InterlockedExchange(&g_clientSort, (LONG)sort);
            }
        }
        /* 其它开关: 忽略, 不猜 */
    }
    /* 叠加而不是整份覆盖: `-matchcase` 是"这次要区分大小写", 不该顺手把之前经
       WM_COMMAND 打开的正则 / 匹配路径一起清掉 (整份替换 = 那些开关被静默关掉)。
       同一句里先或后清: `-prefix -nosuffix` 这种写法按"关掉后缀"处理。 */
    if (flags || clearFlags) {
        const DWORD cur = (DWORD)InterlockedCompareExchange(&g_clientFlags, 0, 0);
        InterlockedExchange(&g_clientFlags, (LONG)((cur | flags) & ~clearFlags));
    }

    XjsWindowToken target = 0;
    if (newWindow && g_winNew) {
        XjsWindowToken tok = 0;
        if (g_winNew(g_ctx, 0, NULL, &tok) >= 0) target = tok;
    }
    if (g_host && g_host->SearchSetText)
        g_host->SearchSetText(g_ctx, target, EvUtf16ToUtf8(kw).c_str(), NULL, 1);
    if (show != SW_HIDE && g_host && g_host->ShowMainWindow)
        g_host->ShowMainWindow(g_ctx);
}

/* ==================== 服务窗: WM_USER 状态/动作 ==================== */

LRESULT OnIpcStatus(WPARAM wp, LPARAM lp) {
    if (!ServiceProbe()) return 0;              /* 禁用 = 对方检测不到服务 */
    const DWORD cmd = (DWORD)wp;
    const EvVersion ver = EvReportedVersion(ReadConfig());
    switch (cmd) {
        case EVERYTHING_IPC_GET_MAJOR_VERSION:  return ver.major;
        case EVERYTHING_IPC_GET_MINOR_VERSION:  return ver.minor;
        case EVERYTHING_IPC_GET_REVISION:       return ver.rev;
        case EVERYTHING_IPC_GET_BUILD_NUMBER:   return ver.build;
        case EVERYTHING_IPC_GET_TARGET_MACHINE: return EVERYTHING_IPC_TARGET_MACHINE_X64;
        case EVERYTHING_IPC_IS_DB_LOADED:
            return (g_engine && xjs_db_GetFileCount(g_engine) > 0) ? 1 : 0;
        case EVERYTHING_IPC_IS_DB_BUSY:
            return (g_engine && xjs_db_GetEngineState(g_engine) != 0) ? 1 : 0;
        case EVERYTHING_IPC_IS_ADMIN:          return 1;
        case EVERYTHING_IPC_IS_APPDATA:        return 0;
        case EVERYTHING_IPC_IS_SERVICE:        return 0;
        case EVERYTHING_IPC_IS_NTFS_DRIVE_INDEXED:
            return DriveIndexed((int)lp) ? 1 : 0;
        case EVERYTHING_IPC_IS_FAST_SORT: {
            /* lParam = 对方问的 EVERYTHING_IPC_SORT_*。与执行侧共用 ev_common.h 的映射表:
               有引擎排序字段且依赖的索引字段已开 = 能快排, 否则回 0 (对方会提示
               "未启用快速排序", 那是实话 —— 我们确实排不了这一档)。 */
            const EvSortFieldDef* d = EvSortFieldOf((DWORD)lp);
            return (d && EvSortFieldUsable(d, Fields())) ? 1 : 0;
        }
        case EVERYTHING_IPC_IS_FILE_INFO_INDEXED: {
            const EvFields f = Fields();
            switch ((DWORD)lp) {
                case EVERYTHING_IPC_FILE_INFO_FILE_SIZE:      return f.size   ? 1 : 0;
                case EVERYTHING_IPC_FILE_INFO_FOLDER_SIZE:
                    /* 引擎没有"目录递归大小"列, 但能一次返回整棵子树的每个文件大小,
                       对方自己累加即可 (D第三方文件管理器的文件夹大小就是这么算的) —— 如实回 1。 */
                    return 1;
                case EVERYTHING_IPC_FILE_INFO_DATE_CREATED:   return f.create ? 1 : 0;
                case EVERYTHING_IPC_FILE_INFO_DATE_MODIFIED:  return f.modify ? 1 : 0;
                case EVERYTHING_IPC_FILE_INFO_DATE_ACCESSED:  return f.access ? 1 : 0;
                case EVERYTHING_IPC_FILE_INFO_ATTRIBUTES:     return f.attrs  ? 1 : 0;
                default: return 0;
            }
        }
        /* 运行历史是插件自有账本, 这两个动作可以如实完成 */
        case EVERYTHING_IPC_SAVE_RUN_HISTORY:   RunsFlush(); return 1;
        case EVERYTHING_IPC_DELETE_RUN_HISTORY: RunsClear(); return 1;

        /* 以下全部是"引擎/宿主限制, 不代对方动本机" (见 说明.md):
           EXIT / 100-205 安装卸载快捷方式/URL协议/自启 / 300-305 状态查询。
           宿主索引库是运行期产物, 插件不手改; 全库重建也不是插件能安全代劳的动作。
           重建/保存/重启这几条显式记一笔再回 0, 不走静默 default —— 对方点了"重建索引"
           却什么都没发生时, 日志里要能查到是我们拒绝的, 不是消息没收到。 */
        case EVERYTHING_IPC_REBUILD_DB:
        case EVERYTHING_IPC_UPDATE_ALL_FOLDER_INDEXES:
        case EVERYTHING_IPC_SAVE_DB:
        case EVERYTHING_IPC_QUEUE_REBUILD_DB:
        case EV_IPC_SAVE_DB_NOW:
            Log(1, "IPC 重建/保存索引库请求 (cmd=" + std::to_string((unsigned long long)cmd) +
                   "): 宿主索引库不代重建/代保存, 回 0");
            return 0;
        case EV_IPC_RESTART:
            Log(1, "IPC RESTART(6): 不代重启宿主进程, 回 0");
            return 0;
        default: return 0;
    }
}

/* ==================== 搜索窗代理: WM_USER 500-518 ==================== */

LRESULT OnClientIpcStatus(WPARAM wp) {
    if (!ServiceProbe()) return 0;
    const DWORD cmd = (DWORD)wp;
    const DWORD flags = (DWORD)InterlockedCompareExchange(&g_clientFlags, 0, 0);
    const std::string j = SettingsJson();
    switch (cmd) {
        case EVERYTHING_IPC_IS_MATCH_CASE:        return (flags & EVERYTHING_IPC_MATCHCASE) ? 1 : 0;
        case EVERYTHING_IPC_IS_MATCH_WHOLE_WORD:  return (flags & EVERYTHING_IPC_MATCHWHOLEWORD) ? 1 : 0;
        case EVERYTHING_IPC_IS_MATCH_PATH:        return (flags & EVERYTHING_IPC_MATCHPATH) ? 1 : 0;
        case EVERYTHING_IPC_IS_MATCH_DIACRITICS:  return (flags & EVERYTHING_IPC_MATCHDIACRITICS) ? 1 : 0;
        case EVERYTHING_IPC_IS_REGEX:             return (flags & EVERYTHING_IPC_REGEX) ? 1 : 0;
        case EVERYTHING_IPC_IS_FILTERS:           return EvJsonBoolRaw(j, "显示筛选框", false) ? 1 : 0;
        case EVERYTHING_IPC_IS_PREVIEW:           return EvJsonBoolRaw(j, "预览", false) ? 1 : 0;
        case EVERYTHING_IPC_IS_STATUS_BAR:        return EvJsonBoolRaw(j, "显示状态栏", true) ? 1 : 0;
        case EVERYTHING_IPC_IS_DETAILS: {
            std::string view;
            return (EvJsonRaw(j, "视图", &view) && view == "details") ? 1 : 0;
        }
        case EVERYTHING_IPC_GET_THUMBNAIL_SIZE:   return 0;
        case EVERYTHING_IPC_GET_SORT:             return (LRESULT)InterlockedCompareExchange(&g_clientSort, 0, 0);
        case EVERYTHING_IPC_GET_ON_TOP:           return EvJsonBoolRaw(j, "置顶", false) ? 1 : 0;
        case EVERYTHING_IPC_GET_FILTER:           return (LRESULT)InterlockedCompareExchange(&g_clientFilter, 0, 0);
        case EVERYTHING_IPC_GET_FILTER_INDEX:     return 0;
        /* ---- 1.5 的五个状态查询 ----
           前缀/后缀是真支持的 (翻译层 st.prefix/st.suffix 已在跑), 所以如实回开关状态:
           对方勾了"匹配前缀"再问一句却得到"没开", 它的复选框会弹回去。
           忽略标点: 本机拿真 1.5.0.1423b 与插件各跑同一批 12 条查询 (KERNELBASE dll /
           KERNELBASEdll / GdiPlus-dll / ntdll,lib / ntdll lib / msctf ini ...) 计数逐条相同
           (49/0/49/49/0/0/6/70/0/70/0/21) —— 本程序的分词匹配天然就把点号当分隔, 与对方
           "忽略标点"的**结果**一致, 所以这一条回 1 不是冒充, 是有实测的等价。
           忽略空白: 真 1.5 默认也是 0, 照实回 0。
           边打边找宿主本来就是, 回 1。 */
        case EVERYTHING_IPC_IS_MATCH_PREFIX:      return (flags & EVERYTHING_IPC_MATCHPREFIX) ? 1 : 0;
        case EVERYTHING_IPC_IS_MATCH_SUFFIX:      return (flags & EVERYTHING_IPC_MATCHSUFFIX) ? 1 : 0;
        case EVERYTHING_IPC_IS_IGNORE_PUNCTUATION: return 1;
        case EVERYTHING_IPC_IS_IGNORE_WHITESPACE:  return 0;
        case EVERYTHING_IPC_IS_SEARCH_AS_YOU_TYPE: return 1;
        /* 1.5 的文件夹侧栏: 宿主没有侧栏这个部件, 宽度查询回 0、设置请求不接 */
        case EV_IPC_IS_FOLDER_SIDEBAR_SUBFOLDERS:
        case EV_IPC_GET_LEFT_SIDEBAR_WIDE:
        case EV_IPC_GET_RIGHT_SIDEBAR_WIDE:
        case EV_IPC_SET_LEFT_SIDEBAR_WIDE:
        case EV_IPC_SET_RIGHT_SIDEBAR_WIDE:       return 0;
        default: return 0;
    }
}

/* ==================== 搜索窗代理: WM_COMMAND ====================
   只接"改本进程窗口/搜索状态"的命令。作用于"对方选中项"的文件操作命令
   (打开/删除/重命名/复制路径…) 没有上下文, 又都是不可逆动作, 一律不接。 */
void SetFlags(DWORD set, DWORD clear) {
    const DWORD cur = (DWORD)InterlockedCompareExchange(&g_clientFlags, 0, 0);
    InterlockedExchange(&g_clientFlags, (LONG)((cur | set) & ~clear));
}

void WindowCmd(const char* cmd) {
    if (g_winCmd && g_ctx) g_winCmd(g_ctx, 0, cmd);
}

void SettingsSet(const char* json) {
    if (g_setSet && g_ctx) g_setSet(g_ctx, 0, json);
}

LRESULT OnClientCommand(WPARAM wp) {
    if (!ServiceProbe()) return 0;
    const DWORD id = LOWORD(wp);
    switch (id) {
        /* 显示 / 新建 / 隐藏 (对方的"退出"只映射到宿主隐藏, 绝不真退进程) */
        case EVERYTHING_IPC_ID_TRAY_SHOW_SEARCH_WINDOW:
        case EVERYTHING_IPC_ID_TRAY_TOGGLE_SEARCH_WINDOW:
        case EVERYTHING_IPC_ID_SEARCH_EDIT_FOCUS:
            if (g_host && g_host->ShowMainWindow) g_host->ShowMainWindow(g_ctx);
            return 1;
        case EVERYTHING_IPC_ID_TRAY_NEW_SEARCH_WINDOW:
        case EVERYTHING_IPC_ID_FILE_NEW_WINDOW:
            if (g_winNew) { XjsWindowToken tok = 0; g_winNew(g_ctx, 0, NULL, &tok); }
            return 1;
        case EVERYTHING_IPC_ID_TRAY_EXIT:
        case EVERYTHING_IPC_ID_FILE_EXIT:
        case EVERYTHING_IPC_ID_FILE_CLOSE:
            WindowCmd("dismiss");
            return 1;
        case EVERYTHING_IPC_ID_VIEW_REFRESH:      WindowCmd("refresh");   return 1;
        case EVERYTHING_IPC_ID_VIEW_GOTO_BACK:    WindowCmd("back");      return 1;
        case EVERYTHING_IPC_ID_VIEW_GOTO_FORWARD: WindowCmd("forward");   return 1;
        case EVERYTHING_IPC_ID_TOOLS_OPTIONS:
            if (g_setWin) { char buf[64]; g_setWin(g_ctx, "open", NULL, buf, (int)sizeof(buf)); }
            else WindowCmd("openSettings");
            return 1;

        /* 外观: 能一一对应的档位走设置页同一入口; toggle 类先读现值再取反,
           不假装"点了一下"却什么都没改。"搜索时置顶"宿主没这一档, 如实回 0。 */
        case EVERYTHING_IPC_ID_VIEW_STATUS_BAR: {
            const std::string j = SettingsJson();
            SettingsSet(EvJsonBoolRaw(j, "显示状态栏", true) ? "{\"显示状态栏\":false}" : "{\"显示状态栏\":true}");
            return 1;
        }
        case EVERYTHING_IPC_ID_VIEW_PREVIEW: {
            const std::string j = SettingsJson();
            SettingsSet(EvJsonBoolRaw(j, "预览", false) ? "{\"预览\":false}" : "{\"预览\":true}");
            return 1;
        }
        case EVERYTHING_IPC_ID_VIEW_DETAILS:      SettingsSet("{\"视图\":\"details\"}"); return 1;
        case EVERYTHING_IPC_ID_VIEW_ONTOP_ALWAYS: SettingsSet("{\"置顶\":true}");        return 1;
        case EVERYTHING_IPC_ID_VIEW_ONTOP_NEVER:  SettingsSet("{\"置顶\":false}");       return 1;
        case EVERYTHING_IPC_ID_VIEW_ONTOP_WHILE_SEARCHING: return 0;
        case EVERYTHING_IPC_ID_VIEW_SHOW_STATUS_BAR:  SettingsSet("{\"显示状态栏\":true}");  return 1;
        case EVERYTHING_IPC_ID_VIEW_HIDE_STATUS_BAR:  SettingsSet("{\"显示状态栏\":false}"); return 1;
        case EVERYTHING_IPC_ID_VIEW_SHOW_PREVIEW:     SettingsSet("{\"预览\":true}");       return 1;
        case EVERYTHING_IPC_ID_VIEW_HIDE_PREVIEW:     SettingsSet("{\"预览\":false}");      return 1;

        /* 匹配开关 (改的是后续 IPC 查询的 search_flags) */
        case EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_CASE:
        case EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_WHOLE_WORD:
        case EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_PATH:
        case EVERYTHING_IPC_ID_SEARCH_TOGGLE_REGEX:
        case EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_DIACRITICS: {
            DWORD bit = 0;
            if (id == EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_CASE)        bit = EVERYTHING_IPC_MATCHCASE;
            if (id == EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_WHOLE_WORD)  bit = EVERYTHING_IPC_MATCHWHOLEWORD;
            if (id == EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_PATH)        bit = EVERYTHING_IPC_MATCHPATH;
            if (id == EVERYTHING_IPC_ID_SEARCH_TOGGLE_REGEX)              bit = EVERYTHING_IPC_REGEX;
            if (id == EVERYTHING_IPC_ID_SEARCH_TOGGLE_MATCH_DIACRITICS)  bit = EVERYTHING_IPC_MATCHDIACRITICS;
            const DWORD cur = (DWORD)InterlockedCompareExchange(&g_clientFlags, 0, 0);
            InterlockedExchange(&g_clientFlags, (LONG)(cur ^ bit));
            return 1;
        }
        case EVERYTHING_IPC_ID_SEARCH_ENABLE_MATCH_CASE:       SetFlags(EVERYTHING_IPC_MATCHCASE, 0);       return 1;
        case EVERYTHING_IPC_ID_SEARCH_ENABLE_MATCH_WHOLE_WORD: SetFlags(EVERYTHING_IPC_MATCHWHOLEWORD, 0); return 1;
        case EVERYTHING_IPC_ID_SEARCH_ENABLE_MATCH_PATH:       SetFlags(EVERYTHING_IPC_MATCHPATH, 0);       return 1;
        case EVERYTHING_IPC_ID_SEARCH_ENABLE_REGEX:            SetFlags(EVERYTHING_IPC_REGEX, 0);           return 1;
        case EVERYTHING_IPC_ID_SEARCH_ENABLE_MATCH_DIACRITICS: SetFlags(EVERYTHING_IPC_MATCHDIACRITICS, 0); return 1;
        case EVERYTHING_IPC_ID_SEARCH_DISABLE_MATCH_CASE:      SetFlags(0, EVERYTHING_IPC_MATCHCASE);       return 1;
        case EVERYTHING_IPC_ID_SEARCH_DISABLE_MATCH_WHOLE_WORD:SetFlags(0, EVERYTHING_IPC_MATCHWHOLEWORD); return 1;
        case EVERYTHING_IPC_ID_SEARCH_DISABLE_MATCH_PATH:      SetFlags(0, EVERYTHING_IPC_MATCHPATH);       return 1;
        case EVERYTHING_IPC_ID_SEARCH_DISABLE_REGEX:           SetFlags(0, EVERYTHING_IPC_REGEX);           return 1;
        case EVERYTHING_IPC_ID_SEARCH_DISABLE_MATCH_DIACRITICS:SetFlags(0, EVERYTHING_IPC_MATCHDIACRITICS); return 1;

        /* 内置过滤器 (40116-40130): 映射成扩展名条件, 见 ev_translate.cpp 的 FILTER_EXTS */
        case 40116: case 40117: case 40118: case 40119: case 40120:
        case 40121: case 40122: case 40123: case 40124: case 40125:
        case 40126: case 40127: case 40128: case 40129: case 40130: {
            DWORD f = 0;
            if (id >= 40117 && id <= 40123) f = id - 40116;
            if (id >= 40124 && id <= 40130) f = id - 40123;
            InterlockedExchange(&g_clientFilter, (LONG)f);
            return 1;
        }

        /* 排序列 (41300-41312): 存进搜索窗状态, 既供 EVERYTHING_IPC_GET_SORT 回读,
           也作为后续查询没带 sort_type 时的默认排序档 (见 EvRequestedSort) */
        case 41300: case 41301: case 41302: case 41303: case 41304:
        case 41305: case 41306: case 41307: case 41308: case 41309:
        case 41310: case 41311: case 41312: {
            static const DWORD kSort[] = { 1, 3, 6, 7, 9, 14, 12, 15, 17, 20, 22, 24, 26 };
            const size_t k = (size_t)(id - 41300);
            if (k < sizeof(kSort) / sizeof(kSort[0]))
                InterlockedExchange(&g_clientSort, (LONG)kSort[k]);
            return 1;
        }

        /* 索引重建 / 文件列表 / 书签 / 列显隐 / 文件操作: 无对应能力或属危险动作, 不接 */
        default: return 0;
    }
}

/* ==================== 服务窗: WM_COPYDATA ==================== */

LRESULT OnCopyData(HWND hwnd, WPARAM wp, const COPYDATASTRUCT* cds) {
    (void)hwnd;
    if (!cds) return FALSE;
    if (!ServiceProbe()) return FALSE;
    switch ((DWORD)cds->dwData) {
        case EVERYTHING_IPC_COPYDATA_COMMAND_LINE_UTF8: {
            if (!cds->lpData || cds->cbData <= sizeof(DWORD)) return FALSE;
            const BYTE* p = (const BYTE*)cds->lpData;
            DWORD show = SW_SHOWNORMAL;
            memcpy(&show, p, sizeof(DWORD));       /* SW_*: SW_HIDE 时只填词不亮窗 */
            g_命令行队列.emplace_back(CopyDataUtf8(cds, sizeof(DWORD)), (int)show);
            if (!PostMessageW(g_hwnd, EV_WM_COMMANDLINE, 0, 0)) {
                g_命令行队列.pop_back();
                return FALSE;
            }
            return TRUE;
        }
        case EVERYTHING_IPC_COPYDATAQUERYA:
        case EVERYTHING_IPC_COPYDATAQUERYW:
        case EVERYTHING_IPC_COPYDATA_QUERY2A:
        case EVERYTHING_IPC_COPYDATA_QUERY2W: {
            const DWORD d = (DWORD)cds->dwData;
            const bool wide = (d == EVERYTHING_IPC_COPYDATAQUERYW || d == EVERYTHING_IPC_COPYDATA_QUERY2W);
            const bool v2 = (d == EVERYTHING_IPC_COPYDATA_QUERY2A || d == EVERYTHING_IPC_COPYDATA_QUERY2W);
            EvRequest req;
            const bool ok = v2 ? ParseQuery2(cds, wp, wide, &req) : ParseQuery1(cds, wp, wide, &req);
            if (!ok) return FALSE;
            PushRequest(std::move(req));
            return TRUE;
        }
        case EVERYTHING_IPC_COPYDATA_GET_RUN_COUNTA: return OnRunCount(cds, false, 0);
        case EVERYTHING_IPC_COPYDATA_GET_RUN_COUNTW: return OnRunCount(cds, true,  0);
        case EVERYTHING_IPC_COPYDATA_SET_RUN_COUNTA: return OnRunCount(cds, false, 1);
        case EVERYTHING_IPC_COPYDATA_SET_RUN_COUNTW: return OnRunCount(cds, true,  1);
        case EVERYTHING_IPC_COPYDATA_INC_RUN_COUNTA: return OnRunCount(cds, false, 2);
        case EVERYTHING_IPC_COPYDATA_INC_RUN_COUNTW: return OnRunCount(cds, true,  2);
        default: return FALSE;
    }
}

/* ==================== 窗口过程 ==================== */

LRESULT CALLBACK EvWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE)          return 0;   /* 外部程序不许关掉服务窗 */
    if (msg == EV_WM_IPC)         return OnIpcStatus(wp, lp);
    if (msg == WM_COPYDATA)       return OnCopyData(hwnd, wp, (const COPYDATASTRUCT*)lp);
    if (msg == EV_WM_COMMANDLINE) { HandleCommandLine(); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK EvClientWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE)          return 0;
    if (msg == EV_WM_IPC)         return OnClientIpcStatus(wp);
    if (msg == WM_COMMAND)        return OnClientCommand(wp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ==================== 收尾 ==================== */

void ShutdownInternal() {
    {
        std::lock_guard<std::mutex> lk(g_qMx);
        InterlockedExchange(&g_stopping, 1);
        InterlockedExchange(&g_服务窗就绪, 0);
        g_q.clear();
        g_lastSeq.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_广播锁);
        g_待广播 = false;
    }
    g_广播唤醒.notify_all();
    g_qCv.notify_all();
    if (g_doneEv) SetEvent(g_doneEv);
    ev::PipeStop();
    if (g_worker.joinable()) g_worker.join();
    if (g_广播线程.joinable()) g_广播线程.join();
    g_命令行队列.clear();
    if (g_clientHwnd) { DestroyWindow(g_clientHwnd); g_clientHwnd = NULL; }
    if (g_hwnd)       { DestroyWindow(g_hwnd);       g_hwnd = NULL; }
    if (g_res && g_engine) { xjs_result_Destroy(g_res); g_res = NULL; }
    if (g_doneEv) { CloseHandle(g_doneEv); g_doneEv = NULL; }
    g_cfgGet = NULL;
    g_setGet = NULL;
    g_setSet = NULL;
    g_winCmd = NULL;
    g_winNew = NULL;
    g_setWin = NULL;
    g_nlSentence = NULL;
    g_host = NULL;
    g_ctx = NULL;
}

}  /* namespace */

/* ==================== 内部接缝 (窗口消息路线 ↔ 命名管道路线) ====================
   管道侧要的每一项都只有一个入口, 全部转发到上面那份实现, 不另写第二套口径。 */
namespace ev {

xjs_engine* Engine() { return g_engine; }
EvConfig  Config()   { return ReadConfig(); }
EvFields  IndexFields() { return Fields(); }
EvVersion Version()  { return EvReportedVersion(ReadConfig()); }
bool DbLoaded()      { return g_engine && xjs_db_GetFileCount(g_engine) > 0; }
bool ServiceOn()     { return InterlockedCompareExchange(&g_serviceOn, 0, 0) != 0; }
/* 管道接收线程每轮判定闸门要用它: 宿主禁用后重新启用不重跑 Init, 也没有 OnEnabled,
   只靠这个探测才能让管道自己回来。 */
bool ServiceAllowed() { return ServiceProbe(); }
void Log(int level, const std::string& s) { ::Log(level, s); }
void NoteError(const std::wstring& w)     { ::NoteError(w); }
void Enqueue(EvRequest&& req)             { PushRequest(std::move(req)); }
void DiagDump(const std::string& text)    { DumpDiag(text); }
void QueryCore(const EvRequest& req, const EvConfig& cfg, CoreResult* out, std::string* diag) {
    ::RunEngineCore(req, cfg, out, diag);
}
unsigned long long ToFileTime(long long unixMs) { return ::ToFileTime(unixMs); }
std::wstring Highlight(const std::wstring& text, const std::vector<std::wstring>& terms) {
    return ::Highlight(text, terms);
}
bool  RunHistoryOn()                             { return ReadConfig().runHistory; }
DWORD RunGet(const std::wstring& p)              { return RunsGet(p).count; }
unsigned long long RunLastMs(const std::wstring& p) { return (unsigned long long)RunsGet(p).lastMs; }
void  RunSet(const std::wstring& p, DWORD count) { RunsSet(p, count, true); }
DWORD RunInc(const std::wstring& p)              { return RunsInc(p); }

}  /* namespace ev */

/* ==================== 插件导出面 ==================== */

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo),
    "everything-bridge", "1.3.2"
};

extern "C" __declspec(dllexport) const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    return &s_info;
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx,
                                                                    const XjsPluginHost* host) {
    if (!ctx || !host) return XJS_PLUGIN_ERR_ARG;
    g_ctx = ctx;
    g_host = host;
    g_engine = xjs_GetDefaultEngine();
    g_doneEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_doneEv) return XJS_PLUGIN_ERR_FAIL;
    if (host->size >= offsetof(XjsPluginHost, QueryApi) + sizeof(void*) && host->QueryApi) {
        g_cfgGet = (XjsApiConfigGet)      host->QueryApi(ctx, XJS_API_CONFIG_GET);
        g_setGet = (XjsApiSettingsGet)    host->QueryApi(ctx, XJS_API_SETTINGS_GET);
        g_setSet = (XjsApiSettingsSet)    host->QueryApi(ctx, XJS_API_SETTINGS_SET);
        g_winCmd = (XjsApiWindowCmd)      host->QueryApi(ctx, XJS_API_WINDOW_CMD);
        g_winNew = (XjsApiWindowCreate)   host->QueryApi(ctx, XJS_API_WINDOW_CREATE);
        g_setWin = (XjsApiSettingsWindow) host->QueryApi(ctx, XJS_API_SETTINGS_WINDOW);
        /* 2026-11-09 新增: 旧宿主 QueryApi 不认这个名字 = NULL, 一句话查询会干净回空并写进诊断 */
        g_nlSentence = (XjsApiNlSentence) host->QueryApi(ctx, XJS_API_NL_SENTENCE);
    }

    InterlockedExchange(&g_serviceOn, 1);
    InterlockedExchange(&g_stopping, 0);
    InterlockedExchange(&g_clientFlags, 0);
    InterlockedExchange(&g_clientFilter, 0);
    InterlockedExchange(&g_clientSort, EVERYTHING_IPC_SORT_NAME_ASCENDING);
    g_worker = std::thread(WorkerMain);
    g_广播线程 = std::thread(广播线程入口);

    if (!EnsureWindow(false)) {
        NoteError(L"服务窗未建立: 已有同名同类协议服务在运行");
        /* 不算加载失败: 用户关掉那个程序后可在详情页一键重启服务 */
    }
    if (!EnsureClientWindow()) NoteError(L"搜索窗代理未建立 (仅影响菜单/状态命令)");
    /* 协议 1.5 的 v3 客户端只连命名管道, 不会退回去连窗口消息 —— 这一条不启动,
       报 1.5 就是空话。线程无条件起: 「启用命名管道服务」这个开关由接收线程每轮重判的闸门
       处理 (关掉时收掉全部实例, 客户端拿到 FILE_NOT_FOUND), 这样中途改开关立刻生效,
       不必重启宿主 —— 宿主没有配置变更回调, 靠"Init 时读一次"会永远起不来。 */
    ev::PipeStart();
    BroadcastCreated();
    return XJS_PLUGIN_OK;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx*) {
    ShutdownInternal();
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnHostGone(XjsPluginCtx*) {
    ShutdownInternal();
}

/* 禁用 = 服务闸关, 窗口留着 (不卸载、重新启用也不重跑 Init)。
   版本查询与查询都会因此回 0/FALSE, 对方会认为服务不在。
   命名管道这一侧只关门不收人: 叫醒接收线程把实例全部收掉, 1.5 客户端连不上才会判定
   "没在运行"。**禁止在这里 join 接收线程** —— 重新启用没有 OnEnabled 回调, 线程一停
   管道就永久没了 (窗口消息照旧正常, 极难察觉)。 */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnDisabled(XjsPluginCtx*) {
    InterlockedExchange(&g_serviceOn, 0);
    g_命令行队列.clear();
    ev::PipeRecheck();
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(XjsPluginCtx*,
                                                                          const char* cmdIdUtf8,
                                                                          XjsWindowToken,
                                                                          const int*, int, int) {
    if (!cmdIdUtf8) return;
    const std::string cmd = cmdIdUtf8;

    if (cmd == "svc-restart" || cmd == "svc-rebroadcast") {
        const bool wasOff = InterlockedCompareExchange(&g_serviceOn, 0, 0) == 0;
        if (wasOff) InterlockedExchange(&g_serviceOn, 1);
        const bool ok = EnsureWindow(true);   /* 提示统一由下面这一条 Toast 给, 别弹两条 */
        EnsureClientWindow();
        if (ok) { ev::PipeStart(); ev::PipeRecheck(); }   /* 两条路线一起回到服务状态 */
        if (ok) BroadcastCreated();
        Toast(ok ? L"everything兼容服务窗口已就绪；启用服务时将在后台广播上线通知"
                 : L"服务未能接管: 请先退出另一个同类协议程序",
              ok ? XJS_PLUGIN_TOAST_SUCCESS : XJS_PLUGIN_TOAST_WARN);
        return;
    }

    if (cmd == "svc-diag") {
        std::string d;
        { std::lock_guard<std::mutex> lk(g_qMx); d = g_lastDiag; }
        if (d.empty()) {
            Toast(L"还没有收到过查询：请先在对方程序里搜一次，再点这里。", XJS_PLUGIN_TOAST_INFO);
            return;
        }
        if (g_host && g_ctx &&
            g_host->size >= offsetof(XjsPluginHost, ClipboardSetText) + sizeof(void*) &&
            g_host->ClipboardSetText) {
            g_host->ClipboardSetText(g_ctx, d.c_str());
            Toast(L"最近一次查询的诊断已复制到剪贴板", XJS_PLUGIN_TOAST_SUCCESS);
        } else {
            Toast(L"当前宿主不支持写剪贴板", XJS_PLUGIN_TOAST_WARN);
        }
        return;
    }

    if (cmd == "svc-status") {
        std::wstring err;
        { std::lock_guard<std::mutex> lk(g_qMx); err = g_lastError; }
        const int state = g_engine ? xjs_db_GetEngineState(g_engine) : -1;
        const EvFields f = Fields();
        const EvConfig cfg = ReadConfig();
        std::wstring msg = std::wstring(L"服务: ") +
            (InterlockedCompareExchange(&g_serviceOn, 0, 0) ? L"已启用" : L"已停用") +
            L" | 窗口: " + (g_hwnd && IsWindow(g_hwnd) ? L"已接管" : L"未接管") +
            L" | 搜索窗: " + (g_clientHwnd && IsWindow(g_clientHwnd) ? L"已接管" : L"未接管") +
            L" | 已处理 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statQuery, 0, 0)) +
            L" 次查询 / 回包 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statReply, 0, 0)) +
            L" 次 / 失败 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statFail, 0, 0)) +
            L" 次 | 引擎状态 " + std::to_wstring((long long)state) +
            L" | 索引字段: " + (f.size ? L"大小" : L"大小(未开)") + L"/" +
                               (f.modify ? L"修改" : L"修改(未开)") + L"/" +
                               (f.create ? L"创建" : L"创建(未开)") + L"/" +
                               (f.access ? L"访问" : L"访问(未开)") + L"/" +
                               (f.attrs ? L"属性" : L"属性(未开)") +
            L" | 名称序改按评分: " + (cfg.nameSortByRating ? L"开" : L"关(名称序按文件名排)") +
                               (f.rating ? L"" : L"·评分字段未开") +
            L" | 一句话: " + (cfg.sentenceEnabled ? L"开" : L"关") +
                             (g_nlSentence ? L"·拆句接口就绪" : L"·宿主无拆句接口(需更新主程序)") +
            L"·已用 " + std::to_wstring((long long)InterlockedCompareExchange(&g_statSentence, 0, 0)) + L" 次";
        msg += ev::PipeStatusText();
        if (!err.empty()) msg += L" | 最近: " + err;
        Toast(msg, g_hwnd ? XJS_PLUGIN_TOAST_INFO : XJS_PLUGIN_TOAST_WARN);
    }
}
