#pragma once

/* URL 文件动作参数（run= / reveal= / props=）的纯校验：
   只做“这条路径能不能交给系统动作”的判定，不碰窗口、不执行任何 Shell 调用。
   口径与参照实现 xjs_url.cpp 的 UrlAbsPath / UrlExecExtension 同一套。 */

#include <QList>
#include <QString>
#include <QStringList>

namespace xjs::url {

/* 剥控制字符、去首尾 ASCII 空白后，只收绝对路径：
   Windows 盘符式 "X:\…" / "X:/…" 与 UNC 归一为 '\'；macOS/Linux 接受以 '/' 开头的
   POSIX 绝对路径并保留反斜杠。不含通配符 * ?，长度不超过 4000 个 UTF-16 单元。
   不合口径返回空串 = 该动作不执行（调用方不得再猜一个路径出来）。 */
QString AbsoluteFilePath(const QString& value);

/* 可执行 / 脚本 / 宏文档 / 挂载载体类扩展名（exe、bat、ps1、lnk、iso、docm…）。
   判定前先剥路径尾部的点与空格（Win32 规范化会把 "evil.bat." 当成 "evil.bat"），
   扩展名大小写不敏感。true = URL 协议必须硬拒，连确认框都不该弹。 */
bool IsExecutableFilePath(const QString& path);

/* force=<项[,项..]|all>：new 命中已存在窗口（同名存活窗复用 / 同档案重建）时，配置类参数
   默认全部忽略，只有名单内的项才允许覆写。项名与参照 XjsUrlForce 同一套（sort/order 同位，
   filter/cat 同位）；hotkey 与十一项匹配设置同样有位，名单不漂移。 */
enum ForceBit : unsigned {
    ForceMode = 1u << 0,        ForceView = 1u << 1,       ForcePreview = 1u << 2,
    ForceZoom = 1u << 3,        ForceSkin = 1u << 4,       ForcePos = 1u << 5,
    ForceSize = 1u << 6,        ForceCfg = 1u << 7,        ForceScope = 1u << 8,
    ForceSort = 1u << 9,        ForceFilter = 1u << 10,    ForceHotkey = 1u << 11,
    ForcePinyinFull = 1u << 12, ForcePinyinInitial = 1u << 13,
    ForcePinyinExact = 1u << 14, ForceWildStar = 1u << 15, ForceWildQ = 1u << 16,
    ForceFullWidth = 1u << 17,  ForceCaseSensitive = 1u << 18,
    ForceEmptyAll = 1u << 19,   ForceHomophone = 1u << 20, ForceSimpTrad = 1u << 21,
    ForceEngAbbrev = 1u << 22
};

struct ForceSpec {
    unsigned mask = 0;
    bool all = false;
    QStringList unknown;   /* 名单外的原样项名，交调用方回执 */
};

/* 按参照 UrlParse 的 force 分支切项：分隔符 , ; 、 |，丢弃 <=空格 的字符，项名小写归一。
   空值 = 空名单；all 与其它项可同时出现（all 覆盖一切）。 */
ForceSpec ParseForce(const QString& value);

/* 与参照 UrlApply 的 allow() 同义：全新窗口（existed=false）不受闸；
   已存在窗口只认 all 或对应位。 */
bool ForceAllows(const ForceSpec& spec, unsigned bit, bool existed);

/* scope= 的搜索范围条目：path 已过 AbsoluteFilePath（绝对路径、无通配符、斜杠归一），
   recursive=false 表示只搜本层。 */
struct ScopeEntry {
    QString path;
    bool recursive = true;
};

struct ScopeSpec {
    QList<ScopeEntry> entries;
    /* 非空 = 这个 scope 值读不懂（坏 JSON / 顶层结构不对 / 没有一条绝对路径）。
       空值本身不算错（调用方只看非空 scope）；有 entries 时 error 恒为空。 */
    QString error;
};

/* 参照 UrlParseScopeJson：支持 ["路径",..]、[{"p":路径,"rec":bool},..]，
   以及 {"搜索范围":[..]} / {"范围":[..]} / {"scope":[..]} 包裹；键名兼容
   p|path|路径|word、rec|recursive|递归|递归子目录。rec 接受 bool / 数字 / "false" 等。
   不是 JSON 时按单条绝对路径容错（`scope=D:\电影` 这种手写最常见）。
   只收 AbsoluteFilePath 能通过的路径；解析失败或一条都没有 = entries 空 + error 非空。 */
ScopeSpec ParseScope(const QString& value);

} // namespace xjs::url
