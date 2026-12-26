/*
 * lua_seeds_syntax_test.cpp — lua-chart 内置种子脚本语法检查（只编译不执行）
 *
 * 防止 scripts/*.lua 改出语法错误或字符串未闭合，打进插件后才在用户机器上炸。
 */
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "用法: lua_seeds_syntax_test <脚本.lua>...\n");
        return 2;
    }
    lua_State* L = luaL_newstate();
    if (!L) {
        std::fprintf(stderr, "luaL_newstate 失败\n");
        return 2;
    }
    int failed = 0;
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
    lua_close(L);
    return failed;
}
