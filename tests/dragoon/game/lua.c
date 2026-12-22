// Lua, as a larger program: a compiler, an interpreter with a big switch, a garbage collector, and errors that jump.
#include "game.h"
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

static const char script[] =
    "local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end\n"
    "say('fib ' .. fib(24))\n"
    "local t = {}\n"
    "for i = 1, 20000 do t[i] = (i * 7919) % 10007 end\n"
    "table.sort(t)\n"
    "local s = 0 for i, v in ipairs(t) do s = (s * 31 + v * i) % 1000003 end\n"
    "say('sort ' .. s)\n"
    "local words = {}\n"
    "for w in ('one two three two one two'):gmatch('%a+') do words[w] = (words[w] or 0) + 1 end\n"
    "say(string.format('words %d %d %d %5.2f %q', words.one, words.two, words.three, 3.14159, 'x\\n'))\n"
    "local failed = 0\n"
    "for i = 1, 300 do\n"
    "  local ok, e = pcall(function() if i % 3 == 0 then error({code = i}) end return i .. nil end)\n"
    "  if not ok then failed = failed + (type(e) == 'table' and e.code or #e) end\n"
    "end\n"
    "say('errors ' .. failed)\n"
    "local function gen(n) return coroutine.wrap(function() for i = 1, n do coroutine.yield(i * i) end end) end\n"
    "local sum = 0 for v in gen(1000) do sum = sum + v end\n"
    "say('coroutines ' .. sum)\n"
    "local parts = {} for i = 1, 3000 do parts[#parts + 1] = tostring(i / 7):sub(1, 6) end\n"
    "local all = table.concat(parts, ',')\n"
    "local h = 0 for i = 1, #all do h = (h * 33 + all:byte(i)) % 4294967291 end\n"
    "say('text ' .. #all .. ' ' .. h)\n"
    "local x = 0.0 for i = 1, 100000 do x = x + math.sin(i) * math.sqrt(i) end\n"
    "say(string.format('floats %.9f', x))\n";

static int lua_say(lua_State *l) { return say("lua: %s", luaL_checkstring(l, 1)), 0; }

void run_lua(void) {
    for (int k = 0; k < 4; k++) {
        const u64 start = svc_ticks();
        lua_State *l = luaL_newstate();
        CHECK(l);
        luaL_requiref(l, "_G", luaopen_base, 1);
        luaL_requiref(l, LUA_TABLIBNAME, luaopen_table, 1);
        luaL_requiref(l, LUA_STRLIBNAME, luaopen_string, 1);
        luaL_requiref(l, LUA_MATHLIBNAME, luaopen_math, 1);
        luaL_requiref(l, LUA_COLIBNAME, luaopen_coroutine, 1);
        lua_settop(l, 0);
        lua_register(l, "say", lua_say);
        if (luaL_dostring(l, script)) say("FAILED: lua: %s", lua_tostring(l, -1));
        lua_close(l);
        took(k ? "lua again" : "lua", svc_ticks() - start);
    }
}
