#include <algorithm>
#include <array>
#include <random>
#include <services.h>
#include <CCSWeaponBase.h>
#include <CGameRules.h>
#include <tier0/convar.h>
#include "admin.h"
#include "../translations/ru.inc"

namespace Team {
enum Kind { Normal, Blind, Jump, Moon, Head, Knife, BlindMoon };
bool configured=false, enabled=false, live=false, voting=false;
unsigned epoch=0;
int regular=0;
Kind active=Normal, next=Normal;
std::vector<Kind> history, choices;
std::map<uint64,Kind> votes;
std::mt19937 rng;
PluginId utilsId=0, playersId=0, menusId=0, adminId=0;
IAdminApi* admin=nullptr;
float gravity=0;
bool headOnly=false, modified=false;
std::array<bool,64> accelerated{};
std::array<int,64> retryTick{};

bool ready(){
    return enabled && GiveOwnerRunning(utilsId) && GiveOwnerRunning(playersId)
        && GiveOwnerRunning(menusId);
}
uint64 human(int i){
    if(i<0 || i>=64 || !g_pPlayers->IsConnected(i) || g_pPlayers->IsFakeClient(i)
       || !g_pPlayers->IsInGame(i)) return 0;
    return g_pPlayers->GetSteamID64(i);
}
bool occupied(){
    for(int i=0;i<64;i++) if(human(i)) return true;
    return false;
}
bool playing(){
    auto* rules=g_pUtils->GetCCSGameRules();
    return rules && !rules->m_bWarmupPeriod();
}
void restore(){
    if(modified){
        if(active==Head) ConVarRefAbstract("mp_damage_headshot_only").SetBool(headOnly);
        else ConVarRefAbstract("sv_gravity").SetFloat(gravity);
        modified=false;
    }
    if(active==Knife && g_pEntitySystem && GiveOwnerRunning(utilsId) && g_pUtils->GetCEntitySystem()==g_pEntitySystem){
        for(int i=0;i<64;i++) if(accelerated[i]){
            auto* p=GetPlayerPawn(GetPlayerController(i));
            if(p && p->m_flVelocityModifier()>1.f) p->m_flVelocityModifier()=1.f;
        }
    }
    accelerated.fill(false);
    retryTick.fill(0);
    active=Normal;
    live=false;
}
void reset(){
    restore();
    ++epoch;
    voting=false;
    votes.clear();
    history.clear();
    regular=0;
    next=Normal;
}
void map(const char* name){
    reset();
    std::string base=name?name:"";
    base.erase(0,base.find_last_of("/\\")+1);
    enabled=base.rfind("awp_",0)==0;
    META_CONPRINTF("[CS2AWPModes] team map=%s enabled=%d interval=%d types=6\n",
                    base.c_str(),enabled,g_Config.AWPMode.Interval);
}
void ballot(int slot,bool force=false){
    auto id=human(slot);
    if(!id) return;
    Menu menu;
    g_pMenus->SetTitleMenu(menu,force?ru::select:ru::vote);
    std::vector<Kind> items=force?std::vector<Kind>{Blind,Jump,Moon,Head,Knife,BlindMoon,Normal}:choices;
    for(auto k:items) g_pMenus->AddItemMenu(menu,std::to_string(k).c_str(),ru::names[k]);
    g_pMenus->SetExitMenu(menu,true);
    g_pMenus->SetCallback(menu,[id,items,force,stamp=epoch](const char* key,const char*,int item,int who){
        if(!ready() || !live || stamp!=epoch || !key || item<0 || item>=7 || human(who)!=id) return;
        for(auto k:items) if(std::to_string(k)==key){
            if(force){
                if(!GiveOwnerRunning(adminId) || !admin->HasPermission(who,"@admin/maps")) return;
                ++epoch;
                voting=false;
                next=k;
                regular=0;
                g_pUtils->PrintToChatAll("%s %s",ru::result,ru::names[k]);
            } else if(voting) votes[id]=k;
            return;
        }
    });
    g_pMenus->DisplayPlayerMenu(menu,slot);
}
void begin(){
    if(!live || voting || active!=Normal || next!=Normal || !occupied()) return;
    choices.clear();
    for(auto k:{Blind,Jump,Moon,Head,Knife,BlindMoon})
        if(std::find(history.begin(),history.end(),k)==history.end()) choices.push_back(k);
    std::shuffle(choices.begin(),choices.end(),rng);
    choices.resize(3);
    choices.push_back(Normal);
    votes.clear();
    voting=true;
    for(int i=0;i<64;i++) if(human(i)) ballot(i);
}
void finish(){
    int count[7]={};
    for(int i=0;i<64;i++){
        auto it=votes.find(human(i));
        if(it!=votes.end()) ++count[it->second];
    }
    next=Normal;
    for(auto k:choices) if(count[k]>count[next]) next=k;
    voting=false;
    regular=0;
    g_pUtils->PrintToChatAll("%s %s",ru::result,ru::names[next]);
}
void start(){
    if(!ready()) return;
    if(!playing() || !occupied()){ reset(); return; }
    if(live) reset();
    live=true;
    ++epoch;
    active=next;
    next=Normal;
    if(active==Normal){
        if(regular+1>=g_Config.AWPMode.Interval) begin();
        return;
    }
    if(active==Moon || active==BlindMoon){
        ConVarRefAbstract cv("sv_gravity");
        if(!cv.IsValidRef()){active=Normal; return;}
        gravity=cv.GetFloat();
        modified=true;
        cv.SetFloat(g_Config.AWPMode.Gravity);
    } else if(active==Head){
        ConVarRefAbstract cv("mp_damage_headshot_only");
        if(!cv.IsValidRef()){active=Normal; return;}
        headOnly=cv.GetBool();
        modified=true;
        cv.SetBool(true);
    }
    history.push_back(active);
    if(history.size()>3) history.erase(history.begin());
    regular=0;
    META_CONPRINTF("[CS2AWPModes] special=%d\n",int(active));
    g_pUtils->PrintToChatAll("%s %s",ru::now,ru::names[active]);
}
void end(){
    if(!live) return;
    if(!ready() || !playing() || !occupied()){ reset(); return; }
    if(voting) finish();
    else if(active==Normal && next==Normal) ++regular;
    restore();
}
void frame(){
    if(active==Normal || active==Moon || active==Head || !ready()) return;
    auto* globals=g_pEngine->GetServerGlobals();
    if(!globals || !g_pEntitySystem) return;
    for(int i=0;i<64;i++){
        if(!g_pPlayers->IsInGame(i)) continue;
        auto* p=GetPlayerPawn(GetPlayerController(i));
        if(!p || !p->IsAlive() || p->m_iTeamNum()<2) continue;
        if(active==Jump){
            auto* mov=p->m_pMovementServices();
            if(!mov || p->m_MoveType()!=MOVETYPE_WALK || !(p->m_fFlags() & FL_ONGROUND)) continue;
            auto* buttons=mov->m_nButtons().m_pButtonStates();
            if(buttons && (buttons[0]&2) && p->m_vecAbsVelocity().z<=0.f){
                p->m_vecAbsVelocity().z=300.f;
                mov->m_flStamina()=0.f;
            }
            continue;
        }
        auto* ws=p->m_pWeaponServices();
        if(!ws) continue;
        if(active==Knife){
            auto* list=ws->m_hMyWeapons();
            if(!list || !p->m_pItemServices()) continue;
            bool strip=false;
            for(int j=0;j<list->Count();++j){
                auto* w=(*list)[j].Get();
                if(w && w->GetClassname() && !strstr(w->GetClassname(),"knife")
                   && !strstr(w->GetClassname(),"bayonet")) {strip=true; break;}
            }
            if((strip || !list->Count()) && globals->tickcount>=retryTick[i]){
                retryTick[i]=globals->tickcount+16;
                auto* api=ActiveGameGive();
                if(!api){restore();return;}
                if(strip) g_pPlayers->RemoveWeapons(i);
                if(!p->m_pItemServices()) continue;
                api->GiveNamedItem(p->m_pItemServices(),"weapon_knife",0,nullptr,false,nullptr);
            }
            accelerated[i]=true;
            p->m_flVelocityModifier()=g_Config.AWPMode.Speed;
        } else {
            auto* w=ws->m_hActiveWeapon().Get();
            if(w && w->GetClassname() && !strcmp(w->GetClassname(),"weapon_awp")){
                auto& tick=w->m_nNextSecondaryAttackTick().m_Value();
                if(tick<globals->tickcount+3) tick=globals->tickcount+8;
            }
        }
    }
}
void init(){
    if(!g_pMenus) return;
    g_SMAPI->MetaFactory(Utils_INTERFACE,nullptr,&utilsId);
    g_SMAPI->MetaFactory(PLAYERS_INTERFACE,nullptr,&playersId);
    g_SMAPI->MetaFactory(Menus_INTERFACE,nullptr,&menusId);
    admin=static_cast<IAdminApi*>(g_SMAPI->MetaFactory(Admin_INTERFACE,nullptr,&adminId));
    rng.seed(static_cast<unsigned>(time(nullptr)));
    g_pUtils->MapStartHook(g_PLID,map);
    g_pUtils->MapEndHook(g_PLID,[](){reset();enabled=false;});
    g_pUtils->HookEvent(g_PLID,"round_start",[](const char*,IGameEvent*,bool){
        if(!ready()) return;
        g_pEntitySystem=g_pUtils->GetCEntitySystem();
        g_pGameEntitySystem=g_pUtils->GetCGameEntitySystem();
        start();
    });
    g_pUtils->HookEvent(g_PLID,"round_end",[](const char*,IGameEvent*,bool){end();});
    g_pUtils->HookEvent(g_PLID,"round_prestart",[](const char*,IGameEvent*,bool){if(live) reset();});
    g_pUtils->HookEvent(g_PLID,"round_announce_match_start",[](const char*,IGameEvent*,bool){reset();});
    g_pUtils->RegCommand(g_PLID,{},{"!round"},[](int slot,const char*){
        if(!ready() || !human(slot)) return false;
        if(voting) ballot(slot);
        else if(live && active==Normal && next==Normal && regular>=1) begin();
        else g_pUtils->PrintToChat(slot,"%s",ru::wait);
        return true;
    });
    if(admin) admin->OnCoreLoaded(g_PLID,[](){
        if(!GiveOwnerRunning(adminId)) return;
        admin->RegisterCategory("server","Category_Server",nullptr);
        admin->RegisterItem("awp_rounds","Item_AwpRounds","server","@admin/maps",
            [](int,const char*,const char*,std::string& label){label=ru::select;},
            [](int slot,const char*,const char*,const char*){
                if(ready() && live && GiveOwnerRunning(adminId) && admin->HasPermission(slot,"@admin/maps"))
                    ballot(slot,true);
            });
    });
    auto* globals=g_pEngine->GetServerGlobals();
    if(globals) map(globals->mapname.ToCStr());
    META_CONPRINTF("[CS2AWPModes] team hooks ready utils=%d menus=%d players=%d admin=%d\n",
                   utilsId,menusId,playersId,adminId);
}
}
