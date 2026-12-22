#include "xjs_shell.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDebug>
#include <QSettings>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <servprov.h>
#include <exdisp.h>
#include <oleauto.h>
#include <shlwapi.h>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shlwapi.lib")

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <string>
#include <thread>
#include <vector>
#endif

namespace xjs {

#ifdef Q_OS_WIN
namespace {
const QString kRunKey = QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
const QString kRunValue = QStringLiteral("SnailQuickSearch");
/* 计划任务名刻意与旧版宿主分开：同一台机器可能两版并存，不能互相覆盖任务目标。 */
constexpr wchar_t kAutoStartTask[] = L"SnailQuickSearch_Qt_autostart";
/* 三处右键动词：文件夹 / 目录空白处 / 驱动器（参照 xjs_urlreg.cpp 同键位） */
const wchar_t* const kExplorerMenuVerbs[] = {
    L"Software\\Classes\\Directory\\shell\\SnailQuickSearch",
    L"Software\\Classes\\Directory\\Background\\shell\\SnailQuickSearch",
    L"Software\\Classes\\Drive\\shell\\SnailQuickSearch",
};

/* -1 = 未查；0 = 不存在；1 = 存在；2 = 查询失败（schtasks 被拦/路径异常）。
   设置页每次重建都会问一次状态，会话级缓存避免反复拉起 schtasks 卡 UI。 */
int s_autoStartTaskState = -1;

bool TokenIsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD cb = sizeof(elevation);
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &cb);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated;
}

/* 当前账户“能不能提权”：管理员账户在 UAC 过滤令牌下是 Limited；
   标准账户是 Default 且没有 LinkedToken —— 这种情况不弹“输入管理员密码”的 UAC，
   否则普通用户每次启动都会被凭据框拦住（与 既有实现 XjsCanElevate 同口径）。 */
bool TokenCanElevate() {
    if (TokenIsElevated()) return true;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
    DWORD cb = sizeof(type);
    bool can = false;
    if (GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &cb)) {
        if (type == TokenElevationTypeLimited) {
            can = true;
        } else {
            TOKEN_LINKED_TOKEN linked{};
            DWORD linkedCb = sizeof(linked);
            if (GetTokenInformation(token, TokenLinkedToken, &linked, sizeof(linked), &linkedCb)) {
                can = true;
                if (linked.LinkedToken) CloseHandle(linked.LinkedToken);
            }
        }
    }
    CloseHandle(token);
    return can;
}

/* 取 GetCommandLineW 中 argv[0] 之后的原始尾巴：不改写用户参数里的引号/空格，
   提权重启时原样透传（URL 里可能带 & 与百分号编码，重新拼接容易走样）。 */
QString RawArgumentsAfterExe() {
    LPCWSTR p = GetCommandLineW();
    if (!p) return QString();
    if (*p == L'"') {
        ++p;
        while (*p && *p != L'"') ++p;
        if (*p == L'"') ++p;
    } else {
        while (*p && *p != L' ' && *p != L'\t') ++p;
    }
    while (*p == L' ' || *p == L'\t') ++p;
    return QString::fromWCharArray(p);
}

/* 只用于日志：把常见 ShellExecuteEx 失败码翻成人话，不弹窗、不改变“继续普通权限运行”的决策。 */
QString ElevationErrorText(DWORD err) {
    switch (err) {
    case ERROR_CANCELLED: return QStringLiteral("用户取消了 UAC");
    case ERROR_ELEVATION_REQUIRED: return QStringLiteral("需要提升权限");
    case ERROR_ACCESS_DENIED: return QStringLiteral("拒绝访问");
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: return QStringLiteral("可执行文件路径不存在");
    case ERROR_BAD_FORMAT: return QStringLiteral("可执行文件格式无效");
    case ERROR_NOT_ENOUGH_MEMORY: return QStringLiteral("内存不足");
    default: return QStringLiteral("错误码 %1").arg(err);
    }
}

QString ReadyEventFromArgs(const QStringList& args, bool* found = nullptr) {
    if (found) *found = false;
    for (const QString& a : args) {
        if (!a.startsWith(QStringLiteral("--elevate-ready="))) continue;
        const QString name = a.mid(QStringLiteral("--elevate-ready=").size());
        if (!name.isEmpty()) {
            if (found) *found = true;
            return name;
        }
    }
    return QString();
}

int RunSchtasks(const std::wstring& args) {
    wchar_t sysDir[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return -1;
    const std::wstring exe = std::wstring(sysDir) + L"\\schtasks.exe";
    std::wstring cmd = std::wstring(L"schtasks.exe ") + args;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, 15000);   /* 创建/查询一般秒回，15 秒兜底 */
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return int(code);
}

void InvalidateTaskState() { s_autoStartTaskState = -1; }

int QueryTaskState() {
    if (s_autoStartTaskState < 0) {
        const int r = RunSchtasks(std::wstring(L"/query /tn \"") + kAutoStartTask + L"\"");
        s_autoStartTaskState = (r == 0) ? 1 : (r == 1 ? 0 : 2);
    }
    return s_autoStartTaskState;
}

bool RemoveRunValue() {
    QSettings reg(kRunKey, QSettings::NativeFormat);
    reg.remove(kRunValue);
    reg.sync();
    return reg.status() == QSettings::NoError;
}

bool CreateAutoStartTask() {
    const std::wstring exe =
        QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    if (exe.empty()) return false;
    /* 标准权限也能注册“仅当前用户登录”的任务；不写 UserId 的 onlogon 会被系统当成
       所有用户登录触发，schtasks 直接 ACCESS_DENIED（实测 Medium 权限）。 */
    const QString domain = qEnvironmentVariable("USERDOMAIN");
    const QString name = qEnvironmentVariable("USERNAME");
    const QString user = domain.isEmpty() ? name : (domain + QStringLiteral("\\") + name);
    if (user.isEmpty()) return false;
    auto esc = [](const std::wstring& s) {
        std::wstring o;
        for (wchar_t c : s) {
            if (c == L'&') o += L"&amp;";
            else if (c == L'<') o += L"&lt;";
            else if (c == L'>') o += L"&gt;";
            else if (c == L'"') o += L"&quot;";
            else o += c;
        }
        return o;
    };
    std::wstring xml;
    xml += L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n";
    xml += L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n";
    xml += L"  <RegistrationInfo>\r\n";
    xml += L"    <Description>" + esc(L"蜗牛快搜开机自启动 (登录时触发)") + L"</Description>\r\n";
    xml += L"  </RegistrationInfo>\r\n";
    xml += L"  <Triggers>\r\n    <LogonTrigger>\r\n      <Enabled>true</Enabled>\r\n";
    xml += L"      <UserId>" + esc(user.toStdWString()) + L"</UserId>\r\n";
    xml += L"    </LogonTrigger>\r\n  </Triggers>\r\n";
    xml += L"  <Principals>\r\n    <Principal id=\"Author\">\r\n";
    xml += L"      <UserId>" + esc(user.toStdWString()) + L"</UserId>\r\n";
    xml += L"      <LogonType>InteractiveToken</LogonType>\r\n";
    /* 当前进程是管理员 → 任务也用最高权限；标准进程 → 最低权限，避免登录时无谓提权。 */
    xml += TokenIsElevated() ? L"      <RunLevel>HighestAvailable</RunLevel>\r\n"
                             : L"      <RunLevel>LeastPrivilege</RunLevel>\r\n";
    xml += L"    </Principal>\r\n  </Principals>\r\n";
    xml += L"  <Settings>\r\n";
    xml += L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n";
    xml += L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n";
    xml += L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n";
    xml += L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n";
    xml += L"    <StartWhenAvailable>false</StartWhenAvailable>\r\n";
    xml += L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\r\n";
    xml += L"    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>\r\n";
    xml += L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n";
    xml += L"    <Enabled>true</Enabled>\r\n";
    xml += L"    <Hidden>false</Hidden>\r\n";
    xml += L"    <RunOnlyIfIdle>false</RunOnlyIfIdle>\r\n";
    xml += L"    <WakeToRun>false</WakeToRun>\r\n";
    xml += L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n";
    xml += L"    <Priority>7</Priority>\r\n";
    xml += L"  </Settings>\r\n";
    xml += L"  <Actions Context=\"Author\">\r\n    <Exec>\r\n";
    xml += L"      <Command>" + esc(exe) + L"</Command>\r\n";
    xml += L"      <Arguments>--autostart</Arguments>\r\n";
    xml += L"    </Exec>\r\n  </Actions>\r\n";
    xml += L"</Task>\r\n";

    const QString xmlPath = XjsPathJoin(QDir::tempPath(), QStringLiteral("snailqt_autostart.xml"));
    const QString qxml = QString::fromStdWString(xml);
    QFile f(xmlPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bom("\xFF\xFE", 2);
    const QByteArray body(reinterpret_cast<const char*>(qxml.utf16()),
                          static_cast<int>(qxml.size() * sizeof(char16_t)));
    const bool written = f.write(bom) == 2 && f.write(body) == body.size();
    f.close();
    if (!written) {
        QFile::remove(xmlPath);
        return false;
    }
    const bool ok = RunSchtasks(std::wstring(L"/create /tn \"") + kAutoStartTask + L"\" /xml \"" +
                                QDir::toNativeSeparators(xmlPath).toStdWString() + L"\" /f")
                    == 0;
    QFile::remove(xmlPath);
    return ok;
}
} // namespace

bool IsProcessElevated() { return TokenIsElevated(); }

bool TryRelaunchAsAdmin() {
    if (TokenIsElevated()) return false;

    const QStringList args = QCoreApplication::arguments();
    if (args.contains(QStringLiteral("--elevated"))) return false;   /* 防重复提权 */
    /* 标准账户（没有管理员组令牌）不提权：runas 会弹“输入管理员密码”的凭据框，
       普通用户每次启动都被拦住，且大概率直接取消。 */
    if (!TokenCanElevate()) return false;

    /* 父进程先建事件，子进程启动成功后 SetEvent；父进程只有收到回执才退出。 */
    const QString readyName = QStringLiteral("Local\\SnailQt_ElevateReady_%1_%2")
                                  .arg(GetCurrentProcessId())
                                  .arg(GetTickCount64(), 0, 16);
    const std::wstring readyNameW = readyName.toStdWString();
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, readyNameW.c_str());

    /* 原命令行原样透传，再追加防重入标记与回执事件名。 */
    std::wstring params = RawArgumentsAfterExe().toStdWString();
    if (!params.empty()) params += L' ';
    params += L"--elevated --elevate-ready=";
    params += readyNameW;

    const std::wstring exePath =
        QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();

    /* Qt 在 Windows 上一般已经初始化 COM；RPC_E_CHANGED_MODE 不影响 ShellExecuteEx，
       照旧调用，只有本次真正初始化成功才配对 CoUninitialize。 */
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exePath.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;

    const BOOL launched = ShellExecuteExW(&sei);
    const DWORD launchErr = launched ? ERROR_SUCCESS : GetLastError();
    if (SUCCEEDED(coHr)) CoUninitialize();

    if (!launched) {
        /* 1223 用户取消 / 740 需要提升 / 5 拒绝访问 / 2/3 路径不存在：
           一律回落普通权限继续运行，绝不退出当前实例。 */
        qWarning().noquote() << "提权重启失败:" << ElevationErrorText(launchErr);
        if (ready) CloseHandle(ready);
        return false;
    }

    bool childReady = false;
    if (ready && sei.hProcess) {
        HANDLE waits[2] = {ready, sei.hProcess};
        const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, 30000);
        if (wait == WAIT_OBJECT_0) {
            childReady = true;   /* 新实例已到“窗口就绪”并回执 */
        } else if (wait == WAIT_OBJECT_0 + 1) {
            DWORD code = 0;
            GetExitCodeProcess(sei.hProcess, &code);
            qWarning().noquote() << "提权重启的新实例提前退出, code=" << code;
        } else {
            qWarning().noquote() << "提权重启等待新实例回执超时";
        }
    } else if (sei.hProcess) {
        /* 事件创建失败时的兜底：至少等新进程把 GUI 消息队列跑起来 */
        childReady = WaitForInputIdle(sei.hProcess, 30000) == 0;
    } else {
        childReady = true;   /* 没有进程句柄：ShellExecuteEx 成功即视为已交棒 */
    }

    if (sei.hProcess) CloseHandle(sei.hProcess);
    if (ready) CloseHandle(ready);
    return childReady;
}

bool RelaunchAsAdminAfterExit() {
    if (TokenIsElevated()) return false;
    const QStringList args = QCoreApplication::arguments();
    if (args.contains(QStringLiteral("--elevated"))) return false;
    if (!TokenCanElevate()) return false;

    const QString exePath = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    QString escapedExe = exePath;
    escapedExe.replace(QLatin1Char('\''), QStringLiteral("''"));

    // PowerShell 先等父 PID 消失（父进程还要保存数据库），再启动管理员实例。
    // 不能在这里先启动子进程：当前进程仍持有单实例互斥，子进程会把自己转交给旧实例。
    const QString command =
        QStringLiteral("-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -Command "
                       "\"Wait-Process -Id %1 -ErrorAction SilentlyContinue; "
                       "Start-Process -FilePath '%2' -ArgumentList '--elevated'\"")
            .arg(GetCurrentProcessId())
            .arg(escapedExe);

    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"powershell.exe";
    sei.lpParameters = reinterpret_cast<LPCWSTR>(command.utf16());
    sei.nShow = SW_HIDE;

    const BOOL launched = ShellExecuteExW(&sei);
    const DWORD launchErr = launched ? ERROR_SUCCESS : GetLastError();
    if (SUCCEEDED(coHr)) CoUninitialize();
    if (sei.hProcess) CloseHandle(sei.hProcess);
    if (!launched) {
        qWarning().noquote() << "运行中提权重启失败:" << ElevationErrorText(launchErr);
        return false;
    }
    return true;
}

void SignalElevateReady() {
    bool found = false;
    const QString name = ReadyEventFromArgs(QCoreApplication::arguments(), &found);
    if (!found) return;
    const std::wstring nameW = name.toStdWString();
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, nameW.c_str());
    if (!ev) return;
    SetEvent(ev);
    CloseHandle(ev);
}
#endif

bool SetUrlProtocol(bool on) {
#ifdef Q_OS_WIN
    QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\snailsearch"), QSettings::NativeFormat);
    if (!on) {
        reg.remove(QString());
        reg.sync();
        return reg.status() == QSettings::NoError;   /* 注销失败（ACL/策略）也要如实回 false */
    }
    /* 注册表命令必须是原生反斜杠路径：ShellExecute 解析协议关联时不像
       CreateProcess 那样容忍正斜杠，写 "D:/..." 会直接回 1155（无关联），
       用户在浏览器/资源管理器点 snailsearch:// 就毫无反应。 */
    const QString cmd = QStringLiteral("\"%1\" \"%2\"")
                            .arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()),
                                 QStringLiteral("%1"));
    reg.setValue(QStringLiteral("."), QStringLiteral("URL:snailsearch Protocol"));
    reg.setValue(QStringLiteral("URL Protocol"), QString());
    reg.setValue(QStringLiteral("shell/open/command/."), cmd);
    reg.sync();
    return reg.status() == QSettings::NoError;
#else
    (void)on;
    return false;
#endif
}

bool IsUrlProtocolRegistered() {
#ifdef Q_OS_WIN
    QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\snailsearch"), QSettings::NativeFormat);
    return reg.contains(QStringLiteral("shell/open/command/."));
#else
    return false;
#endif
}

/* 系统原生 Shell 上下文菜单（IContextMenu）：与资源管理器右键完全同源 —— 系统绘制、
   带图标与第三方右键扩展（解压/杀毒/图片工具等）。
   流程：逐路径 SHParseDisplayName → SHBindToParent 取父文件夹 + 相对 PIDL；
   全部同文件夹 → 用"一个 IContextMenu 带全部项"（复制/剪切/删除才作用于整个选中集）；
   跨文件夹 → 返回 false（调用方回退自绘/QMenu，避免合并菜单只作用一项的错语义）→
   IShellFolder::GetUIObjectOf(IID_IContextMenu) → QueryContextMenu 填一个弹出菜单 →
   TrackPopupMenuEx 取命令 → InvokeCommand 让 shell 自己执行动词。 */
bool ShowShellContextMenu(void* hwndV, int x, int y, const QStringList& paths) {
#ifdef Q_OS_WIN
    HWND hwnd = static_cast<HWND>(hwndV);
    if (!hwnd || paths.isEmpty()) return false;
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::vector<PIDLIST_ABSOLUTE> absPidls;
    std::vector<IShellFolder*> folders;
    std::vector<PCUITEMID_CHILD> children;
    QString firstParent;
    bool same = true;
    for (const QString& path : paths) {
        if (path.isEmpty()) { same = false; break; }
        PIDLIST_ABSOLUTE pidl = nullptr;
        SFGAOF attrs = 0;
        const std::wstring p = QDir::toNativeSeparators(path).toStdWString();
        if (FAILED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, &attrs)) || !pidl) {
            same = false;
            break;
        }
        IShellFolder* folder = nullptr;
        PCUITEMID_CHILD child = nullptr;
        if (FAILED(SHBindToParent(pidl, IID_IShellFolder,
                                  reinterpret_cast<void**>(&folder), &child)) || !folder || !child) {
            CoTaskMemFree(pidl);
            same = false;
            break;
        }
        /* 父目录同一性：字符串比较（大小写不敏感）。同一目录的多项才能塞进
           一个 IContextMenu，复制/剪切/删除才会作用于整个选中集。 */
        const QString parent = QFileInfo(path).absolutePath();
        if (firstParent.isEmpty()) firstParent = parent;
        else if (QString::compare(firstParent, parent, Qt::CaseInsensitive) != 0) same = false;
        absPidls.push_back(pidl);
        folders.push_back(folder);
        children.push_back(child);
        if (!same) break;
    }
    bool shown = false;
    /* 取 IContextMenu 两条路：
       ① 同一父目录 → 父 IShellFolder::GetUIObjectOf 一次传全部 child（最完整，含文件夹专属动词）；
       ② 跨目录 → SHCreateDefaultContextMenu（DEFCONTEXTMENU 以 Desktop 为 psf、绝对 pidl 为
          cidl/apidl）——资源管理器与同类文件管理器的多选右键就是它，复制/剪切/属性作用于全部项。 */
    IContextMenu* pcm = nullptr;
    if (same && !children.empty() && !firstParent.isEmpty()) {
        const HRESULT hr = folders.front()->GetUIObjectOf(
            hwnd, static_cast<UINT>(children.size()), children.data(), IID_IContextMenu, nullptr,
            reinterpret_cast<void**>(&pcm));
        if (FAILED(hr)) pcm = nullptr;
    } else if (!absPidls.empty()) {
        /* 跨目录：SHCreateShellItemArrayFromIDLists 先把各项装成 IShellItemArray，
           再 BindToHandler(BHID_AssociationArray) 取 IQueryAssociations 塞进
           DEFCONTEXTMENU::punkAssociationInfo —— shell 靠它生成"使用 X 编辑"这类
           文件类型关联动词；少了它只用 Desktop psf 只能出打开/复制/剪切等基础项。 */
        IShellItemArray* psia = nullptr;
        HRESULT hr = SHCreateShellItemArrayFromIDLists(
            static_cast<UINT>(absPidls.size()),
            reinterpret_cast<PCIDLIST_ABSOLUTE_ARRAY>(
                const_cast<void*>(reinterpret_cast<const void*>(absPidls.data()))),
            &psia);
        if (SUCCEEDED(hr) && psia) {
            IQueryAssociations* pqia = nullptr;
            if (FAILED(psia->BindToHandler(nullptr, BHID_AssociationArray, IID_IQueryAssociations,
                                           reinterpret_cast<void**>(&pqia)))
                || !pqia) {
                pqia = nullptr;
            }
            IShellFolder* desktop = nullptr;
            if (SUCCEEDED(SHGetDesktopFolder(&desktop)) && desktop) {
                DEFCONTEXTMENU dcm{};
                dcm.hwnd = hwnd;
                dcm.psf = desktop;
                dcm.cidl = static_cast<UINT>(absPidls.size());
                dcm.apidl = reinterpret_cast<PCUITEMID_CHILD_ARRAY>(
                    const_cast<void*>(reinterpret_cast<const void*>(absPidls.data())));
                dcm.punkAssociationInfo = pqia;
                hr = SHCreateDefaultContextMenu(&dcm, IID_IContextMenu,
                                                reinterpret_cast<void**>(&pcm));
                if (FAILED(hr)) pcm = nullptr;
                desktop->Release();
            }
            if (pqia) pqia->Release();
            psia->Release();
        }
    }
    if (pcm) {
        /* TrackPopupMenu 要求 owner 窗口为前台窗口，否则菜单弹出后立即被取消
           （宿主在后台时表现为"闪一下就没了"）。资源管理器同样先置前台再弹菜单。 */
        if (GetForegroundWindow() != hwnd) SetForegroundWindow(hwnd);
        HMENU hMenu = CreatePopupMenu();
        if (hMenu) {
            /* 命令段 1..0x6FFF；QueryContextMenu 返回"最高命令 id 偏移"，0 = 没加项 */
            const UINT idFirst = 1;
            const UINT idLast = 0x6FFF;
            const UINT maxRel = pcm->QueryContextMenu(hMenu, 0, idFirst, idLast, CMF_NORMAL);
            if (maxRel > 0) {
                const UINT cmd = TrackPopupMenuEx(
                    hMenu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
                    x, y, hwnd, nullptr);
                if (cmd >= idFirst && cmd <= idLast) {
                    CMINVOKECOMMANDINFOEX ici{};
                    ici.cbSize = sizeof(ici);
                    ici.hwnd = hwnd;
                    ici.lpVerb = MAKEINTRESOURCEA(cmd - idFirst);
                    ici.lpVerbW = MAKEINTRESOURCEW(cmd - idFirst);
                    ici.nShow = SW_SHOWNORMAL;
                    ici.fMask = CMIC_MASK_UNICODE;
                    pcm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici));
                }
                shown = true;   /* 弹出过就算处理过（用户取消也 true） */
            }
            DestroyMenu(hMenu);
        }
        pcm->Release();
    }
    for (IShellFolder* f : folders) f->Release();
    for (PIDLIST_ABSOLUTE pidl : absPidls) CoTaskMemFree(pidl);
    if (SUCCEEDED(coHr)) CoUninitialize();
    return shown;
#else
    (void)hwndV;
    (void)x;
    (void)y;
    (void)paths;
    return false;
#endif
}

bool SetExplorerMenu(bool on, const QString& text) {
#ifdef Q_OS_WIN
    if (!on) {
        bool ok = true;
        for (const wchar_t* k : kExplorerMenuVerbs) {
            const LONG rc = RegDeleteTreeW(HKEY_CURRENT_USER, k);
            /* 本来就没有这个键 = 已经是关闭态，不算失败 */
            if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) ok = false;
        }
        return ok;
    }
    const std::wstring exe =
        QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    if (exe.empty()) return false;
    /* i18n 未初始化时不让点分键名进注册表（参照同口径） */
    QString label = text;
    if (label.isEmpty() || label.startsWith(QStringLiteral("设置.")))
        label = QStringLiteral("使用 蜗牛快搜 搜索");
    const std::wstring wtext = label.toStdWString();
    const std::wstring cmd = L"\"" + exe + L"\" /dir \"%V\"";
    bool ok = true;
    for (const wchar_t* k : kExplorerMenuVerbs) {
        HKEY h = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, k, 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr)
            != ERROR_SUCCESS) {
            ok = false;
            continue;
        }
        if (RegSetValueExW(h, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(wtext.c_str()),
                           DWORD((wtext.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS ||
            RegSetValueExW(h, L"Icon", 0, REG_SZ, reinterpret_cast<const BYTE*>(exe.c_str()),
                           DWORD((exe.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS) {
            ok = false;
        }
        HKEY hCmd = nullptr;
        if (RegCreateKeyExW(h, L"command", 0, nullptr, 0, KEY_WRITE, nullptr, &hCmd, nullptr)
            == ERROR_SUCCESS) {
            if (RegSetValueExW(hCmd, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                               DWORD((cmd.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
                ok = false;
            RegCloseKey(hCmd);
        } else {
            ok = false;
        }
        RegCloseKey(h);
    }
    return ok;
#else
    (void)on;
    (void)text;
    return false;
#endif
}

bool IsExplorerMenuRegistered() {
#ifdef Q_OS_WIN
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kExplorerMenuVerbs[0], 0, KEY_READ, &h)
        != ERROR_SUCCESS)
        return false;
    RegCloseKey(h);
    return true;
#else
    return false;
#endif
}

bool SetStartWithWindows(bool on) {
#ifdef Q_OS_WIN
    /* 旧版写 HKCU\...\Run，统一迁到计划任务：无论开关都先清掉旧值，避免登录双启。 */
    InvalidateTaskState();
    if (!RemoveRunValue()) return false;
    if (!on) {
        const int state = QueryTaskState();
        /* state=1 存在；state=2 查询失败时仍尝试删除；state=0 本来就没有。 */
        if (state != 0 && RunSchtasks(std::wstring(L"/delete /tn \"") + kAutoStartTask + L"\" /f") != 0)
            return false;
        InvalidateTaskState();
        return true;
    }
    if (!CreateAutoStartTask()) return false;
    s_autoStartTaskState = 1;
    return true;
#else
    (void)on;
    return false;
#endif
}

bool IsStartWithWindows() {
#ifdef Q_OS_WIN
    if (QueryTaskState() == 1) return true;
    /* 兼容升级前留下的 Run 值（下次开关会迁走）；查询失败也不谎报。 */
    QSettings reg(kRunKey, QSettings::NativeFormat);
    return reg.contains(kRunValue);
#else
    return false;
#endif
}

bool ReadDiskAttributes(const QString& path, quint32* out) {
#ifdef Q_OS_WIN
    if (!out || path.isEmpty()) return false;
    const DWORD a = ::GetFileAttributesW(reinterpret_cast<LPCWSTR>(path.utf16()));
    if (a == INVALID_FILE_ATTRIBUTES) return false;
    *out = quint32(a);
    return true;
#else
    (void)path;
    (void)out;
    return false;
#endif
}

bool ShowProperties(const QString& path) {
#ifdef Q_OS_WIN
    if (path.isEmpty()) return false;
    std::wstring p = path.toStdWString();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.lpVerb = L"properties";
    sei.lpFile = p.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
#else
    (void)path;
    return false;
#endif
}

/* 多选属性 = 一个合并属性表（资源管理器“属性”的多选口径）：
   SHMultiFileProperties 要 IShellItemArray，先逐路径 SHParseDisplayName 再组数组；
   单路径/全部解析失败回落单对象属性，不弹空表。 */
bool ShowProperties(const QStringList& paths) {
#ifdef Q_OS_WIN
    if (paths.isEmpty()) return false;
    if (paths.size() == 1) return ShowProperties(paths.first());
    std::vector<PCIDLIST_ABSOLUTE> pidls;
    pidls.reserve(paths.size());
    for (const QString& path : paths) {
        if (path.isEmpty()) continue;
        PIDLIST_ABSOLUTE pidl = nullptr;
        SFGAOF attrs = 0;
        std::wstring p = path.toStdWString();
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, &attrs)) && pidl)
            pidls.push_back(pidl);
    }
    if (pidls.empty()) return ShowProperties(paths.first());
    IShellItemArray* arr = nullptr;
    HRESULT hr = SHCreateShellItemArrayFromIDLists(
        static_cast<UINT>(pidls.size()), pidls.data(), &arr);
    for (PCIDLIST_ABSOLUTE pidl : pidls) CoTaskMemFree(const_cast<PIDLIST_ABSOLUTE>(pidl));
    if (FAILED(hr) || !arr) return false;
    /* SHMultiFileProperties 吃的是 IDataObject（资源管理器把选中集包成数据对象再开属性表），
       不是 IShellItemArray；从数组的 DataObject 处理器取一份。 */
    IDataObject* pdo = nullptr;
    hr = arr->BindToHandler(nullptr, BHID_DataObject, IID_IDataObject,
                            reinterpret_cast<void**>(&pdo));
    if (SUCCEEDED(hr) && pdo) hr = SHMultiFileProperties(pdo, 0);
    else if (SUCCEEDED(hr)) hr = E_NOINTERFACE;
    if (pdo) pdo->Release();
    arr->Release();
    return SUCCEEDED(hr);
#else
    (void)paths;
    return false;
#endif
}

/* 借 Explorer 的 Shell 通道打开：本程序是管理员时，经桌面 ShellView 的
   IShellDispatch2::ShellExecute 交给标准权限的 Explorer 进程执行；文件关联/目录/
   zip 这类 DelegateExecute 专有动词都由 Shell 自己展开，不拼命令行。
   失败（旧系统/COM 不可用）由调用方回落当前令牌 ShellExecuteEx。 */
#ifdef Q_OS_WIN
static bool OpenViaExplorerShell(const std::wstring& file) {
    IShellWindows* psw = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                IID_PPV_ARGS(&psw))) || !psw)
        return false;
    VARIANT loc;
    VariantInit(&loc);
    loc.vt = VT_I4;
    loc.lVal = CSIDL_DESKTOP;
    VARIANT root;
    VariantInit(&root);
    long hwnd = 0;
    IDispatch* disp = nullptr;
    const HRESULT find = psw->FindWindowSW(&loc, &root, SWC_DESKTOP, &hwnd,
                                           SWFO_NEEDDISPATCH, &disp);
    psw->Release();
    if (FAILED(find) || !disp) return false;
    IServiceProvider* sp = nullptr;
    if (FAILED(disp->QueryInterface(IID_PPV_ARGS(&sp))) || !sp) {
        disp->Release();
        return false;
    }
    IShellBrowser* browser = nullptr;
    const HRESULT qs = sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser));
    sp->Release();
    if (FAILED(qs) || !browser) {
        disp->Release();
        return false;
    }
    IShellView* view = nullptr;
    if (FAILED(browser->QueryActiveShellView(&view)) || !view) {
        browser->Release();
        disp->Release();
        return false;
    }
    browser->Release();
    IDispatch* bg = nullptr;
    if (FAILED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&bg))) || !bg) {
        view->Release();
        disp->Release();
        return false;
    }
    view->Release();
    IShellDispatch2* d2 = nullptr;
    const HRESULT qi = bg->QueryInterface(IID_PPV_ARGS(&d2));
    bg->Release();
    disp->Release();
    if (FAILED(qi) || !d2) return false;
    BSTR f = SysAllocString(file.c_str());
    VARIANT op, args, dir, show;
    VariantInit(&op);
    VariantInit(&args);
    VariantInit(&dir);
    VariantInit(&show);
    show.vt = VT_I4;
    show.lVal = SW_SHOWNORMAL;
    const HRESULT hr = f ? d2->ShellExecuteW(f, op, args, dir, show) : E_OUTOFMEMORY;
    if (f) SysFreeString(f);
    d2->Release();
    return SUCCEEDED(hr);
}
#endif

bool OpenPath(const QString& path, bool inheritElevation, bool async) {
#ifdef Q_OS_WIN
    if (path.isEmpty()) return false;
    const std::wstring p = QDir::toNativeSeparators(path).toStdWString();
    auto run = [p, inheritElevation]() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool launched = false;
        if (!inheritElevation) launched = OpenViaExplorerShell(p);
        if (!launched) {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOASYNC;   /* 工作线程随即退出，必须等调用完成 */
            sei.lpFile = p.c_str();
            sei.nShow = SW_SHOWNORMAL;
            launched = ShellExecuteExW(&sei) != FALSE;
        }
        (void)launched;
        if (SUCCEEDED(hr)) CoUninitialize();
    };
    if (async) std::thread(run).detach();
    else run();
    return true;
#else
    (void)path;
    (void)inheritElevation;
    (void)async;
    return false;
#endif
}

#ifdef Q_OS_WIN
namespace {

/* HICON → 32×32 位图（菜单 iconPix 口径同分类图标：32 像素缓存，绘制时缩到菜单槽）。
   GetDIBits 读 32bpp 顶朝下 BGRA，行序与 QImage::Format_ARGB32 一致；旧式不带 alpha
   的彩色图标用 hbmMask 补透明度，纯单色图标（无 hbmColor）按 AND/XOR 两张掩码合成。 */
QPixmap PixmapFromHIcon(HICON hIcon) {
    if (!hIcon) return {};
    ICONINFO ii{};
    if (!GetIconInfo(hIcon, &ii)) return {};
    BITMAP bmc{}, bmm{};
    int w = 0, h = 0;
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bmc), &bmc) && bmc.bmWidth > 0) {
        w = bmc.bmWidth;
        h = qAbs(bmc.bmHeight);
    } else if (ii.hbmMask && GetObjectW(ii.hbmMask, sizeof(bmm), &bmm) && bmm.bmWidth > 0) {
        w = bmm.bmWidth;
        h = qAbs(bmm.bmHeight) / 2;   /* 单色图标：掩码上下两半各一张 */
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC hdc = w > 0 && h > 0 ? GetDC(nullptr) : nullptr;
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    bool have = false;
    if (hdc && ii.hbmColor) {
        if (GetDIBits(hdc, ii.hbmColor, 0, UINT(h), img.bits(), &bi, DIB_RGB_COLORS) != 0) {
            have = true;
            bool anyAlpha = false;
            for (int y = 0; y < h && !anyAlpha; ++y) {
                const QRgb* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                for (int x = 0; x < w; ++x)
                    if (qAlpha(row[x]) != 0) { anyAlpha = true; break; }
            }
            if (!anyAlpha && ii.hbmMask) {
                /* 颜色位图不带 alpha：掩码白 = 透明、黑 = 不透明 */
                std::vector<QRgb> mask(size_t(w) * size_t(h));
                if (GetDIBits(hdc, ii.hbmMask, 0, UINT(h), mask.data(), &bi, DIB_RGB_COLORS) != 0) {
                    for (int y = 0; y < h; ++y) {
                        QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
                        for (int x = 0; x < w; ++x)
                            row[x] = qRed(mask[size_t(y) * w + x]) != 0 ? 0u
                                     : (row[x] | 0xff000000u);
                    }
                }
            }
        }
    } else if (hdc && ii.hbmMask) {
        const int mh = qAbs(bmm.bmHeight);
        std::vector<QRgb> mask(size_t(w) * size_t(mh));
        if (GetDIBits(hdc, ii.hbmMask, 0, UINT(mh), mask.data(), &bi, DIB_RGB_COLORS) != 0) {
            const bool split = mh >= h * 2;
            for (int y = 0; y < h; ++y) {
                QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const bool transparent = qRed(mask[size_t(y) * w + x]) != 0;   /* AND=1 透出屏幕 */
                    const bool white = split && qRed(mask[size_t(y + h) * w + x]) != 0;
                    if (transparent) row[x] = 0u;
                    else row[x] = white ? qRgba(255, 255, 255, 255) : qRgba(0, 0, 0, 255);
                }
            }
            have = true;
        }
    }
    if (hdc) ReleaseDC(nullptr, hdc);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return have ? QPixmap::fromImage(img) : QPixmap();
}

/* 取一条 IAssocHandler 的图标：GetIconLocation 给（资源路径, 索引），
   用 SHDefExtractIcon 抽 32px 大图标（失败退 PrivateExtractIcons）。 */
QPixmap ExtractIconFromLocation(const wchar_t* loc, int idx) {
    if (!loc || !*loc) return {};
    HICON hLarge = nullptr, hSmall = nullptr;
    QPixmap pm;
    if (SUCCEEDED(SHDefExtractIconW(loc, idx, 0, &hLarge, &hSmall, MAKELONG(32, 16)))) {
        pm = PixmapFromHIcon(hLarge ? hLarge : hSmall);
        if (hLarge) DestroyIcon(hLarge);
        if (hSmall) DestroyIcon(hSmall);
    }
    if (pm.isNull()) {
        HICON one = nullptr;
        if (PrivateExtractIconsW(loc, idx, 32, 32, &one, nullptr, 1, 0) == 1 && one) {
            pm = PixmapFromHIcon(one);
            DestroyIcon(one);
        }
    }
    return pm;
}

/* 从 GetIconLocation 取 32px 图标：
   - 普通 exe/dll/ico 直接抽资源；
   - 打包应用（UWP/MSIX）返回的是 `@{包全名?ms-resource://...}` 间接引用，SHDefExtractIcon 不认，
     先经 SHLoadIndirectString 解析成 WindowsApps 下的实际 png 路径再加载；
   - 登记的程序已被卸载/移动（路径不存在）时按扩展名取 shell 通用图标，避免菜单行留空槽。 */
QPixmap HandlerIconPixmap(IAssocHandler* h) {
    if (!h) return {};
    LPWSTR loc = nullptr;
    int idx = 0;
    QPixmap pm;
    if (SUCCEEDED(h->GetIconLocation(&loc, &idx)) && loc && *loc) {
        if (loc[0] == L'@') {
            wchar_t resolved[1024] = {};
            if (SUCCEEDED(SHLoadIndirectString(loc, resolved, 1024, nullptr)) && resolved[0]) {
                const QFileInfo fi(QString::fromWCharArray(resolved));
                if (fi.isFile()) {
                    const QString ext = fi.suffix().toLower();
                    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                        ext == QLatin1String("gif")) {
                        const QPixmap img(fi.absoluteFilePath());
                        if (!img.isNull())
                            pm = img.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                    } else {
                        pm = ExtractIconFromLocation(resolved, 0);
                    }
                }
            }
        }
        if (pm.isNull()) pm = ExtractIconFromLocation(loc, idx);
        if (pm.isNull()) {
            const wchar_t* fallback = loc[0] == L'@' ? L"application.exe" : loc;
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(fallback, FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                               SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES) && sfi.hIcon) {
                pm = PixmapFromHIcon(sfi.hIcon);
                DestroyIcon(sfi.hIcon);
            }
        }
    }
    if (pm.isNull()) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(L"application.exe", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                           SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES) && sfi.hIcon) {
            pm = PixmapFromHIcon(sfi.hIcon);
            DestroyIcon(sfi.hIcon);
        }
    }
    if (loc) CoTaskMemFree(loc);
    return pm;
}

}   // namespace
#endif

/* 右键「打开方式」级联子菜单 = 系统为该扩展名登记的推荐应用（与资源管理器「打开方式」
   子菜单同一份枚举：SHAssocEnumHandlers 推荐档，显示名取 IAssocHandler::GetUIName，
   图标取 IAssocHandler::GetIconLocation）。返回顺序即 OpenWithApp 的 index 序；
   无扩展名 / 无推荐应用给空表（调用方仍保留「选择其他应用」入口，未知扩展名照常可用）。 */
QVector<OpenWithEntry> OpenWithApps(const QString& path) {
#ifdef Q_OS_WIN
    QVector<OpenWithEntry> out;
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext.isEmpty()) return out;
    const std::wstring dotExt = (QStringLiteral(".") + ext).toStdWString();
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IEnumAssocHandlers* en = nullptr;
    if (SUCCEEDED(SHAssocEnumHandlers(dotExt.c_str(), ASSOC_FILTER_RECOMMENDED, &en)) && en) {
        ULONG got = 0;
        IAssocHandler* h = nullptr;
        while (en->Next(1, &h, &got) == S_OK && got == 1 && h) {
            OpenWithEntry app;
            LPWSTR name = nullptr;
            if (SUCCEEDED(h->GetUIName(&name)) && name) app.name = QString::fromWCharArray(name);
            if (name) CoTaskMemFree(name);
            app.icon = HandlerIconPixmap(h);
            if (!app.name.isEmpty()) out.push_back(app);
            h->Release();
            h = nullptr;
            got = 0;
        }
        en->Release();
    }
    if (SUCCEEDED(coHr)) CoUninitialize();
    return out;
#else
    (void)path;
    return {};
#endif
}

/* 用 OpenWithApps 的第 index 项打开 path：工作线程里按同一枚举序取 IAssocHandler，
   以文件对象的 IDataObject 走 IAssocHandler::Invoke（由该应用自己接收文件，宿主不拼
   命令行；注册/提权由系统 handler 处理）。 */
bool OpenWithApp(const QString& path, int index) {
#ifdef Q_OS_WIN
    if (path.isEmpty() || index < 0) return false;
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext.isEmpty()) return false;
    const std::wstring dotExt = (QStringLiteral(".") + ext).toStdWString();
    const std::wstring file = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
    std::thread([dotExt, file, index]() {
        const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IEnumAssocHandlers* en = nullptr;
        if (SUCCEEDED(SHAssocEnumHandlers(dotExt.c_str(), ASSOC_FILTER_RECOMMENDED, &en)) && en) {
            ULONG got = 0;
            IAssocHandler* h = nullptr;
            for (int i = 0; en->Next(1, &h, &got) == S_OK && got == 1 && h; ++i) {
                if (i == index) {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&item))) && item) {
                        IDataObject* pdo = nullptr;
                        if (SUCCEEDED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&pdo))) && pdo) {
                            h->Invoke(pdo);
                            pdo->Release();
                        }
                        item->Release();
                    }
                    h->Release();
                    break;
                }
                h->Release();
                h = nullptr;
                got = 0;
            }
            en->Release();
        }
        if (SUCCEEDED(coHr)) CoUninitialize();
    }).detach();
    return true;
#else
    (void)path;
    (void)index;
    return false;
#endif
}

/* 「选择其他应用」：直接启动系统「选择一个应用以打开此文件」选择器（Win11 为
   System32\OpenWith.exe <文件>，给出本机程序列表 + 图标 +「仅一次」，也可再浏览其他
   程序）。不走 SHOpenWithDialog：本机上该 API 只拉起 OpenWith.exe -Embedding 的
   0×0 占位窗，从不显示可见选择器。 */
bool OpenWithChooseOther(const QString& path) {
#ifdef Q_OS_WIN
    if (path.isEmpty()) return false;
    wchar_t sys[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    std::wstring exe = sys;
    exe += L"\\OpenWith.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    const std::wstring native =
        QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
    const std::wstring params = L"\"" + native + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
#else
    (void)path;
    return false;
#endif
}

bool RevealInFolder(const QString& path) {
#ifdef Q_OS_WIN
    if (path.isEmpty()) return false;
    std::wstring p = QDir::toNativeSeparators(path).toStdWString();
    for (auto& c : p)
        if (c == L'/') c = L'\\';
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(p.c_str());
    if (pidl) {
        const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
        if (SUCCEEDED(hr)) return true;
    }
    /* 路径失效时至少把父目录打开（与现有版回落同义） */
    const size_t pos = p.rfind(L'\\');
    if (pos != std::wstring::npos && pos > 0)
        return ShellExecuteW(nullptr, L"explore", p.substr(0, pos).c_str(), nullptr, nullptr,
                             SW_SHOWNORMAL) != nullptr;
    return false;
#else
    (void)path;
    return false;
#endif
}

} // namespace xjs
