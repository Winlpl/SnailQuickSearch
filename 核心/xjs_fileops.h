#pragma once
/*
 * xjs_fileops.h — 文件系统操作（跨平台窄口）
 *
 * 【口径】只在平台层暴露"结果分类"，Windows 的 GetLastError 不向窗口类泄漏；
 *        行内重命名提交与 Ctrl+Z 撤销共用这一份，别在 UI 里各拼一套错误码分支。
 */
#include <QString>

namespace xjs {

/* 改名失败分类：与参照宿主 XjsRenameErrText 的三档一致，其余回带平台代码 */
enum class RenameFailure {
    None,
    Exists,
    AccessDenied,
    Busy,
    Other,
};

struct RenameResult {
    RenameFailure failure = RenameFailure::None;
    int code = 0;
    bool ok() const { return failure == RenameFailure::None; }
};

/* 同卷改名：成功返回 None；失败按 Exists/AccessDenied/Busy/Other 分类，
   code 为平台原始错误码（Windows GetLastError / Qt FileError），仅供通用文案。 */
RenameResult RenamePath(const QString& from, const QString& to);

} // namespace xjs
