#pragma once
/*
 * xjs_url_protocol.h — snailsearch:// URL 协议的唯一实现入口
 *
 * 【职责】解析 URL、动作与目标窗、force 闸、全部查询/窗口参数、文件动作、确认回执、
 *         插件 url.run 受限入口、命令行取 URL。宿主窗只保留薄转发，不再自己解析 URL。
 * 【边界】不做协议注册（仍在 xjs_shell）；不持有窗口；所有状态落在目标窗及其档案。
 */
#include <QString>
#include <QStringList>

namespace xjs {

class XjsHostWindow;
struct UrlReq;   /* 解析结果，定义只在 xjs_url_protocol.cpp */

class UrlProtocol final {
public:
    static UrlProtocol& Instance();

    /* 宿主窗转发入口。origin = 收到 URL 的窗口；allowNewWindow=false 表示本次进程
       冷启动/子进程转发，new 动作落到 origin 自己。 */
    void ApplyExternal(const QString& url, XjsHostWindow* origin, bool allowNewWindow,
                       bool existed);

    /* 插件 url.run：只作用于令牌窗，忽略 action/win/save/ql；配置类只认 force；
       拒绝 hotkey/addmode/delmode 与 run=。失败时 err 带原因。 */
    bool ApplyFromTextTo(XjsHostWindow* target, const QString& url, QString* err);

    /* 命令行：独立参数里找 snailsearch://；没有则找 `/dir <路径>` 合成快速启动 URL。
       fromDir 只用来标记冷启动 /dir，宿主据此等首次扫描结束再应用。 */
    static bool ExtractFromArguments(const QStringList& args, QString* url,
                                     bool* fromDir = nullptr);

    /* 插件 url.run 执行期间为真：宿主 StartSearch 跳过插件输入接管，避免自递归。 */
    static bool CommandInFlight();

private:
    UrlProtocol() = default;
    void ApplyRequest(XjsHostWindow* w, const UrlReq& req, bool existed, bool ui,
                      bool activate, QString* err);
};

} // namespace xjs
