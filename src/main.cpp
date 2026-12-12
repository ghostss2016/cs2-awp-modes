#include <engine2/ivengineserver2.h>
#include <engine2/isource2server.h>
#include <engine2/gameshareddefs.h>
#include "main.h"
#include "config.h"
#include "weapon_model.h"
#include "round_type.h"
#include "arena_player.h"
#include "arena.h"
#include "arenas.h"
#include "arena_finder.h"
#include "events.h"
#include "commands.h"
#include "arena_menus.h"

#include <ISmmPlugin.h>
#include <IPluginManager.h>
#include <igameevents.h>
#include <engine2/networkgameserverbase.h>
#include <engine2/inetworkserverservice.h>
#include <entity2/entitysystem.h>
#include "schemasystem.h"
#include <CCSPlayerController.h>

// Plugin class
class CS2AWPModes : public ISmmPlugin, public IMetamodListener
{
public:
    bool Load(PluginId id, ISmmAPI* ismm, char* error, size_t maxlen, bool late);
    bool Unload(char* error, size_t maxlen);
    bool Pause(char* error, size_t maxlen) { return true; }
    bool Unpause(char* error, size_t maxlen) { return true; }
    void AllPluginsLoaded();
    void OnPluginLoad(PluginId id) override;
    void OnPluginPause(PluginId id) override;
    void OnPluginUnpause(PluginId id) override;
    void OnPluginUnload(PluginId id) override;

    const char* GetAuthor() { return "K4ryuu (ported by Claude)"; }
    const char* GetName() { return "CS2 AWP Modes"; }
    const char* GetDescription() { return "Team AWP rounds and 1v1 arenas"; }
    const char* GetURL() { return "https://github.com/KitsuneLab-Development/K4-Arenas"; }
    const char* GetLicense() { return "GPL-3.0"; }
    const char* GetVersion() { return PLUGIN_VERSION; }
    const char* GetDate() { return __DATE__; }
    const char* GetLogTag() { return "AWP_MODES"; }

private:
#if METAMOD_PLAPI_VERSION >= 18
    using FrameHook=SvarogHooks::Virtual<IServerGameDLL,void,bool,bool,bool>;
    using PutHook=SvarogHooks::Virtual<IServerGameClients,void,CPlayerSlot,const char*,int,uint64>;
    using DisconnectHook=SvarogHooks::Virtual<IServerGameClients,void,CPlayerSlot,ENetworkDisconnectionReason,const char*,uint64,const char*>;
    std::unique_ptr<FrameHook> frameHook_;
    std::unique_ptr<PutHook> putHook_;
    std::unique_ptr<DisconnectHook> disconnectHook_;
    KHook::Return<void> Api18Frame(IServerGameDLL*,bool a,bool b,bool c){Hook_GameFrame(a,b,c);return {KHook::Action::Ignore};}
    KHook::Return<void> Api18Put(IServerGameClients*,CPlayerSlot a,const char* b,int c,uint64 d){Hook_ClientPutInServer(a,b,c,d);return {KHook::Action::Ignore};}
    KHook::Return<void> Api18Disconnect(IServerGameClients*,CPlayerSlot a,ENetworkDisconnectionReason b,const char* c,uint64 d,const char* e){Hook_ClientDisconnect(a,b,c,d,e);return {KHook::Action::Ignore};}
#endif
    void Hook_GameFrame(bool simulating, bool bFirstTick, bool bLastTick);
    void Hook_ClientPutInServer(CPlayerSlot slot, char const* pszName, int type, uint64 xuid);
    void Hook_ClientDisconnect(CPlayerSlot slot, ENetworkDisconnectionReason reason,
        const char* pszName, uint64 xuid, const char* pszNetworkID);
};

// Global instances
CS2AWPModes g_Plugin;
PLUGIN_EXPOSE(CS2AWPModes, g_Plugin);

// Global pointers (defined by us)
IVEngineServer2* g_pEngine = nullptr;
IGameEventManager2* g_pGameEventManager = nullptr;
CGameEntitySystem* g_pGameEntitySystem = nullptr;
CGlobalVars* gpGlobals = nullptr;
IUtilsApi* g_pUtils = nullptr;
IPlayersApi* g_pPlayers = nullptr;
IMenusApi* g_pMenus = nullptr;
CEntitySystem* g_pEntitySystem = nullptr;

// Optional borrowed Utils operation; the existing item-services path remains available.
static SourceMM::ISmmPluginManager* giveManager = nullptr;
static IGameGiveApi* giveApi = nullptr;
static PluginId giveOwner = 0;
static bool giveRunning = false;
static bool giveStarted = false;
static bool GiveOwnerRunning(PluginId owner)
{
    SourceMM::Pl_Status status = SourceMM::Pl_NotFound;
    return owner > 0 && giveManager &&
        giveManager->Query(owner, nullptr, &status, nullptr) && status == SourceMM::Pl_Running;
}
IGameGiveApi* ActiveGameGive()
{
    return giveRunning && GiveOwnerRunning(giveOwner) && giveApi && giveApi->Ready() ? giveApi : nullptr;
}
static void BindGameGive()
{
    if (giveApi) {
        giveRunning = GiveOwnerRunning(giveOwner);
        return;
    }
    int result = META_IFACE_FAILED;
    PluginId owner = 0;
    auto* api = static_cast<IGameGiveApi*>(g_SMAPI->MetaFactory(GAME_GIVE_INTERFACE, &result, &owner));
    if (result == META_IFACE_OK && api && GiveOwnerRunning(owner) && api->Ready()) {
        giveApi = api;
        giveOwner = owner;
        giveRunning = true;
    }
}
void CS2AWPModes::OnPluginLoad(PluginId)
{
    if (giveStarted && !giveApi) BindGameGive();
}
void CS2AWPModes::OnPluginPause(PluginId id)
{
    if (id == giveOwner) giveRunning = false;
}
void CS2AWPModes::OnPluginUnpause(PluginId id)
{
    if (giveStarted && (!giveApi || id == giveOwner)) BindGameGive();
}
void CS2AWPModes::OnPluginUnload(PluginId id)
{
    if (id == giveOwner) {
        giveApi = nullptr;
        giveOwner = 0;
        giveRunning = false;
    }
}

// Note: g_pSchemaSystem, g_pSource2Server, g_pSource2GameClients are provided by SDK interfaces.a
// We don't define them here to avoid multiple definition errors

// Arena system globals
Arenas* g_pArenas = nullptr;
std::queue<ArenaPlayer*> g_WaitingPlayers;
std::queue<ArenaPlayer*> g_RankingQueue;
ArenasConfig g_Config;
bool g_bIsBetweenRounds = false;
CGameRules* g_pGameRules = nullptr;
std::map<int, ArenaPlayer*> g_PlayerSlots;

// Required by entitysystem.h inline functions
CGameEntitySystem* GameEntitySystem()
{
    return reinterpret_cast<CGameEntitySystem*>(g_pEntitySystem);
}

// Source hooks
#if METAMOD_PLAPI_VERSION < 18
SH_DECL_HOOK3_void(IServerGameDLL, GameFrame, SH_NOATTRIB, 0, bool, bool, bool);
SH_DECL_HOOK4_void(IServerGameClients, ClientPutInServer, SH_NOATTRIB, 0,
    CPlayerSlot, char const*, int, uint64);
SH_DECL_HOOK5_void(IServerGameClients, ClientDisconnect, SH_NOATTRIB, 0,
    CPlayerSlot, ENetworkDisconnectionReason, const char*, uint64, const char*);
#endif

#include "team.inc"

// Hook handlers
void CS2AWPModes::Hook_GameFrame(bool simulating, bool bFirstTick, bool bLastTick)
{
    if(Team::configured){if(simulating) Team::frame();return;}
    OnGameFrame(simulating, bFirstTick, bLastTick);
}

void CS2AWPModes::Hook_ClientPutInServer(CPlayerSlot slot, char const* pszName, int type, uint64 xuid)
{
    if(Team::configured) return;
    OnClientPutInServer(slot.Get());
}

void CS2AWPModes::Hook_ClientDisconnect(CPlayerSlot slot, ENetworkDisconnectionReason reason,
    const char* pszName, uint64 xuid, const char* pszNetworkID)
{
    if(Team::configured) return;
    OnClientDisconnect(slot.Get());
}

bool CS2AWPModes::Load(PluginId id, ISmmAPI* ismm, char* error, size_t maxlen, bool late)
{
    PLUGIN_SAVEVARS();
    g_SMAPI->AddListener(this, this);
    giveManager = static_cast<SourceMM::ISmmPluginManager*>(g_SMAPI->MetaFactory(MMIFACE_PLMANAGER, nullptr, nullptr));

    GET_V_IFACE_CURRENT(GetEngineFactory, g_pEngine, IVEngineServer2, INTERFACEVERSION_VENGINESERVER);
    GET_V_IFACE_CURRENT(GetEngineFactory, g_pSchemaSystem, ISchemaSystem, SCHEMASYSTEM_INTERFACE_VERSION);
    GET_V_IFACE_CURRENT(GetServerFactory, g_pSource2Server, ISource2Server, SOURCE2SERVER_INTERFACE_VERSION);
    GET_V_IFACE_ANY(GetServerFactory, g_pSource2GameClients, ISource2GameClients, SOURCE2GAMECLIENTS_INTERFACE_VERSION);

#if METAMOD_PLAPI_VERSION >= 18
    frameHook_=std::make_unique<FrameHook>(&IServerGameDLL::GameFrame,this,nullptr,&CS2AWPModes::Api18Frame);
    putHook_=std::make_unique<PutHook>(&IServerGameClients::ClientPutInServer,this,nullptr,&CS2AWPModes::Api18Put);
    disconnectHook_=std::make_unique<DisconnectHook>(&IServerGameClients::ClientDisconnect,this,nullptr,&CS2AWPModes::Api18Disconnect);
    if(!frameHook_->AddInstance(g_pSource2Server)||!putHook_->AddInstance(g_pSource2GameClients)||!disconnectHook_->AddInstance(g_pSource2GameClients)){
        disconnectHook_.reset();putHook_.reset();frameHook_.reset();
        g_SMAPI->Format(error,maxlen,"CS2AWPModes API18 hook registration rejected");return false;
    }
#endif

    // Load config
    char configPath[512];
    g_SMAPI->PathFormat(configPath, sizeof(configPath), "%s/cfg/cs2-awp-modes.cfg",
                        g_SMAPI->GetBaseDir());

    if (!LoadConfig(configPath, g_Config))
    {
        META_CONPRINTF("[CS2AWPModes] Warning: Failed to load config from %s, using defaults\n", configPath);
    }

    if(g_Config.AWPMode.Mode=="awp_team"){
        GET_V_IFACE_CURRENT(GetEngineFactory,g_pCVar,ICvar,CVAR_INTERFACE_VERSION);
        Team::configured=true;
        return true;
    }
    if (g_Config.AWPMode.Mode != "awp_arena" && g_Config.AWPMode.Mode != "awp_rotation")
    {
        META_CONPRINTF("[CS2AWPModes] Unknown AWPMode '%s'; falling back to awp_arena\n",
            g_Config.AWPMode.Mode.c_str());
        g_Config.AWPMode.Mode = "awp_arena";
        g_Config.AWPMode.AllowScout = false;
        g_Config.AWPMode.AllowDeagle = false;
    }

    // Initialize weapon model and the round catalogue after config loading.
    // This is important for AWP policy: the player preference list must never
    // be built from the generic rifle/SMG catalogue before the AWP config is read.
    WeaponModel::Initialize();
    RoundTypeManager::Instance().Initialize();

    if (RoundType* awp = RoundTypeManager::Instance().FindByName("k4.rounds.awp"))
    {
        awp->Armor = g_Config.AWPMode.Armor;
        awp->Helmet = g_Config.AWPMode.Helmet;
    }

    META_CONPRINTF("[CS2AWPModes] mode=%s scout=%s deagle=%s knife=%s round_time=%d\n",
        g_Config.AWPMode.Mode.c_str(),
        g_Config.AWPMode.AllowScout ? "on" : "off",
        g_Config.AWPMode.AllowDeagle ? "on" : "off",
        g_Config.AWPMode.AllowKnife ? "on" : "off",
        g_Config.AWPMode.RoundTime);

    // Add custom round types from config
    for (const auto& rt : g_Config.CustomRoundTypes)
    {
        RoundType customRound(
            rt.TranslationName.c_str(),
            rt.TeamSize,
            CsItem::None,  // Will be set from weapon name
            CsItem::None,
            rt.UsePreferredPrimary,
            (WeaponType)rt.PrimaryPreference,
            rt.UsePreferredSecondary,
            rt.Armor,
            rt.Helmet,
            rt.EnabledByDefault
        );
        RoundTypeManager::Instance().AddRoundType(customRound);
    }

    // Create arena system
    g_pArenas = new Arenas();

    // Register hooks
#if METAMOD_PLAPI_VERSION < 18
    SH_ADD_HOOK(IServerGameDLL, GameFrame, g_pSource2Server,
        SH_MEMBER(this, &CS2AWPModes::Hook_GameFrame), true);
    SH_ADD_HOOK(IServerGameClients, ClientPutInServer, g_pSource2GameClients,
        SH_MEMBER(this, &CS2AWPModes::Hook_ClientPutInServer), true);
    SH_ADD_HOOK(IServerGameClients, ClientDisconnect, g_pSource2GameClients,
        SH_MEMBER(this, &CS2AWPModes::Hook_ClientDisconnect), true);
#endif

    META_CONPRINTF("[CS2AWPModes] Plugin loaded (version %s)\n", PLUGIN_VERSION);

    if (late)
    {
        // Late load - get existing pointers
        // This will be set in AllPluginsLoaded
    }

    return true;
}

void CS2AWPModes::AllPluginsLoaded()
{
    // Get cs2-menus-new API via MetaFactory
    int ret;
    g_pUtils = (IUtilsApi*)g_SMAPI->MetaFactory(Utils_INTERFACE, &ret, nullptr);
    if (ret == META_IFACE_FAILED || !g_pUtils)
    {
        META_CONPRINTF("[CS2AWPModes] ERROR: Failed to get IUtilsApi interface!\n");
        return;
    }

    g_pPlayers = (IPlayersApi*)g_SMAPI->MetaFactory(PLAYERS_INTERFACE, &ret, nullptr);
    if (ret == META_IFACE_FAILED || !g_pPlayers)
    {
        META_CONPRINTF("[CS2AWPModes] ERROR: Failed to get IPlayersApi interface!\n");
        return;
    }

    g_pMenus = (IMenusApi*)g_SMAPI->MetaFactory(Menus_INTERFACE, &ret, nullptr);
    if (ret == META_IFACE_FAILED || !g_pMenus)
    {
        META_CONPRINTF("[CS2AWPModes] Warning: Failed to get IMenusApi interface (menus disabled)\n");
    }

    giveStarted = true;
    BindGameGive();

    // Get globals from Utils API
    gpGlobals = g_pUtils->GetCGlobalVars();
    g_pGameEventManager = g_pUtils->GetGameEventManager();
    g_pEntitySystem = g_pUtils->GetCEntitySystem();
    g_pGameEntitySystem = g_pUtils->GetCGameEntitySystem();

    if (!g_pGameEventManager)
    {
        META_CONPRINTF("[CS2AWPModes] ERROR: Failed to get IGameEventManager2!\n");
        return;
    }

    if(Team::configured){Team::init();return;}
    // Initialize events
    InitializeEvents();

    // Register commands
    RegisterCommands();

    // Note: Arena finding moved to round_prestart event when map entities are loaded

    // Hook map start for safe map name access
    g_pUtils->MapStartHook(g_PLID, [](const char* mapName) {
        extern char g_szCurrentMap[256];
        extern bool g_bArenasDetected;
        extern bool g_bWaitingForArenas;
        extern float g_flMapLoadTime;

        META_CONPRINTF("[CS2AWPModes] MapStartHook: map='%s'\n", mapName ? mapName : "NULL");

        // Reset detection flags for new map
        g_bArenasDetected = false;
        g_bWaitingForArenas = false;
        g_flMapLoadTime = -1.0f;

        // Store map name safely
        if (mapName && mapName[0])
        {
            strncpy(g_szCurrentMap, mapName, sizeof(g_szCurrentMap) - 1);
            g_szCurrentMap[sizeof(g_szCurrentMap) - 1] = '\0';
        }
        else
        {
            g_szCurrentMap[0] = '\0';
        }
    });

    META_CONPRINTF("[CS2AWPModes] All plugins loaded, plugin ready\n");
}

bool CS2AWPModes::Unload(char* error, size_t maxlen)
{
    if(Team::configured){
        Team::reset();
        if(GiveOwnerRunning(Team::utilsId)) g_pUtils->ClearAllHooks(g_PLID);
    }
    giveStarted = false;
    giveRunning = false;
    giveApi = nullptr;
    giveOwner = 0;
    giveManager = nullptr;
    // Unregister hooks
#if METAMOD_PLAPI_VERSION >= 18
    disconnectHook_.reset();putHook_.reset();frameHook_.reset();
#else
    SH_REMOVE_HOOK(IServerGameDLL, GameFrame, g_pSource2Server,
        SH_MEMBER(this, &CS2AWPModes::Hook_GameFrame), true);
    SH_REMOVE_HOOK(IServerGameClients, ClientPutInServer, g_pSource2GameClients,
        SH_MEMBER(this, &CS2AWPModes::Hook_ClientPutInServer), true);
    SH_REMOVE_HOOK(IServerGameClients, ClientDisconnect, g_pSource2GameClients,
        SH_MEMBER(this, &CS2AWPModes::Hook_ClientDisconnect), true);
#endif

    if(Team::configured) return true;
    // Shutdown events
    ShutdownEvents();

    // Unregister commands
    UnregisterCommands();

    // Cleanup arena system
    if (g_pArenas)
    {
        delete g_pArenas;
        g_pArenas = nullptr;
    }

    // Clear queues
    while (!g_WaitingPlayers.empty()) g_WaitingPlayers.pop();
    while (!g_RankingQueue.empty()) g_RankingQueue.pop();

    // Clear player slots
    for (auto& pair : g_PlayerSlots)
    {
        if (pair.second)
            delete pair.second;
    }
    g_PlayerSlots.clear();

    META_CONPRINTF("[CS2AWPModes] Plugin unloaded\n");
    return true;
}

// Helper functions implementation
CCSPlayerController* GetPlayerController(int slot)
{
    if (slot < 0 || slot >= 64)
        return nullptr;
    return CCSPlayerController::FromSlot(slot);
}

CCSPlayerPawn* GetPlayerPawn(CCSPlayerController* controller)
{
    if (!controller)
        return nullptr;
    // Get pawn handle and resolve it
    CHandle<CCSPlayerPawn> hPawn = controller->m_hPlayerPawn();
    if (!hPawn.IsValid())
        return nullptr;
    return hPawn.Get();
}

int GetPlayerSlot(CCSPlayerController* controller)
{
    if (!controller)
        return -1;
    // Iterate through slots to find matching controller
    for (int i = 0; i < 64; i++)
    {
        if (CCSPlayerController::FromSlot(i) == controller)
            return i;
    }
    return -1;
}

uint64_t GetSteamID64(CCSPlayerController* controller)
{
    if (!controller)
        return 0;
    return controller->m_steamID();
}

bool IsValidPlayer(CCSPlayerController* controller)
{
    if (!controller)
        return false;
    int slot = GetPlayerSlot(controller);
    if (slot < 0 || !g_pPlayers)
        return false;
    return !g_pPlayers->IsFakeClient(slot) && g_pPlayers->IsInGame(slot);
}

void PrintToChat(CCSPlayerController* player, const char* format, ...)
{
    if (!player || !g_pUtils)
        return;

    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    int slot = GetPlayerSlot(player);
    if (slot >= 0)
    {
        g_pUtils->PrintToChat(slot, buffer);
    }
}

void PrintToChatAll(const char* format, ...)
{
    if (!g_pUtils)
        return;

    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    g_pUtils->PrintToChatAll(buffer);
}

void PrintToCenterHtml(CCSPlayerController* player, int duration, const char* format, ...)
{
    if (!player || !g_pUtils)
        return;

    char buffer[2048];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    int slot = GetPlayerSlot(player);
    if (slot >= 0)
    {
        g_pUtils->PrintToCenterHtml(slot, duration, buffer);
    }
}

void PrintToCenterHtmlAll(int duration, const char* format, ...)
{
    if (!g_pUtils)
        return;

    char buffer[2048];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    g_pUtils->PrintToCenterHtmlAll(duration, buffer);
}

// Weapon name lookup
const char* GetWeaponName(CsItem item)
{
    switch (item)
    {
        case CsItem::AK47: return "weapon_ak47";
        case CsItem::M4A4: return "weapon_m4a1";
        case CsItem::M4A1S: return "weapon_m4a1_silencer";
        case CsItem::AWP: return "weapon_awp";
        case CsItem::Scout: return "weapon_ssg08";
        case CsItem::Deagle: return "weapon_deagle";
        case CsItem::Glock: return "weapon_glock";
        case CsItem::USP: return "weapon_usp_silencer";
        case CsItem::P250: return "weapon_p250";
        case CsItem::Mac10: return "weapon_mac10";
        case CsItem::MP9: return "weapon_mp9";
        case CsItem::UMP: return "weapon_ump45";
        case CsItem::Nova: return "weapon_nova";
        case CsItem::XM1014: return "weapon_xm1014";
        case CsItem::M249: return "weapon_m249";
        case CsItem::Negev: return "weapon_negev";
        case CsItem::Knife: return "weapon_knife";
        // Add more as needed
        default: return "";
    }
}

CsItem GetWeaponFromName(const char* name)
{
    if (!name) return CsItem::None;

    if (strcmp(name, "weapon_ak47") == 0) return CsItem::AK47;
    if (strcmp(name, "weapon_m4a1") == 0) return CsItem::M4A4;
    if (strcmp(name, "weapon_m4a1_silencer") == 0) return CsItem::M4A1S;
    if (strcmp(name, "weapon_awp") == 0) return CsItem::AWP;
    if (strcmp(name, "weapon_ssg08") == 0) return CsItem::Scout;
    if (strcmp(name, "weapon_deagle") == 0) return CsItem::Deagle;
    if (strcmp(name, "weapon_glock") == 0) return CsItem::Glock;
    if (strcmp(name, "weapon_usp_silencer") == 0) return CsItem::USP;
    // Add more as needed

    return CsItem::None;
}
