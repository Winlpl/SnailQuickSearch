#include "xjs_nl_crt.h"
/* xjs_nl_ai_regex.cpp — 低层正则语法实现（见 xjs_nl_ai_regex.h）。
 * 纯函数搬家：这里的每个字节都和原 XjsAiLitEsc / XjsAiReAtHead / XjsAiReAtTail /
 * XjsAiNegateRe / XjsAiMergeForbidden 相同，改行为请先看头注的方言约束。 */
#include "xjs_nl_ai_regex.h"

std::wstring XjsAiRegexGen::Escape(const std::wstring& s) {
    static const wchar_t* const META = L"\\.^$|?*+()[]{}";
    std::wstring r;
    r.reserve(s.size() + 8);
    for (wchar_t c : s) {
        if (wcschr(META, c)) r += L'\\';
        r += c;
    }
    return r;
}

std::wstring XjsAiRegexGen::AtHead(std::wstring re) {
    if (!re.empty() && re.front() == L'^') return re;
    return L"^" + re;
}

std::wstring XjsAiRegexGen::AtTail(std::wstring re) {
    if (!re.empty() && re.back() == L'$') return re;
    return re + L"$";
}

std::wstring XjsAiRegexGen::Negate(const std::wstring& re) {
    const bool anchored = re.size() > 1 && re[0] == L'^';
    /* 交替包组、.* 放组外：裸拼 .*A|B 的 | 优先级最低，B 只在串首被前瞻查到。 */
    if (anchored) return L"^(?!(?:" + re.substr(1) + L"))";
    return L"^(?!(?:.*(?:" + re + L")))";
}

std::wstring XjsAiRegexGen::MergeForbidden(const std::vector<std::wstring>& bodies) {
    std::wstring cls;
    for (const auto& b : bodies)
        if (cls.find(b) == std::wstring::npos) cls += b;
    return L"^[^" + cls + L"]*$";
}

bool XjsAiRegexGen::EitherEquality(const std::wstring& value, bool stemFirst, std::wstring* re) {
    if (!re || value.empty() || value.size() > 40) return false;
    /* 主名天然不能含点：`主文件名或扩展名是tar.gz` 的主名侧无解，整句交回红字，
       不偷偷退化成只认扩展名。完整文件名侧允许带点。 */
    if (stemFirst && value.find(L'.') != std::wstring::npos) return false;
    const std::wstring v = Escape(value);
    if (stemFirst) {
        /* 主名侧：无扩展名的 `V`、`V.任意扩展名`；扩展名侧允许空主名/主名带点（`a.b.txt`）。 */
        *re = L"^(?:" + v + L"(?:\\.[^.]+)?|.*\\." + v + L")$";
    } else {
        *re = L"^(?:" + v + L"|.*\\." + v + L")$";
    }
    return true;
}
