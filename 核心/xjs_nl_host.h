#pragma once
/*
 * xjs_nl_host.h — 自然语言模块的 Qt 宿主侧适配：维度闸门、值 → 查询片段、整句 → 条件。
 *
 * 与参照 `核心/xjs_hosted.cpp::XjsHostedDimTagMake / XjsNlSentenceParse` 同职：
 *   - 值 → 查询片段只调 `核心/自然语言/` 的叶子解析器，界面层不再自己写一套 SQL；
 *   - 整句 → 条件只调 `XjsNlAiSplit`，界面 `ExpandSentenceTag` 与插件 `nl.sentence` 共用这一份。
 * 纯逻辑：不碰 QWidget / QPainter / 窗口状态；引擎能力（字段开没开、路径在不在库里）经探针注入。
 */
#include <functional>
#include <string>
#include <vector>

#include "自然语言/xjs_nl.h"

/* 一颗待上链的条件（对应参照 XjsHostedTag 的执行字段；UI 专属字段留在界面层） */
struct XjsNlTagSpec {
    int dim = 0;                 /* XQD_*（自然语言档号；界面层再映射成 TagDim） */
    std::wstring value;
    int match = -1;              /* -1 跟随窗口 / 0 通配 / 1 正则 */
    int target = -1;             /* -1 没钉 / 0 自动 / 1 路径 / 2 完整文件名 / 3 主文件名 / 4 扩展名 */
    int sort = -1;               /* 统计档：-1 不排 / 0 多的在前 / 1 少的在前 */
    bool fieldOff = false;       /* 条件成立但依赖的索引字段没开 */
    bool lit = true;             /* 是不是可入链的条件（一句话胶囊本身恒 false） */
    int litMode = 0;             /* XMODE_* */
    std::wstring litWord;        /* 执行词：完整 SELECT / 关键词 / Lua 脚本；空 = 不入链 */
    int asc = -1;                /* 排序档：0 降序 / 1 升序 */
    /* 仅上屏用：SQL 档的 top-N 说法的友好显示（值仍是完整 SQL，执行不读这两个字段） */
    std::wstring display;
    std::wstring displayLabel;
};

struct XjsNlSentenceInfo {
    bool parseOk = false;
    std::wstring err;            /* 最长可解析前缀之后的尾段（失败时） */
    int errKind = 0;             /* XJS_AIERR_* */
    std::wstring fieldErr;       /* 字段没开时的档名 */
    std::wstring errText;        /* 界面直接显示的失败文本 */
    std::vector<XjsNlTagSpec> tags;
};

/* 引擎探针：平台层在引擎就绪后注入；未注入 = 字段都开、路径不探测（与参照"探针 NULL"同义） */
using XjsNlFieldProbe = std::function<bool(const wchar_t* field)>;
using XjsNlPathProbe = std::function<int(const wchar_t* path)>;   /* 0 不存在 / 1 目录 / 2 文件 / 负=问不了 */
using XjsNlFolderProbe = std::function<bool(const std::wstring& canon, std::wstring* path)>;
void XjsNlHostSetProbes(XjsNlFieldProbe field, XjsNlPathProbe path, XjsNlFolderProbe folder);
/* 可排序字段表（参照 XjsSortFieldList = 引擎 xjs_result_GetAllSortFieldArray + 扩展名）。
   @排序 的值只认这张表：索引里没开的可选列（创建时间/访问时间/文件属性…）不在表里 = 读不懂，
   与“字段没开”同一条路（红字 + 不入链），不许拼一条按恒 0 列排序的死 SQL。
   未注入 / 从没答过 = 空表 = 问不了，“@排序”按认不出处理（照抄参照 `names.empty() → false`）。 */
using XjsNlSortFieldsProbe = std::function<std::vector<std::wstring>()>;
void XjsNlHostSetSortFieldsProbe(XjsNlSortFieldsProbe probe);
/* 平台层实现：引擎就绪后装一次（字段开没开 / 路径在不在索引里 / 系统文件夹规范名）。
   非 UI 线程调拆句时：路径探针答"问不了"，字段用最近一次 UI 线程读到的快照。 */
void XjsNlInstallEngineProbes();
/* 系统常用文件夹的界面候选值（规范名 → 本机路径；Windows 回收站为 ?:\$RECYCLE.BIN） */
std::wstring XjsNlSysFolderUiPathW(const std::wstring& canon);

/* 分类词典（Filter.json 的分类名）与"分类 → 后缀清单"：宿主启动/词典重载时递进来。
   不递 = 参照同款内置默认名。 */
void XjsNlHostSetTypeNames(std::vector<std::wstring> names);
std::vector<std::wstring> XjsNlHostTypeNames();   /* 按值：插件线程可能与词典重载并发 */
std::vector<std::wstring> XjsNlHostTypeExts(const std::wstring& name);   /* 空 = 不按后缀，按 FileType */

/* 一句话触发词典（Config/一句话词典/*.json）：宿主启动/重载时递进来，拆句器与插件共用。
   不递 = 无词典（与参照空词典同义）；重载递增 memo 代次。 */
void XjsNlHostSetDict(std::vector<XjsNlAiDictItem> items);
/* 正则胶囊收口态反查友好名：锁内直接读当前词典，避免每帧按值拷贝整份词典 */
bool XjsNlAiRegexNameOfHost(int dim, const std::wstring& value, std::wstring* name);

/* 参照 XjsDimAvailable：这一维查的列在不在索引里 */
bool XjsNlDimAvailable(int xqdDim);

/* 参照 XjsHostedDimTagMake：值 → 执行词。t 的 match/target/sort 原样保留（与参照同一条坑：按值传） */
void XjsNlTagMake(XjsNlTagSpec& t, int xqdDim, std::wstring value);

/* 统计档的统计列排序钉（参照 XjsHostedStageSort） */
bool XjsNlTagSortColumn(const XjsNlTagSpec& t, std::wstring* col, int* asc);

/* 包含/统计 → Lua 过滤脚本（参照 xjs_lua_cond.cpp；实现在 xjs_nl_lua.cpp）。
   只编译"每个…/有 N 个…"这一族受控语法，不执行用户任意脚本；失败回空。 */
std::wstring XjsNlContainLua(const std::wstring& raw);
std::wstring XjsNlStatLua(const std::wstring& raw);
/* 包含/统计编成的脚本读了哪个**可选索引列**（db.size / db.rating / db.attr / db.ctime / db.mtime /
   db.atime）：回表里第一个用到的字段名（静态字面量），没读可选列 = nullptr。宿主两处共用这一份：
   TagMake 判 fieldOff（列没开 = 这条件不可执行）、界面 TagFieldName 供 ∨ 过滤与“字段未开启”文案。
   （参照没有这道闸：`@统计:文件总大小` 在 Size 没开时是绿字 + “0 B”，这里按“很多字段都可能没建”补齐） */
const wchar_t* XjsNlLuaFieldDep(const std::wstring& lua);

/* 整句 → 条件（参照 XjsNlSentenceParse；界面与插件共用） */
bool XjsNlSentenceParse(const std::wstring& text, XjsNlSentenceInfo* out);

/* 插件 nl.sentence 回包（参照 XjsNlSentenceJsonUtf8；任意线程可调） */
std::string XjsNlSentenceJsonUtf8(const std::wstring& input);

/* 档号映射：XQD_* ↔ 界面 TagDim（数值表，两套编号只此一处换算） */
int XjsNlTagDimOfXqd(int xqdDim);
int XjsNlXqdOfTagDim(int tagDim);

/* 错误种类 → 稳定短名/说明（与参照 kAiErrSays 同一张表） */
const wchar_t* XjsNlErrName(int kind);
const wchar_t* XjsNlErrDesc(int kind);
