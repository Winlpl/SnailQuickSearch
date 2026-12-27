#include "xjs_app.h"
#include "xjs_path.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocale>
#include <QStandardPaths>
#include <QStringList>
#include <QStorageInfo>
#include <QSysInfo>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QtDebug>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <cstring>
#include <QtMath>

#include "xjs_i18n.h"
#include "xjs_config.h"
#include "xjs_host_window_registry.h"
#include "xunjieso.h"   /* 只在本文件出现 */

namespace xjs {

namespace {

/* 数据根目录：便携运行（exe 目录可写）继续用 exe 根；安装到 Program Files、
   macOS Translocation、Linux 系统目录等只读位置时，回退到系统用户数据目录。
   这里只做一次真实写探针，不靠 QFileInfo::isWritable（Windows ACL 下不可靠）。 */
QString PickDataRoot() {
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString probeName = QStringLiteral(".xjs_write_probe_%1")
                                  .arg(QCoreApplication::applicationPid());

    auto writable = [&probeName](const QString& dir, bool* ok) {
        const QString probePath = XjsPathJoin(dir, probeName);
        QFile probe(probePath);
        if (!probe.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (ok) *ok = false;
            return false;
        }
        probe.close();
        probe.remove();
        if (ok) *ok = true;
        return true;
    };

    bool ok = false;
    if (writable(exeDir, &ok)) return exeDir;

    QString fallback = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (fallback.isEmpty()) {
        fallback = XjsPathJoin(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation),
                               QStringLiteral("SnailQuickSearch"));
    }
    if (fallback.isEmpty()) return exeDir;

    QDir().mkpath(fallback);
    if (writable(fallback, &ok)) return fallback;
    qWarning().noquote() << "数据目录不可写，回退目录也不可写:" << fallback;
    return fallback;
}

} // namespace

QString DataRoot() {
    static const QString root = PickDataRoot();
    return root;
}

QString DataDir() {
    const QString dir = XjsPathJoin(DataRoot(), QStringLiteral("data"));
    if (!QDir().mkpath(dir))
        qWarning().noquote() << "数据目录创建失败:" << dir;
    return dir;
}

QString DbPath() {
    return XjsPathJoin(DataRoot(), QStringLiteral("xjs_db.dat"));
}

QString Engine::Version() const {
    const char* v = ::xjs_GetVersion();
    return v ? QString::fromUtf8(v) : QString();
}

QString Engine::DatabasePath() const { return DbPath(); }

/* 软件版本（关于页复制版本信息/检查更新共用）：唯一来源 = 编译时刻（年.月.日.小时，
   构建期由 cmake/BuildVersion.cmake 生成 xjs_build_version.h），启动时写入
   QCoreApplication::applicationVersion；Windows VERSIONINFO / macOS Info.plist 同源。
   引擎版本只作“搜索核心版本”显示，不再冒充软件版本。 */
QString AppVersionText() {
    return QCoreApplication::applicationVersion();
}

/* 关于页“编译时间”与崩溃报告共用：读自身 PE 头 TimeDateStamp（链接时刻，Unix 秒 UTC），
   不用 __DATE__/__TIME__（增量重编会停在旧日期）；非 PE 退回落盘时间。 */
static quint32 AppReadU32(const QByteArray& b, int off) {
    if (off < 0 || off + 4 > b.size()) return 0;
    return quint32(quint8(b.at(off))) | (quint32(quint8(b.at(off + 1))) << 8)
         | (quint32(quint8(b.at(off + 2))) << 16) | (quint32(quint8(b.at(off + 3))) << 24);
}

static bool AppPeTimestamp(const QString& path, quint32* ts) {
    if (ts) *ts = 0;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray dos = f.read(0x40);
    if (dos.size() < 0x40 || dos.at(0) != 'M' || dos.at(1) != 'Z') return false;
    const quint32 peOff = AppReadU32(dos, 0x3C);
    if (peOff < 0x40 || !f.seek(qint64(peOff))) return false;
    const QByteArray nt = f.read(0x18);
    if (nt.size() < 0x18 || nt.at(0) != 'P' || nt.at(1) != 'E'
        || nt.at(2) != '\0' || nt.at(3) != '\0') return false;
    const quint32 stamp = AppReadU32(nt, 8);
    if (stamp == 0 || !ts) return false;
    *ts = stamp;
    return true;
}

QString AppBuildTimeText() {
    quint32 stamp = 0;
    if (AppPeTimestamp(QCoreApplication::applicationFilePath(), &stamp)) {
        const QDateTime t = QDateTime::fromSecsSinceEpoch(qint64(stamp), QTimeZone::UTC).toLocalTime();
        if (t.isValid()) return t.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    const QDateTime t = QFileInfo(QCoreApplication::applicationFilePath()).lastModified();
    return t.isValid() ? t.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
                       : QStringLiteral("?");
}

static bool AppRunningAsAdmin() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD cb = sizeof(elev);
    const bool admin = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &cb)
                    && elev.TokenIsElevated != 0;
    CloseHandle(token);
    return admin;
#else
    return ::geteuid() == 0;
#endif
}

QString AppEnvText() {
    QString os = QSysInfo::prettyProductName();
    if (os.isEmpty()) os = QSysInfo::productType();
    if (os.isEmpty()) os = QStringLiteral("?");
#ifdef Q_OS_WIN
    if (os.startsWith(QStringLiteral("Windows 11"))) os = QStringLiteral("Windows 11");
    else if (os.startsWith(QStringLiteral("Windows 10"))) os = QStringLiteral("Windows 10");
    const QStringList kv = QSysInfo::kernelVersion().split(QLatin1Char('.'));
    if (kv.size() >= 3 && !os.contains(QStringLiteral("Build")))
        os += QStringLiteral(" (Build ") + kv.at(2) + QLatin1Char(')');
#endif
    return os
         + QStringLiteral(" · ") + QSysInfo::currentCpuArchitecture()
         + QStringLiteral(" · ") + (sizeof(void*) == 8 ? QStringLiteral("64-bit") : QStringLiteral("32-bit"))
         + QStringLiteral(" · ")
         + (AppRunningAsAdmin() ? Tr(QStringLiteral("设置.关于.管理员权限"))
                                : Tr(QStringLiteral("设置.关于.标准权限")));
}

bool Engine::Open(QString* err) {
    if (m_e) return true;
    m_exitSaved = false;
    ClearFieldCache();
    {
        std::lock_guard<std::mutex> lk(m_loadMu);
        m_loadFinished = false;
        m_loadOk = true;
        m_loadError.clear();
    }
    m_e = ::xjs_Create();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎创建失败: xjs_Create 返回空");
        return false;
    }
    /* 参照插件 DLL 的 Init 用 xjs_GetDefaultEngine 取数据引擎（mcp-service 缺它就拒绝启动）。
       首窗引擎创建即设为进程默认；后续窗口自建引擎不改全局默认（插件仍以首窗数据为准）。 */
    ::xjs_SetDefaultEngine(m_e);

    /* 遍历进度：MFT/U盘枚举器本来就会按条累加；标准权限/非 NTFS 的目录递归没有总数，
       引擎也会在注册了本回调时逐条累加（不注册则零额外原子写）。宿主只读快照。 */
    ::xjs_SetCallback(m_e, XJS_EVENT_ENUM_PROGRESS,
                      reinterpret_cast<const void*>(&Engine::EnumProgressCallback), this);

    /* 文件同步逐条变化（新建/修改/重命名/删除）：必须在加载库之前登记（引擎文档要求
       回调在发起遍历/加载前设好）。同步线程只排队，UI 线程广播到各宿主窗 ——
       结果对象只覆盖“删除”，材料化结果的新建没有任何事件，宿主靠这条流收口。 */
    HostWindowRegistry::InstallSyncAfter(m_e);
    /* 盘变化 17/18 与同步变化同属“主引擎只装一次”：注册必须在加载库之前，
       引擎同步线程启动后才收得到。 */
    HostWindowRegistry::InstallDriveWatch(m_e);

    /* 目录大小级联同步恒开（现有版同口径），必须在加载之前下发 */
    ::xjs_db_SetParentSizeSync(m_e, TRUE);

    /* 性能统计开关是“引擎不保存的设置”：配置里的三布尔才是事实源，必须在 Load 之前下发，
       否则本次加载/扫描按默认“开”跑，与用户上次关掉的意图相反（同现有版 XjsPerfStatApply） */
    {
        const QJsonObject o = App::Get().config.ReadAll();
        const bool ls = o.value(QStringLiteral("统计载入保存")).toBool(true);
        const bool scn = o.value(QStringLiteral("统计磁盘遍历")).toBool(true);
        const bool sync = o.value(QStringLiteral("统计同步")).toBool(true);
        ::xjs_db_SetPerformanceSwitch(m_e, ls ? TRUE : FALSE);
        ::xjs_db_SetScanPerformanceSwitch(m_e, scn ? TRUE : FALSE);
        ::xjs_sync_SetPerformanceSwitch(m_e, sync ? TRUE : FALSE);
        /* 盘变化监视：设置页总开关默认开（引擎 ABI 默认关）。同步线程在 Load
           完成后自动启动，此刻未运行只记开关，Start 后会拉起监视。 */
        ::xjs_sync_SetDriveWatch(m_e, o.value(QStringLiteral("磁盘变化监视")).toBool(true) ? TRUE : FALSE);
    }

    const QString dst = DbPath();

    /* 有库加载与空库建库都先下发词典：以前只在无库分支下发，库文件存在（哪怕 0 字节）
       就跳过，用户改过的 Filter.json 永远进不了引擎，分类计数/胶囊类型全按旧默认。 */
    ApplySavedDictionaries();

    /* 索引库直接放软件根目录（2026-12-08 用户口径）：
       - 有库：直接 Load；
       - 无库：不伪造空文件、也不 Load（空库异步加载会停在 LOADING），清成空库后
         立即自动遍历本机固定盘建索引（见 StartInitialScan），扫描结束由宿主落盘。
       旧库不兼容：不做 data/xjs_db.dat 迁移，旧库直接丢弃重建。 */
    if (!QFileInfo::exists(dst)) {
        if (!::xjs_db_Clear(m_e)) {
            if (err) *err = QStringLiteral("数据库不存在，初始化空库失败: %1")
                                .arg(QString::fromUtf8(::xjs_GetLastErrorMsg(m_e)));
            ::xjs_Destroy(m_e);
            m_e = nullptr;
            return false;
        }
        /* 首启无库 = 空索引没有意义，按参照第一次启动的口径直接建库：先开默认字段、
           下发分类/别名词典，再异步遍历本机固定盘。扫描失败不拦启动（用户仍可在
           设置-索引页手动重建），失败原因写日志。 */
        /* 无库 = 空索引直接建库并异步扫描，不走 xjs_db_Load 回调；提前置加载已收口，
           让首帧揭幕后插件可立即启动（扫描由引擎后台线程进行，不阻塞插件加载）。 */
        {
            std::lock_guard<std::mutex> lk(m_loadMu);
            m_loadFinished = true;
            m_loadOk = true;
            m_loadError.clear();
        }
        StartInitialScan();
        return true;
    }

    /* 加载回调必须先于 xjs_db_Load 登记：异步加载可能极快收口，晚登记会漏掉事件。 */
    ::xjs_SetCallback(m_e, XJS_EVENT_LOAD_FAILED,
                      reinterpret_cast<const void*>(&Engine::LoadFailedCallback), this);
    ::xjs_SetCallback(m_e, XJS_EVENT_LOAD_COMPLETE,
                      reinterpret_cast<const void*>(&Engine::LoadCompleteCallback), this);

    /* 引擎要 UTF-8 路径（现有版 Utf16ToUtf8 同口径），不能用 QFile::encodeName 的本地码页 */
    const QByteArray dbUtf8 = dst.toUtf8();
    const int st = ::xjs_db_Load(m_e, dbUtf8.constData(), TRUE);
    if (st != XJS_LOAD_OK) {
        if (err) *err = QStringLiteral("数据库加载提交失败: code=%1（%2）").arg(st).arg(dst);
        {
            std::lock_guard<std::mutex> lk(m_loadMu);
            m_loadFinished = true;
            m_loadOk = false;
            m_loadError = *err;
        }
        ::xjs_Destroy(m_e);
        m_e = nullptr;
        return false;
    }
    return true;
}

bool Engine::OpenShared(::xjs_engine* shared, QString* err) {
    if (err) err->clear();
    if (m_e) return true;
    if (!shared) {
        if (err) *err = QStringLiteral("共享数据库句柄为空（主引擎尚未创建）");
        return false;
    }
    m_e = shared;
    m_ownsEngine = false;               /* 不接管默认引擎，也不销毁/保存共享数据库 */
    ClearFieldCache();
    return EnsureResult(err);           /* 只建本窗自己的结果对象（结果回调按对象挂） */
}

void Engine::Close() {
    if (m_result) {
        /* 共享结果只有在主引擎仍持有同一句柄时才能 Destroy：若 App 引擎已经先关，
           其析构早已把登记结果交给删除线程回收，这里再 Destroy 就是悬垂。
           （正常退出由 HostWindowRegistry::CloseSecondary 先收窗；这是漏网路径的兜底） */
        if (m_ownsEngine || App::Get().engine.Handle() == m_e) {
            ::xjs_result_Destroy(m_result);
        } else {
            /* 走到这里说明退出清理漏了子窗；引擎析构已回收结果，只能不再触碰 */
            qWarning().noquote() << "共享结果对应的主引擎已关闭，跳过 xjs_result_Destroy";
        }
        m_result = nullptr;
    }
    if (m_e) {
        /* 共享引擎对象只借数据库：不 Destroy、不 Save，主引擎还活着。 */
        if (m_ownsEngine) {
            {
                std::lock_guard<std::mutex> lk(m_loadMu);
                m_loadNotify = nullptr;
            }
            ::xjs_Destroy(m_e);   /* 只销毁，不 Save：绝不覆盖用户数据库 */
        }
        m_e = nullptr;
    }
    ClearFieldCache();
    m_ownsEngine = true;
}

bool Engine::SaveOnExit(QString* err, bool stopSync, bool force) {
    if (err) err->clear();
    if (!m_e || !m_ownsEngine || (m_exitSaved && !force)) return true;
    /* 扫描/加载中退出不写半成品索引：停扫后保持旧库原样，下次启动重新加载/续扫。
       正常退出才允许停同步；系统注销的 commitData 路径用 pause，注销被取消时不丢监听。 */
    if (Scanning()) {
        ::xjs_db_StopScan(m_e);
        ::xjs_sync_AllStop(m_e, FALSE);
        m_exitSaved = true;   /* 兜底调用不得再把刚停下的半成品索引写回正式库 */
        return true;
    }
    if (stopSync)
        ::xjs_sync_AllStop(m_e, TRUE);
    else
        ::xjs_sync_Pause(m_e, TRUE);
    /* 先排空写队列再存库：否则刚设的别名/评分只留在内存里，随进程蒸发 */
    for (int i = 0; i < 10 && HasPendingWrites(); ++i) {
        if (FlushWriteQueue()) break;
        QThread::msleep(100);
    }
    const QByteArray dbPath = DbPath().toUtf8();
    bool ok = false;
    for (int i = 0; i < 10; ++i) {
        if (::xjs_db_Save(m_e, dbPath.constData())) {
            ok = true;
            break;
        }
        QThread::msleep(100);
    }
    if (!stopSync) ::xjs_sync_Pause(m_e, FALSE);
    if (!ok) {
        if (err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
        return false;
    }
    m_exitSaved = true;
    return true;
}

bool Engine::SaveSnapshot(QString* err) {
    if (err) err->clear();
    if (!m_e || !m_ownsEngine) return true;
    /* 扫描/加载中不存半成品；扫描结束由宿主调用，此时库已是完整新索引。 */
    if (Scanning()) return true;
    ::xjs_sync_Pause(m_e, TRUE);
    for (int i = 0; i < 10 && HasPendingWrites(); ++i) {
        if (FlushWriteQueue()) break;
        QThread::msleep(100);
    }
    const QByteArray dbPath = DbPath().toUtf8();
    bool ok = false;
    for (int i = 0; i < 10; ++i) {
        if (::xjs_db_Save(m_e, dbPath.constData())) {
            ok = true;
            break;
        }
        QThread::msleep(100);
    }
    ::xjs_sync_Pause(m_e, FALSE);
    if (!ok) {
        if (err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
        return false;
    }
    return true;
}

bool Engine::Loading() const {
    return m_e && ::xjs_db_GetEngineState(m_e) == XJS_DB_STATE_LOADING;
}

int Engine::FileCount() const {
    return m_e ? ::xjs_db_GetFileCount(m_e) : 0;
}

/* 设置-索引页“重建”对话框：盘表只问引擎，不自己再枚举一遍。
   引擎的 GetDrivesJson 条目带“盘符/盘类型”，这里只留固定盘(3)与U盘(2)，与参照同一口径。 */
QVector<Engine::IndexDrive> Engine::IndexableDrives() const {
    QVector<IndexDrive> out;
    if (!m_e) return out;
    const char* raw = ::xjs_db_GetDrivesJson(m_e, 0);   /* 0 = 全部盘 */
    if (!raw || !*raw) return out;
    const QByteArray json(raw);   /* 引擎返回内部指针，先整段拷走 */
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) return out;
    for (const QJsonValue& v : doc.array()) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString letter = o.value(QStringLiteral("盘符")).toString().trimmed();
        const int type = o.value(QStringLiteral("盘类型")).toInt();
        if (letter.isEmpty() || (type != 2 && type != 3)) continue;
        IndexDrive d;
        if (letter.size() == 1 && xjs::XjsPathAsciiDriveLetter(letter.at(0)))
            d.path = letter.at(0).toUpper() + QStringLiteral(":\\");
        else
            d.path = letter;   /* 非 Windows 引擎若给路径，原样保留 */
        d.type = type;
        out.push_back(d);
    }
    return out;
}

int Engine::DatabaseState() const {
    return m_e ? ::xjs_db_GetEngineState(m_e) : XJS_DB_STATE_IDLE;
}

bool Engine::DatabaseIdle() const {
    return DatabaseState() == XJS_DB_STATE_IDLE;
}

/* "枚举类忙"合并口径（原 xjs_IsScanning 的业务语义，该公共谓词已于 2026-12-10 删除）：
   LOADING 或 SCANNING 都算数据库暂不可用，退出保存/快照/重建等闸门用它；
   需要区分"真扫描"时用 DatabaseState() == XJS_DB_STATE_SCANNING。 */
bool Engine::Scanning() const {
    if (!m_e) return false;
    const int 状态 = ::xjs_db_GetEngineState(m_e);
    return 状态 == XJS_DB_STATE_LOADING || 状态 == XJS_DB_STATE_SCANNING;
}

/* 空态与状态栏共用：同一帧读到同一组原子快照，不会出现两处数字差一拍 */
QString ScanProgressText(const Engine& eng) {
    /* 计数用千分位精确值，不走 WanText 的“万”缩写：进度要能看出一项一项在涨 */
    const auto 数 = [](int n) { return QLocale(QLocale::English, QLocale::UnitedStates).toString(n); };
    const QString drive = eng.ScanDrive().isNull() ? QStringLiteral("?") : QString(eng.ScanDrive());
    if (eng.ScanTotal() > 0) {
        const int pct = qBound(0, static_cast<int>(
                                      static_cast<qint64>(eng.ScanDone()) * 100 / eng.ScanTotal()),
                               100);
        return QStringLiteral("正在扫描磁盘 %1 · 已遍历 %2 / %3 项（%4%）")
            .arg(drive, 数(eng.ScanDone()), 数(eng.ScanTotal()))
            .arg(pct);
    }
    return QStringLiteral("正在扫描磁盘 %1 · 已遍历 %2 项")
        .arg(drive, 数(eng.ScanDone()));
}

/* 分类/别名词典是“引擎不保存的设置”。必须在 Load / 扫描之前下发：
   有库加载分支以前完全没走这里，Filter.json 改了也不会生效（IDX-001 旧类型不重算的
   直接原因）；无库分支也复用同一入口，避免两套下发逻辑漂移。 */
void Engine::ApplySavedDictionaries() {
    if (!m_e) return;
    auto applyDict = [this](const QString& fileName, bool alias) {
        const QString path = ConfigFilePath(fileName);
        if (path.isEmpty()) return;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QByteArray bytes = f.readAll();
        if (bytes.isEmpty()) return;
        if (alias)
            ApplyAliasJson(QString::fromUtf8(bytes));
        else
            ApplyFilterJson(QString::fromUtf8(bytes));
    };
    applyDict(QStringLiteral("Filter.json"), false);
    applyDict(QStringLiteral("Alias.json"), true);
}

/* 首启无库自动建索引：参照旧宿主首启口径（默认四字段 + 词典先下发 + 异步遍历），
   但盘表用引擎给出的固定盘根逐个显式传入。显式卷根在标准权限下会先试 MFT、失败后
   回落目录递归，不会命中“空参数全盘 = 需要管理员”的拒绝分支。 */
void Engine::StartInitialScan() {
    if (!m_e || !m_ownsEngine) return;

    static const char* const kDefaultFields[4] = {
        "文件大小", "修改时间", "文件评分", "别名"
    };
    for (const char* name : kDefaultFields)
        ::xjs_db_AddField(m_e, name, nullptr);

    /* 词典是“引擎不保存的设置”，必须在扫描之前下发，入库即按配置分类/置别名。 */
    ApplySavedDictionaries();

    QStringList drives;
    for (const IndexDrive& d : IndexableDrives()) {
        if (d.type == 3) drives << d.path;   /* 首建只扫固定盘；U 盘接入走盘变化自动扫描 */
    }
    if (drives.isEmpty()) {
        qWarning().noquote() << "首启自动建索引跳过：引擎没有报告固定盘";
        return;
    }
    QJsonArray arr;
    for (const QString& root : drives) arr.append(root);
    const QByteArray drivesJson = QJsonDocument(arr).toJson(QJsonDocument::Compact);

    m_scanDone.store(0, std::memory_order_relaxed);
    m_scanTotal.store(0, std::memory_order_relaxed);
    m_scanDrive.store(0, std::memory_order_relaxed);
    if (!::xjs_db_ScanPath(m_e, drivesJson.constData(), TRUE)) {
        qWarning().noquote() << QStringLiteral("首启自动建索引失败: %1")
                                    .arg(QString::fromUtf8(::xjs_GetLastErrorMsg(m_e)));
        return;
    }
    qInfo().noquote() << QStringLiteral("首启无库，已开始自动建索引: %1").arg(drives.join(QStringLiteral("、")));
}

/* 参照 XjsEngineRebuildEx：扫描中拒绝；停同步 → 销毁结果对象 → 清库 → 删旧库文件 →
   按本对话框勾选重放字段 → 异步 ScanPath。失败时把引擎最近错误原文带出去，由设置窗提示。 */
bool Engine::RebuildIndex(const bool fields[7], const QStringList& drives, QString* err) {
    if (err) err->clear();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    if (!m_ownsEngine) {
        if (err) *err = QStringLiteral("共享数据库窗口不能重建索引");
        return false;
    }
    const int 状态 = DatabaseState();
    if (状态 == XJS_DB_STATE_LOADING) {
        if (err) *err = QStringLiteral("正在加载数据库，不能重建");
        return false;
    }
    if (状态 == XJS_DB_STATE_SCANNING) {
        if (err) *err = QStringLiteral("正在扫描，不能重建");
        return false;
    }
    ::xjs_sync_AllStop(m_e, FALSE);
    if (m_result) {
        ::xjs_result_Destroy(m_result);
        m_result = nullptr;
    }
    if (!::xjs_db_Clear(m_e)) {
        if (err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
        return false;
    }
    /* 内存清空成功后再删旧库文件：Clear 失败时不能把用户旧库删掉 */
    QFile::remove(DbPath());

    static const char* const kFields[7] = {
        "文件评分", "文件大小", "修改时间", "创建时间", "访问时间", "文件属性", "别名"
    };
    for (int i = 0; i < 7; ++i) {
        if (!fields[i]) continue;
        const QByteArray name = QString::fromUtf8(kFields[i]).toUtf8();
        ::xjs_db_AddField(m_e, name.constData(), nullptr);
    }
    {
        /* 重建后的字段集合马上生效；扫描期间读锁偶发拿不到时也用这份预期值，不闪回 false。 */
        std::lock_guard<std::mutex> lk(m_fieldCacheMutex);
        m_fieldCache.clear();
        for (int i = 0; i < 7; ++i)
            m_fieldCache.insert(QString::fromUtf8(kFields[i]), fields[i]);
    }

    QByteArray drivesJson;
    if (!drives.isEmpty()) {
        QJsonArray a;
        for (const QString& root : drives) a.append(root);
        drivesJson = QJsonDocument(a).toJson(QJsonDocument::Compact);
    }
    m_scanDone.store(0, std::memory_order_relaxed);
    m_scanTotal.store(0, std::memory_order_relaxed);
    m_scanDrive.store(0, std::memory_order_relaxed);
    const bool ok = ::xjs_db_ScanPath(m_e, drivesJson.isEmpty() ? nullptr : drivesJson.constData(), TRUE) != FALSE;
    if (!ok && err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
    return ok;
}

/* 盘变化监视：宿主设置页总开关。引擎侧只发事件；同步未运行时先记开关。 */
bool Engine::SetDriveWatch(bool on) {
    if (!m_e) return false;
    return ::xjs_sync_SetDriveWatch(m_e, on ? TRUE : FALSE) != FALSE;
}

bool Engine::DriveWatchEnabled() const {
    return m_e && ::xjs_sync_IsDriveWatch(m_e) != FALSE;
}

/* 按盘自动同步：列表取库内盘符表（含用户已关闭的盘），开关逐个问引擎。 */
QStringList Engine::SyncDriveList() const {
    QStringList 列表;
    if (!m_e) return 列表;
    const QByteArray 文本 = QByteArray(::xjs_sync_GetMonitoredDrives(m_e));
    const QJsonArray 数组 = QJsonDocument::fromJson(文本).array();
    for (const QJsonValue& 值 : 数组) {
        const QString 盘 = 值.toString();
        if (!盘.isEmpty() && !列表.contains(盘)) 列表.push_back(盘);
    }
    return 列表;
}

bool Engine::SyncDriveAuto(const QString& path) const {
    if (!m_e || path.isEmpty()) return true;
    return ::xjs_sync_GetDriveAutoSync(m_e, path.toUtf8().constData()) != FALSE;
}

bool Engine::SetSyncDriveAuto(const QString& path, bool on) {
    if (!m_e || path.isEmpty()) return false;
    return ::xjs_sync_SetDriveAutoSync(m_e, path.toUtf8().constData(), on ? TRUE : FALSE) != FALSE;
}

QString Engine::LastErrorText() const {
    if (!m_e) return QString();
    const char* 文本 = ::xjs_GetLastErrorMsg(m_e);
    return 文本 ? QString::fromUtf8(文本) : QString();
}

QJsonArray Engine::SyncDriveStatusList() const {
    if (!m_e) return QJsonArray();
    const QByteArray 文本 = QByteArray(::xjs_sync_GetDriveStatusJson(m_e));
    return QJsonDocument::fromJson(文本).array();
}

/* 盘类型：先问引擎盘表（跨平台口径 2=U盘/3=固定盘），Windows 再按系统 API 兜底。
   盘符统一成 "E:\\" 比较；引擎条目是 "E:"，只差尾斜杠。 */
int Engine::DriveKind(const QString& root) const {
    if (!m_e) return 0;
    QString norm = root.trimmed();
    if (norm.isEmpty()) return 0;
    if (norm.size() >= 2 && norm.at(1) == QLatin1Char(':') && !norm.endsWith(QLatin1Char('\\')))
        norm += QLatin1Char('\\');
    for (const IndexDrive& d : IndexableDrives()) {
        QString p = d.path;
        if (!p.endsWith(QLatin1Char('\\'))) p += QLatin1Char('\\');
        if (p.compare(norm, Qt::CaseInsensitive) == 0) return d.type;
    }
#ifdef Q_OS_WIN
    if (norm.size() >= 2 && norm.at(1) == QLatin1Char(':')) {
        WCHAR rp[4] = {WCHAR(norm.at(0).toUpper().unicode()), L':', L'\\', 0};
        return int(::GetDriveTypeW(rp));
    }
#endif
#ifndef Q_OS_WIN
    /* POSIX 的 GetDrivesJson 只报根 "/"，盘变化事件给的是挂载点路径；
       用 QStorageInfo 比较自身与父目录的设备：设备不同 = 挂载出来的卷（U 盘/移动硬盘/
       dmg 等），按可移动盘处理，交给“U盘自动遍历”开关；根卷仍按固定盘。 */
    if (norm.startsWith(QLatin1Char('/'))) {
        if (norm == QLatin1String("/")) return 3;
        const QStorageInfo cur(norm);
        const QStorageInfo parent(QFileInfo(norm).absolutePath());
        if (cur.isValid() && parent.isValid() && !cur.device().isEmpty() &&
            cur.device() != parent.device()) {
            return 2;
        }
        return 3;
    }
#endif
    return 0;
}

/* 单盘增量扫描：非空 pathjson = 只重扫列出的盘（引擎只清这些盘的旧索引，其它盘保留）。
   async=TRUE，调用线程不阻塞；扫描中引擎返回 DB_BUSY。 */
bool Engine::ScanSingleDrive(const QString& root, QString* err) {
    if (err) err->clear();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    QString norm = root.trimmed();
    if (norm.isEmpty()) {
        if (err) *err = QStringLiteral("盘符为空");
        return false;
    }
    if (norm.size() >= 2 && norm.at(1) == QLatin1Char(':') && !norm.endsWith(QLatin1Char('\\')))
        norm += QLatin1Char('\\');
    QJsonArray a;
    a.append(norm);
    const QByteArray json = QJsonDocument(a).toJson(QJsonDocument::Compact);
    const bool ok = ::xjs_db_ScanPath(m_e, json.constData(), TRUE) != FALSE;
    if (!ok && err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
    return ok;
}

/* 增量扫描指定文件夹根（xjs_db_ScanPath 非空 pathjson 只清/重扫列出的根，其它盘与目录保留；
   引擎自动为文件夹根登记监听。失败带引擎最近错误文本，如管理员权限不足/引擎忙） */
bool Engine::ScanFolderRoot(const QString& dir, QString* err) {
    if (err) err->clear();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    QString norm = dir.trimmed();
    if (norm.isEmpty()) {
        if (err) *err = QStringLiteral("目录为空");
        return false;
    }
#ifdef Q_OS_WIN
    norm.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (norm.size() > 3 && norm.endsWith(QLatin1Char('\\'))) norm.chop(1);
#endif
    QJsonArray a;
    a.append(norm);
    const QByteArray json = QJsonDocument(a).toJson(QJsonDocument::Compact);
    const bool ok = ::xjs_db_ScanPath(m_e, json.constData(), TRUE) != FALSE;
    if (!ok && err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
    return ok;
}

/* 拔盘清索引：传盘符根，RemovePath 删目录时子项一并删；syncResult=TRUE 让各搜索结果
   同步收缩并触发变化事件。返回实际删除 ID 数（0 = 路径本就不存在/引擎忙）。 */
int Engine::RemoveDriveIndex(const QString& root) {
    if (!m_e) return 0;
    QString norm = root.trimmed();
    if (norm.isEmpty()) return 0;
    if (norm.size() >= 2 && norm.at(1) == QLatin1Char(':') && !norm.endsWith(QLatin1Char('\\')))
        norm += QLatin1Char('\\');
    const QByteArray p = norm.toUtf8();
    return ::xjs_db_RemovePathEx(m_e, p.constData(), TRUE, TRUE);
}

/* 排除目录列表：引擎属性表里的 JSON 数组（"D:\\temp" / "F:"），按原顺序去重返回。 */
QStringList Engine::ExcludedDirs() const {
    QStringList 列表;
    if (!m_e) return 列表;
    const QByteArray 文本 = QByteArray(::xjs_db_GetExcludedDirs(m_e));
    const QJsonArray 数组 = QJsonDocument::fromJson(文本).array();
    for (const QJsonValue& 值 : 数组) {
        const QString 路径 = 值.toString();
        if (!路径.isEmpty() && !列表.contains(路径))
            列表.push_back(路径);
    }
    return 列表;
}

/* 加入排除：引擎会在写锁内立即删除该目录子树的已有索引，大库可能阻塞数秒。 */
bool Engine::AddExcludedDir(const QString& path, QString* err) {
    if (err) err->clear();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    if (Loading() || Scanning()) {
        if (err) *err = QStringLiteral("引擎忙，请等待扫描/加载结束");
        return false;
    }
    const QString 路径 = path.trimmed();
    if (路径.isEmpty()) {
        if (err) *err = QStringLiteral("目录为空");
        return false;
    }
    ::xjs_ClearLastError(m_e);
    const bool ok = ::xjs_db_AddExcludedDir(m_e, 路径.toUtf8().constData()) != FALSE;
    if (!ok && err) *err = LastErrorText();
    return ok;
}

/* 取消排除：只让目录以后重新参与索引；旧数据要等下次遍历/重建才回来。 */
bool Engine::RemoveExcludedDir(const QString& path, QString* err) {
    if (err) err->clear();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    if (Loading() || Scanning()) {
        if (err) *err = QStringLiteral("引擎忙，请等待扫描/加载结束");
        return false;
    }
    const QString 路径 = path.trimmed();
    if (路径.isEmpty()) {
        if (err) *err = QStringLiteral("目录为空");
        return false;
    }
    ::xjs_ClearLastError(m_e);
    const bool ok = ::xjs_db_RemoveExcludedDir(m_e, 路径.toUtf8().constData()) != FALSE;
    /* 引擎对“目录本就不在排除列表”返回假但错误码保持成功；对 UI 是幂等成功，
       否则列表刚被别处刷新时用户会看到一条没有原因的失败提示。 */
    if (!ok && ::xjs_GetLastError(m_e) == 0) return true;
    if (!ok && err) *err = LastErrorText();
    return ok;
}

/* 单盘“重建索引”：先把该盘根下的旧索引全部删掉，再交给单盘扫描重建。
   ScanPath 自身也会清旧索引，这里仍显式做一次，保证“重建=从空开始”的语义不依赖
   扫描实现细节；盘符记录/自动同步开关/断点由扫描路径按既有规则保留或清零。 */
bool Engine::RebuildDriveIndex(const QString& root, QString* err) {
    if (err) err->clear();
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    if (Loading() || Scanning()) {
        if (err) *err = QStringLiteral("引擎忙，请等待扫描/加载结束");
        return false;
    }
    ::xjs_ClearLastError(m_e);
    (void)RemoveDriveIndex(root);
    const int clearError = ::xjs_GetLastError(m_e);
    /* 根下本来就没有索引时 RemovePathEx 返回 0 + INVALID_ARG；这对“重建”是正常起点。 */
    if (clearError != 0 && clearError != XJS_ERROR_INVALID_ARG) {
        if (err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
        return false;
    }
    return ScanSingleDrive(root, err);
}

/* 单盘“移除索引”：先删根下全部文件索引，再停监听并删盘符记录。
   文件本身不删除；删除盘符记录后该盘不再出现在同步列表，后续由用户重新建索引。 */
bool Engine::RemoveSyncDrive(const QString& root, int* removed, QString* err) {
    if (err) err->clear();
    if (removed) *removed = 0;
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    if (Loading() || Scanning()) {
        if (err) *err = QStringLiteral("引擎忙，请等待扫描/加载结束");
        return false;
    }
    QString norm = root.trimmed();
    if (norm.isEmpty()) {
        if (err) *err = QStringLiteral("盘符为空");
        return false;
    }
    if (norm.size() >= 2 && norm.at(1) == QLatin1Char(':') && !norm.endsWith(QLatin1Char('\\')))
        norm += QLatin1Char('\\');
    const QByteArray p = norm.toUtf8();
    /* 先清索引：写锁失败时盘符记录还在，用户可原地重试；反过来会留下“列表没盘、索引还在”的死链。 */
    ::xjs_ClearLastError(m_e);
    const int n = RemoveDriveIndex(norm);
    const int clearError = ::xjs_GetLastError(m_e);
    /* 根下本来就没有索引（例如刚登记、还没扫过的目录）时 RemovePathEx 返回 0 + INVALID_ARG；
       这不是失败，盘符记录仍应允许移除。DB_BUSY 等其它错误才中止。 */
    if (clearError != 0 && clearError != XJS_ERROR_INVALID_ARG) {
        if (err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
        return false;
    }
    /* RemovePathEx 会停监听并删除盘符记录；盘本来已关闭/未登记时允许继续清索引。 */
    if (!::xjs_sync_RemovePathEx(m_e, p.constData())) {
        if (err) *err = QString::fromUtf8(::xjs_GetLastErrorMsg(m_e));
        return false;
    }
    if (removed) *removed = n;
    return true;
}

/* 引擎统计原文（UTF-8, \r\n 分行）→ QString：丢 \r、去尾部空行/空格（与现有版 XjsStatTextW 同口径） */
static QString StatText(const char* utf8) {
    QString s = utf8 ? QString::fromUtf8(utf8) : QString();
    s.remove(QLatin1Char('\r'));
    while (s.endsWith(QLatin1Char('\n')) || s.endsWith(QLatin1Char(' '))) s.chop(1);
    return s;
}

qlonglong Engine::MemorySize() const {
    return m_e ? ::xjs_db_GetMemorySize(m_e) : 0;
}

QString Engine::MemorySizeText() const {
    return StatText(m_e ? ::xjs_db_GetMemorySizeString(m_e) : nullptr);
}

int Engine::IconPendingCount() const {
    return m_e ? ::xjs_icon_GetPendingCount(m_e) : 0;
}

int Engine::SyncPendingCount() const {
    return m_e ? ::xjs_sync_GetPendingCount(m_e) : 0;
}

int Engine::PendingIconCount(int searchFingerprint) const {
    if (!m_result || searchFingerprint < 0) return 0;
    return ::xjs_result_GetPendingIconCount(m_result, searchFingerprint);
}

bool Engine::PerfSwitch(PerfArea area) const {
    if (!m_e) return false;
    switch (area) {
    case PerfArea::LoadSave: return ::xjs_db_IsPerformanceSwitch(m_e) != FALSE;
    case PerfArea::Scan:     return ::xjs_db_IsScanPerformanceSwitch(m_e) != FALSE;
    case PerfArea::Sync:     return ::xjs_sync_IsPerformanceSwitch(m_e) != FALSE;
    }
    return false;
}

bool Engine::SetPerfSwitch(PerfArea area, bool on) {
    if (!m_e) return false;
    switch (area) {
    case PerfArea::LoadSave: return ::xjs_db_SetPerformanceSwitch(m_e, on ? TRUE : FALSE) != FALSE;
    case PerfArea::Scan:     return ::xjs_db_SetScanPerformanceSwitch(m_e, on ? TRUE : FALSE) != FALSE;
    case PerfArea::Sync:     return ::xjs_sync_SetPerformanceSwitch(m_e, on ? TRUE : FALSE) != FALSE;
    }
    return false;
}

QString Engine::PerfData(PerfArea area, PerfFormat fmt) const {
    if (!m_e) return QString();
    const int format = (fmt == PerfFormat::Json) ? XJS_PERF_FORMAT_JSON : XJS_PERF_FORMAT_TEXT;
    switch (area) {
    case PerfArea::LoadSave: return StatText(::xjs_db_GetPerformanceText(m_e, format));
    case PerfArea::Scan:     return StatText(::xjs_db_GetScanPerformanceText(m_e, format));
    case PerfArea::Sync:     return StatText(::xjs_sync_GetPerformanceText(m_e, format));
    }
    return QString();
}

void Engine::ClearPerfText(PerfArea area) {
    if (!m_e) return;
    switch (area) {
    case PerfArea::LoadSave: ::xjs_db_ClearPerformanceText(m_e); break;
    case PerfArea::Scan:     ::xjs_db_ClearScanPerformanceText(m_e); break;
    case PerfArea::Sync:     ::xjs_sync_ClearPerformanceText(m_e); break;
    }
}

bool Engine::EnsureResult(QString* err) {
    if (!m_e) {
        if (err) *err = QStringLiteral("引擎未就绪");
        return false;
    }
    if (m_result) return true;
    m_result = ::xjs_result_Create(m_e);
    if (!m_result && err) *err = QStringLiteral("xjs_result_Create 返回空");
    if (m_result) {
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_SNIPPET,
                                 reinterpret_cast<const void*>(&Engine::SnippetCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_PARTIAL,
                                 reinterpret_cast<const void*>(&Engine::PartialCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_PROGRESS,
                                 reinterpret_cast<const void*>(&Engine::ProgressCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_FAILED,
                                 reinterpret_cast<const void*>(&Engine::FailCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_DRAW_ICON,
                                 reinterpret_cast<const void*>(&Engine::DrawIconCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_ICON_ASK,
                                 reinterpret_cast<const void*>(&Engine::IconAskCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_COMPLETE,
                                 reinterpret_cast<const void*>(&Engine::CompleteCallback), this);
        ::xjs_result_SetCallback(m_result, XJS_RESULT_EVENT_CHANGE,
                                 reinterpret_cast<const void*>(&Engine::ChangeCallback), this);
        ClearSnippets(-1);
        ResetProgress();
    }
    return m_result != nullptr;
}

void Engine::ClearSnippets(int searchFingerprint) {
    std::lock_guard<std::mutex> lk(m_snippetMu);
    m_snippets.clear();
    m_snippetFp.store(searchFingerprint, std::memory_order_relaxed);
}

void Engine::ResetProgress() {
    m_partialFp.store(-1, std::memory_order_relaxed);
    m_partialTotal.store(0, std::memory_order_relaxed);
    m_partialScanned.store(0, std::memory_order_relaxed);
    m_partialCand.store(0, std::memory_order_relaxed);
    m_partialReads.store(false, std::memory_order_relaxed);
}

int Engine::PartialCallback(void* userData, ::xjs_engine*, ::xjs_result*, int searchFingerprint,
                            int, int totalCount, int scannedCount, int candidateCount) {
    if (!userData) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    if (searchFingerprint < eng->m_partialFp.load(std::memory_order_relaxed)) return 0;
    eng->m_partialTotal.store(totalCount, std::memory_order_relaxed);
    eng->m_partialScanned.store(scannedCount, std::memory_order_relaxed);
    eng->m_partialCand.store(candidateCount, std::memory_order_relaxed);
    std::function<void()> notify;
    {
        std::lock_guard<std::mutex> lk(eng->m_cbMu);
        notify = eng->m_partialNotify;
    }
    if (notify) notify();   /* 现有版 WM_SEARCH_PARTIAL 同语义：一批命中入结果集即刷 */
    return 0;
}

int Engine::ProgressCallback(void* userData, ::xjs_engine*, ::xjs_result*, int searchFingerprint,
                             int scannedCount, int candidateCount, int flags) {
    if (!userData) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    if (searchFingerprint < eng->m_partialFp.load(std::memory_order_relaxed)) return 0;
    eng->m_partialScanned.store(scannedCount, std::memory_order_relaxed);
    eng->m_partialCand.store(candidateCount, std::memory_order_relaxed);
    if ((flags & XJS_RESULT_PROGRESS_READ_CONTENT) != 0)
        eng->m_partialReads.store(true, std::memory_order_relaxed);
    return 0;
}

int Engine::EnumProgressCallback(void* userData, ::xjs_engine*, const char* driveLetter,
                                 int totalCount, int enumeratedCount) {
    if (!userData) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    eng->m_scanTotal.store(totalCount, std::memory_order_relaxed);
    eng->m_scanDone.store(enumeratedCount, std::memory_order_relaxed);
    eng->m_scanDrive.store(driveLetter && driveLetter[0]
                               ? static_cast<unsigned char>(driveLetter[0])
                               : 0,
                           std::memory_order_relaxed);
    return 0;   /* 永不中止遍历 */
}

void Engine::LoadFailedCallback(void* userData, ::xjs_engine*, int loadState,
                                int errorCode, const char* errorText) {
    if (!userData) return;
    Engine* eng = static_cast<Engine*>(userData);
    const QString error = (errorText && *errorText)
                              ? QString::fromUtf8(errorText)
                              : QStringLiteral("数据库加载失败（状态 %1，错误码 %2）")
                                    .arg(loadState)
                                    .arg(errorCode);
    std::lock_guard<std::mutex> lk(eng->m_loadMu);
    eng->m_loadOk = false;
    eng->m_loadError = error;
}

void Engine::LoadCompleteCallback(void* userData, ::xjs_engine*, int /*fileCount*/) {
    if (!userData) return;
    Engine* eng = static_cast<Engine*>(userData);
    std::function<void(bool, const QString&)> notify;
    bool ok = false;
    QString error;
    {
        std::lock_guard<std::mutex> lk(eng->m_loadMu);
        eng->m_loadFinished = true;
        ok = eng->m_loadOk;
        error = eng->m_loadError;
        notify = std::move(eng->m_loadNotify);
        eng->m_loadNotify = nullptr;
    }
    if (notify) notify(ok, error);
}

void Engine::SetLoadCompleteNotify(std::function<void(bool, const QString&)> fn) {
    bool finished = false;
    bool ok = false;
    QString error;
    {
        std::lock_guard<std::mutex> lk(m_loadMu);
        if (!m_loadFinished) {
            m_loadNotify = std::move(fn);
            return;
        }
        finished = true;
        ok = m_loadOk;
        error = m_loadError;
    }
    if (finished && fn) fn(ok, error);
}

int Engine::FailCallback(void* userData, ::xjs_engine*, ::xjs_result*, int searchFingerprint,
                         const char* errorJson) {
    if (!userData || !errorJson) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    {   /* 错误JSON指针仅回调期间有效：先深拷贝再投递（引擎头文件口径） */
        std::lock_guard<std::mutex> lk(eng->m_failMu);
        eng->m_failFp = searchFingerprint;
        eng->m_failJson = QString::fromUtf8(errorJson);
    }
    std::function<void()> notify;
    {
        std::lock_guard<std::mutex> lk(eng->m_cbMu);
        notify = eng->m_failNotify;
    }
    if (notify) notify();
    return 0;
}

bool Engine::TakeSearchError(int fingerprint, QString* jsonOut) {
    std::lock_guard<std::mutex> lk(m_failMu);
    if (m_failFp != fingerprint) return false;   /* 不匹配 = 旧指纹残留或已取走 */
    m_failFp = -1;
    if (jsonOut) *jsonOut = std::move(m_failJson);
    m_failJson.clear();
    return true;
}

int Engine::SnippetCallback(void* userData, ::xjs_engine*, ::xjs_result*, int searchFingerprint,
                            int fileId, const char* snippetUtf8, int snippetLen, int keywordOffset,
                            int keywordLen, int lineNumber) {
    if (!userData || !snippetUtf8 || snippetLen <= 0 || fileId < 0) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    const int registered = eng->m_snippetFp.load(std::memory_order_relaxed);
    if (searchFingerprint < registered) return 0;   /* 已被新一轮搜索取代的在途批次 */
    {
        std::lock_guard<std::mutex> lk(eng->m_snippetMu);
        if (searchFingerprint == registered &&
            (eng->m_snippets.size() >= 4096 || eng->m_snippets.contains(fileId))) return 0;
    }
    const QString text = QString::fromUtf8(snippetUtf8, snippetLen);
    int keyA = 0, keyB = 0;
    if (keywordOffset >= 0 && keywordLen > 0 && keywordOffset <= snippetLen) {
        const QString prefix = QString::fromUtf8(snippetUtf8, keywordOffset);
        const QString key = QString::fromUtf8(snippetUtf8 + keywordOffset,
                                               qMin(keywordLen, snippetLen - keywordOffset));
        keyA = prefix.size();
        keyB = keyA + key.size();
    }
    Snippet sn;
    sn.line = lineNumber;
    if (keyB > keyA && keyA < text.size()) {
        const int b = qMin(keyB, int(text.size()));
        if (keyA > 0) sn.segs.push_back({text.left(keyA), false});
        sn.segs.push_back({text.mid(keyA, b - keyA), true});
        if (b < text.size()) sn.segs.push_back({text.mid(b), false});
    } else if (!text.isEmpty()) {
        sn.segs.push_back({text, false});
    }
    std::lock_guard<std::mutex> lk(eng->m_snippetMu);
    if (searchFingerprint != eng->m_snippetFp.load(std::memory_order_relaxed)) return 0;
    if (eng->m_snippets.size() >= 4096) return 0;
    eng->m_snippets.insert(fileId, std::move(sn));
    return 0;
}

int Engine::StartQuery(const QString& keyword, int mode) {
    return SubmitQuery(keyword, mode, m_filter);
}

int Engine::StartQueryWithFilter(const QString& keyword, int mode, const QString& filterName) {
    return SubmitQuery(keyword, mode, filterName);
}

int Engine::SubmitQuery(const QString& keyword, int mode, const QString& filterName) {
    if (!EnsureResult(nullptr)) return -1;
    m_groupRows.reset();
    ClearGroupRowProvider();
    m_sqlGroupFallback = 0;
    m_sqlGroupsReleased = false;
    ApplyFilterName(filterName);   /* 分类筛选跟随每次查询（引擎查询会重置结果集） */
    ResetProgress();
    /* 模式 → 引擎关键字类型（现有版 g_modeToKeyword 五档表） */
    static constexpr int kModeToKeyword[5] = {
        XJS_KEYWORD_WILDCARD, XJS_KEYWORD_REGEX, XJS_KEYWORD_SQL, XJS_KEYWORD_LUA, XJS_KEYWORD_LUA_EXEC
    };
    const int kwType = (mode >= 0 && mode < 5) ? kModeToKeyword[mode] : XJS_KEYWORD_WILDCARD;
    const QByteArray kw = keyword.toUtf8();
    const QByteArray sc = m_scopeFilter.toUtf8();
    const int fp = ::xjs_result_Query(m_result, kw.constData(), kwType,
                                      sc.isEmpty() ? nullptr : sc.constData(), FALSE);
    if (fp >= 0) { ClearSnippets(fp); m_partialFp.store(fp, std::memory_order_relaxed); m_lastFp.store(fp, std::memory_order_relaxed); }
    return fp;
}

int Engine::StartContentQuery(const QString& keyword, int mode, bool caseSensitive) {
    if (!EnsureResult(nullptr)) return -1;
    m_groupRows.reset();
    ClearGroupRowProvider();
    m_sqlGroupFallback = 0;
    m_sqlGroupsReleased = false;
    ApplyFilter();
    QString lit = keyword;
    const bool regex = (mode == 1);
    const bool userWild = !regex && (lit.contains(QLatin1Char('*')) || lit.contains(QLatin1Char('?')));
    QString esc;
    esc.reserve(lit.size() + 8);
    for (const QChar ch : lit) {
        if (ch == QLatin1Char('\\')) esc += QStringLiteral("\\\\");
        else if (ch == QLatin1Char('\'')) esc += QStringLiteral("''");
        else if (!regex && ch == QLatin1Char('*')) esc += QLatin1Char('%');
        else if (!regex && ch == QLatin1Char('?')) esc += QLatin1Char('_');
        else esc += ch;
    }
    QString sql = QStringLiteral("SELECT * FROM alltable WHERE FileContent ");
    if (regex) sql += (caseSensitive ? QStringLiteral("~ '") : QStringLiteral("~* '")) + esc + QLatin1Char('\'');
    else {
        if (!userWild) esc = QLatin1Char('%') + esc + QLatin1Char('%');
        sql += (caseSensitive ? QStringLiteral("LIKE '") : QStringLiteral("ILIKE '")) + esc + QLatin1Char('\'');
    }
    const QByteArray kw = sql.toUtf8();
    const QByteArray sc = m_scopeFilter.toUtf8();
    const int fp = ::xjs_result_Query(m_result, kw.constData(), XJS_KEYWORD_SQL,
                                      sc.isEmpty() ? nullptr : sc.constData(), FALSE);
    if (fp >= 0) { ClearSnippets(fp); m_partialFp.store(fp, std::memory_order_relaxed); m_lastFp.store(fp, std::memory_order_relaxed); }
    return fp;
}

int Engine::StartMultiQuery(const QString& stagesJson) {
    if (!EnsureResult(nullptr)) return -1;
    m_groupRows.reset();
    ClearGroupRowProvider();
    m_sqlGroupFallback = 0;
    m_sqlGroupsReleased = false;
    ApplyFilter();   /* 分类筛选跟随每次查询（引擎查询会重置结果集） */
    ResetProgress();
    const QByteArray kw = stagesJson.toUtf8();
    if (kw.isEmpty()) return -1;
    const QByteArray sc = m_scopeFilter.toUtf8();
    const int fp = ::xjs_result_Query(m_result, kw.constData(), XJS_KEYWORD_MULTI,
                                      sc.isEmpty() ? nullptr : sc.constData(), FALSE);
    if (fp >= 0) { ClearSnippets(fp); m_partialFp.store(fp, std::memory_order_relaxed); m_lastFp.store(fp, std::memory_order_relaxed); }
    return fp;
}

void Engine::SetSortField(const QString& field, bool asc) {
    if (!m_result) return;
    /* 排序前的在跑搜索先取消（引擎并发约定：进行中调用会阻塞到搜索结束） */
    const QByteArray f = field.toUtf8();
    ::xjs_result_SetSortField(m_result, f.constData(), asc ? TRUE : FALSE);
}

QString Engine::SortField() const {
    if (!m_result) return QString();
    const char* f = ::xjs_result_GetSortField(m_result);
    return f ? QString::fromUtf8(f) : QString();
}

bool Engine::SortAsc() const {
    if (!m_result) return false;
    return ::xjs_result_GetSortway(m_result) != FALSE;
}

/* Lua 统计列清单非空 = 本轮脚本用 output.GetKeyIndex/GetTextKeyIndex 建过列。
   清单是 JSON 数组；只认方括号/空白之外的字符，"[]" 与本轮没建列等价（参照同款判据）。 */
bool Engine::HasLuaStats() const {
    if (!m_result) return false;
    const char* json = ::xjs_result_GetLuaKeyArray(m_result);
    for (const char* p = json; p && *p; ++p) {
        if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '[' && *p != ']') return true;
    }
    return false;
}

QString Engine::LuaStats(int fileId) const {
    if (!m_result || fileId < 0) return QString();
    const char* s = ::xjs_result_GetLuaStats(m_result, fileId);
    if (m_luaSizeCols.isEmpty()) return s ? QString::fromUtf8(s) : QString();

    /* 求和列的值是字节数，引擎组合串按原始数字给（几 GB 就是十位数）。
       列清单与类型问 GetLuaKeyArray，数值/文本按类型取，没写过的列不补 0。
       解析失败时回退引擎原串，绝不吞成空。 */
    const char* keysJson = ::xjs_result_GetLuaKeyArray(m_result);
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(keysJson ? keysJson : ""));
    const QJsonArray arr = doc.array();
    if (arr.isEmpty()) return s ? QString::fromUtf8(s) : QString();

    QStringList pieces;
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        const QString key = o.value(QStringLiteral("主键")).toString();
        if (key.isEmpty()) continue;
        const QByteArray keyUtf8 = key.toUtf8();
        if (!::xjs_result_IsLuaValueWritten(m_result, keyUtf8.constData(), fileId)) continue;
        const QString type = o.value(QStringLiteral("类型")).toString();
        QString val;
        if (m_luaSizeCols.contains(key)) {
            val = FormatSize(static_cast<qlonglong>(
                ::xjs_result_GetLuaNumber(m_result, keyUtf8.constData(), fileId)));
        } else if (type.isEmpty() || type == QStringLiteral("数值")) {
            val = QString::number(::xjs_result_GetLuaNumber(m_result, keyUtf8.constData(), fileId));
        } else {
            const char* t = ::xjs_result_GetLuaText(m_result, keyUtf8.constData(), fileId);
            val = t ? QString::fromUtf8(t) : QString();
        }
        pieces.append(key + QLatin1Char(':') + val);
    }
    return pieces.isEmpty() ? (s ? QString::fromUtf8(s) : QString()) : pieces.join(QLatin1Char(' '));
}

void Engine::CancelSearch(int fingerprint) {
    if (!m_result || fingerprint < 0) return;
    ::xjs_result_CancelSearch(m_result, fingerprint, FALSE);
}

bool Engine::SetSearchSettings(const QString& jsonUtf8) {
    if (!m_result || jsonUtf8.isEmpty()) return false;
    const QByteArray b = jsonUtf8.toUtf8();
    return ::xjs_result_SetSearchSettings(m_result, b.constData()) != FALSE;
}

void Engine::SetScopeFilter(const QString& jsonUtf8) { m_scopeFilter = jsonUtf8; }

void Engine::SetScopeFilter(const AppWindowConfig& cfg) {
    QJsonObject root;
    if (cfg.scopeDefined && cfg.scopeOn && !cfg.scope.isEmpty())
        root.insert(QStringLiteral("搜索范围"), cfg.scope);
    SetScopeFilter(root.isEmpty()
                       ? QString()
                       : QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
}

bool Engine::ApplyMatchConfig(const SearchMatchConfig& m) {
    QJsonObject o;
    o.insert(QStringLiteral("支持首拼"), m.initialPinyin);
    o.insert(QStringLiteral("支持全拼"), m.fullPinyin);
    o.insert(QStringLiteral("拼音完整匹配"), m.pinyinExact);
    o.insert(QStringLiteral("支持星号"), m.star);
    o.insert(QStringLiteral("支持问号"), m.question);
    o.insert(QStringLiteral("匹配全角"), m.fullWidth);
    o.insert(QStringLiteral("区分大小写"), m.caseSensitive);
    o.insert(QStringLiteral("搜索词为空时显示所有文件"), m.emptyShowsAll);
    o.insert(QStringLiteral("简繁互搜"), m.simpTrad);
    o.insert(QStringLiteral("英文混合缩写"), m.englishAbbr);
    o.insert(QStringLiteral("同音别字容错"), m.homophone);
    return SetSearchSettings(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
}

bool Engine::ApplyFilterJson(const QString& jsonUtf8) {
    if (!m_e || jsonUtf8.isEmpty()) return false;
    const QByteArray b = jsonUtf8.toUtf8();
    return ::xjs_filter_SetFilterJSON(m_e, b.constData(), FALSE, FALSE) != FALSE;
}

bool Engine::ApplyAliasJson(const QString& jsonUtf8) {
    if (!m_e || jsonUtf8.isEmpty()) return false;
    const QByteArray b = jsonUtf8.toUtf8();
    return ::xjs_alias_SetAliasJSON(m_e, b.constData(), TRUE, TRUE) != FALSE;
}

bool Engine::ApplySavedAliasOnce() {
    if (!m_e || !m_ownsEngine || m_aliasApplied) return false;
    m_aliasApplied = true;
    const QString path = ConfigFilePath(QStringLiteral("Alias.json"));
    if (path.isEmpty()) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning().noquote() << "Alias.json 打开失败:" << path;
        return false;
    }
    const QByteArray bytes = f.readAll();
    if (bytes.isEmpty()) return false;
    const bool ok = ApplyAliasJson(QString::fromUtf8(bytes));
    if (!ok)
        qWarning().noquote() << "Alias.json 下发失败:" << LastErrorText();
    return ok;
}

/* ==================== 引擎写队列（参照现有版 XjsDbWrite*） ====================
   内容搜索/扫描期间引擎持读锁，UI 线程直调写接口会阻塞到整轮搜索结束（几秒到几十秒，窗口假死）。
   队列口径同现有版：空闲且无积压 → 当场写（打开记分/别名即时生效）；引擎忙或已有积压 →
   按目标归并排队，500ms 一拍重试；同进程所有窗共用一条队列，发起窗关掉也不丢已提交的写。
   评分累加封顶 ±32767、别名同目标后写覆盖、词典同表后写覆盖；上限 1024 条（超出直接拒收，
   宁丢新写也不无限涨内存）。落库后广播各窗清行缓存（评分/别名列灰显问题即由此消失）。 */
namespace {
constexpr int kWriteOpMax = 1024;
constexpr int kWriteRetryMax = 20;   /* 连续 20 拍（约 10 秒）仍忙 = 放弃，不无限占内存 */

struct WriteOp {
    int kind = 0;      /* 0=评分 1=别名 2=筛选词典 JSON 3=别名词典 JSON */
    int fileId = -1;
    int delta = 0;
    int tries = 0;
    QString text;
};

QVector<WriteOp>& WriteOps() {
    static QVector<WriteOp> q;
    return q;
}
bool& WritePumpPending() {
    static bool b = false;
    return b;
}
bool& WritePumping() {
    static bool b = false;
    return b;
}

void BroadcastWritesLanded() {
    HostWindowRegistry::Instance().BroadcastWritesLanded();
}

/* 一次下发：true=落库；false 且 busy=true=引擎正忙（35），留队下一拍；
   false 且 busy=false=硬失败（字段未开/ID 失效/参数错），丢弃。 */
bool EmitWriteOp(::xjs_engine* e, const WriteOp& op, bool* busy) {
    if (busy) *busy = false;
    switch (op.kind) {
    case 0: {
        const short ret = ::xjs_db_AllRating(e, op.fileId, short(qBound(-32767, op.delta, 32767)));
        if (ret != 0) return true;
        break;
    }
    case 1: {
        const QByteArray a = op.text.toUtf8();
        if (::xjs_db_SetAlias(e, op.fileId, a.isEmpty() ? nullptr : a.constData()) != FALSE) return true;
        break;
    }
    case 2: {
        const QByteArray j = op.text.toUtf8();
        if (::xjs_filter_SetFilterJSON(e, j.constData(), FALSE, FALSE) != FALSE) return true;
        break;
    }
    case 3: {
        const QByteArray j = op.text.toUtf8();
        if (::xjs_alias_SetAliasJSON(e, j.constData(), TRUE, TRUE) != FALSE) return true;
        break;
    }
    default:
        return false;
    }
    if (busy) *busy = (::xjs_GetLastError(e) == XJS_ERROR_DB_BUSY);
    return false;
}

void ScheduleWritePump() {
    if (WritePumpPending() || !QCoreApplication::instance()) return;
    WritePumpPending() = true;
    QTimer::singleShot(500, QCoreApplication::instance(), [] {
        Engine::PumpWriteQueue();
    });
}

/* 把一条写按目标归并进队列；返回 false = 队列已满且没有可归并的目标 */
bool PushWriteOp(const WriteOp& op) {
    QVector<WriteOp>& q = WriteOps();
    for (int i = q.size() - 1; i >= 0; --i) {
        WriteOp& back = q[i];
        if (back.kind != op.kind) continue;
        if (op.kind == 0) {
            if (back.fileId != op.fileId) continue;
            back.delta = qBound(-32767, back.delta + op.delta, 32767);
            return true;
        }
        if (op.kind == 1) {
            if (back.fileId != op.fileId) continue;
            back.text = op.text;
            back.tries = 0;
            return true;
        }
        if (op.kind == 2 || op.kind == 3) {
            back.text = op.text;   /* 词典整表：最后一份即事实源 */
            back.tries = 0;
            return true;
        }
    }
    if (q.size() >= kWriteOpMax) return false;
    q.append(op);
    return true;
}

Engine::WriteResult SubmitWrite(WriteOp op) {
    if (!App::Get().engine.Handle()) return Engine::WriteResult::Failed;
    /* 有条目就只排队不插队：同目标旧写必须先落，否则后写的别名会被旧值覆盖 */
    if (WriteOps().isEmpty()) {
        bool busy = false;
        if (EmitWriteOp(App::Get().engine.Handle(), op, &busy)) {
            BroadcastWritesLanded();
            return Engine::WriteResult::Done;
        }
        if (!busy) return Engine::WriteResult::Failed;
        op.tries = 1;
    }
    if (!PushWriteOp(op)) return Engine::WriteResult::Failed;
    ScheduleWritePump();
    return Engine::WriteResult::Queued;
}
} // namespace

void Engine::PumpWriteQueue() {
    WritePumpPending() = false;
    if (WritePumping()) return;
    QVector<WriteOp>& q = WriteOps();
    if (q.isEmpty()) return;
    WritePumping() = true;
    ::xjs_engine* e = App::Get().engine.Handle();
    bool landed = false;
    if (e) {
        QVector<WriteOp> left;
        left.reserve(q.size());
        for (WriteOp& op : q) {
            bool busy = false;
            if (EmitWriteOp(e, op, &busy)) {
                landed = true;
                continue;
            }
            if (busy && op.tries + 1 < kWriteRetryMax) {
                ++op.tries;
                left.append(op);
            }
            /* 硬失败或超次数：丢弃（与现有版“失败即丢、不无限占内存”同口径） */
        }
        q = left;
    }
    WritePumping() = false;
    if (landed) BroadcastWritesLanded();
    if (!q.isEmpty()) ScheduleWritePump();
}

bool Engine::HasPendingWrites() { return !WriteOps().isEmpty(); }

bool Engine::FlushWriteQueue() {
    WritePumpPending() = false;
    QVector<WriteOp>& q = WriteOps();
    if (q.isEmpty()) return true;
    ::xjs_engine* e = App::Get().engine.Handle();
    /* 引擎不空闲（搜索/扫描/保存还持锁）时不去抢写锁：退出会挂住；
       与现有版 XjsDbWrDrainQuiet 同口径，这次放弃。 */
    if (!e || ::xjs_db_GetEngineState(e) != XJS_DB_STATE_IDLE) return false;
    QVector<WriteOp> left;
    left.reserve(q.size());
    bool landed = false;
    for (WriteOp& op : q) {
        bool busy = false;
        if (EmitWriteOp(e, op, &busy)) landed = true;
        else if (busy) left.append(op);
    }
    q = left;
    if (landed) BroadcastWritesLanded();
    return q.isEmpty();
}

Engine::WriteResult Engine::SubmitRating(int fileId, int delta) {
    if (fileId < 0 || delta == 0) return WriteResult::Failed;
    WriteOp op;
    op.kind = 0;
    op.fileId = fileId;
    op.delta = qBound(-32767, delta, 32767);
    return SubmitWrite(op);
}

Engine::WriteResult Engine::SubmitAlias(int fileId, const QString& alias) {
    /* 不在这里读 AliasFieldEnabled：那是读锁查询，引擎忙（保存/扫描持写锁）时会误判“字段未开”
       而丢掉本该排队的写；字段开关由入口把关（右键菜单按“别名”字段置灰），引擎内部仍会校验。 */
    if (fileId < 0) return WriteResult::Failed;
    WriteOp op;
    op.kind = 1;
    op.fileId = fileId;
    op.text = alias;
    return SubmitWrite(op);
}

Engine::WriteResult Engine::SubmitFilterJson(const QString& jsonUtf8) {
    if (jsonUtf8.isEmpty()) return WriteResult::Failed;
    WriteOp op;
    op.kind = 2;
    op.text = jsonUtf8;
    return SubmitWrite(op);
}

Engine::WriteResult Engine::SubmitAliasJson(const QString& jsonUtf8) {
    if (jsonUtf8.isEmpty()) return WriteResult::Failed;
    WriteOp op;
    op.kind = 3;
    op.text = jsonUtf8;
    return SubmitWrite(op);
}

bool Engine::SetFilter(const QString& name) {
    m_filter = (name.isEmpty() || name == QStringLiteral("全部")) ? QStringLiteral("全部") : name;
    if (!EnsureResult(nullptr)) return true;   /* 结果对象还没建：记住，首次查询前应用 */
    return ApplyFilter();
}

bool Engine::ApplyFilter() {
    return ApplyFilterName(m_filter);
}

bool Engine::ApplyFilterName(const QString& name) {
    if (!m_result) return false;
    QJsonArray arr;
    if (name.isEmpty() || name == QStringLiteral("全部")) {
        arr.append(QStringLiteral("全部"));
    } else {
        QString n = name;
        n.replace(QChar(0xFF0C), QChar(0x3001));   /* 全角逗号 → 顿号（QChar，不能走 Latin-1） */
        for (const QString& p : n.split(QChar(0x3001), Qt::SkipEmptyParts)) arr.append(p.trimmed());
    }
    const QByteArray b = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    return ::xjs_result_SetSelectedFilter(m_result, b.constData()) != FALSE;
}

bool Engine::SetReadLimitMB(int mb) {
    if (!m_e) return false;
    const QJsonObject o{{QStringLiteral("读取大小限制"), qMax(0, mb)}};
    return ::xjs_db_SetFileReadLimitJSON(m_e, QJsonDocument(o).toJson(QJsonDocument::Compact).constData()) != FALSE;
}

int Engine::AddRating(int fileId, int delta) {
    if (!m_e || fileId < 0) return 0;
    return int(::xjs_db_AllRating(m_e, fileId, short(qBound(-32767, delta, 32767))));
}

void Engine::ClearFieldCache() const {
    std::lock_guard<std::mutex> lk(m_fieldCacheMutex);
    m_fieldCache.clear();
}

bool Engine::AliasFieldEnabled() const {
    return FieldEnabled(QStringLiteral("别名"));
}

bool Engine::FieldEnabled(const QString& name) const {
    if (!m_e || name.isEmpty()) return false;
    const QByteArray key = name.toUtf8();
    auto read = [this, &key] {
        return ::xjs_db_IsFieldEnabled(m_e, key.constData()) != FALSE;
    };
    auto cachedOr = [this, &name](bool fallback) {
        std::lock_guard<std::mutex> lk(m_fieldCacheMutex);
        const auto it = m_fieldCache.constFind(name);
        return it != m_fieldCache.constEnd() ? it.value() : fallback;
    };
    auto remember = [this, &name](bool on) {
        std::lock_guard<std::mutex> lk(m_fieldCacheMutex);
        m_fieldCache.insert(name, on);
    };
    if (read()) { remember(true); return true; }
    /* false 可能是真没开，也可能是写锁瞬间 0 超时读锁没拿到而回的默认值。
       引擎不在 IDLE，或复核仍 false 但状态又离开了 IDLE，都不覆盖缓存。 */
    if (DatabaseState() != XJS_DB_STATE_IDLE) return cachedOr(false);
    if (read()) { remember(true); return true; }
    if (DatabaseState() != XJS_DB_STATE_IDLE) return cachedOr(false);
    remember(false);
    return false;
}

bool Engine::SizeFieldEnabled() const {
    return FieldEnabled(QStringLiteral("文件大小"));
}

/* 引擎可排序字段表：只认引擎给的权威清单（索引里没开的可选列不在表里），宿主不抄第二份字段名。
   返回非字符串项直接跳过；引擎遍历/加载中与结果对象没建时回空表 = 问不了。 */
QStringList Engine::SortFieldList() const {
    QStringList out;
    if (!m_result) return out;
    const char* json = ::xjs_result_GetAllSortFieldArray(m_result);
    if (!json) return out;
    const QJsonArray arr = QJsonDocument::fromJson(QByteArray(json)).array();
    out.reserve(arr.size());
    for (const QJsonValue& v : arr)
        if (v.isString() && !v.toString().isEmpty()) out << v.toString();
    return out;
}

QString Engine::AliasOf(int fileId) const {
    if (!m_e || fileId < 0) return QString();
    const char* a = ::xjs_db_GetAlias(m_e, fileId);
    return a ? QString::fromUtf8(a) : QString();
}

Engine::IndexMeta Engine::IndexMetaOf(int fileId) const {
    IndexMeta m;
    if (!m_e || fileId < 0 || !::xjs_db_IsFileIdValid(m_e, fileId)) return m;
    if (SizeFieldEnabled()) {
        const qlonglong v = ::xjs_db_GetFileSize(m_e, fileId);
        if (v >= 0) { m.sizeKnown = true; m.size = v; }
    }
    if (FieldEnabled(QStringLiteral("修改时间"))) {
        const qlonglong v = ::xjs_db_GetModifyTime(m_e, fileId);
        if (v > 0) { m.mtimeKnown = true; m.mtimeMs = v; }
    }
    if (FieldEnabled(QStringLiteral("创建时间"))) {
        const qlonglong v = ::xjs_db_GetCreateTime(m_e, fileId);
        if (v > 0) { m.ctimeKnown = true; m.ctimeMs = v; }
    }
    if (FieldEnabled(QStringLiteral("访问时间"))) {
        const qlonglong v = ::xjs_db_GetAccessTime(m_e, fileId);
        if (v > 0) { m.atimeKnown = true; m.atimeMs = v; }
    }
    if (FieldEnabled(QStringLiteral("文件属性"))) {
        const int a = ::xjs_db_GetFileAttributes(m_e, fileId);
        if (a >= 0) { m.attrsKnown = true; m.attrs = quint32(a); }
    }
    if (FieldEnabled(QStringLiteral("文件评分"))) m.rating = ::xjs_db_GetRating(m_e, fileId);
    if (AliasFieldEnabled()) {
        const char* a = ::xjs_db_GetAlias(m_e, fileId);
        if (a) m.alias = QString::fromUtf8(a);
    }
    return m;
}

bool Engine::SetAlias(int fileId, const QString& alias) {
    if (!m_e || fileId < 0 || !AliasFieldEnabled()) return false;
    const QByteArray b = alias.toUtf8();
    return ::xjs_db_SetAlias(m_e, fileId, b.isEmpty() ? nullptr : b.constData()) != FALSE;
}

QString Engine::FieldsJson() const {
    if (!m_e) return QString();
    return QString::fromUtf8(::xjs_db_GetEnabledFields(m_e));
}

QString Engine::ReadLimitJson() const {
    if (!m_e) return QString();
    return QString::fromUtf8(::xjs_db_GetFileReadLimitJSON(m_e));
}

bool Engine::ApplyReadLimitJson(const QString& jsonUtf8) {
    if (!m_e) return false;
    return ::xjs_db_SetFileReadLimitJSON(m_e, jsonUtf8.toUtf8().constData()) != FALSE;
}

bool Engine::QueryDone(int fingerprint) const {
    if (!m_result || fingerprint < 0) return true;
    return ::xjs_result_IsCompleted(m_result, fingerprint) != FALSE;
}

int Engine::ResultCount() const {
    return m_result ? ::xjs_result_GetCount(m_result) : 0;
}

bool Engine::ClearResult() {
    m_sqlGroupFallback = 0;
    m_sqlGroupsReleased = false;
    return m_result && ::xjs_result_Clear(m_result, FALSE) != FALSE;
}

bool Engine::SetSQLCompactGroupOutput(bool compact) {
    if (!EnsureResult(nullptr)) return false;
    return ::xjs_result_SetSQLCompactGroupOutput(m_result, compact ? TRUE : FALSE) != FALSE;
}

bool Engine::SetSQLCompactGroupNoProjection(bool noProjection) {
    if (!EnsureResult(nullptr)) return false;
    return ::xjs_result_SetSQLCompactGroupNoProjection(m_result, noProjection ? TRUE : FALSE) != FALSE;
}

bool Engine::ReleaseSQLFieldValues() {
    if (!m_result) return false;
    return ::xjs_result_ReleaseSQLFieldValues(m_result) != FALSE;
}

bool Engine::ReleaseSQLGroupKeys() {
    if (!m_result) return false;
    return ::xjs_result_ReleaseSQLGroupKeys(m_result) != FALSE;
}

bool Engine::ReleaseSQLGroupBatch(int start, int count) {
    if (!m_result || m_sqlGroupsReleased) return false;
    return ::xjs_result_ReleaseSQLGroupBatch(m_result, start, count) != FALSE;
}

bool Engine::ReleaseSQLGroups(int groups) {
    if (!m_result) return false;
    const bool ok = ::xjs_result_ReleaseSQLGroups(m_result) != FALSE;
    if (ok) {
        m_sqlGroupFallback = qMax(0, groups);
        m_sqlGroupsReleased = true;
    }
    return ok;
}

int Engine::CopyIds(int start, int* buf, int n) const {
    if (!m_result || !buf || n <= 0) return 0;
    return ::xjs_result_CopyFileIdsByRange(m_result, start, buf, n);
}

int Engine::IdAt(int row) const {
    int id = -1;
    return CopyIds(row, &id, 1) == 1 ? id : -1;
}

int Engine::IndexOfFileId(int fileId) const {
    if (!m_result || fileId < 0) return -1;
    return ::xjs_result_GetFileIdIndex(m_result, fileId);
}

bool Engine::SqlAggregate() const {
    return m_result && ::xjs_result_IsSQLAggregate(m_result) != FALSE;
}

int Engine::SqlGroupCount() const {
    if (!m_result || !SqlAggregate()) return 0;
    const int live = ::xjs_result_GetSQLGroupCount(m_result);
    return live > 0 ? live : m_sqlGroupFallback;
}

int Engine::SqlGroupMemberCount(int group) const {
    if (!m_result || !SqlAggregate() || m_sqlGroupsReleased) return 0;
    return ::xjs_result_GetSQLGroupMemberCount(m_result, group);
}

Engine::SqlGroupInfo Engine::SqlGroupAt(int index) const {
    SqlGroupInfo g;
    if (!m_result || !SqlAggregate() || m_sqlGroupsReleased ||
        ::xjs_result_GetSQLGroupCount(m_result) <= 0 || index < 0 || index >= SqlGroupCount())
        return g;
    /* 一次摘要调用取齐路径树需要的键/计数/合计/极值/成员数，避免每组跨 DLL 调 7 次
       （58 万组就是 400 万次导出调用）；keyText 是结果对象内部只读串，立即拷成 QString。 */
    xjs_sql_group_summary s{};
    if (::xjs_result_GetSQLGroupSummary(m_result, index, &s) == FALSE)
        return g;
    g.key = s.key;
    g.keyText = s.keyText ? QString::fromUtf8(s.keyText) : QString();
    g.count = s.count;
    g.sum = s.sum;
    g.min = s.min;
    g.max = s.max;
    g.members = s.memberCount;
    return g;
}

int Engine::SqlGroupMemberId(int group, int member) const {
    if (!m_result || !SqlAggregate() || m_sqlGroupsReleased) return -1;
    return ::xjs_result_GetSQLGroupMemberId(m_result, group, member);
}

const int* Engine::SqlGroupMemberIds(int group, int* count) const {
    if (count) *count = 0;
    if (!m_result || !SqlAggregate() || m_sqlGroupsReleased) return nullptr;
    return ::xjs_result_GetSQLGroupMemberIds(m_result, group, count);
}

int Engine::SqlGroupBatch(int start, int count, xjs_sql_group_batch_row* rows) const {
    if (!rows || count <= 0 || !m_result || !SqlAggregate() || m_sqlGroupsReleased)
        return 0;
    return ::xjs_result_GetSQLGroupBatch(m_result, start, count, rows);
}

int Engine::SqlGroupStatCount() const {
    return (m_result && SqlAggregate() && !m_sqlGroupsReleased)
               ? ::xjs_result_GetSQLGroupStatCount(m_result) : 0;
}

bool Engine::SqlGroupStatEnabled(int statId) const {
    return m_result && SqlAggregate() && !m_sqlGroupsReleased &&
           ::xjs_result_IsSQLGroupStatEnabled(m_result, statId) != FALSE;
}

qlonglong Engine::SqlGroupStat(int group, int statId) const {
    if (!m_result || !SqlAggregate() || m_sqlGroupsReleased) return 0;
    return ::xjs_result_GetSQLGroupStat(m_result, group, statId);
}

/* 图表口径：文件数 / 目录数 / 空间 / 空文件数。统计口可用就用固定语义统计
   （不要求 SQL 里写过 SUM），不可用才退回组行的 count/sum；空间统计口不可用时
   SUM(Size) 已由分组 SQL 算好，直接用。 */
void Engine::BuildAggChart(bool useGroupRows) {
    if (m_sqlGroupsReleased) return;   /* 路径树已释放分组数组：保留搜索完成时算好的图 */
    m_aggCharts.clear();
    if (!m_result || !SqlAggregate() || SqlGroupCount() <= 0) return;
    const int groups = SqlGroupCount();
    const bool fileStat = SqlGroupStatEnabled(1);   /* FILE_COUNT */
    const bool dirStat = SqlGroupStatEnabled(2);    /* DIR_COUNT */
    const bool sizeStat = SqlGroupStatEnabled(3);   /* TOTAL_SIZE */
    const bool emptyStat = SqlGroupStatEnabled(6);  /* EMPTY_FILE_COUNT */
    const int ids[4] = {0, 1, 2, 3};
    /* 四个指标共用一次分组遍历：旧写法每个指标都把 58 万组重新 SqlGroupAt 一遍，
       等于为每张图都构造一次组键 QString（4×582k 次），路径树首屏因此多花数秒。
       这里只取 count/sum 与需要的统计口，边扫边维护各指标的前 10 名，不铺四条长数组。 */
    struct MetricState {
        AggChartMetric cm;
        bool 有首值 = false;
        qlonglong 首值 = 0;
        bool 有差异 = false;
    };
    MetricState states[4];
    for (int mi = 0; mi < 4; ++mi) states[mi].cm.id = ids[mi];
    /* 分组批量读 count/sum：旧写法对 58 万组逐组调 GetSQLGroupCountValue/Sum，
       每次都要进一次 SQL 只读锁；改成 4096 组一批，锁次数从 116 万次降到 142 次。 */
    const int batchSize = 4096;
    QVector<xjs_sql_group_batch_row> batch(batchSize);
    for (int start = 0; start < groups; start += batchSize) {
        const int got = SqlGroupBatch(start, batchSize, batch.data());
        if (got <= 0) break;
        for (int j = 0; j < got; ++j) {
            const int gi = start + j;
            const xjs_sql_group_batch_row& row = batch.at(j);
            const qlonglong count = row.count;
            const qlonglong sum = row.sum;
            for (int mi = 0; mi < 4; ++mi) {
                /* 目录数 / 空文件数统计未开启时，这一维恒为 0；不要为 58 万组各跑一遍
                   空指标（路径树紧凑组统计就是这种状态）。 */
                if ((mi == 1 && !dirStat) || (mi == 3 && !emptyStat)) continue;
                MetricState& st = states[mi];
                qlonglong v = 0;
                if (mi == 0) v = fileStat ? SqlGroupStat(gi, 1) : count;
                else if (mi == 1) v = dirStat ? SqlGroupStat(gi, 2) : 0;
                else if (mi == 2) v = sizeStat ? SqlGroupStat(gi, 3) : sum;
                else v = emptyStat ? SqlGroupStat(gi, 6) : 0;
                v = v > 0 ? v : 0;
                if (!st.有首值) {
                    st.首值 = v;
                    st.有首值 = true;
                } else if (v != st.首值) {
                    st.有差异 = true;
                }
                st.cm.total += v;
                if (v <= 0) continue;
                /* 前 10 名（值降序；同值按组号稳定）。旧实现遍历完再扫一遍数组，这里边扫边插。 */
                AggChartItem it;
                it.group = gi;
                it.value = v;
                int pos = st.cm.top.size();
                while (pos > 0 && st.cm.top[pos - 1].value < it.value) --pos;
                if (pos < 10) {
                    st.cm.top.insert(pos, it);
                    if (st.cm.top.size() > 10) st.cm.top.removeLast();
                }
            }
        }
        if (got < batchSize) break;
    }
    for (int mi = 0; mi < 4; ++mi) {
        MetricState& st = states[mi];
        AggChartMetric& cm = st.cm;
        if (cm.total <= 0) continue;
        if (groups >= 8 && !st.有差异) continue;   /* 所有组一个数 = 假分布，不画 */
        cm.ok = true;
        /* 只给前 10 名取组名：图表不需要为其余组构造 RowInfo。
           57 万组全盘分组时，旧写法会对每组调用两次 GroupRowAt，等于把整张组行表又生成一遍。 */
        for (AggChartItem& it : cm.top) {
            if (useGroupRows && it.group >= 0 && it.group < GroupRowCount()) {
                const RowInfo gr = GroupRowAt(it.group);
                if (!gr.name.isEmpty()) { it.name = gr.name; continue; }
            }
            if (!useGroupRows && it.group >= 0) {
                /* 路径树建完后组行 provider 已被节点行 provider 取代，不能再走 GroupRowAt
                   （那会拿到叶名而不是完整路径）。图表只取前 10 组，按组键回查一次完整路径。 */
                const SqlGroupInfo g = SqlGroupAt(it.group);
                if (g.key >= 0 && g.key <= 2147483647LL) {
                    it.name = PathOf(int(g.key));
                    if (!it.name.isEmpty()) continue;
                }
            }
            const char* t = ::xjs_result_GetSQLGroupKeyText(m_result, it.group);
            it.name = t ? QString::fromUtf8(t) : QString();
        }
        m_aggCharts << cm;
    }
}

void Engine::SetGroupRows(std::shared_ptr<const QVector<RowInfo>> rows) {
    m_groupRows = std::move(rows);
    ClearGroupRowProvider();
}

void Engine::SetGroupRowProvider(GroupRowProvider provider, int count) {
    m_groupRows.reset();
    ClearGroupRowProvider();
    m_groupRowProvider = std::move(provider);
    m_groupRowCount = qMax(0, count);
}

void Engine::ClearGroupRowProvider() {
    m_groupRowProvider = nullptr;
    m_groupRowCount = 0;
}

int Engine::GroupRowCount() const {
    return m_groupRowProvider ? m_groupRowCount : GroupRows().size();
}

RowInfo Engine::GroupRowAt(int groupIndex) const {
    if (groupIndex < 0) return RowInfo();
    if (m_groupRowProvider && groupIndex < m_groupRowCount)
        return m_groupRowProvider(groupIndex);
    return GroupRows().value(groupIndex);
}

const QVector<RowInfo>& Engine::GroupRows() const {
    static const QVector<RowInfo> kEmpty;
    return m_groupRows ? *m_groupRows : kEmpty;
}

int Engine::SqlFieldCount() const {
    return m_result ? ::xjs_result_GetSQLFieldCount(m_result) : 0;
}

int Engine::SqlRowCount() const {
    return m_result ? ::xjs_result_GetSQLRowCount(m_result) : 0;
}

QString Engine::SqlFieldName(int field) const {
    if (!m_result) return QString();
    const char* n = ::xjs_result_GetSQLFieldName(m_result, field);
    return n ? QString::fromUtf8(n) : QString();
}

int Engine::SqlFieldType(int field) const {
    return m_result ? ::xjs_result_GetSQLFieldType(m_result, field) : 0;
}

QString Engine::SqlTextValue(int field, int row) const {
    if (!m_result) return QString();
    const char* v = ::xjs_result_GetSQLTextValue(m_result, field, row);
    return v ? QString::fromUtf8(v) : QString();
}

qlonglong Engine::SqlInt64Value(int field, int row) const {
    return m_result ? qlonglong(::xjs_result_GetSQLInt64Value(m_result, field, row)) : 0;
}

int Engine::SqlIntValue(int field, int row) const {
    return m_result ? ::xjs_result_GetSQLIntValue(m_result, field, row) : 0;
}

int Engine::ChildrenCount(int folderId) const {
    if (!m_e || folderId < 0) return -1;
    return ::xjs_db_GetChildrenCount(m_e, folderId, 0);
}

RowInfo Engine::Row(int fileId) const {
    RowInfo r;
    if (fileId < 0) {
        /* 聚合组行 / 目录树节点行：负数合成 ID；展开态按 ID 现查，不回写行表 */
        r = GroupRowAt(-fileId - 1);
        r.treeOpen = m_treeOpen.contains(fileId);
        return r;
    }
    if (!m_e || !::xjs_db_IsFileIdValid(m_e, fileId)) return r;
    r.fileId = fileId;
    r.valid = true;
    const auto tm = m_treeMembers.constFind(fileId);
    if (tm != m_treeMembers.cend()) {
        r.treeKind = 2;
        r.treeDepth = tm.value();   /* 目录树：成员行按父目录深度缩进 */
    }
    const char* p = ::xjs_db_GetName(m_e, fileId);
    r.name = p ? QString::fromUtf8(p) : QString();
    r.isDrive = (::xjs_db_GetParentDirectoryId(m_e, fileId) == -1);
    r.isDir = ::xjs_db_IsDir(m_e, fileId) != FALSE;
    const char* a = ::xjs_db_GetAlias(m_e, fileId);
    if (a && a[0]) {
        r.alias = QString::fromUtf8(a);
        r.hasAlias = true;
    }
    r.rating = ::xjs_db_GetRating(m_e, fileId);
    if (!r.isDrive) {
        const char* f = ::xjs_db_GetParentDirectory(m_e, fileId);
        r.folder = f ? QString::fromUtf8(f) : QString();
        r.size = ::xjs_db_GetFileSize(m_e, fileId);
        r.mtime = ::xjs_db_GetModifyTime(m_e, fileId);
        /* 子项数量是 O(子树行数) 的整棵子树遍历（见 xunjieso.h），只属预览面板信息；
           列表行每帧取它会把“按大小排序后顶部的目录”扫成持续高 CPU。这里不预取，
           保持 -1；预览需要时由 PreviewPanel 对单个文件现查。 */
    } else {
        const QString root = XjsPathDirPrefix(r.name);
        QStorageInfo si(root);
        if (si.isValid()) {
            r.driveTotal = si.bytesTotal();
            r.driveFree = si.bytesAvailable();
            r.driveUsed = r.driveTotal - r.driveFree;
            r.drivePercent = r.driveTotal > 0 ? int(double(r.driveUsed) * 100 / double(r.driveTotal)) : 0;
            r.driveFs = si.fileSystemType();
            r.driveLabel = si.name();
            if (r.driveLabel.isEmpty() && !si.displayName().isEmpty()) r.driveLabel = si.displayName();
        }
#ifdef Q_OS_WIN
        {
            /* QStorageInfo 已给卷标/文件系统；序列号没有跨平台接口，只在这里补。 */
            DWORD serial = 0;
            if (::GetVolumeInformationW(reinterpret_cast<LPCWSTR>(root.utf16()), nullptr, 0,
                                        &serial, nullptr, nullptr, nullptr, 0))
                r.driveSerial = serial;
        }
#endif
        if (r.driveLabel.isEmpty()) r.driveLabel = Tr(QStringLiteral("预览.本地磁盘"));
        r.folder = r.driveLabel + QStringLiteral(" (") + FormatSize(r.driveTotal) + QLatin1Char(')');
    }
    const char* pp = ::xjs_db_GetPath(m_e, fileId);
    r.path = pp ? QString::fromUtf8(pp) : QString();
    /* 片段表由 TBB 回调逐步填入；行本身可被宿主缓存，所以每次取行都统一回填一次。 */
    FillSnippet(r);
    /* 动态统计列只在当前结果可见时补取；引擎返回线程内共享文本缓冲，当场转成 QString */
    if (m_luaStatsActive) r.luaStats = LuaStats(fileId);
    return r;
}

QString Engine::PathOf(int fileId) const {
    if (fileId < 0) return GroupRowAt(-fileId - 1).path;
    if (!m_e || !::xjs_db_IsFileIdValid(m_e, fileId)) return QString();
    const char* p = ::xjs_db_GetPath(m_e, fileId);
    return p ? QString::fromUtf8(p) : QString();
}

QString Engine::NameOf(int fileId) const {
    if (fileId < 0) return GroupRowAt(-fileId - 1).name;
    if (!m_e || !::xjs_db_IsFileIdValid(m_e, fileId)) return QString();
    const char* p = ::xjs_db_GetName(m_e, fileId);
    return p ? QString::fromUtf8(p) : QString();
}

bool Engine::IsDriveId(int fileId) const {
    if (fileId < 0 || !m_e || !::xjs_db_IsFileIdValid(m_e, fileId)) return false;
    return ::xjs_db_GetParentDirectoryId(m_e, fileId) == -1;
}

int Engine::ParentId(int fileId) const {
    if (fileId < 0 || !m_e) return -1;
    return ::xjs_db_GetParentDirectoryId(m_e, fileId);
}

int Engine::ParentIds(const int* fileIds, int count, int* parentIds) const {
    if (!fileIds || !parentIds || count <= 0 || !m_e) return 0;
    return ::xjs_db_GetParentDirectoryIds(m_e, fileIds, count, parentIds);
}

bool Engine::IsDirId(int fileId) const {
    if (fileId < 0) return GroupRowAt(-fileId - 1).isDir;
    if (!m_e || !::xjs_db_IsFileIdValid(m_e, fileId)) return false;
    return ::xjs_db_IsDir(m_e, fileId) != FALSE;
}

void Engine::FillSnippet(RowInfo& r) const {
    r.snippetSegs.clear();
    r.snippetLine = 0;
    std::lock_guard<std::mutex> lk(m_snippetMu);
    auto it = m_snippets.constFind(r.fileId);
    if (it != m_snippets.constEnd()) {
        r.snippetSegs = it->segs;
        r.snippetLine = it->line;
    }
}

int Engine::FileIdByPath(const QString& path) const {
    if (!m_e || path.isEmpty()) return -1;
    const QByteArray p = path.toUtf8();
    return ::xjs_db_GetFileIdByPathIgnoreCase(m_e, p.constData());
}

int Engine::RowOfFileId(int fileId) const {
    if (!m_result || fileId < 0) return -1;
    return ::xjs_result_GetFileIdIndex(m_result, fileId);
}

QImage Engine::Icon(int itemIndex, int fileId, int px, const char* tag, bool* pending) const {
    if (pending) *pending = false;
    if (!m_result || fileId < 0) return QImage();
    int len = 0;
    /* itemIndex≥0 = 异步模式（现有版 XjsGetRowIcon 同款）：未就绪先回临时默认图标，
       真图标就绪后 DRAW_ICON→notify 广播重绘；排队期照画但宿主不缓存 */
    const void* data = ::xjs_result_GetFileIco(m_result, fileId, itemIndex, px, &len, tag);
    if (!data || len <= 0) return QImage();
    const bool pend = ::xjs_result_IsIconPending(m_result, m_lastFp.load(std::memory_order_relaxed),
                                                 fileId) != FALSE;
    if (pending) *pending = pend;
    return QImage::fromData(static_cast<const uchar*>(data), len, "PNG");
}

void Engine::DrawIconCallback(void* userData, ::xjs_engine*, ::xjs_result*, int, int, int,
                              const void*, int, const char*) {
    if (!userData) return;
    Engine* eng = static_cast<Engine*>(userData);
    std::function<void()> notify;
    {
        std::lock_guard<std::mutex> lk(eng->m_cbMu);
        notify = eng->m_iconNotify;
    }
    if (notify) notify();   /* 现有版 Xjs_DrawIcon：只广播重绘，位图下一帧现取 */
}

int Engine::IconAskCallback(void* userData, ::xjs_engine*, ::xjs_result*, int searchFingerprint,
                            int fileId, int itemIndex, int iconSize, const char* callbackInfo) {
    if (!userData) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    Engine::IconAskFn ask;
    {
        std::lock_guard<std::mutex> lk(eng->m_cbMu);
        ask = eng->m_iconAsk;
    }
    if (!ask) return 1;   // 未挂闸门 = 放行（引擎按轮次去重兜底）
    return ask(searchFingerprint, fileId, itemIndex, iconSize, callbackInfo);
}

int Engine::CompleteCallback(void* userData, ::xjs_engine*, ::xjs_result*, int searchFingerprint,
                             const char*, int /*discarded*/) {
    if (!userData) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    std::function<void(int)> notify;
    {
        std::lock_guard<std::mutex> lk(eng->m_cbMu);
        notify = eng->m_completeNotify;
    }
    if (notify) notify(searchFingerprint);
    return 0;
}

/* 结果集同步变化（XJS_RESULT_EVENT_CHANGE，文件同步线程/引擎写锁内）：只唤醒宿主，
   不在这里读结果、不碰 UI —— 宿主按 200ms 合并刷新（现有版 Xjs_SyncFileChanged 同口径） */
int Engine::ChangeCallback(void* userData, ::xjs_engine*, ::xjs_result*, int /*resetCount*/) {
    if (!userData) return 0;
    Engine* eng = static_cast<Engine*>(userData);
    std::function<void()> notify;
    {
        std::lock_guard<std::mutex> lk(eng->m_cbMu);
        notify = eng->m_changeNotify;
    }
    if (notify) notify();
    return 0;
}

QString Engine::FormatSize(qlonglong bytes) const {
    const char* t = ::xjs_util_FormatFileSize(bytes);
    return t ? QString::fromUtf8(t) : QString();
}

Engine::MatchSeg Engine::MatchKeywords(int fileId) const {
    MatchSeg out;
    if (!m_result || fileId < 0) return out;
    const char* json = ::xjs_result_GetMatchKeywordsEx(m_result, fileId);
    if (!json || strlen(json) < 3) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray(json));
    if (!doc.isObject()) return out;
    const QJsonObject obj = doc.object();
    auto get = [&obj](const char* key) {
        QStringList list;
        const QJsonValue v = obj.value(QString::fromUtf8(key));
        if (v.isArray()) {
            for (const QJsonValue e : v.toArray())
                if (e.isString() && !e.toString().isEmpty()) list << e.toString();
        }
        return list;
    };
    out.name = get("文件名");
    out.folder = get("文件夹");
    out.alias = get("别名");
    return out;
}

App& App::Get() {
    static App s;
    return s;
}

bool App::Load(QString* err) {
    /* --- 现有版用户配置（皮肤/语言/主窗档案/列规格；只读既有运行目录）--- */
    LoadUserConfig(this);
    /* 自定义搜索模式（Qt 自己的 data/qt_settings.json；进程共享，先于任何窗口/菜单） */
    LoadCustomModes(this);
    LoadTagHistory(this);
    LoadTagDimUser(this);
    LoadPluginTagHistory(this);
    LoadPluginTagUser(this);
    LoadGuideDismissed(this);
    LoadPluginSidebarPrefs(this);
    LoadPluginMarketPrefs(this);

    /* 皮肤：主窗档案是唯一事实源（参照 XjsSearchWindow::SyncSkin 用窗字段覆盖全局镜像）。
       qt_settings 的 "skin" 只是设置窗写出的历史镜像，不再反向覆盖档案，避免
       “设置页显示 nvidia、实际渲染 notion”这类双源分叉。 */

    /* --- 皮肤：取配置里的皮肤名（缺省 nvidia）--- */
    const QString skinPath = FindSkinFile(winCfg.skinName);
    if (skinPath.isEmpty()) {
        if (err) *err = QStringLiteral("找不到 skin-nvidia.css（可执行同级 skin/；开发构建还会回退仓库 资源/种子/skin）");
        return false;
    }
    if (!LoadSkin(skinPath, &skin, err)) return false;
    skinName = winCfg.skinName;   /* 启动镜像 = 主窗档案；后续由各窗激活时 SyncSkin 覆盖 */

    /* --- 语言包：主窗档案的 "语言" 是唯一事实源；"auto"/空按系统 UI 语言，
       找不到对应包时回落简体（参照 XjsI18nSystemLang + XjsLangCodeUtf8）--- */
    QString langCode = EffectiveLanguageCode(winCfg.language);
    QString langPath = FindLanguageFile(langCode);
    if (langPath.isEmpty() && langCode != QLatin1String("zh")) {
        langCode = QStringLiteral("zh");
        langPath = FindLanguageFile(langCode);
    }
    if (langPath.isEmpty()) {
        if (err) *err = QStringLiteral("找不到 %1.json（可执行同级 languages/；开发构建还会回退仓库 资源/种子/languages）").arg(langCode);
        return false;
    }
    if (!LoadLanguage(langPath, err)) return false;

    /* --- 字体：资源/fonts/*.ttf 优先（随包字体，决策 D1 的落点）--- */
    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList fontDirs = {
        XjsPathJoin(appDir, QStringLiteral("fonts")),
        XjsPathJoin(QFileInfo(skinPath).absolutePath(), QStringLiteral("../fonts")),
        QStringLiteral("资源/fonts")
    };
    for (const QString& d : fontDirs) {
        QDir dir(d);
        if (!dir.exists()) continue;
        for (const QFileInfo& fi : dir.entryInfoList({QStringLiteral("*.ttf"), QStringLiteral("*.otf")}, QDir::Files)) {
            const int id = QFontDatabase::addApplicationFont(fi.absoluteFilePath());
            if (id < 0) {
                qWarning().noquote() << "字体注册失败:" << fi.absoluteFilePath();
                continue;
            }
            const QStringList fams = QFontDatabase::applicationFontFamilies(id);
            if (!fams.isEmpty()) candidates << fams.first();
        }
    }

    /* 没有随包字体时用系统字体族链（D1 定案前只保证能跑；差异台账已记账） */
    if (candidates.isEmpty()) {
        candidates << QStringLiteral("Microsoft YaHei UI")
                   << QStringLiteral("PingFang SC")
                   << QStringLiteral("Noto Sans CJK SC")
                   << QStringLiteral("Source Han Sans SC")
                   << QStringLiteral("Segoe UI");
        qInfo().noquote() << "未发现随包字体，回退系统字体链（D1 未定）";
    }
    fontFamily = candidates.first();

    /* --- 引擎（含数据库副本加载）--- */
    if (!engine.Open(err)) return false;

    /* 每窗 match / 搜索范围由 XjsHostWindow 构造时按各自档案下发到本窗 Engine：
       这里不再从进程默认 winCfg 或顶层 qt_settings 预设范围，避免顶层残留覆盖主窗档案。 */

    qInfo().noquote() << "皮肤:" << skinPath;
    qInfo().noquote() << "语言:" << langPath;
    qInfo().noquote() << "字体族:" << fontFamily;
    qInfo().noquote() << "引擎版本:" << engine.Version();
    return true;
}

QFont App::UiFont(qreal px, int weight) const {
    QFont f(fontFamily);
    /* 参照 DWrite 文本格式的族名是 Segoe UI：西文/数字走 Segoe UI，汉字按系统字体回退到
       Microsoft YaHei UI。Qt 若把 YaHei 放第一，GB/百分比/路径等西文会变宽变粗，和参照的
       字宽/字重不一致；这里仅在未装随包字体（fontFamily=YaHei）时把 Segoe 提到首位。
       只在 Windows 生效：Linux/macOS 没有 Segoe UI，交给各自系统字体链。 */
#if defined(Q_OS_WIN)
    if (fontFamily == QStringLiteral("Microsoft YaHei UI")) {
        f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Microsoft YaHei UI")});
    }
#endif
    /* 点值 = px × 0.75：QImage 的逻辑 DPI 是 96，等价"精确到 0.5px 的像素字号"
       （QFont::setPixelSize 只收整数，12.5px 档会被取整，行文字宽就对不上现有版） */
    f.setPointSizeF(px * 0.75);
    f.setWeight(static_cast<QFont::Weight>(weight));
    /* 100% 屏上关 hinting 会让 12~13px 汉字边缘发虚、圆角处像台阶；只开纵向
       hinting（横竖笔画对齐像素、字宽不变）比全 hinting 更接近现有版的灰度 AA。 */
    f.setHintingPreference(QFont::PreferVerticalHinting);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

} // namespace xjs
