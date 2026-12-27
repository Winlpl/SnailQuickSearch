#ifndef XJS_RESULT_TREE_H
#define XJS_RESULT_TREE_H
/*
 * xjs_result_tree.h — 「当前结果集目录层级树」公共实现（宿主与所有插件共用）
 *
 * 这份实现只依赖 xunjieso.h 的只读接口与标准 C++，不碰 Qt / Win32 / 窗口状态：
 *   - 宿主 QueryApi 的 result.dirTree（核心/xjs_plugin_sdk.h）调用它，把结果序列化为 JSON；
 *   - lua-chart 的 files.tree() 也走 result.dirTree（不是插件私有实现）；
 *   - 任何原生插件需要进度/取消或结构化节点时，可直接 include 本头文件调用
 *     xjs_plugin::BuildResultDirTree() —— 与宿主 API、Lua 脚本看到的数据完全同源。
 *
 * 算法与输出约定：
 *   - 全量读取当前结果集的全部行（不采样），跳过目录行，按父目录字符串聚合文件大小/数量；
 *   - 按路径逐级补齐祖先目录构成 Trie，汇总子树 subSize/subCount；
 *   - 按子树大小自顶向下展开，节点总数/子项数/深度有预算；未展开的目录与未入选小文件
 *     精确计入父节点的 restSize/restCount，保证每层 children + rest == 节点总值；
 *   - 结果集总行数 <= fullFileLimit（默认 400）时，每目录直接保留全部直属文件，不截 Top10，
 *     小结果集可完整呈现在嵌套图里。
 */
#include <algorithm>
#include <cstdint>
#include <functional>
#include <queue>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xunjieso.h"

namespace xjs_plugin {

struct ResultDirTreeOptions {
    int maxNodes = 2400;      /* 输出节点总预算（含文件节点；<=0 用默认 2400） */
    int maxChildren = 16;     /* 每个目录最多展开的子项数（<=0 用默认 16） */
    int maxDepth = 10;        /* 最多展开的目录深度（<=0 用默认 10） */
    int fullFileLimit = 400;  /* 结果行数 <= 此值：每目录保留全部直属文件；0 = 关闭 */
    int total = 0;            /* >0 = 调用方给定的结果行数快照；<=0 时从 result 读取 */
};

struct ResultDirTreeNode {
    bool isFile = false;
    int fileId = -1;
    std::string name;
    std::string folder;       /* 仅目录：完整规范路径 */
    long long size = 0;       /* 目录 = 子树总字节；文件 = 文件大小 */
    long long count = 0;      /* 目录 = 子树文件数 */
    long long restSize = 0;   /* 目录：被折叠/截断的未展开子项总字节 */
    long long restCount = 0;  /* 目录：被折叠/截断的未展开子项文件数 */
    long long mtime = 0;      /* 仅文件：引擎修改时间 */
    std::vector<ResultDirTreeNode> children;
};

struct ResultDirTree {
    long long total = 0;      /* 结果行数（含目录行） */
    long long files = 0;      /* 文件数（跳过目录行） */
    long long sum = 0;        /* 文件总字节 */
    long long dirs = 0;       /* 聚合过程中的目录节点数（含补齐的祖先目录，不含合成根） */
    ResultDirTreeNode root;
};

enum ResultDirTreeStatus {
    XJS_DIR_TREE_OK = 0,
    XJS_DIR_TREE_CANCELED = -1,     /* progress 回调返回非 0（调用方取消） */
    XJS_DIR_TREE_INVALID = -2,      /* result 无效 / 已失效 */
    XJS_DIR_TREE_NO_ENGINE = -3,    /* 引擎句柄为空 */
    XJS_DIR_TREE_READ_FAILED = -4   /* 读取结果行失败且无可回退数据 */
};

/* 目录直属子项（result.dirChildren 公共能力，与目录树同源）：
   用于把树里因预算折叠的 "其余" 真正展开成可辨识、可点击的目录/文件条目，
   任何原生插件与 Lua 脚本都能调用，不限于某个插件。 */
struct ResultDirChildrenOptions {
    std::string folder;   /* 目标目录规范路径（树节点的 folder）；空串 = 合成根的直接一级范围 */
    int offset = 0;       /* 分页起点（0 起） */
    int limit = 2000;     /* 本页最多条数（<=0 默认 2000，上限 20000） */
    int total = 0;        /* >0 = 调用方给定的结果行数快照；<=0 从 result 读取 */
};

struct ResultDirChild {
    bool isFile = false;
    int fileId = -1;
    std::string name;
    std::string folder;   /* 仅目录：完整规范路径 */
    long long size = 0;   /* 目录 = 子目录整棵子树字节；文件 = 文件大小 */
    long long count = 0;  /* 仅目录：子树文件数 */
    long long mtime = 0;  /* 仅文件：修改时间 */
};

struct ResultDirChildren {
    long long total = 0;    /* 结果行数（含目录行） */
    long long files = 0;    /* 目标目录子树内的文件数 */
    long long sum = 0;      /* 目标目录子树总字节 */
    long long count = 0;    /* 直属子项总数（目录 + 文件） */
    long long dirs = 0;     /* 直属子目录数 */
    int offset = 0;
    bool hasMore = false;
    std::vector<ResultDirChild> items;  /* 当前页：按占用降序（同大小目录优先，其次名字） */
};

/* progress 在调用线程同步触发；返回非 0 = 请求取消（函数会收尾并返回 false/CANCELED）。 */
using ResultDirTreeProgress = int (*)(void* user, long long done, long long total);

namespace result_tree_detail {

struct AggItem {
    int id = -1;
    int row = -1;
    long long size = 0;
};

struct FolderAcc {
    long long count = 0;
    long long size = 0;
    AggItem top[10];
    unsigned char topN = 0;
    std::vector<AggItem> all;  /* 仅小结果集全文件模式使用 */
};

inline void KeepTopFixed(AggItem* arr, unsigned char& n, const AggItem& it, unsigned char cap) {
    if (n < cap) {
        arr[n++] = it;
        if (n == cap) {
            std::sort(arr, arr + n, [](const AggItem& a, const AggItem& b) {
                if (a.size != b.size) return a.size > b.size;
                return a.id < b.id;
            });
        }
    } else if (n > 0 && it.size > arr[cap - 1].size) {
        arr[cap - 1] = it;
        for (unsigned char k = cap - 1; k > 0 && arr[k].size > arr[k - 1].size; --k)
            std::swap(arr[k], arr[k - 1]);
    }
}

inline std::string CanonFolder(std::string p) {
    while (p.size() > 1 && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    if (p.empty()) p = "(未知目录)";
    return p;
}

inline bool ParentFolder(const std::string& path, std::string& parent, std::string& name) {
    if (path.empty()) { parent.clear(); name.clear(); return false; }
    if (path == "/") { parent.clear(); name = "/"; return false; }
    const size_t pos = path.find_last_of("\\/");
    if (pos == std::string::npos) {
        parent.clear();
        name = path;
        return false;
    }
    name = path.substr(pos + 1);
    if (name.empty()) { parent.clear(); name = path; return false; }
    parent = path.substr(0, pos);
    while (parent.size() > 1 && (parent.back() == '\\' || parent.back() == '/')) parent.pop_back();
    if (parent.empty()) parent = "/";
    return true;
}

struct RowSlot {
    int id = -1;
    long long size = 0;
    unsigned char isdir = 0;
    std::string folder;
};

struct BatchCtx {
    RowSlot* rows = nullptr;
    int start = 0;
    int n = 0;
};

inline int XJS_CALL RowCb(xjs_engine* eng, xjs_result*, int index, int fileId, void* user) {
    auto* c = static_cast<BatchCtx*>(user);
    if (!c || !c->rows || index < c->start || index >= c->start + c->n) return 0;
    RowSlot& r = c->rows[static_cast<size_t>(index - c->start)];
    r.id = fileId;
    r.isdir = xjs_db_IsDir(eng, fileId) ? 1 : 0;
    r.size = static_cast<long long>(xjs_db_GetFileSize(eng, fileId));
    const char* s = xjs_db_GetParentDirectory(eng, fileId);
    r.folder = s ? s : "";
    return 0;
}

inline bool FetchChunk(xjs_engine* eng, xjs_result* result, int start, int n,
                       std::vector<RowSlot>& out, int* gotOut) {
    *gotOut = 0;
    out.assign(static_cast<size_t>(n), RowSlot{});
    if (n >= 2048) {
        BatchCtx ctx;
        ctx.rows = out.data();
        ctx.start = start;
        ctx.n = n;
        const int called = xjs_result_ParallelForEach(eng, result, 0, &RowCb, &ctx, start, n);
        if (called == n) {
            *gotOut = n;
            return true;
        }
    }
    std::vector<int> ids(static_cast<size_t>(n));
    const int got = xjs_result_CopyFileIdsByRange(result, start, ids.data(), n);
    if (got <= 0) {
        out.clear();
        return false;
    }
    out.resize(static_cast<size_t>(got));
    for (int j = 0; j < got; ++j) {
        const int fid = ids[static_cast<size_t>(j)];
        RowSlot& r = out[static_cast<size_t>(j)];
        r.id = fid;
        r.isdir = xjs_db_IsDir(eng, fid) ? 1 : 0;
        r.size = static_cast<long long>(xjs_db_GetFileSize(eng, fid));
        const char* s = xjs_db_GetParentDirectory(eng, fid);
        r.folder = s ? s : "";
    }
    *gotOut = got;
    return true;
}

} // namespace result_tree_detail

inline bool BuildResultDirTree(xjs_engine* eng, xjs_result* result,
                               const ResultDirTreeOptions& inOpts, ResultDirTree* out,
                               ResultDirTreeProgress progress = nullptr, void* progressUser = nullptr,
                               int* statusOut = nullptr) {
    using namespace result_tree_detail;
    auto fail = [&](int status) -> bool {
        if (statusOut) *statusOut = status;
        return false;
    };
    if (statusOut) *statusOut = XJS_DIR_TREE_OK;
    if (!out) return fail(XJS_DIR_TREE_INVALID);
    *out = ResultDirTree{};
    if (!eng) return fail(XJS_DIR_TREE_NO_ENGINE);
    if (!result || !xjs_result_IsEffective(result)) return fail(XJS_DIR_TREE_INVALID);

    ResultDirTreeOptions opts = inOpts;
    if (opts.maxNodes <= 0) opts.maxNodes = 2400;
    if (opts.maxNodes > 200000) opts.maxNodes = 200000;
    if (opts.maxChildren <= 0) opts.maxChildren = 16;
    if (opts.maxChildren > 10000) opts.maxChildren = 10000;
    if (opts.maxDepth <= 0) opts.maxDepth = 10;
    if (opts.maxDepth > 64) opts.maxDepth = 64;
    if (opts.fullFileLimit < 0) opts.fullFileLimit = 0;

    const int totalRows = opts.total > 0 ? opts.total : xjs_result_GetCount(result);
    const long long total = totalRows > 0 ? static_cast<long long>(totalRows) : 0;
    const bool wantAllFiles = opts.fullFileLimit > 0 && total > 0 && total <= opts.fullFileLimit;

    std::unordered_map<std::string, FolderAcc> folderMap;
    long long filesN = 0, sum = 0;
    int scanned = 0;
    bool scanOk = true;
    const int kChunk = 65536;
    std::vector<RowSlot> rows;
    while (scanned < totalRows) {
        int n = totalRows - scanned;
        if (n > kChunk) n = kChunk;
        int got = 0;
        if (!FetchChunk(eng, result, scanned, n, rows, &got) || got <= 0) {
            scanOk = false;
            break;
        }
        for (int j = 0; j < got; ++j) {
            const RowSlot& r = rows[static_cast<size_t>(j)];
            if (r.isdir) continue;
            ++filesN;
            sum += r.size;
            std::string dir = r.folder.empty() ? "(未知目录)" : r.folder;
            FolderAcc& g = folderMap[dir];
            ++g.count;
            g.size += r.size;
            const AggItem item{ r.id, scanned + j, r.size };
            if (wantAllFiles) g.all.push_back(item);
            else KeepTopFixed(g.top, g.topN, item, 10);
        }
        scanned += got;
        if (progress && progress(progressUser, scanned, total) != 0) return fail(XJS_DIR_TREE_CANCELED);
        if (got < n) break;
    }
    if (totalRows > 0 && scanned <= 0 && !scanOk) return fail(XJS_DIR_TREE_READ_FAILED);
    if (totalRows == 0 && progress && progress(progressUser, 0, 0) != 0)
        return fail(XJS_DIR_TREE_CANCELED);

    auto checkCancel = [&]() -> bool {
        return progress && progress(progressUser, scanned, total) != 0;
    };

    struct TrieNode {
        std::string full;
        std::string name;
        int parent = -2;
        std::vector<int> children;
        long long directSize = 0, directCount = 0;
        AggItem top[10];
        unsigned char topN = 0;
        std::vector<AggItem> all;
        long long subSize = 0, subCount = 0;
    };
    std::vector<TrieNode> nodes;
    nodes.reserve(folderMap.size() + 1024);
    std::unordered_map<std::string, int> pathIndex;
    pathIndex.reserve(folderMap.size() * 2 + 64);
    std::function<int(const std::string&)> ensureNode = [&](const std::string& path) -> int {
        auto it = pathIndex.find(path);
        if (it != pathIndex.end()) return it->second;
        const int idx = static_cast<int>(nodes.size());
        nodes.emplace_back();
        nodes[static_cast<size_t>(idx)].full = path;
        pathIndex.emplace(path, idx);
        std::string par, nm;
        if (ParentFolder(path, par, nm)) {
            nodes[static_cast<size_t>(idx)].name = nm;
            const int pi = ensureNode(par);
            nodes[static_cast<size_t>(idx)].parent = pi;
            nodes[static_cast<size_t>(pi)].children.push_back(idx);
        } else {
            nodes[static_cast<size_t>(idx)].name = nm;
            nodes[static_cast<size_t>(idx)].parent = -1;
        }
        return idx;
    };

    size_t processed = 0;
    for (const auto& kv : folderMap) {
        if ((processed & 4095u) == 0 && processed > 0 && checkCancel()) return fail(XJS_DIR_TREE_CANCELED);
        ++processed;
        const std::string canon = CanonFolder(kv.first);
        const int idx = ensureNode(canon);
        TrieNode& nd = nodes[static_cast<size_t>(idx)];
        nd.directCount += kv.second.count;
        nd.directSize += kv.second.size;
        if (wantAllFiles) {
            nd.all.insert(nd.all.end(), kv.second.all.begin(), kv.second.all.end());
        } else {
            for (unsigned char k = 0; k < kv.second.topN; ++k)
                KeepTopFixed(nd.top, nd.topN, kv.second.top[k], 10);
        }
    }
    std::unordered_map<std::string, FolderAcc>().swap(folderMap);
    std::unordered_map<std::string, int>().swap(pathIndex);

    std::vector<int> roots, order;
    roots.reserve(nodes.size());
    for (int i = 0; i < static_cast<int>(nodes.size()); ++i)
        if (nodes[static_cast<size_t>(i)].parent == -1) roots.push_back(i);
    order.reserve(nodes.size());
    for (size_t i = 0; i < roots.size(); ++i) order.push_back(roots[i]);
    for (size_t k = 0; k < order.size(); ++k) {
        if ((k & 4095u) == 0 && k > 0 && checkCancel()) return fail(XJS_DIR_TREE_CANCELED);
        const int u = order[k];
        for (int c : nodes[static_cast<size_t>(u)].children) order.push_back(c);
    }
    for (size_t k = order.size(); k > 0; --k) {
        if ((k & 4095u) == 0 && checkCancel()) return fail(XJS_DIR_TREE_CANCELED);
        const int u = order[k - 1];
        TrieNode& nd = nodes[static_cast<size_t>(u)];
        long long sz = nd.directSize, cnt = nd.directCount;
        for (int c : nd.children) {
            sz += nodes[static_cast<size_t>(c)].subSize;
            cnt += nodes[static_cast<size_t>(c)].subCount;
        }
        nd.subSize = sz;
        nd.subCount = cnt;
    }

    struct OutNode {
        bool isFile = false;
        int src = -1;
        AggItem item;
        std::vector<int> kids;
        long long restSize = 0, restCount = 0;
        bool expanded = false;
        int depth = 0;
    };
    struct Cand {
        bool isFile = false;
        long long size = 0;
        int src = -1;
        AggItem item;
    };
    std::vector<OutNode> outNodes;
    outNodes.reserve(static_cast<size_t>(opts.maxNodes) + 64);
    outNodes.emplace_back();  /* 合成根节点 */
    std::priority_queue<std::pair<long long, int>> pq;
    auto byCand = [&](const Cand& a, const Cand& b) {
        if (a.size != b.size) return a.size > b.size;
        if (a.isFile != b.isFile) return !a.isFile;  /* 同大小目录优先于文件 */
        if (a.isFile) return a.item.id < b.item.id;
        const std::string& an = nodes[static_cast<size_t>(a.src)].full;
        const std::string& bn = nodes[static_cast<size_t>(b.src)].full;
        return an < bn;
    };
    auto expandDir = [&](int oi) {
        const int src = outNodes[static_cast<size_t>(oi)].src;
        const int depth = outNodes[static_cast<size_t>(oi)].depth;
        std::vector<Cand> cand;
        if (src < 0) {
            cand.reserve(roots.size());
            for (int r : roots) cand.push_back(Cand{ false, nodes[static_cast<size_t>(r)].subSize, r, AggItem{} });
            std::sort(cand.begin(), cand.end(), byCand);
            outNodes[static_cast<size_t>(oi)].restSize = sum;
            outNodes[static_cast<size_t>(oi)].restCount = filesN;
            int take = 0;
            for (const Cand& c : cand) {
                if (take >= opts.maxChildren || static_cast<int>(outNodes.size()) >= opts.maxNodes) break;
                OutNode nn;
                nn.isFile = false;
                nn.src = c.src;
                nn.depth = 1;
                outNodes.push_back(std::move(nn));
                const int ni = static_cast<int>(outNodes.size()) - 1;
                outNodes[static_cast<size_t>(oi)].kids.push_back(ni);
                outNodes[static_cast<size_t>(oi)].restSize -= nodes[static_cast<size_t>(c.src)].subSize;
                outNodes[static_cast<size_t>(oi)].restCount -= nodes[static_cast<size_t>(c.src)].subCount;
                pq.push({ nodes[static_cast<size_t>(c.src)].subSize, ni });
                ++take;
            }
            outNodes[static_cast<size_t>(oi)].expanded = true;
            return;
        }
        TrieNode& nd = nodes[static_cast<size_t>(src)];
        if (depth >= opts.maxDepth) {
            outNodes[static_cast<size_t>(oi)].restSize = nd.subSize;
            outNodes[static_cast<size_t>(oi)].restCount = nd.subCount;
            outNodes[static_cast<size_t>(oi)].expanded = true;
            return;
        }
        if (wantAllFiles) {
            cand.reserve(nd.children.size() + nd.all.size());
            for (const AggItem& it : nd.all) cand.push_back(Cand{ true, it.size, -1, it });
        } else {
            cand.reserve(nd.children.size() + nd.topN);
            for (unsigned char k = 0; k < nd.topN; ++k)
                cand.push_back(Cand{ true, nd.top[k].size, -1, nd.top[k] });
        }
        for (int c : nd.children)
            cand.push_back(Cand{ false, nodes[static_cast<size_t>(c)].subSize, c, AggItem{} });
        std::sort(cand.begin(), cand.end(), byCand);
        outNodes[static_cast<size_t>(oi)].restSize = nd.subSize;
        outNodes[static_cast<size_t>(oi)].restCount = nd.subCount;
        int take = 0;
        for (const Cand& c : cand) {
            if (take >= opts.maxChildren || static_cast<int>(outNodes.size()) >= opts.maxNodes) break;
            OutNode nn;
            nn.isFile = c.isFile;
            nn.src = c.src;
            nn.item = c.item;
            nn.depth = depth + 1;
            outNodes.push_back(std::move(nn));
            const int ni = static_cast<int>(outNodes.size()) - 1;
            outNodes[static_cast<size_t>(oi)].kids.push_back(ni);
            if (c.isFile) {
                outNodes[static_cast<size_t>(oi)].restSize -= c.item.size;
                outNodes[static_cast<size_t>(oi)].restCount -= 1;
            } else {
                outNodes[static_cast<size_t>(oi)].restSize -= nodes[static_cast<size_t>(c.src)].subSize;
                outNodes[static_cast<size_t>(oi)].restCount -= nodes[static_cast<size_t>(c.src)].subCount;
                pq.push({ nodes[static_cast<size_t>(c.src)].subSize, ni });
            }
            ++take;
        }
        outNodes[static_cast<size_t>(oi)].expanded = true;
    };

    expandDir(0);
    int expandedCount = 1;
    while (!pq.empty() && static_cast<int>(outNodes.size()) < opts.maxNodes) {
        if ((expandedCount & 255) == 0 && checkCancel()) return fail(XJS_DIR_TREE_CANCELED);
        const int oi = pq.top().second;
        pq.pop();
        if (!outNodes[static_cast<size_t>(oi)].expanded) {
            expandDir(oi);
            ++expandedCount;
        }
    }

    int filled = 0;
    std::function<bool(int, ResultDirTreeNode&)> fillNode = [&](int oi, ResultDirTreeNode& dst) -> bool {
        if ((filled++ & 127) == 0 && filled > 1 && checkCancel()) return false;
        const OutNode& on = outNodes[static_cast<size_t>(oi)];
        if (on.isFile) {
            dst.isFile = true;
            dst.fileId = on.item.id;
            const char* nm = xjs_db_GetName(eng, on.item.id);
            dst.name = nm ? nm : "";
            dst.size = on.item.size;
            dst.mtime = static_cast<long long>(xjs_db_GetModifyTime(eng, on.item.id));
            return true;
        }
        if (on.src >= 0) {
            const TrieNode& nd = nodes[static_cast<size_t>(on.src)];
            dst.name = nd.name;
            dst.folder = nd.full;
            dst.size = nd.subSize;
            dst.count = nd.subCount;
        } else {
            dst.size = sum;
            dst.count = filesN;
        }
        long long restSize = on.restSize, restCount = on.restCount;
        for (int kid : on.kids) {
            const OutNode& ck = outNodes[static_cast<size_t>(kid)];
            if (ck.isFile || ck.expanded) {
                dst.children.emplace_back();
                if (!fillNode(kid, dst.children.back())) return false;
            } else if (ck.src >= 0) {
                restSize += nodes[static_cast<size_t>(ck.src)].subSize;
                restCount += nodes[static_cast<size_t>(ck.src)].subCount;
            }
        }
        dst.restSize = restSize;
        dst.restCount = restCount;
        return true;
    };
    if (!fillNode(0, out->root)) return fail(XJS_DIR_TREE_CANCELED);

    out->total = total;
    out->files = filesN;
    out->sum = sum;
    out->dirs = static_cast<long long>(nodes.size());
    if (statusOut) *statusOut = XJS_DIR_TREE_OK;
    return true;
}

/* 目录直属子项：全量扫描当前结果集，按目标目录筛选并聚合直属文件/直接子目录，
   返回按占用降序的一页条目（offset/limit 分页）。算法与 BuildResultDirTree 同源：
   跳过目录行、全量不采样、进度回调可取消。 */
inline bool BuildResultDirChildren(xjs_engine* eng, xjs_result* result,
                                   const ResultDirChildrenOptions& inOpts,
                                   ResultDirChildren* out,
                                   ResultDirTreeProgress progress = nullptr,
                                   void* progressUser = nullptr,
                                   int* statusOut = nullptr) {
    using namespace result_tree_detail;
    auto fail = [&](int status) -> bool {
        if (statusOut) *statusOut = status;
        return false;
    };
    if (statusOut) *statusOut = XJS_DIR_TREE_OK;
    if (!out) return fail(XJS_DIR_TREE_INVALID);
    *out = ResultDirChildren{};
    if (!eng) return fail(XJS_DIR_TREE_NO_ENGINE);
    if (!result || !xjs_result_IsEffective(result)) return fail(XJS_DIR_TREE_INVALID);

    const bool wholeRoot = inOpts.folder.empty();
    std::string base;
    if (!wholeRoot) base = CanonFolder(inOpts.folder);
    const size_t baseLen = base.size();
    const bool baseSlash = (!wholeRoot && base == "/");
    const int totalRows = inOpts.total > 0 ? inOpts.total : xjs_result_GetCount(result);
    const long long total = totalRows > 0 ? static_cast<long long>(totalRows) : 0;

    struct DirAgg {
        std::string name;
        long long size = 0;
        long long count = 0;
    };
    std::unordered_map<std::string, DirAgg> dirAgg;
    std::vector<AggItem> directFiles;
    long long filesN = 0, sum = 0;
    int scanned = 0;
    bool scanOk = true;
    const int kChunk = 65536;
    std::vector<RowSlot> rows;
    while (scanned < totalRows) {
        int n = totalRows - scanned;
        if (n > kChunk) n = kChunk;
        int got = 0;
        if (!FetchChunk(eng, result, scanned, n, rows, &got) || got <= 0) {
            scanOk = false;
            break;
        }
        for (int j = 0; j < got; ++j) {
            const RowSlot& r = rows[static_cast<size_t>(j)];
            if (r.isdir) continue;
            const std::string& dir = r.folder;
            size_t dl = dir.size();
            while (dl > 1 && (dir[dl - 1] == '\\' || dir[dl - 1] == '/')) --dl;
            if (wholeRoot) {
                std::string p = dl > 0 ? dir.substr(0, dl) : std::string("(未知目录)");
                std::string par, nm;
                while (ParentFolder(p, par, nm)) p = par;
                DirAgg& g = dirAgg[p];
                if (g.name.empty()) g.name = p;
                g.size += r.size;
                ++g.count;
                ++filesN;
                sum += r.size;
                continue;
            }
            const bool isDirect = dl == baseLen && dir.compare(0, baseLen, base) == 0;
            bool isUnder = false;
            size_t suffixStart = 0;
            if (!isDirect && dl > baseLen && dir.compare(0, baseLen, base) == 0) {
                if (baseSlash) {
                    isUnder = true;
                    suffixStart = 1;
                } else if (dir[baseLen] == '\\' || dir[baseLen] == '/') {
                    isUnder = true;
                    suffixStart = baseLen + 1;
                }
            }
            if (!isDirect && !isUnder) continue;
            ++filesN;
            sum += r.size;
            if (isDirect) {
                directFiles.push_back(AggItem{ r.id, scanned + j, r.size });
                continue;
            }
            size_t childEnd = suffixStart;
            while (childEnd < dl && dir[childEnd] != '\\' && dir[childEnd] != '/') ++childEnd;
            if (childEnd <= suffixStart) continue;
            std::string childFull = dir.substr(0, childEnd);
            DirAgg& g = dirAgg[childFull];
            if (g.name.empty()) {
                std::string par, nm;
                ParentFolder(childFull, par, nm);
                g.name = nm.empty() ? childFull : nm;
            }
            g.size += r.size;
            ++g.count;
        }
        scanned += got;
        if (progress && progress(progressUser, scanned, total) != 0) return fail(XJS_DIR_TREE_CANCELED);
        if (got < n) break;
    }
    if (totalRows > 0 && scanned <= 0 && !scanOk) return fail(XJS_DIR_TREE_READ_FAILED);
    if (totalRows == 0 && progress && progress(progressUser, 0, 0) != 0)
        return fail(XJS_DIR_TREE_CANCELED);

    struct Pending {
        bool isFile = false;
        int id = -1;
        long long size = 0;
        long long count = 0;
        std::string folder;
        std::string name;
    };
    std::vector<Pending> pending;
    pending.reserve(dirAgg.size() + directFiles.size());
    for (const auto& kv : dirAgg) {
        Pending p;
        p.isFile = false;
        p.size = kv.second.size;
        p.count = kv.second.count;
        p.folder = kv.first;
        p.name = kv.second.name;
        pending.push_back(std::move(p));
    }
    for (const AggItem& it : directFiles) {
        Pending p;
        p.isFile = true;
        p.id = it.id;
        p.size = it.size;
        pending.push_back(std::move(p));
    }
    std::sort(pending.begin(), pending.end(), [](const Pending& a, const Pending& b) {
        if (a.size != b.size) return a.size > b.size;
        if (a.isFile != b.isFile) return !a.isFile;
        if (a.isFile) return a.id < b.id;
        if (a.name != b.name) return a.name < b.name;
        return a.folder < b.folder;
    });

    const int limit = inOpts.limit <= 0 ? 2000 : (inOpts.limit > 20000 ? 20000 : inOpts.limit);
    const int offset = inOpts.offset < 0 ? 0 : inOpts.offset;
    const size_t begin = (std::min)(static_cast<size_t>(offset), pending.size());
    const size_t end = (std::min)(begin + static_cast<size_t>(limit), pending.size());
    out->items.reserve(end - begin);
    for (size_t i = begin; i < end; ++i) {
        const Pending& p = pending[i];
        ResultDirChild c;
        c.isFile = p.isFile;
        if (p.isFile) {
            c.fileId = p.id;
            const char* nm = xjs_db_GetName(eng, p.id);
            c.name = nm ? nm : "";
            c.size = p.size;
            c.mtime = static_cast<long long>(xjs_db_GetModifyTime(eng, p.id));
        } else {
            c.name = p.name;
            c.folder = p.folder;
            c.size = p.size;
            c.count = p.count;
        }
        out->items.push_back(std::move(c));
    }
    out->total = total;
    out->files = filesN;
    out->sum = sum;
    out->count = static_cast<long long>(pending.size());
    out->dirs = static_cast<long long>(dirAgg.size());
    out->offset = offset;
    out->hasMore = end < pending.size();
    if (statusOut) *statusOut = XJS_DIR_TREE_OK;
    return true;
}

} // namespace xjs_plugin

#endif  // XJS_RESULT_TREE_H