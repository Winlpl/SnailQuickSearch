/*
 * ai_platform.cpp — AI 助手跨平台辅助实现 (Qt 实现，三端一致)
 */
#include "ai_assistant.h"
#include "ai_platform.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QUrl>

std::wstring AiPathJoin(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    std::wstring d = XjsPluginTrimTrailingSep(dir);
    if (d.empty()) d = dir;
    if (!name.empty() && XjsPluginPathIsSep(name.front())) return d + name;
    const wchar_t sep = XjsPluginPathSep();
    if (!d.empty() && d.back() == sep) return d + name;
    return d + sep + name;
}

std::wstring AiPathParent(const std::wstring& path) { return XjsPluginParentDir(path); }
std::wstring AiPathBase(const std::wstring& path) { return XjsPluginPathName(path); }

bool AiPathExists(const std::wstring& path) {
    if (path.empty()) return false;
    return QFileInfo::exists(QString::fromStdWString(path));
}
bool AiPathIsDir(const std::wstring& path) {
    if (path.empty()) return false;
    return QFileInfo(QString::fromStdWString(path)).isDir();
}
bool AiPathIsFile(const std::wstring& path) {
    if (path.empty()) return false;
    return QFileInfo(QString::fromStdWString(path)).isFile();
}

bool AiReadWholeFile(const std::wstring& path, std::string* out, unsigned long long cap,
                     std::wstring* err) {
    if (out) out->clear();
    QFile f(QString::fromStdWString(path));
    if (!f.exists()) {
        if (err) *err = L"文件不存在";
        return false;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = L"无法打开文件 (被占用或无权限)";
        return false;
    }
    const qint64 sz = f.size();
    if (sz < 0) {
        if (err) *err = L"读取失败 (磁盘错误或文件被截断)";
        return false;
    }
    if ((unsigned long long)sz > cap) {
        if (err) {
            wchar_t mb[96];
            swprintf(mb, 96, L"文件超过 %.0f MB 读取上限", cap / 1048576.0);
            *err = mb;
        }
        return false;
    }
    QByteArray data = f.read((qint64)sz);
    if (data.size() != sz) {
        if (err) *err = L"读取失败 (磁盘错误或文件被截断)";
        return false;
    }
    if (out) out->assign(data.constData(), (size_t)data.size());
    return true;
}

bool AiWriteWholeFile(const std::wstring& path, const std::string& data, std::wstring* err) {
    QFile f(QString::fromStdWString(path));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = L"创建/写入文件失败 (错误: " + f.errorString().toStdWString() +
                        L"; 目录不存在或无写入权限?)";
        return false;
    }
    if (!data.empty() && f.write(data.data(), (qint64)data.size()) != (qint64)data.size()) {
        if (err) *err = L"写入失败 (磁盘满或被占用)";
        return false;
    }
    f.close();
    return true;
}

bool AiOpenPath(const std::wstring& path) {
    if (path.empty()) return false;
    return QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(path)));
}

bool AiOpenUrl(const std::wstring& url) {
    QUrl u(QString::fromStdWString(url));
    if (!u.isValid() || u.scheme().isEmpty()) return false;
    const QString sc = u.scheme().toLower();
    if (sc != QLatin1String("http") && sc != QLatin1String("https")) return false;
    return QDesktopServices::openUrl(u);
}

bool AiRevealInFolder(const std::wstring& path) {
    if (path.empty()) return false;
#ifdef _WIN32
    HINSTANCE r = ShellExecuteW(NULL, L"open", L"explorer.exe",
                                (L"/select,\"" + path + L"\"").c_str(), NULL, SW_SHOWNORMAL);
    return (intptr_t)r > 32;
#elif defined(__APPLE__)
    return QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-R"),
                                                             QString::fromStdWString(path)});
#else
    const std::wstring parent = AiPathParent(path);
    return QDesktopServices::openUrl(
        QUrl::fromLocalFile(QString::fromStdWString(parent.empty() ? path : parent)));
#endif
}

std::wstring AiLocalNowText() {
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")).toStdWString();
}

bool AiConfirmYesNo(const std::wstring& text, const std::wstring& title) {
#ifdef _WIN32
    return MessageBoxW(NULL, text.c_str(), title.c_str(),
                       MB_YESNO | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND) == IDYES;
#else
    const auto r = QMessageBox::question(nullptr,
                                         QString::fromStdWString(title),
                                         QString::fromStdWString(text),
                                         QMessageBox::Yes | QMessageBox::No,
                                         QMessageBox::No);
    return r == QMessageBox::Yes;
#endif
}

std::string AiBuildResponsesUrl(const std::wstring& baseUrl) {
    QString s = QString::fromStdWString(TrimW(baseUrl));
    while (s.endsWith(QLatin1Char('/'))) s.chop(1);
    if (!s.contains(QLatin1String("://"))) s.prepend(QStringLiteral("https://"));
    QUrl u(s);
    if (!u.isValid()) return std::string();
    const QString scheme = u.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) return std::string();
    if (u.host().isEmpty()) return std::string();
    QString path = u.path();
    while (path.endsWith(QLatin1Char('/'))) path.chop(1);
    path += QStringLiteral("/responses");
    u.setPath(path);
    u.setQuery(QString());
    u.setFragment(QString());
    const QByteArray enc = u.toEncoded(QUrl::RemoveUserInfo);
    return std::string(enc.constData(), (size_t)enc.size());
}