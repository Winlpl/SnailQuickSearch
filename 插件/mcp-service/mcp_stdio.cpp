/*
 * mcp_stdio.cpp — 插件「MCP 服务」的 stdio 桥 (独立小程序 mcp-stdio.exe)
 * ============================================================================
 * 为什么要它: MCP 服务本体在蜗牛快搜进程里 (插件), 只能听 127.0.0.1 的 HTTP;
 * 而**很多桌面客户端只支持 stdio** (自己 spawn 一个子进程, 用换行分隔的 JSON-RPC 对话)。
 * 这个桥就是那层"翻译": 标准输入读一行 JSON-RPC → POST 到本机 /mcp → 把响应原样写回标准输出。
 * 它不含任何业务逻辑 —— 工具清单、闸门、开关全在插件那侧, 两条投递路共用同一份实现。
 * **全双工**: 请求串行排队 (回包顺序不乱), 通知由读 stdin 那条线程直接发出去 —— 否则
 * notifications/cancelled 会堵在一条正在跑长查询的 tools/call 后面, 等发到了查询也结束了, 取消等于没做。
 *
 * 用法 (客户端配置里的 command 填这个程序):
 *   mcp-stdio [--port 17624 | --url http://127.0.0.1:17624/mcp] [--token 访问令牌]
 *   --token 也可以走环境变量 SNAIL_MCP_TOKEN (命令行参数会出现在进程列表里, 要保密的走环境变量)
 *
 * 依赖: Windows 走 WinHTTP；Linux/macOS 走随包的 httplib（同目录头文件），不引外部服务。
 * 与插件同权限同机, 不做代理/PAC (直连回环)。
 * 退出: 标准输入关闭 (客户端收摊) 后把在途请求跑完再退出; 连不上服务不退出, 而是回一条 JSON-RPC 错误让客户端看见
 *       ("点了没反应"是最糟的反馈)。
 */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <io.h>
#include <fcntl.h>
#else
#include "httplib.h"
#endif
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "picojson.h"

#ifdef _WIN32
#pragma comment(lib, "winhttp.lib")
#endif

static std::string g_host = "127.0.0.1";
static int g_port = 17624;
static std::string g_path = "/mcp";
static std::string g_token;

static void ErrLine(const std::string& s)
{
    fputs("[mcp-stdio] ", stderr);
    fputs(s.c_str(), stderr);
    fputc('\n', stderr);
    fflush(stderr);
}

#ifdef _WIN32
static std::wstring U82W(const std::string& s)
{
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
#endif

static void ParseArgs(int argc, char** argv)
{
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if ((a == "--port" || a == "-p") && i + 1 < argc) {
            const int p = atoi(argv[++i]);
            if (p > 0 && p <= 65535) g_port = p;
        } else if ((a == "--url" || a == "-u") && i + 1 < argc) {
            /* http[s]://host[:port][/path] —— 只吃回环地址 (本桥不该变成通往别机的代理) */
            std::string u = argv[++i];
            if (u.rfind("http://", 0) == 0) u = u.substr(7);
            else if (u.rfind("https://", 0) == 0) { ErrLine("只支持 http:// (本服务只听回环, 不加密)"); continue; }
            const size_t slash = u.find('/');
            const std::string authority = slash == std::string::npos ? u : u.substr(0, slash);
            g_path = slash == std::string::npos ? "/mcp" : u.substr(slash);
            const size_t colon = authority.find(':');
            g_host = colon == std::string::npos ? authority : authority.substr(0, colon);
            if (colon != std::string::npos) g_port = atoi(authority.c_str() + colon + 1);
            if (g_host != "127.0.0.1" && g_host != "localhost") {
                ErrLine("--url 只准指本机 (127.0.0.1/localhost): " + g_host);
                g_host = "127.0.0.1";
            }
            if (g_host == "localhost") g_host = "127.0.0.1";
        } else if (a == "--token" && i + 1 < argc) {
            g_token = argv[++i];
        } else if (a == "--help" || a == "-h") {
            printf("mcp-stdio — 蜗牛快搜 MCP stdio 桥\n"
                   "  mcp-stdio [--port 17624 | --url http://127.0.0.1:17624/mcp] [--token 令牌]\n"
                   "  环境变量 SNAIL_MCP_TOKEN 也可给令牌; 标准输入收换行分隔 JSON-RPC, 输出同格式。\n");
            exit(0);
        }
    }
    if (g_token.empty()) {
#ifdef _WIN32
        char buf[512] = {};
        const DWORD n = GetEnvironmentVariableA("SNAIL_MCP_TOKEN", buf, (DWORD)sizeof(buf) - 1);
        if (n > 0 && n < sizeof(buf)) g_token = buf;
#else
        const char* env = getenv("SNAIL_MCP_TOKEN");
        if (env) g_token = env;
#endif
    }
}

/* 一次 POST /mcp: 回 HTTP 状态码 (0 = 传输失败), body 出参。
   Windows 会话句柄用 magic static 起一次；POSIX 用短连接，避免两条线程共享连接的状态竞争。 */
static int PostOnce(const std::string& body, std::string* out)
{
#ifdef _WIN32
    static HINTERNET sess = []() -> HINTERNET {
        HINTERNET s = WinHttpOpen(L"mcp-stdio/2.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!s) { ErrLine("WinHttpOpen 失败"); return nullptr; }
        WinHttpSetTimeouts(s, 5000, 5000, 10000, 300000);   /* 打开/连接/发送/收包: 收包给足 (工具可能慢) */
        return s;
    }();
    if (!sess) return 0;
    HINTERNET con = WinHttpConnect(sess, U82W(g_host).c_str(), (INTERNET_PORT)g_port, 0);
    if (!con) { ErrLine("连不上 " + g_host + ":" + std::to_string(g_port) + " (蜗牛快搜在跑吗? 插件启用了吗?)"); return 0; }
    HINTERNET req = WinHttpOpenRequest(con, L"POST", U82W(g_path).c_str(), nullptr,
                                       WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    int status = 0;
    if (req) {
        std::wstring headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
        if (!g_token.empty()) headers += L"X-Token: " + U82W(g_token) + L"\r\n";
        const BOOL sent = WinHttpSendRequest(req, headers.c_str(), (DWORD)-1,
                                             (LPVOID)body.data(), (DWORD)body.size(),
                                             (DWORD)body.size(), 0);
        if (sent && WinHttpReceiveResponse(req, nullptr)) {
            DWORD st = 0;
            DWORD cb = sizeof(st);
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &st, &cb, nullptr))
                status = (int)st;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                std::string chunk(avail, 0);
                DWORD read = 0;
                if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0) break;
                chunk.resize(read);
                *out += chunk;
            }
        } else {
            ErrLine("发请求失败 (WinHTTP 错 " + std::to_string(GetLastError()) + ")");
        }
        WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(con);
    return status;
#else
    httplib::Client cli(g_host, g_port);
    cli.set_connection_timeout(5, 0);
    cli.set_write_timeout(10, 0);
    cli.set_read_timeout(300, 0);   /* 工具可能慢，收包给足 */
    httplib::Headers headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("Accept", "application/json");
    if (!g_token.empty()) headers.emplace("X-Token", g_token);
    auto res = cli.Post(g_path, headers, body, "application/json");
    if (!res) {
        ErrLine("连不上 " + g_host + ":" + std::to_string(g_port) + " (蜗牛快搜在跑吗? 插件启用了吗?)");
        return 0;
    }
    *out += res->body;
    return res->status;
#endif
}

/* ==================== 全双工: 通知必须能插队 ====================
   请求串行处理 (一条在跑时下一条排队, 回包顺序与客户端发的一致), 但**通知不能跟着排队** ——
   notifications/cancelled 若等前一条 tools/call 返回才发出去, 那条长查询早结束了, 取消等于没做。
   所以读 stdin 的线程自己把通知直接 POST 出去 (服务端 202 立即回), 请求投进队列由工作线程跑。
   分类判据 = JSON-RPC 自己的定义: 有 method 且**没有 id** 就是通知, 不猜 method 前缀。
   stdout 只有工作线程一个写者 (通知没有回包), 不需要锁。 */
static bool IsNotification(const std::string& line)
{
    picojson::value v;
    if (!picojson::parse(v, line).empty() || !v.is<picojson::object>()) return false;
    const picojson::object& o = v.get<picojson::object>();
    if (o.find("id") != o.end()) return false;
    auto m = o.find("method");
    return m != o.end() && m->second.is<std::string>();
}

static std::mutex g_qmx;
static std::condition_variable g_qcv;
static std::deque<std::string> g_q;
static bool g_eof = false;

static void Emit(const std::string& s)
{
    fwrite(s.data(), 1, s.size(), stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

/* stdio 传输要求一条消息只占一行；服务端为便于阅读会输出带缩进的 JSON。
   解析后重新序列化成紧凑形式；不是 JSON 就原样回（至少不丢内容）。 */
static std::string OneLineJson(const std::string& s)
{
    picojson::value v;
    const std::string err = picojson::parse(v, s);
    if (!err.empty()) return s;
    return v.serialize();
}

static void RequestWorker()
{
    for (;;) {
        std::string line;
        {
            std::unique_lock<std::mutex> lk(g_qmx);
            g_qcv.wait(lk, [] { return !g_q.empty() || g_eof; });
            if (g_q.empty()) return;                 /* 只剩 eof = 队列排干了, 收摊 */
            line = std::move(g_q.front());
            g_q.pop_front();
        }
        std::string resp;
        const int st = PostOnce(line, &resp);
        if (st == 0) {
            /* 传不到服务端: 回一条 JSON-RPC 错误 (id 拿不到就用 null, 客户端至少不会永远挂着) */
            Emit("{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32000,\"message\":"
                 "\"蜗牛快搜 MCP 服务没应答: 程序要在运行且插件「MCP 服务」要启用\"}}");
            continue;
        }
        /* 202 = 服务端没回东西: 桥也什么都不写 (stdio 上多一个空行会把客户端解析打乱) */
        if (!resp.empty()) Emit(OneLineJson(resp));
    }
}

int main(int argc, char** argv)
{
    ParseArgs(argc, argv);
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);      /* 换行不翻译: JSON 里可能带 \r */
    _setmode(_fileno(stdout), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    std::thread worker(RequestWorker);
    std::string buf;
    char rd[16384];
    for (;;) {
        size_t got = 0;
#ifdef _WIN32
        DWORD n = 0;
        if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), rd, sizeof(rd), &n, nullptr) || n == 0) break;
        got = (size_t)n;
#else
        got = fread(rd, 1, sizeof(rd), stdin);
        if (got == 0) break;
#endif
        buf.append(rd, got);
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (line.empty()) continue;
            if (IsNotification(line)) {
                std::string ignore;
                PostOnce(line, &ignore);      /* 通知没有 id, 回什么都不写回客户端 */
                continue;
            }
            {
                std::lock_guard<std::mutex> lk(g_qmx);
                g_q.push_back(std::move(line));
            }
            g_qcv.notify_one();
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_qmx);
        g_eof = true;                          /* 在途请求跑完再退: 半截回包比不回更坏 */
    }
    g_qcv.notify_one();
    worker.join();
    return 0;
}
