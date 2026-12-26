#pragma once
/*
 * xjs_settings_window.h — 设置窗（现有版 xjs_settings.cpp 的 Qt 版）
 *
 * 【形态】原生标题栏（现有版 XjsCreateAuxTopWindow 就是 WS_CAPTION 辅助窗），
 *        客户区全自绘：左分类树 132~240 自适应 + 右卡片流 + 右缘滚动条。
 * 【几何】分类条 36 高 / 顶 16 / 子级缩进 24；卡片圆角 12、标题 48（标题 12 起、
 *        分隔线 44）、左右内边距 18、行高 50（带说明 74）。
 * 【范围】15 个分类全部可达；本批先把「窗口/外观/列表/搜索匹配/打开/索引/内容限制」
 *        接成可操作项，其余页给出真实数据与入口（表格页/赞助页随后补）。
 */
#include <QColor>
#include <QFont>
#include <QHash>
#include <QPixmap>
#include <QPair>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <QWidget>

#include "xjs_confirm_dialog.h"
#include "xjs_markdown.h"
#include "xjs_settings_general_page.h"
#include "xjs_skin.h"

class QInputMethodEvent;
class QJsonObject;
class QHideEvent;
class QTimerEvent;
class QFontMetricsF;

namespace xjs {

class SettingsHostPort;
class Engine;

/* 设置窗绘制期的悬停说明气泡结果：内容区收集，浮层统一画（顺序与 z 层固定）。 */
struct SettingsPaintTip {
    QString text;
    QRectF box;
    bool has = false;
    bool danger = false;
};

class XjsSettingsWindow : public QWidget {
public:
    explicit XjsSettingsWindow(SettingsHostPort* host);
    Engine& Eng() const;
    void OpenAt(int cat, bool reuse = false, bool scrollScope = false);   /* scrollScope=滚到“搜索范围”卡（空态 CTA 用） */
    SettingsHostPort* Owner() const { return m_host; }
    /* 所属窗口当前皮肤色板（设置窗按 owner 取色，不读全局镜像） */
    const Skin& UiSkin() const;
    /* 所属窗口皮肤/语言被外部改动后同步本窗显示（不清滚动、不换页） */
    void RefreshFromOwner();
    void RebindOwner(SettingsHostPort* host);   /* 单例设置窗换绑发起窗口，重读该窗设置 */
    void SetPageZoom(qreal zoom);             /* 所属搜索窗页面缩放变化：内容空间同步换档 */
    qreal WLog() const { return m_zoom > 0 ? width() / m_zoom : width(); }
    qreal HLog() const { return m_zoom > 0 ? height() / m_zoom : height(); }
    QRectF PageRect() const { return QRectF(0, 0, WLog(), HLog()); }
    QPoint PageToGlobal(const QPointF& p) const { return mapToGlobal((p * m_zoom).toPoint()); }
    QRectF PageToWidget(const QRectF& r) const {
        return QRectF(r.left() * m_zoom, r.top() * m_zoom, r.width() * m_zoom, r.height() * m_zoom);
    }
    void SyncCaptionTheme();     /* Windows：DWM 标题栏深浅跟当前皮肤（参照 XjsSyncCaptionTheme） */
    void SyncOwnerTitle();       /* 标题跟随 owner 档案名（打开时与重命名后） */
    void SyncTransientOwner();   /* X11/Wayland：给设置窗补 WM_TRANSIENT_FOR（owned 语义） */
    void OpenGuideAt(int tab);   /* 回归设施：使用说明页签 */
    void DevOpenRule(int kind) { RuleOpen(kind, -1); }   /* 回归设施：规则编辑子窗 */
    void DevOpenWindowRename(int idx) { RuleOpen(9, idx); } /* 回归设施：窗口档案重命名 */
    void DevOpenWindowKeyword() { RuleOpen(10, -1); }       /* 回归设施：新窗口指定关键词输入框 */
    void DevSelectTag(int kind, int from, int to);       /* 回归设施：预选药丸 */
    void DevTip(int kind, int idx);                      /* 回归设施：亮一条说明气泡 */
    void DevAsk() { AskBatchDelete({{6, 0}, {6, 1}, {6, 2}}); }   /* 回归设施：批量删除确认 */
    void DevAskProfile(int idx) { AskProfileDelete(idx); }       /* 回归设施：窗口档案删除确认 */
    void DevAskKey(int key, bool shift);                           /* 回归设施：向询问框送一次按键 */
    bool DevOpenChoice(int action);   /* 回归设施：按 action 打开该行下拉 */
    void DevClick(int action) { OnAction(action); }   /* 回归设施：直接走动作分发（网格格点击等） */
    void DevScrollTo(qreal v) { m_scroll = qBound<qreal>(0, v, qMax<qreal>(0, m_contentH - HLog())); m_hlCardIdx = -1; update(); }
    qreal ScrollOffset() const { return m_scroll; }
    qreal MaxScrollValue() const { return qMax<qreal>(0, m_contentH - HLog()); }
    bool UiProbe(const QJsonObject& p, QString* err);   /* MCP 设置窗按键/点击/输入注入 */
    QJsonObject UiLayout();                             /* MCP 设置窗控件矩形（逻辑坐标，含标题/值） */
    int  Category() const { return m_cat; }
    QString CategoryName() const;                    /* 当前分类短名（插件 settings.window state 用） */
    static QStringList CategoryLabels();             /* 15 个分类短名，顺序 = 下标 */
    static int CategoryFromLabel(const QString& name);/* 未知名 = -1，不静默回默认页 */

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void hideEvent(QHideEvent*) override;
    void changeEvent(QEvent*) override;   /* 激活变化重绘（失焦暗化） */
    void wheelEvent(QWheelEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery) const override;
    void timerEvent(QTimerEvent*) override;

private:
    struct Row {
        int     kind = 0;      /* 0 开关 / 1 胶囊(循环) / 2 按钮 / 3 信息 / 4 链接 / 5 说明段 / 6 规则药丸流 */
        QString title;
        QString desc;
        QString value;         /* 胶囊当前显示 / 按钮文字 / 信息值 */
        QStringList options;   /* 胶囊循环选项 */
        int     action = 0;
        bool    checked = false;
        bool    danger = false;
        bool    disabled = false;
        int     action2 = 0;          /* 行内第二动作（如范围条目的删除） */
        QString action2Text;
        int     tagKind = 0;          /* 6 = 白名单 / 7 = 黑名单 */
        bool    block = false;        /* 说明占整块（多行自动换行，同用途说明卡） */
        int     gridArg = 0;          /* kind=7 出现位置网格：-1=两个特殊档 0/1=主屏/鼠标所在屏幕 */
        bool    danger2 = false;      /* 行内第二动作（删除）红字红边 */
        bool    warnText = false;     /* 说明按警告色画（内存页锁定已授予/已移除） */
        int     action3 = 0;          /* 行内第三动作 */
        QString action3Text;
        bool    danger3 = false;      /* 行内第三动作（移除/清零）红字红边 */
        QString switchLabel;          /* kind=0 开关左侧说明，避免裸开关含义不明 */
        bool    action2Menu = false;  /* 行内第二动作带下拉箭头（维护/更多） */
        int     perfTree = 0;         /* 性能统计明细树：0=不是 / 1=加载保存 / 2=遍历 / 3=同步 */
    };
    /* 性能统计明细：引擎原文是一棵带 ├─/└─ 前缀的耗时树，解析成层级节点后按真树绘制。 */
    struct PerfNode {
        int     depth = 0;
        int     parent = -1;
        QString name;
        QString timeText, countText, avgText, selfText, pctText, thrText;
        QString key;                 /* 折叠状态键（区域前缀 + 名称路径） */
        bool    hasChildren = false;
        bool    last = true;         /* 同级最后一个（画 └─ 肘线 vs 竖线贯通） */
    };
    struct PerfTree {
        QVector<PerfNode> nodes;
        QStringList extras;          /* 树后的附加状态行（已消费/同步完成/USN 诊断等） */
    };
    struct ReadRule {
        QString pattern;
        QString note;
        int     sizeMB = 0;
    };
    struct Card {
        QString title;
        QVector<Row> rows;
    };

    /* SettingsPage 与宿主 Card/Row 之间的最小适配器：页面只看到开关/胶囊两种行。 */
    class FormAdapter : public SettingsForm {
    public:
        explicit FormAdapter(XjsSettingsWindow& window) : m_window(window) {}
        ~FormAdapter() override { EndCard(); }
        void BeginCard(const QString& title) override;
        void AddSwitch(const QString& title, const QString& desc, int action,
                       bool checked, bool disabled = false) override;
        void AddChoice(const QString& title, const QString& desc, const QString& value,
                       const QStringList& options, int action, bool disabled = false) override;
        void AddButton(const QString& title, const QString& desc, const QString& value,
                       int action, bool disabled = false) override;
        void EndCard() override;

    private:
        XjsSettingsWindow& m_window;
        Card m_card;
        bool m_open = false;
    };
    struct Hit {
        QRectF rect;
        int    kind = 0;
        int    action = 0;
        int    card = 0;
        int    row = 0;
        bool   disabled = false;
        int    tblTab = 0;
        int    tblRow = -1;
        int    tblCol = -1;
        qreal  textLeft = 0;
        qreal  textRight = 0;
        int    tagKind = 0;          /* 药丸所属名单（kind=9 用） */
        int    tagIdx = -1;          /* 药丸在名单里的下标 */
        bool   tagDel = false;       /* 是否落在右端 × 区 */
        int    perfArea = 0;         /* kind=17 性能统计树节点所属区（1/2/3） */
        int    perfNode = -1;        /* kind=17 性能统计树节点下标 */
    };

    /* 行绘制的只读上下文：行型子方法共享同一组字体/几何/悬停档，避免十几个参数来回传。 */
    struct SettingsRowPaint {
        QPainter& p;
        const Skin& s;
        const QFont& fName;
        const QFont& fDesc;
        const QFont& fCtrl;
        const QFont& fVal;
        const Row& r;
        const QRectF& rr;
        qreal rh;
        int ci;
        int ri;
        int hoverAppearVal;
        int hoverDriveVal;
        int hoverTimeVal;
        SettingsPaintTip& tip;
    };

    void BuildPage();
    SettingsPageContext PageContext();   /* 页面只拿动作回调，不直接 include 平台服务 */
    void BuildBasicPages();
    void BuildWindowAppearancePages();
    void BuildListSearchPages();
    void BuildContentPages();
    void BuildPerformancePage();
    void BuildSponsorPage();
    void BuildAboutPage();
    void PaintSidebar(QPainter& p, const Skin& s, qreal h, qreal sideW);
    void PaintContent(QPainter& p, const Skin& s, qreal w, qreal h, qreal sideW, SettingsPaintTip& tip);
    void PaintInlinePage(QPainter& p, qreal cx0, qreal cx1);
    qreal PaintCards(QPainter& p, const Skin& s, qreal h, qreal cx0, qreal cx1,
                     const QFont& fTitle, const QFont& fName, const QFont& fDesc,
                     const QFont& fCtrl, const QFont& fVal, int hoverAppearVal,
                     int hoverDriveVal, int hoverTimeVal, SettingsPaintTip& tip);
    void PaintRow(QPainter& p, const Skin& s, const QFont& fName, const QFont& fDesc,
                  const QFont& fCtrl, const QFont& fVal, const Row& r, const QRectF& rr,
                  qreal rh, int ci, int ri, int hoverAppearVal, int hoverDriveVal,
                  int hoverTimeVal, SettingsPaintTip& tip);
    void PaintAppearGridRow(SettingsRowPaint& c);
    void PaintTimeGridRow(SettingsRowPaint& c);
    void PaintFilterGridRow(SettingsRowPaint& c);
    void PaintDriveGridRow(SettingsRowPaint& c);
    void PaintViewGridRow(SettingsRowPaint& c);
    void PaintSkinGridRow(SettingsRowPaint& c);
    void PaintTagRow(SettingsRowPaint& c);
    void PaintMarkdownRow(SettingsRowPaint& c);
    void PaintHeaderDescRow(SettingsRowPaint& c);
    void PaintPerfTreeRow(SettingsRowPaint& c);
    qreal PaintBlockHeader(SettingsRowPaint& c);   /* 说明块/统计树共用的标题行 + 复制按钮，返回标题右界 */
    struct PerfCols { qreal w[6] = {}; qreal total = 0; };
    void ParsePerfTree(int area, const QString& json);
    bool PerfNodeVisible(int area, int idx) const;
    void TogglePerfNode(int area, int idx);
    PerfCols PerfTreeCols(const PerfTree& tree) const;
    qreal PerfExtrasHeight(const PerfTree& tree, qreal innerW) const;
    qreal MeasurePerfTreeRow(const Row& r, qreal innerW) const;
    void PaintOverlays(QPainter& p, const Skin& s, qreal w, qreal h, qreal sideW,
                       const SettingsPaintTip& tip);
    void OpenChoiceMenu(const Hit& h);
    void LoadGuide();
    void RenderGuide(QPainter& p, qreal cx0, qreal cx1);
    struct TableTab {
        QString name;
        QStringList headers;
        QVector<QStringList> rows;
        QString descTitle;     /* 卡内说明标题（参照实现的 CT_INFO 行） */
        QString desc;          /* 卡内说明正文，两段用 \n 连接 */
        int kind = 0;          /* 0 分类规则 / 1 别名 / 2 一句话收藏 */
    };
    void LoadTablePage();
    void RenderTable(QPainter& p, qreal cx0, qreal cx1);

    /* 内容搜索限制：白/黑名单镜像 + 规则编辑子窗（自绘卡片，盖在设置窗上） */
    void LoadReadLimits();
    QVector<ReadRule>& RulesOf(int kind) { return kind == 7 ? blackRules : whiteRules; }
    void RuleOpen(int kind, int idx);
    void RuleRender(QPainter& p);
    void RuleRenderRename(QPainter& p);
    bool RuleClick(const QPointF& pt);
    bool RuleClickRename(const QPointF& pt);
    bool RuleKey(QKeyEvent* ev);
    void RuleCommit();
    void RuleDelete(int kind, int idx);
    bool TagIsSel(int kind, int idx) const;
    int  TagSelCount() const { return int(m_tagSel.size()); }
    void TagSelClear();
    void TagSelToggle(int kind, int idx);
    void TagSelRange(int kind, int idx);
    void TagTransientReset();
    void TagPillClick(int kind, int idx, bool del, bool ctrl, bool shift);
    void TagContextAt(const QPointF& pt);
    void TagErase(const QVector<QPair<int, int>>& targets);
    void AskBatchDelete(const QVector<QPair<int, int>>& targets);
    void AskProfileDelete(int idx);
    void AskDriveRebuild(const QString& path);
    void AskDriveRemove(const QString& path);
    void DoDriveRebuild(const QString& path);
    void DoDriveRemove(const QString& path);
    void AskExcludeDir(const QString& path);
    void DoExcludeDir(const QString& path);
    void RemoveExcludeDir(const QString& path);
    void OpenDriveMaintenanceMenu(const QString& path, const QPoint& anchor, bool pending);
    void StartDriveRescan(const QString& path);
    void AskRender(QPainter& p);
    bool AskClick(const QPointF& pt);
    void AskAccept();
    void AskCancel();

    /* 设置-索引页“重建索引”确认卡（参照 xjs_rebuild.cpp：警示三角 + 标题 + 说明 + 字段勾选 + 盘勾选 + 开始重建） */
    struct RebuildDrive { QString path; QString label; bool usb = false; bool checked = true; };
    struct RebuildLay {
        QRectF card, icon, title, desc, fieldsPanel, drivesPanel, cancel, ok, err;
        QVector<QRectF> fieldBox, driveBox;
    };
    RebuildLay RebuildLayout() const;
    void RebuildOpen();
    void RebuildClose();
    void RebuildRender(QPainter& p);
    bool RebuildClick(const QPointF& pt);
    bool RebuildKey(QKeyEvent* ev);
    void RebuildConfirm();
    bool m_rbOpen = false;
    QVector<RebuildDrive> m_rbDrives;
    bool m_rbField[7] = {true, true, true, false, false, false, true};
    QString m_rbErr;
    int m_rbHover = -1;
    int m_rbFocus = 21;      /* 0..6 字段 / 10+n 盘 / 20 取消 / 21 开始重建 */
    qreal RuleRowHeight(int kind, qreal rowW) const;
    qreal RowCtrlSpan(const Row& r) const;
    qreal RowHeightFor(const Row& r, qreal innerW);
    void  EnsureLicenseMarkdown(qreal width);   /* 关于页开源许可卡：整篇 md 排版缓存（按宽度失效） */
    void ApplyReadLimits();
    bool PushReadLimits(bool notify);
    QVector<ReadRule> whiteRules, blackRules;
    bool m_readStored = false;    /* qt_settings 里有过名单（空表也要下发，别让引擎默认顶回来） */
    int  m_readLoadedCat = -1;
    bool m_ruleOpen = false;
    int  m_ruleKind = 6;          /* 6 白 / 7 黑 */
    int  m_ruleIdx = -1;          /* -1 = 新增 */
    int  m_ruleField = 0;         /* 0 通配符 / 1 说明 */
    int  m_ruleCaret = 0;
    int  m_ruleAnchor = -1;
    QString m_rulePat, m_ruleNote, m_ruleErr;
    int  m_ruleCapMB = 0;
    bool m_ruleCapOpen = false;
    int  m_ruleHover = 0;
    QRectF m_rulePatRc, m_ruleNoteRc, m_ruleCapRc, m_ruleOkRc, m_ruleCancelRc, m_ruleCardRc;
    QVector<QRectF> m_ruleCapRows;
    int  m_armKind = -1, m_armIdx = -1;   /* 药丸 × 两击武装 */
    QVector<QPair<int, int>> m_tagSel;    /* (名单种类, 条目下标) 多选集 */
    int  m_tagAnchorKind = -1, m_tagAnchorIdx = -1;
    int  m_hoverTagKind = -1, m_hoverTagIdx = -1;
    bool m_hoverTagDel = false;
    bool m_tipOn = false;
    int  m_tipTimer = 0;
    QPointF m_mousePos{-1, -1};
    int  m_ctxKind = -1, m_ctxIdx = -1;    /* 右键目标（菜单回传只带项 id） */
    QVector<QPair<int, int>> m_askTargets;
    int  m_askProfile = -1;          /* >=0 = 窗口档案删除确认（与规则批删共用卡片） */
    QString m_askDrivePath;          /* 非空 = 逐盘索引操作确认 */
    int     m_askDriveOp = 0;        /* 1=重建 2=移除 3=加入排除目录 */
    XjsConfirmDialog m_confirm;      /* 卡片显示/命中/绘制；业务目标留在上面 */
    QVector<TableTab> tableTabs;
    int tableTab = 0;
    QVector<qreal> tableCardTops;   /* 每张表格卡的页内顶（内容坐标；添加行后滚到该卡） */
    void AddRow(Card& c, Row r);
    void LoadState();
    void ApplyScope();
    /* 内联表格编辑 / 保存 / 提示 */
    void TableBeginEdit(int tab, int row, int col, qreal clickX, qreal textLeft, qreal textRight);
    void TableEndEdit();
    bool TableKey(QKeyEvent* ev);
    bool TableSave();
    void OpenCategoryIconMenu(const Hit& h);   /* 分类表图标格：内置/插件/自选图片选择器 */
    void ChooseCategoryIconFile(int tab, int row);  /* 自选图片 → 归一存 Config/CategoryIcons */
    void ShowNotice(const QString& text, bool err);
    int  m_tblRow = -1;
    int  m_tblCol = -1;
    QString m_tblOriginal;   /* 进入单元格时的原值: Esc 取消编辑要还原, 不能把半截输入留在缓冲里 */
    int  m_tblCaret = 0;
    int  m_tblSelAnchor = -1;
    QString m_imePreedit;
    bool m_caretOn = true;
    int  m_caretTimer = 0;
    int  m_toastTimer = 0;
    int  m_perfTimer = 0;          /* 性能页 1s 采样：签名变了才重建行模型 */
    int  m_syncPollTimer = 0;      /* 单盘重扫后短轮询：扫描结束自动刷新“待补齐”状态 */
    QString m_perfSig;
    QHash<int, PerfTree> m_perfTrees;   /* 性能统计明细解析结果：key = Row::perfTree（1/2/3） */
    QSet<QString> m_perfCollapsed;      /* 折叠的统计树节点 key（跨 BuildPage 重建保留） */
    QString m_toast;
    bool m_toastErr = false;
    int  m_tableLoadedCat = -1;
    void SaveState();
    void ApplyState();
    void ApplySearchSettings();
    void OnAction(int action);
    void ActivateHit(const Hit& h, Qt::KeyboardModifiers mods);
    void ClearPressPending();
    void PerfAction(int action);   /* 性能与内存页动作段（内存锁/统计开关/清零/复制） */
    void ApplySkin(int idx);       /* 换肤唯一入口（皮肤网格点击/旧下拉循环共用；参照 XjsApplySkinToWindow） */
    qreal SideWidth() const;
    void ComputeSide();
    qreal SideContentHeight() const;   /* 分类树总高（折叠态/展开态由进程级 s_sideTreeOpen 派生） */
    qreal SideScrollMax() const;
    bool  SideScrollBarGeom(qreal* thumbY, qreal* thumbH, qreal* maxScroll) const;
    void  ApplySideScroll(qreal v);

    SettingsHostPort* m_host = nullptr;
    QWidget* m_ownerWidget = nullptr;
    int     m_cat = 0;             /* 分类下标（与现有版 SET_TREE 顺序一致） */
    qreal   m_scroll = 0;
    int     m_hlCardIdx = -1;   /* 空态 CTA 跳转后的落点卡高亮（-1=无；滚轮/换页清除） */
    qreal   m_contentH = 0;
    bool    m_sbDrag = false;          /* 右缘内容滚动条按下拖动 */
    qreal   m_sbDragY = 0;
    qreal   m_sbDragScroll = 0;
    QVector<Card> m_cards;
    GeneralSettingsPage m_generalPage;   /* 「通用」页草稿/构建/动作已迁出宿主字段 */
    QVector<Hit>  m_hits;
    int     m_pageFocus = 0;   /* 浏览态键盘焦点：命中项的 action（0=无）；Tab/Shift+Tab 在可见可操作项间轮转 */
    QVector<QRectF> m_sideRects;
    QVector<int>    m_sideCats;
    QVector<int>    m_sideLevels;
    int     m_hoverSide = -1;
    int     m_hoverHit = -1;
    int     m_choicePressAction = -1;   /* 值胶囊按下待松开：按住不弹，松开才展开下拉（避免菜单接住同一次松开即关） */
    QRectF  m_choicePressRect;
    /* 普通命令按下只记待定，松开仍命中同一目标才执行（参照设置窗 LButtonDown/LButtonUp 口径） */
    int     m_pressKind = 0;            /* 0=无，1=分类栏项，2=内容命中项 */
    Hit     m_pressHit;
    Qt::KeyboardModifiers m_pressMods = Qt::NoModifier;
    int     m_pressSide = -1;
    int     m_pressSideCat = 0;
    int     m_pressSideLevel = 0;
    int     m_sideScroll = 0;
    bool    m_sideSbDrag = false;      /* 分类栏右缘滚动条按下拖动 */
    qreal   m_sideSbDragY = 0;
    int     m_sideSbDragScroll = 0;

    /* ---- 持久化设置（独立于现有版只读配置，落 data/qt_settings.json） ---- */
    bool    preview = false;
    int     previewWidth = 400;
    int     viewMode = 1;
    bool    showSidebar = false;
    bool    showStatus = true;
    bool    showFilter = true;
    int     filterMode = 1;        /* 筛选分类栏位置：0=不显示 1=标题栏 2=下方整条分类栏 */
    int     ctrlStyle = 1;         /* 控制按钮：0 不显示 / 1 自动 / 2 Win / 3 Mac */
    bool    minimalCtrl = false;
    bool    nativeCtxMenu = false;  /* 列表右键菜单默认自绘（开 = Windows 原生） */
    bool    showPin = true;        /* 标题栏置顶图钉是否显示（关掉同时取消置顶） */
    bool    taskbarIcon = true;
    bool    searchDragWindow = true;   /* 未聚焦按住搜索框拖动 = 移动整窗（默认开） */
    bool    dimInactive = false;   /* 失焦暗化：窗口失活时整体压暗（默认随平台，见 AppWindowConfig） */
    bool    topmost = false;
    int     timeStyle = 0;
    bool    rowHover = true;
    bool    rowHoverFade = false;
    int     driveBar = 1;
    int     defaultSel = 0;
    int     homophone = 0;
    bool    caseSensitive = false;
    bool    simpTrad = true;
    bool    fullPinyin = true;
    bool    initialPinyin = true;
    bool    fullWidth = true;
    bool    emptyShowsAll = true;
    bool    pinyinExact = false;
    bool    star = true;
    bool    question = true;
    bool    englishAbbr = true;
    /* 搜索范围（每窗白名单）：启用 / 目录 / 每条是否递归 */
    bool          scopeOn = false;
    QStringList   scopePaths;
    QVector<bool> scopeRec;
    bool          scopeDirty = false;   /* 只有用户改过范围才写每窗 scopeDefined，别把继承态固化 */
    bool    openHide = false;
    bool    asyncOpen = true;
    bool    elevation = true;
    int     openScore = 2;
    int     mouseOpen = 0;      /* 0=双击打开 1=单击打开 */
    int     focusAction = 0;
    int     appearPos = 0;
    int     createFill = 0;             /* 新窗口初始搜索词: 0 清空 / 1 指定关键词 / 2 上一次搜索的词 */
    QString createKeyword;
    int     readLimitMB = 2;
    QString hotkey = QStringLiteral("Ctrl + Alt + W");
    int     hotkeyMod = 0;
    int     hotkeyVk = 0;
    bool    hotkeyWarn = false;
    bool    captureHotkey = false;
    int     uiZoom = 10;        /* 页面缩放十分之一档，5..20（所属搜索窗的每窗值） */
    qreal   m_zoom = 1.0;       /* 内容坐标空间 = 客户区实际 DIP / m_zoom */
    int     m_choice = -1;   /* 下拉选中项（-1 = 老点击循环路径） */
    QString skin = QStringLiteral("nvidia");
    QStringList skinOptions;
    QVector<Skin> m_skinPals;   /* 皮肤网格逐套配色快照（外观页 BuildPage 时逐套现解析，与 skinOptions 同序；参照 XjsSetGridCells） */
    QString language = QStringLiteral("auto");
    QStringList languageOptions;   /* 语言包代码 */

    /* 索引页「磁盘变化」：总监视 + 三个动作策略（引擎只发 17/18 事件，宿主按这里执行） */
    bool    driveWatch = true;         /* 监视 U 盘/移动硬盘/固定盘插拔 */
    bool    driveRemoveIndex = true;   /* 拔出后删除该盘索引，避免死链残留 */
    bool    driveScanUsb = true;       /* 插入 U 盘自动建索引 */
    bool    driveScanFixed = false;    /* 接入固定硬盘自动建索引（默认关，避免误扫大数据盘） */
    QStringList syncDriveKeys;          /* 索引页「文件同步」逐盘开关：action = kSyncDriveActBase + 下标 */
    QStringList excludeKeys;            /* 索引页「索引排除」逐条移除：action = kExcludeRemoveActBase + 下标 */

    /* 使用说明：6 个页签的 md 文档（资源 203/206~210 同源文件） */
    int       guideTab = 0;
    QStringList guideSrc;
    QVector<MdLine> mdLines;
    QVector<MdBlockBg> mdBgs;
    qreal     mdH = 0;
    qreal     mdWidth = 0;
    QVector<QRectF> tabRects;

    /* 关于页「开源许可」卡：整篇 THIRD-PARTY-NOTICES.md 的 qreal 排版缓存 */
    QStringList licenseSrc;
    QVector<MdLine> licenseMdLines;
    QVector<MdBlockBg> licenseMdBgs;
    qreal     licenseMdH = 0;
    qreal     licenseMdWidth = 0;
};

} // namespace xjs
