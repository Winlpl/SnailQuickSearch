#include "xjs_fileops.h"

#include <QFile>
#include <QFileInfo>

namespace xjs {

RenameResult RenamePath(const QString& from, const QString& to) {
    if (from.isEmpty() || to.isEmpty()) return { RenameFailure::Other, 0 };
    QFile f(from);
    if (f.rename(to)) return {};
    const int code = int(f.error());
    if (QFileInfo::exists(to)) return { RenameFailure::Exists, code };
    switch (f.error()) {
    case QFileDevice::PermissionsError:
        return { RenameFailure::AccessDenied, code };
    case QFileDevice::RenameError:
        return { RenameFailure::Exists, code };
    case QFileDevice::ResourceError:
    case QFileDevice::OpenError:
        return { RenameFailure::Busy, code };
    default:
        return { RenameFailure::Other, code };
    }
}

} // namespace xjs
