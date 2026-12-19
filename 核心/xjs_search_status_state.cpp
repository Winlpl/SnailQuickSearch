#include "xjs_search_status_state.h"

#include <QtGlobal>

namespace xjs {

void SearchStatusState::SetSearchProgress(int scanned, int total, int found) {
    m_progressScanned = qMax(0, scanned);
    m_progressTotal = qMax(0, total);
    m_progressFound = qMax(0, found);
}

}   // namespace xjs
