/*
 * xjs_plugin_api_file.cpp — 宿主 API 表：文件 / 系统 / 剪贴板
 *
 * 只接插件协议的 file.* / exec.* / Clipboard* 回调；不碰窗口、面板、事件。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_path.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QStringList>

#include <cstring>

namespace xjs {
namespace {

/* ---------------- 宿主表：文件 / 系统 ---------------- */
int HostPathInfo(XjsPluginCtx*, const char* path, char* buf, int cap) {
    const QString p = Utf8(path);
    const QFileInfo fi(p);
    /* SDK 契约: mtime/ctime/atime 单位 = FILETIME/10000 (毫秒), 起点 1601-01-01。
       Qt 只给 epoch 毫秒, 这里统一加 1601→1970 的偏移; 无效时间给 0 (插件按“今天”处理)。 */
    auto fileTime = [](const QDateTime& dt) -> double {
        return dt.isValid() ? double(dt.toMSecsSinceEpoch() + 11644473600000LL) : 0.0;
    };
    QJsonObject o;
    o.insert(QStringLiteral("exists"), fi.exists());
    o.insert(QStringLiteral("dir"), fi.isDir());
    o.insert(QStringLiteral("size"), double(fi.size()));
    o.insert(QStringLiteral("mtime"), fileTime(fi.lastModified()));
    o.insert(QStringLiteral("ctime"), fileTime(fi.birthTime()));
    o.insert(QStringLiteral("atime"), fileTime(fi.lastRead()));
    o.insert(QStringLiteral("attrs"), 0);
    return BufOut(buf, cap, JsonBytes(o));
}

int HostReadFile(XjsPluginCtx*, const char* path, long long offset, int len,
                 char* buf, int cap, int* eof) {
    const QString p = Utf8(path);
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return XJS_PLUGIN_ERR_IO;
    if (offset < 0) offset = 0;
    if (!f.seek(offset)) return XJS_PLUGIN_ERR_IO;
    const QByteArray data = f.read(qMax(0, len));
    if (eof) *eof = f.atEnd() ? 1 : 0;
    return BufOut(buf, cap, data);
}

int HostWriteFile(XjsPluginCtx*, const char* path, const void* data, int len) {
    const QString p = Utf8(path);
    QDir().mkpath(QFileInfo(p).absolutePath());
    QSaveFile f(p);
    if (!f.open(QIODevice::WriteOnly)) return XJS_PLUGIN_ERR_IO;
    if (len > 0 && !f.write(static_cast<const char*>(data), len)) return XJS_PLUGIN_ERR_IO;
    return f.commit() ? XJS_PLUGIN_OK : XJS_PLUGIN_ERR_IO;
}

int HostListDir(XjsPluginCtx*, const char* path, char* buf, int cap) {
    QDir dir(Utf8(path));
    if (!dir.exists()) return XJS_PLUGIN_ERR_NOTFOUND;
    QJsonArray a;
    const QFileInfoList list = dir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries,
                                                 QDir::DirsFirst | QDir::Name);
    for (const QFileInfo& fi : list) {
        QJsonObject o;
        o.insert(QStringLiteral("name"), fi.fileName());
        o.insert(QStringLiteral("dir"), fi.isDir());
        o.insert(QStringLiteral("size"), double(fi.size()));
        a.append(o);
    }
    return BufOut(buf, cap, JsonBytes(a));
}

int HostDeleteToRecycle(XjsPluginCtx*, const char* pathsJson, char* buf, int cap) {
    const QJsonArray a = QJsonDocument::fromJson(Utf8(pathsJson).toUtf8()).array();
    int ok = 0, fail = 0;
    for (const QJsonValue& v : a) {
        const QString p = v.toString();
        if (p.isEmpty()) { ++fail; continue; }
        if (QFile::moveToTrash(p)) ++ok; else ++fail;
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("fail"), fail);
    return BufOut(buf, cap, JsonBytes(o));
}

bool CopyDirRecursive(const QString& src, const QString& dst) {
    QDir s(src);
    if (!QDir().mkpath(dst)) return false;
    for (const QFileInfo& fi : s.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries,
                                               QDir::DirsFirst)) {
        const QString to = XjsPathJoin(dst, fi.fileName());
        if (fi.isDir()) {
            if (!CopyDirRecursive(fi.absoluteFilePath(), to)) return false;
        } else if (!QFile::copy(fi.absoluteFilePath(), to)) {
            return false;
        }
    }
    return true;
}

int HostMoveCopy(XjsPluginCtx*, const char* pathsJson, const char* destDir,
                 int copy, char* buf, int cap) {
    const QJsonArray a = QJsonDocument::fromJson(Utf8(pathsJson).toUtf8()).array();
    const QString dest = Utf8(destDir);
    if (!QDir(dest).exists()) return XJS_PLUGIN_ERR_NOTFOUND;
    int ok = 0, fail = 0;
    for (const QJsonValue& v : a) {
        const QString src = v.toString();
        const QFileInfo fi(src);
        if (!fi.exists()) { ++fail; continue; }
        const QString to = XjsPathJoin(dest, fi.fileName());
        bool good = false;
        if (copy) {
            good = fi.isDir() ? CopyDirRecursive(src, to) : QFile::copy(src, to);
        } else {
            good = QFile::rename(src, to);
        }
        good ? ++ok : ++fail;
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("fail"), fail);
    return BufOut(buf, cap, JsonBytes(o));
}

int HostRenameTo(XjsPluginCtx*, const char* path, const char* newPath, char* buf, int cap) {
    const QString src = Utf8(path), dst = Utf8(newPath);
    if (src.isEmpty() || dst.isEmpty()) return XJS_PLUGIN_ERR_ARG;
    if (!QFileInfo::exists(src)) return XJS_PLUGIN_ERR_NOTFOUND;
    if (QFileInfo::exists(dst)) return XJS_PLUGIN_ERR_NOTFOUND;   /* 不覆盖, 与 SDK 契约一致 */
    QDir().mkpath(QFileInfo(dst).absolutePath());
    if (!QFile::rename(src, dst)) return XJS_PLUGIN_ERR_IO;
    QJsonObject o;
    o.insert(QStringLiteral("ok"), 1);
    return BufOut(buf, cap, JsonBytes(o));
}

int HostExec(XjsPluginCtx*, const char* exe, const char* argsJson, const char* cwd,
             int timeoutMs, char* buf, int cap) {
    if (!IsUiThread()) return kUiThreadError;
    QProcess p;
    if (cwd && *cwd) p.setWorkingDirectory(Utf8(cwd));
    QStringList args;
    const QJsonArray a = QJsonDocument::fromJson(Utf8(argsJson).toUtf8()).array();
    for (const QJsonValue& v : a) args << v.toString();
    p.start(Utf8(exe), args);
    if (!p.waitForStarted(timeoutMs > 0 ? qMin(timeoutMs, 30000) : 30000))
        return XJS_PLUGIN_ERR_IO;
    bool timedOut = false;
    if (!p.waitForFinished(timeoutMs > 0 ? qMin(timeoutMs, 30000) : 30000)) {
        timedOut = true;
        p.kill();
        p.waitForFinished(2000);
    }
    QJsonObject o;
    o.insert(QStringLiteral("exitCode"), p.exitCode());
    o.insert(QStringLiteral("stdout"), QString::fromLocal8Bit(p.readAllStandardOutput()));
    o.insert(QStringLiteral("stderr"), QString::fromLocal8Bit(p.readAllStandardError()));
    o.insert(QStringLiteral("timedOut"), timedOut);
    return BufOut(buf, cap, JsonBytes(o));
}

int HostClipboardGet(XjsPluginCtx*, char* buf, int cap) {
    return BufOut(buf, cap, QApplication::clipboard()->text());
}

int HostClipboardSet(XjsPluginCtx*, const char* utf8) {
    QApplication::clipboard()->setText(Utf8(utf8));
    return XJS_PLUGIN_OK;
}

} // namespace

namespace pluginapi {

void FillFileApi(XjsPluginHost* h) {
    h->PathInfoJson = &HostPathInfo;
    h->ReadFile = &HostReadFile;
    h->WriteFile = &HostWriteFile;
    h->ListDirJson = &HostListDir;
    h->DeleteToRecycle = &HostDeleteToRecycle;
    h->MoveCopyJson = &HostMoveCopy;
    h->RenameTo = &HostRenameTo;
    h->ExecJson = &HostExec;
    h->ClipboardGetText = &HostClipboardGet;
    h->ClipboardSetText = &HostClipboardSet;
}

const QueryBinding* FileQueries(int* count) {
    *count = 0;
    return nullptr;
}

} // namespace pluginapi
} // namespace xjs
