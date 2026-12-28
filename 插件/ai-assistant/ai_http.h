/*
 * ai_http.h — AI 助手 HTTP 客户端 (Qt Network，三端统一；替代原 WinHTTP)
 *
 * 同步阻塞接口，必须在工作线程调用；内部自建 QEventLoop，取消函数每 50ms 轮询，
 * 因此 UI 线程「停止」只需置原子标志，不再并发关闭句柄。
 */
#ifndef AI_HTTP_H
#define AI_HTTP_H

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

struct AiHttpRequestSpec {
    std::string url;
    std::string method = "GET";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int connectTimeoutMs = 15000;
    int timeoutMs = 20000;
    size_t maxBodyBytes = 8 * 1024 * 1024;
    bool allowRedirect = true;
    bool trySystemProxy = true;
};

struct AiHttpResponse {
    bool gotResponse = false;   /* 收到 HTTP 状态行 (含 4xx/5xx) */
    bool cancelled = false;     /* 调用方取消 */
    bool truncated = false;     /* 响应体超过 maxBodyBytes 被截断 */
    unsigned long status = 0;
    std::string body;
    std::string location;
    std::string retryAfter;
    std::string error;          /* 传输失败原因 (未收到响应时) */
};

/* 非流式请求 (GET/POST)。失败返回 false，*resp 中 cancelled/error 有值。 */
bool AiHttpPerform(const AiHttpRequestSpec& spec, AiHttpResponse* resp,
                   const std::function<bool()>& cancelled = {});

/* 流式 POST：回调返回 0 继续、1 成功停止、2 失败停止。非 200 时响应体读入 body。 */
struct AiHttpStreamResult {
    bool gotResponse = false;
    bool cancelled = false;
    bool finishedOk = false;    /* 200 且流正常结束 / 回调返回 1 */
    int callbackStop = 0;       /* 回调主动停止码 (0/1/2) */
    unsigned long status = 0;
    bool truncated = false;
    std::string body;           /* 非 200 错误响应体 */
    std::string location;
    std::string retryAfter;
    std::string error;
};

typedef std::function<int(const char*, size_t)> AiHttpDataFn;

AiHttpStreamResult AiHttpPostStream(const AiHttpRequestSpec& spec,
                                    const std::function<bool()>& cancelled,
                                    const AiHttpDataFn& onData);

#endif /* AI_HTTP_H */