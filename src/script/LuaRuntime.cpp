#include "cg/script/LuaRuntime.hpp"
#include "cg/session/ClientSession.hpp"
#include "LuaUI.hpp"
#include "cg/Yobi/YobiRuntime.hpp"
#include "cg/core/m_log.hpp"
#include "cg/audio/FileBgm.hpp"
#include <luajit.h>
#include <stdexcept>
#include <cstdio>

namespace cg::script {

static std::uint8_t connectionRegistryKey;

lua_State* GetLuaState(session::ClientSession& session) { return session.Lua().state; }
bool IsLuaShuttingDown(lua_State* L) { return GetLuaConnection(L).Owner().Lua().shuttingDown; }

network::CgConnection& GetLuaConnection(lua_State* L)
{
    lua_pushlightuserdata(L, &connectionRegistryKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    auto* const connection = static_cast<network::CgConnection*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    if (connection == nullptr) {
        throw std::runtime_error("Lua state has no client session");
    }
    return *connection;
}

static lua_State* CreateState(session::ClientSession& session)
{
    lua_State* const L = luaL_newstate();
    if (!L) { m_log_iw(L"[Lua] cannot create state\n"); return nullptr; }
    lua_pushlightuserdata(L, &connectionRegistryKey);
    lua_pushlightuserdata(L, &session.Connection());
    lua_rawset(L, LUA_REGISTRYINDEX);
    // 参考仅开放这五组库；不额外开放os/io/ffi或修改脚本权限。
    luaopen_base(L);
    luaopen_bit(L);
    luaopen_table(L);
    luaopen_string(L);
    luaopen_math(L);
    lua_settop(L, 0);
    RegisterLuaData(L);
    return L;
}

bool InitializeLua(session::ClientSession& session)
{
    auto& runtime = session.Lua();
    std::FILE* const log = std::fopen("Log\\lua_ui.log", "a");
    if (log != nullptr) {
        std::fprintf(log, "[lua] init lua state (hadState=%d)\n", runtime.state != nullptr ? 1 : 0);
        std::fclose(log);
    }
    if (runtime.state) { return true; }
    runtime.shuttingDown = false;
    LUAJIT_VERSION_SYM();
    runtime.state = CreateState(session);
    if (!runtime.state) { ShutdownLua(session); return false; }
    yobi::InitializeBattleEffects(session);
    RegisterLuaUI(runtime.state);
    InitializeAutoBattle(session);
    LoadLuaUIEntry(session);
    return true;
}

void ShutdownLua(session::ClientSession& session)
{
    auto& runtime = session.Lua();
    {
        std::FILE* const log = std::fopen("Log\\lua_ui.log", "a");
        if (log != nullptr) {
            std::fprintf(log, "[lua] shutdown lua state\n");
            std::fclose(log);
        }
    }
    runtime.shuttingDown = true;
    audio::ShutdownFileBgm(session);
    yobi::ShutdownBattleEffects(session);
    stopCopilot(session);
    ShutdownAutoBattle(session);
    ShutdownLuaUI(session);
    session.UiFrame().lastScene = session.UiFrame().lastSceneState = -1;
    if (runtime.state) { lua_close(runtime.state); runtime.state = nullptr; }
}

} // namespace cg::script
