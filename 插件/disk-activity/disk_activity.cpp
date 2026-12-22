/*
 * disk_activity.cpp — 「磁盘活动」插件（仅 Windows）
 *
 * 设计要点（2026-12-22）:
 *   - 解耦: 引擎（xunjieso）只作只读状态字典（路径 → 文件ID → 类型/大小/是否索引）,
 *     不注册任何引擎回调（不抢宿主的 SYNC_AFTER 槽）、不写引擎库、不写任何磁盘文件。
 *   - 数据源: 插件自建 ETW 实时会话（Microsoft-Windows-Kernel-File）:
 *       Create/Close 维护 FileObject → 路径映射, Read/Write 累加字节,
 *       Rename/Delete 计目录改动, 全部按秒/分钟桶聚合在内存里。
 *   - 关联账本（引擎式紧凑存储，v1.4.0）: 不记逐条 I/O 事件，按 (pid, 文件, 分钟) 聚合会话;
 *     路径驻留池（去重 + 槽位复用）+ 固定 64B 会话块（段表空洞复用，65536 条硬顶）;
 *     只在宿主退出通知 OnHostGone 时落盘一次，Init 时加载，运行期不写盘。
 *   - 自身写入量 = 0（运行期）: 不写日志文件、不保存窗口位置、不用 StorageSet;
 *     头部常驻 "本程序写盘 / 插件仅退出落盘" 自监控条。
 *   - 需管理员权限才能开启 ETW; 无权限时窗口给出明确提示并仍可查看引擎状态。
 */
#include "xjs_plugin_window.h"
#include "xjs_dataset_api.h"
#include "xunjieso.h"

#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#ifdef ShellExecuteW
#undef ShellExecuteW
#endif
#include <shellapi.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QSaveFile>
#include <QStandardPaths>
#include <QPixmap>
#include <QHideEvent>
#include <QShowEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QPainterPath>
#include <QLinearGradient>
#include <QVBoxLayout>
#include <QPolygonF>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

/* 插件公共头把几个窗口函数重定向到 xjsp:: 兼容层（g_hwnd 是 Qt 窗口指针）。
   本文件需要按真实原生 HWND 校正客户区宽度 / 取屏幕窗口，故这三枚解绑走 user32。 */
#ifdef _WIN32
#undef GetClientRect
#undef GetWindowRect
#undef SetWindowPos
#undef IsIconic
#endif

static XjsPluginCtx* g_ctx = nullptr;
static const XjsPluginHost* g_host = nullptr;
static HWND g_hwnd = nullptr;
static uint32_t g_ownPid = 0;
static std::wstring g_selfDir;      /* 本插件 DLL 所在目录（口径: 该目录内 I/O 不计入目录/文件榜） */
static std::atomic<bool> g_recordReads{ true };   /* 声明式配置「记录读取关联」: 关联账本是否记读取（默认开） */
static std::atomic<bool> g_anomAlertsOn{ true };  /* 声明式配置「异常行为提醒」: 是否采集/显示异常提醒（默认开） */
static std::atomic<bool> g_bgRecord{ true };      /* 声明式配置「后台记录」: 未打开窗口也持续采集（默认开） */
static std::atomic<bool> g_mainWinOpen{ false };  /* 主窗当前是否打开（后台记录关闭时门控采集） */
static std::atomic<bool> g_previewOpen{ false };  /* 预览面板/文本预览当前是否打开 */
static std::atomic<uint64_t> g_bgTickAt{ 0 };     /* 后台维护线程最近心跳（Unix 秒，0=未运行） */
static std::thread g_bgThread;
static std::mutex g_bgMu;
static std::condition_variable g_bgCv;
static bool g_bgStop = false;

/* 当前是否应采集：后台记录开时始终采集；关闭时仅在主窗或预览面板打开期间采集 */
static inline bool DaRecordingNow(void)
{
    if (g_bgRecord.load(std::memory_order_relaxed)) return true;
    return g_mainWinOpen.load(std::memory_order_relaxed) || g_previewOpen.load(std::memory_order_relaxed);
}
static bool DaCfgBool(const QJsonValue& v, bool defVal)
{
    if (v.isBool()) return v.toBool();
    if (v.isDouble()) return v.toInt() != 0;
    if (v.isString()) {
        const QString s = v.toString().trimmed().toLower();
        if (s == QStringLiteral("0") || s == QStringLiteral("false") || s == QStringLiteral("off") || s == QStringLiteral("关")) return false;
        if (s.isEmpty()) return defVal;
        return true;
    }
    return defVal;
}

/* 读取声明式配置（manifest "配置"; 用户可在插件商城详情页切换，宿主改动后回调 OnConfigChanged） */
static void LoadPluginConfig(void)
{
    if (!g_host || !g_ctx || !g_host->QueryApi) return;
    const XjsApiConfigGet fn = (XjsApiConfigGet)g_host->QueryApi(g_ctx, XJS_API_CONFIG_GET);
    if (!fn) return;
    char buf[4096] = {};
    const int n = fn(g_ctx, buf, (int)sizeof(buf) - 1);
    if (n <= 0) return;
    const int len = std::min(n, (int)sizeof(buf) - 1);
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(buf, len), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return;
    const QJsonObject obj = doc.object();
    g_recordReads.store(DaCfgBool(obj.value(QStringLiteral("记录读取关联")), true));
    g_anomAlertsOn.store(DaCfgBool(obj.value(QStringLiteral("异常行为提醒")), true));
    g_bgRecord.store(DaCfgBool(obj.value(QStringLiteral("后台记录")), true));
}

/* ==================== 时间与路径小工具 ==================== */
static const uint64_t kEpochDiff = 116444736000000000ULL;   /* 1601 → 1970 的 100ns 数 */

static inline uint64_t SecFromFileTime(int64_t ft)
{
    if (ft <= (int64_t)kEpochDiff) return 0;
    return (uint64_t)(((uint64_t)ft - kEpochDiff) / 10000000ULL);
}
static inline uint64_t NowSecFromSystem(void)
{
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return SecFromFileTime((int64_t)u.QuadPart);
}
static inline bool StartsNoCase(const std::wstring& s, const std::wstring& pre)
{
    if (pre.empty() || s.size() < pre.size()) return false;
    return _wcsnicmp(s.c_str(), pre.c_str(), pre.size()) == 0;
}
static inline std::wstring ParentOf(const std::wstring& p)
{
    const size_t k = p.rfind(L'\\');
    if (k == std::wstring::npos) return L"";
    if (k == 0) return L"\\";
    if (k == 2 && p.size() >= 3 && p[1] == L':') return p.substr(0, 2);   /* C:\x → C: */
    return p.substr(0, k);
}
static inline int DriveIndexOf(const std::wstring& p)
{
    if (p.size() >= 2 && p[1] == L':' && iswalpha(p[0])) return (int)(towupper(p[0]) - L'A');
    return -1;
}
/* 查询进程可执行文件名（基名）与完整路径；失败返回空串（显示层统一回落「未知进程」）。
   进程可能在 ETW 缓冲延迟期间就退出了，OpenProcess 取不到时会由 Microsoft-Windows-Kernel-Process
   的 ProcessStart/Rundown 事件回填到 PID→文件名缓存。 */
static std::wstring QueryProcNameFull(uint32_t pid, std::wstring* imageOut = nullptr)
{
    if (imageOut) imageOut->clear();
    if (pid == 0) return L"System Idle";
    if (pid == 4) return L"System";
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return std::wstring();
    wchar_t buf[1024] = {};
    DWORD n = 1023;
    std::wstring name;
    if (QueryFullProcessImageNameW(h, 0, buf, &n) && n > 0) {
        std::wstring full(buf, n);
        if (imageOut) *imageOut = full;
        const size_t k = full.rfind(L'\\');
        name = (k == std::wstring::npos) ? full : full.substr(k + 1);
    }
    CloseHandle(h);
    return name;
}

/* ==================== 设备路径 → 盘符 ==================== */
struct DevMap { std::wstring dev; std::wstring drv; };
static std::vector<DevMap> g_devMap;
static void BuildDevMap()
{
    g_devMap.clear();
    wchar_t drives[512] = {};
    const DWORD n = GetLogicalDriveStringsW(511, drives);
    if (n == 0 || n >= 511) return;
    for (const wchar_t* p = drives; *p; p += wcslen(p) + 1) {
        std::wstring d(p);
        if (d.size() < 2) continue;
        wchar_t dev[1024] = {};
        if (QueryDosDeviceW(d.substr(0, 2).c_str(), dev, 1024) && dev[0]) {
            g_devMap.push_back({ std::wstring(dev), d.substr(0, 2) });
        }
    }
    std::sort(g_devMap.begin(), g_devMap.end(),
              [](const DevMap& a, const DevMap& b) { return a.dev.size() > b.dev.size(); });
}
static std::wstring NormalizeNtPath(std::wstring p)
{
    for (auto& c : p) if (c == L'/') c = L'\\';
    if (p.rfind(L"\\??\\", 0) == 0) p = p.substr(4);
    if (p.rfind(L"\\SystemRoot\\", 0) == 0) {
        wchar_t sd[8] = {};
        if (GetEnvironmentVariableW(L"SystemDrive", sd, 8) > 0) p = std::wstring(sd) + p.substr(11);
    } else if (p.rfind(L"\\Device\\Mup\\", 0) == 0) {
        p = L"\\\\" + p.substr(12);
    } else if (!p.empty() && p[0] == L'\\') {
        for (const auto& m : g_devMap) {
            if (p.size() >= m.dev.size() && _wcsnicmp(p.c_str(), m.dev.c_str(), m.dev.size()) == 0) {
                if (p.size() == m.dev.size() || p[m.dev.size()] == L'\\') {
                    p = m.drv + p.substr(m.dev.size());
                    break;
                }
            }
        }
    }
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    if (p.size() == 3 && p[1] == L':' && p[2] == L'\\') p.resize(2);
    return p;
}

/* ==================== 内存统计（桶环形） ==================== */
/* SN 个 1 秒桶 + MN 个 1 分钟桶；懒清零：推进到新秒/分钟时清掉要复用的槽。 */
template<int SN, int MN>
struct RingT {
    uint64_t sr[SN] = {}; uint64_t sw[SN] = {};
    uint64_t mr[MN] = {}; uint64_t mw[MN] = {};
    uint64_t hs = 0; uint64_t hm = 0;

    void Ensure(uint64_t sec)
    {
        if (sec > hs) {
            const uint64_t gap = sec - hs;
            if (gap >= (uint64_t)SN) { memset(sr, 0, sizeof(sr)); memset(sw, 0, sizeof(sw)); }
            else for (uint64_t k = 1; k <= gap; ++k) {
                const size_t i = (size_t)((hs + k) % (uint64_t)SN);
                sr[i] = 0; sw[i] = 0;
            }
            hs = sec;
        }
        const uint64_t m = sec / 60;
        if (m > hm) {
            const uint64_t gap = m - hm;
            if (gap >= (uint64_t)MN) { memset(mr, 0, sizeof(mr)); memset(mw, 0, sizeof(mw)); }
            else for (uint64_t k = 1; k <= gap; ++k) {
                const size_t i = (size_t)((hm + k) % (uint64_t)MN);
                mr[i] = 0; mw[i] = 0;
            }
            hm = m;
        }
    }
    void Add(uint64_t sec, uint64_t b, bool write)
    {
        if (sec + (uint64_t)SN <= hs) return;          /* 过旧（已滚出秒环）丢弃 */
        Ensure(sec);
        const size_t i = (size_t)(sec % (uint64_t)SN);
        const size_t j = (size_t)((sec / 60) % (uint64_t)MN);
        if (write) { sw[i] += b; mw[j] += b; } else { sr[i] += b; mr[j] += b; }
    }
    uint64_t SecVal(bool rd, uint64_t s) const
    {
        if (s > hs || hs - s >= (uint64_t)SN) return 0;
        return (rd ? sr : sw)[s % (uint64_t)SN];
    }
    uint64_t MinVal(bool rd, uint64_t m) const
    {
        if (m > hm || hm - m >= (uint64_t)MN) return 0;
        return (rd ? mr : mw)[m % (uint64_t)MN];
    }
    uint64_t SumSec(bool rd, uint64_t now, int secs) const
    {
        uint64_t t = 0;
        const uint64_t lo = (now >= (uint64_t)(secs - 1)) ? now - (uint64_t)(secs - 1) : 0;
        for (uint64_t s = lo; s <= now; ++s) t += SecVal(rd, s);
        return t;
    }
    uint64_t SumMin(bool rd, uint64_t now, int mins) const
    {
        uint64_t t = 0;
        const uint64_t m = now / 60;
        const uint64_t lo = (m >= (uint64_t)(mins - 1)) ? m - (uint64_t)(mins - 1) : 0;
        for (uint64_t k = lo; k <= m; ++k) t += MinVal(rd, k);
        return t;
    }
    void Sum(bool rd, uint64_t now, int rangeSec, uint64_t* out) const
    {
        *out = (rangeSec <= 60) ? SumSec(rd, now, rangeSec) : SumMin(rd, now, rangeSec / 60);
    }
    /* 历史选区求和 [tA,tB]（Unix 秒，含端点）: 最近 60 秒逐秒精确；更早按分钟桶聚合
       （选区边缘落在分钟中间时把该分钟整分钟计入，作为历史回溯的近似）。 */
    uint64_t RangeSum(bool rd, int64_t tA, int64_t tB, uint64_t now) const
    {
        if (tB < tA) std::swap(tA, tB);
        if (tB < 0) return 0;
        if ((uint64_t)tB > now) tB = (int64_t)now;
        if (tA > tB) return 0;
        uint64_t t = 0;
        const int64_t sLo = (hs >= (uint64_t)(SN - 1)) ? (int64_t)(hs - (SN - 1)) : 0;
        const int64_t a2 = std::max(tA, sLo), b2 = std::min(tB, (int64_t)hs);
        for (int64_t s = a2; s <= b2; ++s) t += SecVal(rd, (uint64_t)s);
        if (sLo >= 60) {
            const int64_t lastFullMin = (sLo - 60) / 60;      /* 整分钟结束点早于秒环起点的最后分钟 */
            const int64_t mFloor = (hm >= (uint64_t)(MN - 1)) ? (int64_t)(hm - (MN - 1)) : 0;
            const int64_t mA = std::max<int64_t>((tA < 0 ? 0 : tA) / 60, mFloor);
            const int64_t mB = std::min<int64_t>({ tB / 60, lastFullMin, (int64_t)hm });
            for (int64_t m = mA; m <= mB; ++m) t += MinVal(rd, (uint64_t)m);
        }
        return t;
    }
};

/* 轻量计数环（新建/删除/改名事件数）: 最近 60 秒逐秒 + 120 分钟，给历史选区回溯用（每环约 720B） */
struct CountRing {
    uint32_t sr[60] = {}; uint32_t mr[120] = {};
    uint64_t hs = 0, hm = 0;
    void Ensure(uint64_t sec)
    {
        if (sec > hs) {
            const uint64_t gap = sec - hs;
            if (gap >= 60) memset(sr, 0, sizeof(sr));
            else for (uint64_t k = 1; k <= gap; ++k) sr[(hs + k) % 60] = 0;
            hs = sec;
        }
        const uint64_t m = sec / 60;
        if (m > hm) {
            const uint64_t gap = m - hm;
            if (gap >= 120) memset(mr, 0, sizeof(mr));
            else for (uint64_t k = 1; k <= gap; ++k) mr[(hm + k) % 120] = 0;
            hm = m;
        }
    }
    void Add(uint64_t sec)
    {
        if (sec + 60 <= hs) return;
        Ensure(sec);
        sr[sec % 60] += 1;
        mr[(sec / 60) % 120] += 1;
    }
    uint64_t SecVal(uint64_t s) const { return (s > hs || hs - s >= 60) ? 0 : sr[s % 60]; }
    uint64_t MinVal(uint64_t m) const { return (m > hm || hm - m >= 120) ? 0 : mr[m % 120]; }
    uint64_t RangeSum(int64_t tA, int64_t tB, uint64_t now) const
    {
        if (tB < tA) std::swap(tA, tB);
        if (tB < 0) return 0;
        if ((uint64_t)tB > now) tB = (int64_t)now;
        if (tA > tB) return 0;
        uint64_t t = 0;
        const int64_t sLo = (hs >= 59) ? (int64_t)(hs - 59) : 0;
        const int64_t a2 = std::max(tA, sLo), b2 = std::min(tB, (int64_t)hs);
        for (int64_t s = a2; s <= b2; ++s) t += SecVal((uint64_t)s);
        if (sLo >= 60) {
            const int64_t lastFullMin = (sLo - 60) / 60;
            const int64_t mFloor = (hm >= 119) ? (int64_t)(hm - 119) : 0;
            const int64_t mA = std::max<int64_t>((tA < 0 ? 0 : tA) / 60, mFloor);
            const int64_t mB = std::min<int64_t>({ tB / 60, lastFullMin, (int64_t)hm });
            for (int64_t m = mA; m <= mB; ++m) t += MinVal((uint64_t)m);
        }
        return t;
    }
    uint64_t SumRange(uint64_t now, int rangeSec) const
    {
        uint64_t t = 0;
        if (rangeSec <= 60) {
            for (int k = 0; k < rangeSec; ++k)
                if (now >= (uint64_t)k) t += SecVal(now - (uint64_t)k);
        } else {
            const uint64_t m = now / 60;
            const int mins = std::min(120, rangeSec / 60);
            const uint64_t lo = (m >= (uint64_t)(mins - 1)) ? m - (uint64_t)(mins - 1) : 0;
            for (uint64_t k = lo; k <= m; ++k) t += MinVal(k);
        }
        return t;
    }
};

/* 全局环形（1 秒桶，覆盖 1 小时，约 56KB）: 只给全局读写曲线与每秒速率用。
   数据显示按秒刷新；曲线的"丝滑"由绘制端的平滑贝塞尔曲线负责，不靠提高采样频率。 */
static constexpr uint64_t kFineMs = 1000;
static constexpr uint64_t kFinePerSec = 1000 / kFineMs;        /* 1 桶/秒 */
static constexpr size_t FINE_N = 3600;                         /* 1 小时 */
struct FineRing {
    uint64_t r[FINE_N] = {}; uint64_t w[FINE_N] = {};
    uint64_t hq = 0;
    void Ensure(uint64_t q)
    {
        if (q <= hq) return;
        const uint64_t gap = q - hq;
        if (gap >= FINE_N) { memset(r, 0, sizeof(r)); memset(w, 0, sizeof(w)); }
        else for (uint64_t k = 1; k <= gap; ++k) {
            const size_t i = (size_t)((hq + k) % FINE_N);
            r[i] = 0; w[i] = 0;
        }
        hq = q;
    }
    void Add(uint64_t q, uint64_t b, bool write)
    {
        if (q + FINE_N <= hq) return;              /* 已滚出 1 小时窗 */
        Ensure(q);
        const size_t i = (size_t)(q % FINE_N);
        if (write) w[i] += b; else r[i] += b;
    }
    uint64_t Val(bool rd, uint64_t q) const
    {
        if (q > hq || hq - q >= FINE_N) return 0;
        return (rd ? r : w)[q % FINE_N];
    }
    uint64_t Sum(bool rd, uint64_t q0, uint64_t cnt) const
    {
        uint64_t t = 0;
        for (uint64_t k = 0; k < cnt; ++k) t += Val(rd, q0 + k);
        return t;
    }
};
static uint64_t NowFineBucket(void)
{
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    const uint64_t ftv = (uint64_t)u.QuadPart;
    return (ftv > kEpochDiff) ? ((ftv - kEpochDiff) / (kFineMs * 10000ULL)) : 0;
}

/* 全局 1 分钟桶环（覆盖 24 小时，约 23KB）: 6 小时 / 24 小时档的曲线与概况用。
   实体榜单仍只保留各自的 1 秒 + 120 分钟桶（避免每个实体都扩到 1440 分钟造成几十 MB 内存）。 */
static constexpr size_t SYS_MIN_N = 1440;
struct MinuteRing {
    uint64_t r[SYS_MIN_N] = {}; uint64_t w[SYS_MIN_N] = {};
    uint64_t hm = 0;
    void Ensure(uint64_t m)
    {
        if (m <= hm) return;
        const uint64_t gap = m - hm;
        if (gap >= SYS_MIN_N) { memset(r, 0, sizeof(r)); memset(w, 0, sizeof(w)); }
        else for (uint64_t k = 1; k <= gap; ++k) {
            const size_t i = (size_t)((hm + k) % SYS_MIN_N);
            r[i] = 0; w[i] = 0;
        }
        hm = m;
    }
    void Add(uint64_t m, uint64_t b, bool write)
    {
        if (m + SYS_MIN_N <= hm) return;
        Ensure(m);
        const size_t i = (size_t)(m % SYS_MIN_N);
        if (write) w[i] += b; else r[i] += b;
    }
    uint64_t Val(bool rd, uint64_t m) const
    {
        if (m > hm || hm - m >= SYS_MIN_N) return 0;
        return (rd ? r : w)[m % SYS_MIN_N];
    }
    uint64_t Sum(bool rd, uint64_t m0, uint64_t cnt) const
    {
        if (cnt == 0) return 0;
        if (cnt > SYS_MIN_N) cnt = SYS_MIN_N;
        if (m0 > hm) return 0;
        uint64_t m1 = m0 + cnt - 1;
        if (m1 < m0) m1 = ~0ULL;
        if (m1 > hm) m1 = hm;
        const uint64_t floor = (hm >= SYS_MIN_N - 1) ? hm - (SYS_MIN_N - 1) : 0;
        if (m1 < floor) return 0;
        uint64_t a = std::max(m0, floor);
        uint64_t t = 0;
        for (uint64_t m = a; m <= m1; ++m) t += Val(rd, m);
        return t;
    }
};
static MinuteRing g_sysMin;

/* 采样有效性环（1 秒环 1 小时 + 1 分钟环 24 小时）: 采集运行期间由后台维护线程每秒登记（窗口关闭
   也持续登记），窗口可见时 UI 刷新同口径；用于曲线在睡眠/挂起/未采集处留白并画斜纹。全部访问都在 g_mu 下 */
static constexpr size_t kAliveN = FINE_N;
static uint64_t g_aliveAt[kAliveN] = {};
static uint64_t g_aliveLast = 0;
static uint64_t g_aliveMinAt[SYS_MIN_N] = {};
static uint64_t g_aliveMinLast = 0;
static void MarkAliveMinute(uint64_t m)
{
    if (!m) return;
    g_aliveMinAt[m % SYS_MIN_N] = m;
    if (m > g_aliveMinLast) g_aliveMinLast = m;
}
static bool IsAliveMinute(uint64_t m)
{
    return m > 0 && m <= g_aliveMinLast && g_aliveMinLast - m < SYS_MIN_N && g_aliveMinAt[m % SYS_MIN_N] == m;
}
static void MarkAliveSec(uint64_t sec)
{
    if (!sec) return;
    g_aliveAt[sec % kAliveN] = sec;
    if (sec > g_aliveLast) g_aliveLast = sec;
    MarkAliveMinute(sec / 60);
}
static bool IsAliveSec(uint64_t sec)
{
    return sec > 0 && sec <= g_aliveLast && g_aliveLast - sec < kAliveN && g_aliveAt[sec % kAliveN] == sec;
}

/* ==================== 实时统计路径驻留池（文件名索引） ====================
   在线榜单只存 32 位路径编号，不再在 g_dirs / g_files / g_dp / g_fo 里重复放 wstring。
   借鉴引擎名字池思路: 路径只驻留一份 + 开放寻址哈希 + 引用计数 + 空槽标记/复用。
   槽位引用归零 → 从哈希摘除、清空路径字符串、压入空闲栈；下次新路径优先复用该编号。
   全部操作要求调用方已持 g_mu。 */
static constexpr uint32_t kLivePathNone = 0xFFFFFFFFu;
static constexpr uint32_t kLivePathTomb = 0xFFFFFFFFu;
static constexpr uint32_t kLivePathCap = 32768;
static constexpr size_t kLivePathHashSize = 65536;

struct LivePathSlot {
    std::wstring path;
    std::string u8;                       /* 账本用 UTF-8，首次需要时惰性生成，不重复转换 */
    uint64_t keyHash = 0;                 /* 路径小写 FNV64：异常检测按目录哈希去重，不在事件里重复算 */
    uint32_t refs = 0;                    /* 0 = 空槽（可复用） */
    uint32_t parentId = kLivePathNone;    /* 仅文件槽缓存父目录槽，并持 1 个引用 */
    int8_t drive = -1;
    uint8_t flags = 0;                    /* bit0 = 位于插件自身目录；bit1 = u8 已生成；bit2 = 目录路径 */
};
static std::vector<LivePathSlot> g_livePaths;
static std::vector<uint32_t> g_livePathFree;   /* 空闲槽编号栈 */
static std::vector<uint32_t> g_livePathHash;   /* 0 空 / 0xFFFFFFFF 墓碑 / 槽号+1 */
static size_t g_livePathTomb = 0;
static std::string WideToUtf8Copy(const std::wstring& w);

static inline uint32_t LivePathHashKey(const std::wstring& s)
{
    uint32_t h = 2166136261u;
    for (wchar_t ch : s) {
        wchar_t c = (ch >= L'A' && ch <= L'Z') ? (wchar_t)(ch + 32) : ch;
        h ^= (uint32_t)c;
        h *= 16777619u;
    }
    return h;
}
static inline uint64_t LivePathHashKey64(const std::wstring& s)
{
    uint64_t h = 1469598103934665603ULL;
    for (wchar_t ch : s) {
        wchar_t c = (ch >= L'A' && ch <= L'Z') ? (wchar_t)(ch + 32) : ch;
        h ^= (uint64_t)(uint16_t)c;
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}
static inline bool LivePathEq(const std::wstring& a, const std::wstring& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t x = a[i], y = b[i];
        if (x >= L'A' && x <= L'Z') x = (wchar_t)(x + 32);
        if (y >= L'A' && y <= L'Z') y = (wchar_t)(y + 32);
        if (x != y) return false;
    }
    return true;
}
static void LivePathRehashLocked(void)
{
    g_livePathHash.assign(kLivePathHashSize, 0);
    g_livePathTomb = 0;
    const size_t mask = kLivePathHashSize - 1;
    for (uint32_t id = 0; id < g_livePaths.size(); ++id) {
        if (g_livePaths[id].refs == 0) continue;
        size_t i = LivePathHashKey(g_livePaths[id].path) & mask;
        while (g_livePathHash[i] != 0) i = (i + 1) & mask;
        g_livePathHash[i] = id + 1;
    }
}
static uint32_t LivePathFindLocked(const std::wstring& s)
{
    if (g_livePathHash.empty()) return kLivePathNone;
    const size_t mask = g_livePathHash.size() - 1;
    size_t i = LivePathHashKey(s) & mask;
    for (size_t probe = 0; probe < g_livePathHash.size(); ++probe) {
        const uint32_t v = g_livePathHash[i];
        if (v == 0) return kLivePathNone;
        if (v != kLivePathTomb) {
            const uint32_t id = v - 1;
            if (id < g_livePaths.size() && g_livePaths[id].refs > 0 && LivePathEq(g_livePaths[id].path, s)) return id;
        }
        i = (i + 1) & mask;
    }
    return kLivePathNone;
}
static void LivePathHashRemoveLocked(uint32_t id)
{
    if (g_livePathHash.empty()) return;
    const size_t mask = g_livePathHash.size() - 1;
    size_t i = LivePathHashKey(g_livePaths[id].path) & mask;
    for (size_t probe = 0; probe < g_livePathHash.size(); ++probe) {
        const uint32_t v = g_livePathHash[i];
        if (v == 0) return;
        if (v == id + 1) { g_livePathHash[i] = kLivePathTomb; ++g_livePathTomb; return; }
        i = (i + 1) & mask;
    }
}
static uint32_t LivePathAcquireRawLocked(const std::wstring& p)
{
    if (g_livePathHash.empty()) g_livePathHash.assign(kLivePathHashSize, 0);
    if (g_livePathTomb * 4 > g_livePathHash.size()) LivePathRehashLocked();
    uint32_t id = kLivePathNone;
    if (!g_livePathFree.empty()) {
        id = g_livePathFree.back();
        g_livePathFree.pop_back();
    } else if (g_livePaths.size() < kLivePathCap) {
        id = (uint32_t)g_livePaths.size();
        g_livePaths.emplace_back();
    } else {
        return kLivePathNone;
    }
    LivePathSlot& s = g_livePaths[id];
    s.path = p;
    std::string().swap(s.u8);
    s.keyHash = LivePathHashKey64(p);
    s.refs = 1;
    s.parentId = kLivePathNone;
    s.drive = (int8_t)DriveIndexOf(p);
    s.flags = StartsNoCase(p, g_selfDir) ? 1u : 0u;
    const size_t mask = g_livePathHash.size() - 1;
    size_t i = LivePathHashKey(s.path) & mask;
    while (g_livePathHash[i] != 0 && g_livePathHash[i] != kLivePathTomb) i = (i + 1) & mask;
    if (g_livePathHash[i] == kLivePathTomb) --g_livePathTomb;
    g_livePathHash[i] = id + 1;
    return id;
}
/* 给槽位补上父目录槽（持 1 个引用）；递归 Acquire 可能让 vector 扩容，故全程按索引取回。 */
static uint32_t LivePathEnsureParentLocked(uint32_t id)
{
    if (id >= g_livePaths.size() || g_livePaths[id].refs == 0) return kLivePathNone;
    if (g_livePaths[id].parentId != kLivePathNone) return g_livePaths[id].parentId;
    const std::wstring par = ParentOf(g_livePaths[id].path);
    if (par.empty()) return kLivePathNone;
    uint32_t pid = LivePathFindLocked(par);
    if (pid != kLivePathNone) {
        ++g_livePaths[pid].refs;
    } else {
        pid = LivePathAcquireRawLocked(par);
        if (pid == kLivePathNone) return kLivePathNone;
    }
    g_livePaths[id].parentId = pid;
    return pid;
}
/* 取用一个路径编号（引用 +1）；wantParent=true 时同时确保父目录编号可用（文件 I/O / 改名 / 删除用）。 */
static uint32_t LivePathAcquire(const std::wstring& p, bool wantParent)
{
    if (p.empty()) return kLivePathNone;
    uint32_t id = LivePathFindLocked(p);
    if (id != kLivePathNone) {
        ++g_livePaths[id].refs;
        if (wantParent) LivePathEnsureParentLocked(id);
        return id;
    }
    id = LivePathAcquireRawLocked(p);
    if (id == kLivePathNone) return kLivePathNone;
    if (wantParent) LivePathEnsureParentLocked(id);
    return id;
}
/* 归还一个引用；归零时标空、摘哈希、清字符串、压入空闲栈（编号之后可复用）。 */
static void LivePathRelease(uint32_t id)
{
    if (id >= g_livePaths.size()) return;
    if (g_livePaths[id].refs == 0) return;
    if (--g_livePaths[id].refs > 0) return;
    const uint32_t pid = g_livePaths[id].parentId;
    g_livePaths[id].parentId = kLivePathNone;
    LivePathHashRemoveLocked(id);
    LivePathSlot& s = g_livePaths[id];
    std::wstring().swap(s.path);
    std::string().swap(s.u8);
    s.keyHash = 0;
    s.refs = 0;
    s.drive = -1;
    s.flags = 0;
    g_livePathFree.push_back(id);
    if (pid != kLivePathNone) LivePathRelease(pid);
}
static const LivePathSlot* LivePathSlotOfLocked(uint32_t id)
{
    if (id >= g_livePaths.size() || g_livePaths[id].refs == 0) return nullptr;
    return &g_livePaths[id];
}
static const std::string& LivePathU8Locked(uint32_t id)
{
    static const std::string kEmpty;
    if (id >= g_livePaths.size() || g_livePaths[id].refs == 0) return kEmpty;
    LivePathSlot& s = g_livePaths[id];
    if ((s.flags & 2u) == 0) { s.u8 = WideToUtf8Copy(s.path); s.flags |= 2u; }
    return s.u8;
}

static constexpr size_t DIR_CAP = 1500;
static constexpr size_t FILE_CAP = 1024;
static constexpr size_t DP_CAP = 1024;
static constexpr size_t FO_CAP = 20000;

/* 进程身份 = 可执行映像完整路径（不区分大小写），而非 PID：PID 退出即失效且会被系统复用。
   同一映像的多个并存实例合并统计；映像未知时回退 "pid:<n>" 临时身份，待 ProcessStart/查询补全。 */
struct ProcStat {
    std::wstring image;          /* 完整 exe 路径（空=未知映像回退身份） */
    std::wstring name;           /* 映像文件名（显示用） */
    std::string identU8;         /* 账本身份键 UTF-8 缓存（映像路径或 pid:<n>，避免每次 I/O 重复转换） */
    RingT<60, 120> ring;
    uint32_t lastPid = 0;        /* 仅显示：该映像最近一次对应的 PID */
    uint64_t lastSeen = 0;
};
struct PidProg { uint32_t progId = 0; uint64_t lastSeen = 0; };
struct DirStat  { RingT<60, 120> ring; CountRing crRing, delRing, renRing; uint64_t created = 0, deleted = 0, renamed = 0; uint64_t lastSeen = 0; };
struct FileStat { RingT<60, 120> ring; uint64_t lastSeen = 0; };
struct DpStat   { uint32_t dirId = kLivePathNone; uint32_t progId = 0; RingT<60, 120> ring; uint64_t lastSeen = 0; };

static FineRing g_sysFine;
static const uint64_t g_pluginStartSec = (uint64_t)std::max<qint64>(0, QDateTime::currentSecsSinceEpoch());
static RingT<60, 120> g_volRing[26];
static uint32_t g_progNextId = 1;
static std::unordered_map<std::wstring, uint32_t> g_progIds;  /* 小写映像路径 / "pid:<n>" → progId */
static std::unordered_map<uint32_t, ProcStat> g_progs;       /* progId → 映像统计（同映像多实例合并） */
static std::unordered_map<uint32_t, PidProg> g_pidProg;      /* PID → 当前所属 progId（ProcessStart 刷新） */
/* PID → 进程文件名/映像缓存（含已退出进程）：由 Kernel-Process 的 ProcessStart/Rundown 事件与
   QueryFullProcessImageNameW 回填；避免短命进程只留下「PID n」。受 g_mu 保护。 */
static std::unordered_map<uint32_t, std::wstring> g_procNameCache;
static std::unordered_map<uint32_t, std::wstring> g_procImageCache;
static std::mutex g_iconPathMu;                              /* 保护 g_procIconPaths（UI 绘制读、ETW 写） */
static std::unordered_map<std::wstring, std::wstring> g_procIconPaths;  /* 小写文件名 → 完整 exe 路径 */
static std::unordered_map<uint32_t, DirStat> g_dirs;        /* 路径编号 → 目录统计 */
static std::unordered_map<uint32_t, FileStat> g_files;      /* 路径编号 → 文件统计 */
static std::unordered_map<uint64_t, DpStat> g_dp;           /* (目录编号<<32 | progId) → 目录×进程映像统计 */
struct FoSlot {
    uint32_t pathId = kLivePathNone;
    uint64_t lastSec = 0;
};
static std::unordered_map<uint64_t, FoSlot> g_fo;           /* FileObject → 路径编号（持 1 个引用）+ 最近活动秒 */
/* 满额时只淘汰最旧的一批句柄映射：旧实现清空全部，导致仍打开的热文件后续读写全部失去路径归属 */
static void FoEnsureRoomLocked(uint64_t sec, size_t need = 1)
{
    if (g_fo.size() + need <= FO_CAP) return;
    const uint64_t staleBefore = (sec > 600) ? (sec - 600) : 0;
    for (auto it = g_fo.begin(); it != g_fo.end();) {
        if (it->second.lastSec && it->second.lastSec < staleBefore) {
            LivePathRelease(it->second.pathId);
            it = g_fo.erase(it);
        } else ++it;
    }
    if (g_fo.size() + need <= FO_CAP) return;
    std::vector<std::pair<uint64_t, uint64_t>> ord;
    ord.reserve(g_fo.size());
    for (const auto& kv : g_fo) ord.emplace_back(kv.second.lastSec, kv.first);
    const size_t keep = std::max<size_t>(1, (size_t)FO_CAP * 7 / 8);
    const size_t drop = (ord.size() > keep) ? (ord.size() - keep) : 1;
    if (drop >= ord.size()) {
        for (const auto& kv : g_fo) LivePathRelease(kv.second.pathId);
        g_fo.clear();
        return;
    }
    std::nth_element(ord.begin(), ord.begin() + (ptrdiff_t)drop, ord.end(),
                     [](const std::pair<uint64_t, uint64_t>& a, const std::pair<uint64_t, uint64_t>& b) {
                         return a.first < b.first;
                     });
    for (size_t i = 0; i < drop; ++i) {
        auto it = g_fo.find(ord[i].second);
        if (it != g_fo.end()) {
            LivePathRelease(it->second.pathId);
            g_fo.erase(it);
        }
    }
}
static void FoReleaseOneLocked(uint64_t fo)
{
    auto it = g_fo.find(fo);
    if (it == g_fo.end()) return;
    LivePathRelease(it->second.pathId);
    g_fo.erase(it);
}
static std::unordered_map<uint64_t, uint64_t> g_renSeen;    /* FileObject → 上次计入改名的时间（同一句柄短时重复事件去重） */
static std::mutex g_mu;

/* ==================== 异常行为提醒跟踪器（有界内存，零运行期落盘） ====================
   借鉴 Argus 的提醒理念：保守阈值 + 趋势证据，不追求「记录所有事件」。
   - 每个活跃 PID 用固定容量的聚合账本（不保存逐条事件）：4 类行为各一张最多 64 个目录的 LRU 表
     （目录哈希 + 最近发生秒），外加 60 个 2 秒桶的计数环（覆盖 120 秒窗口）与 32 个句柄采样点；
     事件再多也只是原地累加，不会像事件环那样被高频进程冲掉早期证据。
   - 最多跟踪 384 个 PID（约 1.7MB 硬上限），过期自动清理，不会随运行时间膨胀；名额不足时优先淘汰
     仅有句柄采样、没有行为数据的条目，避免后台噪声挤掉正在观察的异常进程。
   - 事件只存「目录哈希 + 秒 + 类型」，不复制路径字符串；目录哈希直接取路径驻留池缓存。
   - 检测五类异常：疑似句柄泄漏 / 跨目录读取后删除 / 跨目录删除 / 跨目录写入过多 / 跨目录批量改名。
   - 忽略列表按程序名小写记在内存，随正常退出写入账本尾部（兼容旧账本），运行期不写盘。 */
static constexpr int kAnomProcCap = 384;
static constexpr int kAnomWinSec = 120;
static constexpr int kAnomBucketSec = 2;
static constexpr int kAnomBucketN = 60;                    /* 60 × 2 秒 = 120 秒计数环 */
static constexpr int kAnomHandleCap = 32;
static constexpr uint32_t kAnomHandleSampleSec = 10;
static constexpr uint32_t kAnomHandleExtreme = 20000;      /* 远超一般进程：≥2 万句柄立即提醒 */
static constexpr uint32_t kAnomHandleGrowMin = 2000;       /* 句柄增长提醒的最小当前基数 */
static constexpr uint32_t kAnomHandleMinSpan = 60;         /* 至少观察 60 秒的持续增长 */
static constexpr int kAnomMaxDirs = 64;                    /* 每类行为去重上限（阈值均远低于 64） */
static constexpr uint32_t kAnomWriteDirMin = 12;           /* 60 秒内写入 ≥12 个不同目录（≥12 次写入活动） */
static constexpr uint32_t kAnomDeleteDirMin = 8;           /* 60 秒内删除 ≥8 个不同目录（≥12 次删除活动） */
static constexpr uint32_t kAnomReadDirMin = 6;             /* 120 秒内读取 ≥6 个目录 … */
static constexpr uint32_t kAnomReadDeleteDirMin = 6;       /* … 且在 ≥6 个目录删除 ≥12 个文件 */
static constexpr uint32_t kAnomRenameDirMin = 14;          /* 60 秒内在 ≥14 个目录改名（≥12 次改名活动） */
static constexpr uint32_t kAnomOpsMin = 12;                /* 各类行为的最小操作活动数 */
enum AnomEvKind : uint8_t { AE_READ = 0, AE_WRITE = 1, AE_DELETE = 2, AE_RENAME = 3 };
struct AnomHandleSample { uint32_t sec = 0, count = 0; };
struct AnomProc {
    /* 每类行为最近活跃的目录（LRU 覆盖）；用于 60/120 秒窗口内「不同目录数」 */
    uint64_t dirHash[4][kAnomMaxDirs] = {};
    uint32_t dirSec[4][kAnomMaxDirs] = {};
    uint8_t dirN[4] = {};
    /* 2 秒桶计数环：bucketTag 为 sec/2，桶号相同才累加，避免每拍清零 */
    uint32_t bucketTag[kAnomBucketN] = {};
    uint32_t bucketOps[kAnomBucketN][4] = {};
    AnomHandleSample hs[kAnomHandleCap] = {};
    uint32_t hsHead = 0, hsCount = 0;
    uint32_t lastReadSec = 0, lastRelSec = 0;   /* 最近一次读取；最近一次「读取之后的删除」 */
    uint64_t lastEvDir = 0;                     /* 同一 2 秒桶内同目录同类只计 1 次活动（防同目录高频写刷屏） */
    uint32_t lastEvSec2 = 0xFFFFFFFFu;
    uint8_t lastEvKind = 0xFF;
    uint32_t lastSec = 0, lastHandleSec = 0, handleCount = 0;
    uint32_t evTotal = 0;
    bool hasHandle = false;
};
static std::unordered_map<uint32_t, AnomProc> g_anomProcs;   /* 受 g_mu 保护 */

static std::mutex g_alertIgnoreMu;
static std::set<QString> g_alertIgnored;                     /* 小写程序名（如 msedge.exe） */
static QString AlertIgnoreKey(const QString& name)
{
    return name.trimmed().toLower();
}
static bool AlertIsIgnored(const QString& name)
{
    const QString k = AlertIgnoreKey(name);
    if (k.isEmpty()) return false;
    std::lock_guard<std::mutex> lk(g_alertIgnoreMu);
    return g_alertIgnored.find(k) != g_alertIgnored.end();
}
static bool AlertSetIgnoredKey(const QString& name, bool on)
{
    const QString k = AlertIgnoreKey(name);
    if (k.isEmpty()) return false;
    std::lock_guard<std::mutex> lk(g_alertIgnoreMu);
    if (on) {
        if (g_alertIgnored.size() >= 256) return false;
        g_alertIgnored.insert(k);
    } else {
        g_alertIgnored.erase(k);
    }
    return true;
}
static void AlertClearIgnored(void)
{
    std::lock_guard<std::mutex> lk(g_alertIgnoreMu);
    g_alertIgnored.clear();
}
static size_t AlertIgnoredCount(void)
{
    std::lock_guard<std::mutex> lk(g_alertIgnoreMu);
    return g_alertIgnored.size();
}
static std::vector<std::string> AlertIgnoredUtf8List(void)
{
    std::vector<std::string> out;
    std::lock_guard<std::mutex> lk(g_alertIgnoreMu);
    out.reserve(g_alertIgnored.size());
    for (const QString& k : g_alertIgnored) {
        const QByteArray u = k.toUtf8();
        if (!u.isEmpty() && u.size() <= 255) out.emplace_back(u.constData(), (size_t)u.size());
    }
    return out;
}
static AnomProc* AnomProcOfLocked(uint32_t progId, uint64_t sec)
{
    (void)sec;
    auto it = g_anomProcs.find(progId);
    if (it != g_anomProcs.end()) return &it->second;
    if (g_anomProcs.size() >= kAnomProcCap) {
        /* 优先淘汰没有行为数据的纯句柄采样条目；都有数据时才按最旧时间淘汰 */
        auto victim = g_anomProcs.end();
        for (auto i = g_anomProcs.begin(); i != g_anomProcs.end(); ++i) {
            if (i->second.evTotal != 0) continue;
            if (victim == g_anomProcs.end() || i->second.lastSec < victim->second.lastSec) victim = i;
        }
        if (victim == g_anomProcs.end()) {
            victim = g_anomProcs.begin();
            for (auto i = g_anomProcs.begin(); i != g_anomProcs.end(); ++i)
                if (i->second.lastSec < victim->second.lastSec) victim = i;
        }
        g_anomProcs.erase(victim);
    }
    return &g_anomProcs.try_emplace(progId).first->second;
}
/* 句柄采样专用：名额满时只肯占用「没有行为数据」的空位，绝不挤掉正在观察磁盘行为的进程 */
static AnomProc* AnomProcOfSampleLocked(uint32_t progId)
{
    auto it = g_anomProcs.find(progId);
    if (it != g_anomProcs.end()) return &it->second;
    if (g_anomProcs.size() >= kAnomProcCap) {
        auto victim = g_anomProcs.end();
        for (auto i = g_anomProcs.begin(); i != g_anomProcs.end(); ++i) {
            if (i->second.evTotal != 0) continue;
            if (victim == g_anomProcs.end() || i->second.lastSec < victim->second.lastSec) victim = i;
        }
        if (victim == g_anomProcs.end()) return nullptr;
        g_anomProcs.erase(victim);
    }
    return &g_anomProcs.try_emplace(progId).first->second;
}
/* progId = 映像身份；pid 仅用于排除系统/自身进程（身份跟随映像，不随 PID 复用串账） */
static void AnomPushLocked(uint32_t progId, uint32_t pid, AnomEvKind kind, uint64_t dirHash, uint64_t sec)
{
    if (!g_anomAlertsOn.load() || pid <= 4 || pid == g_ownPid || dirHash == 0) return;
    AnomProc* ap = AnomProcOfLocked(progId, sec);
    if (!ap) return;
    const uint32_t s32 = (uint32_t)std::min<uint64_t>(sec, 0xFFFFFFFFULL);
    const int k = (int)kind;
    if (k < 0 || k >= 4) return;
    /* 2 秒桶累加：同一桶才重置计数，事件再多也只在原地计数 */
    const uint32_t b2 = s32 / (uint32_t)kAnomBucketSec;
    const int bi = (int)(b2 % (uint32_t)kAnomBucketN);
    if (ap->bucketTag[bi] != b2) {
        ap->bucketTag[bi] = b2;
        for (int j = 0; j < 4; ++j) ap->bucketOps[bi][j] = 0;
    }
    const bool sameActivity = (ap->lastEvSec2 == b2 && ap->lastEvKind == (uint8_t)k && ap->lastEvDir == dirHash);
    if (!sameActivity) {
        ++ap->bucketOps[bi][k];
        ap->lastEvSec2 = b2;
        ap->lastEvKind = (uint8_t)k;
        ap->lastEvDir = dirHash;
    }
    /* 目录 LRU 表：命中刷新时间；满时淘汰最久未活跃的目录 */
    uint64_t* hs = ap->dirHash[k];
    uint32_t* ds = ap->dirSec[k];
    const int n = (int)ap->dirN[k];
    int found = -1;
    for (int i = 0; i < n; ++i) if (hs[i] == dirHash) { found = i; break; }
    if (found < 0) {
        if (n < kAnomMaxDirs) {
            found = n;
            ap->dirN[k] = (uint8_t)(n + 1);
        } else {
            found = 0;
            for (int i = 1; i < kAnomMaxDirs; ++i) if (ds[i] < ds[found]) found = i;
        }
        hs[found] = dirHash;
    }
    ds[found] = s32;
    if (kind == AE_READ) {
        ap->lastReadSec = s32;
    } else if (kind == AE_DELETE && ap->lastReadSec > 0 && s32 >= ap->lastReadSec &&
               s32 - ap->lastReadSec <= (uint32_t)kAnomWinSec) {
        ap->lastRelSec = s32;
    }
    if (ap->evTotal < 0xFFFFFFFFu) ++ap->evTotal;
    if (ap->lastSec < s32) ap->lastSec = s32;
}

static inline uint64_t DpKey(uint32_t dirId, uint32_t progId)
{
    return ((uint64_t)dirId << 32) | (uint64_t)progId;
}

/* 以下 *Of 帮手都要求调用方已持 g_mu；索引必须是驻留池里的有效编号。
   表项存活期间对路径编号持 1 个引用，被淘汰/清理时归还。 */
static DirStat& DirOf(uint32_t dirId, uint64_t sec)
{
    auto it = g_dirs.find(dirId);
    if (it != g_dirs.end()) { it->second.lastSeen = sec; return it->second; }
    if (g_dirs.size() >= DIR_CAP) {
        for (auto jt = g_dirs.begin(); jt != g_dirs.end();) {
            if (jt->second.lastSeen + 600 < sec) {
                const uint32_t old = jt->first;
                jt = g_dirs.erase(jt);
                LivePathRelease(old);
            } else ++jt;
        }
        if (g_dirs.size() >= DIR_CAP) {
            auto victim = g_dirs.begin();
            for (auto jt = g_dirs.begin(); jt != g_dirs.end(); ++jt)
                if (jt->second.lastSeen < victim->second.lastSeen) victim = jt;
            if (victim != g_dirs.end()) {
                const uint32_t old = victim->first;
                g_dirs.erase(victim);
                LivePathRelease(old);
            }
        }
    }
    ++g_livePaths[dirId].refs;
    DirStat& d = g_dirs[dirId];
    d.lastSeen = sec;
    return d;
}
static FileStat& FileOf(uint32_t pathId, uint64_t sec)
{
    auto it = g_files.find(pathId);
    if (it != g_files.end()) { it->second.lastSeen = sec; return it->second; }
    if (g_files.size() >= FILE_CAP) {
        for (auto jt = g_files.begin(); jt != g_files.end();) {
            if (jt->second.lastSeen + 120 < sec) {
                const uint32_t old = jt->first;
                jt = g_files.erase(jt);
                LivePathRelease(old);
            } else ++jt;
        }
        if (g_files.size() >= FILE_CAP) {
            auto victim = g_files.begin();
            for (auto jt = g_files.begin(); jt != g_files.end(); ++jt)
                if (jt->second.lastSeen < victim->second.lastSeen) victim = jt;
            if (victim != g_files.end()) {
                const uint32_t old = victim->first;
                g_files.erase(victim);
                LivePathRelease(old);
            }
        }
    }
    ++g_livePaths[pathId].refs;
    FileStat& f = g_files[pathId];
    f.lastSeen = sec;
    return f;
}
static DpStat& DpOf(uint32_t dirId, uint32_t progId, uint64_t sec)
{
    const uint64_t key = DpKey(dirId, progId);
    auto it = g_dp.find(key);
    if (it != g_dp.end()) { it->second.lastSeen = sec; return it->second; }
    if (g_dp.size() >= DP_CAP) {
        for (auto jt = g_dp.begin(); jt != g_dp.end();) {
            if (jt->second.lastSeen + 120 < sec) {
                const uint32_t old = jt->second.dirId;
                jt = g_dp.erase(jt);
                LivePathRelease(old);
            } else ++jt;
        }
        if (g_dp.size() >= DP_CAP) {
            auto victim = g_dp.begin();
            for (auto jt = g_dp.begin(); jt != g_dp.end(); ++jt)
                if (jt->second.lastSeen < victim->second.lastSeen) victim = jt;
            if (victim != g_dp.end()) {
                const uint32_t old = victim->second.dirId;
                g_dp.erase(victim);
                LivePathRelease(old);
            }
        }
    }
    ++g_livePaths[dirId].refs;
    DpStat& d = g_dp[key];
    d.dirId = dirId; d.progId = progId; d.lastSeen = sec;
    return d;
}
static bool ProcNameIsPlaceholderW(const std::wstring& n)
{
    return n.empty() || n == L"未知进程" || n.rfind(L"PID ", 0) == 0;
}
/* 调用方持 g_mu。登记已知进程文件名（ProcessStart/Rundown 与查询成功时共用），
   同时回填 g_procs 里此前只有占位符的条目，并记下 exe 路径供 UI 取真实图标。 */
static void ProcRegisterKnownLocked(uint32_t pid, const std::wstring& rawName, const std::wstring& rawImage)
{
    if (pid == 0 || rawName.empty()) return;
    std::wstring name = rawName;
    const size_t k = name.rfind(L'\\');
    if (k != std::wstring::npos) name = name.substr(k + 1);
    if (name.empty() || ProcNameIsPlaceholderW(name)) return;
    if (g_procNameCache.size() >= 8192 && g_procNameCache.find(pid) == g_procNameCache.end()) {
        for (auto it = g_procNameCache.begin(); it != g_procNameCache.end();) {
            if (g_pidProg.find(it->first) == g_pidProg.end()) it = g_procNameCache.erase(it);
            else ++it;
        }
        /* 极端全活跃时仍给缓存设硬上限，避免条目数无限增长 */
        while (g_procNameCache.size() >= 8192) g_procNameCache.erase(g_procNameCache.begin());
    }
    g_procNameCache[pid] = name;
    std::wstring image;
    if (!rawImage.empty()) {
        std::wstring k2 = rawImage;
        for (auto& c : k2) if (c == L'/') c = L'\\';
        const size_t ks = k2.rfind(L'\\');
        const std::wstring base = (ks == std::wstring::npos) ? k2 : k2.substr(ks + 1);
        if (_wcsicmp(base.c_str(), name.c_str()) == 0 && k2.find(L':') != std::wstring::npos) image = k2;
    }
    if (!image.empty()) {
        if (g_procImageCache.size() >= 8192 && g_procImageCache.find(pid) == g_procImageCache.end()) {
            for (auto it = g_procImageCache.begin(); it != g_procImageCache.end();) {
                if (g_pidProg.find(it->first) == g_pidProg.end()) it = g_procImageCache.erase(it);
                else ++it;
            }
            while (g_procImageCache.size() >= 8192) g_procImageCache.erase(g_procImageCache.begin());
        }
        g_procImageCache[pid] = image;
    }
    std::wstring iconKey = name;
    for (auto& c : iconKey) c = (wchar_t)towlower(c);
    {
        std::lock_guard<std::mutex> lk(g_iconPathMu);
        if (!image.empty()) {
            if (g_procIconPaths.size() >= 4096 && g_procIconPaths.find(iconKey) == g_procIconPaths.end())
                g_procIconPaths.clear();
            g_procIconPaths[iconKey] = image;
        }
    }
    auto pit = g_pidProg.find(pid);
    if (pit != g_pidProg.end()) {
        auto git = g_progs.find(pit->second.progId);
        if (git != g_progs.end() && ProcNameIsPlaceholderW(git->second.name)) git->second.name = name;
    }
}
static std::string WideToUtf8Copy(const std::wstring& w);
static std::wstring LowerCopyW(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}
static std::wstring BaseNameOfW(const std::wstring& p)
{
    const size_t k = p.rfind(L'\\');
    return (k == std::wstring::npos) ? p : p.substr(k + 1);
}
static std::wstring ProgKeyFallbackW(uint32_t pid)
{
    return L"pid:" + std::to_wstring(pid);
}
/* 调用方持 g_mu。只查缓存/当前表，不做系统调用。 */
static std::wstring ProcResolveNameLocked(uint32_t pid)
{
    auto cit = g_procNameCache.find(pid);
    if (cit != g_procNameCache.end() && !ProcNameIsPlaceholderW(cit->second)) return cit->second;
    auto pit = g_pidProg.find(pid);
    if (pit != g_pidProg.end()) {
        auto git = g_progs.find(pit->second.progId);
        if (git != g_progs.end() && !ProcNameIsPlaceholderW(git->second.name)) return git->second.name;
    }
    return std::wstring();
}
/* 调用方持 g_mu。缓存未命中时尝试 OpenProcess 查询并写入缓存。 */
static std::wstring ProcResolveOrQueryLocked(uint32_t pid)
{
    std::wstring nm = ProcResolveNameLocked(pid);
    if (!nm.empty()) return nm;
    std::wstring img;
    nm = QueryProcNameFull(pid, &img);
    if (!nm.empty()) {
        ProcRegisterKnownLocked(pid, nm, img);
        return nm;
    }
    return std::wstring();
}
/* UI 线程用：可临时查询（窗口拾取等单次调用）；不在 g_mu 内做系统调用。 */
static std::wstring ProcDisplayNameW(uint32_t pid)
{
    std::wstring nm;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        nm = ProcResolveNameLocked(pid);
    }
    if (!nm.empty()) return nm;
    std::wstring img;
    nm = QueryProcNameFull(pid, &img);
    if (!nm.empty()) {
        std::lock_guard<std::mutex> lk(g_mu);
        ProcRegisterKnownLocked(pid, nm, img);
        return nm;
    }
    return L"未知进程";
}
/* 调用方持 g_mu。按映像完整路径登记/取得 progId（同映像多实例共用；不重置已累计的读数环） */
static uint32_t ProgEnsureLocked(const std::wstring& image, const std::wstring& name, uint32_t pid, uint64_t sec)
{
    const std::wstring key = image.empty() ? ProgKeyFallbackW(pid) : LowerCopyW(image);
    auto it = g_progIds.find(key);
    if (it != g_progIds.end()) {
        auto git = g_progs.find(it->second);
        if (git != g_progs.end()) {
            ProcStat& ps = git->second;
            if (!image.empty()) ps.name = BaseNameOfW(image);
            else if (ps.name.empty() && !name.empty()) ps.name = name;
            if (ps.identU8.empty()) ps.identU8 = WideToUtf8Copy(image.empty() ? key : image);
            if (pid != 0) ps.lastPid = pid;
            ps.lastSeen = sec;
            return it->second;
        }
        g_progIds.erase(it);
    }
    const uint32_t id = g_progNextId++;
    g_progIds[key] = id;
    ProcStat& ps = g_progs[id];
    ps.image = image;
    ps.name = image.empty() ? name : BaseNameOfW(image);
    ps.identU8 = WideToUtf8Copy(image.empty() ? key : image);
    ps.lastPid = pid;
    ps.lastSeen = sec;
    return id;
}
/* 调用方持 g_mu。查询 PID 当前映像路径（带缓存，未命中才 OpenProcess） */
static std::wstring ProcQueryImageLocked(uint32_t pid)
{
    auto cit = g_procImageCache.find(pid);
    if (cit != g_procImageCache.end() && !cit->second.empty()) return cit->second;
    if (pid == 0 || pid == 4) return std::wstring();
    std::wstring img;
    const std::wstring nm = QueryProcNameFull(pid, &img);
    if (!nm.empty()) ProcRegisterKnownLocked(pid, nm, img);
    return img;
}
static uint32_t ProgBindPidLocked(uint32_t pid, const std::wstring& image, const std::wstring& name, uint64_t sec)
{
    const uint32_t id = ProgEnsureLocked(image, name, pid, sec);
    g_pidProg[pid] = PidProg{ id, sec };
    return id;
}
/* 绑定 PID 到映像身份；若该 PID 此前只有回退身份且映像键未被占用，就地把回退项升级为映像项（保留历史读数） */
static uint32_t ProgBindOrUpgradeLocked(uint32_t pid, const std::wstring& image, const std::wstring& name, uint64_t sec)
{
    const std::wstring key = LowerCopyW(image);
    auto iit = g_progIds.find(key);
    if (iit != g_progIds.end()) {
        auto git = g_progs.find(iit->second);
        if (git != g_progs.end()) {
            ProcStat& ps = git->second;
            ps.name = BaseNameOfW(image);
            if (pid != 0) ps.lastPid = pid;
            ps.lastSeen = sec;
            g_pidProg[pid] = PidProg{ iit->second, sec };
            return iit->second;
        }
        g_progIds.erase(iit);
    }
    auto pit = g_pidProg.find(pid);
    if (pit != g_pidProg.end()) {
        auto git = g_progs.find(pit->second.progId);
        if (git != g_progs.end() && git->second.image.empty()) {
            const uint32_t id = pit->second.progId;
            std::wstring oldKey;
            for (const auto& kv : g_progIds) if (kv.second == id) { oldKey = kv.first; break; }
            if (!oldKey.empty()) g_progIds.erase(oldKey);
            g_progIds[key] = id;
            ProcStat& ps = git->second;
            ps.image = image;
            ps.name = BaseNameOfW(image);
            ps.identU8 = WideToUtf8Copy(image);
            if (pid != 0) ps.lastPid = pid;
            ps.lastSeen = sec;
            pit->second.lastSeen = sec;
            return id;
        }
    }
    return ProgBindPidLocked(pid, image, name, sec);
}
/* 调用方持 g_mu。取 PID 当前所属映像身份；映像未知时回退 pid:<n>，后续查询/事件可补全升级 */
static uint32_t ProgOfPidLocked(uint32_t pid, uint64_t sec)
{
    auto it = g_pidProg.find(pid);
    if (it != g_pidProg.end()) {
        auto git = g_progs.find(it->second.progId);
        if (git != g_progs.end()) {
            it->second.lastSeen = sec;
            git->second.lastSeen = sec;
            if (pid != 0) git->second.lastPid = pid;
            if (!git->second.image.empty()) return it->second.progId;
            const std::wstring img = ProcQueryImageLocked(pid);
            if (!img.empty()) return ProgBindOrUpgradeLocked(pid, img, ProcResolveNameLocked(pid), sec);
            if (ProcNameIsPlaceholderW(git->second.name)) {
                const std::wstring nm = (pid == 0) ? L"System Idle" : ((pid == 4) ? L"System" : ProcResolveOrQueryLocked(pid));
                if (!nm.empty()) git->second.name = nm;
            }
            return it->second.progId;
        }
        g_pidProg.erase(it);
    }
    const std::wstring img = ProcQueryImageLocked(pid);
    if (!img.empty()) return ProgBindOrUpgradeLocked(pid, img, ProcResolveNameLocked(pid), sec);
    std::wstring nm = ProcResolveOrQueryLocked(pid);
    if (nm.empty()) nm = (pid == 0) ? L"System Idle" : ((pid == 4) ? L"System" : L"");
    const uint32_t id = ProgEnsureLocked(std::wstring(), nm, pid, sec);
    g_pidProg[pid] = PidProg{ id, sec };
    return id;
}
/* 调用方持 g_mu。映像显示名：真实文件名优先，再落占位快照，最后「未知进程」。 */
static std::wstring ProgDisplayNameLocked(uint32_t progId, const std::wstring& fallback = std::wstring())
{
    auto it = g_progs.find(progId);
    if (it != g_progs.end()) {
        if (!ProcNameIsPlaceholderW(it->second.name)) return it->second.name;
        if (!it->second.image.empty()) return BaseNameOfW(it->second.image);
        const std::wstring nm = ProcResolveNameLocked(it->second.lastPid);
        if (!nm.empty()) return nm;
    }
    if (!ProcNameIsPlaceholderW(fallback)) return fallback;
    return L"未知进程";
}
static uint32_t ProgLastPidLocked(uint32_t progId)
{
    auto it = g_progs.find(progId);
    return (it != g_progs.end()) ? it->second.lastPid : 0;
}
static const std::string& ProgIdentityUtf8Locked(uint32_t progId)
{
    static const std::string kEmpty;
    auto it = g_progs.find(progId);
    if (it == g_progs.end()) return kEmpty;
    if (it->second.identU8.empty()) {
        it->second.identU8 = WideToUtf8Copy(it->second.image.empty()
            ? ProgKeyFallbackW(it->second.lastPid) : it->second.image);
    }
    return it->second.identU8;
}
static uint32_t ProgIdByIdentityWLocked(const std::wstring& identity)
{
    if (identity.empty()) return 0;
    const std::wstring key = (identity.rfind(L"pid:", 0) == 0) ? identity : LowerCopyW(identity);
    auto it = g_progIds.find(key);
    if (it == g_progIds.end()) return 0;
    return g_progs.find(it->second) != g_progs.end() ? it->second : 0;
}

/* ==================== 会话账本（引擎式存储：路径/进程映像驻留池 + 定长块 + 空洞复用） ====================
   记录「谁读写过谁」而不记逐条 I/O：同一 (进程映像, 文件, 分钟) 的连续读写合并成一条 64B 会话。
   进程身份 = 可执行映像完整路径（跨 PID 复用稳定，同映像多实例合并）；PID 不再入账本身份。
   借鉴引擎存储层的三条做法:
     1) 名字池: 路径/映像只驻留一份（驻留池 + 开放寻址哈希 + 引用计数 + 槽位回收），会话只存 32 位编号;
     2) 区块表: 会话按 4096 条/块懒分配（64B × 65536 条硬顶 ≈ 4MB），槽号 = 块号<<12 | 块内偏移;
     3) 空洞复用: 满额先按插入环淘汰最旧的已关闭会话，槽位直接复用，活跃会话受保护；路径/映像随引用归零回收。
   只在宿主退出通知 (OnHostGone) 时把存活映像/路径/会话写成一个紧凑二进制文件（v2），Init 时恢复（全部视为已关闭）。 */
static constexpr uint32_t kAttrBlockShift = 12;
static constexpr uint32_t kAttrBlockSize = 1u << kAttrBlockShift;
static constexpr uint32_t kAttrMaxBlocks = 16;                 /* 16 × 4096 = 65536 条会话 */
static constexpr uint32_t kAttrMaxRecs = kAttrBlockSize * kAttrMaxBlocks;
static constexpr uint32_t kAttrMaxPaths = 12288;
static constexpr uint32_t kAttrMaxProgs = 2048;
static constexpr size_t kAttrPathHashSize = 32768;
static constexpr size_t kAttrProgHashSize = 4096;
static constexpr size_t kAttrSessHashSize = 131072;
static constexpr size_t kAttrMaxPathBytes = 3u * 1024u * 1024u;
static constexpr size_t kAttrMaxProgBytes = 512u * 1024u;
static constexpr uint64_t kAttrIdleSec = 5;                    /* 5 秒无 I/O = 会话已关闭 */
static constexpr uint32_t kAttrTomb = 0xFFFFFFFFu;
static constexpr size_t kAttrProcNameBytes = 19;

struct AttrRec {
    uint64_t rdBytes = 0, wrBytes = 0;
    uint32_t progId = 0, pathId = 0;       /* progId: 账本映像驻留池槽号（身份=映像路径） */
    uint32_t rdOps = 0, wrOps = 0;
    uint32_t startSec = 0, endSec = 0;
    uint8_t state = 0;                     /* 0 空槽 / 1 活跃 / 2 已关闭 */
    uint8_t pad[3] = {};
    char proc[20] = {};                    /* 映像文件名快照（UTF-8，截到 19 字节 + NUL；显示回退） */
};
static_assert(sizeof(AttrRec) == 64, "AttrRec 必须保持 64 字节定长，块表才可预测内存");

static std::vector<std::unique_ptr<AttrRec[]>> g_attrBlocks;
static std::vector<uint32_t> g_attrOrder;          /* 插入环: 淘汰时按序找最旧已关闭会话 */
static size_t g_attrOrderHead = 0, g_attrOrderCount = 0;
static uint32_t g_attrNextSlot = 0;
static std::vector<std::string> g_attrPaths;       /* 路径驻留池（槽位可复用） */
static std::vector<uint32_t> g_attrPathRefs;
static std::vector<uint32_t> g_attrPathFree;
static std::vector<uint32_t> g_attrPathHash;       /* 0 空 / 0xFFFFFFFF 墓碑 / 槽号+1 */
static size_t g_attrPathTomb = 0;
static size_t g_attrPathBytes = 0;
static std::vector<std::string> g_attrProgs;       /* 进程映像驻留池（UTF-8 完整路径；未知映像为 pid:<n>） */
static std::vector<uint32_t> g_attrProgRefs;
static std::vector<uint32_t> g_attrProgFree;
static std::vector<uint32_t> g_attrProgHash;       /* 0 空 / 0xFFFFFFFF 墓碑 / 槽号+1 */
static size_t g_attrProgTomb = 0;
static size_t g_attrProgBytes = 0;
static std::vector<uint32_t> g_attrSessHash;       /* 活跃会话索引: 0 空 / 墓碑 / 槽号+1 */
static size_t g_attrSessTomb = 0;
static uint32_t g_attrSessNewSinceRebuild = 0;     /* 新建会话计数: 定期重建索引, 防止回收槽位的陈旧条目占满哈希表 */
static uint64_t g_attrSavedAt = 0;

static inline uint32_t AttrFnv(const char* p, size_t n, bool lowerAscii)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (lowerAscii && c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h ^= c;
        h *= 16777619u;
    }
    return h;
}
static inline bool AttrEqNoCaseAscii(const std::string& a, const char* p, size_t n)
{
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)p[i];
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return true;
}
static std::string WideToUtf8Copy(const std::wstring& w)
{
    if (w.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), need, nullptr, nullptr);
    return out;
}
static std::string AttrTruncProc(const std::string& s)
{
    std::string out = s.substr(0, kAttrProcNameBytes);
    while (!out.empty() && ((unsigned char)out.back() & 0xC0u) == 0x80u) out.pop_back();
    return out;
}
static std::wstring Utf8ToWideCopy(const std::string& s)
{
    if (s.empty()) return {};
    const int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (need <= 0) return {};
    std::wstring out((size_t)need, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), need);
    return out;
}
static std::string BaseNameUtf8(const std::string& p)
{
    const size_t k = p.find_last_of("\\/");
    return (k == std::string::npos) ? p : p.substr(k + 1);
}
static inline uint32_t AttrKeyHash(uint32_t progId, uint32_t pathId, uint32_t minute)
{
    uint64_t x = ((uint64_t)progId << 32) ^ ((uint64_t)pathId * 0x9E3779B97F4A7C15ULL) ^ (uint64_t)minute;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
    return (uint32_t)x;
}
static inline AttrRec* AttrRecAt(uint32_t slot)
{
    if (slot >= g_attrNextSlot) return nullptr;
    const uint32_t b = slot >> kAttrBlockShift;
    if (b >= g_attrBlocks.size()) return nullptr;
    return &g_attrBlocks[b][slot & (kAttrBlockSize - 1)];
}
static void AttrEnsureBlockForSlotLocked(uint32_t slot)
{
    const size_t need = (size_t)(slot >> kAttrBlockShift) + 1;
    while (g_attrBlocks.size() < need) g_attrBlocks.emplace_back(new AttrRec[kAttrBlockSize]());
}
static void AttrEnsureTablesLocked(void)
{
    if (g_attrOrder.size() != kAttrMaxRecs) g_attrOrder.assign(kAttrMaxRecs, 0);
    if (g_attrSessHash.size() != kAttrSessHashSize) { g_attrSessHash.assign(kAttrSessHashSize, 0); g_attrSessTomb = 0; }
    if (g_attrPathHash.size() != kAttrPathHashSize) { g_attrPathHash.assign(kAttrPathHashSize, 0); g_attrPathTomb = 0; }
    if (g_attrProgHash.size() != kAttrProgHashSize) { g_attrProgHash.assign(kAttrProgHashSize, 0); g_attrProgTomb = 0; }
}
static void AttrResetLocked(void)
{
    g_attrBlocks.clear();
    g_attrOrder.clear();
    g_attrOrderHead = g_attrOrderCount = 0;
    g_attrNextSlot = 0;
    for (auto& s : g_attrPaths) std::string().swap(s);
    g_attrPaths.clear(); g_attrPathRefs.clear(); g_attrPathFree.clear();
    g_attrPathHash.clear(); g_attrPathTomb = 0; g_attrPathBytes = 0;
    for (auto& s : g_attrProgs) std::string().swap(s);
    g_attrProgs.clear(); g_attrProgRefs.clear(); g_attrProgFree.clear();
    g_attrProgHash.clear(); g_attrProgTomb = 0; g_attrProgBytes = 0;
    g_attrSessHash.clear(); g_attrSessTomb = 0; g_attrSessNewSinceRebuild = 0;
    g_attrSavedAt = 0;
}
static void AttrPathRebuildHashLocked(void)
{
    if (g_attrPathHash.size() != kAttrPathHashSize) g_attrPathHash.assign(kAttrPathHashSize, 0);
    else std::fill(g_attrPathHash.begin(), g_attrPathHash.end(), 0u);
    g_attrPathTomb = 0;
    const size_t mask = g_attrPathHash.size() - 1;
    for (uint32_t s = 0; s < (uint32_t)g_attrPaths.size(); ++s) {
        if (s >= g_attrPathRefs.size() || g_attrPathRefs[s] == 0) continue;
        const std::string& p = g_attrPaths[s];
        size_t i = AttrFnv(p.data(), p.size(), true) & mask;
        while (g_attrPathHash[i] != 0) i = (i + 1) & mask;
        g_attrPathHash[i] = s + 1;
    }
}
static uint32_t AttrPathFindLocked(const std::string& p)
{
    if (g_attrPathHash.empty() || p.empty()) return kAttrTomb;
    const size_t mask = g_attrPathHash.size() - 1;
    size_t i = AttrFnv(p.data(), p.size(), true) & mask;
    for (size_t probe = 0; probe < g_attrPathHash.size(); ++probe) {
        const uint32_t v = g_attrPathHash[i];
        if (v == 0) return kAttrTomb;
        if (v != kAttrTomb) {
            const uint32_t s = v - 1;
            if (s < g_attrPaths.size() && s < g_attrPathRefs.size() && g_attrPathRefs[s] > 0 &&
                AttrEqNoCaseAscii(g_attrPaths[s], p.data(), p.size())) return s;
        }
        i = (i + 1) & mask;
    }
    return kAttrTomb;
}
static bool AttrPathCreateLocked(const std::string& p, uint32_t* out)
{
    if (p.empty() || p.size() > 32767 || p.size() > kAttrMaxPathBytes) return false;
    if (p.size() > kAttrMaxPathBytes - g_attrPathBytes) return false;
    uint32_t slot = 0;
    if (!g_attrPathFree.empty()) {
        slot = g_attrPathFree.back(); g_attrPathFree.pop_back();
        g_attrPaths[slot] = p;
    } else if (g_attrPaths.size() < kAttrMaxPaths) {
        slot = (uint32_t)g_attrPaths.size();
        g_attrPaths.emplace_back(p);
        g_attrPathRefs.push_back(0);
    } else {
        return false;
    }
    g_attrPathBytes += p.size();
    AttrEnsureTablesLocked();
    if (g_attrPathTomb > kAttrPathHashSize / 4) AttrPathRebuildHashLocked();
    const size_t mask = g_attrPathHash.size() - 1;
    size_t i = AttrFnv(p.data(), p.size(), true) & mask;
    size_t tombAt = SIZE_MAX;
    for (size_t probe = 0; probe < g_attrPathHash.size(); ++probe) {
        if (g_attrPathHash[i] == 0) {
            if (tombAt != SIZE_MAX) { g_attrPathHash[tombAt] = slot + 1; --g_attrPathTomb; }
            else g_attrPathHash[i] = slot + 1;
            if (out) *out = slot;
            return true;
        }
        if (g_attrPathHash[i] == kAttrTomb && tombAt == SIZE_MAX) tombAt = i;
        i = (i + 1) & mask;
    }
    return false;
}
static void AttrPathReleaseLocked(uint32_t id)
{
    if (id >= g_attrPathRefs.size() || g_attrPathRefs[id] == 0) return;
    if (--g_attrPathRefs[id] != 0) return;
    const std::string& p = g_attrPaths[id];
    if (!g_attrPathHash.empty()) {
        const size_t mask = g_attrPathHash.size() - 1;
        size_t i = AttrFnv(p.data(), p.size(), true) & mask;
        for (size_t probe = 0; probe < g_attrPathHash.size(); ++probe) {
            const uint32_t v = g_attrPathHash[i];
            if (v == 0) break;
            if (v != kAttrTomb && v - 1 == id) { g_attrPathHash[i] = kAttrTomb; ++g_attrPathTomb; break; }
            i = (i + 1) & mask;
        }
    }
    g_attrPathBytes -= p.size();
    std::string().swap(g_attrPaths[id]);
    g_attrPathFree.push_back(id);
}
/* ---- 账本进程映像驻留池（与路径池同构：去重 + 引用计数 + 槽位回收） ---- */
static void AttrProgRebuildHashLocked(void)
{
    if (g_attrProgHash.size() != kAttrProgHashSize) g_attrProgHash.assign(kAttrProgHashSize, 0);
    else std::fill(g_attrProgHash.begin(), g_attrProgHash.end(), 0u);
    g_attrProgTomb = 0;
    const size_t mask = g_attrProgHash.size() - 1;
    for (uint32_t s = 0; s < (uint32_t)g_attrProgs.size(); ++s) {
        if (s >= g_attrProgRefs.size() || g_attrProgRefs[s] == 0) continue;
        const std::string& p = g_attrProgs[s];
        size_t i = AttrFnv(p.data(), p.size(), true) & mask;
        while (g_attrProgHash[i] != 0) i = (i + 1) & mask;
        g_attrProgHash[i] = s + 1;
    }
}
static uint32_t AttrProgFindLocked(const std::string& p)
{
    if (g_attrProgHash.empty() || p.empty()) return kAttrTomb;
    const size_t mask = g_attrProgHash.size() - 1;
    size_t i = AttrFnv(p.data(), p.size(), true) & mask;
    for (size_t probe = 0; probe < g_attrProgHash.size(); ++probe) {
        const uint32_t v = g_attrProgHash[i];
        if (v == 0) return kAttrTomb;
        if (v != kAttrTomb) {
            const uint32_t s = v - 1;
            if (s < g_attrProgs.size() && s < g_attrProgRefs.size() && g_attrProgRefs[s] > 0 &&
                AttrEqNoCaseAscii(g_attrProgs[s], p.data(), p.size())) return s;
        }
        i = (i + 1) & mask;
    }
    return kAttrTomb;
}
static bool AttrProgCreateLocked(const std::string& p, uint32_t* out)
{
    if (p.empty() || p.size() > 32767 || p.size() > kAttrMaxProgBytes) return false;
    if (p.size() > kAttrMaxProgBytes - g_attrProgBytes) return false;
    uint32_t slot = 0;
    if (!g_attrProgFree.empty()) {
        slot = g_attrProgFree.back(); g_attrProgFree.pop_back();
        g_attrProgs[slot] = p;
    } else if (g_attrProgs.size() < kAttrMaxProgs) {
        slot = (uint32_t)g_attrProgs.size();
        g_attrProgs.emplace_back(p);
        g_attrProgRefs.push_back(0);
    } else {
        return false;
    }
    g_attrProgBytes += p.size();
    AttrEnsureTablesLocked();
    if (g_attrProgTomb > kAttrProgHashSize / 4) AttrProgRebuildHashLocked();
    const size_t mask = g_attrProgHash.size() - 1;
    size_t i = AttrFnv(p.data(), p.size(), true) & mask;
    size_t tombAt = SIZE_MAX;
    for (size_t probe = 0; probe < g_attrProgHash.size(); ++probe) {
        if (g_attrProgHash[i] == 0) {
            if (tombAt != SIZE_MAX) { g_attrProgHash[tombAt] = slot + 1; --g_attrProgTomb; }
            else g_attrProgHash[i] = slot + 1;
            if (out) *out = slot;
            return true;
        }
        if (g_attrProgHash[i] == kAttrTomb && tombAt == SIZE_MAX) tombAt = i;
        i = (i + 1) & mask;
    }
    return false;
}
static void AttrProgReleaseLocked(uint32_t id)
{
    if (id >= g_attrProgRefs.size() || g_attrProgRefs[id] == 0) return;
    if (--g_attrProgRefs[id] != 0) return;
    const std::string& p = g_attrProgs[id];
    if (!g_attrProgHash.empty()) {
        const size_t mask = g_attrProgHash.size() - 1;
        size_t i = AttrFnv(p.data(), p.size(), true) & mask;
        for (size_t probe = 0; probe < g_attrProgHash.size(); ++probe) {
            const uint32_t v = g_attrProgHash[i];
            if (v == 0) break;
            if (v != kAttrTomb && v - 1 == id) { g_attrProgHash[i] = kAttrTomb; ++g_attrProgTomb; break; }
            i = (i + 1) & mask;
        }
    }
    g_attrProgBytes -= p.size();
    std::string().swap(g_attrProgs[id]);
    g_attrProgFree.push_back(id);
}
static std::string AttrProgStrLocked(uint32_t id)
{
    if (id >= g_attrProgs.size() || id >= g_attrProgRefs.size() || g_attrProgRefs[id] == 0) return std::string();
    return g_attrProgs[id];
}
/* 账本映像的显示名与显示 PID（PID 仅显示：运行时该映像最近一次 PID；未知=0） */
static bool AttrProcSnapIsPlaceholder(const char* p);
static std::string AttrProgDisplayNameLocked(uint32_t attrProgId, const char* snap)
{
    const std::string s = AttrProgStrLocked(attrProgId);
    const bool isImage = !s.empty() && s.rfind("pid:", 0) != 0;
    if (isImage) return BaseNameUtf8(s);
    if (snap && *snap && !AttrProcSnapIsPlaceholder(snap)) return std::string(snap, strnlen(snap, 20));
    if (!s.empty()) return std::string("未知进程");
    return std::string("未知进程");
}
static uint32_t AttrProgDisplayPidLocked(uint32_t attrProgId)
{
    const std::string s = AttrProgStrLocked(attrProgId);
    if (s.empty()) return 0;
    if (s.rfind("pid:", 0) == 0) {
        uint64_t v = 0;
        bool any = false;
        for (const char* p = s.c_str() + 4; *p >= '0' && *p <= '9'; ++p) {
            v = v * 10 + (uint64_t)(*p - '0');
            if (v > 0xFFFFFFFFULL) return 0;
            any = true;
        }
        return any ? (uint32_t)v : 0;
    }
    const uint32_t rt = ProgIdByIdentityWLocked(Utf8ToWideCopy(s));
    return rt ? ProgLastPidLocked(rt) : 0;
}
static void AttrSessRebuildHashLocked(uint64_t nowSec)
{
    if (g_attrSessHash.size() != kAttrSessHashSize) g_attrSessHash.assign(kAttrSessHashSize, 0);
    else std::fill(g_attrSessHash.begin(), g_attrSessHash.end(), 0u);
    g_attrSessTomb = 0;
    g_attrSessNewSinceRebuild = 0;
    const size_t mask = g_attrSessHash.size() - 1;
    for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
        AttrRec* r = AttrRecAt(s);
        if (!r || r->state != 1 || (uint64_t)r->endSec + kAttrIdleSec < nowSec) continue;
        size_t i = AttrKeyHash(r->progId, r->pathId, r->startSec / 60) & mask;
        while (g_attrSessHash[i] != 0) i = (i + 1) & mask;
        g_attrSessHash[i] = s + 1;
    }
}
static uint32_t AttrAllocSlotLocked(uint64_t sec)
{
    AttrEnsureTablesLocked();
    if (g_attrNextSlot < kAttrMaxRecs) {
        const uint32_t s = g_attrNextSlot++;
        AttrEnsureBlockForSlotLocked(s);
        g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
        ++g_attrOrderCount;
        return s;
    }
    /* 插入环为空时按槽重建: 旧实现遇到空槽直接丢弃, 极端情况下环被清空后无法再分配, 账本永久停摆 */
    if (g_attrOrderCount == 0) {
        for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
            const AttrRec* r = AttrRecAt(s);
            if (r && r->state != 0) {
                g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
                ++g_attrOrderCount;
            }
        }
    }
    const size_t limit = g_attrOrderCount;
    for (size_t tries = 0; tries < limit && g_attrOrderCount > 0; ++tries) {
        const uint32_t s = g_attrOrder[g_attrOrderHead];
        g_attrOrderHead = (g_attrOrderHead + 1) % kAttrMaxRecs;
        --g_attrOrderCount;
        AttrRec* r = AttrRecAt(s);
        if (!r) continue;
        if (r->state == 0) {
            /* 已被回收/置空的槽直接复用并放回环尾 (不能丢弃, 否则可用槽会越来越少直至环空) */
            g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
            ++g_attrOrderCount;
            return s;
        }
        const bool active = (r->state == 1) && ((uint64_t)r->endSec + kAttrIdleSec >= sec);
        if (active) {
            g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
            ++g_attrOrderCount;
            continue;
        }
        AttrPathReleaseLocked(r->pathId);
        AttrProgReleaseLocked(r->progId);
        memset(r, 0, sizeof(*r));
        g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
        ++g_attrOrderCount;
        return s;
    }
    /* 兜底: 环里全活跃但存在不在环中的空槽时直接扫描空槽, 保证不会永假死 */
    for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
        AttrRec* r = AttrRecAt(s);
        if (!r || r->state != 0) continue;
        g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
        ++g_attrOrderCount;
        return s;
    }
    return kAttrTomb;
}
/* 强制回收插入环最旧的一条会话（即使仍活跃）：用于路径池满时给新路径腾地方，
   否则新路径在路径池入口被直接拒绝、旧会话又因没有新事件而永不淘汰，账本就永久卡死。 */
static bool AttrRecycleOldestRecordLocked(void)
{
    if (g_attrOrderCount == 0) return false;
    const uint32_t s = g_attrOrder[g_attrOrderHead];
    g_attrOrderHead = (g_attrOrderHead + 1) % kAttrMaxRecs;
    --g_attrOrderCount;
    if (AttrRec* r = AttrRecAt(s)) {
        if (r->state != 0) {
            AttrPathReleaseLocked(r->pathId);
            AttrProgReleaseLocked(r->progId);
            memset(r, 0, sizeof(*r));
        }
    }
    g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = s;
    ++g_attrOrderCount;
    return true;
}
/* 路径驻留池已满/字节预算不足时，按最旧会话顺序回收，直到能放下 needBytes 的新路径 */
static bool AttrMakeRoomForPathLocked(size_t needBytes)
{
    if (needBytes > kAttrMaxPathBytes) return false;
    for (int guard = 0; guard < (int)kAttrMaxRecs; ++guard) {
        const bool hasSlot = (!g_attrPathFree.empty() || g_attrPaths.size() < kAttrMaxPaths);
        if (hasSlot && g_attrPathBytes + needBytes <= kAttrMaxPathBytes) return true;
        if (!AttrRecycleOldestRecordLocked()) break;
    }
    const bool hasSlot = (!g_attrPathFree.empty() || g_attrPaths.size() < kAttrMaxPaths);
    return hasSlot && g_attrPathBytes + needBytes <= kAttrMaxPathBytes;
}
/* 映像驻留池满额同路径池口径：按最旧会话顺序回收，直到能放下新映像 */
static bool AttrMakeRoomForProgLocked(size_t needBytes)
{
    if (needBytes > kAttrMaxProgBytes) return false;
    for (int guard = 0; guard < (int)kAttrMaxRecs; ++guard) {
        const bool hasSlot = (!g_attrProgFree.empty() || g_attrProgs.size() < kAttrMaxProgs);
        if (hasSlot && g_attrProgBytes + needBytes <= kAttrMaxProgBytes) return true;
        if (!AttrRecycleOldestRecordLocked()) break;
    }
    const bool hasSlot = (!g_attrProgFree.empty() || g_attrProgs.size() < kAttrMaxProgs);
    return hasSlot && g_attrProgBytes + needBytes <= kAttrMaxProgBytes;
}
static void AttrProcSnapForLocked(uint32_t progId, char out[20])
{
    memset(out, 0, 20);
    std::wstring nm;
    auto it = g_progs.find(progId);
    if (it != g_progs.end() && !ProcNameIsPlaceholderW(it->second.name)) nm = it->second.name;
    if (nm.empty()) nm = ProcResolveNameLocked(it != g_progs.end() ? it->second.lastPid : 0);
    const uint32_t pid = (it != g_progs.end()) ? it->second.lastPid : 0;
    if (nm.empty()) nm = L"PID " + std::to_wstring(pid);   /* 仅内部占位：显示层按账本映像路径解析 */
    const std::string u8 = AttrTruncProc(WideToUtf8Copy(nm));
    memcpy(out, u8.data(), std::min(u8.size(), kAttrProcNameBytes));
}
static bool AttrProcSnapIsPlaceholder(const char* p)
{
    if (!p || !*p) return true;
    return strncmp(p, "PID ", 4) == 0;
}
/* ETW 回调入口（调用方持 g_mu）。高频路径只做驻留查表 + 定长槽累加，不存逐条事件。
   progId 是运行时映像身份；账本按映像路径（或 pid:<n> 回退身份）落池。u8 来自实时路径驻留池的惰性 UTF-8 缓存。 */
static void AttrOnIoLocked(uint32_t progId, const std::string& u8, bool isWrite, uint64_t bytes, uint64_t sec)
{
    if (u8.empty() || bytes == 0) return;
    if (!isWrite && !g_recordReads.load(std::memory_order_relaxed)) return;   /* 配置关闭: 关联账本只记写入 */
    if (sec > 0xFFFFFFFFULL) sec = 0xFFFFFFFFULL;
    AttrEnsureTablesLocked();
    const uint32_t minute = (uint32_t)(sec / 60);
    const std::string& progIdent = ProgIdentityUtf8Locked(progId);
    if (progIdent.empty()) return;
    uint32_t attrProg = AttrProgFindLocked(progIdent);
    bool freshProg = false;
    if (attrProg == kAttrTomb) {
        if (progIdent.size() > kAttrMaxProgBytes) return;
        if (!AttrProgCreateLocked(progIdent, &attrProg)) {
            if (!AttrMakeRoomForProgLocked(progIdent.size())) return;
            if (!AttrProgCreateLocked(progIdent, &attrProg)) return;
        }
        freshProg = true;
        ++g_attrProgRefs[attrProg];
    }
    uint32_t pathId = AttrPathFindLocked(u8);
    bool freshPath = false;
    if (pathId == kAttrTomb) {
        if (u8.size() > kAttrMaxPathBytes) { if (freshProg) AttrProgReleaseLocked(attrProg); return; }
        if (!AttrPathCreateLocked(u8, &pathId)) {
            if (!AttrMakeRoomForPathLocked(u8.size())) { if (freshProg) AttrProgReleaseLocked(attrProg); return; }
            if (!AttrPathCreateLocked(u8, &pathId)) { if (freshProg) AttrProgReleaseLocked(attrProg); return; }
        }
        freshPath = true;
        /* 新建路径先占一个引用: 分配会话失败/命中已有会话时要能真正释放, 否则路径槽位泄漏、写满后账本永久卡死 */
        ++g_attrPathRefs[pathId];
    }
    const size_t mask = g_attrSessHash.size() - 1;
    size_t i = AttrKeyHash(attrProg, pathId, minute) & mask;
    size_t insertAt = SIZE_MAX;
    for (size_t probe = 0; probe < g_attrSessHash.size(); ++probe) {
        const uint32_t v = g_attrSessHash[i];
        if (v == 0) { if (insertAt == SIZE_MAX) insertAt = i; break; }
        if (v == kAttrTomb) { if (insertAt == SIZE_MAX) insertAt = i; i = (i + 1) & mask; continue; }
        const uint32_t s = v - 1;
        AttrRec* r = AttrRecAt(s);
        if (r && r->state == 1) {
            if (r->progId == attrProg && r->pathId == pathId && r->startSec / 60 == minute &&
                (uint64_t)r->endSec + kAttrIdleSec >= sec) {
                if (freshPath) AttrPathReleaseLocked(pathId);
                if (freshProg) AttrProgReleaseLocked(attrProg);
                if (isWrite) { r->wrBytes += bytes; ++r->wrOps; }
                else { r->rdBytes += bytes; ++r->rdOps; }
                r->endSec = (uint32_t)sec;
                return;
            }
        } else {
            g_attrSessHash[i] = kAttrTomb;
            ++g_attrSessTomb;
            if (insertAt == SIZE_MAX) insertAt = i;
        }
        i = (i + 1) & mask;
    }
    const uint32_t slot = AttrAllocSlotLocked(sec);
    if (slot == kAttrTomb) {
        if (freshPath) AttrPathReleaseLocked(pathId);
        if (freshProg) AttrProgReleaseLocked(attrProg);
        return;
    }
    if (!freshPath) ++g_attrPathRefs[pathId];
    if (!freshProg) ++g_attrProgRefs[attrProg];
    AttrRec* r = AttrRecAt(slot);
    memset(r, 0, sizeof(*r));
    r->progId = attrProg; r->pathId = pathId;
    r->startSec = r->endSec = (uint32_t)sec;
    r->state = 1;
    if (isWrite) { r->wrBytes = bytes; r->wrOps = 1; }
    else { r->rdBytes = bytes; r->rdOps = 1; }
    AttrProcSnapForLocked(progId, r->proc);
    if (insertAt == SIZE_MAX || insertAt >= g_attrSessHash.size()) {
        i = AttrKeyHash(attrProg, pathId, minute) & mask;
        insertAt = i;
        for (size_t probe = 0; probe < g_attrSessHash.size(); ++probe) {
            if (g_attrSessHash[i] == 0 || g_attrSessHash[i] == kAttrTomb) { insertAt = i; break; }
            i = (i + 1) & mask;
        }
    }
    if (g_attrSessHash[insertAt] == kAttrTomb && g_attrSessTomb > 0) --g_attrSessTomb;
    g_attrSessHash[insertAt] = slot + 1;
    ++g_attrSessNewSinceRebuild;
    /* 回收槽位后旧索引条目仍指向同一个槽（且 state 变回活跃），墓碑计数抓不到它；
       定期按当前活跃会话重建索引，避免陈旧条目长期累积直至哈希表被占满、每次写入全表探测 */
    if (g_attrSessNewSinceRebuild >= 4096 || g_attrSessTomb > kAttrSessHashSize / 6)
        AttrSessRebuildHashLocked(sec);
}

/* ---- 账本查询（UI 详情页调用；调用方持 g_mu） ---- */
struct AttrProcAgg {
    uint32_t progId = 0;           /* 账本映像槽位（身份） */
    uint32_t pid = 0;              /* 仅显示：运行时该映像最近 PID（未知=0） */
    std::string proc;              /* 显示名：账本映像完整路径，回退记录快照名 */
    std::string image;             /* 身份键：完整映像路径，或未知映像的回退 pid:<n> */
    std::string snap;              /* 记录快照名（映像未知时用于显示） */
    uint64_t rd = 0, wr = 0;
    uint32_t rdOps = 0, wrOps = 0;
    uint32_t lastSec = 0;
};
struct AttrFileAgg {
    uint32_t pathId = 0;
    std::string path;
    uint64_t rd = 0, wr = 0;
    uint32_t rdOps = 0, wrOps = 0;
    uint32_t lastSec = 0;
};
struct AttrLedgerStats {
    uint32_t recs = 0, active = 0, paths = 0;
    uint64_t memBytes = 0;
    uint64_t savedAt = 0;
};
static AttrLedgerStats AttrStatsLocked(void)
{
    AttrLedgerStats st;
    st.savedAt = g_attrSavedAt;
    const uint64_t now = (uint64_t)std::max<qint64>(0, QDateTime::currentSecsSinceEpoch());
    for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
        const AttrRec* r = AttrRecAt(s);
        if (!r || r->state == 0) continue;
        ++st.recs;
        if (r->state == 1 && (uint64_t)r->endSec + kAttrIdleSec >= now) ++st.active;
    }
    for (size_t s = 0; s < g_attrPaths.size(); ++s)
        if (s < g_attrPathRefs.size() && g_attrPathRefs[s] > 0) ++st.paths;
    st.memBytes = (uint64_t)g_attrBlocks.size() * kAttrBlockSize * sizeof(AttrRec)
                + (uint64_t)g_attrOrder.capacity() * sizeof(uint32_t)
                + (uint64_t)g_attrSessHash.capacity() * sizeof(uint32_t)
                + (uint64_t)g_attrPathHash.capacity() * sizeof(uint32_t)
                + (uint64_t)g_attrPathBytes
                + (uint64_t)g_attrPaths.capacity() * sizeof(std::string)
                + (uint64_t)g_attrPathRefs.capacity() * sizeof(uint32_t)
                + (uint64_t)g_attrProgHash.capacity() * sizeof(uint32_t)
                + (uint64_t)g_attrProgBytes
                + (uint64_t)g_attrProgs.capacity() * sizeof(std::string)
                + (uint64_t)g_attrProgRefs.capacity() * sizeof(uint32_t);
    return st;
}
static bool AttrInWindow(const AttrRec& r, bool useRange, int64_t tA, int64_t tB)
{
    if (!useRange) return true;
    const int64_t a = r.startSec, b = r.endSec;
    return !(b < tA || a > tB);
}
static void AttrQueryByFileLocked(const std::string& fileUtf8, bool useRange, int64_t tA, int64_t tB,
                                  std::vector<AttrProcAgg>& out)
{
    out.clear();
    if (fileUtf8.empty() || g_attrNextSlot == 0) return;
    std::vector<uint8_t> hit(g_attrPaths.size(), 0);
    bool anyPath = false;
    for (uint32_t p = 0; p < (uint32_t)g_attrPaths.size(); ++p) {
        if (p < g_attrPathRefs.size() && g_attrPathRefs[p] > 0 &&
            AttrEqNoCaseAscii(g_attrPaths[p], fileUtf8.data(), fileUtf8.size())) {
            hit[p] = 1; anyPath = true;
        }
    }
    if (!anyPath) return;
    std::unordered_map<uint32_t, AttrProcAgg> agg;
    for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
        const AttrRec* r = AttrRecAt(s);
        if (!r || r->state == 0 || r->pathId >= hit.size() || !hit[r->pathId]) continue;
        if (!AttrInWindow(*r, useRange, tA, tB)) continue;
        /* 按进程映像身份汇总：同一映像的多个实例/多次启动合并为一行，不再受 PID 复用影响 */
        AttrProcAgg& a = agg[r->progId];
        a.progId = r->progId;
        if (a.snap.empty() && !AttrProcSnapIsPlaceholder(r->proc))
            a.snap.assign(r->proc, strnlen(r->proc, 20));
        a.rd += r->rdBytes; a.wr += r->wrBytes;
        a.rdOps += r->rdOps; a.wrOps += r->wrOps;
        if (r->endSec > a.lastSec) a.lastSec = r->endSec;
    }
    out.reserve(agg.size());
    for (auto& kv : agg) {
        AttrProcAgg a = std::move(kv.second);
        const std::string ident = AttrProgStrLocked(a.progId);
        a.image = ident.empty() ? ("pid:0") : ident;
        const bool isImage = a.image.rfind("pid:", 0) != 0;
        a.proc = isImage ? a.image : (a.snap.empty() ? std::string("未知进程") : a.snap);
        a.pid = AttrProgDisplayPidLocked(a.progId);
        out.push_back(std::move(a));
    }
}
/* 进程→文件：identityUtf8 为进程映像身份（完整 exe 路径或 pid:<n> 回退键） */
static void AttrQueryByProgLocked(const std::string& identityUtf8, bool useRange, int64_t tA, int64_t tB,
                                  std::vector<AttrFileAgg>& out)
{
    out.clear();
    if (identityUtf8.empty() || g_attrNextSlot == 0) return;
    const uint32_t attrProg = AttrProgFindLocked(identityUtf8);
    if (attrProg == kAttrTomb) return;
    std::unordered_map<uint32_t, AttrFileAgg> agg;
    for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
        const AttrRec* r = AttrRecAt(s);
        if (!r || r->state == 0 || r->progId != attrProg) continue;
        if (!AttrInWindow(*r, useRange, tA, tB)) continue;
        if (r->pathId >= g_attrPaths.size()) continue;
        AttrFileAgg& a = agg[r->pathId];
        a.pathId = r->pathId;
        a.rd += r->rdBytes; a.wr += r->wrBytes;
        a.rdOps += r->rdOps; a.wrOps += r->wrOps;
        if (r->endSec > a.lastSec) a.lastSec = r->endSec;
    }
    out.reserve(agg.size());
    for (auto& kv : agg) {
        AttrFileAgg a = std::move(kv.second);
        if (a.pathId < g_attrPaths.size()) a.path = g_attrPaths[a.pathId];
        out.push_back(std::move(a));
    }
}

/* ---- 仅退出时落盘 / 启动时恢复（紧凑二进制，魔数 + 版本 + 上限校验） ---- */
/* 数据目录与宿主同口径：可执行目录可写 = exe/plugins/<id>/data；只读安装目录 =
   <可写数据根>/data/plugins/<id>/data（可写数据根 = 宿主 PickDataRoot 的 AppLocalDataLocation） */
static QString DaPluginDataDir(void)
{
    static const QString dir = []() -> QString {
        const QString exeDir = QCoreApplication::applicationDirPath();
        const QString probePath = exeDir + QStringLiteral("/.xjs_da_probe_%1")
                                               .arg(QCoreApplication::applicationPid());
        bool writable = false;
        QFile probe(probePath);
        if (probe.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            probe.close();
            probe.remove();
            writable = true;
        }
        if (writable) return exeDir + QStringLiteral("/plugins/disk-activity/data");
        QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (root.isEmpty())
            root = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                 + QStringLiteral("/SnailQuickSearch");
        return root + QStringLiteral("/data/plugins/disk-activity/data");
    }();
    return dir;
}
static QString LedgerFilePath(void)
{
    return DaPluginDataDir() + QStringLiteral("/activity_ledger.dat");
}
static bool SaveLedger(void)
{
    const std::vector<std::string> ignList = AlertIgnoredUtf8List();
    QByteArray out;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        const AttrLedgerStats st = AttrStatsLocked();
        if (st.recs == 0 && g_attrSavedAt == 0 && ignList.empty()) return false;
        struct RecRef { uint32_t slot; uint32_t start; uint32_t end; };
        std::vector<RecRef> live;
        live.reserve(st.recs);
        for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
            const AttrRec* r = AttrRecAt(s);
            if (r && r->state != 0) live.push_back({ s, r->startSec, r->endSec });
        }
        std::sort(live.begin(), live.end(), [](const RecRef& a, const RecRef& b) {
            if (a.start != b.start) return a.start < b.start;
            if (a.end != b.end) return a.end < b.end;
            return a.slot < b.slot;
        });
        std::vector<uint32_t> livePaths;
        for (uint32_t p = 0; p < (uint32_t)g_attrPaths.size(); ++p)
            if (p < g_attrPathRefs.size() && g_attrPathRefs[p] > 0) livePaths.push_back(p);
        std::vector<uint32_t> liveProgs;
        for (uint32_t p = 0; p < (uint32_t)g_attrProgs.size(); ++p)
            if (p < g_attrProgRefs.size() && g_attrProgRefs[p] > 0) liveProgs.push_back(p);

        auto putU32 = [&out](uint32_t v) { char b[4] = { (char)(v & 0xFF), (char)((v >> 8) & 0xFF), (char)((v >> 16) & 0xFF), (char)((v >> 24) & 0xFF) }; out.append(b, 4); };
        auto putU64 = [&out](uint64_t v) { for (int i = 0; i < 8; ++i) out.append((char)((v >> (i * 8)) & 0xFF)); };
        out.reserve(32 + liveProgs.size() * 8 + (int)g_attrProgBytes + livePaths.size() * 8 + (int)g_attrPathBytes + (int)live.size() * 64);
        out.append("XJDA", 4);
        putU32(2);
        putU32((uint32_t)livePaths.size());
        putU32((uint32_t)live.size());
        putU64((uint64_t)QDateTime::currentSecsSinceEpoch());
        putU32((uint32_t)liveProgs.size());
        for (uint32_t p : liveProgs) {
            putU32(p);
            putU32((uint32_t)g_attrProgs[p].size());
            out.append(g_attrProgs[p].data(), (int)g_attrProgs[p].size());
        }
        for (uint32_t p : livePaths) {
            putU32(p);
            putU32((uint32_t)g_attrPaths[p].size());
            out.append(g_attrPaths[p].data(), (int)g_attrPaths[p].size());
        }
        for (const RecRef& rr : live) {
            const AttrRec* r = AttrRecAt(rr.slot);
            putU32(r->progId); putU32(r->pathId);
            putU64(r->rdBytes); putU64(r->wrBytes);
            putU32(r->rdOps); putU32(r->wrOps);
            putU32(r->startSec); putU32(r->endSec);
            out.append(r->proc, 20);
        }
        /* 尾部扩展（旧版加载器会忽略）：异常提醒忽略列表（小写程序名 UTF-8，上限 256） */
        putU32((uint32_t)ignList.size());
        for (const std::string& s : ignList) {
            putU32((uint32_t)s.size());
            out.append(s.data(), (int)s.size());
        }
    }
    const QString path = LedgerFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    if (f.write(out) != out.size()) { f.cancelWriting(); return false; }
    return f.commit();
}
static void LoadLedger(void)
{
    QFile f(LedgerFilePath());
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return;
    if (f.size() <= 0 || f.size() > 32 * 1024 * 1024) return;
    const QByteArray ba = f.readAll();
    f.close();
    const uint8_t* d = reinterpret_cast<const uint8_t*>(ba.constData());
    const size_t n = (size_t)ba.size();
    size_t off = 0;
    auto getU32 = [&](uint32_t& v) -> bool {
        if (off + 4 > n) return false;
        v = (uint32_t)d[off] | ((uint32_t)d[off + 1] << 8) | ((uint32_t)d[off + 2] << 16) | ((uint32_t)d[off + 3] << 24);
        off += 4; return true;
    };
    auto getU64 = [&](uint64_t& v) -> bool {
        if (off + 8 > n) return false;
        v = 0; for (int i = 0; i < 8; ++i) v |= ((uint64_t)d[off + i]) << (i * 8);
        off += 8; return true;
    };
    if (n < 28 || memcmp(d, "XJDA", 4) != 0) return;
    off = 4;
    uint32_t ver = 0, pathCount = 0, recCount = 0; uint64_t savedAt = 0;
    if (!getU32(ver) || !getU32(pathCount) || !getU32(recCount) || !getU64(savedAt)) return;
    if ((ver != 1 && ver != 2) || pathCount > kAttrMaxPaths || recCount > kAttrMaxRecs) return;
    std::lock_guard<std::mutex> lk(g_mu);
    AttrResetLocked();
    AttrEnsureTablesLocked();
    std::vector<uint32_t> progIdMap(kAttrMaxProgs, kAttrTomb);
    if (ver == 2) {
        uint32_t progCount = 0;
        if (!getU32(progCount) || progCount > kAttrMaxProgs) { AttrResetLocked(); return; }
        for (uint32_t k = 0; k < progCount; ++k) {
            uint32_t oldId = 0, len = 0;
            if (!getU32(oldId) || !getU32(len) || oldId >= kAttrMaxProgs || len == 0 || len > 32767 || off + len > n) {
                AttrResetLocked(); return;
            }
            std::string s(reinterpret_cast<const char*>(d + off), len);
            off += len;
            uint32_t nid = kAttrTomb;
            if (!AttrProgCreateLocked(s, &nid)) { AttrResetLocked(); return; }
            progIdMap[oldId] = nid;
        }
    }
    std::vector<uint32_t> idMap(kAttrMaxPaths, kAttrTomb);
    for (uint32_t k = 0; k < pathCount; ++k) {
        uint32_t oldId = 0, len = 0;
        if (!getU32(oldId) || !getU32(len) || oldId >= kAttrMaxPaths || len == 0 || len > 32767 || off + len > n) {
            AttrResetLocked(); return;
        }
        std::string s(reinterpret_cast<const char*>(d + off), len);
        off += len;
        uint32_t nid = kAttrTomb;
        if (!AttrPathCreateLocked(s, &nid)) { AttrResetLocked(); return; }
        idMap[oldId] = nid;
    }
    /* v1 账本按 PID 记录：加载时为每个 PID 合成 "pid:<n>" 回退映像槽位，旧数据照常可查 */
    std::unordered_map<uint32_t, uint32_t> v1Progs;
    for (uint32_t k = 0; k < recCount; ++k) {
        uint32_t groupKey = 0, pathId = 0, rdOps = 0, wrOps = 0, startSec = 0, endSec = 0;
        uint64_t rd = 0, wr = 0;
        if (!getU32(groupKey) || !getU32(pathId) || !getU64(rd) || !getU64(wr) ||
            !getU32(rdOps) || !getU32(wrOps) || !getU32(startSec) || !getU32(endSec) || off + 20 > n) {
            AttrResetLocked(); return;
        }
        if (pathId >= kAttrMaxPaths || idMap[pathId] == kAttrTomb) { AttrResetLocked(); return; }
        uint32_t nid = kAttrTomb;
        if (ver == 2) {
            if (groupKey >= kAttrMaxProgs || progIdMap[groupKey] == kAttrTomb) { AttrResetLocked(); return; }
            nid = progIdMap[groupKey];
        } else {
            auto vit = v1Progs.find(groupKey);
            if (vit != v1Progs.end()) {
                nid = vit->second;
            } else {
                const std::string s = "pid:" + std::to_string(groupKey);
                if (!AttrProgCreateLocked(s, &nid)) { AttrResetLocked(); return; }
                v1Progs[groupKey] = nid;
            }
        }
        AttrRec* r = nullptr;
        if (g_attrNextSlot < kAttrMaxRecs) {
            const uint32_t slot = g_attrNextSlot++;
            AttrEnsureBlockForSlotLocked(slot);
            r = AttrRecAt(slot);
            memset(r, 0, sizeof(*r));
            r->state = 2;
            r->progId = nid; r->pathId = idMap[pathId];
            r->rdBytes = rd; r->wrBytes = wr; r->rdOps = rdOps; r->wrOps = wrOps;
            r->startSec = startSec; r->endSec = endSec;
            memcpy(r->proc, d + off, 20);
            ++g_attrPathRefs[r->pathId];
            ++g_attrProgRefs[r->progId];
            g_attrOrder[(g_attrOrderHead + g_attrOrderCount) % kAttrMaxRecs] = slot;
            ++g_attrOrderCount;
        }
        off += 20;
    }
    /* 可选尾部：异常提醒忽略列表（旧账本没有这段，忽略即可） */
    if (off + 4 <= n) {
        uint32_t ignCount = 0;
        if (getU32(ignCount) && ignCount <= 256) {
            std::vector<QString> ign;
            bool okAll = true;
            for (uint32_t k = 0; k < ignCount; ++k) {
                uint32_t len = 0;
                if (!getU32(len) || len == 0 || len > 255 || off + len > n) { okAll = false; break; }
                const QString key = QString::fromUtf8(reinterpret_cast<const char*>(d + off), (int)len).trimmed().toLower();
                off += len;
                if (!key.isEmpty()) ign.push_back(key);
            }
            if (okAll) {
                std::lock_guard<std::mutex> ilk(g_alertIgnoreMu);
                g_alertIgnored.clear();
                for (const QString& k : ign) g_alertIgnored.insert(k);
            }
        }
    }
    g_attrSavedAt = savedAt;
}

/* 事件处理入口：调用方已持 g_mu；pathId = kLivePathNone 表示未解析路径（只记进程/全局） */
static void AddIoLocked(uint32_t pid, bool isWrite, uint64_t bytes, uint32_t pathId,
                        uint64_t sec, uint64_t fq)
{
    g_sysFine.Add(fq, bytes, isWrite);
    g_sysMin.Add(sec / 60, bytes, isWrite);
    const uint32_t progId = ProgOfPidLocked(pid, sec);
    auto pit = g_progs.find(progId);
    if (pit != g_progs.end()) pit->second.ring.Add(sec, bytes, isWrite);   /* 按映像身份累计，PID 复用不再串账 */
    if (pathId == kLivePathNone) return;
    const LivePathSlot* slot = LivePathSlotOfLocked(pathId);
    if (!slot) return;
    const int di = (int)slot->drive;
    const bool isSelf = (slot->flags & 1u) != 0;
    const uint32_t dirId = slot->parentId;
    if (di >= 0 && di < 26) g_volRing[di].Add(sec, bytes, isWrite);
    if (isSelf) return;                              /* 插件自身目录不计入目录/文件榜 */
    if (dirId != kLivePathNone) {
        const LivePathSlot* dslot = LivePathSlotOfLocked(dirId);
        if (dslot) AnomPushLocked(progId, pid, isWrite ? AE_WRITE : AE_READ, dslot->keyHash, sec);
    }
    AttrOnIoLocked(progId, LivePathU8Locked(pathId), isWrite, bytes, sec); /* 关联账本: 谁读写过谁（按映像身份聚合） */
    if (dirId != kLivePathNone && LivePathSlotOfLocked(dirId)) {
        DirStat& ds = DirOf(dirId, sec);
        ds.ring.Add(sec, bytes, isWrite);
        DpOf(dirId, progId, sec).ring.Add(sec, bytes, isWrite);   /* 目录×进程映像: 读写都收 */
    }
    FileOf(pathId, sec).ring.Add(sec, bytes, isWrite);   /* 文件榜读写都收（v1.4.0: 读过的文件也可点开查来源） */
}

/* ==================== ETW（Microsoft-Windows-Kernel-File） ==================== */
static const GUID kKernelFileGuid = {
    0xedd08927, 0x9cc4, 0x4e65, { 0xb9, 0x70, 0xc2, 0x56, 0x0f, 0xb5, 0xc2, 0x89 }
};
/* 同一 ETW 会话里附带启用进程提供程序（只开 Process 关键字 0x10，级别 Informational）：
   只收 ProcessStart(1) / ProcessRundown(15) 的 ProcessID + ImageName，用于保证短命进程也有文件名，
   不碰线程/镜像加载等高频事件。 */
static const GUID kKernelProcessGuid = {
    0x22fb2cd6, 0x0e7b, 0x422b, { 0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16 }
};
static constexpr uint64_t kProcKeywordProcess = 0x10;
enum EvKind { EV_IGNORE = 0, EV_CREATE, EV_CLOSE, EV_READ, EV_WRITE, EV_RENAME, EV_DELETE };
struct EvSchema { int kind = EV_IGNORE; std::wstring byteProp; bool isNewFile = false; };

static std::unordered_map<uint32_t, EvSchema> g_schema;   /* 仅 ETW 线程访问 */
static std::thread g_etwThread;
static TRACEHANDLE g_session = 0;
static TRACEHANDLE g_trace = INVALID_PROCESSTRACE_HANDLE;
static std::atomic<int> g_etwState{ 0 };   /* 0 未启动 1 运行 2 无管理员权限 3 失败 */
static std::wstring g_etwErr;
static const wchar_t* kSessionName = L"XjsDiskActivity";

static bool TdhU64(PEVENT_RECORD rec, LPCWSTR name, uint64_t* out)
{
    PROPERTY_DATA_DESCRIPTOR pd{};
    pd.PropertyName = (ULONGLONG)(uintptr_t)name;
    uint64_t v = 0;
    const ULONG rc = TdhGetProperty(rec, 0, nullptr, 1, &pd, sizeof(v), (PBYTE)&v);
    if (rc != ERROR_SUCCESS) return false;
    *out = v;
    return true;
}
static bool TdhStr(PEVENT_RECORD rec, LPCWSTR name, std::wstring* out)
{
    PROPERTY_DATA_DESCRIPTOR pd{};
    pd.PropertyName = (ULONGLONG)(uintptr_t)name;
    wchar_t buf[1100] = {};
    const ULONG rc = TdhGetProperty(rec, 0, nullptr, 1, &pd,
                                    (ULONG)((sizeof(buf) - sizeof(wchar_t))), (PBYTE)buf);
    if (rc != ERROR_SUCCESS) return false;
    buf[1099] = 0;
    out->assign(buf);
    return !out->empty();
}
static EvSchema BuildSchema(PEVENT_RECORD rec)
{
    EvSchema s;
    ULONG sz = 0;
    TdhGetEventInformation(rec, 0, nullptr, nullptr, &sz);
    if (sz == 0 || sz > 64 * 1024) return s;
    std::vector<BYTE> buf(sz);
    auto* info = (TRACE_EVENT_INFO*)buf.data();
    if (TdhGetEventInformation(rec, 0, nullptr, info, &sz) != ERROR_SUCCESS) return s;

    auto offStr = [&](ULONG off) -> std::wstring {
        if (!off) return L"";
        return std::wstring((const wchar_t*)((const BYTE*)info + off));
    };
    std::wstring evName = offStr(info->EventNameOffset);
    std::wstring taskName = offStr(info->TaskNameOffset);
    std::wstring nm = evName.empty() ? taskName : evName;
    for (auto& c : nm) c = (wchar_t)towlower(c);

    if (nm.find(L"createnewfile") != std::wstring::npos) {
        s.kind = EV_CREATE;
        s.isNewFile = true;                 /* Win11 26100: 新建文件单独报(EventName 空、TaskName=CreateNewFile) */
    } else if (nm.find(L"namecreate") != std::wstring::npos || nm.find(L"namedelete") != std::wstring::npos) {
        s.kind = EV_IGNORE;            /* 硬链接名创建/删除不重复计数 */
    } else if (nm.find(L"create") != std::wstring::npos) {
        s.kind = EV_CREATE;
    } else if (nm.find(L"close") != std::wstring::npos) {
        s.kind = EV_CLOSE;
    } else if (nm.find(L"rename") != std::wstring::npos) {
        s.kind = EV_RENAME;
    } else if (nm.find(L"delete") != std::wstring::npos) {
        s.kind = EV_DELETE;
    } else if (nm.find(L"read") != std::wstring::npos) {
        s.kind = EV_READ;
    } else if (nm.find(L"write") != std::wstring::npos) {
        s.kind = EV_WRITE;
    } else {
        s.kind = EV_IGNORE;            /* SetEndOfFile/Cleanup/NameCreate/FSCTL 等不单独处理 */
    }
    const ULONG top = info->TopLevelPropertyCount;
    for (ULONG i = 0; i < top; ++i) {
        const EVENT_PROPERTY_INFO& p = info->EventPropertyInfoArray[i];
        if (!p.NameOffset) continue;
        const wchar_t* pn = (const wchar_t*)((const BYTE*)info + p.NameOffset);
        if (_wcsicmp(pn, L"ByteCount") == 0) s.byteProp = pn;                         /* 保留真实大小写: TdhGetProperty 按名精确匹配 */
        else if (_wcsicmp(pn, L"IoSize") == 0 && s.byteProp.empty()) s.byteProp = pn;
    }
    return s;
}

static VOID WINAPI EtwCallback(PEVENT_RECORD rec)
{
    if (!rec) return;
    if (!DaRecordingNow()) return;      /* 配置「后台记录」关闭且无主窗/预览时暂停采集 */
    if (memcmp(&rec->EventHeader.ProviderId, &kKernelProcessGuid, sizeof(GUID)) == 0) {
        const USHORT eid = rec->EventHeader.EventDescriptor.Id;
        if (eid != 1 && eid != 15) return;   /* ProcessStart / ProcessRundown */
        uint64_t pw = 0;
        const uint32_t ppid = TdhU64(rec, L"ProcessID", &pw) && pw != 0
                                  ? (uint32_t)pw : (uint32_t)rec->EventHeader.ProcessId;
        if (ppid == 0) return;
        std::wstring rawImg;
        if (!TdhStr(rec, L"ImageName", &rawImg)) return;
        std::wstring full = NormalizeNtPath(rawImg);
        const size_t ks = full.rfind(L'\\');
        const std::wstring base = (ks == std::wstring::npos) ? full : full.substr(ks + 1);
        if (base.empty()) return;
        std::lock_guard<std::mutex> lk(g_mu);
        ProcRegisterKnownLocked(ppid, base, full);
        /* 进程身份按映像完整路径归属：PID 被复用时只是把该 PID 改绑到新映像的 progId，
           同映像重启/多实例共用同一身份与读数环，不同映像各归各、绝不串账。 */
        if (!full.empty() && full.find(L':') != std::wstring::npos) {
            const uint64_t sec = NowSecFromSystem();
            ProgBindOrUpgradeLocked(ppid, full, base, sec);
        }
        return;
    }
    if (memcmp(&rec->EventHeader.ProviderId, &kKernelFileGuid, sizeof(GUID)) != 0) return;
    const uint32_t key = ((uint32_t)rec->EventHeader.EventDescriptor.Version << 16)
                         | (uint32_t)rec->EventHeader.EventDescriptor.Id;
    auto it = g_schema.find(key);
    if (it == g_schema.end()) it = g_schema.emplace(key, BuildSchema(rec)).first;
    const EvSchema& sc = it->second;

    uint64_t ft = (uint64_t)rec->EventHeader.TimeStamp.QuadPart;
    const uint64_t sec = (ft > kEpochDiff) ? ((ft - kEpochDiff) / 10000000ULL) : NowSecFromSystem();
    const uint64_t fq = (ft > kEpochDiff) ? ((ft - kEpochDiff) / (kFineMs * 10000ULL)) : NowFineBucket();
    if (sc.kind == EV_IGNORE) return;
    const uint32_t pid = rec->EventHeader.ProcessId;

    switch (sc.kind) {
    case EV_CREATE: {
        uint64_t fo = 0;
        if (!TdhU64(rec, L"FileObject", &fo) || fo == 0) return;
        std::wstring fn;
        if (!TdhStr(rec, L"FileName", &fn)) return;
        std::wstring p = NormalizeNtPath(fn);
        if (p.empty()) return;
        uint64_t disp = 0;
        const bool hasDisp = TdhU64(rec, L"CreateDisposition", &disp);
        std::lock_guard<std::mutex> lk(g_mu);
        FoReleaseOneLocked(fo);
        FoEnsureRoomLocked(sec, 1);
        const uint32_t pathId = LivePathAcquire(p, true);
        if (pathId == kLivePathNone) return;
        uint64_t createOpts = 0, fileAttr = 0;
        const bool isDirPath = (TdhU64(rec, L"CreateOptions", &createOpts) && (createOpts & 1ULL) != 0) ||
                               (TdhU64(rec, L"FileAttributes", &fileAttr) && (fileAttr & 0x10ULL) != 0);
        if (isDirPath && pathId < g_livePaths.size()) g_livePaths[pathId].flags |= 4u;
        g_fo[fo] = FoSlot{ pathId, sec };
        if (sc.isNewFile || (hasDisp && disp == 2)) {   /* 新建文件 */
            const LivePathSlot* slot = LivePathSlotOfLocked(pathId);
            if (slot && (slot->flags & 1u) == 0 && slot->parentId != kLivePathNone &&
                LivePathSlotOfLocked(slot->parentId)) {
                const uint32_t dirId = slot->parentId;
                DirStat& dst = DirOf(dirId, sec);
                dst.created++; dst.crRing.Add(sec);
            }
        }
        return;
    }
    case EV_CLOSE: {
        uint64_t fo = 0;
        if (!TdhU64(rec, L"FileObject", &fo) || fo == 0) return;
        std::lock_guard<std::mutex> lk(g_mu);
        FoReleaseOneLocked(fo);
        return;
    }
    case EV_READ:
    case EV_WRITE: {
        if (sc.byteProp.empty()) return;
        uint64_t fo = 0;
        if (!TdhU64(rec, L"FileObject", &fo) || fo == 0) return;
        uint64_t bytes = 0;
        if (!TdhU64(rec, sc.byteProp.c_str(), &bytes) || bytes == 0) return;
        std::lock_guard<std::mutex> lk(g_mu);
        auto fit = g_fo.find(fo);
        uint32_t pathId = kLivePathNone;
        if (fit != g_fo.end()) {
            fit->second.lastSec = sec;
            pathId = fit->second.pathId;
        }
        AddIoLocked(pid, sc.kind == EV_WRITE, bytes, pathId, sec, fq);
        return;
    }
    case EV_RENAME: {
        /* Win11 26100 的 Rename 事件不带 FileName（新名在 ExtraInformation 里, 非路径串）:
           用 FileObject → 路径编号映射里改名前的路径定位所属目录；有 FileName 时优先用并更新映射。 */
        uint64_t fo = 0;
        TdhU64(rec, L"FileObject", &fo);
        std::wstring fn;
        std::wstring p;
        if (TdhStr(rec, L"FileName", &fn)) p = NormalizeNtPath(fn);
        std::lock_guard<std::mutex> lk(g_mu);
        uint32_t pathId = kLivePathNone;
        bool tempRef = false;                  /* 无 FileObject 时临时持有一个路径引用，末尾归还 */
        if (!p.empty()) {
            if (fo && g_fo.find(fo) == g_fo.end()) FoEnsureRoomLocked(sec, 1);
            const uint32_t nid = LivePathAcquire(p, true);
            if (nid == kLivePathNone) return;
            pathId = nid;
            if (fo) {
                auto fit = g_fo.find(fo);
                if (fit != g_fo.end()) { LivePathRelease(fit->second.pathId); fit->second = FoSlot{ nid, sec }; }
                else g_fo[fo] = FoSlot{ nid, sec };
            } else {
                tempRef = true;
            }
        } else if (fo) {
            auto fit = g_fo.find(fo);
            if (fit == g_fo.end()) return;
            pathId = fit->second.pathId;
            fit->second.lastSec = sec;
            LivePathEnsureParentLocked(pathId);
        } else {
            return;
        }
        /* 一次改名在本机实测会连发多条 Rename 事件（FileObject 可能相同、也可能为空/不同）:
           按「改名后的路径哈希」2 秒内只计 1 次，避免重复事件把改名目录数和次数放大 */
        bool countRen = true;
        if (const LivePathSlot* rslot = LivePathSlotOfLocked(pathId)) {
            const uint64_t renKey = rslot->keyHash ? rslot->keyHash : (uint64_t)pathId;
            auto rit = g_renSeen.find(renKey);
            if (rit != g_renSeen.end() && sec <= rit->second + 2 && sec + 2 >= rit->second) countRen = false;
            if (g_renSeen.size() >= 4096) g_renSeen.clear();
            g_renSeen[renKey] = sec;
        }
        if (countRen) {
            const LivePathSlot* slot = LivePathSlotOfLocked(pathId);
            if (slot && (slot->flags & 1u) == 0 && (slot->flags & 4u) == 0 && slot->parentId != kLivePathNone &&
                LivePathSlotOfLocked(slot->parentId)) {
                const uint32_t dirId = slot->parentId;
                DirStat& dst = DirOf(dirId, sec);
                dst.renamed++; dst.renRing.Add(sec);
                if (const LivePathSlot* dslot = LivePathSlotOfLocked(dirId))
                    AnomPushLocked(ProgOfPidLocked(pid, sec), pid, AE_RENAME, dslot->keyHash, sec);
            }
        }
        if (tempRef) LivePathRelease(pathId);
        return;
    }
    case EV_DELETE: {
        uint64_t fo = 0;
        TdhU64(rec, L"FileObject", &fo);
        std::wstring fn;
        std::wstring p;
        if (TdhStr(rec, L"FileName", &fn)) p = NormalizeNtPath(fn);
        std::lock_guard<std::mutex> lk(g_mu);
        auto fit = (fo != 0) ? g_fo.find(fo) : g_fo.end();
        uint32_t pathId = kLivePathNone;
        bool tempRef = false;
        if (fit != g_fo.end()) {
            fit->second.lastSec = sec;
            pathId = fit->second.pathId;
        } else if (!p.empty()) {
            pathId = LivePathAcquire(p, true);
            if (pathId == kLivePathNone) return;
            tempRef = true;
        } else {
            return;
        }
        const LivePathSlot* slot = LivePathSlotOfLocked(pathId);
        if (slot && (slot->flags & 1u) == 0 && (slot->flags & 4u) == 0 && slot->parentId != kLivePathNone &&
            LivePathSlotOfLocked(slot->parentId)) {
            const uint32_t dirId = slot->parentId;
            DirStat& dst = DirOf(dirId, sec);
            dst.deleted++; dst.delRing.Add(sec);
            if (const LivePathSlot* dslot = LivePathSlotOfLocked(dirId))
                AnomPushLocked(ProgOfPidLocked(pid, sec), pid, AE_DELETE, dslot->keyHash, sec);
        }
        if (tempRef) {
            LivePathRelease(pathId);
        } else if (fit != g_fo.end()) {
            LivePathRelease(fit->second.pathId);
            g_fo.erase(fit);
        }
        return;
    }
    default:
        return;
    }
}

static ULONG_PTR MakePropsBuf(std::vector<BYTE>& buf, ULONG mode)
{
    const size_t nameBytes = (wcslen(kSessionName) + 1) * sizeof(wchar_t);
    const size_t size = sizeof(EVENT_TRACE_PROPERTIES) + nameBytes;
    buf.assign(size, 0);
    auto* p = (EVENT_TRACE_PROPERTIES*)buf.data();
    p->Wnode.BufferSize = (ULONG)size;
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 2;           /* 系统时间(100ns FILETIME) → EventHeader.TimeStamp */
    p->LogFileMode = mode;
    p->FlushTimer = 1;
    p->BufferSize = 64;
    p->MinimumBuffers = 8;
    p->MaximumBuffers = 64;
    p->LoggerNameOffset = (ULONG)sizeof(EVENT_TRACE_PROPERTIES);
    return (ULONG_PTR)p;
}
static void StopSessionControl(void)
{
    std::vector<BYTE> buf;
    MakePropsBuf(buf, 0);
    ControlTraceW(0, kSessionName, (EVENT_TRACE_PROPERTIES*)buf.data(), EVENT_TRACE_CONTROL_STOP);
}
static void EtwThreadMain(void)
{
    BuildDevMap();
    std::vector<BYTE> props;
    MakePropsBuf(props, EVENT_TRACE_REAL_TIME_MODE);
    auto* p = (EVENT_TRACE_PROPERTIES*)props.data();
    ULONG rc = StartTraceW(&g_session, kSessionName, p);
    if (rc == ERROR_ALREADY_EXISTS) {      /* 上次异常退出残留的同名会话: 停掉再开 */
        StopSessionControl();
        MakePropsBuf(props, EVENT_TRACE_REAL_TIME_MODE);
        rc = StartTraceW(&g_session, kSessionName, (EVENT_TRACE_PROPERTIES*)props.data());
    }
    if (rc != ERROR_SUCCESS) {
        g_etwState = (rc == ERROR_ACCESS_DENIED) ? 2 : 3;
        g_etwErr = (rc == ERROR_ACCESS_DENIED) ? L"需要管理员权限" : (L"StartTrace 失败 (" + std::to_wstring(rc) + L")");
        g_session = 0;
        return;
    }
    rc = EnableTraceEx2(g_session, &kKernelFileGuid, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                        TRACE_LEVEL_VERBOSE, 0, 0, 0, nullptr);
    if (rc != ERROR_SUCCESS) {
        g_etwState = 3;
        g_etwErr = L"EnableTraceEx2 失败 (" + std::to_wstring(rc) + L")";
        StopSessionControl();
        g_session = 0;
        return;
    }
    /* 进程名来源（非致命：失败时仍可回落到 OpenProcess 查询/未知进程） */
    EnableTraceEx2(g_session, &kKernelProcessGuid, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                   TRACE_LEVEL_INFORMATION, kProcKeywordProcess, 0, 0, nullptr);
    EVENT_TRACE_LOGFILEW log{};
    log.LoggerName = (LPWSTR)kSessionName;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    log.EventRecordCallback = (PEVENT_RECORD_CALLBACK)EtwCallback;
    g_trace = OpenTraceW(&log);
    if (g_trace == INVALID_PROCESSTRACE_HANDLE) {
        const DWORD e = GetLastError();
        g_etwState = 3;
        g_etwErr = L"OpenTrace 失败 (" + std::to_wstring(e) + L")";
        StopSessionControl();
        g_session = 0;
        return;
    }
    g_etwState = 1;
    ProcessTrace(&g_trace, 1, nullptr, nullptr);   /* 阻塞直到会话停止 */
    CloseTrace(g_trace);
    g_trace = INVALID_PROCESSTRACE_HANDLE;
    StopSessionControl();
    g_session = 0;
}
static void StartEtw(void)
{
    if (g_etwThread.joinable()) return;
    g_etwState = 0;
    g_etwErr.clear();
    g_schema.clear();
    g_etwThread = std::thread(EtwThreadMain);
}
static void StopEtw(void)
{
    StopSessionControl();
    if (g_etwThread.joinable()) g_etwThread.join();
    g_session = 0;
}

/* ==================== 主题与格式化 ==================== */
static QColor MixCol(const QColor& a, const QColor& b, qreal t)
{
    t = std::clamp(t, 0.0, 1.0);
    return QColor(qRound(a.red() * (1.0 - t) + b.red() * t),
                  qRound(a.green() * (1.0 - t) + b.green() * t),
                  qRound(a.blue() * (1.0 - t) + b.blue() * t));
}
static double LinChannel(int v)
{
    const double s = v / 255.0;
    return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
}
static double ContrastRatio(const QColor& a, const QColor& b)
{
    const double la = 0.2126 * LinChannel(a.red()) + 0.7152 * LinChannel(a.green()) + 0.0722 * LinChannel(a.blue());
    const double lb = 0.2126 * LinChannel(b.red()) + 0.7152 * LinChannel(b.green()) + 0.0722 * LinChannel(b.blue());
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}
static int LumaOf(const QColor& c)
{
    return (c.red() * 299 + c.green() * 587 + c.blue() * 114) / 1000;
}
static bool HexColor(const QString& s, QColor* out)
{
    if (s.size() == 7 && s[0] == QLatin1Char('#')) {
        const QColor c(s);
        if (c.isValid()) { *out = c; return true; }
    }
    return false;
}
/* 七色来自宿主皮肤；其余（悬停/嵌底/浮层/强调淡底/高对比前景/读写与告警语义色）
   全部由七色按明暗推导，保证浅色皮肤下也有清晰悬停与可读对比度，深色皮肤保持原有观感。 */
struct Theme {
    QColor bg1, bg2, panel, text, dim, accent, line;
    QColor hover, inset, tooltip, accentSoft, onAccent;
    QColor read, write, good, warn, bad;
    bool dark = true;
    void Reset();
    void Derive();
};
void Theme::Reset()
{
    bg1 = QColor(14, 17, 23);
    bg2 = QColor(10, 12, 16);
    panel = QColor(22, 27, 37);
    text = QColor(232, 236, 244);
    dim = QColor(138, 147, 168);
    accent = QColor(78, 161, 255);
    line = QColor(48, 55, 70);
}
void Theme::Derive()
{
    dark = LumaOf(panel) < 128;
    hover = MixCol(panel, text, 0.11);                 /* 白底不会再被 +16 饱和成纯白 */
    inset = MixCol(panel, bg1, dark ? 0.45 : 0.80);   /* 浅色皮肤也保留一档可辨的内嵌底 */
    tooltip = MixCol(panel, text, dark ? 0.06 : 0.02);
    accentSoft = MixCol(panel, accent, dark ? 0.18 : 0.13);
    const QColor ink(16, 18, 22), frost(255, 255, 255);
    onAccent = ContrastRatio(accent, ink) >= ContrastRatio(accent, frost) ? ink : frost;
    if (dark) {
        read = QColor(255, 186, 66);
        write = QColor(214, 122, 30);
        good = QColor(52, 211, 153);
        warn = QColor(251, 191, 36);
        bad = QColor(248, 113, 113);
    } else {
        read = QColor(161, 98, 7);
        write = QColor(194, 65, 12);
        good = QColor(4, 120, 87);
        warn = QColor(180, 83, 9);
        bad = QColor(185, 28, 28);
    }
}
static Theme g_th;

static void ApplySkin(void)
{
    g_th.Reset();
    if (!g_host) { g_th.Derive(); return; }
    char buf[2048] = {};
    int n = XJS_PLUGIN_ERR_FAIL;
    const bool hasOf = g_host->size >= offsetof(XjsPluginHost, GetSkinJsonOf) + sizeof(g_host->GetSkinJsonOf)
                       && g_host->GetSkinJsonOf;
    if (hasOf) n = g_host->GetSkinJsonOf(g_ctx, 0, buf, sizeof(buf) - 1);
    else if (g_host->GetSkinJson) n = g_host->GetSkinJson(g_ctx, buf, sizeof(buf) - 1);
    if (n > 0) {
        const QByteArray jb(buf, std::min(n, (int)sizeof(buf)));
        const QJsonDocument doc = QJsonDocument::fromJson(jb);
        if (doc.isObject()) {
            const QJsonObject o = doc.object();
            auto take = [&](const char* k, QColor* c) {
                const QJsonValue v = o.value(QString::fromLatin1(k));
                if (v.isString()) { QColor t; if (HexColor(v.toString(), &t)) *c = t; }
            };
            take("bg1", &g_th.bg1);
            take("bg2", &g_th.bg2);
            take("panel", &g_th.panel);
            take("text", &g_th.text);
            take("dim", &g_th.dim);
            take("accent", &g_th.accent);
            take("line", &g_th.line);
        }
    }
    g_th.Derive();
}
/* 窗口/预览面板共用同一张肤底渐层，浅色与深色皮肤都能和宿主观感接上 */
static void FillSkinBackdrop(QPainter& p, const QRect& r)
{
    QLinearGradient g(r.topLeft(), r.bottomLeft());
    g.setColorAt(0.0, g_th.bg1);
    g.setColorAt(1.0, g_th.bg2);
    p.fillRect(r, g);
}
/* 子控件（曲线叠加层）按顶层窗口整幅渐变的坐标取色，避免局部重绘出现拼接色差 */
static void FillSkinBackdropAligned(QPainter& p, QWidget* w, const QRect& r)
{
    const QWidget* top = w ? w->window() : nullptr;
    if (!w || !top) { FillSkinBackdrop(p, r); return; }
    const QPoint off = w->mapTo(top, QPoint(0, 0));
    QLinearGradient g(QPointF(0.0, -(qreal)off.y()), QPointF(0.0, (qreal)top->height() - off.y()));
    g.setColorAt(0.0, g_th.bg1);
    g.setColorAt(1.0, g_th.bg2);
    p.fillRect(r, g);
}
static QString FmtBytes(uint64_t b)
{
    if (b < 1024) return QString::number(b) + QStringLiteral(" B");
    static const char* u[] = { "KB", "MB", "GB", "TB" };
    double v = (double)b;
    int i = -1;
    do { v /= 1024.0; ++i; } while (v >= 1024.0 && i < 3);
    const int dec = (v >= 100.0) ? 0 : (v >= 10.0 ? 1 : 2);
    return QString::number(v, 'f', dec) + QStringLiteral(" ") + QString::fromLatin1(u[i]);
}
static QString FmtRate(uint64_t bps)
{
    return FmtBytes(bps) + QStringLiteral("/s");
}
static QString CanonPath(QString s)
{
    s.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (s.size() > 2 && s.endsWith(QLatin1Char('\\'))) s.chop(1);
    if (s.size() == 2 && s[1] == QLatin1Char(':')) return s;
    return s;
}
/* ==================== 界面状态与快照 ==================== */
static int g_rangeSec = 60;       /* 60 / 600 / 3600 */
static int g_tab = 0;             /* 0 进程 / 1 目录 / 2 文件 */
static QString g_scope;           /* 空 = 全系统；否则 = 选定目录/驱动器 */
static QString g_scopeEng;        /* 引擎索引状态描述 */
static bool InScope(const QString& p)
{
    if (g_scope.isEmpty()) return true;
    if (p.compare(g_scope, Qt::CaseInsensitive) == 0) return true;
    const QString pre = g_scope + QLatin1Char('\\');
    return p.startsWith(pre, Qt::CaseInsensitive);
}
static std::atomic<uint64_t> g_eventsLost{ 0 };
static uint64_t g_selfRate = 0;   /* 本程序(当前 PID) 最近数秒写速率 B/s */
static uint64_t g_rateRd = 0, g_rateWr = 0;
static uint64_t g_totalWr = 0;
static uint64_t g_nowSnap = 0;
/* 历史时间选区（在曲线图上拖动框选得到；Unix 秒，含端点）。选区生效时榜表按选区统计 */
static bool g_selActive = false;
static int64_t g_selA = 0, g_selB = 0;

struct SnapProc { QString name; uint32_t progId = 0; uint32_t pid = 0; uint64_t rd = 0, wr = 0; bool self = false; };
struct SnapDir  { QString path; uint64_t rd = 0, wr = 0, cr = 0, del = 0, ren = 0; };
struct SnapFile { QString path; uint64_t rd = 0, wr = 0; };

/* 异常提醒快照（Argus 风格：类型标签 + 证据句 + 趋势小图 + 建议 + 忽略） */
enum AlertKind : int {
    AK_HANDLE = 0,          /* 疑似句柄泄漏 */
    AK_READ_DELETE = 1,     /* 跨目录读取后删除 */
    AK_DELETE_DIRS = 2,     /* 跨目录删除 */
    AK_WRITE_DIRS = 3,      /* 跨目录写入过多 */
    AK_RENAME_DIRS = 4,     /* 跨目录批量改名 */
    AK_RANSOM = 5           /* 疑似批量加密/勒索：跨目录写入并伴随批量改名或删除 */
};
struct SnapAlert {
    int kind = AK_HANDLE;
    uint32_t progId = 0;    /* 映像身份（跨 PID 复用稳定） */
    uint32_t pid = 0;       /* 仅显示：最近 PID */
    QString name;           /* 真实进程文件名（用于忽略键与图标） */
    QString tag;            /* 行内短标签，如「句柄泄漏」 */
    QString title;          /* 详情卡片标题 */
    QString desc;           /* 证据描述 */
    QString advice;         /* 建议文案 */
    QString trendLabel;     /* 趋势小图标题 */
    uint64_t count = 0;
    uint64_t growth = 0;
    uint32_t spanSec = 0;
    uint64_t sinceSec = 0;
    bool extreme = false;
    std::vector<uint32_t> trend;   /* 趋势小图点数（最多 24 点） */
};
static std::vector<SnapAlert> g_sAlerts;
static std::unordered_map<uint64_t, uint64_t> g_alertSince;  /* (kind<<32|progId) → 首次发现时间 */

static QString FmtAlertSpan(uint32_t sec)
{
    if (sec < 60) return QStringLiteral("%1 秒").arg(sec);
    if (sec < 3600) {
        const int m = (int)((sec + 30) / 60);
        return QStringLiteral("%1 分钟").arg(std::max(1, m));
    }
    return QStringLiteral("%1 小时").arg(QString::number((double)sec / 3600.0, 'f', sec % 3600 == 0 ? 0 : 1));
}

/* 关联详情页状态：mode 0 = 正常榜单；1 = 文件→哪些进程读写过；2 = 进程映像→读写过哪些文件 */
struct AttrView {
    int mode = 0;
    QString path;
    uint32_t progId = 0;          /* 运行时映像身份（0=仅账本/已退出）；用于匹配当前异常提醒 */
    QString identity;             /* 进程身份：完整 exe 路径；未知映像为回退键 pid:<n> */
    QString proc;                 /* 显示回退名（文件名/快照） */
    QString procLabel;            /* 显示用真实文件名（未知为「未知进程」） */
};
static AttrView g_attrView;
static std::vector<AttrView> g_attrBack;
static int g_detailAlertKind = -1;   /* 从提醒下拉菜单进入详情时记住点的是哪一条，卡片显示对应提醒 */
static std::vector<AttrProcAgg> g_sAttrProcs;
static std::vector<AttrFileAgg> g_sAttrFiles;
static AttrLedgerStats g_attrStats;

static std::vector<SnapProc> g_sProcs;
static std::vector<SnapProc> g_scopeTopProcs;   /* 范围概览固定按默认活跃度取前 6，不随榜单表头排序变化 */
static std::vector<SnapDir> g_sDirs;
static std::vector<SnapFile> g_sFiles;
/* 暂停期间冻结的「截断前全量候选集」：暂停时点表头只在这些全量集内重排，不重查账本/不刷新数值 */
static std::vector<SnapProc> g_frzProcs;
static std::vector<SnapDir> g_frzDirs;
static std::vector<SnapFile> g_frzFiles;
static std::vector<AttrProcAgg> g_frzAttrProcs;
static std::vector<AttrFileAgg> g_frzAttrFiles;
static bool g_frozenValid = false;
static int g_hoverKind = 0, g_hoverIdx = -1;   /* 0 无 1 范围 2 视图 3 返回 4 行 7 详情返回 8 详情行 9 主榜滚动条 10 详情滚动条 11 读取卡片 12 写入卡片 13 暂停 14 拖选 15 主榜单表头 16 详情表头 */
static int g_listScroll[3] = { 0, 0, 0 };      /* 主榜三页签各自的滚动行偏移 */
static int g_attrScroll = 0;                   /* 关联详情页滚动行偏移 */
static int g_scrollDragArea = 0;               /* 0 无 1 主榜 2 详情（拖动滚动条） */
static int g_scrollDragGrab = 0;               /* 按下点距滑块顶部的偏移 */
static std::atomic<bool> g_uiPaused{ false };  /* 暂停界面刷新：ETW 采集与账本照常，只冻结显示/曲线 */
static qint64 g_pauseMs = 0;                   /* 暂停时刻（曲线显示时间冻结） */
static int g_focusMode = 0;                    /* 概况带卡片聚焦: 0 全部 / 1 只看读取 / 2 只看写入 */
static bool g_pointerInList = false;           /* 指针在榜单上: 保持行位置不重排，数值照常刷新 */
static double g_chartHoverLocalX = -1.0;       /* 主窗曲线悬停位置（子控件局部 x） */
static bool g_chartHovering = false;
static bool g_alertMenuOpen = false;           /* 顶部异常提醒下拉菜单 */
static QString g_undoIgnoreName;               /* 最近忽略的程序名（供状态栏撤销） */
static uint64_t g_undoIgnoreUntilMs = 0;

/* ---- 表头点击排序：主窗三页签 / 关联详情两模式 / 预览面板三页签各自记忆排序状态；col=-1 = 原有综合排序 ---- */
struct SortState { int col = -1; bool desc = false; };
enum MainColKey { M_NAME = 0, M_RD = 1, M_WR = 2, M_PCT = 3, M_CR = 4, M_DEL = 5, M_REN = 6 };
enum AttrColKey { AC_NAME = 0, AC_PID = 1, AC_RD = 2, AC_WR = 3, AC_OPS = 4, AC_LAST = 5 };
static SortState g_mainSort[3];
static SortState g_attrSort[2];

static void ToggleSortState(SortState& st, int col, bool numericFirstDesc)
{
    /* 同列连点三态：降序(数值)/升序(名称) → 反向 → 回到默认综合排序；只切列时从首态开始 */
    if (st.col != col) { st.col = col; st.desc = numericFirstDesc; return; }
    if (st.desc == numericFirstDesc) st.desc = !numericFirstDesc;
    else st = SortState();
}
static int CmpU64(uint64_t a, uint64_t b) { return (a > b) - (a < b); }
static int CmpU32(uint32_t a, uint32_t b) { return (a > b) - (a < b); }
static int CmpUtf8Name(const std::string& a, const std::string& b)
{
    /* 无分配 ASCII 大小写不敏感比较：详情列表排序每秒都会跑，避免比较器里反复建 QString */
    const int na = (int)a.size(), nb = (int)b.size();
    const int n = std::min(na, nb);
    for (int i = 0; i < n; ++i) {
        unsigned char ca = (unsigned char)a[(size_t)i], cb = (unsigned char)b[(size_t)i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb) return (int)ca - (int)cb;
    }
    return na - nb;
}

static bool ProcDefaultLess(const SnapProc& a, const SnapProc& b)
{
    const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
    if (ta != tb) return ta > tb;
    if (a.wr != b.wr) return a.wr > b.wr;
    if (a.name != b.name) return a.name < b.name;
    return a.progId < b.progId;
}
static void SortProcList(std::vector<SnapProc>& v, const SortState& st)
{
    std::sort(v.begin(), v.end(), [&st](const SnapProc& a, const SnapProc& b) {
        const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
        if (st.col >= 0) {
            int cmp = 0;
            switch (st.col) {
            case M_NAME: cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive); break;
            case M_RD: cmp = CmpU64(a.rd, b.rd); break;
            case M_WR: case M_PCT: cmp = CmpU64(a.wr, b.wr); break;
            default: break;
            }
            if (cmp != 0) return st.desc ? cmp > 0 : cmp < 0;
            if (st.col == M_NAME) return a.progId < b.progId;   /* 同名映像按身份稳定分组，和预览面板一致 */
            if (ta != tb) return ta > tb;
            const int nc = QString::compare(a.name, b.name, Qt::CaseInsensitive);
            if (nc != 0) return nc < 0;
            return a.progId < b.progId;
        }
        return ProcDefaultLess(a, b);
    });
}
static void SortDirList(std::vector<SnapDir>& v, const SortState& st)
{
    std::sort(v.begin(), v.end(), [&st](const SnapDir& a, const SnapDir& b) {
        const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
        if (st.col >= 0) {
            int cmp = 0;
            switch (st.col) {
            case M_NAME: cmp = QString::compare(a.path, b.path, Qt::CaseInsensitive); break;
            case M_RD: cmp = CmpU64(a.rd, b.rd); break;
            case M_WR: cmp = CmpU64(a.wr, b.wr); break;
            case M_CR: cmp = CmpU64(a.cr, b.cr); break;
            case M_DEL: cmp = CmpU64(a.del, b.del); break;
            case M_REN: cmp = CmpU64(a.ren, b.ren); break;
            default: break;
            }
            if (cmp != 0) return st.desc ? cmp > 0 : cmp < 0;
            if (ta != tb) return ta > tb;
            if (a.wr != b.wr) return a.wr > b.wr;
            return QString::compare(a.path, b.path, Qt::CaseInsensitive) < 0;
        }
        if (ta != tb) return ta > tb;
        if (a.wr != b.wr) return a.wr > b.wr;
        const uint64_t ca = a.cr + a.del + a.ren, cb = b.cr + b.del + b.ren;
        if (ca != cb) return ca > cb;
        return a.path < b.path;
    });
}
static void SortFileList(std::vector<SnapFile>& v, const SortState& st)
{
    std::sort(v.begin(), v.end(), [&st](const SnapFile& a, const SnapFile& b) {
        const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
        if (st.col >= 0) {
            int cmp = 0;
            switch (st.col) {
            case M_NAME: cmp = QString::compare(a.path, b.path, Qt::CaseInsensitive); break;
            case M_RD: cmp = CmpU64(a.rd, b.rd); break;
            case M_WR: cmp = CmpU64(a.wr, b.wr); break;
            default: break;
            }
            if (cmp != 0) return st.desc ? cmp > 0 : cmp < 0;
            if (ta != tb) return ta > tb;
            if (a.wr != b.wr) return a.wr > b.wr;
            return QString::compare(a.path, b.path, Qt::CaseInsensitive) < 0;
        }
        if (ta != tb) return ta > tb;
        if (a.wr != b.wr) return a.wr > b.wr;
        return a.path < b.path;
    });
}
static void SortMainLists(void)
{
    SortProcList(g_sProcs, g_mainSort[0]);
    SortDirList(g_sDirs, g_mainSort[1]);
    SortFileList(g_sFiles, g_mainSort[2]);
}

static void SortAttrProcList(std::vector<AttrProcAgg>& v, const SortState& st)
{
    std::sort(v.begin(), v.end(), [&st](const AttrProcAgg& a, const AttrProcAgg& b) {
        const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
        const uint64_t oa = (uint64_t)a.rdOps + a.wrOps, ob = (uint64_t)b.rdOps + b.wrOps;
        if (st.col >= 0) {
            int cmp = 0;
            switch (st.col) {
            case AC_NAME: cmp = CmpUtf8Name(a.proc, b.proc); break;
            case AC_PID: cmp = CmpU32(a.pid, b.pid); break;
            case AC_RD: cmp = CmpU64(a.rd, b.rd); break;
            case AC_WR: cmp = CmpU64(a.wr, b.wr); break;
            case AC_OPS: cmp = CmpU64(oa, ob); break;
            case AC_LAST: cmp = CmpU64((uint64_t)a.lastSec, (uint64_t)b.lastSec); break;
            default: break;
            }
            if (cmp != 0) return st.desc ? cmp > 0 : cmp < 0;
            if (st.col == AC_NAME) return a.progId < b.progId;   /* 同名映像升/降序都按身份槽位稳定收拢 */
            if (ta != tb) return ta > tb;
            if (oa != ob) return oa > ob;
            if (a.lastSec != b.lastSec) return a.lastSec > b.lastSec;
            return a.progId < b.progId;
        }
        if (ta != tb) return ta > tb;
        if (a.lastSec != b.lastSec) return a.lastSec > b.lastSec;
        return a.progId < b.progId;
    });
}
static void SortAttrFileList(std::vector<AttrFileAgg>& v, const SortState& st)
{
    std::sort(v.begin(), v.end(), [&st](const AttrFileAgg& a, const AttrFileAgg& b) {
        const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
        const uint64_t oa = (uint64_t)a.rdOps + a.wrOps, ob = (uint64_t)b.rdOps + b.wrOps;
        if (st.col >= 0) {
            int cmp = 0;
            switch (st.col) {
            case AC_NAME: cmp = CmpUtf8Name(a.path, b.path); break;
            case AC_RD: cmp = CmpU64(a.rd, b.rd); break;
            case AC_WR: cmp = CmpU64(a.wr, b.wr); break;
            case AC_OPS: cmp = CmpU64(oa, ob); break;
            case AC_LAST: cmp = CmpU64((uint64_t)a.lastSec, (uint64_t)b.lastSec); break;
            default: break;
            }
            if (cmp != 0) return st.desc ? cmp > 0 : cmp < 0;
            if (ta != tb) return ta > tb;
            if (oa != ob) return oa > ob;
            if (a.lastSec != b.lastSec) return a.lastSec > b.lastSec;
            return CmpUtf8Name(a.path, b.path) < 0;
        }
        if (ta != tb) return ta > tb;
        if (a.lastSec != b.lastSec) return a.lastSec > b.lastSec;
        return a.path < b.path;
    });
}
/* 调用方持 g_mu（或与界面同线程独占时直接调） */
static void SortAttrLists(void)
{
    if (g_attrView.mode == 1) {
        SortAttrProcList(g_sAttrProcs, g_attrSort[0]);
        if (g_sAttrProcs.size() > 64) g_sAttrProcs.resize(64);
    } else if (g_attrView.mode == 2) {
        SortAttrFileList(g_sAttrFiles, g_attrSort[1]);
        if (g_sAttrFiles.size() > 64) g_sAttrFiles.resize(64);
    }
}
/* 暂停期间点表头：只用冻结的全量候选集重排 + 截断，账本与当前数值保持暂停时刻不变 */
static void ResortMainFromFrozen(void)
{
    g_sProcs = g_frzProcs; g_sDirs = g_frzDirs; g_sFiles = g_frzFiles;
    SortMainLists();
    if (g_sProcs.size() > 60) g_sProcs.resize(60);
    if (g_sDirs.size() > 60) g_sDirs.resize(60);
    if (g_sFiles.size() > 60) g_sFiles.resize(60);
    g_sAttrProcs.clear(); g_sAttrFiles.clear();   /* 主榜可见时详情列表不展示 */
}
static void ResortAttrFromFrozen(void)
{
    if (g_attrView.mode == 1) { g_sAttrProcs = g_frzAttrProcs; g_sAttrFiles.clear(); }
    else if (g_attrView.mode == 2) { g_sAttrFiles = g_frzAttrFiles; g_sAttrProcs.clear(); }
    SortAttrLists();
}
static void ClearFrozen(void)
{
    /* swap 释放容量：暂停时可能存过上万条全量候选，恢复实时后不能把这块堆内存一直占着 */
    std::vector<SnapProc>().swap(g_frzProcs);
    std::vector<SnapDir>().swap(g_frzDirs);
    std::vector<SnapFile>().swap(g_frzFiles);
    std::vector<AttrProcAgg>().swap(g_frzAttrProcs);
    std::vector<AttrFileAgg>().swap(g_frzAttrFiles);
    g_frozenValid = false;
}

static qint64 ChartNowMs(void)
{
    return g_uiPaused ? g_pauseMs : QDateTime::currentMSecsSinceEpoch();
}

/* 调用方持 g_mu */
static void AttrRecomputeLocked(uint64_t now)
{
    const bool keepOrder = g_pointerInList;
    const std::vector<AttrProcAgg> prevProcs = (keepOrder && g_attrView.mode == 1) ? g_sAttrProcs : std::vector<AttrProcAgg>();
    const std::vector<AttrFileAgg> prevFiles = (keepOrder && g_attrView.mode == 2) ? g_sAttrFiles : std::vector<AttrFileAgg>();
    g_sAttrProcs.clear();
    g_sAttrFiles.clear();
    g_attrStats = AttrStatsLocked();
    if (g_attrView.mode == 0) return;
    const bool useRange = g_selActive;
    const int64_t tA = g_selA, tB = g_selB;
    if (g_attrView.mode == 1) {
        const std::string u8 = WideToUtf8Copy(g_attrView.path.toStdWString());
        AttrQueryByFileLocked(u8, useRange, tA, tB, g_sAttrProcs);
        if (g_uiPaused) { g_frzAttrProcs = g_sAttrProcs; g_frzAttrFiles.clear(); }
    } else if (g_attrView.mode == 2) {
        const uint32_t rt = ProgIdByIdentityWLocked(g_attrView.identity.toStdWString());
        if (rt) {
            const std::wstring dn = ProgDisplayNameLocked(rt, g_attrView.proc.toStdWString());
            if (!dn.empty()) g_attrView.procLabel = QString::fromStdWString(dn);
        }
        AttrQueryByProgLocked(g_attrView.identity.toStdString(), useRange, tA, tB, g_sAttrFiles);
        if (g_uiPaused) { g_frzAttrFiles = g_sAttrFiles; g_frzAttrProcs.clear(); }
    } else if (g_uiPaused) {
        g_frzAttrProcs.clear(); g_frzAttrFiles.clear();
    }
    SortAttrLists();
    /* 指针停在详情列表上时保持行序不跳动，数值继续刷新；移出/点表头后再按新排序重排 */
    if (keepOrder && g_attrView.mode == 1 && !prevProcs.empty() && g_sAttrProcs.size() > 1) {
        std::vector<AttrProcAgg> out;
        out.reserve(g_sAttrProcs.size());
        std::vector<uint8_t> used(g_sAttrProcs.size(), 0);
        for (const auto& p : prevProcs) {
            for (size_t j = 0; j < g_sAttrProcs.size(); ++j) {
                if (!used[j] && g_sAttrProcs[j].progId == p.progId) {
                    out.push_back(g_sAttrProcs[j]); used[j] = 1; break;
                }
            }
        }
        for (size_t j = 0; j < g_sAttrProcs.size(); ++j) if (!used[j]) out.push_back(g_sAttrProcs[j]);
        g_sAttrProcs.swap(out);
    }
    if (keepOrder && g_attrView.mode == 2 && !prevFiles.empty() && g_sAttrFiles.size() > 1) {
        std::vector<AttrFileAgg> out;
        out.reserve(g_sAttrFiles.size());
        std::vector<uint8_t> used(g_sAttrFiles.size(), 0);
        for (const auto& p : prevFiles) {
            for (size_t j = 0; j < g_sAttrFiles.size(); ++j) {
                if (!used[j] && g_sAttrFiles[j].pathId == p.pathId && g_sAttrFiles[j].path == p.path) {
                    out.push_back(g_sAttrFiles[j]); used[j] = 1; break;
                }
            }
        }
        for (size_t j = 0; j < g_sAttrFiles.size(); ++j) if (!used[j]) out.push_back(g_sAttrFiles[j]);
        g_sAttrFiles.swap(out);
    }
    (void)now;
}

static QString AlertTagText(int kind)
{
    switch (kind) {
    case AK_HANDLE: return QStringLiteral("句柄泄漏");
    case AK_READ_DELETE: return QStringLiteral("读取后删除");
    case AK_DELETE_DIRS: return QStringLiteral("跨目录删除");
    case AK_WRITE_DIRS: return QStringLiteral("跨目录写入");
    case AK_RENAME_DIRS: return QStringLiteral("批量改名");
    case AK_RANSOM: return QStringLiteral("疑似勒索");
    default: return QStringLiteral("异常");
    }
}
static QString AlertTitleText(int kind)
{
    switch (kind) {
    case AK_HANDLE: return QStringLiteral("可能存在句柄泄漏");
    case AK_READ_DELETE: return QStringLiteral("疑似跨目录读取后删除");
    case AK_DELETE_DIRS: return QStringLiteral("跨目录删除较多");
    case AK_WRITE_DIRS: return QStringLiteral("跨目录写入过多");
    case AK_RENAME_DIRS: return QStringLiteral("跨目录批量改名");
    case AK_RANSOM: return QStringLiteral("疑似批量加密或勒索行为");
    default: return QStringLiteral("异常行为");
    }
}
static QString AlertAdviceText(int kind)
{
    switch (kind) {
    case AK_HANDLE:
        return QStringLiteral("结束或重新启动该进程即可释放这些句柄；若反复出现，可更新或卸载其所属软件。");
    case AK_READ_DELETE:
        return QStringLiteral("请确认是否为正常的清理、同步或安装行为；若来源不明，建议先暂停该进程并检查文件来源。");
    case AK_DELETE_DIRS:
        return QStringLiteral("请确认该进程是否在执行预期的清理或卸载；若不清楚其来源，建议先暂停并检查。");
    case AK_WRITE_DIRS:
        return QStringLiteral("若是安装、同步或编译工具可忽略；若来源不明，请检查它正在写入的目录。");
    case AK_RENAME_DIRS:
        return QStringLiteral("批量改名常见于整理工具或勒索行为；若来源不明，建议尽快检查文件是否完好。");
    case AK_RANSOM:
        return QStringLiteral("短时间内跨目录大量改写，同时伴随批量改名或删除，符合批量加密/勒索特征；请立即暂停该进程并核实来源，必要时断开网络并检查备份。");
    default: return QString();
    }
}
static QString FmtDirs(uint32_t n)
{
    return (n >= (uint32_t)kAnomMaxDirs) ? QStringLiteral("%1+").arg((int)kAnomMaxDirs) : QString::number(n);
}
static bool QueryProcHandleCount(uint32_t pid, uint32_t* out)
{
    if (!out || pid <= 4) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) h = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD cnt = 0;
    const BOOL ok = GetProcessHandleCount(h, &cnt);
    CloseHandle(h);
    if (!ok) return false;
    *out = (uint32_t)cnt;
    return true;
}
/* 每 10 秒采样一次句柄数（按映像身份汇总当前活跃实例，取句柄数最大者；每映像固定 32 点） */
static void SampleAnomalyHandlesLocked(uint64_t now)
{
    if (!g_anomAlertsOn.load()) return;
    std::unordered_map<uint32_t, std::vector<uint32_t>> byProg;
    for (const auto& kv : g_pidProg) {
        const uint32_t pid = kv.first;
        if (pid <= 4 || pid == g_ownPid) continue;
        auto git = g_progs.find(kv.second.progId);
        if (git == g_progs.end() || git->second.lastSeen + 360 < now) continue;
        byProg[kv.second.progId].push_back(pid);
    }
    /* 已在跟踪但 PID 映射已清理的映像：用其最近 PID 再采一次（查不到即清掉旧句柄证据） */
    for (const auto& kv : g_anomProcs) {
        if (byProg.find(kv.first) != byProg.end()) continue;
        auto git = g_progs.find(kv.first);
        if (git == g_progs.end() || git->second.lastSeen + 360 < now) continue;
        if (git->second.lastPid > 4 && git->second.lastPid != g_ownPid && kv.second.lastSec + 360 >= now)
            byProg[kv.first].push_back(git->second.lastPid);
    }
    for (auto& kv : byProg) {
        const uint32_t progId = kv.first;
        AnomProc* ap = nullptr;
        auto it = g_anomProcs.find(progId);
        if (it != g_anomProcs.end()) ap = &it->second;
        else {
            ap = AnomProcOfSampleLocked(progId);
            if (!ap) continue;
        }
        if (ap->hasHandle && now < (uint64_t)ap->lastHandleSec + kAnomHandleSampleSec) continue;
        uint32_t best = 0;
        bool any = false;
        for (uint32_t pid : kv.second) {
            uint32_t cnt = 0;
            if (QueryProcHandleCount(pid, &cnt)) {
                any = true;
                if (cnt > best) best = cnt;
            }
        }
        if (!any) {
            /* 进程已退出或无权查询: 清掉句柄证据，避免旧告警挂在已结束的进程上 */
            if (ap->hasHandle) {
                ap->hasHandle = false;
                ap->handleCount = 0;
                ap->hsHead = 0;
                ap->hsCount = 0;
            }
            continue;
        }
        ap->hasHandle = true;
        ap->handleCount = best;
        ap->lastHandleSec = (uint32_t)now;
        AnomHandleSample& s = ap->hs[ap->hsHead];
        ap->hsHead = (ap->hsHead + 1) % kAnomHandleCap;
        if (ap->hsCount < kAnomHandleCap) ++ap->hsCount;
        s.sec = (uint32_t)now;
        s.count = best;
        if (ap->lastSec < s.sec) ap->lastSec = s.sec;
    }
}
/* 窗口内某类行为的次数（2 秒桶累加；窗口按桶结束时间对齐，边界多留 2 秒容差） */
static uint32_t AnomWindowOps(const AnomProc& ap, uint64_t now, int kind, uint32_t winSec)
{
    uint32_t sum = 0;
    for (int bi = 0; bi < kAnomBucketN; ++bi) {
        const uint32_t tag = ap.bucketTag[bi];
        if (!tag) continue;
        const uint64_t start = (uint64_t)tag * (uint64_t)kAnomBucketSec;
        if (start > now + 2) continue;
        const uint64_t end = start + (uint64_t)kAnomBucketSec;
        if (now >= end + (uint64_t)winSec + 2) continue;
        sum += ap.bucketOps[bi][kind];
    }
    return sum;
}
/* 窗口内某类行为触达的不同目录数 */
static uint32_t AnomWindowDirs(const AnomProc& ap, uint64_t now, int kind, uint32_t winSec)
{
    uint32_t n = 0;
    const int cnt = (int)ap.dirN[kind];
    for (int i = 0; i < cnt; ++i) {
        const uint32_t s = ap.dirSec[kind][i];
        if (!s) continue;
        if ((uint64_t)s > now + 2) { ++n; continue; }
        if (now - (uint64_t)s <= (uint64_t)winSec + 2) ++n;
    }
    return n;
}
/* 窗口内真正发生批量改名的目录数：Windows 11 的 POSIX 删除常伴随一次内部 Rename 事件，
   与删除活动重叠的目录不计入改名，避免把删除文件误算成批量改名 */
static uint32_t AnomWindowRenameDirs(const AnomProc& ap, uint64_t now, uint32_t winSec)
{
    uint32_t n = 0;
    const int rn = (int)ap.dirN[AE_RENAME];
    const int dn = (int)ap.dirN[AE_DELETE];
    for (int i = 0; i < rn; ++i) {
        const uint32_t s = ap.dirSec[AE_RENAME][i];
        if (!s) continue;
        if ((uint64_t)s > now + 2) { ++n; continue; }
        if (now - (uint64_t)s > (uint64_t)winSec + 2) continue;
        const uint64_t h = ap.dirHash[AE_RENAME][i];
        bool deleteOverlap = false;
        for (int j = 0; j < dn; ++j) {
            if (ap.dirHash[AE_DELETE][j] != h) continue;
            const uint32_t ds = ap.dirSec[AE_DELETE][j];
            if (!ds) continue;
            if ((uint64_t)ds > now + 2 || now - (uint64_t)ds <= (uint64_t)winSec + 2) { deleteOverlap = true; break; }
        }
        if (!deleteOverlap) ++n;
    }
    return n;
}
static std::vector<uint32_t> AnomActivityTrend(const AnomProc& ap, uint64_t now, uint32_t kindMask, uint32_t spanSec, int buckets)
{
    std::vector<uint32_t> out((size_t)std::max(1, buckets), 0);
    if (buckets <= 0 || spanSec == 0) return out;
    for (int bi = 0; bi < kAnomBucketN; ++bi) {
        const uint32_t tag = ap.bucketTag[bi];
        if (!tag) continue;
        const uint64_t start = (uint64_t)tag * (uint64_t)kAnomBucketSec;
        if (start > now + 2) continue;
        const uint64_t end = start + (uint64_t)kAnomBucketSec;
        const uint64_t age = now > end ? now - end : 0;
        if (age > (uint64_t)spanSec + 2) continue;
        uint32_t sum = 0;
        for (int k = 0; k < 4; ++k) if (kindMask & (1u << k)) sum += ap.bucketOps[bi][k];
        if (!sum) continue;
        int b = (int)(age * (uint64_t)buckets / (uint64_t)spanSec);
        b = std::clamp(b, 0, buckets - 1);
        out[(size_t)(buckets - 1 - b)] += sum;
    }
    return out;
}
static std::vector<uint32_t> DownsampleTrend(const std::vector<uint32_t>& v, size_t maxN = 24)
{
    if (v.size() <= maxN || maxN < 2) return v;
    std::vector<uint32_t> out;
    out.reserve(maxN);
    for (size_t i = 0; i < maxN; ++i) {
        const size_t idx = (i * (v.size() - 1)) / (maxN - 1);
        out.push_back(v[idx]);
    }
    return out;
}
/* 调用方持 g_mu；根据跟踪环生成当前异常提醒快照 */
static void BuildAnomalyAlertsLocked(uint64_t now)
{
    g_sAlerts.clear();
    if (!g_anomAlertsOn.load()) {
        g_alertSince.clear();
        return;
    }
    std::unordered_map<uint64_t, uint64_t> newSince;
    struct SinceGuard {
        std::unordered_map<uint64_t, uint64_t>& m;
        uint64_t now;
        uint64_t Get(int kind, uint32_t progId) {
            const uint64_t key = ((uint64_t)(uint32_t)kind << 32) | (uint64_t)progId;
            auto it = m.find(key);
            if (it != m.end()) return it->second;
            m.emplace(key, now);
            return now;
        }
    } since{ newSince, now };

    auto pushAlert = [&](int kind, uint32_t progId, uint32_t pid, const QString& name, uint64_t count, uint64_t growth,
                         uint32_t spanSec, bool extreme, const QString& desc, const QString& trendLabel,
                         std::vector<uint32_t> trend) {
        if (name.isEmpty() || name == QStringLiteral("未知进程") || AlertIsIgnored(name)) return;
        SnapAlert a;
        a.kind = kind;
        a.progId = progId;
        a.pid = pid;
        a.name = name;
        a.tag = AlertTagText(kind);
        a.title = AlertTitleText(kind);
        a.desc = desc;
        a.advice = AlertAdviceText(kind);
        a.trendLabel = trendLabel;
        a.count = count;
        a.growth = growth;
        a.spanSec = spanSec;
        a.extreme = extreme;
        a.trend = std::move(trend);
        a.sinceSec = since.Get(kind, progId);
        g_sAlerts.push_back(std::move(a));
    };

    for (const auto& kv : g_anomProcs) {
        const uint32_t progId = kv.first;
        const uint32_t pid = ProgLastPidLocked(progId);
        const AnomProc& ap = kv.second;
        if (pid <= 4) continue;
        const QString name = QString::fromStdWString(ProgDisplayNameLocked(progId));
        if (name.isEmpty() || name == QStringLiteral("未知进程") || AlertIsIgnored(name)) continue;

        /* ---- 句柄泄漏（极端值立即提醒；持续增长需 ≥60 秒、分段下沿不下降且增长显著） ---- */
        if (ap.hasHandle && pid > 4) {
            std::vector<AnomHandleSample> hv;
            hv.reserve(ap.hsCount);
            const uint32_t hStart = (ap.hsHead + kAnomHandleCap - ap.hsCount) % kAnomHandleCap;
            for (uint32_t i = 0; i < ap.hsCount; ++i) {
                const AnomHandleSample& s = ap.hs[(hStart + i) % kAnomHandleCap];
                if (s.sec <= now + 2 && (uint64_t)s.sec + 360 >= now) hv.push_back(s);
            }
            const bool isExt = (ap.handleCount >= kAnomHandleExtreme);
            bool grow = false;
            uint32_t growRise = 0, growSpan = 0;
            if (hv.size() >= 3 && hv.back().sec >= hv.front().sec) {
                growSpan = hv.back().sec - hv.front().sec;
                if (growSpan >= kAnomHandleMinSpan && hv.back().count >= kAnomHandleGrowMin) {
                    uint32_t segMin[4] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
                    const uint32_t firstSec = hv.front().sec;
                    for (const auto& s : hv) {
                        const uint32_t off = s.sec - firstSec;
                        int seg = (int)((uint64_t)off * 4 / ((uint64_t)growSpan + 1));
                        seg = std::clamp(seg, 0, 3);
                        segMin[seg] = std::min(segMin[seg], s.count);
                    }
                    bool allSeg = true;
                    for (int i = 0; i < 4; ++i) if (segMin[i] == UINT32_MAX) allSeg = false;
                    if (allSeg) {
                        bool mono = true;
                        for (int i = 1; i < 4; ++i) if (segMin[i] < segMin[i - 1]) mono = false;
                        const uint32_t req = std::max<uint32_t>(1000u, segMin[0] / 2);
                        if (mono && segMin[3] >= segMin[0] + req && hv.back().count >= segMin[0] + req) {
                            grow = true;
                            growRise = segMin[3] - segMin[0];
                        }
                    }
                }
            }
            if (isExt || grow) {
                std::vector<uint32_t> tv;
                tv.reserve(hv.size());
                for (const auto& s : hv) tv.push_back(s.count);
                tv = DownsampleTrend(tv, 24);
                QString desc;
                if (isExt && grow) {
                    desc = QStringLiteral("持有 %1 个句柄，远超一般进程；%2内仍增加了 %3 个")
                               .arg((qulonglong)ap.handleCount).arg(FmtAlertSpan(growSpan)).arg((qulonglong)growRise);
                } else if (isExt) {
                    desc = QStringLiteral("持有 %1 个句柄，远超一般进程").arg((qulonglong)ap.handleCount);
                } else {
                    desc = QStringLiteral("%1内句柄数持续上升，增加了 %2 个，当前 %3 个")
                               .arg(FmtAlertSpan(growSpan)).arg((qulonglong)growRise).arg((qulonglong)ap.handleCount);
                }
                const uint32_t shownSpan = grow ? growSpan : (hv.size() >= 2 ? hv.back().sec - hv.front().sec : 0);
                const QString tl = (tv.size() >= 2)
                    ? (QStringLiteral("句柄数 · 近 %1").arg(FmtAlertSpan(shownSpan)))
                    : QString();
                pushAlert(AK_HANDLE, progId, pid, name, ap.handleCount, grow ? growRise : 0, shownSpan, isExt,
                          desc, tl, std::move(tv));
            }
        }

        /* ---- 磁盘行为统计（固定聚合账本：60 秒 / 120 秒两个窗口） ---- */
        const uint32_t rDirs120 = AnomWindowDirs(ap, now, AE_READ, 120);
        const uint32_t dDirs120 = AnomWindowDirs(ap, now, AE_DELETE, 120);
        const uint32_t wDirs = AnomWindowDirs(ap, now, AE_WRITE, 60);
        const uint32_t wOps = AnomWindowOps(ap, now, AE_WRITE, 60);
        const uint32_t dDirs = AnomWindowDirs(ap, now, AE_DELETE, 60);
        const uint32_t dOps = AnomWindowOps(ap, now, AE_DELETE, 60);
        const uint32_t nDirs = AnomWindowRenameDirs(ap, now, 60);
        const uint32_t delOps120 = AnomWindowOps(ap, now, AE_DELETE, 120);
        const bool readBeforeDel = ap.lastRelSec > 0 && now >= (uint64_t)ap.lastRelSec &&
                                   now - (uint64_t)ap.lastRelSec <= (uint64_t)kAnomWinSec + 2;

        const bool readDel = (rDirs120 >= kAnomReadDirMin && dDirs120 >= kAnomReadDeleteDirMin &&
                              delOps120 >= kAnomOpsMin && readBeforeDel);
        if (readDel) {
            const QString desc = QStringLiteral("近 120 秒内从 %1 个目录读取，随后在 %2 个目录删除 %3 个文件")
                                     .arg(FmtDirs(rDirs120)).arg(FmtDirs(dDirs120)).arg((qulonglong)delOps120);
            pushAlert(AK_READ_DELETE, progId, pid, name, dDirs120, delOps120, 120, false, desc,
                      QStringLiteral("跨目录删除活动 · 近 120 秒"),
                      AnomActivityTrend(ap, now, (1u << AE_READ) | (1u << AE_DELETE), 120, 12));
        } else if (dDirs >= kAnomDeleteDirMin && dOps >= kAnomOpsMin) {
            const QString desc = QStringLiteral("近 60 秒内在 %1 个不同目录删除了 %2 个文件")
                                     .arg(FmtDirs(dDirs)).arg((qulonglong)dOps);
            pushAlert(AK_DELETE_DIRS, progId, pid, name, dDirs, dOps, 60, false, desc,
                      QStringLiteral("跨目录删除活动 · 近 60 秒"),
                      AnomActivityTrend(ap, now, (1u << AE_DELETE), 60, 12));
        }
        const bool writeHit = (wDirs >= kAnomWriteDirMin && wOps >= kAnomOpsMin);
        const bool renameHit = (nDirs >= kAnomRenameDirMin);
        const bool deleteHit = (dDirs >= kAnomDeleteDirMin && dOps >= kAnomOpsMin);
        const bool ransom = writeHit && (renameHit || deleteHit);
        if (ransom) {
            const QString desc = QStringLiteral("近 60 秒内写入 %1 个目录，同时改名 %2 个目录 / 删除 %3 个目录（写入 %4 次、删除 %5 次）")
                                     .arg(FmtDirs(wDirs)).arg(FmtDirs(nDirs)).arg(FmtDirs(dDirs))
                                     .arg((qulonglong)wOps).arg((qulonglong)dOps);
            pushAlert(AK_RANSOM, progId, pid, name, (uint32_t)std::min<uint32_t>(wDirs + nDirs + dDirs, (uint32_t)kAnomMaxDirs),
                      wOps + dOps, 60, true, desc,
                      QStringLiteral("写入 / 改名 / 删除活动 · 近 60 秒"),
                      AnomActivityTrend(ap, now, (1u << AE_WRITE) | (1u << AE_DELETE) | (1u << AE_RENAME), 60, 12));
        }
        if (!ransom && writeHit) {
            const QString desc = QStringLiteral("近 60 秒内写入 %1 个不同目录（%2 次写入活动）")
                                     .arg(FmtDirs(wDirs)).arg((qulonglong)wOps);
            pushAlert(AK_WRITE_DIRS, progId, pid, name, wDirs, wOps, 60, false, desc,
                      QStringLiteral("跨目录写入活动 · 近 60 秒"),
                      AnomActivityTrend(ap, now, (1u << AE_WRITE), 60, 12));
        }
        if (!ransom && renameHit) {
            const QString desc = QStringLiteral("近 60 秒内在 %1 个不同目录批量改名").arg(FmtDirs(nDirs));
            pushAlert(AK_RENAME_DIRS, progId, pid, name, nDirs, 0, 60, false, desc,
                      QStringLiteral("跨目录改名活动 · 近 60 秒"),
                      AnomActivityTrend(ap, now, (1u << AE_RENAME), 60, 12));
        }
    }
    g_alertSince.swap(newSince);

    auto alertRank = [](int k) -> int {
        if (k == AK_RANSOM) return 0;
        if (k == AK_HANDLE) return 1;
        return 2 + k;
    };
    std::sort(g_sAlerts.begin(), g_sAlerts.end(), [&](const SnapAlert& a, const SnapAlert& b) {
        const int ra = alertRank(a.kind), rb = alertRank(b.kind);
        if (ra != rb) return ra < rb;
        if (a.count != b.count) return a.count > b.count;
        if (a.pid != b.pid) return a.pid < b.pid;
        if (a.progId != b.progId) return a.progId < b.progId;
        return a.name < b.name;
    });
}

/* 低频清理陈旧条目（路径引用随表项一起归还驻留池）。界面打开时由 ComputeSnapshot 调，
   界面未打开时由后台维护线程调，避免长时间不打开窗口导致映射表/进程表持续堆积。 */
static void CleanupRuntimeMapsLocked(uint64_t now, uint64_t anomNow)
{
    for (auto it = g_files.begin(); it != g_files.end();) {
        if (it->second.lastSeen + 300 < now) {
            const uint32_t old = it->first;
            it = g_files.erase(it);
            LivePathRelease(old);
        } else ++it;
    }
    for (auto it = g_dp.begin(); it != g_dp.end();) {
        if (it->second.lastSeen + 300 < now) {
            const uint32_t old = it->second.dirId;
            it = g_dp.erase(it);
            LivePathRelease(old);
        } else ++it;
    }
    for (auto it = g_renSeen.begin(); it != g_renSeen.end();) {
        if (it->second + 300 < now) it = g_renSeen.erase(it); else ++it;
    }
    for (auto it = g_dirs.begin(); it != g_dirs.end();) {
        if (it->second.lastSeen + 3600 < now) {
            const uint32_t old = it->first;
            it = g_dirs.erase(it);
            LivePathRelease(old);
        } else ++it;
    }
    /* 进程映像表按身份无限累积（每条含约 3KB 环形桶）：超 2 小时无活动即回收，
       同步清掉目录×映像/异常条目/身份索引；已过期 PID 映射及其名称/映像缓存一并回收 */
    for (auto it = g_progs.begin(); it != g_progs.end();) {
        if (it->second.lastSeen + 7200 < now) {
            const uint32_t dead = it->first;
            g_anomProcs.erase(dead);
            for (auto jt = g_dp.begin(); jt != g_dp.end();) {
                if (jt->second.progId == dead) {
                    const uint32_t old = jt->second.dirId;
                    jt = g_dp.erase(jt);
                    LivePathRelease(old);
                } else ++jt;
            }
            std::wstring deadKey;
            for (const auto& kv : g_progIds) if (kv.second == dead) { deadKey = kv.first; break; }
            if (!deadKey.empty()) g_progIds.erase(deadKey);
            it = g_progs.erase(it);
        } else ++it;
    }
    for (auto it = g_pidProg.begin(); it != g_pidProg.end();) {
        if (it->second.lastSeen + 7200 < now) {
            auto iit = g_procImageCache.find(it->first);
            if (iit != g_procImageCache.end()) g_procImageCache.erase(iit);
            auto nit = g_procNameCache.find(it->first);
            if (nit != g_procNameCache.end()) g_procNameCache.erase(nit);
            it = g_pidProg.erase(it);
        } else ++it;
    }
    for (auto it = g_anomProcs.begin(); it != g_anomProcs.end();) {
        if ((uint64_t)it->second.lastSec + 360 < anomNow) it = g_anomProcs.erase(it);
        else ++it;
    }
}
/* 低频补查仍未知的进程名（每拍最多 maxTries 个，避免在 g_mu 内长时间 OpenProcess） */
static void ResolvePlaceholderProcNamesLocked(int maxTries)
{
    int tries = 0;
    for (auto& kv : g_progs) {
        if (tries >= maxTries) break;
        if (!ProcNameIsPlaceholderW(kv.second.name)) continue;
        const uint32_t pid = kv.second.lastPid;
        if (pid == 0) continue;
        const std::wstring img = ProcQueryImageLocked(pid);
        const std::wstring nm = ProcResolveOrQueryLocked(pid);
        if (nm.empty()) continue;
        ++tries;
        kv.second.name = nm;
        if (!img.empty() && kv.second.image.empty()) {
            /* 就地升级回退身份（不新增表项，避免遍历中重哈希） */
            const std::wstring key = LowerCopyW(img);
            if (g_progIds.find(key) == g_progIds.end()) {
                auto oit = g_progIds.find(ProgKeyFallbackW(pid));
                if (oit != g_progIds.end() && oit->second == kv.first) g_progIds.erase(oit);
                g_progIds[key] = kv.first;
                kv.second.image = img;
                kv.second.name = BaseNameOfW(img);
                kv.second.identU8 = WideToUtf8Copy(img);
            }
        }
    }
}

static void ComputeSnapshot(void)
{
    const uint64_t nowMs = (uint64_t)QDateTime::currentMSecsSinceEpoch();
    const uint64_t now = nowMs / 1000;
    /* 暂停查看提醒时以暂停时刻为判定基准：用户停留多久都不会让证据超时消失，忽略操作仍即时生效 */
    const uint64_t anomNow = (g_uiPaused && g_pauseMs > 0) ? (uint64_t)(g_pauseMs / 1000) : now;
    g_nowSnap = now;
    const bool keepOrder = g_pointerInList;
    const std::vector<SnapProc> prevProcs = keepOrder ? g_sProcs : std::vector<SnapProc>();
    const std::vector<SnapDir> prevDirs = keepOrder ? g_sDirs : std::vector<SnapDir>();
    const std::vector<SnapFile> prevFiles = keepOrder ? g_sFiles : std::vector<SnapFile>();
    static uint64_t s_lastClean = 0;
    std::lock_guard<std::mutex> lk(g_mu);
    MarkAliveSec(now);

    /* 速率 = 最近一个完整秒的字节数 (B/s)，每秒刷新一次（曲线由 DaChartView 连续平滑绘制） */
    const uint64_t ps = (now > 0) ? now - 1 : 0;
    g_rateRd = g_sysFine.Val(true, ps);
    g_rateWr = g_sysFine.Val(false, ps);

    /* 低频清理陈旧条目（路径引用随表项一起归还驻留池） */
    if (now > s_lastClean + 15) {
        s_lastClean = now;
        CleanupRuntimeMapsLocked(now, anomNow);
    }

    /* 6 小时 / 24 小时档由全局分钟环画曲线；实体榜单的分钟桶只有 120 格，统一按最近 1 小时统计 */
    const int listRange = (g_rangeSec > 3600) ? 3600 : g_rangeSec;
    auto sumWin = [&](const RingT<60, 120>& r, bool rd) -> uint64_t {
        if (g_selActive) return r.RangeSum(rd, g_selA, g_selB, now);
        uint64_t v = 0;
        r.Sum(rd, now, listRange, &v);
        return v;
    };

    /* 低频补查仍未知的进程名（每拍最多 6 个，避免在 g_mu 内长时间 OpenProcess） */
    ResolvePlaceholderProcNamesLocked(6);

    /* 进程排行（按映像身份聚合，同映像多实例合并；pid 仅作显示） */
    const uint32_t ownProg = ProgOfPidLocked(g_ownPid, now);
    g_sProcs.clear();
    g_totalWr = 0;
    if (g_scope.isEmpty()) {
        for (const auto& kv : g_progs) {
            const uint64_t rd = sumWin(kv.second.ring, true);
            const uint64_t wr = sumWin(kv.second.ring, false);
            if (rd == 0 && wr == 0) continue;
            g_totalWr += wr;
            SnapProc sp;
            sp.progId = kv.first;
            sp.name = QString::fromStdWString(ProgDisplayNameLocked(kv.first, kv.second.name));
            sp.pid = kv.second.lastPid;
            sp.rd = rd; sp.wr = wr;
            sp.self = (kv.first == ownProg);
            g_sProcs.push_back(std::move(sp));
        }
    } else {
        std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> byProg;
        for (const auto& kv : g_dp) {
            const LivePathSlot* dslot = LivePathSlotOfLocked(kv.second.dirId);
            if (!dslot || dslot->path.empty() || !InScope(QString::fromStdWString(dslot->path))) continue;
            const uint64_t rd = sumWin(kv.second.ring, true);
            const uint64_t wr = sumWin(kv.second.ring, false);
            if (rd == 0 && wr == 0) continue;
            byProg[kv.second.progId].first += rd;
            byProg[kv.second.progId].second += wr;
        }
        for (const auto& kv : byProg) {
            SnapProc sp;
            sp.progId = kv.first;
            sp.name = QString::fromStdWString(ProgDisplayNameLocked(kv.first));
            sp.pid = ProgLastPidLocked(kv.first);
            sp.rd = kv.second.first; sp.wr = kv.second.second;
            sp.self = (kv.first == ownProg);
            g_totalWr += sp.wr;
            g_sProcs.push_back(std::move(sp));
        }
    }
    /* 本程序自身写速率（心跳条） */
    g_selfRate = 0;
    auto ownIt = g_progs.find(ownProg);
    if (ownIt != g_progs.end()) g_selfRate = ownIt->second.ring.SumSec(false, now, 3) / 3;

    /* 目录排行（按范围过滤；读写合计降序，读取为主的目录也能排上来） */
    g_sDirs.clear();
    for (const auto& kv : g_dirs) {
        const LivePathSlot* dslot = LivePathSlotOfLocked(kv.first);
        if (!dslot || dslot->path.empty()) continue;
        const QString path = QString::fromStdWString(dslot->path);
        if (!InScope(path)) continue;
        const uint64_t rd = sumWin(kv.second.ring, true);
        const uint64_t wr = sumWin(kv.second.ring, false);
        const uint64_t cr = g_selActive ? kv.second.crRing.RangeSum(g_selA, g_selB, now) : kv.second.created;
        const uint64_t del = g_selActive ? kv.second.delRing.RangeSum(g_selA, g_selB, now) : kv.second.deleted;
        const uint64_t ren = g_selActive ? kv.second.renRing.RangeSum(g_selA, g_selB, now) : kv.second.renamed;
        if (rd == 0 && wr == 0 && cr == 0 && del == 0 && ren == 0) continue;
        SnapDir sd;
        sd.path = path; sd.rd = rd; sd.wr = wr;
        sd.cr = cr; sd.del = del; sd.ren = ren;
        g_sDirs.push_back(std::move(sd));
    }
    /* 文件排行（读写都收；遍历顺序稳定即可，排序按表头状态或读写合计降序） */
    g_sFiles.clear();
    for (const auto& kv : g_files) {
        const LivePathSlot* fslot = LivePathSlotOfLocked(kv.first);
        if (!fslot || fslot->path.empty()) continue;
        const QString path = QString::fromStdWString(fslot->path);
        if (!InScope(path)) continue;
        const uint64_t rd = sumWin(kv.second.ring, true);
        const uint64_t wr = sumWin(kv.second.ring, false);
        if (rd == 0 && wr == 0) continue;
        g_sFiles.push_back(SnapFile{ path, rd, wr });
    }
    if (g_uiPaused) {
        g_frzProcs = g_sProcs; g_frzDirs = g_sDirs; g_frzFiles = g_sFiles;
        g_frozenValid = true;
    }
    /* 范围概览的“读写此范围的进程”固定取默认活跃度前 6，不随用户表头排序换一批进程 */
    g_scopeTopProcs.clear();
    if (!g_scope.isEmpty()) {
        for (const SnapProc& p : g_sProcs) {
            size_t pos = 0;
            while (pos < g_scopeTopProcs.size() && !ProcDefaultLess(p, g_scopeTopProcs[pos])) ++pos;
            if (pos < 6) {
                g_scopeTopProcs.insert(g_scopeTopProcs.begin() + (ptrdiff_t)pos, p);
                if (g_scopeTopProcs.size() > 6) g_scopeTopProcs.pop_back();
            }
        }
    }
    SortMainLists();
    if (g_sProcs.size() > 60) g_sProcs.resize(60);
    if (g_sDirs.size() > 60) g_sDirs.resize(60);
    if (g_sFiles.size() > 60) g_sFiles.resize(60);

    /* 指针悬停在榜单上时保持原有行序（数值继续刷新），松开/移出后再按新排序重排 */
    if (keepOrder) {
        if (!prevProcs.empty() && g_sProcs.size() > 1) {
            std::vector<SnapProc> out;
            out.reserve(g_sProcs.size());
            std::vector<uint8_t> used(g_sProcs.size(), 0);
            for (const auto& p : prevProcs) {
                for (size_t j = 0; j < g_sProcs.size(); ++j) {
                    if (!used[j] && g_sProcs[j].progId == p.progId) { out.push_back(g_sProcs[j]); used[j] = 1; break; }
                }
            }
            for (size_t j = 0; j < g_sProcs.size(); ++j) if (!used[j]) out.push_back(g_sProcs[j]);
            g_sProcs.swap(out);
        }
        if (!prevDirs.empty() && g_sDirs.size() > 1) {
            std::vector<SnapDir> out;
            out.reserve(g_sDirs.size());
            std::vector<uint8_t> used(g_sDirs.size(), 0);
            for (const auto& p : prevDirs) {
                for (size_t j = 0; j < g_sDirs.size(); ++j) {
                    if (!used[j] && g_sDirs[j].path == p.path) { out.push_back(g_sDirs[j]); used[j] = 1; break; }
                }
            }
            for (size_t j = 0; j < g_sDirs.size(); ++j) if (!used[j]) out.push_back(g_sDirs[j]);
            g_sDirs.swap(out);
        }
        if (!prevFiles.empty() && g_sFiles.size() > 1) {
            std::vector<SnapFile> out;
            out.reserve(g_sFiles.size());
            std::vector<uint8_t> used(g_sFiles.size(), 0);
            for (const auto& p : prevFiles) {
                for (size_t j = 0; j < g_sFiles.size(); ++j) {
                    if (!used[j] && g_sFiles[j].path == p.path) { out.push_back(g_sFiles[j]); used[j] = 1; break; }
                }
            }
            for (size_t j = 0; j < g_sFiles.size(); ++j) if (!used[j]) out.push_back(g_sFiles[j]);
            g_sFiles.swap(out);
        }
    }

    /* 异常提醒：句柄采样 + 有界行为环判定；界面每拍读取 g_sAlerts 快照 */
    if (!g_uiPaused) SampleAnomalyHandlesLocked(now);
    BuildAnomalyAlertsLocked(anomNow);
    if (g_alertMenuOpen && g_sAlerts.empty() && AlertIgnoredCount() == 0) g_alertMenuOpen = false;

    /* 关联详情页（若打开）同拍重算；账本统计供页头显示 */
    AttrRecomputeLocked(now);
}

static void OnGlobalPauseChanged(void);
static void RefreshChartView(void);
static void ToggleUiPaused(void)
{
    g_uiPaused = !g_uiPaused;
    if (g_uiPaused) {
        g_pauseMs = QDateTime::currentMSecsSinceEpoch();
        ComputeSnapshot();          /* 冻结时刻抓一份全量候选集：暂停期点表头只重排不刷新数值 */
        OnGlobalPauseChanged();
    } else {
        g_pauseMs = 0;
        ClearFrozen();
        ComputeSnapshot();
        OnGlobalPauseChanged();
    }
}

/* 引擎只读状态（UI 线程调用；只用公开只读接口，不注册回调、不写库） */
static QString QueryEngineText(const QString& path)
{
    if (path.isEmpty()) return QString();
    xjs_engine* eng = xjs_GetDefaultEngine();
    if (!eng) return QStringLiteral("引擎未连接");
    const int st = xjs_db_GetEngineState(eng);
    if (!(st == 0 || st == 4 || st == 5)) return QStringLiteral("引擎正忙（稍后重试）");
    QByteArray u8 = path.toUtf8();
    if (!xjs_Lock(eng, TRUE)) return QStringLiteral("引擎读锁获取失败");
    int id = xjs_db_GetFileIdByPathIgnoreCase(eng, u8.constData());
    if (id < 0 && path.size() == 2 && path[1] == QLatin1Char(':')) {
        QByteArray u8b = (path + QLatin1Char('\\')).toUtf8();
        id = xjs_db_GetFileIdByPathIgnoreCase(eng, u8b.constData());
    }
    QString s;
    if (id < 0) {
        s = QStringLiteral("未索引（不在索引范围，或索引尚未同步）");
    } else {
        const bool isDir = xjs_db_IsDir(eng, id) != 0;
        const long long sz = xjs_db_GetFileSize(eng, id);
        s = QStringLiteral("已索引 · ") + (isDir ? QStringLiteral("目录") : QStringLiteral("文件"));
        if (sz > 0) s += QStringLiteral(" · ") + FmtBytes((uint64_t)sz);
        if (!isDir) {
            const char* ts = xjs_db_GetFileTypeStr(eng, id);
            if (ts && *ts) s += QStringLiteral(" · ") + QString::fromUtf8(ts);
        }
    }
    xjs_Unlock(eng, TRUE);
    return s;
}
static void RefreshScopeEngine(void)
{
    g_scopeEng = g_scope.isEmpty() ? QString() : QueryEngineText(g_scope);
}

/* 会话丢事件计数（读操作，不写盘） */
static void QueryEventsLost(void)
{
    if (g_etwState != 1) { g_eventsLost.store(0, std::memory_order_relaxed); return; }
    std::vector<BYTE> buf;
    MakePropsBuf(buf, 0);
    const ULONG rc = ControlTraceW(0, kSessionName, (EVENT_TRACE_PROPERTIES*)buf.data(), EVENT_TRACE_CONTROL_QUERY);
    if (rc == ERROR_SUCCESS) {
        g_eventsLost.store(((EVENT_TRACE_PROPERTIES*)buf.data())->EventsLost, std::memory_order_relaxed);
    }
}

/* 后台维护线程：不依赖主窗是否打开。
   旧实现把句柄采样、异常判定、陈旧表清理全挂在 ComputeSnapshot（界面每拍）里，
   所以窗口没打开时「疑似句柄泄漏」永远采不到样本、无法成立。
   这里按秒唤醒：刷新丢事件计数、采样句柄、清理过期映射、补查未知进程名；只写 g_mu 保护的数据，
   不碰界面快照（g_sAlerts 仍由界面线程或带锁的数据集查询重建，避免与 DrawUI 竞争）。 */
static void StartBackgroundTick(void)
{
    if (g_bgThread.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(g_bgMu);
        g_bgStop = false;
    }
    g_bgThread = std::thread([]() {
        uint64_t lastClean = 0, lastHandle = 0, lastName = 0, lastLost = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(g_bgMu);
                if (g_bgCv.wait_for(lk, std::chrono::seconds(1), []() { return g_bgStop; })) break;
            }
            const uint64_t now = (uint64_t)std::max<qint64>(0, QDateTime::currentSecsSinceEpoch());
            g_bgTickAt.store(now, std::memory_order_relaxed);
            if (now >= lastLost + 5) { lastLost = now; QueryEventsLost(); }
            if (!DaRecordingNow()) continue;
            std::lock_guard<std::mutex> lk(g_mu);
            /* 采集在跑就每秒登记有效：窗口关闭/界面暂停期间曲线不应被标成「缺测」 */
            MarkAliveSec(now);
            if (g_uiPaused.load(std::memory_order_relaxed)) continue;
            if (now > lastClean + 15) {
                lastClean = now;
                CleanupRuntimeMapsLocked(now, now);
            }
            if (lastHandle == 0 || now >= lastHandle + 2) {
                lastHandle = now;
                if (g_anomAlertsOn.load(std::memory_order_relaxed)) SampleAnomalyHandlesLocked(now);
            }
            if (now >= lastName + 5) {
                lastName = now;
                ResolvePlaceholderProcNamesLocked(4);
            }
        }
    });
}
static void StopBackgroundTick(void)
{
    {
        std::lock_guard<std::mutex> lk(g_bgMu);
        g_bgStop = true;
    }
    g_bgCv.notify_all();
    if (g_bgThread.joinable()) g_bgThread.join();
}

/* ==================== 预览面板接管（点击/选中驱动器或目录 → 实时读写信息） ====================
   ① 首选 preview-panel 原生控件 (panel.widget): 目录与驱动器共用同一张自绘面板（自带头部与 ✕）,
      1 秒刷新; ② 退回 preview 文本交付: 仅目录（宿主对驱动器行固定画内置盘卡, 文本不显示). */
static constexpr uint64_t kPvWinSec = 60;       /* 预览统计窗口: 最近 1 分钟 */
struct PvItem {
    QString name;
    uint32_t progId = 0;           /* 仅进程榜: 映像身份（点击行按身份直达「进程读写过的文件」） */
    uint32_t pid = 0;              /* 仅进程榜: 仅显示最近 PID */
    uint64_t wr = 0, rd = 0, cr = 0, del = 0, ren = 0;
};
struct ScopeSummary {
    uint64_t rd = 0, wr = 0;
    uint64_t cr = 0, del = 0, ren = 0;
    uint64_t rateRd = 0, rateWr = 0;            /* 最近 3 秒平均 B/s */
    std::vector<PvItem> procs, dirs, files;
    /* 仅暂停时填充：截断前的全量候选集（供暂停期点表头重排，不刷新数值） */
    std::vector<PvItem> fullProcs, fullDirs, fullFiles;
};
struct PvScope {
    int fileId = -1;
    bool isDrive = false;
    bool textMode = false;                       /* true = 退回文本交付 */
    int requestId = 0;
    QString path;
    QString engText;
    QString lastText;
};

static QString ShortPath(const QString& p, int maxChars)
{
    if (p.size() <= maxChars) return p;
    const int head = 3;               /* 保留 "D:\" */
    const int tail = maxChars - head - 1;
    return p.left(head) + QStringLiteral("…") + p.right(tail);
}

/* 预览榜单排序：名称列同名后按映像身份兜底，保证同名映像顺序稳定、不随哈希表遍历抖动 */
static int CmpPvName(const PvItem& a, const PvItem& b)
{
    const int c = QString::compare(a.name, b.name, Qt::CaseInsensitive);
    if (c != 0) return c;
    if (a.progId != b.progId) return (a.progId > b.progId) - (a.progId < b.progId);
    return QString::compare(a.name, b.name, Qt::CaseSensitive);
}
static void SortPvList(std::vector<PvItem>& v, const SortState& st)
{
    std::sort(v.begin(), v.end(), [&st](const PvItem& a, const PvItem& b) {
        const uint64_t ta = a.rd + a.wr, tb = b.rd + b.wr;
        if (st.col >= 0) {
            if (st.col == 0) {
                const int nc = QString::compare(a.name, b.name, Qt::CaseInsensitive);
                if (nc != 0) return st.desc ? nc > 0 : nc < 0;
                if (a.progId != b.progId) return a.progId < b.progId;   /* 同名映像升/降序都按身份槽位升序 */
                return CmpPvName(a, b) < 0;
            }
            const int cmp = (st.col == 1) ? CmpU64(a.rd, b.rd) : CmpU64(a.wr, b.wr);
            if (cmp != 0) return st.desc ? cmp > 0 : cmp < 0;
            if (ta != tb) return ta > tb;
            if (a.wr != b.wr) return a.wr > b.wr;
            return CmpPvName(a, b) < 0;
        }
        if (ta != tb) return ta > tb;
        if (a.wr != b.wr) return a.wr > b.wr;
        return CmpPvName(a, b) < 0;
    });
}

/* 汇总某范围 (含子树: 该目录/盘下所有目录桶之和) 的读写/计数/榜单。
   rangeSec: 60/600/3600; selActive: 使用历史选区 [selA,selB] (Unix 秒, 含端点)。
   keepFull: 同时输出排序后、截断前的全量候选（暂停冻结用）。
   调用方不得持 g_mu。 */
static ScopeSummary SummarizeScope(const QString& path, uint64_t nowSec,
                                   int rangeSec = 60, bool selActive = false,
                                   int64_t selA = 0, int64_t selB = 0,
                                   const SortState& sortProcs = SortState(),
                                   const SortState& sortDirs = SortState(),
                                   const SortState& sortFiles = SortState(),
                                   bool keepFull = false)
{
    ScopeSummary sum;
    if (path.isEmpty()) return sum;
    std::vector<PvItem> procs, dirs, files;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        const std::wstring wscope = path.toStdWString();
        const int sumRange = (rangeSec > 3600) ? 3600 : rangeSec;
        auto inScope = [&](const std::wstring& p) -> bool {
            if (p.size() < wscope.size()) return false;
            if (_wcsnicmp(p.c_str(), wscope.c_str(), wscope.size()) != 0) return false;
            return p.size() == wscope.size() || p[wscope.size()] == L'\\';
        };
        auto sumRing = [&](const RingT<60, 120>& ring, bool rd) -> uint64_t {
            if (selActive) return ring.RangeSum(rd, selA, selB, nowSec);
            uint64_t v = 0;
            ring.Sum(rd, nowSec, sumRange, &v);
            return v;
        };
        auto sumCount = [&](const CountRing& ring) -> uint64_t {
            if (selActive) return ring.RangeSum(selA, selB, nowSec);
            return ring.SumRange(nowSec, sumRange);
        };
        for (const auto& kv : g_dirs) {
            const LivePathSlot* dslot = LivePathSlotOfLocked(kv.first);
            if (!dslot || dslot->path.empty() || !inScope(dslot->path)) continue;
            const uint64_t r = sumRing(kv.second.ring, true);
            const uint64_t w = sumRing(kv.second.ring, false);
            uint64_t r3 = 0, w3 = 0;
            kv.second.ring.Sum(true, nowSec, 3, &r3);
            kv.second.ring.Sum(false, nowSec, 3, &w3);
            sum.rd += r; sum.wr += w;
            sum.rateRd += r3; sum.rateWr += w3;
            const uint64_t cr = sumCount(kv.second.crRing);
            const uint64_t del = sumCount(kv.second.delRing);
            const uint64_t ren = sumCount(kv.second.renRing);
            sum.cr += cr; sum.del += del; sum.ren += ren;
            if (w > 0 || r > 0 || cr > 0 || del > 0 || ren > 0) {
                PvItem it;
                it.name = QString::fromStdWString(dslot->path);
                it.wr = w; it.rd = r; it.cr = cr; it.del = del; it.ren = ren;
                dirs.push_back(std::move(it));
            }
        }
        sum.rateRd /= 3; sum.rateWr /= 3;
        struct ProgAgg { uint64_t wr = 0, rd = 0; };
        std::unordered_map<uint32_t, ProgAgg> byProg;
        for (const auto& kv : g_dp) {
            const LivePathSlot* dslot = LivePathSlotOfLocked(kv.second.dirId);
            if (!dslot || dslot->path.empty() || !inScope(dslot->path)) continue;
            const uint64_t w = sumRing(kv.second.ring, false);
            const uint64_t r = sumRing(kv.second.ring, true);
            if (w == 0 && r == 0) continue;
            byProg[kv.second.progId].wr += w;
            byProg[kv.second.progId].rd += r;
        }
        for (const auto& kv : byProg) {
            const QString nm = QString::fromStdWString(ProgDisplayNameLocked(kv.first));
            PvItem it;
            it.name = nm;
            it.progId = kv.first;
            it.pid = ProgLastPidLocked(kv.first);
            it.wr = kv.second.wr; it.rd = kv.second.rd;
            procs.push_back(std::move(it));
        }
        for (const auto& kv : g_files) {
            const LivePathSlot* fslot = LivePathSlotOfLocked(kv.first);
            if (!fslot || fslot->path.empty() || !inScope(fslot->path)) continue;
            const uint64_t w = sumRing(kv.second.ring, false);
            const uint64_t r = sumRing(kv.second.ring, true);
            if (w == 0 && r == 0) continue;
            PvItem it;
            it.name = QString::fromStdWString(fslot->path);
            it.wr = w; it.rd = r;
            files.push_back(std::move(it));
        }
    }
    auto sortCut = [keepFull](std::vector<PvItem>& v, const SortState& st, std::vector<PvItem>& fullOut) {
        SortPvList(v, st);
        if (keepFull) fullOut = v;
        if (v.size() > 64) v.resize(64);
    };
    sortCut(procs, sortProcs, sum.fullProcs);
    sortCut(dirs, sortDirs, sum.fullDirs);
    sortCut(files, sortFiles, sum.fullFiles);
    sum.procs = std::move(procs); sum.dirs = std::move(dirs); sum.files = std::move(files);
    return sum;
}

/* 文本兜底 (旧宿主 / 控件不可用时的目录预览) */
static QString FormatScopeText(const PvScope& sc, const ScopeSummary& s)
{
    QStringList out;
    out << QStringLiteral("● 磁盘活动 · 最近 1 分钟");
    out << (sc.isDrive ? QStringLiteral("驱动器  ") : QStringLiteral("目录    ")) + ShortPath(sc.path, 40);
    out << QString();
    out << QStringLiteral("读取  ") + FmtBytes(s.rd) + QStringLiteral("      写入  ") + FmtBytes(s.wr);
    out << QStringLiteral("新建 ") + QString::number(s.cr) + QStringLiteral("   删除 ") + QString::number(s.del) +
           QStringLiteral("   改名 ") + QString::number(s.ren);
    if (s.rd == 0 && s.wr == 0 && s.cr == 0 && s.del == 0 && s.ren == 0)
        out << QStringLiteral("（最近 1 分钟此范围没有读写活动）");
    auto sect = [&](const QString& title, const std::vector<PvItem>& v) {
        if (v.empty()) return;
        out << QString() << title;
        for (const auto& it : v)
            out << QStringLiteral("  ") + ShortPath(it.name, 30) + QStringLiteral("   读 ") + FmtBytes(it.rd) +
                       QStringLiteral("  写 ") + FmtBytes(it.wr);
    };
    sect(QStringLiteral("读写最多的进程"), s.procs);
    sect(QStringLiteral("读写最多的目录"), s.dirs);
    sect(QStringLiteral("读写最多的文件"), s.files);
    if (!sc.engText.isEmpty()) out << QString() << QStringLiteral("引擎  ") + sc.engText;
    out << QString() << QStringLiteral("右键该项 →「查看磁盘活动」打开完整面板");
    return out.join(QLatin1Char('\n'));
}

static QMap<XjsWindowToken, PvScope> g_pvScopes;      /* UI 线程: 每窗当前预览范围 */
static QMap<XjsWindowToken, QWidget*> g_pvPanels;     /* UI 线程: DaPanel* */
static QTimer* g_pvTimer = nullptr;
static const XjsApiPanelWidget* g_panelApi = nullptr;       /* QueryApi("panel.widget"); 旧宿主 = nullptr */

static void CloseAllPreviewPanels(void);
static void TickPreviewPanels(void);
static void DropTextPreviews(void);
/* ==================== 布局与绘制 ==================== */
struct Layout {
    int W = 0, H = 0;
    QRect range[5];
    QRect chart;
    QRect view[3];
    QRect back;
    bool hasBack = false;
    int scopeY = 0, scopeH = 0;
    int listHeadY = 0, listTop = 0, rowH = 24, maxRows = 1;
    int footerY = 0;
};
static Layout MakeLayout(int W, int H)
{
    Layout L;
    L.W = W; L.H = H;
    for (int i = 0; i < 5; ++i) L.range[i] = QRect(20 + i * 80, 84, 74, 26);
    L.chart = QRect(20, 120, W - 40, 214);
    for (int i = 0; i < 3; ++i) L.view[i] = QRect(20 + i * 94, 344, 86, 28);
    L.scopeY = 380;
    if (!g_scope.isEmpty()) {
        L.hasBack = true;
        L.back = QRect(W - 20 - 104, 344, 104, 28);
        L.scopeH = 70;
    }
    L.listHeadY = L.scopeY + L.scopeH + 6;
    L.listTop = L.listHeadY + 24;
    L.footerY = H - 26;
    L.maxRows = std::max(1, (L.footerY - 10 - L.listTop) / L.rowH);
    return L;
}
static int TabRowCount(int tab)
{
    if (tab == 0) return (int)g_sProcs.size();
    if (tab == 1) return (int)g_sDirs.size();
    return (int)g_sFiles.size();
}
static int RowCount(void) { return TabRowCount(g_tab); }
struct Hit { int kind = 0; int idx = -1; };
static QRect CloseButtonRect(int W)
{
    return QRect(W - 46, 12, 32, 32);
}
static QRect PauseButtonRect(int W)
{
    return QRect(W - 56 - 350 - 104, 22, 94, 34);
}
static QRect PickButtonRect(void)
{
    /* 范围档按钮右侧：按住拖到任意程序窗口上松开，定位该窗口所属进程 */
    return QRect(428, 84, 186, 26);
}
/* ---- 异常提醒界面几何（顶部入口 / 下拉菜单 / 详情卡片 / 撤销提示共用） ---- */
static QRect AlertMarkRect(int W)
{
    (void)W;
    return QRect(128, 18, 164, 26);
}
static bool AlertEntryVisible(void)
{
    return !g_sAlerts.empty() || AlertIgnoredCount() > 0;
}
static int AlertMenuShownItems(void)
{
    return std::min<int>((int)g_sAlerts.size(), 8);
}
static int AlertMenuFooterH(void)
{
    return AlertIgnoredCount() > 0 ? 34 : 26;
}
static QRect AlertMenuRect(int W)
{
    const int items = AlertMenuShownItems();
    const int w = std::min(520, W - 160);
    const int h = 10 + 24 + items * 50 + AlertMenuFooterH() + 8;
    return QRect(AlertMarkRect(W).left(), 78, w, h);
}
static QRect AlertMenuItemRect(int W, int idx)
{
    const QRect r = AlertMenuRect(W);
    return QRect(r.left() + 8, r.top() + 34 + idx * 50, r.width() - 16, 46);
}
static QRect AlertMenuFooterRect(int W)
{
    const QRect r = AlertMenuRect(W);
    const int fh = AlertMenuFooterH();
    return QRect(r.left() + 8, r.bottom() - 8 - fh + 2, r.width() - 16, fh - 4);
}
static const SnapAlert* DetailAlert(void)
{
    if (g_attrView.mode != 2 || g_attrView.progId == 0) return nullptr;
    const SnapAlert* first = nullptr;
    for (const SnapAlert& a : g_sAlerts) {
        if (a.progId != g_attrView.progId) continue;
        if (g_detailAlertKind >= 0 && a.kind == g_detailAlertKind) return &a;
        if (!first) first = &a;
    }
    return first;
}
static int AttrHeaderY(void) { return DetailAlert() ? 334 : 194; }
static int AttrRowTop(void) { return DetailAlert() ? 366 : 226; }
static QRect AttrAlertCardRect(int W) { return QRect(20, 190, W - 40, 134); }
static QRect AlertIgnoreBtnRect(int W) { return QRect(W - 34 - 88, 198, 88, 24); }
static QRect ToastUndoRect(int W) { return QRect(W - 586, 44, 64, 24); }
static bool AlertHasUndo(void)
{
    return !g_undoIgnoreName.isEmpty() && g_undoIgnoreUntilMs > (uint64_t)QDateTime::currentMSecsSinceEpoch();
}
static const SnapAlert* PrimaryAlertForProg(uint32_t progId, int* countOut = nullptr)
{
    const SnapAlert* first = nullptr;
    int cnt = 0;
    for (const SnapAlert& a : g_sAlerts) {
        if (a.progId != progId) continue;
        if (!first) first = &a;
        ++cnt;
    }
    if (countOut) *countOut = cnt;
    return first;
}
static QRect MainCardRect(const Layout& L, int which)
{
    const int w = (L.chart.width() - 30) / 2;
    return QRect(L.chart.left() + 10 + which * (w + 10), L.chart.top() + 3, w, 68);
}
static constexpr int kAttrBackY = 88, kAttrBackH = 30;
static constexpr int kAttrRowH = 26;
static QRect AttrBackRect(void) { return QRect(20, kAttrBackY, 118, kAttrBackH); }
static int AttrRowCount(void)
{
    if (g_attrView.mode == 1) return (int)g_sAttrProcs.size();
    if (g_attrView.mode == 2) return (int)g_sAttrFiles.size();
    return 0;
}
static int AttrMaxRows(const Layout& L)
{
    return std::max(1, (L.footerY - 10 - AttrRowTop()) / kAttrRowH);
}
/* 滚动条: 轨道贴内容区右侧；内容不超出一屏时 ok=false 不显示也不可点。
   轨道几何、滑块长度、拖动换算三处共用同一份，避免画/点错位。 */
struct ScrollBarG {
    bool ok = false;
    QRect track;
    QRect thumb;
};
static ScrollBarG CalcScrollBar(const QRect& area, int total, int visible, int scroll)
{
    ScrollBarG g;
    if (visible <= 0 || total <= visible || area.height() <= 0) return g;
    g.ok = true;
    g.track = QRect(area.right() - 7, area.top() + 2, 6, area.height() - 4);
    const int maxScroll = total - visible;
    int th = (int)std::lround((double)g.track.height() * (double)visible / (double)total);
    th = std::clamp(th, 24, g.track.height());
    const int travel = g.track.height() - th;
    const int s = std::clamp(scroll, 0, maxScroll);
    const int ty = g.track.top() + (travel > 0 ? (int)std::lround((double)travel * s / maxScroll) : 0);
    g.thumb = QRect(g.track.left(), ty, g.track.width(), th);
    return g;
}
static int ScrollFromThumbY(const ScrollBarG& g, int y, int grabOff, int total, int visible)
{
    if (!g.ok) return 0;
    const int maxScroll = std::max(0, total - visible);
    const int travel = g.track.height() - g.thumb.height();
    if (travel <= 0 || maxScroll <= 0) return 0;
    const double f = std::clamp((double)(y - grabOff - g.track.top()) / (double)travel, 0.0, 1.0);
    return (int)std::lround(f * maxScroll);
}
static QRect MainListScrollArea(const Layout& L)
{
    return QRect(20, L.listTop, L.W - 34, L.maxRows * L.rowH);
}
static QRect AttrListScrollArea(const Layout& L)
{
    return QRect(20, AttrRowTop(), L.W - 34, AttrMaxRows(L) * kAttrRowH);
}
static void ClampScroll(const Layout& L)
{
    for (int t = 0; t < 3; ++t)
        g_listScroll[t] = std::clamp(g_listScroll[t], 0, std::max(0, TabRowCount(t) - L.maxRows));
    g_attrScroll = std::clamp(g_attrScroll, 0, std::max(0, AttrRowCount() - AttrMaxRows(L)));
}
/* 主窗/详情表头命中与绘制共用几何：改列宽只改这里，避免画歪与点不中 */
static QRect MainHeaderRect(const Layout& L, int tab, int key)
{
    const int hy = L.listHeadY;
    const int xR = L.W - 24;
    const int colProcRead = (int)(L.W * 0.64);
    const int colProcWrite = (int)(L.W * 0.82);
    const int colDirRd = xR - 380, colDirWr = xR - 250, colDirCr = xR - 140, colDirDel = xR - 70;
    if (tab == 0) {
        if (key == M_NAME) return QRect(44, hy, colProcRead - 110 - 44, 22);   /* 与行内名称文字同起点（图标右侧） */
        if (key == M_RD) return QRect(colProcRead - 110, hy, 110, 22);
        if (key == M_WR) return QRect(colProcWrite - 110, hy, 110, 22);
        if (key == M_PCT) return QRect(xR - 70, hy, 70, 22);
    } else if (tab == 1) {
        if (key == M_NAME) return QRect(44, hy, colDirRd - 100 - 44, 22);
        if (key == M_RD) return QRect(colDirRd - 100, hy, 100, 22);
        if (key == M_WR) return QRect(colDirWr - 100, hy, 100, 22);
        if (key == M_CR) return QRect(colDirCr - 50, hy, 50, 22);
        if (key == M_DEL) return QRect(colDirDel - 50, hy, 50, 22);
        if (key == M_REN) return QRect(xR - 50, hy, 50, 22);
    } else {
        if (key == M_NAME) return QRect(44, hy, xR - 230 - 44, 22);
        if (key == M_RD) return QRect(xR - 230, hy, 110, 22);
        if (key == M_WR) return QRect(xR - 110, hy, 110, 22);
    }
    return QRect();
}
static int MainHeaderKeyAt(const Layout& L, int tab, int x, int y)
{
    static const int kProcKeys[] = { M_NAME, M_RD, M_WR, M_PCT };
    static const int kDirKeys[] = { M_NAME, M_RD, M_WR, M_CR, M_DEL, M_REN };
    static const int kFileKeys[] = { M_NAME, M_RD, M_WR };
    const int* keys = tab == 0 ? kProcKeys : (tab == 1 ? kDirKeys : kFileKeys);
    const int n = tab == 0 ? 4 : (tab == 1 ? 6 : 3);
    for (int i = 0; i < n; ++i)
        if (MainHeaderRect(L, tab, keys[i]).contains(x, y)) return keys[i];
    return -1;
}
static QRect AttrHeaderRect(int W, int mode, int key)
{
    const int xR = W - 24;
    const int colLastR = xR, colLastL = xR - 86;
    const int colOpsR = colLastL - 8, colOpsL = colOpsR - 88;
    const int colWrR = colOpsL - 8, colWrL = colWrR - 100;
    const int colRdR = colWrL - 8, colRdL = colRdR - 100;
    const int colPidR = colRdL - 10, colPidL = colPidR - 72;
    const int nameR = (mode == 1) ? (colPidL - 12) : (colRdL - 12);
    const int hy = AttrHeaderY();
    if (key == AC_NAME) return QRect(44, hy, nameR - 44, 22);   /* 与行内名称文字同起点（图标右侧） */
    if (key == AC_PID) return mode == 1 ? QRect(colPidL, hy, colPidR - colPidL, 22) : QRect();
    if (key == AC_RD) return QRect(colRdL, hy, colRdR - colRdL, 22);
    if (key == AC_WR) return QRect(colWrL, hy, colWrR - colWrL, 22);
    if (key == AC_OPS) return QRect(colOpsL, hy, colOpsR - colOpsL, 22);
    if (key == AC_LAST) return QRect(colLastL, hy, colLastR - colLastL, 22);
    return QRect();
}
static int AttrHeaderKeyAt(int W, int mode, int x, int y)
{
    static const int kKeys1[] = { AC_NAME, AC_PID, AC_RD, AC_WR, AC_OPS, AC_LAST };
    static const int kKeys2[] = { AC_NAME, AC_RD, AC_WR, AC_OPS, AC_LAST };
    const int* keys = mode == 1 ? kKeys1 : kKeys2;
    const int n = mode == 1 ? 6 : 5;
    for (int i = 0; i < n; ++i)
        if (AttrHeaderRect(W, mode, keys[i]).contains(x, y)) return keys[i];
    return -1;
}
static QRect AttrSubjectHitRect(int W);
static Hit HitTestXY(const Layout& L, int x, int y)
{
    const QPoint pt(x, y);
    if (g_alertMenuOpen) {
        const int n = AlertMenuShownItems();
        for (int i = 0; i < n; ++i)
            if (AlertMenuItemRect(L.W, i).contains(pt)) return { 19, i };
        if (AlertIgnoredCount() > 0 && AlertMenuFooterRect(L.W).contains(pt)) return { 22, 0 };
        return {};
    }
    if (AlertEntryVisible() && AlertMarkRect(L.W).contains(pt)) return { 18, 0 };
    if (CloseButtonRect(L.W).contains(pt)) return { 5, 0 };
    if (PauseButtonRect(L.W).contains(pt)) return { 13, 0 };
    if (AlertHasUndo() && ToastUndoRect(L.W).contains(pt)) return { 21, 0 };
    if (g_attrView.mode == 0 && PickButtonRect().contains(pt)) return { 14, 0 };
    if (g_attrView.mode != 0) {
        if (DetailAlert() && AlertIgnoreBtnRect(L.W).contains(pt)) return { 20, 0 };
        if (AttrBackRect().contains(pt)) return { 7, 0 };
        if (AttrSubjectHitRect(L.W).contains(pt)) return { 17, 0 };
        const int hk = AttrHeaderKeyAt(L.W, g_attrView.mode, x, y);
        if (hk >= 0) return { 16, hk };
        const int total = AttrRowCount(), visible = AttrMaxRows(L);
        const ScrollBarG sb = CalcScrollBar(AttrListScrollArea(L), total, visible, g_attrScroll);
        if (sb.ok && sb.track.contains(pt)) return { 10, 0 };
        if (y >= AttrRowTop() && y < AttrRowTop() + visible * kAttrRowH) {
            const int vi = (y - AttrRowTop()) / kAttrRowH;
            const int idx = g_attrScroll + vi;
            if (idx >= 0 && idx < total) return { 8, idx };
        }
        return {};
    }
    for (int i = 0; i < 5; ++i) if (L.range[i].contains(pt)) return { 1, i };
    for (int i = 0; i < 3; ++i) if (L.view[i].contains(pt)) return { 2, i };
    if (L.hasBack && L.back.contains(pt)) return { 3, 0 };
    if (L.chart.contains(pt)) {
        if (pt.y() < L.chart.top() + 74) {
            if (MainCardRect(L, 0).contains(pt)) return { 11, 0 };
            if (MainCardRect(L, 1).contains(pt)) return { 12, 0 };
        }
        return { 6, 0 };
    }
    const int mhk = MainHeaderKeyAt(L, g_tab, x, y);
    if (mhk >= 0) return { 15, mhk };
    const ScrollBarG sb = CalcScrollBar(MainListScrollArea(L), RowCount(), L.maxRows, g_listScroll[g_tab]);
    if (sb.ok && sb.track.contains(pt)) return { 9, 0 };
    if (y >= L.listTop && y < L.listTop + L.maxRows * L.rowH) {
        const int vi = (y - L.listTop) / L.rowH;
        const int idx = g_listScroll[g_tab] + vi;
        if (idx >= 0 && idx < RowCount()) return { 4, idx };
    }
    return {};
}

static QFont UiFont(int px, bool bold = false)
{
    QFont f = QApplication::font();
    f.setPixelSize(px);
    f.setBold(bold);
    return f;
}
static QFont NumFont(int px, bool bold = false)
{
    QFont f(QStringLiteral("Consolas"));
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(px);
    f.setBold(bold);
    return f;
}
static void RoundBox(QPainter& p, const QRectF& r, const QColor& fill, const QColor& border, qreal rad = 8.0)
{
    p.setPen(QPen(border, 1.0));
    p.setBrush(fill);
    p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), rad, rad);
}
static void DrawScrollBar(QPainter& p, const ScrollBarG& g, bool active)
{
    if (!g.ok) return;
    QColor tc = g_th.line;
    tc.setAlpha(120);
    p.setPen(Qt::NoPen);
    p.setBrush(tc);
    p.drawRoundedRect(QRectF(g.track), 3.0, 3.0);
    QColor hc = active ? g_th.accent : g_th.dim;
    hc.setAlpha(active ? 220 : 150);
    p.setBrush(hc);
    p.drawRoundedRect(QRectF(g.thumb), 3.0, 3.0);
}
static void DrawTextAt(QPainter& p, const QRectF& r, int flags, const QFont& f, const QColor& c, const QString& s)
{
    p.setFont(f);
    p.setPen(c);
    p.drawText(r, flags | Qt::AlignVCenter, s);
}
/* 行悬停底胶囊：与文字实际墨迹光学居中（行框居中后再下移 1px），不再沿用向上偏 2px 的旧矩形 */
static QRectF RowHoverRect(qreal x, qreal y, qreal w, int rowH)
{
    const qreal h = std::max(16.0, (qreal)rowH - 4.0);
    const qreal top = y + (rowH - h) * 0.5 + 1.0;
    return QRectF(x, top, w, h);
}
static void DrawRowHoverPill(QPainter& p, const QRectF& r, qreal rad)
{
    if (!r.isValid()) return;
    p.setPen(Qt::NoPen);
    p.setBrush(g_th.accentSoft);      /* 不透明混色：浅色皮肤白底上也能看见整行悬停底 */
    p.drawRoundedRect(r, rad, rad);
    const qreal barH = std::max(8.0, r.height() - 6.0);
    p.setBrush(g_th.accent);
    p.drawRoundedRect(QRectF(r.left(), r.center().y() - barH * 0.5, 3.0, barH), 1.5, 1.5);
}
static QString Elide(const QFont& f, const QString& s, int width, Qt::TextElideMode mode)
{
    if (width <= 8) return QString();
    return QFontMetrics(f).elidedText(s, mode, width);
}
/* 关联详情页标题下方的主体（文件路径 / 进程名+PID）：显示、悬停、点击共用同一份几何 */
static QString AttrSubjectShown(int W)
{
    if (g_attrView.mode == 0) return QString();
    const int avail = W - 400;
    if (avail <= 8) return QString();
    const QFont fSub = UiFont(12);
    if (g_attrView.mode == 1) return Elide(fSub, g_attrView.path, avail, Qt::ElideMiddle);
    const QString disp = g_attrView.procLabel.isEmpty() ? QStringLiteral("未知进程") : g_attrView.procLabel;
    QString subject;
    if (g_attrView.identity.startsWith(QStringLiteral("pid:"))) {
        subject = disp + QStringLiteral("  (PID ") + g_attrView.identity.mid(4) + QLatin1Char(')');
    } else {
        subject = g_attrView.identity;            /* 映像身份：显示完整 exe 路径 */
    }
    return Elide(fSub, subject, avail, Qt::ElideMiddle);
}
static QRect AttrSubjectHitRect(int W)
{
    if (g_attrView.mode == 0) return QRect();
    const QString shown = AttrSubjectShown(W);
    if (shown.isEmpty()) return QRect();
    const int tw = QFontMetrics(UiFont(12)).horizontalAdvance(shown);
    const int maxW = W - 174 - 24;
    if (maxW <= 0) return QRect();
    return QRect(150, 112, 24 + std::min(tw, maxW), 30);
}
/* 表头文字+排序箭头统一绘制：箭头用矢量小三角（不依赖符号字体回退，避免字形偏移/撑出胶囊）；
   右对齐列文字右缘与下方数值右缘齐平，箭头独立放在文字左侧 */
static void PaintHeaderCell(QPainter& p, const QRect& hr, Qt::Alignment align, const QFont& f,
                            const QColor& textCol, const QColor& pillBg, bool showPill,
                            const QString& base, bool active, bool desc)
{
    if (hr.isEmpty()) return;
    const QRectF r(hr);
    const bool right = (align & Qt::AlignRight) != 0;
    const int tw = QFontMetrics(f).horizontalAdvance(base);
    const qreal arrowW = active ? 10.0 : 0.0;      /* 三角宽 8 + 与文字间隙 2 */
    const qreal contentW = (qreal)tw + arrowW;
    if (showPill) {
        /* 胶囊左右各留 7px，对称包住「文字(+箭头)」 */
        const qreal w = contentW + 14.0;
        const qreal x = right ? (r.right() - contentW - 7.0) : (r.left() - 7.0);
        p.setPen(Qt::NoPen);
        p.setBrush(pillBg);
        p.drawRoundedRect(QRectF(x, r.top() + 1.0, w, r.height() - 2.0), 5, 5);
    }
    DrawTextAt(p, r, align, f, textCol, base);
    if (active) {
        const qreal cx = right ? (r.right() - (qreal)tw - 2.0 - 4.0)
                               : (r.left() + (qreal)tw + 2.0 + 4.0);
        const qreal cy = r.center().y();
        QPolygonF tri;
        if (desc) tri << QPointF(cx - 4.0, cy - 2.0) << QPointF(cx + 4.0, cy - 2.0) << QPointF(cx, cy + 3.0);
        else      tri << QPointF(cx - 4.0, cy + 2.0) << QPointF(cx + 4.0, cy + 2.0) << QPointF(cx, cy - 3.0);
        p.setPen(Qt::NoPen);
        p.setBrush(textCol);
        p.drawPolygon(tri);
    }
}

/* ---- 文件图标（按扩展名缓存，SHGFI_USEFILEATTRIBUTES 不触碰真实磁盘） ---- */
static QPixmap HiconToPixmap16(HICON hicon)
{
    if (!hicon) return QPixmap();
    const int sz = 16;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = sz;
    bmi.bmiHeader.biHeight = -sz;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return QPixmap();
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(dc);
        return QPixmap();
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)sz * (size_t)sz * 4u);
    DrawIconEx(dc, 0, 0, hicon, sz, sz, 0, nullptr, DI_NORMAL);
    QImage img((const uchar*)bits, sz, sz, sz * 4, QImage::Format_ARGB32_Premultiplied);
    QPixmap pm = QPixmap::fromImage(img.copy());
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return pm;
}
static QPixmap MakeFallbackDocIcon(void)
{
    QPixmap pm(16, 16);
    pm.fill(Qt::transparent);
    QPainter ip(&pm);
    ip.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath path;
    path.moveTo(3.5, 1.5); path.lineTo(10.0, 1.5); path.lineTo(13.0, 4.5);
    path.lineTo(13.0, 14.5); path.lineTo(3.5, 14.5); path.closeSubpath();
    ip.setPen(QPen(QColor(175, 185, 200), 1.1));
    ip.setBrush(QColor(236, 240, 247));
    ip.drawPath(path);
    ip.setPen(QPen(QColor(140, 152, 170), 1.0));
    ip.drawLine(QPointF(5.5, 8.0), QPointF(11.0, 8.0));
    ip.drawLine(QPointF(5.5, 10.5), QPointF(11.0, 10.5));
    ip.end();
    return pm;
}
static const QPixmap& FileIconForPath(const QString& path)
{
    static const QPixmap kEmpty;
    /* 故意不释放: 图标缓存在 DLL 卸载期不再触碰 QPixmap（避免 QApplication 已析构后的静态析构顺序问题） */
    static std::unordered_map<std::wstring, QPixmap>* cache = nullptr;
    if (!cache) cache = new std::unordered_map<std::wstring, QPixmap>();
    std::wstring key = QFileInfo(path).suffix().toLower().toStdWString();
    auto it = cache->find(key);
    if (it != cache->end()) return it->second;
    if (cache->size() >= 256) return kEmpty;
    const std::wstring dummy = key.empty() ? std::wstring(L"file") : (std::wstring(L"file.") + key);
    SHFILEINFOW sfi{};
    QPixmap pm;
    if (SHGetFileInfoW(dummy.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
        pm = HiconToPixmap16(sfi.hIcon);
        DestroyIcon(sfi.hIcon);
    }
    if (pm.isNull()) pm = MakeFallbackDocIcon();
    return cache->emplace(key, pm).first->second;
}
static void DrawFileIconAt(QPainter& p, int x, int rowCenterY, const QString& path)
{
    const QPixmap& pm = FileIconForPath(path);
    if (!pm.isNull()) p.drawPixmap(x, rowCenterY - 8, pm);
}
/* ---- 目录图标 / 进程图标（同样按 16px 缓存，不随每帧重复取壳图标） ---- */
static QPixmap MakeFallbackFolderIcon(void)
{
    QPixmap pm(16, 16);
    pm.fill(Qt::transparent);
    QPainter ip(&pm);
    ip.setRenderHint(QPainter::Antialiasing, true);
    ip.setPen(QPen(QColor(176, 126, 22), 1.0));
    ip.setBrush(QColor(238, 178, 44));
    ip.drawRoundedRect(QRectF(1.5, 4.5, 13.0, 9.5), 1.6, 1.6);
    ip.setBrush(QColor(252, 206, 84));
    ip.drawRoundedRect(QRectF(1.5, 2.5, 6.8, 3.6), 1.2, 1.2);
    ip.end();
    return pm;
}
static const QPixmap& FolderIcon(void)
{
    static const QPixmap* kIcon = nullptr;
    if (!kIcon) {
        QPixmap pm;
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                           SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
            pm = HiconToPixmap16(sfi.hIcon);
            DestroyIcon(sfi.hIcon);
        }
        if (pm.isNull()) pm = MakeFallbackFolderIcon();
        kIcon = new QPixmap(pm);
    }
    return *kIcon;
}
static void DrawFolderIconAt(QPainter& p, int x, int rowCenterY)
{
    const QPixmap& pm = FolderIcon();
    if (!pm.isNull()) p.drawPixmap(x, rowCenterY - 8, pm);
}
static const QPixmap& ProcessIconForName(const QString& procName)
{
    static const QPixmap kEmpty;
    /* 故意不释放：DLL 卸载期不再触碰 QPixmap 静态析构 */
    static std::unordered_map<std::wstring, QPixmap>* cache = nullptr;
    if (!cache) cache = new std::unordered_map<std::wstring, QPixmap>();
    QString base = procName;
    const int sl = base.lastIndexOf(QLatin1Char('\\'));
    if (sl >= 0) base = base.mid(sl + 1);
    if (base.isEmpty()) return kEmpty;
    const std::wstring key = base.toLower().toStdWString();
    auto it = cache->find(key);
    if (it != cache->end()) return it->second;
    if (cache->size() >= 256) return kEmpty;
    QPixmap pm;
    std::wstring img;
    {
        std::lock_guard<std::mutex> lk(g_iconPathMu);
        auto pit = g_procIconPaths.find(key);
        if (pit != g_procIconPaths.end()) img = pit->second;
    }
    if (!img.empty()) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(img.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
            pm = HiconToPixmap16(sfi.hIcon);
            DestroyIcon(sfi.hIcon);
        }
    }
    if (pm.isNull()) {
        /* 没有完整路径时按扩展名取通用程序图标（USEFILEATTRIBUTES 不碰真实磁盘） */
        const std::wstring dummy = key.find(L'.') == std::wstring::npos ? (key + L".exe") : key;
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(dummy.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                           SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
            pm = HiconToPixmap16(sfi.hIcon);
            DestroyIcon(sfi.hIcon);
        }
    }
    if (pm.isNull()) pm = MakeFallbackDocIcon();
    return cache->emplace(key, pm).first->second;
}
static void DrawProcessIconAt(QPainter& p, int x, int rowCenterY, const QString& procName)
{
    const QPixmap& pm = ProcessIconForName(procName);
    if (!pm.isNull()) p.drawPixmap(x, rowCenterY - 8, pm);
}
/* 单调三次贝塞尔（Fritsch–Carlson）: 过点、无过冲、不穿零线；按段追加，支持缺口断线 */
static void AppendMonotonePath(QPainterPath& path, const std::vector<qreal>& xs, const std::vector<qreal>& ys, int from, int to)
{
    const int n = to - from + 1;
    if (n <= 0) return;
    path.moveTo(xs[(size_t)from], ys[(size_t)from]);
    if (n == 1) return;
    std::vector<qreal> m((size_t)n, 0.0), d((size_t)(n - 1), 0.0);
    for (int i = 0; i + 1 < n; ++i) {
        const qreal dx = xs[(size_t)(from + i + 1)] - xs[(size_t)(from + i)];
        d[(size_t)i] = dx > 0.0001 ? (ys[(size_t)(from + i + 1)] - ys[(size_t)(from + i)]) / dx : 0.0;
    }
    m[0] = d[0];
    m[(size_t)(n - 1)] = d[(size_t)(n - 2)];
    for (int i = 1; i + 1 < n; ++i) {
        const qreal d0 = d[(size_t)(i - 1)], d1 = d[(size_t)i];
        if (d0 * d1 <= 0.0) { m[(size_t)i] = 0.0; continue; }
        const qreal h0 = xs[(size_t)(from + i)] - xs[(size_t)(from + i - 1)];
        const qreal h1 = xs[(size_t)(from + i + 1)] - xs[(size_t)(from + i)];
        if (h0 <= 0.0001 || h1 <= 0.0001) { m[(size_t)i] = 0.0; continue; }
        const qreal w1 = 2.0 * h1 + h0;
        const qreal w2 = h1 + 2.0 * h0;
        m[(size_t)i] = (w1 + w2) / (w1 / d0 + w2 / d1);
    }
    for (int i = 0; i + 1 < n; ++i) {
        const int a = from + i, b = a + 1;
        const qreal dx = xs[(size_t)b] - xs[(size_t)a];
        if (dx <= 0.0001) { path.lineTo(xs[(size_t)b], ys[(size_t)b]); continue; }
        const qreal y0 = ys[(size_t)a], y1 = ys[(size_t)b];
        const qreal lo = std::min(y0, y1), hi = std::max(y0, y1);
        const qreal c1 = std::clamp(y0 + m[(size_t)i] * dx / 3.0, lo, hi);
        const qreal c2 = std::clamp(y1 - m[(size_t)(i + 1)] * dx / 3.0, lo, hi);
        path.cubicTo(xs[(size_t)a] + dx / 3.0, c1, xs[(size_t)b] - dx / 3.0, c2, xs[(size_t)b], y1);
    }
}
static QPainterPath MonotonePath(const std::vector<qreal>& xs, const std::vector<qreal>& ys)
{
    QPainterPath path;
    const int n = (int)std::min(xs.size(), ys.size());
    if (n > 0) AppendMonotonePath(path, xs, ys, 0, n - 1);
    return path;
}
static double NiceCeiling(double v)
{
    if (!(v > 0.0) || !std::isfinite(v)) return 1.0;
    const double e = std::pow(10.0, std::floor(std::log10(v)));
    const double f = v / e;
    const double nf = (f <= 1.0) ? 1.0 : (f <= 2.0 ? 2.0 : (f <= 5.0 ? 5.0 : 10.0));
    return nf * e;
}
static double EaseCeiling(double cur, double target, qint64 nowMs, qint64* lastMs)
{
    if (!(cur > 0.0) || !(target > 0.0)) {
        if (lastMs) *lastMs = nowMs;
        return target;
    }
    const qint64 dt = std::clamp<qint64>(nowMs - (lastMs ? *lastMs : nowMs), 0, 250);
    if (lastMs) *lastMs = nowMs;
    const double k = dt > 0 ? 1.0 - std::exp(-(double)dt / 140.0) : 0.0;
    return cur + (target - cur) * k;
}

static void DrawDashDot(QPainter& p, const QPointF& c, qreal r, const QColor& col);

/* 预览面板曲线（与主窗口同款：1 分钟 / 10 分钟 / 1 小时、平滑贝塞尔、拖动框选历史）。
   数据按秒口径：最近 60 秒逐秒、更早取分钟桶均摊为每秒速率；独立子控件 ≈20fps 只重画自身小区域。 */
class DaMiniChart : public QWidget {
public:
    explicit DaMiniChart(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setCursor(Qt::CrossCursor);
        setMouseTracking(true);
        m_timer = new QTimer(this);
        m_timer->setInterval(50);
        connect(m_timer, &QTimer::timeout, this, [this]() { if (isVisible() && !g_uiPaused) update(); });
    }
    std::function<void(bool, int64_t, int64_t)> onSelect;
    void SetScope(const QString& path)
    {
        if (path != m_path) {
            m_path = path;
            m_wpath = path.toStdWString();
            m_lastSec = 0;
            m_hasData = false;
        }
        update();
    }
    void SetRange(int sec)
    {
        if (sec != m_rangeSec) { m_rangeSec = sec; m_lastSec = 0; m_hasData = false; update(); }
    }
    void SetSelection(bool active, int64_t a, int64_t b)
    {
        m_selActive = active; m_selA = a; m_selB = b; update();
    }
    void ClearHover()
    {
        if (m_hoverIn) { m_hoverIn = false; m_hoverX = -1.0; update(); }
    }
protected:
    void showEvent(QShowEvent* e) override { QWidget::showEvent(e); if (m_timer) m_timer->start(50); }
    void hideEvent(QHideEvent* e) override { QWidget::hideEvent(e); if (m_timer) m_timer->stop(); }
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override
    {
        ClearHover();
        QWidget::leaveEvent(e);
    }
private:
    QRectF PlotRect(void) const { return QRectF(8, 24, width() - 16, height() - 24 - 18); }
    bool InScope(const std::wstring& p) const
    {
        if (m_wpath.empty() || p.size() < m_wpath.size()) return false;
        if (_wcsnicmp(p.c_str(), m_wpath.c_str(), m_wpath.size()) != 0) return false;
        return p.size() == m_wpath.size() || p[m_wpath.size()] == L'\\';
    }
    double TimeAtX(double x) const
    {
        const QRectF plot = PlotRect();
        const double nowMs = (double)ChartNowMs();
        const double tDispMs = nowMs - 500.0;
        const double spanMs = (double)m_rangeSec * 1000.0;
        const double tLeftMs = tDispMs - spanMs;
        double f = (x - plot.left()) / std::max(1.0, (double)plot.width());
        f = std::clamp(f, 0.0, 1.0);
        return (tLeftMs + f * spanMs) / 1000.0;   /* Unix 秒 */
    }
    void RebuildHist(uint64_t nowSec)
    {
        for (int i = 0; i < 59; ++i) { m_hr[i] = 0; m_hw[i] = 0; }
        for (int i = 0; i < 60; ++i) { m_mr[i] = 0; m_mw[i] = 0; }
        std::lock_guard<std::mutex> lk(g_mu);
        const uint64_t curMin = nowSec / 60;
        for (const auto& kv : g_dirs) {
            const LivePathSlot* dslot = LivePathSlotOfLocked(kv.first);
            if (!dslot || dslot->path.empty() || !InScope(dslot->path)) continue;
            const RingT<60, 120>& ring = kv.second.ring;
            for (int i = 0; i < 59; ++i) {
                const uint64_t s = nowSec - 59 + (uint64_t)i;
                m_hr[i] += (double)ring.SecVal(true, s);
                m_hw[i] += (double)ring.SecVal(false, s);
            }
            for (int i = 0; i < 60; ++i) {
                const uint64_t m = curMin - 60 + (uint64_t)i;
                m_mr[i] += (double)ring.MinVal(true, m) / 60.0;
                m_mw[i] += (double)ring.MinVal(false, m) / 60.0;
            }
        }
        m_curMin = curMin;
        m_lastSec = nowSec;
        m_hasData = true;
    }
    double LiveSum(uint64_t sec, bool rd) const
    {
        double v = 0;
        std::lock_guard<std::mutex> lk(g_mu);
        for (const auto& kv : g_dirs) {
            const LivePathSlot* dslot = LivePathSlotOfLocked(kv.first);
            if (!dslot || dslot->path.empty() || !InScope(dslot->path)) continue;
            v += (double)kv.second.ring.SecVal(rd, sec);
        }
        return v;
    }
    double BucketSec(uint64_t s, bool rd, uint64_t nowSec) const
    {
        if (s == nowSec) return LiveSum(s, rd);
        if (s + 59 < nowSec) return 0.0;
        const int idx = (int)(s - (nowSec - 59));
        if (idx < 0 || idx >= 59) return 0.0;
        return rd ? m_hr[idx] : m_hw[idx];
    }
    QString m_path;
    std::wstring m_wpath;
    double m_hr[59] = {}, m_hw[59] = {};
    double m_mr[60] = {}, m_mw[60] = {};
    uint64_t m_curMin = 0;
    uint64_t m_lastSec = 0;
    bool m_hasData = false;
    int m_rangeSec = 60;
    bool m_dragging = false, m_moved = false;
    double m_dragX0 = 0.0;
    bool m_selActive = false;
    int64_t m_selA = 0, m_selB = 0;
    double m_hoverX = -1.0;
    bool m_hoverIn = false;
    double m_ceil = 0.0;
    qint64 m_ceilMs = 0;
    QTimer* m_timer = nullptr;
};

void DaMiniChart::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    const int W = width(), H = height();
    p.fillRect(QRect(0, 0, W, H), g_th.inset);   /* 内嵌小图底：随皮肤在两个表面色之间过渡 */
    const QFont fSmall = UiFont(10);
    const QFont fTiny = UiFont(9);
    const QRectF plot = PlotRect();

    const qint64 nowMs = ChartNowMs();
    const uint64_t nowSec = (uint64_t)(nowMs / 1000);
    const double tDispMs = (double)nowMs - 500.0;
    const uint64_t bEnd = (uint64_t)std::floor(tDispMs / 1000.0);
    const double fr = std::clamp((tDispMs - (double)bEnd * 1000.0) / 1000.0, 0.0, 1.0);
    const double span = (double)m_rangeSec;
    const double tDispSec = tDispMs / 1000.0;
    const double tLeftSec = tDispSec - span;
    if (!m_hasData || m_lastSec != nowSec) RebuildHist(nowSec);

    std::vector<double> rv, wv, tv;
    std::vector<qreal> xs;
    auto pushPt = [&](double tSec, double r, double w) {
        if (tSec < tLeftSec - 0.5 || tSec > tDispSec + 1.5) return;
        const qreal x = plot.right() - plot.width() * (qreal)((tDispSec - tSec) / span);
        xs.push_back(x);
        tv.push_back(tSec);
        rv.push_back(r);
        wv.push_back(w);
    };
    /* 老分钟桶（均摊为每秒速率）放在左侧，按时间升序 */
    const int nMin = m_rangeSec <= 60 ? 0 : std::min(60, m_rangeSec / 60);
    if (nMin > 1) {
        const int64_t lastM = (int64_t)((bEnd >= 60 ? (bEnd - 60) / 60 : 0)) - 1;
        int64_t firstM = lastM - (nMin - 2);
        const int64_t mFloor = (int64_t)m_curMin - 60;
        if (firstM < mFloor) firstM = mFloor;
        for (int64_t m = firstM; m <= lastM; ++m) {
            const int idx = (int)((uint64_t)m - mFloor);
            if (idx < 0 || idx >= 60) continue;
            pushPt((double)((m + 1) * 60), m_mr[idx], m_mw[idx]);
        }
    }
    /* 最近 60 秒逐秒桶 */
    for (int k = 59; k >= 1; --k) {
        const uint64_t s = bEnd - (uint64_t)k;
        pushPt((double)s, BucketSec(s, true, nowSec), BucketSec(s, false, nowSec));
    }
    /* 最右端: 上一完整秒与当前秒按 500ms 延迟插值，连续丝滑衔接 */
    const double r0 = BucketSec(bEnd - 1, true, nowSec), r1 = BucketSec(bEnd, true, nowSec);
    const double w0 = BucketSec(bEnd - 1, false, nowSec), w1 = BucketSec(bEnd, false, nowSec);
    xs.push_back(plot.right());
    tv.push_back(tDispSec);
    rv.push_back(r0 + (r1 - r0) * fr);
    wv.push_back(w0 + (w1 - w0) * fr);

    double vmaxData = 0.0;
    for (size_t i = 0; i < rv.size(); ++i) { vmaxData = std::max(vmaxData, rv[i]); vmaxData = std::max(vmaxData, wv[i]); }
    const double targetCeil = vmaxData > 0.0 ? NiceCeiling(vmaxData * 1.12) : 1.0;
    m_ceil = EaseCeiling(m_ceil, targetCeil, (qint64)nowMs, &m_ceilMs);
    const double vmax = std::max(m_ceil, vmaxData > 0.0 ? vmaxData * 1.001 : 1.0);

    /* 图例 + 峰值 */
    DrawDashDot(p, QPointF(10, 10), 3.0, g_th.read);
    DrawTextAt(p, QRectF(17, 0, 48, 20), Qt::AlignLeft, fSmall, g_th.dim, QStringLiteral("读取"));
    DrawDashDot(p, QPointF(64, 10), 3.0, g_th.write);
    DrawTextAt(p, QRectF(71, 0, 48, 20), Qt::AlignLeft, fSmall, g_th.dim, QStringLiteral("写入"));
    if (m_selActive && m_selB >= m_selA) {
        const QDateTime ta = QDateTime::fromSecsSinceEpoch(m_selA);
        const QDateTime tb = QDateTime::fromSecsSinceEpoch(m_selB);
        DrawTextAt(p, QRectF(112, 0, W - 112 - 78, 20), Qt::AlignCenter, fSmall, g_th.accent,
                   ta.toString(QStringLiteral("HH:mm:ss")) + QStringLiteral("–") + tb.toString(QStringLiteral("HH:mm:ss")));
    } else {
        DrawTextAt(p, QRectF(W - 114, 0, 106, 20), Qt::AlignRight, fSmall, g_th.dim,
                   QStringLiteral("上限 ") + FmtRate((uint64_t)vmax));
    }

    /* 底部分隔线 + 量程上限线 */
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(QPointF(plot.left(), plot.bottom()), QPointF(plot.right(), plot.bottom()));
    QColor ceilLine = g_th.read; ceilLine.setAlpha(66);
    p.setPen(QPen(ceilLine, 1.0));
    p.drawLine(QPointF(plot.left(), plot.top()), QPointF(plot.right(), plot.top()));
    QColor midLine = g_th.line; midLine.setAlpha(110);
    p.setPen(QPen(midLine, 1.0));
    p.drawLine(QPointF(plot.left(), plot.center().y()), QPointF(plot.right(), plot.center().y()));

    const qreal baseY = plot.bottom(), ph = plot.height();
    std::vector<qreal> ysR, ysW;
    for (size_t i = 0; i < rv.size(); ++i) {
        ysR.push_back(baseY - ph * (qreal)rv[i] / vmax);
        ysW.push_back(baseY - ph * (qreal)wv[i] / vmax);
    }
    QPainterPath pr = MonotonePath(xs, ysR);
    QPainterPath pw = MonotonePath(xs, ysW);
    if (xs.size() >= 2) {
        QPainterPath fill = pr;
        fill.lineTo(xs.back(), baseY);
        fill.lineTo(xs.front(), baseY);
        fill.closeSubpath();
        QLinearGradient fg(0, plot.top(), 0, baseY);
        QColor ft = g_th.read; ft.setAlpha(44);
        QColor fb = g_th.read; fb.setAlpha(2);
        fg.setColorAt(0.0, ft); fg.setColorAt(1.0, fb);
        p.save();
        p.setClipRect(plot);
        p.setPen(Qt::NoPen); p.setBrush(fg); p.drawPath(fill);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(g_th.read, 1.6)); p.drawPath(pr);
        p.setPen(QPen(g_th.write, 1.6)); p.drawPath(pw);
        p.restore();
    } else {
        DrawTextAt(p, plot, Qt::AlignCenter, fSmall, g_th.dim, QStringLiteral("暂无读写活动"));
    }

    /* 历史选区高亮 */
    if (m_selActive && m_selB >= m_selA) {
        const double ta = (double)m_selA, tb = (double)(m_selB + 1);
        const qreal xa = plot.left() + plot.width() * (qreal)((ta - tLeftSec) / span);
        const qreal xb = plot.left() + plot.width() * (qreal)((tb - tLeftSec) / span);
        const qreal bx0 = std::max(xa, plot.left());
        const qreal bx1 = std::min(xb, plot.right());
        if (bx1 > bx0) {
            p.save();
            p.setClipRect(plot);
            QColor band = g_th.accent; band.setAlpha(36);
            p.fillRect(QRectF(bx0, plot.top(), bx1 - bx0, plot.height()), band);
            p.setPen(QPen(g_th.accent, 1.2));
            p.drawLine(QPointF(bx0, plot.top()), QPointF(bx0, plot.bottom()));
            p.drawLine(QPointF(bx1, plot.top()), QPointF(bx1, plot.bottom()));
            p.restore();
        }
    }

    /* 悬停竖线 + 读数提示（按采样时间定位，不随曲线移动而跳动） */
    if (m_hoverIn && !m_dragging && m_hoverX >= plot.left() && m_hoverX <= plot.right() && !xs.empty()) {
        size_t best = 0;
        qreal bestD = std::fabs(xs[0] - (qreal)m_hoverX);
        for (size_t i = 1; i < xs.size(); ++i) {
            const qreal d = std::fabs(xs[i] - (qreal)m_hoverX);
            if (d < bestD) { bestD = d; best = i; }
        }
        p.save();
        p.setClipRect(plot.adjusted(-1, -1, 1, 1));
        QColor vl = g_th.text; vl.setAlpha(70);
        p.setPen(QPen(vl, 1.0, Qt::DashLine));
        p.drawLine(QPointF(xs[best], plot.top()), QPointF(xs[best], plot.bottom()));
        p.setPen(Qt::NoPen);
        p.setBrush(g_th.read);
        p.drawEllipse(QPointF(xs[best], ysR[best]), 3.2, 3.2);
        p.setBrush(g_th.write);
        p.drawEllipse(QPointF(xs[best], ysW[best]), 3.2, 3.2);
        p.restore();
        const QString ts = QDateTime::fromMSecsSinceEpoch((qint64)(tv[best] * 1000.0)).toString(QStringLiteral("HH:mm:ss"));
        const QString lr = QStringLiteral("读 ") + FmtRate((uint64_t)std::llround(std::max(0.0, rv[best])));
        const QString lw = QStringLiteral("写 ") + FmtRate((uint64_t)std::llround(std::max(0.0, wv[best])));
        const QFont fm = UiFont(9);
        const int tw = std::max({ QFontMetrics(fm).horizontalAdvance(ts), QFontMetrics(fm).horizontalAdvance(lr), QFontMetrics(fm).horizontalAdvance(lw) }) + 16;
        const int th = 52;
        qreal tx = xs[best] + 10;
        if (tx + tw > plot.right()) tx = xs[best] - 10 - tw;
        tx = std::clamp(tx, plot.left(), std::max(plot.left(), plot.right() - tw));
        const QRectF tip(tx, plot.top() + 3, tw, th);
        RoundBox(p, tip, g_th.panel, g_th.line, 6.0);
        DrawTextAt(p, QRectF(tip.left() + 8, tip.top() + 2, tw - 16, 14), Qt::AlignLeft, fm, g_th.dim, ts);
        DrawTextAt(p, QRectF(tip.left() + 8, tip.top() + 16, tw - 16, 14), Qt::AlignLeft, fm, g_th.read, lr);
        DrawTextAt(p, QRectF(tip.left() + 8, tip.top() + 30, tw - 16, 14), Qt::AlignLeft, fm, g_th.write, lw);
    }

    /* 起止时间 */
    const QDateTime tEnd = QDateTime::fromMSecsSinceEpoch((qint64)tDispMs);
    const QDateTime tBeg = QDateTime::fromMSecsSinceEpoch((qint64)(tDispMs - span * 1000.0));
    DrawTextAt(p, QRectF(plot.left(), plot.bottom() + 1, 60, 16), Qt::AlignLeft, fTiny, g_th.dim,
               tBeg.toString(QStringLiteral("HH:mm:ss")));
    DrawTextAt(p, QRectF(plot.right() - 60, plot.bottom() + 1, 60, 16), Qt::AlignRight, fTiny, g_th.dim,
               tEnd.toString(QStringLiteral("HH:mm:ss")));
}

void DaMiniChart::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) { e->ignore(); return; }
    m_dragging = true;
    m_moved = false;
    m_dragX0 = e->position().x();
    e->accept();
}
void DaMiniChart::mouseMoveEvent(QMouseEvent* e)
{
    const double x = e->position().x();
    if (!m_dragging) {
        const QRectF plot = PlotRect();
        const bool in = plot.contains(e->position());
        if (in != m_hoverIn || (in && std::fabs(x - m_hoverX) > 0.01)) {
            m_hoverIn = in;
            m_hoverX = in ? x : -1.0;
            update();
        }
        e->accept();
        return;
    }
    if (m_dragging) {
        if (std::fabs(x - m_dragX0) >= 5.0) m_moved = true;
        if (m_moved) {
            double tA = TimeAtX(m_dragX0), tB = TimeAtX(x);
            if (tB < tA) std::swap(tA, tB);
            int64_t a = (int64_t)std::floor(tA);
            int64_t b = (int64_t)std::floor(tB);
            if (b <= a) b = a + 1;
            m_selA = a; m_selB = b;
            m_selActive = true;
            update();
        }
    }
    e->accept();
}
void DaMiniChart::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_dragging) { e->ignore(); return; }
    m_dragging = false;
    if (m_moved) {
        if (onSelect) onSelect(true, m_selA, m_selB);
    } else if (m_selActive) {
        m_selActive = false;
        if (onSelect) onSelect(false, 0, 0);
    }
    update();
    e->accept();
}

static void StablePvOrder(std::vector<PvItem>& fresh, const std::vector<PvItem>& prev)
{
    if (prev.empty() || fresh.size() < 2) return;
    std::vector<PvItem> out;
    out.reserve(fresh.size());
    std::vector<uint8_t> used(fresh.size(), 0);
    for (const auto& p : prev) {
        for (size_t j = 0; j < fresh.size(); ++j) {
            /* 进程榜按映像身份对齐：同名不同路径不能按名字错配 */
            if (!used[j] && fresh[j].name == p.name && fresh[j].progId == p.progId) {
                out.push_back(fresh[j]); used[j] = 1; break;
            }
        }
    }
    for (size_t j = 0; j < fresh.size(); ++j) if (!used[j]) out.push_back(fresh[j]);
    fresh.swap(out);
}

/* ==================== 预览面板控件（panel.widget 原生 Qt 控件，目录/驱动器共用） ====================
   复用主窗口同一套界面语言：范围档 + 平滑曲线（可拖动框选历史）+ 进程/目录/文件标签 + 完整榜单。
   榜单支持滚轮 / 拖动滚动条；单击进程/文件行打开完整窗口直达关联详情，单击目录行打开该目录范围。 */
static void OpenWindow(const QString& scopePath);
static void OpenWindowForFile(const QString& path);
static void OpenWindowForProc(uint32_t progId, const QString& procName);

class DaPanel : public QWidget {
public:
    DaPanel(XjsWindowToken token, QWidget* parent) : QWidget(parent), m_token(token)
    {
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setMouseTracking(true);
        m_chart = new DaMiniChart(this);
        m_chart->onSelect = [this](bool active, int64_t a, int64_t b) {
            m_selActive = active;
            m_selA = a;
            m_selB = b;
            Recompute();
            update();
        };
    }
    XjsWindowToken Token() const { return m_token; }
    void SetScope(const PvScope& s)
    {
        if (s.path != m_scope.path) {
            m_selActive = false; m_selA = m_selB = 0;
            m_scroll[0] = m_scroll[1] = m_scroll[2] = 0;
            m_sbDrag = false;
            m_pointerInList = false;
            m_hovKind = 0; m_hovIdx = -1;
            m_fullValid = false;
            for (int t = 0; t < 3; ++t) std::vector<PvItem>().swap(m_full[t]);
        }
        m_scope = s;
        if (m_chart) {
            m_chart->SetScope(s.path);
            m_chart->SetRange(m_rangeSec);
            m_chart->SetSelection(m_selActive, m_selA, m_selB);
        }
        Recompute();
        update();
    }
    void RefreshNow(void)
    {
        if (!isVisible() || m_scope.path.isEmpty() || g_uiPaused) return;
        std::vector<PvItem> prev[3];
        if (m_pointerInList) {
            prev[0] = m_sum.procs; prev[1] = m_sum.dirs; prev[2] = m_sum.files;
        }
        Recompute();
        if (m_pointerInList) {
            StablePvOrder(m_sum.procs, prev[0]);
            StablePvOrder(m_sum.dirs, prev[1]);
            StablePvOrder(m_sum.files, prev[2]);
        }
        update();
    }
    std::function<void()> onClose;
protected:
    static constexpr int kPanelChartY = 254;
    QRect ChartRect(void) const
    {
        const int pad = 14;
        if (height() < 460) return QRect();
        const int ch = height() >= 640 ? 112 : 88;
        return QRect(pad, kPanelChartY, width() - 2 * pad, ch);
    }
    static constexpr int kListRowH = 22;
    int ListTopY(void) const
    {
        const QRect cr = ChartRect();
        const int vtY = cr.isValid() ? (cr.bottom() + 8) : (kPanelChartY + 4);
        return vtY + 54;                 /* 视图标签 30 + 表头 24 */
    }
    int VisibleRows(void) const
    {
        const int fy = height() - 60;
        return std::max(0, (fy - 10 - ListTopY()) / kListRowH);
    }
    QRect ListArea(void) const
    {
        const int pad = 14;
        return QRect(pad, ListTopY(), (width() - pad - 4) - pad, VisibleRows() * kListRowH);
    }
    const std::vector<PvItem>* Items(void) const
    {
        return (m_tab == 0) ? &m_sum.procs : (m_tab == 1 ? &m_sum.dirs : &m_sum.files);
    }
    int RowCount(void) const { return (int)Items()->size(); }
    int CurScroll(void) const
    {
        return std::clamp(m_scroll[m_tab], 0, std::max(0, RowCount() - VisibleRows()));
    }
    void SetCurScroll(int s)
    {
        m_scroll[m_tab] = std::clamp(s, 0, std::max(0, RowCount() - VisibleRows()));
    }
    ScrollBarG ScrollGeom(void) const
    {
        return CalcScrollBar(ListArea(), RowCount(), VisibleRows(), CurScroll());
    }
    QRect HeaderRect(int key) const
    {
        const int pad = 14;
        const int right = width() - pad;
        const QRect cr = ChartRect();
        const int vtY = cr.isValid() ? (cr.bottom() + 8) : (kPanelChartY + 4);
        const int headY = vtY + 30;
        const int listRight = right - 14;
        const int colW1 = 74, colW2 = 74;
        const int colWrite = listRight - colW1;
        const int colRead = colWrite - colW2;
        if (key == 0) return QRect(pad, headY, std::max(10, colRead - pad), 20);
        if (key == 1) return QRect(colRead, headY, colW2, 20);
        return QRect(colWrite, headY, colW1, 20);
    }
    int HeaderAt(const QPoint& pt) const
    {
        for (int k = 0; k < 3; ++k) if (HeaderRect(k).contains(pt)) return k;
        return -1;
    }
    int RowAt(const QPoint& pt) const
    {
        if (VisibleRows() <= 0 || !ListArea().contains(pt)) return -1;
        const int vi = (pt.y() - ListTopY()) / kListRowH;
        const int idx = CurScroll() + vi;
        return (idx >= 0 && idx < RowCount()) ? idx : -1;
    }
    void Recompute(void)
    {
        if (m_scope.path.isEmpty()) return;
        /* 暂停时保真：保留截断前全量候选集，供暂停期点表头重排（不重查账本/不刷新数值） */
        m_sum = SummarizeScope(m_scope.path, (uint64_t)QDateTime::currentSecsSinceEpoch(),
                               m_rangeSec, m_selActive, m_selA, m_selB,
                               m_sort[0], m_sort[1], m_sort[2], g_uiPaused);
        if (g_uiPaused) {
            m_full[0] = std::move(m_sum.fullProcs);
            m_full[1] = std::move(m_sum.fullDirs);
            m_full[2] = std::move(m_sum.fullFiles);
            m_fullValid = true;
        } else {
            m_fullValid = false;
            for (int t = 0; t < 3; ++t) std::vector<PvItem>().swap(m_full[t]);
        }
    }
    public:
    void OnPauseChanged(void)
    {
        if (m_scope.path.isEmpty()) return;
        m_pointerInList = false;   /* 暂停/恢复都可能由主窗切换，清掉旧悬停锁序，按新状态重排 */
        Recompute();
        update();
    }
protected:
    void ResortFromFrozen(void)
    {
        if (!m_fullValid) return;
        m_sum.procs = m_full[0]; m_sum.dirs = m_full[1]; m_sum.files = m_full[2];
        SortPvList(m_sum.procs, m_sort[0]);
        SortPvList(m_sum.dirs, m_sort[1]);
        SortPvList(m_sum.files, m_sort[2]);
        if (m_sum.procs.size() > 64) m_sum.procs.resize(64);
        if (m_sum.dirs.size() > 64) m_sum.dirs.resize(64);
        if (m_sum.files.size() > 64) m_sum.files.resize(64);
    }
    void resizeEvent(QResizeEvent* e) override
    {
        QWidget::resizeEvent(e);
        if (m_chart) {
            const QRect r = ChartRect();
            if (r.isValid()) { m_chart->setGeometry(r); m_chart->show(); }
            else m_chart->hide();
        }
    }
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent* e) override
    {
        const QPoint pt = e->position().toPoint();
        if (m_chart && !ChartRect().contains(pt)) m_chart->ClearHover();
        if (m_sbDrag) {
            const ScrollBarG sb = ScrollGeom();
            SetCurScroll(ScrollFromThumbY(sb, pt.y(), m_sbGrab, RowCount(), VisibleRows()));
            update();
            return;
        }
        m_pointerInList = ListArea().contains(pt) && !m_sbDrag;
        int hk = 0, hi = -1;
        if (m_closeRect.contains(pt)) hk = 5;
        else if (m_pauseRect.contains(pt)) hk = 6;
        else {
            for (int i = 0; i < 3; ++i) if (m_rangeRects[i].contains(pt)) { hk = 1; hi = i; break; }
            if (hk == 0) for (int i = 0; i < 3; ++i) if (m_viewRects[i].contains(pt)) { hk = 2; hi = i; break; }
            if (hk == 0) {
                const int hh = HeaderAt(pt);
                if (hh >= 0) { hk = 7; hi = hh; }
            }
            if (hk == 0) {
                const ScrollBarG sb = ScrollGeom();
                if (sb.ok && sb.track.contains(pt)) hk = 4;
            }
            if (hk == 0) {
                const int ri = RowAt(pt);
                if (ri >= 0) { hk = 3; hi = ri; }
            }
        }
        if (hk != m_hovKind || hi != m_hovIdx || (hk == 5 && !m_closeHov)) {
            m_hovKind = hk; m_hovIdx = hi; m_closeHov = (hk == 5);
            setCursor(hk != 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
            update();
        }
    }
    void mousePressEvent(QMouseEvent* e) override
    {
        if (e->button() != Qt::LeftButton) { e->accept(); return; }
        const QPoint pt = e->position().toPoint();
        m_pointerInList = false;
        const ScrollBarG sb = ScrollGeom();
        if (sb.ok && sb.track.contains(pt)) {
            m_sbDrag = true;
            m_pointerInList = true;
            if (sb.thumb.contains(pt)) m_sbGrab = pt.y() - sb.thumb.top();
            else {
                m_sbGrab = sb.thumb.height() / 2;
                SetCurScroll(ScrollFromThumbY(sb, pt.y(), m_sbGrab, RowCount(), VisibleRows()));
            }
            m_hovKind = 0; m_hovIdx = -1;
            update();
            return;
        }
        if (m_closeRect.contains(pt) && onClose) { onClose(); return; }
        if (m_pauseRect.contains(pt)) {
            ToggleUiPaused();
            if (!g_uiPaused) RefreshNow();
            if (m_chart) m_chart->update();
            update();
            return;
        }
        for (int i = 0; i < 3; ++i) {
            if (m_rangeRects[i].contains(pt)) {
                static const int kRangeVal[3] = { 60, 600, 3600 };
                m_rangeSec = kRangeVal[i];
                m_selActive = false; m_selA = m_selB = 0;
                m_scroll[0] = m_scroll[1] = m_scroll[2] = 0;
                m_sbDrag = false;
                if (m_chart) { m_chart->SetRange(m_rangeSec); m_chart->SetSelection(false, 0, 0); }
                Recompute();
                update();
                return;
            }
        }
        for (int i = 0; i < 3; ++i) {
            if (m_viewRects[i].contains(pt)) {
                m_tab = i;
                m_hovKind = 0; m_hovIdx = -1;
                update();
                return;
            }
        }
        const int hidx = HeaderAt(pt);
        if (hidx >= 0) {
            ToggleSortState(m_sort[m_tab], hidx, hidx != 0);
            m_scroll[m_tab] = 0;
            m_pointerInList = false;
            m_sbDrag = false;
            m_hovKind = 7; m_hovIdx = hidx;
            if (g_uiPaused && m_fullValid) ResortFromFrozen();
            else Recompute();
            update();
            return;
        }
        const int ri = RowAt(pt);
        if (ri >= 0) {
            const PvItem it = (*Items())[(size_t)ri];
            m_hovKind = 0; m_hovIdx = -1;
            if (m_tab == 0) OpenWindowForProc(it.progId, it.name);
            else if (m_tab == 1) OpenWindow(it.name);
            else OpenWindowForFile(it.name);
            update();
            return;
        }
        e->accept();
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (m_sbDrag) { m_sbDrag = false; update(); }
        QWidget::mouseReleaseEvent(e);
    }
    void wheelEvent(QWheelEvent* e) override
    {
        const QPoint pt = e->position().toPoint();
        if (!ListArea().contains(pt)) { QWidget::wheelEvent(e); return; }
        const int delta = e->angleDelta().y();
        if (delta == 0) { e->accept(); return; }
        const int steps = std::max(1, std::abs(delta) / 120) * (delta > 0 ? -1 : 1) * 3;
        const int before = CurScroll();
        SetCurScroll(before + steps);
        if (CurScroll() != before) {
            m_hovKind = 0; m_hovIdx = -1;
            update();
        }
        e->accept();
    }
    void leaveEvent(QEvent* ev) override
    {
        m_pointerInList = false;
        if (m_chart) m_chart->ClearHover();
        if (m_closeHov || m_hovKind != 0) { m_closeHov = false; m_hovKind = 0; m_hovIdx = -1; update(); }
        QWidget::leaveEvent(ev);
    }
private:
    XjsWindowToken m_token = 0;
    PvScope m_scope;
    ScopeSummary m_sum;
    DaMiniChart* m_chart = nullptr;
    QRect m_closeRect;
    QRect m_pauseRect;
    QRect m_rangeRects[3];
    QRect m_viewRects[3];
    int m_tab = 0;
    int m_rangeSec = 60;
    bool m_selActive = false;
    int64_t m_selA = 0, m_selB = 0;
    int m_hovKind = 0, m_hovIdx = -1;
    bool m_closeHov = false;
    bool m_pointerInList = false;
    int m_scroll[3] = { 0, 0, 0 };
    bool m_sbDrag = false;
    int m_sbGrab = 0;
    SortState m_sort[3];
    std::vector<PvItem> m_full[3];
    bool m_fullValid = false;
};

/* 暂停/恢复时同步预览面板：暂停抓全量冻结集，恢复立即重算（不等下一拍） */
static void OnGlobalPauseChanged(void)
{
    for (auto it = g_pvPanels.begin(); it != g_pvPanels.end(); ++it) {
        if (auto* p = static_cast<DaPanel*>(it.value())) p->OnPauseChanged();
    }
    /* 暂停/恢复可能从预览面板触发，主窗按钮与曲线需立即同步重绘 */
    if (g_hwnd) {
        if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
    }
    RefreshChartView();
}

void DaPanel::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    const int W = width(), H = height();
    FillSkinBackdrop(p, QRect(0, 0, W, H));
    const int pad = 14;
    const int right = W - pad;
    const QFont fTitle = UiFont(14, true);
    const QFont fSmall = UiFont(11);
    const QFont fSub = UiFont(12);
    const QFont fHead = UiFont(10, true);

    /* 头部: 状态圆点 + 标题 + 暂停/继续 + ✕（面板由插件自带头部） */
    m_pauseRect = QRect(W - pad - 22 - 62, 10, 54, 22);
    m_closeRect = QRect(W - pad - 22, 10, 22, 22);
    const int etwSt = g_etwState.load();
    {
        const QColor dot = etwSt == 1 ? g_th.good : (etwSt == 2 ? g_th.warn : (etwSt == 3 ? g_th.bad : g_th.dim));
        p.setPen(Qt::NoPen);
        p.setBrush(dot);
        p.drawEllipse(QPointF(pad + 5.0, 22.0), 3.5, 3.5);
    }
    DrawTextAt(p, QRectF(pad + 14, 8, W - pad - 14 - 90, 28), Qt::AlignLeft, fTitle, g_th.text,
               Elide(fTitle, QStringLiteral("磁盘活动"), W - pad - 14 - 90, Qt::ElideRight));
    {
        const bool on = g_uiPaused;
        const bool ph = (m_hovKind == 6);
        const QColor bg = on ? QColor(g_th.accent.red(), g_th.accent.green(), g_th.accent.blue(), 70)
                             : (ph ? g_th.hover : g_th.panel);
        RoundBox(p, m_pauseRect, bg, on ? g_th.accent : g_th.line, 11.0);
        DrawTextAt(p, m_pauseRect, Qt::AlignCenter, UiFont(10), on ? g_th.text : g_th.dim,
                   on ? QStringLiteral("▶ 继续") : QStringLiteral("Ⅱ 暂停"));
    }
    if (m_closeHov) RoundBox(p, m_closeRect, g_th.hover, g_th.line, 6.0);
    p.setPen(QPen(m_closeHov ? g_th.text : g_th.dim, 1.4));
    p.drawLine(QPointF(m_closeRect.left() + 7, m_closeRect.top() + 7),
               QPointF(m_closeRect.right() - 7, m_closeRect.bottom() - 7));
    p.drawLine(QPointF(m_closeRect.right() - 7, m_closeRect.top() + 7),
               QPointF(m_closeRect.left() + 7, m_closeRect.bottom() - 7));

    /* 状态行（同主窗口：ETW 实时状态点 + 文案） */
    {
        QColor stCol = g_th.dim;
        QString stTxt;
        if (etwSt == 1) { stCol = g_th.good; stTxt = QStringLiteral("正在监控 · ETW 实时"); }
        else if (etwSt == 2) { stCol = g_th.warn; stTxt = QStringLiteral("需要管理员权限才能开启 ETW 监控"); }
        else if (etwSt == 3) { stCol = g_th.bad; stTxt = QStringLiteral("监控启动失败"); }
        else { stTxt = QStringLiteral("正在启动 ETW 监控…"); }
        DrawDashDot(p, QPointF(pad + 4, 44), 3.2, stCol);
        DrawTextAt(p, QRectF(pad + 14, 34, W - 2 * pad - 14, 20), Qt::AlignLeft, fSmall, g_th.dim,
                   Elide(fSmall, stTxt, W - 2 * pad - 14, Qt::ElideRight));
    }
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(pad, 58, right, 58);

    int y = 64;
    DrawTextAt(p, QRectF(pad, y, 80, 16), Qt::AlignLeft, fSmall, g_th.dim,
               m_scope.isDrive ? QStringLiteral("驱动器") : QStringLiteral("目录"));
    y += 16;
    DrawTextAt(p, QRectF(pad, y, W - 2 * pad, 22), Qt::AlignLeft, fTitle, g_th.text,
               Elide(fTitle, m_scope.path, W - 2 * pad, Qt::ElideMiddle));
    y += 30;

    /* 概况带: 读取 / 写入两张卡片（大号等宽数字 + 顶部量程线，与主窗同色系） */
    const qreal gap = 8.0;
    const qreal cardW = (W - 2 * pad - gap) / 2.0;
    const qreal cardH = 56.0;
    for (int k = 0; k < 2; ++k) {
        const QRectF cr(pad + k * (cardW + gap), y, cardW, cardH);
        const QColor col = k == 0 ? g_th.read : g_th.write;
        RoundBox(p, cr, g_th.panel, g_th.line, 8.0);
        QColor cl = col; cl.setAlpha(110);
        p.setPen(QPen(cl, 1.0));
        p.drawLine(QPointF(cr.left() + 9, cr.top() + 0.5), QPointF(cr.right() - 9, cr.top() + 0.5));
        DrawDashDot(p, QPointF(cr.left() + 12, cr.top() + 14), 2.8, col);
        DrawTextAt(p, QRectF(cr.left() + 18, cr.top() + 5, cr.width() - 26, 16), Qt::AlignLeft, fSmall, g_th.dim,
                   k == 0 ? QStringLiteral("读取") : QStringLiteral("写入"));
        DrawTextAt(p, QRectF(cr.left() + 9, cr.top() + 23, cr.width() - 18, 28), Qt::AlignLeft, NumFont(20, true), col,
                   FmtRate(k == 0 ? m_sum.rateRd : m_sum.rateWr));
    }
    y += 66;

    const QString rangeName = m_rangeSec == 60 ? QStringLiteral("近 1 分钟")
                              : (m_rangeSec == 600 ? QStringLiteral("近 10 分钟") : QStringLiteral("近 1 小时"));
    QString statsPrefix = rangeName;
    if (m_selActive && m_selB >= m_selA) {
        statsPrefix = QStringLiteral("已选 ") +
                      QDateTime::fromSecsSinceEpoch(m_selA).toString(QStringLiteral("HH:mm:ss")) +
                      QStringLiteral("–") +
                      QDateTime::fromSecsSinceEpoch(m_selB).toString(QStringLiteral("HH:mm:ss"));
    }
    DrawTextAt(p, QRectF(pad, y, W - 2 * pad, 18), Qt::AlignLeft, fSmall, g_th.dim,
               Elide(fSmall, statsPrefix + QStringLiteral("  读 ") + FmtBytes(m_sum.rd) + QStringLiteral(" · 写 ") + FmtBytes(m_sum.wr),
                     W - 2 * pad, Qt::ElideRight));
    y += 18;
    DrawTextAt(p, QRectF(pad, y, W - 2 * pad, 18), Qt::AlignLeft, fSmall, g_th.dim,
               QStringLiteral("新建 ") + QString::number(m_sum.cr) + QStringLiteral("   删除 ") + QString::number(m_sum.del) +
               QStringLiteral("   改名 ") + QString::number(m_sum.ren));
    y += 24;
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(pad, y - 4, right, y - 4);

    /* 范围标签（同主窗口 1 分钟 / 10 分钟 / 1 小时） */
    static const char* kRangeTxt[3] = { "1 分钟", "10 分钟", "1 小时" };
    static const int kRangeVal[3] = { 60, 600, 3600 };
    const int rtY = 228;
    for (int i = 0; i < 3; ++i) {
        m_rangeRects[i] = QRect(pad + i * 78, rtY, 72, 24);
        const bool on = (m_rangeSec == kRangeVal[i]);
        const bool hov = (m_hovKind == 1 && m_hovIdx == i);
        RoundBox(p, m_rangeRects[i], on ? g_th.accent : (hov ? g_th.hover : g_th.panel),
                 on ? g_th.accent : g_th.line, 12.0);
        DrawTextAt(p, m_rangeRects[i], Qt::AlignCenter, fSmall, on ? g_th.onAccent : g_th.dim,
                   QString::fromUtf8(kRangeTxt[i]));
    }

    /* 平滑曲线（子控件自己重画，可拖动框选历史） */
    const QRect chartRc = ChartRect();
    if (chartRc.isValid()) {
        if (m_chart) {
            if (m_chart->geometry() != chartRc) m_chart->setGeometry(chartRc);
            if (!m_chart->isVisible()) m_chart->show();
        }
    }

    /* 视图标签（同主窗口：进程 / 目录 / 文件） */
    static const char* kViewTxt[3] = { "进程", "目录", "文件" };
    const int vtY = ChartRect().isValid() ? (chartRc.bottom() + 8) : (kPanelChartY + 4);
    for (int i = 0; i < 3; ++i) {
        m_viewRects[i] = QRect(pad + i * 62, vtY, 58, 26);
        const bool on = (m_tab == i);
        const bool hov = (m_hovKind == 2 && m_hovIdx == i);
        DrawTextAt(p, m_viewRects[i], Qt::AlignCenter, fSub, on ? g_th.accent : (hov ? g_th.text : g_th.dim),
                   QString::fromUtf8(kViewTxt[i]));
        if (on) {
            p.setPen(QPen(g_th.accent, 2.0));
            p.drawLine(QPointF(m_viewRects[i].left() + 6, m_viewRects[i].bottom() - 1),
                       QPointF(m_viewRects[i].right() - 6, m_viewRects[i].bottom() - 1));
        }
    }

    /* 列表表头与行（同主窗口榜单，窄版列布局；右侧留滚动条位） */
    const int headY = vtY + 30;
    const int listTop = ListTopY();
    const int rowH = kListRowH;
    const int fy = H - 60;
    const int maxRows = VisibleRows();
    const int scroll = CurScroll();
    const int listRight = right - 14;            /* 内容右边界；再往右是滚动条 */
    const int colW1 = 74;                       /* 右列宽度 */
    const int colW2 = 74;
    const int colWrite = listRight - colW1;     /* 写入列左边界 */
    const int colRead = colWrite - colW2;       /* 读取列左边界 */
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(pad, headY + 20, right, headY + 20);
    {
        const SortState& st = m_sort[m_tab];
        auto drawHead = [&](int key, const QString& base, const QColor& baseCol, Qt::Alignment align) {
            QRect hr;
            if (key == 0) hr = QRect(pad + 20, headY, std::max(10, colRead - pad - 20), 20);   /* 与行内名称文字同起点 */
            else if (key == 1) hr = QRect(colRead, headY, colW2, 20);
            else hr = QRect(colWrite, headY, colW1, 20);
            const bool active = (st.col == key);
            const bool hov = (m_hovKind == 7 && m_hovIdx == key);
            QColor hb = g_th.accent; hb.setAlpha(active ? (hov ? 42 : 18) : 28);
            PaintHeaderCell(p, hr, align, fHead, active ? g_th.accent : (hov ? g_th.text : baseCol),
                            hb, active || hov, base, active, st.desc);
        };
        const QString nmHead = m_tab == 0 ? QStringLiteral("进程")
                                          : (m_tab == 1 ? QStringLiteral("目录") : QStringLiteral("文件"));
        drawHead(0, nmHead, g_th.dim, Qt::AlignLeft);
        drawHead(1, QStringLiteral("读取"), g_th.read, Qt::AlignRight);
        drawHead(2, QStringLiteral("写入"), g_th.write, Qt::AlignRight);
    }
    const std::vector<PvItem>* items = Items();
    if (items->empty()) {
        DrawTextAt(p, QRectF(pad, listTop + 6, W - 2 * pad, 26), Qt::AlignLeft, fSub, g_th.dim,
                   m_selActive ? QStringLiteral("选区内此范围没有记录")
                               : (m_tab == 0 ? QStringLiteral("此范围内暂无进程读写记录")
                                             : (m_tab == 1 ? QStringLiteral("此范围内暂无目录读写记录")
                                                           : QStringLiteral("此范围内暂无文件读写记录"))));
    }
    const int show = std::max(0, std::min((int)items->size() - scroll, maxRows));
    const QFont fNum = NumFont(11);
    for (int vi = 0; vi < show; ++vi) {
        const int i = scroll + vi;
        const qreal ry = (qreal)(listTop + vi * rowH);
        if (m_hovKind == 3 && m_hovIdx == i) {
            DrawRowHoverPill(p, RowHoverRect(pad - 5, ry, W - 2 * pad + 10, rowH), 5.0);
        }
        const PvItem& it = (*items)[(size_t)i];
        const int iconGap = 20;
        const int nameW = colRead - pad - 8 - iconGap;
        const int rowCy = (int)ry + rowH / 2;
        QString disp = it.name;
        if (m_tab == 0) {
            QString pn = it.name;
            const int pidPos = pn.lastIndexOf(QStringLiteral("  ("));
            if (pidPos > 0) pn = pn.left(pidPos);
            pn = pn.trimmed();
            DrawProcessIconAt(p, pad, rowCy, pn);
            if (it.pid != 0) {
                /* 预览面板窄条也带 PID：同名多进程（如多个 msedge.exe）能区分，点行直达的是哪个进程也明确 */
                const QString pidTxt = QStringLiteral("  (") + QString::number(it.pid) + QLatin1Char(')');
                const int pidW = QFontMetrics(fSub).horizontalAdvance(pidTxt);
                disp = Elide(fSub, it.name, std::max(24, nameW - pidW), Qt::ElideRight) + pidTxt;
            } else {
                disp = Elide(fSub, it.name, nameW, Qt::ElideRight);
            }
        } else if (m_tab == 1) {
            DrawFolderIconAt(p, pad, rowCy);
            disp = Elide(fSub, it.name, nameW, Qt::ElideMiddle);
        } else {
            DrawFileIconAt(p, pad, rowCy, it.name);
            disp = Elide(fSub, it.name, nameW, Qt::ElideMiddle);
        }
        DrawTextAt(p, QRectF(pad + iconGap, ry, nameW, rowH), Qt::AlignLeft, fSub, g_th.text, disp);
        DrawTextAt(p, QRectF(colRead, ry, colW2, rowH), Qt::AlignRight, fNum,
                   it.rd ? g_th.read : g_th.dim, FmtBytes(it.rd));
        DrawTextAt(p, QRectF(colWrite, ry, colW1, rowH), Qt::AlignRight, fNum,
                   it.wr ? g_th.write : g_th.dim, FmtBytes(it.wr));
    }
    DrawScrollBar(p, ScrollGeom(), m_sbDrag || m_hovKind == 4);

    /* 页脚: 引擎只读状态 + 提示 */
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(pad, fy - 10, right, fy - 10);
    DrawTextAt(p, QRectF(pad, fy, W - 2 * pad, 18), Qt::AlignLeft, fSmall, g_th.dim,
               Elide(fSmall, QStringLiteral("引擎  ") + m_scope.engText, W - 2 * pad, Qt::ElideRight));
    const QString hint = m_selActive
        ? QStringLiteral("单击曲线清除选区 · 点表头排序 · 单击进程/文件看详情")
        : (m_sort[m_tab].col >= 0
            ? QStringLiteral("点表头切升降序 · 同列三击复位 · 点行看详情")
            : QStringLiteral("滚轮/拖动滚动条 · 点表头排序 · 单击进程/文件看详情"));
    DrawTextAt(p, QRectF(pad, fy + 20, W - 2 * pad, 18), Qt::AlignLeft, fSmall, g_th.dim,
               Elide(fSmall, hint, W - 2 * pad, Qt::ElideRight));
}

/* ---- 面板生命周期（全部 UI 线程） ---- */
static void SyncPreviewRecordingFlag(void)
{
    /* 只统计真正挂着的接管面板；文本回落预览的 requestId 生命周期宿主没有关闭回调, 不拿它维持后台开关 */
    g_previewOpen.store(!g_pvPanels.isEmpty(), std::memory_order_relaxed);
}
static DaPanel* PanelOf(XjsWindowToken token)
{
    return static_cast<DaPanel*>(g_pvPanels.value(token, nullptr));
}

static void CreatePanelForWindow(XjsWindowToken token)
{
    if (PanelOf(token) || !g_panelApi || !g_panelApi->Get) return;
    QWidget* container = static_cast<QWidget*>(g_panelApi->Get(g_ctx, token));
    if (!container) return;
    QVBoxLayout* lay = qobject_cast<QVBoxLayout*>(container->layout());
    if (!lay) {
        lay = new QVBoxLayout(container);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(0);
    }
    ApplySkin();                      /* 预览面板可能先于主窗出现：先取当前皮肤，避免沿用默认暗色 */
    auto* panel = new DaPanel(token, container);
    /* 延迟到事件循环关闭: 避免在自身 mousePressEvent 栈内同步销毁自己 */
    panel->onClose = [token]() {
        QTimer::singleShot(0, [token]() {
            if (g_host && g_ctx) g_host->PanelClose(g_ctx, token);
        });
    };
    lay->addWidget(panel);
    panel->show();
    g_pvPanels.insert(token, panel);
    auto it = g_pvScopes.find(token);
    if (it != g_pvScopes.end()) panel->SetScope(*it);
    SyncPreviewRecordingFlag();
}

/* 同步销毁本插件挂在宿主容器里的控件（DLL 卸载前必须先删干净） */
static void DestroyPanelWidget(XjsWindowToken token)
{
    QWidget* w = g_pvPanels.take(token);
    g_pvScopes.remove(token);     /* 容器已销毁/接管结束：对应预览范围一并失效, 防止遗留项让定时器空转 */
    if (w) delete w;
    SyncPreviewRecordingFlag();
}

static void ClosePanelFor(XjsWindowToken token)
{
    if (!g_host || !g_ctx) { DestroyPanelWidget(token); return; }
    if (g_pvPanels.contains(token)) {
        g_host->PanelClose(g_ctx, token);       /* 宿主派发 CLOSE → DestroyPanelWidget */
        DestroyPanelWidget(token);              /* 兜底: 宿主未回调 CLOSE 也不把控件留给已卸载 DLL */
    }
}

static void CloseAllPreviewPanels(void)
{
    const QList<XjsWindowToken> toks = g_pvPanels.keys();
    for (XjsWindowToken t : toks) ClosePanelFor(t);
    g_pvScopes.clear();
    SyncPreviewRecordingFlag();
}

static void StopPreviewState(void)
{
    CloseAllPreviewPanels();
    if (g_pvTimer) g_pvTimer->stop();
}

static void TickPreviewPanels(void)
{
    if (g_uiPaused) return;
    if (g_pvPanels.isEmpty() && g_pvScopes.isEmpty()) {
        if (g_pvTimer) g_pvTimer->stop();
        return;
    }
    const uint64_t nowSec = (uint64_t)QDateTime::currentSecsSinceEpoch();
    for (auto it = g_pvPanels.begin(); it != g_pvPanels.end(); ++it) {
        if (auto* p = static_cast<DaPanel*>(it.value())) p->RefreshNow();
    }
    for (auto it = g_pvScopes.begin(); it != g_pvScopes.end(); ++it) {
        PvScope& sc = it.value();
        if (!sc.textMode || !g_host || !g_host->PreviewDeliverText) continue;
        const QString txt = FormatScopeText(sc, SummarizeScope(sc.path, nowSec));
        if (txt == sc.lastText) continue;
        sc.lastText = txt;
        const QByteArray u8 = txt.toUtf8();
        g_host->PreviewDeliverText(g_ctx, sc.requestId, u8.constData());
    }
}

/* 打开/切到本窗的预览面板；返回 true = 已用面板接管 */
static bool OpenPanelPreview(XjsWindowToken window, const PvScope& scope)
{
    if (!g_host || !g_host->PanelOpen || !g_panelApi || !g_panelApi->Get) return false;
    g_pvScopes.insert(window, scope);
    if (DaPanel* p = PanelOf(window)) {
        p->SetScope(scope);
        if (g_pvTimer) g_pvTimer->start(1000);
        SyncPreviewRecordingFlag();
        return true;
    }
    const int rc = g_host->PanelOpen(g_ctx, window);   /* 宿主派发 OPEN → CreatePanelForWindow */
    if (rc != XJS_PLUGIN_OK || !PanelOf(window)) {
        if (rc == XJS_PLUGIN_OK) g_host->PanelClose(g_ctx, window);
        g_pvScopes.remove(window);
        SyncPreviewRecordingFlag();
        return false;
    }
    if (DaPanel* p2 = PanelOf(window)) p2->SetScope(scope);
    if (g_pvTimer) g_pvTimer->start(1000);
    SyncPreviewRecordingFlag();
    return true;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnPanelEvent(
    XjsPluginCtx* ctx, XjsWindowToken window, const XjsPanelEvent* ev)
{
    (void)ctx;
    if (!ev) return;
    if (ev->type == XJS_PANEL_OPEN) {
        CreatePanelForWindow(window);
    } else if (ev->type == XJS_PANEL_CLOSE) {
        DestroyPanelWidget(window);                 /* 宿主随后销毁容器; 这里先删子控件 */
    } else if (ev->type == XJS_PANEL_RESIZE) {
        if (DaPanel* p = PanelOf(window)) p->RefreshNow();
    }
}

/* 选中目标: 目录/驱动器 → 本窗预览面板接管（读写信息）; 普通文件 → 返回 0 回落宿主内置预览 */
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_OnPreview(
    XjsPluginCtx* ctx, int requestId, XjsWindowToken window, int fileId)
{
    (void)ctx;
    if (!g_host || fileId < 0) return 0;
    xjs_engine* eng = xjs_GetDefaultEngine();
    if (!eng) return 0;
    QString path;
    bool isDrive = false, isDir = false;
    if (!xjs_Lock(eng, TRUE)) return 0;
    const BOOL valid = xjs_db_IsFileIdValid(eng, fileId);
    const BOOL dir = xjs_db_IsDir(eng, fileId);
    if (valid || dir) {
        const char* p = xjs_db_GetPath(eng, fileId);
        if (p && *p) path = CanonPath(QString::fromUtf8(p));
        isDir = dir != FALSE || (valid && path.endsWith(QLatin1Char(':')));
        if (path.isEmpty() && isDir) {
            /* 盘符根行取不到路径文本时用盘符字符兜底 */
            const char dl = xjs_db_GetDriveLetter(eng, fileId);
            if (dl) path = QString(QChar(dl)) + QLatin1Char(':');
        }
        isDrive = isDir && path.size() == 2 && path[1] == QLatin1Char(':');
    }
    xjs_Unlock(eng, TRUE);
    if (path.isEmpty() || !isDir) return 0;        /* 普通文件不接管 */

    PvScope sc;
    sc.fileId = fileId;
    sc.isDrive = isDrive;
    sc.requestId = requestId;
    sc.path = path;
    sc.engText = QueryEngineText(path);

    if (OpenPanelPreview(window, sc)) return 1;

    /* 退回文本交付: 只有目录能显示（宿主对驱动器行固定画内置盘卡） */
    if (!isDrive && g_host->PreviewDeliverText) {
        sc.textMode = true;
        sc.lastText = FormatScopeText(sc, SummarizeScope(sc.path, (uint64_t)QDateTime::currentSecsSinceEpoch()));
        const QByteArray u8 = sc.lastText.toUtf8();
        g_pvScopes.insert(window, sc);
        g_host->PreviewDeliverText(g_ctx, requestId, u8.constData());
        if (g_pvTimer) g_pvTimer->start(1000);
        SyncPreviewRecordingFlag();
        return 1;
    }
    return 0;
}

static void DrawDashDot(QPainter& p, const QPointF& c, qreal r, const QColor& col)
{
    p.setPen(Qt::NoPen);
    p.setBrush(col);
    p.drawEllipse(c, r, r);
}

/* ==================== 曲线子控件（独立重画，低开销 ≈30fps） ====================
   数据仍按秒采集/入环；曲线在独立子控件里按真实时间连续滚动：
   显示时刻延迟 0.5 秒，最右端用「上一完整桶 → 当前桶实时累计」做线性插值收尾
   （到整秒边界时数值连续衔接），于是按秒的数据在屏幕上连续丝滑地画出来。
   每帧只重画本控件区域（约 1090×152），不触发整窗重绘，CPU 占用很低。 */
static constexpr int kChartDelayMs = 500;
static constexpr int kChartFrameMs = 33;      /* ≈30fps */

static bool g_chartDrag = false;

class DaChartView : public QWidget {
public:
    explicit DaChartView(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);   /* 鼠标事件由父窗统一处理（含框选历史区间） */
        m_timer = new QTimer(this);
        m_timer->setInterval(kChartFrameMs);
        connect(m_timer, &QTimer::timeout, this, [this]() {
            if (isVisible() && !g_uiPaused) update();          /* 只重画本控件 */
        });
    }
protected:
    void showEvent(QShowEvent* e) override { QWidget::showEvent(e); if (m_timer) m_timer->start(kChartFrameMs); }
    void hideEvent(QHideEvent* e) override { QWidget::hideEvent(e); if (m_timer) m_timer->stop(); }
    void paintEvent(QPaintEvent*) override;
private:
    QTimer* m_timer = nullptr;
    double m_ceil = 0.0;
    qint64 m_ceilMs = 0;
};

void DaChartView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    const int W = width(), H = height();
    FillSkinBackdropAligned(p, this, QRect(0, 0, W, H));

    const QFont fLeg = UiFont(10);
    const QFont fSmall = UiFont(11);
    const QFont fTiny = UiFont(9);
    const QFont fSub = UiFont(12);
    const QFont fBigNum = NumFont(21, true);

    const qreal cardW = (W - 30) / 2.0;
    const QRectF cards[2] = { QRectF(10, 3, cardW, 68), QRectF(10 + cardW + 10, 3, cardW, 68) };
    const QRectF panel(0.5, 78.5, W - 1.0, H - 79.0);
    RoundBox(p, panel, g_th.panel, g_th.line, 10.0);
    const QRectF plot(14.0, 105.0, W - 28.0, H - 105.0 - 22.0);
    const QString timeFmt = (g_rangeSec > 3600) ? QStringLiteral("MM-dd HH:mm") : QStringLiteral("HH:mm:ss");

    /* 取数: 右缘显示时刻 = 现在(或暂停冻结时刻) - 0.5s；
       桶宽: 1 秒(1/10 分钟档) / 10 秒(1 小时档) / 1 分钟(6 小时档) / 4 分钟(24 小时档, 聚合到 360 点) */
    const qint64 nowMs = ChartNowMs();
    const double tDisp = (double)(nowMs - kChartDelayMs);
    const double spanMs = (double)g_rangeSec * 1000.0;
    const double tLeft = tDisp - spanMs;
    const int64_t unitMs = (g_rangeSec <= 600) ? 1000
                         : (g_rangeSec <= 3600 ? 10000
                         : (g_rangeSec <= 21600 ? 60000 : 240000));
    const bool minMode = (unitMs >= 60000);
    const uint64_t unitMin = minMode ? (uint64_t)(unitMs / 60000) : 0;
    const int64_t bStart = (int64_t)std::floor(tLeft / (double)unitMs);
    const int64_t bEnd = (int64_t)std::floor(tDisp / (double)unitMs);
    const double frac = (tDisp - (double)bEnd * (double)unitMs) / (double)unitMs;

    std::vector<double> tms, rv, wv;
    std::vector<uint8_t> alive;
    tms.reserve((size_t)(bEnd - bStart + 3));
    rv.reserve(tms.capacity());
    wv.reserve(tms.capacity());
    alive.reserve(tms.capacity());
    double vmaxData = 0.0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto bucketVal = [&](bool rd, int64_t b) -> double {
            if (b < 0) return 0.0;
            if (minMode) {
                const uint64_t m0 = (uint64_t)b * unitMin;
                return (double)g_sysMin.Sum(rd, m0, unitMin) / (double)(unitMin * 60);
            }
            if (unitMs == 1000) return (double)g_sysFine.Val(rd, (uint64_t)b);
            const uint64_t g = (uint64_t)b * 10;
            return (double)g_sysFine.Sum(rd, g, 10) / 10.0;
        };
        auto bucketAlive = [&](int64_t b) -> bool {
            if (b < 0) return false;
            if (minMode) {
                const uint64_t m0 = (uint64_t)b * unitMin;
                for (uint64_t k = 0; k < unitMin; ++k) if (IsAliveMinute(m0 + k)) return true;
                return false;
            }
            if (unitMs == 1000) return IsAliveSec((uint64_t)b);
            const uint64_t g = (uint64_t)b * 10;
            for (int k = 0; k < 10; ++k) if (IsAliveSec(g + (uint64_t)k)) return true;
            return false;
        };
        auto pushPt = [&](double t, double r, double w, bool ok) {
            tms.push_back(t);
            rv.push_back(r); wv.push_back(w);
            alive.push_back(ok ? 1 : 0);
            if (ok) vmaxData = std::max(vmaxData, std::max(r, w));
        };
        for (int64_t b = bStart; b <= bEnd - 1; ++b) {
            const double r = bucketVal(true, b), w = bucketVal(false, b);
            /* 整桶无效 = 未采样；整桶有效但值为 0 = 磁盘空闲 */
            pushPt(((double)b + 0.5) * (double)unitMs, r, w, bucketAlive(b));
        }
        const double rTail = (1.0 - frac) * bucketVal(true, bEnd - 1) + frac * bucketVal(true, bEnd);
        const double wTail = (1.0 - frac) * bucketVal(false, bEnd - 1) + frac * bucketVal(false, bEnd);
        pushPt(tDisp, rTail, wTail, bucketAlive(bEnd) || bucketAlive(bEnd - 1));
    }

    /* 量程上限缓动 + 有效分段（缺测/睡眠处断开） */
    const double targetCeil = vmaxData > 0.0 ? NiceCeiling(vmaxData * 1.12) : 1.0;
    m_ceil = EaseCeiling(m_ceil, targetCeil, nowMs, &m_ceilMs);
    const double ceilV = std::max(m_ceil, vmaxData > 0.0 ? vmaxData * 1.001 : 1.0);
    std::vector<std::pair<int, int>> segs;
    for (int i = 0; i < (int)alive.size();) {
        if (!alive[(size_t)i]) { ++i; continue; }
        int j = i;
        while (j + 1 < (int)alive.size() && alive[(size_t)(j + 1)]) ++j;
        if (j > i) segs.push_back({ i, j });
        i = j + 1;
    }
    auto mapX = [&](const QRectF& r, double t) -> qreal {
        return r.left() + r.width() * (qreal)((t - tLeft) / spanMs);
    };
    const qreal baseY = plot.bottom(), ph = plot.height();
    const size_t n = tms.size();
    std::vector<qreal> px(n), pyr(n), pyw(n);
    for (size_t i = 0; i < n; ++i) {
        px[i] = mapX(plot, tms[i]);
        pyr[i] = baseY - ph * (qreal)rv[i] / (qreal)ceilV;
        pyw[i] = baseY - ph * (qreal)wv[i] / (qreal)ceilV;
    }

    /* ---- 概况带双卡片：读取 / 写入（大号等宽读数 + 渐变 sparkline + 顶部量程线） ---- */
    const uint64_t rates[2] = { g_rateRd, g_rateWr };
    const QColor cols[2] = { g_th.read, g_th.write };
    for (int k = 0; k < 2; ++k) {
        const QRectF& cr = cards[k];
        const QColor col = cols[k];
        const bool focused = (g_focusMode == k + 1);
        const bool hovCard = (g_hoverKind == (k == 0 ? 11 : 12));
        RoundBox(p, cr, g_th.panel, g_th.line, 10.0);
        if (focused || hovCard) {
            QColor bd = col; bd.setAlpha(focused ? 220 : 140);
            p.setPen(QPen(bd, focused ? 1.8 : 1.2));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(cr.adjusted(0.5, 0.5, -0.5, -0.5), 10.0, 10.0);
        }
        QColor cl = col; cl.setAlpha(115);
        p.setPen(QPen(cl, 1.0));
        p.drawLine(QPointF(cr.left() + 10, cr.top() + 0.5), QPointF(cr.right() - 10, cr.top() + 0.5));

        /* 卡片内渐隐曲线 */
        const QRectF cplot(cr.left() + 8, cr.top() + 26, cr.width() - 16, cr.height() - 26 - 5);
        if (!segs.empty()) {
            std::vector<qreal> cxs(n), cy(n);
            for (size_t i = 0; i < n; ++i) {
                cxs[i] = mapX(cplot, tms[i]);
                const double val = k == 0 ? rv[i] : wv[i];
                cy[i] = cplot.bottom() - cplot.height() * (qreal)val / (qreal)ceilV;
            }
            QPainterPath line, fillAll;
            for (const auto& sg : segs) {
                AppendMonotonePath(line, cxs, cy, sg.first, sg.second);
                QPainterPath fill;
                AppendMonotonePath(fill, cxs, cy, sg.first, sg.second);
                fill.lineTo(cxs[(size_t)sg.second], cplot.bottom());
                fill.lineTo(cxs[(size_t)sg.first], cplot.bottom());
                fill.closeSubpath();
                fillAll.addPath(fill);
            }
            p.save();
            QPainterPath clip; clip.addRoundedRect(cr.adjusted(1, 1, -1, -1), 9.0, 9.0);
            p.setClipPath(clip);
            QLinearGradient fg(0, cplot.top(), 0, cplot.bottom());
            QColor ft = col; ft.setAlpha(70);
            QColor fb = col; fb.setAlpha(2);
            fg.setColorAt(0.0, ft); fg.setColorAt(1.0, fb);
            p.setPen(Qt::NoPen); p.setBrush(fg); p.drawPath(fillAll);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(col, 1.5)); p.drawPath(line);
            p.restore();
        }
        /* 标签 + 上限 + 大号当前速率（曲线在文字下方） */
        DrawDashDot(p, QPointF(cr.left() + 14, cr.top() + 14), 3.0, col);
        DrawTextAt(p, QRectF(cr.left() + 22, cr.top() + 5, 56, 18), Qt::AlignLeft, fSmall, g_th.dim,
                   k == 0 ? QStringLiteral("读取") : QStringLiteral("写入"));
        DrawTextAt(p, QRectF(cr.right() - 128, cr.top() + 5, 118, 18), Qt::AlignRight, fTiny, g_th.dim,
                   QStringLiteral("上限 ") + FmtRate((uint64_t)ceilV));
        DrawTextAt(p, QRectF(cr.left() + 12, cr.top() + 22, cr.width() - 24, 30), Qt::AlignLeft, fBigNum, col,
                   FmtRate(rates[k]));
    }

    /* ---- 主曲线面板 ---- */
    /* 图例 + 选区/提示 + 量程 */
    DrawDashDot(p, QPointF(16, 92), 3.0, g_th.read);
    DrawTextAt(p, QRectF(23, 80, 48, 24), Qt::AlignLeft, fLeg, g_th.dim, QStringLiteral("读取"));
    DrawDashDot(p, QPointF(66, 92), 3.0, g_th.write);
    DrawTextAt(p, QRectF(73, 80, 48, 24), Qt::AlignLeft, fLeg, g_th.dim, QStringLiteral("写入"));
    DrawTextAt(p, QRectF(W - 152, 80, 138, 24), Qt::AlignRight, fLeg, g_th.dim,
               QStringLiteral("上限 ") + FmtRate((uint64_t)ceilV));
    if (g_selActive && g_selB >= g_selA) {
        const int64_t dur = g_selB - g_selA + 1;
        QString dtxt;
        if (dur < 60) dtxt = QString::number(dur) + QStringLiteral(" 秒");
        else if (dur < 3600) dtxt = QString::number(dur / 60) + QStringLiteral(" 分 ") + QString::number(dur % 60) + QStringLiteral(" 秒");
        else dtxt = QString::number(dur / 3600) + QStringLiteral(" 小时 ") + QString::number((dur % 3600) / 60) + QStringLiteral(" 分");
        const QString txt = QStringLiteral("已选 ") +
                            QDateTime::fromSecsSinceEpoch(g_selA).toString(timeFmt) +
                            QStringLiteral(" – ") +
                            QDateTime::fromSecsSinceEpoch(g_selB).toString(timeFmt) +
                            QStringLiteral("（") + dtxt + QStringLiteral("）· 单击清除");
        DrawTextAt(p, QRectF(128, 80, W - 128 - 158, 24), Qt::AlignCenter, fSmall, g_th.accent,
                   Elide(fSmall, txt, W - 128 - 158, Qt::ElideMiddle));
    } else {
        DrawTextAt(p, QRectF(128, 80, W - 128 - 158, 24), Qt::AlignCenter, fSmall, g_th.dim,
                   QStringLiteral("拖动框选时间段查看历史 · 点卡片聚焦读/写"));
    }

    /* 网格 + 顶线 */
    QColor grid = g_th.line; grid.setAlpha(125);
    p.setPen(QPen(grid, 1.0));
    for (int i = 1; i < 3; ++i) {
        const qreal gy = plot.top() + plot.height() * (qreal)i / 2.0;
        p.drawLine(QPointF(plot.left(), gy), QPointF(plot.right(), gy));
    }
    QColor ceilLine = g_th.read; ceilLine.setAlpha(70);
    p.setPen(QPen(ceilLine, 1.0));
    p.drawLine(QPointF(plot.left(), plot.top()), QPointF(plot.right(), plot.top()));

    /* 缺测斜纹（未采样/睡眠/挂起时段留白） */
    p.save();
    p.setClipRect(plot);
    for (int i = 0; i < (int)alive.size();) {
        if (alive[(size_t)i]) { ++i; continue; }
        int j = i;
        while (j + 1 < (int)alive.size() && !alive[(size_t)(j + 1)]) ++j;
        qreal x0 = px[(size_t)i] - (i > 0 ? (px[(size_t)i] - px[(size_t)(i - 1)]) / 2.0 : 0.0);
        qreal x1 = px[(size_t)j] + (j + 1 < (int)px.size() ? (px[(size_t)(j + 1)] - px[(size_t)j]) / 2.0 : 0.0);
        x0 = std::max(x0, plot.left()); x1 = std::min(x1, plot.right());
        if (x1 > x0) {
            QColor hc = g_th.dim; hc.setAlpha(26);
            p.fillRect(QRectF(x0, plot.top(), x1 - x0, plot.height()), QBrush(hc, Qt::BDiagPattern));
        }
        i = j + 1;
    }
    p.restore();

    /* 曲线 + 读取渐变填充 */
    if (!segs.empty()) {
        QPainterPath pr, pw, fillR;
        for (const auto& sg : segs) {
            AppendMonotonePath(pr, px, pyr, sg.first, sg.second);
            AppendMonotonePath(pw, px, pyw, sg.first, sg.second);
            QPainterPath segFill;
            AppendMonotonePath(segFill, px, pyr, sg.first, sg.second);
            segFill.lineTo(px[(size_t)sg.second], baseY);
            segFill.lineTo(px[(size_t)sg.first], baseY);
            segFill.closeSubpath();
            fillR.addPath(segFill);
        }
        p.save();
        p.setClipRect(plot);
        if (g_focusMode != 2) {
            QLinearGradient fg(0, plot.top(), 0, baseY);
            QColor ft = g_th.read; ft.setAlpha(48);
            QColor fb = g_th.read; fb.setAlpha(2);
            fg.setColorAt(0.0, ft); fg.setColorAt(1.0, fb);
            p.setPen(Qt::NoPen); p.setBrush(fg); p.drawPath(fillR);
        }
        p.setBrush(Qt::NoBrush);
        const QColor rc = (g_focusMode == 2) ? QColor(g_th.read.red(), g_th.read.green(), g_th.read.blue(), 66) : g_th.read;
        const QColor wc = (g_focusMode == 1) ? QColor(g_th.write.red(), g_th.write.green(), g_th.write.blue(), 66) : g_th.write;
        p.setPen(QPen(rc, g_focusMode == 1 ? 2.0 : 1.6)); p.drawPath(pr);
        p.setPen(QPen(wc, g_focusMode == 2 ? 2.0 : 1.6)); p.drawPath(pw);
        p.restore();
    }
    if (vmaxData <= 0.0 && segs.empty()) {
        DrawTextAt(p, plot, Qt::AlignCenter, fSub, g_th.dim,
                   QStringLiteral("暂无 I/O 活动（磁盘空闲时不产生事件）"));
    } else if (segs.empty()) {
        DrawTextAt(p, plot, Qt::AlignCenter, fSub, g_th.dim, QStringLiteral("正在等待采样…"));
    }

    /* 历史选区: 半透明高亮带 + 边界线 */
    if (g_selActive && g_selB >= g_selA) {
        const double tA = (double)g_selA * 1000.0;
        const double tB = (double)(g_selB + 1) * 1000.0;
        const qreal xa = plot.left() + plot.width() * (qreal)((tA - tLeft) / spanMs);
        const qreal xb = plot.left() + plot.width() * (qreal)((tB - tLeft) / spanMs);
        const qreal bx0 = std::max(xa, plot.left());
        const qreal bx1 = std::min(xb, plot.right());
        if (bx1 > bx0) {
            p.save();
            p.setClipRect(plot);
            QColor band = g_th.accent; band.setAlpha(38);
            p.fillRect(QRectF(bx0, plot.top(), bx1 - bx0, plot.height()), band);
            p.setPen(QPen(g_th.accent, 1.2));
            p.drawLine(QPointF(bx0, plot.top()), QPointF(bx0, plot.bottom()));
            p.drawLine(QPointF(bx1, plot.top()), QPointF(bx1, plot.bottom()));
            p.restore();
        }
    }

    /* 悬停十字线 + 时刻/读数提示 */
    if (g_chartHovering && !g_chartDrag && !px.empty() && g_chartHoverLocalX >= plot.left() && g_chartHoverLocalX <= plot.right()) {
        size_t best = 0;
        qreal bestD = std::fabs(px[0] - (qreal)g_chartHoverLocalX);
        for (size_t i = 1; i < n; ++i) {
            const qreal d = std::fabs(px[i] - (qreal)g_chartHoverLocalX);
            if (d < bestD) { bestD = d; best = i; }
        }
        if (bestD <= 20.0) {
            p.save();
            p.setClipRect(plot.adjusted(-1, -1, 1, 1));
            QColor vl = g_th.text; vl.setAlpha(80);
            p.setPen(QPen(vl, 1.0, Qt::DashLine));
            p.drawLine(QPointF(px[best], plot.top()), QPointF(px[best], plot.bottom()));
            p.setPen(Qt::NoPen);
            p.setBrush(g_th.read);
            p.drawEllipse(QPointF(px[best], pyr[best]), 3.2, 3.2);
            p.setBrush(g_th.write);
            p.drawEllipse(QPointF(px[best], pyw[best]), 3.2, 3.2);
            p.restore();
            const QString ts = QDateTime::fromMSecsSinceEpoch((qint64)tms[best]).toString(timeFmt);
            const QString lr = QStringLiteral("读取 ") + FmtRate((uint64_t)std::llround(std::max(0.0, rv[best])));
            const QString lw = QStringLiteral("写入 ") + FmtRate((uint64_t)std::llround(std::max(0.0, wv[best])));
            const int tw = std::max({ QFontMetrics(fSmall).horizontalAdvance(ts), QFontMetrics(fSmall).horizontalAdvance(lr),
                                      QFontMetrics(fSmall).horizontalAdvance(lw) }) + 18;
            const int th = 58;
            qreal tx = px[best] + 12;
            if (tx + tw > plot.right()) tx = px[best] - 12 - tw;
            tx = std::clamp(tx, plot.left(), std::max(plot.left(), plot.right() - tw));
            const QRectF tip(tx, plot.top() + 6, tw, th);
            RoundBox(p, tip, g_th.panel, g_th.line, 6.0);
            DrawTextAt(p, QRectF(tip.left() + 9, tip.top() + 3, tw - 18, 16), Qt::AlignLeft, fSmall, g_th.dim, ts);
            DrawTextAt(p, QRectF(tip.left() + 9, tip.top() + 19, tw - 18, 16), Qt::AlignLeft, fSmall, g_th.read, lr);
            DrawTextAt(p, QRectF(tip.left() + 9, tip.top() + 35, tw - 18, 16), Qt::AlignLeft, fSmall, g_th.write, lw);
        }
    }

    const QDateTime tEnd = QDateTime::fromMSecsSinceEpoch((qint64)tDisp);
    const QDateTime tBeg = QDateTime::fromMSecsSinceEpoch((qint64)tLeft);
    DrawTextAt(p, QRectF(plot.left(), plot.bottom() + 2, 120, 18), Qt::AlignLeft, fSmall, g_th.dim,
               tBeg.toString(timeFmt));
    DrawTextAt(p, QRectF(plot.right() - 120, plot.bottom() + 2, 120, 18), Qt::AlignRight, fSmall, g_th.dim,
               tEnd.toString(timeFmt));
}

static QPointer<DaChartView> g_chartView;
static void PositionChartView(void)
{
    if (!g_chartView || !g_hwnd) return;
    if (g_attrView.mode != 0) { g_chartView->hide(); return; }   /* 详情页占满列表区，曲线暂隐 */
    xjsp::Window* w = xjsp::W(g_hwnd);
    if (!w) return;
    g_chartView->setGeometry(MakeLayout(w->width(), w->height()).chart);
    if (!g_chartView->isVisible()) g_chartView->show();
}
static void RefreshChartView(void)
{
    if (g_chartView) g_chartView->update();
}

/* 历史选区交互（父窗统一处理；曲线子控件透明不拦鼠标，注入与真实点击同一路径） */
static bool g_chartDragMoved = false;
static double g_chartDragX0 = 0.0;
static double ChartTimeAtClientX(int W, double cx)
{
    const Layout L = MakeLayout(W, 0);
    const double plotLeft = (double)L.chart.left() + 14.0;
    const double plotW = std::max(1.0, (double)L.chart.width() - 28.0);
    double f = (cx - plotLeft) / plotW;
    f = std::clamp(f, 0.0, 1.0);
    const double nowMs = (double)ChartNowMs();
    const double tDisp = nowMs - (double)kChartDelayMs;
    const double spanMs = (double)g_rangeSec * 1000.0;
    const double tLeft = tDisp - spanMs;
    return tLeft + f * spanMs;
}
static void ChartSelPress(int W, double x)
{
    (void)W;
    g_chartDrag = true;
    g_chartDragMoved = false;
    g_chartDragX0 = x;
}
static void ChartSelMove(int W, double x)
{
    if (!g_chartDrag) return;
    if (std::fabs(x - g_chartDragX0) >= 5.0) g_chartDragMoved = true;
    if (!g_chartDragMoved) return;
    double tA = ChartTimeAtClientX(W, g_chartDragX0);
    double tB = ChartTimeAtClientX(W, x);
    if (tB < tA) std::swap(tA, tB);
    int64_t a = (int64_t)std::floor(tA / 1000.0);
    int64_t b = (int64_t)std::floor(tB / 1000.0);
    g_selA = a; g_selB = b;
    g_selActive = true;
    RefreshChartView();
}
static void ChartSelRelease(double x)
{
    if (!g_chartDrag) return;
    g_chartDrag = false;
    const bool moved = g_chartDragMoved;
    g_chartDragMoved = false;
    if (moved && g_selActive) {
        g_listScroll[0] = g_listScroll[1] = g_listScroll[2] = 0;
        ComputeSnapshot();                       /* 松开时按选区重算榜表 */
        if (g_hwnd) if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
    } else if (!moved && g_selActive) {
        g_selActive = false;                     /* 单击空白: 清除选区，回到实时窗口 */
        g_listScroll[0] = g_listScroll[1] = g_listScroll[2] = 0;
        ComputeSnapshot();
        if (g_hwnd) if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
    }
    (void)x;
    RefreshChartView();
}

static void RefreshMainWindow(void)
{
    if (g_hwnd) if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
}
static void AttrEnter(const AttrView& v)
{
    if (g_attrView.mode == 0) g_attrBack.clear();
    else g_attrBack.push_back(g_attrView);
    g_attrView = v;
    g_attrScroll = 0;
    g_scrollDragArea = 0;
    g_alertMenuOpen = false;
    g_hoverKind = 0; g_hoverIdx = -1;
    g_pointerInList = false;
    PositionChartView();
    ComputeSnapshot();
    RefreshMainWindow();
}
static AttrView MakeProcAttrView(uint32_t progId, const QString& procName)
{
    AttrView v;
    v.mode = 2;
    v.progId = progId;
    v.proc = procName;
    std::wstring ident, label;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto git = g_progs.find(progId);
        if (git != g_progs.end()) {
            ident = git->second.image.empty() ? ProgKeyFallbackW(git->second.lastPid) : git->second.image;
            label = ProgDisplayNameLocked(progId, procName.toStdWString());
        }
    }
    if (ident.empty()) ident = L"pid:0";
    v.identity = QString::fromStdWString(ident);
    if (label.empty()) label = procName.toStdWString();
    if (label.empty()) label = L"未知进程";
    v.procLabel = QString::fromStdWString(label);
    return v;
}
static AttrView MakeProcAttrViewByIdentity(const QString& identity, const QString& fallbackName)
{
    AttrView v;
    v.mode = 2;
    v.identity = identity.isEmpty() ? QStringLiteral("pid:0") : identity;
    v.proc = fallbackName;
    std::wstring label;
    uint32_t rt = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        rt = ProgIdByIdentityWLocked(v.identity.toStdWString());
        if (rt) label = ProgDisplayNameLocked(rt, fallbackName.toStdWString());
    }
    v.progId = rt;
    if (label.empty()) {
        if (!v.identity.startsWith(QStringLiteral("pid:")))
            label = QFileInfo(v.identity).fileName().toStdWString();
        else
            label = L"未知进程";
    }
    v.procLabel = QString::fromStdWString(label);
    return v;
}
static void OpenAttrProcView(uint32_t progId, const QString& procName, int alertKind = -1)
{
    g_detailAlertKind = alertKind;
    AttrEnter(MakeProcAttrView(progId, procName));
}
static void OpenAttrProcIdentityView(const QString& identity, const QString& procName, int alertKind = -1)
{
    g_detailAlertKind = alertKind;
    AttrEnter(MakeProcAttrViewByIdentity(identity, procName));
}
static void OpenAttrFileView(const QString& path)
{
    AttrView v; v.mode = 1; v.path = CanonPath(path);
    AttrEnter(v);
}
static void AttrGoBack(void)
{
    g_detailAlertKind = -1;
    if (!g_attrBack.empty()) {
        g_attrView = g_attrBack.back();
        g_attrBack.pop_back();
    } else {
        g_attrView = AttrView();
    }
    g_attrScroll = 0;
    g_scrollDragArea = 0;
    g_alertMenuOpen = false;
    g_hoverKind = 0; g_hoverIdx = -1;
    g_pointerInList = false;
    PositionChartView();
    ComputeSnapshot();
    RefreshMainWindow();
}
static QString AttrClock(uint32_t sec)
{
    const QDateTime dt = QDateTime::fromSecsSinceEpoch((qint64)sec);
    if (dt.date() == QDate::currentDate()) return dt.toString(QStringLiteral("HH:mm:ss"));
    return dt.toString(QStringLiteral("MM-dd HH:mm"));
}
static void DrawWarnTriangle(QPainter& p, const QPointF& c, qreal sz, const QColor& col)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    QPolygonF tri;
    tri << QPointF(c.x(), c.y() - sz * 0.56)
        << QPointF(c.x() + sz * 0.58, c.y() + sz * 0.46)
        << QPointF(c.x() - sz * 0.58, c.y() + sz * 0.46);
    QColor fill = col; fill.setAlpha(38);
    p.setBrush(fill);
    p.setPen(QPen(col, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolygon(tri);
    p.setPen(QPen(col, 1.5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(c.x(), c.y() - sz * 0.16), QPointF(c.x(), c.y() + sz * 0.14));
    p.setPen(Qt::NoPen);
    p.setBrush(col);
    const qreal dr = std::max(1.0, sz * 0.075);
    p.drawEllipse(QPointF(c.x(), c.y() + sz * 0.31), dr, dr);
    p.restore();
}
static void DrawSparkline(QPainter& p, const QRectF& box, const std::vector<uint32_t>& v, const QColor& col)
{
    RoundBox(p, box, QColor(col.red(), col.green(), col.blue(), 14),
             QColor(col.red(), col.green(), col.blue(), 55), 6.0);
    if (v.size() < 2) return;
    uint32_t mn = v[0], mx = v[0];
    for (uint32_t x : v) { mn = std::min(mn, x); mx = std::max(mx, x); }
    const QRectF inner = box.adjusted(8, 6, -8, -6);
    if (inner.width() <= 2.0 || inner.height() <= 1.0) return;
    const bool flat = (mx == mn);
    std::vector<QPointF> pts;
    pts.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        const qreal x = inner.left() + inner.width() * (qreal)i / (qreal)(v.size() - 1);
        const qreal y = flat ? inner.center().y()
                             : inner.bottom() - inner.height() * (qreal)(v[i] - mn) / (qreal)(mx - mn);
        pts.push_back(QPointF(x, y));
    }
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath fillPath;
    fillPath.moveTo(pts[0].x(), inner.bottom());
    for (const QPointF& pt : pts) fillPath.lineTo(pt);
    fillPath.lineTo(pts.back().x(), inner.bottom());
    fillPath.closeSubpath();
    QColor fc = col; fc.setAlpha(24);
    p.setPen(Qt::NoPen);
    p.setBrush(fc);
    p.drawPath(fillPath);
    QPolygonF poly;
    poly.reserve((int)pts.size());
    for (const QPointF& pt : pts) poly << pt;
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(col, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(poly);
    p.setPen(Qt::NoPen);
    p.setBrush(col);
    p.drawEllipse(pts.back(), 2.6, 2.6);
    p.restore();
}
static void DrawDetailAlertCard(QPainter& p, const Layout& L, const SnapAlert& a)
{
    const QRect r = AttrAlertCardRect(L.W);
    const QColor wc = g_th.warn;
    const QColor border(wc.red(), wc.green(), wc.blue(), 112);
    const QColor fill(wc.red(), wc.green(), wc.blue(), 16);
    RoundBox(p, QRectF(r), fill, border, 8.0);
    const QFont fTitle = UiFont(13, true);
    const QFont fSub = UiFont(12);
    const QFont fSmall = UiFont(11);
    DrawWarnTriangle(p, QPointF(r.left() + 20.0, r.top() + 20.0), 12.0, wc);
    DrawTextAt(p, QRectF(r.left() + 34, r.top() + 8, r.width() - 164, 24), Qt::AlignLeft, fTitle, wc,
               Elide(fTitle, a.title, r.width() - 164, Qt::ElideRight));
    /* 忽略此程序（幽灵按钮，悬停高亮） */
    const QRect br = AlertIgnoreBtnRect(L.W);
    const bool hov = (g_hoverKind == 20);
    if (hov) {
        QColor hb = wc; hb.setAlpha(44);
        RoundBox(p, QRectF(br), hb, QColor(wc.red(), wc.green(), wc.blue(), 160), 12.0);
    } else {
        RoundBox(p, QRectF(br), QColor(g_th.panel.red(), g_th.panel.green(), g_th.panel.blue(), 170), g_th.line, 12.0);
    }
    DrawTextAt(p, QRectF(br), Qt::AlignCenter, fSmall, hov ? g_th.text : g_th.dim, QStringLiteral("忽略此程序"));
    DrawTextAt(p, QRectF(r.left() + 14, r.top() + 36, r.width() - 28, 20), Qt::AlignLeft, fSub, g_th.text,
               Elide(fSub, a.desc, r.width() - 28, Qt::ElideRight));
    if (a.trend.size() >= 2) {
        const QRectF spark(r.left() + 14, r.top() + 62, 300, 32);
        DrawSparkline(p, spark, a.trend, wc);
        uint32_t lo = a.trend[0];
        for (uint32_t x : a.trend) lo = std::min(lo, x);
        uint32_t peak = 0;
        for (uint32_t x : a.trend) peak = std::max(peak, x);
        const int tx = (int)spark.right() + 14;
        const int tw = r.right() - 14 - tx;
        DrawTextAt(p, QRectF(tx, r.top() + 58, tw, 18), Qt::AlignLeft, fSmall, g_th.dim,
                   Elide(fSmall, a.trendLabel, tw, Qt::ElideRight));
        const QString trendVal = (a.kind == AK_HANDLE)
            ? QStringLiteral("%1 → %2").arg(lo).arg(a.trend.back())
            : QStringLiteral("峰值 %1 次活动").arg(peak);
        DrawTextAt(p, QRectF(tx, r.top() + 76, tw, 18), Qt::AlignLeft, fSmall, g_th.text, trendVal);
    }
    const QString advice = QStringLiteral("建议：") + a.advice;
    DrawTextAt(p, QRectF(r.left() + 14, r.top() + 100, r.width() - 28, 20), Qt::AlignLeft, fSmall, g_th.dim,
               Elide(fSmall, advice, r.width() - 28, Qt::ElideRight));
}
static void DrawAlertMark(QPainter& p, int W)
{
    if (!AlertEntryVisible()) return;
    const QRect r = AlertMarkRect(W);
    const bool open = g_alertMenuOpen;
    const bool hov = (g_hoverKind == 18);
    const bool onlyIgnored = g_sAlerts.empty();
    const int bgA = onlyIgnored ? (open ? 36 : (hov ? 26 : 12)) : (open ? 56 : (hov ? 38 : 22));
    const int bdA = onlyIgnored ? (open ? 140 : (hov ? 105 : 65)) : (open ? 200 : (hov ? 155 : 95));
    const QColor bg(g_th.warn.red(), g_th.warn.green(), g_th.warn.blue(), bgA);
    QColor bd = g_th.warn;
    bd.setAlpha(bdA);
    RoundBox(p, QRectF(r), bg, bd, 13.0);
    DrawWarnTriangle(p, QPointF(r.left() + 16.0, r.center().y() + 0.5), 10.0, onlyIgnored ? bd : g_th.warn);
    QString txt;
    if (!onlyIgnored) {
        txt = (g_sAlerts.size() > 99)
            ? QStringLiteral("99+ 项异常行为")
            : QStringLiteral("%1 项异常行为").arg((int)g_sAlerts.size());
    } else {
        const size_t ig = AlertIgnoredCount();
        txt = (ig > 99) ? QStringLiteral("已忽略 99+ 项提醒")
                        : QStringLiteral("已忽略 %1 项提醒").arg((int)ig);
    }
    DrawTextAt(p, QRectF(r.left() + 28, r.top(), r.width() - 32, r.height()),
               Qt::AlignVCenter | Qt::AlignLeft, UiFont(11, true),
               (!onlyIgnored && open) ? g_th.text : (onlyIgnored ? g_th.dim : g_th.warn), txt);
}
static void DrawAlertOverlay(QPainter& p, const Layout& L)
{
    if (!g_alertMenuOpen) return;
    const int n = AlertMenuShownItems();
    const QRect r = AlertMenuRect(L.W);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 72));
    p.drawRoundedRect(QRectF(r).translated(0, 2), 10, 10);
    RoundBox(p, QRectF(r), g_th.panel, g_th.line, 10.0);
    const QFont fHead = UiFont(11, true);
    const QFont fSmall = UiFont(11);
    const QFont fName = UiFont(12, true);
    DrawTextAt(p, QRectF(r.left() + 14, r.top() + 7, r.width() - 28, 20), Qt::AlignLeft, fHead, g_th.dim,
               g_sAlerts.empty() ? QStringLiteral("异常行为提醒 · 已忽略列表")
                                 : QStringLiteral("异常行为提醒 · 点击查看详情"));
    const QString rightTxt = g_sAlerts.empty()
        ? QStringLiteral("已忽略 %1 项").arg((int)AlertIgnoredCount())
        : QStringLiteral("共 %1 项").arg((int)g_sAlerts.size());
    DrawTextAt(p, QRectF(r.left() + 14, r.top() + 7, r.width() - 28, 20), Qt::AlignRight, fHead, g_th.dim,
               rightTxt);
    for (int i = 0; i < n; ++i) {
        const SnapAlert& a = g_sAlerts[(size_t)i];
        const QRect ir = AlertMenuItemRect(L.W, i);
        const bool hov = (g_hoverKind == 19 && g_hoverIdx == i);
        if (hov) {
            QColor hb = g_th.warn; hb.setAlpha(26);
            p.setPen(Qt::NoPen);
            p.setBrush(hb);
            p.drawRoundedRect(QRectF(ir), 6.0, 6.0);
        }
        DrawWarnTriangle(p, QPointF(ir.left() + 16.0, ir.center().y()), 11.0, g_th.warn);
        const QString line1 = a.name + QStringLiteral(" · ") + a.tag;
        DrawTextAt(p, QRectF(ir.left() + 32, ir.top() + 3, ir.width() - 40, 20), Qt::AlignLeft, fName,
                   g_th.text, Elide(fName, line1, ir.width() - 40, Qt::ElideRight));
        DrawTextAt(p, QRectF(ir.left() + 32, ir.top() + 23, ir.width() - 40, 18), Qt::AlignLeft, fSmall,
                   g_th.dim, Elide(fSmall, a.desc, ir.width() - 40, Qt::ElideRight));
    }
    const QRect fr = AlertMenuFooterRect(L.W);
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(QPointF(fr.left(), fr.top() - 4), QPointF(fr.right(), fr.top() - 4));
    const size_t ign = AlertIgnoredCount();
    if (ign > 0) {
        const bool fhov = (g_hoverKind == 22);
        if (fhov) {
            QColor hb = g_th.accent; hb.setAlpha(28);
            p.setPen(Qt::NoPen);
            p.setBrush(hb);
            p.drawRoundedRect(QRectF(fr), 5.0, 5.0);
        }
        DrawTextAt(p, QRectF(fr.left() + 6, fr.top(), fr.width() - 12, fr.height()), Qt::AlignVCenter | Qt::AlignLeft,
                   fSmall, fhov ? g_th.text : g_th.accent,
                   QStringLiteral("已忽略 %1 个程序 · 点击恢复全部").arg((int)ign));
    } else if (g_sAlerts.size() > (size_t)n) {
        DrawTextAt(p, QRectF(fr.left() + 6, fr.top(), fr.width() - 12, fr.height()), Qt::AlignVCenter | Qt::AlignLeft,
                   fSmall, g_th.warn, QStringLiteral("还有 %1 项未显示，可在详情逐项查看").arg((int)(g_sAlerts.size() - (size_t)n)));
    } else {
        DrawTextAt(p, QRectF(fr.left() + 6, fr.top(), fr.width() - 12, fr.height()), Qt::AlignVCenter | Qt::AlignLeft,
                   fSmall, g_th.dim, QStringLiteral("仅提醒明显异常 · 可在插件设置关闭「异常行为提醒」"));
    }
    p.restore();
}

/* 下拉菜单必须浮在曲线子控件之上：用鼠标穿透的透明子控件单独承载菜单绘制，
   坐标/命中仍由父窗统一处理（MCP 注入与真实鼠标走同一路径）。 */
static void DrawAlertOverlay(QPainter& p, const Layout& L);
class AlertOverlayView : public QWidget {
public:
    explicit AlertOverlayView(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_ShowWithoutActivating, true);
        hide();
    }
    void SetParentWidth(int w) { if (w > 0) m_w = w; }
    void Sync(void)
    {
        if (!g_alertMenuOpen || !AlertEntryVisible()) {
            if (isVisible()) hide();
            return;
        }
        const QRect r = AlertMenuRect(m_w);
        setGeometry(r.adjusted(-4, -4, 4, 6));
        if (!isVisible()) show();
        raise();
        update();
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!g_alertMenuOpen || !AlertEntryVisible()) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        const QRect r = AlertMenuRect(m_w);
        p.translate(-(r.left() - 4), -(r.top() - 4));
        Layout L;
        L.W = m_w;
        DrawAlertOverlay(p, L);
    }
private:
    int m_w = 1120;
};
static QPointer<AlertOverlayView> g_alertOverlay;
static void RefreshAlertOverlay(void)
{
    if (!g_hwnd) return;
    if (!g_alertMenuOpen || !AlertEntryVisible()) {
        if (g_alertOverlay && g_alertOverlay->isVisible()) g_alertOverlay->hide();
        return;
    }
    xjsp::Window* w = xjsp::W(g_hwnd);
    if (!w) return;
    if (!g_alertOverlay) g_alertOverlay = new AlertOverlayView(w);
    g_alertOverlay->SetParentWidth(w->width());
    g_alertOverlay->Sync();
}

static void DrawAttrDetail(QPainter& p, const Layout& L)
{
    const int W = L.W;
    const QFont fTitle = UiFont(16, true);
    const QFont fSub = UiFont(12);
    const QFont fSmall = UiFont(11);
    const QFont fRow = UiFont(12);
    const QFont fNum = NumFont(11);
    const QFont fNumTiny = NumFont(10);
    const QFont fHead = UiFont(11, true);
    const bool hovBack = (g_hoverKind == 7);
    const QRect br = AttrBackRect();
    RoundBox(p, QRectF(br), hovBack ? QColor(g_th.accent.red(), g_th.accent.green(), g_th.accent.blue(), 46) : g_th.panel,
             g_th.line, 15.0);
    DrawTextAt(p, QRectF(br), Qt::AlignCenter, fSmall, g_th.accent, QStringLiteral("← 返回"));

    const int xR = W - 24;
    const int colLastR = xR, colLastL = xR - 86;
    const int colOpsR = colLastL - 8, colOpsL = colOpsR - 88;
    const int colWrR = colOpsL - 8, colWrL = colWrR - 100;
    const int colRdR = colWrL - 8, colRdL = colRdR - 100;
    const int colPidR = colRdL - 10, colPidL = colPidR - 72;
    const int nameR = (g_attrView.mode == 1) ? (colPidL - 12) : (colRdL - 12);
    QString title;
    if (g_attrView.mode == 1) title = QStringLiteral("文件读写来源");
    else title = QStringLiteral("进程读写过的文件");
    DrawTextAt(p, QRectF(154, 86, W - 380, 30), Qt::AlignLeft, fTitle, g_th.text, title);
    const QString subjectShown = AttrSubjectShown(W);
    const QRect subjectRect = AttrSubjectHitRect(W);
    const bool subjectHover = (g_hoverKind == 17) && !subjectRect.isEmpty();
    if (subjectHover) {
        QColor hb = g_th.accent; hb.setAlpha(28);
        p.setPen(Qt::NoPen); p.setBrush(hb);
        p.drawRoundedRect(QRectF(subjectRect).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);
    }
    if (g_attrView.mode == 1) {
        DrawFileIconAt(p, 154, 127, g_attrView.path);
    } else {
        const QString disp = g_attrView.procLabel.isEmpty() ? QStringLiteral("未知进程") : g_attrView.procLabel;
        DrawProcessIconAt(p, 154, 127, disp);
    }
    DrawTextAt(p, QRectF(174, 116, W - 400, 22), Qt::AlignLeft, fSub,
               subjectHover ? g_th.text : g_th.accent, subjectShown);
    if (subjectHover && !subjectShown.isEmpty()) {
        const qreal tw = QFontMetrics(fSub).horizontalAdvance(subjectShown);
        p.setPen(QPen(g_th.accent, 1.0));
        p.drawLine(QPointF(174.0, 137.5), QPointF(174.0 + tw, 137.5));
    }

    QString rangeTxt;
    if (g_selActive) {
        rangeTxt = QStringLiteral("已选时间段 ") +
                   QDateTime::fromSecsSinceEpoch(g_selA).toString(QStringLiteral("HH:mm:ss")) +
                   QStringLiteral(" – ") +
                   QDateTime::fromSecsSinceEpoch(g_selB).toString(QStringLiteral("HH:mm:ss")) +
                   QStringLiteral("（会话与选区有重叠即计入）");
    } else {
        rangeTxt = QStringLiteral("全部保留记录（含上次正常退出时的存档；未选时间段时查全部）");
    }
    DrawTextAt(p, QRectF(20, 146, W - 40, 20), Qt::AlignLeft, fSmall, g_th.dim,
               Elide(fSmall, rangeTxt, W - 40, Qt::ElideRight));
    QString statTxt = QStringLiteral("会话账本 ") + QString::number(g_attrStats.recs) + QStringLiteral(" / 65536 条 · 路径 ") +
                      QString::number(g_attrStats.paths) + QStringLiteral(" / 12288 条 · 内存约 ") +
                      FmtBytes(g_attrStats.memBytes) + QStringLiteral(" · 按 (进程+文件+分钟) 聚合 · 读取关联: ") +
                      (g_recordReads.load() ? QStringLiteral("开") : QStringLiteral("关（仅记写入）")) +
                      QStringLiteral(" · 点表头排序 · 单击行继续下钻");
    DrawTextAt(p, QRectF(20, 166, W - 40, 20), Qt::AlignLeft, fSmall, g_th.dim,
               Elide(fSmall, statTxt, W - 40, Qt::ElideRight));
    if (const SnapAlert* da = DetailAlert()) DrawDetailAlertCard(p, L, *da);

    const int hy = AttrHeaderY();
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(QPointF(20, hy + 22), QPointF(W - 20, hy + 22));
    {
        const SortState& ast = g_attrSort[std::clamp(g_attrView.mode - 1, 0, 1)];
        auto drawHead = [&](int key, const QString& base, const QColor& baseCol, Qt::Alignment align) {
            const QRect hr = AttrHeaderRect(W, g_attrView.mode, key);
            if (hr.isEmpty()) return;
            const bool active = (ast.col == key);
            const bool hov = (g_hoverKind == 16 && g_hoverIdx == key);
            QColor hb = g_th.accent; hb.setAlpha(active ? (hov ? 42 : 18) : 28);
            PaintHeaderCell(p, hr, align, fHead, active ? g_th.accent : (hov ? g_th.text : baseCol),
                            hb, active || hov, base, active, ast.desc);
        };
        if (g_attrView.mode == 1) {
            drawHead(AC_NAME, QStringLiteral("进程（点一行看它读写过哪些文件）"), g_th.dim, Qt::AlignLeft);
            drawHead(AC_PID, QStringLiteral("PID"), g_th.dim, Qt::AlignRight);
        } else {
            drawHead(AC_NAME, QStringLiteral("文件路径（点一行看哪些进程读写过）"), g_th.dim, Qt::AlignLeft);
        }
        drawHead(AC_RD, QStringLiteral("读取"), g_th.read, Qt::AlignRight);
        drawHead(AC_WR, QStringLiteral("写入"), g_th.write, Qt::AlignRight);
        drawHead(AC_OPS, QStringLiteral("读/写次数"), g_th.dim, Qt::AlignRight);
        drawHead(AC_LAST, QStringLiteral("最近"), g_th.dim, Qt::AlignRight);
    }

    const int rows = AttrRowCount();
    const int maxRows = AttrMaxRows(L);
    const int rowTop = AttrRowTop();
    const int scroll = std::clamp(g_attrScroll, 0, std::max(0, rows - maxRows));
    const int show = std::max(0, std::min(rows - scroll, maxRows));
    if (rows == 0) {
        const QString empty = g_attrView.mode == 1
            ? QStringLiteral("未记录到该文件的读写（未发生 I/O、超出保留上限，或上次非正常退出未落盘）")
            : QStringLiteral("未记录到该进程映像读写过的文件（未发生 I/O、超出保留上限，或上次非正常退出未落盘）");
        DrawTextAt(p, QRectF(24, rowTop + 8, W - 48, 28), Qt::AlignLeft, fSub, g_th.dim, empty);
    }
    for (int vi = 0; vi < show; ++vi) {
        const int i = scroll + vi;
        const qreal y = (qreal)(rowTop + vi * kAttrRowH);
        if (g_hoverKind == 8 && g_hoverIdx == i) {
            DrawRowHoverPill(p, RowHoverRect(14, y, W - 28, kAttrRowH), 6.0);
        }
        if (g_attrView.mode == 1) {
            const AttrProcAgg& a = g_sAttrProcs[(size_t)i];
            QString nm = QString::fromUtf8(a.proc.data(), (int)a.proc.size());
            if (nm.isEmpty() || nm.startsWith(QStringLiteral("PID ")) || nm == QStringLiteral("未知进程"))
                nm = QStringLiteral("未知进程");
            DrawProcessIconAt(p, 24, (int)y + kAttrRowH / 2, nm);
            DrawTextAt(p, QRectF(44, y, nameR - 44, kAttrRowH), Qt::AlignLeft, fRow,
                       (a.pid == g_ownPid) ? g_th.accent : g_th.text,
                       Elide(fRow, nm, nameR - 44, Qt::ElideRight));
            DrawTextAt(p, QRectF(colPidL, y, colPidR - colPidL, kAttrRowH), Qt::AlignRight, fNum, g_th.dim,
                       a.pid ? QString::number(a.pid) : QStringLiteral("—"));
            DrawTextAt(p, QRectF(colRdL, y, colRdR - colRdL, kAttrRowH), Qt::AlignRight, fNum, a.rd ? g_th.read : g_th.dim, FmtBytes(a.rd));
            DrawTextAt(p, QRectF(colWrL, y, colWrR - colWrL, kAttrRowH), Qt::AlignRight, fNum, a.wr ? g_th.write : g_th.dim, FmtBytes(a.wr));
            DrawTextAt(p, QRectF(colOpsL, y, colOpsR - colOpsL, kAttrRowH), Qt::AlignRight, fNum, g_th.dim,
                       QString::number(a.rdOps) + QStringLiteral(" / ") + QString::number(a.wrOps));
            DrawTextAt(p, QRectF(colLastL, y, colLastR - colLastL, kAttrRowH), Qt::AlignRight, fNumTiny, g_th.dim, AttrClock(a.lastSec));
        } else {
            const AttrFileAgg& a = g_sAttrFiles[(size_t)i];
            const QString path = QString::fromUtf8(a.path.data(), (int)a.path.size());
            DrawFileIconAt(p, 24, (int)y + kAttrRowH / 2, path);
            DrawTextAt(p, QRectF(44, y, nameR - 44, kAttrRowH), Qt::AlignLeft, fRow, g_th.text,
                       Elide(fRow, path, nameR - 44, Qt::ElideMiddle));
            DrawTextAt(p, QRectF(colRdL, y, colRdR - colRdL, kAttrRowH), Qt::AlignRight, fNum, a.rd ? g_th.read : g_th.dim, FmtBytes(a.rd));
            DrawTextAt(p, QRectF(colWrL, y, colWrR - colWrL, kAttrRowH), Qt::AlignRight, fNum, a.wr ? g_th.write : g_th.dim, FmtBytes(a.wr));
            DrawTextAt(p, QRectF(colOpsL, y, colOpsR - colOpsL, kAttrRowH), Qt::AlignRight, fNum, g_th.dim,
                       QString::number(a.rdOps) + QStringLiteral(" / ") + QString::number(a.wrOps));
            DrawTextAt(p, QRectF(colLastL, y, colLastR - colLastL, kAttrRowH), Qt::AlignRight, fNumTiny, g_th.dim, AttrClock(a.lastSec));
        }
    }
    DrawScrollBar(p, CalcScrollBar(AttrListScrollArea(L), rows, maxRows, scroll), g_scrollDragArea == 2);
    DrawTextAt(p, QRectF(20, L.footerY, W - 220, 20), Qt::AlignLeft, fSmall, g_th.dim,
               QStringLiteral("关联账本仅在正常退出时落盘一次（不记录逐条事件）· ") +
                   (g_recordReads.load() ? QStringLiteral("读取关联: 开") : QStringLiteral("读取关联: 关（仅记写入）")) +
                   QStringLiteral(" · 点标题定位文件 · 点表头排序（同列三击复位） · 按秒刷新，按分钟聚合"));
    if (g_eventsLost.load() > 0) {
        DrawTextAt(p, QRectF(W - 200, L.footerY, 176, 20), Qt::AlignRight, fSmall, g_th.warn,
                   QStringLiteral("丢失事件 ") + QString::number((qulonglong)g_eventsLost.load()));
    } else if (g_selActive) {
        DrawTextAt(p, QRectF(W - 220, L.footerY, 196, 20), Qt::AlignRight, fSmall, g_th.accent,
                   QStringLiteral("单击曲线可清除时间段"));
    }
}

/* ==================== 拖选窗口找进程 ====================
 * 按住范围栏右侧「拖选窗口找进程」按钮，拖到任意程序窗口上松开：
 * 取该顶层窗口所属 PID，打开主窗并直达「该进程读写过的文件」。
 * 覆盖层是置顶、鼠标穿透、不抢焦点的 Qt 浮层，仅用于画高亮边框与进程标签。 */
static void OpenWindowForProc(uint32_t pid, const QString& procName);
static bool g_pickActive = false;
static bool g_pickHasTarget = false;
static uint32_t g_pickPid = 0;
static QString g_pickProc;
static QRect g_pickRect;
static uint64_t g_pickToastUntilMs = 0;
static QString g_pickToast;
static void ShowStatusToast(const QString& msg, int holdMs = 3000)
{
    g_pickToast = msg;
    g_pickToastUntilMs = (uint64_t)QDateTime::currentMSecsSinceEpoch() + (uint64_t)std::max(200, holdMs);
    g_undoIgnoreName.clear();
    g_undoIgnoreUntilMs = 0;
    if (xjsp::Window* w = xjsp::W(g_hwnd)) {
        w->InvalidateClientRect(nullptr);
        /* 暂停态 WM_TIMER 不重绘，单发一拍把这条提示擦掉 */
        QTimer::singleShot(std::max(200, holdMs) + 150, w, [w]() { w->InvalidateClientRect(nullptr); });
    }
}
static void IgnoreAlertProgram(const QString& name)
{
    if (name.isEmpty()) return;
    if (!AlertSetIgnoredKey(name, true)) {
        ShowStatusToast(QStringLiteral("忽略列表已满（最多 256 个程序）"), 3000);
        return;
    }
    g_alertMenuOpen = false;
    g_hoverKind = 0; g_hoverIdx = -1;
    ShowStatusToast(QStringLiteral("已忽略 %1 的异常提醒").arg(name), 5000);
    g_undoIgnoreName = name;
    g_undoIgnoreUntilMs = g_pickToastUntilMs;
    ComputeSnapshot();
    RefreshAlertOverlay();
    if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
}
static void UndoIgnoreAlertProgram(void)
{
    if (!AlertHasUndo()) return;
    const QString name = g_undoIgnoreName;
    g_undoIgnoreName.clear();
    g_undoIgnoreUntilMs = 0;
    AlertSetIgnoredKey(name, false);
    g_hoverKind = 0; g_hoverIdx = -1;
    ComputeSnapshot();
    ShowStatusToast(QStringLiteral("已恢复 %1 的异常提醒").arg(name), 2600);
    RefreshAlertOverlay();
    if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
}

class PickOverlay : public QWidget
{
public:
    PickOverlay()
    {
        setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                       Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus |
                       Qt::NoDropShadowWindowHint);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_ShowWithoutActivating, true);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_QuitOnClose, false);
        setFocusPolicy(Qt::NoFocus);
    }
    void SetTarget(const QRect& target, const QString& label)
    {
        m_label = label;
        setGeometry(target.adjusted(-4, -4, 4, 4));
        update();
        if (!isVisible()) show();
        raise();
    }
    void ClearTarget()
    {
        m_label.clear();
        if (isVisible()) hide();
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF frame = QRectF(rect()).adjusted(3.0, 3.0, -3.0, -3.0);
        if (frame.width() < 4.0 || frame.height() < 4.0) return;
        QPainterPath path;
        path.addRoundedRect(frame, 8.0, 8.0);
        QColor fill = g_th.accent; fill.setAlpha(22);
        p.fillPath(path, fill);
        QColor border = g_th.accent; border.setAlpha(235);
        p.setPen(QPen(border, 2.4));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(frame.adjusted(1.2, 1.2, -1.2, -1.2), 7.0, 7.0);
        const QFont f = UiFont(12, true);
        const QFontMetrics fm(f);
        const int maxW = std::max(60, width() - 20);
        const QString label = fm.elidedText(m_label, Qt::ElideMiddle, maxW);
        const int tw = std::min(width() - 12, fm.horizontalAdvance(label) + 20);
        const QRectF badge(6.0, 6.0, (qreal)std::max(24, tw), 24.0);
        QPainterPath bp;
        bp.addRoundedRect(badge, 7.0, 7.0);
        p.fillPath(bp, g_th.tooltip);   /* 随皮肤取底，浅色皮肤不再黑底配深字 */
        QColor bl = g_th.accent; bl.setAlpha(170);
        p.setPen(QPen(bl, 1.0));
        p.drawRoundedRect(badge, 7.0, 7.0);
        p.setFont(f);
        p.setPen(g_th.text);
        p.drawText(badge.adjusted(10.0, 0.0, -6.0, 0.0), Qt::AlignVCenter | Qt::AlignLeft, label);
    }
private:
    QString m_label;
};

static PickOverlay* g_pickOverlay = nullptr;

static bool IsCloakedWindow(HWND h)
{
    typedef HRESULT (WINAPI *PFN_DwmGetWindowAttribute)(HWND, DWORD, PVOID, DWORD);
    static PFN_DwmGetWindowAttribute fn = []() -> PFN_DwmGetWindowAttribute {
        HMODULE m = LoadLibraryW(L"dwmapi.dll");
        return m ? reinterpret_cast<PFN_DwmGetWindowAttribute>(GetProcAddress(m, "DwmGetWindowAttribute")) : nullptr;
    }();
    if (!fn) return false;
    DWORD cloaked = 0;
    return SUCCEEDED(fn(h, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

struct PickHit {
    HWND hwnd = nullptr;
    uint32_t pid = 0;
    QRect rect;
    QString proc;
};

/* 按 Z 序从顶到底找第一个包含屏幕点的可见顶层窗口；跳过本程序自己的窗口（宿主主窗 + 本插件窗 + 浮层） */
static bool FindPickTargetAt(const QPoint& screenPt, PickHit* out)
{
    const POINT sp{ screenPt.x(), screenPt.y() };
    /* 指针还在本程序自己的窗口（插件窗 / 宿主搜索窗）上时不选目标：
       避免「按住按钮那一刻就高亮插件窗背后被挡住的别的程序」。 */
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != g_ownPid) continue;
        const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW) continue;
        RECT rc{};
        if (!::GetWindowRect(h, &rc)) continue;
        if (PtInRect(&rc, sp)) return false;
    }
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (!pid || pid == g_ownPid) continue;
        const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) continue;
        if (IsCloakedWindow(h)) continue;
        RECT rc{};
        if (!::GetWindowRect(h, &rc)) continue;
        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
        if (!PtInRect(&rc, sp)) continue;
        out->hwnd = h;
        out->pid = (uint32_t)pid;
        out->rect = QRect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
        out->proc = QString::fromStdWString(ProcDisplayNameW(out->pid));
        return true;
    }
    return false;
}

static void UpdateWindowPickAt(const QPoint& screenPt)
{
    if (!g_pickActive) return;
    PickHit hit;
    if (FindPickTargetAt(screenPt, &hit)) {
        const bool changed = !g_pickHasTarget || g_pickPid != hit.pid || g_pickRect != hit.rect || g_pickProc != hit.proc;
        g_pickHasTarget = true;
        g_pickPid = hit.pid;
        g_pickRect = hit.rect;
        g_pickProc = hit.proc;
        if (changed) {
            if (!g_pickOverlay) g_pickOverlay = new PickOverlay();
            g_pickOverlay->SetTarget(hit.rect,
                hit.proc + QStringLiteral("  ·  PID ") + QString::number(hit.pid));
        }
    } else if (g_pickHasTarget) {
        g_pickHasTarget = false;
        g_pickPid = 0;
        g_pickProc.clear();
        g_pickRect = QRect();
        if (g_pickOverlay) g_pickOverlay->ClearTarget();
    }
}

static void StartWindowPick(void)
{
    if (g_pickActive) return;
    g_pickActive = true;
    g_pickHasTarget = false;
    g_pickPid = 0;
    g_pickProc.clear();
    g_pickRect = QRect();
    g_pickToastUntilMs = 0;
    QApplication::setOverrideCursor(Qt::CrossCursor);
    if (xjsp::Window* w = xjsp::W(g_hwnd)) {
        w->setCursor(Qt::CrossCursor);
        g_hoverKind = 0; g_hoverIdx = -1;
        w->InvalidateClientRect(nullptr);
    }
}

static void FinishWindowPick(bool commit)
{
    if (!g_pickActive) return;
    const bool had = g_pickHasTarget;
    const uint32_t pid = g_pickPid;
    const QString proc = g_pickProc;
    g_pickActive = false;
    g_pickHasTarget = false;
    g_pickPid = 0;
    g_pickProc.clear();
    g_pickRect = QRect();
    QApplication::restoreOverrideCursor();
    if (g_pickOverlay) g_pickOverlay->ClearTarget();
    if (xjsp::Window* w = xjsp::W(g_hwnd)) {
        w->setCursor(Qt::ArrowCursor);
        w->InvalidateClientRect(nullptr);
    }
    if (commit && had && pid != 0) {
        uint32_t progId = 0;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            progId = ProgOfPidLocked(pid, (uint64_t)std::max<qint64>(0, QDateTime::currentSecsSinceEpoch()));
        }
        if (progId) OpenWindowForProc(progId, proc);
        return;
    }
    if (commit && !had) {
        ShowStatusToast(QStringLiteral("未选中窗口：请按住按钮拖到其他程序的窗口上再松开"), 2600);
    }
}

static void DestroyWindowPick(void)
{
    if (g_pickActive) {
        g_pickActive = false;
        QApplication::restoreOverrideCursor();
    }
    g_pickHasTarget = false;
    g_pickPid = 0;
    g_pickProc.clear();
    g_pickRect = QRect();
    if (g_pickOverlay) {
        g_pickOverlay->hide();
        delete g_pickOverlay;
        g_pickOverlay = nullptr;
    }
}

/* ---- 详情标题点击：用资源管理器定位文件/进程可执行文件 ---- */
static QString ResolveProcessImagePath(const QString& identity, const QString& procLabel)
{
    const bool isPidKey = identity.startsWith(QStringLiteral("pid:"));
    const uint32_t pid = isPidKey ? (uint32_t)identity.mid(4).toULongLong() : 0;
    if (pid == 0 || pid == 4) {
        if (isPidKey) return QString();
    }
    QString img = isPidKey ? QString() : identity;
    if (img.isEmpty() && pid > 4) {
        std::wstring cached;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            auto it = g_procImageCache.find(pid);
            if (it != g_procImageCache.end()) cached = it->second;
            if (cached.empty()) {
                auto pit = g_pidProg.find(pid);
                if (pit != g_pidProg.end()) {
                    auto git = g_progs.find(pit->second.progId);
                    if (git != g_progs.end()) cached = git->second.image;
                }
            }
        }
        if (!cached.empty()) img = QString::fromStdWString(cached);
        if (img.isEmpty()) {
            std::wstring fresh;
            QueryProcNameFull(pid, &fresh);
            if (!fresh.empty()) {
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    g_procImageCache[pid] = fresh;
                }
                img = QString::fromStdWString(fresh);
            }
        }
    }
    if (!img.isEmpty() && QFileInfo::exists(img)) return img;
    const QString base = isPidKey ? QString() : QFileInfo(img).fileName();
    const QString lookup = !base.isEmpty() ? base : procLabel.trimmed();
    if (!lookup.isEmpty() && lookup != QStringLiteral("未知进程") && lookup != QStringLiteral("System") &&
        lookup != QStringLiteral("System Idle")) {
        const std::wstring key = lookup.toLower().toStdWString();
        std::wstring fallback;
        {
            std::lock_guard<std::mutex> lk(g_iconPathMu);
            auto it = g_procIconPaths.find(key);
            if (it != g_procIconPaths.end()) fallback = it->second;
        }
        if (!fallback.empty()) {
            if (QFileInfo::exists(QString::fromStdWString(fallback))) return QString::fromStdWString(fallback);
            if (img.isEmpty()) img = QString::fromStdWString(fallback);
        }
    }
    return img;
}
static bool RevealPathInExplorer(const QString& path, QString* errOut)
{
    if (errOut) errOut->clear();
    if (path.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("路径为空");
        return false;
    }
    const QFileInfo fi(path);
    if (!fi.exists()) {
        if (errOut) *errOut = QStringLiteral("文件已不存在（可能已被删除或移动）");
        return false;
    }
    const QString native = QDir::toNativeSeparators(fi.absoluteFilePath());
    const QString params = fi.isDir()
        ? (QStringLiteral("\"") + native + QStringLiteral("\""))
        : (QStringLiteral("/select,\"") + native + QStringLiteral("\""));
    const std::wstring wparams = params.toStdWString();
    const HINSTANCE r = ::ShellExecuteW(nullptr, L"open", L"explorer.exe", wparams.c_str(), nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        if (errOut) *errOut = QStringLiteral("无法启动资源管理器");
        return false;
    }
    return true;
}
static void LocateAttrSubject(void)
{
    if (g_attrView.mode == 1) {
        QString err;
        if (!RevealPathInExplorer(g_attrView.path, &err)) {
            ShowStatusToast(QStringLiteral("定位失败：") + err);
        }
        return;
    }
    if (g_attrView.mode == 2) {
        const QString label = g_attrView.procLabel.isEmpty() ? QStringLiteral("未知进程") : g_attrView.procLabel;
        const QString img = ResolveProcessImagePath(g_attrView.identity, label);
        if (img.isEmpty()) {
            if (g_attrView.identity == QStringLiteral("pid:0") || g_attrView.identity == QStringLiteral("pid:4")) {
                ShowStatusToast(QStringLiteral("定位失败：") + label + QStringLiteral(" 是系统进程，没有可定位的程序文件"));
            } else {
                ShowStatusToast(QStringLiteral("定位失败：无法获取 ") + label + QStringLiteral(" 的可执行文件路径（映像未知或进程已退出）"));
            }
            return;
        }
        QString err;
        if (!RevealPathInExplorer(img, &err)) {
            ShowStatusToast(QStringLiteral("定位失败：") + err);
        }
    }
}

/* 宿主窗口阴影层把插件窗客户区只缩 1px，而 Qt 按系统厚边框给自己预留了约 7px/边；
   结果原生客户区比 QWidget 宽出 12px，右侧露出未绘制的白底。按真实 HWND 读一次
   客户区差，把外框宽度收回与 QWidget 一致（只修插件自身窗口，不动宿主公共层）。 */
static void SyncNativeWindowToWidgetClient(QWidget* widget)
{
    if (!widget) return;
    const HWND native = reinterpret_cast<HWND>(widget->winId());
    if (!native) return;
    RECT wr{}, cr{};
    if (!::GetWindowRect(native, &wr) || !::GetClientRect(native, &cr)) return;
    const int cliW = cr.right - cr.left, cliH = cr.bottom - cr.top;
    const int extraW = cliW - widget->width();
    const int extraH = cliH - widget->height();
    if (extraW <= 0 && extraH <= 0) return;
    const int newW = std::max(1, (int)(wr.right - wr.left) - std::max(0, extraW));
    const int newH = std::max(1, (int)(wr.bottom - wr.top) - std::max(0, extraH));
    ::SetWindowPos(native, nullptr, 0, 0, newW, newH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void DrawUI(QPainter& p)
{
    const xjsp::Window* w = xjsp::W(g_hwnd);
    if (!w) return;
    const int W = w->width(), H = w->height();
    const Layout L = MakeLayout(W, H);
    ClampScroll(L);
    const QFont fTitle = UiFont(18, true);
    const QFont fSub = UiFont(12);
    const QFont fSmall = UiFont(11);
    const QFont fRow = UiFont(12);
    const QFont fHead = UiFont(11, true);
    const QFont fTab = UiFont(12, true);

    /* 背景：皮肤 bg1→bg2 纵向渐层（与宿主插件窗同口径） */
    FillSkinBackdrop(p, QRect(0, 0, W, H));

    /* 顶栏 */
    DrawTextAt(p, QRectF(20, 12, 320, 28), Qt::AlignLeft, fTitle, g_th.text, QStringLiteral("磁盘活动"));
    DrawAlertMark(p, W);
    const int etwSt = g_etwState.load();
    QColor stCol = g_th.dim;
    QString stTxt;
    const uint64_t nowMsUi = (uint64_t)QDateTime::currentMSecsSinceEpoch();
    if (g_pickActive) {
        stCol = g_th.accent;
        stTxt = QStringLiteral("拖选目标窗口：按住左键拖到其他程序的窗口上松开（Esc 取消）");
    } else if (g_pickToastUntilMs > nowMsUi) {
        stCol = g_th.warn;
        stTxt = g_pickToast;
    } else if (etwSt == 1) { stCol = g_th.good; stTxt = QStringLiteral("正在监控 · ETW 实时（Microsoft-Windows-Kernel-File）"); }
    else if (etwSt == 2) { stCol = g_th.warn; stTxt = QStringLiteral("需要管理员权限才能开启 ETW 实时监控（请以管理员身份运行本程序）"); }
    else if (etwSt == 3) { stCol = g_th.bad; stTxt = QStringLiteral("监控启动失败: ") + QString::fromStdWString(g_etwErr); }
    else { stTxt = QStringLiteral("正在启动 ETW 监控…"); }
    DrawDashDot(p, QPointF(26, 56), 4.0, stCol);
    const QColor stTxtCol = g_pickActive ? g_th.accent
                            : ((g_pickToastUntilMs > nowMsUi) ? g_th.warn : g_th.dim);
    const bool undoOk = AlertHasUndo();
    const int stW = undoOk ? (W - 560 - 72) : (W - 560);
    DrawTextAt(p, QRectF(38, 44, stW, 24), Qt::AlignLeft, fSub, stTxtCol,
               Elide(fSub, stTxt, stW, Qt::ElideRight));
    if (undoOk) {
        const QRect ur = ToastUndoRect(W);
        const bool uh = (g_hoverKind == 21);
        const QColor ub = uh ? QColor(g_th.accent.red(), g_th.accent.green(), g_th.accent.blue(), 54) : g_th.panel;
        RoundBox(p, QRectF(ur), ub, uh ? g_th.accent : g_th.line, 11.0);
        DrawTextAt(p, QRectF(ur), Qt::AlignCenter, fSmall, uh ? g_th.text : g_th.accent, QStringLiteral("撤销"));
    }

    /* 暂停/继续界面刷新（ETW 采集与账本照常） */
    {
        const QRect pr = PauseButtonRect(W);
        const bool on = g_uiPaused;
        const bool hov = (g_hoverKind == 13);
        const QColor bg = on ? QColor(g_th.accent.red(), g_th.accent.green(), g_th.accent.blue(), 70)
                             : (hov ? g_th.hover : g_th.panel);
        RoundBox(p, QRectF(pr), bg, on ? g_th.accent : g_th.line, 17.0);
        const QColor ic = on ? g_th.text : g_th.dim;
        p.setPen(QPen(ic, 1.6, Qt::SolidLine, Qt::RoundCap));
        const qreal cy = pr.center().y();
        if (on) {
            const qreal ix = pr.left() + 16.0;
            p.setBrush(ic);
            const QPolygonF tri({ QPointF(ix - 3.2, cy - 4.6), QPointF(ix + 4.4, cy), QPointF(ix - 3.2, cy + 4.6) });
            p.drawPolygon(tri);
            p.setBrush(Qt::NoBrush);
        } else {
            const qreal ix = pr.left() + 17.0;
            p.drawLine(QPointF(ix - 2.4, cy - 4.5), QPointF(ix - 2.4, cy + 4.5));
            p.drawLine(QPointF(ix + 2.4, cy - 4.5), QPointF(ix + 2.4, cy + 4.5));
        }
        DrawTextAt(p, QRectF(pr.left() + 24, pr.top(), pr.width() - 28, pr.height()), Qt::AlignCenter,
                   fSmall, on ? g_th.text : g_th.dim, on ? QStringLiteral("继续") : QStringLiteral("暂停"));
    }

    /* 自身写盘自监控条（右上，给暂停/关闭按钮留出位置） */
    {
        const QRectF pill(W - 56 - 350, 22, 350, 34);
        RoundBox(p, pill, g_th.panel, g_th.line, 17.0);
        QColor dot = g_selfRate < 256 * 1024 ? g_th.good : (g_selfRate < 4 * 1024 * 1024 ? g_th.warn : g_th.bad);
        DrawDashDot(p, QPointF(pill.left() + 16, pill.center().y()), 4.0, dot);
        const QString s = QStringLiteral("本程序写盘 ") + FmtRate(g_selfRate) + QStringLiteral(" · 插件仅退出落盘");
        DrawTextAt(p, QRectF(pill.left() + 26, pill.top(), pill.width() - 34, pill.height()),
                   Qt::AlignLeft, fSmall, g_th.dim, s);
    }
    /* 关闭按钮（右上角 ✕；悬停高亮） */
    {
        const QRect cr = CloseButtonRect(W);
        const QRectF crf(cr);
        if (g_hoverKind == 5) RoundBox(p, crf, g_th.hover,
                                       g_th.line, 8.0);
        const QColor xc = (g_hoverKind == 5) ? g_th.text : g_th.dim;
        p.setPen(QPen(xc, 1.6, Qt::SolidLine, Qt::RoundCap));
        const QPointF c = crf.center();
        p.drawLine(QPointF(c.x() - 5.5, c.y() - 5.5), QPointF(c.x() + 5.5, c.y() + 5.5));
        p.drawLine(QPointF(c.x() + 5.5, c.y() - 5.5), QPointF(c.x() - 5.5, c.y() + 5.5));
    }
    p.setPen(QPen(g_th.line, 1.0));
    p.drawLine(QPointF(20, 74), QPointF(W - 20, 74));

    /* 关联详情页：占满列表区，复用同一顶栏与皮肤 */
    if (g_attrView.mode != 0) {
        DrawAttrDetail(p, L);
        return;
    }

    /* 范围标签 */
    static const char* kRangeTxt[5] = { "1 分钟", "10 分钟", "1 小时", "6 小时", "24 小时" };
    static const int kRangeVal[5] = { 60, 600, 3600, 21600, 86400 };
    for (int i = 0; i < 5; ++i) {
        const bool on = (g_rangeSec == kRangeVal[i]);
        const bool hov = (g_hoverKind == 1 && g_hoverIdx == i);
        RoundBox(p, L.range[i], on ? g_th.accent : (hov ? g_th.hover : g_th.panel),
                 on ? g_th.accent : g_th.line, 13.0);
        DrawTextAt(p, L.range[i], Qt::AlignCenter, fSub, on ? g_th.onAccent : g_th.dim,
                   QString::fromUtf8(kRangeTxt[i]));
    }
    /* 拖选窗口找进程（按住拖到其他程序窗口上松开；Esc 取消） */
    {
        const QRect pr = PickButtonRect();
        const bool on = g_pickActive;
        const bool hov = (g_hoverKind == 14);
        const QColor bg = on ? QColor(g_th.accent.red(), g_th.accent.green(), g_th.accent.blue(), 72)
                             : (hov ? g_th.hover : g_th.panel);
        RoundBox(p, QRectF(pr), bg, on ? g_th.accent : g_th.line, 13.0);
        const QColor ic = on ? g_th.text : (hov ? g_th.text : g_th.dim);
        p.setPen(QPen(ic, 1.5, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        const QPointF cc(pr.left() + 17.5, pr.center().y() + 0.5);
        p.drawEllipse(cc, 4.2, 4.2);
        p.drawLine(QPointF(cc.x() - 7.0, cc.y()), QPointF(cc.x() - 2.0, cc.y()));
        p.drawLine(QPointF(cc.x() + 2.0, cc.y()), QPointF(cc.x() + 7.0, cc.y()));
        p.drawLine(QPointF(cc.x(), cc.y() - 7.0), QPointF(cc.x(), cc.y() - 2.0));
        p.drawLine(QPointF(cc.x(), cc.y() + 2.0), QPointF(cc.x(), cc.y() + 7.0));
        DrawTextAt(p, QRectF(pr.left() + 32, pr.top(), pr.width() - 38, pr.height()), Qt::AlignVCenter | Qt::AlignLeft,
                   fSmall, on ? g_th.text : (hov ? g_th.text : g_th.dim),
                   on ? QStringLiteral("拖到目标窗口上松开…") : QStringLiteral("拖选窗口找进程"));
    }

    /* 曲线面板由 DaChartView 子控件独立绘制（只重画曲线区域，≈30fps 平滑滚动） */
    /* 视图标签 */
    static const char* kViewTxt[3] = { "进程", "目录", "文件" };
    for (int i = 0; i < 3; ++i) {
        const bool on = (g_tab == i);
        const bool hov = (g_hoverKind == 2 && g_hoverIdx == i);
        DrawTextAt(p, L.view[i], Qt::AlignCenter, fTab, on ? g_th.accent : (hov ? g_th.text : g_th.dim),
                   QString::fromUtf8(kViewTxt[i]));
        if (on) {
            p.setPen(QPen(g_th.accent, 2.0));
            p.drawLine(QPointF(L.view[i].left() + 6, L.view[i].bottom() - 1),
                       QPointF(L.view[i].right() - 6, L.view[i].bottom() - 1));
        }
    }
    if (L.hasBack) {
        const bool hov = (g_hoverKind == 3);
        RoundBox(p, L.back, hov ? QColor(g_th.accent.red(), g_th.accent.green(), g_th.accent.blue(), 46) : g_th.panel,
                 g_th.line, 14.0);
        DrawTextAt(p, L.back, Qt::AlignCenter, fSmall, g_th.accent, QStringLiteral("← 返回全部"));
    }

    /* 选定范围信息（目录/驱动器下钻） */
    if (!g_scope.isEmpty()) {
        DrawTextAt(p, QRectF(20, L.scopeY, 60, 22), Qt::AlignLeft, fSmall, g_th.dim, QStringLiteral("范围"));
        DrawTextAt(p, QRectF(64, L.scopeY, W - 90, 22), Qt::AlignLeft, fSub, g_th.accent,
                   Elide(fSub, g_scope, W - 90, Qt::ElideMiddle));
        DrawTextAt(p, QRectF(20, L.scopeY + 22, 60, 22), Qt::AlignLeft, fSmall, g_th.dim, QStringLiteral("引擎"));
        DrawTextAt(p, QRectF(64, L.scopeY + 22, W - 90, 22), Qt::AlignLeft, fSub, g_th.text,
                   Elide(fSub, g_scopeEng.isEmpty() ? QStringLiteral("查询中…") : g_scopeEng, W - 90, Qt::ElideRight));
        QString ptxt;
        const size_t topN = std::min<size_t>(g_scopeTopProcs.size(), 6);
        for (size_t i = 0; i < topN; ++i) {
            if (i) ptxt += QStringLiteral("   ·   ");
            ptxt += g_scopeTopProcs[i].name + QStringLiteral(" 读") + FmtBytes(g_scopeTopProcs[i].rd) +
                    QStringLiteral(" / 写") + FmtBytes(g_scopeTopProcs[i].wr);
        }
        if (ptxt.isEmpty()) ptxt = QStringLiteral("暂无读写记录");
        DrawTextAt(p, QRectF(20, L.scopeY + 44, 132, 22), Qt::AlignLeft, fSmall, g_th.dim, QStringLiteral("读写此范围的进程"));
        DrawTextAt(p, QRectF(154, L.scopeY + 44, W - 176, 22), Qt::AlignLeft, fSub, g_th.text,
                   Elide(fSub, ptxt, W - 176, Qt::ElideRight));
    }

    /* 列表表头 */
    const int xR = W - 24;
    const int colProcRead = (int)(W * 0.64);
    const int colProcWrite = (int)(W * 0.82);
    const int colDirRd = xR - 380, colDirWr = xR - 250, colDirCr = xR - 140, colDirDel = xR - 70;
    {
        const SortState& st = g_mainSort[g_tab];
        auto drawHead = [&](int key, const QString& base, const QColor& baseCol, Qt::Alignment align) {
            const QRect hr = MainHeaderRect(L, g_tab, key);
            const bool active = (st.col == key);
            const bool hov = (g_hoverKind == 15 && g_hoverIdx == key);
            QColor hb = g_th.accent; hb.setAlpha(active ? (hov ? 42 : 18) : 28);
            PaintHeaderCell(p, hr, align, fHead, active ? g_th.accent : (hov ? g_th.text : baseCol),
                            hb, active || hov, base, active, st.desc);
        };
        if (g_tab == 0) {
            drawHead(M_NAME, QStringLiteral("进程"), g_th.dim, Qt::AlignLeft);
            drawHead(M_RD, QStringLiteral("读取"), g_th.read, Qt::AlignRight);
            drawHead(M_WR, QStringLiteral("写入"), g_th.write, Qt::AlignRight);
            drawHead(M_PCT, QStringLiteral("写入占比"), g_th.dim, Qt::AlignRight);
        } else if (g_tab == 1) {
            drawHead(M_NAME, QStringLiteral("目录（点一行下钻）"), g_th.dim, Qt::AlignLeft);
            drawHead(M_RD, QStringLiteral("读取"), g_th.read, Qt::AlignRight);
            drawHead(M_WR, QStringLiteral("写入"), g_th.write, Qt::AlignRight);
            drawHead(M_CR, QStringLiteral("新建"), g_th.dim, Qt::AlignRight);
            drawHead(M_DEL, QStringLiteral("删除"), g_th.dim, Qt::AlignRight);
            drawHead(M_REN, QStringLiteral("改名"), g_th.dim, Qt::AlignRight);
        } else {
            drawHead(M_NAME, QStringLiteral("文件（点一行查哪些进程读写过）"), g_th.dim, Qt::AlignLeft);
            drawHead(M_RD, QStringLiteral("读取"), g_th.read, Qt::AlignRight);
            drawHead(M_WR, QStringLiteral("写入"), g_th.write, Qt::AlignRight);
        }
        p.setPen(QPen(g_th.line, 1.0));
        p.drawLine(QPointF(20, L.listHeadY + 22), QPointF(W - 20, L.listHeadY + 22));
    }

    /* 行 */
    const int rows = RowCount();
    const int scroll = std::clamp(g_listScroll[g_tab], 0, std::max(0, rows - L.maxRows));
    const int show = std::max(0, std::min(rows - scroll, L.maxRows));
    if (rows == 0) {
        DrawTextAt(p, QRectF(24, L.listTop + 6, W - 48, 28), Qt::AlignLeft, fSub, g_th.dim,
                   g_tab == 0 ? QStringLiteral("暂无 I/O 记录 — 空闲或未获取管理员权限时不会有事件")
                              : (g_tab == 1 ? QStringLiteral("此范围内暂无目录读写记录")
                                            : QStringLiteral("此范围内暂无文件读写记录")));
    }
    const QFont fNum = NumFont(11);
    for (int vi = 0; vi < show; ++vi) {
        const int i = scroll + vi;
        const qreal y = (qreal)(L.listTop + vi * L.rowH);
        if (g_hoverKind == 4 && g_hoverIdx == i) {
            DrawRowHoverPill(p, RowHoverRect(14, y, W - 28, L.rowH), 6.0);
        }
        const QRectF rowR(24, y, W - 48, L.rowH);
        if (g_tab == 0) {
            const SnapProc& sp = g_sProcs[(size_t)i];
            const QString nm = sp.name + QStringLiteral("  (") + QString::number(sp.pid) + QLatin1Char(')');
            DrawProcessIconAt(p, 24, (int)y + L.rowH / 2, sp.name);
            const qreal nameW = (qreal)(colProcRead - 150);
            const QFont fSelfBadge = UiFont(9, true);
            const QString selfLabel = QStringLiteral("本程序");
            const QFontMetrics fmSelf(fSelfBadge);
            const qreal selfW = sp.self ? (qreal)fmSelf.horizontalAdvance(selfLabel) + 14.0 : 0.0;
            const qreal selfGap = sp.self ? 8.0 : 0.0;
            /* Argus 风格：进程名右侧的类型标签（句柄泄漏 / 跨目录写入 / 读取后删除 …） */
            int alertCnt = 0;
            const SnapAlert* al = PrimaryAlertForProg(sp.progId, &alertCnt);
            const QFont fAlertTag = UiFont(9, true);
            const QString alertLabel = al ? (al->tag + (alertCnt > 1 ? QStringLiteral(" +%1").arg(alertCnt - 1) : QString())) : QString();
            const qreal alertW = al ? (qreal)QFontMetrics(fAlertTag).horizontalAdvance(alertLabel) + 14.0 : 0.0;
            const qreal alertGap = al ? 8.0 : 0.0;
            const qreal textW = std::max<qreal>(0.0, nameW - selfW - selfGap - alertW - alertGap);
            const QString shownNm = Elide(fRow, nm, (int)textW, Qt::ElideRight);
            const qreal nameAdv = (qreal)QFontMetrics(fRow).horizontalAdvance(shownNm);
            DrawTextAt(p, QRectF(44, y, textW, L.rowH), Qt::AlignLeft, fRow, sp.self ? g_th.accent : g_th.text, shownNm);
            if (sp.self) {
                /* "本程序" 做成固定高 16px 的紧凑胶囊：与行文字光学中心对齐，避免中文回退字形看起来高低不齐 */
                const qreal tx = 44.0 + nameAdv + selfGap;
                const QRectF badge(tx, y + (L.rowH - 16) / 2 + 1, selfW, 16.0);
                QColor bf = g_th.accent; bf.setAlpha(26);
                QColor bd = g_th.accent; bd.setAlpha(120);
                p.setPen(QPen(bd, 1.0));
                p.setBrush(bf);
                p.drawRoundedRect(badge.adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
                DrawTextAt(p, badge, Qt::AlignCenter, fSelfBadge, g_th.accent, selfLabel);
            }
            if (al) {
                const qreal ax = 44.0 + nameAdv + (sp.self ? (selfGap + selfW + alertGap) : alertGap);
                const QRectF abadge(ax, y + (L.rowH - 16) / 2 + 1, alertW, 16.0);
                QColor af = g_th.warn; af.setAlpha(26);
                QColor ad = g_th.warn; ad.setAlpha(125);
                p.setPen(QPen(ad, 1.0));
                p.setBrush(af);
                p.drawRoundedRect(abadge.adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
                DrawTextAt(p, abadge, Qt::AlignCenter, fAlertTag, g_th.warn, alertLabel);
            }
            const QColor rdCol = (al && al->kind == AK_READ_DELETE) ? g_th.warn : (sp.rd ? g_th.read : g_th.dim);
            const QColor wrCol = (al && al->kind == AK_WRITE_DIRS) ? g_th.warn : (sp.wr ? g_th.write : g_th.dim);
            DrawTextAt(p, QRectF(colProcRead - 110, y, 110, L.rowH), Qt::AlignRight, fNum, rdCol, FmtBytes(sp.rd));
            DrawTextAt(p, QRectF(colProcWrite - 110, y, 110, L.rowH), Qt::AlignRight, fNum, wrCol, FmtBytes(sp.wr));
            const double pct = g_totalWr ? (double)sp.wr * 100.0 / (double)g_totalWr : 0.0;
            const QColor pctCol = (al && al->kind == AK_HANDLE) ? g_th.warn : g_th.dim;
            DrawTextAt(p, QRectF(xR - 70, y, 70, L.rowH), Qt::AlignRight, fNum, pctCol,
                       QString::number(pct, 'f', 1) + QLatin1Char('%'));
        } else if (g_tab == 1) {
            const SnapDir& sd = g_sDirs[(size_t)i];
            DrawFolderIconAt(p, 24, (int)y + L.rowH / 2);
            DrawTextAt(p, QRectF(44, y, colDirRd - 150, L.rowH), Qt::AlignLeft, fRow, g_th.text,
                       Elide(fRow, sd.path, colDirRd - 150, Qt::ElideMiddle));
            DrawTextAt(p, QRectF(colDirWr - 100, y, 100, L.rowH), Qt::AlignRight, fNum,
                       sd.wr ? g_th.write : g_th.dim, FmtBytes(sd.wr));
            DrawTextAt(p, QRectF(colDirRd - 100, y, 100, L.rowH), Qt::AlignRight, fNum,
                       sd.rd ? g_th.read : g_th.dim, FmtBytes(sd.rd));
            DrawTextAt(p, QRectF(colDirCr - 50, y, 50, L.rowH), Qt::AlignRight, fNum,
                       sd.cr ? g_th.text : g_th.dim, QString::number(sd.cr));
            DrawTextAt(p, QRectF(colDirDel - 50, y, 50, L.rowH), Qt::AlignRight, fNum,
                       sd.del ? g_th.bad : g_th.dim, QString::number(sd.del));
            DrawTextAt(p, QRectF(xR - 50, y, 50, L.rowH), Qt::AlignRight, fNum,
                       sd.ren ? g_th.text : g_th.dim, QString::number(sd.ren));
        } else {
            const SnapFile& sf = g_sFiles[(size_t)i];
            DrawFileIconAt(p, 24, (int)y + L.rowH / 2, sf.path);
            DrawTextAt(p, QRectF(44, y, xR - 230 - 60, L.rowH), Qt::AlignLeft, fRow, g_th.text,
                       Elide(fRow, sf.path, xR - 230 - 60, Qt::ElideMiddle));
            DrawTextAt(p, QRectF(xR - 230, y, 110, L.rowH), Qt::AlignRight, fNum,
                       sf.rd ? g_th.read : g_th.dim, FmtBytes(sf.rd));
            DrawTextAt(p, QRectF(xR - 110, y, 110, L.rowH), Qt::AlignRight, fNum,
                       sf.wr ? g_th.write : g_th.dim, FmtBytes(sf.wr));
        }
    }
    DrawScrollBar(p, CalcScrollBar(MainListScrollArea(L), rows, L.maxRows, scroll), g_scrollDragArea == 1);

    /* 页脚 */
    const QString footNote = (g_rangeSec > 3600)
        ? QStringLiteral("长时档: 曲线/概况为全局 1 分钟桶（24 小时环）· 榜单统计最近 1 小时 · 仅退出时落盘一次")
        : QStringLiteral("数据来源: ETW Kernel-File 实时事件 · 点表头排序（同列三击复位） · 点行下钻关联账本 · 仅退出时落盘一次（运行期不写盘）");
    DrawTextAt(p, QRectF(20, L.footerY, W - 220, 20), Qt::AlignLeft, fSmall, g_th.dim, footNote);
    if (g_eventsLost.load() > 0) {
        DrawTextAt(p, QRectF(W - 200, L.footerY, 176, 20), Qt::AlignRight, fSmall, g_th.warn,
                   QStringLiteral("丢失事件 ") + QString::number((qulonglong)g_eventsLost.load()) + QStringLiteral("（统计不完整）"));
    } else {
        DrawTextAt(p, QRectF(W - 200, L.footerY, 176, 20), Qt::AlignRight, fSmall, g_th.dim,
                   QStringLiteral("事件丢失 0"));
    }
}

/* ==================== 窗口过程 ==================== */
static void OpenWindow(const QString& scopePath);

static void CloseOwnWindow(void);
static LRESULT CALLBACK DaWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCHITTEST: {
        /* 顶栏可拖动窗口（关闭按钮除外）；其余区域交给客户区处理 */
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        RECT rc{};
        xjsp::GetClientRect(hwnd, &rc);
        const QPoint hp(pt.x, pt.y);
        const bool headerBtn = (AlertEntryVisible() && AlertMarkRect(rc.right).contains(hp)) ||
                               (AlertHasUndo() && ToastUndoRect(rc.right).contains(hp));
        if (pt.y >= 0 && pt.y < 78 && !headerBtn && !CloseButtonRect(rc.right).contains(hp) &&
            !PauseButtonRect(rc.right).contains(hp)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_CREATE: {
        g_uiPaused = false; g_pauseMs = 0; g_focusMode = 0;
        g_alertMenuOpen = false;
        g_undoIgnoreName.clear();
        g_undoIgnoreUntilMs = 0;
        ClearFrozen();
        g_pointerInList = false; g_chartHovering = false; g_chartHoverLocalX = -1.0;
        g_chartDrag = false; g_chartDragMoved = false;
        xjsp::Window* w = xjsp::W(hwnd);
        if (w) {
            w->SetChromeHeight(0);
            w->SetMessageTimer(1, 1000);   /* 1 秒刷新: 曲线/速率/榜表按秒更新；曲线的圆滑由平滑贝塞尔负责 */
        }
        ApplySkin();
        RefreshScopeEngine();
        ComputeSnapshot();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        xjsp::Window* w = xjsp::W(hwnd);
        QPainter* painter = w ? w->CurrentPainter() : nullptr;
        if (painter) DrawUI(*painter);
        return 0;
    }
    case WM_TIMER: {
        if (wp != 1) return 0;
        xjsp::Window* w = xjsp::W(hwnd);
        if (!w) return 0;
        const uint64_t nowSec = (uint64_t)QDateTime::currentSecsSinceEpoch();
        if (!w->isVisible()) return 0;        /* 隐藏时不做计算/不重绘；采样有效性由后台维护线程登记 */
        if (g_uiPaused) return 0;             /* 暂停只冻结界面；ETW 采集与账本照常，后台线程继续登记采样有效 */
        static int tick = 0;
        ++tick;
        ComputeSnapshot();                        /* 每 1 秒: 曲线 + 速率 + 榜表一起刷新 */
        if (tick % 10 == 0) QueryEventsLost();
        if (tick % 30 == 0 && !g_scope.isEmpty()) RefreshScopeEngine();
        RefreshAlertOverlay();
        w->InvalidateClientRect(nullptr);
        return 0;
    }
    case WM_MOUSEMOVE: {
        xjsp::Window* w = xjsp::W(hwnd);
        if (!w) return 0;
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (g_alertMenuOpen) {
            const Layout L = MakeLayout(w->width(), w->height());
            const Hit mh = HitTestXY(L, x, y);
            if (mh.kind != g_hoverKind || mh.idx != g_hoverIdx) {
                g_hoverKind = mh.kind; g_hoverIdx = mh.idx;
                w->setCursor((mh.kind == 19 || mh.kind == 22) ? Qt::PointingHandCursor : Qt::ArrowCursor);
                RefreshAlertOverlay();
                w->InvalidateClientRect(nullptr);
            }
            return 0;
        }
        if (g_pickActive) {
            UpdateWindowPickAt(w->mapToGlobal(QPoint(x, y)));
            return 0;
        }
        if (g_scrollDragArea) {
            g_pointerInList = true;
            const Layout L = MakeLayout(w->width(), w->height());
            ClampScroll(L);
            if (g_scrollDragArea == 1) {
                const ScrollBarG sb = CalcScrollBar(MainListScrollArea(L), RowCount(), L.maxRows, g_listScroll[g_tab]);
                g_listScroll[g_tab] = ScrollFromThumbY(sb, y, g_scrollDragGrab, RowCount(), L.maxRows);
            } else {
                const int total = AttrRowCount(), visible = AttrMaxRows(L);
                const ScrollBarG sb = CalcScrollBar(AttrListScrollArea(L), total, visible, g_attrScroll);
                g_attrScroll = ScrollFromThumbY(sb, y, g_scrollDragGrab, total, visible);
            }
            if (g_hoverKind == 4 || g_hoverKind == 8) { g_hoverKind = 0; g_hoverIdx = -1; }
            w->InvalidateClientRect(nullptr);
            return 0;
        }
        if (g_chartDrag) { ChartSelMove(w->width(), (double)x); return 0; }
        const Layout L = MakeLayout(w->width(), w->height());
        ClampScroll(L);
        g_pointerInList = (g_attrView.mode == 0)
            ? MainListScrollArea(L).contains(QPoint(x, y))
            : AttrListScrollArea(L).contains(QPoint(x, y));
        const Hit h = HitTestXY(L, x, y);
        const bool inChart = (h.kind == 6);
        if (inChart) {
            g_chartHovering = true;
            g_chartHoverLocalX = (double)x - (double)L.chart.left();
            RefreshChartView();
        } else if (g_chartHovering) {
            g_chartHovering = false;
            RefreshChartView();
        }
        if (h.kind != g_hoverKind || h.idx != g_hoverIdx) {
            const int oldKind = g_hoverKind;
            g_hoverKind = h.kind; g_hoverIdx = h.idx;
            if (h.kind == 3 || h.kind == 4 || h.kind == 2 || h.kind == 5 || h.kind == 7 || h.kind == 8 ||
                h.kind == 11 || h.kind == 12 || h.kind == 13 || h.kind == 14 || h.kind == 15 || h.kind == 16 ||
                h.kind == 17 || h.kind == 18 || h.kind == 19 || h.kind == 20 || h.kind == 21 || h.kind == 22)
                w->setCursor(Qt::PointingHandCursor);
            else if (h.kind == 6) w->setCursor(Qt::CrossCursor);
            else w->setCursor(Qt::ArrowCursor);
            if (h.kind != 6 && oldKind != 6) w->InvalidateClientRect(nullptr);
            else if (h.kind == 6 && oldKind != 6) w->InvalidateClientRect(nullptr);   /* 清掉旧行/按钮悬停态 */
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_pickActive) {
            if (xjsp::Window* w = xjsp::W(hwnd))
                UpdateWindowPickAt(w->mapToGlobal(QPoint(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))));
            FinishWindowPick(true);
            return 0;
        }
        if (g_scrollDragArea) {
            g_scrollDragArea = 0;
            if (xjsp::Window* w = xjsp::W(hwnd)) w->InvalidateClientRect(nullptr);
            return 0;
        }
        if (g_chartDrag) {
            ChartSelRelease((double)GET_X_LPARAM(lp));
            return 0;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        xjsp::Window* w = xjsp::W(hwnd);
        if (!w) return 0;
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (!delta) return 0;
        const Layout L = MakeLayout(w->width(), w->height());
        ClampScroll(L);
        const int steps = std::max(1, std::abs(delta) / 120) * (delta > 0 ? -1 : 1) * 3;
        bool changed = false;
        if (g_attrView.mode != 0) {
            if (pt.y >= AttrRowTop() && pt.y < L.footerY - 8) {
                const int old = g_attrScroll;
                g_attrScroll = std::clamp(g_attrScroll + steps, 0, std::max(0, AttrRowCount() - AttrMaxRows(L)));
                changed = (old != g_attrScroll);
            }
        } else if (pt.y >= L.listTop && pt.y < L.footerY - 4) {
            const int old = g_listScroll[g_tab];
            g_listScroll[g_tab] = std::clamp(g_listScroll[g_tab] + steps, 0, std::max(0, RowCount() - L.maxRows));
            changed = (old != g_listScroll[g_tab]);
        }
        if (changed) {
            if (g_hoverKind == 4 || g_hoverKind == 8) { g_hoverKind = 0; g_hoverIdx = -1; }
            w->InvalidateClientRect(nullptr);
        }
        return 0;
    }
    case WM_MOUSELEAVE: {
        g_pointerInList = false;
        if (g_chartHovering) { g_chartHovering = false; RefreshChartView(); }
        if (g_hoverKind != 0 || g_hoverIdx != -1) {
            g_hoverKind = 0; g_hoverIdx = -1;
            if (g_alertMenuOpen) RefreshAlertOverlay();
            if (xjsp::Window* w = xjsp::W(hwnd)) w->InvalidateClientRect(nullptr);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        xjsp::Window* w = xjsp::W(hwnd);
        if (!w) return 0;
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (g_alertMenuOpen) {
            const QPoint pt(x, y);
            int pick = -1;
            const int n = AlertMenuShownItems();
            for (int i = 0; i < n; ++i)
                if (AlertMenuItemRect(w->width(), i).contains(pt)) { pick = i; break; }
            if (pick >= 0 && pick < (int)g_sAlerts.size()) {
                const uint32_t progId = g_sAlerts[(size_t)pick].progId;
                const QString nm = g_sAlerts[(size_t)pick].name;
                const int pickKind = g_sAlerts[(size_t)pick].kind;
                g_alertMenuOpen = false;
                g_hoverKind = 0; g_hoverIdx = -1;
                RefreshAlertOverlay();
                w->setCursor(Qt::ArrowCursor);
                OpenAttrProcView(progId, nm, pickKind);
                return 0;
            }
            if (AlertIgnoredCount() > 0 && AlertMenuFooterRect(w->width()).contains(pt)) {
                AlertClearIgnored();
                g_alertMenuOpen = false;
                g_hoverKind = 0; g_hoverIdx = -1;
                ComputeSnapshot();
                ShowStatusToast(QStringLiteral("已恢复全部被忽略的程序"), 2600);
                RefreshAlertOverlay();
                w->InvalidateClientRect(nullptr);
                return 0;
            }
            g_alertMenuOpen = false;
            g_hoverKind = 0; g_hoverIdx = -1;
            RefreshAlertOverlay();
            w->setCursor(Qt::ArrowCursor);
            w->InvalidateClientRect(nullptr);
            return 0;
        }
        const Layout L = MakeLayout(w->width(), w->height());
        ClampScroll(L);
        const Hit h = HitTestXY(L, x, y);
        if (h.kind == 18) {
            g_alertMenuOpen = !g_alertMenuOpen;
            g_hoverKind = 0; g_hoverIdx = -1;
            RefreshAlertOverlay();
            w->setCursor(Qt::ArrowCursor);
            w->InvalidateClientRect(nullptr);
            return 0;
        }
        if (h.kind == 20) {
            if (const SnapAlert* da = DetailAlert()) IgnoreAlertProgram(da->name);
            return 0;
        }
        if (h.kind == 21) {
            UndoIgnoreAlertProgram();
            return 0;
        }
        if (h.kind == 15) {
            const int tab = g_tab;
            ToggleSortState(g_mainSort[tab], h.idx, h.idx != M_NAME);
            g_listScroll[tab] = 0;
            g_pointerInList = false;
            if (g_uiPaused && g_frozenValid) ResortMainFromFrozen();   /* 暂停: 全量冻结集重排，不刷新数值 */
            else ComputeSnapshot();
            w->InvalidateClientRect(nullptr);
            return 0;
        }
        if (h.kind == 16) {
            const int mi = std::clamp(g_attrView.mode - 1, 0, 1);
            /* PID 是标识列，首击升序更符合直觉；其余数值列首击降序、名称列首击升序 */
            ToggleSortState(g_attrSort[mi], h.idx, h.idx != AC_NAME && h.idx != AC_PID);
            g_attrScroll = 0;
            g_pointerInList = false;
            if (g_uiPaused && g_frozenValid) ResortAttrFromFrozen();
            else ComputeSnapshot();
            w->InvalidateClientRect(nullptr);
            return 0;
        }
        if (h.kind == 9 || h.kind == 10) {
            const bool attr = (h.kind == 10);
            const QRect area = attr ? AttrListScrollArea(L) : MainListScrollArea(L);
            const int total = attr ? AttrRowCount() : RowCount();
            const int visible = attr ? AttrMaxRows(L) : L.maxRows;
            int& scroll = attr ? g_attrScroll : g_listScroll[g_tab];
            const ScrollBarG sb = CalcScrollBar(area, total, visible, scroll);
            if (sb.ok) {
                g_scrollDragArea = attr ? 2 : 1;
                if (sb.thumb.contains(QPoint(x, y))) {
                    g_scrollDragGrab = y - sb.thumb.top();
                } else {
                    g_scrollDragGrab = sb.thumb.height() / 2;
                    scroll = ScrollFromThumbY(sb, y, g_scrollDragGrab, total, visible);
                }
                g_hoverKind = 0; g_hoverIdx = -1;
                w->InvalidateClientRect(nullptr);
            }
            return 0;
        }
        if (h.kind == 14) {
            StartWindowPick();
            return 0;
        }
        if (h.kind == 13) {
            ToggleUiPaused();
            w->InvalidateClientRect(nullptr);
            RefreshChartView();
            return 0;
        }
        if (h.kind == 11 || h.kind == 12) {
            const int want = (h.kind == 11) ? 1 : 2;
            g_focusMode = (g_focusMode == want) ? 0 : want;
            w->InvalidateClientRect(nullptr);
            RefreshChartView();
            return 0;
        }
        if (h.kind == 6) {
            ChartSelPress(w->width(), (double)x);
            return 0;
        }
        if (h.kind == 17) {
            LocateAttrSubject();
            return 0;
        }
        if (h.kind == 7) {
            AttrGoBack();
            return 0;
        }
        if (h.kind == 8 && h.idx >= 0) {
            if (g_attrView.mode == 1 && h.idx < (int)g_sAttrProcs.size()) {
                const AttrProcAgg& a = g_sAttrProcs[(size_t)h.idx];
                OpenAttrProcIdentityView(QString::fromUtf8(a.image.data(), (int)a.image.size()),
                                         QString::fromUtf8(a.proc.data(), (int)a.proc.size()));
            } else if (g_attrView.mode == 2 && h.idx < (int)g_sAttrFiles.size()) {
                const AttrFileAgg& a = g_sAttrFiles[(size_t)h.idx];
                OpenAttrFileView(QString::fromUtf8(a.path.data(), (int)a.path.size()));
            }
            return 0;
        }
        if (h.kind == 5) {
            /* 延迟到本次消息返回后再同步关窗析构，避免在自身消息栈内 delete 自己 */
            QTimer::singleShot(0, []() { CloseOwnWindow(); });
        } else if (h.kind == 1) {
            static const int kRangeVal[5] = { 60, 600, 3600, 21600, 86400 };
            g_rangeSec = kRangeVal[h.idx];
            g_selActive = false;                   /* 切范围档 = 回到实时窗口，清掉历史选区 */
            g_listScroll[0] = g_listScroll[1] = g_listScroll[2] = 0;
            g_hoverKind = 0; g_hoverIdx = -1;
            g_pointerInList = false;
            ComputeSnapshot();          /* 切范围档需按新窗口重算；暂停时也重建一次冻结快照，避免表头与榜单错位 */
            w->InvalidateClientRect(nullptr);
            RefreshChartView();
        } else if (h.kind == 2) {
            g_tab = h.idx;
            g_hoverKind = 0; g_hoverIdx = -1;
            g_pointerInList = false;
            if (!g_uiPaused) ComputeSnapshot();
            w->InvalidateClientRect(nullptr);
        } else if (h.kind == 3) {
            g_scope.clear();
            g_listScroll[0] = g_listScroll[1] = g_listScroll[2] = 0;
            g_pointerInList = false;
            g_hoverKind = 0; g_hoverIdx = -1;
            g_scrollDragArea = 0;
            RefreshScopeEngine();
            ComputeSnapshot();          /* 返回全部范围必须按无范围重算；暂停时也重建一次冻结快照 */
            w->InvalidateClientRect(nullptr);
        } else if (h.kind == 4 && h.idx >= 0) {
            if (g_tab == 0 && h.idx < (int)g_sProcs.size()) {
                OpenAttrProcView(g_sProcs[(size_t)h.idx].progId, g_sProcs[(size_t)h.idx].name);
            } else if (g_tab == 1 && h.idx < (int)g_sDirs.size()) {
                g_scope = CanonPath(g_sDirs[(size_t)h.idx].path);
                g_listScroll[0] = g_listScroll[1] = g_listScroll[2] = 0;
                g_pointerInList = false;   /* 点目录行下钻时指针仍停在列表上：不能拿上一范围的锁序套新范围 */
                g_hoverKind = 0; g_hoverIdx = -1;
                g_scrollDragArea = 0;
                RefreshScopeEngine();
                ComputeSnapshot();
                w->InvalidateClientRect(nullptr);
            } else if (g_tab == 2 && h.idx < (int)g_sFiles.size()) {
                OpenAttrFileView(g_sFiles[(size_t)h.idx].path);
            }
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == 27 && g_pickActive) { FinishWindowPick(false); return 0; }
        if (wp == 27 && g_alertMenuOpen) {
            g_alertMenuOpen = false;
            g_hoverKind = 0; g_hoverIdx = -1;
            RefreshAlertOverlay();
            if (xjsp::Window* w = xjsp::W(hwnd)) {
                w->setCursor(Qt::ArrowCursor);
                w->InvalidateClientRect(nullptr);
            }
            return 0;
        }
        return 0;
    case WM_SIZE:
        PositionChartView();
        RefreshAlertOverlay();
        if (xjsp::Window* w = xjsp::W(hwnd)) SyncNativeWindowToWidgetClient(w);
        return 0;
    case WM_DESTROY:
        DestroyWindowPick();
        ClearFrozen();
        g_scrollDragArea = 0;
        g_alertMenuOpen = false;
        g_pointerInList = false;
        g_chartHovering = false;
        g_chartDrag = false; g_chartDragMoved = false;
        if (hwnd == g_hwnd) { g_hwnd = nullptr; g_chartView = nullptr; g_alertOverlay = nullptr; g_mainWinOpen.store(false, std::memory_order_relaxed); }
        return 0;
    default:
        return 0;
    }
}

static void OpenWindow(const QString& scopePath)
{
    g_attrView = AttrView();          /* 从菜单/状态栏打开 = 回到正常榜单 */
    g_attrBack.clear();
    g_attrScroll = 0;
    g_listScroll[0] = g_listScroll[1] = g_listScroll[2] = 0;
    g_scrollDragArea = 0;
    g_alertMenuOpen = false;
    g_hoverKind = 0; g_hoverIdx = -1;
    g_pointerInList = false; g_chartHovering = false; g_chartHoverLocalX = -1.0;
    g_chartDrag = false; g_chartDragMoved = false;
    const QString cs = CanonPath(scopePath);
    if (!cs.isEmpty()) {
        g_scope = cs;
        g_tab = 1;                        /* 从目录/驱动器进来先看目录榜 */
        RefreshScopeEngine();
    }
    ApplySkin();
    if (g_hwnd) {
        xjsp::Window* w = xjsp::W(g_hwnd);
        if (w) {
            if (w->isMinimized()) w->showNormal();
            w->show(); w->raise(); w->activateWindow();
            PositionChartView();
            ComputeSnapshot();
            RefreshChartView();
            w->InvalidateClientRect(nullptr);
        }
        if (g_host && g_host->Summon) g_host->Summon(g_ctx, g_hwnd);
        return;
    }
    xjsp::Window* w = new xjsp::Window(QStringLiteral("disk-activity"), QStringLiteral("磁盘活动"));
    g_hwnd = xjsp::ToHWND(w);
    g_mainWinOpen.store(true, std::memory_order_relaxed);
    w->SetMessageProc(DaWndProc);
    w->SetChromeHeight(0);
    DaWndProc(g_hwnd, WM_CREATE, 0, 0);
    w->ShowCentered(1120, 780);
    SyncNativeWindowToWidgetClient(w);
    QTimer::singleShot(0, w, [w]() { SyncNativeWindowToWidgetClient(w); });
    if (!g_chartView) g_chartView = new DaChartView(w);
    PositionChartView();
    g_chartView->show();
    ComputeSnapshot();
    if (g_host && g_host->Summon) g_host->Summon(g_ctx, g_hwnd);
}

/* 宿主结果列表右键「查看读写来源」：打开主窗并直达该文件的关联详情（不依赖它是否在实时文件榜里） */
static void OpenWindowForFile(const QString& path)
{
    const QString cs = CanonPath(path);
    if (cs.isEmpty()) return;
    OpenWindow(QString());
    g_scope.clear();
    RefreshScopeEngine();
    g_selActive = false; g_selA = g_selB = 0;
    g_attrView = AttrView();
    g_attrView.mode = 1;
    g_attrView.path = cs;
    g_attrBack.clear();
    g_attrScroll = 0;
    PositionChartView();
    ComputeSnapshot();
    RefreshChartView();
    RefreshMainWindow();
}

/* 预览面板/窗口拾取点进程：按映像身份打开主窗并直达「该进程读写过的文件」 */
static void OpenWindowForProc(uint32_t progId, const QString& procName)
{
    if (procName.isEmpty()) return;
    OpenWindow(QString());
    g_scope.clear();
    RefreshScopeEngine();
    g_selActive = false; g_selA = g_selB = 0;
    g_attrView = MakeProcAttrView(progId, procName);
    g_attrBack.clear();
    g_attrScroll = 0;
    PositionChartView();
    ComputeSnapshot();
    RefreshChartView();
    RefreshMainWindow();
}

/* ==================== 插件固定导出 ==================== */
extern "C" __declspec(dllexport) const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void)
{
    static const XjsPluginInfo info = { XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "disk-activity", "1.17.1" };
    return &info;
}
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host)
{
    g_ctx = ctx;
    g_host = host;
    g_ownPid = GetCurrentProcessId();
    g_mainWinOpen.store(false, std::memory_order_relaxed);
    g_previewOpen.store(false, std::memory_order_relaxed);
    g_bgTickAt.store(0, std::memory_order_relaxed);
    g_uiPaused.store(false, std::memory_order_relaxed);
    g_pauseMs = 0;
    g_selfDir.clear();
    {
        HMODULE hm = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCWSTR)(uintptr_t)&XjsPlugin_Init, &hm) && hm) {
            wchar_t path[1024] = {};
            if (GetModuleFileNameW(hm, path, 1024) > 0) {
                std::wstring p(path);
                const size_t k = p.rfind(L'\\');
                if (k != std::wstring::npos) g_selfDir = p.substr(0, k);
            }
        }
    }
    if (g_host) {
        if (g_host->Subscribe) g_host->Subscribe(g_ctx, XJS_PLUGIN_EVT_SKIN | XJS_PLUGIN_EVT_SELECTION);
    }
    LoadPluginConfig();           /* 声明式配置: 关联账本是否记录读取（默认开） */
    {
        std::lock_guard<std::mutex> lk(g_mu);
        AttrResetLocked();            /* 重新启用/新加载：从退出存档恢复会话账本 */
    }
    LoadLedger();
    if (g_host && g_host->Log) {
        AttrLedgerStats st;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            st = AttrStatsLocked();
        }
        const QByteArray msg = QStringLiteral("disk-activity 1.17.1 initialized (ETW Kernel-File, exit-only ledger: %1 recs / %2 paths, readAttrs=%3, backgroundRecord=%4)")
                                   .arg(st.recs).arg(st.paths).arg(g_recordReads.load() ? 1 : 0)
                                   .arg(g_bgRecord.load() ? 1 : 0).toUtf8();
        g_host->Log(g_ctx, 1, msg.constData());
    }
    g_panelApi = nullptr;
    if (g_host && g_host->QueryApi) {
        const auto* api = static_cast<const XjsApiPanelWidget*>(g_host->QueryApi(g_ctx, XJS_API_PANEL_WIDGET));
        if (api && api->structSize >= sizeof(XjsApiPanelWidget) && api->Get) g_panelApi = api;
    }
    if (!g_pvTimer) {
        g_pvTimer = new QTimer();
        g_pvTimer->setInterval(1000);
        QObject::connect(g_pvTimer, &QTimer::timeout, []() { TickPreviewPanels(); });
    }
    StopPreviewState();
    StartEtw();
    StartBackgroundTick();            /* 未打开窗口也持续做句柄采样/过期清理/丢事件刷新 */
    return XJS_PLUGIN_OK;
}
/* 同步关窗并析构: 窗口类代码就在本动态库里, 宿主禁用/退出后会立刻 QLibrary::unload,
   只调 close() 留下的是 deleteLater 队列 —— 事件循环再跑到时 DLL 已卸载 → 崩 (与 space-map 同口径). */
static void CloseOwnWindow(void)
{
    DestroyWindowPick();
    if (!g_hwnd) return;
    xjsp::Window* w = xjsp::W(g_hwnd);
    g_hwnd = nullptr;
    g_mainWinOpen.store(false, std::memory_order_relaxed);
    g_alertMenuOpen = false;
    /* 子控件随父窗 delete 一起析构；QPointer 会自动置空，这里显式清空避免关窗前后的消息再触碰旧子控件 */
    g_chartView = nullptr;
    g_alertOverlay = nullptr;
    if (w) {
        w->close();
        delete w;
    }
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx)
{
    (void)ctx;
    StopBackgroundTick();
    StopPreviewState();               /* 关预览面板 + 同步删面板控件 (防 DLL 卸载后延迟析构) */
    if (g_pvTimer) {                  /* Qt 定时器随 DLL 卸载前必须同步销毁 */
        g_pvTimer->stop();
        delete g_pvTimer;
        g_pvTimer = nullptr;
    }
    StopEtw();
    CloseOwnWindow();
    g_mainWinOpen.store(false, std::memory_order_relaxed);
    g_previewOpen.store(false, std::memory_order_relaxed);
    g_bgTickAt.store(0, std::memory_order_relaxed);
    g_panelApi = nullptr;
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnDisabled(XjsPluginCtx* ctx)
{
    (void)ctx;
    StopPreviewState();
    CloseOwnWindow();
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(
    XjsPluginCtx* ctx, const char* cmdId, XjsWindowToken window, const int* fileIds, int count, int kind)
{
    (void)ctx; (void)window; (void)kind;
    if (!cmdId) return;
    QString scope;
    const bool fileMode = (strcmp(cmdId, "open-file") == 0);
    if (strcmp(cmdId, "open-dir") == 0 || strcmp(cmdId, "open-drive") == 0 || fileMode) {
        if (!fileIds || count <= 0) return;
        xjs_engine* eng = xjs_GetDefaultEngine();
        if (!eng) return;
        if (xjs_Lock(eng, TRUE)) {
            const char* p = xjs_db_GetPath(eng, fileIds[0]);
            if (p && *p) scope = QString::fromUtf8(p);
            xjs_Unlock(eng, TRUE);
        }
        if (scope.isEmpty()) return;
        if (fileMode) OpenWindowForFile(scope);
        else OpenWindow(scope);
        return;
    } else if (strcmp(cmdId, "open-app") != 0) {
        return;
    }
    OpenWindow(scope);
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnEvent(
    XjsPluginCtx* ctx, int eventType, XjsWindowToken window, void* result)
{
    (void)ctx;
    if (eventType == XJS_PLUGIN_EVT_SELECTION) {
        auto it = g_pvScopes.find(window);
        if (it == g_pvScopes.end()) return;
        xjs_result* r = static_cast<xjs_result*>(result);
        const int cnt = r ? xjs_result_GetSelectedCount(r) : 0;
        int id = -1;
        if (cnt == 1 && r) xjs_result_CopySelectedFileId(r, &id, 1);
        bool keep = (cnt == 1 && id == it->fileId);
        if (!keep && cnt == 1 && id >= 0) {
            /* 新目标仍是目录/驱动器 → 保留面板, 紧接着的 OnPreview 会直接切换范围(不闪) */
            xjs_engine* eng = xjs_GetDefaultEngine();
            if (eng && xjs_Lock(eng, TRUE)) {
                keep = xjs_db_IsDir(eng, id) != FALSE;
                xjs_Unlock(eng, TRUE);
            }
        }
        if (!keep) {
            const XjsWindowToken tk = it.key();
            g_pvScopes.erase(it);
            ClosePanelFor(tk);                      /* 切到普通文件/多选: 关面板回落内置预览 */
            if (g_pvScopes.isEmpty() && g_pvTimer) g_pvTimer->stop();
            SyncPreviewRecordingFlag();
        }
        return;
    }
    if (eventType != XJS_PLUGIN_EVT_SKIN) return;
    ApplySkin();
    /* 预览面板是宿主里独立的自绘 QWidget，换肤事件不会自动触发它重绘，这里显式刷一遍 */
    for (auto it = g_pvPanels.begin(); it != g_pvPanels.end(); ++it) {
        if (auto* p = static_cast<DaPanel*>(it.value())) p->update();
    }
    RefreshChartView();
    if (g_hwnd) {
        if (xjsp::Window* w = xjsp::W(g_hwnd)) w->InvalidateClientRect(nullptr);
    }
}
/* ==========================================================================================
 * 数据集接口 (dataset/1) — MCP 服务桥接 / 未来 AI 插件直接查询的统一只读数据面
 * ------------------------------------------------------------------------------------------
 * 协议见 核心/xjs_dataset_api.h。入口: XjsPlugin_OnPluginMessage 收到 api=dataset/1 时处理。
 * 设计:
 *   - 只读快照: 全部在 g_mu 内拷贝/聚合, 出锁后再序列化 JSON; 不触 UI 状态/不写盘。
 *   - 有界返回: 每集按 max_limit 分页; 时间序列按步长聚合到 ≤720 个桶, 避免 1MB 消息上限。
 *   - 数据全部来自现有真实结构 (g_procs/g_dirs/g_files/vg_dp/vg_sysFine/g_sysMin/账本/提醒快照),
 *     不维护第二份统计, 口径与界面一致; 如实报告账本容量与环形桶覆盖上限。
 * ========================================================================================== */
static constexpr const char* kDaPluginVersion = "1.17.1";

static inline QString DsKey(const char* s) { return QString::fromLatin1(s); }
static inline QJsonValue DsU(uint64_t v)
{
    return QJsonValue(static_cast<qint64>(std::min<uint64_t>(v, 0x7FFFFFFFFFFFFFFFULL)));
}
static inline QJsonValue DsI(int64_t v) { return QJsonValue(v); }
static inline QJsonValue DsB(bool v) { return QJsonValue(v); }

static QJsonValue DsGet(const QJsonObject& o, std::initializer_list<const char*> keys)
{
    for (const char* k : keys) {
        const auto it = o.constFind(DsKey(k));
        if (it != o.constEnd() && !it->isNull() && !it->isUndefined()) return it.value();
    }
    return QJsonValue(QJsonValue::Undefined);
}

static bool DsValToI64(const QJsonValue& v, qint64* out)
{
    if (v.isDouble()) { *out = (qint64)v.toDouble(); return true; }
    if (v.isString()) {
        bool ok = false;
        const qint64 n = v.toString().trimmed().toLongLong(&ok);
        if (ok) { *out = n; return true; }
    }
    return false;
}

static QString DsValToStr(const QJsonValue& v)
{
    if (v.isString()) return v.toString();
    if (v.isDouble()) return QString::number(v.toDouble(), 'f', 0);
    return QString();
}

static bool DsContainsNoCase(const QString& hay, const QString& needle)
{
    return needle.isEmpty() || hay.contains(needle, Qt::CaseInsensitive);
}

static bool DsPathUnder(const QString& path, const QString& scope)
{
    if (scope.isEmpty()) return true;
    QString s = scope;
    s.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (s.size() > 3 && s.endsWith(QLatin1Char('\\'))) s.chop(1);
    if (path.compare(s, Qt::CaseInsensitive) == 0) return true;
    QString pre = s;
    if (!pre.endsWith(QLatin1Char('\\'))) pre += QLatin1Char('\\');
    return path.startsWith(pre, Qt::CaseInsensitive);
}

static QString DsProcNameLocked(uint32_t attrProgId, const char* snap)
{
    /* 与关联页同口径：账本映像路径取文件名；回退身份（pid:<n>）用记录快照名 */
    return QString::fromStdString(AttrProgDisplayNameLocked(attrProgId, snap));
}

static const char* const kDaDatasetNames[] = {
    "overview", "processes", "directories", "files", "ledger_files",
    "process_files", "file_processes", "alerts", "timeseries"
};
static constexpr int kDaDatasetCount = (int)(sizeof(kDaDatasetNames) / sizeof(kDaDatasetNames[0]));

static bool DsKnownDataset(const QString& n)
{
    for (int i = 0; i < kDaDatasetCount; ++i)
        if (n == QLatin1String(kDaDatasetNames[i])) return true;
    return false;
}

static QJsonObject DsF(const char* name, const char* type, const char* unit, const char* desc)
{
    QJsonObject f;
    f.insert(DsKey("name"), QString::fromUtf8(name));
    f.insert(DsKey("type"), QString::fromUtf8(type));
    if (unit && *unit) f.insert(DsKey("unit"), QString::fromUtf8(unit));
    f.insert(DsKey("desc"), QString::fromUtf8(desc));
    return f;
}

static QJsonArray DsFields(std::initializer_list<QJsonObject> fs)
{
    QJsonArray a;
    for (const QJsonObject& f : fs) a.append(f);
    return a;
}

static QJsonArray DsStrArr(std::initializer_list<const char*> v)
{
    QJsonArray a;
    for (const char* s : v) a.append(QString::fromUtf8(s));
    return a;
}

static QJsonObject DsExample(std::initializer_list<std::pair<const char*, QJsonValue>> kv)
{
    QJsonObject o;
    for (const auto& p : kv) o.insert(DsKey(p.first), p.second);
    return o;
}

static QJsonObject DsDescBase(const char* name, const char* title, const char* granularity,
                              const char* description, QJsonArray fields, QJsonArray filters,
                              QJsonArray sorts, const char* defSort, int defLimit, int maxLimit,
                              int defRange, int maxRange, QJsonArray examples)
{
    QJsonObject o;
    o.insert(DsKey("name"), QString::fromUtf8(name));
    o.insert(DsKey("title"), QString::fromUtf8(title));
    o.insert(DsKey("description"), QString::fromUtf8(description));
    o.insert(DsKey("granularity"), QString::fromUtf8(granularity));
    o.insert(DsKey("fields"), fields);
    o.insert(DsKey("filters"), filters);
    o.insert(DsKey("sorts"), sorts);
    o.insert(DsKey("default_sort"), QString::fromUtf8(defSort));
    o.insert(DsKey("default_limit"), DsI(defLimit));
    o.insert(DsKey("max_limit"), DsI(maxLimit));
    o.insert(DsKey("default_range_sec"), DsI(defRange));   /* 0 = 不按时间截断 (全部保留/无时间维度) */
    o.insert(DsKey("max_range_sec"), DsI(maxRange));       /* 0 = 无上限 (受底层环形桶/账本容量约束) */
    o.insert(DsKey("examples"), examples);
    return o;
}

static QJsonObject DsDesc(const QString& name)
{
    if (name == QLatin1String("overview")) {
        return DsDescBase("overview", "系统磁盘活动总览", "summary",
            "当前 ETW 状态、读写速率、界面选区/暂停/范围、关联账本与异常提醒计数。单行快照, 不支持筛选与排序。",
            DsFields({
                DsF("time", "integer", "unix_sec", "查询时刻"),
                DsF("snapshot_time", "integer", "unix_sec", "界面快照最近一次刷新时间 (0=窗口尚未刷新过)"),
                DsF("snapshot_ready", "boolean", "", "界面是否已完成过至少一次快照刷新"),
                DsF("etw_state", "integer", "", "ETW 状态: 0 未启动 / 1 运行 / 2 无管理员权限 / 3 失败"),
                DsF("etw_state_text", "string", "", "ETW 状态文字"),
                DsF("etw_error", "string", "", "ETW 失败原因 (空=无)"),
                DsF("events_lost", "integer", "events", "ETW 丢失事件数"),
                DsF("read_bps", "integer", "bytes/s", "最近完整秒系统读取速率"),
                DsF("write_bps", "integer", "bytes/s", "最近完整秒系统写入速率"),
                DsF("sys_read_bytes_60s", "integer", "bytes", "最近 60 个完整秒系统读取字节合计 (实时计算, 不依赖界面快照)"),
                DsF("sys_write_bytes_60s", "integer", "bytes", "最近 60 个完整秒系统写入字节合计 (实时计算, 不依赖界面快照)"),
                DsF("self_write_bps", "integer", "bytes/s", "最近 3 秒本进程自身写盘速率 (实时计算)"),
                DsF("total_write_bytes", "integer", "bytes", "最近一次界面快照内进程写入合计 (界面尚未刷新时为 0; 实时总量看 sys_write_bytes_60s)"),
                DsF("paused", "boolean", "", "界面是否暂停刷新 (ETW 与账本照常采集)"),
                DsF("ui_range_sec", "integer", "seconds", "界面曲线当前时间档"),
                DsF("ui_tab", "integer", "", "界面当前页签: 0 进程 / 1 目录 / 2 文件"),
                DsF("ui_scope", "string", "", "界面当前目录/盘符范围 (空=全系统)"),
                DsF("selected_range", "boolean", "", "曲线是否处于拖动时间框选状态"),
                DsF("selected_from", "integer", "unix_sec", "框选起点 (未框选=0)"),
                DsF("selected_to", "integer", "unix_sec", "框选终点 (未框选=0)"),
                DsF("record_reads", "boolean", "", "配置「记录读取关联」是否开启"),
                DsF("anomaly_alerts_enabled", "boolean", "", "配置「异常行为提醒」是否开启"),
                DsF("background_record", "boolean", "", "配置「后台记录」是否开启 (开=未打开窗口也持续采集; 关=仅主窗/预览打开期间采集)"),
                DsF("recording_now", "boolean", "", "当前是否处于采集状态 (ETW 运行且 后台记录开启或主窗/预览已打开)"),
                DsF("background_tick_at", "integer", "unix_sec", "后台维护线程最近心跳时间 (0=尚未运行)"),
                DsF("alert_count", "integer", "count", "当前异常提醒条数"),
                DsF("ignored_alert_count", "integer", "count", "已忽略的异常提醒条数"),
                DsF("ledger_records", "integer", "count", "关联账本会话记录数"),
                DsF("ledger_active", "integer", "count", "其中仍活跃的会话数"),
                DsF("ledger_paths", "integer", "count", "路径池中在用路径数"),
                DsF("ledger_mem_bytes", "integer", "bytes", "关联账本占用内存估算"),
                DsF("ledger_saved_at", "integer", "unix_sec", "上次退出落盘时间 (0=未落盘)"),
                DsF("own_pid", "integer", "pid", "宿主进程 PID"),
                DsF("plugin_started_at", "integer", "unix_sec", "本插件加载时间 (时间序列有效覆盖起点; 早于它的桶 valid=false)"),
                DsF("max_live_range_sec", "integer", "seconds", "实时实体榜时间窗上限 (3600)"),
                DsF("max_series_range_sec", "integer", "seconds", "时间序列回溯上限 (86400)"),
                DsF("plugin_version", "string", "", "disk-activity 插件版本"),
            }),
            DsStrArr({}), DsStrArr({}), "", 1, 1, 0, 0,
            QJsonArray{ DsExample({ {"dataset", QJsonValue("overview")} }) });
    }
    if (name == QLatin1String("processes")) {
        return DsDescBase("processes", "进程磁盘 I/O 实时榜", "live",
            "按选定时间窗统计每个进程映像的读写字节与速率（进程身份 = 可执行映像完整路径，同映像多实例合并）。range 默认 60 秒最大 3600 秒; since/until 可指定历史窗口 (仅 1 秒环 1 小时 + 1 分钟环 120 分钟覆盖内有效, 超出时 meta.coverage_limited=true); scope 只统计在该目录/盘符下读写过的进程; filter/process 子串匹配进程名或映像路径; pid 解析为该 PID 当前所属映像后过滤。",
            DsFields({
                DsF("pid", "integer", "pid", "仅显示：该映像最近使用的 PID"),
                DsF("name", "string", "", "进程文件名"),
                DsF("image", "string", "", "进程映像完整路径 (未知为空)"),
                DsF("read_bytes", "integer", "bytes", "时间窗内读取字节"),
                DsF("write_bytes", "integer", "bytes", "时间窗内写入字节"),
                DsF("total_bytes", "integer", "bytes", "读取+写入"),
                DsF("read_bps", "integer", "bytes/s", "读取速率 (按窗口秒数均摊)"),
                DsF("write_bps", "integer", "bytes/s", "写入速率 (按窗口秒数均摊)"),
                DsF("self", "boolean", "", "是否为宿主自身"),
                DsF("alert_count", "integer", "count", "当前异常快照中归属该进程映像的提醒数"),
            }),
            DsStrArr({"pid", "filter", "process", "scope"}),
            DsStrArr({"total_bytes", "read_bytes", "write_bytes", "name", "pid", "alert_count"}),
            "total_bytes desc", 50, 500, 60, 3600,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("processes")}, {"limit", QJsonValue(20)} }),
                DsExample({ {"dataset", QJsonValue("processes")}, {"sort", QJsonValue("write_bytes")}, {"range", QJsonValue(600)}, {"limit", QJsonValue(10)} }),
            });
    }
    if (name == QLatin1String("directories")) {
        return DsDescBase("directories", "目录磁盘 I/O 实时榜", "live",
            "按时间窗聚合目录级读写字节与新增/删除/改名事件计数。range 默认 60 秒最大 3600 秒; since/until 可指定历史窗口 (超出 120 分钟环形桶覆盖时 meta.coverage_limited=true); filter/path 子串匹配路径; scope 路径前缀过滤。",
            DsFields({
                DsF("path", "string", "", "目录路径"),
                DsF("read_bytes", "integer", "bytes", "时间窗内读取字节"),
                DsF("write_bytes", "integer", "bytes", "时间窗内写入字节"),
                DsF("total_bytes", "integer", "bytes", "读取+写入"),
                DsF("read_bps", "integer", "bytes/s", "读取速率 (按窗口秒数均摊)"),
                DsF("write_bps", "integer", "bytes/s", "写入速率 (按窗口秒数均摊)"),
                DsF("created", "integer", "count", "时间窗内新增事件"),
                DsF("deleted", "integer", "count", "时间窗内删除事件"),
                DsF("renamed", "integer", "count", "时间窗内改名事件"),
            }),
            DsStrArr({"filter", "path", "scope"}),
            DsStrArr({"total_bytes", "read_bytes", "write_bytes", "created", "deleted", "renamed", "path"}),
            "total_bytes desc", 50, 500, 60, 3600,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("directories")}, {"limit", QJsonValue(20)} }),
                DsExample({ {"dataset", QJsonValue("directories")}, {"scope", QJsonValue("D:\\")}, {"sort", QJsonValue("created")} }),
            });
    }
    if (name == QLatin1String("files")) {
        return DsDescBase("files", "文件磁盘 I/O 实时榜", "live",
            "按时间窗聚合文件级读写字节。range 默认 60 秒最大 3600 秒; since/until 可指定历史窗口 (超出 120 分钟环形桶覆盖时 meta.coverage_limited=true); filter/path 子串匹配路径; scope 路径前缀过滤。",
            DsFields({
                DsF("path", "string", "", "文件路径"),
                DsF("read_bytes", "integer", "bytes", "时间窗内读取字节"),
                DsF("write_bytes", "integer", "bytes", "时间窗内写入字节"),
                DsF("total_bytes", "integer", "bytes", "读取+写入"),
                DsF("read_bps", "integer", "bytes/s", "读取速率 (按窗口秒数均摊)"),
                DsF("write_bps", "integer", "bytes/s", "写入速率 (按窗口秒数均摊)"),
            }),
            DsStrArr({"filter", "path", "scope"}),
            DsStrArr({"total_bytes", "read_bytes", "write_bytes", "path"}),
            "total_bytes desc", 50, 500, 60, 3600,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("files")}, {"limit", QJsonValue(20)} }),
            });
    }
    if (name == QLatin1String("ledger_files")) {
        return DsDescBase("ledger_files", "关联账本文件汇总", "ledger",
            "关联账本 (按 进程映像路径+文件+分钟聚合的会话, 运行期内存保留、宿主正常退出时落盘一次) 中每个文件的读写汇总。默认统计账本全部保留记录 (range/since/until 省略即全部); 传 range 秒或 since/until 只统计与时间窗重叠的会话。行内附 first_seen/session_count, meta 附 earliest_seen/latest_seen 与账本容量说明。账本容量有限 (65536 会话、12288 路径、2048 映像), 旧记录会被淘汰; record_reads 关闭时不会记录读取关联。",
            DsFields({
                DsF("path", "string", "", "文件路径"),
                DsF("read_bytes", "integer", "bytes", "读取字节"),
                DsF("write_bytes", "integer", "bytes", "写入字节"),
                DsF("total_bytes", "integer", "bytes", "读取+写入"),
                DsF("read_ops", "integer", "count", "读取操作次数"),
                DsF("write_ops", "integer", "count", "写入操作次数"),
                DsF("process_count", "integer", "count", "读写过该文件的不同进程映像数"),
                DsF("session_count", "integer", "count", "聚合的账本会话数 (按 进程映像+文件+分钟)"),
                DsF("first_seen", "integer", "unix_sec", "账本记录中最早活动时间"),
                DsF("last_seen", "integer", "unix_sec", "账本记录中最近活动时间"),
            }),
            DsStrArr({"filter", "path", "scope", "range", "since", "until"}),
            DsStrArr({"total_bytes", "read_bytes", "write_bytes", "read_ops", "write_ops", "process_count", "session_count", "first_seen", "last_seen", "path"}),
            "total_bytes desc", 50, 500, 0, 0,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("ledger_files")}, {"limit", QJsonValue(20)} }),
                DsExample({ {"dataset", QJsonValue("ledger_files")}, {"filter", QJsonValue("report")} }),
            });
    }
    if (name == QLatin1String("process_files")) {
        return DsDescBase("process_files", "账本: 进程 → 读写过的文件", "ledger",
            "从关联账本查询某个进程映像 (process 匹配文件名/映像路径, pid 先解析为该 PID 当前所属映像) 读写过哪些文件, 或全局按 (进程映像,文件) 列出读写汇总。默认统计全部保留记录; range/since/until 只统计与时间窗重叠的会话; filter/path 匹配文件路径子串, scope 路径前缀过滤。行内附 first_seen/session_count, meta 附 earliest_seen/latest_seen。进程身份按映像完整路径确定, 跨 PID 复用稳定; 未知映像回退为 pid:<n> 并用记录快照名。",
            DsFields({
                DsF("pid", "integer", "pid", "仅显示：该映像最近 PID (未知=0)"),
                DsF("process", "string", "", "进程文件名 (由映像路径取文件名；未知映像用记录快照)"),
                DsF("path", "string", "", "文件路径"),
                DsF("read_bytes", "integer", "bytes", "读取字节"),
                DsF("write_bytes", "integer", "bytes", "写入字节"),
                DsF("total_bytes", "integer", "bytes", "读取+写入"),
                DsF("read_ops", "integer", "count", "读取操作次数"),
                DsF("write_ops", "integer", "count", "写入操作次数"),
                DsF("session_count", "integer", "count", "聚合的账本会话数 (按 进程映像+文件+分钟)"),
                DsF("first_seen", "integer", "unix_sec", "最早活动时间"),
                DsF("last_seen", "integer", "unix_sec", "最近活动时间"),
            }),
            DsStrArr({"pid", "process", "filter", "path", "scope", "range", "since", "until"}),
            DsStrArr({"total_bytes", "read_bytes", "write_bytes", "read_ops", "write_ops", "session_count", "first_seen", "last_seen", "pid", "process", "path"}),
            "total_bytes desc", 50, 500, 0, 0,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("process_files")}, {"pid", QJsonValue(1234)}, {"limit", QJsonValue(20)} }),
                DsExample({ {"dataset", QJsonValue("process_files")}, {"process", QJsonValue("chrome")}, {"sort", QJsonValue("last_seen")} }),
            });
    }
    if (name == QLatin1String("file_processes")) {
        return DsDescBase("file_processes", "账本: 文件 → 读写过它的进程", "ledger",
            "从关联账本查询某个文件被哪些进程映像读写过。必须提供 path (完整路径, 不区分 ASCII 大小写); process/pid 可再过滤 (pid 解析为该 PID 当前所属映像后过滤); range/since/until 只统计与时间窗重叠的会话。行内附 first_seen/session_count, meta 附 earliest_seen/latest_seen。文件不在账本中时 rows 为空 (附 note), 不代表从未被访问 (可能未开启读取关联或记录已被淘汰)。",
            DsFields({
                DsF("path", "string", "", "匹配到的文件路径"),
                DsF("pid", "integer", "pid", "仅显示：该映像最近 PID (未知=0)"),
                DsF("process", "string", "", "进程文件名 (由映像路径取文件名；未知映像用记录快照)"),
                DsF("read_bytes", "integer", "bytes", "读取字节"),
                DsF("write_bytes", "integer", "bytes", "写入字节"),
                DsF("total_bytes", "integer", "bytes", "读取+写入"),
                DsF("read_ops", "integer", "count", "读取操作次数"),
                DsF("write_ops", "integer", "count", "写入操作次数"),
                DsF("session_count", "integer", "count", "聚合的账本会话数 (按 进程映像+文件+分钟)"),
                DsF("first_seen", "integer", "unix_sec", "最早活动时间"),
                DsF("last_seen", "integer", "unix_sec", "最近活动时间"),
            }),
            DsStrArr({"path", "process", "pid", "range", "since", "until"}),
            DsStrArr({"total_bytes", "read_bytes", "write_bytes", "read_ops", "write_ops", "session_count", "first_seen", "last_seen", "pid", "process"}),
            "total_bytes desc", 50, 500, 0, 0,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("file_processes")}, {"path", QJsonValue("D:\\work\\report.docx")} }),
            });
    }
    if (name == QLatin1String("alerts")) {
        return DsDescBase("alerts", "异常行为提醒", "alert",
            "当前异常聚合快照 (与顶部提醒入口同源): 疑似句柄泄漏/读取后删除/跨目录删除/跨目录写入过多/跨目录批量改名/疑似勒索。kind 取值 0..5; pid 解析为该 PID 当前所属映像后过滤; process/filter 子串匹配进程名、标签、标题、描述。默认按内置严重度顺序返回, 也可显式 sort。",
            DsFields({
                DsF("kind", "integer", "", "提醒类型: 0 句柄泄漏 / 1 读取后删除 / 2 跨目录删除 / 3 跨目录写入过多 / 4 批量改名 / 5 疑似勒索"),
                DsF("code", "string", "", "类型英文码: handle_leak/read_then_delete/cross_dir_delete/cross_dir_write/mass_rename/ransomware"),
                DsF("severity", "string", "", "严重度: critical/high/warn"),
                DsF("tag", "string", "", "行内短标签"),
                DsF("title", "string", "", "详情标题"),
                DsF("pid", "integer", "pid", "仅显示：该映像最近 PID"),
                DsF("process", "string", "", "进程文件名"),
                DsF("description", "string", "", "证据描述"),
                DsF("advice", "string", "", "处理建议"),
                DsF("count", "integer", "count", "触发指标计数 (语义随 kind)"),
                DsF("growth", "integer", "count", "指标增长量"),
                DsF("span_sec", "integer", "seconds", "观察时间跨度"),
                DsF("since", "integer", "unix_sec", "首次发现时间"),
                DsF("extreme", "boolean", "", "是否达到极端阈值"),
                DsF("trend_label", "string", "", "趋势小图标题"),
                DsF("trend", "array<integer>", "", "趋势小图点数"),
            }),
            DsStrArr({"kind", "pid", "process", "filter"}),
            DsStrArr({"kind", "count", "growth", "span_sec", "pid", "severity"}),
            "", 50, 200, 0, 0,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("alerts")} }),
                DsExample({ {"dataset", QJsonValue("alerts")}, {"kind", QJsonValue(5)}, {"pid", QJsonValue(1234)} }),
            });
    }
    if (name == QLatin1String("timeseries")) {
        return DsDescBase("timeseries", "系统读写速率时间序列", "series",
            "系统级读写速率聚合曲线。range 默认 60 秒最大 86400 秒; step 省略自动选步长 (≤10 分钟=1 秒, 1 小时=10 秒, 6 小时=60 秒, 24 小时=240 秒), 步长不足时自动调大以保持 ≤720 个桶; 只返回完整桶, 固定时间升序 (不支持 sort)。rows 的 t 为桶起始 Unix 秒, read_bps/write_bps 为桶内平均速率, valid=false 表示该桶无采样 (界面运行过时按界面采样标记; 界面从未打开时按环形桶覆盖范围判定)。",
            DsFields({
                DsF("t", "integer", "unix_sec", "桶起始时间"),
                DsF("t_end", "integer", "unix_sec", "桶结束时间 (不含)"),
                DsF("read_bytes", "integer", "bytes", "桶内读取字节"),
                DsF("write_bytes", "integer", "bytes", "桶内写入字节"),
                DsF("read_bps", "integer", "bytes/s", "桶内平均读取速率"),
                DsF("write_bps", "integer", "bytes/s", "桶内平均写入速率"),
                DsF("valid", "boolean", "", "该桶是否有采样"),
            }),
            DsStrArr({}), DsStrArr({}), "", 1000, 1000, 60, 86400,
            QJsonArray{
                DsExample({ {"dataset", QJsonValue("timeseries")} }),
                DsExample({ {"dataset", QJsonValue("timeseries")}, {"range", QJsonValue(21600)}, {"step", QJsonValue(60)} }),
            });
    }
    return QJsonObject();
}

static QJsonArray DsCatalogAll(void)
{
    QJsonArray a;
    for (int i = 0; i < kDaDatasetCount; ++i)
        a.append(DsDesc(QString::fromLatin1(kDaDatasetNames[i])));
    return a;
}

static QJsonArray DsFieldNames(const QJsonObject& desc)
{
    QJsonArray names;
    const QJsonArray fields = desc.value(DsKey("fields")).toArray();
    for (const QJsonValue& v : fields) names.append(v.toObject().value(DsKey("name")).toString());
    return names;
}

struct DaDsReq {
    QString dataset;
    int limit = -1;
    int offset = 0;
    int range = -1;
    int step = -1;
    bool hasLimit = false, hasOffset = false, hasRange = false, hasStep = false;
    bool hasSince = false, hasUntil = false, hasPid = false, hasKind = false;
    bool hasFilter = false, hasScope = false, hasProcess = false, hasPath = false;
    bool hasSort = false, hasOrder = false;
    qint64 since = 0, until = 0;
    uint32_t pid = 0;
    int kind = -1;
    QString filter, scope, process, path, sort, order;
    int orderDir = 0;          /* 0 默认, 1 升序, -1 降序 */
};

static bool DsParseReq(const QJsonObject& o, DaDsReq* r, QString* err)
{
    auto getI64 = [&](std::initializer_list<const char*> keys, qint64* out, bool* present) -> bool {
        const QJsonValue v = DsGet(o, keys);
        *present = !v.isUndefined();
        if (!*present) return true;
        if (!DsValToI64(v, out)) {
            *err = QStringLiteral("字段「%1」需要整数").arg(QString::fromUtf8(*keys.begin()));
            return false;
        }
        return true;
    };
    auto getStr = [&](std::initializer_list<const char*> keys, QString* out, bool* present) -> bool {
        const QJsonValue v = DsGet(o, keys);
        *present = !v.isUndefined();
        if (!*present) return true;
        if (!v.isString()) {
            *err = QStringLiteral("字段「%1」需要字符串").arg(QString::fromUtf8(*keys.begin()));
            return false;
        }
        *out = v.toString();
        return true;
    };
    bool present = false;
    qint64 n = 0;

    /* 顶层键白名单: 拼错的参数直接报错, 不静默丢弃 (AI/脚本调用时最容易踩) */
    static const char* const kKnownKeys[] = {
        "api", "协议", "action", "method", "动作", "操作", "plugin", "插件",
        "dataset", "数据集", "limit", "条数", "offset", "偏移", "range", "范围秒",
        "step", "步长", "pid", "PID", "kind", "种类", "since", "开始", "until", "结束",
        "filter", "筛选", "过滤", "scope", "范围", "目录", "process", "进程", "进程名",
        "path", "路径", "文件", "sort", "排序", "order", "方向"
    };
    for (const QString& k : o.keys()) {
        bool known = false;
        for (const char* kk : kKnownKeys) {
            if (k == QLatin1String(kk)) { known = true; break; }
        }
        if (!known) {
            *err = QStringLiteral("不支持的参数「%1」; 请求字段见 list_datasets 的数据集 schema").arg(k);
            return false;
        }
    }

    if (!getStr({"dataset", "数据集"}, &r->dataset, &present)) return false;
    r->dataset = r->dataset.trimmed();
    if (!getStr({"filter", "筛选", "过滤"}, &r->filter, &r->hasFilter)) return false;
    if (!getStr({"scope", "范围", "目录"}, &r->scope, &r->hasScope)) return false;
    r->scope = r->scope.trimmed();
    if (!getStr({"process", "进程", "进程名"}, &r->process, &r->hasProcess)) return false;
    r->process = r->process.trimmed();
    if (!getStr({"path", "路径", "文件"}, &r->path, &r->hasPath)) return false;
    r->path = r->path.trimmed();
    if (!getStr({"sort", "排序"}, &r->sort, &r->hasSort)) return false;
    r->sort = r->sort.trimmed();
    if (!getStr({"order", "方向"}, &r->order, &r->hasOrder)) return false;
    r->order = r->order.trimmed().toLower();

    if (!getI64({"limit", "条数"}, &n, &present)) return false;
    if (present) {
        if (n < 1) { *err = QStringLiteral("limit 必须 >= 1"); return false; }
        r->hasLimit = true;
        r->limit = (int)std::min<qint64>(n, 1000000);
    }
    if (!getI64({"offset", "偏移"}, &n, &present)) return false;
    if (present) {
        if (n < 0) { *err = QStringLiteral("offset 必须 >= 0"); return false; }
        r->hasOffset = true;
        r->offset = (int)std::min<qint64>(n, 100000000);
    }
    if (!getI64({"range", "范围秒"}, &n, &present)) return false;
    if (present) {
        if (n < 1) { *err = QStringLiteral("range 必须 >= 1 (单位秒)"); return false; }
        r->hasRange = true;
        r->range = (int)std::min<qint64>(n, 365LL * 86400);
    }
    if (!getI64({"step", "步长"}, &n, &present)) return false;
    if (present) {
        if (n < 1) { *err = QStringLiteral("step 必须 >= 1 (单位秒)"); return false; }
        r->hasStep = true;
        r->step = (int)std::min<qint64>(n, 86400);
    }
    if (!getI64({"pid", "PID"}, &n, &present)) return false;
    if (present) {
        if (n < 0 || n > 0xFFFFFFFFLL) { *err = QStringLiteral("pid 超出范围"); return false; }
        r->hasPid = true;
        r->pid = (uint32_t)n;
    }
    if (!getI64({"kind", "种类"}, &n, &present)) return false;
    if (present) {
        if (n < 0 || n > 5) { *err = QStringLiteral("kind 需在 0..5 (0 句柄泄漏 / 1 读取后删除 / 2 跨目录删除 / 3 跨目录写入过多 / 4 批量改名 / 5 疑似勒索)"); return false; }
        r->hasKind = true;
        r->kind = (int)n;
    }
    if (!getI64({"since", "开始"}, &n, &present)) return false;
    if (present) {
        if (std::llabs(n) > 100000000000LL) n /= 1000;   /* 容错: 毫秒时间戳归一为秒 */
        if (n < 0) { *err = QStringLiteral("since 必须 >= 0"); return false; }
        r->hasSince = true;
        r->since = n;
    }
    if (!getI64({"until", "结束"}, &n, &present)) return false;
    if (present) {
        if (std::llabs(n) > 100000000000LL) n /= 1000;
        if (n < 0) { *err = QStringLiteral("until 必须 >= 0"); return false; }
        r->hasUntil = true;
        r->until = n;
    }
    if (!r->order.isEmpty()) {
        if (r->order == QLatin1String("asc") || r->order == QLatin1String("ascending") ||
            r->order == QStringLiteral("升序")) r->orderDir = 1;
        else if (r->order == QLatin1String("desc") || r->order == QLatin1String("descending") ||
                 r->order == QStringLiteral("降序")) r->orderDir = -1;
        else { *err = QStringLiteral("order 只能是 asc 或 desc"); return false; }
    }
    return true;
}

struct DsWin {
    bool custom = false;
    int64_t a = 0, b = 0;
    int range = 0;
    bool clamped = false;
};

static DsWin DsWindow(const DaDsReq& r, int defRange, int maxRange, int64_t now)
{
    DsWin w;
    if (r.hasSince || r.hasUntil) {
        w.custom = true;
        /* 显式 range 优先; 否则实时榜用 defRange 作为回退窗口; 账本 defRange=0 时
           只给 until 表示「从有记录开始到 until」, 不要悄悄缩成 60 秒 */
        const int64_t baseRange = (r.range > 0 ? r.range : defRange);
        w.b = r.hasUntil ? r.until : now;
        if (w.b > now) w.b = now;
        if (r.hasSince) w.a = r.since;
        else if (baseRange > 0) w.a = w.b - baseRange + 1;
        else w.a = 0;
        if (w.a < 0) w.a = 0;
        if (w.a > w.b) std::swap(w.a, w.b);
        return w;
    }
    if (defRange <= 0 && r.range <= 0) {
        w.custom = true;
        w.a = 0;
        w.b = now;
        return w;
    }
    int rg = r.range > 0 ? r.range : defRange;
    if (maxRange > 0 && rg > maxRange) { rg = maxRange; w.clamped = true; }
    if (rg < 1) rg = 1;
    w.range = rg;
    return w;
}

static int64_t DsWinSpan(const DsWin& w, int defRange)
{
    if (w.custom) return std::max<int64_t>(1, w.b - w.a + 1);
    return std::max(1, w.range > 0 ? w.range : defRange);
}

template<size_t SN, size_t MN>
static uint64_t DsSumWin(const RingT<SN, MN>& ring, bool rd, const DsWin& w, int64_t now)
{
    if (w.custom) return ring.RangeSum(rd, w.a, w.b, (uint64_t)now);
    uint64_t v = 0;
    ring.Sum(rd, (uint64_t)now, w.range, &v);
    return v;
}

static uint64_t DsCountWin(const CountRing& ring, const DsWin& w, int64_t now)
{
    if (w.custom) return ring.RangeSum(w.a, w.b, (uint64_t)now);
    return ring.SumRange((uint64_t)now, w.range);
}

struct DsPageInfo { int total = 0, limit = 0, offset = 0; bool clamped = false; };

static DsPageInfo DsPageFor(int total, const DaDsReq& req, int defLimit, int maxLimit)
{
    DsPageInfo p;
    p.total = total;
    int lim = req.limit > 0 ? req.limit : defLimit;
    if (lim > maxLimit) { lim = maxLimit; p.clamped = true; }
    if (lim < 1) lim = 1;
    p.limit = lim;
    p.offset = std::max(0, req.offset);
    return p;
}

static void DsPutPageMeta(QJsonObject& meta, const DsPageInfo& p)
{
    if (p.clamped) {
        meta.insert(DsKey("limit_clamped"), DsB(true));
        meta.insert(DsKey("limit_applied"), DsI(p.limit));
    }
}

static void DsPutSortMeta(QJsonObject& meta, const QString& field, bool desc)
{
    if (field.isEmpty()) return;
    meta.insert(DsKey("sort_applied"), field);
    meta.insert(DsKey("order_applied"), desc ? QStringLiteral("desc") : QStringLiteral("asc"));
}

static void DsPutSumMeta(QJsonObject& meta, uint64_t rd, uint64_t wr)
{
    meta.insert(DsKey("sum_read_bytes"), DsU(rd));
    meta.insert(DsKey("sum_write_bytes"), DsU(wr));
    meta.insert(DsKey("sum_total_bytes"), DsU(rd + wr));
}

static void DsPutWindowMeta(QJsonObject& meta, const DsWin& w, int defRange, int64_t now)
{
    if (w.custom) {
        meta.insert(DsKey("window_from"), DsI(w.a));
        meta.insert(DsKey("window_to"), DsI(w.b > 0 ? w.b : now));
    } else {
        meta.insert(DsKey("range_sec"), DsI(w.range > 0 ? w.range : defRange));
    }
    if (w.clamped) meta.insert(DsKey("range_clamped"), DsB(true));
}

static QJsonObject DsLedgerMetaLocked(void)
{
    const AttrLedgerStats st = AttrStatsLocked();
    QJsonObject m;
    m.insert(DsKey("ledger_records"), DsI(st.recs));
    m.insert(DsKey("ledger_active"), DsI(st.active));
    m.insert(DsKey("ledger_paths"), DsI(st.paths));
    m.insert(DsKey("ledger_mem_bytes"), DsU(st.memBytes));
    m.insert(DsKey("ledger_saved_at"), DsU(st.savedAt));
    m.insert(DsKey("record_reads"), DsB(g_recordReads.load()));
    m.insert(DsKey("capacity_note"), QStringLiteral("账本为有界聚合存储: 最多 65536 条 (进程映像+文件+分钟) 会话、12288 个路径、2048 个进程映像; 超限淘汰最旧已关闭会话; 运行期不写盘, 宿主正常退出时落盘一次。"));
    return m;
}

static void DsPutLedgerWindowMeta(QJsonObject& meta, const DsWin& win, int64_t now)
{
    if (win.custom) {
        meta.insert(DsKey("window_from"), DsI(win.a));
        meta.insert(DsKey("window_to"), DsI(win.b > 0 ? win.b : now));
        if (win.a <= 0 && win.b >= now) meta.insert(DsKey("window_all"), DsB(true));
    } else if (win.range > 0) {
        meta.insert(DsKey("range_sec"), DsI(win.range));
    } else {
        meta.insert(DsKey("window_all"), DsB(true));
    }
}

/* 排序字段解析: 只接受本数据集 schema 声明的 sorts; 不在名单内直接报错, 不静默回退。 */
static bool DsResolveSort(const DaDsReq& req, const QString& dataset, const QString& defField,
                          bool defDesc, std::initializer_list<const char*> allowed,
                          QString* field, bool* desc, QString* err)
{
    QString s = req.sort.trimmed().toLower();
    if (s == QLatin1String("rd") || s == QLatin1String("read")) s = QStringLiteral("read_bytes");
    else if (s == QLatin1String("wr") || s == QLatin1String("write")) s = QStringLiteral("write_bytes");
    else if (s == QLatin1String("total") || s == QLatin1String("total_io")) s = QStringLiteral("total_bytes");
    if (s.isEmpty()) {
        *field = defField;
        *desc = req.orderDir == 0 ? defDesc : req.orderDir < 0;
        return true;
    }
    bool ok = false;
    for (const char* f : allowed) if (s == QLatin1String(f)) { ok = true; break; }
    if (!ok) {
        QStringList names;
        for (const char* f : allowed) names << QString::fromLatin1(f);
        *err = QStringLiteral("%1 不支持按「%2」排序; 可用字段: %3")
                   .arg(dataset, req.sort.trimmed(), names.join(QStringLiteral(", ")));
        return false;
    }
    *field = s;
    if (req.orderDir != 0) *desc = req.orderDir < 0;
    else *desc = !(s == QLatin1String("name") || s == QLatin1String("path") ||
                   s == QLatin1String("process") || s == QLatin1String("pid"));
    return true;
}

/* 每数据集支持哪些筛选/时间参数: 声明与实际一致, 传了不支持的直接报错, 不静默忽略 */
struct DsSupportFlags {
    bool filter = false, pid = false, process = false, path = false, scope = false;
    bool kind = false, range = false, since = false, until = false, step = false, order = false;
};

static DsSupportFlags DsSupportOf(const QString& ds)
{
    DsSupportFlags s;
    if (ds == QLatin1String("processes")) {
        s.filter = s.pid = s.process = s.scope = s.range = s.since = s.until = s.order = true;
    } else if (ds == QLatin1String("directories") || ds == QLatin1String("files") ||
               ds == QLatin1String("ledger_files")) {
        s.filter = s.path = s.scope = s.range = s.since = s.until = s.order = true;
    } else if (ds == QLatin1String("process_files")) {
        s.filter = s.pid = s.process = s.path = s.scope = s.range = s.since = s.until = s.order = true;
    } else if (ds == QLatin1String("file_processes")) {
        s.pid = s.process = s.path = s.range = s.since = s.until = s.order = true;
    } else if (ds == QLatin1String("alerts")) {
        s.filter = s.pid = s.process = s.kind = s.order = true;
    } else if (ds == QLatin1String("timeseries")) {
        s.range = s.step = true;
    }
    /* overview: 只有单行快照, 所有筛选/时间/排序参数都不支持 */
    return s;
}

static bool DsValidateSupport(const DaDsReq& r, QString* err)
{
    const DsSupportFlags s = DsSupportOf(r.dataset);
    QStringList bad;
    if (r.hasFilter && !r.filter.isEmpty() && !s.filter) bad << QStringLiteral("filter");
    if (r.hasPid && !s.pid) bad << QStringLiteral("pid");
    if (r.hasProcess && !r.process.isEmpty() && !s.process) bad << QStringLiteral("process");
    if (r.hasPath && !r.path.isEmpty() && !s.path) bad << QStringLiteral("path");
    if (r.hasScope && !r.scope.isEmpty() && !s.scope) bad << QStringLiteral("scope");
    if (r.hasKind && !s.kind) bad << QStringLiteral("kind");
    if (r.hasRange && !s.range) bad << QStringLiteral("range");
    if (r.hasSince && !s.since) bad << QStringLiteral("since");
    if (r.hasUntil && !s.until) bad << QStringLiteral("until");
    if (r.hasStep && !s.step) bad << QStringLiteral("step");
    if (r.hasOrder && !r.order.isEmpty() && !s.order) bad << QStringLiteral("order");
    if (bad.isEmpty()) return true;
    *err = QStringLiteral("%1 不支持参数: %2; 先调 list_datasets 查看该数据集的 filters / 时间范围声明")
               .arg(r.dataset, bad.join(QStringLiteral(", ")));
    return false;
}

/* 实时实体榜的环形桶覆盖提示: 每个进程/目录/文件只保留最近 1 小时逐秒 + 120 分钟分钟桶 */
static void DsPutLiveCoverageMeta(QJsonObject& meta, const DsWin& w, int64_t now)
{
    if (!w.custom) return;
    const int64_t span = w.b - w.a + 1;
    if (span > 7200 || w.a < now - 7200) {
        meta.insert(DsKey("coverage_limited"), DsB(true));
        meta.insert(DsKey("coverage_note"),
                    QStringLiteral("实时榜实体环形桶只保留最近 1 小时逐秒与 120 分钟分钟桶; 更早时段统计为 0 或不完整, 历史追溯请用 ledger_* 数据集"));
    }
}

struct DsResult {
    bool ok = true;
    QString code;
    QString message;
    QJsonArray rows;
    qint64 total = 0;
    int limit = 0;
    int offset = 0;
    bool limitClamped = false;
    QJsonObject meta;
};

static DsResult DsFail(const char* code, const QString& msg)
{
    DsResult r;
    r.ok = false;
    r.code = QString::fromLatin1(code);
    r.message = msg;
    return r;
}

static DsResult DsQueryOverview(const DaDsReq& r)
{
    if (!r.sort.isEmpty()) return DsFail("unsupported_sort", QStringLiteral("overview 是单行快照, 不支持排序"));
    DsResult res;
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsPageInfo pg = DsPageFor(1, r, 1, 1);
    res.total = 1;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    DsPutPageMeta(res.meta, pg);
    QueryEventsLost();
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_uiPaused) {
            if (g_anomAlertsOn.load()) SampleAnomalyHandlesLocked((uint64_t)now);
            BuildAnomalyAlertsLocked((uint64_t)now);
        }
        const uint64_t ps = now > 0 ? (uint64_t)now - 1 : 0;
        const uint64_t rateRd = g_sysFine.Val(true, ps);
        const uint64_t rateWr = g_sysFine.Val(false, ps);
        uint64_t sysRd60 = 0, sysWr60 = 0;
        if (ps >= 59) {
            sysRd60 = g_sysFine.Sum(true, ps - 59, 60);
            sysWr60 = g_sysFine.Sum(false, ps - 59, 60);
        }
        uint64_t selfRate = 0;
        const uint32_t ownProg = ProgOfPidLocked(g_ownPid, (uint64_t)now);
        auto ownIt = g_progs.find(ownProg);
        if (ownIt != g_progs.end()) selfRate = ownIt->second.ring.SumSec(false, (uint64_t)now, 3) / 3;
        const AttrLedgerStats st = AttrStatsLocked();
        const int etw = g_etwState.load();
        QString etwText;
        switch (etw) {
            case 1: etwText = QStringLiteral("运行中"); break;
            case 2: etwText = QStringLiteral("无管理员权限"); break;
            case 3: etwText = QStringLiteral("启动失败"); break;
            default: etwText = QStringLiteral("未启动"); break;
        }
        QJsonObject row;
        row.insert(DsKey("time"), DsI(now));
        row.insert(DsKey("snapshot_time"), DsU(g_nowSnap));
        row.insert(DsKey("snapshot_ready"), DsB(g_nowSnap > 0));
        row.insert(DsKey("etw_state"), DsI(etw));
        row.insert(DsKey("etw_state_text"), etwText);
        row.insert(DsKey("etw_error"), QString::fromStdWString(g_etwErr));
        row.insert(DsKey("events_lost"), DsU(g_eventsLost.load(std::memory_order_relaxed)));
        row.insert(DsKey("read_bps"), DsU(rateRd));
        row.insert(DsKey("write_bps"), DsU(rateWr));
        row.insert(DsKey("sys_read_bytes_60s"), DsU(sysRd60));
        row.insert(DsKey("sys_write_bytes_60s"), DsU(sysWr60));
        row.insert(DsKey("self_write_bps"), DsU(selfRate));
        row.insert(DsKey("total_write_bytes"), DsU(g_totalWr));
        row.insert(DsKey("paused"), DsB(g_uiPaused));
        row.insert(DsKey("ui_range_sec"), DsI(g_rangeSec));
        row.insert(DsKey("ui_tab"), DsI(g_tab));
        row.insert(DsKey("ui_scope"), g_scope);
        row.insert(DsKey("selected_range"), DsB(g_selActive));
        row.insert(DsKey("selected_from"), DsI(g_selActive ? g_selA : 0));
        row.insert(DsKey("selected_to"), DsI(g_selActive ? g_selB : 0));
        row.insert(DsKey("record_reads"), DsB(g_recordReads.load()));
        row.insert(DsKey("anomaly_alerts_enabled"), DsB(g_anomAlertsOn.load()));
        row.insert(DsKey("background_record"), DsB(g_bgRecord.load()));
        row.insert(DsKey("recording_now"), DsB(etw == 1 && DaRecordingNow()));
        row.insert(DsKey("background_tick_at"), DsU(g_bgTickAt.load(std::memory_order_relaxed)));
        row.insert(DsKey("alert_count"), DsI((int64_t)g_sAlerts.size()));
        row.insert(DsKey("ignored_alert_count"), DsI((int64_t)AlertIgnoredCount()));
        row.insert(DsKey("ledger_records"), DsI(st.recs));
        row.insert(DsKey("ledger_active"), DsI(st.active));
        row.insert(DsKey("ledger_paths"), DsI(st.paths));
        row.insert(DsKey("ledger_mem_bytes"), DsU(st.memBytes));
        row.insert(DsKey("ledger_saved_at"), DsU(st.savedAt));
        row.insert(DsKey("own_pid"), DsU(g_ownPid));
        row.insert(DsKey("plugin_started_at"), DsU(g_pluginStartSec));
        row.insert(DsKey("max_live_range_sec"), DsI(3600));
        row.insert(DsKey("max_series_range_sec"), DsI(86400));
        row.insert(DsKey("plugin_version"), QString::fromLatin1(kDaPluginVersion));
        if (pg.offset == 0) res.rows.append(row);
    }
    return res;
}

static DsResult DsQueryProcesses(const DaDsReq& r)
{
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("processes"), QStringLiteral("total_bytes"), true,
                       {"total_bytes", "read_bytes", "write_bytes", "name", "pid", "alert_count"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);

    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsWin win = DsWindow(r, 60, 3600, now);
    struct Row {
        uint32_t progId = 0;
        uint32_t pid = 0;              /* 仅显示：该映像最近 PID */
        QString name, image;
        uint64_t rd = 0, wr = 0;
        bool self = false;
        int alerts = 0;
    };
    std::vector<Row> all;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        std::unordered_map<uint32_t, int> alertCnt;
        for (const SnapAlert& a : g_sAlerts) alertCnt[a.progId]++;
        const QString scope = r.scope;
        const QString filt = r.filter;
        const QString procFilt = r.process;
        const uint32_t ownProg = ProgOfPidLocked(g_ownPid, (uint64_t)now);
        /* pid 过滤：PID 仅用于定位其当前所属映像身份；同一映像的其它实例一并计入 */
        const uint32_t filterProg = r.hasPid ? ProgOfPidLocked(r.pid, (uint64_t)now) : 0;
        auto pushRow = [&](uint32_t progId, const QString& name, const QString& image, uint64_t rd, uint64_t wr, int alerts) {
            if (rd == 0 && wr == 0) return;
            if (!DsContainsNoCase(name, filt) && !DsContainsNoCase(image, filt)) return;
            if (!DsContainsNoCase(name, procFilt)) return;
            Row row;
            row.progId = progId;
            row.pid = ProgLastPidLocked(progId);
            row.name = name;
            row.image = image;
            row.rd = rd;
            row.wr = wr;
            row.self = (progId == ownProg);
            row.alerts = alerts;
            all.push_back(std::move(row));
        };
        if (scope.isEmpty()) {
            for (const auto& kv : g_progs) {
                if (r.hasPid && kv.first != filterProg) continue;
                const uint64_t rd = DsSumWin(kv.second.ring, true, win, now);
                const uint64_t wr = DsSumWin(kv.second.ring, false, win, now);
                if (rd == 0 && wr == 0) continue;
                const QString name = QString::fromStdWString(ProgDisplayNameLocked(kv.first, kv.second.name));
                const QString image = QString::fromStdWString(kv.second.image);
                int ac = 0;
                auto ait = alertCnt.find(kv.first);
                if (ait != alertCnt.end()) ac = ait->second;
                pushRow(kv.first, name, image, rd, wr, ac);
            }
        } else {
            std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> byProg;
            for (const auto& kv : g_dp) {
                const LivePathSlot* dslot = LivePathSlotOfLocked(kv.second.dirId);
                if (!dslot || dslot->path.empty()) continue;
                if (!DsPathUnder(QString::fromStdWString(dslot->path), scope)) continue;
                const uint64_t rd = DsSumWin(kv.second.ring, true, win, now);
                const uint64_t wr = DsSumWin(kv.second.ring, false, win, now);
                if (rd == 0 && wr == 0) continue;
                auto& v = byProg[kv.second.progId];
                v.first += rd;
                v.second += wr;
            }
            for (const auto& kv : byProg) {
                if (r.hasPid && kv.first != filterProg) continue;
                const QString name = QString::fromStdWString(ProgDisplayNameLocked(kv.first));
                std::wstring img;
                auto git = g_progs.find(kv.first);
                if (git != g_progs.end()) img = git->second.image;
                const QString image = QString::fromStdWString(img);
                int ac = 0;
                auto ait = alertCnt.find(kv.first);
                if (ait != alertCnt.end()) ac = ait->second;
                pushRow(kv.first, name, image, kv.second.first, kv.second.second, ac);
            }
        }
    }
    std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
        int c = 0;
        if (sortField == QLatin1String("read_bytes")) c = (a.rd > b.rd) - (a.rd < b.rd);
        else if (sortField == QLatin1String("write_bytes")) c = (a.wr > b.wr) - (a.wr < b.wr);
        else if (sortField == QLatin1String("name")) c = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        else if (sortField == QLatin1String("pid")) c = (a.pid > b.pid) - (a.pid < b.pid);
        else if (sortField == QLatin1String("alert_count")) c = (a.alerts > b.alerts) - (a.alerts < b.alerts);
        else c = ((a.rd + a.wr) > (b.rd + b.wr)) - ((a.rd + a.wr) < (b.rd + b.wr));
        if (c != 0) return sortDesc ? c > 0 : c < 0;
        const uint64_t at = a.rd + a.wr, bt = b.rd + b.wr;
        if (at != bt) return at > bt;
        if (a.wr != b.wr) return a.wr > b.wr;
        const int nc = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        if (nc != 0) return nc < 0;
        if (a.pid != b.pid) return a.pid < b.pid;
        return a.progId < b.progId;
    });
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 500);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    const uint64_t span = (uint64_t)DsWinSpan(win, 60);
    uint64_t sumRd = 0, sumWr = 0;
    for (const Row& row : all) { sumRd += row.rd; sumWr += row.wr; }
    DsPutSortMeta(res.meta, sortField, sortDesc);
    DsPutSumMeta(res.meta, sumRd, sumWr);
    DsPutWindowMeta(res.meta, win, 60, now);
    DsPutLiveCoverageMeta(res.meta, win, now);
    DsPutPageMeta(res.meta, pg);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const Row& a = all[(size_t)i];
        QJsonObject o;
        o.insert(DsKey("pid"), DsU(a.pid));
        o.insert(DsKey("name"), a.name);
        o.insert(DsKey("image"), a.image);
        o.insert(DsKey("read_bytes"), DsU(a.rd));
        o.insert(DsKey("write_bytes"), DsU(a.wr));
        o.insert(DsKey("total_bytes"), DsU(a.rd + a.wr));
        o.insert(DsKey("read_bps"), DsU(a.rd / span));
        o.insert(DsKey("write_bps"), DsU(a.wr / span));
        o.insert(DsKey("self"), DsB(a.self));
        o.insert(DsKey("alert_count"), DsI(a.alerts));
        res.rows.append(o);
    }
    return res;
}

static DsResult DsQueryDirectories(const DaDsReq& r)
{
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("directories"), QStringLiteral("total_bytes"), true,
                       {"total_bytes", "read_bytes", "write_bytes", "created", "deleted", "renamed", "path"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsWin win = DsWindow(r, 60, 3600, now);
    struct Row { QString path; uint64_t rd = 0, wr = 0, cr = 0, del = 0, ren = 0; };
    std::vector<Row> all;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (const auto& kv : g_dirs) {
            const LivePathSlot* dslot = LivePathSlotOfLocked(kv.first);
            if (!dslot || dslot->path.empty()) continue;
            const QString path = QString::fromStdWString(dslot->path);
            if (!DsContainsNoCase(path, r.filter) || !DsContainsNoCase(path, r.path)) continue;
            if (!DsPathUnder(path, r.scope)) continue;
            const uint64_t rd = DsSumWin(kv.second.ring, true, win, now);
            const uint64_t wr = DsSumWin(kv.second.ring, false, win, now);
            const uint64_t cr = DsCountWin(kv.second.crRing, win, now);
            const uint64_t del = DsCountWin(kv.second.delRing, win, now);
            const uint64_t ren = DsCountWin(kv.second.renRing, win, now);
            if (rd == 0 && wr == 0 && cr == 0 && del == 0 && ren == 0) continue;
            Row row;
            row.path = path;
            row.rd = rd; row.wr = wr; row.cr = cr; row.del = del; row.ren = ren;
            all.push_back(std::move(row));
        }
    }
    std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
        int c = 0;
        if (sortField == QLatin1String("read_bytes")) c = (a.rd > b.rd) - (a.rd < b.rd);
        else if (sortField == QLatin1String("write_bytes")) c = (a.wr > b.wr) - (a.wr < b.wr);
        else if (sortField == QLatin1String("created")) c = (a.cr > b.cr) - (a.cr < b.cr);
        else if (sortField == QLatin1String("deleted")) c = (a.del > b.del) - (a.del < b.del);
        else if (sortField == QLatin1String("renamed")) c = (a.ren > b.ren) - (a.ren < b.ren);
        else if (sortField == QLatin1String("path")) c = QString::compare(a.path, b.path, Qt::CaseInsensitive);
        else c = ((a.rd + a.wr) > (b.rd + b.wr)) - ((a.rd + a.wr) < (b.rd + b.wr));
        if (c != 0) return sortDesc ? c > 0 : c < 0;
        const uint64_t at = a.rd + a.wr, bt = b.rd + b.wr;
        if (at != bt) return at > bt;
        return QString::compare(a.path, b.path, Qt::CaseInsensitive) < 0;
    });
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 500);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    uint64_t sumRd = 0, sumWr = 0, sumCr = 0, sumDel = 0, sumRen = 0;
    for (const Row& row : all) { sumRd += row.rd; sumWr += row.wr; sumCr += row.cr; sumDel += row.del; sumRen += row.ren; }
    res.meta.insert(DsKey("sum_created"), DsU(sumCr));
    res.meta.insert(DsKey("sum_deleted"), DsU(sumDel));
    res.meta.insert(DsKey("sum_renamed"), DsU(sumRen));
    DsPutSortMeta(res.meta, sortField, sortDesc);
    DsPutSumMeta(res.meta, sumRd, sumWr);
    DsPutWindowMeta(res.meta, win, 60, now);
    DsPutLiveCoverageMeta(res.meta, win, now);
    DsPutPageMeta(res.meta, pg);
    const uint64_t span = (uint64_t)DsWinSpan(win, 60);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const Row& a = all[(size_t)i];
        QJsonObject o;
        o.insert(DsKey("path"), a.path);
        o.insert(DsKey("read_bytes"), DsU(a.rd));
        o.insert(DsKey("write_bytes"), DsU(a.wr));
        o.insert(DsKey("total_bytes"), DsU(a.rd + a.wr));
        o.insert(DsKey("read_bps"), DsU(a.rd / span));
        o.insert(DsKey("write_bps"), DsU(a.wr / span));
        o.insert(DsKey("created"), DsU(a.cr));
        o.insert(DsKey("deleted"), DsU(a.del));
        o.insert(DsKey("renamed"), DsU(a.ren));
        res.rows.append(o);
    }
    return res;
}

static DsResult DsQueryFiles(const DaDsReq& r)
{
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("files"), QStringLiteral("total_bytes"), true,
                       {"total_bytes", "read_bytes", "write_bytes", "path"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsWin win = DsWindow(r, 60, 3600, now);
    struct Row { QString path; uint64_t rd = 0, wr = 0; };
    std::vector<Row> all;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (const auto& kv : g_files) {
            const LivePathSlot* fslot = LivePathSlotOfLocked(kv.first);
            if (!fslot || fslot->path.empty()) continue;
            const QString path = QString::fromStdWString(fslot->path);
            if (!DsContainsNoCase(path, r.filter) || !DsContainsNoCase(path, r.path)) continue;
            if (!DsPathUnder(path, r.scope)) continue;
            const uint64_t rd = DsSumWin(kv.second.ring, true, win, now);
            const uint64_t wr = DsSumWin(kv.second.ring, false, win, now);
            if (rd == 0 && wr == 0) continue;
            Row row;
            row.path = path;
            row.rd = rd; row.wr = wr;
            all.push_back(std::move(row));
        }
    }
    std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
        int c = 0;
        if (sortField == QLatin1String("read_bytes")) c = (a.rd > b.rd) - (a.rd < b.rd);
        else if (sortField == QLatin1String("write_bytes")) c = (a.wr > b.wr) - (a.wr < b.wr);
        else if (sortField == QLatin1String("path")) c = QString::compare(a.path, b.path, Qt::CaseInsensitive);
        else c = ((a.rd + a.wr) > (b.rd + b.wr)) - ((a.rd + a.wr) < (b.rd + b.wr));
        if (c != 0) return sortDesc ? c > 0 : c < 0;
        const uint64_t at = a.rd + a.wr, bt = b.rd + b.wr;
        if (at != bt) return at > bt;
        return QString::compare(a.path, b.path, Qt::CaseInsensitive) < 0;
    });
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 500);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    uint64_t sumRd = 0, sumWr = 0;
    for (const Row& row : all) { sumRd += row.rd; sumWr += row.wr; }
    DsPutSortMeta(res.meta, sortField, sortDesc);
    DsPutSumMeta(res.meta, sumRd, sumWr);
    DsPutWindowMeta(res.meta, win, 60, now);
    DsPutLiveCoverageMeta(res.meta, win, now);
    DsPutPageMeta(res.meta, pg);
    const uint64_t span = (uint64_t)DsWinSpan(win, 60);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const Row& a = all[(size_t)i];
        QJsonObject o;
        o.insert(DsKey("path"), a.path);
        o.insert(DsKey("read_bytes"), DsU(a.rd));
        o.insert(DsKey("write_bytes"), DsU(a.wr));
        o.insert(DsKey("total_bytes"), DsU(a.rd + a.wr));
        o.insert(DsKey("read_bps"), DsU(a.rd / span));
        o.insert(DsKey("write_bps"), DsU(a.wr / span));
        res.rows.append(o);
    }
    return res;
}

/* 账本时间窗判定: 全部保留 (no window) 或与 [a,b] 有重叠 */
static bool DsLedgerInWindow(const AttrRec& rec, const DsWin& w, int64_t now)
{
    if (w.custom) {
        if (w.a <= 0 && w.b >= now) return true;
        return AttrInWindow(rec, true, w.a, w.b);
    }
    if (w.range <= 0) return true;
    return AttrInWindow(rec, true, now - w.range + 1, now);
}

static DsResult DsQueryLedgerFiles(const DaDsReq& r)
{
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("ledger_files"), QStringLiteral("total_bytes"), true,
                       {"total_bytes", "read_bytes", "write_bytes", "read_ops", "write_ops",
                        "process_count", "session_count", "first_seen", "last_seen", "path"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsWin win = DsWindow(r, 0, 0, now);
    struct Row {
        QString path;
        uint64_t rd = 0, wr = 0, rdOps = 0, wrOps = 0;
        uint32_t first = 0, last = 0, sessions = 0;
        std::vector<uint32_t> pids;
    };
    std::vector<Row> all;
    size_t recsHits = 0;
    uint32_t earliest = 0, latest = 0;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        std::unordered_map<uint32_t, Row> agg;
        for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
            const AttrRec* rec = AttrRecAt(s);
            if (!rec || rec->state == 0) continue;
            if (rec->pathId >= g_attrPaths.size()) continue;
            if (rec->pathId >= g_attrPathRefs.size() || g_attrPathRefs[rec->pathId] == 0) continue;
            if (!DsLedgerInWindow(*rec, win, now)) continue;
            const QString qpath = QString::fromStdString(g_attrPaths[rec->pathId]);
            if (!DsContainsNoCase(qpath, r.filter) || !DsContainsNoCase(qpath, r.path)) continue;
            if (!DsPathUnder(qpath, r.scope)) continue;
            Row& row = agg[rec->pathId];
            if (row.path.isEmpty()) row.path = qpath;
            row.rd += rec->rdBytes;
            row.wr += rec->wrBytes;
            row.rdOps += rec->rdOps;
            row.wrOps += rec->wrOps;
            ++row.sessions;
            if (rec->startSec > 0) {
                if (row.first == 0 || rec->startSec < row.first) row.first = rec->startSec;
                if (earliest == 0 || rec->startSec < earliest) earliest = rec->startSec;
            }
            if (rec->endSec > 0) {
                if (rec->endSec > row.last) row.last = rec->endSec;
                if (rec->endSec > latest) latest = rec->endSec;
            }
            bool seen = false;
            for (uint32_t p : row.pids) if (p == rec->progId) { seen = true; break; }
            if (!seen) row.pids.push_back(rec->progId);
            ++recsHits;
        }
        all.reserve(agg.size());
        for (auto& kv : agg) all.push_back(std::move(kv.second));
        res.meta = DsLedgerMetaLocked();
        res.meta.insert(DsKey("matched_sessions"), DsU(recsHits));
        res.meta.insert(DsKey("earliest_seen"), DsU(earliest));
        res.meta.insert(DsKey("latest_seen"), DsU(latest));
    }
    std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
        int c = 0;
        if (sortField == QLatin1String("read_bytes")) c = (a.rd > b.rd) - (a.rd < b.rd);
        else if (sortField == QLatin1String("write_bytes")) c = (a.wr > b.wr) - (a.wr < b.wr);
        else if (sortField == QLatin1String("read_ops")) c = (a.rdOps > b.rdOps) - (a.rdOps < b.rdOps);
        else if (sortField == QLatin1String("write_ops")) c = (a.wrOps > b.wrOps) - (a.wrOps < b.wrOps);
        else if (sortField == QLatin1String("process_count")) c = (a.pids.size() > b.pids.size()) - (a.pids.size() < b.pids.size());
        else if (sortField == QLatin1String("session_count")) c = (a.sessions > b.sessions) - (a.sessions < b.sessions);
        else if (sortField == QLatin1String("first_seen")) c = (a.first > b.first) - (a.first < b.first);
        else if (sortField == QLatin1String("last_seen")) c = (a.last > b.last) - (a.last < b.last);
        else if (sortField == QLatin1String("path")) c = QString::compare(a.path, b.path, Qt::CaseInsensitive);
        else c = ((a.rd + a.wr) > (b.rd + b.wr)) - ((a.rd + a.wr) < (b.rd + b.wr));
        if (c != 0) return sortDesc ? c > 0 : c < 0;
        const uint64_t at = a.rd + a.wr, bt = b.rd + b.wr;
        if (at != bt) return at > bt;
        return QString::compare(a.path, b.path, Qt::CaseInsensitive) < 0;
    });
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 500);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    uint64_t sumRd = 0, sumWr = 0, sumRdOps = 0, sumWrOps = 0;
    for (const Row& row : all) { sumRd += row.rd; sumWr += row.wr; sumRdOps += row.rdOps; sumWrOps += row.wrOps; }
    res.meta.insert(DsKey("sum_read_ops"), DsU(sumRdOps));
    res.meta.insert(DsKey("sum_write_ops"), DsU(sumWrOps));
    DsPutSortMeta(res.meta, sortField, sortDesc);
    DsPutSumMeta(res.meta, sumRd, sumWr);
    DsPutLedgerWindowMeta(res.meta, win, now);
    DsPutPageMeta(res.meta, pg);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const Row& a = all[(size_t)i];
        QJsonObject o;
        o.insert(DsKey("path"), a.path);
        o.insert(DsKey("read_bytes"), DsU(a.rd));
        o.insert(DsKey("write_bytes"), DsU(a.wr));
        o.insert(DsKey("total_bytes"), DsU(a.rd + a.wr));
        o.insert(DsKey("read_ops"), DsU(a.rdOps));
        o.insert(DsKey("write_ops"), DsU(a.wrOps));
        o.insert(DsKey("process_count"), DsU(a.pids.size()));
        o.insert(DsKey("session_count"), DsU(a.sessions));
        o.insert(DsKey("first_seen"), DsU(a.first));
        o.insert(DsKey("last_seen"), DsU(a.last));
        res.rows.append(o);
    }
    return res;
}

static DsResult DsQueryProcessFiles(const DaDsReq& r)
{
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("process_files"), QStringLiteral("total_bytes"), true,
                       {"total_bytes", "read_bytes", "write_bytes", "read_ops", "write_ops",
                        "session_count", "first_seen", "last_seen", "pid", "process", "path"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsWin win = DsWindow(r, 0, 0, now);
    struct Row {
        uint32_t progId = 0;       /* 账本映像槽位（身份） */
        uint32_t pid = 0;          /* 仅显示：该映像最近 PID（未知=0） */
        uint32_t procIdKey = 0;    /* 内部排序兜底 */
        QString process, path;
        uint64_t rd = 0, wr = 0, rdOps = 0, wrOps = 0;
        uint32_t first = 0, last = 0, sessions = 0;
    };
    std::vector<Row> all;
    size_t recsHits = 0;
    uint32_t earliest = 0, latest = 0;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        std::unordered_map<uint64_t, Row> agg;
        std::unordered_map<uint32_t, QString> nameCache;
        /* pid 过滤：解析 PID 当前所属映像 → 账本映像槽位（同映像多实例合并） */
        uint32_t filterProg = kAttrTomb;
        if (r.hasPid) {
            const uint32_t rt = ProgOfPidLocked(r.pid, (uint64_t)now);
            filterProg = AttrProgFindLocked(ProgIdentityUtf8Locked(rt));
        }
        for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
            const AttrRec* rec = AttrRecAt(s);
            if (!rec || rec->state == 0) continue;
            if (rec->pathId >= g_attrPaths.size()) continue;
            if (rec->pathId >= g_attrPathRefs.size() || g_attrPathRefs[rec->pathId] == 0) continue;
            if (r.hasPid && rec->progId != filterProg) continue;
            if (!DsLedgerInWindow(*rec, win, now)) continue;
            const QString qpath = QString::fromStdString(g_attrPaths[rec->pathId]);
            if (!DsContainsNoCase(qpath, r.filter) || !DsContainsNoCase(qpath, r.path)) continue;
            if (!DsPathUnder(qpath, r.scope)) continue;
            QString pname;
            auto ncit = nameCache.find(rec->progId);
            if (ncit != nameCache.end()) pname = ncit->second;
            else {
                pname = DsProcNameLocked(rec->progId, rec->proc);
                nameCache.emplace(rec->progId, pname);
            }
            if (!DsContainsNoCase(pname, r.process)) continue;
            const uint64_t key = ((uint64_t)rec->progId << 32) | (uint64_t)rec->pathId;
            auto it = agg.find(key);
            if (it == agg.end()) {
                Row row;
                row.progId = rec->progId;
                row.pid = AttrProgDisplayPidLocked(rec->progId);
                row.procIdKey = rec->progId;
                row.process = pname;
                row.path = qpath;
                it = agg.emplace(key, std::move(row)).first;
            }
            Row& row = it->second;
            row.rd += rec->rdBytes;
            row.wr += rec->wrBytes;
            row.rdOps += rec->rdOps;
            row.wrOps += rec->wrOps;
            ++row.sessions;
            if (rec->startSec > 0) {
                if (row.first == 0 || rec->startSec < row.first) row.first = rec->startSec;
                if (earliest == 0 || rec->startSec < earliest) earliest = rec->startSec;
            }
            if (rec->endSec > 0) {
                if (rec->endSec > row.last) row.last = rec->endSec;
                if (rec->endSec > latest) latest = rec->endSec;
            }
            ++recsHits;
        }
        all.reserve(agg.size());
        for (auto& kv : agg) all.push_back(std::move(kv.second));
        res.meta = DsLedgerMetaLocked();
        res.meta.insert(DsKey("matched_sessions"), DsU(recsHits));
        res.meta.insert(DsKey("earliest_seen"), DsU(earliest));
        res.meta.insert(DsKey("latest_seen"), DsU(latest));
        if (r.hasPid) res.meta.insert(DsKey("query_pid"), DsU(r.pid));
        if (!r.process.isEmpty()) res.meta.insert(DsKey("query_process"), r.process);
        DsPutLedgerWindowMeta(res.meta, win, now);
    }
    if (all.empty() && (r.hasPid || !r.process.isEmpty())) {
        res.meta.insert(DsKey("note"), QStringLiteral("指定进程在关联账本中没有匹配记录: 可能尚未发生磁盘 I/O、记录已被容量淘汰, 或配置「记录读取关联」关闭导致只记录了写入。"));
    }
    std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
        int c = 0;
        if (sortField == QLatin1String("read_bytes")) c = (a.rd > b.rd) - (a.rd < b.rd);
        else if (sortField == QLatin1String("write_bytes")) c = (a.wr > b.wr) - (a.wr < b.wr);
        else if (sortField == QLatin1String("read_ops")) c = (a.rdOps > b.rdOps) - (a.rdOps < b.rdOps);
        else if (sortField == QLatin1String("write_ops")) c = (a.wrOps > b.wrOps) - (a.wrOps < b.wrOps);
        else if (sortField == QLatin1String("last_seen")) c = (a.last > b.last) - (a.last < b.last);
        else if (sortField == QLatin1String("session_count")) c = (a.sessions > b.sessions) - (a.sessions < b.sessions);
        else if (sortField == QLatin1String("first_seen")) c = (a.first > b.first) - (a.first < b.first);
        else if (sortField == QLatin1String("pid")) c = (a.pid > b.pid) - (a.pid < b.pid);
        else if (sortField == QLatin1String("process")) c = QString::compare(a.process, b.process, Qt::CaseInsensitive);
        else if (sortField == QLatin1String("path")) c = QString::compare(a.path, b.path, Qt::CaseInsensitive);
        else c = ((a.rd + a.wr) > (b.rd + b.wr)) - ((a.rd + a.wr) < (b.rd + b.wr));
        if (c != 0) return sortDesc ? c > 0 : c < 0;
        const uint64_t at = a.rd + a.wr, bt = b.rd + b.wr;
        if (at != bt) return at > bt;
        const int pc = QString::compare(a.path, b.path, Qt::CaseInsensitive);
        if (pc != 0) return pc < 0;
        if (a.pid != b.pid) return a.pid < b.pid;
        return a.procIdKey < b.procIdKey;
    });
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 500);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    uint64_t sumRd = 0, sumWr = 0, sumRdOps = 0, sumWrOps = 0;
    for (const Row& row : all) { sumRd += row.rd; sumWr += row.wr; sumRdOps += row.rdOps; sumWrOps += row.wrOps; }
    res.meta.insert(DsKey("sum_read_ops"), DsU(sumRdOps));
    res.meta.insert(DsKey("sum_write_ops"), DsU(sumWrOps));
    DsPutSortMeta(res.meta, sortField, sortDesc);
    DsPutSumMeta(res.meta, sumRd, sumWr);
    DsPutPageMeta(res.meta, pg);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const Row& a = all[(size_t)i];
        QJsonObject o;
        o.insert(DsKey("pid"), DsU(a.pid));
        o.insert(DsKey("process"), a.process);
        o.insert(DsKey("path"), a.path);
        o.insert(DsKey("read_bytes"), DsU(a.rd));
        o.insert(DsKey("write_bytes"), DsU(a.wr));
        o.insert(DsKey("total_bytes"), DsU(a.rd + a.wr));
        o.insert(DsKey("read_ops"), DsU(a.rdOps));
        o.insert(DsKey("write_ops"), DsU(a.wrOps));
        o.insert(DsKey("session_count"), DsU(a.sessions));
        o.insert(DsKey("first_seen"), DsU(a.first));
        o.insert(DsKey("last_seen"), DsU(a.last));
        res.rows.append(o);
    }
    return res;
}

static DsResult DsQueryFileProcesses(const DaDsReq& r)
{
    if (r.path.isEmpty()) return DsFail("bad_request", QStringLiteral("file_processes 必须提供 path (文件完整路径)"));
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("file_processes"), QStringLiteral("total_bytes"), true,
                       {"total_bytes", "read_bytes", "write_bytes", "read_ops", "write_ops",
                        "session_count", "first_seen", "last_seen", "pid", "process"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    const DsWin win = DsWindow(r, 0, 0, now);
    QString qpath = r.path;
    qpath.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (qpath.size() > 3 && qpath.endsWith(QLatin1Char('\\'))) qpath.chop(1);
    const std::string pathUtf8 = qpath.toStdString();
    struct Row {
        uint32_t progId = 0;       /* 账本映像槽位（身份） */
        uint32_t pid = 0;          /* 仅显示：该映像最近 PID（未知=0） */
        uint32_t procIdKey = 0;    /* 内部排序兜底 */
        QString process, path;
        uint64_t rd = 0, wr = 0, rdOps = 0, wrOps = 0;
        uint32_t first = 0, last = 0, sessions = 0;
    };
    std::vector<Row> all;
    size_t recsHits = 0;
    uint32_t earliest = 0, latest = 0;
    bool pathFound = false;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        std::vector<uint8_t> hit(g_attrPaths.size(), 0);
        for (uint32_t p = 0; p < (uint32_t)g_attrPaths.size(); ++p) {
            if (p < g_attrPathRefs.size() && g_attrPathRefs[p] > 0 &&
                AttrEqNoCaseAscii(g_attrPaths[p], pathUtf8.data(), pathUtf8.size())) {
                hit[p] = 1;
                pathFound = true;
            }
        }
        std::unordered_map<uint64_t, Row> agg;
        std::unordered_map<uint32_t, QString> nameCache;
        /* pid 过滤：解析 PID 当前所属映像 → 账本映像槽位 */
        uint32_t filterProg = kAttrTomb;
        if (r.hasPid) {
            const uint32_t rt = ProgOfPidLocked(r.pid, (uint64_t)now);
            filterProg = AttrProgFindLocked(ProgIdentityUtf8Locked(rt));
        }
        if (pathFound) {
            for (uint32_t s = 0; s < g_attrNextSlot; ++s) {
                const AttrRec* rec = AttrRecAt(s);
                if (!rec || rec->state == 0) continue;
                if (rec->pathId >= g_attrPaths.size() || !hit[rec->pathId]) continue;
                if (r.hasPid && rec->progId != filterProg) continue;
                if (!DsLedgerInWindow(*rec, win, now)) continue;
                QString pname;
                auto ncit = nameCache.find(rec->progId);
                if (ncit != nameCache.end()) pname = ncit->second;
                else {
                    pname = DsProcNameLocked(rec->progId, rec->proc);
                    nameCache.emplace(rec->progId, pname);
                }
                if (!DsContainsNoCase(pname, r.process)) continue;
                const uint64_t key = ((uint64_t)rec->progId << 32) | (uint64_t)rec->pathId;
                auto it = agg.find(key);
                if (it == agg.end()) {
                    Row row;
                    row.progId = rec->progId;
                    row.pid = AttrProgDisplayPidLocked(rec->progId);
                    row.procIdKey = rec->progId;
                    row.process = pname;
                    row.path = QString::fromStdString(g_attrPaths[rec->pathId]);
                    it = agg.emplace(key, std::move(row)).first;
                }
                Row& row = it->second;
                row.rd += rec->rdBytes;
                row.wr += rec->wrBytes;
                row.rdOps += rec->rdOps;
                row.wrOps += rec->wrOps;
                ++row.sessions;
                if (rec->startSec > 0) {
                    if (row.first == 0 || rec->startSec < row.first) row.first = rec->startSec;
                    if (earliest == 0 || rec->startSec < earliest) earliest = rec->startSec;
                }
                if (rec->endSec > 0) {
                    if (rec->endSec > row.last) row.last = rec->endSec;
                    if (rec->endSec > latest) latest = rec->endSec;
                }
                ++recsHits;
            }
            all.reserve(agg.size());
            for (auto& kv : agg) all.push_back(std::move(kv.second));
        }
        res.meta = DsLedgerMetaLocked();
        res.meta.insert(DsKey("query_path"), qpath);
        res.meta.insert(DsKey("matched_sessions"), DsU(recsHits));
        res.meta.insert(DsKey("earliest_seen"), DsU(earliest));
        res.meta.insert(DsKey("latest_seen"), DsU(latest));
        DsPutLedgerWindowMeta(res.meta, win, now);
        if (!pathFound || all.empty()) {
            res.meta.insert(DsKey("note"), pathFound
                ? QStringLiteral("该文件在路径池中但目前没有符合条件的账本会话 (可能被时间窗过滤或记录已淘汰)。")
                : QStringLiteral("未在关联账本中找到该路径: 可能未被读写过、发生在账本启动/加载之前、记录已被容量淘汰, 或「记录读取关联」关闭。"));
        }
    }
    std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
        int c = 0;
        if (sortField == QLatin1String("read_bytes")) c = (a.rd > b.rd) - (a.rd < b.rd);
        else if (sortField == QLatin1String("write_bytes")) c = (a.wr > b.wr) - (a.wr < b.wr);
        else if (sortField == QLatin1String("read_ops")) c = (a.rdOps > b.rdOps) - (a.rdOps < b.rdOps);
        else if (sortField == QLatin1String("write_ops")) c = (a.wrOps > b.wrOps) - (a.wrOps < b.wrOps);
        else if (sortField == QLatin1String("last_seen")) c = (a.last > b.last) - (a.last < b.last);
        else if (sortField == QLatin1String("session_count")) c = (a.sessions > b.sessions) - (a.sessions < b.sessions);
        else if (sortField == QLatin1String("first_seen")) c = (a.first > b.first) - (a.first < b.first);
        else if (sortField == QLatin1String("pid")) c = (a.pid > b.pid) - (a.pid < b.pid);
        else if (sortField == QLatin1String("process")) c = QString::compare(a.process, b.process, Qt::CaseInsensitive);
        else c = ((a.rd + a.wr) > (b.rd + b.wr)) - ((a.rd + a.wr) < (b.rd + b.wr));
        if (c != 0) return sortDesc ? c > 0 : c < 0;
        const uint64_t at = a.rd + a.wr, bt = b.rd + b.wr;
        if (at != bt) return at > bt;
        const int nc = QString::compare(a.process, b.process, Qt::CaseInsensitive);
        if (nc != 0) return nc < 0;
        if (a.pid != b.pid) return a.pid < b.pid;
        return a.procIdKey < b.procIdKey;
    });
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 500);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    uint64_t sumRd = 0, sumWr = 0, sumRdOps = 0, sumWrOps = 0;
    for (const Row& row : all) { sumRd += row.rd; sumWr += row.wr; sumRdOps += row.rdOps; sumWrOps += row.wrOps; }
    res.meta.insert(DsKey("sum_read_ops"), DsU(sumRdOps));
    res.meta.insert(DsKey("sum_write_ops"), DsU(sumWrOps));
    DsPutSortMeta(res.meta, sortField, sortDesc);
    DsPutSumMeta(res.meta, sumRd, sumWr);
    DsPutPageMeta(res.meta, pg);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const Row& a = all[(size_t)i];
        QJsonObject o;
        o.insert(DsKey("path"), a.path);
        o.insert(DsKey("pid"), DsU(a.pid));
        o.insert(DsKey("process"), a.process);
        o.insert(DsKey("read_bytes"), DsU(a.rd));
        o.insert(DsKey("write_bytes"), DsU(a.wr));
        o.insert(DsKey("total_bytes"), DsU(a.rd + a.wr));
        o.insert(DsKey("read_ops"), DsU(a.rdOps));
        o.insert(DsKey("write_ops"), DsU(a.wrOps));
        o.insert(DsKey("session_count"), DsU(a.sessions));
        o.insert(DsKey("first_seen"), DsU(a.first));
        o.insert(DsKey("last_seen"), DsU(a.last));
        res.rows.append(o);
    }
    return res;
}

static QString DsAlertCode(int kind)
{
    switch (kind) {
        case AK_HANDLE: return QStringLiteral("handle_leak");
        case AK_READ_DELETE: return QStringLiteral("read_then_delete");
        case AK_DELETE_DIRS: return QStringLiteral("cross_dir_delete");
        case AK_WRITE_DIRS: return QStringLiteral("cross_dir_write");
        case AK_RENAME_DIRS: return QStringLiteral("mass_rename");
        case AK_RANSOM: return QStringLiteral("ransomware");
        default: return QStringLiteral("unknown");
    }
}

static DsResult DsQueryAlerts(const DaDsReq& r)
{
    if (r.hasKind && (r.kind < 0 || r.kind > 5))
        return DsFail("bad_request", QStringLiteral("alerts 的 kind 只能是 0..5 (0 句柄泄漏, 1 读取后删除, 2 跨目录删除, 3 跨目录写入过多, 4 批量改名, 5 疑似勒索)"));
    QString sortField, serr;
    bool sortDesc = false;
    if (!DsResolveSort(r, QStringLiteral("alerts"), QString(), false,
                       {"kind", "count", "growth", "span_sec", "pid", "severity"},
                       &sortField, &sortDesc, &serr))
        return DsFail("unsupported_sort", serr);
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    struct ARow {
        int order = 0;
        int kind = 0;
        int sevRank = 1;
        uint64_t count = 0, growth = 0;
        uint32_t span = 0, pid = 0;
        QJsonObject obj;
    };
    std::vector<ARow> all;
    DsResult res;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_uiPaused) {
            if (g_anomAlertsOn.load()) SampleAnomalyHandlesLocked((uint64_t)now);
            BuildAnomalyAlertsLocked((uint64_t)now);
        }
        const QString filt = r.filter;
        const QString procFilt = r.process;
        const uint32_t filterProg = r.hasPid ? ProgOfPidLocked(r.pid, (uint64_t)now) : 0;
        int ord = 0;
        for (const SnapAlert& a : g_sAlerts) {
            if (r.hasKind && a.kind != r.kind) continue;
            if (r.hasPid && a.progId != filterProg) continue;
            if (!DsContainsNoCase(a.name, procFilt)) continue;
            const QString code = DsAlertCode(a.kind);
            if (!DsContainsNoCase(a.name, filt) && !DsContainsNoCase(a.tag, filt) &&
                !DsContainsNoCase(a.title, filt) && !DsContainsNoCase(a.desc, filt) &&
                !DsContainsNoCase(code, filt)) continue;
            const QString severity = (a.kind == AK_RANSOM) ? QStringLiteral("critical")
                                   : (a.extreme ? QStringLiteral("high") : QStringLiteral("warn"));
            const int sevRank = (a.kind == AK_RANSOM) ? 3 : (a.extreme ? 2 : 1);
            ARow ar;
            ar.order = ord++;
            ar.kind = a.kind;
            ar.sevRank = sevRank;
            ar.count = a.count;
            ar.growth = a.growth;
            ar.span = a.spanSec;
            ar.pid = a.pid;
            QJsonObject o;
            o.insert(DsKey("kind"), DsI(a.kind));
            o.insert(DsKey("code"), code);
            o.insert(DsKey("severity"), severity);
            o.insert(DsKey("tag"), a.tag);
            o.insert(DsKey("title"), a.title);
            o.insert(DsKey("pid"), DsU(a.pid));
            o.insert(DsKey("process"), a.name);
            o.insert(DsKey("description"), a.desc);
            o.insert(DsKey("advice"), a.advice);
            o.insert(DsKey("count"), DsU(a.count));
            o.insert(DsKey("growth"), DsU(a.growth));
            o.insert(DsKey("span_sec"), DsU(a.spanSec));
            o.insert(DsKey("since"), DsU(a.sinceSec));
            o.insert(DsKey("extreme"), DsB(a.extreme));
            o.insert(DsKey("trend_label"), a.trendLabel);
            QJsonArray tr;
            for (uint32_t v : a.trend) tr.append(DsU(v));
            o.insert(DsKey("trend"), tr);
            ar.obj = std::move(o);
            all.push_back(std::move(ar));
        }
        const std::vector<std::string> ign = AlertIgnoredUtf8List();
        QJsonArray ignArr;
        for (const std::string& s : ign) ignArr.append(QString::fromStdString(s));
        res.meta.insert(DsKey("enabled"), DsB(g_anomAlertsOn.load()));
        res.meta.insert(DsKey("paused_snapshot"), DsB(g_uiPaused));
        res.meta.insert(DsKey("snapshot_time"), DsU(g_uiPaused ? g_nowSnap : (uint64_t)now));
        res.meta.insert(DsKey("ignored_count"), DsI((int64_t)ign.size()));
        res.meta.insert(DsKey("ignored"), ignArr);
        res.meta.insert(DsKey("note"), QStringLiteral("异常提醒是当前的聚合快照; 已忽略项在 ignored 中列出, 不计入 rows。kind 语义见数据集 schema。"));
    }
    if (!sortField.isEmpty()) {
        std::stable_sort(all.begin(), all.end(), [&](const ARow& a, const ARow& b) {
            int c = 0;
            if (sortField == QLatin1String("kind")) c = (a.kind > b.kind) - (a.kind < b.kind);
            else if (sortField == QLatin1String("count")) c = (a.count > b.count) - (a.count < b.count);
            else if (sortField == QLatin1String("growth")) c = (a.growth > b.growth) - (a.growth < b.growth);
            else if (sortField == QLatin1String("span_sec")) c = (a.span > b.span) - (a.span < b.span);
            else if (sortField == QLatin1String("pid")) c = (a.pid > b.pid) - (a.pid < b.pid);
            else c = (a.sevRank > b.sevRank) - (a.sevRank < b.sevRank);
            if (c != 0) return sortDesc ? c > 0 : c < 0;
            return a.order < b.order;
        });
    } else if (r.orderDir != 0) {
        /* 未指定 sort 但给了 order: 按内置严重度顺序整体反转 (order=desc = 最严重在前, 默认即 desc 语义) */
        if (r.orderDir > 0) std::reverse(all.begin(), all.end());
    }
    QJsonObject kindCounts;
    for (const ARow& a : all) {
        const QString code = DsAlertCode(a.kind);
        kindCounts.insert(code, DsI(kindCounts.value(code).toInt() + 1));
    }
    res.meta.insert(DsKey("kind_counts"), kindCounts);
    if (!sortField.isEmpty()) DsPutSortMeta(res.meta, sortField, sortDesc);
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 50, 200);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    DsPutPageMeta(res.meta, pg);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i)
        res.rows.append(all[(size_t)i].obj);
    return res;
}

static DsResult DsQueryTimeseries(const DaDsReq& r)
{
    if (!r.sort.isEmpty())
        return DsFail("unsupported_sort", QStringLiteral("timeseries 固定按时间升序, 不支持 sort"));
    if (r.hasSince || r.hasUntil)
        return DsFail("bad_request", QStringLiteral("timeseries 不支持 since/until, 请用 range 指定最近秒数"));
    const int64_t nowMs = QDateTime::currentMSecsSinceEpoch();
    const int64_t now = nowMs / 1000;
    int range = r.range > 0 ? r.range : 60;
    bool rangeClamped = false;
    if (range > 86400) { range = 86400; rangeClamped = true; }
    if (range < 1) range = 1;
    const int reqStep = r.step > 0 ? r.step : 0;
    int step = reqStep;
    if (step <= 0) step = range <= 600 ? 1 : (range <= 3600 ? 10 : (range <= 21600 ? 60 : 240));
    bool stepClamped = false;
    int effStep = step;
    bool minuteMode = false;
    int unitMin = 0;
    int stepSec = 0;
    if (range > 3600 || step >= 60) {
        minuteMode = true;
        unitMin = std::max(1, (step + 59) / 60);
        const int maxMinStep = std::max(1, (range + 720 * 60 - 1) / (720 * 60));
        if (unitMin < maxMinStep) unitMin = maxMinStep;
        effStep = unitMin * 60;
        if (effStep != step) stepClamped = true;
    } else {
        stepSec = std::max(1, step);
        const int maxStep = std::max(1, (range + 719) / 720);
        if (stepSec < maxStep) stepSec = maxStep;
        effStep = stepSec;
        if (effStep != step) stepClamped = true;
    }
    const int64_t tDispMs = nowMs - 500;
    const int64_t unitMs = (int64_t)effStep * 1000;
    int64_t bStart = (tDispMs - (int64_t)range * 1000) / unitMs;
    const int64_t bEnd = tDispMs / unitMs;
    if (bStart < 0) bStart = 0;
    struct TRow {
        int64_t t = 0, tEnd = 0;
        uint64_t rb = 0, wb = 0;
        bool valid = false;
    };
    std::vector<TRow> all;
    if (bEnd > bStart) all.reserve((size_t)std::min<int64_t>(bEnd - bStart, 1000));
    uint64_t sumRd = 0, sumWr = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (int64_t b = bStart; b < bEnd; ++b) {
            TRow row;
            row.t = b * effStep;
            row.tEnd = (b + 1) * effStep;
            if (minuteMode) {
                const uint64_t m0 = (uint64_t)b * (uint64_t)unitMin;
                row.rb = g_sysMin.Sum(true, m0, (uint64_t)unitMin);
                row.wb = g_sysMin.Sum(false, m0, (uint64_t)unitMin);
                for (int k = 0; k < unitMin; ++k) if (IsAliveMinute(m0 + (uint64_t)k)) { row.valid = true; break; }
                /* 界面从未打开时没有采样标记 (g_aliveMinLast==0): 按本插件运行期 + 环形桶覆盖范围判定,
                   启动前 / 未闭合的桶为 valid=false, 避免把 0 误报成「没有数据」 */
                if (!row.valid && g_aliveMinLast == 0 && g_aliveLast == 0) {
                    const uint64_t curMin = (uint64_t)(now / 60);
                    if (m0 >= (g_pluginStartSec + 59) / 60 && m0 + (uint64_t)unitMin <= curMin)
                        row.valid = true;
                }
            } else {
                const uint64_t s0 = (uint64_t)b * (uint64_t)stepSec;
                if (stepSec == 1) row.rb = g_sysFine.Val(true, s0);
                else row.rb = g_sysFine.Sum(true, s0, (uint64_t)stepSec);
                if (stepSec == 1) row.wb = g_sysFine.Val(false, s0);
                else row.wb = g_sysFine.Sum(false, s0, (uint64_t)stepSec);
                for (int k = 0; k < stepSec; ++k) if (IsAliveSec(s0 + (uint64_t)k)) { row.valid = true; break; }
                if (!row.valid && g_aliveLast == 0 && g_aliveMinLast == 0 &&
                    s0 >= g_pluginStartSec && s0 + (uint64_t)stepSec - 1 <= (uint64_t)(now - 1))
                    row.valid = true;
            }
            sumRd += row.rb;
            sumWr += row.wb;
            all.push_back(row);
        }
    }
    DsResult res;
    const DsPageInfo pg = DsPageFor((int)all.size(), r, 1000, 1000);
    res.total = pg.total;
    res.limit = pg.limit;
    res.offset = pg.offset;
    res.limitClamped = pg.clamped;
    res.meta.insert(DsKey("range_sec"), DsI(range));
    if (rangeClamped) res.meta.insert(DsKey("range_clamped"), DsB(true));
    res.meta.insert(DsKey("step_sec"), DsI(effStep));
    if (stepClamped) res.meta.insert(DsKey("step_clamped"), DsB(true));
    res.meta.insert(DsKey("requested_step_sec"), DsI(reqStep));
    res.meta.insert(DsKey("buckets"), DsI((int64_t)all.size()));
    res.meta.insert(DsKey("valid_buckets"), DsI((int64_t)std::count_if(all.begin(), all.end(), [](const TRow& t) { return t.valid; })));
    res.meta.insert(DsKey("coverage_from"), DsU(g_pluginStartSec));
    res.meta.insert(DsKey("sort_applied"), QStringLiteral("time"));
    res.meta.insert(DsKey("order_applied"), QStringLiteral("asc"));
    DsPutSumMeta(res.meta, sumRd, sumWr);
    res.meta.insert(DsKey("granularity_note"), QStringLiteral("≤1 小时用 1 秒环 (step<60); >1 小时用 24 小时分钟环 (step 自动取 60 的倍数); 只返回完整桶, 当前未闭合桶不返回。"));
    DsPutPageMeta(res.meta, pg);
    for (int i = pg.offset; i < pg.total && i < pg.offset + pg.limit; ++i) {
        const TRow& a = all[(size_t)i];
        const uint64_t span = (uint64_t)std::max(1, effStep);
        QJsonObject o;
        o.insert(DsKey("t"), DsI(a.t));
        o.insert(DsKey("t_end"), DsI(a.tEnd));
        o.insert(DsKey("read_bytes"), DsU(a.rb));
        o.insert(DsKey("write_bytes"), DsU(a.wb));
        o.insert(DsKey("read_bps"), DsU((a.rb + span / 2) / span));
        o.insert(DsKey("write_bps"), DsU((a.wb + span / 2) / span));
        o.insert(DsKey("valid"), DsB(a.valid));
        res.rows.append(o);
    }
    (void)now;
    return res;
}

static DsResult DsRunQuery(const DaDsReq& r)
{
    if (r.dataset.isEmpty())
        return DsFail("bad_request", QStringLiteral("缺少 dataset; 先用 action=list 查看可用数据集"));
    if (!DsKnownDataset(r.dataset)) {
        QStringList names;
        for (int i = 0; i < kDaDatasetCount; ++i) names << QString::fromLatin1(kDaDatasetNames[i]);
        return DsFail("unknown_dataset", QStringLiteral("未知数据集「%1」; 可用: %2").arg(r.dataset, names.join(QStringLiteral(", "))));
    }
    QString supportErr;
    if (!DsValidateSupport(r, &supportErr))
        return DsFail("unsupported_param", supportErr);
    if (r.dataset == QLatin1String("overview")) return DsQueryOverview(r);
    if (r.dataset == QLatin1String("processes")) return DsQueryProcesses(r);
    if (r.dataset == QLatin1String("directories")) return DsQueryDirectories(r);
    if (r.dataset == QLatin1String("files")) return DsQueryFiles(r);
    if (r.dataset == QLatin1String("ledger_files")) return DsQueryLedgerFiles(r);
    if (r.dataset == QLatin1String("process_files")) return DsQueryProcessFiles(r);
    if (r.dataset == QLatin1String("file_processes")) return DsQueryFileProcesses(r);
    if (r.dataset == QLatin1String("alerts")) return DsQueryAlerts(r);
    if (r.dataset == QLatin1String("timeseries")) return DsQueryTimeseries(r);
    return DsFail("unknown_dataset", QStringLiteral("未知数据集「%1」").arg(r.dataset));
}

static QJsonObject DsEnvelopeBase(void)
{
    QJsonObject o;
    o.insert(DsKey("ok"), DsB(true));
    o.insert(DsKey("api"), QString::fromLatin1(XJS_DATASET_API_VERSION));
    o.insert(DsKey("plugin"), QStringLiteral("disk-activity"));
    o.insert(DsKey("plugin_version"), QString::fromLatin1(kDaPluginVersion));
    return o;
}

static int DsReplyJson(const QJsonObject& o, char* buf, int cap)
{
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Compact);
    if (!buf || cap <= 0) return b.size();
    if (b.size() > cap) return XJS_PLUGIN_ERR_OVERFLOW;
    memcpy(buf, b.constData(), (size_t)b.size());
    if (b.size() < cap) buf[b.size()] = 0;
    return b.size();
}

static int DsReplyError(const char* code, const QString& msg, char* buf, int cap)
{
    QJsonObject o = DsEnvelopeBase();
    o.insert(DsKey("ok"), DsB(false));
    QJsonObject e;
    e.insert(DsKey("code"), QString::fromUtf8(code));
    e.insert(DsKey("message"), msg);
    o.insert(DsKey("error"), e);
    return DsReplyJson(o, buf, cap);
}

/* 处理 dataset/1 消息; handled=false 表示不是数据集协议消息, 交回给窗口控制等其他处理器 */
static int DsHandleMessage(const char* jsonUtf8, char* buf, int cap, bool* handled)
{
    *handled = false;
    if (!jsonUtf8 || !*jsonUtf8) return 0;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(jsonUtf8), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) return 0;
    const QJsonObject o = doc.object();
    const QJsonValue apiV = DsGet(o, {"api", "协议"});
    const QString plugin = DsValToStr(DsGet(o, {"plugin", "插件"})).trimmed();
    if (!apiV.isUndefined()) {
        const QString api = DsValToStr(apiV).trimmed();
        if (!api.startsWith(QLatin1String("dataset"))) return 0;   /* 别的协议消息不归我们管 */
        *handled = true;
        if (api != QLatin1String("dataset") && api != QLatin1String(XJS_DATASET_API_VERSION)) {
            return DsReplyError("unsupported_api",
                QStringLiteral("不支持的协议版本「%1」; 本插件支持 %2").arg(api, QString::fromLatin1(XJS_DATASET_API_VERSION)),
                buf, cap);
        }
    } else {
        const bool hasDsKey = o.contains(DsKey("dataset")) || o.contains(DsKey("数据集"));
        const bool fromTarget = plugin == QLatin1String("disk-activity") || plugin.isEmpty();
        if (!hasDsKey && !fromTarget) return 0;
        if (plugin != QLatin1String("disk-activity") && !plugin.isEmpty()) return 0;
        if (!hasDsKey && plugin != QLatin1String("disk-activity")) return 0;
        *handled = true;
    }
    if (!plugin.isEmpty() && plugin != QLatin1String("disk-activity")) {
        return DsReplyError("unknown_plugin", QStringLiteral("本插件只提供 disk-activity 的数据集"), buf, cap);
    }
    const QString actionRaw = DsValToStr(DsGet(o, {"action", "method", "动作", "操作"})).trimmed().toLower();
    QString action;
    if (actionRaw == QLatin1String("list") || actionRaw == QLatin1String("datasets") ||
        actionRaw == QLatin1String("dataset.list")) action = QStringLiteral("list");
    else if (actionRaw == QLatin1String("query") || actionRaw == QLatin1String("dataset.query")) action = QStringLiteral("query");
    if (action.isEmpty()) {
        return DsReplyError("bad_request", QStringLiteral("缺少或无法识别 action; 支持 list / query"), buf, cap);
    }
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    if (action == QLatin1String("list")) {
        const QString only = DsValToStr(DsGet(o, {"dataset", "数据集"})).trimmed();
        QJsonObject res = DsEnvelopeBase();
        res.insert(DsKey("server_time"), DsI(now));
        if (!only.isEmpty()) {
            if (!DsKnownDataset(only)) {
                QStringList names;
                for (int i = 0; i < kDaDatasetCount; ++i) names << QString::fromLatin1(kDaDatasetNames[i]);
                return DsReplyError("unknown_dataset",
                    QStringLiteral("未知数据集「%1」; 可用: %2").arg(only, names.join(QStringLiteral(", "))),
                    buf, cap);
            }
            QJsonArray arr;
            arr.append(DsDesc(only));
            res.insert(DsKey("datasets"), arr);
        } else {
            res.insert(DsKey("datasets"), DsCatalogAll());
        }
        return DsReplyJson(res, buf, cap);
    }

    DaDsReq req;
    QString perr;
    if (!DsParseReq(o, &req, &perr)) return DsReplyError("bad_request", perr, buf, cap);
    DsResult qr = DsRunQuery(req);
    if (!qr.ok) return DsReplyError(qr.code.toLatin1().constData(), qr.message, buf, cap);
    const QJsonObject desc = DsDesc(req.dataset);
    QJsonObject res = DsEnvelopeBase();
    res.insert(DsKey("dataset"), req.dataset);
    res.insert(DsKey("title"), desc.value(DsKey("title")).toString());
    res.insert(DsKey("server_time"), DsI(now));
    res.insert(DsKey("fields"), DsFieldNames(desc));
    res.insert(DsKey("total"), DsI(qr.total));
    res.insert(DsKey("count"), DsI((int64_t)qr.rows.size()));
    res.insert(DsKey("offset"), DsI(qr.offset));
    res.insert(DsKey("limit"), DsI(qr.limit));
    res.insert(DsKey("truncated"), DsB((int64_t)qr.offset + (int64_t)qr.rows.size() < qr.total));
    res.insert(DsKey("rows"), qr.rows);
    res.insert(DsKey("meta"), qr.meta);
    return DsReplyJson(res, buf, cap);
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_OnPluginMessage(
    XjsPluginCtx* ctx, const char* fromIdUtf8, const char* jsonUtf8, char* buf, int cap)
{
    (void)ctx; (void)fromIdUtf8;
    if (xjsp::IsWindowControlMessage(jsonUtf8))
        return xjsp::HandleWindowControlMessage("disk-activity", jsonUtf8, buf, cap);
    bool handled = false;
    const int n = DsHandleMessage(jsonUtf8, buf, cap, &handled);
    if (handled) return n;
    return 0;
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnConfigChanged(XjsPluginCtx* ctx, const char* keysJsonUtf8)
{
    (void)ctx; (void)keysJsonUtf8;
    LoadPluginConfig();
    if (g_host && g_host->Log) {
        const QByteArray msg = QStringLiteral("disk-activity config: readAttrs=%1 anomalyAlerts=%2 backgroundRecord=%3")
                                   .arg(g_recordReads.load() ? 1 : 0)
                                   .arg(g_anomAlertsOn.load() ? 1 : 0)
                                   .arg(g_bgRecord.load() ? 1 : 0).toUtf8();
        g_host->Log(g_ctx, 1, msg.constData());
    }
    if (g_hwnd) {
        ComputeSnapshot();
        RefreshChartView();
        RefreshMainWindow();
    }
}
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnHostGone(XjsPluginCtx* ctx)
{
    (void)ctx;
    StopBackgroundTick();   /* 先停后台维护线程，避免落盘时仍在采样/清理 */
    StopEtw();      /* 先收 ETW 会话与线程，保证账本快照稳定 */
    SaveLedger();   /* 唯一落盘时机：宿主正常退出（强制终止不会走到这里） */
}
