#pragma once
/*
 * xjs_market_window.h — 插件商城窗（MCP market.window / market.capture 的落点）
 *
 * WinUI 设置页构型：左侧导航栏 + 顶部搜索 + 推荐卡 + 插件行式卡片 + 详情页。
 * 只承载插件注册表的可见面：启用开关、详情页。启停仍走插件宿主窄口，
 * 不在窗口里复制第二份插件状态。
 */
#include <QColor>
#include <QFont>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPixmap>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include "xjs_lightbox.h"

class QEvent;
class QKeyEvent;
class QLineEdit;
class QMouseEvent;
class QNetworkAccessManager;
class QPaintEvent;
class QPainter;
class QPlainTextEdit;
class QResizeEvent;
class QShowEvent;
class QTimer;
class QWheelEvent;

namespace xjs {

class XjsMarketWindow : public QWidget {
public:
    explicit XjsMarketWindow(QWidget* owner, bool topmost);
    static XjsMarketWindow* Open(QWidget* owner, bool topmost, const QString& detailId,
                                 QString* err);
    static XjsMarketWindow* Instance();
    static void CloseInstance();
    QString DetailId() const { return m_detailId; }
    bool IsOpen() const { return isVisible(); }
    int ScrollOffset() const { return m_scroll; }
    int MaxScrollValue() const { return MaxScroll(); }
    /* MCP 测试专用：向本窗注入鼠标/滚轮/键盘事件，不碰真实指针、不抢前台。 */
    bool UiProbe(const QJsonObject& p, QString* err);
    QJsonObject UiLayout();   /* MCP 测试辅助: 当前页可点控件矩形/状态 */

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void showEvent(QShowEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;

private:
    enum Category {
        CatAvailable = 0,   /* 可安装与更新：商城未安装插件 + 本机可更新插件 */
        CatInstalled,       /* 已安装：本机全部插件（启停/配置入口） */
        CatAll,             /* 全部插件：本机 + 商城 */
        CatPreview,         /* 预览与图表 */
        CatSidebar,         /* 侧边栏 */
        CatFiles,           /* 文件与磁盘 */
        CatSearch,          /* 搜索与连接 */
        CatAI,              /* AI 与自动化 */
        CatError,           /* 需要处理 */
        CatCount
    };

    enum PressKind {
        PressNone = 0,
        PressNav,
        PressRow,
        PressToggle,
        PressInstall,
        PressBack,
        PressOpenDir,
        PressClear,
        PressNotice,
        PressSummaryLink,
        PressDetailToggle,
        PressDetailInstall,
        PressPreview,
        PressIntroImage,
        PressOverviewToggle,
        PressUninstall,
        PressCrumb,
        PressCfg,
        PressRetry
    };

    struct Item {
        QString id;
        QString name;
        QString version;
        QString author;
        QString category;         /* 服务端返回的分类名；离线/旧数据为空时回退本地能力/ID 归类 */
        QString desc;
        QString detail;
        QStringList shots;
        QString videoUrl;
        QString videoCover;
        QString sizeText;
        QString platform;
        QString minHost;
        QString type;
        QString error;
        QString caps;
        bool enabled = false;
        bool loaded = false;
        bool remote = false;      /* 插件商城远程条目（未安装）：展示「安装」按钮，下载解压后才进本机列表 */
        bool official = false;    /* 官方签名校验通过：显示「官方」徽标，否则显示「第三方」 */
        bool updateAvailable = false; /* 本机条目：插件商城有更新版本，展示「更新」按钮 */
        QString updateVersion;    /* 商城最新版本（仅 updateAvailable 时有效） */
        bool updateOfficial = false;     /* 商城新版本的来源：官方签名 */
        bool updateSourceChanged = false; /* 商城新版本的来源或作者与当前已安装版本不同 */
        QString updateAuthor;    /* 商城新版本的作者（用于来源变化提示） */
        bool installing = false;  /* 条目正在下载/安装（远程条目）或热更新（本机条目） */
        QString installPhase;     /* download / verify / extract */
        int installPercent = -1;  /* 0..100；-1 = 总量未知 */
        QColor tile;
    };

    struct RowHit {
        QRectF rect;
        QRectF toggle;
        QRectF install;
        QPointF chevron;
        int item = -1;
        bool featured = false;
    };

    /* 详情长说明的排版块：轻量 Markdown（段落 / 标题 / 列表 / 图片）。
       图片是块级元素，独占一段；rect/imageRect 都是内容坐标（已含滚动前原点）。 */
    struct IntroBlock {
        enum Kind { Paragraph, Heading, Bullet, Image };
        Kind kind = Paragraph;
        QString text;
        QString url;
        int level = 0;
        QRectF rect;
        QRectF imageRect;
    };

    /* 详情页的一行 = 清单「配置」的一项。控件只覆盖当前随包插件用到的档：
       分组/信息/开关/下拉/整数/文本/密钥/多行/路径；未识别的档按文本处理。
       rect/ctl 都是内容坐标（已含滚动前原点），绘制/命中共用。 */
    struct CfgRow {
        QString kind;
        QString key;
        QString name;
        QString btnText;    /* 仅按钮行：按钮上的文字（"按钮文字"，缺省 = name） */
        QString confirmTitle;   /* 仅按钮行：可选二次确认（"确认标题"/"确认文字"/"确认说明"） */
        QString confirmText;
        QString confirmDetail;
        QString desc;
        QString value;
        QString linkText;   /* 说明内链：清单 "链接文字"/"链接地址"（地址白名单见 RebuildConfigRows） */
        QString linkUrl;
        QJsonArray options;
        int minV = 0;
        int maxV = 0;
        int step = 1;
        int lines = 0;
        bool folded = false;   /* 仅分组行：当前折叠态（持久化在 App::pluginMarketFolded） */
        bool hidden = false;   /* 被所在分组收起：不占布局、不绘制、不命中 */
        QRectF rect;
        QRectF ctl;
        QRectF browse;   /* 路径行：输入框右侧的浏览钮（与 ctl 同源排版） */
        QRectF track;    /* 滑条行：轨道与值文本（与 ctl 同源排版） */
        QRectF valRect;
        QVector<QRectF> linkRects; /* 说明内链子串命中矩形（可跨行，内容坐标） */
    };

    void Reload();
    void RebuildView();
    void Layout();
    void LayoutGrid();
    void LayoutDetail();
    void UpdateSearchGeometry();
    void UpdateSearchStyle();
    void SyncCaptionTheme();
    void GoDetail(const QString& id);
    void LeaveDetail();
    void UninstallDetail();
    void NavigateBack();
    void NavigateForward();
    void ApplyNavState();
    void RecordNav();
    void PruneNavHistory();
    void SetCategory(int cat);
    void OpenPluginDirectory();
    void Notice(const QString& text, bool err);
    void StartItemInstall(const Item& it);
    void EnsurePreviewImages(const Item& it);
    void SyncImageSpin();
    void DrawImageLoading(QPainter& p, const QRectF& rect, const QString& text);
    void OpenImageZoom(const QString& url);
    void DrawImageZoom(QPainter& p);

    int RailWidth() const;
    int ContentTop() const { return 160; }
    int ContentX() const;
    int ContentW() const;
    int MaxScroll() const;
    bool IsDetail() const { return !m_detailId.isEmpty(); }
    QVector<int> FeaturedItems() const;
    int ItemCategory(const Item& item) const;
    QString CategoryLabel(const Item& item) const;
    QString CategoryTitle(int cat) const;
    QString CategorySubtitle(int cat) const;
    QString TypeLabel(const QString& type) const;
    QColor TileColor(const QString& id) const;
    QString GlyphOf(const QString& name, const QString& id) const;
    int TextHeight(const QString& text, const QFont& font, int width) const;

    QPointF ContentPoint(const QPointF& pt) const;
    int RowAt(const QPointF& pt) const;
    QRectF ScrollTrack() const;
    QRectF ScrollThumb() const;
    void UpdateHover(const QPointF& pt);
    void ClearHover();
    void UpdateCursor();

    void DrawBackground(QPainter& p);
    void DrawRail(QPainter& p);
    void DrawHeader(QPainter& p);
    void DrawGridContent(QPainter& p);
    void DrawDetailContent(QPainter& p);
    int BuildIntroBlocks(const QString& text, int errH);
    void DrawIntroBlocks(QPainter& p);
    void DrawPreviewSection(QPainter& p, const Item& it);
    void DrawScrollbar(QPainter& p);
    void DrawNotice(QPainter& p);

    void RebuildConfigRows();
    void LayoutConfigRows(qreal top);
    void DrawConfigSection(QPainter& p);
    void DrawConfigField(QPainter& p, const CfgRow& row);
    int CfgRowAt(const QPointF& contentPt) const;
    void ActivateCfgRow(int idx, bool browse = false, bool link = false);
    void CommitCfgValue(int idx, const QString& value);
    void ReloadCfgValues();
    void StartCfgEdit(int idx);
    void EndCfgEdit(bool commit);
    QRectF CfgEditRect(const CfgRow& row) const;
    void StyleCfgEdit();

    void DrawSummary(QPainter& p);
    void DrawCardHeader(QPainter& p, const QRectF& card, const QString& title,
                        const QString& subtitle, int count);
    void DrawRow(QPainter& p, const RowHit& row, const Item& item);
    QRectF DrawSourceBadge(QPainter& p, const QPointF& topLeft, bool official, int px = 10);
    QSizeF SourceBadgeSize(bool official, int px = 10) const;
    void DrawSwitch(QPainter& p, const QRectF& track, bool on, bool hot);

    QLineEdit* m_search = nullptr;
    QLineEdit* m_cfgEditLine = nullptr;      /* 详情页内嵌单行编辑器（文本/密钥/整数/路径） */
    QPlainTextEdit* m_cfgEditMulti = nullptr; /* 详情页内嵌多行编辑器 */
    int m_cfgEditRow = -1;
    bool m_cfgEditClosing = false;
    QTimer* m_noticeTimer = nullptr;

    QVector<Item> m_all;
    QVector<int> m_view;
    QVector<RowHit> m_rows;
    QVector<QRectF> m_navRects;

    int m_cat = CatAvailable;
    QString m_searchText;
    QString m_detailId;
    int m_detailItem = -1;
    QVector<CfgRow> m_cfgRows;
    QRectF m_cfgCard;
    QString m_cfgFor;   /* m_cfgRows 对应的插件 id；换目标/重扫时重建 */
    /* 商城页历史：空串 = 栅格，非空 = 详情插件 id。鼠标中键后退/前进与返回按钮共用，
       只记“页面”，不复制插件数据；新导航会截断当前位置之后的前进项。 */
    QVector<QString> m_navHistory;
    int m_navPos = -1;
    bool m_navReplay = false;
    QString m_notice;
    bool m_noticeErr = false;

    bool m_showSummary = false;
    bool m_showFeatured = false;
    QString m_listTitle;
    QString m_listSubtitle;
    int m_scroll = 0;
    int m_gridScroll = 0;
    int m_contentH = 0;

    QRectF m_searchRect;
    QRectF m_backRect;
    QRectF m_crumbRect;
    QRectF m_openDirRect;
    QRectF m_summaryLinkRect;
    QRectF m_clearRect;
    QRectF m_noticeCloseRect;
    QRectF m_summaryRect;
    QRectF m_featuredCard;
    QRectF m_allCard;
    QRectF m_retryRect;      /* 商城目录加载失败时的「重新加载」按钮 */
    QRectF m_detailCard;
    QRectF m_detailSwitchRect;
    QRectF m_detailInstallRect;
    QRectF m_detailUninstallRect;
    QRectF m_overviewCard;
    QRectF m_overviewToggleRect; /* 概述标题行点击区：已安装默认收起，点这一行展开/收起 */
    QString m_overviewFor;       /* 当前展开状态对应的插件 id；换插件时按是否已安装重置 */
    bool m_overviewOpen = true;  /* true = 展开；已安装插件进入详情页默认 false（收起） */
    bool m_overviewWasInstalled = false; /* 安装完成从远程条目变成本机条目时自动收起概述 */
    QVector<IntroBlock> m_introBlocks;
    QVector<QRectF> m_introImageRects;
    QStringList m_introImageUrls;
    QRectF m_previewCard;
    QVector<QRectF> m_previewRects;
    QStringList m_previewKeys;   /* 与 m_previewRects 同序：img:<url> / vid:<url> */
    QRectF m_infoCard;
    int m_infoRows = 6;
    XjsLightbox m_lightbox;   /* 详情页配图/预览图点击后的窗内放大灯箱（不跳浏览器） */
    int m_zoomRot = 0;        /* 灯箱当前旋转角度（0/90/180/270），随灯箱开关重置 */

    QHash<QString, QPixmap> m_imgCache;
    QSet<QString> m_imgLoading;
    QSet<QString> m_imgFailed;
    QNetworkAccessManager* m_imgNam = nullptr;
    QTimer* m_imgSpinTimer = nullptr;
    int m_imgSpinPhase = 0;   /* 0..23：旋转圈、流光带、省略点共用的一套节拍 */

    int m_hoverNav = -1;
    int m_hoverRow = -1;
    int m_hoverToggleRow = -1;
    int m_hoverInstallRow = -1;
    int m_hoverCfgGroup = -1;   /* 商城详情页：悬停中的配置分组标题行 */
    int m_hoverCfgLink = -1;    /* 商城详情页：悬停中的说明内链行 */
    bool m_hoverBack = false;
    bool m_hoverCrumb = false;
    bool m_hoverOpenDir = false;
    bool m_hoverSummaryLink = false;
    bool m_hoverRetry = false;
    bool m_hoverClear = false;
    bool m_searchClearPressed = false;  // 搜索框是 QLineEdit，× 的按下/松开被它收走；由 eventFilter 拦截并回放
    bool m_hoverNoticeClose = false;
    bool m_hoverSb = false;
    bool m_hoverDetailSwitch = false;
    bool m_hoverDetailInstall = false;
    bool m_hoverDetailUninstall = false;
    bool m_hoverIntroImg = false;
    bool m_hoverOverviewToggle = false;
    bool m_searchFocused = false;

    PressKind m_pressKind = PressNone;
    int m_pressIndex = -1;
    bool m_pressCfgBrowse = false;   /* PressCfg 落在路径行的浏览钮上 */
    bool m_pressCfgLink = false;     /* PressCfg 落在说明内链上 */
    QRectF m_pressRect;
    int m_sliderDrag = -1;           /* 拖拽中的滑条行下标（-1 = 无）；松开才落盘 */
    int m_sliderValue = 0;
    int m_sliderOrig = 0;

    bool m_sbDrag = false;
    qreal m_sbGrab = 0;
};

} // namespace xjs
