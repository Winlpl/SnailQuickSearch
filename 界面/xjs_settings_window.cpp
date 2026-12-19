#include "xjs_settings_window.h"
#include "xjs_path.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#else
#include <unistd.h>
#endif

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QGuiApplication>
#include <QHash>
#include <QHideEvent>
#include <QInputMethodEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QDateTime>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QSet>
#include <QStorageInfo>
#include <QSysInfo>
#include <QTimer>
#include <QTimerEvent>
#include <QTimeZone>
#include <QUrl>
#include <QWheelEvent>
#include <QWindow>
#if defined(Q_OS_LINUX) && QT_CONFIG(xcb)
#include <QGuiApplication>
#include <QtGui/qguiapplication_platform.h>
#include <xcb/xcb.h>
#endif

#include "xjs_app.h"
#include "xjs_category_icons.h"
#include "xjs_crash.h"
#include "xjs_chrome.h"
#include "xjs_config.h"
#include "xjs_dims.h"
#include "xjs_i18n.h"
#include "xjs_menu.h"
#include "xjs_path_rule.h"
#include "xjs_search_window.h"
#include "xjs_settings_host_port.h"
#include "xjs_settings_system_port.h"

namespace xjs {

static SettingsSystemPort* s_settingsSystemPort = nullptr;

void SetSettingsSystemPort(SettingsSystemPort* port) {
    s_settingsSystemPort = port;
}

Engine& XjsSettingsWindow::Eng() const {
    /* 设置窗必须绑定 owner；无 owner 是生命周期错误（调试版断言），
       正式版回落到主引擎，绝不让回落再调用自己（旧写法会无限递归）。 */
    Q_ASSERT(m_host);
    return m_host ? m_host->Eng() : App::Get().engine;
}
namespace {

/* 参照宿主在 96 DPI 下的 caption+border 口径（W40 实测 16×39；随 DPI 同比缩放）。
   参照 CreateWindowExW / WM_GETMINMAXINFO 用的是含装饰的外沿尺寸，Qt 的 size/minimumSize
   是客户区，两者换算只认这一组常量，避免再出现“外沿当客户区”。 */
constexpr int kRefFrameW = 16;
constexpr int kRefFrameH = 39;

/* 右缘内容滚动条几何：渲染、命中、拖动三处共用。返回 false = 内容不超高，条不显示。 */
static bool SettingsScrollBarGeom(qreal vh, qreal contentH, qreal scroll,
                                  qreal* thumbY, qreal* thumbH, qreal* maxScroll) {
    if (vh <= 1 || contentH <= vh) return false;
    const qreal maxS = contentH - vh;
    const qreal trackH = vh - 8;
    const qreal th = qMax<qreal>(24, vh / contentH * trackH);
    *thumbH = th;
    *thumbY = 4 + (scroll / maxS) * (trackH - th);
    *maxScroll = maxS;
    return true;
}

constexpr qreal kSideMin = 132, kSideMax = 240;
constexpr qreal kSideTop = 16, kSideItemH = 36, kSideGap = 4, kSideIndent = 24;
/* 参照 s_set.winTreeOpen（xjs_settings_internal.h 248）是进程级设置状态，建新设置窗不重置；
   本工程原先放成员，设置窗销毁重建会回到展开态。唯一副本放这里，不落配置键。 */
static bool s_sideTreeOpen = true;
constexpr qreal kCardRadius = 12, kCardTitleH = 48, kCardPad = 18;
constexpr qreal kRowPlainH = 50, kRowDescH = 74;
constexpr qreal kCtrlH = 32, kCtrlR = 8;
constexpr qreal kSwitchW = 42, kSwitchH = 24;
constexpr int    kAppearActBase = 380;   /* 出现位置网格：格 action = 380 + 档位值 */
constexpr int    kDriveActBase = 4700;   /* 驱动器容量条网格：格 action = 4700 + 档位值 */
constexpr int    kTimeActBase = 4800;    /* 时间显示方式网格：格 action = 4800 + 档位值 */
constexpr int    kViewActBase = 4900;    /* 视图模式网格：格 action = 4900 + 档位值 */
constexpr int    kFilterModeActBase = 5300;  /* 筛选框位置网格：格 action = 5300 + 档位值（避开皮肤 5000–5299） */
/* 性能统计明细树（加载/保存/遍历/同步）：节点行高、每层缩进、列头高、指标列右对齐间距；
   行高测量与绘制共用同一组常量，改一处即两侧同步。 */
constexpr qreal kPerfTreeIndent = 18.0;
constexpr qreal kPerfTreeRowH = 24.0;
constexpr qreal kPerfTreeHeadH = 22.0;
constexpr qreal kPerfTreeColGap = 10.0;
constexpr int   kPerfTreeCols = 6;
static const char* const kPerfTreeColHeads[kPerfTreeCols] = {
    "耗时", "次数", "平均", "自身", "占父", "吞吐"
};

/* 默认排序预设（参照 SORT_PRESETS 七档）：label 是语言键，field 是结果对象排序字段。
   每窗档案里的 排序字段/排序方向 是“重建时套用的初始默认”，点表头改的是实时排序，不写这里。 */
struct SortPreset { const char* label; const char* field; bool asc; };
static const SortPreset kSortPresets[7] = {
    { "排序预设.评分从高到低", "文件评分", false },
    { "排序预设.文件名AZ",     "文件名",   true  },
    { "排序预设.文件名ZA",     "文件名",   false },
    { "排序预设.修改时间新旧", "修改时间", false },
    { "排序预设.修改时间旧新", "修改时间", true  },
    { "排序预设.大小大小",     "文件大小", false },
    { "排序预设.大小小大",     "文件大小", true  },
};

static int DefaultSortPresetIndex(const AppWindowConfig& cfg) {
    if (cfg.sortField.isEmpty()) return 0;   /* 空 = 引擎默认 = 评分从高到低 */
    for (int i = 0; i < 7; ++i) {
        if (cfg.sortField == QString::fromUtf8(kSortPresets[i].field) &&
            cfg.sortAsc == kSortPresets[i].asc)
            return i;
    }
    return -1;   /* 档案里是 URL sort= 等写进来的其它字段 = 自定义 */
}
constexpr int    kSkinActBase = 5000;    /* 皮肤预览网格：格 action = 5000 + 皮肤序号（段宽 300 = 皮肤数上限，对齐参照 ACT_GRID_MENU 段宽断言） */
/* 内容搜索限制名单动作段（段宽 512，经典 0x?? 命令不冲突） */
constexpr int kRuleEditW = 1600, kRuleEditB = 2200;
constexpr int kRuleDelW  = 2800, kRuleDelB  = 3400;
constexpr int kRuleAddW  = 4100, kRuleAddB  = 4101;
constexpr qreal kTagPH = 28, kTagGap = 6, kTagTail = 32, kTagXZone = 20, kTagXMargin = 6;
constexpr int kTagCtxDelete = 9001;   /* 设置窗药丸右键菜单：删除（本窗菜单专用） */
/* 性能与内存页动作段（源码 392..398/1600..1603 的 Qt 独立编号，避开 1600 规则编辑段） */
constexpr int kPerfMemLock = 6000;
constexpr int kPerfLoadSw  = 6001, kPerfLoadClear = 6004, kPerfLoadCopy = 6007;
constexpr int kPerfScanSw  = 6002, kPerfScanClear = 6005, kPerfScanCopy = 6008;
constexpr int kPerfSyncSw  = 6003, kPerfSyncClear = 6006, kPerfSyncCopy = 6009;
constexpr int kPerfMemCopy = 6010;
constexpr int kRebuildAct = 7600;    /* 设置-索引页“重建”按钮（独立动作段，避开内容搜索 28） */
constexpr int kSyncDriveActBase = 7700;  /* 设置-索引页“文件同步”逐盘开关：action = 7700 + 列表下标 */
constexpr int kSyncRefreshAct = 7799;    /* 同步卡“刷新状态” */
constexpr int kSyncRescanActBase = 7800; /* 同步卡逐盘“重扫”：action = 7800 + 列表下标 */
constexpr int kSyncAdminRestartAct = 7899; /* 权限不足时“以管理员身份重启” */
constexpr int kSyncRebuildActBase = 7900; /* 同步卡逐盘“重建索引”：action = 7900 + 列表下标 */
constexpr int kSyncRemoveActBase = 7964;  /* 同步卡逐盘“移除索引”：action = 7964 + 列表下标 */
constexpr int kSyncMenuActBase = 8100;    /* 同步卡逐盘“维护”菜单：action = 8100 + 列表下标 */
constexpr int kExcludeAddAct = 8200;      /* 索引页“索引排除”添加目录 */
constexpr int kExcludeRemoveActBase = 8300; /* 索引页“索引排除”逐条取消：action = 8300 + 列表下标 */
constexpr int kExcludeRemoveActW = 600;     /* 逐条取消的动作段宽（8300..8899，避开 9001 右键菜单号） */

/* 排除路径比较键：与引擎一致，盘符根 "D:\\" 与 "D:" 视为同一项，普通目录去掉尾分隔符。 */
static QString ExcludePathKey(const QString& path) {
    QString p = QDir::toNativeSeparators(path).trimmed();
    while (p.size() > 2 && (p.endsWith(QLatin1Char('\\')) || p.endsWith(QLatin1Char('/'))))
        p.chop(1);
    return QDir::cleanPath(p);
}

/* 关于页：编译时间读自身 PE 头的 TimeDateStamp（链接时刻，Unix 秒 UTC），
   不用 __DATE__/__TIME__（增量重编会停在旧日期）。非 PE（Linux ELF）没有该字段，
   退回落盘时间；两者都只表示“手上这个构建”，报障时先看这一行。 */
static quint32 AboutReadU32(const QByteArray& b, int off) {
    if (off < 0 || off + 4 > b.size()) return 0;
    /* QByteArray::at 回 char（MSVC 默认有符号），先转 quint8 再拼，否则 ≥0x80 的字节会符号扩展 */
    return quint32(quint8(b.at(off))) | (quint32(quint8(b.at(off + 1))) << 8)
         | (quint32(quint8(b.at(off + 2))) << 16) | (quint32(quint8(b.at(off + 3))) << 24);
}

static bool AboutPeTimestamp(const QString& path, quint32* ts) {
    if (ts) *ts = 0;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray dos = f.read(0x40);
    if (dos.size() < 0x40 || dos.at(0) != 'M' || dos.at(1) != 'Z') return false;
    const quint32 peOff = AboutReadU32(dos, 0x3C);
    if (peOff < 0x40 || !f.seek(qint64(peOff))) return false;
    const QByteArray nt = f.read(0x18);
    if (nt.size() < 0x18 || nt.at(0) != 'P' || nt.at(1) != 'E'
        || nt.at(2) != '\0' || nt.at(3) != '\0') return false;
    const quint32 stamp = AboutReadU32(nt, 8);   /* IMAGE_FILE_HEADER.TimeDateStamp */
    if (stamp == 0 || !ts) return false;
    *ts = stamp;
    return true;
}

static QString AboutBuildTimeText() {
    quint32 stamp = 0;
    if (AboutPeTimestamp(QCoreApplication::applicationFilePath(), &stamp)) {
        const QDateTime t = QDateTime::fromSecsSinceEpoch(qint64(stamp), QTimeZone::UTC).toLocalTime();
        if (t.isValid()) return t.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    const QDateTime t = QFileInfo(QCoreApplication::applicationFilePath()).lastModified();
    return t.isValid() ? t.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
                       : Tr(QStringLiteral("设置.关于.未知"));
}

/* 关于页：本次进程是否真以管理员/root 权限运行（参照 XjsIsRunningAsAdmin）。 */
static bool AboutRunningAsAdmin() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD cb = sizeof(elev);
    const bool admin = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &cb)
                    && elev.TokenIsElevated != 0;
    CloseHandle(token);
    return admin;
#else
    return ::geteuid() == 0;
#endif
}

/* 关于页：系统 / 位数 / 权限 / 显示模式；Qt 宿主无旧版兼容档，显示模式固定标准自绘 */
static QString AboutEnvText() {
    QString os = QSysInfo::prettyProductName();
    if (os.isEmpty()) os = QSysInfo::productType();
    if (os.isEmpty()) os = Tr(QStringLiteral("设置.关于.未知"));
#ifdef Q_OS_WIN
    /* 现有版只报大类名 + 构建号，不把 26H2 这类营销名带进设置页 */
    if (os.startsWith(QStringLiteral("Windows 11"))) os = QStringLiteral("Windows 11");
    else if (os.startsWith(QStringLiteral("Windows 10"))) os = QStringLiteral("Windows 10");
    const QStringList kv = QSysInfo::kernelVersion().split(QLatin1Char('.'));
    if (kv.size() >= 3 && !os.contains(QStringLiteral("Build")))
        os += QStringLiteral(" (Build ") + kv.at(2) + QLatin1Char(')');
#endif
    return os
         + QStringLiteral(" · ")
         + (sizeof(void*) == 8 ? Tr(QStringLiteral("设置.关于.64位"))
                               : Tr(QStringLiteral("设置.关于.32位")))
         + QStringLiteral(" · ")
         + (AboutRunningAsAdmin() ? Tr(QStringLiteral("设置.关于.管理员权限"))
                                  : Tr(QStringLiteral("设置.关于.标准权限")))
         + QStringLiteral(" · ") + Tr(QStringLiteral("通用词.标准模式"));
}

/* 关于页“复制版本信息”：报障用，字段顺序与现有版 XjsSetVersionInfoText 同源 */
static QString AboutVersionInfoText(Engine& eng) {
    return Tr(QStringLiteral("设置.关于.版本信息模板"))
         + eng.Version()
         + Tr(QStringLiteral("设置.关于.换行软件版本")) + AppVersionText()
         + Tr(QStringLiteral("设置.关于.换行编译时间")) + AboutBuildTimeText()
         + Tr(QStringLiteral("设置.关于.换行运行环境")) + AboutEnvText()
         + QStringLiteral("\n界面显示模式: 标准 (Qt 自绘)");
}

/* 索引内存占用（字节 → 人类可读；与现有版 XjsFmtMemBytes 同口径） */
static QString FmtMemBytes(qlonglong b) {
    static const char* const kUnit[5] = {"B", "KB", "MB", "GB", "TB"};
    double v = double(b);
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    if (u == 0) return QString::number(b) + QStringLiteral(" B");
    return QString::number(v, 'f', 1) + QLatin1Char(' ') + QLatin1String(kUnit[u]);
}

/* 实时页数据签名（内存/性能分析 1s 刷新）：所有动态值拼成一行，变了才重建行模型 */
static QString PerfSignature(Engine& eng, SettingsHostPort* host) {
    if (!eng.Ready()) return QStringLiteral("0");
    QString s = eng.MemorySizeText();
    s += QLatin1Char('#') + QString::number(eng.MemorySize());
    s += QLatin1Char('#') + QString::number(eng.IconPendingCount());
    s += QLatin1Char('#') + QString::number(eng.SyncPendingCount());
    s += QLatin1Char('#') + QString::number(host ? host->PendingSearchIconsValue() : 0);
    s += QLatin1Char('#') + QString::number(eng.PerfSwitch(Engine::PerfArea::LoadSave));
    s += QLatin1Char('#') + QString::number(eng.PerfSwitch(Engine::PerfArea::Scan));
    s += QLatin1Char('#') + QString::number(eng.PerfSwitch(Engine::PerfArea::Sync));
    s += QLatin1Char('#') + eng.PerfData(Engine::PerfArea::LoadSave, Engine::PerfFormat::Json);
    s += QLatin1Char('#') + eng.PerfData(Engine::PerfArea::Scan, Engine::PerfFormat::Json);
    s += QLatin1Char('#') + eng.PerfData(Engine::PerfArea::Sync, Engine::PerfFormat::Json);
    return s;
}
constexpr int kFrlSizes[] = {0, 1, 2, 5, 10, 20, 50, 100, 200, 512, 1024};
constexpr int kFrlSizeN = int(sizeof(kFrlSizes) / sizeof(kFrlSizes[0]));

/* Qt 键 → Win32 虚拟键（与现有版录制同口径；只收有修饰键的组合） */
int VkOfQtKey(int key) {
    if (key >= Qt::Key_A && key <= Qt::Key_Z) return key;            /* 'A'..'Z' */
    if (key >= Qt::Key_0 && key <= Qt::Key_9) return key;            /* '0'..'9' */
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return 0x70 + (key - Qt::Key_F1);
    switch (key) {
    case Qt::Key_Space: return 0x20;
    case Qt::Key_Tab: return 0x09;
    case Qt::Key_Return: case Qt::Key_Enter: return 0x0D;
    case Qt::Key_Backspace: return 0x08;
    case Qt::Key_Insert: return 0x2D;
    case Qt::Key_Delete: return 0x2E;
    case Qt::Key_Home: return 0x24;
    case Qt::Key_End: return 0x23;
    case Qt::Key_PageUp: return 0x21;
    case Qt::Key_PageDown: return 0x22;
    case Qt::Key_Left: return 0x25;
    case Qt::Key_Up: return 0x26;
    case Qt::Key_Right: return 0x27;
    case Qt::Key_Down: return 0x28;
    default: return 0;
    }
}

QColor SkinBgTop(const Skin& s) { return s.bg1; }

/* MOD_* + VK → 现有版 XjsHotkeyText 同口径文字（Ctrl / Alt / Shift / Win 顺序） */
QString HotkeyText(int mod, int vk) {
    if (!vk) return QStringLiteral("未设置");
    QString s;
    if (mod & 0x0002) s += QStringLiteral("Ctrl + ");
    if (mod & 0x0001) s += QStringLiteral("Alt + ");
    if (mod & 0x0004) s += QStringLiteral("Shift + ");
    if (mod & 0x0008) s += QStringLiteral("Win + ");
    if (vk >= 'A' && vk <= 'Z') s += QChar(vk);
    else if (vk >= '0' && vk <= '9') s += QChar(vk);
    else if (vk >= 0x70 && vk <= 0x87) s += QStringLiteral("F%1").arg(vk - 0x6F);
    else s += QStringLiteral("VK_%1").arg(vk, 2, 16, QLatin1Char('0')).toUpper();
    return s;
}

QString LangName(const QString& code) {
    if (code == QLatin1String("auto")) {
        const QString key = QStringLiteral("通用词.自动跟随系统");
        const QString t = Tr(key);
        return t == key ? QStringLiteral("自动 (跟随系统)") : t;
    }
    if (code == QLatin1String("zh")) return QStringLiteral("简体中文");
    if (code == QLatin1String("zh-TW")) return QStringLiteral("繁體中文");
    if (code == QLatin1String("en")) return QStringLiteral("English");
    if (code == QLatin1String("ko")) return QStringLiteral("한국어");
    if (code == QLatin1String("ms")) return QStringLiteral("Bahasa Melayu");
    if (code == QLatin1String("th")) return QStringLiteral("ไทย");
    return code;
}

QString CatLabel(int cat) {
    switch (cat) {
    case 0: return Tr(QStringLiteral("设置分类.通用"));
    case 1: return Tr(QStringLiteral("设置分类.使用说明"));
    case 2: return Tr(QStringLiteral("设置分类.窗口"));
    case 3: return Tr(QStringLiteral("设置分类.外观"));
    case 4: return Tr(QStringLiteral("设置分类.列表"));
    case 5: return Tr(QStringLiteral("设置分类.搜索匹配"));
    case 6: return Tr(QStringLiteral("设置分类.打开"));
    case 7: return Tr(QStringLiteral("设置分类.窗口管理"));
    case 8: return Tr(QStringLiteral("设置分类.索引"));
    case 9: return Tr(QStringLiteral("设置分类.内容搜索限制"));
    case 10: return Tr(QStringLiteral("设置分类.分类与别名"));
    case 11: return Tr(QStringLiteral("设置分类.一句话收藏"));
    case 12: return Tr(QStringLiteral("设置分类.性能与内存"));
    case 13: return Tr(QStringLiteral("设置分类.赞助"));
    default: return Tr(QStringLiteral("设置分类.关于"));
    }
}

/* 侧栏 16×16 线性图标（几何锚点取自现有版 XjsSetCatIconDraw；stroke 1.2 圆头）。 */
void DrawCatIcon(QPainter& p, int cat, const QPointF& c, const QColor& col) {
    p.save();
    p.setPen(QPen(col, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    auto P = [&](qreal x, qreal y) { return QPointF(c.x() - 8 + x, c.y() - 8 + y); };
    auto seg = [&](qreal x1, qreal y1, qreal x2, qreal y2) { p.drawLine(P(x1, y1), P(x2, y2)); };
    auto rrect = [&](qreal x0, qreal y0, qreal x1, qreal y1, qreal r) {
        p.drawRoundedRect(QRectF(P(x0, y0), P(x1, y1)), r, r);
    };
    auto ell = [&](qreal ex, qreal ey, qreal rx, qreal ry) {
        p.drawEllipse(QRectF(c.x() - 8 + ex - rx, c.y() - 8 + ey - ry, rx * 2, ry * 2));
    };
    switch (cat) {
    case 0:   /* 通用：齿轮 */
        ell(8, 8, 2.5, 2.5);
        seg(8, 1.5, 8, 3.5);   seg(8, 12.5, 8, 14.5);
        seg(1.5, 8, 3.5, 8);    seg(12.5, 8, 14.5, 8);
        seg(3.4, 3.4, 4.8, 4.8);    seg(11.2, 11.2, 12.6, 12.6);
        seg(12.6, 3.4, 11.2, 4.8);  seg(4.8, 11.2, 3.4, 12.6);
        break;
    case 1:   /* 使用说明：翻开的书 */
        seg(8, 4.5, 8, 12.5);
        seg(8, 4.5, 2.5, 3.5);    seg(2.5, 3.5, 2.5, 11.5);    seg(2.5, 11.5, 8, 12.5);
        seg(8, 4.5, 13.5, 3.5);   seg(13.5, 3.5, 13.5, 11.5);  seg(13.5, 11.5, 8, 12.5);
        break;
    case 2:   /* 窗口：带标题栏的窗框 */
        rrect(2.5, 3, 13.5, 13, 1.5);
        seg(2.5, 6, 13.5, 6);
        break;
    case 3:   /* 外观：圆 + 十字 */
        ell(8, 8, 5.5, 5.5);
        seg(8, 2.5, 8, 13.5);
        seg(2.5, 8, 13.5, 8);
        break;
    case 4:   /* 列表：行卡 + 两条分隔线 */
        rrect(2, 2.5, 14, 13.5, 1.5);
        seg(2, 6.5, 14, 6.5);
        seg(2, 10.5, 14, 10.5);
        break;
    case 5:   /* 搜索匹配：双滑杆 */
        seg(2, 5, 14, 5);    ell(6, 5, 1.8, 1.8);
        seg(2, 11, 14, 11);  ell(10, 11, 1.8, 1.8);
        break;
    case 6:   /* 打开：盒 + 右向箭头 */
        seg(10, 3.5, 3.5, 3.5);  seg(3.5, 3.5, 3.5, 12.5);  seg(3.5, 12.5, 10, 12.5);
        seg(7, 8, 13, 8);
        seg(10.5, 5.5, 13, 8);   seg(13, 8, 10.5, 10.5);
        break;
    case 7:   /* 窗口管理：前后两窗 */
        seg(5.5, 3, 13.5, 3);    seg(13.5, 3, 13.5, 11);    seg(5.5, 3, 5.5, 5.5);
        rrect(2, 5.5, 10.5, 13.5, 1.5);
        break;
    case 8:   /* 索引：数据库圆柱 */
        ell(8, 3.5, 5.5, 2);
        seg(2.5, 3.5, 2.5, 12.5);  seg(13.5, 3.5, 13.5, 12.5);
        seg(2.5, 8, 4.3, 9.4);  seg(4.3, 9.4, 8, 10);  seg(8, 10, 11.7, 9.4);  seg(11.7, 9.4, 13.5, 8);
        seg(2.5, 12.5, 4.3, 13.9);  seg(4.3, 13.9, 8, 14.5);
        seg(8, 14.5, 11.7, 13.9);   seg(11.7, 13.9, 13.5, 12.5);
        break;
    case 9:   /* 内容搜索限制：文档 + 底缘上限线 */
        rrect(3, 2.5, 13, 11.5, 1.5);
        seg(5.5, 6, 10.5, 6);
        seg(5.5, 8.5, 9, 8.5);
        seg(2.5, 13.5, 13.5, 13.5);
        break;
    case 10:  /* 分类与别名：漏斗 */
        seg(2.5, 2.5, 13.5, 2.5);  seg(13.5, 2.5, 9.5, 7.5);  seg(9.5, 7.5, 9.5, 12.5);
        seg(9.5, 12.5, 6.5, 14);    seg(6.5, 14, 6.5, 7.5);    seg(6.5, 7.5, 2.5, 2.5);
        break;
    case 11:  /* 一句话收藏：书签 */
        seg(4.5, 2, 4.5, 14);
        seg(4.5, 2, 8, 5.5);
        seg(8, 5.5, 11.5, 2);
        seg(11.5, 2, 11.5, 14);
        break;
    case 12:  /* 性能与内存：仪表盘 + 指针 */
        seg(2.5, 9, 4.1, 5.1);  seg(4.1, 5.1, 8, 3.5);  seg(8, 3.5, 11.9, 5.1);  seg(11.9, 5.1, 13.5, 9);
        seg(8, 9, 10.8, 6.2);
        p.setBrush(col);
        p.drawEllipse(P(8, 9), 1.1, 1.1);
        break;
    case 13: { /* 赞助：心形 */
        QPainterPath heart;
        heart.moveTo(P(8, 13.2));
        heart.cubicTo(P(2.6, 9.3), P(2.8, 6.2), P(4.9, 5.0));
        heart.cubicTo(P(6.6, 4.2), P(8, 5.8), P(8, 7.0));
        heart.cubicTo(P(8, 5.8), P(9.4, 4.2), P(11.1, 5.0));
        heart.cubicTo(P(13.2, 6.2), P(13.4, 9.3), P(8, 13.2));
        p.setPen(QPen(col, 1.3));
        p.setBrush(Qt::NoBrush);
        p.drawPath(heart);
        break;
    }
    default:  /* 关于：信息圆 (i) */
        ell(8, 8, 5.5, 5.5);
        seg(8, 4.6, 8, 5.4);
        seg(8, 7.4, 8, 11.4);
        break;
    }
    p.restore();
}

} // namespace

QString XjsSettingsWindow::CategoryName() const { return CatLabel(m_cat); }

QStringList XjsSettingsWindow::CategoryLabels() {
    QStringList out;
    for (int i = 0; i < 15; ++i) out << CatLabel(i);
    return out;
}

int XjsSettingsWindow::CategoryFromLabel(const QString& name) {
    for (int i = 0; i < 15; ++i)
        if (CatLabel(i) == name) return i;
    return -1;
}

void XjsSettingsWindow::SyncTransientOwner() {
#if !defined(Q_OS_WIN)
    /* X11/Wayland：QWidget(owner) 只保证 Qt 内部父子关系；构造里 setWindowFlag(Qt::Window,true)
       会重建原生窗，transient parent 在这一步丢掉，WM 看不到 owned 关系（xprop 无 WM_TRANSIENT_FOR）。
       这里显式补一次，只从 owner 宿主窗派生，不新增状态。 */
    if (!m_ownerWidget) return;
    QWindow* self = windowHandle();
    QWindow* owe = m_ownerWidget->windowHandle();
    if (!self || !owe) return;
    self->setTransientParent(owe);   /* Wayland 走 Qt 内部路径 */
#if defined(Q_OS_LINUX) && QT_CONFIG(xcb)
    /* X11：Qt 6.5 在原生窗建好后再 setTransientParent 不会回写 ICCCM 属性，
       这里直接按 ICCCM 写 WM_TRANSIENT_FOR，openbox/其它 WM 才会按 owned 窗处理。 */
    if (auto* x11 = qApp->nativeInterface<QNativeInterface::QX11Application>()) {
        if (xcb_connection_t* c = x11->connection()) {
            xcb_window_t wid = static_cast<xcb_window_t>(self->winId());
            xcb_window_t ownerWid = static_cast<xcb_window_t>(owe->winId());
            xcb_change_property(c, XCB_PROP_MODE_REPLACE, wid, XCB_ATOM_WM_TRANSIENT_FOR,
                                XCB_ATOM_WINDOW, 32, 1, &ownerWid);
            xcb_flush(c);
        }
    }
#endif
#endif
}

void XjsSettingsWindow::SyncCaptionTheme() {
#ifdef Q_OS_WIN
    /* 参照 XjsSyncCaptionTheme：按当前皮肤 bg1 亮度决定 DWM 标题栏深浅（20 主 / 19 兜底）。
     * 只从 App::Get().skin 派生，不再存第二份“标题栏是否深色”的状态。 */
    HWND hwnd = reinterpret_cast<HWND>(winId());
    if (!hwnd) return;
    const QColor c = App::Get().skin.bg1;
    const bool dark = (0.2126 * c.red() + 0.7152 * c.green() + 0.0722 * c.blue()) < 127.5;
    BOOL v = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &v, sizeof(v)))
        && FAILED(DwmSetWindowAttribute(hwnd, 19, &v, sizeof(v))) && dark) {
        /* 20/19 均不可用时保持系统默认；不额外伪装自绘标题栏 */
    }
#endif
}

void XjsSettingsWindow::SyncOwnerTitle() {
    /* 参照 XjsSettingsOpenFor 的标题模板：XjsT("应用.设置窗口标题") + owner->name；
       主窗固定“默认窗口”，子窗用各自档案名。文案、占位和 owner 名都取现有事实源，
       不新增标题状态。语言包缺键时回落中文模板。 */
    const QString ownerName = m_host ? m_host->ProfileName() : QStringLiteral("默认窗口");
    QString titleTpl = Tr(QStringLiteral("应用.设置窗口标题"));
    if (!titleTpl.contains(QStringLiteral("%s")))
        titleTpl = QStringLiteral("设置 - 蜗牛快搜 - %s");
    setWindowTitle(titleTpl.replace(QStringLiteral("%s"), ownerName));
}

void XjsSettingsWindow::RebindOwner(SettingsHostPort* host) {
    if (!host || host == m_host) return;
    /* 参照 XjsSettingsShow：已开窗时只把 s_setOwner 重绑到当前搜索窗、重读该窗设置，
       不销毁/重建设置窗。Qt 的父子关系同步换到新 owner，保证 owned 层级仍压住发起窗。 */
    m_host = host;
    m_ownerWidget = host->Widget();
    m_zoom = qBound<qreal>(0.5, m_host ? m_host->UiZoom() : 1.0, 2.0);
    setProperty("xjsUiZoom", m_zoom);
    if (m_ownerWidget && parentWidget() != m_ownerWidget) {
        setParent(m_ownerWidget, windowFlags());
        setWindowFlag(Qt::Window, true);
    }
    SyncOwnerTitle();
    LoadState();
    SyncTransientOwner();
    SyncCaptionTheme();
    show();   /* setParent 会隐藏设置窗；换绑后立即恢复可见，删 owner 分支不经过 OpenAt */
}

void XjsSettingsWindow::SetPageZoom(qreal zoom) {
    zoom = qBound<qreal>(0.5, zoom, 2.0);
    if (qFuzzyCompare(zoom, m_zoom)) return;
    m_zoom = zoom;
    setProperty("xjsUiZoom", m_zoom);
    BuildPage();
    m_scroll = qBound<qreal>(0, m_scroll, qMax<qreal>(0, m_contentH - HLog()));
    update();
}

XjsSettingsWindow::XjsSettingsWindow(SettingsHostPort* host)
    : QWidget(host ? host->Widget() : nullptr), m_host(host),
      m_ownerWidget(host ? host->Widget() : nullptr) {
    SyncOwnerTitle();
    setWindowFlag(Qt::Window, true);
    /* 参照 XjsCreateAuxTopWindow 的 SS(980)×SS(740) 是含标题栏/边框的外沿；Qt resize 是客户区。
       96 DPI 扣 16×39 得 964×701（外沿 980×740）；125% 时 964×701 DIP → 1205×876 物理 + 20×49 边框
       = 1225×925，与 SS(980/740) 同口径。 */
    resize(980 - kRefFrameW, 740 - kRefFrameH);
    /* 参照 Xjs_SettingsWndProc 的 WM_GETMINMAXINFO：外沿下限 520×400（SS 按 DPI 缩放）。
       本机 96 DPI 下 caption+border 为 16×39，故 Qt 客户区下限取 504×361；
       125% 时该值换算 630×451 物理 + 20×49 边框 = 650×500，与 SS(520/400) 同口径。 */
    setMinimumSize(504, 361);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAttribute(Qt::WA_InputMethodEnabled, true);

    /* 设置窗与所属搜索窗共用页面缩放：内容坐标 = 客户区 / zoom */
    if (m_host) m_zoom = qBound<qreal>(0.5, m_host->UiZoom(), 2.0);
    setProperty("xjsUiZoom", m_zoom);   /* 语言/皮肤等下拉菜单按同一缩放排版 */

    /* 默认值先取所属窗口的配置 */
    const AppWindowConfig& cfg = m_host ? m_host->Cfg() : App::Get().winCfg;
    preview = cfg.preview;
    previewWidth = cfg.previewWidth;
    viewMode = cfg.viewMode;
    showFilter = cfg.showFilter;
    showStatus = cfg.showStatus;
    showSidebar = cfg.showSidebar;
    ctrlStyle = qBound(0, cfg.ctrlStyle, 3);
    minimalCtrl = cfg.minimalCtrl;
    nativeCtxMenu = cfg.nativeCtxMenu;
    showPin = cfg.showPin;
    taskbarIcon = cfg.taskbarIcon;
    searchDragWindow = cfg.searchDragWindow;
    dimInactive = cfg.dimInactive;
    timeStyle = cfg.timeStyle;
    rowHover = cfg.rowHover;
    rowHoverFade = cfg.rowHoverFade;
    driveBar = qBound(0, cfg.driveBar, 2);
    defaultSel = qBound(0, cfg.defaultSel, 1);
    language = cfg.language;
    uiZoom = qBound(5, cfg.uiZoom, 20);
    languageOptions = {QStringLiteral("auto")};
    {
        const QString any = FindLanguageFile(QStringLiteral("zh"));
        if (!any.isEmpty()) {
            const QStringList files = QFileInfo(any).dir().entryList({QStringLiteral("*.json")}, QDir::Files);
            for (const QString& f : files) languageOptions << QFileInfo(f).completeBaseName();
            const QStringList prefer = {QStringLiteral("zh"), QStringLiteral("zh-TW"), QStringLiteral("en"),
                                        QStringLiteral("ko"), QStringLiteral("ms"), QStringLiteral("th")};
            QStringList ordered;
            for (const QString& c : prefer)
                if (languageOptions.contains(c)) ordered << c;
            for (const QString& c : languageOptions)
                if (c != QLatin1String("auto") && !ordered.contains(c)) ordered << c;
            languageOptions = QStringList{QStringLiteral("auto")} + ordered;
        }
    }
    openHide = cfg.openHide;
    asyncOpen = cfg.asyncOpen;
    elevation = cfg.elevation;
    openScore = cfg.openScore;
    mouseOpen = cfg.mouseOpen;
    focusAction = cfg.focusAction;
    appearPos = cfg.appearPos;
    hotkey = HotkeyText(cfg.hotkeyMod, cfg.hotkeyVk);
    hotkeyMod = cfg.hotkeyMod;
    hotkeyVk = cfg.hotkeyVk;
    caseSensitive = cfg.match.caseSensitive;
    fullPinyin = cfg.match.fullPinyin;
    initialPinyin = cfg.match.initialPinyin;
    fullWidth = cfg.match.fullWidth;
    homophone = cfg.match.homophone;
    simpTrad = cfg.match.simpTrad;
    emptyShowsAll = cfg.match.emptyShowsAll;
    pinyinExact = cfg.match.pinyinExact;
    star = cfg.match.star;
    question = cfg.match.question;
    englishAbbr = cfg.match.englishAbbr;
    skin = cfg.skinName;
    LoadState();

    /* 皮肤清单：与插件 skins.list / MCP catalog 共用同一份枚举（skin-*.css）。 */
    skinOptions = EnumerateSkinNames();
    /* 不兜底注入：皮肤清单只来自 skin-*.css 枚举（参照 XjsSkinEnumerate）；空清单 = 外观页画
       「无皮肤」信息行，当前皮肤文件被删时网格里没有选中格（参照 gridSel 按名字匹配的口径） */

    BuildPage();
    m_perfTimer = startTimer(1000, Qt::CoarseTimer);
    SyncCaptionTheme();   /* 构造即按当前皮肤定标题栏深浅（winId 在此已建原生窗） */
    winId();              /* Linux 分支：先逼出原生窗，transient parent 必须在 map 前设 */
    SyncTransientOwner(); /* 构造即补 owned 关系（X11/Wayland 用 WM_TRANSIENT_FOR） */
}

qreal XjsSettingsWindow::SideWidth() const {
    const QFont f = App::Get().UiFont(13, QFont::Normal);
    const QFontMetricsF fm(f);
    qreal need = fm.horizontalAdvance(Tr(QStringLiteral("设置分类.窗口设置")));
    for (int i = 0; i <= 14; ++i) need = qMax(need, fm.horizontalAdvance(CatLabel(i)));
    return qBound(kSideMin, 20 + 24 + 16 + 7 + need + 16, kSideMax);
}

qreal XjsSettingsWindow::SideContentHeight() const {
    /* 参照 XjsSetSideContentH：TOP + n*(行高+间距) + 底部 10；折叠态 11 项、展开态 16 项 */
    const int n = s_sideTreeOpen ? 16 : 11;
    return kSideTop + n * (kSideItemH + kSideGap) + 10;
}

qreal XjsSettingsWindow::SideScrollMax() const {
    return qMax<qreal>(0, SideContentHeight() - HLog());
}

bool XjsSettingsWindow::SideScrollBarGeom(qreal* thumbY, qreal* thumbH, qreal* maxScroll) const {
    const qreal contentH = SideContentHeight();
    const qreal vh = HLog();
    const qreal maxS = qMax<qreal>(0, contentH - vh);
    if (maxS <= 0 || vh <= 1) return false;
    const qreal trackH = vh - 8;
    const qreal th = qMax<qreal>(24, vh / contentH * trackH);
    if (thumbY) *thumbY = 4 + (m_sideScroll / maxS) * (trackH - th);
    if (thumbH) *thumbH = th;
    if (maxScroll) *maxScroll = maxS;
    return true;
}

void XjsSettingsWindow::ApplySideScroll(qreal v) {
    const int ns = qBound(0, qRound(v), qRound(SideScrollMax()));
    if (ns == m_sideScroll) return;
    m_sideScroll = ns;
    update();
}

void XjsSettingsWindow::ComputeSide() {
    m_sideScroll = qBound(0, m_sideScroll, qRound(SideScrollMax()));
    m_sideRects.clear();
    m_sideCats.clear();
    m_sideLevels.clear();
    qreal y = kSideTop - m_sideScroll;
    const qreal x = 10;
    const qreal w = SideWidth() - 10;
    auto push = [&](int cat, int lvl, const QString& name, bool grp) {
        QRectF r(x + lvl * kSideIndent, y, w - lvl * kSideIndent, kSideItemH);
        m_sideRects.push_back(r);
        m_sideCats.push_back(cat);
        m_sideLevels.push_back(grp ? -1 : lvl);
        y += kSideItemH + kSideGap;
        (void)name;
    };
    push(0, 0, CatLabel(0), false);
    push(1, 0, CatLabel(1), false);
    push(-1, 0, Tr(QStringLiteral("设置分类.窗口设置")), true);
    if (s_sideTreeOpen) {
        push(2, 1, CatLabel(2), false);
        push(3, 1, CatLabel(3), false);
        push(4, 1, CatLabel(4), false);
        push(5, 1, CatLabel(5), false);
        push(6, 1, CatLabel(6), false);
    }
    push(7, 0, CatLabel(7), false);
    push(8, 0, CatLabel(8), false);
    push(9, 0, CatLabel(9), false);
    push(10, 0, CatLabel(10), false);
    push(11, 0, CatLabel(11), false);
    push(12, 0, CatLabel(12), false);
    push(13, 0, CatLabel(13), false);
    push(14, 0, CatLabel(14), false);
}

void XjsSettingsWindow::OpenAt(int cat, bool reuse, bool scrollScope) {
    CrashSetPhase("settings.open");
    m_hlCardIdx = -1;   /* 换页/重开先撤上一落点高亮；scrollScope 成功后再点亮 */
    if (reuse) LoadState();   /* 参照 XjsSettingsShow 已开窗：按新 owner/当前配置重读，分类与滚动保持 */
    if (cat >= 0) {
        m_cat = qBound(0, cat, 14);
        m_scroll = 0;
        TagTransientReset();   /* 换页 = 上一批多选与“再点一次”都不该带过去 */
    }
    BuildPage();
    if (scrollScope && m_cat == 5) {
        /* 空态“打开搜索范围设置”直达搜索范围卡（参照 XjsSettingsShow(cat, true)）：
           按同一套卡片/行高算内容坐标，只滚不新增页或第二套分类状态。 */
        qreal y = 16;
        int idx = 0;
        const qreal innerW = qMax<qreal>(80, WLog() - SideWidth() - 24 - 28 - kCardPad * 2);
        for (const Card& c : m_cards) {
            if (c.title == QStringLiteral("搜索范围")) {
                m_scroll = qBound<qreal>(0, y - 16, qMax<qreal>(0, m_contentH - HLog()));
                m_hlCardIdx = idx;   /* 参照 hlCardIdx：同一帧点亮 2px accent 环 */
                break;
            }
            y += kCardTitleH + 8;
            for (const Row& r : c.rows) y += RowHeightFor(r, innerW);
            y += 16;
            ++idx;
        }
    }
    if (m_ownerWidget && !reuse) {
        QScreen* sc = m_ownerWidget->screen();
        /* 参照 XjsCreateAuxTopWindow：辅助窗尺寸先夹进屏幕（外沿宽 ≤ 屏宽-40、高 ≤ 屏高-100），
           再以发起窗为锚居中。Qt 的 size() 是客户区，上限须再扣 caption/border；
           这里只夹不涨：小屏打开时缩到上限，之后换大屏不强行放大。 */
        const QSize sz0 = size();
        QSize sz = sz0;
        if (sc) {
            const QRect mg = sc->geometry();
            const int maxW = qMax(minimumWidth(), mg.width() - 40 - kRefFrameW);
            const int maxH = qMax(minimumHeight(), mg.height() - 100 - kRefFrameH);
            sz.setWidth(qMin(sz.width(), maxW));
            sz.setHeight(qMin(sz.height(), maxH));
            if (sz != sz0) resize(sz);
        }
        const QRect og = m_ownerWidget->frameGeometry();
        QPoint pos(og.left() + (og.width() - sz.width()) / 2,
                   og.top() + (og.height() - sz.height()) / 2);
#ifdef Q_OS_WIN
        /* Qt 在 Windows 的 frameGeometry 已扣掉左右各 8px 不可见边框，横向按客户区居中恰好
           等于参照按外沿居中；纵向没有这项抵消，参照是 740 外沿居中，若按 701 客户区高度
           居中会整体下移 39/2≈19px，故纵向单独补回 kRefFrameH。 */
        pos.setY(og.top() + (og.height() - (sz.height() + kRefFrameH)) / 2);
#endif
        if (sc) {
            const QRect avail = sc->availableGeometry();
            pos.setX(qBound(avail.left() + 8, pos.x(), avail.right() - sz.width() - 8));
            pos.setY(qBound(avail.top() + 8, pos.y(), avail.bottom() - sz.height() - 8));
        }
        move(pos);
    }
    SyncTransientOwner(); /* map 前补 WM_TRANSIENT_FOR（WM 只在 map 时读一次） */
    show();
    raise();
    activateWindow();
    SyncCaptionTheme();   /* 原生句柄可能到 show 才稳定；每次打开补一次 */
    SyncTransientOwner(); /* 每次 show 后补 WM_TRANSIENT_FOR，防止原生窗重建后丢 */
    update();
}

void XjsSettingsWindow::OpenGuideAt(int tab) {
    OpenAt(1);
    guideTab = qBound(0, tab, 5);
    BuildPage();
    update();
}

void XjsSettingsWindow::AddRow(Card& c, Row r) {
    c.rows.push_back(std::move(r));
}

void XjsSettingsWindow::FormAdapter::BeginCard(const QString& title) {
    EndCard();
    m_card = Card{};
    m_card.title = title;
    m_open = true;
}

void XjsSettingsWindow::FormAdapter::AddSwitch(const QString& title, const QString& desc,
                                               int action, bool checked, bool disabled) {
    if (!m_open) BeginCard(QString());
    Row r;
    r.kind = 0;
    r.title = title;
    r.desc = desc;
    r.action = action;
    r.checked = checked;
    r.disabled = disabled;
    m_window.AddRow(m_card, std::move(r));
}

void XjsSettingsWindow::FormAdapter::AddChoice(const QString& title, const QString& desc,
                                               const QString& value, const QStringList& options,
                                               int action, bool disabled) {
    if (!m_open) BeginCard(QString());
    Row r;
    r.kind = 1;
    r.title = title;
    r.desc = desc;
    r.value = value;
    r.options = options;
    r.action = action;
    r.disabled = disabled;
    m_window.AddRow(m_card, std::move(r));
}

void XjsSettingsWindow::FormAdapter::EndCard() {
    if (!m_open) return;
    m_window.m_cards.push_back(m_card);
    m_card = Card{};
    m_open = false;
}

namespace {
QString ReadWhole(const QString& path);
} // namespace

SettingsPageContext XjsSettingsWindow::PageContext() {
    SettingsPageContext context;
    context.profileNames = m_host ? m_host->ProfileNamesList() : QStringList();
    /* 页面只表达值变化；注册表/热键等系统动作由设置窗这一层注入。
       返回系统动作的真实结果：false 时页面保持旧开关并走错误 Toast。 */
    context.applyStartWithWindows = [](bool on) {
        return s_settingsSystemPort && s_settingsSystemPort->SetStartWithWindows(on);
    };
    context.applyUrlProtocol = [](bool on) {
        return s_settingsSystemPort && s_settingsSystemPort->SetUrlProtocol(on);
    };
    context.applyExplorerMenu = [](bool on, const QString& text) {
        return s_settingsSystemPort && s_settingsSystemPort->SetExplorerMenu(on, text);
    };
    context.applyDoubleCtrlTarget = [](const QString& name) {
        if (s_settingsSystemPort) s_settingsSystemPort->SetDoubleCtrlTarget(name);
    };
    context.showNotice = [this](const QString& text, bool err) { ShowNotice(text, err); };
    return context;
}

void XjsSettingsWindow::BuildPage() {
    m_cards.clear();
    m_hits.clear();
    m_pageFocus = 0;
    /* 页构建按类别分发；每类一个方法，避免单个 BuildPage 继续膨胀。 */
    switch (m_cat) {
    case 0: {
        /* 「通用」页已迁到 SettingsPage：宿主只提供 FormAdapter 与档案名上下文。 */
        FormAdapter form(*this);
        SettingsPageContext context = PageContext();
        m_generalPage.Build(form, m_generalPage.Draft(), context);
        break;
    }
    case 1: BuildBasicPages(); break;
    case 2: case 3: BuildWindowAppearancePages(); break;
    case 4: case 5: case 6: case 7: case 8: BuildListSearchPages(); break;
    case 9: case 10: case 11: BuildContentPages(); break;
    case 12: BuildPerformancePage(); break;
    case 13: BuildSponsorPage(); break;
    default: BuildAboutPage(); break;
    }


    /* 语言包：设置文案中文原文反查 设置.* / 设置分类.* 键，按当前语言包替换（数据值不动）。
       行标题命中键尾时说明也优先走同键 .说明；kind 3/5/6 是动态状态/药丸流，不能覆盖 desc。 */
    for (Card& c : m_cards) {
        TranslateSettingsText(&c.title, nullptr, false);
        for (Row& r : c.rows) {
            TranslateSettingsText(&r.title, &r.desc, r.kind <= 4);
            TranslateSettingsText(&r.value, nullptr, false);
            for (QString& opt : r.options) TranslateSettingsText(&opt, nullptr, false);
        }
    }

    /* 内容高度 = 顶部 16 + 卡片 + 间距 16（行高走 RowHeightFor，说明换行/药丸流同源）。
       首次构建用它给滚动条一个初值；之后以 paintEvent 实测卡片落位为准。计时器每秒重建行模型时
       不能再用估算值覆盖实测高度，否则滚动条会把已拖到底的位置往回夹，末行始终差一截。 */
    qreal contentH = 16;
    const qreal cardInnerW = qMax<qreal>(80, WLog() - SideWidth() - 24 - 28 - kCardPad * 2);
    for (const Card& c : m_cards) {
        contentH += kCardTitleH + 8;
        for (const Row& r : c.rows) contentH += RowHeightFor(r, cardInnerW);
        contentH += 16;
    }
    contentH += 16;
    if (m_contentH <= 0) m_contentH = contentH;
    if (m_contentH < HLog()) m_scroll = 0;
    m_scroll = qBound<qreal>(0, m_scroll, qMax<qreal>(0, m_contentH - HLog()));
}

/* ---------------- 内联表格（分类规则 / 别名 / 一句话收藏） ---------------- */

namespace {
QString ReadWhole(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}
bool WriteWhole(const QString& path, const QByteArray& data) {
    if (path.isEmpty()) return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(data) == data.size();
}
QString NormExts(const QString& raw) {
    const QStringList parts = raw.split(QRegularExpression(QStringLiteral("[,，;； \\t\\r\\n]+")),
                                        Qt::SkipEmptyParts);
    QStringList out;
    for (const QString& p : parts) out << p.toUpper();
    return out.join(QLatin1Char(','));
}
int TypeOfCell(const QString& raw) {
    const QString t = raw.trimmed();
    if (t.isEmpty()) return -1;
    for (const QChar c : t) if (c < QLatin1Char('0') || c > QLatin1Char('9')) return -1;
    const int v = t.toInt();
    return (v >= 0 && v <= 255) ? v : -1;
}
} // namespace

void XjsSettingsWindow::LoadTablePage() {
    TableEndEdit();
    tableTabs.clear();
    tableTab = 0;
    const QString dir = ConfigDirPath();
    if (m_cat == 10) {
        TableTab filters;
        filters.kind = 0;
        filters.name = Tr(QStringLiteral("设置.文件分类.标签"));
        filters.descTitle = Tr(QStringLiteral("设置.文件分类.说明标题"));
        filters.desc = Tr(QStringLiteral("设置.文件分类.说明")) + QLatin1Char('\n') +
                       Tr(QStringLiteral("设置.文件分类.生效说明"));
        filters.headers = {Tr(QStringLiteral("设置.文件分类.占位.图标")),
                           Tr(QStringLiteral("设置.文件分类.占位.名称")),
                           Tr(QStringLiteral("设置.文件分类.占位.类型")),
                           Tr(QStringLiteral("设置.文件分类.占位.后缀"))};
        const QString src = ReadWhole(XjsPathJoin(dir, QStringLiteral("Filter.json")));
        QRegularExpression objRe(QStringLiteral("\\{[^{}]*\\}"));
        auto it = objRe.globalMatch(src);
        while (it.hasNext()) {
            const QString body = it.next().captured(0);
            QRegularExpression nameRe(QStringLiteral("\"名称\"\\s*:\\s*\"([^\"]*)\""));
            QRegularExpression typeRe(QStringLiteral("\"类型\"\\s*:\\s*(\\d+)"));
            QRegularExpression sufRe(QStringLiteral("\"后缀\"\\s*:\\s*\"([^\"]*)\""));
            QRegularExpression icoRe(QStringLiteral("\"图标\"\\s*:\\s*\"([^\"]*)\""));
            const auto nm = nameRe.match(body);
            if (!nm.hasMatch()) continue;
            const auto ty = typeRe.match(body);
            const auto sf = sufRe.match(body);
            const auto ic = icoRe.match(body);
            /* 行序与表头一致：图标 / 名称 / 类型 / 后缀。
               旧 Filter.json 没 "图标" 键 = 未选，保持空串。 */
            filters.rows.push_back({ic.hasMatch() ? ic.captured(1) : QString(), nm.captured(1),
                                    ty.hasMatch() ? ty.captured(1) : QString(),
                                    sf.hasMatch() ? sf.captured(1) : QString()});
        }
        tableTabs.push_back(filters);

        TableTab alias;
        alias.kind = 1;
        alias.name = Tr(QStringLiteral("设置.别名.标签"));
        alias.descTitle = Tr(QStringLiteral("设置.别名.说明标题"));
        alias.desc = Tr(QStringLiteral("设置.别名.说明")) + QLatin1Char('\n') +
                     Tr(QStringLiteral("设置.别名.生效说明"));
        alias.headers = {Tr(QStringLiteral("设置.别名.占位.匹配路径")),
                         Tr(QStringLiteral("设置.别名.占位.显示别名"))};
        const QString asrc = ReadWhole(XjsPathJoin(dir, QStringLiteral("Alias.json")));
        QRegularExpression kvRe(QStringLiteral("\"((?:\\\\.|[^\"])*)\"\\s*:\\s*\"((?:\\\\.|[^\"])*)\""));
        auto ai = kvRe.globalMatch(asrc);
        while (ai.hasNext()) {
            const auto m = ai.next();
            QString k = m.captured(1), v = m.captured(2);
            k.replace(QLatin1String("\\\\"), QLatin1String("\\"));
            k.replace(QLatin1String("\\/"), QLatin1String("/"));
            v.replace(QLatin1String("\\/"), QLatin1String("/"));
            alias.rows.push_back({k, v});
        }
        tableTabs.push_back(alias);
        m_tableLoadedCat = 10;
    } else {
        TableTab fav;
        fav.kind = 2;
        fav.name = Tr(QStringLiteral("设置.一句话收藏.标签"));
        fav.descTitle = Tr(QStringLiteral("设置.一句话收藏.说明标题"));
        fav.desc = Tr(QStringLiteral("设置.一句话收藏.说明")) + QLatin1Char('\n') +
                   Tr(QStringLiteral("设置.一句话收藏.生效说明"));
        fav.headers = {Tr(QStringLiteral("设置.一句话收藏.占位.名称")),
                       Tr(QStringLiteral("设置.一句话收藏.占位.目标")),
                       Tr(QStringLiteral("设置.一句话收藏.占位.内容"))};
        const QString src = ReadWhole(XjsPathJoin(dir, QStringLiteral("一句话收藏.json")));
        const QJsonArray arr = QJsonDocument::fromJson(src.toUtf8()).array();
        for (const QJsonValue& v : arr) {
            const QJsonObject o = v.toObject();
            fav.rows.push_back({o.value(QStringLiteral("名称")).toString(),
                                o.value(QStringLiteral("目标")).toString(),
                                o.value(QStringLiteral("内容")).toString()});
        }
        tableTabs.push_back(fav);
        m_tableLoadedCat = 11;
    }
}

void XjsSettingsWindow::RenderTable(QPainter& p, qreal cx0, qreal cx1) {
    const Skin& s = App::Get().skin;
    const QFont fHead = App::Get().UiFont(11, QFont::DemiBold);
    const QFont fCell = App::Get().UiFont(12, QFont::Normal);
    const QFont fInfo = App::Get().UiFont(12, QFont::DemiBold);
    const QFont fDesc = App::Get().UiFont(11.5, QFont::Normal);
    tableTab = qBound(0, tableTab, qMax(0, int(tableTabs.size()) - 1));
    qreal y = 16 - m_scroll;
    tabRects.clear();
    if (tableTabs.isEmpty()) { m_contentH = 0; return; }
    tableCardTops.resize(tableTabs.size());

    for (int ti = 0; ti < tableTabs.size(); ++ti) {
    const TableTab& t = tableTabs[ti];
    const qreal tableW = cx1 - cx0;
    const qreal headH = 38, rowH = 48;
    const qreal descW = qMax<qreal>(200, tableW - 36);
    const QFontMetricsF fmDesc(fDesc);
    const qreal descH = t.desc.isEmpty() ? 0
        : fmDesc.boundingRect(QRectF(0, 0, descW, 1000), Qt::TextWordWrap | Qt::AlignLeft, t.desc).height();
    const qreal infoH = t.desc.isEmpty() ? 0 : 32 + descH + 8;
    const qreal tableH = 48 + infoH + headH + qMax<qreal>(1, t.rows.size()) * rowH + 12;
    const qreal cardTop = y;
    tableCardTops[ti] = cardTop + m_scroll;
    const QRectF card(cx0, cardTop, tableW, tableH);
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(card, kCardRadius, kCardRadius);

    p.save();
    p.setClipRect(card.adjusted(1, 1, -1, -1));
    /* 卡标题 + 计数 + [保存][添加] */
    DrawEllText(p, t.name, QRectF(card.left() + 18, card.top() + 10, 220, 28),
                App::Get().UiFont(12, QFont::DemiBold), s.text);
    const qreal btnH = 30, btnY = card.top() + 9;
    const qreal addW = 68, saveW = 68, btnGap = 8;
    const qreal addL = card.right() - 18 - addW;
    const qreal saveL = addL - btnGap - saveW;
    {
        QRectF b(saveL, btnY, saveW, btnH);
        p.setPen(QPen(s.accent, 1));
        p.setBrush(s.accentSoft);
        p.drawRoundedRect(b, kCtrlR, kCtrlR);
        DrawEllText(p, Tr(QStringLiteral("通用词.保存")), b, fHead, s.accent, Qt::AlignHCenter);
        Hit hSave; hSave.kind = 8; hSave.action = 3000 + ti * 10; hSave.rect = b; m_hits.push_back(hSave);

        QRectF a(addL, btnY, addW, btnH);
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(a, kCtrlR, kCtrlR);
        DrawEllText(p, Tr(QStringLiteral("通用词.添加")), a, fHead, s.textDim, Qt::AlignHCenter);
        Hit hAdd; hAdd.kind = 8; hAdd.action = 3001 + ti * 10; hAdd.rect = a; m_hits.push_back(hAdd);
    }
    DrawEllText(p, Fmt(Tr(QStringLiteral("设置.表格.计数")), {QString::number(t.rows.size())}),
                QRectF(saveL - 96, card.top() + 10, 90, 28), fHead, s.textFaint, Qt::AlignRight);
    const qreal ty = card.top() + 48;
    p.setPen(QPen(s.border, 1));
    p.drawLine(QPointF(card.left() + 18, ty), QPointF(card.right() - 18, ty));

    /* 说明块：标题 + 两段说明（参照实现的 CT_INFO 行） */
    if (!t.desc.isEmpty()) {
        DrawEllText(p, t.descTitle, QRectF(card.left() + 18, ty + 6, descW, 20),
                    fInfo, s.textDim, Qt::AlignVCenter);
        p.setFont(fDesc);
        p.setPen(s.textFaint);
        p.drawText(QRectF(card.left() + 18, ty + 28, descW, descH),
                   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, t.desc);
        p.setPen(QPen(s.border, 1));
        p.drawLine(QPointF(card.left() + 18, ty + infoH), QPointF(card.right() - 18, ty + infoH));
    }
    const qreal headTop = ty + infoH;

    /* 列几何：格间距 8 + 行尾删除钮 60（与参照实现同比例） */
    const qreal delW = 60;
    const qreal gridL = card.left() + 12;
    const qreal gridR = card.right() - 12 - delW - 10;
    const qreal gap = 8;
    const qreal total = gridR - gridL - gap * (t.headers.size() - 1);
    QVector<qreal> w(t.headers.size()), xs(t.headers.size());
    if (t.headers.size() == 4) {
        /* 分类表：图标列固定 44（20px 图 + 左右气口），其余三列按 30/14/56 分。
           其它两张表仍是 3/2 列，保持原比例。 */
        w[0] = 44;
        const qreal rest = qMax<qreal>(120, total - w[0]);
        const qreal fr4[3] = {0.30, 0.14, 0.56};
        qreal x = gridL;
        xs[0] = x;
        x += w[0] + gap;
        for (int c = 1; c < 4; ++c) { w[c] = rest * fr4[c - 1]; xs[c] = x; x += w[c] + gap; }
    } else if (t.headers.size() == 3) {
        const qreal fr[3] = {0.26, 0.12, 0.62};
        qreal x = gridL;
        for (int c = 0; c < 3; ++c) { w[c] = total * fr[c]; xs[c] = x; x += w[c] + gap; }
    } else {
        const qreal fr2[2] = {0.54, 0.46};
        qreal x = gridL;
        for (int c = 0; c < 2; ++c) { w[c] = total * fr2[c]; xs[c] = x; x += w[c] + gap; }
    }

    /* 表头：与格对齐，不带框 */
    for (int c = 0; c < t.headers.size(); ++c)
        DrawEllText(p, t.headers[c], QRectF(xs[c] + 2, headTop, w[c] - 4, headH), fHead, s.textDim, Qt::AlignVCenter);
    p.setPen(QPen(s.border, 1));
    p.drawLine(QPointF(card.left() + 18, headTop + headH), QPointF(card.right() - 18, headTop + headH));

    /* 数据行（只画可见段）：bodyTop 是屏幕坐标，不能用 m_scroll 再减一遍；
       首行 = 视口顶(0)之上被裁掉的整行数，否则滚动后会把中间整段行跳空。 */
    const qreal bodyTop = headTop + headH;
    const int first = qMax(0, int(qMax<qreal>(0, -bodyTop) / rowH));
    const int last = qMin<int>(t.rows.size(), first + int(HLog() / rowH) + 3);
    for (int r = first; r < last; ++r) {
        const qreal ry = bodyTop + r * rowH;
        if (ry > card.bottom()) break;
        const qreal cy = ry + rowH / 2;
        const qreal cellH = 32;
        const QStringList& row = t.rows[r];
        for (int c = 0; c < t.headers.size() && c < row.size(); ++c) {
            const QRectF box(xs[c], cy - cellH / 2, w[c], cellH);
            const bool active = (ti == tableTab && m_tblRow == r && m_tblCol == c);
            bool reserved = (t.kind == 0 && c == 3);
            if (reserved) {
                const int tyv = row.size() > 2 ? qBound(0, row[2].trimmed().toInt(), 99999) : 0;
                reserved = (tyv == 0 || tyv == 255);
            }
            p.setPen(QPen(active ? s.accent : s.border, 1));
            p.setBrush(s.panel2);
            p.drawRoundedRect(box, 8, 8);
            if (t.kind == 0 && c == 0) {
                /* 图标格：只画当前选择，点击开图标选择器（不进就地编辑） */
                const QPixmap pix = CategoryIconPixmap(row[0].trimmed());
                if (!pix.isNull()) {
                    const qreal isz = 20;
                    p.drawPixmap(QRectF(box.center().x() - isz / 2, box.center().y() - isz / 2, isz, isz),
                                 pix, QRectF(pix.rect()));
                } else {
                    DrawEllText(p, QStringLiteral("＋"), box, fHead, s.textFaint, Qt::AlignHCenter);
                }
                Hit h; h.kind = 14; h.tblTab = ti; h.tblRow = r; h.tblCol = c; h.rect = box;
                m_hits.push_back(h);
                continue;
            }
            const qreal fldL = box.left() + 10, fldR = box.right() - 10;
            if (active && !reserved) {
                const QString text = row[c];
                const QFontMetricsF fm(fCell);
                const qreal avail = qMax<qreal>(8, fldR - fldL);
                const int caret = qMin(m_tblCaret, int(text.size()));
                QString composed = text;
                if (!m_imePreedit.isEmpty()) composed.insert(caret, m_imePreedit);
                qreal caretX = fm.horizontalAdvance(composed.left(qMin(caret + m_imePreedit.size(), int(composed.size()))));
                const qreal off = qMax<qreal>(0, caretX - avail + 2);
                const qreal base = box.center().y() + (fm.ascent() - fm.descent()) / 2;
                p.save();
                p.setClipRect(QRectF(fldL, box.top() + 1, avail, box.height() - 2));
                if (m_tblSelAnchor >= 0 && m_tblSelAnchor != m_tblCaret) {
                    const int lo = qMin(m_tblSelAnchor, m_tblCaret), hi = qMax(m_tblSelAnchor, m_tblCaret);
                    const qreal sl = fm.horizontalAdvance(text.left(lo));
                    const qreal sr = fm.horizontalAdvance(text.left(hi));
                    p.setPen(Qt::NoPen);
                    p.setBrush(s.accentSoft);
                    p.drawRect(QRectF(fldL + sl - off, box.top() + 5, qMax<qreal>(1, sr - sl), box.height() - 10));
                }
                p.setPen(s.text);
                p.drawText(QPointF(fldL - off, base), composed);
                if (!m_imePreedit.isEmpty()) {
                    const qreal pl = fm.horizontalAdvance(text.left(caret));
                    const qreal pr = pl + fm.horizontalAdvance(m_imePreedit);
                    p.setPen(QPen(s.accent, 1));
                    p.drawLine(QPointF(fldL + pl - off, box.bottom() - 6),
                               QPointF(fldL + pr - off, box.bottom() - 6));
                }
                if (m_caretOn) {
                    p.setPen(QPen(s.accent, 1.5));
                    p.drawLine(QPointF(fldL + caretX - off, box.top() + 6),
                               QPointF(fldL + caretX - off, box.bottom() - 6));
                }
                p.restore();
            } else {
                QString shown = row[c];
                QColor col = s.text;
                if (shown.isEmpty()) {
                    shown = reserved ? Tr(QStringLiteral("设置.文件分类.无需后缀"))
                           : t.kind == 0 ? (c == 1 ? Tr(QStringLiteral("设置.文件分类.占位.名称"))
                                                   : c == 2 ? Tr(QStringLiteral("设置.文件分类.占位.类型"))
                                                            : Tr(QStringLiteral("设置.文件分类.占位.后缀")))
                           : t.kind == 1 ? (c == 0 ? Tr(QStringLiteral("设置.别名.占位.匹配路径"))
                                                   : Tr(QStringLiteral("设置.别名.占位.显示别名")))
                                         : (c == 0 ? Tr(QStringLiteral("设置.一句话收藏.占位.名称"))
                                                   : c == 1 ? Tr(QStringLiteral("设置.一句话收藏.占位.目标"))
                                                            : Tr(QStringLiteral("设置.一句话收藏.占位.内容")));
                    col = s.textFaint;
                }
                if (reserved) col = s.textFaint;
                DrawEllText(p, shown, QRectF(fldL, box.top(), qMax<qreal>(8, fldR - fldL), box.height()),
                            fCell, col, Qt::AlignVCenter);
            }
            Hit h; h.kind = 7; h.tblTab = ti; h.tblRow = r; h.tblCol = c; h.rect = box; h.disabled = reserved;
            h.textLeft = box.left() + 10; h.textRight = box.right() - 10;
            m_hits.push_back(h);
        }
        /* 行尾删除 */
        const QRectF db(card.right() - 12 - delW, cy - cellH / 2, delW, cellH);
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(db, kCtrlR, kCtrlR);
        DrawEllText(p, Tr(QStringLiteral("通用词.删除")), db, fHead, s.err, Qt::AlignHCenter);
        Hit h; h.kind = 8; h.action = 3100 + ti * 1000 + r; h.rect = db; m_hits.push_back(h);

        p.setPen(QPen(s.border, 1));
        p.drawLine(QPointF(card.left() + 18, ry + rowH), QPointF(card.right() - 18, ry + rowH));
    }
    p.restore();

    /* card.bottom() 是屏幕坐标；m_contentH 要的是内容坐标，补回本帧已滚掉的 m_scroll，
       否则每帧内容高度都会缩水，滚动条越拖越短、底部也到不了。 */
    m_contentH = card.bottom() + m_scroll + 16;
    y = card.bottom() + 16;
    }
    m_scroll = qBound<qreal>(0, m_scroll, qMax<qreal>(0, m_contentH - HLog()));
}

/* ---------------- 表格就地编辑 / 保存 ---------------- */

void XjsSettingsWindow::TableBeginEdit(int tab, int row, int col, qreal clickX, qreal textLeft, qreal textRight) {
    if (tab < 0 || tab >= tableTabs.size()) return;
    tableTab = tab;
    TableTab& t = tableTabs[tableTab];
    if (row < 0 || row >= t.rows.size() || col < 0 || col >= t.headers.size()) return;
    if (t.kind == 0 && col == 0) return;   /* 图标列只走选择器，不能就地编辑 */
    const bool sameCell = (m_tblRow == row && m_tblCol == col);
    m_tblRow = row;
    m_tblCol = col;
    const QString& text = t.rows[row][col];
    if (!sameCell) m_tblOriginal = text;   /* 同一格再点只挪光标, 不能把已输入的内容当成原值 */
    int caret = text.size();
    if (textLeft > 0 && textRight > textLeft) {
        const QFontMetricsF fm = QFontMetricsF(App::Get().UiFont(12, QFont::Normal));
        const qreal x = qMax<qreal>(0, clickX - textLeft);
        caret = 0;
        for (int i = 0; i <= text.size(); ++i) {
            if (fm.horizontalAdvance(text.left(i)) <= x) caret = i; else break;
        }
    } else if (textLeft == 0 && clickX == 0) {
        caret = 0;   /* 新建行：光标落在第一格开头 */
    }
    m_tblCaret = caret;
    m_tblSelAnchor = -1;
    m_imePreedit.clear();
    m_caretOn = true;
    setFocus();
    if (!m_caretTimer) m_caretTimer = startTimer(530, Qt::CoarseTimer);
    update();
}

void XjsSettingsWindow::TableEndEdit() {
    m_tblRow = -1;
    m_tblCol = -1;
    m_tblSelAnchor = -1;
    m_imePreedit.clear();
    if (m_caretTimer) { killTimer(m_caretTimer); m_caretTimer = 0; }
    update();
}

bool XjsSettingsWindow::TableKey(QKeyEvent* ev) {
    if (m_tblRow < 0 || tableTabs.isEmpty() || tableTab < 0 || tableTab >= tableTabs.size()) return false;
    TableTab& t = tableTabs[tableTab];
    if (m_tblRow >= t.rows.size() || m_tblCol >= t.headers.size()) { TableEndEdit(); return false; }
    if (t.kind == 0 && m_tblCol == 0) { TableEndEdit(); return false; }   /* 图标列不可输入 */
    QString& text = t.rows[m_tblRow][m_tblCol];
    int& caret = m_tblCaret;
    const int key = ev->key();
    const Qt::KeyboardModifiers mod = ev->modifiers();

    auto eraseSelection = [&] {
        int lo = m_tblSelAnchor < 0 ? caret : qMin(caret, m_tblSelAnchor);
        int hi = m_tblSelAnchor < 0 ? caret : qMax(caret, m_tblSelAnchor);
        if (lo == hi) return false;
        text.remove(lo, hi - lo);
        caret = lo;
        m_tblSelAnchor = -1;
        return true;
    };

    if (key == Qt::Key_Escape) {
        /* Esc = 取消本次就地编辑: 还原进入单元格时的值, 不要把半截输入留在表格缓冲里 */
        if (m_tblRow >= 0 && m_tblRow < t.rows.size() && m_tblCol >= 0 && m_tblCol < t.headers.size())
            t.rows[m_tblRow][m_tblCol] = m_tblOriginal;
        TableEndEdit();
        return true;
    }
    if (key == Qt::Key_Enter || key == Qt::Key_Return) {
        TableEndEdit();
        update();
        return true;
    }
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
        const int dir = (key == Qt::Key_Backtab || (mod & Qt::ShiftModifier)) ? -1 : 1;
        int r = m_tblRow, c = m_tblCol;
        bool found = false;
        for (;;) {
            c += dir;
            if (c >= t.headers.size()) { c = 0; r += 1; }
            if (c < 0) { c = t.headers.size() - 1; r -= 1; }
            if (r < 0 || r >= t.rows.size()) break;
            if (t.kind == 0 && c == 0) continue;   /* 分类表的图标列不参与 Tab 环 */
            found = true;
            break;
        }
        if (found) {
            m_tblRow = r; m_tblCol = c; m_tblCaret = 0; m_tblSelAnchor = -1;
            m_tblOriginal = t.rows[r][c];   /* Tab 到下一格: 原值跟着换格, 否则 Esc 会把上一格的值写回来 */
        } else {
            TableEndEdit();
        }
        update();
        return true;
    }
    if (key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Home || key == Qt::Key_End) {
        if (key == Qt::Key_Home) caret = 0;
        else if (key == Qt::Key_End) caret = text.size();
        else caret = qBound(0, caret + (key == Qt::Key_Left ? -1 : 1), int(text.size()));
        if (!(mod & Qt::ShiftModifier)) m_tblSelAnchor = -1;
        else if (m_tblSelAnchor < 0) m_tblSelAnchor = caret - (key == Qt::Key_Left ? -1 : 1);
        m_caretOn = true;
        update();
        return true;
    }
    if (key == Qt::Key_Backspace || key == Qt::Key_Delete) {
        if (!eraseSelection()) {
            if (key == Qt::Key_Backspace && caret > 0) text.remove(caret - 1, 1), --caret;
            else if (key == Qt::Key_Delete && caret < text.size()) text.remove(caret, 1);
        }
        m_caretOn = true;
        update();
        return true;
    }
    if (mod & Qt::ControlModifier) {
        if (key == Qt::Key_A) { m_tblSelAnchor = 0; caret = text.size(); update(); return true; }
        if (key == Qt::Key_C) {
            if (m_tblSelAnchor >= 0) {
                const int lo = qMin(caret, m_tblSelAnchor), hi = qMax(caret, m_tblSelAnchor);
                if (hi > lo) QGuiApplication::clipboard()->setText(text.mid(lo, hi - lo));
            }
            return true;
        }
        if (key == Qt::Key_X) {
            if (m_tblSelAnchor >= 0) {
                const int lo = qMin(caret, m_tblSelAnchor), hi = qMax(caret, m_tblSelAnchor);
                if (hi > lo) QGuiApplication::clipboard()->setText(text.mid(lo, hi - lo));
            }
            eraseSelection();
            update();
            return true;
        }
        if (key == Qt::Key_V) {
            eraseSelection();
            const QString pasted = QGuiApplication::clipboard()->text();
            const QString clean = pasted.simplified();
            text.insert(qMin(caret, int(text.size())), clean);
            caret += clean.size();
            m_tblSelAnchor = -1;
            update();
            return true;
        }
    }
    if (key == Qt::Key_Space || (key >= 0x20 && key <= 0x7e) || !ev->text().isEmpty()) {
        const QString in = ev->text();
        if (!in.isEmpty() && in.at(0).isPrint()) {
            eraseSelection();
            text.insert(qMin(caret, int(text.size())), in);
            caret += in.size();
            m_tblSelAnchor = -1;
            m_caretOn = true;
            update();
            return true;
        }
    }
    return false;
}

bool XjsSettingsWindow::TableSave() {
    if (tableTabs.isEmpty() || tableTab < 0 || tableTab >= tableTabs.size()) return false;
    TableTab& t = tableTabs[tableTab];
    const QString dir = ConfigDirPath();
    auto rowError = [this](const char* key, int row, const QString& arg = QString()) {
        QStringList args{QString::number(row)};
        if (!arg.isNull()) args << arg;
        ShowNotice(Fmt(Tr(QString::fromUtf8(key)), args), true);
    };
    if (dir.isEmpty()) { ShowNotice(Tr(QStringLiteral("设置.表格.无法保存缺少Config")), true); return false; }
    TableEndEdit();

    if (t.kind == 0) {   /* 分类规则 */
        QJsonArray arr;
        QVector<int> used;
        for (int r = 0; r < t.rows.size(); ++r) {
            QStringList& row = t.rows[r];
            while (row.size() < 4) row << QString();
            const QString icon = row[0].trimmed();
            const QString name = row[1].trimmed();
            const int type = TypeOfCell(row[2]);
            if (name.isEmpty()) { rowError("设置.表格.行.分类名称为空", r + 1); return false; }
            if (type < 0) { rowError("设置.表格.行.类型越界", r + 1); return false; }
            if (type != 0 && type != 255 && used.contains(type)) {
                rowError("设置.表格.行.类型重复", r + 1, QString::number(type));
                return false;
            }
            used.push_back(type);
            const QString ext = (type == 0 || type == 255) ? QString() : NormExts(row[3]);
            row[0] = icon;
            row[1] = name;
            row[2] = QString::number(type);
            row[3] = ext;
            QJsonObject o;
            o.insert(QStringLiteral("名称"), name);
            o.insert(QStringLiteral("类型"), type);
            o.insert(QStringLiteral("后缀"), ext);
            /* 图标主键空 = 不写这个键（与引擎 GetFilterJSON 的非空才输出同口径）；
               引擎只原样存取，解释归宿主（内置:… / 插件:id/标识）。 */
            if (!icon.isEmpty()) o.insert(QStringLiteral("图标"), icon);
            arr.push_back(o);
        }
        const QByteArray bytes = QJsonDocument(arr).toJson(QJsonDocument::Compact);
        if (!WriteWhole(XjsPathJoin(dir, QStringLiteral("Filter.json")), bytes)) {
            ShowNotice(Tr(QStringLiteral("设置.表格.Filter写入失败")), true);
            return false;
        }
        /* 写队列：库忙时排队（不卡设置窗），空闲后自动下发；文件已写入，词典事实源不丢 */
        const Engine::WriteResult applied = Eng().SubmitFilterJson(QString::fromUtf8(bytes));
        InvalidateCategoryIconCache();   /* 下次读分类图标重新解析 Filter.json */
        if (m_host) m_host->ReloadFilterCategories();
        if (applied == Engine::WriteResult::Done)
            ShowNotice(Tr(QStringLiteral("设置.表格.分类已保存")), false);
        else if (applied == Engine::WriteResult::Queued)
            ShowNotice(Tr(QStringLiteral("提示.已排队待空闲")), true);
        else
            ShowNotice(Tr(QStringLiteral("设置.表格.已写入待重启")), true);
        return true;
    }

    if (t.kind == 1) {   /* 别名 */
        QJsonObject obj;
        QStringList seen;
        for (int r = 0; r < t.rows.size(); ++r) {
            QStringList& row = t.rows[r];
            while (row.size() < 2) row << QString();
            const QString path = row[0].trimmed();
            const QString alias = row[1].trimmed();
            if (path.isEmpty()) { rowError("设置.表格.行.别名路径为空", r + 1); return false; }
            if (XjsPathListContains(seen, path)) { rowError("设置.表格.行.路径重复", r + 1); return false; }
            seen << path;
            row[0] = path;
            row[1] = alias;
            obj.insert(path, alias);
        }
        const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        if (!WriteWhole(XjsPathJoin(dir, QStringLiteral("Alias.json")), bytes)) {
            ShowNotice(Tr(QStringLiteral("设置.表格.Alias写入失败")), true);
            return false;
        }
        const Engine::WriteResult applied = Eng().SubmitAliasJson(QString::fromUtf8(bytes));
        if (applied == Engine::WriteResult::Done)
            ShowNotice(Tr(QStringLiteral("设置.表格.别名已保存")), false);
        else if (applied == Engine::WriteResult::Queued)
            ShowNotice(Tr(QStringLiteral("提示.已排队待空闲")), true);
        else
            ShowNotice(Tr(QStringLiteral("设置.表格.已写入待重启")), true);
        return true;
    }

    /* 一句话收藏 */
    QJsonArray arr;
    QSet<QString> seenText;
    for (int r = 0; r < t.rows.size(); ++r) {
        QStringList& row = t.rows[r];
        while (row.size() < 3) row << QString();
        const QString name = row[0].trimmed();
        const QString target = row[1].trimmed();
        const QString content = row[2].trimmed();
        if (content.isEmpty()) { rowError("设置.表格.行.收藏内容为空", r + 1); return false; }
        if (!target.isEmpty() && target != QStringLiteral("文件夹") && target != QStringLiteral("文件")) {
            rowError("设置.表格.行.目标非法", r + 1);
            return false;
        }
        for (int k = content.indexOf(QLatin1Char('{')); k >= 0; k = content.indexOf(QLatin1Char('{'), k + 1)) {
            const int e = content.indexOf(QLatin1Char('}'), k);
            if (e < 0) break;
            const QString tok = content.mid(k + 1, e - k - 1);
            if (tok != QStringLiteral("路径") && tok != QStringLiteral("父目录") &&
                tok != QStringLiteral("文件名") && tok != QStringLiteral("主文件名") &&
                tok != QStringLiteral("扩展名")) {
                rowError("设置.表格.行.未知占位符", r + 1, tok);
                return false;
            }
            k = e - 1;
        }
        if (seenText.contains(content)) { rowError("设置.表格.行.收藏重复", r + 1); return false; }
        seenText.insert(content);
        row[0] = name;
        row[1] = target;
        row[2] = content;
        QJsonObject o;
        o.insert(QStringLiteral("名称"), name);
        o.insert(QStringLiteral("目标"), target);
        o.insert(QStringLiteral("内容"), content);
        arr.push_back(o);
    }
    const QByteArray bytes = QJsonDocument(arr).toJson(QJsonDocument::Indented);
    if (!WriteWhole(XjsPathJoin(dir, QStringLiteral("一句话收藏.json")), bytes)) {
        ShowNotice(Tr(QStringLiteral("设置.表格.收藏写入失败")), true);
        return false;
    }
    ShowNotice(Tr(QStringLiteral("设置.表格.收藏已保存")), false);
    return true;
}

void XjsSettingsWindow::OpenCategoryIconMenu(const Hit& h) {
    if (h.tblTab < 0 || h.tblTab >= tableTabs.size()) return;
    TableTab& t = tableTabs[h.tblTab];
    if (t.kind != 0 || h.tblRow < 0 || h.tblRow >= t.rows.size()) return;
    TableEndEdit();
    tableTab = h.tblTab;
    const int tab = h.tblTab, row = h.tblRow;
    const QString cur = t.rows[row].value(0).trimmed();

    QVector<MenuItem> items;
    QHash<int, QString> keyById;
    const int kChooseFileId = -1;   /* 不是图标主键：选中它 = 打开文件对话框 */
    int id = 1;
    MenuItem none;
    none.id = id;
    none.title = Tr(QStringLiteral("设置.文件分类.无图标"));
    none.checked = cur.isEmpty();
    keyById.insert(id, QString());
    items.push_back(none);
    ++id;

    MenuItem pickFile;
    pickFile.id = kChooseFileId;
    pickFile.title = Tr(QStringLiteral("设置.文件分类.选择图片"));
    pickFile.checked = cur.startsWith(QStringLiteral("自定义:"));
    pickFile.iconPix = CategoryIconPixmap(QStringLiteral("内置:PNG"));
    items.push_back(pickFile);

    const QVector<CategoryIconChoice> choices = AllCategoryIcons();
    QString lastGroup;
    for (const CategoryIconChoice& c : choices) {
        if (c.group != lastGroup) {
            lastGroup = c.group;
            MenuItem head;
            head.header = true;
            head.title = c.group == QStringLiteral("内置图标")
                             ? Tr(QStringLiteral("设置.文件分类.内置图标"))
                             : Fmt(Tr(QStringLiteral("设置.文件分类.插件图标")), {c.group});
            items.push_back(head);
        }
        MenuItem it;
        it.id = id;
        it.title = c.label;
        it.checked = (cur == c.key);
        it.iconPix = CategoryIconPixmap(c.key);
        keyById.insert(id, c.key);
        items.push_back(it);
        ++id;
    }

    qreal w = 190;
    const QFontMetricsF fm(App::Get().UiFont(12, QFont::Normal));
    for (const MenuItem& it : items)
        if (!it.header) w = qMax(w, fm.horizontalAdvance(it.title) + 64);
    w = qBound<qreal>(190, w, 320);
    const QPoint anchor = PageToGlobal(QPointF(h.rect.left(), h.rect.bottom()));
    XjsMenu* menu = XjsMenu::Show(this, anchor, items, w);
    menu->onActivate = [this, tab, row, keyById, kChooseFileId](int picked) {
        if (picked == kChooseFileId) {
            /* 菜单 close 先走完，再弹系统文件对话框；否则模态窗会和弹层焦点打架。 */
            QTimer::singleShot(0, this, [this, tab, row] { ChooseCategoryIconFile(tab, row); });
            return;
        }
        const auto it = keyById.constFind(picked);
        if (it == keyById.constEnd()) return;
        if (tab < 0 || tab >= tableTabs.size()) return;
        if (row < 0 || row >= tableTabs[tab].rows.size()) return;
        QStringList& cells = tableTabs[tab].rows[row];
        while (cells.size() < 4) cells << QString();
        cells[0] = it.value();
        update();
    };
}

void XjsSettingsWindow::ChooseCategoryIconFile(int tab, int row) {
    const QString file = QFileDialog::getOpenFileName(
        this, Tr(QStringLiteral("设置.文件分类.选择图标标题")), QString(),
        Tr(QStringLiteral("设置.文件分类.图片筛选")));
    if (file.isEmpty()) return;
    QString err;
    const QString key = ImportCategoryIconFile(file, &err);
    if (key.isEmpty()) {
        ShowNotice(err.isEmpty() ? Tr(QStringLiteral("设置.文件分类.图标读取失败")) : err, true);
        return;
    }
    if (tab < 0 || tab >= tableTabs.size()) return;
    if (row < 0 || row >= tableTabs[tab].rows.size()) return;
    QStringList& cells = tableTabs[tab].rows[row];
    while (cells.size() < 4) cells << QString();
    cells[0] = key;
    tableTab = tab;
    update();
    ShowNotice(Tr(QStringLiteral("设置.文件分类.图标已加入")), false);
}

void XjsSettingsWindow::ShowNotice(const QString& text, bool err) {
    m_toast = text;
    m_toastErr = err;
    if (m_toastTimer) killTimer(m_toastTimer);
    m_toastTimer = startTimer(1900, Qt::CoarseTimer);
    update();
}

void XjsSettingsWindow::timerEvent(QTimerEvent* ev) {
    if (ev->timerId() == m_perfTimer) {
        /* 1s 采样：只有动态值变了才重建行模型，避免周期性踩掉“按下→松开”的命令回放 */
        if (m_cat == 12 && isVisible() && !m_confirm.Active() && !m_ruleOpen) {
            const QString sig = PerfSignature(Eng(), m_host);
            if (sig != m_perfSig) {
                m_perfSig = sig;
                BuildPage();
                update();
            }
        }
        return;
    }
    if (ev->timerId() == m_tipTimer) {
        killTimer(m_tipTimer);
        m_tipTimer = 0;
        if (m_hoverTagKind >= 0) {
            m_tipOn = true;
            update();
        }
        return;
    }
    if (ev->timerId() == m_caretTimer) {
        m_caretOn = !m_caretOn;
        if (m_tblRow >= 0 || m_ruleOpen) update();
        return;
    }
    if (ev->timerId() == m_toastTimer) {
        killTimer(m_toastTimer);
        m_toastTimer = 0;
        m_toast.clear();
        update();
        return;
    }
    if (ev->timerId() == m_syncPollTimer) {
        // 单盘重扫结束：只刷新同步卡状态，不打断其它页。扫描未开始时继续等一拍。
        if (!isVisible() || m_cat != 8) {
            killTimer(m_syncPollTimer);
            m_syncPollTimer = 0;
            return;
        }
        if (!Eng().Scanning()) {
            killTimer(m_syncPollTimer);
            m_syncPollTimer = 0;
            BuildPage();
            update();
        }
        return;
    }
    QWidget::timerEvent(ev);
}

void XjsSettingsWindow::inputMethodEvent(QInputMethodEvent* ev) {
    if (m_ruleOpen) {
        QString& text = (m_ruleField == 0) ? m_rulePat : m_ruleNote;
        if (!ev->commitString().isEmpty()) {
            text.insert(qBound(0, m_ruleCaret, int(text.size())), ev->commitString());
            m_ruleCaret = qBound(0, m_ruleCaret, int(text.size())) + ev->commitString().size();
            m_imePreedit.clear();
        } else {
            m_imePreedit = ev->preeditString();
        }
        m_caretOn = true;
        update();
        ev->accept();
        return;
    }
    if (m_tblRow < 0 || tableTabs.isEmpty() || tableTab < 0 || tableTab >= tableTabs.size()) {
        QWidget::inputMethodEvent(ev);
        return;
    }
    TableTab& t = tableTabs[tableTab];
    if (m_tblRow >= t.rows.size() || m_tblCol >= t.headers.size()) { TableEndEdit(); return; }
    QString& text = t.rows[m_tblRow][m_tblCol];
    if (!ev->commitString().isEmpty()) {
        int lo = m_tblSelAnchor < 0 ? m_tblCaret : qMin(m_tblCaret, m_tblSelAnchor);
        int hi = m_tblSelAnchor < 0 ? m_tblCaret : qMax(m_tblCaret, m_tblSelAnchor);
        if (hi > lo) text.remove(lo, hi - lo);
        m_tblCaret = lo;
        text.insert(m_tblCaret, ev->commitString());
        m_tblCaret += ev->commitString().size();
        m_tblSelAnchor = -1;
        m_imePreedit.clear();
    } else {
        m_imePreedit = ev->preeditString();
    }
    m_caretOn = true;
    update();
    ev->accept();
}

QVariant XjsSettingsWindow::inputMethodQuery(Qt::InputMethodQuery q) const {
    if (m_ruleOpen) {
        const QRectF& rc = (m_ruleField == 0) ? m_rulePatRc : m_ruleNoteRc;
        const QString& text = (m_ruleField == 0) ? m_rulePat : m_ruleNote;
        if (q == Qt::ImCursorRectangle) {
            const QFontMetricsF fm(App::Get().UiFont(12, QFont::Normal));
            const qreal cx = fm.horizontalAdvance(text.left(qMin(m_ruleCaret, int(text.size()))));
            return QVariant(PageToWidget(QRectF(rc.left() + 10 + cx, rc.top() + 6, 2, rc.height() - 12)));
        }
        if (q == Qt::ImSurroundingText) return QVariant(text);
        if (q == Qt::ImCursorPosition) return QVariant(m_ruleCaret);
        if (q == Qt::ImAnchorPosition) return QVariant(m_ruleCaret);
    }
    if (m_tblRow >= 0 && q == Qt::ImCursorRectangle) {
        for (const Hit& h : m_hits) {
            if (h.kind == 7 && h.tblRow == m_tblRow && h.tblCol == m_tblCol) {
                const QFontMetricsF fm(App::Get().UiFont(12, QFont::Normal));
                qreal cx = h.textLeft;
                if (!tableTabs.isEmpty() && tableTab >= 0 && tableTab < tableTabs.size() &&
                    m_tblRow < tableTabs[tableTab].rows.size() && m_tblCol < tableTabs[tableTab].rows[m_tblRow].size()) {
                    const QString txt = tableTabs[tableTab].rows[m_tblRow][m_tblCol];
                    cx += fm.horizontalAdvance(txt.left(qMin(m_tblCaret, int(txt.size()))));
                }
                return QVariant(PageToWidget(QRectF(cx, h.rect.top() + 6, 2, h.rect.height() - 12)));
            }
        }
    }
    if (m_tblRow >= 0 && q == Qt::ImSurroundingText) {
        if (!tableTabs.isEmpty() && tableTab >= 0 && tableTab < tableTabs.size() &&
            m_tblRow < tableTabs[tableTab].rows.size() && m_tblCol < tableTabs[tableTab].rows[m_tblRow].size())
            return QVariant(tableTabs[tableTab].rows[m_tblRow][m_tblCol]);
    }
    if (m_tblRow >= 0 && q == Qt::ImCursorPosition) return QVariant(m_tblCaret);
    if (m_tblRow >= 0 && q == Qt::ImAnchorPosition)
        return QVariant(m_tblSelAnchor >= 0 ? m_tblSelAnchor : m_tblCaret);
    return QWidget::inputMethodQuery(q);
}

/* 内置 md 文档：先按仓库相对路径向上找，找齐后才解析；缺文档给一行可见占位。 */
static QStringList LoadMarkdownDoc(const QString& file) {
    QString path;
    QDir d(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 7 && path.isEmpty(); ++i) {
        /* 随包发布时文档与 exe 同目录（CMake 部署 文档/ 下的许可与使用说明）；
           开发树里依次找 仓库 SnailQuickSearch/文档、当前树 文档/。 */
        const QStringList rels = {file,
                                  QStringLiteral("SnailQuickSearch/文档/") + file,
                                  QStringLiteral("文档/") + file};
        for (const QString& rel : rels) {
            const QString p = d.absoluteFilePath(rel);
            if (QFileInfo::exists(p)) { path = p; break; }
        }
        if (!d.cdUp()) break;
    }
    if (path.isEmpty()) return {QStringLiteral("文档缺失：") + file};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {QStringLiteral("文档读取失败：") + file};
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
}

void XjsSettingsWindow::LoadGuide() {
    struct Def { const char* key; const char* file; };
    static const Def kDefs[6] = {
        {"设置.使用说明.快速上手", "快速上手.md"},
        {"设置.使用说明.搜索条件", "搜索条件说明.md"},
        {"设置.使用说明.搜索模式", "搜索模式简介.md"},
        {"设置.使用说明.快捷键", "快捷键说明.md"},
        {"设置.使用说明.鼠标与排查", "鼠标与排查.md"},
        {"设置.使用说明.URL协议", "URL协议简介.md"},
    };
    guideTab = qBound(0, guideTab, 5);
    guideSrc = LoadMarkdownDoc(QString::fromUtf8(kDefs[guideTab].file));
    mdWidth = 0;
    mdH = 0;
    mdLines.clear();
    mdBgs.clear();
}

/* 一张 md 卡片的绘制：代码块底 / 表格网格 / 行内文字（RenderGuide 与关于页开源许可共用）。
   调用方负责 save/clip/restore；ox/oy = 内容区左上。 */
static void PaintMarkdownBlock(QPainter& p, const QVector<MdLine>& lines,
                               const QVector<MdBlockBg>& bgs, qreal ox, qreal oy, qreal width,
                               qreal clipBottom) {
    const Skin& s = App::Get().skin;
    for (const MdBlockBg& bg : bgs) {
        if (bg.code) {
            const QRectF r(ox, oy + bg.y, width, bg.h);
            p.setPen(QPen(s.border, 1));
            p.setBrush(s.panel2);
            p.drawRoundedRect(r, 6, 6);
        } else if (bg.table) {
            const qreal ty = qFloor(oy + bg.y), tw = bg.w;
            if (bg.rowY.size() > 1) {
                p.setPen(Qt::NoPen);
                p.setBrush(s.panel2);
                p.fillRect(QRectF(qFloor(ox), ty, qFloor(tw), qFloor(bg.rowY[1])), s.panel2);
            }
            p.setPen(Qt::NoPen);
            p.setBrush(s.border);
            /* 左外框 + 各列边界 + 右外框：参照循环 i=0..nC（i==nC 画 tw-1）。
               与预览同口径 floor 到整数像素，1px 线不被 Qt 抗锯齿摊成两列灰。 */
            for (int c = 0; c < bg.colX.size(); ++c)
                p.fillRect(QRectF(qFloor(ox + bg.colX[c]), ty, 1, qFloor(bg.h)), s.border);
            p.fillRect(QRectF(qFloor(ox + tw - 1), ty, 1, qFloor(bg.h)), s.border);
            for (int r = 0; r <= bg.rowY.size(); ++r) {
                const qreal hy = (r == bg.rowY.size()) ? qFloor(ty + bg.h) : qFloor(ty + bg.rowY[r]);
                p.fillRect(QRectF(qFloor(ox), hy, qFloor(tw), 1),
                           r == 1 ? s.borderStrong : s.border);
            }
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(s.border);
            p.drawRect(QRectF(ox, oy + bg.y, width, 1));
        }
    }
    for (const MdLine& ln : lines) {
        if (oy + ln.y > clipBottom) break;
        if (ln.codeBg && ln.w > 0) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.panel2);
            p.drawRoundedRect(QRectF(ox + ln.x - 3, oy + ln.y, ln.w + 6, ln.h), 3, 3);
        }
        if (!ln.marker.isEmpty())
            DrawEllText(p, ln.marker, QRectF(ox + ln.markerX, oy + ln.y, 24, ln.h), ln.font, s.accent);
        if (ln.w > 0) {
            p.setFont(ln.font);
            p.setPen(ln.color);
            p.drawText(QRectF(ox + ln.x, oy + ln.y, ln.w + 2, ln.h),
                       Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, ln.text);
        } else {
            DrawEllText(p, ln.text, QRectF(ox + ln.x, oy + ln.y,
                                           ln.clipW > 0 ? ln.clipW : width - ln.x, ln.h), ln.font, ln.color);
        }
    }
}

void XjsSettingsWindow::EnsureLicenseMarkdown(qreal width) {
    if (licenseSrc.isEmpty()) licenseSrc = LoadMarkdownDoc(QStringLiteral("THIRD-PARTY-NOTICES.md"));
    if (width > 40 && (!qFuzzyCompare(licenseMdWidth, width) || licenseMdLines.isEmpty())) {
        licenseMdWidth = width;
        licenseMdH = BuildMarkdown(licenseSrc, width, licenseMdLines, licenseMdBgs);
    }
}

void XjsSettingsWindow::RenderGuide(QPainter& p, qreal cx0, qreal cx1) {
    const Skin& s = App::Get().skin;
    const QFont fTab = App::Get().UiFont(12, QFont::Normal);
    struct Def { const char* key; };
    static const Def kDefs[6] = {
        {"设置.使用说明.快速上手"}, {"设置.使用说明.搜索条件"}, {"设置.使用说明.搜索模式"},
        {"设置.使用说明.快捷键"}, {"设置.使用说明.鼠标与排查"}, {"设置.使用说明.URL协议"},
    };
    qreal x = cx0;
    const qreal tabY = 16 - m_scroll;
    tabRects.clear();
    for (int i = 0; i < 6; ++i) {
        const QString label = Tr(QString::fromUtf8(kDefs[i].key));
        const qreal tw = MeasureText(label, 12) + 24;
        const QRectF r(x, tabY, tw, kCtrlH);
        tabRects.push_back(r.translated(0, m_scroll));
        if (r.bottom() >= 0 && r.top() <= HLog()) {
            p.setPen(QPen(i == guideTab ? s.accent : s.border, 1));
            p.setBrush(i == guideTab ? s.accentSoft : s.panel2);
            p.drawRoundedRect(r, kCtrlR, kCtrlR);
            DrawEllText(p, label, r, fTab, i == guideTab ? s.accent : s.textDim, Qt::AlignHCenter);
        }
        x += tw + 8;
    }

    const qreal cardY = 60 - m_scroll;
    const qreal innerW = cx1 - cx0 - 36;
    if (innerW > 40 && (!qFuzzyCompare(mdWidth, innerW) || mdLines.isEmpty())) {
        mdWidth = innerW;
        mdH = BuildMarkdown(guideSrc, innerW, mdLines, mdBgs);
    }
    const QRectF card(cx0, cardY, cx1 - cx0, qMax<qreal>(mdH + 36, 80));
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(card, kCardRadius, kCardRadius);

    p.save();
    p.setClipRect(card.adjusted(1, 1, -1, -1));
    const qreal ox = card.left() + 18, oy = card.top() + 18;
    PaintMarkdownBlock(p, mdLines, mdBgs, ox, oy, innerW, card.bottom());
    p.restore();

    m_contentH = 60 + card.height() + 16;
    if (m_contentH < HLog()) m_scroll = 0;
    m_scroll = qBound<qreal>(0, m_scroll, qMax<qreal>(0, m_contentH - HLog()));
}

/* ---------------- 持久化 ---------------- */

void XjsSettingsWindow::LoadState() {
    const QJsonObject o = App::Get().config.ReadAll();
    m_generalPage.Load(o,
                       s_settingsSystemPort ? s_settingsSystemPort->StartWithWindows() : false,
                       s_settingsSystemPort ? s_settingsSystemPort->UrlProtocolRegistered() : false,
                       m_host ? m_host->ProfileNamesList() : QStringList());
    auto b = [&](const char* k, bool& v) {
        const QString key = QString::fromUtf8(k);
        if (o.contains(key)) v = o.value(key).toBool();
    };
    auto i = [&](const char* k, int& v) {
        const QString key = QString::fromUtf8(k);
        if (o.contains(key)) v = int(o.value(key).toDouble());
    };
    auto s = [&](const char* k, QString& v) {
        const QString key = QString::fromUtf8(k);
        if (o.contains(key)) v = o.value(key).toString();
    };
    b("预览", preview); i("预览宽度", previewWidth); i("视图模式", viewMode);
    b("显示侧栏", showSidebar); b("显示状态栏", showStatus); b("显示筛选框", showFilter); b("窗口置顶", topmost);
    /* 磁盘变化四个键：缺省值与 GeneralSettingsDraft 同口径（总开关开、拔盘清索引开、
       U 盘自动遍历开、固定盘自动遍历关） */
    b("磁盘变化监视", driveWatch); b("拔盘清理索引", driveRemoveIndex);
    b("U盘自动遍历", driveScanUsb); b("固定盘自动遍历", driveScanFixed);
    if (o.contains(QStringLiteral("筛选框位置"))) i("筛选框位置", filterMode);
    else filterMode = showFilter ? 1 : 0;
    filterMode = qBound(0, filterMode, 2);
    showFilter = filterMode != 0;
    i("控制按钮", ctrlStyle);
    ctrlStyle = qBound(0, ctrlStyle, 3);
    b("极简控制菜单", minimalCtrl); b("显示置顶", showPin);
    b("原生右键菜单", nativeCtxMenu);
    b("任务栏图标", taskbarIcon); b("搜索拖拽窗口", searchDragWindow);
    b("失焦暗化", dimInactive);
    i("时间显示方式", timeStyle); b("悬停高亮", rowHover); b("悬停残影", rowHoverFade); i("驱动器进度条", driveBar);
    i("默认选中", defaultSel);
    i("同音别字容错", homophone); b("区分大小写", caseSensitive); b("简繁互搜", simpTrad);
    b("支持全拼", fullPinyin); b("支持首拼", initialPinyin); b("匹配全角", fullWidth);
    b("搜索词为空时显示所有文件", emptyShowsAll); b("拼音完整匹配", pinyinExact);
    b("支持星号", star); b("支持问号", question); b("英文混合缩写", englishAbbr);
    if (o.contains(QStringLiteral("搜索范围路径"))) {
        scopePaths.clear();
        const QJsonArray a = o.value(QStringLiteral("搜索范围路径")).toArray();
        for (const QJsonValue& v : a) scopePaths.push_back(v.toString());
    }
    if (o.contains(QStringLiteral("搜索范围递归"))) {
        scopeRec.clear();
        const QJsonArray a = o.value(QStringLiteral("搜索范围递归")).toArray();
        for (const QJsonValue& v : a) scopeRec.push_back(v.toBool());
    }
    b("搜索范围启用", scopeOn);
    /* 设置页按“本窗档案”显示搜索范围；档案没设置过才用进程级默认（与 URL scope= 同一事实源）。 */
    if (m_host) {
        const AppWindowConfig& c = m_host->Cfg();
        if (c.scopeDefined) {
            scopeOn = c.scopeOn;
            scopePaths.clear();
            scopeRec.clear();
            for (const QJsonValue& v : c.scope) {
                const QJsonObject e = v.toObject();
                const QString p = e.value(QStringLiteral("路径")).toString();
                if (p.isEmpty()) continue;
                scopePaths.push_back(p);
                scopeRec.push_back(e.value(QStringLiteral("递归子目录")).toBool(true));
            }
        }
    }
    b("打开后隐藏", openHide); b("异步打开", asyncOpen); b("打开提权", elevation); i("打开评分", openScore);
    i("失焦行为", focusAction); i("出现位置", appearPos);
    i("读取上限MB", readLimitMB);
    auto readRules = [&](const char* key, QVector<ReadRule>& out) {
        out.clear();
        for (const QJsonValue& v : o.value(QString::fromUtf8(key)).toArray()) {
            const QJsonObject ro = v.toObject();
            ReadRule r;
            r.pattern = ro.value(QStringLiteral("通配符")).toString();
            if (r.pattern.isEmpty()) continue;
            r.note = ro.value(QStringLiteral("说明")).toString();
            r.sizeMB = ro.value(QStringLiteral("限制大小")).toInt(0);
            out.push_back(r);
        }
    };
    readRules("白名单规则", whiteRules);
    readRules("黑名单规则", blackRules);
    m_readStored = o.contains(QStringLiteral("白名单规则"));

    /* 旧配置迁移：macOS/Linux 早期启动时把引擎的 Windows 默认黑名单原样写进了
       qt_settings.json（55 条 `*:\\Windows\\...`）。引擎现在按平台给默认值，但老配置
       会在第一次开设置窗时把 Windows 名单再推回引擎，所以这里只在“整份名单都是
       Windows 形且没有平台标记”时，换成当前引擎的默认黑名单；用户改过的混合名单
       不碰。 */
#if !defined(Q_OS_WIN)
    {
#if defined(Q_OS_MACOS)
        const QString platformTag = QStringLiteral("macos");
#else
        const QString platformTag = QStringLiteral("linux");
#endif
        const QString storedTag = o.value(QStringLiteral("规则平台")).toString();
        bool allWindowsShape = blackRules.size() >= 20;
        bool hasWindowsMark = false;
        for (const ReadRule& r : blackRules) {
            if (!r.pattern.contains(QLatin1Char('\\'))) { allWindowsShape = false; break; }
            if (r.pattern.contains(QStringLiteral(":\\")) ||
                r.pattern.contains(QStringLiteral("\\Windows\\")) ||
                r.pattern.contains(QStringLiteral("$RECYCLE.BIN"))) {
                hasWindowsMark = true;
            }
        }
        if (storedTag != platformTag && allWindowsShape && hasWindowsMark) {
            const QJsonDocument doc = QJsonDocument::fromJson(Eng().ReadLimitJson().toUtf8());
            QVector<ReadRule> defaults;
            for (const QJsonValue& v : doc.object().value(QStringLiteral("黑名单")).toArray()) {
                const QJsonObject ro = v.toObject();
                ReadRule r;
                r.pattern = ro.value(QStringLiteral("通配符")).toString();
                if (r.pattern.isEmpty()) continue;
                r.note = ro.value(QStringLiteral("说明")).toString();
                r.sizeMB = ro.value(QStringLiteral("限制大小")).toInt(0);
                defaults.push_back(r);
            }
            if (!defaults.isEmpty()) {
                blackRules = defaults;
                m_readStored = true;   /* ApplyState 要把迁移后的名单下发给引擎 */
                QJsonArray arr;
                for (const ReadRule& r : blackRules) {
                    QJsonObject ro;
                    ro.insert(QStringLiteral("通配符"), r.pattern);
                    ro.insert(QStringLiteral("说明"), r.note);
                    ro.insert(QStringLiteral("限制大小"), r.sizeMB);
                    arr.push_back(ro);
                }
                QString err;
                App::Get().config.Update(QStringLiteral("读取限制平台迁移"),
                                         [&](QJsonObject& root) {
                                             root.insert(QStringLiteral("黑名单规则"), arr);
                                             root.insert(QStringLiteral("规则平台"), platformTag);
                                         },
                                         &err);
                if (!err.isEmpty()) qWarning().noquote() << err;
            }
        }
    }
#endif

    s("快捷键", hotkey); s("皮肤", skin);
    s("语言", language);
    i("快捷键修饰键", hotkeyMod); i("快捷键虚拟键", hotkeyVk);
    if (o.contains(QStringLiteral("快捷键修饰键"))) hotkey = HotkeyText(hotkeyMod, hotkeyVk);
    if (s_settingsSystemPort) s_settingsSystemPort->SetDoubleCtrlTarget(m_generalPage.Draft().doubleCtrlTarget);

    /* 每窗字段以所属窗口为准；进程级开关（开机自启/单实例/URL/读取限制）才看落盘文件 */
    if (m_host) {
        const AppWindowConfig& c = m_host->Cfg();
        preview = c.preview; previewWidth = c.previewWidth; viewMode = c.viewMode;
        showSidebar = c.showSidebar; showStatus = c.showStatus; showFilter = c.showFilter;
        filterMode = qBound(0, c.filterMode, 2);
        showFilter = filterMode != 0;
        topmost = c.topmost; ctrlStyle = qBound(0, c.ctrlStyle, 3); minimalCtrl = c.minimalCtrl;
        showPin = c.showPin;
        taskbarIcon = c.taskbarIcon; timeStyle = c.timeStyle; rowHover = c.rowHover;
        searchDragWindow = c.searchDragWindow;
        dimInactive = c.dimInactive;
        rowHoverFade = c.rowHoverFade; driveBar = c.driveBar; defaultSel = c.defaultSel;
        homophone = c.match.homophone; caseSensitive = c.match.caseSensitive;
        simpTrad = c.match.simpTrad; fullPinyin = c.match.fullPinyin;
        initialPinyin = c.match.initialPinyin; fullWidth = c.match.fullWidth;
        emptyShowsAll = c.match.emptyShowsAll; pinyinExact = c.match.pinyinExact;
        star = c.match.star; question = c.match.question; englishAbbr = c.match.englishAbbr;
        openHide = c.openHide; asyncOpen = c.asyncOpen; elevation = c.elevation;
        openScore = c.openScore; focusAction = c.focusAction; appearPos = c.appearPos;
        createFill = c.createFill; createKeyword = c.createKeyword;
        hotkeyMod = c.hotkeyMod; hotkeyVk = c.hotkeyVk;
        hotkey = HotkeyText(c.hotkeyMod, c.hotkeyVk);
        hotkeyWarn = c.hotkeyVk > 0 && m_host && m_host->HotkeyManaged() &&
                     !m_host->HotkeyActive();
        skin = c.skinName; language = c.language; uiZoom = qBound(5, c.uiZoom, 20);
    }
    scopeDirty = false;   /* 载入态不算用户编辑 */
}

void XjsSettingsWindow::SaveState() {
    /* 读旧对象再覆盖已知键：qt_settings 里还有宿主写的 "自定义搜索模式"，
       整份重建会把用户刚建的模式抹掉（设置窗只拥有自己那批键） */
    QJsonObject o = App::Get().config.ReadAll();
    o.insert("预览", preview); o.insert("预览宽度", previewWidth); o.insert("视图模式", viewMode);
    o.insert("显示侧栏", showSidebar); o.insert("显示状态栏", showStatus); o.insert("显示筛选框", showFilter);
    o.insert("筛选框位置", filterMode);
    o.insert("窗口置顶", topmost); o.insert("控制按钮", ctrlStyle);
    o.insert("极简控制菜单", minimalCtrl);
    o.insert("原生右键菜单", nativeCtxMenu);
    o.insert("显示置顶", showPin);
    o.insert("任务栏图标", taskbarIcon); o.insert("时间显示方式", timeStyle); o.insert("悬停高亮", rowHover);
    o.insert("搜索拖拽窗口", searchDragWindow);
    o.insert("失焦暗化", dimInactive);
    o.insert("悬停残影", rowHoverFade); o.insert("驱动器进度条", driveBar); o.insert("默认选中", defaultSel);
    o.insert("同音别字容错", homophone);
    o.insert("区分大小写", caseSensitive); o.insert("简繁互搜", simpTrad); o.insert("支持全拼", fullPinyin);
    o.insert("支持首拼", initialPinyin); o.insert("匹配全角", fullWidth); o.insert("打开后隐藏", openHide);
    o.insert("搜索词为空时显示所有文件", emptyShowsAll); o.insert("拼音完整匹配", pinyinExact);
    o.insert("支持星号", star); o.insert("支持问号", question); o.insert("英文混合缩写", englishAbbr);
    /* 顶层 scope 键只在用户真正改过时写；否则打开设置页看一眼就把继承范围
       覆盖成全局事实源，新窗口会继续继承这份冻住的值。 */
    if (scopeDirty) {
        o.insert("搜索范围启用", scopeOn);
        {
            QJsonArray a;
            for (const QString& p : scopePaths) a.push_back(p);
            o.insert("搜索范围路径", a);
        }
        {
            QJsonArray a;
            for (bool r : scopeRec) a.push_back(r);
            o.insert("搜索范围递归", a);
        }
    }
    /* 设置页的搜索范围也是每窗档案；只有用户改过才写 scopeDefined，
       避免打开设置页看一眼就把继承来的进程级范围固化到本窗。 */
    if (m_host && scopeDirty) {
        AppWindowConfig& c = m_host->Cfg();
        c.scopeDefined = true;
        c.scopeOn = scopeOn && !scopePaths.isEmpty();
        QJsonArray a;
        for (int i = 0; i < scopePaths.size(); ++i) {
            if (scopePaths[i].isEmpty()) continue;
            a.push_back(QJsonObject{{QStringLiteral("路径"), scopePaths[i]},
                                    {QStringLiteral("递归子目录"),
                                     i < scopeRec.size() ? scopeRec[i] : true}});
        }
        c.scope = a;
    }
    scopeDirty = false;
    o.insert("异步打开", asyncOpen); o.insert("打开提权", elevation); o.insert("打开评分", openScore); o.insert("失焦行为", focusAction);
    o.insert("出现位置", appearPos);
    o.insert("磁盘变化监视", driveWatch);
    o.insert("拔盘清理索引", driveRemoveIndex);
    o.insert("U盘自动遍历", driveScanUsb);
    o.insert("固定盘自动遍历", driveScanFixed);
    m_generalPage.Save(o);
    o.insert("读取上限MB", readLimitMB);
    auto saveRules = [&](const char* key, const QVector<ReadRule>& list) {
        QJsonArray a;
        for (const ReadRule& r : list) {
            QJsonObject ro;
            ro.insert(QStringLiteral("通配符"), r.pattern);
            ro.insert(QStringLiteral("说明"), r.note);
            ro.insert(QStringLiteral("限制大小"), r.sizeMB);
            a.push_back(ro);
        }
        o.insert(QString::fromUtf8(key), a);
    };
    saveRules("白名单规则", whiteRules);
    saveRules("黑名单规则", blackRules);
#if defined(Q_OS_WIN)
    o.insert(QStringLiteral("规则平台"), QStringLiteral("windows"));
#elif defined(Q_OS_MACOS)
    o.insert(QStringLiteral("规则平台"), QStringLiteral("macos"));
#else
    o.insert(QStringLiteral("规则平台"), QStringLiteral("linux"));
#endif
    m_readStored = true;
    o.insert("快捷键", hotkey);
    o.insert("皮肤", skin);
    o.insert("语言", language);
    o.insert("快捷键修饰键", hotkeyMod); o.insert("快捷键虚拟键", hotkeyVk);
    /* 性能统计开关（引擎不保存，配置顶层三布尔是事实源；启动 Load 之前回放） */
    o.insert("统计载入保存", Eng().PerfSwitch(Engine::PerfArea::LoadSave));
    o.insert("统计磁盘遍历", Eng().PerfSwitch(Engine::PerfArea::Scan));
    o.insert("统计同步", Eng().PerfSwitch(Engine::PerfArea::Sync));
    if (s_settingsSystemPort) s_settingsSystemPort->SetDoubleCtrlTarget(m_generalPage.Draft().doubleCtrlTarget);   /* 运行时目标与落盘值同源（主窗轮询实时读这份） */
    QString err;
    /* 用 Update 再读一次：坏配置在这里会被拒绝，不会把 ReadAll 得到的空对象写回去。 */
    if (!App::Get().config.Update(QStringLiteral("设置窗"), [&](QJsonObject& root) {
            root = o;
        }, &err)) {
        qWarning().noquote() << err;
        ShowNotice(Tr(QStringLiteral("设置.保存失败")), true);
    }
}

void XjsSettingsWindow::ApplyState() {
    if (!m_host) return;
    XjsSearchWindow& w = m_host->Window();
    AppWindowConfig& cfg = m_host->Cfg();
    const bool taskbarOld = cfg.taskbarIcon;
    /* 缩放要先换内容坐标空间再重排其余字段的展示（ApplyUiZoom 内含落盘） */
    if (cfg.uiZoom != uiZoom) m_host->ApplyUiZoom(uiZoom);
    cfg.preview = preview;
    cfg.previewWidth = previewWidth;
    cfg.viewMode = viewMode;
    cfg.showSidebar = showSidebar;
    cfg.showStatus = showStatus;
    cfg.showFilter = (filterMode != 0);
    cfg.filterMode = filterMode;
    cfg.ctrlStyle = qBound(0, ctrlStyle, 3);
    cfg.minimalCtrl = minimalCtrl;
    cfg.nativeCtxMenu = nativeCtxMenu;
    cfg.showPin = showPin;
    if (!showPin) topmost = false;   /* 图钉藏了就不能留着“看不见的置顶” */
    cfg.taskbarIcon = taskbarIcon;
    cfg.searchDragWindow = searchDragWindow;
    cfg.dimInactive = dimInactive;
    cfg.topmost = topmost;
    cfg.timeStyle = timeStyle;
    cfg.rowHover = rowHover;
    cfg.rowHoverFade = rowHoverFade;
    cfg.driveBar = driveBar;
    cfg.defaultSel = defaultSel;
    cfg.focusAction = focusAction;
    cfg.appearPos = appearPos;
    cfg.createFill = createFill;
    cfg.createKeyword = createKeyword;
    cfg.openScore = openScore;
    cfg.mouseOpen = mouseOpen;
    cfg.openHide = openHide;
    cfg.asyncOpen = asyncOpen;
    cfg.elevation = elevation;
    cfg.hotkeyMod = hotkeyMod;
    cfg.hotkeyVk = hotkeyVk;
    cfg.skinName = skin;
    cfg.language = language;
    cfg.uiZoom = uiZoom;
    /* 新窗口以最后一次设置值为种子；已存在窗口各自持有自己的副本 */
    App::Get().winCfg = cfg;
    w.SetPreviewVisible(preview);
    w.SetViewMode(viewMode);
    w.SetShowSidebar(showSidebar);
    w.SetShowStatusbar(showStatus);
    w.SetFilterMode(filterMode);
    w.SetCtrlStyle(ctrlStyle);
    w.SetMinimalCtrlMenu(minimalCtrl);
    w.SetNativeCtxMenu(nativeCtxMenu);
    w.SetShowPin(showPin);
    if (taskbarOld != taskbarIcon) m_host->ApplyTaskbarIcon(taskbarIcon);
    if (w.Topmost() != topmost) m_host->ApplyTopmost(topmost);
    if (preview) w.SetPreviewWidth(previewWidth);
    w.PreviewPrepare();
    if (m_readStored) PushReadLimits(false);
    m_host->PersistConfig();
    m_host->RepaintOwner();
}

/* 匹配开关真正下发（键名与 xjs_result_SetSearchSettings 一致） */
void XjsSettingsWindow::ApplySearchSettings() {
    if (m_host) {
        SearchMatchConfig& m = m_host->Cfg().match;
        m.caseSensitive = caseSensitive;
        m.fullPinyin = fullPinyin;
        m.initialPinyin = initialPinyin;
        m.pinyinExact = pinyinExact;
        m.star = star;
        m.question = question;
        m.fullWidth = fullWidth;
        m.simpTrad = simpTrad;
        m.englishAbbr = englishAbbr;
        m.homophone = homophone;
        m.emptyShowsAll = emptyShowsAll;
    }
    QJsonObject o;
    o.insert("区分大小写", caseSensitive);
    o.insert("支持全拼", fullPinyin);
    o.insert("支持首拼", initialPinyin);
    o.insert("拼音完整匹配", pinyinExact);
    o.insert("支持星号", star);
    o.insert("支持问号", question);
    o.insert("匹配全角", fullWidth);
    o.insert("简繁互搜", simpTrad);
    o.insert("英文混合缩写", englishAbbr);
    o.insert("同音别字容错", homophone);
    o.insert("搜索词为空时显示所有文件", emptyShowsAll);
    Eng().SetSearchSettings(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
    if (m_host) m_host->RequeryNow();
}

/* 搜索范围 → SearchFilterConfig JSON（空/未启用 = 不限定） */
void XjsSettingsWindow::ApplyScope() {
    QJsonArray arr;
    if (scopeOn) {
        for (int i = 0; i < scopePaths.size(); ++i) {
            if (scopePaths[i].isEmpty()) continue;
            QJsonObject p;
            p.insert("路径", scopePaths[i]);
            p.insert("递归子目录", i < scopeRec.size() ? scopeRec[i] : true);
            arr.push_back(p);
        }
    }
    QString json;
    if (!arr.isEmpty()) {
        QJsonObject root;
        root.insert("搜索范围", arr);
        json = QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
    }
    Eng().SetScopeFilter(json);
    if (m_host) m_host->RequeryNow();
}

/* ---------------- 交互 ---------------- */

void XjsSettingsWindow::OpenChoiceMenu(const Hit& h) {
    if (h.card < 0 || h.card >= m_cards.size() || h.row < 0 || h.row >= m_cards[h.card].rows.size()) {
        OnAction(h.action);
        return;
    }
    const Row& r = m_cards[h.card].rows[h.row];
    if (r.options.isEmpty()) { OnAction(h.action); return; }
    QVector<MenuItem> items;
    const int cur = r.options.indexOf(r.value);
    for (int i = 0; i < r.options.size(); ++i) {
        MenuItem it;
        it.id = i + 1;
        it.title = r.options[i];
        it.checked = (i == cur);
        items.push_back(it);
    }
    const QFontMetricsF fm(App::Get().UiFont(12, QFont::Normal));
    qreal w = 120;
    for (const QString& o : r.options) w = qMax(w, fm.horizontalAdvance(o) + 44);
    w = qBound<qreal>(120, w, 320);
    const QPoint anchor = PageToGlobal(QPointF(h.rect.left(), h.rect.bottom()));
    XjsMenu* menu = XjsMenu::Show(this, anchor, items, w);
    const int action = h.action;
    menu->onActivate = [this, action](int id) {
        m_choice = qMax(0, id - 1);
        OnAction(action);
    };
}

bool XjsSettingsWindow::DevOpenChoice(int action) {
    grab();   /* 离屏渲染一次，填好 m_hits 再找行 */
    for (const Hit& h : m_hits) {
        if (h.kind == 1 && h.action == action) {
            OpenChoiceMenu(h);
            return true;
        }
    }
    return false;
}

void XjsSettingsWindow::PerfAction(int action) {
    Engine& eng = Eng();
    auto switchArea = [&](Engine::PerfArea area) {
        if (!eng.SetPerfSwitch(area, !eng.PerfSwitch(area))) {
            ShowNotice(Tr(QStringLiteral("设置.性能.开关失败")), true);
            return false;
        }
        SaveState();
        BuildPage();
        update();
        return true;
    };
    switch (action) {
    case kPerfMemLock: {
        if (!s_settingsSystemPort || !s_settingsSystemPort->MemLockSupported()) return;
        const int cur = s_settingsSystemPort->MemLockQuery();
        const bool enable = !(cur == MemLockEnabled || cur == MemLockGrantedOff || cur == MemLockGranted);
        if (s_settingsSystemPort->MemLockApply(enable)) {
            const int ns = s_settingsSystemPort->MemLockQuery();
            ShowNotice(Tr(QStringLiteral("设置.内存.当前状态")) + TrZh(MemLockStateText(ns)), false);
        } else {
            ShowNotice(Tr(QStringLiteral("设置.内存.操作失败")), true);
        }
        BuildPage();
        update();
        return;
    }
    case kPerfLoadSw: switchArea(Engine::PerfArea::LoadSave); return;
    case kPerfScanSw: switchArea(Engine::PerfArea::Scan); return;
    case kPerfSyncSw: switchArea(Engine::PerfArea::Sync); return;
    case kPerfLoadClear: eng.ClearPerfText(Engine::PerfArea::LoadSave); BuildPage(); update(); return;
    case kPerfScanClear: eng.ClearPerfText(Engine::PerfArea::Scan); BuildPage(); update(); return;
    case kPerfSyncClear: eng.ClearPerfText(Engine::PerfArea::Sync); BuildPage(); update(); return;
    case kPerfLoadCopy: case kPerfScanCopy: case kPerfSyncCopy: case kPerfMemCopy: {
        const Engine::PerfArea area = (action == kPerfScanCopy) ? Engine::PerfArea::Scan
                                    : (action == kPerfSyncCopy) ? Engine::PerfArea::Sync
                                                                : Engine::PerfArea::LoadSave;
        const QString text = (action == kPerfMemCopy) ? eng.MemorySizeText() : eng.PerfData(area);
        if (text.isEmpty()) { ShowNotice(Tr(QStringLiteral("设置.性能.暂无数据")), false); return; }
        QGuiApplication::clipboard()->setText(text);
        ShowNotice(Tr(QStringLiteral("状态栏.已复制")), false);
        return;
    }
    default: return;
    }
}

/* 换肤唯一入口（皮肤网格点击与旧下拉循环共用；参照 XjsApplySkinToWindow）：
   同名请求直接忽略（参照防环口径）；换肤立即生效，每窗档案与设置文件即时落盘
   （参照 XjsApplySkinToWindow 末尾 XjsSaveConfig）；网格选中态随 BuildPage 重画。 */
void XjsSettingsWindow::ApplySkin(int idx) {
    if (idx < 0 || idx >= skinOptions.size()) return;
    const QString name = skinOptions.at(idx);
    if (name == skin) return;
    const QString p = FindSkinFile(name);
    QString err;
    if (p.isEmpty() || !LoadSkin(p, &App::Get().skin, &err)) return;   /* 解析失败 = 皮肤不动 */
    skin = name;
    App::Get().skinName = skin;   /* 全局镜像立即认领；owner 字段同步写，激活时不再回翻旧皮 */
    if (m_host) {
        m_host->Cfg().skinName = skin;
        m_host->PersistConfig();   /* 每窗 skin 落档（即时落盘） */
        m_host->RepaintOwner();
        m_host->NotifyPluginSkinChanged();   /* 插件自建窗跟随，与 MCP port 同一事件口径 */
    }
    SyncCaptionTheme();   /* 换肤后标题栏深浅立即跟随（参照换肤纪元重建处再同步） */
    SaveState();
    BuildPage();
    update();
}

void XjsSettingsWindow::OnAction(int action) {
    const int choice = m_choice;
    m_choice = -1;
    SettingsPageContext context = PageContext();
    if (m_generalPage.OnAction(action, choice, m_generalPage.Draft(), context)) {
        SaveState();
        ApplyState();
        BuildPage();
        update();
        return;
    }
    if (action >= 7601 && action <= 7604) {
        /* 磁盘变化：总开关即时下发给引擎（其余三项即时改内存，保存时落盘；
           插拔事件读的是落盘配置，所以改完即 SaveState）。 */
        if (action == 7601) {
            driveWatch = !driveWatch;
            if (!Eng().SetDriveWatch(driveWatch)) {
                driveWatch = !driveWatch;   /* 下发失败回滚，开关不撒谎 */
                qWarning().noquote() << "盘变化监视开关下发失败";
            }
        } else if (driveWatch) {
            if (action == 7602) driveRemoveIndex = !driveRemoveIndex;
            else if (action == 7603) driveScanUsb = !driveScanUsb;
            else driveScanFixed = !driveScanFixed;
        }
        SaveState();
        BuildPage();
        update();
        return;
    }
    if (action >= kSyncDriveActBase && action < kSyncDriveActBase + 64) {
        /* 按盘自动同步：只改该盘监听开关，不删盘符记录/USN 断点；引擎落库，
           设置页每次重建时从引擎回读，避免界面状态与库内不一致。 */
        const int 下标 = action - kSyncDriveActBase;
        if (下标 >= 0 && 下标 < syncDriveKeys.size()) {
            const QString 盘 = syncDriveKeys[下标];
            const bool 新值 = !Eng().SyncDriveAuto(盘);
            if (!Eng().SetSyncDriveAuto(盘, 新值)) {
                ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.开关失败")) + Eng().LastErrorText(), true);
            }
        }
        BuildPage();
        update();
        return;
    }
    if (action == kSyncRefreshAct) {
        BuildPage();
        ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.刷新完成")), false);
        update();
        return;
    }
    if (action == kSyncAdminRestartAct) {
        if (!m_host || !m_host->RelaunchAsAdmin()) {
            ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.以管理员重启.失败")), true);
        }
        return;
    }
    if (action >= kSyncRescanActBase && action < kSyncRescanActBase + 64) {
        const int 下标 = action - kSyncRescanActBase;
        if (下标 >= 0 && 下标 < syncDriveKeys.size())
            StartDriveRescan(syncDriveKeys[下标]);
        return;
    }
    if (action >= kSyncMenuActBase && action < kSyncMenuActBase + 64) {
        const int 下标 = action - kSyncMenuActBase;
        if (下标 < 0 || 下标 >= syncDriveKeys.size()) return;
        QRectF 按钮;
        for (const Hit& h : m_hits) {
            if (h.action == action && h.kind == 2) { 按钮 = h.rect; break; }
        }
        if (按钮.isEmpty()) return;
        const QString 盘 = syncDriveKeys[下标];
        bool 待补齐 = false;
        for (const QJsonValue& v : Eng().SyncDriveStatusList()) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("盘符")).toString() == 盘) {
                待补齐 = o.value(QStringLiteral("待补齐")).toBool(false);
                break;
            }
        }
        OpenDriveMaintenanceMenu(盘, PageToGlobal(QPointF(按钮.left(), 按钮.bottom())), 待补齐);
        return;
    }
    if (action >= kSyncRebuildActBase && action < kSyncRebuildActBase + 64) {
        const int 下标 = action - kSyncRebuildActBase;
        if (下标 >= 0 && 下标 < syncDriveKeys.size()) AskDriveRebuild(syncDriveKeys[下标]);
        return;
    }
    if (action >= kSyncRemoveActBase && action < kSyncRemoveActBase + 64) {
        const int 下标 = action - kSyncRemoveActBase;
        if (下标 >= 0 && 下标 < syncDriveKeys.size()) AskDriveRemove(syncDriveKeys[下标]);
        return;
    }
    if (action == kExcludeAddAct) {
        if (Eng().Scanning() || Eng().Loading()) {
            ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.扫描中")), true);
            return;
        }
        const QString dir = QFileDialog::getExistingDirectory(
            this, Tr(QStringLiteral("设置.索引.排除目录.选择标题")), QString());
        if (dir.isEmpty()) return;
        const QString norm = QDir::toNativeSeparators(dir);
#ifdef Q_OS_WIN
        const Qt::CaseSensitivity 大小写 = Qt::CaseInsensitive;
#else
        const Qt::CaseSensitivity 大小写 = Qt::CaseSensitive;
#endif
        for (const QString& p : Eng().ExcludedDirs()) {
            if (ExcludePathKey(p).compare(ExcludePathKey(norm), 大小写) == 0) {
                ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.已存在")), true);
                return;
            }
        }
        AskExcludeDir(norm);
        return;
    }
    if (action >= kExcludeRemoveActBase && action < kExcludeRemoveActBase + kExcludeRemoveActW) {
        const int 下标 = action - kExcludeRemoveActBase;
        if (下标 >= 0 && 下标 < excludeKeys.size()) RemoveExcludeDir(excludeKeys[下标]);
        return;
    }
    if (action == kRebuildAct) {
        RebuildOpen();
        return;
    }
    if (action >= kAppearActBase && action < kAppearActBase + 12) {
        appearPos = action - kAppearActBase;   /* 只写所属窗口字段并落盘；实际落点在激活时套用 */
        SaveState();
        ApplyState();
        BuildPage();
        update();
        return;
    }
    if (action >= kFilterModeActBase && action < kFilterModeActBase + 3) {
        filterMode = qBound(0, action - kFilterModeActBase, 2);
        showFilter = filterMode != 0;
        SaveState();
        ApplyState();
        BuildPage();
        update();
        return;
    }
    if (action >= kDriveActBase && action < kDriveActBase + 3) {
        driveBar = qBound(0, action - kDriveActBase, 2);
        SaveState();
        ApplyState();
        BuildPage();
        update();
        return;
    }
    if (action >= kTimeActBase && action < kTimeActBase + 3) {
        timeStyle = qBound(0, action - kTimeActBase, 2);
        SaveState();
        ApplyState();
        BuildPage();
        update();
        return;
    }
    if (action >= kViewActBase && action < kViewActBase + 5) {
        viewMode = qBound(0, action - kViewActBase, 4);
        SaveState();
        ApplyState();
        BuildPage();
        update();
        return;
    }
    if (action == 70) {             /* 默认排序（每窗档案初始默认；立即套到当前结果并重搜） */
        if (choice >= 0 && choice < 7 && m_host) {
            m_host->ApplyDefaultSort(QString::fromUtf8(kSortPresets[choice].field),
                                     kSortPresets[choice].asc);
            BuildPage();
            update();
        }
        return;
    }
    if (action == 71) {             /* 默认选中（0=不自动选中，1=自动选中） */
        if (choice >= 0) {
            defaultSel = qBound(0, choice, 1);
            SaveState();
            ApplyState();
            BuildPage();
            update();
        }
        return;
    }
    if (action >= kSkinActBase && action < kSkinActBase + 300) {
        ApplySkin(action - kSkinActBase);   /* 点卡片直换（参照 ACT_GRID_MENU → XjsApplySkinToWindow） */
        return;
    }
    if (action >= 1440 && action < 1640) {
        RuleOpen(9, action - 1440);
        return;
    }
    if (action >= 1700 && action < 1900) {
        AskProfileDelete(action - 1700);
        return;
    }
    if (action >= kPerfMemLock && action <= kPerfMemCopy) { PerfAction(action); return; }
    if (action >= kRuleEditW && action < kRuleEditW + 512) { RuleOpen(6, action - kRuleEditW); return; }
    if (action >= kRuleDelW && action < kRuleDelW + 512) {
        const int idx = action - kRuleDelW;
        if (m_armKind == 6 && m_armIdx == idx) RuleDelete(6, idx);
        else { m_armKind = 6; m_armIdx = idx; update(); }
        return;
    }
    if (action >= kRuleEditB && action < kRuleEditB + 512) { RuleOpen(7, action - kRuleEditB); return; }
    if (action >= kRuleDelB && action < kRuleDelB + 512) {
        const int idx = action - kRuleDelB;
        if (m_armKind == 7 && m_armIdx == idx) RuleDelete(7, idx);
        else { m_armKind = 7; m_armIdx = idx; update(); }
        return;
    }
    if (action == kRuleAddW) { RuleOpen(6, -1); return; }
    if (action == kRuleAddB) { RuleOpen(7, -1); return; }
    switch (action) {
    case 1: preview = !preview; break;
    case 2: {
        static const int kW[] = {400, 460, 520, 600};
        int cur = 0;
        for (int i = 0; i < 4; ++i) if (kW[i] == previewWidth) cur = i;
        previewWidth = kW[choice >= 0 ? qBound(0, choice, 3) : (cur + 1) % 4];
        break;
    }
    case 3: viewMode = choice >= 0 ? qBound(0, choice, 4) : (viewMode + 1) % 5; break;
    case 4: showSidebar = !showSidebar; break;
    case 5: showStatus = !showStatus; break;
    case 6: filterMode = filterMode ? 0 : 1; showFilter = filterMode != 0; break;
    case 7: topmost = !topmost; break;
    case 8: timeStyle = choice >= 0 ? qBound(0, choice, 2) : (timeStyle + 1) % 3; break;
    case 9: rowHover = !rowHover; break;
    case 10: rowHoverFade = !rowHoverFade; break;
    case 11: driveBar = choice >= 0 ? qBound(0, choice, 2) : (driveBar + 1) % 3; break;
    case 12: homophone = choice >= 0 ? qBound(0, choice, 2) : (homophone + 1) % 3; break;
    case 13: caseSensitive = !caseSensitive; break;
    case 14: simpTrad = !simpTrad; break;
    case 15: fullPinyin = !fullPinyin; break;
    case 16: initialPinyin = !initialPinyin; break;
    case 17: fullWidth = !fullWidth; break;
    case 60: emptyShowsAll = !emptyShowsAll; break;
    case 61: pinyinExact = !pinyinExact; break;
    case 62: question = !question; break;
    case 63: star = !star; break;
    case 64: englishAbbr = !englishAbbr; break;
    case 65: scopeOn = !scopeOn; scopeDirty = true; break;
    case 66: {
        const QString dir = QFileDialog::getExistingDirectory(
            this, Tr(QStringLiteral("设置.索引.选择范围标题")), QString());
        if (dir.isEmpty()) return;
        const QString norm = QDir::toNativeSeparators(dir);
        bool dup = false;
        for (const QString& p : scopePaths) if (QDir::cleanPath(p) == QDir::cleanPath(norm)) { dup = true; break; }
        if (!dup && scopePaths.size() < 20) {
            scopePaths.push_back(norm);
            scopeRec.push_back(true);
            scopeDirty = true;
        }
        break;
    }
    case 18: openHide = !openHide; break;
    case 19: asyncOpen = !asyncOpen; break;
    case 20: elevation = !elevation; break;
    case 21:
        mouseOpen = choice >= 0 ? qBound(0, choice, 1) : (mouseOpen == 1 ? 0 : 1);
        break;
    case 48:
        QGuiApplication::clipboard()->setText(AboutVersionInfoText(Eng()));
        ShowNotice(Tr(QStringLiteral("设置.关于.版本已复制")), false);
        break;
    case 49:
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/Winlpl/xunjieso")));
        break;
    case 50:
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.xunjieso.com/")));
        break;
    case 45: {
        int idx = -1;
        for (int i = 0; i < kOpenScoreRateCount; ++i)
            if (kOpenScoreRates[i] == openScore) { idx = i; break; }
        if (choice >= 0)
            openScore = kOpenScoreRates[qBound(0, choice, kOpenScoreRateCount - 1)];
        else
            openScore = kOpenScoreRates[(idx + 1) % kOpenScoreRateCount];
        break;
    }
    case 46:
        createFill = choice >= 0 ? qBound(0, choice, 2) : (createFill + 1) % 3;
        break;
    case 47:
        RuleOpen(10, -1);
        return;
    case 28: {
        int idx = 0;
        for (int i = 0; i < kFrlSizeN; ++i) if (kFrlSizes[i] == readLimitMB) idx = i;
        readLimitMB = kFrlSizes[choice >= 0 ? qBound(0, choice, kFrlSizeN - 1) : (idx + 1) % kFrlSizeN];
        PushReadLimits(true);
        break;
    }
    case 29: {   /* 旧下拉循环路径（皮肤行已改预览网格，此分支仅兜底）；真入口 = ApplySkin */
        int idx = skinOptions.indexOf(skin);
        ApplySkin(choice >= 0 ? qBound(0, choice, qMax(0, skinOptions.size() - 1))
                              : (idx + 1) % qMax(1, skinOptions.size()));
        break;
    }
    case 30: {
        int idx = languageOptions.indexOf(language);
        if (languageOptions.isEmpty()) break;
        const QString prev = language;
        language = languageOptions.value(choice >= 0 ? qBound(0, choice, languageOptions.size() - 1)
                                                     : (idx + 1) % languageOptions.size());
        const QString p = FindLanguageFile(EffectiveLanguageCode(language));
        QString err;
        if (!p.isEmpty() && LoadLanguage(p, &err)) {
            if (m_host) {
                m_host->Cfg().language = language;
                m_host->PersistConfig();   /* 参照 XjsApplyUiLang：切换即落盘，不等关设置窗 */
            }
            App::Get().winCfg.language = language;
            SyncOwnerTitle();
            if (m_host) m_host->RepaintOwner();
            BuildPage();
            RefreshNativeMenuBar();   /* macOS 原生菜单 + 动态侧栏文案随语言重建 */
            if (m_host) m_host->RefreshStatusText();   /* 状态栏「共 N 项」等缓存文字按新语言重算 */
        } else {
            language = prev;   /* 包缺失/解析失败不落半截状态 */
        }
        break;
    }
    case 31: {
        /* 参照 XjsApplyZoom：范围 50%–200%（十分之一档 5..20），选中即应用并落盘 */
        if (choice >= 0) uiZoom = 5 + qBound(0, choice, 15);
        else uiZoom = uiZoom >= 20 ? 5 : uiZoom + 1;
        break;
    }
    case 32: {
        /* 打开本机实际在用的配置目录，不写死任何平台路径。 */
        const QString cfgDir = ConfigDirPath();
        QDesktopServices::openUrl(QUrl::fromLocalFile(
            cfgDir.isEmpty() ? QCoreApplication::applicationDirPath() : cfgDir));
        break;
    }
    case 40:   /* 赞助页：打开官网赞助页（开源免费，自愿赞助） */
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.xunjieso.com/sponsor.html")));
        break;
    case 33:
        QDesktopServices::openUrl(QUrl::fromLocalFile(QCoreApplication::applicationDirPath()));
        break;
    case 34:
        captureHotkey = true;
        hotkeyWarn = false;
        setFocus(Qt::OtherFocusReason);
        break;
    case 35: focusAction = choice >= 0 ? (choice == 1 ? 1 : 0) : (focusAction + 1) % 2; break;
    case 36: appearPos = choice >= 0 ? qBound(0, choice, 11) : (appearPos + 1) % 12; break;
    case 37: ctrlStyle = choice >= 0 ? qBound(0, choice, 3) : (ctrlStyle + 1) % 4; break;
    case 38: minimalCtrl = !minimalCtrl; break;
    case 54: nativeCtxMenu = !nativeCtxMenu; break;
    case 53:
        showPin = !showPin;
        if (!showPin) topmost = false;   /* 同一入口：藏图钉必然撤掉置顶 */
        break;
    case 39: taskbarIcon = !taskbarIcon; break;
    case 52: searchDragWindow = !searchDragWindow; break;
    case 51: dimInactive = !dimInactive; break;
    default:
        if (action >= 100 && action < 120) {
            const int idx = action - 100;
            if (idx < scopeRec.size()) {
                scopeRec[idx] = !scopeRec[idx];
                scopeDirty = true;
            }
        } else if (action >= 120 && action < 140) {
            const int idx = action - 120;
            if (idx < scopePaths.size()) {
                scopePaths.removeAt(idx);
                if (idx < scopeRec.size()) scopeRec.removeAt(idx);
                scopeDirty = true;
            }
        }
        break;
    }
    SaveState();
    ApplyState();
    if (action == 39 && m_host) m_host->ApplyTaskbarIcon(taskbarIcon);
    if ((action >= 12 && action <= 17) || (action >= 60 && action <= 64)) ApplySearchSettings();
    if (action == 65 || action == 66 || (action >= 100 && action < 144)) ApplyScope();
    BuildPage();
    update();
}

bool XjsSettingsWindow::UiProbe(const QJsonObject& p, QString* err) {
    if (!isVisible()) {
        if (err) *err = QStringLiteral("设置窗没有打开");
        return false;
    }
    const QString op = p.value(QStringLiteral("op")).toString();
    const int x = int(p.value(QStringLiteral("x")).toDouble(-1));
    const int y = int(p.value(QStringLiteral("y")).toDouble(-1));
    const qreal z = m_zoom > 0 ? m_zoom : 1.0;
    const qreal wl = WLog(), hl = HLog();
    if (op == QLatin1String("click") || op == QLatin1String("move") || op == QLatin1String("wheel")) {
        if (x < 0 || y < 0 || x >= wl || y >= hl) {
            if (err) *err = QStringLiteral("坐标超出设置窗客户区");
            return false;
        }
        const QPointF local(x * z, y * z);
        const QPointF global = mapToGlobal(local.toPoint());
        if (op == QLatin1String("click")) {
            QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton,
                              Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton,
                                Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(this, &press);
            QApplication::sendEvent(this, &release);
        } else if (op == QLatin1String("move")) {
            QMouseEvent move(QEvent::MouseMove, local, global, Qt::NoButton, Qt::NoButton,
                             Qt::NoModifier);
            QApplication::sendEvent(this, &move);
        } else {
            int delta = int(p.value(QStringLiteral("delta")).toDouble(-120));
            if (delta == 0) delta = -120;
            QWheelEvent wheel(local, global, QPoint(), QPoint(0, delta), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(this, &wheel);
        }
        update();
        return true;
    }
    if (op == QLatin1String("type")) {
        const QString text = p.value(QStringLiteral("text")).toString();
        if (text.isEmpty()) {
            if (err) *err = QStringLiteral("要输入的文字为空");
            return false;
        }
        QWidget* popup = QApplication::activePopupWidget();
        if (popup && popup != this) {
            for (const QChar ch : text) {
                QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
                QKeyEvent release(QEvent::KeyRelease, 0, Qt::NoModifier, QString(ch));
                QApplication::sendEvent(popup, &press);
                QApplication::sendEvent(popup, &release);
            }
            update();
            return true;
        }
        if (m_tblRow < 0 && !m_ruleOpen && !m_rbOpen) {
            if (err) *err = QStringLiteral("当前没有可输入的编辑框 (先点表格单元格或规则/重建对话框的输入框)");
            return false;
        }
        setFocus(Qt::OtherFocusReason);
        for (const QChar ch : text) {
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
            QKeyEvent release(QEvent::KeyRelease, 0, Qt::NoModifier, QString(ch));
            QApplication::sendEvent(this, &press);
            QApplication::sendEvent(this, &release);
        }
        update();
        return true;
    }
    if (op == QLatin1String("key")) {
        const QString name = p.value(QStringLiteral("key")).toString();
        int key = 0;
        if (name.compare(QStringLiteral("Esc"), Qt::CaseInsensitive) == 0 ||
            name.compare(QStringLiteral("Escape"), Qt::CaseInsensitive) == 0) key = Qt::Key_Escape;
        else if (name.compare(QStringLiteral("Enter"), Qt::CaseInsensitive) == 0 ||
                 name.compare(QStringLiteral("Return"), Qt::CaseInsensitive) == 0) key = Qt::Key_Return;
        else if (name.compare(QStringLiteral("Tab"), Qt::CaseInsensitive) == 0) key = Qt::Key_Tab;
        else if (name.compare(QStringLiteral("Backtab"), Qt::CaseInsensitive) == 0) key = Qt::Key_Backtab;
        else if (name.compare(QStringLiteral("Space"), Qt::CaseInsensitive) == 0) key = Qt::Key_Space;
        else if (name.compare(QStringLiteral("Backspace"), Qt::CaseInsensitive) == 0) key = Qt::Key_Backspace;
        else if (name.compare(QStringLiteral("Delete"), Qt::CaseInsensitive) == 0) key = Qt::Key_Delete;
        else if (name.compare(QStringLiteral("Up"), Qt::CaseInsensitive) == 0) key = Qt::Key_Up;
        else if (name.compare(QStringLiteral("Down"), Qt::CaseInsensitive) == 0) key = Qt::Key_Down;
        else if (name.compare(QStringLiteral("Left"), Qt::CaseInsensitive) == 0) key = Qt::Key_Left;
        else if (name.compare(QStringLiteral("Right"), Qt::CaseInsensitive) == 0) key = Qt::Key_Right;
        else if (name.compare(QStringLiteral("Home"), Qt::CaseInsensitive) == 0) key = Qt::Key_Home;
        else if (name.compare(QStringLiteral("End"), Qt::CaseInsensitive) == 0) key = Qt::Key_End;
        else if (name.compare(QStringLiteral("PageUp"), Qt::CaseInsensitive) == 0) key = Qt::Key_PageUp;
        else if (name.compare(QStringLiteral("PageDown"), Qt::CaseInsensitive) == 0) key = Qt::Key_PageDown;
        else if (name.size() >= 2 && (name.at(0) == QLatin1Char('F') || name.at(0) == QLatin1Char('f'))) {
            bool ok = false;
            const int n = name.mid(1).toInt(&ok);
            if (ok && n >= 1 && n <= 12) key = Qt::Key_F1 + n - 1;
        }
        if (!key) {
            if (err) *err = QStringLiteral("不认识的按键: ") + name;
            return false;
        }
        QWidget* target = QApplication::activePopupWidget();
        if (!target || target == this) target = this;
        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
        QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
        QApplication::sendEvent(target, &press);
        QApplication::sendEvent(target, &release);
        update();
        return true;
    }
    if (err) *err = QStringLiteral("未知测试动作: ") + op;
    return false;
}

QJsonObject XjsSettingsWindow::UiLayout() {
    grab();   /* 离屏渲染一次，填好 m_hits；不改变窗口可见状态 */
    QJsonObject o;
    o.insert(QStringLiteral("页"), CategoryName());
    QJsonArray area;
    area.append(WLog());
    area.append(HLog());
    o.insert(QStringLiteral("客户区"), area);
    o.insert(QStringLiteral("滚动"), m_scroll);
    o.insert(QStringLiteral("最大滚动"), MaxScrollValue());
    QJsonArray controls;
    for (const Hit& h : m_hits) {
        QJsonObject c;
        c.insert(QStringLiteral("x"), h.rect.x());
        c.insert(QStringLiteral("y"), h.rect.y());
        c.insert(QStringLiteral("宽"), h.rect.width());
        c.insert(QStringLiteral("高"), h.rect.height());
        c.insert(QStringLiteral("kind"), h.kind);
        c.insert(QStringLiteral("action"), h.action);
        c.insert(QStringLiteral("card"), h.card);
        c.insert(QStringLiteral("row"), h.row);
        if (h.disabled) c.insert(QStringLiteral("disabled"), true);
        if (h.card >= 0 && h.card < m_cards.size() && h.row >= 0 &&
            h.row < m_cards[h.card].rows.size()) {
            const Row& r = m_cards[h.card].rows[h.row];
            if (!r.title.isEmpty()) c.insert(QStringLiteral("标题"), r.title);
            if (!r.desc.isEmpty()) c.insert(QStringLiteral("说明"), r.desc);
            if (!r.value.isEmpty()) c.insert(QStringLiteral("值"), r.value);
            c.insert(QStringLiteral("行类型"), r.kind);
            if (!r.options.isEmpty()) {
                QJsonArray opts;
                for (const QString& opt : r.options) opts.append(opt);
                c.insert(QStringLiteral("选项"), opts);
                c.insert(QStringLiteral("当前选项"), r.options.indexOf(r.value));
            }
        }
        if (h.tblRow >= 0 && h.tblTab >= 0 && h.tblTab < tableTabs.size()) {
            const TableTab& t = tableTabs[h.tblTab];
            c.insert(QStringLiteral("表格页"), t.name);
            c.insert(QStringLiteral("表行"), h.tblRow);
            if (h.tblCol >= 0) {
                c.insert(QStringLiteral("表列"), h.tblCol);
                if (h.tblCol < t.headers.size()) c.insert(QStringLiteral("表头"), t.headers[h.tblCol]);
                if (h.tblRow < t.rows.size() && h.tblCol < t.rows[h.tblRow].size())
                    c.insert(QStringLiteral("单元格"), t.rows[h.tblRow][h.tblCol]);
            }
        }
        controls.append(c);
    }
    o.insert(QStringLiteral("控件"), controls);
    if (m_tblRow >= 0 && m_tblCol >= 0 && tableTab >= 0 && tableTab < tableTabs.size()) {
        const TableTab& et = tableTabs[tableTab];
        if (m_tblRow < et.rows.size() && m_tblCol < et.headers.size() &&
            m_tblCol < et.rows[m_tblRow].size()) {
            QJsonObject editing;
            editing.insert(QStringLiteral("表格页"), et.name);
            editing.insert(QStringLiteral("表行"), m_tblRow);
            editing.insert(QStringLiteral("表列"), m_tblCol);
            editing.insert(QStringLiteral("表头"), et.headers[m_tblCol]);
            editing.insert(QStringLiteral("文本"), et.rows[m_tblRow][m_tblCol]);
            editing.insert(QStringLiteral("光标"), m_tblCaret);
            if (m_tblSelAnchor >= 0)
                editing.insert(QStringLiteral("选区"),
                               QJsonArray{qMin(m_tblCaret, m_tblSelAnchor), qMax(m_tblCaret, m_tblSelAnchor)});
            o.insert(QStringLiteral("编辑单元格"), editing);
        }
    }
    auto rectJson = [](const QRectF& r) {
        QJsonArray a;
        a.append(r.x()); a.append(r.y()); a.append(r.width()); a.append(r.height());
        return a;
    };
    auto ctlJson = [&](const QString& name, const QString& act, const QRectF& r,
                       bool hasCheck = false, bool checked = false) {
        QJsonObject c;
        c.insert(QStringLiteral("名称"), name);
        c.insert(QStringLiteral("动作"), act);
        c.insert(QStringLiteral("矩形"), rectJson(r));
        if (hasCheck) c.insert(QStringLiteral("选中"), checked);
        return c;
    };
    QJsonObject sub;
    if (m_confirm.Active()) {
        sub.insert(QStringLiteral("类型"), QStringLiteral("确认框"));
        sub.insert(QStringLiteral("标题"), m_confirm.Title());
        sub.insert(QStringLiteral("消息"), m_confirm.Desc());
        sub.insert(QStringLiteral("卡片"), rectJson(m_confirm.CardRect()));
        sub.insert(QStringLiteral("焦点"), m_confirm.Focus() == 1 ? QStringLiteral("取消") : QStringLiteral("确定"));
        QJsonArray a;
        a.append(ctlJson(QStringLiteral("取消"), QStringLiteral("点击"), m_confirm.CancelRect()));
        a.append(ctlJson(m_askProfile >= 0 ? QStringLiteral("删除") : QStringLiteral("确定"),
                         QStringLiteral("点击"), m_confirm.OkRect()));
        sub.insert(QStringLiteral("控件"), a);
    } else if (m_ruleOpen) {
        const QString kindText = (m_ruleKind == 9) ? QStringLiteral("窗口重命名")
            : (m_ruleKind == 10) ? QStringLiteral("新建窗口关键词")
            : (m_ruleKind == 7) ? (m_ruleIdx >= 0 ? QStringLiteral("编辑黑名单") : QStringLiteral("添加黑名单"))
            : (m_ruleIdx >= 0 ? QStringLiteral("编辑白名单") : QStringLiteral("添加白名单"));
        sub.insert(QStringLiteral("类型"), kindText);
        sub.insert(QStringLiteral("卡片"), rectJson(m_ruleCardRc));
        QJsonArray a;
        const QString fieldName = (m_ruleKind == 9) ? QStringLiteral("名称")
            : (m_ruleKind == 10) ? QStringLiteral("关键词") : QStringLiteral("通配符");
        a.append(ctlJson(fieldName, QStringLiteral("输入"), m_rulePatRc));
        if (m_ruleKind == 6 || m_ruleKind == 7)
            a.append(ctlJson(QStringLiteral("说明"), QStringLiteral("输入"), m_ruleNoteRc));
        if (m_ruleKind == 6) a.append(ctlJson(QStringLiteral("本条上限"), QStringLiteral("点击"), m_ruleCapRc));
        a.append(ctlJson(QStringLiteral("取消"), QStringLiteral("点击"), m_ruleCancelRc));
        a.append(ctlJson(QStringLiteral("确定"), QStringLiteral("点击"), m_ruleOkRc));
        sub.insert(QStringLiteral("控件"), a);
    } else if (m_rbOpen) {
        const RebuildLay l = RebuildLayout();
        sub.insert(QStringLiteral("类型"), QStringLiteral("重建索引"));
        sub.insert(QStringLiteral("卡片"), rectJson(l.card));
        static const char* const kFieldKeys[7] = {
            "重建字段.评分", "重建字段.文件大小", "重建字段.修改时间",
            "重建字段.创建时间", "重建字段.访问时间", "重建字段.文件属性", "重建字段.别名"
        };
        QJsonArray a;
        for (int i = 0; i < 7; ++i)
            a.append(ctlJson(Tr(QString::fromUtf8(kFieldKeys[i])), QStringLiteral("点击"),
                             l.fieldBox[i], true, m_rbField[i]));
        for (int i = 0; i < m_rbDrives.size(); ++i) {
            const RebuildDrive& d = m_rbDrives[i];
            QJsonObject c = ctlJson(d.label + (d.usb ? QStringLiteral("（U盘）") : QString()),
                                    QStringLiteral("点击"), l.driveBox[i], true, d.checked);
            c.insert(QStringLiteral("路径"), d.path);
            a.append(c);
        }
        a.append(ctlJson(QStringLiteral("取消"), QStringLiteral("点击"), l.cancel));
        a.append(ctlJson(QStringLiteral("开始重建"), QStringLiteral("点击"), l.ok));
        sub.insert(QStringLiteral("控件"), a);
        if (!m_rbErr.isEmpty()) sub.insert(QStringLiteral("错误"), m_rbErr);
    }
    if (!sub.isEmpty()) o.insert(QStringLiteral("子窗"), sub);
    if (auto* menu = XjsMenu::Active(); menu && menu->isVisible())
        o.insert(QStringLiteral("菜单"), menu->ProbeJson());
    return o;
}

void XjsSettingsWindow::ClearPressPending() {
    m_pressKind = 0;
    m_pressHit = Hit();
    m_pressMods = Qt::NoModifier;
    m_pressSide = -1;
    m_pressSideCat = 0;
    m_pressSideLevel = 0;
}

void XjsSettingsWindow::ActivateHit(const Hit& h, Qt::KeyboardModifiers mods) {
    if (h.kind == 17) {   /* 性能统计树节点：整行点击切换展开/折叠 */
        TogglePerfNode(h.perfArea, h.perfNode);
        return;
    }
    if (h.kind == 14) {   /* 分类表图标格：开图标选择器，不做就地编辑 */
        OpenCategoryIconMenu(h);
        return;
    }
    if (h.kind == 9) {   /* 名单药丸：本体=编辑/多选，右端 ×=两击删除 */
        const bool ctrl = (mods & Qt::ControlModifier) != 0;
        const bool shift = (mods & Qt::ShiftModifier) != 0;
        TagPillClick(h.tagKind, h.tagIdx, h.tagDel, ctrl, shift);
        return;
    }
    if (h.kind == 8) {   /* 表格 保存/添加/删除 */
        if (h.action >= 3000 && h.action < 3020) {
            const int tab = (h.action - 3000) / 10;
            if (tab < 0 || tab >= tableTabs.size()) return;
            tableTab = tab;
            if (h.action % 10 == 0) { TableSave(); return; }
            TableEndEdit();   /* 新增行要按新行自己的空值记原值, 不能沿用上一行的编辑快照 */
            TableTab& t = tableTabs[tab];
            if (t.rows.size() < 256) {
                QStringList blank;
                for (int i = 0; i < t.headers.size(); ++i) blank << QString();
                t.rows.prepend(blank);
                m_scroll = qMax<qreal>(0, tableCardTops.value(tab, 0) - 16);
                m_hlCardIdx = -1;
                /* 分类表首列是图标选择，不参与就地编辑；新行光标直接落“名称” */
                TableBeginEdit(tab, 0, t.kind == 0 ? 1 : 0, 0, 0, 0);
            }
            update();
            return;
        }
        if (h.action >= 3100 && h.action < 5100) {
            const int tab = (h.action - 3100) / 1000;
            const int idx = (h.action - 3100) % 1000;
            if (tab < 0 || tab >= tableTabs.size() || idx >= tableTabs[tab].rows.size()) return;
            if (tab == tableTab) {
                if (m_tblRow == idx) TableEndEdit();
                else if (m_tblRow > idx) m_tblRow -= 1;
            }
            tableTabs[tab].rows.removeAt(idx);
            if (tab == tableTab && m_tblRow >= tableTabs[tab].rows.size()) TableEndEdit();
            update();
            return;
        }
    }
    if (h.kind == 6) {
        if (h.action >= 2000) {
            TableEndEdit();
            tableTab = h.action - 2000;
            m_scroll = 0;
            update();
            return;
        }
        guideTab = h.action - 1000;
        m_scroll = 0;
        LoadGuide();
        update();
        return;
    }
    OnAction(h.action);
}

void XjsSettingsWindow::mousePressEvent(QMouseEvent* ev) {
    /* 命令类松开触发（参照设置窗口径）：按下只记待定，松开仍命中同一目标才执行；
       字段点定位/滚动条拖拽/遮罩关闭保持按下语义。 */
    const QPointF pt = ev->position() / m_zoom;
    if (m_rbOpen) { RebuildClick(pt); return; }
    if (m_confirm.Active()) { AskClick(pt); return; }
    if (m_ruleOpen) {
        if (ev->button() == Qt::LeftButton) RuleClick(pt);
        return;
    }
    if (ev->button() == Qt::RightButton) { ClearPressPending(); TagContextAt(pt); return; }
    if (ev->button() != Qt::LeftButton) return;
    ClearPressPending();
    m_choicePressAction = -1;
    /* 右缘内容滚动条：thumb 可拖；轨道空白吞掉，不翻页（参照细条口径） */
    if (pt.x() >= WLog() - 10) {
        qreal ty = 0, th = 0, maxS = 0;
        if (SettingsScrollBarGeom(HLog(), m_contentH, m_scroll, &ty, &th, &maxS)) {
            if (pt.y() >= ty - 2 && pt.y() <= ty + th + 2) {
                m_sbDrag = true;
                m_sbDragY = pt.y();
                m_sbDragScroll = m_scroll;
                update();
            }
            return;
        }
    }
    if (pt.x() < SideWidth()) {
        const qreal sideW = SideWidth();
        /* 分类栏右缘细滚动条：thumb 上按下即拖，条带区域吞掉不落分类（参照 ±2px 容差） */
        if (pt.x() >= sideW - 10 && pt.x() < sideW) {
            qreal ty = 0, th = 0, maxS = 0;
            if (SideScrollBarGeom(&ty, &th, &maxS)) {
                if (pt.y() >= ty - 2 && pt.y() <= ty + th + 2) {
                    m_sideSbDrag = true;
                    m_sideSbDragY = pt.y();
                    m_sideSbDragScroll = m_sideScroll;
                    update();
                }
                return;
            }
        }
        ComputeSide();
        for (int i = 0; i < m_sideRects.size(); ++i) {
            if (!m_sideRects[i].contains(pt)) continue;
            m_pressKind = 1;
            m_pressSide = i;
            m_pressSideCat = m_sideCats[i];
            m_pressSideLevel = m_sideLevels[i];
            return;
        }
        return;
    }
    for (const Hit& h : m_hits) {
        if (!h.rect.contains(pt)) continue;
        if (h.disabled) return;
        if (h.action != 0 && (h.kind == 0 || h.kind == 1 || h.kind == 2 || h.kind == 4)) {
            m_pageFocus = h.action; update();   /* 鼠标落点同步键盘焦点（仅 Tab 环内的可操作项） */
        }
        if (h.kind == 7) {   /* 表格单元格：进入就地编辑（先切到该张表）——字段点定位保持按下语义 */
            TableBeginEdit(h.tblTab, h.tblRow, h.tblCol, pt.x(), h.textLeft, h.textRight);
            return;
        }
        if (h.kind == 1 && h.action != 34) {   /* 多档值 = 下拉菜单；按下只记账，松开才展开（菜单不再接住同一次松开就关） */
            m_choicePressAction = h.action;
            m_choicePressRect = h.rect;
            return;
        }
        m_pressKind = 2;
        m_pressHit = h;
        m_pressMods = ev->modifiers();
        return;
    }
    TableEndEdit();
}

void XjsSettingsWindow::mouseMoveEvent(QMouseEvent* ev) {
    const QPointF pt = ev->position() / m_zoom;
    if (m_sideSbDrag) {
        qreal ty = 0, th = 0, maxS = 0;
        if (SideScrollBarGeom(&ty, &th, &maxS)) {
            const qreal span = HLog() - 8 - th;
            if (span > 0)
                ApplySideScroll(m_sideSbDragScroll + (pt.y() - m_sideSbDragY) / span * maxS);
        } else {
            m_sideSbDrag = false;
        }
        return;
    }
    if (m_sbDrag) {
        qreal ty = 0, th = 0, maxS = 0;
        if (SettingsScrollBarGeom(HLog(), m_contentH, m_scroll, &ty, &th, &maxS)) {
            const qreal span = HLog() - 8 - th;
            if (span > 0) {
                qreal oldScroll = m_scroll;
                m_scroll = qBound<qreal>(0, m_sbDragScroll + (pt.y() - m_sbDragY) / span * maxS, maxS);
                if (m_scroll != oldScroll) m_hlCardIdx = -1;
            }
            update();
        }
        return;
    }
    if (m_confirm.Active()) {
        bool changed = false;
        m_confirm.HoverAt(pt, &changed);
        if (changed) update();
        return;
    }
    if (m_rbOpen) {
        const RebuildLay l = RebuildLayout();
        int hv = -1;
        if (l.ok.contains(pt)) hv = 21;
        else if (l.cancel.contains(pt)) hv = 20;
        else {
            for (int i = 0; i < 7; ++i)
                if (l.fieldBox[i].adjusted(-6, -6, 100, 6).contains(pt)) { hv = i; break; }
            if (hv < 0)
                for (int i = 0; i < m_rbDrives.size(); ++i)
                    if (l.driveBox[i].adjusted(-6, -6, 180, 6).contains(pt)) { hv = 10 + i; break; }
        }
        setCursor(hv >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        if (hv != m_rbHover) { m_rbHover = hv; update(); }
        return;
    }
    if (m_ruleOpen) {
        const int hv = m_ruleOkRc.contains(pt) ? 1
                     : (m_ruleCancelRc.contains(pt) ? 2
                     : ((m_ruleKind == 6 && m_ruleCapRc.contains(pt)) ? 5
                     : (m_rulePatRc.contains(pt) || m_ruleNoteRc.contains(pt) ? 3 : 0)));
        setCursor(hv == 3 ? Qt::IBeamCursor : (hv ? Qt::PointingHandCursor : Qt::ArrowCursor));
        if (hv != m_ruleHover) { m_ruleHover = hv; update(); }
        return;
    }
    m_mousePos = pt;
    int hs = -1;
    if (pt.x() < SideWidth()) {
        for (int i = 0; i < m_sideRects.size(); ++i)
            if (m_sideRects[i].contains(pt)) { hs = i; break; }
    }
    int hh = -1;
    const Hit* tagHit = nullptr;
    for (int i = 0; i < m_hits.size(); ++i)
        if (m_hits[i].rect.contains(pt)) {
            hh = i;
            if (m_hits[i].kind == 9) tagHit = &m_hits[i];
            break;
        }
    const int htk = tagHit ? tagHit->tagKind : -1, hti = tagHit ? tagHit->tagIdx : -1;
    bool changed = (hs != m_hoverSide || hh != m_hoverHit);
    if (htk != m_hoverTagKind || hti != m_hoverTagIdx) {
        m_hoverTagKind = htk;
        m_hoverTagIdx = hti;
        if (m_tipTimer) { killTimer(m_tipTimer); m_tipTimer = 0; }
        m_tipOn = false;
        if (htk >= 0) m_tipTimer = startTimer(450, Qt::PreciseTimer);
        changed = true;
    }
    m_hoverTagDel = tagHit && tagHit->tagDel;
    /* 指针离开被武装的那颗 × = 改主意（两击不跨条目、不跨位置） */
    if (m_armKind >= 0 && (!tagHit || !tagHit->tagDel || tagHit->tagKind != m_armKind || tagHit->tagIdx != m_armIdx)) {
        m_armKind = m_armIdx = -1;
        changed = true;
    }
    if (changed) {
        m_hoverSide = hs;
        m_hoverHit = hh;
        setCursor(hh >= 0 ? (m_hits[hh].kind == 7 ? Qt::IBeamCursor : Qt::PointingHandCursor) : Qt::ArrowCursor);
        update();
    }
}

void XjsSettingsWindow::mouseReleaseEvent(QMouseEvent* ev) {
    if (ev->button() != Qt::LeftButton) { QWidget::mouseReleaseEvent(ev); return; }
    const QPointF pt = ev->position() / m_zoom;
    if (m_choicePressAction >= 0) {
        const int act = m_choicePressAction;
        const QRectF rc = m_choicePressRect;
        m_choicePressAction = -1;
        if (!m_rbOpen && !m_confirm.Active() && !m_ruleOpen && rc.contains(pt)) {
            for (const Hit& h : m_hits) {
                if (h.kind == 1 && h.action == act) { OpenChoiceMenu(h); ev->accept(); return; }
            }
        }
        QWidget::mouseReleaseEvent(ev);
        return;
    }
    if (m_sideSbDrag || m_sbDrag) {
        m_sideSbDrag = false;
        m_sbDrag = false;
        update();
        ev->accept();
        return;
    }
    if (m_pressKind == 1) {
        const int idx = m_pressSide;
        const int cat = m_pressSideCat;
        const int level = m_pressSideLevel;
        ClearPressPending();
        if (m_rbOpen || m_confirm.Active() || m_ruleOpen) return;
        if (idx < 0 || pt.x() >= SideWidth()) return;
        ComputeSide();
        if (idx >= m_sideRects.size() || !m_sideRects[idx].contains(pt) ||
            m_sideCats[idx] != cat || m_sideLevels[idx] != level)
            return;
        if (level == -1) {
            s_sideTreeOpen = !s_sideTreeOpen;
        } else {
            m_cat = cat;
            m_scroll = 0;
            m_hlCardIdx = -1;
            TableEndEdit();
            TagTransientReset();
            BuildPage();
        }
        update();
        ev->accept();
        return;
    }
    if (m_pressKind == 2) {
        const Hit press = m_pressHit;
        const Qt::KeyboardModifiers mods = m_pressMods;
        ClearPressPending();
        if (m_rbOpen || m_confirm.Active() || m_ruleOpen) return;
        for (const Hit& h : m_hits) {
            if (!h.rect.contains(pt) || h.disabled) continue;
            const bool same = h.kind == press.kind && h.action == press.action &&
                              h.card == press.card && h.row == press.row &&
                              h.tblTab == press.tblTab && h.tblRow == press.tblRow &&
                              h.tblCol == press.tblCol && h.tagKind == press.tagKind &&
                              h.tagIdx == press.tagIdx && h.tagDel == press.tagDel &&
                              h.perfArea == press.perfArea && h.perfNode == press.perfNode;
            if (!same) return;   /* 松开落在另一目标 = 取消这一击 */
            ActivateHit(h, mods);
            ev->accept();
            return;
        }
        return;
    }
    QWidget::mouseReleaseEvent(ev);
}

void XjsSettingsWindow::leaveEvent(QEvent*) {
    m_mousePos = QPointF(-1, -1);
    m_hoverSide = -1;
    m_hoverHit = -1;
    m_hoverTagKind = m_hoverTagIdx = -1;
    m_hoverTagDel = false;
    m_armKind = m_armIdx = -1;
    if (m_tipTimer) { killTimer(m_tipTimer); m_tipTimer = 0; }
    m_tipOn = false;
    update();
}

void XjsSettingsWindow::hideEvent(QHideEvent* ev) {
    ClearPressPending();
    /* 设置窗隐藏/关闭时，先关掉自己打开的下拉；否则弹层会挂在隐藏窗上，
       再次打开同一页（尤其长选项列表）时 BuildPage 重建卡片会踩到悬垂弹层。 */
    if (XjsMenu* menu = XjsMenu::Active(); menu && menu->Owner() == this)
        menu->close();
    QWidget::hideEvent(ev);
}

void XjsSettingsWindow::wheelEvent(QWheelEvent* ev) {
    m_tipOn = false;
    if (m_tipTimer) { killTimer(m_tipTimer); m_tipTimer = 0; }
    /* 每格滚 90px（约两行，与现有版 3 个侧栏行高的步进同量级）；触控板优先吃像素增量 */
    const qreal dy = ev->pixelDelta().y() != 0
        ? ev->pixelDelta().y()
        : ev->angleDelta().y() / 120.0 * 90.0;
    /* 指针在左侧分类栏上 = 滚分类栏（参照 WM_MOUSEWHEEL：36*3=108px/格） */
    if (ev->position().x() / m_zoom < SideWidth()) {
        const qreal sideDy = ev->pixelDelta().y() != 0
            ? ev->pixelDelta().y()
            : ev->angleDelta().y() / 120.0 * kSideItemH * 3.0;
        ApplySideScroll(m_sideScroll - sideDy);
        ev->accept();
        return;
    }
    qreal oldScroll = m_scroll;
    m_scroll = qBound<qreal>(0, m_scroll - dy,
                             qMax<qreal>(0, m_contentH - HLog()));
    if (m_scroll != oldScroll) m_hlCardIdx = -1;
    update();
    ev->accept();
}

void XjsSettingsWindow::keyPressEvent(QKeyEvent* ev) {
    if (m_rbOpen) {
        RebuildKey(ev);
        ev->accept();
        return;
    }
    if (m_confirm.Active()) {
        const int key = ev->key();
        if (key == Qt::Key_Escape) {
            AskCancel();
        } else if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
            if (m_confirm.Focus() == 1) AskCancel();
            else AskAccept();
        } else if (key == Qt::Key_Left || key == Qt::Key_Up) {
            m_confirm.SetFocus(0);
            update();
        } else if (key == Qt::Key_Right || key == Qt::Key_Down) {
            m_confirm.SetFocus(1);
            update();
        } else if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
            m_confirm.SetFocus((key == Qt::Key_Backtab ||
                                (ev->modifiers() & Qt::ShiftModifier)) ? 0 : 1);
            update();
        }
        ev->accept();
        return;
    }
    if (m_ruleOpen) { RuleKey(ev); ev->accept(); return; }
    if (m_tblRow >= 0 && TableKey(ev)) {
        ev->accept();
        return;
    }
    if (captureHotkey) {
        if (ev->key() == Qt::Key_Escape) {
            captureHotkey = false;
            hotkeyWarn = false;
            BuildPage();
            update();
            return;
        }
        if (ev->key() == Qt::Key_Control || ev->key() == Qt::Key_Alt ||
            ev->key() == Qt::Key_Shift || ev->key() == Qt::Key_Meta) {
            ev->accept();
            return;
        }
        int vk = VkOfQtKey(ev->key());
        int mod = 0;
        const Qt::KeyboardModifiers m = ev->modifiers();
        if (m & Qt::ControlModifier) mod |= 0x0002;
        if (m & Qt::AltModifier) mod |= 0x0001;
        if (m & Qt::ShiftModifier) mod |= 0x0004;
        if (m & Qt::MetaModifier) mod |= 0x0008;
        if (ev->key() == Qt::Key_Delete && mod == 0) {
            vk = 0;   /* Delete = 清除 */
        } else if (!vk || !mod) {
            ev->accept();
            return;   /* 裸键不注册（会把该键从全系统拦下来） */
        }
        captureHotkey = false;
        if (m_host && m_host->ApplyHotkey(mod, vk)) {
            hotkeyMod = mod;
            hotkeyVk = vk;
            hotkey = HotkeyText(mod, vk);
            hotkeyWarn = false;
        } else {
            hotkeyWarn = true;
        }
        SaveState();
        ApplyState();   /* 录制成功后把新键写回所属档案（窗口管理页/重启都读这份） */
        BuildPage();
        update();
        return;
    }
    /* 普通浏览态的内容区键盘翻页（S22）：PageUp/PageDown 走一屏（留 40px 重叠，不把
       上一行切在最上沿），Home/End 到顶/底。表格编辑/规则子窗/询问卡/重建卡/抓键态
       都已在上面各自吃掉按键，这里只到“没别的输入焦点”的浏览态。 */
    if (m_tblRow < 0) {
        const int nav = ev->key();
        /* 浏览态 Tab 环：只在“当前帧可见且可操作”的行控件（开关/胶囊/按钮/链接）间轮转。
           表格单元格/名单药丸/图标格有各自的键语义，不混进这条环。 */
        if (nav == Qt::Key_Tab || nav == Qt::Key_Backtab) {
            QVector<int> acts;
            for (const Hit& h : m_hits) {
                if (h.disabled || h.action == 0) continue;
                if (h.kind != 0 && h.kind != 1 && h.kind != 2 && h.kind != 4) continue;
                if (!h.rect.isValid() || h.rect.isEmpty()) continue;
                if (!acts.contains(h.action)) acts.push_back(h.action);
            }
            if (!acts.isEmpty()) {
                const int dir = (nav == Qt::Key_Backtab ||
                                 (ev->modifiers() & Qt::ShiftModifier)) ? -1 : 1;
                int at = acts.indexOf(m_pageFocus);
                at = (at < 0) ? (dir > 0 ? 0 : acts.size() - 1)
                              : (at + dir + acts.size()) % acts.size();
                m_pageFocus = acts[at];
                for (const Hit& h : m_hits) {
                    if (h.action != m_pageFocus || h.rect.isEmpty()) continue;
                    const qreal margin = 10;
                    if (h.rect.top() < margin) m_scroll -= (margin - h.rect.top());
                    else if (h.rect.bottom() > HLog() - margin)
                        m_scroll += (h.rect.bottom() - (HLog() - margin));
                    m_scroll = qBound<qreal>(0, m_scroll, qMax<qreal>(0, m_contentH - HLog()));
                    break;
                }
                m_hlCardIdx = -1;
                update();
                ev->accept();
                return;
            }
        }
        /* 键盘焦点落到控件后，Enter/Space 与鼠标点该控件同义（下拉走松开才展开的入口）。 */
        if ((nav == Qt::Key_Return || nav == Qt::Key_Enter || nav == Qt::Key_Space)
            && m_pageFocus != 0) {
            for (const Hit& h : m_hits) {
                if (h.action != m_pageFocus || h.disabled || h.rect.isEmpty()) continue;
                const int keepFocus = m_pageFocus;
                if (h.kind == 1) OpenChoiceMenu(h);
                else if (h.kind == 0 || h.kind == 2 || h.kind == 4) OnAction(h.action);
                /* OnAction 多数会重建页面并把 m_pageFocus 清 0；键盘触发后把焦点留在原项，
                   否则同一个开关连按第二次 Space/Enter 不会再生效。 */
                if (keepFocus != 0 && m_pageFocus == 0) m_pageFocus = keepFocus;
                update();
                ev->accept();
                return;
            }
        }
        if (nav == Qt::Key_PageDown || nav == Qt::Key_PageUp
            || nav == Qt::Key_Home || nav == Qt::Key_End) {
            const qreal maxScroll = qMax<qreal>(0, m_contentH - HLog());
            qreal next = m_scroll;
            if (nav == Qt::Key_PageDown) next += qMax<qreal>(40, HLog() - 40);
            else if (nav == Qt::Key_PageUp) next -= qMax<qreal>(40, HLog() - 40);
            else if (nav == Qt::Key_Home) next = 0;
            else next = maxScroll;
            next = qBound<qreal>(0, next, maxScroll);
            if (next != m_scroll) {
                m_scroll = next;
                m_hlCardIdx = -1;   /* 滚动后悬停卡不再可信，交给下一次移动重算 */
                update();
            }
            ev->accept();
            return;
        }
    }
    if (ev->key() == Qt::Key_Escape) { close(); return; }
    QWidget::keyPressEvent(ev);
}

/* ---------------- 绘制 ---------------- */

/* ==================== 内容搜索限制：白/黑名单 ==================== */
void XjsSettingsWindow::LoadReadLimits() {
    const QJsonDocument doc = QJsonDocument::fromJson(Eng().ReadLimitJson().toUtf8());
    if (!doc.isObject() || doc.object().isEmpty()) return;   /* 拉回失败不动本地镜像 */
    const QJsonObject root = doc.object();
    whiteRules.clear(); blackRules.clear();
    readLimitMB = root.value(QStringLiteral("读取大小限制")).toInt(readLimitMB);
    auto readList = [&](const QString& key, QVector<ReadRule>& out) {
        for (const QJsonValue& v : root.value(key).toArray()) {
            const QJsonObject o = v.toObject();
            ReadRule r;
            r.pattern = o.value(QStringLiteral("通配符")).toString();
            if (r.pattern.isEmpty()) continue;
            r.note = o.value(QStringLiteral("说明")).toString();
            r.sizeMB = o.value(QStringLiteral("限制大小")).toInt(0);
            out.push_back(r);
        }
    };
    readList(QStringLiteral("白名单"), whiteRules);
    readList(QStringLiteral("黑名单"), blackRules);
    m_readLoadedCat = 9;
}

qreal XjsSettingsWindow::RuleRowHeight(int kind, qreal rowW) const {
    const auto& list = (kind == 7) ? blackRules : whiteRules;
    if (list.isEmpty()) return 46;
    const QFontMetricsF fm(App::Get().UiFont(12, QFont::Normal));
    qreal x = 0, lineY = 0;
    for (const ReadRule& r : list) {
        const qreal w = qMax<qreal>(fm.horizontalAdvance(r.pattern) + 24 + kTagXZone, 44);
        if (x > 0 && x + w > rowW) { x = 0; lineY += kTagPH + kTagGap; }
        x += w + kTagGap;
    }
    return lineY + kTagPH + 20;
}

qreal XjsSettingsWindow::RowCtrlSpan(const Row& r) const {
    if (r.kind == 3) return 0;
    const QFontMetricsF fm(App::Get().UiFont(12, QFont::Normal));
    qreal span = (r.kind == 0) ? kSwitchW : 0;
    if (r.kind == 0 && !r.switchLabel.isEmpty())
        span += fm.horizontalAdvance(r.switchLabel) + 8;
    if (r.kind == 1) span = qMax<qreal>(fm.horizontalAdvance(r.value) + 24, 56);
    else if (r.kind == 2 || r.kind == 4) {
        span = fm.horizontalAdvance(r.value.isEmpty() ? QStringLiteral("添加") : r.value) + 36;
    }
    if (!r.action2Text.isEmpty())
        span += fm.horizontalAdvance(r.action2Text) + 36 + 10 +
                (r.action2Menu ? 14 : 0);
    if (!r.action3Text.isEmpty())
        span += fm.horizontalAdvance(r.action3Text) + 36 + 10;
    return span;
}

/* 出现位置预览网格（参照 SC_WIN 的 GRID_APPEAR 三行：特殊档 / 主屏五落点 / 鼠标所在屏幕五落点）。
   卡 104×64、名字带 24、间距 18、五列定距 —— 数值取自参照 XjsSetGridGeom(GRID_APPEAR)。 */
constexpr qreal  kAppearCardH = 64, kAppearLabelH = 24, kAppearGap = 18, kAppearCwMax = 104;

QString AppearSpotName(int spot) {
    static const char* const kKeys[5] = {"位置.居中", "位置.左上角", "位置.右上角",
                                         "位置.左下角", "位置.右下角"};
    return Tr(QString::fromUtf8(kKeys[spot < 0 || spot > 4 ? 0 : spot]));
}

QString AppearHint(int val) {
    if (val == 0) return Tr(QStringLiteral("位置.提示.之前的位置"));
    if (val == 1) return Tr(QStringLiteral("位置.提示.跟随鼠标"));
    if (val < 2 || val >= 12) return QString();
    const int idx = val - 2;
    const QString scr = Tr(idx / 5 == 0 ? QStringLiteral("位置.主屏")
                                        : QStringLiteral("位置.鼠标所在屏幕"));
    return Fmt(Tr(QStringLiteral("位置.提示.落点")), {scr, AppearSpotName(idx % 5)});
}

struct AppearGridLay {
    qreal descH = 0, bandH = 0, cellTop = 0, cw = 0, cellH = 0, rowH = 0;
    QVector<QRectF> cells;
};

AppearGridLay AppearLayout(int arg, const QString& desc, qreal width) {
    AppearGridLay lay;
    if (!desc.isEmpty()) {
        const QFontMetricsF fm(App::Get().UiFont(11, QFont::Normal));
        for (int v = 0; v < 12; ++v)
            lay.descH = qMax<qreal>(lay.descH,
                                    fm.boundingRect(QRectF(0, 0, qMax<qreal>(80, width), 1000),
                                                    Qt::TextWordWrap, desc + QStringLiteral("  ·  ") +
                                                                          AppearHint(v)).height());
    }
    const qreal titleH = 20;
    lay.bandH = titleH + (lay.descH > 0 ? 2 + lay.descH + 6 : 0);
    lay.cellTop = lay.bandH + 2;
    const int n = (arg < 0) ? 2 : 5;
    lay.cw = qMin<qreal>(kAppearCwMax, qMax<qreal>(48, (width - kAppearGap * (n - 1)) / n));
    lay.cellH = kAppearCardH + kAppearLabelH;
    for (int i = 0; i < n; ++i)
        lay.cells.push_back(QRectF(i * (lay.cw + kAppearGap), lay.cellTop, lay.cw, lay.cellH));
    lay.rowH = lay.cellTop + lay.cellH + 6;
    return lay;
}

/* 皮肤预览网格（参照 SC_APPEAR 的 GRID_SKIN：每套皮肤一张迷你窗样卡，卡内配色取自该套皮肤）。
   卡 minW 225、cardH 150、名字带 26、间距 18、自适应列数后均分撑满整行靠左（不夹宽）——
   数值取自参照 XjsSetGridGeom(GRID_SKIN) 与 XjsSetGridMeasure；行首带为空（卡标题自带
   「主题皮肤」，皮肤不配提示），格起点 = bandH(0) + 2。排版/命中/绘制三处同读一份 cells。 */
constexpr qreal kSkinCardMinW = 225, kSkinCardH = 150, kSkinLabelH = 26, kSkinGap = 18;

struct SkinGridLay {
    qreal cellTop = 0, cw = 0, cellH = 0, rowH = 0;
    QVector<QRectF> cells;
};

SkinGridLay SkinGridLayout(int count, qreal width) {
    SkinGridLay lay;
    lay.cellTop = 2;
    int cols = int((width + kSkinGap) / (kSkinCardMinW + kSkinGap));
    if (cols < 1) cols = 1;
    lay.cw = (width - kSkinGap * (cols - 1)) / cols;
    lay.cellH = kSkinCardH + kSkinLabelH;
    for (int i = 0; i < count; ++i) {
        const int col = i % cols, row = i / cols;
        lay.cells.push_back(QRectF(col * (lay.cw + kSkinGap),
                                   lay.cellTop + row * (lay.cellH + kSkinGap),
                                   lay.cw, lay.cellH));
    }
    const int rows = (count + cols - 1) / cols;
    lay.rowH = (rows <= 0) ? lay.cellTop + 8
                           : lay.cellTop + rows * (lay.cellH + kSkinGap) - kSkinGap + 6;
    return lay;
}

/* 驱动器容量条三档预览网格（参照 XjsSetGridGeom(GRID_DRIVE)：196×92 卡、26 名字带、18 间距）。
   三格样张只有底部条宽度不同（禁用 = 没有条），所以用卡而不是下拉；排版/命中/绘制同读 cells。 */
constexpr qreal kDriveCardMinW = 196, kDriveCardH = 92, kDriveLabelH = 26, kDriveGap = 18;

struct DriveGridLay {
    qreal descH = 0, bandH = 0, cellTop = 0, cw = 0, cellH = 0, rowH = 0;
    QVector<QRectF> cells;
};

QString DriveGridHint(int v) {
    if (v == 0) return Tr(QStringLiteral("设置.列表.驱动器容量条.提示.禁用"));
    if (v == 2) return Tr(QStringLiteral("设置.列表.驱动器容量条.提示.铺满"));
    return Tr(QStringLiteral("设置.列表.驱动器容量条.提示.跟随名称列"));
}

DriveGridLay DriveGridLayout(const QString& desc, qreal width) {
    DriveGridLay lay;
    const QFontMetricsF fm(App::Get().UiFont(11, QFont::Normal));
    if (!desc.isEmpty()) {
        for (int v = 0; v < 3; ++v)
            lay.descH = qMax<qreal>(lay.descH,
                                    fm.boundingRect(QRectF(0, 0, qMax<qreal>(80, width), 1000),
                                                    Qt::TextWordWrap, desc + QStringLiteral("  ·  ") +
                                                                          DriveGridHint(v)).height());
    }
    const qreal titleH = 20;
    lay.bandH = titleH + (lay.descH > 0 ? 2 + lay.descH + 6 : 0);
    lay.cellTop = lay.bandH + 2;
    int cols = int((width + kDriveGap) / (kDriveCardMinW + kDriveGap));
    if (cols < 1) cols = 1;
    lay.cw = (width - kDriveGap * (cols - 1)) / cols;
    lay.cellH = kDriveCardH + kDriveLabelH;
    for (int i = 0; i < 3; ++i) {
        const int col = i % cols, row = i / cols;
        lay.cells.push_back(QRectF(col * (lay.cw + kDriveGap),
                                   lay.cellTop + row * (lay.cellH + kDriveGap),
                                   lay.cw, lay.cellH));
    }
    const int rows = (3 + cols - 1) / cols;
    lay.rowH = lay.cellTop + rows * (lay.cellH + kDriveGap) - kDriveGap + 6;
    return lay;
}

/* 通用预览网格（参照 XjsSetGridGeom 的 GRID_TIME / GRID_VIEW）：
   同一套 196/100、150/128 与 26px 名字带、18px 间距；时间档三格，视图档五格。 */
struct PreviewGridLay {
    qreal descH = 0, bandH = 0, cellTop = 0, cw = 0, cellH = 0, rowH = 0;
    QVector<QRectF> cells;
};

static QString TimeGridHint(int v) {
    if (v == 1) return Tr(QStringLiteral("设置.列表.时间显示方式.提示.日期"));
    if (v == 2) return Tr(QStringLiteral("设置.列表.时间显示方式.提示.日期时间"));
    return Tr(QStringLiteral("设置.列表.时间显示方式.提示.徽章"));
}

static PreviewGridLay PreviewGridLayout(qreal minW, qreal cardH, qreal labelH, int count,
                                        const QString& desc, qreal width) {
    PreviewGridLay lay;
    const QFontMetricsF fm(App::Get().UiFont(11, QFont::Normal));
    if (!desc.isEmpty()) {
        const int hints = (count == 3) ? 3 : 0;   /* 当前只有时间档带逐格提示；视图档无说明 */
        for (int v = 0; v < qMax(1, hints); ++v) {
            const QString sample = hints > 0 ? desc + QStringLiteral("  ·  ") + TimeGridHint(v) : desc;
            lay.descH = qMax<qreal>(lay.descH,
                                    fm.boundingRect(QRectF(0, 0, qMax<qreal>(80, width), 1000),
                                                    Qt::TextWordWrap, sample).height());
        }
    }
    const qreal titleH = 20;
    lay.bandH = titleH + (lay.descH > 0 ? 2 + lay.descH + 6 : 0);
    lay.cellTop = lay.bandH + 2;
    const qreal gap = 18;
    int cols = int((width + gap) / (minW + gap));
    if (cols < 1) cols = 1;
    if (cols > count) cols = count;
    lay.cw = (width - gap * (cols - 1)) / cols;
    lay.cellH = cardH + labelH;
    for (int i = 0; i < count; ++i) {
        const int col = i % cols, row = i / cols;
        lay.cells.push_back(QRectF(col * (lay.cw + gap),
                                   lay.cellTop + row * (lay.cellH + gap),
                                   lay.cw, lay.cellH));
    }
    const int rows = (count + cols - 1) / cols;
    lay.rowH = lay.cellTop + rows * (lay.cellH + gap) - gap + 6;
    return lay;
}

static PreviewGridLay TimeGridLayout(const QString& desc, qreal width) {
    return PreviewGridLayout(196, 100, 26, 3, desc, width);
}

static PreviewGridLay ViewGridLayout(qreal width) {
    return PreviewGridLayout(150, 128, 26, 5, QString(), width);
}

/* 筛选框位置三档网格：不显示 / 标题栏 / 下方整条分类栏（卡内画迷你窗样式，不另开下拉）。 */
static PreviewGridLay FilterModeGridLayout(const QString& desc, qreal width) {
    PreviewGridLay lay;
    const QFontMetricsF fm(App::Get().UiFont(11, QFont::Normal));
    if (!desc.isEmpty())
        lay.descH = fm.boundingRect(QRectF(0, 0, qMax<qreal>(80, width), 1000),
                                    Qt::TextWordWrap, desc).height();
    const qreal titleH = 20;
    lay.bandH = titleH + (lay.descH > 0 ? 2 + lay.descH + 6 : 0);
    lay.cellTop = lay.bandH + 2;
    const qreal gap = 18, minW = 196;
    int cols = int((width + gap) / (minW + gap));
    if (cols < 1) cols = 1;
    if (cols > 3) cols = 3;
    lay.cw = (width - gap * (cols - 1)) / cols;
    lay.cellH = 100 + 26;
    for (int i = 0; i < 3; ++i) {
        const int col = i % cols, row = i / cols;
        lay.cells.push_back(QRectF(col * (lay.cw + gap), lay.cellTop + row * (lay.cellH + gap),
                                   lay.cw, lay.cellH));
    }
    const int rows = (3 + cols - 1) / cols;
    lay.rowH = lay.cellTop + rows * (lay.cellH + gap) - gap + 6;
    return lay;
}

static QString FilterModeLabel(int i) {
    if (i == 0) return Tr(QStringLiteral("设置.窗口.筛选框位置.不显示"));
    if (i == 2) return Tr(QStringLiteral("设置.窗口.筛选框位置.下方"));
    return Tr(QStringLiteral("设置.窗口.筛选框位置.标题栏"));
}

static QString ViewGridLabel(int i) {
    static const char* const keys[5] = {
        "通用词.严密模式", "通用词.紧凑视图", "通用词.详情视图",
        "通用词.中等图标", "通用词.大图标"
    };
    return Tr(QString::fromUtf8((i >= 0 && i < 5) ? keys[i] : keys[1]));
}

/* 预览网格卡框 = 选中淡光外圈 + 正常/强调描边（参照 GRID_TIME/GRID_VIEW 的卡框口径） */
static QRectF PreviewCardFrame(QPainter& p, const Skin& s, const QRectF& cell, qreal cardH,
                               bool sel, bool hot) {
    const QRectF ck(cell.left(), cell.top(), cell.width(), cardH);
    if (sel) {
        p.setPen(Qt::NoPen);
        p.setBrush(s.accentSoft);
        p.drawRoundedRect(ck.adjusted(-4, -4, 4, 4), 14, 14);
    }
    p.setPen(QPen(sel ? s.accent : (hot ? s.borderStrong : s.border), sel ? 2 : 1));
    p.setBrush(s.bg2);
    p.drawRoundedRect(ck, 12, 12);
    return ck;
}

/* 卡下单选钮 + 档位名（时间/视图两套网格同口径；坐标与 DriveGrid 的标签带一致） */
static void PreviewCardLabel(QPainter& p, const Skin& s, const QFont& fName,
                             const QRectF& cell, const QRectF& ck, const QString& label,
                             qreal labelH, bool sel) {
    const QPointF rc(cell.left() + 9, ck.bottom() + labelH / 2);
    if (sel) {
        p.setPen(Qt::NoPen);
        p.setBrush(s.accent);
        p.drawEllipse(rc, 7, 7);
        p.setBrush(s.bg2);
        p.drawEllipse(rc, 2.8, 2.8);
    } else {
        p.setPen(QPen(s.borderStrong, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(rc, 6.25, 6.25);
    }
    DrawEllText(p, label, QRectF(cell.left() + 22, ck.bottom(), cell.width() - 22, labelH),
                fName, sel ? s.text : s.textDim);
}

/* 卡内顶部搜索胶囊（参照 XjsSetGridPill） */
static QRectF PreviewGridPill(QPainter& p, const Skin& s, const QRectF& ck) {
    const qreal pad = 10;
    const QRectF pill(ck.left() + pad, ck.top() + 10, ck.width() - pad * 2, 16);
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel2);
    p.drawRoundedRect(pill, 6, 6);
    p.setPen(Qt::NoPen);
    p.setBrush(s.accent);
    p.drawRoundedRect(QRectF(pill.left() + 7, pill.center().y() - 3, 5, 6), 3, 3);
    return pill;
}

/* 时间档样张文案：徽章档走相对时间，日期档走日期/日期时间 */
static QString GridTimeBadgeText(qlonglong ms) {
    if (ms <= 0) return QStringLiteral("-");
    const qlonglong now = QDateTime::currentMSecsSinceEpoch();
    const qlonglong diffSec = qMax<qlonglong>(0, (now - ms) / 1000);
    if (diffSec < 60) return Tr(QStringLiteral("时间.刚刚"));
    if (diffSec < 3600) return Fmt(Tr(QStringLiteral("时间.N分钟")), {QString::number(diffSec / 60)});
    if (diffSec < 86400) return Fmt(Tr(QStringLiteral("时间.N小时")), {QString::number(diffSec / 3600)});
    const qlonglong days = diffSec / 86400;
    if (days < 30) return Fmt(Tr(QStringLiteral("时间.N天")), {QString::number(days)});
    const qlonglong months = days / 30;
    if (months < 12) return Fmt(Tr(QStringLiteral("时间.N个月")), {QString::number(months)});
    return Fmt(Tr(QStringLiteral("时间.N年")), {QString::number(months / 12)});
}

static void DrawTimeCardContent(QPainter& p, const Skin& s, const QRectF& ck, int val) {
    const QRectF pill = PreviewGridPill(p, s, ck);
    const qreal pad = 10, L = ck.left() + pad, R = ck.right() - pad, W = R - L;
    const QFont tf = App::Get().UiFont(10.5, QFont::Normal);
    const QFontMetricsF fm(tf);
    const qlonglong now = QDateTime::currentMSecsSinceEpoch();
    const qlonglong MIN = 60000LL, DAY = 86400000LL;
    const qlonglong offs[3] = { val == 0 ? 2 * MIN : 3 * DAY,
                                val == 0 ? 3 * DAY : 40 * DAY,
                                val == 0 ? 150 * DAY : 400 * DAY };
    const qreal fade[3] = { 1.0, 0.55, 0.25 };
    const qreal nameW[3] = { 0.30, 0.24, 0.27 };
    const qreal rh = 15, gap = 4, ic = 8;
    qreal y = pill.bottom() + 8;
    for (int k = 0; k < 3; ++k, y += rh + gap) {
        const qreal cy = y + rh / 2;
        p.setPen(Qt::NoPen);
        p.setBrush(k ? s.textFaint : s.accent);
        p.drawRoundedRect(QRectF(L, cy - ic / 2, ic, ic), 1.5, 1.5);
        p.setBrush(k ? s.textDim : s.accent);
        p.drawRoundedRect(QRectF(L + ic + 5, cy - 2.5, W * nameW[k], 5), 2.5, 2.5);
        const qlonglong ms = now - offs[k];
        const QString txt = (val == 0) ? GridTimeBadgeText(ms)
                            : (val == 1) ? QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("yyyy-MM-dd"))
                                         : QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        const qreal tw = fm.horizontalAdvance(txt);
        p.setFont(tf);
        if (val == 0) {
            const qreal bw = qMin<qreal>(R - L, tw + 10), bx = R - bw;
            QColor bc = s.timeBadge;
            bc.setAlphaF(bc.alphaF() * fade[k]);
            p.setPen(Qt::NoPen);
            p.setBrush(bc);
            p.drawRoundedRect(QRectF(bx, cy - 7, bw, 14), 7, 7);
            p.setPen(s.textDim);
            p.drawText(QRectF(bx + 5, cy - 7, bw - 10, 14), Qt::AlignLeft | Qt::AlignVCenter,
                       fm.elidedText(txt, Qt::ElideRight, qMax<qreal>(0, bw - 10)));
        } else {
            p.setPen(k ? s.textDim : s.text);
            p.drawText(QRectF(R - tw, cy - rh / 2, tw, rh), Qt::AlignRight | Qt::AlignVCenter, txt);
        }
    }
}

/* 视图档样张：五档行高/图标密度不同，卡内按参照 GRID_VIEW 的几何画（不画文字） */
static void DrawViewCardContent(QPainter& p, const Skin& s, const QRectF& ck, int val) {
    const QRectF pill = PreviewGridPill(p, s, ck);
    const qreal pad = 10, L = ck.left() + pad, R = ck.right() - pad, W = R - L;
    qreal y = pill.bottom() + 8;
    const qreal bot = ck.bottom() - pad;
    const qreal nameW[5] = { 0.55, 0.42, 0.50, 0.36, 0.46 };
    auto icon = [&](qreal x, qreal cy, qreal sz, const QColor& col) {
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawRoundedRect(QRectF(x, cy - sz / 2, sz, sz), sz * 0.18, sz * 0.18);
    };
    auto bar = [&](qreal x, qreal cy, qreal w, qreal h, const QColor& col) {
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawRoundedRect(QRectF(x, cy - h / 2, w, h), 2.5, 2.5);
    };
    if (val == 0 || val == 1) {   /* 严密 / 紧凑：横条行，密度差一眼看得出 */
        const bool dense = (val == 0);
        const qreal rh = dense ? 9 : 13, gap = dense ? 3 : 6, ic = dense ? 6 : 9;
        const int n = dense ? 5 : 4;
        for (int k = 0; k < n && y + rh <= bot; ++k, y += rh + gap) {
            const qreal cy = y + rh / 2;
            icon(L, cy, ic, k ? s.textFaint : s.accent);
            bar(L + ic + 6, cy, W * nameW[k], rh * (dense ? 0.5 : 0.38),
                k ? s.textDim : s.accent);
        }
    } else if (val == 2) {        /* 详情：表头带 + 三行，右挂两列 */
        qreal hx = L;
        const qreal hw[3] = { 0.30, 0.16, 0.16 };
        for (int k = 0; k < 3; ++k) {
            bar(hx, y + 3, W * hw[k], 3, s.textFaint);
            hx += W * hw[k] + 8;
        }
        y += 9;
        p.setPen(QPen(s.border, 1));
        p.drawLine(QPointF(L, y), QPointF(R, y));
        y += 5;
        const qreal rh = 15, gap = 4, ic = 11;
        for (int k = 0; k < 3 && y + rh <= bot; ++k, y += rh + gap) {
            const qreal cy = y + rh / 2;
            icon(L, cy, ic, k ? s.textFaint : s.accent);
            bar(L + ic + 6, cy, W * 0.34, 5, k ? s.textDim : s.accent);
            bar(R - W * 0.16, cy, W * 0.15, 4, s.textFaint);
            bar(R - W * 0.31, cy, W * 0.11, 4, s.textFaint);
        }
    } else {                      /* 中等 / 大图标：格子数与格子大小同时变 */
        const bool big = (val == 4);
        const int cols = big ? 2 : 3;
        const qreal box = big ? 27 : 17, lab = big ? 5 : 4;
        const qreal pitch = W / cols;
        for (int k = 0; k < cols * 2; ++k) {
            const int c = k % cols, rw = k / cols;
            const qreal bx = L + c * pitch + (pitch - box) / 2;
            const qreal by = y + rw * (box + lab + 7);
            if (by + box + lab > bot) break;
            p.setPen(Qt::NoPen);
            p.setBrush(s.panel2);
            p.drawRoundedRect(QRectF(bx, by, box, box), 4, 4);
            p.setPen(QPen((rw == 0 && c == 0) ? s.accent : s.border, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(bx, by, box, box), 4, 4);
            bar(bx + (box - box * 0.62) / 2, by + box + 4, box * 0.62, lab, s.textDim);
        }
    }
}

/* ---------------- 性能统计明细树：解析 / 折叠 / 列宽 / 高度（绘制见 PaintPerfTreeRow） ---------------- */

void XjsSettingsWindow::ParsePerfTree(int area, const QString& json) {
    PerfTree tree;
    /* 引擎 XJS_PERF_FORMAT_JSON：{"节点":[{"名称","层数","父索引","调用次数","耗时","平均","自身","占父","吞吐"}],"附注":[...]}
       父索引 = 节点数组下标（根 -1）；结构/指标文本都由引擎给出，这里不再解析树前缀或正则拆行。 */
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isObject()) {
        m_perfTrees.insert(area, tree);
        return;
    }
    const QJsonObject root = doc.object();
    const QJsonArray nodes = root.value(QStringLiteral("节点")).toArray();
    tree.nodes.reserve(nodes.size());
    for (const QJsonValue& v : nodes) {
        const QJsonObject o = v.toObject();
        PerfNode n;
        n.name = o.value(QStringLiteral("名称")).toString();
        int parent = o.value(QStringLiteral("父索引")).toInt(-1);
        if (parent < 0 || parent >= static_cast<int>(tree.nodes.size())) parent = -1;
        n.parent = parent;
        n.depth = parent >= 0 ? tree.nodes[parent].depth + 1
                              : qMax(0, o.value(QStringLiteral("层数")).toInt());
        n.timeText = o.value(QStringLiteral("耗时")).toString();
        n.countText = QString::number(o.value(QStringLiteral("调用次数")).toInteger());
        n.avgText = o.value(QStringLiteral("平均")).toString();
        n.selfText = o.value(QStringLiteral("自身")).toString();
        n.pctText = o.value(QStringLiteral("占父")).toString();
        n.thrText = o.value(QStringLiteral("吞吐")).toString();
        n.key = (n.parent >= 0 ? tree.nodes[n.parent].key : QString::number(area))
              + QLatin1Char('/') + n.name;
        tree.nodes.push_back(n);
    }
    /* 同级最后一项 + 有无子节点：按父索引反推（折叠肘线/展开三角用）。 */
    QVector<int> lastChild(tree.nodes.size(), -1);
    for (int i = 0; i < static_cast<int>(tree.nodes.size()); ++i) {
        const int p = tree.nodes[i].parent;
        if (p >= 0) {
            tree.nodes[p].hasChildren = true;
            lastChild[p] = i;
        }
    }
    for (int i = 0; i < static_cast<int>(tree.nodes.size()); ++i) {
        const int p = tree.nodes[i].parent;
        tree.nodes[i].last = (p < 0) || (lastChild[p] == i);
    }
    /* 树后状态行（同步：已消费/同步完成/USN 诊断等）由引擎放 "附注" 数组，渲染仍在分隔线下方换行。 */
    const QJsonArray notes = root.value(QStringLiteral("附注")).toArray();
    for (const QJsonValue& v : notes) {
        const QString line = v.toString().trimmed();
        if (!line.isEmpty()) tree.extras.append(line);
    }
    m_perfTrees.insert(area, tree);
}

bool XjsSettingsWindow::PerfNodeVisible(int area, int idx) const {
    const auto it = m_perfTrees.constFind(area);
    if (it == m_perfTrees.constEnd() || idx < 0 || idx >= it->nodes.size()) return false;
    for (int p = it->nodes[idx].parent; p >= 0; p = it->nodes[p].parent)
        if (m_perfCollapsed.contains(it->nodes[p].key)) return false;
    return true;
}

void XjsSettingsWindow::TogglePerfNode(int area, int idx) {
    const auto it = m_perfTrees.constFind(area);
    if (it == m_perfTrees.constEnd() || idx < 0 || idx >= it->nodes.size()) return;
    const PerfNode& n = it->nodes[idx];
    if (!n.hasChildren) return;
    if (m_perfCollapsed.contains(n.key)) m_perfCollapsed.remove(n.key);
    else m_perfCollapsed.insert(n.key);
    m_hoverHit = -1;
    update();
}

XjsSettingsWindow::PerfCols XjsSettingsWindow::PerfTreeCols(const PerfTree& tree) const {
    PerfCols cols;
    const QFontMetricsF fm(App::Get().UiFont(10.5, QFont::Normal));
    for (int k = 0; k < kPerfTreeCols; ++k) {
        QString head = QString::fromUtf8(kPerfTreeColHeads[k]);
        if (k == 5) head += QStringLiteral("/秒");
        cols.w[k] = fm.horizontalAdvance(head);
    }
    for (const PerfNode& n : tree.nodes) {
        const QString vals[kPerfTreeCols] = {n.timeText, n.countText, n.avgText,
                                             n.selfText, n.pctText, n.thrText};
        for (int k = 0; k < kPerfTreeCols; ++k)
            cols.w[k] = qMax(cols.w[k], fm.horizontalAdvance(vals[k]));
    }
    cols.total = 0;
    for (int k = 0; k < kPerfTreeCols; ++k) {
        cols.w[k] += kPerfTreeColGap;
        cols.total += cols.w[k];
    }
    return cols;
}

qreal XjsSettingsWindow::PerfExtrasHeight(const PerfTree& tree, qreal innerW) const {
    if (tree.extras.isEmpty()) return 0;
    const QFontMetricsF fm(App::Get().UiFont(10.5, QFont::Normal));
    const qreal w = qMax<qreal>(60, innerW - 4);
    qreal h = 15;   /* 分隔线上间距 8 + 线 1 + 线后间距 6 */
    for (const QString& line : tree.extras) {
        const qreal lh = qMax<qreal>(16, fm.boundingRect(QRectF(0, 0, w, 100000),
                                                        Qt::TextWordWrap, line).height());
        h += lh + 3;
    }
    return h;
}

qreal XjsSettingsWindow::MeasurePerfTreeRow(const Row& r, qreal innerW) const {
    const bool hdrBtn = !r.action2Text.isEmpty();
    const qreal topOffset = hdrBtn ? 42 : 32;
    const auto it = m_perfTrees.constFind(r.perfTree);
    if (it == m_perfTrees.constEnd() || it->nodes.isEmpty()) return topOffset + 40 + 12;
    int visible = 0;
    for (int i = 0; i < it->nodes.size(); ++i)
        if (PerfNodeVisible(r.perfTree, i)) ++visible;
    return topOffset + (kPerfTreeHeadH + 4) + visible * kPerfTreeRowH
         + PerfExtrasHeight(*it, innerW) + 12;
}

qreal XjsSettingsWindow::RowHeightFor(const Row& r, qreal innerW) {
    if (r.kind == 6) return RuleRowHeight(r.tagKind, innerW);
    if (r.kind == 7) return AppearLayout(r.gridArg, r.desc, innerW).rowH;
    if (r.kind == 10) return SkinGridLayout(m_skinPals.size(), innerW).rowH;
    if (r.kind == 12) return DriveGridLayout(r.desc, innerW).rowH;
    if (r.kind == 14) return TimeGridLayout(r.desc, innerW).rowH;
    if (r.kind == 15) return ViewGridLayout(innerW).rowH;
    if (r.kind == 16) return FilterModeGridLayout(r.desc, innerW).rowH;
    if (r.kind == 11) {
        EnsureLicenseMarkdown(innerW);
        return qMax<qreal>(40, licenseMdH + 8);
    }
    if (r.perfTree != 0 && !r.desc.isEmpty()) return MeasurePerfTreeRow(r, innerW);
    if (r.block && !r.desc.isEmpty()) {
        const QFontMetricsF fm(App::Get().UiFont(11, QFont::Normal));
        const QRectF br = fm.boundingRect(QRectF(0, 0, qMax<qreal>(80, innerW - 10), 1000),
                                          Qt::TextWordWrap, r.desc);
        return 10 + 22 + br.height() + 12 +
               (r.action2Text.isEmpty() && r.action3Text.isEmpty() ? 0 : 10);
    }
    if (r.desc.isEmpty()) return kRowPlainH;
    const QFontMetricsF fm(App::Get().UiFont(11, QFont::Normal));
    const qreal span = RowCtrlSpan(r);
    const qreal textW = qMax<qreal>(80, innerW - (span > 0 ? span + 14 : 0));
    const QRectF br = fm.boundingRect(QRectF(0, 0, textW, 1000), Qt::TextWordWrap, r.desc);
    return qMax<qreal>(kRowDescH, 42 + br.height());
}

/* 候选值整包下发引擎；引擎接受才算保存成功（读回失败不清名单） */
void XjsSettingsWindow::ApplyReadLimits() {
    if (PushReadLimits(true)) {
        SaveState();
        ShowNotice(Tr(QStringLiteral("设置.内容限制.已保存")), false);
    }
}

bool XjsSettingsWindow::PushReadLimits(bool notify) {
    QJsonObject root;
    root.insert(QStringLiteral("读取大小限制"), readLimitMB);
    auto put = [&](const QString& key, const QVector<ReadRule>& list, bool white) {
        QJsonArray a;
        for (const ReadRule& r : list) {
            QJsonObject o;
            o.insert(QStringLiteral("通配符"), r.pattern);
            o.insert(QStringLiteral("说明"), r.note);
            if (white && r.sizeMB > 0) o.insert(QStringLiteral("限制大小"), r.sizeMB);
            a.push_back(o);
        }
        root.insert(key, a);
    };
    put(QStringLiteral("白名单"), whiteRules, true);
    put(QStringLiteral("黑名单"), blackRules, false);
    const QString json = QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
    if (!Eng().ApplyReadLimitJson(json)) {
        if (notify) ShowNotice(Tr(QStringLiteral("设置.内容限制.下发失败")), true);
        return false;
    }
    m_readLoadedCat = 9;
    return true;
}

void XjsSettingsWindow::RuleOpen(int kind, int idx) {
    m_armKind = m_armIdx = -1;
    m_ruleKind = kind;
    m_ruleIdx = idx;
    m_ruleField = 0;
    m_ruleCaret = 0;
    m_ruleAnchor = -1;
    m_ruleErr.clear();
    m_ruleHover = 0;
    m_ruleCapOpen = false;
    if (kind == 9 || kind == 10) {
        if (kind == 9) {
            const QStringList names = m_host ? m_host->ProfileNamesList() : QStringList();
            m_rulePat = (idx >= 0 && idx < names.size()) ? names[idx] : QString();
        } else {
            m_rulePat = createKeyword;
        }
        m_ruleNote.clear();
        m_ruleCapMB = 0;
        m_ruleCaret = m_rulePat.size();
    } else {
        const QVector<ReadRule>& list = RulesOf(kind);
        if (idx >= 0 && idx < list.size()) {
            m_rulePat = list[idx].pattern;
            m_ruleNote = list[idx].note;
            m_ruleCapMB = list[idx].sizeMB;
            m_ruleCaret = m_rulePat.size();
        } else {
            m_rulePat.clear();
            m_ruleNote.clear();
            m_ruleCapMB = 0;
        }
    }
    m_ruleOpen = true;
    if (m_caretTimer) killTimer(m_caretTimer);
    m_caretTimer = startTimer(500);
    m_caretOn = true;
    update();
}

void XjsSettingsWindow::RuleDelete(int kind, int idx) {
    QVector<ReadRule>& list = RulesOf(kind);
    if (idx < 0 || idx >= list.size()) return;
    list.removeAt(idx);
    m_armKind = m_armIdx = -1;
    ApplyReadLimits();
    update();
}

/* ---- 药丸多选 / 两击删除 / 右键批删 ---- */
bool XjsSettingsWindow::TagIsSel(int kind, int idx) const {
    for (const auto& t : m_tagSel)
        if (t.first == kind && t.second == idx) return true;
    return false;
}

void XjsSettingsWindow::TagSelClear() {
    m_tagSel.clear();
    m_tagAnchorKind = m_tagAnchorIdx = -1;
}

void XjsSettingsWindow::TagSelToggle(int kind, int idx) {
    for (int i = 0; i < m_tagSel.size(); ++i)
        if (m_tagSel[i].first == kind && m_tagSel[i].second == idx) {
            m_tagSel.removeAt(i);   /* 已选 = 取消这一颗，锚点不动 */
            return;
        }
    m_tagSel.push_back({kind, idx});
    m_tagAnchorKind = kind;
    m_tagAnchorIdx = idx;
}

void XjsSettingsWindow::TagSelRange(int kind, int idx) {
    if (m_tagAnchorKind != kind) { TagSelToggle(kind, idx); return; }
    const int a = qMin(m_tagAnchorIdx, idx), b = qMax(m_tagAnchorIdx, idx);
    for (int i = a; i <= b; ++i)
        if (!TagIsSel(kind, i)) m_tagSel.push_back({kind, i});
    m_tagAnchorKind = kind;
    m_tagAnchorIdx = idx;
}

void XjsSettingsWindow::TagTransientReset() {
    TagSelClear();
    m_armKind = m_armIdx = -1;
    m_ctxKind = m_ctxIdx = -1;
    m_hoverTagKind = m_hoverTagIdx = -1;
    m_hoverTagDel = false;
    m_tipOn = false;
    if (m_tipTimer) { killTimer(m_tipTimer); m_tipTimer = 0; }
}

void XjsSettingsWindow::DevSelectTag(int kind, int from, int to) {
    TagSelClear();
    const int n = RulesOf(kind).size();
    for (int i = qMax(0, from); i <= to && i < n; ++i) m_tagSel.push_back({kind, i});
    m_tagAnchorKind = kind;
    m_tagAnchorIdx = qMin(to, n - 1);
    update();
}

void XjsSettingsWindow::DevTip(int kind, int idx) {
    m_hoverTagKind = kind;
    m_hoverTagIdx = idx;
    m_tipOn = true;
    update();
}

void XjsSettingsWindow::TagPillClick(int kind, int idx, bool del, bool ctrl, bool shift) {
    if (del) {
        if (m_armKind == kind && m_armIdx == idx) {
            TagErase({{kind, idx}});   /* 第二击 = 真删这一条 */
            return;
        }
        m_armKind = kind;
        m_armIdx = idx;
        m_tipOn = false;
        if (m_tipTimer) { killTimer(m_tipTimer); m_tipTimer = 0; }
        update();
        return;
    }
    if (ctrl || shift) {
        if (shift) TagSelRange(kind, idx); else TagSelToggle(kind, idx);
        m_armKind = m_armIdx = -1;
        update();
        return;
    }
    TagTransientReset();
    RuleOpen(kind, idx);
}

void XjsSettingsWindow::TagErase(const QVector<QPair<int, int>>& targets) {
    QVector<bool> dropW(whiteRules.size(), false), dropB(blackRules.size(), false);
    for (const auto& t : targets) {
        const int i = t.second;
        if (t.first == 7 && i >= 0 && i < dropB.size()) dropB[i] = true;
        else if (t.first == 6 && i >= 0 && i < dropW.size()) dropW[i] = true;
    }
    QVector<ReadRule> nw, nb;
    for (int i = 0; i < whiteRules.size(); ++i) if (!dropW[i]) nw.push_back(whiteRules[i]);
    for (int i = 0; i < blackRules.size(); ++i) if (!dropB[i]) nb.push_back(blackRules[i]);
    if (nw.size() == whiteRules.size() && nb.size() == blackRules.size()) return;
    whiteRules = nw;
    blackRules = nb;
    TagTransientReset();   /* 下标全漂了，多选/武装/右键目标一律不留影子 */
    ApplyReadLimits();
    update();
}

void XjsSettingsWindow::AskBatchDelete(const QVector<QPair<int, int>>& targets) {
    m_askTargets = targets;
    m_askProfile = -1;
    m_askDrivePath.clear();
    m_askDriveOp = 0;
    m_confirm.Open(Tr(QStringLiteral("通用词.删除")),
                   Fmt(Tr(QStringLiteral("设置.内容搜索限制.批量删除确认")),
                       {QString::number(targets.size())}),
                   Tr(QStringLiteral("通用词.删除")), Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::NarrowDangerStyle(), XjsBlurBackdrop(grab()));
    update();
}

void XjsSettingsWindow::AskProfileDelete(int idx) {
    const QStringList names = m_host ? m_host->ProfileNamesList() : QStringList();
    if (idx <= 0 || idx >= names.size()) return;
    m_askTargets.clear();
    m_askProfile = idx;
    m_askDrivePath.clear();
    m_askDriveOp = 0;
    QString msg = Tr(QStringLiteral("设置.窗口管理.删除确认前缀")) + names[idx] +
                  Tr(QStringLiteral("设置.窗口管理.删除确认后缀"));
    if (m_host && m_host->ProfileOpened(idx))
        msg += Tr(QStringLiteral("设置.窗口管理.删除确认.正在打开"));
    if (m_generalPage.Draft().doubleCtrlTarget == names[idx])
        msg += Tr(QStringLiteral("设置.窗口管理.删除确认.双击Ctrl目标"));
    const int ownModes = m_host ? m_host->PrivateModeCountOf(names[idx]) : 0;
    if (ownModes > 0)   /* 参照 XjsCmWindowCount：专属模式按档案名绑定，删档连带删 */
        msg += Tr(QStringLiteral("设置.窗口管理.删除确认.专属模式前缀")) +
               NumText(ownModes) +
               Tr(QStringLiteral("设置.窗口管理.删除确认.专属模式后缀"));
    m_confirm.Open(Tr(QStringLiteral("设置.窗口管理.删除按钮")), msg,
                   Tr(QStringLiteral("通用词.删除")), Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::NarrowDangerStyle(), XjsBlurBackdrop(grab()));
    update();
}

void XjsSettingsWindow::AskDriveRebuild(const QString& path) {
    if (path.isEmpty()) return;
    if (Eng().Scanning() || Eng().Loading()) {
        ShowNotice(Tr(QStringLiteral("状态栏.扫描中禁止重建")), true);
        return;
    }
    m_askTargets.clear();
    m_askProfile = -1;
    m_askDrivePath = path;
    m_askDriveOp = 1;
    m_confirm.Open(Tr(QStringLiteral("设置.索引.同步文件.重建索引.确认标题")),
                   Fmt(Tr(QStringLiteral("设置.索引.同步文件.重建索引.确认说明")), {path}),
                   Tr(QStringLiteral("设置.索引.同步文件.重建索引.确认按钮")),
                   Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::NarrowDangerStyle(), XjsBlurBackdrop(grab()));
    update();
}

void XjsSettingsWindow::AskDriveRemove(const QString& path) {
    if (path.isEmpty()) return;
    if (Eng().Scanning() || Eng().Loading()) {
        ShowNotice(Tr(QStringLiteral("状态栏.扫描中禁止重建")), true);
        return;
    }
    m_askTargets.clear();
    m_askProfile = -1;
    m_askDrivePath = path;
    m_askDriveOp = 2;
    m_confirm.Open(Tr(QStringLiteral("设置.索引.同步文件.移除索引.确认标题")),
                   Fmt(Tr(QStringLiteral("设置.索引.同步文件.移除索引.确认说明")), {path}),
                   Tr(QStringLiteral("设置.索引.同步文件.移除索引.确认按钮")),
                   Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::NarrowDangerStyle(), XjsBlurBackdrop(grab()));
    update();
}

void XjsSettingsWindow::DoDriveRebuild(const QString& path) {
    QString err;
    if (!Eng().RebuildDriveIndex(path, &err)) {
        ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.重建索引.失败")) + err, true);
        BuildPage();
        update();
        return;
    }
    if (m_host) m_host->NotifyDriveScanStarted();
    ShowNotice(Fmt(Tr(QStringLiteral("设置.索引.同步文件.重建索引.开始")), {path}), false);
    if (m_syncPollTimer) killTimer(m_syncPollTimer);
    m_syncPollTimer = startTimer(800, Qt::CoarseTimer);
    BuildPage();
    update();
}

void XjsSettingsWindow::DoDriveRemove(const QString& path) {
    int removed = 0;
    QString err;
    if (!Eng().RemoveSyncDrive(path, &removed, &err)) {
        ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.移除索引.失败")) + err, true);
        return;
    }
    ShowNotice(Fmt(Tr(QStringLiteral("设置.索引.同步文件.移除索引.完成")),
                   {path, QString::number(removed)}), false);
    BuildPage();
    update();
}

void XjsSettingsWindow::AskExcludeDir(const QString& path) {
    if (path.isEmpty()) return;
    if (Eng().Scanning() || Eng().Loading()) {
        ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.扫描中")), true);
        return;
    }
    m_askTargets.clear();
    m_askProfile = -1;
    m_askDrivePath = path;
    m_askDriveOp = 3;
    m_confirm.Open(Tr(QStringLiteral("设置.索引.排除目录.确认标题")),
                   Fmt(Tr(QStringLiteral("设置.索引.排除目录.确认说明")), {path}),
                   Tr(QStringLiteral("设置.索引.排除目录.确认按钮")),
                   Tr(QStringLiteral("通用词.取消")), true,
                   XjsConfirmDialog::NarrowDangerStyle(), XjsBlurBackdrop(grab()));
    update();
}

void XjsSettingsWindow::DoExcludeDir(const QString& path) {
    /* 引擎在写锁内删除该目录子树的已有索引：大库会阻塞数秒，先换等待光标。 */
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString err;
    const bool ok = Eng().AddExcludedDir(path, &err);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.添加失败")) +
                   (err.isEmpty() ? Tr(QStringLiteral("设置.索引.排除目录.未知错误")) : err), true);
        return;
    }
    ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.已添加")), false);
    BuildPage();
    update();
}

void XjsSettingsWindow::RemoveExcludeDir(const QString& path) {
    if (Eng().Scanning() || Eng().Loading()) {
        ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.扫描中")), true);
        return;
    }
    QString err;
    if (!Eng().RemoveExcludedDir(path, &err)) {
        ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.取消失败")) +
                   (err.isEmpty() ? Tr(QStringLiteral("设置.索引.排除目录.未知错误")) : err), true);
        return;
    }
    ShowNotice(Tr(QStringLiteral("设置.索引.排除目录.已取消")), false);
    BuildPage();
    update();
}

void XjsSettingsWindow::StartDriveRescan(const QString& path) {
    if (path.isEmpty()) return;
    if (Eng().Scanning() || Eng().Loading()) {
        ShowNotice(Tr(QStringLiteral("状态栏.扫描中禁止重建")), true);
        return;
    }
    QString err;
    if (!Eng().ScanSingleDrive(path, &err)) {
        ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.重扫失败")) + err, true);
        return;
    }
    if (m_host) m_host->NotifyDriveScanStarted();
    ShowNotice(Tr(QStringLiteral("设置.索引.同步文件.重扫开始")) + path, false);
    if (m_syncPollTimer) killTimer(m_syncPollTimer);
    m_syncPollTimer = startTimer(800, Qt::CoarseTimer);
}

void XjsSettingsWindow::OpenDriveMaintenanceMenu(const QString& path, const QPoint& anchor,
                                                 bool pending) {
    if (path.isEmpty()) return;
    QVector<MenuItem> items;
    MenuItem head;
    head.header = true;
    head.title = path;
    items.push_back(head);
    if (pending) {
        MenuItem rescan;
        rescan.id = 1;
        rescan.title = Tr(QStringLiteral("设置.索引.同步文件.菜单.重扫"));
        rescan.icon = MenuIcon::Search;
        items.push_back(rescan);
    }
    MenuItem rebuild;
    rebuild.id = 2;
    rebuild.title = Tr(QStringLiteral("设置.索引.同步文件.维护.重建")) + QStringLiteral("…");
    rebuild.icon = MenuIcon::Update;
    items.push_back(rebuild);
    MenuItem remove;
    remove.id = 3;
    remove.title = Tr(QStringLiteral("设置.索引.同步文件.维护.移除")) + QStringLiteral("…");
    remove.icon = MenuIcon::Delete;
    items.push_back(remove);
    XjsMenu* menu = XjsMenu::Show(this, anchor, items, 210);
    menu->onActivate = [this, path](int id) {
        if (id == 1) StartDriveRescan(path);
        else if (id == 2) AskDriveRebuild(path);
        else if (id == 3) AskDriveRemove(path);
    };
}

void XjsSettingsWindow::TagContextAt(const QPointF& pt) {
    const Hit* hit = nullptr;
    for (const Hit& h : m_hits)
        if (h.kind == 9 && h.rect.contains(pt)) { hit = &h; break; }
    if (!hit) return;
    m_ctxKind = hit->tagKind;
    m_ctxIdx = hit->tagIdx;
    const bool batch = TagIsSel(m_ctxKind, m_ctxIdx) && TagSelCount() > 1;
    MenuItem del;
    del.id = kTagCtxDelete;
    del.title = batch ? Fmt(Tr(QStringLiteral("设置.内容搜索限制.删除已选")),
                            {QString::number(TagSelCount())})
                      : Tr(QStringLiteral("通用词.删除"));
    del.icon = MenuIcon::Delete;
    const QPoint anchor = PageToGlobal(QPointF(hit->rect.left(), hit->rect.bottom()));
    XjsMenu* menu = XjsMenu::Show(this, anchor, {del}, 170);
    menu->onActivate = [this](int id) {
        if (id != kTagCtxDelete) return;
        const int kind = m_ctxKind, idx = m_ctxIdx;
        m_ctxKind = m_ctxIdx = -1;
        if (idx < 0) return;
        QVector<QPair<int, int>> targets;
        if (TagIsSel(kind, idx) && TagSelCount() > 1) targets = m_tagSel;
        else targets.push_back({kind, idx});
        if (targets.size() > 1) AskBatchDelete(targets);
        else TagErase(targets);
    };
}

void XjsSettingsWindow::RuleCommit() {
    if (m_ruleKind == 9 || m_ruleKind == 10) {
        const QString raw = m_rulePat;
        const int kind = m_ruleKind;
        m_ruleOpen = false;
        if (m_caretTimer) { killTimer(m_caretTimer); m_caretTimer = 0; }
        if (kind == 9) {   /* 窗口档案重命名：确定即关框，失败由 Toast 提示（与现有版输入框同语义） */
            const QStringList names = m_host ? m_host->ProfileNamesList() : QStringList();
            const QString oldName = names.value(m_ruleIdx);
            QString err;
            const bool ok = m_host && m_host->RenameProfileAtValue(m_ruleIdx, raw, &err);
            /* 双击 Ctrl 目标按档案名绑定：改名后旧名失效 → 清空（禁用），与现有版同口径 */
            if (ok && m_generalPage.Draft().doubleCtrlTarget == oldName) {
                m_generalPage.Draft().doubleCtrlTarget.clear();
                SaveState();
            }
            BuildPage();
            if (ok) {
                /* 重命名成功 = 档案名已 trim/规范化；回执要报新名，不能拿改名前的快照 names */
                const QString newName = m_host ? m_host->ProfileNamesList().value(m_ruleIdx, raw) : raw;
                ShowNotice(Fmt(Tr(QStringLiteral("状态栏.已重命名")), {newName}), false);
            } else {
                ShowNotice(err, true);
            }
        } else {   /* 新窗口指定关键词：trim 后最多 200 字，保存即写回所属档案 */
            const QString kw = raw.trimmed();
            if (kw.length() > 200) {
                ShowNotice(Tr(QStringLiteral("错误.关键词过长")), true);
            } else {
                createKeyword = kw;
                SaveState();
                ApplyState();
                BuildPage();
                ShowNotice(kw.isEmpty() ? Tr(QStringLiteral("提示.关键词已清空"))
                                        : Tr(QStringLiteral("提示.关键词已保存")), false);
            }
        }
        update();
        return;
    }
    const QString pat = m_rulePat.trimmed();
    if (pat.isEmpty()) {
        m_ruleErr = Tr(QStringLiteral("对话框.规则通配符必填"));
        update();
        return;
    }
    QVector<ReadRule>& list = RulesOf(m_ruleKind);
    if (m_ruleIdx < 0) {
        for (const ReadRule& r : list) {
            if (r.pattern.compare(pat, Qt::CaseInsensitive) == 0) {
                m_ruleErr = Tr(QStringLiteral("错误.读取条目重复"));
                update();
                return;
            }
        }
        if (list.size() >= 512) {
            m_ruleErr = Fmt(Tr(QStringLiteral("错误.读取条目过多")), {QStringLiteral("512")});
            update();
            return;
        }
        list.push_back({pat, m_ruleNote.trimmed(), m_ruleKind == 7 ? 0 : m_ruleCapMB});
    } else if (m_ruleIdx < list.size()) {
        list[m_ruleIdx] = {pat, m_ruleNote.trimmed(), m_ruleKind == 7 ? 0 : m_ruleCapMB};
    }
    m_ruleOpen = false;
    if (m_caretTimer) { killTimer(m_caretTimer); m_caretTimer = 0; }
    ApplyReadLimits();
    update();
}

bool XjsSettingsWindow::RuleClick(const QPointF& pt) {
    if (!m_ruleOpen) return false;
    if (m_ruleKind == 9 || m_ruleKind == 10) return RuleClickRename(pt);
    const qreal W = WLog(), H = HLog();
    const qreal cw = qMin<qreal>(420, W - 40);
    const qreal fieldH = 30, labH = 16, labGap = 4, gap = 12, pad = 18;
    const qreal ch = (m_ruleKind == 7) ? 234 : 296;
    const qreal y0 = (H - ch) / 2;
    const QRectF card((W - cw) / 2, y0, cw, ch);
    m_ruleCardRc = card;
    const qreal left = card.left() + pad, right = card.right() - pad;
    qreal y = card.top() + 48;
    auto field = [&](QRectF& out) {
        out = QRectF(left, y + labH + labGap, right - left, fieldH);
        y += labH + labGap + fieldH + gap;
    };
    field(m_rulePatRc);
    field(m_ruleNoteRc);
    if (m_ruleKind == 6) field(m_ruleCapRc);
    m_ruleOkRc = QRectF(right - 80, card.bottom() - 46, 80, 32);
    m_ruleCancelRc = QRectF(m_ruleOkRc.left() - 88, m_ruleOkRc.top(), 80, 32);
    if (m_ruleCapOpen && m_ruleKind == 6) {
        m_ruleCapOpen = false;
        m_ruleCapRows.clear();
    }
    if (m_ruleCapRc.contains(pt) && m_ruleKind == 6) {
        QVector<MenuItem> items;
        for (int i = 0; i < kFrlSizeN; ++i) {
            MenuItem it;
            it.id = 7000 + i;
            it.title = kFrlSizes[i] <= 0
                ? Tr(QStringLiteral("设置.内容搜索限制.跟随全局"))
                : Fmt(Tr(QStringLiteral("设置.内容搜索限制.上限MB")),
                      {QString::number(kFrlSizes[i])});
            it.checked = (kFrlSizes[i] == m_ruleCapMB);
            items.push_back(it);
        }
        const QPoint anchor = PageToGlobal(QPointF(m_ruleCapRc.left(), m_ruleCapRc.bottom()));
        XjsMenu* menu = XjsMenu::Show(this, anchor, items, 150);
        menu->onActivate = [this](int id) {
            const int k = id - 7000;
            if (k >= 0 && k < kFrlSizeN) {
                m_ruleCapMB = kFrlSizes[k];
                m_ruleCapOpen = false;
                update();
            }
        };
        return true;
    }
    if (m_ruleOkRc.contains(pt)) { RuleCommit(); return true; }
    if (m_ruleCancelRc.contains(pt)) {
        m_ruleOpen = false;
        if (m_caretTimer) { killTimer(m_caretTimer); m_caretTimer = 0; }
        update();
        return true;
    }
    if (m_rulePatRc.contains(pt)) {
        m_ruleField = 0; m_ruleAnchor = -1;
        m_ruleCaret = qMin(m_ruleCaret, int(m_rulePat.size()));
        update();
        return true;
    }
    if (m_ruleNoteRc.contains(pt)) {
        m_ruleField = 1; m_ruleAnchor = -1;
        m_ruleCaret = qMin(m_ruleCaret, int(m_ruleNote.size()));
        update();
        return true;
    }
    if (card.contains(pt)) return true;   /* 卡片内空白不穿透 */
    return true;                          /* 模态：点卡片外也不关 */
}

bool XjsSettingsWindow::RuleKey(QKeyEvent* ev) {
    if (!m_ruleOpen) return false;
    QString& text = (m_ruleField == 0) ? m_rulePat : m_ruleNote;
    m_ruleCaret = qBound(0, m_ruleCaret, int(text.size()));
    if (ev->key() == Qt::Key_Escape) {
        m_ruleOpen = false;
        if (m_caretTimer) { killTimer(m_caretTimer); m_caretTimer = 0; }
        update();
        return true;
    }
    if (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) { RuleCommit(); return true; }
    if (ev->key() == Qt::Key_Tab) {
        if (m_ruleKind != 9) {
            m_ruleField = (m_ruleField + 1) % 2;
            m_ruleCaret = (m_ruleField == 0) ? m_rulePat.size() : m_ruleNote.size();
        }
        update();
        return true;
    }
    if (ev->key() == Qt::Key_Left) { m_ruleCaret = qMax(0, m_ruleCaret - 1); m_caretOn = true; update(); return true; }
    if (ev->key() == Qt::Key_Right) { m_ruleCaret = qMin(int(text.size()), m_ruleCaret + 1); m_caretOn = true; update(); return true; }
    if (ev->key() == Qt::Key_Home) { m_ruleCaret = 0; update(); return true; }
    if (ev->key() == Qt::Key_End) { m_ruleCaret = text.size(); update(); return true; }
    if (ev->key() == Qt::Key_Backspace) {
        if (m_ruleCaret > 0) { text.remove(m_ruleCaret - 1, 1); --m_ruleCaret; }
        m_caretOn = true; update(); return true;
    }
    if (ev->key() == Qt::Key_Delete) {
        if (m_ruleCaret < text.size()) text.remove(m_ruleCaret, 1);
        m_caretOn = true; update(); return true;
    }
    if (!ev->text().isEmpty() && ev->text().at(0).isPrint()) {
        text.insert(m_ruleCaret, ev->text());
        m_ruleCaret += ev->text().size();
        m_caretOn = true;
        update();
        return true;
    }
    return true;
}

void XjsSettingsWindow::AskAccept() {
    if (!m_confirm.Active()) return;
    if (!m_askDrivePath.isEmpty()) {
        const QString path = m_askDrivePath;
        const int op = m_askDriveOp;
        m_askDrivePath.clear();
        m_askDriveOp = 0;
        m_confirm.Close();
        if (op == 1) DoDriveRebuild(path);
        else if (op == 2) DoDriveRemove(path);
        else if (op == 3) DoExcludeDir(path);
        update();
        return;
    }
    if (m_askProfile >= 0) {
        const int idx = m_askProfile;
        const QString oldName = m_host ? m_host->ProfileNamesList().value(idx) : QString();
        m_askProfile = -1;
        m_confirm.Close();
        if (m_host) m_host->DeleteProfileAtValue(idx);
        /* 双击 Ctrl 目标按档案名绑定：目标被删 → 清空（禁用）并落盘 */
        if (m_generalPage.Draft().doubleCtrlTarget == oldName) {
            m_generalPage.Draft().doubleCtrlTarget.clear();
            SaveState();
        }
        BuildPage();
        update();
        return;
    }
    const QVector<QPair<int, int>> targets = m_askTargets;
    m_confirm.Close();
    TagErase(targets);
}

void XjsSettingsWindow::AskCancel() {
    /* Release() 点卡外/取消时已经 Close()，这里不能再按 Active() 早退：
       档案删除的 m_askProfile 必须跟着清掉，否则下一张卡会误走删档分支。 */
    m_confirm.Close();
    m_askProfile = -1;
    m_askDrivePath.clear();
    m_askDriveOp = 0;
    update();
}

void XjsSettingsWindow::DevAskKey(int key, bool shift) {
    if (!m_confirm.Active()) return;
    QKeyEvent ev(QEvent::KeyPress, key, shift ? Qt::ShiftModifier : Qt::NoModifier);
    keyPressEvent(&ev);
}

void XjsSettingsWindow::AskRender(QPainter& p) {
    /* 模态钟罩、卡片、三个命中矩形都由确认卡自己算；设置窗只把页尺寸递进去。 */
    m_confirm.Paint(p, WLog(), HLog());
}

bool XjsSettingsWindow::AskClick(const QPointF& pt) {
    if (!m_confirm.Active()) return false;
    m_confirm.Layout(WLog(), HLog());
    m_confirm.Press(pt);
    const int action = m_confirm.Release(pt);
    if (action == 1) AskAccept();
    else if (action == 2) AskCancel();
    return true;
}

XjsSettingsWindow::RebuildLay XjsSettingsWindow::RebuildLayout() const {
    RebuildLay l;
    const qreal W = WLog(), H = HLog();
    const qreal cardW = qMin<qreal>(520, W - 40);
    const qreal innerW = cardW - 40;
    const QFont fDesc = App::Get().UiFont(12.5, QFont::Normal);
    const QFont fBtn = App::Get().UiFont(12, QFont::Medium);
    const qreal descH = 18.8 * XjsWrapTextLines(Tr(QStringLiteral("重建.确认说明")), fDesc, innerW);
    const qreal titleH = 24;
    const qreal fieldsH = 24 + 4 * 20 + 3 * 8;                 /* 7 项两列四行 */
    const int driveRows = qMax(1, (m_rbDrives.size() + 1) / 2);
    const qreal drivesH = 12 + 18 + 4 + 16 + 8 +
                          driveRows * 20 + qMax(0, driveRows - 1) * 7 + 12;
    const qreal errH = m_rbErr.isEmpty() ? 0 : 4 + 18;
    const qreal cardH = 18 + titleH + 8 + descH + 14 + fieldsH + 14 + drivesH +
                        errH + 12 + 30 + 18;
    const qreal x = (W - cardW) / 2;
    const qreal y = qMax<qreal>(20, (H - cardH) / 2);
    l.card = QRectF(x, y, cardW, cardH);
    qreal cy = y + 18;
    l.icon = QRectF(x + 20, cy + 2, 22, 20);
    l.title = QRectF(x + 50, cy, innerW - 30, titleH);
    cy += titleH + 8;
    l.desc = QRectF(x + 20, cy, innerW, descH);
    cy += descH + 14;
    l.fieldsPanel = QRectF(x + 20, cy, innerW, fieldsH);
    l.fieldBox.clear();
    /* 两列等宽（列间 14 的沟），行距 28 = 20 行高 + 8 缝；盒 16 在行内垂直居中 */
    const qreal colW = (innerW - 24 - 14) / 2;
    for (int i = 0; i < 7; ++i) {
        const int row = i / 2, col = i % 2;
        l.fieldBox.push_back(QRectF(l.fieldsPanel.left() + 12 + col * (colW + 14),
                                    l.fieldsPanel.top() + 14 + row * 28, 16, 16));
    }
    cy += fieldsH + 14;
    l.drivesPanel = QRectF(x + 20, cy, innerW, drivesH);
    l.driveBox.clear();
    for (int i = 0; i < m_rbDrives.size(); ++i) {
        const int row = i / 2, col = i % 2;
        l.driveBox.push_back(QRectF(l.drivesPanel.left() + 12 + col * (colW + 14),
                                    l.drivesPanel.top() + 60 + row * 27, 16, 16));
    }
    cy += drivesH;
    if (!m_rbErr.isEmpty()) {
        l.err = QRectF(x + 20, cy + 4, innerW, 18);
        cy += errH;
    }
    const qreal btnY = cy + 12;
    const qreal okW = qMax<qreal>(96, QFontMetricsF(fBtn).horizontalAdvance(
                                         Tr(QStringLiteral("重建.开始重建"))) + 36);
    l.ok = QRectF(x + cardW - 20 - okW, btnY, okW, 30);
    l.cancel = QRectF(l.ok.left() - 8 - 80, btnY, 80, 30);
    return l;
}

void XjsSettingsWindow::RebuildOpen() {
    if (m_rbOpen) return;
    if (Eng().Scanning()) {
        ShowNotice(Tr(QStringLiteral("状态栏.扫描中禁止重建")), true);
        return;
    }
    /* 全盘重建不再按管理员拦截：引擎对“显式卷根”在标准权限下会先试 MFT，失败后回落
       目录递归（速度慢但语义正确，见 xjs_db_ScanPath 实现）。真正的失败原因由确认后
       的引擎返回原文提示；这里只保留“扫描中禁止重建”。 */
    m_rbErr.clear();
    m_rbDrives.clear();
    for (const Engine::IndexDrive& d : Eng().IndexableDrives()) {
        QString label;
#ifdef Q_OS_WIN
        if (d.type == 3) {
            QStorageInfo si(d.path);
            if (si.isValid() && !si.fileSystemType().isEmpty()
                && si.fileSystemType().compare(QByteArrayLiteral("NTFS"), Qt::CaseInsensitive) != 0)
                continue;   /* 固定盘只收 NTFS；非 NTFS 固定盘不列为可重建目标 */
        }
#endif
        QStorageInfo si(d.path);
        label = si.name().trimmed();
        if (label.isEmpty()) label = d.path;
        RebuildDrive rd;
        rd.path = d.path;
        rd.label = label;
        rd.usb = (d.type == 2);
        rd.checked = true;
        m_rbDrives.push_back(rd);
    }
    m_rbFocus = 21;
    m_rbHover = -1;
    m_rbOpen = true;
    update();
}

void XjsSettingsWindow::RebuildClose() {
    if (!m_rbOpen) return;
    m_rbOpen = false;
    m_rbErr.clear();
    update();
}

void XjsSettingsWindow::RebuildRender(QPainter& p) {
    if (!m_rbOpen) return;
    const Skin& s = App::Get().skin;
    const RebuildLay l = RebuildLayout();
    p.fillRect(PageRect(), QColor(15, 18, 26, 140));
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(l.card, 12, 12);

    /* 标题行：警示三角（22×20、线宽 1.8）+ 标题。旧版是一个 11px 的“!”字形塞在
       22 盒里，只剩一个点，既不成图标也不成标点。 */
    {
        const QRectF ic = l.icon;
        QPainterPath tri;
        tri.moveTo(ic.center().x(), ic.top());
        tri.lineTo(ic.right(), ic.bottom());
        tri.lineTo(ic.left(), ic.bottom());
        tri.closeSubpath();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(s.err, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(tri);
        p.setPen(QPen(s.err, 1.8, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(ic.center().x(), ic.top() + 6.5),
                   QPointF(ic.center().x(), ic.top() + 12.5));
        p.setBrush(s.err);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(ic.center().x(), ic.top() + 15.8), 1.15, 1.15);
    }
    p.setFont(App::Get().UiFont(15, QFont::DemiBold));
    p.setPen(s.text);
    p.drawText(l.title, Qt::AlignLeft | Qt::AlignVCenter,
               Tr(QStringLiteral("设置.数据维护.重建索引")));

    /* 说明正文：与确认卡同档字号，逐行按 18.8 落位 */
    const QFont fDesc = App::Get().UiFont(12.5, QFont::Normal);
    XjsDrawWrapText(p, Tr(QStringLiteral("重建.确认说明")), l.desc, fDesc, s.textDim, 18.8);

    /* 复选框（字段 / 驱动器共用一套画法：16 盒、4 圆角、勾线 1.6） */
    auto checkBox = [&](const QRectF& box, bool checked) {
        p.setPen(QPen(checked ? s.accent : s.borderStrong, 1));
        p.setBrush(checked ? s.accent : s.panel);
        p.drawRoundedRect(box, 4, 4);
        if (!checked) return;
        p.setPen(QPen(Qt::white, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(QPointF(box.left() + 3.5, box.center().y()),
                   QPointF(box.left() + 6.5, box.bottom() - 4));
        p.drawLine(QPointF(box.left() + 6.5, box.bottom() - 4),
                   QPointF(box.right() - 3.5, box.top() + 4));
    };

    /* 字段勾选面板：7 项两列 */
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel2);
    p.drawRoundedRect(l.fieldsPanel, 8, 8);
    static const char* const kFieldKeys[7] = {
        "重建字段.评分", "重建字段.文件大小", "重建字段.修改时间",
        "重建字段.创建时间", "重建字段.访问时间", "重建字段.文件属性", "重建字段.别名"
    };
    const QFont fRow = App::Get().UiFont(12, QFont::Normal);
    const qreal colW = (l.fieldsPanel.width() - 24 - 14) / 2;
    for (int i = 0; i < 7; ++i) {
        const QRectF box = l.fieldBox[i];
        if (m_rbFocus == i) {
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(box.adjusted(-3, -3, 3, 3), 6, 6);
        }
        checkBox(box, m_rbField[i]);
        p.setFont(fRow);
        p.setPen(s.text);
        const qreal labelRight = (i % 2 == 0)
            ? (l.fieldsPanel.left() + 12 + colW)
            : (l.fieldsPanel.right() - 12);
        p.drawText(QRectF(box.right() + 8, box.top() - 2, labelRight - (box.right() + 8), 20),
                   Qt::AlignLeft | Qt::AlignVCenter, Tr(QString::fromUtf8(kFieldKeys[i])));
    }

    /* 驱动器面板 */
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel2);
    p.drawRoundedRect(l.drivesPanel, 8, 8);
    p.setFont(App::Get().UiFont(12, QFont::DemiBold));
    p.setPen(s.text);
    p.drawText(QRectF(l.drivesPanel.left() + 12, l.drivesPanel.top() + 12,
                      l.drivesPanel.width() - 24, 18),
               Qt::AlignLeft | Qt::AlignVCenter, Tr(QStringLiteral("重建.选择驱动器")));
    p.setFont(App::Get().UiFont(11.5, QFont::Normal));
    p.setPen(s.textDim);
    p.drawText(QRectF(l.drivesPanel.left() + 12, l.drivesPanel.top() + 34,
                      l.drivesPanel.width() - 24, 16),
               Qt::AlignLeft | Qt::AlignVCenter, Tr(QStringLiteral("重建.驱动器说明")));
    if (m_rbDrives.isEmpty()) {
        p.setPen(s.textDim);
        p.drawText(QRectF(l.drivesPanel.left() + 12, l.drivesPanel.top() + 60,
                          l.drivesPanel.width() - 24, 18),
                   Qt::AlignLeft | Qt::AlignVCenter, Tr(QStringLiteral("重建.未检测到磁盘")));
    }
    for (int i = 0; i < m_rbDrives.size(); ++i) {
        const RebuildDrive& d = m_rbDrives[i];
        const QRectF box = l.driveBox[i];
        if (m_rbFocus == 10 + i) {
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(box.adjusted(-3, -3, 3, 3), 6, 6);
        }
        checkBox(box, d.checked);
        p.setFont(fRow);
        p.setPen(s.text);
        const QString text = d.label + (d.usb ? QStringLiteral("  ") + Tr(QStringLiteral("重建.U盘标记")) : QString());
        const qreal labelRight = (i % 2 == 0)
            ? (l.drivesPanel.left() + 12 + colW)
            : (l.drivesPanel.right() - 12);
        p.drawText(QRectF(box.right() + 8, box.top() - 2, labelRight - (box.right() + 8), 20),
                   Qt::AlignLeft | Qt::AlignVCenter, text);
    }

    if (!m_rbErr.isEmpty()) {
        p.setFont(App::Get().UiFont(11.5, QFont::Normal));
        p.setPen(s.err);
        p.drawText(l.err, Qt::AlignLeft | Qt::AlignVCenter, m_rbErr);
    }

    const QFont fBtn = App::Get().UiFont(12, QFont::Medium);
    auto btn = [&](const QRectF& r, const QString& t, bool primary, bool hot, bool foc) {
        if (primary) {
            p.setPen(QPen(s.err, 1));
            p.setBrush(hot ? s.err.lighter(112) : s.err);
        } else {
            p.setPen(QPen(hot ? s.textDim : s.border, 1));
            p.setBrush(hot ? s.rowHover : s.panel2);
        }
        p.drawRoundedRect(r, 8, 8);
        p.setFont(fBtn);
        p.setPen(primary ? QColor(255, 255, 255) : s.text);
        p.drawText(r, Qt::AlignCenter, t);
        if (foc) {
            p.setPen(QPen(primary ? s.err : s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(-3, -3, 3, 3), 11, 11);
        }
    };
    const bool okHot = (m_rbHover == 21);
    btn(l.cancel, Tr(QStringLiteral("通用词.取消")), false, m_rbHover == 20, m_rbFocus == 20);
    btn(l.ok, Tr(QStringLiteral("重建.开始重建")), true, okHot, m_rbFocus == 21);
}

bool XjsSettingsWindow::RebuildClick(const QPointF& pt) {
    if (!m_rbOpen) return false;
    const RebuildLay l = RebuildLayout();
    if (l.ok.contains(pt)) { RebuildConfirm(); return true; }
    if (l.cancel.contains(pt) || !l.card.contains(pt)) { RebuildClose(); return true; }
    for (int i = 0; i < 7; ++i) {
        if (l.fieldBox[i].adjusted(-6, -6, 100, 6).contains(pt)) {
            m_rbField[i] = !m_rbField[i];
            m_rbFocus = i;
            update();
            return true;
        }
    }
    for (int i = 0; i < m_rbDrives.size(); ++i) {
        if (l.driveBox[i].adjusted(-6, -6, 180, 6).contains(pt)) {
            m_rbDrives[i].checked = !m_rbDrives[i].checked;
            m_rbFocus = 10 + i;
            update();
            return true;
        }
    }
    return true;
}

bool XjsSettingsWindow::RebuildKey(QKeyEvent* ev) {
    if (!m_rbOpen) return false;
    const int key = ev->key();
    if (key == Qt::Key_Escape) { RebuildClose(); return true; }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) { RebuildConfirm(); return true; }
    QVector<int> order;
    for (int i = 0; i < 7; ++i) order.push_back(i);
    for (int i = 0; i < m_rbDrives.size(); ++i) order.push_back(10 + i);
    order.push_back(20);
    order.push_back(21);
    if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
        int pos = order.indexOf(m_rbFocus);
        const int step = (key == Qt::Key_Tab) ? 1 : -1;
        pos = (pos < 0 ? (step > 0 ? 0 : order.size() - 1) : (pos + step + order.size()) % order.size());
        m_rbFocus = order[pos];
        update();
        return true;
    }
    if (key == Qt::Key_Space) {
        if (m_rbFocus >= 0 && m_rbFocus < 7) m_rbField[m_rbFocus] = !m_rbField[m_rbFocus];
        else if (m_rbFocus >= 10 && m_rbFocus < 10 + m_rbDrives.size()) {
            int i = m_rbFocus - 10;
            m_rbDrives[i].checked = !m_rbDrives[i].checked;
        }
        update();
        return true;
    }
    return false;
}

void XjsSettingsWindow::RebuildConfirm() {
    if (!m_rbOpen) return;
    QStringList roots;
    for (const RebuildDrive& d : m_rbDrives) {
        if (!d.checked) continue;
        if (!QFileInfo::exists(d.path)) {
            m_rbErr = Tr(QStringLiteral("重建.路径不存在"));
            update();
            return;
        }
        roots.push_back(d.path);
    }
    if (!m_rbDrives.isEmpty() && roots.isEmpty()) {
        m_rbErr = Tr(QStringLiteral("重建.请勾选驱动器"));
        update();
        return;
    }
    QString err;
    if (!Eng().RebuildIndex(m_rbField, roots, &err)) {
        m_rbErr = Tr(QStringLiteral("重建.重建失败"));
        if (!err.isEmpty()) m_rbErr += QStringLiteral("：") + err;
        update();
        return;
    }
    if (m_host) m_host->IndexRebuilt();
    RebuildClose();
    ShowNotice(Tr(QStringLiteral("状态栏.正在重建")), false);
    BuildPage();
    update();
}

void XjsSettingsWindow::RuleRenderRename(QPainter& p) {
    const Skin& s = App::Get().skin;
    p.fillRect(PageRect(), QColor(15, 18, 26, 125));
    const qreal W = WLog(), H = HLog();
    const qreal cw = qMin<qreal>(380, W - 40);
    const QFont fDesc = App::Get().UiFont(11, QFont::Normal);
    const bool kwMode = (m_ruleKind == 10);
    const QString title = kwMode ? Tr(QStringLiteral("设置.新建窗口.指定关键词"))
                                 : Tr(QStringLiteral("设置.窗口管理.重命名按钮"));
    const QString desc = kwMode ? Tr(QStringLiteral("设置.新建窗口.执行首搜说明"))
                                : Tr(QStringLiteral("设置.窗口管理.重命名说明"));
    const QString placeholder = kwMode ? Tr(QStringLiteral("设置.新建窗口.关键词占位"))
                                       : Tr(QStringLiteral("设置.窗口管理.名称占位"));
    const qreal descH = qMax<qreal>(18, QFontMetricsF(fDesc).boundingRect(
        QRectF(0, 0, cw - 32, 1000), Qt::TextWordWrap, desc).height());
    const qreal ch = 140 + descH;
    const QRectF card((W - cw) / 2, (H - ch) / 2, cw, ch);
    m_ruleCardRc = card;
    p.setPen(QPen(s.border, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(card, 8, 8);

    DrawEllText(p, title,
                QRectF(card.left() + 16, card.top() + 12, card.width() - 32, 22),
                App::Get().UiFont(12, QFont::Normal), s.text);
    p.setFont(fDesc);
    p.setPen(s.textDim);
    p.drawText(QRectF(card.left() + 16, card.top() + 36, card.width() - 32, descH),
               Qt::TextWordWrap, desc);

    m_rulePatRc = QRectF(card.left() + 16, card.top() + 42 + descH, card.width() - 32, 30);
    m_ruleNoteRc = QRectF();
    p.setPen(QPen(s.accent, 1.2));
    p.setBrush(s.panel2);
    p.drawRoundedRect(m_rulePatRc, 6, 6);
    const QRectF tr = m_rulePatRc.adjusted(9, 0, -6, 0);
    const QFont fVal = App::Get().UiFont(12, QFont::Normal);
    const QString shown = m_rulePat + (m_imePreedit.isEmpty() ? QString() : m_imePreedit);
    p.setFont(fVal);
    p.setPen(shown.isEmpty() ? s.textFaint : s.text);
    p.drawText(tr, Qt::AlignLeft | Qt::AlignVCenter,
               shown.isEmpty() ? placeholder : shown);
    if (m_caretOn) {
        const qreal cx = tr.left() + QFontMetricsF(fVal).horizontalAdvance(shown.left(m_ruleCaret));
        p.fillRect(QRectF(cx, m_rulePatRc.top() + 6, 1.5, m_rulePatRc.height() - 12), s.text);
    }

    m_ruleOkRc = QRectF(card.right() - 16 - 80, card.bottom() - 12 - 30, 80, 30);
    m_ruleCancelRc = QRectF(m_ruleOkRc.left() - 8 - 80, m_ruleOkRc.top(), 80, 30);
    auto btn = [&](const QRectF& r, const QString& t, bool primary, int kind) {
        p.setPen(QPen(primary ? s.accent : s.border, 1));
        p.setBrush(m_ruleHover == kind ? s.rowHover : s.panel2);
        p.drawRoundedRect(r, 6, 6);
        DrawEllText(p, t, r, fVal, primary ? s.accent : s.textDim, Qt::AlignHCenter);
    };
    btn(m_ruleCancelRc, Tr(QStringLiteral("通用词.取消")), false, 2);
    btn(m_ruleOkRc, Tr(QStringLiteral("通用词.确定")), true, 1);
}

bool XjsSettingsWindow::RuleClickRename(const QPointF& pt) {
    if (!m_ruleOpen) return false;
    const qreal W = WLog(), H = HLog();
    const qreal cw = qMin<qreal>(380, W - 40);
    const QFont fDesc = App::Get().UiFont(11, QFont::Normal);
    const QString desc = (m_ruleKind == 10) ? Tr(QStringLiteral("设置.新建窗口.执行首搜说明"))
                                            : Tr(QStringLiteral("设置.窗口管理.重命名说明"));
    const qreal descH = qMax<qreal>(18, QFontMetricsF(fDesc).boundingRect(
        QRectF(0, 0, cw - 32, 1000), Qt::TextWordWrap, desc).height());
    const qreal ch = 140 + descH;
    const QRectF card((W - cw) / 2, (H - ch) / 2, cw, ch);
    m_ruleCardRc = card;
    m_rulePatRc = QRectF(card.left() + 16, card.top() + 42 + descH, card.width() - 32, 30);
    m_ruleNoteRc = QRectF();
    m_ruleOkRc = QRectF(card.right() - 16 - 80, card.bottom() - 12 - 30, 80, 30);
    m_ruleCancelRc = QRectF(m_ruleOkRc.left() - 8 - 80, m_ruleOkRc.top(), 80, 30);
    if (m_ruleOkRc.contains(pt)) { RuleCommit(); return true; }
    if (m_ruleCancelRc.contains(pt) || !card.contains(pt)) {
        m_ruleOpen = false;
        if (m_caretTimer) { killTimer(m_caretTimer); m_caretTimer = 0; }
        update();
        return true;
    }
    if (m_rulePatRc.contains(pt)) {
        m_ruleField = 0;
        m_ruleCaret = qMin(m_ruleCaret, int(m_rulePat.size()));
        update();
    }
    return true;
}

void XjsSettingsWindow::RuleRender(QPainter& p) {
    if (!m_ruleOpen) return;
    if (m_ruleKind == 9 || m_ruleKind == 10) { RuleRenderRename(p); return; }
    const Skin& s = App::Get().skin;
    p.fillRect(PageRect(), QColor(15, 18, 26, 125));
    const qreal W = WLog(), H = HLog();
    const qreal cw = qMin<qreal>(420, W - 40);
    const qreal ch = (m_ruleKind == 7) ? 234 : 296;
    const QRectF card((W - cw) / 2, (H - ch) / 2, cw, ch);
    m_ruleCardRc = card;
    p.setPen(QPen(s.borderStrong, 1));
    p.setBrush(s.panel);
    p.drawRoundedRect(card, 10, 10);

    const QString title = (m_ruleIdx >= 0
        ? (m_ruleKind == 6 ? Tr(QStringLiteral("设置.内容搜索限制.编辑白名单"))
                           : Tr(QStringLiteral("设置.内容搜索限制.编辑黑名单")))
        : (m_ruleKind == 6 ? Tr(QStringLiteral("设置.内容搜索限制.添加白名单"))
                           : Tr(QStringLiteral("设置.内容搜索限制.添加黑名单"))));
    DrawEllText(p, title, QRectF(card.left() + 18, card.top() + 14, card.width() - 36, 26),
                App::Get().UiFont(12, QFont::Normal), s.text);

    const qreal fieldH = 30, labH = 16, labGap = 4, gap = 12, pad = 18;
    const qreal left = card.left() + pad, right = card.right() - pad;
    qreal y = card.top() + 48;
    const QFont fLab = App::Get().UiFont(11, QFont::Normal);
    const QFont fVal = App::Get().UiFont(12, QFont::Normal);
    auto field = [&](const QString& lab, QString& text, int fieldNo, QRectF& out) {
        DrawEllText(p, lab, QRectF(left, y, right - left, labH), fLab, s.textFaint);
        y += labH + labGap;
        out = QRectF(left, y, right - left, fieldH);
        p.setPen(QPen(m_ruleField == fieldNo ? s.accent : s.borderStrong, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(out, 7, 7);
        const QRectF tr = out.adjusted(10, 0, -6, 0);
        p.setFont(fVal);
        const QString shown = text + (m_ruleField == fieldNo ? m_imePreedit : QString());
        const QString ph = (fieldNo == 0) ? Tr(QStringLiteral("设置.内容搜索限制.添加占位"))
                                          : Tr(QStringLiteral("设置.内容搜索限制.说明占位"));
        p.setPen(shown.isEmpty() ? s.textFaint : s.text);
        p.drawText(tr, Qt::AlignLeft | Qt::AlignVCenter, shown.isEmpty() ? ph : shown);
        if (m_ruleField == fieldNo && m_caretOn) {
            const qreal cx = tr.left() + QFontMetricsF(fVal).horizontalAdvance(
                shown.left(qMin(m_ruleCaret + (m_imePreedit.isEmpty() ? 0 : m_imePreedit.size()), shown.size())));
            p.fillRect(QRectF(cx, out.top() + 6, 1.5, out.height() - 12), s.text);
        }
        y += fieldH + gap;
    };
    field(Tr(QStringLiteral("对话框.规则通配符")), m_rulePat, 0, m_rulePatRc);
    field(Tr(QStringLiteral("对话框.规则说明")), m_ruleNote, 1, m_ruleNoteRc);
    if (m_ruleKind == 6) {
        DrawEllText(p, Tr(QStringLiteral("对话框.规则本条上限")),
                    QRectF(left, y, right - left, labH), fLab, s.textFaint);
        y += labH + labGap;
        m_ruleCapRc = QRectF(left, y, right - left, fieldH);
        p.setPen(QPen(m_ruleHover == 5 ? s.accent : s.borderStrong, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(m_ruleCapRc, 7, 7);
        const QString capText = m_ruleCapMB <= 0
            ? Tr(QStringLiteral("设置.内容搜索限制.跟随全局"))
            : Fmt(Tr(QStringLiteral("设置.内容搜索限制.上限MB")), {QString::number(m_ruleCapMB)});
        DrawEllText(p, capText, m_ruleCapRc.adjusted(10, 0, -14, 0), fVal, s.text);
        const qreal cx = m_ruleCapRc.right() - 14, cy = m_ruleCapRc.center().y();
        p.setPen(QPen(s.textDim, 1.3));
        p.drawLine(QPointF(cx - 3, cy - 1.5), QPointF(cx, cy + 1.5));
        p.drawLine(QPointF(cx, cy + 1.5), QPointF(cx + 3, cy - 1.5));
        y += fieldH + 4;
    }
    if (!m_ruleErr.isEmpty())
        DrawEllText(p, m_ruleErr, QRectF(left, card.bottom() - 68, right - left, 18), fLab, s.err);
    m_ruleOkRc = QRectF(right - 80, card.bottom() - 46, 80, 32);
    m_ruleCancelRc = QRectF(m_ruleOkRc.left() - 88, m_ruleOkRc.top(), 80, 32);
    auto btn = [&](const QRectF& r, const QString& t, bool primary, int kind) {
        p.setPen(QPen(primary ? s.accent : s.border, 1));
        p.setBrush(m_ruleHover == kind ? s.rowHover : s.panel2);
        p.drawRoundedRect(r, 7, 7);
        DrawEllText(p, t, r, fVal, primary ? s.accent : s.text, Qt::AlignHCenter);
    };
    btn(m_ruleCancelRc, Tr(QStringLiteral("通用词.取消")), false, 2);
    btn(m_ruleOkRc, Tr(QStringLiteral("通用词.确定")), true, 1);
}



void XjsSettingsWindow::changeEvent(QEvent* ev) {
    /* 激活状态变化要重画：失焦暗化层只在失活时出现（其余外观与激活无关）。 */
    if (ev->type() == QEvent::ActivationChange) update();
    QWidget::changeEvent(ev);
}

void XjsSettingsWindow::paintEvent(QPaintEvent*) {
    QPainter p(this);
    /* 设置窗直接画在 QWidget 上（不经 Canvas）：AA 必须在这里显式打开，否则圆角卡/胶囊/
       1px 描边全是台阶，与主窗的离屏 AA 观感断开。 */
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    if (!qFuzzyCompare(m_zoom, 1.0)) p.scale(m_zoom, m_zoom);
    const Skin& s = App::Get().skin;
    const qreal w = WLog(), h = HLog();
    QLinearGradient bg(0, 0, 0, h);
    bg.setColorAt(0, SkinBgTop(s));
    bg.setColorAt(1, s.bg2);
    p.fillRect(PageRect(), bg);

    const qreal sideW = SideWidth();
    ComputeSide();
    p.fillRect(QRectF(sideW, 0, 1, h), s.border);

    PaintSidebar(p, s, h, sideW);

    SettingsPaintTip tip;
    PaintContent(p, s, w, h, sideW, tip);
    PaintOverlays(p, s, w, h, sideW, tip);
    /* 失焦暗化（与搜索窗同一开关、同一透明度）；弹层开着不算失焦；
       焦点仍在本程序（主窗/另一个设置窗在前台）也不算“切到别的程序”。 */
    if (dimInactive && !isActiveWindow() && !QApplication::activePopupWidget() &&
        !QApplication::activeWindow())
        p.fillRect(PageRect(), QColor(0, 0, 0, dims::kInactiveDimAlpha));
}

void XjsSettingsWindow::PaintSidebar(QPainter& p, const Skin& s, qreal h, qreal sideW) {
    const QFont fCat = App::Get().UiFont(13, QFont::Normal);

    /* ---- 分类树 ---- */
    for (int i = 0; i < m_sideRects.size(); ++i) {
        const QRectF& r = m_sideRects[i];
        if (r.bottom() < 0 || r.top() > h) continue;
        const int cat = m_sideCats[i];
        const int lvl = m_sideLevels[i];
        const bool grp = (lvl == -1);
        const bool sel = !grp && cat == m_cat;
        if (sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accentSoft);
            p.drawRoundedRect(r, 8, 8);
            p.setBrush(s.accent);
            p.drawRoundedRect(QRectF(r.left() + 1, r.top() + 9, 3, r.height() - 18), 1.5, 1.5);
        } else if (i == m_hoverSide) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(r, 8, 8);
        }
        const QString name = grp ? Tr(QStringLiteral("设置分类.窗口设置")) : CatLabel(cat);
        if (grp) {
            /* 分组行：折叠箭头 + 分组名 */
            const qreal ax = r.left() + 20, ay = r.top() + r.height() / 2;
            p.setPen(QPen(s.textDim, 1.2));
            if (s_sideTreeOpen) {
                p.drawLine(QPointF(ax - 3, ay - 2), QPointF(ax, ay + 2));
                p.drawLine(QPointF(ax, ay + 2), QPointF(ax + 3, ay - 2));
            } else {
                p.drawLine(QPointF(ax - 2, ay - 3), QPointF(ax + 2, ay));
                p.drawLine(QPointF(ax + 2, ay), QPointF(ax - 2, ay + 3));
            }
            DrawEllText(p, name, QRectF(r.left() + 32, r.top(), r.width() - 32, r.height()), fCat, s.text);
        } else {
            const qreal tx = r.left() + 12 + 16 + 7 + (lvl > 0 ? 0 : 0);
            DrawEllText(p, name, QRectF(tx, r.top(), r.right() - tx - 8, r.height()), fCat,
                        sel ? s.accent : (lvl > 0 ? s.textDim : s.text));
            /* 16×16 线性图标（几何锚点同现有版 XjsSetCatIconDraw） */
            DrawCatIcon(p, cat, QPointF(r.left() + 20, r.top() + r.height() / 2),
                        sel ? s.accent : s.textFaint);
        }
    }

    /* ---- 分类栏右缘细滚动条（分类不超高=不显示；几何同滚轮/拖拽命中） ---- */
    qreal sideTy = 0, sideTh = 0, sideMax = 0;
    if (SideScrollBarGeom(&sideTy, &sideTh, &sideMax)) {
        (void)sideMax;
        p.setPen(Qt::NoPen);
        p.setBrush(m_sideSbDrag ? s.accent : s.borderStrong);
        p.drawRoundedRect(QRectF(sideW - 6, sideTy, 3, sideTh), 1.5, 1.5);
    }
}

void XjsSettingsWindow::PaintContent(QPainter& p, const Skin& s, qreal w, qreal h, qreal sideW,
                                   SettingsPaintTip& tip) {
    const QFont fTitle = App::Get().UiFont(12, QFont::Normal);
    const QFont fName = App::Get().UiFont(13, QFont::Normal);
    const QFont fDesc = App::Get().UiFont(11, QFont::Normal);
    const QFont fCtrl = App::Get().UiFont(12, QFont::Normal);
    const QFont fVal = App::Get().UiFont(12, QFont::Normal);

    p.save();
    p.setClipRect(QRectF(sideW + 1, 0, w - sideW - 1, h));
    const qreal cx0 = sideW + 24;
    const qreal cx1 = w - 28;
    /* 悬停的"出现位置"格值要在清表前从上一帧命中表取出：组首行提示跟着同组任意一格的悬停变 */
    int hoverAppearVal = -1;
    if (m_hoverHit >= 0 && m_hoverHit < m_hits.size()) {
        const Hit& ph = m_hits[m_hoverHit];
        if (ph.action >= kAppearActBase && ph.action < kAppearActBase + 12)
            hoverAppearVal = ph.action - kAppearActBase;
    }
    int hoverDriveVal = -1;
    if (m_hoverHit >= 0 && m_hoverHit < m_hits.size()) {
        const Hit& ph = m_hits[m_hoverHit];
        if (ph.action >= kDriveActBase && ph.action < kDriveActBase + 3)
            hoverDriveVal = ph.action - kDriveActBase;
    }
    int hoverTimeVal = -1;
    if (m_hoverHit >= 0 && m_hoverHit < m_hits.size()) {
        const Hit& ph = m_hits[m_hoverHit];
        if (ph.action >= kTimeActBase && ph.action < kTimeActBase + 3)
            hoverTimeVal = ph.action - kTimeActBase;
    }
    m_hits.clear();
    qreal contentY = 16 - m_scroll;
    const bool inlinePage = (m_cat == 1 || m_cat == 10 || m_cat == 11);
    if (inlinePage) {
        PaintInlinePage(p, cx0, cx1);
    } else {
        contentY = PaintCards(p, s, h, cx0, cx1, fTitle, fName, fDesc, fCtrl, fVal,
                              hoverAppearVal, hoverDriveVal, hoverTimeVal, tip);
    }
    /* 内容高度以实际卡片落位为准：BuildPage 的行高测量只用于构建期布局，实测文本换行
       （尤其是性能页每秒刷新的统计明细）会与估算相差数十像素；若滚动条仍按估算值算 max，
       拖到底后最后一屏会越过窗口底边，末行被裁掉。这里补回已滚掉的 m_scroll，与表格页
       “card.bottom() + m_scroll + 16”同口径。
       内联表格/使用说明页自己按卡片实测写 m_contentH（RenderTable/RenderGuide），
       不能再用这里的 contentY 覆盖——否则表格页每帧都被压成 16，滚动条永远不出现。 */
    if (!inlinePage) m_contentH = contentY + m_scroll;
    m_scroll = qBound<qreal>(0, m_scroll, qMax<qreal>(0, m_contentH - h));
    /* 键盘焦点环画在所有命中项最后：不与悬停/选中态叠色，焦点只由 Tab/点击移动。 */
    if (m_pageFocus != 0) {
        for (const Hit& fh : m_hits) {
            if (fh.action != m_pageFocus || fh.disabled || fh.rect.isEmpty()) continue;
            if (fh.kind != 0 && fh.kind != 1 && fh.kind != 2 && fh.kind != 4) continue;
            const qreal r = (fh.kind == 0) ? kSwitchH / 2 : kCtrlR;
            QRectF ring = fh.rect.adjusted(-2, -2, 2, 2);
            if (!ring.intersects(QRectF(0, 0, w, h))) continue;
            p.setPen(QPen(s.accent, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(ring, r + 2, r + 2);
            break;
        }
    }
    p.restore();
}

void XjsSettingsWindow::PaintInlinePage(QPainter& p, qreal cx0, qreal cx1) {
        if (m_cat == 1) RenderGuide(p, cx0, cx1);
        else RenderTable(p, cx0, cx1);
        const int base = (m_cat == 1) ? 1000 : 2000;
        for (int i = 0; i < tabRects.size(); ++i) {
            Hit hit;
            hit.rect = tabRects[i];
            hit.kind = 6;
            hit.action = base + i;
            m_hits.push_back(hit);
        }
}

qreal XjsSettingsWindow::PaintCards(QPainter& p, const Skin& s, qreal h, qreal cx0, qreal cx1,
                                  const QFont& fTitle, const QFont& fName, const QFont& fDesc,
                                  const QFont& fCtrl, const QFont& fVal, int hoverAppearVal,
                                  int hoverDriveVal, int hoverTimeVal, SettingsPaintTip& tip) {
    qreal y = 16 - m_scroll;
    for (int ci = 0; ci < m_cards.size(); ++ci) {
        const Card& c = m_cards[ci];
        const qreal cardInnerW = (cx1 - cx0) - kCardPad * 2;
        qreal ch = kCardTitleH + 8;
        for (const Row& r : c.rows) ch += RowHeightFor(r, cardInnerW);
        ch += 16;
        const QRectF cr(cx0, y, cx1 - cx0, ch);
        if (cr.bottom() >= 0 && cr.top() <= h) {
            p.setPen(QPen(s.border, 1));
            p.setBrush(s.panel);
            p.drawRoundedRect(cr, kCardRadius, kCardRadius);
            if (ci == m_hlCardIdx) {
                /* 直达落点卡：2px accent 环压在细描边上（参照 xjs_settings.cpp:2384） */
                p.setPen(QPen(s.accent, 2));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(cr, kCardRadius, kCardRadius);
            }
            DrawEllText(p, c.title, QRectF(cr.left() + 18, cr.top() + 12, cr.width() - 36, 28),
                        fTitle, s.textDim);
            p.fillRect(QRectF(cr.left() + 18, cr.top() + 44, cr.width() - 36, 1), s.border);
        }
        qreal ry = y + kCardTitleH + 8;
        for (int ri = 0; ri < c.rows.size(); ++ri) {
            const Row& r = c.rows[ri];
            const qreal rh = RowHeightFor(r, cr.width() - kCardPad * 2);
            const QRectF rr(cr.left() + kCardPad, ry, cr.width() - kCardPad * 2, rh);
            if (rr.bottom() < 0 || rr.top() > h) { ry += rh; continue; }
            PaintRow(p, s, fName, fDesc, fCtrl, fVal, r, rr, rh, ci, ri,
                     hoverAppearVal, hoverDriveVal, hoverTimeVal, tip);
            ry += rh;
        }
        y += ch + 16;
    }
    return y;
}

void XjsSettingsWindow::PaintRow(QPainter& p, const Skin& s, const QFont& fName,
                                const QFont& fDesc, const QFont& fCtrl, const QFont& fVal,
                                const Row& r, const QRectF& rr, qreal rh,
                                int ci, int ri, int hoverAppearVal, int hoverDriveVal,
                                int hoverTimeVal, SettingsPaintTip& tip) {
    SettingsRowPaint c{p, s, fName, fDesc, fCtrl, fVal, r, rr, rh, ci, ri,
                         hoverAppearVal, hoverDriveVal, hoverTimeVal, tip};
    if (r.kind == 11) { PaintMarkdownRow(c); return; }
    if (r.perfTree != 0 && !r.desc.isEmpty()) { PaintPerfTreeRow(c); return; }
    if (r.block && !r.desc.isEmpty()) { PaintHeaderDescRow(c); return; }
    if (r.kind == 7) { PaintAppearGridRow(c); return; }
    if (r.kind == 14) { PaintTimeGridRow(c); return; }
    if (r.kind == 16) { PaintFilterGridRow(c); return; }
    if (r.kind == 12) { PaintDriveGridRow(c); return; }
    if (r.kind == 15) { PaintViewGridRow(c); return; }
    if (r.kind == 10) { PaintSkinGridRow(c); return; }
    const qreal rcy = rr.top() + rh / 2;
    const qreal nameY = r.desc.isEmpty() ? rcy - 10 : rr.top() + 10;
    const qreal ctrlSpan = RowCtrlSpan(r);
    const qreal titleW = qMax<qreal>(120, rr.width() - qMax<qreal>(150, ctrlSpan + 18));
    DrawEllText(p, r.title, QRectF(rr.left(), nameY, titleW, 22), fName,
                r.disabled ? s.textFaint : s.text);
    if (!r.desc.isEmpty()) {
        const QRectF dr(rr.left(), rr.top() + 34, rr.width() - (ctrlSpan > 0 ? ctrlSpan + 14 : 0), rh - 42);
        p.setFont(fDesc);
        p.setPen(r.warnText ? s.warn : s.textFaint);
        p.drawText(dr, Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, r.desc);
    }

    const qreal right = rr.right();
    Hit hit;
    hit.card = ci; hit.row = ri; hit.action = r.action; hit.disabled = r.disabled;
    qreal rightMain = right;
    if (!r.action3Text.isEmpty()) {   /* 第三动作：逐盘“移除索引”，排在最右 */
        const QFontMetricsF fm(fCtrl);
        const qreal tw = fm.horizontalAdvance(r.action3Text) + 36;
        const QRectF tr(right - tw, rcy - kCtrlH / 2, tw, kCtrlH);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        p.setPen(QPen(r.danger3 ? s.err : (hot ? s.borderStrong : s.border), 1));
        p.setBrush(hot ? s.rowHover : s.panel2);
        p.drawRoundedRect(tr, kCtrlR, kCtrlR);
        DrawEllText(p, r.action3Text, tr, fCtrl,
                    r.danger3 ? s.err : s.text, Qt::AlignHCenter);
        Hit h3 = hit; h3.action = r.action3; h3.rect = tr; h3.kind = 2;
        if (!tr.isEmpty()) m_hits.push_back(h3);
        rightMain = tr.left() - 10;
    }
    if (!r.action2Text.isEmpty()) {   /* 行内第二动作（删除/清零/复制），主控件左移让位 */
        const QFontMetricsF fm(fCtrl);
        const qreal arrowW = r.action2Menu ? 14 : 0;
        const qreal tw = fm.horizontalAdvance(r.action2Text) + 36 + arrowW;
        const QRectF tr(rightMain - tw, rcy - kCtrlH / 2, tw, kCtrlH);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        const QColor fg = r.danger2 ? s.err : s.text;
        p.setPen(QPen(r.danger2 ? s.err : (hot ? s.borderStrong : s.border), 1));
        p.setBrush(hot ? s.rowHover : s.panel2);
        p.drawRoundedRect(tr, kCtrlR, kCtrlR);
        DrawEllText(p, r.action2Text, tr.adjusted(0, 0, -arrowW, 0), fCtrl, fg,
                    Qt::AlignHCenter);
        if (r.action2Menu) {
            const qreal ax = tr.right() - 12;
            p.setPen(QPen(fg, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(ax - 4, rcy - 2), QPointF(ax, rcy + 2));
            p.drawLine(QPointF(ax, rcy + 2), QPointF(ax + 4, rcy - 2));
        }
        Hit h2 = hit; h2.action = r.action2; h2.rect = tr; h2.kind = 2;
        if (!tr.isEmpty()) m_hits.push_back(h2);
        rightMain = tr.left() - 10;
    }
    if (r.kind == 6) { PaintTagRow(c); return; }
    if (r.kind == 0) {            /* 开关 */
        const QRectF tr(rightMain - kSwitchW, rcy - kSwitchH / 2, kSwitchW, kSwitchH);
        if (!r.switchLabel.isEmpty()) {
            const QFontMetricsF fm(fDesc);
            const qreal lw = fm.horizontalAdvance(r.switchLabel);
            const QRectF lr(tr.left() - 10 - lw, rcy - 10, lw, 20);
            DrawEllText(p, r.switchLabel, lr, fDesc,
                        r.disabled ? s.textFaint : s.textDim, Qt::AlignRight | Qt::AlignVCenter);
        }
        p.setPen(Qt::NoPen);
        QColor track = r.checked ? s.accent : s.border;
        if (r.disabled) {
            if (r.checked) track.setAlpha(110);   /* 锁定为开：留住强调色，别看成关闭 */
            else track = s.panel2;
        }
        p.setBrush(track);
        p.drawRoundedRect(tr, kSwitchH / 2, kSwitchH / 2);
        p.setBrush((r.disabled && !r.checked) ? s.textFaint : s.panel);
        const qreal knob = kSwitchH - 4;
        p.drawEllipse(QPointF(r.checked ? tr.right() - 2 - knob / 2 : tr.left() + 2 + knob / 2, rcy),
                      knob / 2, knob / 2);
        hit.rect = tr;
        hit.kind = 0;
    } else if (r.kind == 1) {     /* 胶囊（点击循环） */
        const QFontMetricsF fm(fCtrl);
        const qreal tw = qMax(fm.horizontalAdvance(r.value) + 24, qreal(56));
        const QRectF tr(rightMain - tw, rcy - kCtrlH / 2, tw, kCtrlH);
        p.setPen(QPen(r.disabled ? s.border : s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(tr, kCtrlR, kCtrlR);
        DrawEllText(p, r.value, tr, fCtrl, r.disabled ? s.textFaint : s.textDim, Qt::AlignHCenter);
        hit.rect = tr;
        hit.kind = 1;
    } else if (r.kind == 2) {     /* 按钮 */
        const QFontMetricsF fm(fCtrl);
        const qreal tw = fm.horizontalAdvance(r.value) + 36;
        const QRectF tr(rightMain - tw, rcy - kCtrlH / 2, tw, kCtrlH);
        p.setPen(QPen(r.danger ? s.err : s.border, 1));
        p.setBrush(r.danger ? s.panel2 : s.panel2);
        p.drawRoundedRect(tr, kCtrlR, kCtrlR);
        DrawEllText(p, r.value, tr, fCtrl, r.danger ? s.err : s.text, Qt::AlignHCenter);
        hit.rect = tr;
        hit.kind = 2;
    } else if (r.kind == 3) {     /* 信息值 */
        QRectF tr(rr.left() + 150, rcy - 16, rr.width() - 150, 32);
        DrawEllText(p, r.value, tr, fVal, s.textDim, Qt::AlignRight);
        hit.rect = QRectF();
        hit.kind = 3;
    } else if (r.kind == 4) {     /* 链接 */
        const QFontMetricsF fm(fCtrl);
        const qreal tw = fm.horizontalAdvance(QStringLiteral("打开")) + 30;
        const QRectF tr(rightMain - tw, rcy - kCtrlH / 2, tw, kCtrlH);
        DrawEllText(p, QStringLiteral("打开 ↗"), tr, fCtrl, s.accent, Qt::AlignHCenter);
        hit.rect = tr;
        hit.kind = 4;
    } else {
        hit.rect = QRectF();
        hit.kind = 5;
    }
    if (hit.kind != 5 && hit.kind != 3 && hit.kind != 6) {
        if (static_cast<int>(m_hits.size()) == m_hoverHit && !hit.rect.isEmpty() && !hit.disabled) {
            /* 悬停：控件描边提亮（重画时已带底色，这里只叠 ring） */
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(hit.rect, hit.kind == 0 ? kSwitchH / 2 : kCtrlR, hit.kind == 0 ? kSwitchH / 2 : kCtrlR);
        }
        m_hits.push_back(hit);
    } else if (!hit.rect.isEmpty()) {
        m_hits.push_back(hit);
    }
}

void XjsSettingsWindow::PaintAppearGridRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const QFont& fDesc = c.fDesc;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const int hoverAppearVal = c.hoverAppearVal;
    const AppearGridLay lay = AppearLayout(r.gridArg, r.desc, rr.width());
    if (!r.title.isEmpty())
        DrawEllText(p, r.title, QRectF(rr.left(), rr.top(), rr.width(), 20), fName, s.text);
    if (r.gridArg < 0 && !r.desc.isEmpty()) {
        const int hintVal = (hoverAppearVal >= 0) ? hoverAppearVal : qBound(0, appearPos, 11);
        p.setFont(fDesc);
        p.setPen(s.textFaint);
        p.drawText(QRectF(rr.left(), rr.top() + 22, rr.width(), lay.descH),
                   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
                   r.desc + QStringLiteral("  ·  ") + AppearHint(hintVal));
    }
    const int n = (r.gridArg < 0) ? 2 : 5;
    for (int i = 0; i < n && i < lay.cells.size(); ++i) {
        const int val = (r.gridArg < 0) ? i : (2 + r.gridArg * 5 + i);
        const QRectF cell = lay.cells[i].translated(rr.left(), rr.top());
        const QRectF ck(cell.left(), cell.top(), cell.width(), kAppearCardH);
        const bool sel = (val == appearPos);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        if (sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accentSoft);
            p.drawRoundedRect(ck.adjusted(-4, -4, 4, 4), 14, 14);
        }
        p.setPen(QPen(sel ? s.accent : (hot ? s.borderStrong : s.border), sel ? 2 : 1));
        p.setBrush(s.bg2);
        p.drawRoundedRect(ck, 12, 12);
        /* 迷你屏 16:9（宽不够时按高回缩） */
        qreal sw = ck.width() - 12, sh = sw * 9.0 / 16.0;
        const qreal maxH = ck.height() - 12;
        if (sh > maxH) { sh = maxH; sw = sh * 16.0 / 9.0; }
        const qreal sx = ck.left() + (ck.width() - sw) / 2;
        const qreal sy = ck.top() + (ck.height() - sh) / 2;
        p.setPen(QPen(s.borderStrong, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(QRectF(sx, sy, sw, sh), 3, 3);
        const qreal tw = sw * 0.40, th = sh * 0.42, ins = 3;
        qreal tx = sx, ty = sy, ringX = 0, ringY = 0;
        bool ring = false;
        if (val == 0) {
            tx = sx + sw * 0.20; ty = sy + sh * 0.24;
        } else if (val == 1) {
            tx = sx + sw * 0.50; ty = sy + sh * 0.44;
            ring = true; ringX = tx; ringY = ty;
        } else {
            const int spot = (val - 2) % 5, scr = (val - 2) / 5;
            tx = (spot == 0) ? sx + (sw - tw) / 2
                 : (spot == 1 || spot == 3) ? sx + ins : sx + sw - tw - ins;
            ty = (spot == 0) ? sy + (sh - th) / 2
                 : (spot == 1 || spot == 2) ? sy + ins : sy + sh - th - ins;
            if (scr == 1) {
                ring = true;
                ringX = (spot == 0) ? sx + sw / 2
                     : (spot == 1 || spot == 3) ? sx + ins : sx + sw - ins;
                ringY = (spot == 0) ? sy + sh / 2
                     : (spot == 1 || spot == 2) ? sy + ins : sy + sh - ins;
            }
        }
        p.setPen(QPen(s.accent, 1.5));
        p.setBrush(s.bg2);
        p.drawRoundedRect(QRectF(tx, ty, tw, th), 2.5, 2.5);
        p.setPen(Qt::NoPen);
        p.setBrush(s.textFaint);
        p.drawRoundedRect(QRectF(tx + 3, ty + 4, tw * 0.42, 2), 1, 1);   /* 缩略标题行 */
        if (ring) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(s.accent, 1.5));
            p.drawEllipse(QPointF(ringX, ringY), 5.5, 5.5);
            p.setBrush(s.accent);
            p.drawEllipse(QPointF(ringX, ringY), 1.6, 1.6);
        }
        /* 卡下单选钮 + 档位名（特殊档两项；屏组五落点） */
        const QPointF rc(cell.left() + 9, ck.bottom() + kAppearLabelH / 2);
        if (sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accent);
            p.drawEllipse(rc, 7, 7);
            p.setBrush(s.bg2);
            p.drawEllipse(rc, 2.8, 2.8);
        } else {
            p.setPen(QPen(s.borderStrong, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(rc, 6.25, 6.25);
        }
        const QString lab = (val == 0) ? Tr(QStringLiteral("位置.之前的位置"))
                           : (val == 1) ? Tr(QStringLiteral("位置.跟随鼠标"))
                                        : AppearSpotName((val - 2) % 5);
        DrawEllText(p, lab, QRectF(cell.left() + 22, ck.bottom(), cell.width() - 22, kAppearLabelH),
                    fName, sel ? s.text : s.textDim);
        Hit hg;
        hg.card = ci; hg.row = ri; hg.kind = 13;
        hg.action = kAppearActBase + val;
        hg.rect = cell;
        m_hits.push_back(hg);
    }
    return;
}

void XjsSettingsWindow::PaintTimeGridRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const QFont& fDesc = c.fDesc;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const int hoverTimeVal = c.hoverTimeVal;
    const PreviewGridLay lay = TimeGridLayout(r.desc, rr.width());
    if (!r.title.isEmpty())
        DrawEllText(p, r.title, QRectF(rr.left(), rr.top(), rr.width(), 20), fName, s.text);
    if (!r.desc.isEmpty()) {
        const int hintVal = (hoverTimeVal >= 0) ? hoverTimeVal : qBound(0, timeStyle, 2);
        p.setFont(fDesc);
        p.setPen(s.textFaint);
        p.drawText(QRectF(rr.left(), rr.top() + 22, rr.width(), lay.descH),
                   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
                   r.desc + QStringLiteral("  ·  ") + TimeGridHint(hintVal));
    }
    const int cur = qBound(0, timeStyle, 2);
    for (int i = 0; i < 3 && i < lay.cells.size(); ++i) {
        const QRectF cell = lay.cells[i].translated(rr.left(), rr.top());
        const bool sel = (i == cur);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        const QRectF ck = PreviewCardFrame(p, s, cell, 100, sel, hot);
        p.save();
        p.setClipRect(ck.adjusted(1, 1, -1, -1));
        DrawTimeCardContent(p, s, ck, i);
        p.restore();
        const QString lab = (i == 0) ? Tr(QStringLiteral("通用词.时间徽章"))
                           : (i == 1) ? QStringLiteral("2026-01-11")
                                      : QStringLiteral("2026-01-11 21:06");
        PreviewCardLabel(p, s, fName, cell, ck, lab, 26, sel);
        Hit hg;
        hg.card = ci; hg.row = ri; hg.kind = 15;   /* 时间预览卡：与分类图标格(14)分开，按下直走 OnAction */
        hg.action = kTimeActBase + i;
        hg.rect = cell;
        m_hits.push_back(hg);
    }
    return;
}

void XjsSettingsWindow::PaintFilterGridRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const QFont& fDesc = c.fDesc;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const PreviewGridLay lay = FilterModeGridLayout(r.desc, rr.width());
    if (!r.title.isEmpty())
        DrawEllText(p, r.title, QRectF(rr.left(), rr.top(), rr.width(), 20), fName, s.text);
    if (!r.desc.isEmpty()) {
        p.setFont(fDesc);
        p.setPen(s.textFaint);
        p.drawText(QRectF(rr.left(), rr.top() + 22, rr.width(), lay.descH),
                   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, r.desc);
    }
    const int cur = qBound(0, filterMode, 2);
    for (int i = 0; i < 3 && i < lay.cells.size(); ++i) {
        const QRectF cell = lay.cells[i].translated(rr.left(), rr.top());
        const bool sel = (i == cur);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        const QRectF ck = PreviewCardFrame(p, s, cell, 100, sel, hot);
        p.save();
        p.setClipRect(ck.adjusted(1, 1, -1, -1));
        const qreal pad = 10;
        const QRectF win(ck.left() + pad + 4, ck.top() + 12,
                         ck.width() - (pad + 4) * 2, 64);
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.bg1);
        p.drawRoundedRect(win, 6, 6);
        /* 标题栏：放大镜/菜单点 + 搜索胶囊（标题栏档多一颗筛选胶囊） */
        const QRectF tbar(win.left() + 5, win.top() + 5, win.width() - 10, 14);
        p.setPen(Qt::NoPen);
        p.setBrush(s.panel);
        p.drawRoundedRect(tbar, 4, 4);
        const qreal filterW = (i == 1) ? 32 : 0;
        const QRectF search(tbar.left() + 18, tbar.top() + 3,
                           tbar.width() - 26 - (filterW ? filterW + 5 : 0), 8);
        p.setBrush(s.panel2);
        p.drawRoundedRect(search, 4, 4);
        if (i == 1) {
            const QRectF fp(tbar.right() - 6 - filterW, tbar.top() + 3, filterW, 8);
            p.setBrush(s.accentSoft);
            p.drawRoundedRect(fp, 4, 4);
            p.setPen(QPen(s.accent, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(fp, 4, 4);
        }
        /* 标题栏下方档：第二条分类栏 + 一排分类胶囊 */
        if (i == 2) {
            const QRectF fbar(win.left() + 5, tbar.bottom() + 4, win.width() - 10, 14);
            p.setPen(Qt::NoPen);
            p.setBrush(s.panel);
            p.drawRoundedRect(fbar, 4, 4);
            qreal x = fbar.left() + 5;
            for (int k = 0; k < 4; ++k) {
                const qreal cw = qMin<qreal>(26, fbar.right() - 5 - x);
                if (cw <= 2) break;
                p.setBrush(k == 0 ? s.accentSoft : s.panel2);
                p.drawRoundedRect(QRectF(x, fbar.top() + 3, cw, 8), 4, 4);
                if (k == 0) {
                    p.setPen(QPen(s.accent, 1));
                    p.setBrush(Qt::NoBrush);
                    p.drawRoundedRect(QRectF(x, fbar.top() + 3, cw, 8), 4, 4);
                }
                /* 每颗分类按钮自带小折角：下拉菜单贴着按钮弹 */
                if (cw >= 8) {
                    const qreal ax = x + cw - 4;
                    const qreal ay = fbar.top() + 7;
                    p.setPen(QPen(k == 0 ? s.accent : s.textDim, 0.8));
                    p.drawLine(QPointF(ax - 2, ay - 1), QPointF(ax, ay + 1));
                    p.drawLine(QPointF(ax, ay + 1), QPointF(ax + 2, ay - 1));
                }
                x += cw + 4;
            }
        }
        /* 内容区两行占位 */
        const qreal cy = (i == 2) ? win.top() + 42 : win.top() + 26;
        for (int k = 0; k < 2; ++k) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.panel2);
            p.drawRoundedRect(QRectF(win.left() + 8, cy + k * 10, win.width() * 0.62, 5), 2.5, 2.5);
        }
        p.restore();
        PreviewCardLabel(p, s, fName, cell, ck, FilterModeLabel(i), 26, sel);
        Hit hg;
        hg.card = ci; hg.row = ri; hg.kind = 16;
        hg.action = kFilterModeActBase + i;
        hg.rect = cell;
        m_hits.push_back(hg);
    }
    return;
}

void XjsSettingsWindow::PaintDriveGridRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const QFont& fDesc = c.fDesc;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const int hoverDriveVal = c.hoverDriveVal;
    const DriveGridLay lay = DriveGridLayout(r.desc, rr.width());
    if (!r.title.isEmpty())
        DrawEllText(p, r.title, QRectF(rr.left(), rr.top(), rr.width(), 20), fName, s.text);
    if (!r.desc.isEmpty()) {
        const int hintVal = (hoverDriveVal >= 0) ? hoverDriveVal : qBound(0, driveBar, 2);
        p.setFont(fDesc);
        p.setPen(s.textFaint);
        p.drawText(QRectF(rr.left(), rr.top() + 22, rr.width(), lay.descH),
                   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
                   r.desc + QStringLiteral("  ·  ") + DriveGridHint(hintVal));
    }
    const int cur = qBound(0, driveBar, 2);
    auto driveFill = [](int pc) {
        const qreal t = qBound(0, pc, 100) / 100.0;
        return QColor(int(59 + 180 * t), int(130 - 62 * t), int(246 - 178 * t));
    };
    for (int i = 0; i < 3 && i < lay.cells.size(); ++i) {
        const QRectF cell = lay.cells[i].translated(rr.left(), rr.top());
        const QRectF ck(cell.left(), cell.top(), cell.width(), kDriveCardH);
        const bool sel = (i == cur);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        if (sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accentSoft);
            p.drawRoundedRect(ck.adjusted(-4, -4, 4, 4), 14, 14);
        }
        p.setPen(QPen(sel ? s.accent : (hot ? s.borderStrong : s.border), sel ? 2 : 1));
        p.setBrush(s.bg2);
        p.drawRoundedRect(ck, 12, 12);
        p.save();
        p.setClipRect(ck.adjusted(1, 1, -1, -1));
        const qreal pad = 10, L = ck.left() + pad, R = ck.right() - pad, W = R - L;
        const QRectF pill(L, ck.top() + 10, W, 16);
        p.setPen(QPen(s.border, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(pill, 6, 6);
        p.setPen(Qt::NoPen);
        p.setBrush(s.accent);
        p.drawRoundedRect(QRectF(pill.left() + 7, pill.center().y() - 3, 5, 6), 3, 3);
        const qreal ic = 12, nameX = L + ic + 6;
        const qreal pct[2] = { 0.32, 0.78 };
        qreal yy = pill.bottom() + 8;
        for (int k = 0; k < 2; ++k) {
            const qreal cy = yy + 5;
            p.setPen(QPen(s.borderStrong, 1));
            p.setBrush(s.panel2);
            p.drawRoundedRect(QRectF(L, cy - ic / 2, ic, ic), 2.5, 2.5);
            p.setPen(Qt::NoPen);
            p.setBrush(k ? s.textDim : s.accent);
            p.drawRoundedRect(QRectF(nameX, cy - 2.5, W * (k ? 0.26 : 0.34), 5), 2.5, 2.5);
            if (i > 0) {
                const qreal barCy = cy + 11, barH = 5;
                const qreal bl = (i == 2) ? L : nameX;
                const qreal br = (i == 2) ? R : L + W * 0.62;
                p.setBrush(s.driveTrack);
                p.drawRoundedRect(QRectF(bl, barCy - barH / 2, br - bl, barH), 2.5, 2.5);
                p.setBrush(driveFill(i == 2 ? 78 : 32));
                p.drawRoundedRect(QRectF(bl, barCy - barH / 2, (br - bl) * pct[k], barH),
                                  2.5, 2.5);
            }
            yy += (i > 0) ? 22 : 14;
        }
        p.restore();
        const QPointF rc(cell.left() + 9, ck.bottom() + kDriveLabelH / 2);
        if (sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accent);
            p.drawEllipse(rc, 7, 7);
            p.setBrush(s.bg2);
            p.drawEllipse(rc, 2.8, 2.8);
        } else {
            p.setPen(QPen(s.borderStrong, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(rc, 6.25, 6.25);
        }
        const QString lab = (i == 0) ? Tr(QStringLiteral("通用词.禁用"))
                           : (i == 1) ? Tr(QStringLiteral("设置.列表.驱动器容量条.跟随名称列"))
                                      : Tr(QStringLiteral("设置.列表.驱动器容量条.铺满"));
        DrawEllText(p, lab, QRectF(cell.left() + 22, ck.bottom(),
                                   cell.width() - 22, kDriveLabelH),
                    fName, sel ? s.text : s.textDim);
        Hit hg;
        hg.card = ci; hg.row = ri; hg.kind = 13;
        hg.action = kDriveActBase + i;
        hg.rect = cell;
        m_hits.push_back(hg);
    }
    return;
}

void XjsSettingsWindow::PaintViewGridRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const PreviewGridLay lay = ViewGridLayout(rr.width());
    if (!r.title.isEmpty())
        DrawEllText(p, r.title, QRectF(rr.left(), rr.top(), rr.width(), 20), fName, s.text);
    const int cur = qBound(0, viewMode, 4);
    for (int i = 0; i < 5 && i < lay.cells.size(); ++i) {
        const QRectF cell = lay.cells[i].translated(rr.left(), rr.top());
        const bool sel = (i == cur);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        const QRectF ck = PreviewCardFrame(p, s, cell, 128, sel, hot);
        p.save();
        p.setClipRect(ck.adjusted(1, 1, -1, -1));
        DrawViewCardContent(p, s, ck, i);
        p.restore();
        PreviewCardLabel(p, s, fName, cell, ck, ViewGridLabel(i), 26, sel);
        Hit hg;
        hg.card = ci; hg.row = ri; hg.kind = 15;
        hg.action = kViewActBase + i;
        hg.rect = cell;
        m_hits.push_back(hg);
    }
    return;
}

void XjsSettingsWindow::PaintSkinGridRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const SkinGridLay lay = SkinGridLayout(m_skinPals.size(), rr.width());
    const int selIdx = skinOptions.indexOf(skin);
    for (int i = 0; i < m_skinPals.size() && i < lay.cells.size(); ++i) {
        const Skin& pal = m_skinPals[i];
        const QRectF cell = lay.cells[i].translated(rr.left(), rr.top());
        const QRectF ck(cell.left(), cell.top(), cell.width(), kSkinCardH);
        const bool sel = (i == selIdx);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        if (sel) {            /* 选中 = accent 描边 + 外圈淡光（accentSoft 扩边垫底，免图层） */
            p.setPen(Qt::NoPen);
            p.setBrush(s.accentSoft);
            p.drawRoundedRect(ck.adjusted(-4, -4, 4, 4), 14, 14);
        }
        QColor bg1 = pal.bg1;  bg1.setAlpha(255);   /* 卡底必须不透明（参照 XjsSetSkinCellBrEnsure） */
        QColor panel = pal.panel; panel.setAlpha(255);
        p.setPen(QPen(sel ? s.accent : (hot ? s.borderStrong : s.border), sel ? 2 : 1));
        p.setBrush(bg1);
        p.drawRoundedRect(ck, 12, 12);
        /* 迷你窗样（参照 XjsSetGridContent GRID_SKIN）：搜索胶囊（左内 accent 小方块）→
           行1 accent 图标+accent 线 → 行2/3 弱图标+名称线+右侧路径列线 →
           行4 单名称线 → 底部分隔线+状态文字线。内边距 12（其余四类样张用 10）。 */
        const qreal innerL = ck.left() + 12, innerR = ck.right() - 12;
        const qreal innerW = innerR - innerL;
        const QRectF pill(innerL, ck.top() + 12, innerR - innerL, 22);
        p.setPen(QPen(pal.border, 1));
        p.setBrush(panel);
        p.drawRoundedRect(pill, 7, 7);
        const qreal pcy = pill.top() + 11;
        p.setPen(Qt::NoPen);
        p.setBrush(pal.accent);
        p.drawRoundedRect(QRectF(pill.left() + 9, pcy - 3, 6, 6), 1.5, 1.5);
        const qreal rowY[4] = { 44.0, 65.0, 86.0, 107.0 };
        const qreal nameW[4] = { 0.62, 0.50, 0.46, 0.42 };
        const qreal colW[4] = { 0.0, 0.26, 0.22, 0.0 };   /* 右侧路径列线宽（0 = 无） */
        for (int k = 0; k < 4; ++k) {
            const qreal ryk = ck.top() + rowY[k];
            const qreal lx = innerL + (k < 3 ? 16 : 0);
            p.setPen(Qt::NoPen);
            if (k < 3) {   /* 行1 accent 图标，行2/3 弱图标；行4 无图标（mockup 同款） */
                p.setBrush(k == 0 ? pal.accent : pal.textFaint);
                p.drawRoundedRect(QRectF(innerL, ryk + 2.5, 8, 8), 2, 2);
            }
            p.setBrush(k == 0 ? pal.accent : pal.textDim);
            p.drawRect(QRectF(lx, ryk + 4.5, innerW * nameW[k], 4));
            if (colW[k] > 0) {
                p.setBrush(pal.textFaint);
                p.drawRect(QRectF(innerL + innerW * (0.94 - colW[k]), ryk + 4.5,
                                  innerW * colW[k], 4));
            }
        }
        /* 底部状态栏：分隔线 + 左侧状态文字线 */
        const qreal sbY = ck.top() + 132;
        p.setBrush(pal.border);
        p.drawRect(QRectF(innerL, sbY, innerW, 1));
        p.setBrush(pal.textFaint);
        p.drawRect(QRectF(innerL, sbY + 4.5, innerW * 0.18, 3.5));
        /* 卡下：单选钮（当前选中 = accent 实心 + 底色芯）+ 皮肤名 */
        const QPointF rc(cell.left() + 9, cell.top() + kSkinCardH + kSkinLabelH / 2);
        if (sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.accent);
            p.drawEllipse(rc, 7, 7);
            p.setBrush(s.bg2);
            p.drawEllipse(rc, 2.8, 2.8);
        } else {
            p.setPen(QPen(s.borderStrong, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(rc, 6.25, 6.25);
        }
        DrawEllText(p, skinOptions.value(i), QRectF(cell.left() + 22, cell.top() + kSkinCardH,
                                                    cell.width() - 22, kSkinLabelH),
                    fName, sel ? s.text : s.textDim);
        Hit hg;
        hg.card = ci; hg.row = ri; hg.kind = 16;   /* 皮肤预览卡：kind 14 是分类图标格，不能复用 */
        hg.action = kSkinActBase + i;
        hg.rect = cell;   /* 整卡含卡下名字带都算命中（参照 XjsSetGridAt） */
        m_hits.push_back(hg);
    }
    return;
}

void XjsSettingsWindow::PaintTagRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    QString& tipText = c.tip.text;
    QRectF& tipBox = c.tip.box;
    bool& tipHas = c.tip.has;
    bool& tipDanger = c.tip.danger;
    Hit hit;
    hit.card = ci; hit.row = ri; hit.action = r.action; hit.disabled = r.disabled;
    const auto& list = (r.tagKind == 7) ? blackRules : whiteRules;
    qreal x = rr.left(), ly = rr.top() + 10, lineTop = ly;
    const QFont fPill = App::Get().UiFont(12, QFont::Normal);
    const QFontMetricsF fm(fPill);
    for (int i = 0; i < list.size(); ++i) {
    const qreal tw = fm.horizontalAdvance(list[i].pattern);
    const qreal pw2 = qMax<qreal>(tw + 24 + kTagXZone, 44);
    if (x > rr.left() && x + pw2 > rr.right()) { x = rr.left(); ly += kTagPH + kTagGap; }
    const QRectF pr(x, ly, pw2, kTagPH);
    const bool hot = pr.contains(m_mousePos);
    const bool sel = TagIsSel(r.tagKind, i);
    const bool armed = (m_armKind == r.tagKind && m_armIdx == i);
    p.setPen(QPen(armed ? s.err : (sel ? s.accent : (hot ? s.borderStrong : s.border)), 1));
    p.setBrush(sel ? s.accentSoft : (hot ? s.rowHover : s.panel2));
    p.drawRoundedRect(pr, kTagPH / 2, kTagPH / 2);
    p.setFont(fPill);
    p.setPen(s.text);
    p.drawText(QRectF(pr.left() + 12, pr.top(), pr.width() - 12 - kTagTail, pr.height()),
               Qt::AlignLeft | Qt::AlignVCenter,
               fm.elidedText(list[i].pattern, Qt::ElideRight, pr.width() - 12 - kTagTail));
    /* × 靶区 = 右缘 6 + 20 方块（排版/命中/字形同源） */
    const QRectF xr(pr.right() - kTagXMargin - kTagXZone,
                    pr.center().y() - kTagXZone / 2, kTagXZone, kTagXZone);
    if (armed) {
        p.setPen(Qt::NoPen);
        p.setBrush(s.err);
        p.drawRoundedRect(xr, 6, 6);
        p.setPen(QColor(255, 255, 255));
    } else {
        const bool xHot = hot && xr.contains(m_mousePos);
        p.setPen(xHot ? s.err : (hot ? s.text : s.textFaint));
    }
    p.drawLine(QPointF(xr.center().x() - 4, xr.center().y() - 4),
               QPointF(xr.center().x() + 4, xr.center().y() + 4));
    p.drawLine(QPointF(xr.center().x() + 4, xr.center().y() - 4),
               QPointF(xr.center().x() - 4, xr.center().y() + 4));
    const bool tipMatch = m_tipOn && m_hoverTagKind == r.tagKind && m_hoverTagIdx == i;
    if ((hot && (armed || tipMatch)) || tipMatch) {
        if (armed) {
            tipText = Tr(QStringLiteral("设置.内容搜索限制.确认删除"));
            tipDanger = true;
        } else {
            const ReadRule& rule = list[i];
            tipText = rule.note.isEmpty() ? Tr(QStringLiteral("设置.内容搜索限制.自定义条目"))
                                          : rule.note;
            if (xjs::XjsPathLooksLikePath(rule.pattern))
                tipText += QStringLiteral(" · ") +
                           Tr(QStringLiteral("设置.内容搜索限制.按完整路径"));
            if (r.tagKind == 6 && rule.sizeMB > 0)
                tipText += QStringLiteral(" · ") +
                           Fmt(Tr(QStringLiteral("设置.内容搜索限制.本条上限")),
                               {QString::number(rule.sizeMB)});
        }
        tipBox = pr;
        tipHas = true;
    }
    Hit hp = hit;
    hp.kind = 9;
    hp.tagKind = r.tagKind;
    hp.tagIdx = i;
    hp.rect = QRectF(pr.left(), pr.top(), pr.width() - (kTagXMargin + kTagXZone), pr.height());
    hp.action = (r.tagKind == 7 ? kRuleEditB : kRuleEditW) + i;
    m_hits.push_back(hp);
    Hit hx = hp;
    hx.tagDel = true;
    hx.rect = xr;
    hx.action = (r.tagKind == 7 ? kRuleDelB : kRuleDelW) + i;
    m_hits.push_back(hx);
    x += pw2 + kTagGap;
    lineTop = ly;
    }
    hit.rect = QRectF();
    hit.kind = 5;
}

void XjsSettingsWindow::PaintMarkdownRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    EnsureLicenseMarkdown(rr.width());
    p.save();
    p.setClipRect(rr);
    PaintMarkdownBlock(p, licenseMdLines, licenseMdBgs,
                       rr.left(), rr.top() + 4, rr.width(), rr.bottom());
    p.restore();
    Hit hb;
    hb.card = ci; hb.row = ri; hb.kind = 5;
    m_hits.push_back(hb);
    return;
}

/* 说明块 / 性能统计树共用的标题行 + 行内第二动作按钮（复制/清零等）：命中 kind=2。返回标题右界。 */
qreal XjsSettingsWindow::PaintBlockHeader(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fName = c.fName;
    const QFont& fCtrl = c.fCtrl;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const int ci = c.ci;
    const int ri = c.ri;
    const bool hdrBtn = !r.action2Text.isEmpty();
    qreal titleR = rr.right();
    if (hdrBtn) {
        const QFontMetricsF fm(fCtrl);
        const qreal tw = fm.horizontalAdvance(r.action2Text) + 36;
        const QRectF tr(rr.right() - tw, rr.top() + 2, tw, kCtrlH);
        const bool hot = (int(m_hits.size()) == m_hoverHit);
        p.setPen(QPen(r.danger2 ? s.err : (hot ? s.borderStrong : s.border), 1));
        p.setBrush(hot ? s.rowHover : s.panel2);
        p.drawRoundedRect(tr, kCtrlR, kCtrlR);
        DrawEllText(p, r.action2Text, tr, fCtrl,
                    r.danger2 ? s.err : s.text, Qt::AlignHCenter);
        Hit hb;
        hb.card = ci; hb.row = ri; hb.kind = 2;
        hb.action = r.action2; hb.rect = tr; hb.disabled = r.disabled;
        m_hits.push_back(hb);
        titleR = tr.left() - 10;
    }
    DrawEllText(p, r.title, QRectF(rr.left(), rr.top() + 10, titleR - rr.left(), 22),
                fName, s.text);
    return titleR;
}

void XjsSettingsWindow::PaintHeaderDescRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fDesc = c.fDesc;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const qreal rh = c.rh;
    const int ci = c.ci;
    const int ri = c.ri;
    PaintBlockHeader(c);
    const bool hdrBtn = !r.action2Text.isEmpty();
    p.setFont(fDesc);
    p.setPen(r.warnText ? s.warn : s.textFaint);
    const qreal descTop = rr.top() + (hdrBtn ? 42 : 32);
    p.drawText(QRectF(rr.left(), descTop, rr.width(), rh - (hdrBtn ? 52 : 42)),
               Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, r.desc);
    Hit hb;
    hb.card = ci; hb.row = ri; hb.kind = 5;
    m_hits.push_back(hb);
    return;
}

/* 性能统计明细树（加载/保存/遍历/同步）：
   每行 = 分层导轨/折叠箭头 + 节点名（左）+ 右对齐六列指标（耗时/次数/平均/自身/占父/吞吐）。
   有子节点的行整行可点（kind=17）切换展开；折叠态存 m_perfCollapsed，跨 1s 重建保留。
   树后的附注行（同步：已消费/同步完成/USN 诊断）走分隔线下方换行显示，不混进节点层级。 */
void XjsSettingsWindow::PaintPerfTreeRow(SettingsRowPaint& c) {
    QPainter& p = c.p;
    const Skin& s = c.s;
    const QFont& fDesc = c.fDesc;
    const Row& r = c.r;
    const QRectF& rr = c.rr;
    const qreal rh = c.rh;
    const bool hdrBtn = !r.action2Text.isEmpty();
    const qreal descTop = rr.top() + (hdrBtn ? 42 : 32);
    PaintBlockHeader(c);
    const auto it = m_perfTrees.constFind(r.perfTree);
    if (it == m_perfTrees.constEnd() || it->nodes.isEmpty()) {
        /* 解析不到结构时回落原文块，不丢诊断文本 */
        p.setFont(fDesc);
        p.setPen(s.textFaint);
        p.drawText(QRectF(rr.left(), descTop, rr.width(), rh - (hdrBtn ? 52 : 42)),
                   Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, r.desc);
        Hit hb;
        hb.card = c.ci; hb.row = c.ri; hb.kind = 5;
        m_hits.push_back(hb);
        return;
    }
    const PerfTree& tree = *it;
    const QFont fNode = App::Get().UiFont(11, QFont::Normal);
    const QFont fRoot = App::Get().UiFont(11, QFont::DemiBold);
    const QFont fMetric = App::Get().UiFont(10.5, QFont::Normal);
    const QFontMetricsF fmMetric(fMetric);
    const PerfCols cols = PerfTreeCols(tree);
    qreal y = descTop;

    /* 列头：左「阶段」+ 右侧六列指标名（与数据列同一右对齐网格） */
    {
        p.setFont(fMetric);
        p.setPen(s.textFaint);
        p.drawText(QRectF(rr.left() + 2, y, 120, kPerfTreeHeadH),
                   Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("阶段"));
        qreal right = rr.right();
        for (int k = kPerfTreeCols - 1; k >= 0; --k) {
            QString head = QString::fromUtf8(kPerfTreeColHeads[k]);
            if (k == 5) head += QStringLiteral("/秒");
            p.drawText(QRectF(right - cols.w[k], y, cols.w[k], kPerfTreeHeadH),
                       Qt::AlignRight | Qt::AlignVCenter, head);
            right -= cols.w[k];
        }
        p.setPen(QPen(s.border, 1));
        p.drawLine(QPointF(rr.left(), y + kPerfTreeHeadH - 1),
                   QPointF(rr.right(), y + kPerfTreeHeadH - 1));
        y += kPerfTreeHeadH + 4;
    }

    const qreal base = rr.left() + 2;
    const qreal colsLeft = rr.right() - cols.total;
    for (int idx = 0; idx < tree.nodes.size(); ++idx) {
        if (!PerfNodeVisible(r.perfTree, idx)) continue;
        const PerfNode& n = tree.nodes[idx];
        const qreal rowTop = y;
        const qreal midY = rowTop + kPerfTreeRowH / 2;
        const bool hasKids = n.hasChildren;
        const bool hot = hasKids && (int(m_hits.size()) == m_hoverHit);
        if (hot) {
            p.setPen(Qt::NoPen);
            p.setBrush(s.rowHover);
            p.drawRoundedRect(QRectF(rr.left(), rowTop, rr.width(), kPerfTreeRowH), 6, 6);
        }
        /* 导轨：祖先里仍有后续兄弟的层级画竖线贯通；当前节点画肘线（尾子收口/非尾子贯通） */
        QVector<int> chain;
        for (int a = n.parent; a >= 0; a = tree.nodes[a].parent) chain.prepend(a);
        p.setPen(QPen(s.borderStrong, 1));
        for (int level = 1; level < chain.size(); ++level) {
            if (!tree.nodes[chain.at(level)].last) {
                const qreal gx = base + (level - 1) * kPerfTreeIndent + 6;
                p.drawLine(QPointF(gx, rowTop), QPointF(gx, rowTop + kPerfTreeRowH));
            }
        }
        const qreal contentX = base + n.depth * kPerfTreeIndent;
        if (n.depth > 0) {
            const qreal ex = base + (n.depth - 1) * kPerfTreeIndent + 6;
            if (n.last) {
                p.drawLine(QPointF(ex, rowTop), QPointF(ex, midY));
                p.drawLine(QPointF(ex, midY), QPointF(contentX - 2, midY));
            } else {
                p.drawLine(QPointF(ex, rowTop), QPointF(ex, rowTop + kPerfTreeRowH));
                p.drawLine(QPointF(ex, midY), QPointF(contentX - 2, midY));
            }
        }
        const bool collapsed = m_perfCollapsed.contains(n.key);
        if (hasKids) {
            const qreal ax = contentX + 6;
            QPainterPath tri;
            if (collapsed) {
                tri.moveTo(ax - 2.5, midY - 4);
                tri.lineTo(ax - 2.5, midY + 4);
                tri.lineTo(ax + 3.5, midY);
            } else {
                tri.moveTo(ax - 4, midY - 2.5);
                tri.lineTo(ax + 4, midY - 2.5);
                tri.lineTo(ax, midY + 3.5);
            }
            tri.closeSubpath();
            p.setPen(Qt::NoPen);
            p.setBrush(hot ? s.accent : s.textDim);
            p.drawPath(tri);
        }
        const qreal nameX = contentX + 16;
        const qreal nameW = qMax<qreal>(40, colsLeft - 8 - nameX);
        const QFont& nameFont = (n.depth == 0) ? fRoot : fNode;
        const QString shown = QFontMetricsF(nameFont).elidedText(n.name, Qt::ElideRight, nameW);
        p.setFont(nameFont);
        p.setPen(s.text);
        p.drawText(QRectF(nameX, rowTop, nameW, kPerfTreeRowH),
                   Qt::AlignLeft | Qt::AlignVCenter, shown);
        /* 六列指标：右对齐，列宽按全树（含折叠子节点）最大字宽算好，折叠不影响列位置 */
        const QString vals[kPerfTreeCols] = {n.timeText, n.countText, n.avgText,
                                             n.selfText, n.pctText, n.thrText};
        qreal right = rr.right();
        p.setFont(fMetric);
        for (int k = kPerfTreeCols - 1; k >= 0; --k) {
            p.setPen(k == 0 ? s.text : s.textDim);
            p.drawText(QRectF(right - cols.w[k], rowTop, cols.w[k], kPerfTreeRowH),
                       Qt::AlignRight | Qt::AlignVCenter, vals[k]);
            right -= cols.w[k];
        }
        if (hasKids) {
            Hit hit;
            hit.rect = QRectF(rr.left(), rowTop, rr.width(), kPerfTreeRowH);
            hit.kind = 17;
            hit.perfArea = r.perfTree;
            hit.perfNode = idx;
            hit.card = c.ci;
            hit.row = c.ri;
            m_hits.push_back(hit);
        }
        y += kPerfTreeRowH;
    }

    if (!tree.extras.isEmpty()) {
        const qreal lineY = y + 8;
        p.setPen(QPen(s.border, 1));
        p.drawLine(QPointF(rr.left(), lineY), QPointF(rr.right(), lineY));
        y = lineY + 7;
        const qreal w = qMax<qreal>(60, rr.width() - 4);
        p.setFont(fMetric);
        p.setPen(s.textDim);
        for (const QString& line : tree.extras) {
            const qreal lh = qMax<qreal>(16, fmMetric.boundingRect(QRectF(0, 0, w, 100000),
                                                                   Qt::TextWordWrap, line).height());
            p.drawText(QRectF(rr.left() + 2, y, w, lh),
                       Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, line);
            y += lh + 3;
        }
    }
}

void XjsSettingsWindow::PaintOverlays(QPainter& p, const Skin& s, qreal w, qreal h, qreal sideW,
                                      const SettingsPaintTip& tip) {
    const QString& tipText = tip.text;
    const QRectF& tipBox = tip.box;
    const bool tipHas = tip.has;
    const bool tipDanger = tip.danger;
    const qreal cx0 = sideW + 24;
    const qreal cx1 = w - 28;
    /* 药丸悬停说明气泡（停 450ms 才亮；胶囊是 panel2 底+描边，气泡走浮层底+投影、不描边） */
    if (tipHas && !tipText.isEmpty()) {
        const QFont tf = App::Get().UiFont(12, QFont::Normal);
        const QFontMetricsF fm(tf);
        const qreal maxW = qMax<qreal>(80, cx1 - cx0 - 12 - 22);
        const QString txt = fm.elidedText(tipText, Qt::ElideRight, maxW);
        const qreal bw = qMin<qreal>(fm.horizontalAdvance(txt) + 22, maxW + 22), bh = 26;
        const qreal bx = qMin(qMax(tipBox.left(), cx0 + 6), qMax(cx1 - 6 - bw, cx0 + 6));
        qreal by = tipBox.top() - bh - 6;
        if (by < 0) by = tipBox.bottom() + 6;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 150));
        p.drawRoundedRect(QRectF(bx + 2, by + 3, bw, bh), 7, 7);
        p.setBrush(s.menuBg);
        p.drawRoundedRect(QRectF(bx, by, bw, bh), 7, 7);
        p.setFont(tf);
        p.setPen(tipDanger ? s.err : s.text);
        p.drawText(QRectF(bx + 11, by, bw - 22, bh), Qt::AlignCenter, txt);
    }

    /* 右缘滚动条（几何与命中/拖动同源） */
    qreal thumbY = 0, thumbH = 0, maxScroll = 0;
    if (SettingsScrollBarGeom(h, m_contentH, m_scroll, &thumbY, &thumbH, &maxScroll)) {
        (void)maxScroll;
        p.setPen(Qt::NoPen);
        p.setBrush(m_sbDrag ? s.accent : s.borderStrong);
        p.drawRoundedRect(QRectF(w - 7, thumbY, 4, thumbH), 2, 2);
    }

    /* 设置窗提示（保存/校验结果），底部居中短时停留 */
    if (!m_toast.isEmpty()) {
        const QFont tf = App::Get().UiFont(12, QFont::Normal);
        const QFontMetricsF fm(tf);
        const qreal tw = qMin<qreal>(w - sideW - 80, fm.horizontalAdvance(m_toast) + 36);
        const QRectF tr(sideW + (w - sideW - tw) / 2, h - 58, tw, 34);
        p.setPen(QPen(m_toastErr ? s.err : s.accent, 1));
        p.setBrush(s.panel2);
        p.drawRoundedRect(tr, 10, 10);
        DrawEllText(p, m_toast, tr.adjusted(12, 0, -12, 0), tf,
                    m_toastErr ? s.err : s.text, Qt::AlignHCenter);
    }

    /* 内容搜索限制规则编辑子窗：画在设置窗之上（自绘卡片，遮罩 + 居中） */
    AskRender(p);
    RuleRender(p);
    RebuildRender(p);
}


} // namespace xjs


/* ---------------- 设置页构建：按类别拆分（每页一个方法） ---------------- */
namespace xjs {

void XjsSettingsWindow::BuildBasicPages() {
    switch (m_cat) {
    case 1: {   /* 使用说明：6 个页签 + md 文档 */
        LoadGuide();
        break;
    }
    }
}

void XjsSettingsWindow::BuildWindowAppearancePages() {
    switch (m_cat) {
    case 2: {   /* 窗口：身份 / 行为 / 界面元素 / 新建窗口 四卡（与现有版 SC_WIN 同序） */
        Card c; c.title = Tr(QStringLiteral("设置分类.窗口"));
        const QStringList names = m_host ? m_host->ProfileNamesList() : QStringList();
        const int ownIdx = m_host ? m_host->ProfileIndexOfIdValue(m_host->ProfileId()) : -1;
        const QString ownName = names.value(ownIdx, QStringLiteral("默认窗口"));
        const bool fixedName = (ownIdx == 0 || ownIdx < 0);
        Row nameRow;
        nameRow.kind = fixedName ? 3 : 2;
        nameRow.title = fixedName ? Tr(QStringLiteral("通用词.默认窗口")) : ownName;
        nameRow.desc = fixedName ? Tr(QStringLiteral("设置.窗口.主窗名说明"))
                                 : Tr(QStringLiteral("设置.窗口.窗口名称.说明"));
        nameRow.value = fixedName ? QString() : Tr(QStringLiteral("右键菜单.重命名"));
        nameRow.action = fixedName ? 0 : 1440 + ownIdx;
        AddRow(c, nameRow);
        const bool hkBad = !captureHotkey && hotkeyVk > 0 &&
                           (hotkeyWarn || (m_host && m_host->HotkeyManaged() &&
                                           !m_host->HotkeyActive()));
        AddRow(c, {1, Tr(QStringLiteral("设置.窗口.全局快捷键")),
                   hkBad ? Tr(QStringLiteral("设置.窗口.快捷键占用说明"))
                         : Tr(QStringLiteral("设置.窗口.快捷键说明")),
                   captureHotkey ? Tr(QStringLiteral("设置.窗口.录制占位"))
                                 : hotkey + (hkBad ? Tr(QStringLiteral("通用词.未生效")) : QString()),
                   {}, 34, false, false, false});
        m_cards.push_back(c);

        Card b; b.title = Tr(QStringLiteral("设置分类.窗口行为"));
        AddRow(b, {1, Tr(QStringLiteral("设置.窗口.失焦行为")),
                   Tr(QStringLiteral("设置.窗口.失焦行为.说明")),
                   focusAction == 1 ? Tr(QStringLiteral("通用词.关闭窗口")) : Tr(QStringLiteral("通用词.无")),
                   {Tr(QStringLiteral("通用词.无")), Tr(QStringLiteral("通用词.关闭窗口"))},
                   35, false, false, false});
        AddRow(b, {0, Tr(QStringLiteral("设置.窗口.搜索框拖窗")),
                   Tr(QStringLiteral("设置.窗口.搜索框拖窗.说明")),
                   QString(), {}, 52, searchDragWindow, false, false});
        AddRow(b, {0, Tr(QStringLiteral("设置.窗口.失焦暗化")),
                   Tr(QStringLiteral("设置.窗口.失焦暗化.说明")),
                   QString(), {}, 51, dimInactive, false, false});
        /* 出现位置（每窗）：预览网格三行 —— -1=之前的位置/跟随鼠标，0/1=主屏与鼠标所在屏幕五落点。
           与参照 SC_WIN 的 GRID_APPEAR 同序；一行一个动作组，格内 action = 380 + 档位值。 */
        {
            Row gr;
            gr.kind = 7;
            gr.title = Tr(QStringLiteral("设置.窗口.出现位置"));
            gr.desc = Tr(QStringLiteral("设置.窗口.出现位置.说明"));
            gr.action = kAppearActBase;
            gr.gridArg = -1;
            AddRow(b, gr);
            Row g0 = gr;
            g0.title = Tr(QStringLiteral("位置.主屏"));
            g0.desc.clear();
            g0.gridArg = 0;
            AddRow(b, g0);
            Row g1 = g0;
            g1.title = Tr(QStringLiteral("位置.鼠标所在屏幕"));
            g1.gridArg = 1;
            AddRow(b, g1);
        }
#if !defined(Q_OS_MACOS)
        /* macOS 没有“每窗任务栏按钮”这个概念，Dock 图标是应用级的；
           这一行在 mac 上不出现，避免开关看着能动、实际无效果。 */
        AddRow(b, {0, Tr(QStringLiteral("设置.窗口.任务栏图标")),
                   Tr(QStringLiteral("设置.窗口.任务栏图标.说明")),
                   QString(), {}, 39, taskbarIcon, false, false});
#endif
        m_cards.push_back(b);

        Card e; e.title = Tr(QStringLiteral("设置分类.界面元素"));
        {
            Row cs;
            cs.kind = 1;
            cs.title = Tr(QStringLiteral("设置.窗口.控制按钮"));
            cs.desc = Tr(QStringLiteral("设置.窗口.控制按钮.说明"));
            cs.options = QStringList{
                Tr(QStringLiteral("设置.窗口.控制按钮.不显示")),
                Tr(QStringLiteral("设置.窗口.控制按钮.自动")),
                Tr(QStringLiteral("设置.窗口.控制按钮.Win")),
                Tr(QStringLiteral("设置.窗口.控制按钮.Mac")),
            };
            cs.value = cs.options[qBound(0, ctrlStyle, 3)];
            cs.action = 37;
            AddRow(e, cs);
        }
        AddRow(e, {0, Tr(QStringLiteral("设置.窗口.显示置顶")),
                   Tr(QStringLiteral("设置.窗口.显示置顶.说明")),
                   QString(), {}, 53, showPin, false, false});
        Row fr;
        fr.kind = 16;
        fr.title = Tr(QStringLiteral("设置.窗口.筛选框位置"));
        fr.desc = Tr(QStringLiteral("设置.窗口.筛选框位置.说明"));
        fr.action = kFilterModeActBase;
        AddRow(e, fr);
        AddRow(e, {0, Tr(QStringLiteral("设置.窗口.极简控制菜单")),
                   Tr(QStringLiteral("设置.窗口.极简控制菜单.说明")),
                   QString(), {}, 38, minimalCtrl, false, false});
        AddRow(e, {0, Tr(QStringLiteral("设置.窗口.显示状态栏")),
                   Tr(QStringLiteral("设置.窗口.显示状态栏.说明")),
                   QString(), {}, 5, showStatus, false, false});
        AddRow(e, {0, Tr(QStringLiteral("设置.窗口.显示侧栏")),
                   Tr(QStringLiteral("设置.窗口.显示侧栏.说明")),
                   QString(), {}, 4, showSidebar, false, false});
        m_cards.push_back(e);

        Card n; n.title = Tr(QStringLiteral("设置分类.新建窗口"));
        const int cf = qBound(0, createFill, 2);
        QStringList fillOpts{Tr(QStringLiteral("通用词.清空")), Tr(QStringLiteral("通用词.指定关键词")),
                             Tr(QStringLiteral("通用词.上一次搜索的词"))};
        AddRow(n, {1, Tr(QStringLiteral("设置.新建窗口.初始搜索词")),
                   Tr(QStringLiteral("设置.新建窗口.初始搜索词.说明")),
                   fillOpts[cf], fillOpts, 46, false, false, false});
        AddRow(n, {2, Tr(QStringLiteral("设置.新建窗口.指定关键词")),
                   Tr(QStringLiteral("设置.新建窗口.指定关键词.说明")),
                   Tr(QStringLiteral("通用词.修改")), {}, 47, false, false, createFill != 1});
        m_cards.push_back(n);
        break;
    }
    case 3: {   /* 外观（参照 SC_APPEAR：卡「外观」= 界面语言 + 界面缩放两行，主题皮肤独立成卡） */
        Card c; c.title = Tr(QStringLiteral("设置分类.外观"));
        QStringList langs;
        for (const QString& code : languageOptions) langs << LangName(code);
        AddRow(c, {1, QStringLiteral("界面语言"),
                   QStringLiteral("选择本窗口的界面显示语言 (简体中文/繁體中文/English/한국어/ไทย/Bahasa Melayu); 「自动」按系统语言判断 (台/港/澳系统为繁体, 其余中文系统为简体), 其它语言系统显示英语。各窗口独立设置, 切换后立即生效"),
                   LangName(language), langs, 30, false, false, false});
        QStringList zoomOpts;
        for (int z = 50; z <= 200; z += 10) zoomOpts << QString::number(z) + QLatin1Char('%');
        AddRow(c, {1, QStringLiteral("界面缩放"),
                   QStringLiteral("把本窗口的界面整体放大或缩小（50%–200%，步进 10%）；也可用 Ctrl+= / Ctrl+- / Ctrl+0 快捷调整，设置随本窗口档案保存"),
                   QString::number(uiZoom * 10) + QLatin1Char('%'), zoomOpts,
                   31, false, false, false});
        m_cards.push_back(c);
        /* 主题皮肤（每窗）：预览网格 —— 每套皮肤一张迷你窗样卡（卡内配色取自被预览那套皮肤），
           点卡片直换不开菜单（参照 2026-10-26 用户口径替代下拉：名字清单看不出长相，挨个换才知哪套顺眼）。
           逐套现解析配色快照（参照 XjsSetGridCells「逐套现解析, 不碰 g_skin」），解析失败兜底当前配色；
           空清单不建网格，画「无皮肤」信息行（参照 SC_APPEAR else 分支）。 */
        m_skinPals.clear();
        for (const QString& n : skinOptions) {
            const QString sp = FindSkinFile(n);
            Skin pal;
            if (!sp.isEmpty() && LoadSkin(sp, &pal, nullptr)) m_skinPals.push_back(pal);
            else m_skinPals.push_back(App::Get().skin);
        }
        Card sk; sk.title = Tr(QStringLiteral("设置.外观.主题皮肤"));
        if (!skinOptions.isEmpty()) {
            Row g;
            g.kind = 10;
            g.action = kSkinActBase;
            AddRow(sk, g);
        } else {
            AddRow(sk, {3, Tr(QStringLiteral("设置.外观.无皮肤")),
                        Tr(QStringLiteral("设置.外观.无皮肤.说明")), QString(), {}, 0, false, false, false});
        }
        m_cards.push_back(sk);
        break;
    }
    }
}

void XjsSettingsWindow::BuildListSearchPages() {
    switch (m_cat) {
    case 4: {   /* 列表（参照 SC_LIST 行序：默认排序→默认选中→时间→预览→容量条→悬停高亮→悬停残影→视图） */
        Card c; c.title = Tr(QStringLiteral("设置分类.列表"));
        const AppWindowConfig& wcfg = m_host ? m_host->Cfg() : App::Get().winCfg;
        {
            QStringList sortOpts;
            for (const SortPreset& p : kSortPresets) sortOpts << Tr(QString::fromUtf8(p.label));
            const int si = DefaultSortPresetIndex(wcfg);
            const QString sortVal = si >= 0 ? sortOpts[si] : Tr(QStringLiteral("通用词.自定义"));
            AddRow(c, {1, Tr(QStringLiteral("设置.列表.默认排序")),
                       Tr(QStringLiteral("设置.列表.默认排序.说明")), sortVal, sortOpts,
                       70, false, false, false});
        }
        AddRow(c, {1, Tr(QStringLiteral("设置.列表.默认选中")),
                   Tr(QStringLiteral("设置.列表.默认选中.说明")),
                   defaultSel == 1 ? Tr(QStringLiteral("通用词.自动选中"))
                                   : Tr(QStringLiteral("通用词.不自动选中")),
                   {Tr(QStringLiteral("通用词.不自动选中")), Tr(QStringLiteral("通用词.自动选中"))},
                   71, false, false, false});
        {
            /* 时间显示方式（每窗三档预览网格，参照 GRID_TIME：196×100 卡，三行真实时间样张） */
            Row time;
            time.kind = 14;
            time.action = kTimeActBase;
            time.title = Tr(QStringLiteral("设置.列表.时间显示方式"));
            time.desc = Tr(QStringLiteral("设置.列表.时间显示方式.说明"));
            AddRow(c, time);
        }
        AddRow(c, {0, Tr(QStringLiteral("菜单.预览面板")),
                   Tr(QStringLiteral("设置.列表.预览面板.说明")),
                   QString(), {}, 1, preview, false, false});
        {
            /* 驱动器容量条（每窗三档预览网格，参照 GRID_DRIVE） */
            Row drive;
            drive.kind = 12;
            drive.action = kDriveActBase;
            drive.title = Tr(QStringLiteral("设置.列表.驱动器容量条"));
            drive.desc = Tr(QStringLiteral("设置.列表.驱动器容量条.说明"));
            AddRow(c, drive);
        }
        AddRow(c, {0, Tr(QStringLiteral("设置.列表.悬停高亮")),
                   Tr(QStringLiteral("设置.列表.悬停高亮.说明")),
                   QString(), {}, 9, rowHover, false, false});
        AddRow(c, {0, Tr(QStringLiteral("设置.列表.悬停残影")),
                   Tr(QStringLiteral("设置.列表.悬停残影.说明")),
                   QString(), {}, 10, rowHoverFade, false, rowHover});
        {
            /* 视图模式（每窗五档预览网格，参照 GRID_VIEW：150×128 卡，卡内是五档行高样张） */
            Row view;
            view.kind = 15;
            view.action = kViewActBase;
            view.title = Tr(QStringLiteral("菜单.视图"));
            AddRow(c, view);
        }
        AddRow(c, {0, Tr(QStringLiteral("设置.列表.原生右键菜单")),
                   Tr(QStringLiteral("设置.列表.原生右键菜单.说明")),
                   QString(), {}, 54, nativeCtxMenu, false, false});
        m_cards.push_back(c);
        break;
    }
    case 5: {   /* 搜索匹配 */
        Card c; c.title = QStringLiteral("搜索匹配");
        AddRow(c, {0, QStringLiteral("空词显示全部"), QStringLiteral("搜索词为空时显示所有文件"),
                   QString(), {}, 60, emptyShowsAll, false, false});
        AddRow(c, {0, QStringLiteral("区分大小写"), QStringLiteral("英文匹配区分大小写"),
                   QString(), {}, 13, caseSensitive, false, false});
        AddRow(c, {0, QStringLiteral("支持全拼"), QStringLiteral("输入完整拼音匹配中文文件名"),
                   QString(), {}, 15, fullPinyin, false, false});
        AddRow(c, {0, QStringLiteral("支持首拼"), QStringLiteral("输入拼音首字母匹配中文文件名"),
                   QString(), {}, 16, initialPinyin, false, false});
        AddRow(c, {0, QStringLiteral("拼音整字匹配"), QStringLiteral("拼音与汉字按整字对齐匹配"),
                   QString(), {}, 61, pinyinExact, false, false});
        AddRow(c, {0, QStringLiteral("问号通配符"), QStringLiteral("输入 ? 匹配单个字符"),
                   QString(), {}, 62, question, false, false});
        AddRow(c, {0, QStringLiteral("星号通配符"), QStringLiteral("输入 * 匹配任意多个字符"),
                   QString(), {}, 63, star, false, false});
        AddRow(c, {0, QStringLiteral("匹配全角"), QStringLiteral("全角/半角字符等价"),
                   QString(), {}, 17, fullWidth, false, false});
        AddRow(c, {0, QStringLiteral("简繁互搜"), QStringLiteral("简体与繁体字形互认"),
                   QString(), {}, 14, simpTrad, false, false});
        AddRow(c, {0, QStringLiteral("英文混合缩写"), QStringLiteral("英文大小写混写/缩写匹配"),
                   QString(), {}, 64, englishAbbr, false, false});
        AddRow(c, {1, QStringLiteral("同音别字容错"), QStringLiteral("允许同音、近音字命中，减少漏搜"),
                   homophone == 1 ? QStringLiteral("全部启用") : homophone == 2 ? QStringLiteral("无准确结果时启用")
                                                                              : QStringLiteral("禁用"),
                   {QStringLiteral("禁用"), QStringLiteral("全部启用"), QStringLiteral("无准确结果时启用")},
                   12, false, false, false});
        m_cards.push_back(c);

        Card sc; sc.title = QStringLiteral("搜索范围");
        AddRow(sc, {0, QStringLiteral("启用"), QStringLiteral("只在下列目录内搜索；关闭则不限定范围"),
                   QString(), {}, 65, scopeOn, false, false});
        AddRow(sc, {2, QStringLiteral("添加目录"), QStringLiteral("把文件夹加入白名单（可添加多个）"),
                   QStringLiteral("选择目录"), {}, 66, false, false, false});
        if (scopePaths.isEmpty()) {
            AddRow(sc, {3, QStringLiteral("尚未设置"), QStringLiteral("启用后若未添加目录，仍按全库搜索"),
                       QStringLiteral("—"), {}, 0, false, false, true});
        } else {
            for (int i = 0; i < scopePaths.size(); ++i) {
                const bool rec = i < scopeRec.size() ? scopeRec[i] : true;
                AddRow(sc, {2, scopePaths[i], QString(),
                            rec ? QStringLiteral("递归子目录") : QStringLiteral("仅本层"),
                            {}, 100 + i, false, false, false, 120 + i, QStringLiteral("删除")});
            }
        }
        m_cards.push_back(sc);
        break;
    }
    case 6: {   /* 打开 */
        Card c; c.title = QStringLiteral("打开");
        AddRow(c, {1, QStringLiteral("鼠标打开方式"), QStringLiteral("单击文件即打开；Ctrl/Shift 点击仍为多选"),
                   mouseOpen == 1 ? QStringLiteral("单击打开") : QStringLiteral("双击打开"),
                   {QStringLiteral("双击打开"), QStringLiteral("单击打开")}, 21, false, false, false});
        AddRow(c, {0, QStringLiteral("打开后隐藏窗口"), QStringLiteral("打开文件后隐藏窗口，结果保留，可用托盘/快捷键唤出"),
                   QString(), {}, 18, openHide, false, false});
        AddRow(c, {0, QStringLiteral("后台打开文件"), QStringLiteral("在后台执行打开操作，关联程序启动较慢时搜索窗也不卡住"),
                   QString(), {}, 19, asyncOpen, false, false});
#if defined(Q_OS_WIN)
        AddRow(c, {0, QStringLiteral("以管理员权限打开"), QStringLiteral("开启后打开的文件/程序也以管理员权限运行"),
                   QString(), {}, 20, elevation, false, false});
#endif
        QStringList openScoreOptions;
        for (int i = 0; i < kOpenScoreRateCount; ++i) {
            const int rate = kOpenScoreRates[i];
            openScoreOptions << (rate <= 0
                ? QStringLiteral("禁用")
                : Fmt(Tr(QStringLiteral("设置.打开.增加N分")), {QString::number(rate)}));
        }
        AddRow(c, {1, QStringLiteral("打开文件增加评分"), QStringLiteral("每打开一次按所选项加分；评分为默认排序依据"),
                   openScore <= 0 ? QStringLiteral("禁用") : Fmt(Tr(QStringLiteral("设置.打开.增加N分")),
                                                               {QString::number(openScore)}),
                   openScoreOptions, 45, false, false, false});
        m_cards.push_back(c);
        break;
    }
    case 7: {   /* 窗口管理：只列档案（新建走 ☰ 菜单/ Ctrl+N，与现有版一致） */
        Card c; c.title = Tr(QStringLiteral("设置分类.窗口管理"));
        const QStringList names = m_host ? m_host->ProfileNamesList() : QStringList();
        for (int i = 0; i < names.size() && i < 200; ++i) {
            const bool open = m_host && m_host->ProfileOpened(i);
            Row r;
            r.title = names[i];
            if (i == 0) {
                /* 主档：固定名称、无行尾控件（与现有版 CT_INFO 同义） */
                r.kind = 3;
                r.desc = Tr(QStringLiteral("设置.窗口管理.打开中")) +
                         Tr(QStringLiteral("设置.窗口管理.主窗后缀"));
            } else {
                r.kind = 2;
                r.value = Tr(QStringLiteral("右键菜单.重命名"));
                r.action = 1440 + i;          /* 段宽 200，与现有版 ACT_WINGM_REN 同基址 */
                r.action2 = 1700 + i;         /* 与现有版 ACT_WINGM_DEL 同基址 */
                r.action2Text = Tr(QStringLiteral("通用词.删除"));
                r.danger2 = true;
                r.desc = open ? Tr(QStringLiteral("设置.窗口管理.打开中"))
                              : Tr(QStringLiteral("设置.窗口管理.未打开"));
                const int hkVk = m_host ? m_host->ProfileHotkeyVkValue(i) : 0;
                if (hkVk)
                    r.desc += Tr(QStringLiteral("设置.窗口管理.快捷键前缀")) +
                              HotkeyText(m_host ? m_host->ProfileHotkeyModValue(i) : 0, hkVk);
            }
            AddRow(c, r);
        }
        if (names.isEmpty())
            AddRow(c, {5, Tr(QStringLiteral("设置.窗口管理.空标题")),
                       Tr(QStringLiteral("设置.窗口管理.空说明")), 0, {}, 0, false, false});
        m_cards.push_back(c);
        break;
    }
    case 8: {   /* 索引 */
        Card c; c.title = Tr(QStringLiteral("设置.索引.数据库"));
        AddRow(c, {3, Tr(QStringLiteral("设置.索引.数据库副本")),
                   Tr(QStringLiteral("设置.索引.数据库副本.说明")),
                   DbPath()});
        AddRow(c, {3, Tr(QStringLiteral("设置.索引.索引文件数")),
                   Tr(QStringLiteral("设置.索引.索引文件数.说明")),
                   QString::number(Eng().FileCount())});
        QStringList fields;
        auto fieldLabel = [](const QString& f) -> QString {
            static const QHash<QString, QString> keys = {
                {QStringLiteral("文件名索引"), QStringLiteral("设置.索引.字段.文件名索引")},
                {QStringLiteral("父索引"), QStringLiteral("设置.索引.字段.父索引")},
                {QStringLiteral("文件类型"), QStringLiteral("设置.索引.字段.文件类型")},
                {QStringLiteral("文件编号"), QStringLiteral("设置.索引.字段.文件编号")},
                {QStringLiteral("文件评分"), QStringLiteral("列.评分")},
                {QStringLiteral("文件大小"), QStringLiteral("列.大小")},
                {QStringLiteral("修改时间"), QStringLiteral("列.修改时间")},
                {QStringLiteral("别名"), QStringLiteral("列.别名")},
            };
            const auto it = keys.constFind(f);
            return it == keys.constEnd() ? f : Tr(it.value());
        };
        for (const QJsonValue& v : QJsonDocument::fromJson(Eng().FieldsJson().toUtf8()).array())
            fields << fieldLabel(v.toString());
        AddRow(c, {3, Tr(QStringLiteral("设置.索引.已开启字段")),
                   Tr(QStringLiteral("设置.索引.已开启字段.说明")),
                   fields.isEmpty() ? Tr(QStringLiteral("设置.索引.未加载"))
                                    : fields.join(Tr(QStringLiteral("设置.索引.字段分隔")))});
        AddRow(c, {2, Tr(QStringLiteral("设置.数据维护.重建索引")),
                   Tr(QStringLiteral("设置.数据维护.重建索引.说明")),
                   Tr(QStringLiteral("重建.重建按钮")), {}, kRebuildAct, false, false});
        m_cards.push_back(c);

        /* 索引排除：引擎自带排除目录（属性表持久化，同步/扫描/重扫共用）。
           添加会立即删除该目录子树的已有索引，所以必须先过危险确认；移除只恢复“以后可入库”。 */
        Card ec; ec.title = Tr(QStringLiteral("设置.索引.排除目录"));
        Row excludeIntro;
        excludeIntro.kind = 5;
        excludeIntro.title = Tr(QStringLiteral("设置.索引.排除目录.标题"));
        excludeIntro.desc = Tr(QStringLiteral("设置.索引.排除目录.说明"));
        excludeIntro.block = true;
        AddRow(ec, excludeIntro);
        AddRow(ec, {2, Tr(QStringLiteral("设置.索引.排除目录.添加")),
                    Tr(QStringLiteral("设置.索引.排除目录.添加.说明")),
                    Tr(QStringLiteral("设置.索引.排除目录.选择")), {}, kExcludeAddAct, false, false});
        const QStringList 排除目录 = Eng().ExcludedDirs();
        excludeKeys = 排除目录;
        if (排除目录.isEmpty()) {
            AddRow(ec, {3, Tr(QStringLiteral("设置.索引.排除目录.空")),
                        Tr(QStringLiteral("设置.索引.排除目录.空.说明")), QString()});
        } else {
            for (int i = 0; i < 排除目录.size() && i < kExcludeRemoveActW; ++i) {
                Row r;
                r.kind = 3;
                r.title = 排除目录[i];
                r.desc = Tr(QStringLiteral("设置.索引.排除目录.行说明"));
                r.action2 = kExcludeRemoveActBase + i;
                r.action2Text = Tr(QStringLiteral("设置.索引.排除目录.取消排除"));
                AddRow(ec, r);
            }
        }
        m_cards.push_back(ec);

        /* 磁盘变化：总开关控制引擎监视；三个策略决定宿主收到 18/17 后做什么。
           关总开关时子项禁用（灰显不响应），避免“开着策略却没监视”的误导。 */
        Card dc; dc.title = Tr(QStringLiteral("设置.索引.盘变化"));
        AddRow(dc, {0, Tr(QStringLiteral("设置.索引.盘变化.监视")),
                    Tr(QStringLiteral("设置.索引.盘变化.监视.说明")),
                    QString(), {}, 7601, driveWatch});
        AddRow(dc, {0, Tr(QStringLiteral("设置.索引.盘变化.移除索引")),
                    Tr(QStringLiteral("设置.索引.盘变化.移除索引.说明")),
                    QString(), {}, 7602, driveRemoveIndex, false, !driveWatch});
        AddRow(dc, {0, Tr(QStringLiteral("设置.索引.盘变化.U盘遍历")),
                    Tr(QStringLiteral("设置.索引.盘变化.U盘遍历.说明")),
                    QString(), {}, 7603, driveScanUsb, false, !driveWatch});
        AddRow(dc, {0, Tr(QStringLiteral("设置.索引.盘变化.固定盘遍历")),
                    Tr(QStringLiteral("设置.索引.盘变化.固定盘遍历.说明")),
                    QString(), {}, 7604, driveScanFixed, false, !driveWatch});
        m_cards.push_back(dc);

        /* 按盘索引与同步：列表来自引擎库内盘符表（含已关闭的盘），逐盘开关写引擎。
           关闭只停监听并保留索引/USN 断点；每行右侧是开关 + 重建 + 移除，
           危险操作先确认，避免把“移除索引”误当“删除文件”。 */
        Card sc; sc.title = Tr(QStringLiteral("设置.索引.同步文件"));
        syncDriveKeys.clear();
        const QStringList 同步盘 = Eng().SyncDriveList();
        QHash<QString, QJsonObject> 同步状态表;
        for (const QJsonValue& v : Eng().SyncDriveStatusList()) {
            const QJsonObject o = v.toObject();
            const QString 键 = o.value(QStringLiteral("盘符")).toString();
            if (!键.isEmpty()) 同步状态表.insert(键, o);
        }
        bool 有同步权限问题 = false;
        bool 有同步待补齐 = false;
        for (auto it = 同步状态表.constBegin(); it != 同步状态表.constEnd(); ++it) {
            if (it.value().value(QStringLiteral("权限不足")).toBool()) 有同步权限问题 = true;
            if (it.value().value(QStringLiteral("待补齐")).toBool()) 有同步待补齐 = true;
        }
        if (有同步权限问题 || 有同步待补齐) {
            Row warn;
            warn.kind = 5;
            warn.block = true;
            warn.warnText = true;
            warn.title = Tr(QStringLiteral("设置.索引.同步文件.提醒"));
            if (有同步权限问题 && 有同步待补齐) {
                warn.desc = Tr(QStringLiteral("设置.索引.同步文件.提醒.说明"));
            } else if (有同步权限问题) {
                warn.desc = Tr(QStringLiteral("设置.索引.同步文件.权限警告.说明"));
            } else {
                warn.desc = Tr(QStringLiteral("设置.索引.同步文件.提醒.待补齐说明"));
            }
            AddRow(sc, warn);
        }
        if (有同步权限问题) {
            Row admin;
            admin.kind = 2;
            admin.title = Tr(QStringLiteral("设置.索引.同步文件.以管理员重启"));
            admin.desc = Tr(QStringLiteral("设置.索引.同步文件.以管理员重启.说明"));
            admin.value = Tr(QStringLiteral("设置.索引.同步文件.以管理员重启.按钮"));
            admin.action = kSyncAdminRestartAct;
            AddRow(sc, admin);
        }
        {
            Row refresh;
            refresh.kind = 2;
            refresh.title = Tr(QStringLiteral("设置.索引.同步文件.刷新"));
            refresh.desc = Tr(QStringLiteral("设置.索引.同步文件.刷新.说明"));
            refresh.value = Tr(QStringLiteral("设置.索引.同步文件.刷新.按钮"));
            refresh.action = kSyncRefreshAct;
            AddRow(sc, refresh);
        }
        if (同步盘.isEmpty()) {
            AddRow(sc, {3, Tr(QStringLiteral("设置.索引.同步文件.空")),
                        Tr(QStringLiteral("设置.索引.同步文件.空.说明")), QString()});
        } else {
            Row intro;
            intro.kind = 5;
            intro.block = true;
            intro.title = Tr(QStringLiteral("设置.索引.同步文件.盘说明标题"));
            intro.desc = Tr(QStringLiteral("设置.索引.同步文件.盘说明"));
            AddRow(sc, intro);

            auto 类型名 = [](const QJsonObject& o) -> QString {
                const bool 目录 = o.value(QStringLiteral("目录")).toBool();
                QString 基础;
                switch (o.value(QStringLiteral("盘类型")).toInt()) {
                case 2: 基础 = Tr(QStringLiteral("设置.索引.同步文件.类型.可移动盘")); break;
                case 3: 基础 = Tr(QStringLiteral("设置.索引.同步文件.类型.固定盘")); break;
                case 4: 基础 = Tr(QStringLiteral("设置.索引.同步文件.类型.网络盘")); break;
                case 5: 基础 = Tr(QStringLiteral("设置.索引.同步文件.类型.光驱")); break;
                case 6: 基础 = Tr(QStringLiteral("设置.索引.同步文件.类型.内存盘")); break;
                default: 基础 = Tr(QStringLiteral("设置.索引.同步文件.类型.未知")); break;
                }
                return 目录 ? Fmt(Tr(QStringLiteral("设置.索引.同步文件.类型.目录")), {基础}) : 基础;
            };
            auto 监听名 = [](const QJsonObject& o) -> QString {
                switch (o.value(QStringLiteral("监听")).toInt()) {
                case 1: return Tr(QStringLiteral("设置.索引.同步文件.监听.USN"));
                case 2: return Tr(QStringLiteral("设置.索引.同步文件.监听.目录"));
                case 3: return Tr(QStringLiteral("设置.索引.同步文件.监听.USN回退"));
                default: return Tr(QStringLiteral("设置.索引.同步文件.监听.无"));
                }
            };
            for (const QString& 盘 : 同步盘) {
                if (syncDriveKeys.size() >= 64) break;
                syncDriveKeys.push_back(盘);
                const int 下标 = int(syncDriveKeys.size()) - 1;
                const QJsonObject o = 同步状态表.value(盘);
                const bool 权限不足 = o.value(QStringLiteral("权限不足")).toBool();
                const bool 待补齐 = o.value(QStringLiteral("待补齐")).toBool(false);
                const bool 活动 = o.value(QStringLiteral("活动")).toBool(true);
                const bool 运行 = o.value(QStringLiteral("运行")).toBool(true);
                const int 监听 = o.value(QStringLiteral("监听")).toInt(1);
                const int 断点 = o.value(QStringLiteral("断点")).toInt(0);
                const int USN错误码 = o.value(QStringLiteral("USN错误码")).toInt(0);
                const bool 自动同步 = Eng().SyncDriveAuto(盘);
                const bool 忙碌 = Eng().Scanning() || Eng().Loading();

                QString 标题 = 盘 + QStringLiteral(" · ") + 类型名(o);
                QString 状态行 = 监听名(o);
                if (!活动) {
                    状态行 += QStringLiteral(" · ") + Tr(QStringLiteral("设置.索引.同步文件.状态.已关闭"));
                } else if (权限不足) {
                    状态行 += QStringLiteral(" · ") + Tr(QStringLiteral("设置.索引.同步文件.状态.权限不足"));
                } else if (待补齐) {
                    状态行 += QStringLiteral(" · ") + Tr(QStringLiteral("设置.索引.同步文件.状态.待补齐"));
                } else if (监听 != 0 && !运行) {
                    状态行 += QStringLiteral(" · ") + Tr(QStringLiteral("设置.索引.同步文件.状态.未运行"));
                }
                状态行 += QStringLiteral(" · ") +
                          Tr(自动同步 ? QStringLiteral("设置.索引.同步文件.自动同步.已开启")
                                      : QStringLiteral("设置.索引.同步文件.自动同步.已停止"));

                QString 说明 = 状态行;
                if (!活动) 说明 += QLatin1Char('\n') + Tr(QStringLiteral("设置.索引.同步文件.说明.已关闭"));
                if (待补齐) {
                    说明 += QLatin1Char('\n') + Tr(QStringLiteral("设置.索引.同步文件.说明.待补齐"));
                }
                if (断点 == 2) {
                    说明 += QLatin1Char('\n') + Tr(QStringLiteral("设置.索引.同步文件.说明.断点失效"));
                }
                if (监听 != 0 && 活动 && !运行) {
                    说明 += QLatin1Char('\n') + Tr(QStringLiteral("设置.索引.同步文件.说明.未运行"));
                }
                if (USN错误码 != 0) {
                    说明 += QLatin1Char('\n') + Fmt(Tr(QStringLiteral("设置.索引.同步文件.说明.USN错误码")),
                                                   {QString::number(USN错误码)});
                }

                /* 一盘一行：开关带“自动同步”标签，重建/移除/待补齐重扫收进“维护”
                   菜单。维护动作不铺在列表里，也不把危险按钮和开关挤在同一行。 */
                Row r;
                r.kind = 0;
                r.title = 标题;
                r.desc = 说明;
                r.action = kSyncDriveActBase + 下标;
                r.action2 = kSyncMenuActBase + 下标;
                r.action2Text = Tr(QStringLiteral("设置.索引.同步文件.维护"));
                r.action2Menu = true;
                r.checked = 自动同步;
                r.switchLabel = Tr(QStringLiteral("设置.索引.同步文件.自动同步"));
                r.disabled = 忙碌;
                r.warnText = 权限不足 || 待补齐;
                AddRow(sc, r);
            }
        }
        m_cards.push_back(sc);
        break;
    }
    }
}

void XjsSettingsWindow::BuildContentPages() {
    switch (m_cat) {
    case 9: {   /* 内容搜索限制：用途说明 + 大小闸 + 白/黑名单药丸流 */
        if (m_readLoadedCat != 9) LoadReadLimits();
        QStringList sizeOpts;
        for (int i = 0; i < kFrlSizeN; ++i)
            sizeOpts << (kFrlSizes[i] <= 0 ? Tr(QStringLiteral("设置.内容搜索限制.不限制"))
                                          : Fmt(Tr(QStringLiteral("设置.内容搜索限制.上限MB")),
                                                {QString::number(kFrlSizes[i])}));
        int sizeIdx = 0;
        for (int i = 0; i < kFrlSizeN; ++i) if (kFrlSizes[i] == readLimitMB) sizeIdx = i;

        Card uc; uc.title = Tr(QStringLiteral("设置分类.内容搜索限制"));
        Row ur;
        ur.kind = 5;
        ur.title = Tr(QStringLiteral("设置.内容搜索限制.用途"));
        ur.desc = Tr(QStringLiteral("设置.内容搜索限制.用途.说明")) + QLatin1Char('\n') +
                  Tr(QStringLiteral("设置.内容搜索限制.用途.生效说明"));
        ur.block = true;
        AddRow(uc, ur);
        m_cards.push_back(uc);

        Card c; c.title = Tr(QStringLiteral("设置.内容搜索限制.大小卡"));
        AddRow(c, {1, Tr(QStringLiteral("设置.内容搜索限制.读取大小限制")),
                   Tr(QStringLiteral("设置.内容搜索限制.读取大小限制.说明")),
                   sizeOpts[sizeIdx], sizeOpts, 28, false, false, false});
        m_cards.push_back(c);

        Card wc; wc.title = Tr(QStringLiteral("设置.内容搜索限制.白名单"));
        AddRow(wc, {5, Tr(QStringLiteral("设置.内容搜索限制.白名单.标题")),
                    whiteRules.isEmpty() ? Tr(QStringLiteral("设置.内容搜索限制.空表提示"))
                                         : Tr(QStringLiteral("设置.内容搜索限制.白名单.说明")),
                    0, {}, 0, false, false});
        Row wt; wt.kind = 6; wt.tagKind = 6;
        AddRow(wc, wt);
        AddRow(wc, {2, Tr(QStringLiteral("设置.内容搜索限制.添加一条")), QString(),
                    Tr(QStringLiteral("通用词.添加")), {}, 4100, false, false, false});
        m_cards.push_back(wc);

        Card bc; bc.title = Tr(QStringLiteral("设置.内容搜索限制.黑名单"));
        AddRow(bc, {5, Tr(QStringLiteral("设置.内容搜索限制.黑名单.标题")),
                    blackRules.isEmpty() ? Tr(QStringLiteral("设置.内容搜索限制.空表提示"))
                                         : Tr(QStringLiteral("设置.内容搜索限制.黑名单.说明")),
                    0, {}, 0, false, false});
        Row bt; bt.kind = 6; bt.tagKind = 7;
        AddRow(bc, bt);
        AddRow(bc, {2, Tr(QStringLiteral("设置.内容搜索限制.添加一条")), QString(),
                    Tr(QStringLiteral("通用词.添加")), {}, 4101, false, false, false});
        m_cards.push_back(bc);
        break;
    }
    case 10: {  /* 分类与别名：分类规则 / 别名 两张内联表 */
        if (m_tableLoadedCat != 10) LoadTablePage();
        break;
    }
    case 11: {  /* 一句话收藏：三列表 */
        if (m_tableLoadedCat != 11) LoadTablePage();
        break;
    }
    }
}

void XjsSettingsWindow::BuildPerformancePage() {
    switch (m_cat) {
    case 12: {  /* 性能与内存：内存页锁定 + 索引内存占用 / 实时队列 / 统计开关 / 统计明细 */
        Engine& eng = Eng();
        {
            Card c; c.title = Tr(QStringLiteral("设置分类.内存"));
            const int st = s_settingsSystemPort ? s_settingsSystemPort->MemLockQuery() : MemLockNever;
            const bool supported = s_settingsSystemPort && s_settingsSystemPort->MemLockSupported();
            const bool memOn = supported && (st == MemLockEnabled || st == MemLockGrantedOff ||
                                             st == MemLockGranted);
            Row r;
            r.kind = 0;
            r.action = kPerfMemLock;
            r.title = Tr(QStringLiteral("设置.内存.内存页锁定"));
            r.desc = Tr(QStringLiteral("设置.内存.内存页锁定.说明")) + QLatin1Char('\n')
                   + Tr(QStringLiteral("设置.内存.当前状态"))
                   + TrZh(MemLockStateText(st));
            r.checked = memOn;
            r.disabled = !supported;
            r.warnText = supported && (st == MemLockGranted || st == MemLockRemoved);
            AddRow(c, r);
            if (eng.Ready()) {
                Row m;
                m.kind = 5;
                m.title = Tr(QStringLiteral("设置.内存.索引内存占用"));
                m.desc = Tr(QStringLiteral("设置.内存.索引内存占用.值前缀")) + FmtMemBytes(eng.MemorySize());
                AddRow(c, m);
                const QString detail = eng.MemorySizeText();
                if (!detail.isEmpty()) {
                    Row d;
                    d.kind = 5;
                    d.title = Tr(QStringLiteral("设置.内存.内存明细"));
                    d.desc = detail;
                    d.block = true;
                    d.action2 = kPerfMemCopy;
                    d.action2Text = Tr(QStringLiteral("通用词.复制"));
                    AddRow(c, d);
                }
            } else {
                Row m;
                m.kind = 5;
                m.title = Tr(QStringLiteral("设置.内存.索引内存占用"));
                m.desc = Tr(QStringLiteral("设置.性能.引擎未就绪"));
                AddRow(c, m);
            }
            m_cards.push_back(c);
        }
        {
            Card c; c.title = Tr(QStringLiteral("设置.性能.实时状态"));
            auto info = [&](const char* key, int n) {
                Row r;
                r.kind = 5;
                r.title = Tr(QString::fromUtf8(key));
                r.desc = Fmt(Tr(QStringLiteral("设置.性能.待处理N")), {QString::number(n)});
                AddRow(c, r);
            };
            info("设置.性能.图标任务队列", eng.IconPendingCount());
            info("设置.性能.文件同步队列", eng.SyncPendingCount());
            info("设置.性能.当前搜索图标", m_host ? m_host->PendingSearchIconsValue() : 0);
            m_cards.push_back(c);
        }
        {
            Card c; c.title = Tr(QStringLiteral("设置.性能.统计开关"));
            auto sw = [&](const char* nameKey, const char* descKey, int action,
                          Engine::PerfArea area, int clearAct) {
                Row r;
                r.kind = 0;
                r.action = action;
                r.title = Tr(QString::fromUtf8(nameKey));
                r.desc = Tr(QString::fromUtf8(descKey));
                r.checked = eng.PerfSwitch(area);
                r.disabled = !eng.Ready();
                r.action2 = clearAct;
                r.action2Text = Tr(QStringLiteral("通用词.清零"));
                AddRow(c, r);
            };
            sw("设置.性能.加载保存统计", "设置.性能.加载保存统计.说明",
               kPerfLoadSw, Engine::PerfArea::LoadSave, kPerfLoadClear);
            sw("设置.性能.遍历统计", "设置.性能.遍历统计.说明",
               kPerfScanSw, Engine::PerfArea::Scan, kPerfScanClear);
            sw("设置.性能.同步统计", "设置.性能.同步统计.说明",
               kPerfSyncSw, Engine::PerfArea::Sync, kPerfSyncClear);
            m_cards.push_back(c);
        }
        {
            Card c; c.title = Tr(QStringLiteral("设置.性能.统计明细"));
            auto detail = [&](const char* nameKey, Engine::PerfArea area, int copyAct) {
                Row r;
                r.kind = 5;
                r.title = Tr(QString::fromUtf8(nameKey));
                const QString json = eng.PerfData(area, Engine::PerfFormat::Json);
                r.desc = json.isEmpty() ? Tr(QStringLiteral("设置.性能.暂无数据")) : json;
                r.block = true;
                r.action2 = copyAct;
                r.action2Text = Tr(QStringLiteral("通用词.复制"));
                if (!json.isEmpty()) {
                    const int code = int(area) + 1;   /* 1 加载保存 / 2 遍历 / 3 同步 */
                    ParsePerfTree(code, json);
                    if (!m_perfTrees.value(code).nodes.isEmpty()) {
                        r.perfTree = code;
                    } else {
                        /* JSON 解析失败兜底：改显示可读树文本，不把原始 JSON 甩给用户 */
                        const QString t = eng.PerfData(area);
                        if (!t.isEmpty()) r.desc = t;
                    }
                }
                AddRow(c, r);
            };
            detail("设置.性能.加载保存明细", Engine::PerfArea::LoadSave, kPerfLoadCopy);
            detail("设置.性能.遍历明细", Engine::PerfArea::Scan, kPerfScanCopy);
            detail("设置.性能.同步明细", Engine::PerfArea::Sync, kPerfSyncCopy);
            m_cards.push_back(c);
        }
        m_perfSig = PerfSignature(eng, m_host);
        break;
    }
    }
}

void XjsSettingsWindow::BuildSponsorPage() {
    switch (m_cat) {
    case 13: {  /* 赞助：开源免费、自愿赞助 */
        Card c; c.title = Tr(QStringLiteral("赞助.卡标题"));
        AddRow(c, {5, Tr(QStringLiteral("赞助.标语")), Tr(QStringLiteral("赞助.标语.说明")),
                   0, {}, 0, false, false});
        AddRow(c, {2, Tr(QStringLiteral("赞助.打开页面")), Tr(QStringLiteral("赞助.打开页面.说明")),
                   Tr(QStringLiteral("通用词.打开")), {}, 40, false, false});
        m_cards.push_back(c);

        Card u; u.title = Tr(QStringLiteral("赞助.卡说明"));
        AddRow(u, {5, Tr(QStringLiteral("赞助.卡去向")), Tr(QStringLiteral("赞助.去向.说明")),
                   0, {}, 0, false, false});
        m_cards.push_back(u);
        break;
    }
    }
}

void XjsSettingsWindow::BuildAboutPage() {
    switch (m_cat) {
    case 14:
    default: {  /* 关于：三卡顺序（关于 / 关于作者 / 开源许可） */
        Card c; c.title = Tr(QStringLiteral("设置分类.关于"));
        AddRow(c, {3, Tr(QStringLiteral("应用.名称")),
                   Tr(QStringLiteral("设置.关于.搜索核心版本前缀")) + Eng().Version(),
                   QString(), {}, 0, false, false, false, 0, QString(), 0, false, 0});
        AddRow(c, {3, Tr(QStringLiteral("设置.关于.编译时间")), QString(), AboutBuildTimeText(),
                   {}, 0, false, false, false, 0, QString(), 0, false, 0});
        AddRow(c, {3, Tr(QStringLiteral("设置.关于.运行环境")), QString(), AboutEnvText(),
                   {}, 0, false, false, false, 0, QString(), 0, false, 0});
        AddRow(c, {2, Tr(QStringLiteral("设置.关于.复制版本信息")),
                   Tr(QStringLiteral("设置.关于.复制版本信息.说明")),
                   Tr(QStringLiteral("通用词.复制")), {}, 48, false, false, false, 0, QString(), 0, false, 0});
        AddRow(c, {2, Tr(QStringLiteral("设置.关于.GitHub仓库")), QString(),
                   Tr(QStringLiteral("通用词.打开")), {}, 49, false, false, false, 0, QString(), 0, false, 0});
        AddRow(c, {2, Tr(QStringLiteral("设置.关于.官方网站")), QString(),
                   Tr(QStringLiteral("通用词.打开")), {}, 50, false, false, false, 0, QString(), 0, false, 0});
        m_cards.push_back(c);

        Card a; a.title = Tr(QStringLiteral("设置.关于.关于作者"));
        AddRow(a, {3, Tr(QStringLiteral("设置.关于.作者署名")), QString(), QString(),
                   {}, 0, false, false, false, 0, QString(), 0, false, 0});
        m_cards.push_back(a);

        Card l; l.title = Tr(QStringLiteral("设置分类.开源许可"));
        /* 参照 XjsSetAppendMdPage：整篇《第三方组件声明》md 铺在卡内，不是一条摘要说明。
           文档由 LoadMarkdownDoc 按仓库相对路径读取；缺文档显示一行“文档缺失”。 */
        Row lr; lr.kind = 11;
        AddRow(l, lr);
        m_cards.push_back(l);
        break;
    }
    }
}

} // namespace xjs