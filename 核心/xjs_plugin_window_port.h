#pragma once
/*
 * xjs_plugin_window_port.h — 插件运行时访问宿主窗口的唯一端口
 *
 * 【边界】
 *   插件宿主（xjs_plugin_host.cpp）只认本接口，不再 include 任何界面头、
 *   不持有 XjsHostWindow*，也不自己拼布局 JSON。
 *
 *   平台侧实现（QtPluginWindowPort）负责：
 *     - 令牌 → XjsHostWindow* 的真实解析；
 *     - 窗口状态/设置/布局/截图/选择等 UI 细节；
 *     - 面板、预览、设置窗、插件商城的界面动作。
 *
 *   这样 plugin_host 保持“插件生命周期 + 协议路由”，UI 归 UI。
 */
#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include "xjs_plugin_sdk.h"
#include "xjs_sidebar_model.h"

class QWidget;

namespace xjs {

/* 插件枚举窗口时的只读投影；不暴露 XjsHostWindow。 */
struct PluginWindowInfo {
    XjsWindowToken token = 0;
    QString name;
    QString profileId;
    int profileSlot = -1;
    quintptr nativeHandle = 0;
};

/* list.paint ops->Input / ops->Control 声明的一帧控件投影 (rect = 窗口客户区 DIP 绝对坐标, 已扣滚动)。 */
struct PluginListInputSpec {
    int scope = XJS_PAINT_SCOPE_BLOCK;
    int rowIndex = -1;
    int rowFileId = -1;
    int kind = 0;          /* 0 = 文本输入框 (QLineEdit); 1.. = XJS_CONTROL_* 表单控件 */
    QString id;
    QRectF rect;
    QString value;
    bool hasValue = false;       /* valueUtf8 非 NULL (脚本显式声明 value); false = 脚本未声明, 非创建帧不改控件当前值 */
    QString placeholder;
    QString label;         /* Control: 文本标签 */
    QString optionsJson;   /* Control: 选项 JSON (select/radio 数组; slider/spin min/max/step) */
    int flags = 0;         /* bit0 只读; bit1 无边框; bit2 禁用(Control); bit3 可输入(select); bit4 横排(radio) */
};

class IPluginWindowPort {
public:
    virtual ~IPluginWindowPort() = default;

    /* ---- 窗口存在性与枚举 ---- */
    virtual bool HasWindow(XjsWindowToken token) const = 0;
    virtual QVector<PluginWindowInfo> Windows() const = 0;
    virtual XjsWindowToken FindByNative(quintptr nativeHandle) const = 0;
    virtual XjsWindowToken CreateWindowForPlugin(XjsWindowToken inheritFrom, const QString& name) = 0;

    /* ---- 协议 JSON（布局/状态/设置/截图/选择） ---- */
    virtual QJsonObject StateJson(XjsWindowToken token) = 0;
    virtual QJsonObject SettingsJson(XjsWindowToken token) = 0;
    virtual int ApplySettings(XjsWindowToken token, const QJsonObject& members, QString* err) = 0;
    virtual QJsonObject LayoutJson(XjsWindowToken token) = 0;
    virtual QJsonObject SelectionJson(XjsWindowToken token, int maxIds) = 0;
    virtual int Select(XjsWindowToken token, const XjsSelectReq& req, QJsonObject* out) = 0;
    virtual int FileMenu(XjsWindowToken token, const XjsFileMenuReq& req, QJsonObject* out) = 0;
    virtual QJsonObject SnippetJson(XjsWindowToken token, int fileId) = 0;
    virtual int UiProbe(XjsWindowToken token, const QJsonObject& req, QString* err) = 0;
    virtual QJsonObject SkinJson(XjsWindowToken mainToken) = 0;

    /* ---- 界面动作 ---- */
    virtual int WindowCommand(XjsWindowToken token, const QString& cmd) = 0;
    virtual void MoveWindow(XjsWindowToken token, int x, int y, int w, int h) = 0;
    virtual void Activate(XjsWindowToken token) = 0;
    virtual void Toast(XjsWindowToken token, const QString& text, int type) = 0;
    virtual void ApplyExternalUrl(XjsWindowToken token, const QString& url, bool newWindow) = 0;
    /* 插件 url.run：作用于令牌窗，忽略 action/win/save/ql；配置类只认 force=；
       拒绝 hotkey/addmode/delmode 与 run=。false = 参数/执行被拒，err 带原因。 */
    virtual bool ApplyUrlCommand(XjsWindowToken token, const QString& url, QString* err) = 0;
    virtual void SetSidebar(XjsWindowToken token, const QVector<PluginSidebarGroup>& groups) = 0;
    virtual QStringList LastDragPaths(XjsWindowToken token) const = 0;
    virtual unsigned long LastDragEndTick(XjsWindowToken token) const = 0;

    /* ---- 搜索/链/文件 ---- */
    virtual void SetMode(XjsWindowToken token, int mode) = 0;
    virtual void SetText(XjsWindowToken token, const QString& text) = 0;
    virtual QString SearchText(XjsWindowToken token) const = 0;
    virtual void CommitInlineTags(XjsWindowToken token) = 0;
    virtual void RefreshSearch(XjsWindowToken token) = 0;
    virtual void UpdateWindow(XjsWindowToken token) = 0;
    /* list.paint 输入框浮层 (按帧同步; 空表 = 隐藏全部) 与整块图表视图开关 (与 ☰ 菜单同一状态) */
    virtual void SyncListInputs(XjsWindowToken token, const QVector<PluginListInputSpec>& specs) = 0;
    virtual bool SetListBlockMode(XjsWindowToken token, bool on) = 0;
    virtual int GetListBlockMode(XjsWindowToken token) const = 0;
    virtual bool SetSearchText(XjsWindowToken token, const QString& text,
                               const QString& mode, bool execute) = 0;
    virtual bool SetChainText(XjsWindowToken token, const QString& chain,
                              const QString& mode, bool execute) = 0;
    /* 以一组目录设置/并入查询链上的 @路径 胶囊：多目录用 | 并成一颗，其它胶囊保留，
       纯文字尾词让位；随后按整链重搜。空目录由 ClearHostedFolders 单独处理。 */
    virtual bool SetHostedFolders(XjsWindowToken token, const QStringList& dirs,
                                  bool execute) = 0;
    /* 清掉查询链上所有 @路径 胶囊，其它胶囊与纯文字保留，并按剩余链重搜。
       槽位专供 hosted.folders 的空目录语义；不拿 SetChainText 重拼整链，避免误伤用户条件。 */
    virtual bool ClearHostedFolders(XjsWindowToken token) = 0;
    /* 插件运行时模式删除：各窗摘掉引用该来源的胶囊；链变了的窗按当前输入重搜。 */
    virtual void PurgeModeTags(const QString& modeId) = 0;
    virtual QJsonObject ChainJson(XjsWindowToken token) = 0;
    virtual int ToggleHostedTag(XjsWindowToken token, const QString& dim,
                                const QString& value, int op, QByteArray* out) = 0;
    virtual bool OpenFile(XjsWindowToken token, int fileId, bool reveal) = 0;
    virtual QJsonObject CopySelection(XjsWindowToken token, bool cut) = 0;
    virtual QByteArray CapturePng(XjsWindowToken token, int* wOut, int* hOut) = 0;
    virtual void* ResultHandle(XjsWindowToken token) = 0;

    /* ---- 插件面板 ---- */
    virtual void BeginPanel(XjsWindowToken token) = 0;
    virtual void EndPanel(XjsWindowToken token) = 0;
    /* 第一方 Qt 面板容器：每窗一个，插件把 QWidget 子树挂进来；bitmap 插件不用。 */
    virtual QWidget* PanelWidget(XjsWindowToken token) = 0;
    virtual QRect PanelBodyPx(XjsWindowToken token) = 0;
    virtual qreal DevicePixelRatio(XjsWindowToken token) = 0;
    virtual quintptr NativeHandle(XjsWindowToken token) = 0;
    virtual void SetPanelImage(XjsWindowToken token, const QImage& image) = 0;
    virtual void DeliverPreviewBitmap(XjsWindowToken token, int requestId, const QImage& image) = 0;
    virtual void DeliverPreviewText(XjsWindowToken token, int requestId, const QString& text) = 0;
    virtual bool PreviewFileInfo(XjsWindowToken token, int fileId, QString* name) const = 0;

    /* ---- 设置窗 / 插件商城（插件系统内的独立窗口） ---- */
    virtual int SettingsWindowOp(XjsWindowToken mainToken, const QString& op,
                                 const QString& page, QByteArray* out) = 0;
    virtual QByteArray CaptureSettingsPng(XjsWindowToken mainToken, int* wOut, int* hOut) = 0;
    virtual int MarketWindowOp(XjsWindowToken mainToken, const QString& op,
                               const QString& id, QByteArray* out) = 0;
    virtual QByteArray CaptureMarketPng(int* wOut, int* hOut) = 0;
};

} // namespace xjs
