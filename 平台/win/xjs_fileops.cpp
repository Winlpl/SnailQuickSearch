#include "xjs_fileops.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <string>
#endif

namespace xjs {

#ifdef Q_OS_WIN
RenameResult RenamePath(const QString& from, const QString& to) {
    if (from.isEmpty() || to.isEmpty()) return { RenameFailure::Other, 0 };
    std::wstring fromW = from.toStdWString();
    std::wstring toW = to.toStdWString();
    if (MoveFileW(fromW.c_str(), toW.c_str())) return {};
    const DWORD err = GetLastError();
    switch (err) {
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return { RenameFailure::Exists, int(err) };
    case ERROR_ACCESS_DENIED:
        return { RenameFailure::AccessDenied, int(err) };
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return { RenameFailure::Busy, int(err) };
    default:
        return { RenameFailure::Other, int(err) };
    }
}
#else
RenameResult RenamePath(const QString&, const QString&) {
    return { RenameFailure::Other, 0 };
}
#endif

} // namespace xjs
