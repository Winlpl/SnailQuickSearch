#pragma once
/*
 * xjs_preview_takeover.h — 预览插件接管：当前 fileId 与请求世代
 *
 * 【为什么单独成类】换文件才领新世代，插件交付必须同时对上本窗世代与搜索窗
 *   的 requestId；把 fileId/req 绑在一起，避免“换了文件却忘清 req”的错配。
 *
 * 【边界】不碰插件、不碰搜索窗、不重绘；只记 fileId 与 requestId。
 */
namespace xjs {

class PreviewTakeover {
public:
    void Reset();
    /* 文件变了才需要重开一轮：清 req 并返回 true；同一文件返回 false。 */
    bool BeginFile(int fileId);
    void SetRequest(int requestId);
    void ClearRequest();

    int File() const { return m_file; }
    int Request() const { return m_request; }
    bool Matches(int requestId) const { return requestId == m_request; }

private:
    int m_file = -1;
    int m_request = 0;
};

}   // namespace xjs
