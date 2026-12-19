/*
 * quick_filters.cpp — SnailQuickSearch 插件「快捷条件」
 * 形态 = manifest.json + 本 DLL (type "library", 无自建界面): 侧栏分组推送。
 *
 * 做什么:
 *   侧栏一组条件, 点一下就加进/拿出当前搜索 (宿主 hosted.toggle 落地, 一颗胶囊内 `|` = 或,
 *   再点同一个 = 取消)。**这一组是用户自己的一份清单**: 首次运行铺十三条常用的 (今天改过 / 昨天改过 /
 *   最近7天 / 本月改过 / 空文件 / 小于 10MB / 小于 100MB / 大于100MB / 大于1GB / 隐藏项 / 只读项 /
 *   图片 / 视频), 之后随他改 —— 右键任意一条
 *   = 重命名 / 上移 / 下移 / 移除; 在搜索框任意一颗胶囊上右键 = "添加到快捷条件"
 *   (BuildMenu kind="tag") 钉一条新的进来; 也可以**按住胶囊拖出搜索框丢到这一组上**, 或从外部
 *   选中一段文字直接拖进来 (OnDrop, 2026-10-28)。整份清单存在本插件自己目录里 (不写宿主配置、不联网)。
 *
 *   预置的值取自宿主能读懂的**规范字面量** (时间/大小/属性/扩展名各档同一口径), 所以与手打
 *   @修改时间:今天 / @大小:<100MB 产出完全一样的东西。
 *   预置只是"第一次运行铺出来的条目", 不是另一类条目: 铺完就和钉进来的一条一样可改可删,
 *   改过/删过之后也没有"恢复默认"会把它冲回来 (1.3.0 的九条原样旧清单升级时按新预置换一次)。
 *
 * 一条怎么落回搜索 (两条路, 先试前者):
 *   ① hosted.toggle(档, 值) —— 能并进那一档的 (时间/大小/属性/评分/分类/扩展名/路径…) 全走这条,
 *      与手打 `@档:值` 同一个落点; 同档再点另一条 = 并成一颗的"或", 不是两颗 AND 恒空。
 *   ② 并进不了的档 (@一句话 一颗顶一串 / @SQL / @排序 / 模式胶囊): 读 hosted.chain 的人话形,
 *      把这一颗的 `文本` 拼在末尾再 SearchSetText —— 切段判定认得 `@前缀:`, 胶囊会重建出来。
 *      链上已经有这一颗 = 只提示不重复挂 (宿主没有"插件摘掉某一颗"的口子, 摘它请用胶囊上的 ×;
 *      拿重拼整条链去冒充"取消" = 改用户搜索框里别的东西, 不做)。
 *
 * 字段闸门: 条目自带"依赖字段" (只有预置条目带, 用户钉的没有) —— 修改时间/大小/属性 依赖索引可选
 *   字段, 字段没开时那几条不推 (推了点也点不成, 比看不见更烦), 详情页说清去哪开。
 *   用户自己钉的那条不过这道闸: 那是他的条目, 不该在这里替他藏掉。
 *
 * 选中态: 每次刷新按档各问一次 hosted.toggle(op=4 只查不动链), 值集里有这一条就高亮;
 *   走②的那几条改问整条链里有没有这一颗 (hosted.chain)。
 * 线程: 全程 UI 线程 (op=4 是读链, 毫秒级)。
 */
#include "../公共/xjs_plugin_portable.h"
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <cstring>

#include "../../核心/xjs_plugin_sdk.h"
#include "xunjieso.h"   /* xjs_db_IsFieldEnabled: 与宿主同一份字段闸门 */
#include "../公共/picojson.h"   /* 解析胶囊右键的这颗描述 + 自己那份清单 */

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "xunjieso.lib")

/* ==================== 基础工具 ==================== */

static XjsPluginCtx*  g_ctx  = NULL;
static const XjsPluginHost* g_host = NULL;
static XjsApiSidebarSet   g_sideSet = NULL;
static XjsApiHostedToggle g_toggle  = NULL;
static XjsApiHostedChain  g_chain   = NULL;
static XjsApiUiInput      g_input   = NULL;   /* 重命名用宿主的输入框 (同步拿结果) */
static XjsApiPluginsState g_pstate  = NULL;   /* 拒绝提示要看"对面那个插件装着没" (缺 = 旧宿主, 不指路) */

static std::string QfUtf8(const std::wstring& w) {
    std::string s;
    if (w.empty()) return s;
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if (n > 0) { s.resize((size_t)n); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL); }
    return s;
}

static std::wstring QfUtf16(const char* s) {
    std::wstring w;
    if (!s || !*s) return w;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n > 1) { w.resize((size_t)n - 1); MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n); }
    return w;
}

static std::string QfJsonEsc(const std::string& utf8) {
    static const char* const HEX = "0123456789abcdef";
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); i++) {
        unsigned char c = (unsigned char)utf8[i];
        if (c == '"') { out += "\\\""; continue; }
        if (c == '\\') { out += "\\\\"; continue; }
        if (c < 0x20) { out += "\\u00"; out += HEX[(c >> 4) & 0xF]; out += HEX[c & 0xF]; continue; }
        out += (char)c;
    }
    return out;
}

static std::wstring QfStr(const picojson::object& o, const char* key) {
    auto it = o.find(key);
    if (it == o.end() || !it->second.is<std::string>()) return std::wstring();
    return QfUtf16(it->second.get<std::string>().c_str());
}

/* 只掐首尾空白 (重命名后的名字): 中间的空格是名字的一部分 */
static std::wstring QfTrim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == 0x3000)) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == 0x3000)) b--;
    return s.substr(a, b - a);
}

/* 去掉首尾空白与折叠连续空格 (拼链文本用; 链文本是宿主按颗 join 出来的, 只可能有多余空格) */
static std::wstring QfSqueeze(const std::wstring& s) {
    std::wstring o;
    bool sp = false;
    for (wchar_t c : s) {
        if (c == L' ' || c == L'\t') { sp = true; continue; }
        if (sp && !o.empty()) o += L' ';
        sp = false;
        o += c;
    }
    return o;
}

/* 链文本里有没有整颗的这一颗 (两侧必须是空格或串端): 走"挂回链尾"那条路的条目靠它判重与画选中态
   —— 那些档 (@一句话/@SQL/@排序/模式胶囊) 问 hosted.toggle(op=4) 问不出东西。
   两边都出自宿主的同一份"人话形"生成, 所以按字面比, 不必再折大小写 */
static bool QfChainHas(const std::wstring& chain, const std::wstring& piece) {
    if (piece.empty() || chain.empty()) return false;
    size_t at = 0;
    while ((at = chain.find(piece, at)) != std::wstring::npos) {
        const size_t end = at + piece.size();
        const bool left = at == 0 || chain[at - 1] == L' ';
        const bool right = end >= chain.size() || chain[end] == L' ';
        if (left && right) return true;
        at = end;
    }
    return false;
}

/* ==================== 一条快捷条件 (预置与钉进来的同一个形状, 没有第二类条目) ==================== */

struct QfCond {
    long long uid = 0;       /* 稳定 id: 命令与右键菜单按它寻址 (增删/换序后旧菜单不会指到别一项) */
    std::wstring dim;        /* 档首别名 = hosted.toggle 的 dim 参数 (模式胶囊 = 空串) */
    std::wstring value;      /* 值原样 (多值是 `|` 连写) */
    std::wstring text;       /* 这颗的人话形 `@档:值` = toggle 并进不了时挂回链尾的写法 */
    std::wstring title;      /* 侧栏显示名 (用户可改, 只改这一行, 不改它搜什么) */
    std::wstring field;      /* 依赖的索引字段 (空 = 无闸门; 只有预置那几条带, 用户钉的不带) */
    std::wstring icon;       /* 字形 */
    std::wstring color;      /* #RRGGBB */
};

static std::vector<QfCond> g_conds;
static long long g_nextUid = 1;
static const int QF_MAX = 60;                    /* 宿主侧栏单组上限 64 */
static const int QF_TITLE_MAX = 40;              /* 名字是给人认的, 不是第二条查询 */
static const wchar_t* const QF_STORE_KEY = L"快捷条件";

/* BuildMenu("tag") 那一刻记下这颗胶囊, OnCommand("qf:add") 拿它落地 —— 同时只开一个菜单,
   且这两步恒在 UI 线程上前后相接 (宿主同步询问 → 就地弹 → 点击回 OnCommand) */
static QfCond g_pending;
static bool   g_pendingOk = false;

/* 首次运行铺的十三条: 值 = 宿主规范字面量 (与手打 @修改时间:今天 / @大小:<100MB 产出完全一样的东西) */
struct QfSeed { const wchar_t* dim; const wchar_t* field; const wchar_t* value;
                const wchar_t* title; const wchar_t* icon; const wchar_t* color; };
static const QfSeed QF_SEEDS[] = {
    { L"修改时间", L"修改时间", L"今天",     L"今天改过",     L"🕐", L"#42a5f5" },
    { L"修改时间", L"修改时间", L"昨天",     L"昨天改过",     L"🕐", L"#42a5f5" },
    { L"修改时间", L"修改时间", L"最近7天",  L"最近7天",      L"🕐", L"#42a5f5" },
    { L"修改时间", L"修改时间", L"本月",     L"本月改过",     L"🕐", L"#42a5f5" },
    { L"大小",     L"文件大小", L"空文件",   L"空文件",       L"📦", L"#e8a33d" },
    { L"大小",     L"文件大小", L"<10MB",    L"小于 10MB",    L"📦", L"#e8a33d" },
    { L"大小",     L"文件大小", L"<100MB",   L"小于 100MB",   L"📦", L"#e8a33d" },
    { L"大小",     L"文件大小", L">100MB",   L"大于 100MB",   L"📦", L"#e8a33d" },
    { L"大小",     L"文件大小", L">1GB",     L"大于 1GB",     L"📦", L"#e8a33d" },
    { L"属性",     L"文件属性", L"隐藏",     L"隐藏项",       L"👁", L"#a855f7" },
    { L"属性",     L"文件属性", L"只读",     L"只读项",       L"🔒", L"#a855f7" },
    { L"扩展名",   NULL,        L"图片",     L"图片",         L"🖼", L"#9acd32" },
    { L"扩展名",   NULL,        L"视频",     L"视频",         L"🎬", L"#e5484d" },
};
static const int QF_SEED_N = (int)(sizeof(QF_SEEDS) / sizeof(QF_SEEDS[0]));
/* 1.3.0 及以前铺的旧九条: 只用于升级时认出"用户没动过的旧默认清单"，原样换一次新预置 */
static const QfSeed QF_SEEDS_V1[] = {
    { L"修改时间", L"修改时间", L"今天",     L"今天改过",   L"🕐", L"#42a5f5" },
    { L"修改时间", L"修改时间", L"最近7天",  L"最近7天",    L"🕐", L"#42a5f5" },
    { L"修改时间", L"修改时间", L"本月",     L"本月改过",   L"🕐", L"#42a5f5" },
    { L"大小",     L"文件大小", L">100MB",   L"大于 100MB", L"📦", L"#e8a33d" },
    { L"大小",     L"文件大小", L">1GB",     L"大于 1GB",   L"📦", L"#e8a33d" },
    { L"属性",     L"文件属性", L"隐藏",     L"隐藏项",     L"👁", L"#a855f7" },
    { L"属性",     L"文件属性", L"只读",     L"只读项",     L"🔒", L"#a855f7" },
    { L"扩展名",   NULL,        L"图片",     L"图片",       L"🖼", L"#9acd32" },
    { L"扩展名",   NULL,        L"视频",     L"视频",       L"🎬", L"#e5484d" },
};
static const int QF_SEED_V1_N = (int)(sizeof(QF_SEEDS_V1) / sizeof(QF_SEEDS_V1[0]));

static int QfIndexOfUid(long long uid) {
    for (int i = 0; i < (int)g_conds.size(); i++) if (g_conds[i].uid == uid) return i;
    return -1;
}
/* 判重: 人话形相同 = 同一条; 档与值也都相同也算 (同一颗但当初钉过匹配方式 → 文本差一节方括号,
   而宿主往一颗里并值时仍按 (档,值) 认它)。模式胶囊没有档与值 → 只有第一条判据成立, 各条互不吞 */
static int QfIndexOfChip(const QfCond& c) {
    for (int i = 0; i < (int)g_conds.size(); i++) {
        const QfCond& u = g_conds[i];
        if (!c.text.empty() && !_wcsicmp(u.text.c_str(), c.text.c_str())) return i;
        if (!c.dim.empty() && !c.value.empty() &&
            !_wcsicmp(u.dim.c_str(), c.dim.c_str()) && !_wcsicmp(u.value.c_str(), c.value.c_str())) return i;
    }
    return -1;
}

/* 字段开了没 (与宿主 XjsDimAvailable 同一判据: xjs_db_IsFieldEnabled(字段名)) */
static bool QfFieldOk(const std::wstring& field) {
    if (field.empty()) return true;
    xjs_engine* eng = xjs_GetDefaultEngine();
    if (!eng) return true;                       /* 引擎还没就绪: 先按开着推, 下次刷新会纠正 */
    return xjs_db_IsFieldEnabled(eng, QfUtf8(field).c_str()) != FALSE;
}

/* 这一档此刻的值集 (hosted.toggle op=4); 拿不到 = 空。
   一次推送里同一档只问一次 (map 存值, 节点地址稳定, 可以放心把引用带出去) */
static const std::vector<std::wstring>& QfDimValues(
        XjsWindowToken window, const std::wstring& dim,
        std::map<std::wstring, std::vector<std::wstring>>* cache) {
    auto it = cache->find(dim);
    if (it != cache->end()) return it->second;
    std::vector<std::wstring> vals;
    if (g_toggle && !dim.empty()) {
        char buf[4096];
        const int n = g_toggle(g_ctx, window, QfUtf8(dim).c_str(), NULL, 4, buf, (int)sizeof(buf));
        if (n > 0) {
            /* 回包 = JSON 字符串数组: 只做"取出每个双引号里的整串"这一层 (值里无引号/反斜杠, 见插件口径) */
            const std::string j(buf, (size_t)n);
            size_t i = 0;
            while ((i = j.find('"', i)) != std::string::npos) {
                const size_t e = j.find('"', i + 1);
                if (e == std::string::npos) break;
                vals.push_back(QfUtf16(j.substr(i + 1, e - i - 1).c_str()));
                i = e + 1;
            }
        }
    }
    return cache->insert(std::make_pair(dim, std::move(vals))).first->second;
}

static bool QfValueOn(const std::vector<std::wstring>& vals, const std::wstring& v) {
    for (const auto& e : vals) if (!_wcsicmp(e.c_str(), v.c_str())) return true;
    return false;
}

/* ==================== 持久化 (宿主 StorageGet/StorageSet; 一份 JSON 数组) ==================== */

static bool QfStorageRead(std::string* out) {
    if (!g_host || !g_host->StorageGet) return false;
    const std::string k = QfUtf8(QF_STORE_KEY);
    int n = g_host->StorageGet(g_ctx, k.c_str(), NULL, 0);
    if (n <= 0) return false;                       /* ERR_NOTFOUND = 首次运行 */
    out->assign((size_t)n, '\0');
    const int w = g_host->StorageGet(g_ctx, k.c_str(), &(*out)[0], n);
    if (w < 0) { out->clear(); return false; }
    out->resize((size_t)w);
    return true;
}

static void QfStorageWrite(const std::string& data) {
    if (!g_host || !g_host->StorageSet) return;
    const std::string k = QfUtf8(QF_STORE_KEY);
    g_host->StorageSet(g_ctx, k.c_str(), data.data(), (int)data.size());
}

static void QfSave() {
    std::string j = "{\"条目\":[";
    for (size_t i = 0; i < g_conds.size(); i++) {
        const QfCond& u = g_conds[i];
        if (i) j += ",";
        j += "{\"ID\":" + std::to_string(u.uid);
        j += ",\"档\":\"" + QfJsonEsc(QfUtf8(u.dim)) + "\"";
        j += ",\"值\":\"" + QfJsonEsc(QfUtf8(u.value)) + "\"";
        j += ",\"文本\":\"" + QfJsonEsc(QfUtf8(u.text)) + "\"";
        j += ",\"标题\":\"" + QfJsonEsc(QfUtf8(u.title)) + "\"";
        j += ",\"字段\":\"" + QfJsonEsc(QfUtf8(u.field)) + "\"";
        j += ",\"图标\":\"" + QfJsonEsc(QfUtf8(u.icon)) + "\"";
        j += ",\"图标色\":\"" + QfJsonEsc(QfUtf8(u.color)) + "\"}";
    }
    j += "]}";
    QfStorageWrite(j);
}

static void QfSeedDefaults() {
    for (int i = 0; i < QF_SEED_N; i++) {
        const QfSeed& s = QF_SEEDS[i];
        QfCond u;
        u.uid = g_nextUid++;
        u.dim = s.dim;
        u.field = s.field ? s.field : L"";
        u.value = s.value;
        u.text = L"@" + u.dim + L":" + u.value;
        u.title = s.title;
        u.icon = s.icon;
        u.color = s.color;
        g_conds.push_back(u);
    }
}

/* 读一条进 out (不动 g_conds): 假 = 这条读不出东西。坏 id 由调用方补发 (只增不复用) */
static bool QfReadOne(const picojson::object& o, QfCond* u) {
    u->dim = QfStr(o, "档");
    u->value = QfStr(o, "值");
    u->text = QfStr(o, "文本");
    u->title = QfStr(o, "标题");
    u->field = QfStr(o, "字段");
    u->icon = QfStr(o, "图标");
    u->color = QfStr(o, "图标色");
    if (u->text.empty() && !u->dim.empty() && !u->value.empty())
        u->text = L"@" + u->dim + L":" + u->value;   /* 早期存储没记 文本: 档+值 拼得出同一个形状 */
    if (u->text.empty()) return false;
    if (u->title.empty()) u->title = u->value.empty() ? u->text : u->value;
    if (u->icon.empty()) u->icon = L"📌";
    if (u->color.empty()) u->color = L"#5aa2ff";
    auto idit = o.find("ID");
    if (idit != o.end() && idit->second.is<double>()) u->uid = (long long)idit->second.get<double>();
    return true;
}

/* 坏 id 补发 (只增不复用) */
static void QfFixUid(QfCond* u) {
    if (u->uid <= 0 || QfIndexOfUid(u->uid) >= 0) u->uid = g_nextUid++;
    else if (u->uid >= g_nextUid) g_nextUid = u->uid + 1;
}

/* 存的正好是 1.3.0 的九条默认清单且一条没改过 = 升级时换成新预置；改过/删过/加过的都不动 */
static bool QfIsUntouchedV1() {
    if ((int)g_conds.size() != QF_SEED_V1_N) return false;
    for (int i = 0; i < QF_SEED_V1_N; i++) {
        const QfSeed& s = QF_SEEDS_V1[i];
        const QfCond& u = g_conds[(size_t)i];
        if (u.dim != s.dim || u.value != s.value || u.title != s.title ||
            u.field != (s.field ? s.field : L""))
            return false;
    }
    return true;
}

/* 存储形状 = {"条目":[..]}。首次运行 (还没有这一键) = 铺预置并落盘; 存着空清单 = 他全删了,
   照旧留空 (默认值只在"从没有过"时给, 不许把用户的选择覆盖回去)。坏档 = 保持空, 不替他猜也不动文件。
   **顶层是裸数组 = 1.1 及以前的旧档**: 那时预置不在存储里 (它们不可改), 数组里只有他钉的几条
   → 整份按旧形状迁移: 先铺预置再接上他钉的 (判重吞掉重复), 迁移后第一次保存就换成新形状。
   不这么分 = 旧档里的空数组会被当成"他把预置都删了", 升级后侧栏整组消失 */
static void QfLoad() {
    g_conds.clear();
    g_nextUid = 1;
    std::string stored;
    if (!QfStorageRead(&stored)) {
        QfSeedDefaults();
        QfSave();
        return;
    }
    picojson::value v;
    if (!picojson::parse(v, stored).empty()) return;
    const picojson::array* arr = NULL;
    bool legacy = false;
    if (v.is<picojson::array>()) { arr = &v.get<picojson::array>(); legacy = true; }
    else if (v.is<picojson::object>()) {
        const picojson::object& o = v.get<picojson::object>();
        auto it = o.find("条目");
        if (it != o.end() && it->second.is<picojson::array>()) arr = &it->second.get<picojson::array>();
    }
    if (!arr) return;
    if (legacy) { QfSeedDefaults(); }
    for (auto& e : *arr) {
        if (!e.is<picojson::object>() || (int)g_conds.size() >= QF_MAX) continue;
        QfCond u;
        if (!QfReadOne(e.get<picojson::object>(), &u)) continue;
        if (legacy && QfIndexOfChip(u) >= 0) continue;   /* 他钉的正好与某条预置同一条 = 留预置那条 */
        QfFixUid(&u);
        g_conds.push_back(u);
    }
    if (legacy || QfIsUntouchedV1()) {
        if (!legacy) { g_conds.clear(); g_nextUid = 1; }
        if (!legacy) QfSeedDefaults();
        QfSave();
    }
}

/* ==================== 侧栏推送 ==================== */

/* 读整条胶囊链的人话形 —— 必须"先问长度、再按长度读"两步 (口径同 saved_searches.cpp:204):
   宿主 PluginBufOut 装不下时**截断并照样返回正数**, 单步定长读在长链上 (一句 `@一句话:`/`@SQL:`
   就超 4K) 拿到的是残缺 JSON → 解析失败 → 被当成"链上什么都没有" → 挂回链尾时整条链被这一颗
   替换掉, 用户写的条件与框内尾词全没了 (2026-10-29 实锤: 毁数据级)。
   返回假 = 读不到/解析不了, **调用方一律别动搜索框** (与"链确实是空的"分清) */
static bool QfChainText(XjsWindowToken window, std::wstring* out) {
    *out = std::wstring();
    if (!g_chain) return false;
    const int need = g_chain(g_ctx, window, NULL, 0);
    if (need < 0) return false;
    if (need == 0) return true;                       /* 链确实是空的 */
    std::string j((size_t)need + 1, '\0');            /* +1 给 NUL: 让宿主有空位补终止符 */
    const int n = g_chain(g_ctx, window, &j[0], (int)j.size());
    if (n < 0 || n >= (int)j.size()) return false;    /* 两次调用之间链变长了 = 长度不可信, 别猜 */
    picojson::value v;
    if (!picojson::parse(v, std::string(j.c_str(), (size_t)n)).empty() || !v.is<picojson::object>())
        return false;
    *out = QfStr(v.get<picojson::object>(), "文本");
    return true;
}

static void QfPush(XjsWindowToken window) {
    if (!g_sideSet) return;
    std::map<std::wstring, std::vector<std::wstring>> vals;   /* 档 → 链上此刻的值集 (每档只问一次) */
    /* 整条链的人话形只读一次: 走"挂回链尾"那条路的那几条靠它在链上画选中态。
       这里读不到只是"选中态画不上", 不改任何用户数据 → 忽略返回值 */
    std::wstring chain;
    QfChainText(window, &chain);
    std::string j = "[{\"标识\":\"quick\",\"分组\":\"快捷条件\",\"项\":[";
    bool first = true;
    for (const QfCond& u : g_conds) {
        if (!QfFieldOk(u.field)) continue;   /* 它依赖的字段没开 = 这条不推 (点了也建不出胶囊) */
        const bool sel = QfValueOn(QfDimValues(window, u.dim, &vals), u.value) ||
                         QfChainHas(chain, u.text);
        if (!first) j += ",";
        first = false;
        j += "{\"标识\":\"qf:go:" + std::to_string(u.uid) + "\"";
        j += ",\"标题\":\"" + QfJsonEsc(QfUtf8(u.title)) + "\"";
        j += ",\"图标\":\"" + QfJsonEsc(QfUtf8(u.icon)) + "\"";
        j += ",\"图标色\":\"" + QfJsonEsc(QfUtf8(u.color)) + "\"";
        if (sel) j += ",\"选中\":true";
        j += "}";
    }
    if (first) return;                       /* 一条都没有 = 整组不推 (侧栏不留空壳) */
    j += "]}]";
    g_sideSet(g_ctx, j.c_str());
}

static void QfToast(XjsWindowToken window, const std::wstring& text, int type) {
    if (g_host && g_host->Toast) g_host->Toast(g_ctx, window, QfUtf8(text).c_str(), type);
}

/* 那个插件真的装着且启用吗? —— "文件请拖到「常用位置」"这种话只有在对面真在的时候才说得出口
   (2026-10-28 用户口径: 插件没装就不该这样提示, 指一个不存在的地方比不指更糟)。查不到 = 当没有 */
static bool QfPeerLive(const wchar_t* id) {
    if (!g_pstate || !g_ctx) return false;
    const std::string k = QfUtf8(id);
    char buf[512];
    const int n = g_pstate(g_ctx, k.c_str(), buf, (int)sizeof(buf));
    if (n <= 0) return false;
    picojson::value v;
    const int keep = n < (int)sizeof(buf) - 1 ? n : (int)sizeof(buf) - 1;
    if (!picojson::parse(v, std::string(buf, (size_t)keep)).empty()
        || !v.is<picojson::object>()) return false;
    const picojson::object& o = v.get<picojson::object>();
    auto has = o.find("存在"), en = o.find("启用");
    return has != o.end() && has->second.is<bool>() && has->second.get<bool>()
        && en != o.end() && en->second.is<bool>() && en->second.get<bool>();
}

/* ==================== 用一条 / 钉一条 / 改名 / 换序 / 移除 ==================== */

/* 点一条: 先试并进那一档 (一颗内 `|` = 或), 宿主说这个值在这一档不成条件 = 把这颗挂到链尾 */
static void QfApply(const QfCond& u, XjsWindowToken window) {
    char buf[4096];
    if (g_toggle) {
        const int n = g_toggle(g_ctx, window, QfUtf8(u.dim).c_str(), QfUtf8(u.value).c_str(),
                               0, buf, (int)sizeof(buf));
        if (n >= 0) { QfPush(window); return; }
    }
    if (u.text.empty() || !g_chain || !g_host || !g_host->SearchSetText) {
        /* 负值 = 这一档读不懂这个值 (索引字段没开 / 值已失效); 没有链文本可挂 = 只能说出来 */
        QfToast(window, L"这一条现在不能用 (索引字段没开或值已失效)", XJS_PLUGIN_TOAST_WARN);
        return;
    }
    std::wstring chain;
    /* "读不到链" 与 "链确实是空的" 是两件事, 必须分清: 下面那句 SearchSetText 是**整框替换**,
       把读失败当成"什么都没有"就会抹掉用户已写的整条胶囊链和框内尾词 (2026-10-29 实锤毁数据)。
       两步读的口径与长度对账见 QfChainText */
    if (!QfChainText(window, &chain)) {
        QfToast(window, L"读不到当前搜索条件, 这一条先没加上", XJS_PLUGIN_TOAST_WARN);
        return;
    }
    if (QfChainHas(chain, u.text)) {   /* 已经在链上: 摘它请用胶囊上的 × (宿主没有"插件摘颗"的口子) */
        QfToast(window, L"「" + u.title + L"」已经在当前搜索里了", XJS_PLUGIN_TOAST_INFO);
        return;
    }
    const std::wstring next = chain.empty() ? u.text : chain + L" " + u.text;
    g_host->SearchSetText(g_ctx, window, QfUtf8(QfSqueeze(next)).c_str(), NULL, 1);
    QfPush(window);   /* 搜索完成事件还会再推一次 (选中态跟着链走), 这一次是让高亮当场到位 */
}

/* 一条收下 = 只动内存, 回"为什么没收"。判重复用 QfIndexOfChip (人话形相同, 或档+值都相同);
   落盘与侧栏推送交给 QfAddConds 一次做完 —— 逐条推 = 每条一次全窗重绘, 一次拖十几条会当场卡 */
enum QfReject { QF_OK = 0, QF_DUP, QF_BAD, QF_FULL };

static QfReject QfTake(QfCond u) {
    if (u.text.empty()) return QF_BAD;                    /* 拿不回搜索框的一条 = 不收 (不摆半条进侧栏) */
    if (QfIndexOfChip(u) >= 0) return QF_DUP;
    if ((int)g_conds.size() >= QF_MAX) return QF_FULL;
    if (u.title.empty()) u.title = u.text;
    if (u.title.size() > (size_t)QF_TITLE_MAX) u.title.resize(QF_TITLE_MAX);   /* 名字是给人认的, 不是第二条查询 */
    u.uid = g_nextUid++;
    u.icon = L"📌";
    u.color = L"#5aa2ff";
    g_conds.push_back(u);
    return QF_OK;
}

/* 一批条件钉进来: 整批一次落盘 + 一次推送 + 一条汇总 Toast (多个 toast 会互相顶掉)。
   批内重复不用调用方先去重 —— 前一条已入表, 后一条自然撞上 QF_DUP */
static void QfAddConds(const std::vector<QfCond>& list, XjsWindowToken window) {
    int added = 0, dup = 0, bad = 0;
    bool full = false;
    std::wstring lastName;
    for (const auto& u : list) {
        const QfReject r = QfTake(u);
        if (r == QF_OK) { added++; lastName = g_conds.back().title; continue; }
        if (r == QF_DUP) dup++;
        else if (r == QF_BAD) bad++;
        else { full = true; break; }
    }
    if (added) {
        QfSave();
        QfPush(window);
    }
    std::vector<std::wstring> parts;
    if (added == 1) parts.push_back(L"已添加到快捷条件「" + lastName + L"」");
    else if (added > 1) parts.push_back(L"已添加 " + std::to_wstring(added) + L" 条快捷条件");
    if (dup) parts.push_back(std::to_wstring(dup) + L" 条已经在快捷条件里");
    if (bad) parts.push_back(std::to_wstring(bad) + L" 条读不懂 (拿不回搜索框)");
    if (full) parts.push_back(L"最多 " + std::to_wstring(QF_MAX) + L" 条, 先移除几条再加");
    if (parts.empty()) parts.push_back(L"没有可添加的项");
    std::wstring msg;
    for (size_t i = 0; i < parts.size(); i++) { if (i) msg += L"，"; msg += parts[i]; }
    QfToast(window, msg, added ? XJS_PLUGIN_TOAST_SUCCESS : XJS_PLUGIN_TOAST_INFO);
}

/* 右键胶囊钉进来一条 (📌 = 一眼看出这条是他自己钉的, 不是预置那几条) */
static void QfAddPinned(XjsWindowToken window) {
    if (!g_pendingOk) return;                 /* 菜单被关掉后残留的待定: 不落地 */
    QfCond u = g_pending;
    g_pendingOk = false;
    std::vector<QfCond> one;
    one.push_back(u);
    QfAddConds(one, window);
}

/* 重命名 = 只改侧栏这一行的显示名, 不改它搜什么 (要换条件 = 移除后再钉一条) */
static void QfRename(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_conds.size()) return;
    if (!g_input) { QfToast(window, L"这版程序没有输入对话框, 改不了名", XJS_PLUGIN_TOAST_WARN); return; }
    const long long uid = g_conds[idx].uid;   /* 同步输入框期间消息泵在跑, 列表可能被增删/换序:
                                                  返回后按 uid 重新定位 (口径同命令寻址, 下标会指到别一项) */
    char buf[1024];
    const std::string cur = QfUtf8(g_conds[idx].title);
    const int r = g_input(g_ctx, window, "重命名快捷条件",
                          "只改侧栏里显示的名字, 不改它搜的内容。",
                          cur.c_str(), NULL, buf, (int)sizeof(buf));
    if (r == XJS_PLUGIN_ERR_OVERFLOW) { QfToast(window, L"这个名字太长了", XJS_PLUGIN_TOAST_WARN); return; }
    if (r < 0) { QfToast(window, L"没改成: 输入框没弹起来", XJS_PLUGIN_TOAST_WARN); return; }
    if (r == 0) return;                                     /* 取消/Esc/点窗外 = 一个字都不动 */
    idx = QfIndexOfUid(uid);
    if (idx < 0) { QfToast(window, L"这项在改名期间被删掉了", XJS_PLUGIN_TOAST_WARN); return; }
    std::wstring t = QfTrim(QfUtf16(buf));
    if (t.empty()) { QfToast(window, L"名字空着就没法改了", XJS_PLUGIN_TOAST_WARN); return; }
    if ((int)t.size() > QF_TITLE_MAX) t.resize(QF_TITLE_MAX);
    if (t == g_conds[idx].title) return;                    /* 没改 = 不落盘不闪一下 */
    g_conds[idx].title = t;
    QfSave();
    QfPush(window);
}

/* 上一个/下一个**看得见**的条目 (字段没开的条目不推 = 侧栏里没有这一行, 与它换序 = 点了没反应) */
static int QfNeighbor(int idx, int dir) {
    for (int i = idx + dir; i >= 0 && i < (int)g_conds.size(); i += dir)
        if (QfFieldOk(g_conds[i].field)) return i;
    return -1;
}

static void QfMove(int idx, int dir, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_conds.size()) return;
    const int to = QfNeighbor(idx, dir);
    if (to < 0) return;
    std::swap(g_conds[idx], g_conds[to]);
    QfSave();
    QfPush(window);
}

static void QfRemove(int idx, XjsWindowToken window) {
    if (idx < 0 || idx >= (int)g_conds.size()) return;
    const std::wstring title = g_conds[idx].title;
    g_conds.erase(g_conds.begin() + idx);
    QfSave();
    QfPush(window);
    QfToast(window, L"已移除「" + title + L"」", XJS_PLUGIN_TOAST_INFO);
}

/* ==================== 命令解析小工具 ==================== */

/* "qf:<动词>:<稳定 id>" → 动词与 id; 不认识 = 假 (id 用 uid 不用下标: 菜单弹出后条目被增删,
   下标会指到别一项, uid 只增不复用) */
static bool QfParseCommand(const char* cmd, const char* verb, long long* out) {
    if (!cmd) return false;
    const std::string pre = std::string("qf:") + verb + ":";
    if (strncmp(cmd, pre.c_str(), pre.size()) != 0) return false;
    const char* n = cmd + pre.size();
    if (!*n) return false;
    long long v = 0;
    for (const char* p = n; *p; p++) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (*p - '0');
        if (v > 1000000000LL) return false;
    }
    *out = v;
    return true;
}

/* ==================== 导出面 ==================== */

static const XjsPluginInfo s_info = {
    XJS_PLUGIN_ABI_VERSION, sizeof(XjsPluginInfo), "quick-filters", "1.2.0"
};

extern "C" __declspec(dllexport) const XjsPluginInfo* XJS_PLUGIN_CALL XjsPlugin_GetInfo(void) {
    return &s_info;
}

extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_Init(XjsPluginCtx* ctx, const XjsPluginHost* host) {
    if (!ctx || !host) return XJS_PLUGIN_ERR_ARG;
    g_ctx = ctx;
    g_host = host;
    if (host->size < offsetof(XjsPluginHost, QueryApi) + sizeof(void*)) return XJS_PLUGIN_ERR_FAIL;
    g_sideSet = (XjsApiSidebarSet)host->QueryApi(ctx, XJS_API_SIDEBAR_SET);
    if (!g_sideSet) return XJS_PLUGIN_ERR_FAIL;
    g_toggle = (XjsApiHostedToggle)host->QueryApi(ctx, XJS_API_HOSTED_TOGGLE);
    if (!g_toggle) return XJS_PLUGIN_ERR_FAIL;       /* 没有 hosted.toggle = 点了也没法加条件 */
    g_chain = (XjsApiHostedChain)host->QueryApi(ctx, XJS_API_HOSTED_CHAIN);   /* 可缺: 老宿主挂不回链尾 */
    g_input = (XjsApiUiInput)host->QueryApi(ctx, XJS_API_UI_INPUT);           /* 可缺: 老宿主改不了名 */
    g_pstate = (XjsApiPluginsState)host->QueryApi(ctx, XJS_API_PLUGINS_STATE); /* 可缺: 拒绝提示就不指路 */

    QfLoad();

    /* 搜索完成也刷一次: 用户可能在框里手改了胶囊, 选中态要跟上 (事件是纯信号, 同线程) */
    host->Subscribe(g_ctx, XJS_PLUGIN_EVT_SEARCH_COMPLETE);
    QfPush(0);   /* 0 = 主窗 (初始化时还没有窗口令牌可用) */
    return XJS_PLUGIN_OK;
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_Shutdown(XjsPluginCtx* ctx) {
    (void)ctx;
    g_sideSet = NULL;
    g_toggle  = NULL;
    g_chain   = NULL;
    g_input   = NULL;
    g_pstate  = NULL;
    g_host    = NULL;
    g_ctx     = NULL;
    g_conds.clear();
    g_pending = QfCond();
    g_pendingOk = false;
}

/* 宿主给的胶囊描述 (BuildMenu kind="tag" 的 inputUtf8 与拖放 payload 的 "标签" **同一个形状**)
   → 一条快捷条件。回假 = 连人话形都没有, 这颗拿不回搜索框, 不收 */
static bool QfCondFromTag(const picojson::object& o, QfCond* out) {
    out->dim = QfStr(o, "档");
    out->value = QfStr(o, "值");
    out->text = QfStr(o, "文本");
    out->title = out->value.empty() ? out->text : out->value;
    out->field.clear();
    return !out->text.empty();
}

/* 两处右键菜单:
   kind="tag"     inputUtf8 = 被右键那颗胶囊的 JSON 描述 → "添加到快捷条件" (同时把这颗记下待落地)
   kind="sidebar" inputUtf8 = 被右键的侧栏项 标识 ("qf:go:<uid>") → 重命名 / 上移 / 下移 / 移除
   fileCtx / searchBox 回 0 项 = 那两处本插件没有项可给 */
extern "C" __declspec(dllexport) int XJS_PLUGIN_CALL XjsPlugin_BuildMenu(XjsPluginCtx*, const char* kindUtf8,
                                                                        XjsWindowToken, const int*, int,
                                                                        const char* inputUtf8,
                                                                        char* buf, int cap) {
    std::string j;
    if (kindUtf8 && strcmp(kindUtf8, "tag") == 0 && inputUtf8) {
        picojson::value v;
        if (!picojson::parse(v, std::string(inputUtf8)).empty() || !v.is<picojson::object>()) return 0;
        QfCond u;
        if (!QfCondFromTag(v.get<picojson::object>(), &u)) return 0;
        g_pending = u;
        g_pendingOk = true;
        j = "[{\"标识\":\"qf:add\",\"文字\":\"添加到快捷条件\",\"顺序\":0}]";
    } else if (kindUtf8 && strcmp(kindUtf8, "sidebar") == 0 && inputUtf8) {
        long long uid = 0;
        if (!QfParseCommand(inputUtf8, "go", &uid)) return 0;
        const int idx = QfIndexOfUid(uid);
        if (idx < 0) return 0;                      /* 右键后这条已被移除 = 不弹 */
        const std::string id = std::to_string(uid);
        j = "[{\"标识\":\"qf:ren:" + id + "\",\"文字\":\"重命名…\",\"顺序\":10}";
        /* 上移/下移只在"那一边还有看得见的条目"时出现 (与看不见的那条换序 = 点了没反应) */
        if (QfNeighbor(idx, -1) >= 0) j += ",{\"标识\":\"qf:up:" + id + "\",\"文字\":\"上移\",\"顺序\":20}";
        if (QfNeighbor(idx, 1) >= 0)  j += ",{\"标识\":\"qf:down:" + id + "\",\"文字\":\"下移\",\"顺序\":30}";
        j += ",{\"标识\":\"qf:del:" + id + "\",\"文字\":\"从快捷条件移除\",\"顺序\":40}]";
    } else {
        return 0;
    }
    if (!buf || cap <= 0) return (int)j.size();
    if ((int)j.size() + 1 > cap) return XJS_PLUGIN_ERR_OVERFLOW;
    memcpy(buf, j.data(), j.size());
    buf[j.size()] = 0;
    return (int)j.size();
}

/* 命令: qf:go:<uid> 用这一条 / qf:ren: 改名 / qf:up: qf:down: 换序 / qf:del: 移除 / qf:add 钉进来 */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnCommand(XjsPluginCtx*, const char* cmdIdUtf8,
                                                                          XjsWindowToken window,
                                                                          const int* fileIds, int count, int kind) {
    (void)fileIds; (void)count; (void)kind;
    if (!cmdIdUtf8) return;
    if (strcmp(cmdIdUtf8, "qf:add") == 0) { QfAddPinned(window); return; }
    long long uid = 0;
    if (QfParseCommand(cmdIdUtf8, "go", &uid))   { const int i = QfIndexOfUid(uid); if (i >= 0) QfApply(g_conds[i], window); return; }
    if (QfParseCommand(cmdIdUtf8, "ren", &uid))  { QfRename(QfIndexOfUid(uid), window); return; }
    if (QfParseCommand(cmdIdUtf8, "up", &uid))   { QfMove(QfIndexOfUid(uid), -1, window); return; }
    if (QfParseCommand(cmdIdUtf8, "down", &uid)) { QfMove(QfIndexOfUid(uid), 1, window); return; }
    if (QfParseCommand(cmdIdUtf8, "del", &uid))  { QfRemove(QfIndexOfUid(uid), window); return; }
}

/* ==================== 拖放收下 (2026-10-28) ====================
 * 宿主 payload = {"文件":[…],"文本":"…","标签":{…}} (三键恒在, 形状见 SDK 的 OnDrop 注释):
 *   "标签" 非空 = 这段文字长得像一颗胶囊 (从本程序搜索框拖出去的胶囊, 或外部拖进来的 `@档:值`) ——
 *     宿主已用打字时同一份切段判据认好, 本插件按那颗收, 与右键"添加到快捷条件"同一条路;
 *   只有 "文本" = 一段普通文字 → 收成一条"挂链尾"的关键词条件 (dim/value 留空: 点它时 toggle 并进不了,
 *     自动走 QfApply 那条把 text 拼回链尾的路 = 与手打这个词进搜索框同一落点; 选中态走链文本那条判据);
 *   "文件" 不收 —— 快捷条件收的是"条件"不是"东西"。拒绝必须说出来并指个去处, 不静默吞。 */
extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnDrop(XjsPluginCtx*, const char* kindUtf8,
                                                                      XjsWindowToken window,
                                                                      const char* targetUtf8,
                                                                      const char* payloadJsonUtf8) {
    (void)targetUtf8;   /* 压在项上还是压在分组标题上都进同一张清单 —— 本插件只有一组 */
    if (!kindUtf8 || strcmp(kindUtf8, "sidebar") != 0 || !payloadJsonUtf8) return;
    picojson::value v;
    if (!picojson::parse(v, std::string(payloadJsonUtf8)).empty() || !v.is<picojson::object>()) return;
    const picojson::object& o = v.get<picojson::object>();
    int files = 0;
    auto fit = o.find("文件");
    if (fit != o.end() && fit->second.is<picojson::array>()) files = (int)fit->second.get<picojson::array>().size();
    QfCond u;
    bool got = false;
    auto tag = o.find("标签");
    if (tag != o.end() && tag->second.is<picojson::object>())
        got = QfCondFromTag(tag->second.get<picojson::object>(), &u);
    if (!got) {
        const std::wstring text = QfSqueeze(QfStr(o, "文本"));   /* 外部拖进来的多行文字折成一行再看 */
        if (!text.empty()) {
            u = QfCond();
            u.text = text;
            u.title = text;
            got = true;
        }
    }
    if (!got) {
        /* 指路只在对面那个插件真的装着时说得出 (没装还指过去 = 让用户去找一个不存在的地方) */
        if (files)
            QfToast(window, QfPeerLive(L"common-places")
                                ? L"快捷条件收的是条件 (文字或胶囊), 文件请拖到「常用位置」那一组"
                                : L"快捷条件收的是条件 (文字或胶囊), 不收文件",
                    XJS_PLUGIN_TOAST_INFO);
        return;
    }
    std::vector<QfCond> list;
    list.push_back(u);
    QfAddConds(list, window);
}

extern "C" __declspec(dllexport) void XJS_PLUGIN_CALL XjsPlugin_OnEvent(XjsPluginCtx*, int eventType,
                                                                        XjsWindowToken window, void*) {
    if (eventType == XJS_PLUGIN_EVT_SEARCH_COMPLETE) QfPush(window);   /* 选中态跟着那扇窗的链走 */
}
