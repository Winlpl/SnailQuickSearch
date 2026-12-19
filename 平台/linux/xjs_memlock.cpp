#include "xjs_memlock.h"

namespace xjs {

/* Linux/macOS 没有“给账户授予锁定内存页”的同款系统级权限模型：开关置灰。 */
int MemLockQuery() { return MemLockNever; }
bool MemLockApply(bool) { return false; }
bool MemLockSupported() { return false; }

} // namespace xjs
