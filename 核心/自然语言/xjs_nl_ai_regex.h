/* xjs_nl_ai_regex.h — @一句话拆句器的正则生成低层语法与结果类型。
 *
 * 第 1 批只收“怎么拼正则”这一层：字面量转义、首尾锚、整体取反、禁字符集合成。
 * 特征优先级、dim/pin/target 的判定仍留在各域文件；等低层稳定后，下一批再把
 * 形状族搬进 XjsAiRegexGen 的 TryBuild。旧自由函数（XjsAiLitEsc / XjsAiReAtHead /
 * XjsAiReAtTail / XjsAiNegateRe / XjsAiMergeForbidden）保留为薄包装，调用点不动。
 *
 * 纪律：本类无状态，不持有跨子句上下文；正则方言按引擎 PCRE2 口径，别在这里
 * 偷换成 std::regex 语义。 */
#pragma once
#include "xjs_nl.h"
#include <string>
#include <vector>

/* 一条名称/内容正则条件的结果：值 + 匹配方式 + 匹配目标。
 * target 跟结果一起返回，调用点不再手工补 XJT_STEM / XJT_EXT / XJT_FULLNAME；
 * XJT_UNSET = 这句话没说，交给宿主按正则形状判默认目标。 */
struct XjsAiPattern {
    std::wstring value;
    int pin = -1;              /* XMODE_*；-1 = 跟随窗口/该档默认 */
    int target = XJT_UNSET;    /* XjsDimTarget；-1 = 没说 */

    bool Empty() const { return value.empty(); }

    /* 结果 → 条件。dim 由调用方给（同一形状可服务 NAME/CONTENT 两档），
       其余字段原样带过去，避免每个出口各写一遍 c.value/c.pin/c.target。 */
    XjsNlAiCond ToCond(int dim) const {
        XjsNlAiCond c;
        c.dim = dim;
        c.value = value;
        c.pin = pin;
        c.target = target;
        return c;
    }
};

/* TryBuild 的结果种类：扩展名长度/扩展名说法/形状/两数量。
   扩展名说法不是名字正则，单独走 extValue；扩展名长度虽也是正则，但不挂尾缀，
   所以不能和 SHAPE 合并成同一种返回。 */
enum XjsAiBuildKind {
    XAB_NONE = 0,
    XAB_EXT_LENGTH,
    XAB_EXT_PHRASE,
    XAB_SHAPE,
    XAB_PAIR
};

struct XjsAiBuildResult {
    XjsAiBuildKind kind = XAB_NONE;
    XjsAiPattern first;
    XjsAiPattern second;
    std::wstring extValue;
};

/* 无状态正则生成器：只做“输入片段 → 输出片段”，不判断哪个特征先匹配，
 * 也不入队条件。构造禁用，全部静态调用。 */
class XjsAiRegexGen {
public:
    XjsAiRegexGen() = delete;

    /* 用户原文当字面量：PCRE 元字符逐个反斜杠转义。
       只用于“原文就是字面量”的出口；已组合好的正则（[0-9]+ / \p{sc:Han} / (?:A|B)）
       不能再过这一道，否则会把特征打瘸。 */
    static std::wstring Escape(const std::wstring& literal);

    /* 首/尾锚：已经带 ^ / $ 时不重复补。 */
    static std::wstring AtHead(std::wstring re);
    static std::wstring AtTail(std::wstring re);

    /* 整体取反（PCRE2 前瞻）：
       ^[0-9]      → ^(?![0-9])
       ^[0-9]{8}$  → ^(?![0-9]{8}$)
       \p{sc:Han}  → ^(?!.*\p{sc:Han})
       交替必须包进 (?:…)，且 .* 放在组外。 */
    static std::wstring Negate(const std::wstring& re);

    /* 多条“不含 X”合成一颗取反类：^[^<并集>]*$。
       按出现顺序拼、重复字符集只留一份。 */
    static std::wstring MergeForbidden(const std::vector<std::wstring>& bodies);

    /* 两段等值并集：主文件名/文件名 == V，或 扩展名 == V。
       stemFirst=true  = 主文件名侧（V 或 V.任意扩展名）∪ 扩展名侧（任意主名 + .V）；
       stemFirst=false = 完整文件名侧（V）∪ 扩展名侧（任意主名 + .V）。
       值里的 PCRE 元字符先转义；主文件名侧的值带点则无解（主名不能含点），回 false。
       结果是一颗完整文件名正则，调用方钉 XJT_FULLNAME。 */
    static bool EitherEquality(const std::wstring& value, bool stemFirst, std::wstring* re);

    /* ---- 形状族单一入口（第 2 批）----
       位置 / 双锚字面量 / 边缘集合 / 符号数量 / 重复 / 单字符 / 全字符 / 组成 / 顺序 /
       英文词（仅非包含关系）按固定优先级试一遍；命中即填 value + pin=正则。
       调用方只负责入队与 pushExt，不再自己排这一长串 if。 */
    static bool TryShape(const std::wstring& body, bool containsRel, XjsAiPattern* pattern);

    /* 否定形状：数量 / 全字符 / 组成 / 单字符先出正面形状，再整体取反。
       与正面形状共用同一套编译器，避免“不是两位字母”退化成字面量。 */
    static bool TryNegatedShape(const std::wstring& body, XjsAiPattern* pattern);

    /* “一个下划线和一个点”这类两数量连说：一次返回两条形状。 */
    static bool TryCountPair(const std::wstring& body, XjsAiPattern* first, XjsAiPattern* second);

    /* ---- 长度 / 扩展名 / 名称短语族（第 3 批）----
       先搬家保留原签名：函数体仍在 namefeat.cpp，复用该文件的字符词表与校验助手。
       调用方拿到 re 后再按档位补 dim/pin/target；下一批再收成 TryBuild。 */
    static bool ExtLength(const std::wstring& body, std::wstring* re);
    static bool ExtPhrase(const std::wstring& body, bool containsRel, std::wstring* value);
    static bool NameLength(const std::wstring& body, std::wstring* re);
    static bool NameLengthAny(const std::wstring& body, std::wstring* re);
    static bool NamePhrase(const std::wstring& in, std::wstring* re);

    /* 主生成链单一入口：扩展名长度 → 扩展名说法 → 两数量 → 形状。
       这是 XjsAiTextFeatures 进否定词之前的那一段固定优先级；命中后调用方只按
       kind 入队（扩展名长度不挂 pushExt，扩展名说法挂 EXT 颗，其余挂名字颗）。 */
    static bool TryBuild(const std::wstring& body, bool containsRel, XjsAiBuildResult* result);
};
