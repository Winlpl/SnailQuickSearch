/*
 * api_mask.cpp — 隐私打码: 参数解析 / 布局快照 → 矩形 / 像素马赛克 / PNG 重编码
 * ============================================================================
 * 分工只有一句话: **宿主报几何 (window.layout), 这里挑矩形、涂像素**。
 * 几何一律现问, 不在插件里存第二份 —— 窗口一滚、列一拖、视图一换, 猜的行高列宽就作废,
 * 而"打码打歪了"是看不出来的 (遮在旁边的空白上, 文件名照样清清楚楚地漏出去)。
 *
 * 打码方式 = 马赛克 (块内平均色), 不是纯色块: 保留"几行、哪一行有内容"的结构,
 * 让外部看截图还能理解界面, 但字一个都认不出。块边长随输出宽自适应 (最小 4px),
 * 缩到 320px 宽的 GIF 里也不会糊成一片黑。
 */
#include "api_common.h"
#include "api_mask.h"
#include "xjs_png_io.h"

#ifdef _WIN32
#include <objbase.h>          /* IStream / CreateStreamOnHGlobal (gdiplus 的图像解码要用; LEAN_AND_MEAN 不自带) */
#include <gdiplus.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

const picojson::value* FindAny(const picojson::object& o, const char* cn, const char* en)
{
    auto it = o.find(cn);
    if (it != o.end() && !it->second.is<picojson::null>()) return &it->second;
    it = o.find(en);
    if (it != o.end() && !it->second.is<picojson::null>()) return &it->second;
    return nullptr;
}

std::string Lower(const std::string& s)
{
    std::string o = s;
    for (auto& c : o) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return o;
}

std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

/* 常见说法 → 列的稳定键 (列 sortField)。注意这张表只是**同义词词典**, 不是白名单:
   表里没有的名字照样当列名收下, 到 MaskBuild 拿到宿主报的真实列清单时再宽松匹配 ——
   列是用户自己在界面上配置/改名/增删的, 插件里不该有"只认这几个"的封闭清单。
   最重要的一条: 「名称」= 搜索结果里那一条的文件名 (目录就是目录名), 与「文件名」「目录名称」
   是同一列; 三种说法都得能遮, 否则 AI 说"名称"、宿主报"文件名", 一对不上就漏遮。 */
struct MaskAlias { const char* say; const char* key; };
const MaskAlias kAlias[] = {
    { "名称", "文件名" }, { "文件名", "文件名" }, { "文件名称", "文件名" }, { "文件名字", "文件名" },
    { "名字", "文件名" }, { "主文件名", "文件名" }, { "主名", "文件名" }, { "目录名", "文件名" },
    { "目录名称", "文件名" }, { "文件夹名", "文件名" }, { "文件名或目录名", "文件名" }, { "name", "文件名" },
    { "文件夹", "文件夹" }, { "路径", "文件夹" }, { "所在路径", "文件夹" }, { "目录", "文件夹" },
    { "目录路径", "文件夹" }, { "父目录", "文件夹" }, { "位置", "文件夹" }, { "所在目录", "文件夹" },
    { "folder", "文件夹" }, { "path", "文件夹" },
    { "大小", "文件大小" }, { "文件大小", "文件大小" }, { "体积", "文件大小" }, { "size", "文件大小" },
    { "评分", "文件评分" }, { "文件评分", "文件评分" }, { "分数", "文件评分" }, { "得分", "文件评分" },
    { "修改时间", "修改时间" }, { "修改日期", "修改时间" }, { "时间", "修改时间" },
    { "创建时间", "创建时间" }, { "创建日期", "创建时间" },
    { "访问时间", "访问时间" }, { "访问日期", "访问时间" },
    { "属性", "文件属性" }, { "文件属性", "文件属性" },
    { "别名", "别名" }, { "自定义名", "别名" },
    { "统计", "统计结果" }, { "统计结果", "统计结果" }, { "统计值", "统计结果" },
};

/* 名字归一: 去空白 + 小写 + 去掉结尾的"列"字 ("名称列" → "名称") */
std::string NormKey(const std::string& s)
{
    std::string t;
    for (char c : Trim(s)) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') t += c;
    t = Lower(t);
    if (t.size() >= 3 && t.compare(t.size() - 3, 3, "列") == 0) t.erase(t.size() - 3);
    return t;
}

/* 说法 → 稳定键; 词典里没有就回归一后的原文 (让它去和 字段/标题 直接比) */
std::string CanonKey(const std::string& s)
{
    const std::string n = NormKey(s);
    for (const MaskAlias& al : kAlias)
        if (NormKey(al.say) == n) return al.key;
    return n;
}

/* 这一列是不是调用方点名要遮的 —— 三级宽松匹配: 相等 → 同义词组 → 双向包含。
   宁可多遮 (看不清), 也不漏遮 (隐私已经出去了): "时间" 命中三个时间列、"大小" 命中"文件大小",
   都是可接受的多遮; 漏遮没有第二次机会。 */
bool ColumnWant(const std::string& want, const std::string& field, const std::string& title)
{
    const std::string w = NormKey(want), f = NormKey(field), t = NormKey(title);
    if (w.empty()) return false;
    if (w == f || w == t) return true;
    const std::string wc = CanonKey(w);
    if (!wc.empty() && (wc == CanonKey(f) || wc == CanonKey(t))) return true;
    auto has = [](const std::string& a, const std::string& b) {
        return !b.empty() && a.find(b) != std::string::npos;
    };
    return has(t, w) || has(w, t) || has(f, w) || has(w, f);
}

/* 打码项 → 归一后的目标。档位与面板词在这里消化, 其余**一律当列名收下**:
   列名对不对得上, 由 MaskBuild 拿宿主报的真实列清单判定 (对不上会在回执里点名, 并附
   "当前可见列"), 所以这里不拒绝任何名字 —— 宿主以后加列、或 AI 说出了我们没见过的列名,
   都得能遮。返回 false 只为保留旧签名, 目前恒 true。 */
bool NormalizeItem(const std::string& raw, MaskSpec* spec)
{
    const std::string s = Trim(raw);
    if (s.empty()) return true;
    const std::string low = Lower(s);
    /* 「全部」= 界面上所有可能露隐私的地方 (列 + 四个面板); 想只遮列就说「全部列」 */
    if (low == "all" || low == "全部" || low == "*") {
        spec->allColumns = true; spec->searchBox = true; spec->side = true;
        spec->preview = true; spec->statusbar = true;
        return true;
    }
    if (low == "allcolumns" || low == "全部列" || low == "所有列" || low == "每个列") {
        spec->allColumns = true; return true;
    }
    if (low == "搜索框" || low == "搜索词" || low == "关键词" || low == "搜索关键字" ||
        low == "searchbox" || low == "search") { spec->searchBox = true; return true; }
    if (low == "侧栏" || low == "侧边栏" || low == "侧边栏目录" || low == "目录树" || low == "文件夹树" ||
        low == "盘符" || low == "sidebar" || low == "tree") { spec->side = true; return true; }
    if (low == "预览" || low == "预览面板" || low == "preview") { spec->preview = true; return true; }
    if (low == "状态栏" || low == "statusbar") { spec->statusbar = true; return true; }
    if (low == "整窗" || low == "整个窗口" || low == "整屏" || low == "全部遮" ||
        low == "full" || low == "whole" || low == "window") { spec->wholeClient = true; return true; }

    /* 其余 = 列名 (任意中文列名, AI 自己给), 去重后原样收下 */
    for (auto& had : spec->items) if (NormKey(had) == NormKey(s)) return true;
    spec->items.push_back(s);
    return true;
}

/* 字符串形的 "开/关" 词 (REST 只有字符串, MCP 会给真 bool) */
bool TruthyWord(const std::string& s, bool* isWord)
{
    const std::string low = Lower(Trim(s));
    if (low.empty() || low == "0" || low == "false" || low == "no" || low == "off" || low == "不打码" ||
        low == "none" || low == "null") { *isWord = true; return false; }
    if (low == "1" || low == "true" || low == "yes" || low == "on" || low == "打码" || low == "默认") {
        *isWord = true;
        return true;
    }
    *isWord = false;
    return false;
}

/* 「常用」档 (打码=true): 用户写 true 的动机几乎都是"别把我的文件名漏出去", 所以
   默认就把四处一起遮 —— 名称列 (文件名)、文件夹列 (上级目录 = 盘的目录结构)、
   搜索框 (输入的关键词常常就是文件名/路径片段)、侧栏 (左侧目录树与盘符)。
   只遮前两处的话, 搜索框里一个"合同"、侧栏一条 D:\项目\xxx 就把意思漏光了。 */
void DefaultCommon(MaskSpec* spec)
{
    spec->items.push_back("文件名");
    spec->items.push_back("文件夹");
    spec->searchBox = true;
    spec->side = true;
}

/* ==================== 布局 JSON → 矩形 ==================== */
struct RectVal { float l = 0, t = 0, r = 0, b = 0; };

bool ReadRect(const picojson::value& v, RectVal* out)
{
    if (!v.is<picojson::array>()) return false;
    const picojson::array& a = v.get<picojson::array>();
    if (a.size() < 4) return false;
    auto num = [](const picojson::value& x) { return x.is<double>() ? x.get<double>() : 0.0; };
    out->l = (float)num(a[0]); out->t = (float)num(a[1]);
    out->r = (float)num(a[2]); out->b = (float)num(a[3]);
    return out->r > out->l && out->b > out->t;
}

std::string StrVal(const picojson::object& o, const char* k)
{
    auto it = o.find(k);
    return (it != o.end() && it->second.is<std::string>()) ? it->second.get<std::string>() : std::string();
}

std::string NumValText(const picojson::object& o, const char* k)
{
    auto it = o.find(k);
    if (it == o.end()) return std::string();
    if (it->second.is<std::string>()) return it->second.get<std::string>();
    if (it->second.is<double>()) return std::to_string((long long)it->second.get<double>());
    return std::string();
}

}   /* namespace */

/* ==================== 对外 ==================== */
bool MaskParse(const Args& a, MaskSpec* spec, std::string* err)
{
    *spec = MaskSpec();
    const picojson::value* v = FindAny(a.o, "打码", "mask");
    if (!v) return true;                       /* 没给 = 不打码 (旧行为不变) */

    if (v->is<bool>()) { if (v->get<bool>()) { spec->any = true; DefaultCommon(spec); } return true; }
    if (v->is<double>()) {
        if ((long long)v->get<double>() != 0) { spec->any = true; DefaultCommon(spec); }
        return true;
    }

    std::vector<std::string> words;
    if (v->is<picojson::array>()) {
        for (auto& e : v->get<picojson::array>()) {
            if (e.is<std::string>()) words.push_back(e.get<std::string>());
            else if (e.is<double>()) words.push_back(std::to_string((long long)e.get<double>()));
        }
        if (words.empty()) {
            if (err) *err = "打码 给了空数组: 要么写 true (遮 名称+文件夹+搜索框+侧栏), 要么点名 (如 [\"名称\",\"文件夹\"])";
            return false;
        }
    } else if (v->is<std::string>()) {
        const std::string raw = v->get<std::string>();
        bool isWord = false;
        const bool on = TruthyWord(raw, &isWord);
        if (isWord) { if (on) { spec->any = true; DefaultCommon(spec); } return true; }
        /* 逗号/分号/竖线/换行分隔都收 (REST 的 query 只有字符串); 不按空格分 —— 列名里可能有空格 */
        std::string cur;
        for (char c : raw) {
            if (c == ',' || c == ';' || c == '|' || c == '\n' || c == '\r') { if (!Trim(cur).empty()) words.push_back(Trim(cur)); cur.clear(); }
            else cur += c;
        }
        if (!Trim(cur).empty()) words.push_back(Trim(cur));
    } else {
        if (err) *err = "打码 只认 bool / 字符串 / 字符串数组";
        return false;
    }

    if (words.empty()) {
        if (err) *err = "打码 没给出任何项: 要么写 true (遮 名称+文件夹+搜索框+侧栏), "
                        "要么点名 (如 [\"名称\",\"文件夹\",\"侧栏\"], 或 \"全部\"/\"整窗\")";
        return false;
    }
    for (auto& w : words) NormalizeItem(w, spec);
    spec->any = spec->allColumns || spec->searchBox || spec->side || spec->preview ||
                spec->statusbar || spec->wholeClient || !spec->items.empty();
    return true;
}

std::string JoinList(const std::vector<std::string>& v, const char* sep)
{
    std::string o;
    for (size_t i = 0; i < v.size(); ++i) { if (i) o += sep; o += v[i]; }
    return o;
}

/* 取一次界面几何的原始 JSON (window.layout 回包)。HTTP 工作线程专用 (内部编组 UI 线程);
   MaskBuild 与新工具 get_window_layout 共用, 保证"看列名"和"打码"取的是同一份东西。 */
bool MaskLayoutRawJson(XjsWindowToken windowToken, std::string* out, std::string* err)
{
    if (!g_fnWinLayout) {
        if (err) *err = "当前宿主没有 window.layout 扩展 API (界面几何), 升级宿主后再用";
        return false;
    }
    std::string raw, e;
    const bool ok = UiPost("window.layout", [windowToken](std::string* o, std::string* er) -> int {
        const int code = HostBufCall([&](char* b, int c) {
            return g_fnWinLayout(g_ctx, (XjsWindowToken)windowToken, b, c);
        }, o);
        if (code < 0) { if (er) *er = std::string("window.layout 取界面几何失败: ") + HostErrText(code); return code; }
        return 0;
    }, 5000, &raw, &e);
    if (!ok) { if (err) *err = e.empty() ? "取界面几何超时 (界面线程忙), 稍后重试" : e; return false; }
    *out = raw;
    return true;
}

bool MaskBuild(const MaskSpec& spec, XjsWindowToken windowToken, int targetKind,
               MaskLayout* out, std::string* err)
{
    *out = MaskLayout();
    if (!spec.any) { out->ok = true; out->note = "未要求打码"; return true; }
    if (targetKind != 0) {
        out->ok = true;
        out->note = "只有搜索窗的文件列表有隐私内容; 设置窗/商城窗无需打码, 本次未遮任何像素";
        return true;
    }
    std::string raw;
    if (!MaskLayoutRawJson(windowToken, &raw, err)) {
        if (err && !err->empty()) *err += " (打码靠它取列矩形; 也可去掉 打码 再截, 那样图里会带着真实文件名)";
        return false;
    }

    picojson::value v;
    if (!picojson::parse(v, raw).empty() || !v.is<picojson::object>()) {
        *err = "界面几何回包格式异常";
        return false;
    }
    const picojson::object& root = v.get<picojson::object>();

    auto winIt = root.find("窗口");
    if (winIt != root.end() && winIt->second.is<picojson::object>()) {
        const picojson::object& w = winIt->second.get<picojson::object>();
        out->winW = (int)strtoll(NumValText(w, "宽").c_str(), nullptr, 10);
        out->winH = (int)strtoll(NumValText(w, "高").c_str(), nullptr, 10);
        auto sit = w.find("屏幕矩形");
        const picojson::array* sr = (sit != w.end() && sit->second.is<picojson::array>())
                                  ? &sit->second.get<picojson::array>() : nullptr;
        if (sr && sr->size() >= 4) {
            auto num = [](const picojson::value& x) { return x.is<double>() ? (int)x.get<double>() : 0; };
            out->scrL = num((*sr)[0]); out->scrT = num((*sr)[1]);
            out->scrR = num((*sr)[2]); out->scrB = num((*sr)[3]);
        }
    }
    if (out->winW <= 0 || out->winH <= 0) { *err = "界面几何里没有窗口尺寸"; return false; }

    const std::string view = StrVal(root, "视图");
    const picojson::object* list = nullptr;
    auto lit = root.find("列表");
    if (lit != root.end() && lit->second.is<picojson::object>()) list = &lit->second.get<picojson::object>();

    /* ---- 列: 调用方给的是"列名"(任意中文, AI 自己给), 与宿主报的 字段(稳定键) / 标题(界面显示)
       做宽松匹配。命中就加矩形; 没命中的收进 missed —— 最后要么在回执里点名, 要么整体拒绝
       (一个都没对上又没点面板 = 参数有问题, 宁可不出图也不让调用方"以为遮了")。 ---- */
    std::vector<std::string> missed;      /* 点名了但对不上任何可见列 */
    std::vector<std::string> colTitles;   /* 当前可见列 (回执里告诉调用方能用哪些名字) */
    std::vector<std::string> hitNames;
    bool grid = false;

    auto pushRect = [&](const MaskRect& src, const std::string& label) {
        for (auto& had : out->rects)
            if (had.l == src.l && had.t == src.t && had.r == src.r && had.b == src.b) return;
        MaskRect m = src;
        m.label = label;
        out->rects.push_back(m);
        if (std::find(hitNames.begin(), hitNames.end(), label) == hitNames.end())
            hitNames.push_back(label);
    };

    if (list) {
        /* 列表行区整块 —— 网格视图与"录制中窗口尺寸变了"两条兜底路径都用它 */
        auto ait = list->find("行区");
        RectVal arc;
        if (ait != list->end() && ReadRect(ait->second, &arc)) {
            out->hasArea = true;
            out->area.l = arc.l; out->area.t = arc.t; out->area.r = arc.r; out->area.b = arc.b;
            out->area.label = "文件列表整块";
        }
        auto cit = list->find("列");
        const picojson::array* cols = (cit != list->end() && cit->second.is<picojson::array>() &&
                                       !cit->second.get<picojson::array>().empty())
                                    ? &cit->second.get<picojson::array>() : nullptr;
        grid = (cols == nullptr);   /* 图标/详情视图没有列几何: 退化成整块遮列表区 */
        if (cols) {
            for (auto& cv : *cols) {
                if (!cv.is<picojson::object>()) continue;
                const picojson::object& co = cv.get<picojson::object>();
                const std::string title = StrVal(co, "标题");
                const std::string field = StrVal(co, "字段");
                colTitles.push_back(title.empty() ? field : title);
            }
            for (auto& cv : *cols) {
                if (!cv.is<picojson::object>()) continue;
                const picojson::object& co = cv.get<picojson::object>();
                const std::string field = StrVal(co, "字段");
                const std::string title = StrVal(co, "标题");
                auto rit = co.find("矩形");
                RectVal rc;
                if (rit == co.end() || !ReadRect(rit->second, &rc)) continue;
                bool want = spec.allColumns;
                if (!want) {
                    for (auto& w : spec.items)
                        if (ColumnWant(w, field, title)) { want = true; break; }
                }
                if (!want) continue;
                MaskRect mr;
                mr.l = rc.l; mr.t = rc.t; mr.r = rc.r; mr.b = rc.b;
                pushRect(mr, title.empty() ? field : title);
            }
            /* 点名却没在任何可见列上命中 → 记下来 (可能拼错, 也可能那列被用户隐藏了) */
            for (auto& w : spec.items) {
                bool hit = false;
                for (auto& cv : *cols) {
                    if (!cv.is<picojson::object>()) continue;
                    const picojson::object& co = cv.get<picojson::object>();
                    if (ColumnWant(w, StrVal(co, "字段"), StrVal(co, "标题"))) { hit = true; break; }
                }
                if (!hit) missed.push_back(w);
            }
        }
        /* 图标/详情视图 (中/大图标): 名称与目录都写在格子里, 没有列可挑 → 整块行区遮掉。
           这是"宁可多遮"的选择: 遮多了只是看不清, 遮少了就是把用户目录结构发出去。 */
        if (grid && (spec.allColumns || !spec.items.empty()) && out->hasArea) {
            MaskRect mr = out->area;
            pushRect(mr, "文件列表整块 (图标/详情视图没有列几何)");
            missed.clear();   /* 整块都遮了, 没有"没对上"这回事 */
        }
    }

    /* ---- 搜索框 (搜索词里常有路径/文件名) / 预览面板 (直接显示文件内容) / 状态栏 ---- */
    auto pushNamed = [&](const char* key, const char* label) {
        auto it = root.find(key);
        RectVal rc;
        if (it == root.end() || !ReadRect(it->second, &rc)) return;
        MaskRect mr;
        mr.l = rc.l; mr.t = rc.t; mr.r = rc.r; mr.b = rc.b;
        mr.label = label;
        out->rects.push_back(mr);
        hitNames.push_back(label);
    };
    if (spec.searchBox) pushNamed("搜索框", "搜索框");
    if (spec.side) pushNamed("侧栏", "侧栏目录树");
    if (spec.preview) pushNamed("预览", "预览面板");
    if (spec.statusbar) pushNamed("状态栏", "状态栏");

    /* 整窗: 不挑列、不推断, 客户区整块遮死 —— 只在"调用方自己也没底"时用得上。
       一起给的话它盖过其它项 (遮了整窗再遮列没有意义), 所以直接顶掉。 */
    if (spec.wholeClient) {
        MaskRect mr;
        mr.l = 0; mr.t = 0; mr.r = (float)out->winW; mr.b = (float)out->winH;
        mr.label = "整窗";
        out->rects.assign(1, mr);
        hitNames.assign(1, "整窗");
    }

    out->ok = true;
    std::string note;
    const bool anyPanel = spec.searchBox || spec.side || spec.preview || spec.statusbar || spec.wholeClient;

    /* 点名的列一个都对不上、又没点任何面板 → 这是参数问题, 不是"这扇窗没内容"。
       直接拒绝并列出可用列名, 免得调用方以为已经遮过了。 */
    if (!grid && out->rects.empty() && !spec.items.empty() && !anyPanel) {
        *err = "打码项一个都没对上: " + JoinList(missed, "、") + "。" +
               (colTitles.empty()
                    ? std::string("这扇窗此刻没有可见列 (图标/详情视图没有列几何)")
                    : "这扇窗当前可见的列是: " + JoinList(colTitles, "、")) +
               " —— 请按这些名字重给 (列名任意中文都认, 「名称」就是文件名/目录名), 或直接写 打码:true";
        return false;
    }

    if (out->rects.empty()) {
        note = "要求打码, 但这扇窗此刻没有可遮的内容";
        if (!spec.items.empty() && !spec.allColumns)
            note += " —— 指定的列 (" + JoinList(spec.items, "、") +
                    ") 不在当前视图的可见列里 (可能被隐藏, 或当前是图标/详情视图)";
    } else {
        note = "已遮: " + JoinList(hitNames, "、");
        if (grid && !spec.items.empty()) note += " (图标/详情视图没有列几何, 整块列表区已遮)";
        if (view == "medium" || view == "large") note += " (当前是图标视图)";
    }
    if (!missed.empty()) {
        note += "；没对上、未遮: " + JoinList(missed, "、");
        if (!colTitles.empty()) note += " (当前可见列: " + JoinList(colTitles, "、") + ")";
    }
    out->note = note;
    return true;
}

void MaskApplyPixels(uint8_t* px, int w, int h, int bpp, const MaskLayout& lay)
{
    if (!px || w <= 0 || h <= 0 || (bpp != 3 && bpp != 4)) return;
    if (lay.rects.empty() || lay.winW <= 0 || lay.winH <= 0) return;

    const double sx = (double)w / (double)lay.winW;
    const double sy = (double)h / (double)lay.winH;
    const int block = std::max(4, w / 64);          /* 越小越"像素化", 越大越像灰块 */
    const int ro = (bpp == 4) ? 2 : 0;               /* RGB: R,G,B; BGRA: B,G,R,A */
    const int go = 1;
    const int bo = (bpp == 4) ? 0 : 2;

    for (const MaskRect& r : lay.rects) {
        int x0 = (int)std::floor((double)r.l * sx);
        int y0 = (int)std::floor((double)r.t * sy);
        int x1 = (int)std::ceil((double)r.r * sx);
        int y1 = (int)std::ceil((double)r.b * sy);
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        if (x1 - x0 < 2 || y1 - y0 < 2) continue;

        for (int by = y0; by < y1; by += block) {
            const int ey = std::min(by + block, y1);
            for (int bx = x0; bx < x1; bx += block) {
                const int ex = std::min(bx + block, x1);
                uint64_t sr = 0, sg = 0, sb = 0, n = 0;
                for (int y = by; y < ey; ++y) {
                    const uint8_t* row = px + (size_t)y * (size_t)w * bpp;
                    for (int x = bx; x < ex; ++x) {
                        const uint8_t* p = row + (size_t)x * bpp;
                        sr += p[ro]; sg += p[go]; sb += p[bo]; n++;
                    }
                }
                if (!n) continue;
                const uint8_t mr = (uint8_t)(sr / n), mg = (uint8_t)(sg / n), mb = (uint8_t)(sb / n);
                for (int y = by; y < ey; ++y) {
                    uint8_t* row = px + (size_t)y * (size_t)w * bpp;
                    for (int x = bx; x < ex; ++x) {
                        uint8_t* p = row + (size_t)x * bpp;
                        p[ro] = mr; p[go] = mg; p[bo] = mb;
                        if (bpp == 4) p[3] = 255;
                    }
                }
            }
        }
    }
}

bool MaskPngBytes(std::string* png, const MaskLayout& lay, std::string* err)
{
    if (lay.rects.empty()) return true;              /* 没东西要遮 = 原样 */
#ifdef _WIN32
    if (!GdiplusEnsure()) { if (err) *err = "GDI+ 初始化失败, 打码做不了"; return false; }

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)png->size());
    if (!hg) { if (err) *err = "打码: 内存分配失败"; return false; }
    void* dst = GlobalLock(hg);
    if (!dst) { GlobalFree(hg); if (err) *err = "打码: 内存锁定失败"; return false; }
    std::memcpy(dst, png->data(), png->size());
    GlobalUnlock(hg);

    IStream* in = nullptr;
    if (CreateStreamOnHGlobal(hg, TRUE, &in) != S_OK || !in) {
        GlobalFree(hg);
        if (err) *err = "打码: 建立解码流失败";
        return false;
    }

    bool ok = false;
    {
        Gdiplus::Bitmap bmp(in, FALSE);
        if (bmp.GetLastStatus() == Gdiplus::Ok && bmp.GetWidth() > 0 && bmp.GetHeight() > 0) {
            const int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
            Gdiplus::Rect rc(0, 0, w, h);
            Gdiplus::BitmapData bd;
            if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeWrite,
                             PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
                uint8_t* base = (uint8_t*)bd.Scan0;
                if (base && bd.Stride != 0) {
                    /* LockBits 的 stride 可能为负 (自底向上: Scan0 指着**最后一行**): 先把行基址
                       折算成"第 0 行 (画面最上面那行)"的地址, 之后统一 row0 + y*st 取行 ——
                       直接拿 sy 去乘会读成上下镜像, 打码矩形跟着镜像到别处。 */
                    std::vector<uint8_t> px((size_t)w * h * 4);
                    const size_t st = (size_t)(bd.Stride < 0 ? -bd.Stride : bd.Stride);
                    uint8_t* row0 = (bd.Stride < 0) ? (base - (ptrdiff_t)(h - 1) * (ptrdiff_t)st) : base;
                    for (int y = 0; y < h; ++y)
                        std::memcpy(px.data() + (size_t)y * w * 4, row0 + (size_t)y * st, (size_t)w * 4);
                    MaskApplyPixels(px.data(), w, h, 4, lay);
                    for (int y = 0; y < h; ++y)
                        std::memcpy(row0 + (size_t)y * st, px.data() + (size_t)y * w * 4, (size_t)w * 4);
                    bmp.UnlockBits(&bd);

                    IStream* out = nullptr;
                    if (CreateStreamOnHGlobal(NULL, TRUE, &out) == S_OK && out) {
                        /* PNG encoder CLSID = 系统组件 GUID 恒定 (与截图降级路径同一个) */
                        static const CLSID kPng = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
                        if (bmp.Save(out, &kPng, NULL) == Gdiplus::Ok) {
                            STATSTG sg = {};
                            if (out->Stat(&sg, STATFLAG_NONAME) == S_OK && sg.cbSize.QuadPart > 0) {
                                LARGE_INTEGER zero = {};
                                if (out->Seek(zero, STREAM_SEEK_SET, NULL) == S_OK) {
                                    const size_t n = (size_t)sg.cbSize.QuadPart;
                                    std::vector<char> buf(n);
                                    ULONG rd = 0;
                                    if (out->Read(buf.data(), (ULONG)n, &rd) == S_OK && rd > 0) {
                                        png->assign(buf.data(), rd);
                                        ok = true;
                                    }
                                }
                            }
                        }
                        out->Release();
                    }
                } else {
                    bmp.UnlockBits(&bd);
                }
            }
        }
    }
    in->Release();
    if (!ok && err && err->empty()) *err = "打码: PNG 解码/重编码失败 (画面维持原样会导致泄漏, 已中止)";
    return ok;
#else
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!PngDecodeRgba(*png, &w, &h, &rgba, err)) {
        if (err && err->empty()) *err = "打码: PNG 解码失败 (画面维持原样会导致泄漏, 已中止)";
        return false;
    }
    if (w <= 0 || h <= 0 || rgba.size() < (size_t)w * (size_t)h * 4) {
        if (err) *err = "打码: PNG 尺寸异常";
        return false;
    }
    MaskApplyPixels(rgba.data(), w, h, 4, lay);
    std::string out;
    if (!PngEncodeRgba(w, h, rgba, &out, err)) return false;
    png->swap(out);
    return true;
#endif
}

std::string MaskDescribe(const MaskSpec& spec, const MaskLayout& lay)
{
    (void)spec;
    return lay.note;
}
