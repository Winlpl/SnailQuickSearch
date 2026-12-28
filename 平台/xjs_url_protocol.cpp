#include "xjs_url_protocol.h"

#include "xjs_host_window.h"
#include "xjs_host_window_registry.h"
#include "xjs_profile_window_service.h"

#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeyEvent>
#include <QMap>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVector>

#include "xjs_app.h"
#include "xjs_chrome.h"
#include "xjs_columns.h"
#include "xjs_config.h"
#include "xjs_confirm_dialog.h"
#include "xjs_dims.h"
#include "xjs_hotkey_service.h"
#include "xjs_i18n.h"
#include "xjs_menu.h"
#include "xjs_market_window.h"
#include "xjs_plugin_host.h"
#include "xjs_search_window.h"
#include "xjs_shell.h"
#include "xjs_skin.h"
#include "xjs_tags.h"
#include "xjs_url_params.h"

#include <climits>

namespace xjs {

namespace {

constexpr int kUrlMaxBytes = 32 * 1024;
constexpr int kMaxStageWord = 2048;
constexpr int kMaxName = 40;
constexpr int kMaxModeName = 64;
constexpr int kMaxTemplate = 4000;
constexpr int kMaxDesc = 128;
constexpr int kSidebarDefaultW = 198;

const char* const kJsonHint =
    "不是合法 JSON, 双引号写成 %22、反斜杠写成 %5C, 整段编码后传入";
const char* const kSettingsCats[15] = {
    "通用", "使用说明", "窗口", "外观", "列表", "搜索匹配", "打开",
    "窗口管理", "索引", "内容搜索限制", "分类与别名", "一句话收藏",
    "性能与内存", "赞助", "关于"};

QString AsciiTrim(const QString& s) {
    int a = 0, b = s.size();
    auto sp = [](QChar c) {
        return c == QLatin1Char(' ') || c == QLatin1Char('\t') ||
               c == QLatin1Char('\r') || c == QLatin1Char('\n');
    };
    while (a < b && sp(s.at(a))) ++a;
    while (b > a && sp(s.at(b - 1))) --b;
    return s.mid(a, b - a);
}

QString LowerAscii(const QString& s) {
    QString out = s;
    for (QChar& c : out)
        if (c >= QLatin1Char('A') && c <= QLatin1Char('Z')) c = c.toLower();
    return out;
}

QString Clean(const QString& s, int maxUnits) {
    QString out;
    out.reserve(qMin(s.size(), maxUnits));
    for (const QChar c : s) {
        if (c.unicode() >= 32 && c.unicode() != 127) out += c;
        if (out.size() >= maxUnits) break;
    }
    return out;
}

QString Preview(const QString& s, int maxUnits = 120) {
    QString out = Clean(s, maxUnits);
    if (s.size() > out.size()) out += QStringLiteral("…");
    return out;
}

int Bit(const QString& raw) {
    const QString v = LowerAscii(AsciiTrim(raw));
    if (v == QLatin1String("1") || v == QLatin1String("true")) return 1;
    if (v == QLatin1String("0") || v == QLatin1String("false")) return 0;
    return -1;
}

bool StrictInt(const QString& raw, int* out) {
    const QString s = AsciiTrim(raw);
    if (s.isEmpty() || s.size() > 19) return false;
    qint64 v = 0;
    int i = 0;
    bool neg = false;
    if (s.at(0) == QLatin1Char('-')) { neg = true; i = 1; if (s.size() == 1) return false; }
    for (; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c < QLatin1Char('0') || c > QLatin1Char('9')) return false;
        v = v * 10 + (c.unicode() - '0');
        if (v > 2147483647LL) return false;
    }
    *out = int(neg ? -v : v);
    return true;
}

bool PairInts(const QString& raw, int* a, int* b) {
    const QString s = AsciiTrim(raw);
    const int comma = s.indexOf(QLatin1Char(','));
    if (comma < 0) return false;
    int x = 0, y = 0;
    if (!StrictInt(s.left(comma), &x)) return false;
    if (!StrictInt(s.mid(comma + 1), &y)) return false;
    *a = x;
    *b = y;
    return true;
}

int ModeOfValue(const QString& raw, bool* valid) {
    *valid = true;
    const QString v = LowerAscii(AsciiTrim(raw));
    if (v.isEmpty()) { *valid = false; return -1; }
    if (v == QLatin1String("wild") || v == QLatin1String("wildcard")) return 0;
    if (v == QLatin1String("re") || v == QLatin1String("regex")) return 1;
    if (v == QLatin1String("sql")) return 2;
    if (v == QLatin1String("lua") || v == QLatin1String("lua-filter") ||
        v == QLatin1String("luafilter")) return 3;
    if (v == QLatin1String("lua-exec") || v == QLatin1String("luaexec") ||
        v == QLatin1String("exec")) return 4;
    int n = 0;
    if (StrictInt(v, &n) && n >= 0 && n <= 4) return n;
    *valid = false;
    return -1;
}

QString WinLabel(const QString& name);

QString ScopeText(int scope, const QString& owner) {
    if (scope == 1)
        return Tr(QStringLiteral("菜单.仅本窗口")) + QStringLiteral(" · ") + WinLabel(owner);
    return Tr(QStringLiteral("模式对话框.全局共享"));
}

QString WinLabel(const QString& name) {
    if (name.size() == 36 && name.at(8) == QLatin1Char('-'))
        return name.left(8) + QStringLiteral("…");
    return name;
}

const CustomMode* FindModeByName(const QString& name, const QString& winName) {
    const QString key = AsciiTrim(name);
    if (key.isEmpty()) return nullptr;
    for (const CustomMode& m : App::Get().customModes) {
        if (!CustomModeApplies(m, winName)) continue;
        if (m.name.compare(key, Qt::CaseInsensitive) == 0) return &m;
    }
    return nullptr;
}

void AddCustomModeTag(XjsSearchWindow& win, const CustomMode& cm) {
    if (!win.Tags().AddModeByName(cm.name, win.Title())) return;
    win.RefreshTagsLayout();
}

void AddLiteralTag(XjsSearchWindow& win, const QString& display, const QString& exec, int mode) {
    if (exec.isEmpty()) return;
    InputTag t;
    t.dim = TD_NAME;
    t.value = display.isEmpty() ? exec : display;
    t.literal = true;
    t.litMode = mode;
    t.litWord = exec;
    win.Tags().items.append(t);
}

void AddPathTag(XjsSearchWindow& win, const QString& path) {
    if (path.isEmpty()) return;
    win.AddTag(TD_PATH, path);
}

QString HotkeyText(int mod, int vk) {
    QStringList parts;
    if (mod & 0x0002) parts << QStringLiteral("Ctrl");
    if (mod & 0x0001) parts << QStringLiteral("Alt");
    if (mod & 0x0004) parts << QStringLiteral("Shift");
    if (mod & 0x0008) parts << QStringLiteral("Win");
    QString key;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) key = QChar(vk);
    else if (vk >= 0x70 && vk <= 0x87) key = QStringLiteral("F%1").arg(vk - 0x70 + 1);
    else if (vk == 0x20) key = QStringLiteral("Space");
    else if (vk == 0x0D) key = QStringLiteral("Enter");
    else if (vk == 0x09) key = QStringLiteral("Tab");
    else if (vk == 0x1B) key = QStringLiteral("Esc");
    else if (vk == 0x08) key = QStringLiteral("Backspace");
    else if (vk == 0x2E) key = QStringLiteral("Delete");
    else if (vk == 0x2D) key = QStringLiteral("Insert");
    else if (vk == 0x24) key = QStringLiteral("Home");
    else if (vk == 0x23) key = QStringLiteral("End");
    else if (vk == 0x21) key = QStringLiteral("PageUp");
    else if (vk == 0x22) key = QStringLiteral("PageDown");
    else if (vk == 0x25) key = QStringLiteral("Left");
    else if (vk == 0x26) key = QStringLiteral("Up");
    else if (vk == 0x27) key = QStringLiteral("Right");
    else if (vk == 0x28) key = QStringLiteral("Down");
    else if (vk == 0xBC) key = QStringLiteral("Comma");
    else if (vk == 0xBE) key = QStringLiteral("Period");
    else if (vk > 0) key = QStringLiteral("VK_%1").arg(vk, 2, 16, QLatin1Char('0')).toUpper();
    parts << key;
    return parts.join(QStringLiteral(" + "));
}

int KeyVk(const QString& raw) {
    const QString k = LowerAscii(AsciiTrim(raw));
    if (k.size() == 1) {
        const QChar c = k.at(0);
        if (c >= QLatin1Char('a') && c <= QLatin1Char('z'))
            return c.unicode() - 'a' + 'A';
        if (c >= QLatin1Char('0') && c <= QLatin1Char('9')) return c.unicode();
        if (c == QLatin1Char(',')) return 0xBC;
        if (c == QLatin1Char('.')) return 0xBE;
    }
    if (k.size() > 1 && k.at(0) == QLatin1Char('f')) {
        int n = 0;
        if (StrictInt(k.mid(1), &n) && n >= 1 && n <= 24) return 0x70 + n - 1;
    }
    struct VkName { const char* n; int vk; };
    static const VkName names[] = {
        {"space", 0x20}, {"enter", 0x0D}, {"return", 0x0D}, {"tab", 0x09},
        {"esc", 0x1B}, {"escape", 0x1B}, {"backspace", 0x08}, {"back", 0x08},
        {"delete", 0x2E}, {"del", 0x2E}, {"insert", 0x2D}, {"ins", 0x2D},
        {"home", 0x24}, {"end", 0x23}, {"pageup", 0x21}, {"pgup", 0x21},
        {"pagedown", 0x22}, {"pgdn", 0x22}, {"up", 0x26}, {"down", 0x28},
        {"left", 0x25}, {"right", 0x27}, {"minus", 0xBD}, {"equals", 0xBB},
        {"comma", 0xBC}, {"period", 0xBE}, {"pause", 0x13},
        {"capslock", 0x14}, {"numlock", 0x90}, {"scrolllock", 0x91}};
    for (const VkName& e : names)
        if (k == QLatin1String(e.n)) return e.vk;
    return 0;
}

/* 0 = 未给 / 1 = 设置 / 2 = 清除 / 3 = 写法非法。 */
int ParseHotkey(const QString& raw, int* mod, int* vk, QString* why) {
    const QString cleaned = Clean(raw, 128);
    const QString lower = LowerAscii(AsciiTrim(cleaned));
    if (lower.isEmpty() || lower == QLatin1String("none") || lower == QLatin1String("off") ||
        lower == QLatin1String("0") || lower == QLatin1String("clear") ||
        lower == QStringLiteral("无") || lower == QStringLiteral("清除")) {
        *mod = 0;
        *vk = 0;
        return 2;
    }
    if (why) why->clear();
    int m = 0, main = 0;
    const QStringList toks = lower.split(QRegularExpression(QStringLiteral("[+\\-]")), Qt::SkipEmptyParts);
    for (const QString& tokRaw : toks) {
        const QString tok = AsciiTrim(tokRaw);
        if (tok.isEmpty()) continue;
        if (tok == QLatin1String("ctrl") || tok == QLatin1String("control")) m |= 0x0002;
        else if (tok == QLatin1String("alt") || tok == QLatin1String("menu")) m |= 0x0001;
        else if (tok == QLatin1String("shift")) m |= 0x0004;
        else if (tok == QLatin1String("win") || tok == QLatin1String("windows") ||
                 tok == QLatin1String("meta")) m |= 0x0008;
        else {
            main = KeyVk(tok);
            if (!main) {
                if (why) *why = QStringLiteral("hotkey 中无法识别的键: ") + tok;
                return 3;
            }
        }
    }
    if (!main || !m) {
        if (why) *why = QStringLiteral("hotkey 缺少主键或修饰键");
        return 3;
    }
    *mod = m;
    *vk = main;
    return 1;
}

QString PercentEncode(const QString& s) {
    return QString::fromLatin1(QUrl::toPercentEncoding(s));
}

struct UrlMsStage {
    int mode = -1;
    QString path;
    QString word;
    QString name;
};

bool JsonArrayOf(const QJsonObject& o, const char* a, const char* b, const char* c, QJsonArray* out) {
    for (const char* key : {a, b, c}) {
        if (!key || !*key) continue;
        const QJsonValue v = o.value(QString::fromUtf8(key));
        if (v.isArray()) { *out = v.toArray(); return true; }
    }
    return false;
}

void NoteBadJson(UrlReq* req, const QString& key, const QString& value, const QString& why);

} // namespace

/* 解析结果：字段名与参照语义一一对应，所有“未给”用显式 flag，避免 0/空串歧义。 */
struct UrlReq {
    QString action = QStringLiteral("new");
    bool hasQ = false;
    QString q;
    QString modeName;
    int mode = -1;
    QString view;
    QString skin;
    int zoom = -1;
    int preview = -1;
    bool save = false;
    bool ql = false;
    QString winName;
    int winX = INT_MIN, winY = INT_MIN, winW = -1, winH = -1;
    QString sortField;
    int sortAsc = -1;
    QString filterRaw;
    QJsonObject cfg;
    bool hasCfg = false;
    xjs::url::ForceSpec force;
    QString forceUnknown;
    QString badJson;
    QStringList notes;

    bool hasScope = false;
    xjs::url::ScopeSpec scope;

    bool clearTags = false;

    bool hasMs = false;
    bool msOk = true;
    QVector<UrlMsStage> msStages;

    bool hkAct = false;     /* 参数出现过（含非法写法，插件通道要能拒） */
    int hkKind = 0;         /* 1 设置 / 2 清除 / 3 非法 */
    int hkMod = 0, hkVk = 0;
    QString hkWhy;

    bool addMode = false;
    QString addName, addDesc, addType, addTpl;
    int addPriv = 0;

    bool delMode = false;
    QString delName;

    bool hasSettings = false;
    QString settingsCat;

    bool hasMarket = false;   /* snailsearch://market?id=<插件标识>：打开插件商城 */
    QString marketId;

    QString runPath, revealPath, propsPath;

    int mPf = -1, mPi = -1, mPe = -1, mWs = -1, mWq = -1, mFw = -1, mCs = -1;
    int mEa = -1, mHt = -1, mTs = -1, mEab = -1;

    bool hasDrvProg = false;
    int drvProg = -1;

    bool hasAnyPayload() const {
        return (hasQ && !q.isEmpty()) || !msStages.isEmpty() || !modeName.isEmpty() || mode >= 0 ||
               !view.isEmpty() || !skin.isEmpty() || zoom >= 0 || preview >= 0 ||
               hasScope || !sortField.isEmpty() || hasCfg || addMode ||
               !filterRaw.isEmpty() || !badJson.isEmpty() || !runPath.isEmpty() ||
               !revealPath.isEmpty() || !propsPath.isEmpty() || hasSettings || delMode ||
               clearTags || hkAct || winX != INT_MIN || winY != INT_MIN ||
               winW > 0 || winH > 0 || mPf >= 0 || mPi >= 0 || mPe >= 0 ||
               mWs >= 0 || mWq >= 0 || mFw >= 0 || mCs >= 0 || mEa >= 0 ||
               mHt >= 0 || mTs >= 0 || mEab >= 0 || hasDrvProg;
    }

    /* 这些参数最终要落到结果对象/引擎：冷启动数据库尚在 Loading 时先应用，
       会出现“窗口建了但查询链空、结果仍是全库”的假成功。 */
    bool NeedsSearchEngine() const {
        return (hasQ && !q.isEmpty()) || !msStages.isEmpty() || !modeName.isEmpty() ||
               mode >= 0 || hasScope || !filterRaw.isEmpty() || !sortField.isEmpty();
    }
};

namespace {

void NoteBadJson(UrlReq* req, const QString& key, const QString& value, const QString& why) {
    if (!req) return;
    const QString piece = key + QStringLiteral("=") + Preview(value, 160) +
                          QStringLiteral(" (") + why + QStringLiteral(")");
    req->badJson = req->badJson.isEmpty() ? piece : req->badJson + QStringLiteral(" · ") + piece;
}

int ParseMsMode(const QJsonValue& v, int defMode) {
    if (v.isDouble()) {
        const int n = int(v.toDouble());
        return (n >= 0 && n <= 4) ? n : defMode;
    }
    if (v.isString()) {
        bool ok = false;
        const int m = ModeOfValue(v.toString(), &ok);
        return ok ? m : defMode;
    }
    return defMode;
}

void ParseMs(const QString& raw, UrlReq* req) {
    req->hasMs = true;
    req->msOk = false;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError) {
        NoteBadJson(req, QStringLiteral("ms"), raw, QString::fromUtf8(kJsonHint));
        return;
    }
    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        if (!JsonArrayOf(doc.object(), "stages", "段", "多重", &arr)) {
            NoteBadJson(req, QStringLiteral("ms"), raw, QStringLiteral("顶层不是数组"));
            return;
        }
    } else {
        NoteBadJson(req, QStringLiteral("ms"), raw, QStringLiteral("顶层不是数组"));
        return;
    }
    req->msOk = true;
    for (const QJsonValue& v : arr) {
        if (v.isString()) {
            const QString w = Clean(v.toString(), kMaxStageWord);
            if (w.trimmed().isEmpty()) continue;
            UrlMsStage st;
            st.mode = -1;   /* 段未点名模式 = 用 URI 的 mode= / 本窗当前模式 */
            st.word = w;
            req->msStages.append(st);
            continue;
        }
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QJsonValue pv = o.value(QStringLiteral("路径"));
        const QJsonValue pv2 = o.value(QStringLiteral("path"));
        const QJsonValue pv3 = o.value(QStringLiteral("dir"));
        const QString praw = pv.isString() ? pv.toString()
                             : pv2.isString() ? pv2.toString()
                             : pv3.isString() ? pv3.toString() : QString();
        const QJsonValue wv = o.contains(QStringLiteral("q")) ? o.value(QStringLiteral("q"))
                              : o.contains(QStringLiteral("word")) ? o.value(QStringLiteral("word"))
                              : o.contains(QStringLiteral("kw")) ? o.value(QStringLiteral("kw"))
                              : o.value(QStringLiteral("搜索词"));
        const QString word = wv.isString() ? Clean(wv.toString(), kMaxStageWord) : QString();
        const QJsonValue nv = o.contains(QStringLiteral("name")) ? o.value(QStringLiteral("name"))
                              : o.contains(QStringLiteral("title")) ? o.value(QStringLiteral("title"))
                              : o.value(QStringLiteral("显示名"));
        const QString name = nv.isString() ? Clean(nv.toString(), 120) : QString();
        int mode = -1;
        if (o.contains(QStringLiteral("mode"))) mode = ParseMsMode(o.value(QStringLiteral("mode")), -1);
        else if (o.contains(QStringLiteral("m"))) mode = ParseMsMode(o.value(QStringLiteral("m")), -1);
        else if (o.contains(QStringLiteral("搜索模式"))) mode = ParseMsMode(o.value(QStringLiteral("搜索模式")), -1);
        /* 路径段与关键词段二选一：给了路径字段就只走路径（原实现 path 优先，word 被忽略），
           路径不合法也不回落成关键词段 —— 那会凭空多出一颗用户没写的条件。 */
        if (!praw.isEmpty()) {
            const QString path = xjs::url::AbsoluteFilePath(praw);
            if (!path.isEmpty()) {
                UrlMsStage st;
                st.mode = mode;
                st.path = path;
                st.name = name;
                req->msStages.append(st);
            }
            continue;
        }
        if (!word.trimmed().isEmpty()) {
            UrlMsStage st;
            st.mode = mode;
            st.word = word;
            st.name = name;
            req->msStages.append(st);
        }
    }
    if (req->msStages.isEmpty()) {
        req->msOk = false;
        NoteBadJson(req, QStringLiteral("ms"), raw,
                    QStringLiteral("一串段里没有可用段 (每段要有 \"q\":词 或 \"路径\":目录)"));
    }
}

bool Parse(const QString& url, UrlReq* req, QString* err) {
    if (!req) return false;
    QString clean = url;
    while (!clean.isEmpty()) {
        const QChar c = clean.front();
        if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char(' ') ||
            c == QLatin1Char('\t') || c == QLatin1Char('\r') || c == QLatin1Char('\n'))
            clean.remove(0, 1);
        else
            break;
    }
    while (!clean.isEmpty()) {
        const QChar c = clean.back();
        if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char(' ') ||
            c == QLatin1Char('\t') || c == QLatin1Char('\r') || c == QLatin1Char('\n'))
            clean.chop(1);
        else
            break;
    }
    if (clean.toUtf8().size() > kUrlMaxBytes) {
        if (err) *err = QStringLiteral("URL 超过 32KB 上限，已拒绝执行");
        return false;
    }
    const QUrl u(clean);
    if (u.scheme().compare(QLatin1String("snailsearch"), Qt::CaseInsensitive) != 0) {
        if (err) *err = QStringLiteral("不是 snailsearch:// URL");
        return false;
    }

    QString action = u.host();
    if (action.isEmpty()) {
        QString path = u.path();
        if (path.startsWith(QLatin1Char('/'))) path.remove(0, 1);
        action = path.section(QLatin1Char('/'), 0, 0);
    }
    action = LowerAscii(AsciiTrim(action));
    if (action.isEmpty()) action = QStringLiteral("new");
    if (action == QLatin1String("open")) action = QStringLiteral("new");
    else if (action == QLatin1String("find")) action = QStringLiteral("search");
    else if (action == QLatin1String("dismiss")) action = QStringLiteral("close");
    else if (action == QLatin1String("plugin") || action == QLatin1String("plugins"))
        action = QStringLiteral("market");
    else if (action != QLatin1String("new") && action != QLatin1String("focus") &&
             action != QLatin1String("search") && action != QLatin1String("close") &&
             action != QLatin1String("run") && action != QLatin1String("market"))
        action = QStringLiteral("new");
    req->action = action;

    QMap<QString, QString> params;
    /* 按百分号解码（RFC 3986 minimal）逐对拆 query：'+' 原样保留，不当空格 ——
       与命令行/协议双端的编码口径一致；QUrlQuery 的 FullyDecoded 会把 '+' 变成空格。 */
    auto pctDecode = [](const QString& s) {
        return QUrl::fromPercentEncoding(s.toUtf8());
    };
    const QStringList pairs = u.query(QUrl::FullyEncoded).split(QLatin1Char('&'), Qt::SkipEmptyParts);
    for (const QString& pair : pairs) {
        const int eq = pair.indexOf(QLatin1Char('='));
        const QString rawKey = eq < 0 ? pair : pair.left(eq);
        const QString rawVal = eq < 0 ? QString() : pair.mid(eq + 1);
        const QString key = LowerAscii(pctDecode(rawKey));
        if (!params.contains(key)) params.insert(key, pctDecode(rawVal));
    }
    auto get = [&](const char* key, bool* has = nullptr) -> QString {
        const QString k = QString::fromUtf8(key);
        if (has) *has = params.contains(k);
        return params.value(k);
    };

    req->q = get("q", &req->hasQ);
    if (!req->hasQ) req->q = get("qs", &req->hasQ);
    req->winName = Clean(get("win"), kMaxName);
    if (req->winName.isEmpty()) req->winName = Clean(get("name"), kMaxName);
    req->save = Bit(get("save")) == 1;
    req->ql = Bit(get("ql")) == 1;
    req->force = xjs::url::ParseForce(get("force"));
    req->forceUnknown = req->force.unknown.join(QStringLiteral(", "));

    const QString modeRaw = get("mode");
    if (!modeRaw.isEmpty()) {
        bool ok = false;
        const int m = ModeOfValue(modeRaw, &ok);
        if (ok) req->mode = m;
        else req->modeName = Clean(modeRaw, 64);
    }

    const QString view = LowerAscii(AsciiTrim(get("view")));
    if (view == QLatin1String("dense") || view == QLatin1String("list") ||
        view == QLatin1String("details") || view == QLatin1String("medium") ||
        view == QLatin1String("large"))
        req->view = view;

    req->skin = Clean(get("skin"), 64);

    int n = 0;
    if (StrictInt(get("zoom"), &n) && n >= 5 && n <= 20) req->zoom = n;
    req->preview = Bit(get("preview"));
    if (req->preview < 0) req->preview = -1;

    int px = 0, py = 0, pw = 0, ph = 0;
    if (PairInts(get("pos"), &px, &py)) { req->winX = px; req->winY = py; }
    if (PairInts(get("size"), &pw, &ph)) {
        if (pw > 0 && ph > 0) { req->winW = pw; req->winH = ph; }   /* 最小尺寸交给窗口层钳制 */
    }

    req->sortField = Clean(get("sort"), 24);
    const QString order = LowerAscii(AsciiTrim(get("order")));
    if (order == QLatin1String("asc") || order == QLatin1String("1") || order == QLatin1String("true"))
        req->sortAsc = 1;
    else if (order == QLatin1String("desc") || order == QLatin1String("0") || order == QLatin1String("false"))
        req->sortAsc = 0;

    req->filterRaw = get("filter");
    if (req->filterRaw.isEmpty()) req->filterRaw = get("cat");

    const QString cfgRaw = get("cfg");
    if (!cfgRaw.isEmpty()) {
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(cfgRaw.toUtf8(), &pe);
        if (pe.error == QJsonParseError::NoError && doc.isObject()) {
            req->cfg = doc.object();
            req->hasCfg = true;
        } else {
            NoteBadJson(req, QStringLiteral("cfg"), cfgRaw,
                        pe.error == QJsonParseError::NoError ? QStringLiteral("顶层不是对象")
                                                             : QString::fromUtf8(kJsonHint));
        }
    }

    const QString scopeRaw = get("scope");
    if (!scopeRaw.isEmpty()) {
        req->hasScope = true;
        req->scope = xjs::url::ParseScope(scopeRaw);
        if (!req->scope.error.isEmpty()) {
            NoteBadJson(req, QStringLiteral("scope"), scopeRaw, req->scope.error);
        }
    }

    req->clearTags = Bit(get("cleartags")) == 1;

    const QString msRaw = get("ms");
    if (!msRaw.isEmpty()) ParseMs(msRaw, req);
    else {
        const QString multiRaw = get("multi");
        if (!multiRaw.isEmpty()) ParseMs(multiRaw, req);
    }

    req->mPf = Bit(get("pinyinfull"));
    req->mPi = Bit(get("pinyininitial"));
    req->mPe = Bit(get("pinyinexact"));
    req->mWs = Bit(get("wildstar"));
    req->mWq = Bit(get("wildq"));
    req->mFw = Bit(get("fullwidth"));
    req->mCs = Bit(get("casesensitive"));
    req->mEa = Bit(get("emptyall"));
    req->mTs = Bit(get("simptrad"));
    req->mEab = Bit(get("engabbrev"));
    const QString htRaw = get("homophone");
    if (!htRaw.isEmpty()) {
        int ht = -1;
        if (StrictInt(htRaw, &ht) && ht >= 0 && ht <= 2) req->mHt = ht;
    }

    bool hasHk = false;
    const QString hkRaw = get("hotkey", &hasHk);
    if (hasHk) {
        req->hkAct = true;
        const int act = ParseHotkey(hkRaw, &req->hkMod, &req->hkVk, &req->hkWhy);
        req->hkKind = act;
        if (act == 2) { req->hkMod = 0; req->hkVk = 0; }
    }

    const QString addRaw = get("addmode");
    if (!addRaw.isEmpty() && Bit(addRaw) != 0) {
        req->addMode = true;
        /* 参照口径：addmode 的值本身就是模式名；另兼容 mname/addname 显式名（addmode=1 的旧写法）。 */
        req->addName = Clean(addRaw, kMaxModeName);
        const QString named = Clean(get("mname"), kMaxModeName).isEmpty()
                                  ? Clean(get("addname"), kMaxModeName)
                                  : Clean(get("mname"), kMaxModeName);
        if (!named.isEmpty()) req->addName = named;
        req->addDesc = Clean(get("mdesc"), kMaxDesc);
        req->addType = LowerAscii(Clean(get("mtype"), 16));
        if (req->addType.isEmpty()) req->addType = QStringLiteral("wildcard");
        req->addTpl = Clean(get("tpl"), kMaxTemplate);
        req->addPriv = Bit(get("priv")) == 1 ? 1 : 0;
    }

    const QString delRaw = get("delmode");
    if (!delRaw.isEmpty()) {
        req->delMode = true;
        req->delName = Clean(get("mname"), kMaxModeName);
        if (req->delName.isEmpty()) req->delName = Clean(delRaw, kMaxModeName);
    }

    bool hasSettings = false;
    req->settingsCat = Clean(get("settings", &hasSettings), 24);
    if (!hasSettings) req->settingsCat = Clean(get("set", &hasSettings), 24);
    req->hasSettings = hasSettings && !req->settingsCat.isEmpty();

    if (req->action == QLatin1String("market")) {
        req->hasMarket = true;
        QString rawId = Clean(get("id"), 64);
        if (rawId.isEmpty()) rawId = Clean(get("plugin"), 64);
        rawId = rawId.trimmed();
        bool idOk = !rawId.isEmpty() && rawId.size() <= 64 && !rawId.startsWith(QLatin1Char('.')) &&
                    !rawId.contains(QLatin1String(".."));
        for (int i = 0; idOk && i < rawId.size(); ++i) {
            const QChar c = rawId.at(i);
            const bool ok = (c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
                            (c >= QLatin1Char('A') && c <= QLatin1Char('Z')) ||
                            (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                            c == QLatin1Char('.') || c == QLatin1Char('_') ||
                            c == QLatin1Char('-');
            if (!ok) idOk = false;
        }
        if (!rawId.isEmpty() && !idOk) {
            req->notes << QStringLiteral("插件标识非法，已打开插件商城全部插件");
        } else if (idOk) {
            req->marketId = rawId;
        }
    }

    req->runPath = xjs::url::AbsoluteFilePath(get("run"));
    req->revealPath = xjs::url::AbsoluteFilePath(get("reveal"));
    req->propsPath = xjs::url::AbsoluteFilePath(get("props"));

    bool hasDrv = false;
    const QString drv = get("drvprog", &hasDrv);
    if (hasDrv) {
        req->hasDrvProg = true;
        if (StrictInt(drv, &n)) req->drvProg = (n < 0 || n > 2) ? 1 : n;
        else if (LowerAscii(AsciiTrim(drv)) == QLatin1String("true")) req->drvProg = 1;
        else if (LowerAscii(AsciiTrim(drv)) == QLatin1String("false")) req->drvProg = 0;
        else req->drvProg = 1;
    }
    return true;
}

XjsHostWindow* FindLiveByName(const QString& name) {
    if (name.isEmpty()) return nullptr;
    for (XjsHostWindow* w : HostWindowRegistry::Instance().All())
        if (w && w->ProfileName() == name) return w;
    return nullptr;
}

XjsHostWindow* MainOr(XjsHostWindow* fallback) {
    if (XjsHostWindow* m = HostWindowRegistry::Instance().Main()) return m;
    return fallback;
}

/* 新建一扇 URL 窗并核实真的拿到对象。 */
XjsHostWindow* SpawnVerified(XjsHostWindow* anchor, QString* err) {
    XjsHostWindow* w = ProfileWindowService::Instance().SpawnNew(anchor);
    if (!w && err) *err = QStringLiteral("窗口创建失败 (窗口数上限或资源不足)");
    return w;
}

bool ForceAllows(const UrlReq& req, unsigned bit, bool existed) {
    return xjs::url::ForceAllows(req.force, bit, existed);
}

bool AnyVisibleColumn(const ColumnSet& set) {
    for (int i = 0; i < set.n; ++i)
        if (set.arr[i].visible) return true;
    return false;
}

QStringList ParseFilterNames(const QString& raw, const QStringList& known) {
    QStringList candidates;
    const QString s = AsciiTrim(raw);
    if (s.startsWith(QLatin1Char('['))) {
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(s.toUtf8(), &pe);
        if (pe.error == QJsonParseError::NoError && doc.isArray()) {
            for (const QJsonValue& v : doc.array())
                if (v.isString()) candidates << v.toString();
        }
    }
    if (candidates.isEmpty()) {
        QString normalized = s;
        normalized.replace(QLatin1Char('|'), QLatin1Char(','));
        normalized.replace(QChar(0xFF0C), QLatin1Char(','));
        normalized.replace(QChar(0xFF1B), QLatin1Char(','));
        normalized.replace(QChar(0x3001), QLatin1Char(','));
        candidates = normalized.split(QLatin1Char(','), Qt::SkipEmptyParts);
    }
    QStringList out;
    for (const QString& c : candidates) {
        const QString name = AsciiTrim(c);
        if (name.isEmpty()) continue;
        if (name == QStringLiteral("全部") || known.contains(name)) {
            if (!out.contains(name)) out << name;
        }
    }
    return out;
}

void ApplyCfgObject(XjsHostWindow* w, const QJsonObject& co, QStringList* notes, bool* dirty) {
    if (!w) return;
    XjsSearchWindow& win = w->Window();
    AppWindowConfig& cfg = w->Cfg();
    auto has = [&](const char* key) { return co.contains(QString::fromUtf8(key)); };
    auto val = [&](const char* key) { return co.value(QString::fromUtf8(key)); };

    if (has("显示状态栏") && val("显示状态栏").isBool()) {
        cfg.showStatus = val("显示状态栏").toBool();
        win.SetShowStatusbar(cfg.showStatus);
        *dirty = true;
    }
    if (has("显示侧栏") && val("显示侧栏").isBool()) {
        cfg.showSidebar = val("显示侧栏").toBool();
        w->ApplySidebarVisible(cfg.showSidebar);
        *dirty = true;
    }
    if (has("侧栏宽度") && val("侧栏宽度").isDouble()) {
        const int n = int(val("侧栏宽度").toDouble());
        cfg.sidebarWidth = (n < dims::kSidebarMinW || n > dims::kSidebarMaxW) ? kSidebarDefaultW : n;
        win.SetSidebarWidth(cfg.sidebarWidth);
        *dirty = true;
    }
    if (has("控制按钮") && val("控制按钮").isDouble()) {
        const int n = int(val("控制按钮").toDouble());
        cfg.ctrlStyle = (n < 0 || n > 3) ? 1 : n;
        win.SetCtrlStyle(cfg.ctrlStyle);
        *dirty = true;
    } else if (has("显示控制按钮") && val("显示控制按钮").isBool()) {
        cfg.ctrlStyle = val("显示控制按钮").toBool() ? 1 : 0;
        win.SetCtrlStyle(cfg.ctrlStyle);
        *dirty = true;
    }
    if (has("极简控制菜单") && val("极简控制菜单").isBool()) {
        cfg.minimalCtrl = val("极简控制菜单").toBool();
        win.SetMinimalCtrlMenu(cfg.minimalCtrl);
        *dirty = true;
    }
    if (has("原生右键菜单") && val("原生右键菜单").isBool()) {
        cfg.nativeCtxMenu = val("原生右键菜单").toBool();
        win.SetNativeCtxMenu(cfg.nativeCtxMenu);
        *dirty = true;
    }
    if (has("显示置顶") && val("显示置顶").isBool()) {
        cfg.showPin = val("显示置顶").toBool();
        win.SetShowPin(cfg.showPin);
        *dirty = true;
    }
    if (has("驱动器进度条")) {
        const QJsonValue v = val("驱动器进度条");
        if (v.isDouble()) {
            const int n = int(v.toDouble());
            cfg.driveBar = (n < 0 || n > 2) ? 1 : n;
            w->update();
            *dirty = true;
        } else if (v.isBool()) {
            cfg.driveBar = v.toBool() ? 1 : 0;
            w->update();
            *dirty = true;
        }
    }
    if (has("悬停高亮") && val("悬停高亮").isBool()) {
        cfg.rowHover = val("悬停高亮").toBool();
        if (!cfg.rowHover) win.ClearHover();
        w->update();
        *dirty = true;
    }
    if (has("悬停残影") && val("悬停残影").isBool()) {
        cfg.rowHoverFade = val("悬停残影").toBool();
        if (!cfg.rowHoverFade) win.ClearHover();
        w->update();
        *dirty = true;
    }
    if (has("异步打开") && val("异步打开").isBool()) {
        cfg.asyncOpen = val("异步打开").toBool();
        *dirty = true;
    }
    if (has("打开后隐藏") && val("打开后隐藏").isBool()) {
        cfg.openHide = val("打开后隐藏").toBool();
        *dirty = true;
    }
    if (has("打开评分") && val("打开评分").isDouble()) {
        cfg.openScore = SnapOpenScore(int(val("打开评分").toDouble()));
        *dirty = true;
    }
    if (has("鼠标打开") && val("鼠标打开").isDouble()) {
        cfg.mouseOpen = qBound(0, int(val("鼠标打开").toDouble()), 1);
        *dirty = true;
    }
    if (has("失焦行为") && val("失焦行为").isDouble()) {
        cfg.focusAction = qBound(0, int(val("失焦行为").toDouble()), 2);
        *dirty = true;
    }
    if (has("出现位置") && val("出现位置").isDouble()) {
        cfg.appearPos = qBound(0, int(val("出现位置").toDouble()), 11);
        *dirty = true;
    }
    if (has("任务栏图标") && val("任务栏图标").isBool() &&
        val("任务栏图标").toBool() != cfg.taskbarIcon) {
        w->ApplyTaskbarIcon(val("任务栏图标").toBool());
        *dirty = true;
    }
    if (has("置顶") && val("置顶").isBool() && val("置顶").toBool() != cfg.topmost) {
        w->ApplyTopmost(val("置顶").toBool());
        *dirty = true;
    }
    if (has("默认选中") && val("默认选中").isDouble()) {
        cfg.defaultSel = qBound(0, int(val("默认选中").toDouble()), 1);
        *dirty = true;
    }
    if (has("时间显示方式") && val("时间显示方式").isDouble()) {
        const int n = int(val("时间显示方式").toDouble());
        cfg.timeStyle = (n < 0 || n > 2) ? 0 : n;
        w->update();
        *dirty = true;
    }
    if (has("预览宽度") && val("预览宽度").isDouble()) {
        const int n = int(val("预览宽度").toDouble());
        if (n >= 0) {
            win.SetPreviewWidth(n);
            cfg.previewWidth = win.PreviewWidth();
            *dirty = true;
        }
    }
    /* 参照 K_MEDIAMUTE/K_MEDIAVOL：当前 Qt 预览没有播放后端，只保存兼容值；
       不伪装成立即生效，等音频预览接入后由播放器读取。 */
    if (has("预览静音") && val("预览静音").isBool()) {
        cfg.mediaMute = val("预览静音").toBool();
        *dirty = true;
    }
    if (has("预览音量") && val("预览音量").isDouble()) {
        cfg.mediaVolume = qBound(0, int(val("预览音量").toDouble()), 100);
        *dirty = true;
    }
    if (has("显示筛选框") && val("显示筛选框").isBool()) {
        const bool on = val("显示筛选框").toBool();
        cfg.showFilter = on;
        cfg.filterMode = on ? (cfg.filterMode == 0 ? 1 : cfg.filterMode) : 0;
        win.SetFilterMode(cfg.filterMode);
        *dirty = true;
    }
    if (has("显示字段") && val("显示字段").isObject()) {
        const QJsonObject fields = val("显示字段").toObject();
        bool applied = false;
        if (fields.value(QStringLiteral("列表")).isObject()) {
            ColumnSet probe = cfg.columnsList;
            ColumnsApplyJson(probe, fields.value(QStringLiteral("列表")).toObject());
            if (AnyVisibleColumn(probe)) { cfg.columnsList = probe; applied = true; }
            else if (notes) *notes << QStringLiteral("显示字段.列表 全部列被隐藏，整份未收");
        }
        if (fields.value(QStringLiteral("详情")).isObject()) {
            ColumnSet probe = cfg.columnsDetails;
            ColumnsApplyJson(probe, fields.value(QStringLiteral("详情")).toObject());
            if (AnyVisibleColumn(probe)) { cfg.columnsDetails = probe; applied = true; }
            else if (notes) *notes << QStringLiteral("显示字段.详情 全部列被隐藏，整份未收");
        }
        if (applied) {
            w->update();
            *dirty = true;
        }
    }
    if (has("创建填入搜索框") && val("创建填入搜索框").isDouble()) {
        const int n = int(val("创建填入搜索框").toDouble());
        cfg.createFill = (n < 0 || n > 2) ? 0 : n;
        *dirty = true;
    }
    if (has("创建关键词") && val("创建关键词").isString()) {
        cfg.createKeyword = val("创建关键词").toString();
        *dirty = true;
    }
    if ((has("界面语言") && val("界面语言").isString()) ||
        (has("语言") && val("语言").isString())) {
        const QString lang = AsciiTrim(has("界面语言") ? val("界面语言").toString()
                                                       : val("语言").toString());
        /* 每窗语言独立：走宿主换语言单一入口，只改本窗档案与显示，不动别的窗口。 */
        if (!w->ApplyLanguageByName(lang)) {
            if (notes) *notes << QStringLiteral("语言包不可用: ") +
                                      (lang.isEmpty() ? QStringLiteral("auto") : lang);
        } else {
            *dirty = true;
        }
    }
}

/* 子层弹窗按所属宿主窗皮肤取色（宿主窗未挂 Q_OBJECT，按实例表判祖先关系）。 */
const Skin& OwnerWidgetSkin(const QWidget* w) {
    for (XjsHostWindow* hw : HostWindowRegistry::Instance().All()) {
        if (!hw) continue;
        if (static_cast<const QWidget*>(hw) == w || hw->isAncestorOf(w)) return hw->SkinColors();
    }
    return App::Get().skin;
}

/* URL 参数确认卡：宿主同款 XjsConfirmDialog，作为本窗子层跑一次局部事件循环。
   与 QMessageBox 的区别是不另起原生窗口：背景暗罩、卡片、按钮都按皮肤绘制，
   Esc/Enter/Tab 与鼠标命中共用 XjsConfirmDialog 的几何。 */
class UrlAskCard : public QWidget {
public:
    UrlAskCard(QWidget* parent, const QString& title, const QString& body,
               const QString& okText)
        : QWidget(parent) {
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_NoSystemBackground, true);
        m_card.Open(title, body, okText, Tr(QStringLiteral("通用词.取消")), true,
                    XjsConfirmDialog::WideAccentStyle(),
                    XjsBlurBackdrop(parent->grab()));
    }

    bool Run() {
        QWidget* owner = parentWidget();
        if (!owner) return false;
        setGeometry(owner->rect());
        m_card.Layout(width(), height());
        owner->installEventFilter(this);
        show();
        raise();
        setFocus(Qt::OtherFocusReason);
        QEventLoop loop;
        m_loop = &loop;
        /* owner 被隐藏/关闭/销毁时不能永远卡住 URL 命令深度；10s 兜底按取消收口。 */
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        m_loop = nullptr;
        owner->removeEventFilter(this);
        hide();
        return m_accepted;
    }

protected:
    /* 确认卡打开期间宿主仍是同一线程的模态目标：MCP/测试注入把键鼠直接送到
       宿主时，也先交给卡片，避免“看得见卡、按键却落到搜索框”。 */
    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (obj == parentWidget()) {
            if (ev->type() == QEvent::Hide || ev->type() == QEvent::Close) {
                Finish(false);
                return false;
            }
            if (!isVisible()) return QWidget::eventFilter(obj, ev);
            if (ev->type() == QEvent::KeyPress) {
                keyPressEvent(static_cast<QKeyEvent*>(ev));
                return true;
            }
            if (ev->type() == QEvent::MouseButtonPress ||
                ev->type() == QEvent::MouseButtonRelease ||
                ev->type() == QEvent::MouseMove) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if (ev->type() == QEvent::MouseButtonPress) mousePressEvent(me);
                else if (ev->type() == QEvent::MouseButtonRelease) mouseReleaseEvent(me);
                else mouseMoveEvent(me);
                return true;
            }
        }
        return QWidget::eventFilter(obj, ev);
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const Skin& sk = OwnerWidgetSkin(parentWidget());
        m_card.Paint(p, width(), height(), sk);
    }
    void resizeEvent(QResizeEvent*) override {
        m_card.Layout(width(), height());
    }
    void mouseMoveEvent(QMouseEvent* ev) override {
        bool changed = false;
        m_card.HoverAt(ev->position(), &changed);
        if (changed) update();
        ev->accept();
    }
    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton) {
            m_card.Press(ev->position());
            update();
        }
        ev->accept();
    }
    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (ev->button() != Qt::LeftButton) { ev->accept(); return; }
        const int action = m_card.Release(ev->position());
        if (action == 1) Finish(true);
        else if (action == 2) Finish(false);
        else update();
        ev->accept();
    }
    void keyPressEvent(QKeyEvent* ev) override {
        if (ev->key() == Qt::Key_Escape) { Finish(false); return; }
        if (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) {
            Finish(m_card.Focus() == 0);
            return;
        }
        if (ev->key() == Qt::Key_Tab || ev->key() == Qt::Key_Backtab) {
            m_card.SetFocus(m_card.Focus() == 0 ? 1 : 0);
            update();
            return;
        }
        QWidget::keyPressEvent(ev);
    }
    void closeEvent(QCloseEvent* ev) override {
        Finish(false);
        ev->accept();
    }

private:
    void Finish(bool accepted) {
        m_accepted = accepted;
        if (m_loop) m_loop->quit();
    }

    XjsConfirmDialog m_card;
    QEventLoop* m_loop = nullptr;
    bool m_accepted = false;
};

/* URL 模式落点的四选一卡：仅本窗口 / 全局共享 / 其它窗口… / 取消。
   不用 QMessageBox：与 UrlAskCard 一样在本窗子层绘制，按钮动作数可变；
   多窗时才出现“其它窗口…”，与参照 UrlShowAddModeAsk 的第三钮同义。 */
class UrlModeCard : public QWidget {
public:
    UrlModeCard(QWidget* parent, const QString& title, const QString& body,
                const QStringList& actions)
        : QWidget(parent), m_title(title), m_body(body), m_actions(actions) {
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_NoSystemBackground, true);
        m_backdrop = XjsBlurBackdrop(parent->grab());
    }

    int Run() {
        QWidget* owner = parentWidget();
        if (!owner) return -1;
        setGeometry(owner->rect());
        Layout();
        owner->installEventFilter(this);
        show();
        raise();
        setFocus(Qt::OtherFocusReason);
        QEventLoop loop;
        m_loop = &loop;
        /* owner 被隐藏/关闭/销毁时不能永远卡住 URL 命令深度；10s 兜底按取消收口。 */
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        m_loop = nullptr;
        owner->removeEventFilter(this);
        hide();
        return m_result;
    }

    /* “其它窗口…”菜单锚在本按钮中心：真实点击时与 QCursor::pos() 重合，
       自动化注入不移动系统光标时也能把菜单开在用户刚点的地方。 */
    QPoint AnchorGlobal(int index) const {
        if (index < 0 || index >= m_buttons.size()) return mapToGlobal(rect().center());
        return mapToGlobal(m_buttons[index].center().toPoint());
    }

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (obj == parentWidget()) {
            if (ev->type() == QEvent::Hide || ev->type() == QEvent::Close) {
                Finish(-1);
                return false;
            }
            if (!isVisible()) return QWidget::eventFilter(obj, ev);
            if (ev->type() == QEvent::KeyPress) {
                keyPressEvent(static_cast<QKeyEvent*>(ev));
                return true;
            }
            if (ev->type() == QEvent::MouseButtonPress ||
                ev->type() == QEvent::MouseButtonRelease ||
                ev->type() == QEvent::MouseMove) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if (ev->type() == QEvent::MouseButtonPress) mousePressEvent(me);
                else if (ev->type() == QEvent::MouseButtonRelease) mouseReleaseEvent(me);
                else mouseMoveEvent(me);
                return true;
            }
        }
        return QWidget::eventFilter(obj, ev);
    }

    void paintEvent(QPaintEvent*) override {
        if (!isVisible()) return;
        QPainter p(this);
        /* 确认卡按所属窗口皮肤绘制（不读全局镜像）。 */
        const Skin& s = OwnerWidgetSkin(parentWidget());
        const qreal W = width(), H = height();
        if (!m_backdrop.isNull())
            p.drawPixmap(QRectF(0, 0, W, H), m_backdrop, m_backdrop.rect());
        p.fillRect(QRectF(0, 0, W, H), QColor(15, 18, 26, 115));

        Layout();
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel);
        p.drawRoundedRect(m_card, 10, 10);
        XjsDrawWrapText(p, m_title, m_titleRect, m_fTitle, s.text, 22);
        XjsDrawWrapText(p, m_body, m_descRect, m_fDesc, s.textDim, 18.8);

        for (int i = 0; i < m_buttons.size(); ++i) {
            const bool primary = (i == 0);
            const bool hot = (m_hover == i) || (m_focus == i);
            const bool cancel = (i == m_actions.size());
            if (primary) {
                p.setPen(QPen(s.accent, 1));
                p.setBrush(hot ? s.accent.lighter(112) : s.accent);
                p.drawRoundedRect(m_buttons[i], 8, 8);
                DrawAskLabel(p, cancel ? Tr(QStringLiteral("通用词.取消"))
                                       : m_actions.value(i), m_buttons[i], m_fBtn,
                             QColor(255, 255, 255), Qt::AlignHCenter);
            } else {
                p.setPen(QPen(hot ? s.textDim : s.border, 1));
                p.setBrush(s.panel2);
                p.drawRoundedRect(m_buttons[i], 8, 8);
                DrawAskLabel(p, cancel ? Tr(QStringLiteral("通用词.取消"))
                                       : m_actions.value(i), m_buttons[i], m_fBtn,
                             s.text, Qt::AlignHCenter);
            }
            if (m_focus == i) {
                p.setPen(QPen(primary ? s.accent : s.textDim, 1));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(m_buttons[i].adjusted(-3, -3, 3, 3), 11, 11);
            }
        }
    }

    void resizeEvent(QResizeEvent*) override { Layout(); }

    void mouseMoveEvent(QMouseEvent* ev) override {
        const int hv = Hit(ev->position());
        if (hv != m_hover) { m_hover = hv; update(); }
        ev->accept();
    }
    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton) {
            m_press = Hit(ev->position());
            update();
        }
        ev->accept();
    }
    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (ev->button() != Qt::LeftButton) { ev->accept(); return; }
        const int press = m_press;
        m_press = -1;
        if (press == Hit(ev->position()) && press >= 0) {
            Finish(press == m_actions.size() ? -1 : press);
            ev->accept();
            return;
        }
        if (press < 0 && !m_card.contains(ev->position())) Finish(-1);
        update();
        ev->accept();
    }
    void keyPressEvent(QKeyEvent* ev) override {
        if (ev->key() == Qt::Key_Escape) { Finish(-1); return; }
        if (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) {
            Finish(m_focus == m_actions.size() ? -1 : m_focus);
            return;
        }
        if (ev->key() == Qt::Key_Tab || ev->key() == Qt::Key_Backtab) {
            const int n = m_buttons.size();
            const int step = (ev->key() == Qt::Key_Backtab ||
                              (ev->modifiers() & Qt::ShiftModifier)) ? -1 : 1;
            m_focus = (m_focus + step + n) % n;
            update();
            return;
        }
        QWidget::keyPressEvent(ev);
    }
    void closeEvent(QCloseEvent* ev) override {
        Finish(-1);
        ev->accept();
    }

private:
    void Layout() {
        const qreal W = width(), H = height();
        m_fTitle = App::Get().UiFont(16, QFont::DemiBold);
        m_fDesc = App::Get().UiFont(12.5, QFont::Normal);
        m_fBtn = App::Get().UiFont(12, QFont::Medium);
        const qreal cw = qMin<qreal>(500, W - 40);
        const qreal textW = cw - 48;
        const qreal titleH = 22 * qMax(1, XjsWrapTextLines(m_title, m_fTitle, textW));
        const qreal descH = m_body.isEmpty()
                                ? 0
                                : 18.8 * qMax(1, XjsWrapTextLines(m_body, m_fDesc, textW));
        const qreal by = 20 + titleH + 8 + descH + 18;
        const qreal ch = by + 30 + 20;
        m_card = QRectF((W - cw) / 2, (H - ch) / 2, cw, ch);
        m_titleRect = QRectF(m_card.left() + 24, m_card.top() + 20, textW, titleH);
        m_descRect = QRectF(m_card.left() + 24, m_titleRect.bottom() + 8, textW, descH);

        const QFontMetricsF fm(m_fBtn);
        QVector<qreal> widths;
        for (const QString& a : m_actions) widths << fm.horizontalAdvance(a) + 36;
        widths << fm.horizontalAdvance(Tr(QStringLiteral("通用词.取消"))) + 36;
        const qreal gap = 8;
        qreal x = m_card.right() - 24;
        m_buttons.resize(widths.size());
        for (int i = widths.size() - 1; i >= 0; --i) {
            x -= widths[i];
            const qreal y = m_card.top() + by;
            m_buttons[i] = QRectF(x, y, widths[i], 30);
            x -= gap;
        }
        if (m_buttons.isEmpty()) return;
        /* 四颗中文按钮在 500 宽卡里通常足够；极窄窗口仍把最左钮夹回卡内。 */
        const qreal minLeft = m_card.left() + 24;
        if (m_buttons.first().left() < minLeft) {
            const qreal shift = minLeft - m_buttons.first().left();
            for (QRectF& r : m_buttons) r.moveLeft(r.left() + shift);
        }
    }

    int Hit(const QPointF& pt) const {
        for (int i = 0; i < m_buttons.size(); ++i)
            if (m_buttons[i].contains(pt)) return i;
        return -1;
    }
    void Finish(int result) {
        m_result = result;
        if (m_loop) m_loop->quit();
    }

    QString m_title, m_body;
    QStringList m_actions;
    QPixmap m_backdrop;
    QEventLoop* m_loop = nullptr;
    int m_result = -1;
    int m_hover = -1, m_focus = 0, m_press = -1;
    QRectF m_card, m_titleRect, m_descRect;
    QVector<QRectF> m_buttons;
    QFont m_fTitle, m_fDesc, m_fBtn;
};

/* 模式“其它窗口…”：用现有自绘 XjsMenu，不另起原生菜单。
   菜单是异步模态，期间目标窗可能被关；只存档案名，点完再找活窗。 */
QString PickModeWindow(QWidget* owner, const QPoint& anchorGlobal) {
    QVector<MenuItem> items;
    QHash<int, QString> names;
    int id = 1;
    for (XjsHostWindow* c : HostWindowRegistry::Instance().All()) {
        if (!c) continue;
        MenuItem it;
        it.id = id;
        it.title = c->UrlTransient()
            ? WinLabel(c->ProfileName()) + QStringLiteral(" · ") +
                  Tr(QStringLiteral("URL协议.临时窗标记"))
            : WinLabel(c->ProfileName());
        it.disabled = c->UrlTransient();
        items << it;
        names.insert(id, c->ProfileName());
        ++id;
    }
    XjsMenu* menu = XjsMenu::Show(owner, anchorGlobal, items, 320);
    if (!menu) return QString();
    QEventLoop loop;
    QString picked;
    QObject::connect(menu, &QObject::destroyed, &loop, &QEventLoop::quit);
    menu->onActivate = [&](int actionId) {
        picked = names.value(actionId);
        loop.quit();
    };
    menu->onClosed = [&] { loop.quit(); };
    loop.exec();
    return picked;
}

bool ConfirmBox(QWidget* parent, const QString& title, const QString& body,
                const QString& okText) {
    UrlAskCard card(parent, title, body, okText);
    return card.Run();
}

bool AddCustomMode(const QString& name, const QString& desc, const QString& type,
                   const QString& tpl, int scope, const QString& owner, QString* err) {
    if (name.isEmpty()) { if (err) *err = QStringLiteral("搜索模式名不能为空"); return false; }
    if (tpl.isEmpty()) { if (err) *err = QStringLiteral("搜索模式模板不能为空"); return false; }
    if (type != QLatin1String("wildcard") && type != QLatin1String("regex") &&
        type != QLatin1String("sql") && type != QLatin1String("lua") &&
        type != QLatin1String("lua-exec")) {
        if (err) *err = QStringLiteral("搜索模式类型非法: ") + type;
        return false;
    }
    for (const CustomMode& m : App::Get().customModes) {
        if (m.name.compare(name, Qt::CaseInsensitive) == 0 &&
            ((scope == 1 && m.scope == 1 && m.ownerName == owner) ||
             (scope == 0 && m.scope == 0))) {
            if (err) *err = QStringLiteral("同名搜索模式已存在: ") + name;
            return false;
        }
    }
    if (App::Get().customModes.size() >= 100) {
        if (err) *err = QStringLiteral("搜索模式数量已达上限 100，新增被拒绝");
        return false;
    }
    CustomMode cm;
    cm.id = QStringLiteral("m") + QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
    cm.name = Clean(name, kMaxModeName);
    cm.desc = Clean(desc, kMaxDesc);
    cm.type = type;
    cm.tpl = Clean(tpl, kMaxTemplate);
    cm.scope = scope == 1 ? 1 : 0;
    cm.ownerName = cm.scope == 1 ? owner : QString();
    App::Get().customModes.prepend(cm);
    SaveCustomModes(&App::Get());
    return true;
}

bool RemoveCustomModeById(const QString& id, QString* err) {
    if (id.isEmpty()) {
        if (err) *err = QStringLiteral("搜索模式标识为空");
        return false;
    }
    for (int i = 0; i < App::Get().customModes.size(); ++i) {
        if (App::Get().customModes.at(i).id != id) continue;
        App::Get().customModes.remove(i);
        SaveCustomModes(&App::Get());
        return true;
    }
    if (err) *err = QStringLiteral("搜索模式不存在");
    return false;
}

} // namespace

/* ==================== UrlProtocol ==================== */

namespace {
int s_urlCmdDepth = 0;
}

UrlProtocol& UrlProtocol::Instance() {
    static UrlProtocol p;
    return p;
}

bool UrlProtocol::CommandInFlight() {
    return s_urlCmdDepth > 0;
}

bool UrlProtocol::ExtractFromArguments(const QStringList& args, QString* url, bool* fromDir) {
    if (url) url->clear();
    if (fromDir) *fromDir = false;
    for (int i = 1; i < args.size(); ++i) {
        const QString a = args.at(i);
        if (a.startsWith(QLatin1String("snailsearch://"), Qt::CaseInsensitive)) {
            if (url) *url = a;
            return true;
        }
    }
    for (int i = 1; i + 1 < args.size(); ++i) {
        if (args.at(i).compare(QLatin1String("/dir"), Qt::CaseInsensitive) != 0) continue;
        const QString dir = xjs::url::AbsoluteFilePath(args.at(i + 1));
        if (dir.isEmpty()) break;
        if (fromDir) *fromDir = true;
        QJsonArray msArr;
        msArr.append(QJsonObject{{QStringLiteral("路径"), dir}});
        const QString ms = QString::fromUtf8(QJsonDocument(msArr).toJson(QJsonDocument::Compact));
        const QJsonObject cfgObj{{QStringLiteral("失焦行为"), 1},
                                 {QStringLiteral("出现位置"), 2}};
        const QString cfg = QString::fromUtf8(QJsonDocument(cfgObj).toJson(QJsonDocument::Compact));
        /* 快速搜索窗 680×460 DIP；URL 的 size= 是物理像素，按主屏缩放折成物理值，
           否则 125%/150% 缩放下会得到一扇明显偏小的窗。 */
        const QScreen* screen = QGuiApplication::primaryScreen();
        const qreal dpr = screen ? screen->devicePixelRatio() : 1.0;
        const int pw = qRound(680.0 * dpr);
        const int ph = qRound(460.0 * dpr);
        if (url) {
            /* 不能链式 QString::arg：ms/cfg 的百分号编码里会出现 %22/%2F 这类串，
               后续 .arg(宽/高) 会把其中的 "%2" 当占位符替换，JSON 当场损坏。 */
            *url = QStringLiteral("snailsearch://new?ms=") + PercentEncode(ms) +
                   QStringLiteral("&ql=1&view=details&size=") + QString::number(pw) +
                   QLatin1Char(',') + QString::number(ph) +
                   QStringLiteral("&cfg=") + PercentEncode(cfg);
        }
        return true;
    }
    return false;
}

static void RetryExternalWhenEngineReady(const QString& url, XjsHostWindow* fallback,
                                         bool allowNewWindow, bool existed) {
    auto* timer = new QTimer(fallback);
    QObject::connect(timer, &QTimer::timeout, fallback,
                     [fallback, timer, url, allowNewWindow, existed]() {
                         if (App::Get().engine.Loading() || App::Get().engine.Scanning())
                             return;
                         timer->stop();
                         timer->deleteLater();
                         UrlProtocol::Instance().ApplyExternal(url, fallback, allowNewWindow,
                                                               existed);
                     });
    timer->start(400);
}

void UrlProtocol::ApplyExternal(const QString& url, XjsHostWindow* origin,
                                bool allowNewWindow, bool existed) {
    XjsHostWindow* fallback = MainOr(origin);
    if (!fallback) return;

    UrlReq req;
    QString parseErr;
    if (!Parse(url, &req, &parseErr)) {
        fallback->ActivateFromExternal();
        if (!parseErr.isEmpty()) fallback->ShowToast(parseErr, true);
        return;
    }

    /* market：打开插件商城（可带 id= 直达远程或已安装插件详情），不要求先建搜索窗。 */
    if (req.action == QLatin1String("market")) {
        QString marketErr;
        if (!XjsMarketWindow::Open(fallback, fallback->Cfg().topmost, req.marketId, &marketErr)) {
            fallback->ActivateFromExternal();
            if (!marketErr.isEmpty()) fallback->ShowToast(marketErr, true);
        }
        return;
    }

    /* close/dismiss：无 win= 关最近一个 URL 临时窗；没有则关主窗。绝不按档案重建目标。 */
    if (req.action == QLatin1String("close") || req.action == QLatin1String("dismiss")) {
        XjsHostWindow* target = nullptr;
        if (!req.winName.isEmpty()) {
            target = FindLiveByName(req.winName);
        } else {
            const QVector<XjsHostWindow*> all = HostWindowRegistry::Instance().All();
            for (int i = all.size() - 1; i >= 0; --i) {
                if (all.at(i) && all.at(i)->UrlTransient()) { target = all.at(i); break; }
            }
        }
        if (!target) target = MainOr(origin);
        if (target) target->PluginDismiss();
        return;
    }

    XjsHostWindow* target = nullptr;
    bool targetExisted = existed;

    /* focus/search：只唤起，绝不建窗。focus 恒主窗（win= 不改变唤起目标）；
       search 的 win= 命中存活窗，未给/未命中回落主窗。 */
    if (req.action == QLatin1String("focus") || req.action == QLatin1String("search")) {
        if (req.action == QLatin1String("focus")) target = MainOr(origin);
        else target = req.winName.isEmpty() ? nullptr : FindLiveByName(req.winName);
        if (!target) target = MainOr(origin);
        targetExisted = false;
        if (!req.hasAnyPayload() && req.forceUnknown.isEmpty()) {
            target->ActivateFromExternal();
            return;
        }
        ApplyRequest(target, req, targetExisted, true, true, nullptr);
        return;
    }

    /* new/open：ql 优先（按标记找存活/未打开档案/新建），其次 win= 命名档案，
       最后才是无槽新建。allowNewWindow=false 的冷启动/子进程转发落到 origin。 */
    const bool loading = App::Get().engine.Loading();
    const bool scanning = App::Get().engine.Scanning();
    if (req.ql && scanning) {
        /* /dir 合成 ql=1：首启/清库扫描期用户右键目录时，主窗已在跑，
           引擎仍拒绝新建窗。等扫描结束再套同一条 URL，避免右键丢动作。 */
        RetryExternalWhenEngineReady(url, fallback, allowNewWindow, existed);
        return;
    }
    if (req.NeedsSearchEngine() && (loading || scanning)) {
        /* 冷启动/数据库仍在加载：先把 URL 挂起，否则窗口会建出来但 ms/q
           落不到结果对象，表现为“快速搜索窗空链、结果仍是全库”。 */
        RetryExternalWhenEngineReady(url, fallback, allowNewWindow, existed);
        return;
    }
    if (scanning) {
        fallback->ShowToast(QStringLiteral("扫描中禁止新建窗口"), true);
        return;
    }
    if (req.ql) {
        bool quickExisted = false;
        if (XjsHostWindow* qw = ProfileWindowService::Instance().ResolveQuickLaunch(origin, &quickExisted)) {
            target = qw;
            targetExisted = quickExisted;
        } else {
            fallback->ShowToast(QStringLiteral("快速启动窗口创建失败"), true);
            return;
        }
    }
    if (!target && allowNewWindow && req.save && !req.winName.isEmpty()) {
        target = FindLiveByName(req.winName);
        if (target) {
            targetExisted = true;
        } else {
            App::Get().profiles.EnsureLoaded();
            int profileIdx = -1;
            for (int i = 0; i < App::Get().profiles.Items().size(); ++i) {
                if (App::Get().profiles.Items().at(i).name != req.winName) continue;
                profileIdx = i;
                break;
            }
            if (profileIdx >= 0) {
                const QString id = App::Get().profiles.Items().at(profileIdx).id;
                target = ProfileWindowService::Instance().Spawn(id, origin);
                if (target) {
                    targetExisted = true;
                } else {
                    fallback->ShowToast(QStringLiteral("命名档案窗打开失败: ") + req.winName, true);
                    return;
                }
            } else {
                QString spawnErr;
                XjsHostWindow* nw = SpawnVerified(origin, &spawnErr);
                if (!nw) {
                    fallback->ShowToast(spawnErr, true);
                    return;
                }
                const int pi = ProfileWindowService::Instance().IndexOfId(nw->ProfileId());
                QString renameErr;
                if (pi <= 0 || !ProfileWindowService::Instance().Rename(pi, req.winName, &renameErr)) {
                    if (pi > 0) ProfileWindowService::Instance().Remove(pi);
                    else { nw->hide(); nw->deleteLater(); }
                    fallback->ShowToast(QStringLiteral("命名窗口创建失败: ") +
                                            (renameErr.isEmpty() ? req.winName : renameErr), true);
                    return;
                }
                nw->SetUrlTransient(!req.save);
                target = nw;
                targetExisted = false;
                /* 新建命名窗由本次调用直接落参，不再递归 ApplyExternal：
                   递归会按名字找回自己，把 existed 误判成 true，cfg/scope/size 全被 force 闸拦掉。 */
            }
        }
    }
    if (!target) {
        if (allowNewWindow) {
            QString spawnErr;
            target = SpawnVerified(origin, &spawnErr);
            if (!target) {
                fallback->ShowToast(spawnErr, true);
                return;
            }
            target->SetUrlTransient(!req.save);
            targetExisted = false;
        } else {
            target = origin ? origin : fallback;
            targetExisted = existed;
        }
    }
    ApplyRequest(target, req, targetExisted, true, true, nullptr);
}

bool UrlProtocol::ApplyFromTextTo(XjsHostWindow* target, const QString& url, QString* err) {
    if (err) err->clear();
    if (!target) {
        if (err) *err = QStringLiteral("目标窗口不存在");
        return false;
    }
    UrlReq req;
    QString parseErr;
    if (!Parse(url, &req, &parseErr)) {
        if (err) *err = parseErr;
        return false;
    }
    if (req.hkAct) {
        if (err) *err = QStringLiteral("插件 url.run 不允许 hotkey= 参数");
        return false;
    }
    if (req.addMode || req.delMode) {
        if (err) *err = QStringLiteral("插件 url.run 不允许 addmode/delmode 参数");
        return false;
    }
    if (req.action == QLatin1String("market")) {
        QString marketErr;
        if (!XjsMarketWindow::Open(target, target->Cfg().topmost, req.marketId, &marketErr)) {
            if (err) *err = marketErr.isEmpty() ? QStringLiteral("打开插件商城失败") : marketErr;
            return false;
        }
        if (err && !req.notes.isEmpty()) *err = req.notes.join(QStringLiteral("；"));
        return true;
    }
    if (!req.runPath.isEmpty() || req.action == QLatin1String("run")) {
        if (err) *err = QStringLiteral("插件调用不支持 run (要打开文件请走 open_item 或自己 ShellExecute)");
        return false;
    }
    ++s_urlCmdDepth;
    QString notes;
    ApplyRequest(target, req, true, false, false, &notes);
    --s_urlCmdDepth;
    /* 与参照 url.run 契约一致：已执行 = 成功；err 里可以带“force 含未知项 / 坏 JSON 已忽略”这类提示。 */
    if (err && !notes.isEmpty()) *err = notes;
    return true;
}

void UrlProtocol::ApplyRequest(XjsHostWindow* w, const UrlReq& req, bool existed,
                               bool ui, bool activate, QString* error) {
    if (!w) return;
    XjsSearchWindow& win = w->Window();
    AppWindowConfig& cfg = w->Cfg();
    QStringList notes = req.notes;
    if (!req.badJson.isEmpty()) {
        notes.prepend(QStringLiteral("这条链接有参数没被读懂, 已整条忽略: ") + req.badJson);
    }
    if (!req.forceUnknown.isEmpty()) {
        notes << QStringLiteral("force 含未知项 (已忽略): ") + req.forceUnknown +
                     QStringLiteral(" (可用: mode/view/preview/zoom/skin/pos/size/cfg/scope/sort/order/filter/cat/hotkey/pinyinfull/pinyininitial/pinyinexact/wildstar/wildq/fullwidth/casesensitive/emptyall/homophone/simptrad/engabbrev/all)");
    }
    auto allow = [&](unsigned bit) { return ForceAllows(req, bit, existed); };
    bool cfgDirty = false;

    /* 模式 / 视图 / 预览 / 缩放 / 皮肤：逐项过 force。 */
    if (req.mode >= 0 && allow(xjs::url::ForceMode)) {
        w->ApplySearchMode(req.mode);
        cfgDirty = true;
    }

    if (!req.view.isEmpty() && allow(xjs::url::ForceView)) {
        int vm = 1;
        if (req.view == QLatin1String("dense")) vm = 0;
        else if (req.view == QLatin1String("list")) vm = 1;
        else if (req.view == QLatin1String("details")) vm = 2;
        else if (req.view == QLatin1String("medium")) vm = 3;
        else if (req.view == QLatin1String("large")) vm = 4;
        w->ApplyViewMode(vm);
        cfgDirty = true;
    }

    if (req.preview >= 0 && allow(xjs::url::ForcePreview)) {
        const bool on = req.preview != 0;
        if (win.PreviewVisible() != on) {
            win.SetPreviewVisible(on);
            cfg.preview = on;
        }
        if (on) w->PreparePreview();
        w->update();
        cfgDirty = true;
    }

    if (req.zoom >= 5 && req.zoom <= 20 && req.zoom != w->UiZoom() &&
        allow(xjs::url::ForceZoom)) {
        w->ApplyUiZoom(req.zoom);
        cfgDirty = true;
    }

    if (!req.skin.isEmpty() && req.skin != cfg.skinName && allow(xjs::url::ForceSkin)) {
        bool known = false;
        for (const QString& n : EnumerateSkinNames())
            if (n == req.skin) { known = true; break; }
        if (known) {
            /* 走宿主换肤单一入口：只改本窗皮肤与档案，全局镜像仅在本窗为前台时更新。 */
            if (w->ApplySkinByName(req.skin)) {
                cfgDirty = true;
            } else {
                notes << QStringLiteral("皮肤加载失败: ") + req.skin;
            }
        } else {
            notes << QStringLiteral("皮肤名不存在: ") + req.skin;
        }
    }

    /* 初始几何：pos/size 任一项按位放行，未给分量沿用现值。 */
    {
        const bool fPos = allow(xjs::url::ForcePos);
        const bool fSize = allow(xjs::url::ForceSize);
        const bool hasPos = req.winX != INT_MIN && req.winY != INT_MIN;
        const bool hasSize = req.winW > 0 && req.winH > 0;
        if ((fPos && hasPos) || (fSize && hasSize)) {
            const QRect r = w->frameGeometry();
            w->ApplyWindowRectPixels((fPos && hasPos) ? req.winX : r.left(),
                                     (fPos && hasPos) ? req.winY : r.top(),
                                     (fSize && hasSize) ? req.winW : r.width(),
                                     (fSize && hasSize) ? req.winH : r.height());
            const int pi = App::Get().profiles.IndexOfId(w->ProfileId());
            if (pi >= 0) {
                App::Get().profiles.Items()[pi].rect = w->geometry();
                App::Get().profiles.Save();
            }
        }
    }

    /* 初始排序：写入本窗档案默认排序，并立即给结果对象套用（首搜前设好）。 */
    QString sortPendField;
    bool sortPendAsc = false;
    if (!req.sortField.isEmpty() && allow(xjs::url::ForceSort)) {
        const bool asc = req.sortAsc >= 0 ? req.sortAsc == 1 : false;
        win.Eng().SetSortField(req.sortField, asc);
        cfg.sortField = req.sortField;
        cfg.sortAsc = asc;
        sortPendField = req.sortField;
        sortPendAsc = asc;
        cfgDirty = true;
    }

    /* 搜索范围：每窗结构化白名单（与设置-搜索匹配同一档案字段），写本窗引擎并即时落档；
       无搜索内容时末尾补一次现词重搜。 */
    bool scopeChanged = false;
    if (req.hasScope && !req.scope.entries.isEmpty() && allow(xjs::url::ForceScope)) {
        QJsonArray arr;
        for (const xjs::url::ScopeEntry& e : req.scope.entries) {
            arr.append(QJsonObject{{QStringLiteral("路径"), e.path},
                                   {QStringLiteral("递归子目录"), e.recursive}});
        }
        const QJsonObject scopeObj{{QStringLiteral("搜索范围"), arr}};
        win.Eng().SetScopeFilter(
            QString::fromUtf8(QJsonDocument(scopeObj).toJson(QJsonDocument::Compact)));
        cfg.scopeDefined = true;
        cfg.scopeOn = true;
        cfg.scope = arr;
        w->PersistConfig();
        scopeChanged = true;
    }

    /* 十一项匹配开关：三态命中才覆写；有变更则把整份设置下推本窗引擎。 */
    bool matchChanged = false;
    {
        SearchMatchConfig& m = cfg.match;
        auto applyBit = [&](int v, bool* dst) {
            if (v >= 0) { *dst = v != 0; matchChanged = true; }
        };
        if (allow(xjs::url::ForcePinyinFull)) applyBit(req.mPf, &m.fullPinyin);
        if (allow(xjs::url::ForcePinyinInitial)) applyBit(req.mPi, &m.initialPinyin);
        if (allow(xjs::url::ForcePinyinExact)) applyBit(req.mPe, &m.pinyinExact);
        if (allow(xjs::url::ForceWildStar)) applyBit(req.mWs, &m.star);
        if (allow(xjs::url::ForceWildQ)) applyBit(req.mWq, &m.question);
        if (allow(xjs::url::ForceFullWidth)) applyBit(req.mFw, &m.fullWidth);
        if (allow(xjs::url::ForceCaseSensitive)) applyBit(req.mCs, &m.caseSensitive);
        if (allow(xjs::url::ForceEmptyAll)) applyBit(req.mEa, &m.emptyShowsAll);
        if (allow(xjs::url::ForceSimpTrad)) applyBit(req.mTs, &m.simpTrad);
        if (allow(xjs::url::ForceEngAbbrev)) applyBit(req.mEab, &m.englishAbbr);
        if (req.mHt >= 0 && allow(xjs::url::ForceHomophone)) {
            m.homophone = qBound(0, req.mHt, 2);
            matchChanged = true;
        }
        if (matchChanged) {
            QJsonObject o;
            o.insert(QStringLiteral("支持首拼"), m.initialPinyin);
            o.insert(QStringLiteral("支持全拼"), m.fullPinyin);
            o.insert(QStringLiteral("拼音完整匹配"), m.pinyinExact);
            o.insert(QStringLiteral("支持星号"), m.star);
            o.insert(QStringLiteral("支持问号"), m.question);
            o.insert(QStringLiteral("匹配全角"), m.fullWidth);
            o.insert(QStringLiteral("区分大小写"), m.caseSensitive);
            o.insert(QStringLiteral("搜索词为空时显示所有文件"), m.emptyShowsAll);
            o.insert(QStringLiteral("简繁互搜"), m.simpTrad);
            o.insert(QStringLiteral("英文混合缩写"), m.englishAbbr);
            o.insert(QStringLiteral("同音别字容错"), m.homophone);
            win.Eng().SetSearchSettings(
                QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
            cfgDirty = true;
        }
    }

    bool cfgDirtyFromCfg = false;
    if (req.hasCfg && allow(xjs::url::ForceCfg))
        ApplyCfgObject(w, req.cfg, &notes, &cfgDirtyFromCfg);
    if (cfgDirtyFromCfg) cfgDirty = true;

    if (req.hasDrvProg && allow(xjs::url::ForceCfg)) {
        cfg.driveBar = (req.drvProg < 0 || req.drvProg > 2) ? 1 : req.drvProg;
        w->update();
        cfgDirty = true;
    }

    /* 只给了 cfg= 没给 pos=：出现位置档若被改，立即按新档落位（与配置页同一条 ApplyAppearPos）。 */
    if (req.winX == INT_MIN) w->ApplyAppearPos();

    /* hotkey：只对持久窗生效；外部链接先确认，插件入口已在上层拒绝。 */
    if (req.hkKind != 0) {
        if (w->UrlTransient()) {
            notes << QStringLiteral("临时窗口不支持 hotkey；要持久请用 save=1&win=名称");
        } else if (req.hkKind == 3) {
            notes << req.hkWhy;
        } else if (ui && allow(xjs::url::ForceHotkey)) {
            const bool clearing = req.hkKind == 2;
            const QString body = clearing
                ? Fmt(Tr(QStringLiteral("URL协议.热键确认.清除说明")),
                      {WinLabel(w->ProfileName())})
                : Fmt(Tr(QStringLiteral("URL协议.热键确认.说明")),
                      {HotkeyText(req.hkMod, req.hkVk), WinLabel(w->ProfileName())});
            if (ConfirmBox(w, Tr(QStringLiteral("URL协议.热键确认")), body,
                           clearing ? Tr(QStringLiteral("通用词.删除"))
                                    : Tr(QStringLiteral("通用词.保存")))) {
                const int mod = clearing ? 0 : req.hkMod;
                const int vk = clearing ? 0 : req.hkVk;
                if (HotkeyService::Instance().Apply(w->ProfileId(), mod, vk)) {
                    cfg.hotkeyMod = mod;
                    cfg.hotkeyVk = vk;
                    w->PersistConfig();
                } else {
                    notes << QStringLiteral("快捷键注册失败 (已被其它程序占用): ") +
                                 HotkeyText(mod, vk);
                }
            } else {
                notes << Tr(QStringLiteral("URL协议.已取消"));
            }
        }
    }

    /* 分类筛选：多选名称用顿号回填本窗显示串，引擎按同一串过滤。
       与参照一样放在 delmode/cleartags/addmode/搜索之前：首搜就带筛选，
       避免 addmode 先 StartSearch 一次、筛选套上后又补搜一次。 */
    bool filterChanged = false;
    if (!req.filterRaw.isEmpty() && allow(xjs::url::ForceFilter)) {
        const QStringList picked = ParseFilterNames(req.filterRaw, win.FilterCategories());
        if (!picked.isEmpty()) {
            const bool all = picked.contains(QStringLiteral("全部"));
            QStringList effective = picked;
            if (all) effective.removeAll(QStringLiteral("全部"));
            const QString joined = effective.isEmpty() ? QStringLiteral("全部")
                                                       : effective.join(QStringLiteral("、"));
            win.SetFilterName(effective.isEmpty() ? QString() : joined);
            win.Eng().SetFilter(joined);
            filterChanged = true;
            cfgDirty = true;
        } else {
            notes << QStringLiteral("分类名未识别，筛选未改: ") + Preview(req.filterRaw, 80);
        }
    }

    /* 模式删除先于新增（参照 UrlApply 顺序：delmode → clearTags → addmode），
       两者同名同时出现时删的是原有那条，不会把刚新增的模式又删掉。 */
    if (req.delMode && ui) {
        const CustomMode* cm = FindModeByName(req.delName, w->ProfileName());
        if (!cm) {
            notes << QStringLiteral("搜索模式不存在 (本窗可见范围): ") + req.delName;
        } else {
            const QString id = cm->id;
            const QString type = cm->type;
            const QString scope = ScopeText(cm->scope, cm->ownerName);
            const QString body = Fmt(Tr(QStringLiteral("URL协议.删除模式确认.说明")),
                                     {req.delName, type, scope});
            if (ConfirmBox(w, Tr(QStringLiteral("URL协议.删除模式确认")), body,
                           Tr(QStringLiteral("通用词.删除")))) {
                QString derr;
                if (RemoveCustomModeById(id, &derr))
                    w->PurgeModeTags(id);
                else
                    notes << derr;
            } else {
                notes << Tr(QStringLiteral("URL协议.已取消"));
            }
        }
    }

    /* 清空旧胶囊链要在新增模式之前（参照顺序 delmode → clearTags → addmode），
       否则刚挂上的模式标签会被这一句一起清掉。 */
    if (req.clearTags) {
        win.ClearTags();
        w->TagsRemoved(0, INT_MAX);
    }

    bool addModeDone = false;
    XjsHostWindow* addDest = nullptr;
    if (req.addMode && ui) {
        QString body = Fmt(Tr(QStringLiteral("URL协议.添加模式确认.说明")),
                           {req.addName, req.addType, ScopeText(req.addPriv, w->ProfileName()),
                            req.addTpl.isEmpty() ? QStringLiteral("-") : req.addTpl});
        const bool many = HostWindowRegistry::Instance().All().size() > 1;
        QStringList actions;
        actions << Tr(QStringLiteral("菜单.仅本窗口"))
                << Tr(QStringLiteral("模式对话框.全局共享"));
        if (many) actions << Tr(QStringLiteral("URL协议.选其它窗口"));
        UrlModeCard card(w, Tr(QStringLiteral("URL协议.添加模式确认")), body, actions);
        const int picked = card.Run();
        XjsHostWindow* dest = w;
        int scope = 1;
        if (picked < 0) {
            dest = nullptr;
            notes << Tr(QStringLiteral("URL协议.已取消"));
        } else if (picked == 1) {
            scope = 0;
        } else if (picked == 2 && many) {
            const QString chosenName = PickModeWindow(w, card.AnchorGlobal(picked));
            dest = FindLiveByName(chosenName);
            if (!dest || dest->UrlTransient()) {
                notes << Tr(QStringLiteral("URL协议.已取消"));
                dest = nullptr;
            }
            scope = 1;
        }
        if (dest) {
            QString aerr;
            if (AddCustomMode(req.addName, req.addDesc, req.addType, req.addTpl,
                              scope, scope == 1 ? dest->ProfileName() : QString(), &aerr)) {
                const CustomMode* cm = nullptr;
                for (const CustomMode& m : App::Get().customModes) {
                    if (m.name.compare(AsciiTrim(req.addName), Qt::CaseInsensitive) != 0) continue;
                    if (m.scope != scope) continue;
                    if (scope == 1 && m.ownerName != dest->ProfileName()) continue;
                    cm = &m;
                    break;
                }
                if (cm) {
                    addDest = dest;
                    dest->ActivateFromExternal();
                    if (req.hasQ && !req.q.isEmpty()) dest->Window().SetTailText(req.q);
                    AddCustomModeTag(dest->Window(), *cm);
                    dest->StartSearch(true, true);
                    addModeDone = true;
                }
            } else {
                notes << aerr;
            }
        }
    }

    /* 搜索执行：addMode > modeName > ms > q > 仅切模式/范围。 */
    bool contentHandled = false;
    bool alreadySearched = false;
    bool record = false;
    const bool addModeRequested = req.addMode;
    if (addModeDone) {
        alreadySearched = true;
    } else if (addModeRequested) {
        /* addmode 是独占搜索分支：确认取消/落盘失败时不再拿 q/ms/modeName 强行搜索
           （参照 UrlApply 的 addMode 分支；否则用户点了取消，链接仍会改查询）。 */
    } else if (!req.modeName.isEmpty()) {
        const CustomMode* cm = FindModeByName(req.modeName, w->ProfileName());
        if (cm) {
            if (req.hasQ && !req.q.isEmpty()) win.SetTailText(req.q);
            AddCustomModeTag(win, *cm);
            contentHandled = true;
            record = true;
        } else if (req.hasQ && !req.q.isEmpty()) {
            win.SetText(req.q, false);
            contentHandled = true;
            record = true;
        } else {
            notes << QStringLiteral("自定义搜索模式不存在: ") + req.modeName;
        }
    } else if (req.hasMs && req.msOk) {
        win.SetText(QString(), false);
        w->TagsRemoved(0, INT_MAX);
        const int defMode = req.mode >= 0 ? req.mode : win.Mode();
        for (const UrlMsStage& st : req.msStages) {
            if (!st.path.isEmpty()) {
                AddPathTag(win, st.path);
            } else if (!st.word.isEmpty()) {
                const int m = st.mode >= 0 ? st.mode : defMode;
                AddLiteralTag(win, st.name, st.word, m);
            }
        }
        if (req.hasQ && !req.q.isEmpty()) win.SetTailText(req.q);
        win.RefreshTagsLayout();
        contentHandled = true;
        record = true;
    } else if (req.hasQ && !req.q.isEmpty()) {
        win.SetText(req.q, false);
        win.CommitInlineTags();   /* q= 是整串提交：框里的 @档:值 必须落成胶囊（与手输回车同口径） */
        contentHandled = true;
        record = true;
    }

    /* 分类筛选已在上方、搜索执行之前套用；这里只保留筛选变更后的补搜判定。 */
    bool searchNow = false;
    if (contentHandled) {
        searchNow = true;
    } else if (alreadySearched) {
        /* addmode 的 StartSearch 已带上前面套好的筛选，不再补搜。 */
        searchNow = false;
    } else if (req.mode >= 0 && allow(xjs::url::ForceMode)) {
        searchNow = true;
    } else if (scopeChanged) {
        searchNow = true;
    } else if (matchChanged) {
        searchNow = true;
    } else if (filterChanged) {
        searchNow = true;
    } else if (req.clearTags) {
        searchNow = true;
    }

    /* addmode 未落地（取消/失败）时，本链接不再触发任何搜索。 */
    if (addModeRequested && !addModeDone) searchNow = false;

    if (activate) {
        if (addDest && addDest != w) addDest->ActivateFromExternal();
        else w->ActivateFromExternal();
    }

    if (searchNow) {
        w->StartSearch(true, record);
    } else if (!sortPendField.isEmpty()) {
        w->ApplyUrlSortField(sortPendField, sortPendAsc);
    }

    /* 文件动作与搜索可并存；失败只回执，不打断查询。 */
    if (!req.revealPath.isEmpty()) {
        if (!QFileInfo::exists(req.revealPath))
            notes << QStringLiteral("定位失败, 路径不存在: ") + req.revealPath;
        else if (!xjs::RevealInFolder(req.revealPath))
            notes << QStringLiteral("定位失败 (取不到该路径的位置): ") + req.revealPath;
    }
    if (!req.propsPath.isEmpty()) {
        if (!QFileInfo::exists(req.propsPath))
            notes << QStringLiteral("看属性失败, 路径不存在: ") + req.propsPath;
        else
            w->ShowProperties(QStringList{req.propsPath});
    }
    if (!req.runPath.isEmpty()) {
        if (xjs::url::IsExecutableFilePath(req.runPath))
            notes << QStringLiteral("已拒绝打开: 该文件属可执行/脚本类, URL 协议不运行任何程序");
        else if (ui)
            w->ShowUrlRunAsk(req.runPath);
    }

    if (req.hasSettings) {
        const QString catText = (req.settingsCat == QLatin1String("1") ||
                                 req.settingsCat.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
                                    ? QStringLiteral("通用") : req.settingsCat;
        int cat = -1;
        for (int i = 0; i < 15; ++i) {
            if (catText == QString::fromUtf8(kSettingsCats[i]))
                { cat = i; break; }
        }
        if (cat < 0) {
            QStringList avail;
            for (const char* c : kSettingsCats) avail << QString::fromUtf8(c);
            notes << QStringLiteral("设置分类名未识别: ") + catText +
                         QStringLiteral(" (可用: ") + avail.join(QStringLiteral("、")) + QStringLiteral(")");
        } else {
            w->OpenSettingsWindow(cat);
        }
    }

    if (cfgDirty) w->PersistConfig();
    w->update();
    if (!error) {
        if (!notes.isEmpty()) w->ShowToast(notes.join(QStringLiteral("；")), true);
    } else {
        *error = notes.join(QStringLiteral("；"));
    }
}

/* ==================== 宿主薄转发 ==================== */

void XjsHostWindow::ApplyExternalUrl(const QString& url, bool allowNewWindow, bool existed) {
    UrlProtocol::Instance().ApplyExternal(url, this, allowNewWindow, existed);
}

void XjsHostWindow::ShowUrlRunAsk(const QString& path) {
    if (m_confirm.Active() || m_del.Active()) return;
    m_ask.Begin(ConfirmAskKind::UrlRun);
    m_ask.SetPath(path);
    QString desc = Fmt(Tr(QStringLiteral("URL协议.打开确认.说明")), {path});
    desc.replace(QLatin1Char('\n'), QLatin1Char(' '));
    m_confirm.Open(Tr(QStringLiteral("URL协议.打开确认")), desc,
                   Tr(QStringLiteral("通用词.打开")), Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::WideAccentStyle(), XjsBlurBackdrop(grab()));
    update();
}

void XjsHostWindow::OpenUrlRunTarget(const QString& path) {
    if (!QFileInfo::exists(path)) {
        ShowConfirmAsk(ConfirmAskKind::Missing, {}, path);
        return;
    }
    const int fileId = m_win.Eng().FileIdByPath(path);
    if (PluginHost::Instance().TakeOpen(path, fileId, PluginToken())) {
        RefreshStatus();
        return;
    }
    if (fileId >= 0 && m_session.Cfg().openScore > 0) {
        /* 与列表打开同一入口：写队列忙时排队，落库后注册表统一清缓存并按文件ID归位选中 */
        m_win.Eng().SubmitRating(fileId, m_session.Cfg().openScore);
    }
    OpenPath(path, m_session.Cfg().elevation, m_session.Cfg().asyncOpen);
    if (m_session.Cfg().openHide) hide();
    RefreshStatus();
}

} // namespace xjs



