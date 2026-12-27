/*
 * lua_seeds_syntax_test.cpp — lua-chart 内置种子脚本语法检查（只编译不执行）
 *
 * 防止 scripts/*.lua 改出语法错误或字符串未闭合，打进插件后才在用户机器上炸。
 * Windows 注意：脚本文件名含中文，英文系统 ANSI 代码页下窄字符 argv 会变成 '?'；
 * 所以 Windows 上改用宽字符命令行（GetCommandLineW）拿路径、按宽路径打开文件。
 */
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

extern "C" {
#include "lua.h"
#include "lauxlib.h"
}

int main(int argc, char** argv) {
#ifdef _WIN32
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc < 2) {
        std::fprintf(stderr, "用法: lua_seeds_syntax_test <脚本.lua>...\n");
        if (wargv) LocalFree(wargv);
        return 2;
    }
#else
    if (argc < 2) {
        std::fprintf(stderr, "用法: lua_seeds_syntax_test <脚本.lua>...\n");
        return 2;
    }
#endif
    lua_State* L = luaL_newstate();
    if (!L) {
        std::fprintf(stderr, "luaL_newstate 失败\n");
#ifdef _WIN32
        LocalFree(wargv);
#endif
        return 2;
    }
    int failed = 0;
#ifdef _WIN32
    for (int i = 1; i < wargc; ++i) {
        std::ifstream f(wargv[i], std::ios::binary);   /* MSVC 支持宽路径打开 */
        char nameUtf8[1024];
        const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nameUtf8, sizeof(nameUtf8), nullptr, nullptr);
        const char* name = n > 0 ? nameUtf8 : "?";
        if (!f) {
            std::fprintf(stderr, "[失败] 打不开: %s\n", name);
            failed = 1;
            continue;
        }
        const std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        const int rc = luaL_loadbuffer(L, src.data(), src.size(), name);
        if (rc != LUA_OK) {
            std::fprintf(stderr, "[语法错误] %s: %s\n", name, lua_tostring(L, -1));
            failed = 1;
        } else {
            std::printf("[通过] %s\n", name);
        }
        lua_settop(L, 0);
    }
    LocalFree(wargv);
#else
    for (int i = 1; i < argc; ++i) {
        std::ifstream f(argv[i], std::ios::binary);
        if (!f) {
            std::fprintf(stderr, "[失败] 打不开: %s\n", argv[i]);
            failed = 1;
            continue;
        }
        const std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        const int rc = luaL_loadbuffer(L, src.data(), src.size(), argv[i]);
        if (rc != LUA_OK) {
            std::fprintf(stderr, "[语法错误] %s: %s\n", argv[i], lua_tostring(L, -1));
            failed = 1;
        } else {
            std::printf("[通过] %s\n", argv[i]);
        }
        lua_settop(L, 0);
    }
#endif
    lua_close(L);
    return failed;
}