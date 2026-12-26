/*
 * xjs_plugin_install.cpp — 从插件商城下载的 zip 安装插件（2026-12-24）。
 *
 * 流程：校验标识/目标目录 → 校验 zip 中央目录（防 ../ 穿越、符号链接、加密包、zip bomb）
 *      → 解压到 plugins/.install-<pid>-<id> 暂存目录 → 找 manifest.json 并校验 标识
 *      → 改名就位 plugins/<id>/ → 登记清单、默认启用/加载 → 推送侧栏与插件事件。
 *
 * 解压走系统自带工具（Windows: tar.exe / macOS: unzip / Linux: unzip 或 bsdtar），
 * 不引入第三方解压库；中央目录由本文件先行校验，工具只负责把已校验的条目落盘。
 */
#include "xjs_plugin_runtime.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace xjs {
namespace {

constexpr int kMaxZipEntries = 2000;
constexpr qint64 kMaxExtractedBytes = 128ll * 1024 * 1024;

quint16 Le16(const QByteArray& b, int pos) {
    return quint16(quint8(b.at(pos))) | (quint16(quint8(b.at(pos + 1))) << 8);
}

quint32 Le32(const QByteArray& b, int pos) {
    return quint32(quint8(b.at(pos))) |
           (quint32(quint8(b.at(pos + 1))) << 8) |
           (quint32(quint8(b.at(pos + 2))) << 16) |
           (quint32(quint8(b.at(pos + 3))) << 24);
}

bool SafePluginDirName(const QString& id) {
    if (id.isEmpty() || id.size() > 64 || id.startsWith(QLatin1Char('.'))) return false;
    if (id.contains(QStringLiteral(".."))) return false;
    for (const QChar c : id) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
                        (u >= '0' && u <= '9') || u == '.' || u == '_' || u == '-';
        if (!ok) return false;
    }
    return true;
}

// 条目名必须是相对路径：不含盘符/反斜杠/控制字符，不含 . 或 .. 路径段。
bool SafeZipEntryName(const QByteArray& raw) {
    if (raw.isEmpty() || raw.size() > 512) return false;
    if (raw.startsWith('/') || raw.contains('\\') || raw.contains('\0')) return false;
    for (const char c : raw) {
        if (static_cast<unsigned char>(c) < 0x20) return false;
    }
    const QString name = QString::fromUtf8(raw);
    if (name.contains(QLatin1Char(':'))) return false;
    const QStringList parts = name.split(QLatin1Char('/'));
    for (int i = 0; i < parts.size(); ++i) {
        const QString& seg = parts.at(i);
        if (seg.isEmpty()) {
            if (i == parts.size() - 1) continue;
            return false;
        }
        if (seg == QLatin1String(".") || seg == QLatin1String("..")) return false;
    }
    return true;
}

// 只读 ZIP 的 EOCD + 中央目录做安全与体量校验，不解压；totalBytesOut = 所有条目解压后的总字节数。
bool ValidateZip(const QString& zipPath, QString* err, qint64* totalBytesOut = nullptr) {
    if (totalBytesOut) *totalBytesOut = 0;
    QFile f(zipPath);
    if (!f.open(QIODevice::ReadOnly)) {
        *err = QStringLiteral("无法读取插件压缩包");
        return false;
    }
    const qint64 fileSize = f.size();
    if (fileSize < 22) {
        *err = QStringLiteral("插件包不是有效的 zip 压缩包");
        return false;
    }
    const int tailLen = int(qMin<qint64>(fileSize, 65557));
    if (!f.seek(fileSize - tailLen)) {
        *err = QStringLiteral("读取 zip 目录失败");
        return false;
    }
    const QByteArray tail = f.read(tailLen);
    int eocd = -1;
    for (int pos = tail.size() - 22; pos >= 0; --pos) {
        if (tail.at(pos) == char(0x50) && tail.at(pos + 1) == char(0x4b) &&
            tail.at(pos + 2) == char(0x05) && tail.at(pos + 3) == char(0x06)) {
            const int commentLen = Le16(tail, pos + 20);
            if (pos + 22 + commentLen == tail.size()) { eocd = pos; break; }
        }
    }
    if (eocd < 0) {
        *err = QStringLiteral("插件包不是有效的 zip 压缩包（找不到中央目录）");
        return false;
    }
    if (Le16(tail, eocd + 4) != 0 || Le16(tail, eocd + 6) != 0) {
        *err = QStringLiteral("不支持分卷 zip 插件包");
        return false;
    }
    const int totalEntries = Le16(tail, eocd + 10);
    const quint32 cdSize = Le32(tail, eocd + 12);
    const quint32 cdOffset = Le32(tail, eocd + 16);
    if (totalEntries == 0) {
        *err = QStringLiteral("插件压缩包是空的");
        return false;
    }
    if (totalEntries == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) {
        *err = QStringLiteral("不支持 ZIP64 插件包，请用普通 zip 重新打包");
        return false;
    }
    if (totalEntries > kMaxZipEntries || cdSize > 16u * 1024u * 1024u ||
        qint64(cdOffset) + qint64(cdSize) > fileSize) {
        *err = QStringLiteral("插件压缩包目录异常或条目过多");
        return false;
    }
    if (!f.seek(cdOffset)) {
        *err = QStringLiteral("读取 zip 中央目录失败");
        return false;
    }
    const QByteArray cd = f.read(cdSize);
    if (cd.size() != int(cdSize)) {
        *err = QStringLiteral("读取 zip 中央目录失败");
        return false;
    }

    int pos = 0;
    qint64 totalUncompressed = 0;
    for (int i = 0; i < totalEntries; ++i) {
        if (pos + 46 > cd.size() || Le32(cd, pos) != 0x02014b50u) {
            *err = QStringLiteral("插件压缩包中央目录损坏");
            return false;
        }
        const quint16 flags = Le16(cd, pos + 8);
        const quint32 compSize = Le32(cd, pos + 20);
        const quint32 uncompSize = Le32(cd, pos + 24);
        const int nameLen = Le16(cd, pos + 28);
        const int extraLen = Le16(cd, pos + 30);
        const int commentLen = Le16(cd, pos + 32);
        const quint32 extAttrs = Le32(cd, pos + 38);
        if (pos + 46 + nameLen + extraLen + commentLen > cd.size()) {
            *err = QStringLiteral("插件压缩包中央目录损坏");
            return false;
        }
        if (flags & 0x0001) {
            *err = QStringLiteral("插件压缩包带密码，无法安装");
            return false;
        }
        if (compSize == 0xFFFFFFFFu || uncompSize == 0xFFFFFFFFu) {
            *err = QStringLiteral("不支持 ZIP64 插件包，请用普通 zip 重新打包");
            return false;
        }
        const QByteArray rawName = cd.mid(pos + 46, nameLen);
        if (!SafeZipEntryName(rawName)) {
            *err = QStringLiteral("插件压缩包含有不安全的路径: %1")
                       .arg(QString::fromUtf8(rawName.left(120)));
            return false;
        }
        // Unix 外部属性高 16 位是 st_mode：符号链接一律拒绝（防止借解压写链接逃逸目录）。
        if (((extAttrs >> 16) & 0xF000u) == 0xA000u) {
            *err = QStringLiteral("插件压缩包包含符号链接，已拒绝: %1")
                       .arg(QString::fromUtf8(rawName.left(120)));
            return false;
        }
        totalUncompressed += qint64(uncompSize);
        if (totalUncompressed > kMaxExtractedBytes) {
            *err = QStringLiteral("插件解压后超过 128MB 上限");
            return false;
        }
        pos += 46 + nameLen + extraLen + commentLen;
    }
    if (totalBytesOut) *totalBytesOut = totalUncompressed;
    return true;
}

struct ExtractCommand {
    QString program;
    QStringList args;
};

#ifdef Q_OS_WIN
QVector<ExtractCommand> ExtractCommands(const QString& zipPath, const QString& destDir, QString* err) {
    QString tar = QStandardPaths::findExecutable(QStringLiteral("tar"));
    if (tar.isEmpty()) tar = QStringLiteral("C:/Windows/System32/tar.exe");
    if (!QFileInfo::exists(tar)) {
        *err = QStringLiteral("系统缺少 tar.exe，无法解压插件包");
        return {};
    }
    return { { tar, { QStringLiteral("-xf"), zipPath, QStringLiteral("-C"), destDir } } };
}
#elif defined(Q_OS_MACOS)
QVector<ExtractCommand> ExtractCommands(const QString& zipPath, const QString& destDir, QString* err) {
    QVector<ExtractCommand> list;
    if (QFileInfo::exists(QStringLiteral("/usr/bin/unzip"))) {
        list.append({ QStringLiteral("/usr/bin/unzip"),
                      { QStringLiteral("-q"), QStringLiteral("-o"), zipPath,
                        QStringLiteral("-d"), destDir } });
    }
    if (QFileInfo::exists(QStringLiteral("/usr/bin/ditto"))) {
        list.append({ QStringLiteral("/usr/bin/ditto"),
                      { QStringLiteral("-x"), QStringLiteral("-k"), zipPath, destDir } });
    }
    if (list.isEmpty()) *err = QStringLiteral("系统缺少 unzip / ditto，无法解压插件包");
    return list;
}
#else
QVector<ExtractCommand> ExtractCommands(const QString& zipPath, const QString& destDir, QString* err) {
    QVector<ExtractCommand> list;
    const QString unzip = QStandardPaths::findExecutable(QStringLiteral("unzip"));
    if (!unzip.isEmpty()) {
        list.append({ unzip, { QStringLiteral("-q"), QStringLiteral("-o"), zipPath,
                               QStringLiteral("-d"), destDir } });
    }
    const QString bsdtar = QStandardPaths::findExecutable(QStringLiteral("bsdtar"));
    if (!bsdtar.isEmpty()) {
        list.append({ bsdtar, { QStringLiteral("-xf"), zipPath, QStringLiteral("-C"), destDir } });
    }
    if (list.isEmpty()) *err = QStringLiteral("系统缺少 unzip / bsdtar，无法解压插件包");
    return list;
}
#endif

// 解压进度估算：暂存目录里已落盘的文件字节数（仅统计普通文件，符号链接在解压完成后会被拒绝）。
qint64 StagingBytes(const QString& root) {
    qint64 bytes = 0;
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        if (!fi.isSymLink() && fi.isFile()) bytes += fi.size();
    }
    return bytes;
}

// 递归复制旧版插件 data/（只读普通文件；符号链接不跨版本携带）。
bool CopyDirRecursive(const QString& src, const QString& dst, QString* err) {
    QDir s(src);
    if (!s.exists()) return true;
    if (!QDir().mkpath(dst)) {
        *err = QStringLiteral("无法创建目录: %1").arg(dst);
        return false;
    }
    const QFileInfoList entries = s.entryInfoList(
        QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden | QDir::System, QDir::Name);
    for (const QFileInfo& fi : entries) {
        const QString to = XjsPathJoin(dst, fi.fileName());
        if (fi.isSymLink()) continue;
        if (fi.isDir()) {
            if (!CopyDirRecursive(fi.absoluteFilePath(), to, err)) return false;
        } else {
            if (QFileInfo::exists(to) && !QFile::remove(to)) {
                *err = QStringLiteral("无法覆盖旧文件: %1").arg(fi.fileName());
                return false;
            }
            if (!QFile::copy(fi.absoluteFilePath(), to)) {
                *err = QStringLiteral("无法复制文件: %1").arg(fi.fileName());
                return false;
            }
        }
    }
    return true;
}

bool WriteEnabledState(const QString& id, bool enabled) {
    QJsonObject table = ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
    table.insert(id, enabled);
    return WriteJsonObject(Runtime().EnabledPath(), QJsonObject{{QStringLiteral("启用"), table}});
}

bool CheckExtractedTree(const QString& root, QString* err);
bool ReadManifestId(const QString& dir, QString* id, QString* err);

// 异步解压任务：QProcess 不阻塞 UI 事件循环；定时轮询暂存目录字节数估算解压进度；
// 退出码非 0 / 启动失败时按候选工具列表顺序回退（macOS unzip→ditto，Linux unzip→bsdtar）。
class InstallTask : public QObject {
public:
    InstallTask(QString id, QString staging, QString target, qint64 totalBytes,
                QVector<ExtractCommand> commands, bool replace,
                PluginHost::InstallProgressFn onProgress, PluginHost::InstallDoneFn onDone)
        : QObject(QCoreApplication::instance()),
          m_id(std::move(id)),
          m_staging(std::move(staging)),
          m_target(std::move(target)),
          m_totalBytes(totalBytes),
          m_commands(std::move(commands)),
          m_replace(replace),
          m_onProgress(std::move(onProgress)),
          m_onDone(std::move(onDone)) {
        m_tick.setInterval(100);
        connect(&m_tick, &QTimer::timeout, this, [this] { OnTick(); });
        m_timeout.setSingleShot(true);
        connect(&m_timeout, &QTimer::timeout, this, [this] { OnTimeout(); });
    }

    ~InstallTask() override {
        if (m_proc) {
            m_proc->disconnect(this);
            m_proc->kill();
            m_proc->deleteLater();
            m_proc = nullptr;
        }
    }

    void Start() { TryNextCommand(); }

private:
    void TryNextCommand() {
        if (m_finished) return;
        if (m_cmdIndex >= m_commands.size()) {
            Complete(false, m_lastErr.isEmpty() ? QStringLiteral("解压失败") : m_lastErr);
            return;
        }
        if (m_cmdIndex > 0) {
            QDir(m_staging).removeRecursively();
            if (!QDir().mkpath(m_staging)) {
                Complete(false, QStringLiteral("无法创建暂存目录"));
                return;
            }
        }
        const ExtractCommand cmd = m_commands.at(m_cmdIndex);
        auto* proc = new QProcess(this);
        m_proc = proc;
#ifdef Q_OS_WIN
        proc->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
            a->flags |= CREATE_NO_WINDOW;
        });
#endif
        connect(proc, &QProcess::finished, this,
                [this, proc](int exitCode, QProcess::ExitStatus status) {
            if (m_finished || proc != m_proc) return;
            const QString errOut = QString::fromLocal8Bit(proc->readAllStandardError()).trimmed();
            m_proc = nullptr;
            proc->deleteLater();
            if (status == QProcess::NormalExit && exitCode == 0) {
                m_tick.stop();
                m_timeout.stop();
                if (m_onProgress) m_onProgress(100, m_totalBytes, m_totalBytes);
                Finalize();
                return;
            }
            QString msg = errOut;
            if (msg.isEmpty()) msg = QStringLiteral("解压失败（退出码 %1）").arg(exitCode);
            HandleCommandFailure(msg);
        });
        connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError e) {
            if (m_finished || proc != m_proc) return;
            if (e != QProcess::FailedToStart) return;   // 其它错误由 finished / 超时收口
            QString msg = proc->errorString();
            if (msg.isEmpty()) msg = QStringLiteral("无法启动解压工具");
            m_proc = nullptr;
            proc->deleteLater();
            HandleCommandFailure(msg);
        });

        m_tick.start();
        m_timeout.start(60000);
        if (m_onProgress) {
            if (m_totalBytes > 0) m_onProgress(0, 0, m_totalBytes);
            else m_onProgress(-1, 0, 0);
        }
        m_lastPercent = m_totalBytes > 0 ? 0 : -1;
        proc->start(cmd.program, cmd.args, QIODevice::ReadOnly);
    }

    void HandleCommandFailure(const QString& msg) {
        m_tick.stop();
        m_timeout.stop();
        m_lastErr = msg;
        ++m_cmdIndex;
        TryNextCommand();
    }

    void OnTick() {
        if (m_finished || !m_proc || !m_onProgress) return;
        const qint64 bytes = StagingBytes(m_staging);
        int pct = -1;
        if (m_totalBytes > 0) {
            pct = int(qBound<qint64>(qint64(0), bytes * 100 / m_totalBytes, qint64(99)));
            if (pct < m_lastPercent) pct = m_lastPercent;   // 工具先写临时文件时进度不回退
        }
        if (pct == m_lastPercent) return;
        m_lastPercent = pct;
        m_onProgress(pct, pct >= 0 ? qMin(bytes, m_totalBytes) : bytes, m_totalBytes);
    }

    void OnTimeout() {
        if (m_finished) return;
        Complete(false, QStringLiteral("解压超时"));
    }

    void Finalize() {
        QString msg;
        if (!Runtime().Started()) {
            Complete(false, QStringLiteral("插件宿主尚未启动"));
            return;
        }
        if (!CheckExtractedTree(m_staging, &msg)) {
            Complete(false, msg);
            return;
        }

        // 兼容两种打包形态：manifest.json 在压缩包根，或包内只有一个顶层目录装 manifest.json。
        QString contentRoot = m_staging;
        if (!QFileInfo::exists(XjsPathJoin(m_staging, QStringLiteral("manifest.json")))) {
            QString found;
            const QFileInfoList entries = QDir(m_staging).entryInfoList(
                QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
            for (const QFileInfo& di : entries) {
                if (di.fileName() == QLatin1String("__MACOSX")) continue;
                if (!QFileInfo::exists(XjsPathJoin(di.absoluteFilePath(), QStringLiteral("manifest.json")))) {
                    continue;
                }
                if (!found.isEmpty()) {
                    Complete(false, QStringLiteral("压缩包内有多个包含 manifest.json 的顶层目录，无法确定插件根目录"));
                    return;
                }
                found = di.absoluteFilePath();
            }
            if (found.isEmpty()) {
                Complete(false, QStringLiteral("插件压缩包根目录缺少 manifest.json"));
                return;
            }
            contentRoot = found;
        }

        QString manifestId;
        if (!ReadManifestId(contentRoot, &manifestId, &msg)) {
            Complete(false, msg);
            return;
        }
        if (manifestId != m_id) {
            Complete(false, QStringLiteral("插件清单标识「%1」与商城记录「%2」不一致").arg(manifestId, m_id));
            return;
        }

        if (m_replace) {
            PluginEntry* old = Runtime().FindById(m_id);
            if (!old) {
                Complete(false, QStringLiteral("待更新的插件不存在或已被卸载"));
                return;
            }
            m_oldEnabled = old->enabled;
            m_oldDir = old->dir;
            const QString builtinRoot = QDir::cleanPath(BuiltinPluginsRoot());
            const QString writableRoot = QDir::cleanPath(WritablePluginsRoot());
#ifdef Q_OS_WIN
            const Qt::CaseSensitivity rootCs = Qt::CaseInsensitive;
#else
            const Qt::CaseSensitivity rootCs = Qt::CaseSensitive;
#endif
            /* 内置根只读（如 Program Files）时不能把旧目录改名移进 .trash：改为运行时摘除旧版，
               新版落到可写用户根（扫描优先级会遮住旧内置根），旧用户数据从只读插件旁路 dataDir 复制。 */
            const bool oldInReadOnlyBuiltin =
                builtinRoot.compare(writableRoot, rootCs) != 0 &&
                QDir::cleanPath(QFileInfo(old->dir).absolutePath()).compare(builtinRoot, rootCs) == 0;
            QString oldData;
            QString unErr;
            if (oldInReadOnlyBuiltin) {
                if (!DetachReadOnlyBuiltinForReplace(m_id, &oldData, &unErr)) {
                    Complete(false, unErr.isEmpty() ? QStringLiteral("卸载旧版插件失败") : unErr);
                    return;
                }
                m_uninstalled = true;
                m_shadowReplace = true;
                m_shadowOldDataDir = oldData;
            } else {
                QString backupDir;
                if (!UninstallPlugin(m_id, &backupDir, &unErr)) {
                    Complete(false, unErr.isEmpty() ? QStringLiteral("卸载旧版插件失败") : unErr);
                    return;
                }
                m_uninstalled = true;
                m_backupDir = backupDir;
                /* 旧版 data/ 随插件目录进了 .trash：新版就位前复制回来，保留配置/历史。
                   UninstallPlugin 已通知插件退出并卸载动态库，此时复制不会撞上写入。 */
                oldData = XjsPathJoin(backupDir, QStringLiteral("data"));
            }
            if (QDir(oldData).exists()) {
                QString copyErr;
                if (!CopyDirRecursive(oldData, XjsPathJoin(contentRoot, QStringLiteral("data")),
                                      &copyErr)) {
                    QString rollErr;
                    RestoreOld(&rollErr);
                    Complete(false, QStringLiteral("保留旧版插件数据失败: %1").arg(copyErr));
                    return;
                }
            }
        }

        if (!QDir().rename(contentRoot, m_target)) {
            const QString renameErr = QStringLiteral("无法把插件目录移到 %1").arg(m_target);
            if (m_uninstalled) {
                QString rollErr;
                RestoreOld(&rollErr);
                Complete(false, rollErr.isEmpty() ? renameErr
                                                  : renameErr + QStringLiteral("；") + rollErr);
            } else {
                Complete(false, renameErr);
            }
            return;
        }
        m_renamed = true;
        if (contentRoot != m_staging) QDir(m_staging).removeRecursively();

        /* 热更新：旧版启用态写回启用表，再扫描/加载新版，避免沿用旧版被卸载后的缺失项。 */
        if (m_replace) WriteEnabledState(m_id, m_oldEnabled);
        QJsonObject enabledTable =
            ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
        QSharedPointer<PluginEntry> e = ScanPluginDirectory(QFileInfo(m_target), enabledTable);
        if (!e) {
            if (m_uninstalled) {
                QString rollErr;
                RestoreOld(&rollErr);
                Complete(false, rollErr.isEmpty() ? QStringLiteral("登记插件清单失败")
                                                  : QStringLiteral("登记新版插件清单失败；") + rollErr);
            } else {
                Complete(false, QStringLiteral("登记插件清单失败"));
            }
            return;
        }
        if (m_replace && !e->error.isEmpty()) {
            /* 新版清单/动态库本身无效时不能把可用旧版换掉后还报成功：回滚旧版。 */
            QString rollErr;
            RestoreOld(&rollErr);
            const QString badErr = QStringLiteral("新版插件无效: %1").arg(e->error);
            Complete(false, rollErr.isEmpty() ? badErr : badErr + QStringLiteral("；") + rollErr);
            return;
        }
        Runtime().AppendEntry(e);

        if (m_replace) {
            bool loadOk = false;
            if (m_oldEnabled) {
                QString loadErr;
                loadOk = PluginHost::Instance().SetEnabled(m_id, true, &loadErr);
            }
            if (!loadOk) {
                PluginHost::Instance().PushSidebar();
                PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
            }
        } else {
            bool enabledOk = false;
            if (e->error.isEmpty()) {
                QString loadErr;
                enabledOk = PluginHost::Instance().SetEnabled(m_id, true, &loadErr);   // 失败时原因写进条目 error，插件仍算已安装
            }
            /* SetEnabled 加载/初始化失败时不会自己推事件（列表里的错误条目/侧栏仍要刷新） */
            if (!enabledOk) {
                PluginHost::Instance().PushSidebar();
                PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
            }
        }
        if (!m_shadowOldDataDir.isEmpty()) {
            QDir(m_shadowOldDataDir).removeRecursively();   // 旧内置版旁路数据已复制进新版 data/，清掉废弃目录
            m_shadowOldDataDir.clear();
        }
        if (m_replace && !m_backupDir.isEmpty()) {
            QDir(m_backupDir).removeRecursively();   // 成功换新：旧版本备份尽力清理
            m_backupDir.clear();
        }
        m_uninstalled = false;
        m_shadowReplace = false;
        Complete(true, QString());
    }

    /* 热更新换入失败：删掉未完成的新目录，把旧版目录从 .trash 移回原位，并恢复清单与启用状态。 */
    bool RestoreOld(QString* err) {
        if (!m_uninstalled) return true;
        if (QFileInfo::exists(m_target)) QDir(m_target).removeRecursively();
        m_renamed = false;
        if (m_shadowReplace) {
            /* 只读内置根的旧目录原封未动：重新登记并恢复启用即可（旧数据目录也未被改动）。 */
            WriteEnabledState(m_id, m_oldEnabled);
            const QJsonObject table =
                ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
            if (m_oldDir.isEmpty() || !QFileInfo::exists(m_oldDir)) {
                if (err) *err = QStringLiteral("旧版内置插件目录不存在，无法回滚");
                m_uninstalled = false;
                m_shadowReplace = false;
                m_shadowOldDataDir.clear();
                return false;
            }
            QSharedPointer<PluginEntry> e = ScanPluginDirectory(QFileInfo(m_oldDir), table);
            if (!e) {
                if (err) *err = QStringLiteral("旧版内置插件目录仍在，但重新登记清单失败");
                m_uninstalled = false;
                m_shadowReplace = false;
                m_shadowOldDataDir.clear();
                return false;
            }
            Runtime().AppendEntry(e);
            bool loadOk = false;
            if (m_oldEnabled && e->error.isEmpty()) {
                QString loadErr;
                loadOk = PluginHost::Instance().SetEnabled(m_id, true, &loadErr);
            }
            if (!loadOk) {
                PluginHost::Instance().PushSidebar();
                PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
            }
            m_uninstalled = false;
            m_shadowReplace = false;
            m_shadowOldDataDir.clear();
            return true;
        }
        if (m_backupDir.isEmpty() || !QFileInfo::exists(m_backupDir)) {
            if (err) *err = QStringLiteral("旧版插件备份不存在，无法回滚");
            return false;
        }
        const QString restoreTo = m_oldDir.isEmpty() ? m_target : m_oldDir;
        if (!QDir().rename(m_backupDir, restoreTo)) {
            if (err) *err = QStringLiteral("恢复旧版插件目录失败（旧版仍在 plugins/.trash）");
            return false;
        }
        WriteEnabledState(m_id, m_oldEnabled);
        const QJsonObject table =
            ReadJsonObject(Runtime().EnabledPath()).value(QStringLiteral("启用")).toObject();
        QSharedPointer<PluginEntry> e = ScanPluginDirectory(QFileInfo(restoreTo), table);
        if (!e) {
            if (err) *err = QStringLiteral("旧版插件目录已恢复，但重新登记清单失败");
            m_uninstalled = false;
            m_backupDir.clear();
            return false;
        }
        Runtime().AppendEntry(e);
        bool loadOk = false;
        if (m_oldEnabled && e->error.isEmpty()) {
            QString loadErr;
            loadOk = PluginHost::Instance().SetEnabled(m_id, true, &loadErr);
        }
        if (!loadOk) {
            PluginHost::Instance().PushSidebar();
            PluginHost::Instance().DispatchEvent(XJS_PLUGIN_EVT_PLUGINS, 0, nullptr);
        }
        m_uninstalled = false;
        m_backupDir.clear();
        return true;
    }

    void Complete(bool ok, const QString& err) {
        if (m_finished) return;
        m_finished = true;
        m_tick.stop();
        m_timeout.stop();
        if (m_proc) {
            m_proc->disconnect(this);
            m_proc->kill();
            m_proc->deleteLater();
            m_proc = nullptr;
        }
        if (!ok) {
            QDir(m_staging).removeRecursively();
            if (m_renamed) QDir(m_target).removeRecursively();
        }
        if (m_onDone) m_onDone(ok, err);
        deleteLater();
    }

    QString m_id;
    QString m_staging;
    QString m_target;
    qint64 m_totalBytes = 0;
    QVector<ExtractCommand> m_commands;
    bool m_replace = false;
    bool m_uninstalled = false;
    bool m_shadowReplace = false;   /* 旧版在只读内置根：未移动旧目录，仅运行时摘除 + 可写根覆盖 */
    bool m_oldEnabled = false;
    QString m_backupDir;
    QString m_shadowOldDataDir;     /* 只读内置旧版旁路 dataDir（成功换新后清理；回滚时原样保留） */
    QString m_oldDir;   /* 更新前旧版实际目录（可能在 exeDir 内置根），回滚恢复到该原位 */
    PluginHost::InstallProgressFn m_onProgress;
    PluginHost::InstallDoneFn m_onDone;
    QProcess* m_proc = nullptr;
    QTimer m_tick;
    QTimer m_timeout;
    int m_cmdIndex = 0;
    int m_lastPercent = -1;
    QString m_lastErr;
    bool m_renamed = false;
    bool m_finished = false;
};

// 解压后的二次核对：不收符号链接，实际大小/数量不超上限。
bool CheckExtractedTree(const QString& root, QString* err) {
    int files = 0;
    qint64 bytes = 0;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        if (fi.isSymLink()) {
            *err = QStringLiteral("插件解压结果包含符号链接，已拒绝");
            return false;
        }
        if (fi.isFile()) {
            ++files;
            bytes += fi.size();
            if (files > kMaxZipEntries || bytes > kMaxExtractedBytes) {
                *err = QStringLiteral("插件解压后超过大小/文件数上限");
                return false;
            }
        }
    }
    return true;
}

bool ReadManifestId(const QString& dir, QString* id, QString* err) {
    QFile f(XjsPathJoin(dir, QStringLiteral("manifest.json")));
    if (!f.open(QIODevice::ReadOnly)) {
        *err = QStringLiteral("压缩包内缺少 manifest.json");
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        *err = QStringLiteral("压缩包内的 manifest.json 不是有效的 JSON 对象");
        return false;
    }
    const QJsonObject o = doc.object();
    const QString mid = o.value(QStringLiteral("标识")).toString().trimmed();
    if (mid.isEmpty()) {
        *err = QStringLiteral("压缩包 manifest.json 缺少「标识」");
        return false;
    }
    *id = mid;
    return true;
}

} // namespace

bool PluginHost::InstallFromZip(const QString& id, const QString& zipPath, bool replace,
                                InstallProgressFn onExtractProgress, InstallDoneFn onDone,
                                QString* err) {
    QString dummy;
    if (!err) err = &dummy;
    err->clear();
    if (!SafePluginDirName(id)) {
        *err = QStringLiteral("插件标识非法");
        return false;
    }
    if (!Runtime().Started()) {
        *err = QStringLiteral("插件宿主尚未启动");
        return false;
    }
    const bool installed = Runtime().FindById(id) != nullptr;
    if (!replace) {
        if (installed) {
            *err = QStringLiteral("该插件已安装");
            return false;
        }
    } else if (!installed) {
        *err = QStringLiteral("该插件未安装，无法更新");
        return false;
    }
    /* 写入统一走可写用户根（DataRoot/plugins）：只读安装目录（Program Files）下商城装/更新插件不再失败；
       便携模式下该路径就是 exeDir/plugins。更新可写根旧插件由 UninstallPlugin 移入 .trash；
       更新只读内置根旧插件则运行时摘除并保留旧目录，新版落到可写根后由扫描优先级覆盖。 */
    const QString pluginsRoot = WritablePluginsRoot();
    const QString target = XjsPathJoin(pluginsRoot, id);
    if (!replace && QFileInfo::exists(target)) {
        *err = QStringLiteral("插件目录已存在: %1").arg(target);
        return false;
    }
    if (!QDir().mkpath(pluginsRoot)) {
        *err = QStringLiteral("无法创建插件目录: %1").arg(pluginsRoot);
        return false;
    }
    const QString staging = XjsPathJoin(
        pluginsRoot, QStringLiteral(".install-%1-%2").arg(QCoreApplication::applicationPid()).arg(id));
    if (QFileInfo::exists(staging) && !QDir(staging).removeRecursively()) {
        *err = QStringLiteral("无法清理上次残留的暂存目录");
        return false;
    }
    if (!QDir().mkpath(staging)) {
        *err = QStringLiteral("无法创建暂存目录");
        return false;
    }
    auto fail = [&](const QString& msg) -> bool {
        QDir(staging).removeRecursively();
        *err = msg;
        return false;
    };

    QString msg;
    qint64 totalBytes = 0;
    if (!ValidateZip(zipPath, &msg, &totalBytes)) return fail(msg);
    QVector<ExtractCommand> commands = ExtractCommands(zipPath, staging, &msg);
    if (commands.isEmpty()) {
        return fail(QStringLiteral("解压失败: %1")
                        .arg(msg.isEmpty() ? QStringLiteral("没有可用的解压工具") : msg));
    }

    // 启动后由任务对象持有全部状态并异步推进；onDone 可能在 Start() 内同步回调（启动工具失败）。
    auto* task = new InstallTask(id, staging, target, totalBytes, std::move(commands), replace,
                                 std::move(onExtractProgress), std::move(onDone));
    task->Start();
    return true;
}

} // namespace xjs