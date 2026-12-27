#pragma once
/*
 * xjs_app.h — 进程级状态（一进程一份）
 *
 * 【分界】每窗状态进 XjsSearchWindow（界面/xjs_search_window.h）；
 *        这里只放引擎、皮肤、字体这类进程共享的东西。
 */
#include <QImage>
#include <QFont>
#include <QJsonArray>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QSet>
#include <QHash>
#include <QVector>
#include <functional>
#include <memory>
#include <mutex>
#include <atomic>

#include "xjs_columns.h"
#include "xjs_config_store.h"
#include "xjs_row.h"
#include "xjs_skin.h"

struct xjs_engine;
struct xjs_result;
struct xjs_sql_group_batch_row;

namespace xjs {

struct SearchMatchConfig;
struct AppWindowConfig;

/* 软件版本唯一来源：关于页/复制版本信息/检查更新共用。
   版本号 = 编译时刻（年.月.日.小时，cmake/BuildVersion.cmake 构建期生成），启动时写入
   applicationVersion；Windows 的 VERSIONINFO 也由同一时刻生成。引擎版本单独保留，
   只作搜索核心版本显示。 */
QString AppVersionText();
/* 编译时间（读自身 PE 头 TimeDateStamp，非 PE 回落文件时间）；关于页与崩溃报告共用。 */
QString AppBuildTimeText();
/* 运行环境：系统/位数/权限/显示模式；关于页与崩溃报告共用。 */
QString AppEnvText();

/* 引擎适配：全程序唯一允许出现 xjs_* 引擎 API 的地方（界面对它一无所知）。 */
class Engine {
public:
    ~Engine() { Close(); }
    /* 建引擎 + 挂默认开关 + 加载数据库（库直接放软件根目录） */
    bool Open(QString* err);
    /* 共享数据库的轻量引擎对象：复用已加载的 xjs_engine，只建自己的结果对象，
       不再复制/加载数据库（所有后续窗口共用一份库，结果集各自独立）。不接管默认引擎、不销毁共享句柄。 */
    bool OpenShared(::xjs_engine* shared, QString* err);
    void Close();
    /* 正常退出/系统注销前落盘：停同步（或暂停）→ xjs_db_Save → 原子替换由引擎完成。
       共享引擎返回 true 不代存；扫描中放弃本次保存，避免把半成品索引写成正式库。 */
    bool SaveOnExit(QString* err = nullptr, bool stopSync = true, bool force = false);
    /* 手动快照：仅插件 app.save_database / MCP save_database 显式调用。
       宿主自动流程不得调用；数据库只允许在关机/重启/用户主动退出时保存。 */
    bool SaveSnapshot(QString* err = nullptr);
    bool ExitSaved() const { return m_exitSaved; }
    bool Ready() const { return m_e != nullptr; }
    QString Version() const;
    /* 当前索引库的绝对路径 (宿主数据根下 xjs_db.dat; 插件诊断与 app.save_database 用) */
    QString DatabasePath() const;

    /* 插件宿主桥接：原版插件 DLL 的 Init 需要 xjs_SetDefaultEngine 的引擎句柄；
       QueryApi 的 window.result 直接回结果对象裸指针。两处只在插件宿主里取用。 */
    ::xjs_engine* Handle() const { return m_e; }
    ::xjs_result* ResultHandle() const { return m_result; }

    /* 数据库：加载状态与文件数（加载中 count 暂时为 0） */
    bool Loading() const;
    bool DatabaseIdle() const;    /* 数据库当前是否空闲（非加载/扫描/同步/搜索/保存） */
    int  DatabaseState() const;   /* xjs_db_state 原值：需要区分 LOADING/SCANNING 时用 */
    int  FileCount() const;

    /* 重建索引（设置-索引页）：盘表问引擎（固定盘/U盘），确认后清空结果对象、清库、
       重放字段并异步 ScanPath。drives 为空 = 全部磁盘（引擎按 NULL 处理）。 */
    struct IndexDrive { QString path; int type = 0; };   /* type: 2=U盘 / 3=固定盘 */
    QVector<IndexDrive> IndexableDrives() const;
    bool Scanning() const;
    /* 遍历进度快照（ENUM_PROGRESS 回调，约 50ms 一拍；扫描结束后保留末次值）。
       total == 0 = 目录递归不知道总数（标准权限回退路径），只报已遍历项数。 */
    int  ScanDone() const { return m_scanDone.load(std::memory_order_relaxed); }
    int  ScanTotal() const { return m_scanTotal.load(std::memory_order_relaxed); }
    QChar ScanDrive() const { return QChar(m_scanDrive.load(std::memory_order_relaxed)); }
    bool RebuildIndex(const bool fields[7], const QStringList& drives, QString* err);

    /* 盘变化监视（U 盘/移动硬盘/固定盘插拔）：引擎只发 18/17 事件，不自动扫描。
       宿主在 Open 时按配置开监视；事件到达后由 XjsHostWindow 按策略决定删索引/扫单盘。 */
    bool SetDriveWatch(bool on);                 /* 同步未启动时只记开关，Start 后拉起监视 */
    bool DriveWatchEnabled() const;
    /* 按盘自动同步（设置-索引页“文件同步”列表）：盘/监听路径来自引擎库内盘符表；
       关闭只停该盘监听并保留索引与 USN 断点，不删盘符记录。 */
    QStringList SyncDriveList() const;
    bool SyncDriveAuto(const QString& path) const;
    bool SetSyncDriveAuto(const QString& path, bool on);
    QString LastErrorText() const;   /* 最近一次引擎失败原因（UTF-8 → QString） */
    /* 逐盘同步状态（盘类型/监听方式/USN 是否回退/权限不足/索引管理员），供设置页解释与告警。 */
    QJsonArray SyncDriveStatusList() const;
    int  DriveKind(const QString& root) const;   /* 2=U盘 / 3=固定盘 / 0=未知（引擎盘表优先，Windows 兜底 GetDriveTypeW） */
    bool ScanSingleDrive(const QString& root, QString* err);  /* 增量扫单盘：只清该盘旧索引，其它盘保留 */
    bool ScanFolderRoot(const QString& dir, QString* err);    /* 增量扫指定文件夹根：只清该目录旧索引，保留其它盘并自动登记目录监听 */
    bool RebuildDriveIndex(const QString& root, QString* err); /* 逐盘重建：先删根下旧索引，再重扫该盘 */
    bool RemoveSyncDrive(const QString& root, int* removed, QString* err); /* 清该盘索引、停止监听并删盘记录 */
    int  RemoveDriveIndex(const QString& root);  /* 删该盘全部索引，返回实际删除的文件/目录 ID 数 */
    /* 排除目录：加入后立即删除该目录子树索引，后续同步/扫描不再入库；列表由引擎属性表持久化。 */
    QStringList ExcludedDirs() const;
    bool AddExcludedDir(const QString& path, QString* err);
    bool RemoveExcludedDir(const QString& path, QString* err);

    /* 性能与内存（设置-性能与内存页；Text=引擎 UTF-8 多行原文经 CRLF 归一到 \\n，Json=结构化节点树） */
    enum class PerfArea { LoadSave, Scan, Sync };
    enum class PerfFormat { Text, Json };  /* Text=复制/日志用文本; Json=设置页统计树解析用 */
    qlonglong MemorySize() const;          /* 索引内存占用（字节） */
    QString   MemorySizeText() const;      /* 内存明细（各表占用） */
    int  IconPendingCount() const;         /* 引擎图标任务队列 */
    int  SyncPendingCount() const;         /* 引擎文件同步队列 */
    int  PendingIconCount(int searchFingerprint) const;  /* 本窗当前搜索待渲染图标 */
    bool PerfSwitch(PerfArea area) const;
    bool SetPerfSwitch(PerfArea area, bool on);   /* 引擎忙时返回 false，开关不变 */
    QString PerfData(PerfArea area, PerfFormat fmt = PerfFormat::Text) const;
    void    ClearPerfText(PerfArea area);

    /* 搜索：一个结果对象反复复用（现有版每窗一个 result）；mode = 0..4 五档关键字类型 */
    bool EnsureResult(QString* err);
    int  StartQuery(const QString& keyword, int mode = 0);   /* 返回指纹；-1 = 被引擎拒绝 */
    /* 同 StartQuery，但本次查询临时用 filterName 作选中分类（空词+类型筛选快路径用）：
       不改 m_filter / 顶部筛选状态，下一次 StartQuery/StartMultiQuery 自动按 m_filter 还原 */
    int  StartQueryWithFilter(const QString& keyword, int mode, const QString& filterName);
    /* 搜索对象 = 文件内容：把通配/正则词改写成 FileContent SQL（现有版 XjsContentQuery） */
    int  StartContentQuery(const QString& keyword, int mode, bool caseSensitive);
    /* 慢查询进度（PARTIAL / PROGRESS 回调的原子快照；0 = 还没收到） */
    int  PartialScanned() const { return m_partialScanned.load(std::memory_order_relaxed); }
    int  PartialCandidate() const { return m_partialCand.load(std::memory_order_relaxed); }
    int  PartialTotal() const { return m_partialTotal.load(std::memory_order_relaxed); }
    bool PartialReadsContent() const { return m_partialReads.load(std::memory_order_relaxed); }

    /* 搜索失败（XJS_RESULT_EVENT_FAILED，正则/SQL/Lua 编译失败等；引擎在置完成标志后才触发
       回调，轮询侧可能抢先读到“已完成”，所以除存取外还要由宿主挂一个 UI 线程投递 ——
       现有版经 XjsPostToUi 投 WM_SEARCH_FAILED，Qt 对应 invokeMethod 排队）。
       SetFailNotify 由宿主窗口挂一次；FailCallback 存 {指纹,错误JSON} 后调用它，
       宿主槽用 TakeSearchError(指纹) 取走（不匹配 = 旧指纹残留，丢弃不动）。 */
    void SetFailNotify(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(m_cbMu);
        m_failNotify = std::move(fn);
    }
    bool TakeSearchError(int fingerprint, QString* jsonOut);

    /* 图标异步管线（对齐现有版 xjs_engine.cpp 的 DRAW_ICON/ICON_ASK 双回调）：
       SetIconNotify = 图标就绪广播（现有版 WM_ICON_READY → 广播各窗重绘，Qt → update 全部宿主窗）；
       SetIconAsk = 异步图标线程真实获取前的闸门（读锁内运行，禁止加锁/等待/拿锁的引擎 API；
       返回非 0 = 继续。现有版三条拒绝线：旧指纹 / 尺寸档≠当前视图 / 行不在最近一帧可见区间）。 */
    using IconAskFn = std::function<int(int fingerprint, int fileId, int itemIndex,
                                        int iconSize, const char* info)>;
    void SetIconNotify(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(m_cbMu);
        m_iconNotify = std::move(fn);
    }
    void SetIconAsk(IconAskFn fn) {
        std::lock_guard<std::mutex> lk(m_cbMu);
        m_iconAsk = std::move(fn);
    }

    /* 搜索节奏事件驱动（现有版 Xjs_SearchComplete/Xjs_SearchPartial → WM_SEARCH_COMPLETE/PARTIAL
       同语义，Qt → invokeMethod 排队）：COMPLETE = 搜索完成即收尾（轮询降级为兜底，完成感知
       不再等 100ms 拍；**指纹随事件穿透**——被丢弃场的完成在宿主槽里按指纹丢弃，参照
       WM_SEARCH_COMPLETE 的 lParam 闸门同款）；PARTIAL = 一批命中入结果集即刷增量行。 */
    void SetCompleteNotify(std::function<void(int fingerprint)> fn) {
        std::lock_guard<std::mutex> lk(m_cbMu);
        m_completeNotify = std::move(fn);
    }
    void SetPartialNotify(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(m_cbMu);
        m_partialNotify = std::move(fn);
    }
    /* 结果集同步变化（XJS_RESULT_EVENT_CHANGE：文件同步线程在库内容变化后更新结果对象并触发，
       引擎写锁内运行）。回调只置标记并唤醒宿主，由宿主按节流刷新列表 —— 对应现有版
       Xjs_SyncFileChanged 只置 g_fileChangePending、ID_TIMER_SYNCWATCH 消费的口径。 */
    void SetChangeNotify(std::function<void()> fn) {
        std::lock_guard<std::mutex> lk(m_cbMu);
        m_changeNotify = std::move(fn);
    }
    /* 数据库加载收口通知（XJS_EVENT_LOAD_COMPLETE/LOAD_FAILED）：无库（Open 内已建空库）
       或注册时已收口则同步回调一次，否则异步加载结束后在加载线程调用一次；ok=false 时
       error 带加载失败原因。回调内不要直接碰 UI，由宿主自行排队回主线程。
       损坏/读取失败也保证收口回调，不会让等待方永远挂住。 */
    void SetLoadCompleteNotify(std::function<void(bool ok, const QString& error)> fn);
    /* 多重搜索（胶囊链）：json = `[{"搜索模式":…,"搜索词":…},…]`，引擎链式过滤（AND） */
    int  StartMultiQuery(const QString& stagesJson);    bool QueryDone(int fingerprint) const;
    int  ResultCount() const;
    bool ClearResult();   /* 清结果数组 + SQL 输出/分组（失败/清空时用，事件不触发） */
    int  CopyIds(int start, int* buf, int n) const;
    int  IdAt(int row) const;                    /* 引擎结果集第 row 行的文件 ID；不复制整表 */
    /* FileId → 当前结果行号（引擎按当前排序二分；找不到 -1）。文件同步换血后，
       选中/焦点/锚点按文件ID反查新行号用，参照 SDK「选中按文件ID存储, 与索引无关」 */
    int  IndexOfFileId(int fileId) const;

    /* SQL 聚合（GROUP BY）：结果对象换成组行，组行用负数合成 ID 走同一条列表渲染 */
    struct SqlGroupInfo {
        qlonglong key = 0;
        QString   keyText;
        qlonglong count = 0, sum = 0, min = 0, max = 0;
        int       members = 0;
    };
    bool SqlAggregate() const;
    int  SqlGroupCount() const;
    int  SqlGroupMemberCount(int group) const;
    SqlGroupInfo SqlGroupAt(int index) const;
    int  SqlGroupMemberId(int group, int member) const;
    const int* SqlGroupMemberIds(int group, int* count) const;
    /* 批量取组摘要+成员指针：一次加锁取多组，建树按段遍历；返回实际写入行数。
       rows 指针由调用方分配（xjs_sql_group_batch_row），内容仅在当前结果不变期间有效。 */
    int  SqlGroupBatch(int start, int count, xjs_sql_group_batch_row* rows) const;
    int  SqlGroupStatCount() const;
    bool SqlGroupStatEnabled(int statId) const;
    qlonglong SqlGroupStat(int group, int statId) const;
    /* 已展开组的成员文件 ID → 该成员所在目录深度（行渲染按深度缩进；平铺聚合树深度恒 0）。
       目录树模式下成员挂在各自目录节点下，深度 = 节点深度 + 1。 */
    void SetTreeMembers(const QHash<int, int>& ids) { m_treeMembers = ids; }
    /* 已展开行（负数合成 ID）→ 行渲染直接取展开态。展开/折叠只改这一个集合，
       不再回写整张组行表（几十万行时那次回写就是一次深拷贝）。 */
    void SetTreeOpen(const QSet<int>& ids) { m_treeOpen = ids; }
    /* SQL 投影列（聚合行的键/合计/时间从列里找回；分组接口对表达式键给不出这些值） */
    int  SqlFieldCount() const;
    int  SqlRowCount() const;
    QString SqlFieldName(int field) const;
    int  SqlFieldType(int field) const;
    QString SqlTextValue(int field, int row) const;
    qlonglong SqlInt64Value(int field, int row) const;
    int SqlIntValue(int field, int row) const;
    void SetGroupRows(std::shared_ptr<const QVector<RowInfo>> rows);   /* 负数 ID 的行源（组行）；引擎与视图共享同一份，不再各自拷贝 */
    /* 组行按需生成：宿主只给一个“组号 → RowInfo”的工厂，引擎不缓存整张组行表；
       路径分组/目录树仍需整表时再走 SetGroupRows。 */
    using GroupRowProvider = std::function<RowInfo(int)>;
    void SetGroupRowProvider(GroupRowProvider provider, int count);
    void ClearGroupRowProvider();
    int  GroupRowCount() const;
    /* 分组图表：搜索完成时一次算完（4 个口径，各留前 10 名 + 合计） */
    struct AggChartItem { int group = -1; QString name; qlonglong value = 0; };
    struct AggChartMetric { int id = 0; bool ok = false; qlonglong total = 0;
                            QVector<AggChartItem> top; };
    int  AggChartMetricCount() const { return m_aggCharts.size(); }
    const AggChartMetric& AggChartAt(int i) const { return m_aggCharts.at(i); }
    void BuildAggChart(bool useGroupRows = true);
    void ClearAggChart() { m_aggCharts.clear(); }   /* 查询失败/清空：预览区不能留上一轮图表 */

    /* 排序（现有版 XjsResultSetSortField / XjsResultSortAsc 的同义）：
       排序只在下一次查询生效；落排序前先取消在跑的那场搜索（引擎并发约定）。 */
    void    SetSortField(const QString& field, bool asc);
    QString SortField() const;
    bool    SortAsc() const;
    void    CancelSearch(int fingerprint);   /* 落排序前取消在跑的那场搜索（waitStop=FALSE） */

    /* 搜索设置（xjs_result_SetSearchSettings，JSON 只带需要改的字段）；改完由调用方重跑当前查询 */
    bool SetSearchSettings(const QString& jsonUtf8);
    /* 每窗 11 项搜索匹配开关整包下发到本结果对象（字段名与引擎一致，收口不再各处拼 JSON） */
    bool ApplyMatchConfig(const SearchMatchConfig& m);
    /* 宿主分组视图：聚合字段每组只输出一行（不逐成员展开），须在查询提交前设置。 */
    bool SetSQLCompactGroupOutput(bool compact);
    /* 路径树等自用查询：明确不读投影列，紧凑模式下连字段数组也不物化。 */
    bool SetSQLCompactGroupNoProjection(bool noProjection);
    /* 路径树等只读 SqlGroup* 的视图：结果收口后释放投影列，保留组与成员。 */
    bool ReleaseSQLFieldValues();
    /* 目录树建完后组键文本（完整路径）已挂在树上，释放 SQL 侧同份字符串。 */
    bool ReleaseSQLGroupKeys();
    /* 流式建树：按批释放组键/成员，保留计数/求和/极值；仅确认不再路径兜底时调用。 */
    bool ReleaseSQLGroupBatch(int start, int count);
    /* 路径树已把成员 ID 搬进节点：释放整个 SQL 分组数组（全盘约 204MB）。
       groups 是释放前的组数，作预览区「共 N 组」的只读缓存。 */
    bool ReleaseSQLGroups(int groups);
    /* 搜索范围（SearchFilterConfig JSON：{"搜索范围":[{"路径","递归子目录"}]}）；空串 = 不限定 */
    void SetScopeFilter(const QString& jsonUtf8);
    /* 每窗档案搜索范围下发到本 Engine（未定义/未启用/空目录 = 显式清空，不残留别的范围） */
    void SetScopeFilter(const AppWindowConfig& cfg);
    bool HasScope() const { return !m_scopeFilter.isEmpty(); }
    /* 词典整表下发（设置页保存）：筛选器 sync=FALSE；别名 sync=TRUE + 刷新现有结果 */
    bool ApplyFilterJson(const QString& jsonUtf8);
    bool ApplyAliasJson(const QString& jsonUtf8);
    /* 已有库加载完成后补发一次 Config/Alias.json：旧宿主在 LOAD_COMPLETE 调
       XjsEngineApplySavedConfigs；Qt 宿主此前漏了这一步，导致路径别名配置在引擎里恒为空。
       仅 m_ownsEngine 执行一次；sync=TRUE 同时回填已入库行。 */
    bool ApplySavedAliasOnce();
    /* 当前筛选分类（名字；"全部" = 不筛）；改完需重跑查询 */
    bool SetFilter(const QString& name);
    /* 文件内容读取上限（M，0=不限制；不落数据库，每次启动/改设置都要下发） */
    bool SetReadLimitMB(int mb);
    /* 回读当前内容读取限制（含内置白/黑名单，UTF-8 JSON；引擎无效返回空串） */
    QString ReadLimitJson() const;
    /* 整包下发读取限制 JSON（白/黑名单 + 全局上限）；引擎拒收返回 false */
    bool ApplyReadLimitJson(const QString& jsonUtf8);
    /* 已开启字段（JSON 数组文本，如 ["文件名索引","文件大小"]） */
    QString FieldsJson() const;
    /* 引擎写结果：Done=已落库；Queued=引擎忙（搜索/扫描/保存持锁），已进进程级写队列，
       空闲后自动落库；Failed=参数无效/字段未开/硬失败（不排队）。 */
    enum class WriteResult { Done, Queued, Failed };
    /* 写队列（参照现有版 XjsDbWrite*：内容搜索可持读锁几十秒，UI 直调写锁会假死）。
       ⒜ 空闲且队列空 → 当场直接写，保持“打开即记分/改完即生效”的即时语义；
       ⒝ 忙或已有排队 → 按目标归并进队列（评分累加、别名/词典后写覆盖），500ms 拍重试；
       ⒞ 同进程所有窗共用一条队列，发起窗关掉也不丢已提交的写。 */
    WriteResult SubmitRating(int fileId, int delta);
    WriteResult SubmitAlias(int fileId, const QString& alias);
    WriteResult SubmitFilterJson(const QString& jsonUtf8);
    WriteResult SubmitAliasJson(const QString& jsonUtf8);
    /* 退出/保存前把队列尽量排空（返回真=已清空）；定时拍由 Submit 自动挂起，不用外部驱动。 */
    static bool FlushWriteQueue();
    static bool HasPendingWrites();
    static void PumpWriteQueue();

    /* 增减文件评分（需索引开启“文件评分”字段）；返回调整后分数。
       供启动期批量/测试直调；UI 路径一律走 SubmitRating（忙时会排队）。 */
    int  AddRating(int fileId, int delta);
    /* 文件别名：字段开关 / 读现值 / 置值（空串 = 删除别名）。置值 UI 路径走 SubmitAlias。 */
    bool    AliasFieldEnabled() const;
    bool    SizeFieldEnabled() const;
    bool    FieldEnabled(const QString& name) const;   /* 任意可选索引字段（文件属性/创建时间…）是否开启 */
    /* 引擎当前可排序字段表（xjs_result_GetAllSortFieldArray）：索引里没开的可选列不在表里，
       扩展名/层数/统计列这类核心列恒在。空 = 结果对象没建/引擎遍历中，调用方按“问不了”处理。 */
    QStringList SortFieldList() const;
    QString AliasOf(int fileId) const;
    bool    SetAlias(int fileId, const QString& alias);

    /* 属性窗的单文件索引侧细节（大小/修改/创建/访问/属性/评分/别名）。
       未开启的可选字段保持默认值（*Known=false / 时间为 0），不冒充真值；
       属性位统一 Windows FILE_ATTRIBUTE_* 位掩码，时间统一 13 位 Unix 毫秒。 */
    struct IndexMeta {
        bool      sizeKnown = false;
        qlonglong size = 0;
        bool      mtimeKnown = false;
        qlonglong mtimeMs = 0;
        bool      ctimeKnown = false;
        qlonglong ctimeMs = 0;
        bool      atimeKnown = false;
        qlonglong atimeMs = 0;
        bool      attrsKnown = false;
        quint32   attrs = 0;
        int       rating = 0;
        QString   alias;
    };
    IndexMeta IndexMetaOf(int fileId) const;

    /* Lua 统计结果列（xjs_result_GetLuaKeyArray/GetLuaStats 的宿主出口）：
       HasLuaStats = 本轮脚本建过统计列（清单非空）；SetLuaStatsActive = 行构建是否取组合串
       （只在动态列显示时开，避免每行付一次引擎调用）。 */
    bool    HasLuaStats() const;
    QString LuaStats(int fileId) const;
    void    SetLuaStatsActive(bool on) { m_luaStatsActive = on; }
    /* `@统计:` 求和列（字节数）的列名；非空时 LuaStats 按列类型重新拼串，
       把 `视频总大小:123456789` 格式化成 `1.2 GB`（参照 XjsComposeLuaStats）。 */
    void    SetLuaSizeCols(const QSet<QString>& cols) { m_luaSizeCols = cols; }

    /* 行数据与图标（图标 = 参照 XjsGetRowIcon 同款异步管线：itemIndex≥0 入异步队列，
       未就绪期返回临时默认图标且**不进宿主缓存**，真图标就绪经 DRAW_ICON→notify 广播重绘；
       pending 出参 = 本次取到的是排队期临时图） */
    RowInfo Row(int fileId) const;
    /* 批量操作只取路径/名称/类型：不走 RowInfo 全字段（别名/评分/子项数/片段/Lua 统计），
       避免 4.6M 行全选时每行都构造一份完整行数据。 */
    QString PathOf(int fileId) const;
    QString NameOf(int fileId) const;
    bool    IsDriveId(int fileId) const;
    bool    IsDirId(int fileId) const;
    int     ParentId(int fileId) const;   /* 直接父目录行号；-1 = 根/无效 */
    int     ParentIds(const int* fileIds, int count, int* parentIds) const;   /* 批量父目录，一次引擎锁 */
    /* 只回填内容命中片段（行缓存用）：行数据可缓存，片段随搜索逐步到达，必须每帧现取。 */
    void    FillSnippet(RowInfo& r) const;
    int     FileIdByPath(const QString& path) const;   /* 插件 window.select 的路径寻址（大小写不敏感） */
    int     RowOfFileId(int fileId) const;             /* 文件ID → 当前结果显示序（引擎反查，O(log n)） */
    int     ChildrenCount(int folderId) const;
    QImage  Icon(int itemIndex, int fileId, int px, const char* tag, bool* pending) const;

    /* 引擎自带的大小格式化（"1.5 KB" 这类数据串，不进 i18n） */
    QString FormatSize(qlonglong bytes) const;

    /* 本轮命中的关键词片段（用于名称/文件夹高亮；引擎按 fileId 现算，JSON 形如
       {"文件名":[..],"文件夹":[..],"别名":[..]}） */
    struct MatchSeg {
        QStringList name;
        QStringList folder;
        QStringList alias;
    };
    MatchSeg MatchKeywords(int fileId) const;

private:
    bool ApplyFilter();
    bool ApplyFilterName(const QString& name);   /* 把 name 解析成选中分类写进结果对象 */
    int  SubmitQuery(const QString& keyword, int mode, const QString& filterName);
    /* 分类/别名词典是“引擎不保存的设置”：有库加载与首启建库都要在 Load/扫描之前下发，
       否则改过 Filter.json 后旧库/空库路径仍按内置默认分类（IDX-001 的根因之一）。 */
    void ApplySavedDictionaries();
    /* 首启无库：开默认字段 → 下发分类/别名词典 → 异步遍历本机固定盘。
       只由 Open 的无库分支调用；扫描失败不拦启动。 */
    void StartInitialScan();
    /* 内容片段回调（TBB 工作线程）：只做表内深拷贝，不碰 UI；指纹闸门同现有版 */
    struct Snippet {
        QVector<RowInfo::SnippetSeg> segs;
        int line = 0;
    };
    static int SnippetCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                               int searchFingerprint, int fileId, const char* snippetUtf8,
                               int snippetLen, int keywordOffset, int keywordLen, int lineNumber);
    static int PartialCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                               int searchFingerprint, int addedCount, int totalCount,
                               int scannedCount, int candidateCount);
    static int ProgressCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                                int searchFingerprint, int scannedCount, int candidateCount, int flags);
    /* 遍历进度（引擎级回调，不按结果对象）：MFT 逐条 / 目录递归逐条都会到这里 */
    static int EnumProgressCallback(void* userData, ::xjs_engine* engine, const char* driveLetter,
                                    int totalCount, int enumeratedCount);
    static void LoadFailedCallback(void* userData, ::xjs_engine* engine, int loadState,
                                   int errorCode, const char* errorText);
    static void LoadCompleteCallback(void* userData, ::xjs_engine* engine, int fileCount);
    static int FailCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                            int searchFingerprint, const char* errorJson);
    static void DrawIconCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                                 int searchFingerprint, int fileId, int itemIndex,
                                 const void* iconData, int iconLength, const char* callbackInfo);
    static int CompleteCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                                int searchFingerprint, const char* keyword, int discarded);
    static int ChangeCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                              int resetCount);
    static int IconAskCallback(void* userData, ::xjs_engine* engine, ::xjs_result* result,
                               int searchFingerprint, int fileId, int itemIndex,
                               int iconSize, const char* callbackInfo);
    void ClearSnippets(int searchFingerprint);
    void ResetProgress();
    const QVector<RowInfo>& GroupRows() const;   /* 无组行时返回静态空表 */
    RowInfo GroupRowAt(int groupIndex) const;    /* 工厂优先，否则共享整表 */
    ::xjs_engine* m_e = nullptr;
    ::xjs_result* m_result = nullptr;
    bool          m_ownsEngine = true;        /* false = OpenShared：数据库句柄归主引擎，Close 只销毁结果对象 */
    bool          m_aliasApplied = false;     /* 本进程已补发 Alias.json（只对 m_ownsEngine 有意义） */
    bool          m_exitSaved = false;        /* SaveOnExit 成功一次后，退出路径不再重复写整库 */
    /* 可选字段开关的最近一次可靠快照：xjs_db_IsFieldEnabled 是 0 超时读锁，同步写线程持锁
       瞬间会回 false，与“字段真没开”同值。写锁期间遇到 false 先回这份快照，不覆盖。 */
    mutable std::mutex m_fieldCacheMutex;
    mutable QHash<QString, bool> m_fieldCache;
    void ClearFieldCache() const;
    QString       m_filter = QStringLiteral("全部");
    QString       m_scopeFilter;              /* SearchFilterConfig，空 = 不限定 */
    std::shared_ptr<const QVector<RowInfo>> m_groupRows;  /* 聚合组行：ID = -(组号+1)；目录树模式下 = 节点行；与 AggregationView 共享 */
    GroupRowProvider m_groupRowProvider;      /* 组行按需工厂（平铺分组）；优先于 m_groupRows */
    int              m_groupRowCount = 0;
    QHash<int, int>  m_treeMembers;           /* 已展开组的成员文件 ID → 目录深度 */
    QSet<int>        m_treeOpen;              /* 已展开的负数行 ID（组行/目录节点行） */
    QVector<AggChartMetric> m_aggCharts;      /* 分组图表缓存（见 BuildAggChart） */
    int              m_sqlGroupFallback = 0;  /* 路径树释放分组数组后的组数（预览区计数） */
    bool             m_sqlGroupsReleased = false; /* 分组数组已释放：禁止再按组号读统计 */
    bool             m_luaStatsActive = false; /* 行构建是否取 Lua 统计组合串（动态列显示时开） */
    QSet<QString>    m_luaSizeCols;            /* `@统计:` 求和列名：这些列的值按字节格式化 */
    mutable std::mutex  m_snippetMu;
    std::atomic<int>  m_snippetFp{-1};
    QHash<int, Snippet> m_snippets;
    std::atomic<int>  m_partialFp{-1};
    std::atomic<int>  m_partialTotal{0};
    std::atomic<int>  m_partialScanned{0};
    std::atomic<int>  m_partialCand{0};
    std::atomic<bool> m_partialReads{false};
    std::atomic<int>  m_scanDone{0};         /* 遍历进度：已处理项数（ENUM_PROGRESS 快照） */
    std::atomic<int>  m_scanTotal{0};        /* 0 = 目录递归未知总数（只有分子） */
    std::atomic<int>  m_scanDrive{0};        /* 盘符（char；非 Windows 可能是 '/'） */
    std::function<void()> m_failNotify;      /* 宿主挂的 UI 线程投递（单槽，最近挂者生效） */
    mutable std::mutex  m_cbMu;               /* 保护下面 6 个 std::function；回调线程与 UI 线程并发 */
    mutable std::mutex  m_failMu;
    int                 m_failFp = -1;       /* 最近一次失败 {指纹, 错误JSON}；取走即清 */
    QString             m_failJson;
    std::atomic<int>    m_lastFp{-1};        /* 最近一次成功提交的搜索指纹（图标轮次判据） */
    std::function<void()> m_iconNotify;      /* DRAW_ICON → 广播重绘 */
    IconAskFn m_iconAsk;                      /* 异步取图闸门 (指纹/文件/表项/尺寸/来源) */
    std::function<void(int)> m_completeNotify;  /* COMPLETE → 即时收尾（带完成指纹） */
    std::function<void()> m_partialNotify;   /* PARTIAL → 即时刷增量行 */
    std::function<void()> m_changeNotify;    /* CHANGE → 宿主合并刷新列表 */
    std::mutex m_loadMu;
    bool m_loadFinished = false;
    bool m_loadOk = false;
    QString m_loadError;
    std::function<void(bool, const QString&)> m_loadNotify;
};

/* 遍历进度文案（空态/状态栏同源，避免两处读数相位差）：
   有总数 = “正在扫描磁盘 X · 已遍历 N / M 项（x%）”，目录递归无总数 = 只报已遍历 N 项。 */
QString ScanProgressText(const Engine& eng);

/* 主窗档案（现有版 Config/xjs_config.json → 窗口[] 的"默认窗口"）*/
/* 现有版每窗「搜索设置」快照（Config 窗口[].搜索设置，字段名与引擎 JSON 一致） */
struct SearchMatchConfig {
    bool fullWidth = true;         /* 匹配全角 */
    bool caseSensitive = false;    /* 区分大小写 */
    int  homophone = 2;            /* 同音别字容错: 0 关 / 1 全部 / 2 无准确结果时 */
    bool pinyinExact = false;      /* 拼音完整匹配 */
    bool emptyShowsAll = true;     /* 搜索词为空时显示所有文件 */
    bool fullPinyin = true;        /* 支持全拼 */
    bool star = true;              /* 支持星号 */
    bool question = true;          /* 支持问号 */
    bool initialPinyin = true;     /* 支持首拼 */
    bool simpTrad = true;          /* 简繁互搜 */
    bool englishAbbr = true;       /* 英文混合缩写 */
};

/* 胶囊值输入历史（参照 XjsTagHistRow）：按档记账，最近在前，上限 20；进程共享。
   match = 当初落地的匹配方式（-1 跟随 / 0 通配 / 1 正则），点历史行可一并恢复。 */
struct TagHistEntry {
    QString value;
    int     match = -1;
    /* 插件托管标签的取值缓存（参照 XjsTagHistRow.type/query）：内置档恒为空。 */
    QString type;
    QString query;
};

/* 插件托管标签历史/开关的稳定存储键（参照 XjsDimHistKey 的 p:插件:标识 形）。 */
inline QString PluginTagStoreKey(const QString& pluginId, const QString& tagId) {
    return QStringLiteral("p:") + pluginId + QLatin1Char(':') + tagId;
}

/* 用户自定义搜索模式（参照 XjsCustomMode）：模板原样提交，链上显示为一颗模式胶囊。
   scope=0 全局共享 / 1 仅 ownerName 那个窗口档案生效；上限 100，新增头部插入。 */
struct CustomMode {
    QString id;
    QString name;
    QString desc;
    QString type;   /* wildcard / regex / sql / lua / lua-exec */
    QString tpl;
    int     scope = 0;
    QString ownerName;
};

struct AppWindowConfig {
    bool    preview = false;        /* 现有版默认 false；F4 可开 */
    int     previewWidth = 400;
    /* 预览媒体的静音/音量：参照 XjsUiProfile 的 K_MEDIAMUTE/K_MEDIAVOL。
       当前 Qt 预览无播放后端，先做 URL/档案的兼容存值；真正生效等音频预览接入。 */
    bool    mediaMute = false;
    int     mediaVolume = 100;      /* 0..100 */
    int     viewMode = 1;           /* 0 严密 / 1 紧凑 / 2 详情 / 3 中图标 / 4 大图标 */
    int     searchMode = 0;         /* 每窗搜索模式：0 通配符 / 1 正则 / 2 SQL / 3 Lua过滤 / 4 Lua执行 */
    int     timeStyle = 0;          /* 0 徽章 / 1 日期 / 2 日期时间 */
    bool    showFilter = true;
    int     filterMode = 1;        /* 筛选分类栏位置：0=不显示 1=标题栏 2=标题栏下方整条分类栏 */
    bool    showStatus = true;
    bool    showSidebar = false;
    int     sidebarWidth = 198;
    /* 窗口控制按钮：0=不显示 / 1=自动风格 / 2=Win 风格 / 3=Mac 风格。
       自动 = 当前平台的原生风格（macOS 红黄绿，其余 Win 图标）。 */
    int     ctrlStyle = 1;
    bool    minimalCtrl = false;
    /* 列表右键菜单用 Windows 原生样式（QMenu + 系统风格）：关闭 = 自绘菜单（默认）。
       只作用于列表/标签组右键，不影响 ☰ 应用菜单、托盘与设置下拉。 */
    bool    nativeCtxMenu = false;   /* 列表右键默认自绘（系统原生菜单需用户手动开） */
    /* 标题栏置顶图钉：默认显示（参照旧版口径：控制按钮“不显示”时也保留图钉）。
       关掉后图钉不再出现，窗口也不会保持置顶（避免藏了按钮却没法取消置顶）。 */
    bool    showPin = true;
    bool    taskbarIcon = true;
    /* 搜索框拖窗：未聚焦时按住搜索框拖动 = 移动整个窗口（默认开；设置-窗口-窗口行为可关）。
       关掉后按住搜索框始终是输入/选字，不再兼作拖窗出口。 */
    bool    searchDragWindow = true;
    /* 失焦暗化：窗口失去激活时整体压暗（macOS 原生观感；设置-窗口-窗口行为可关）。
       默认跟随平台习惯：macOS 开，Windows/Linux 关。 */
#if defined(Q_OS_MACOS)
    bool    dimInactive = true;
#else
    bool    dimInactive = false;
#endif
    bool    topmost = false;        /* 窗口置顶 */
    int     driveBar = 1;
    bool    rowHover = true;
    bool    rowHoverFade = false;
    bool    openHide = false;
    bool    asyncOpen = true;
    bool    elevation = true;
    int     openScore = 2;   /* 打开一次加分；0 = 禁用（默认同参照 XJS_DEFAULT_OPEN_RATING） */
    int     focusAction = 0;        /* 失焦行为 */
    int     appearPos = 0;          /* 出现位置 */
    int     defaultSel = 0;         /* 默认选中首项: 0=不自动选中 1=自动选中（参照 K_DEFSEL） */
    int     mouseOpen = 0;          /* 鼠标打开文件: 0=双击 1=单击（参照 K_MOUSEOPEN） */
    int     createFill = 0;         /* 新窗口初始搜索词: 0=清空 1=指定关键词 2=上一次搜索的词 */
    QString createKeyword;          /* createFill=1 时填入的词 */
    QString lastSearch;             /* 本档案上次搜索词 (createFill=2 用) */
    int     hotkeyMod = 0;          /* MOD_*（0 且 vk=0 = 未设置） */
    int     hotkeyVk = 0;
    SearchMatchConfig match;
    /* 每窗搜索范围（参照 XjsUiProfile：scope= / 设置-搜索匹配共用，随档案持久化）。
       scopeDefined=false = 该档案从未设置过，启动时沿用进程级设置；true = 本窗独立，
       scopeOn=false 表示显式清空（覆盖进程级默认）。 */
    bool       scopeDefined = false;
    bool       scopeOn = false;
    QJsonArray scope;
    QString sortField;              /* 空 = 引擎默认（文件评分降序） */
    bool    sortAsc = false;
    QString skinName = QStringLiteral("nvidia");
    QString language = QStringLiteral("auto");   /* 参照 XjsUiProfile.lang 默认 XLANG_AUTO */
    int     uiZoom = 10;            /* 页面缩放（十分之一档 5..20；参照 AppWindowConfig.uiZoom） */
    /* 每窗列布局（档案条目"显示字段"：{列表:{顺序/宽度/弹性/显隐},详情:{...}}，
       参照 xjs_config_pico.h 的 K_COLS；窗口间互不串列宽/列序） */
    ColumnSet columnsList;
    ColumnSet columnsDetails;
    /* 搜索历史（每窗档案条目"搜索历史"：对象 {模式名:[词条]}，参照 xjs_config_pico.h:92-95；
       空档不写键；上限 1000 与去重读写两侧同守——读侧不信任手改文件） */
    QStringList history[5];

    /* 配置档 → 实际绘制风格：0 不显示 / 1 Win 图标 / 2 Mac 红黄绿。 */
    static int ResolveCtrlStyle(int cfgStyle);
    int EffectiveCtrlStyle() const { return ResolveCtrlStyle(ctrlStyle); }
};

/* 窗口档案：名字 + 上次矩形 + 每窗显示配置；未打开的档案也保留，供设置-窗口管理重新打开 */
struct WindowProfile {
    QString id;
    QString name;
    QRect   rect;
    AppWindowConfig cfg;
    bool    cfgValid = false;
    bool    quickLaunch = false;   /* 快速启动窗标记（参照 UiProfile::quickLaunch）：按标记复用，不按名 */
};

/* 档案改名失败分类：文案留在 UI/宿主层，数据层只回码，避免核心依赖翻译表。 */
enum class ProfileRenameError {
    None,
    ReservedSlot,   /* 主档/越界槽不可改名 */
    EmptyName,
    ReservedName,   /* “默认窗口” 保留名 */
    TooLong,
    Duplicate,
};

/* 窗口档案的唯一 owner：qt_windows.json 的载入/保存/变更都经这里。
   UI 只读写 Items() 里的对象，不再自己开 QFile 拼 JSON。 */
class ProfileStore {
public:
    QVector<WindowProfile>& Items() { return m_items; }
    const QVector<WindowProfile>& Items() const { return m_items; }

    /* 首次访问时读盘；文件不存在/损坏 = 只保留 main 档案（不静默丢已有档案） */
    void EnsureLoaded();
    void Save();

    /* 档案名的只读查询与改名规则；不改窗口生命周期、不弹 UI。 */
    QStringList Names();
    int IndexOfId(const QString& id);
    int HotkeyModAt(int idx);
    int HotkeyVkAt(int idx);
    bool RenameAt(int idx, const QString& rawName, ProfileRenameError* error = nullptr);

private:
    QVector<WindowProfile> m_items;
    bool m_loaded = false;
    bool m_canWrite = false;   /* 坏档案/读失败后为 false，外部 Save 不得覆盖原文件 */
};

/* 进程级状态。Load 失败 = 启动失败（不降级、不兜底）。 */
struct App {
    static App& Get();

    bool Load(QString* err);

    /* qt_settings.json 的唯一读写口；业务键解析在各自模块，不在这里 */
    ConfigStore config;
    /* qt_windows.json 的唯一读写口；窗口档案的 typed 快照在 Items() */
    ProfileStore profiles;
    Skin    skin;
    QString skinName;       /* 当前 g_skin 的皮肤名镜像；每窗真值在 winCfg.skinName（参照 g_skinName） */
    Engine  engine;
    QString fontFamily;   /* 实际选中的字体族（写日志，便于对照基准帧） */
    AppWindowConfig winCfg;
    QVector<CustomMode> customModes;   /* 进程共享（参照 g_customModes；作用范围按 ownerName 过滤） */
    QHash<int, QVector<TagHistEntry>> tagHistory;   /* 胶囊值输入历史：键 = TagDim，进程共享 */
    QHash<QString, QVector<TagHistEntry>> pluginTagHistory;   /* 插件托管标签历史/缓存：键 = PluginTagStoreKey */
    /* 胶囊「这一档」的用户开关（参照 XjsDimUserOpt：-1 没覆盖 / 0 关 / 1 开；声明 = 上限在宿主侧）。
       进程共享、随 qt_settings 落盘 —— 胶囊本身是每窗临时态，能持久的只有"这一档"。 */
    struct TagDimUserOpt { int history = -1; int autoOpen = -1; int cache = -1; };
    QHash<int, TagDimUserOpt> dimUser;
    QHash<QString, TagDimUserOpt> pluginTagUser;   /* 插件托管标签开关：键 = PluginTagStoreKey */
    bool guideDismissed = false;   /* 新手引导"不再提示"（参照 K_GUIDE：进程共享、随 qt_settings 落盘） */
    /* 插件侧栏分组偏好（参照 K_SIDEORDER/K_SIDEFOLDED：进程共享，qt_settings 顶层数组；
       分组键含 \x1f，不能用逗号串代替） */
    QStringList pluginSidebarOrder;
    QStringList pluginSidebarFolded;
    /* 商城详情页配置分组折叠（参照 K_MKFOLDED：进程共享，键 = 插件 id + \x1f + 分组名） */
    QStringList pluginMarketFolded;

    QFont UiFont(qreal px, int weight = QFont::Normal) const;

private:
    App() = default;
};

/* 作用范围过滤（参照 XjsCmApplies）：全局共享恒生效，仅本窗口按档案名精确匹配 */
inline bool CustomModeApplies(const CustomMode& m, const QString& winName) {
    return m.scope != 1 || m.ownerName == winName;
}

/* 可写数据根（可执行目录可写 = 可执行同级；只读安装目录 = 用户数据目录） */
QString DataRoot();
/* 数据目录（可写数据根下 data/；设置 / 档案 / 插件状态落这里） */
QString DataDir();
/* 索引库路径（可执行同级 xjs_db.dat；直接放软件根目录，便于打包/替换） */
QString DbPath();

} // namespace xjs
