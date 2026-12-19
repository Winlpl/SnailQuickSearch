#pragma once
#include <string>
#include <vector>

/* 原句 + 样本叶子名（≤20）+ 计数 → 契约 JSON（宽字符）。
   纯解析零 Windows 依赖；带独立 main 可连编跑穷举。
   词表唯一事实源 = 工程口径\batch-rename一句话提示词.md §8。 */
std::wstring BrNlParse(const std::wstring& 原句,
                       const std::vector<std::wstring>& 样本,
                       int 文件数, int 文件夹数);
