#pragma once
/*
 * xjs_qt_plugin_window_port.h — IPluginWindowPort 的 Qt 宿主实现
 *
 * 这一层是插件宿主与界面之间唯一的翻译器：令牌由 WindowTokenRegistry 解析成
 * XjsHostWindow*；所有布局、状态、截图、设置窗、商城的界面细节都在这里。
 */
#include "xjs_plugin_window_port.h"

namespace xjs {

class XjsHostWindow;

class QtPluginWindowPort final : public IPluginWindowPort {
public:
    QtPluginWindowPort() = default;
    ~QtPluginWindowPort() override = default;

    bool HasWindow(XjsWindowToken token) const override;
    QVector<PluginWindowInfo> Windows() const override;
    XjsWindowToken FindByNative(quintptr nativeHandle) const override;
    XjsWindowToken CreateWindowForPlugin(XjsWindowToken inheritFrom, const QString& name) override;

    QJsonObject StateJson(XjsWindowToken token) override;
    QJsonObject SettingsJson(XjsWindowToken token) override;
    int ApplySettings(XjsWindowToken token, const QJsonObject& members, QString* err) override;
    QJsonObject LayoutJson(XjsWindowToken token) override;
    QJsonObject SelectionJson(XjsWindowToken token, int maxIds) override;
    int Select(XjsWindowToken token, const XjsSelectReq& req, QJsonObject* out) override;
    int FileMenu(XjsWindowToken token, const XjsFileMenuReq& req, QJsonObject* out) override;
    QJsonObject SnippetJson(XjsWindowToken token, int fileId) override;
    int UiProbe(XjsWindowToken token, const QJsonObject& req, QString* err) override;
    QJsonObject SkinJson(XjsWindowToken mainToken) override;

    int WindowCommand(XjsWindowToken token, const QString& cmd) override;
    void MoveWindow(XjsWindowToken token, int x, int y, int w, int h) override;
    void Activate(XjsWindowToken token) override;
    void Toast(XjsWindowToken token, const QString& text, int type) override;
    void ApplyExternalUrl(XjsWindowToken token, const QString& url, bool newWindow) override;
    bool ApplyUrlCommand(XjsWindowToken token, const QString& url, QString* err) override;
    void SetSidebar(XjsWindowToken token, const QVector<PluginSidebarGroup>& groups) override;
    QStringList LastDragPaths(XjsWindowToken token) const override;
    unsigned long LastDragEndTick(XjsWindowToken token) const override;

    void SetMode(XjsWindowToken token, int mode) override;
    void SetText(XjsWindowToken token, const QString& text) override;
    QString SearchText(XjsWindowToken token) const override;
    void CommitInlineTags(XjsWindowToken token) override;
    void RefreshSearch(XjsWindowToken token) override;
    void UpdateWindow(XjsWindowToken token) override;
    void SyncListInputs(XjsWindowToken token, const QVector<PluginListInputSpec>& specs) override;
    bool SetListBlockMode(XjsWindowToken token, bool on) override;
    int GetListBlockMode(XjsWindowToken token) const override;
    bool SetSearchText(XjsWindowToken token, const QString& text,
                       const QString& mode, bool execute) override;
    bool SetChainText(XjsWindowToken token, const QString& chain,
                      const QString& mode, bool execute) override;
    bool SetHostedFolders(XjsWindowToken token, const QStringList& dirs,
                          bool execute) override;
    bool ClearHostedFolders(XjsWindowToken token) override;
    void PurgeModeTags(const QString& modeId) override;
    QJsonObject ChainJson(XjsWindowToken token) override;
    int ToggleHostedTag(XjsWindowToken token, const QString& dim,
                        const QString& value, int op, QByteArray* out) override;
    bool OpenFile(XjsWindowToken token, int fileId, bool reveal) override;
    QJsonObject CopySelection(XjsWindowToken token, bool cut) override;
    QByteArray CapturePng(XjsWindowToken token, int* wOut, int* hOut) override;
    void* ResultHandle(XjsWindowToken token) override;

    void BeginPanel(XjsWindowToken token) override;
    void EndPanel(XjsWindowToken token) override;
    QWidget* PanelWidget(XjsWindowToken token) override;
    QRect PanelBodyPx(XjsWindowToken token) override;
    qreal DevicePixelRatio(XjsWindowToken token) override;
    quintptr NativeHandle(XjsWindowToken token) override;
    void SetPanelImage(XjsWindowToken token, const QImage& image) override;
    void DeliverPreviewBitmap(XjsWindowToken token, int requestId, const QImage& image) override;
    void DeliverPreviewText(XjsWindowToken token, int requestId, const QString& text) override;
    bool PreviewFileInfo(XjsWindowToken token, int fileId, QString* name) const override;

    int SettingsWindowOp(XjsWindowToken mainToken, const QString& op,
                         const QString& page, QByteArray* out) override;
    QByteArray CaptureSettingsPng(XjsWindowToken mainToken, int* wOut, int* hOut) override;
    int MarketWindowOp(XjsWindowToken mainToken, const QString& op,
                       const QString& id, QByteArray* out) override;
    QByteArray CaptureMarketPng(int* wOut, int* hOut) override;

private:
    XjsHostWindow* Host(XjsWindowToken token) const;
};

} // namespace xjs
