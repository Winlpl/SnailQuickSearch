#include "xjs_dir_tree.h"

#include <QDateTime>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <numeric>

namespace xjs {
namespace {

/* 路径键的字符归一化：建树（appendKeyChar）与 NodeOfPath（Key）必须同一条，
   否则 `ß` 这类字符会出现“建了节点但按原路径查不到”。Windows 形路径在 POSIX
   上同样大小写不敏感（读 Windows 索引库），原生 POSIX 路径保持字节精确。 */
QChar KeyChar(QChar c, bool windowsStyle) {
#ifdef Q_OS_WIN
    (void)windowsStyle;
    return c.toLower();   /* Windows 路径大小写不敏感 */
#else
    return windowsStyle ? c.toLower() : c;
#endif
}

/* 路径是否是 Windows 形（盘符根 / UNC）。跨平台读库时 Windows 路径会出现在
   Linux/macOS 上，这时 '\' 才是分隔符；POSIX 原生路径里 '\' 是合法文件名字符，
   不能当分隔符拆段。盘符只认 ASCII 字母，`文:\a` 这类中文文件名不是 Windows 路径。 */
bool WindowsStylePath(const QString& p) {
#ifdef Q_OS_WIN
    (void)p;
    return true;
#else
    if (p.size() >= 2 && p.at(1) == QLatin1Char(':')) {
        const ushort u = p.at(0).unicode();
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) return true;
    }
    return p.startsWith(QStringLiteral("\\\\"));
#endif
}

/* 流式建树复用缓冲：resize + memcpy 不新建 QString（QString::assign 在这套 Qt 头里
   没有能直接用的重载）。 */
void AssignBuf(QString& dst, const QChar* src, int len) {
    dst.resize(len);
    if (len > 0) std::memcpy(dst.data(), src, size_t(len) * sizeof(QChar));
}

int NextSep(const QString& s, int from, bool windowsStyle) {
    for (int i = from; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('/') ||
            (windowsStyle && c == QLatin1Char('\\'))) return i;
    }
    return int(s.size());
}

/* 只累计路径键哈希、不拼字符串：建树时子节点只按 (父节点, 本段名) 判重，
   完整键只在 64 位哈希真撞车时才用 Path() 现拼复核。 */
void HashKeyChar(QChar c, bool windowsStyle, quint64* hash) {
    if (windowsStyle && c == QLatin1Char('\\')) c = QLatin1Char('/');
    const QChar kc = KeyChar(c, windowsStyle);
    *hash = (*hash ^ quint64(kc.unicode())) * 1099511628211ULL;
}

/* 建树时同一父节点下判重：按 KeyChar 规则逐字比，不生成两份临时 Key 字符串。
   名字里不含分隔符；反斜杠在 POSIX 原生路径里是合法文件名字符，KeyChar 会原样保留。 */
bool SameName(QStringView a, QStringView b, bool windowsStyle) {
    if (a.size() != b.size()) return false;
    for (int i = 0; i < a.size(); ++i) {
        if (KeyChar(a.at(i), windowsStyle) != KeyChar(b.at(i), windowsStyle)) return false;
    }
    return true;
}
/* 单段名按同一套 KeyChar 归一化：POSIX 上读 Windows 形路径时子节点名同样要
   大小写不敏感，否则 `Key(Name(c))` 会把 `Users` 留成原样、与键里的 `users` 对不上。 */
QString KeyText(QStringView s, bool windowsStyle) {
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) out.append(KeyChar(c, windowsStyle));
    return out;
}

/* 时间戳防脏：索引里偶有未来几十年/1601 起算的坏值，一个坏值就能把整棵树的
   「最近修改」顶到 2107 年，排序也被它带跑。超出「明天」的一律当没有。 */
qlonglong SaneTimeMs(qlonglong t) {
    static const qlonglong maxPlausible = QDateTime::currentMSecsSinceEpoch() + 86400000LL;
    return (t > 0 && t <= maxPlausible) ? t : 0;
}

/* 名称自然序：数字段按数值比（`第2章` 在 `第10章` 前），其余按大小写不敏感逐字比。
   目录树里 `1` `2` `10` 这种编号段很常见，字典序会把 10 排到 2 前面。 */
int NaturalCmp(QStringView a, QStringView b) {
    const int na = static_cast<int>(a.size()), nb = static_cast<int>(b.size());
    int i = 0, j = 0;
    while (i < na && j < nb) {
        const QChar ca = a.at(i), cb = b.at(j);
        if (ca.isDigit() && cb.isDigit()) {
            int ia = i, jb = j;
            while (ia < na && a.at(ia).isDigit()) ++ia;
            while (jb < nb && b.at(jb).isDigit()) ++jb;
            int sa = i, sb = j;
            while (sa < ia && a.at(sa) == QLatin1Char('0')) ++sa;   /* 前导零不比长度 */
            while (sb < jb && b.at(sb) == QLatin1Char('0')) ++sb;
            const int la = ia - sa, lb = jb - sb;
            if (la != lb) return la < lb ? -1 : 1;
            for (int k = 0; k < la; ++k) {
                const QChar x = a.at(sa + k), y = b.at(sb + k);
                if (x != y) return x < y ? -1 : 1;
            }
            i = ia;
            j = jb;
            continue;
        }
        const QChar la = ca.toLower(), lb = cb.toLower();
        if (la != lb) return la < lb ? -1 : 1;
        ++i;
        ++j;
    }
    if (i < na) return 1;
    if (j < nb) return -1;
    return 0;
}

/* 一层兄弟表排序（子节点表与根表共用一份口径）：key 0=名称 / 1=份数 / 2=合计 / 3=最新修改；
   同值一律按名称，结果可复现。 */
void SortSiblings(const std::vector<DirNode>& nodes, const std::string& namePool,
                  QVector<int>& list, int key, bool asc) {
    if (list.size() < 2) return;
    std::stable_sort(list.begin(), list.end(), [&](int a, int b) {
        const DirNode& x = nodes.at(a);
        const DirNode& y = nodes.at(b);
        int cmp = 0;
        if (key == 1) cmp = (x.count < y.count) ? -1 : (x.count > y.count) ? 1 : 0;
        else if (key == 2) cmp = (x.sum < y.sum) ? -1 : (x.sum > y.sum) ? 1 : 0;
        else if (key == 3) cmp = (x.mtime < y.mtime) ? -1 : (x.mtime > y.mtime) ? 1 : 0;
        if (cmp == 0) {
            const QString nx = QString::fromUtf8(namePool.data() + x.nameStart, x.nameLen);
            const QString ny = QString::fromUtf8(namePool.data() + y.nameStart, y.nameLen);
            cmp = NaturalCmp(nx, ny);
        }
        return asc ? cmp < 0 : cmp > 0;
    });
}

/* UTF-8 路径取末段字节区间：LeafNameUtf8 与 AddGroupByIdUtf8 共用同一套根/UNC
   口径，避免一个建树、一个测试各写一份。 */
bool Utf8LeafRange(const char* utf8, int size, int* begin, int* end) {
    if (utf8 == nullptr || size <= 0 || begin == nullptr || end == nullptr) return false;
#ifdef Q_OS_WIN
    const bool windowsStyle = true;
#else
    const bool windowsStyle =
        size >= 2 && ((utf8[0] == '\\' && utf8[1] == '\\') ||
                      (((utf8[0] >= 'A' && utf8[0] <= 'Z') ||
                        (utf8[0] >= 'a' && utf8[0] <= 'z')) && utf8[1] == ':'));
#endif
    int endPos = size;
    while (endPos > 1 && (utf8[endPos - 1] == '/' ||
                         (windowsStyle && utf8[endPos - 1] == '\\'))) {
        --endPos;
    }
    if (endPos <= 0) return false;
    if (endPos == 1 && utf8[0] == '/') {
        *begin = 0;
        *end = 1;
        return true;
    }
    if (windowsStyle && endPos <= 3 && size > 1 && utf8[1] == ':') {
        *begin = 0;
        *end = 2;   /* C: / C:\ / C:/ 都是盘根名 */
        return true;
    }
    int cut = -1;
    for (int i = endPos - 1; i >= 0; --i) {
        if (utf8[i] == '/' || (windowsStyle && utf8[i] == '\\')) {
            cut = i;
            break;
        }
    }
    if (cut >= endPos - 1) return false;
    *begin = cut + 1;
    *end = endPos;
    return true;
}

/* UTF-8 名称池直接追加字节：58 万组路径树不再为每组解码成 UTF-16，
   只在实际画到/排序某一层时由 Name 解码。 */
void AppendUtf8(std::string& pool, const char* utf8, int size) {
    if (utf8 != nullptr && size > 0) pool.append(utf8, static_cast<std::size_t>(size));
}

} // namespace

QString DirTree::Key(const QString& path) {
    QString k = path;
    const bool windowsStyle = WindowsStylePath(k);
    if (windowsStyle) k.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (k.size() > 1 && k.endsWith(QLatin1Char('/'))) k.chop(1);
    if (k.isEmpty()) return k;
    for (int i = 0; i < k.size(); ++i) k[i] = KeyChar(k.at(i), windowsStyle);
    return k;
}

QString DirTree::LeafName(const QString& path) {
    const bool windowsStyle = WindowsStylePath(path);
    int endPos = path.size();
    while (endPos > 1 && (path.at(endPos - 1) == QLatin1Char('/') ||
                         (windowsStyle && path.at(endPos - 1) == QLatin1Char('\\')))) {
        --endPos;
    }
    if (endPos <= 0) return QString();
    if (endPos == 1 && path.at(0) == QLatin1Char('/')) return QStringLiteral("/");
    if (windowsStyle && endPos <= 3 && path.size() > 1 && path.at(1) == QLatin1Char(':'))
        return path.left(2);   /* C: / C:\ / C:/ 都是盘根名 */
    const int slash = path.lastIndexOf(QLatin1Char('/'), endPos - 1);
    const int backslash = windowsStyle ? path.lastIndexOf(QLatin1Char('\\'), endPos - 1) : -1;
    const int cut = qMax(slash, backslash);
    return path.mid(cut + 1, endPos - cut - 1);
}

QString DirTree::LeafNameUtf8(const char* utf8) {
    if (utf8 == nullptr || *utf8 == '\0') return QString();
    const int size = static_cast<int>(std::strlen(utf8));
    int begin = 0, end = 0;
    if (!Utf8LeafRange(utf8, size, &begin, &end)) return QString();
    return QString::fromUtf8(utf8 + begin, end - begin);
}

void DirTree::Clear() {
    m_nodes.clear();
    m_namePool.clear();
    m_roots.clear();
    m_byHash.clear();
    m_keyClash.clear();
    m_groupNode.clear();
    m_groupIdNode.clear();
    m_groupIdDirect.clear();
    m_rootPaths.clear();
    m_extraGroups.clear();
    m_members.clear();
    m_memberUsed = 0;
}

void DirTree::Release() {
    m_nodes.clear();
    m_nodes.shrink_to_fit();
    m_namePool.clear();
    m_namePool.shrink_to_fit();
    m_roots.clear();
    m_roots.squeeze();
    m_byHash.clear();
    m_byHash.squeeze();
    m_keyClash.clear();
    m_keyClash.squeeze();
    m_groupNode.clear();
    m_groupNode.squeeze();
    m_groupIdNode.clear();
    m_groupIdNode.squeeze();
    m_groupIdDirect.clear();
    m_groupIdDirect.squeeze();
    m_rootPaths.clear();
    m_rootPaths.squeeze();
    m_extraGroups.clear();
    m_extraGroups.squeeze();
    m_members.clear();
    m_members.shrink_to_fit();
    m_memberUsed = 0;
}

bool DirTree::HasGroups(int node) const {
    return node >= 0 && node < m_nodes.size() &&
           (m_nodes.at(node).group >= 0 || m_extraGroups.contains(node));
}

int DirTree::GroupCount(int node) const {
    if (node < 0 || node >= m_nodes.size()) return 0;
    int n = m_nodes.at(node).group >= 0 ? 1 : 0;
    const auto it = m_extraGroups.constFind(node);
    if (it != m_extraGroups.cend()) n += it.value().size();
    return n;
}

QVector<int> DirTree::GroupsOf(int node) const {
    QVector<int> out;
    if (node < 0 || node >= m_nodes.size()) return out;
    if (m_nodes.at(node).group >= 0) out.push_back(m_nodes.at(node).group);
    const auto it = m_extraGroups.constFind(node);
    if (it != m_extraGroups.cend()) out += it.value();
    return out;
}

void DirTree::AppendMember(int node, int fileId) {
    if (node < 0 || node >= m_nodes.size()) return;
    DirNode& n = m_nodes[node];
    if (n.memberCount == 0) n.memberStart = m_memberUsed;
    if (m_memberUsed >= m_members.size()) m_members.resize(m_memberUsed + 1);
    m_members[m_memberUsed++] = fileId;
    ++n.memberCount;
}

void DirTree::AppendMemberRange(int node, const int* fileIds, int count) {
    if (node < 0 || node >= m_nodes.size() || fileIds == nullptr || count <= 0) return;
    DirNode& n = m_nodes[node];
    const int start = m_memberUsed;
    if (n.memberCount == 0) n.memberStart = start;
    const int 需要 = start + count;
    if (需要 > m_members.size()) m_members.resize(需要);
    std::memcpy(m_members.data() + start, fileIds, size_t(count) * sizeof(int));
    m_memberUsed = 需要;
    n.memberCount += count;
}

static quint64 KeyHash(const QString& key) {
    return (quint64(qHash(key, 0)) << 32) ^ quint64(qHash(key, 0x9e3779b9u));
}

int DirTree::NodeOfPath(const QString& path) const {
    const QString key = Key(path);
    if (!m_byHash.isEmpty()) {
        const quint64 h = KeyHash(key);
        const auto it = m_byHash.constFind(h);
        if (it != m_byHash.cend() && KeyMatchesNode(it.value(), key)) return it.value();
        return m_keyClash.value(key, -1);
    }
    /* 建树索引已释放：从根按段下链。只在展开/折叠/复制组键时按条调用，
       不像建树期那样每组一次，链式查找足够。 */
    for (int r : m_roots) {
        const QString rootKey = Key(RootDisplay(r));
        if (key == rootKey) return r;
        if (!key.startsWith(rootKey)) continue;
        int pos = rootKey.size();
        while (pos < key.size() && key.at(pos) == QLatin1Char('/')) ++pos;
        const bool windowsStyle = WindowsStylePath(RootDisplay(r));
        int node = r;
        while (pos < key.size()) {
            int end = key.indexOf(QLatin1Char('/'), pos);
            if (end < 0) end = key.size();
            const QString seg = key.mid(pos, end - pos);
            int found = -1;
            for (int c = FirstChild(node); c >= 0; c = NextSibling(c)) {
                if (KeyText(Name(c), windowsStyle) == seg) { found = c; break; }
            }
            if (found < 0) { node = -1; break; }
            node = found;
            pos = end;
            while (pos < key.size() && key.at(pos) == QLatin1Char('/')) ++pos;
        }
        if (node >= 0) return node;
    }
    return -1;
}

QString DirTree::RootDisplay(int node) const {
    while (node >= 0 && m_nodes.at(node).parent >= 0) node = m_nodes.at(node).parent;
    if (node < 0) return QString();
    return m_rootPaths.value(node, Name(node));
}

QString DirTree::Path(int node) const {
    if (node < 0 || node >= m_nodes.size()) return QString();
    QVector<int> chain;
    chain.reserve(m_nodes.at(node).depth + 1);
    int n = node;
    while (n >= 0) {
        chain.push_back(n);
        n = m_nodes.at(n).parent;
    }
    QString path = RootDisplay(chain.last());
    const bool posix = path.startsWith(QLatin1Char('/')) && !path.startsWith(QStringLiteral("\\\\"));
    const QChar sep = posix ? QLatin1Char('/') : QLatin1Char('\\');
    for (int i = chain.size() - 2; i >= 0; --i) {
        if (!path.endsWith(QLatin1Char('/')) && !path.endsWith(QLatin1Char('\\'))) path += sep;
        path += Name(chain.at(i));
    }
    return path;
}

bool DirTree::KeyMatchesNode(int node, const QString& key) const {
    if (node < 0 || node >= m_nodes.size()) return false;
    const bool windowsStyle = WindowsStylePath(RootDisplay(node));
    int end = key.size();
    int n = node;
    while (n >= 0) {
        const DirNode& nd = m_nodes.at(n);
        if (nd.parent < 0) {
            if (end == 0) end = 1;          /* POSIX 根 `/` 本身占一个字符 */
            return Key(RootDisplay(n)) == key.left(end);
        }
        const int slash = key.lastIndexOf(QLatin1Char('/'), end - 1);
        if (slash < 0) return false;
        const int start = slash + 1;
        if (start >= end) return false;
        if (KeyText(Name(n), windowsStyle) != key.mid(start, end - start)) return false;
        end = slash;
        n = nd.parent;
    }
    return false;
}

void DirTree::SetNodeName(DirNode& n, const QString& name) {
    const QByteArray utf8 = name.toUtf8();
    n.nameStart = static_cast<int>(m_namePool.size());
    n.nameLen = static_cast<int>(utf8.size());
    m_namePool.append(utf8.constData(), static_cast<std::size_t>(utf8.size()));
}

int DirTree::EnsureNode(const QString& rootDisplay, const QString& name, int parent, int depth,
                        quint64 keyHash, bool windowsStyle) {
    const auto it = m_byHash.constFind(keyHash);
    if (it != m_byHash.cend()) {
        const int idx = it.value();
        const DirNode& n = m_nodes.at(idx);
        /* 建树时同一路径的父节点下标必相同；父下标 + 本段名一致就是同一节点，
           不必为 582k 组×每层再拼一次完整路径做比较（那会把建树拖到十几秒）。
           根节点没有父，按完整根显示路径复核（根只有盘符/UNC 共享几个）。 */
        const bool same = (parent < 0)
                              ? (Key(RootDisplay(idx)) == Key(rootDisplay))
                              : (n.parent == parent && SameName(QStringView(Name(idx)), QStringView(name), windowsStyle));
        if (same) return idx;
        /* 64 位哈希撞车极罕见：这里才把完整键拼出来，走第二索引复核。 */
        QString fullKey = (parent < 0) ? Key(rootDisplay) : Key(Path(parent));
        if (parent >= 0) {
            if (!fullKey.endsWith(QLatin1Char('/'))) fullKey += QLatin1Char('/');
            fullKey += Key(name);
        }
        const auto clash = m_keyClash.constFind(fullKey);
        if (clash != m_keyClash.cend()) return clash.value();
        DirNode fresh;
        fresh.parent = parent;
        fresh.depth = depth;
        SetNodeName(fresh, name);
        const int freshIdx = static_cast<int>(m_nodes.size());
        m_nodes.push_back(fresh);
        if (parent < 0) m_rootPaths.insert(freshIdx, rootDisplay);
        m_keyClash.insert(fullKey, freshIdx);
        if (parent >= 0) {
            DirNode& p = m_nodes[parent];
            m_nodes[freshIdx].nextSibling = p.firstChild;
            p.firstChild = freshIdx;
        } else {
            m_roots.push_back(freshIdx);
        }
        return freshIdx;
    }
    DirNode n;
    n.parent = parent;
    n.depth = depth;
    SetNodeName(n, name);
    const int idx = static_cast<int>(m_nodes.size());
    m_nodes.push_back(n);
    if (parent < 0) m_rootPaths.insert(idx, rootDisplay);
    m_byHash.insert(keyHash, idx);
    if (parent >= 0) {
        DirNode& p = m_nodes[parent];
        m_nodes[idx].nextSibling = p.firstChild;
        p.firstChild = idx;
    } else {
        m_roots.push_back(idx);
    }
    return idx;
}

bool DirTree::Build(const QVector<QString>& paths, const QVector<qlonglong>& counts,
                    const QVector<qlonglong>& sums, const QVector<qlonglong>& mtimes) {
    const int groups = qMin(paths.size(), qMin(counts.size(), qMin(sums.size(), mtimes.size())));
    if (groups <= 0) return false;
    BeginBuild(groups);
    for (int g = 0; g < groups; ++g)
        AddGroup(paths.at(g), counts.at(g), sums.at(g), mtimes.at(g), g);
    return EndBuild();
}

void DirTree::BeginBuild(int groups) {
    Clear();
    if (groups <= 0) return;
    m_nodes.reserve(groups);
    m_namePool.reserve(groups * 12);
    m_byHash.reserve(groups);
    m_groupNode.resize(groups);
    std::fill(m_groupNode.begin(), m_groupNode.end(), -1);
}

bool DirTree::AddGroup(const QString& path, qlonglong count, qlonglong sum, qlonglong mtime, int group) {
    if (path.isEmpty()) return false;
    m_norm = path;   /* 保留原分隔符，显示路径照原样（Windows 上仍是反斜杠） */
    const bool windowsStyle = WindowsStylePath(m_norm);
    while (m_norm.size() > 1 &&
           (m_norm.endsWith(QLatin1Char('/')) ||
            (windowsStyle && m_norm.endsWith(QLatin1Char('\\')))))
        m_norm.chop(1);
    const bool unc = windowsStyle && m_norm.size() > 2 &&
                     (m_norm.startsWith(QStringLiteral("//")) ||
                      m_norm.startsWith(QStringLiteral("\\\\")));
    const bool abs = !unc && m_norm.startsWith(QLatin1Char('/'));
    /* 只收绝对路径：`父文件夹` 的组键只有名字，引擎"没有父目录"那一桶是 `-1` 之类
       的占位键，都进不了层级 —— 跳过，别在树顶造一个假根。 */
    int rootEnd = -1;
    int rootNameStart = 0;
    int rootNameLen = 0;
    if (unc) {
        const int p = NextSep(m_norm, 2, windowsStyle);
        if (p >= m_norm.size()) return false;   /* `\\server` 缺共享名 */
        rootEnd = NextSep(m_norm, p + 1, windowsStyle);
        /* 共享名可能正好到路径尾（`\\server\share` 本身就是一组）：
           rootEnd == size 是合法根，不能当“缺共享名”跳过。 */
        rootNameStart = p + 1;
        rootNameLen = rootEnd - rootNameStart;
    } else if (abs) {
        rootEnd = 1;
        rootNameLen = 1;
    } else if (m_norm.size() > 1 && m_norm.at(1) == QLatin1Char(':')) {
        /* 只认 `D:` 盘根或 `D:\...` / `D:/...`；`D:relative` 是盘符相对路径，不是绝对路径。 */
        if (m_norm.size() > 2 && m_norm.at(2) != QLatin1Char('\\') &&
            m_norm.at(2) != QLatin1Char('/'))
            return false;
        rootEnd = NextSep(m_norm, 2, windowsStyle);            /* 盘符 D:（含"组键就是盘根"这一档） */
        rootNameLen = rootEnd;
    } else {
        return false;
    }
    AssignBuf(m_disp, m_norm.constData(), rootEnd);
    quint64 keyHash = 0;
    int rootHashEnd = rootEnd;
    /* Key() 会去掉尾部分隔符，根哈希跟着它走（UNC 共享名后带 `/` 的组不能另立一个根）。 */
    while (rootHashEnd > 1 && m_norm.at(rootHashEnd - 1) == QLatin1Char('/')) --rootHashEnd;
    for (int i = 0; i < rootHashEnd; ++i) HashKeyChar(m_norm.at(i), windowsStyle, &keyHash);
    bool keyEndsSlash = rootEnd > 0 && m_norm.at(rootEnd - 1) == QLatin1Char('/');
    AssignBuf(m_name, m_norm.constData() + rootNameStart, rootNameLen);   /* 根段名 = 盘符 / 根 / UNC 共享 */
    int parent = EnsureNode(m_disp, m_name, -1, 0, keyHash, windowsStyle);
    int start = rootEnd;
    while (start < m_norm.size()) {
        const QChar c = m_norm.at(start);
        if (c == QLatin1Char('/') ||
            (windowsStyle && c == QLatin1Char('\\'))) { ++start; continue; }
        const int segEnd = NextSep(m_norm, start, windowsStyle);
        if (segEnd > start) {
            /* 子节点只需要本层段名；旧写法把此前所有前缀都拷进 m_disp，等于每个节点
               都把整条路径复制一遍。完整路径由 DirTree::Path() 按父链现拼。 */
            AssignBuf(m_name, m_norm.constData() + start, segEnd - start);
            if (!keyEndsSlash)
                HashKeyChar(QLatin1Char('/'), windowsStyle, &keyHash);
            for (int i = start; i < segEnd; ++i)
                HashKeyChar(m_norm.at(i), windowsStyle, &keyHash);
            keyEndsSlash = false;
            const int depth = m_nodes.at(parent).depth + 1;
            parent = EnsureNode(QString(), m_name, parent, depth, keyHash, windowsStyle);
        }
        start = segEnd;
    }
    /* 直属组号：同一目录可能有多条分组语句各给一组（多重搜索叠加），都挂上 */
    DirNode& leaf = m_nodes[parent];
    if (group >= 0) {
        if (leaf.group < 0) leaf.group = group;
        else if (leaf.group != group) m_extraGroups[parent].push_back(group);
    }
    leaf.count = int(qMin<qlonglong>(qlonglong(leaf.count) + count, 2147483647LL));
    leaf.sum += sum;
    leaf.mtime = qMax(leaf.mtime, SaneTimeMs(mtime));
    if (group >= 0 && group < m_groupNode.size()) m_groupNode[group] = parent;
    return true;
}

bool DirTree::EndBuild() {
    if (m_nodes.empty()) return false;
    /* 自底向上累计：节点下标恒大于父下标（父先建），倒序一趟就够。
       只做一次，展开/折叠不重算。 */
    for (int i = static_cast<int>(m_nodes.size()) - 1; i > 0; --i) {
        const int p = m_nodes[i].parent;
        if (p < 0) continue;
        m_nodes[p].count = int(qMin<qlonglong>(
            qlonglong(m_nodes[p].count) + m_nodes[i].count, 2147483647LL));
        m_nodes[p].sum += m_nodes[i].sum;
        m_nodes[p].mtime = qMax(m_nodes[p].mtime, m_nodes[i].mtime);
    }
    CompactIndex();
    m_members.resize(m_memberUsed);
    return true;
}

void DirTree::BeginGroupBuild(int groups, int maxGroupId) {
    Clear();
    if (groups <= 0) return;
    m_nodes.reserve(groups);
    /* 路径树段名是 UTF-8，实测每组平均约 22~23B（中文/emoji 段变长）；按 12B 预留会
       在 58 万组时反复扩容到 13MB。按 23B 一次预留，峰值容量与最终实际长度接近。 */
    m_namePool.reserve(static_cast<std::size_t>(groups) * 23);
    m_groupNode.resize(groups);
    std::fill(m_groupNode.begin(), m_groupNode.end(), -1);
    /* 行 ID 连续时用定长数组替代 QHash；稀疏（过滤后组少、行 ID 仍接近 5M）时
       仍走 QHash，避免为了 6 万组白占 20MB。 */
    if (maxGroupId >= 0 && maxGroupId <= groups * 10 && maxGroupId <= 8 * 1024 * 1024) {
        m_groupIdDirect.resize(maxGroupId + 1);
        std::fill(m_groupIdDirect.begin(), m_groupIdDirect.end(), -1);
    } else {
        m_groupIdNode.reserve(groups);
    }
}

bool DirTree::AddGroupById(int groupId, int parentGroupId, const QString& name,
                           const QString& rootDisplay, qlonglong count, qlonglong sum,
                           qlonglong mtime, int group) {
    if (groupId < 0 || name.isEmpty() || group < 0 || group >= m_groupNode.size())
        return false;
    if (!m_groupIdDirect.isEmpty()) {
        if (groupId > 8 * 1024 * 1024) return false;
        if (groupId >= m_groupIdDirect.size()) {
            const int 旧长 = m_groupIdDirect.size();
            const int 新长 = qMin(qMax(groupId + 1, 旧长 * 2), 8 * 1024 * 1024 + 1);
            m_groupIdDirect.resize(新长);
            std::fill(m_groupIdDirect.begin() + 旧长, m_groupIdDirect.end(), -1);
        }
        if (m_groupIdDirect.at(groupId) >= 0)
            return false;   /* 组键应唯一；重复走路径建树兜底 */
    } else if (m_groupIdNode.contains(groupId)) {
        return false;
    }
    DirNode n;
    n.parent = parentGroupId;   /* 暂存父目录行 ID，EndGroupBuild 再换成节点下标 */
    SetNodeName(n, name);
    n.count = int(qMin<qlonglong>(count, 2147483647LL));
    n.sum = sum;
    n.mtime = mtime;
    n.group = group;
    const int idx = static_cast<int>(m_nodes.size());
    m_nodes.push_back(n);
    if (!m_groupIdDirect.isEmpty()) m_groupIdDirect[groupId] = idx;
    else m_groupIdNode.insert(groupId, idx);
    m_groupNode[group] = idx;
    if (parentGroupId < 0) m_rootPaths.insert(idx, rootDisplay);
    return true;
}

bool DirTree::AddGroupByIdUtf8(int groupId, int parentGroupId, const char* pathUtf8,
                               qlonglong count, qlonglong sum, qlonglong mtime, int group) {
    if (groupId < 0 || pathUtf8 == nullptr || *pathUtf8 == '\0' ||
        group < 0 || group >= m_groupNode.size())
        return false;
    if (!m_groupIdDirect.isEmpty()) {
        if (groupId > 8 * 1024 * 1024) return false;
        if (groupId >= m_groupIdDirect.size()) {
            const int 旧长 = m_groupIdDirect.size();
            const int 新长 = qMin(qMax(groupId + 1, 旧长 * 2), 8 * 1024 * 1024 + 1);
            m_groupIdDirect.resize(新长);
            std::fill(m_groupIdDirect.begin() + 旧长, m_groupIdDirect.end(), -1);
        }
        if (m_groupIdDirect.at(groupId) >= 0)
            return false;   /* 组键应唯一；重复走路径建树兜底 */
    } else if (m_groupIdNode.contains(groupId)) {
        return false;
    }
    const int size = static_cast<int>(std::strlen(pathUtf8));
    int begin = 0, end = 0;
    if (!Utf8LeafRange(pathUtf8, size, &begin, &end) || begin >= end) return false;
    DirNode n;
    n.parent = parentGroupId;   /* 暂存父目录行 ID，EndGroupBuild 再换成节点下标 */
    n.nameStart = static_cast<int>(m_namePool.size());
    AppendUtf8(m_namePool, pathUtf8 + begin, end - begin);
    n.nameLen = static_cast<int>(m_namePool.size() - static_cast<std::size_t>(n.nameStart));
    if (n.nameLen <= 0) return false;
    n.count = int(qMin<qlonglong>(count, 2147483647LL));
    n.sum = sum;
    n.mtime = mtime;
    n.group = group;
    const int idx = static_cast<int>(m_nodes.size());
    m_nodes.push_back(n);
    if (!m_groupIdDirect.isEmpty()) m_groupIdDirect[groupId] = idx;
    else m_groupIdNode.insert(groupId, idx);
    m_groupNode[group] = idx;
    if (parentGroupId < 0) m_rootPaths.insert(idx, QString::fromUtf8(pathUtf8));
    return true;
}

bool DirTree::EndGroupBuild() {
    if (m_nodes.empty()) return false;
    const int n = static_cast<int>(m_nodes.size());
    /* 父行号直接在节点字段里换成节点下标：不再另开 58 万条 parentNode，
       省一份 2.3MB 峰值内存和一次整表写回。 */
    for (int i = 0; i < n; ++i) {
        const int pg = m_nodes[i].parent;
        if (pg < 0) continue;
        if (!m_groupIdDirect.isEmpty()) {
            if (pg >= m_groupIdDirect.size() || m_groupIdDirect.at(pg) < 0)
                return false;   /* 父目录不在组里：调用方退回路径建树 */
            m_nodes[i].parent = m_groupIdDirect.at(pg);
        } else {
            const auto it = m_groupIdNode.constFind(pg);
            if (it == m_groupIdNode.cend()) return false;
            m_nodes[i].parent = it.value();
        }
    }
    m_roots.clear();
    /* 深度用路径压缩一次算齐：旧实现对每个节点都沿父链走一遍，58 万节点、
       平均深度十几层时要走几百万次随机访问。这里每个节点只解析一次，
       链条上所有节点一起回填深度；同时用链长 > n 挡住自环/环。
       深度缓存直接放节点 depth 字段，不再另开 58 万条 QVector。 */
    for (int i = 0; i < n; ++i) m_nodes[i].depth = -1;
    QVector<int> 链;
    链.reserve(64);
    for (int i = 0; i < n; ++i) {
        if (m_nodes[i].depth >= 0) continue;
        链.clear();
        int cur = i;
        while (cur >= 0 && m_nodes[cur].depth < 0) {
            if (链.size() >= n) return false;
            链.push_back(cur);
            cur = m_nodes[cur].parent;
        }
        int d = (cur >= 0) ? m_nodes[cur].depth + 1 : 0;
        for (int k = 链.size() - 1; k >= 0; --k) m_nodes[链[k]].depth = d++;
    }
    for (int i = 0; i < n; ++i) {
        const int p = m_nodes[i].parent;
        if (p == i) return false;
        if (p < 0) {
            m_roots.push_back(i);
        } else {
            m_nodes[i].nextSibling = m_nodes[p].firstChild;
            m_nodes[p].firstChild = i;
        }
    }
    /* 节点顺序 = 组首次出现顺序，父节点可能排在子节点后面；按深度从深到浅
       把子树累计推给父节点，避免依赖“父下标小于子下标”。深度只有几十档，
       用计数排序代替 58 万节点的 std::sort，少一次 O(N log N) 比较。 */
    QVector<int> order(n);
    int maxDepth = 0;
    for (int i = 0; i < n; ++i) maxDepth = qMax(maxDepth, m_nodes[i].depth);
    QVector<int> depthCount(maxDepth + 1, 0);
    for (int i = 0; i < n; ++i) ++depthCount[m_nodes[i].depth];
    QVector<int> depthStart(maxDepth + 2, 0);
    for (int d = 0; d <= maxDepth; ++d) depthStart[d + 1] = depthStart[d] + depthCount[d];
    for (int i = 0; i < n; ++i) order[depthStart[m_nodes[i].depth]++] = i;
    /* order 现在按深度升序；倒序从深到浅上卷。 */
    for (int oi = n - 1; oi >= 0; --oi) {
        const int i = order[oi];
        const int p = m_nodes[i].parent;
        if (p < 0) continue;
        m_nodes[p].count = int(qMin<qlonglong>(
            qlonglong(m_nodes[p].count) + m_nodes[i].count, 2147483647LL));
        m_nodes[p].sum += m_nodes[i].sum;
        m_nodes[p].mtime = qMax(m_nodes[p].mtime, m_nodes[i].mtime);
    }
    CompactIndex();
    /* 建树期按 groups*23 预留名称池、按 groups*9 预留成员池；收口后仅当富余
       超过阈值才缩容，小余量保留，避免为了几 MB 再搬一次 20MB 成员池。 */
    if (m_namePool.capacity() > m_namePool.size() + 1024 * 1024)
        m_namePool.shrink_to_fit();
    if (m_nodes.capacity() > m_nodes.size() + 1024)
        m_nodes.shrink_to_fit();
    if (m_members.size() > m_memberUsed + 256 * 1024) {
        m_members.resize(m_memberUsed);
        if (m_members.capacity() > static_cast<std::size_t>(m_memberUsed) + 256 * 1024)
            m_members.shrink_to_fit();
    }
    return true;
}

void DirTree::CompactIndex() {
    m_byHash.clear();
    m_byHash.squeeze();
    m_keyClash.clear();
    m_keyClash.squeeze();
    m_groupIdNode.clear();
    m_groupIdNode.squeeze();
    m_groupIdDirect.clear();
    m_groupIdDirect.squeeze();
}

void DirTree::SortChildren(int key, bool asc) {
    QVector<int> kids;   /* 复用缓冲：58 万节点若每个父节点都新建一条，Qt 堆会留下大量碎片 */
    for (int i = 0; i < m_nodes.size(); ++i) {
        DirNode& n = m_nodes[i];
        if (n.firstChild < 0 || m_nodes.at(n.firstChild).nextSibling < 0) continue;
        kids.clear();
        for (int c = n.firstChild; c >= 0; c = m_nodes.at(c).nextSibling) kids.push_back(c);
        SortSiblings(m_nodes, m_namePool, kids, key, asc);
        for (int j = 0; j < kids.size(); ++j)
            m_nodes[kids[j]].nextSibling = (j + 1 < kids.size()) ? kids[j + 1] : -1;
        n.firstChild = kids.first();
    }
    SortRoots(key, asc);
}

void DirTree::SortRoots(int key, bool asc) {
    SortSiblings(m_nodes, m_namePool, m_roots, key, asc);
}

void DirTree::SortChildrenOf(int node, int key, bool asc) {
    if (node < 0 || node >= m_nodes.size()) return;
    DirNode& n = m_nodes[node];
    if (n.firstChild < 0) return;
    int c = n.firstChild;
    if (m_nodes.at(c).nextSibling < 0) return;   /* 单子节点不用排 */
    QVector<int> kids;
    for (; c >= 0; c = m_nodes.at(c).nextSibling) kids.push_back(c);
    SortSiblings(m_nodes, m_namePool, kids, key, asc);
    for (int j = 0; j < kids.size(); ++j)
        m_nodes[kids[j]].nextSibling = (j + 1 < kids.size()) ? kids[j + 1] : -1;
    n.firstChild = kids.first();
}

int DirTree::NaturalCompare(const QString& a, const QString& b) {
    return NaturalCmp(QStringView(a), QStringView(b));
}

QVector<int> DirTree::Ancestors(int node) const {
    QVector<int> out;
    int cur = node;
    while (cur >= 0 && cur < m_nodes.size()) {
        out.push_back(cur);
        cur = m_nodes.at(cur).parent;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

} // namespace xjs
