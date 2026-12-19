#include "xjs_search_run_state.h"

namespace xjs {

void SearchRunState::Invalidate()
{
    m_valid = false;
    m_running = false;
}

void SearchRunState::StopRunning()
{
    m_running = false;
}

void SearchRunState::Begin(int fingerprint, const QString& key)
{
    m_fingerprint = fingerprint;
    m_lastKey = key;
    m_valid = true;
    m_running = true;
}

void SearchRunState::BeginLua(int fingerprint)
{
    m_fingerprint = fingerprint;
    m_running = true;
}

void SearchRunState::Finish()
{
    m_running = false;
}

void SearchRunState::BlockOnField()
{
    m_running = false;
    m_valid = false;
    m_fieldBlocked = true;
    m_fingerprint = -1;
}

void SearchRunState::ClearFieldBlock()
{
    m_fieldBlocked = false;
}

ScanWatchState::Step ScanWatchState::Observe(bool scanning)
{
    if (scanning) {
        m_seen = true;
        m_wait = 0;
        return Step::Scanning;
    }
    if (!m_seen) {
        /* ScanPath 已提交但枚举线程尚未开跑，或小目录在首拍前就扫完：等 5 拍再收。 */
        if (++m_wait < 5) return Step::WaitNoScan;
        m_wait = 0;
        return Step::StartSearch;
    }
    m_seen = false;
    return Step::StartSearch;
}

void ScanWatchState::NoteScanning(bool scanning)
{
    if (!scanning) return;
    m_seen = true;
    m_wait = 0;
}

}   // namespace xjs
