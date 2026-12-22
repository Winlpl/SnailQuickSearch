#pragma once
/*
 * xjs_shell.h — 系统集成（URL 协议注册 / 开机自启动）
 *
 * 【口径】只做"注册与注销"，不在这里拼命令行：命令行走 applicationFilePath，
 *        避免仓库路径进项目文件（跨平台同理）。
 */
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace xjs {

/* 启动参数口径：--autostart 是计划任务登录启动，按交互式进程处理（单实例/托盘/热键照常），
   但不主动弹主窗；其余 --xxx 是抓帧/回归自动化。 */
inline bool IsAutoStartLaunch(const QStringList& args) {
    return args.size() > 1 && args.at(1) == QStringLiteral("--autostart");
}
inline bool IsAutomationLaunch(const QStringList& args) {
    if (args.size() <= 1) return false;
    if (args.contains(QStringLiteral("--autostart"))) return false;
    /* 提权标记不是业务参数：`--elevated --elevate-ready=…` 可能排在最前，
       不能因此把正常交互进程误判成抓帧/回归进程（否则托盘/热键/单实例全丢）。 */
    for (int i = 1; i < args.size(); ++i) {
        const QString& a = args.at(i);
        if (a == QStringLiteral("--elevated") ||
            a.startsWith(QStringLiteral("--elevate-ready=")))
            continue;
        return a.startsWith(QStringLiteral("--"));
    }
    return false;
}

/* snailsearch:// 协议：Windows 写 HKCU\Software\Classes；Linux 写 x-scheme-handler
   的 .desktop + mimeapps.list；macOS 非 .app bundle 形态不注册（返回 false）。 */
bool SetUrlProtocol(bool on);
bool IsUrlProtocolRegistered();

#ifdef Q_OS_WIN
/* 当前进程是否以管理员权限运行（读进程令牌 TokenElevation）。 */
bool IsProcessElevated();

/* Windows 启动自提权（参照 既有实现，仅 Windows）：
   普通权限启动时用 ShellExecuteEx("runas") 重启自身，透传原命令行并追加
   `--elevated --elevate-ready=<事件名>` 防止重复提权。
   返回 true  = 新管理员实例已启动并回执，调用方必须立刻退出；
   返回 false = 已提权 / 标准账户不可提权 / UAC 取消 / 启动失败，调用方继续当前实例。 */
bool TryRelaunchAsAdmin();

/* 运行中提权重启（设置页按钮用）：当前实例已持有单实例互斥，不能像启动时那样
   先拉起子进程再等回执。这里启动一个提权的 PowerShell 等待当前 PID 退出，再带
   --elevated 启动新实例；返回 true 后调用方必须走正常退出（落盘/释放互斥）。
   返回 false = 已提权 / 标准账户不可提权 / UAC 取消 / 启动器失败。 */
bool RelaunchAsAdminAfterExit();

/* 提权重启出来的新实例在窗口就绪后调用：向等待中的父进程发“已启动”回执。
   非提权启动（命令行无 --elevate-ready=）时无副作用。 */
void SignalElevateReady();
#endif

/* 开机自启动：Windows 计划任务（登录触发，管理员进程用 HighestAvailable，标准进程用
   LeastPrivilege）；Linux 写 ~/.config/autostart；macOS 写 ~/Library/LaunchAgents。 */
bool SetStartWithWindows(bool on);
bool IsStartWithWindows();

/* 资源管理器右键菜单（HKCU）：文件夹 / 目录空白处 / 驱动器三处动词。
   text = 当前语言菜单文案；命令固定为 `"<exe>" /dir "%V"`（路径不拼进 URL）。
   Linux/macOS 没有跨桌面统一的同款动词注册接口，返回 false。 */
bool SetExplorerMenu(bool on, const QString& text);
bool IsExplorerMenuRegistered();

/* 系统原生 Shell 上下文菜单（IContextMenu，资源管理器同款：带图标、第三方右键扩展、
   系统圆角与阴影）：列表/目录树单选右键用。paths 必须恰好 1 个绝对路径（多选时调用方
   回退自绘菜单，保证多选动作齐全）。hwnd = Qt 顶层窗口 winId。
   返回 true = 已弹出并处理完（含用户取消）；false = 创建失败，调用方回退自绘/QMenu。 */
bool ShowShellContextMenu(void* hwnd, int x, int y, const QStringList& paths);

/* 磁盘文件属性位（属性窗展示用，不依赖索引可选字段）：
   Windows 直接取 FILE_ATTRIBUTE_*；Linux/macOS 归一为同一套位口径
   （只读 0x1 / 隐藏 0x2 / 目录 0x10 / 重解析点(符号链接) 0x400）。
   路径不存在或读不到返回 false，不写 *out。 */
bool ReadDiskAttributes(const QString& path, quint32* out);

/* 系统“属性”对话框（右键 → 属性 / Alt+Enter）：Windows 走 shell 谓词；macOS 走
   Finder“显示简介”；Linux 无统一接口，返回 false。
   多选重载 = 一个合并属性表（Windows SHMultiFileProperties）；空表/单路径回落单对象。 */
bool ShowProperties(const QString& path);
bool ShowProperties(const QStringList& paths);

/* 打开路径（列表回车/双击/预览命令）：
   inheritElevation=true = 以本程序令牌打开（管理员启动则目标也管理员）；
   false = 借 Explorer 的 Shell 通道打开（标准权限，Shell 专有动词也能走）；
   async=true = 工作线程里启动，关联程序响应慢不卡 UI。
   Linux/macOS 没有提权分支，inheritElevation 忽略；async 由 xdg-open / open 分离启动实现。 */
bool OpenPath(const QString& path, bool inheritElevation, bool async);

/* 「打开方式」子菜单的一条推荐应用：显示名 + 该应用的图标（取不到时为空）。 */
struct OpenWithEntry {
    QString name;
    QPixmap icon;
};

/* 「打开方式」子菜单：按扩展名枚举系统为该类型登记的推荐应用（Windows 走
   SHAssocEnumHandlers 推荐档，与资源管理器「打开方式」子菜单同源；显示名取
   IAssocHandler::GetUIName，图标取 IAssocHandler::GetIconLocation）。枚举顺序与
   OpenWithApp 的 index 一致；无扩展名 / 无推荐应用时返回空表（Linux/macOS 恒空）。 */
QVector<OpenWithEntry> OpenWithApps(const QString& path);

/* 用 OpenWithApps 的第 index 项打开 path（Windows：工作线程里取同一份枚举的
   IAssocHandler::Invoke，不卡宿主 UI）。Linux/macOS 返回 false。 */
bool OpenWithApp(const QString& path, int index);

/* 「选择其他应用」：拉起系统「选择一个应用以打开此文件」选择器（Windows 直接启动
   C:\Windows\System32\OpenWith.exe <path>，选择器里可浏览本机任意程序/仅用一次）。
   Linux/macOS 返回 false。 */
bool OpenWithChooseOther(const QString& path);

/* 在文件管理器里定位路径（Ctrl+Enter 定位 / 预览定位）：Windows/macOS 选中该项；
   Linux 优先 org.freedesktop.FileManager1.ShowItems，没有该服务时打开父目录。 */
bool RevealInFolder(const QString& path);

} // namespace xjs
