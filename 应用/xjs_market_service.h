#pragma once
/*
 * xjs_market_service.h — 插件商城应用层服务（2026-12-24）
 *
 * 【职责】带 平台 + 宿主版本 请求 GET /api/plugins，维护远程可安装插件目录；
 *        安装时下载匹配当前平台的 .zip、校验 SHA256，再交给平台侧安装端口
 *        （解压到 plugins/<标识>/ 并登记清单，实现在 平台/xjs_plugin_install.cpp）。
 *        更新走同一条下载/校验/解压管线，replace=true 交给平台侧：先通知插件退出并
 *        卸载旧版（旧目录移入 .trash、保留 data/），再换入新版本并恢复原启用状态。
 * 【边界】只依赖 QtCore/QtNetwork，不认识窗口和插件宿主；界面订阅信号后刷新，
 *        安装端口由 main 启动时用 SetInstaller 注入，避免应用层直接 include 平台层。
 * 【配置】服务器地址默认 https://www.xunjieso.com；本机联调可用环境变量
 *        XJS_MARKET_BASE=http://127.0.0.1:18080 覆盖（只用于开发/测试）。
 */
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace xjs {

struct MarketPlugin {
    QString id;
    QString name;
    QString version;
    QString author;
    QString category;    // 服务端分类白名单（AI 与自动化 / 预览与图表 / 侧边栏 / 文件与磁盘 / 搜索与连接）
    QString desc;
    QString detail;      // 可选「详情」长说明（空 = 详情页沿用简介）
    QStringList shots;   // 可选「截图」图片地址（已解析为 http(s) 绝对地址）
    QString videoUrl;    // 可选「视频」演示地址（已解析为 http(s) 绝对地址）
    QString videoCover;  // 可选「视频封面」图片地址
    QString minHost;
    QString platform;
    QString sizeText;
    QString sha256;      // 64 位十六进制大写（去掉 "SHA256 " 前缀）；空 = 记录没带有效校验，拒绝安装
    QString downloadUrl; // 必须是 http(s) 绝对地址
    bool official = false; // 官网平台记录里的「签名」通过内置公钥校验（仅表示包来源）
};

class PluginMarketService : public QObject {
    Q_OBJECT
public:
    /* 平台侧安装端口（replace=false 新安装 / replace=true 热更新）：
       - 开始解压/校验压缩包前返回 true；之后经 onProgress 报告解压进度（percent=-1 表示总量未知），
         结束（无论成败）必须调用一次 onDone。
       - 立即失败（参数/临时文件/压缩包校验不过等）返回 false 并写 err，此时不得再调用回调。 */
    using InstallProgressFn = std::function<void(int percent, qint64 done, qint64 total)>;
    using InstallDoneFn = std::function<void(bool ok, const QString& err)>;
    using Installer = std::function<bool(const QString& id, const QString& zipPath, bool replace,
                                         InstallProgressFn onProgress, InstallDoneFn onDone,
                                         QString* err)>;

    static PluginMarketService& Instance();

    void SetInstaller(Installer installer);

    /* 发起查询；在途时忽略。完成后发 catalogChanged()。 */
    void RefreshCatalog();
    /* 开始下载并安装（异步）；立即失败返回 false 并写 err，成功启动后完成时发 installFinished。 */
    bool Install(const QString& id, QString* err = nullptr);
    /* 开始下载并热更新已安装插件（异步）：下载校验解压到暂存目录后，由安装端口通知旧插件退出、
       卸载旧版并换入新版（保留 data/ 与启用状态）。同一时刻只允许一个安装/更新任务。 */
    bool Update(const QString& id, QString* err = nullptr);

    const QVector<MarketPlugin>& Catalog() const { return m_catalog; }
    /* idle / loading / ready / error */
    QString Status() const { return m_status; }
    QString ErrorText() const { return m_error; }
    /* 正在安装/更新的插件标识；空 = 空闲 */
    QString InstallingId() const { return m_installingId; }
    /* 正在执行的是否为热更新（false = 新安装） */
    bool InstallingIsUpdate() const { return m_installingReplace; }
    /* 安装阶段：download / verify / extract；空 = 未在安装 */
    QString InstallingPhase() const { return m_installingPhase; }
    /* 当前阶段进度 0..100；-1 = 总量未知（显示进行中即可） */
    int InstallingPercent() const { return m_installingPercent; }
    qint64 InstallingDone() const { return m_installingDone; }
    qint64 InstallingTotal() const { return m_installingTotal; }
    QString PlatformId() const;

signals:
    /* 目录 / 状态 / 安装中标记变化：界面据此重载商城窗 */
    void catalogChanged();
    /* 安装进度变化（download/verify/extract；percent=-1 表示总量未知）；界面可原地刷新该行 */
    void installProgress(const QString& id, const QString& phase, int percent,
                         qint64 done, qint64 total);
    /* 一次安装结束（ok=false 时 error 为原因）；随后会发 catalogChanged() 刷新列表 */
    void installFinished(const QString& id, bool ok, const QString& error);

private:
    explicit PluginMarketService(QObject* parent = nullptr);
    bool StartInstall(const QString& id, bool replace, QString* err);
    void SetInstallProgress(const QString& id, const QString& phase, int percent,
                            qint64 done, qint64 total, bool force = false);
    void EndInstall(const QString& id, bool ok, const QString& error, const QString& tmpPath);

    Installer m_installer;
    QVector<MarketPlugin> m_catalog;
    QString m_status = QStringLiteral("idle");
    QString m_error;
    QString m_installingId;
    QString m_installingSha;
    QString m_installingTmp;
    QString m_installingPhase;
    bool m_installingReplace = false;
    int m_installingPercent = 0;
    qint64 m_installingDone = 0;
    qint64 m_installingTotal = 0;
    qint64 m_lastProgressEmitMs = 0;
};

} // namespace xjs