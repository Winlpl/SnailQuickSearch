#include "xjs_delete_landing.h"

namespace xjs {

void DeleteLandingState::Arm(int row, int oldCount, int oldFileId, qint64 nowMs) {
    m_pending = true;
    m_row = row;
    m_oldCount = oldCount;
    m_oldFileId = oldFileId;
    m_tick = nowMs;
}

}   // namespace xjs
