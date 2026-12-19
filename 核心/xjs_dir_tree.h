#pragma once
/*
 * xjs_dir_tree.h — 「按路径分组」的层级化（搜索结果 → 目录树）
 *
 * 【为什么】SQL `GROUP BY ParentPath` 每个完整目录给一组；平铺摆出来是一串互不相干的
 *   绝对路径，看不出谁在谁下面。这里把它折成树（D: → Users → me → Desktop），每层累计
 *   份数与合计大小，列表按深度缩进就成了目录树 —— 搜索丢掉的"目录维度"由这一层补回来。
 *
 * 【边界】纯数据：输入组键路径 + 份数 + 合计，输出节点表。不碰引擎、不碰窗口、不排行；
 *   行源（哪些节点此刻可见）与展开态都在平台壳 XjsHostWindow，键 = 节点完整路径。
 */
#include <QHash>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <vector>
#include <QVector>

#include <string>

namespace xjs {

struct DirNode {
    int        parent = -1;
    int        depth  = 0;      /* 0 = 根（盘符 / 根 / UNC 共享） */
    int        count  = 0;      /* 子树累计份数（5M 级整库够用，封顶 INT_MAX） */
    int        firstChild = -1; /* 子节点链头（建树时头插，EndBuild 后由 SortChildren 排好） */
    int        nextSibling = -1;/* 同一父节点的下一个兄弟 */
    int        group = -1;      /* 直属组号（该目录自己的文件组；绝大多数目录只有一组） */
    int        memberStart = -1;/* 展开成员文件 ID 在 m_members 里的起点 */
    int        memberCount = 0; /* 直属成员文件数（不含子目录） */
    int        nameStart = 0;   /* 本层段名在 m_namePool（UTF-8）里的起点 */
    int        nameLen = 0;     /* 段名字节长度；名称池避免 58 万节点各挂一条 QString */
    qlonglong  sum    = 0;      /* 子树累计合计大小 */
    qlonglong  mtime  = 0;      /* 子树最新修改时间（与 RowInfo.mtime 同单位，只比大小/排序） */
};

class DirTree {
public:
    void Clear();
    /* 清空并归还容量：几十万节点一次建起来是几十 MB，离开分组视图后不能只 clear
       （QVector/QHash/std::vector 的容量会一直挂在进程里，用户看到的就是"切走了内存也不掉"）。 */
    void Release();
    bool Empty() const { return m_nodes.empty(); }
    int  Count() const { return static_cast<int>(m_nodes.size()); }

    /* paths[i] = 第 i 组的完整目录（`GROUP BY ParentPath` 的组键），counts/sums/mtimes 同长。
       空路径/纯分隔符跳过；一个节点都没建出来 = false（调用方回落平铺组行）。 */
    bool Build(const QVector<QString>& paths, const QVector<qlonglong>& counts,
               const QVector<qlonglong>& sums, const QVector<qlonglong>& mtimes);
    /* 流式建树：57 万组时不要先在宿主拼 paths/counts/sums/mtimes 四条数组
       （QString 一份就几十 MB，且建树峰值直接决定进程私有内存的常驻高水位）。 */
    void BeginBuild(int groups);
    bool AddGroup(const QString& path, qlonglong count, qlonglong sum, qlonglong mtime, int group);
    bool EndBuild();

    /* 按「父目录行 ID」直接建树：GROUP BY ParentPath 的组键整数就是父目录行号，
       每个组恰好对应一个目录节点。这样建树不需要把每条完整路径拆段、也不必为
       2M 段路径做哈希查表；父组缺失（路径过滤只命中子树时）返回 false，调用方
       再退回上面的路径建树。 */
    void BeginGroupBuild(int groups, int maxGroupId = -1);
    bool AddGroupById(int groupId, int parentGroupId, const QString& name,
                      const QString& rootDisplay, qlonglong count, qlonglong sum,
                      qlonglong mtime, int group);
    /* 同 AddGroupById，但段名直接从 UTF-8 路径解码进名称池，省掉每组一条临时
       QString；根仍保存完整显示路径。 */
    bool AddGroupByIdUtf8(int groupId, int parentGroupId, const char* pathUtf8,
                          qlonglong count, qlonglong sum, qlonglong mtime, int group);
    bool EndGroupBuild();

    /* 兄弟排序：key 0=名称（自然序）/ 1=份数 / 2=合计大小 / 3=最新修改；同级稳定排序。 */
    void SortChildren(int key, bool asc);
    /* 只排根 / 只排某个节点的直接子节点：首屏只展开少数几层时，没必要为 58 万节点
       全部建兄弟数组；展开到哪个目录再排那一层。 */
    void SortRoots(int key, bool asc);
    void SortChildrenOf(int node, int key, bool asc);

    /* 组键完整路径 → 本层显示名（盘根 `C:` / UNC 共享名 / POSIX `/` 都按根口径）。 */
    static QString LeafName(const QString& path);
    /* UTF-8 路径直接取末段，不先构造整条 QString（58 万组路径树省掉 58 万次整路径分配）。 */
    static QString LeafNameUtf8(const char* utf8);

    /* 节点本层段名：从 UTF-8 名称池切片；Name 只在真实画到/排序那一层解码，
       建树期不再为 58 万组各做一次 UTF-8→UTF-16。 */
    QString Name(int node) const {
        if (node < 0 || node >= m_nodes.size()) return QString();
        const DirNode& n = m_nodes.at(node);
        return QString::fromUtf8(m_namePool.data() + n.nameStart, n.nameLen);
    }

    /* 名称自然序（数字段按数值比）。目录按钮与成员文件行共用这一份口径。 */
    static int NaturalCompare(const QString& a, const QString& b);

    int NodeOfGroup(int group) const {
        return group >= 0 && group < m_groupNode.size() ? m_groupNode[group] : -1;
    }
    /* 直属组：单组是常态；只有多重搜索叠加同一路径时才走 m_extraGroups。 */
    bool HasGroups(int node) const;
    int  GroupCount(int node) const;
    QVector<int> GroupsOf(int node) const;
    /* 建树后把组内成员 ID 一次性搬进树里：之后展开不再读引擎 SQL 分组数组，
       引擎那 582k 组结构（约 204MB）才能整块释放。 */
    void ReserveMembers(int n) {
        m_members.clear();
        m_members.reserve(n);   /* 预留容量，size 随 Append 增长到实际用量；收口不再整块缩容拷贝 */
        m_memberUsed = 0;
    }
    void AppendMember(int node, int fileId);
    /* 按组整段搬运：引擎给出组内成员首地址与数量，一次 memcpy 进成员池，
       避免 5M 成员逐个跨 DLL 调用（建树期最大的单项开销）。 */
    void AppendMemberRange(int node, const int* fileIds, int count);
    int  MemberCount(int node) const {
        return node >= 0 && node < m_nodes.size() ? m_nodes.at(node).memberCount : 0;
    }
    int  MemberId(int node, int i) const {
        if (node < 0 || node >= m_nodes.size() || i < 0 || i >= m_nodes.at(node).memberCount)
            return -1;
        return m_members.at(m_nodes.at(node).memberStart + i);
    }
    int NodeOfPath(const QString& path) const;
    /* 完整目录（文件夹列 / 复制 / 展开态键）。节点只存本层段名，按父链现拼；
       57 万节点若每节点再存一份完整路径，光路径字符串就多占约 100MB。 */
    QString Path(int node) const;

    /* 路径 → 归一化键。分隔符统一成 '/'、去尾部多余分隔符；
       Windows 盘符/目录大小写不敏感（同一目录大小写不同也是同一节点），Unix 原样。 */
    static QString Key(const QString& path);

    /* 根 → 该节点的祖先链（含自身，根在前）。图表点片要先展开整条链才看得见那一行。 */
    QVector<int> Ancestors(int node) const;

    const std::vector<DirNode>& Nodes() const { return m_nodes; }
    const QVector<int>&     Roots() const { return m_roots; }
    const DirNode& At(int i) const { return m_nodes.at(i); }
    int FirstChild(int node) const {
        return node >= 0 && node < m_nodes.size() ? m_nodes.at(node).firstChild : -1;
    }
    int NextSibling(int node) const {
        return node >= 0 && node < m_nodes.size() ? m_nodes.at(node).nextSibling : -1;
    }
    int ChildCount(int node) const {
        int n = 0;
        for (int c = FirstChild(node); c >= 0; c = NextSibling(c)) ++n;
        return n;
    }

private:
    int  EnsureNode(const QString& rootDisplay, const QString& name, int parent, int depth,
                    quint64 keyHash, bool windowsStyle);
    bool KeyMatchesNode(int node, const QString& key) const;
    /* 建树索引只在建树期需要；收口后释放 58 万条“键哈希→节点”表，
       后续 NodeOfPath 改走根→子节点的链式查找（只在展开/复制时按条调用）。 */
    void CompactIndex();
    QString RootDisplay(int node) const;
    void SetNodeName(DirNode& n, const QString& name);
    std::vector<DirNode> m_nodes;
    std::string      m_namePool;  /* 所有节点段名连续存放（UTF-8），减少 58 万条 QString 头与堆分配 */
    QVector<int>    m_roots;
    /* 只有根（盘符 / UNC 共享）保留完整显示路径；普通节点按父链拼。 */
    QHash<int, QString> m_rootPaths;
    /* 同一目录挂第 2 个及以上的组号（多重搜索叠加）；正常分组为空。 */
    QHash<int, QVector<int>> m_extraGroups;
    /* 展开成员文件 ID 的连续池：每个节点的直属成员从 memberStart 起连续存放。
       建树后引擎 SQL 分组数组即可整块释放，展开只读这里。 */
    std::vector<int> m_members;   /* 成员 ID 连续池：std::vector 的 resize 调用点比 QVector 轻，且不做隐式共享原子检查 */
    int          m_memberUsed = 0;  /* m_members 预分配区里已写入的成员数；收口时再缩到实际长度 */
    /* 流式建树复用缓冲：归一化路径 / 显示前缀 / 段名。完整键只在哈希撞车时现拼。 */
    QString m_norm;
    QString m_disp;
    QString m_name;
    /* 建树时按字符增量算路径键哈希（不落字符串）：旧实现每加一段都对整条前缀
       qHash 两次；完整键只为真冲突的复核保留。 */
    /* 建树索引：582k 组路径如果给每条完整路径再存一份 QString 当 QHash 键，
       光键就把私有内存多推几百 MB。这里只存 64 位键哈希；哈希相同再用
       Key(节点路径) 复核，真冲突（概率极低）落 m_keyClash。 */
    QHash<quint64, int> m_byHash;
    QHash<QString, int> m_keyClash;
    /* 组号 → 节点下标：组数是已知连续区间，用 vector 比 QHash 省掉整张桶表。 */
    QVector<int>    m_groupNode;
    /* 父目录行 ID → 节点下标：只在按组 ID 建树期存在，EndGroupBuild 后释放。
       全量路径树 58 万组的行 ID 通常连续在 5M 以内，用定长数组比 QHash 快，
       也省掉 58 万次哈希查找；过滤后组少但行 ID 稀疏时退回 QHash。 */
    QHash<int, int> m_groupIdNode;
    QVector<int>    m_groupIdDirect;
};

} // namespace xjs
