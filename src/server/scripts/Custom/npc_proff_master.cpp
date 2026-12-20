#include "ScriptMgr.h"
#include "ScriptedCreature.h"
#include "ScriptedGossip.h"
#include "GameEventMgr.h"
#include "Player.h"
#include "Unit.h"
#include "Pet.h"
#include "Chat.h"
#include "DBCStores.h"
#include "WorldDatabase.h"
#include "DatabaseEnv.h"
#include "WorldSession.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "World.h"
#include <sstream>
#include <string>
#include <algorithm>

enum SpellsAndItemIDsAndCost
{
    MAINPROFF = 2,
    SECPROFF  = 5,

    ITEMCOSTID  = 1815499,
    ITEMCOSTID2 = 21140,

    FirstAidSkill = 129,
    FirstAidSPell = 65292,

    CookingSkill = 185,
    CookingSpell = 65291,

    FishingSkill = 356,
    FishingSpell = 65293,

    BlackSmithSkill = 164,
    BlackSmithSPell = 51298,

    LeatherWorkingSKill = 165,
    LeatherWorkingSpell = 51301,

    AlchemySkill = 171,
    AlchemySPell = 65281,

    HerbalismSkill = 182,
    HerbalismSpell = 65288,

    MiningSKill = 186,
    MiningSpell = 65289,

    TailoringSKill = 197,
    TailoringSpell = 65283,

    EngSkill = 202,
    EngSPell = 61464,

    EnchanterSkill = 333,
    EnchanterSpell = 51312,

    SKinningSkill = 393,
    SkinningSPell = 50307,

    JewelSKill = 755,
    JewelSpell = 25229,

    InscriptSKill = 773,
    InscriptSpell = 65287,
};

#define MAINPROFFT "3"
#define SECPROFFT "2"

#define GOSSIP_HELLO_OP1  "First Aid"
#define GOSSIP_HELLO_OP2  "Blacksmith"
#define GOSSIP_HELLO_OP3  "Leather Worker"
#define GOSSIP_HELLO_BYE  "Goodbye."

#define GOSSIP_HELLO_NOFREE "You already have max main professions."


static void HandleLearnSkillRecipesHelper(Player* player, uint32 skillId)
{
    uint32 classmask = player->GetClassMask();

    std::vector<SkillLineAbilityEntry const*> const* skillLineAbilities = GetSkillLineAbilitiesBySkill(skillId);
    if (!skillLineAbilities)
        return;

    for (SkillLineAbilityEntry const* skillLine : *skillLineAbilities)
    {
        if (skillLine->SupercededBySpell)
            continue;
        if (skillLine->RaceMask != 0)
            continue;
        if (skillLine->ClassMask && (skillLine->ClassMask & classmask) == 0)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(skillLine->Spell);
        if (!spellInfo || !SpellMgr::IsSpellValid(spellInfo, player, false))
            continue;

        player->LearnSpell(skillLine->Spell, false);
    }
}

// Skill cap for the player's CURRENT level (not the level 80 cap)
static uint32 GetMaxSkillForLevel(uint8 level)
{
    if (level >= 71) return 450;
    if (level >= 56) return 300;
    if (level >= 41) return 225;
    if (level >= 21) return 150;
    return 75;
}


class npc_proff_master : public CreatureScript
{
public:
    npc_proff_master() : CreatureScript("npc_proff_master") { }

    struct npc_proff_masterAI : public ScriptedAI
    {
        npc_proff_masterAI(Creature* creature) : ScriptedAI(creature) {}

        void WhisperTo(Player* player, char const* message)
        {
            me->Whisper(message, LANG_UNIVERSAL, player);
        }

        bool TryMaxProfession(Player* player, uint32 skillId, uint32 spellId,
                              uint32 tokenItemId, uint32 tokenCost,
                              bool isSecondary, const char* displayName)
        {
            if (!player->HasItemCount(tokenItemId, tokenCost))
            {
                std::string msg = "You are missing " + std::to_string(tokenCost) +
                    (isSecondary ? " MGA Mini Tokens, " : " MGA Tokens, ") +
                    std::string(player->GetName()) +
                    " Go and get them and come back and talk to me.";
                me->Say(msg, LANG_UNIVERSAL);
                return false;
            }

            uint16 maxSkill = static_cast<uint16>(GetMaxSkillForLevel(player->GetLevel()));
            uint16 rankStep = maxSkill / 75;   // 75=1 Apprentice, 150=2, 225=3, 300=4, 375=5, 450=6

            // Teach the profession if the player doesn't have it yet
            if (!player->HasSkill(skillId))
                player->CastSpell(player, spellId);

            // Current value = cap for the player's level, max value = same cap
            player->SetSkill(skillId, rankStep, maxSkill, maxSkill);

            player->DestroyItemCount(tokenItemId, tokenCost, true);
            HandleLearnSkillRecipesHelper(player, skillId);

            std::string msg = "Your " + std::string(displayName) +
                " is now at " + std::to_string(player->GetSkillValue(skillId)) +
                "/" + std::to_string(maxSkill) + ", " +
                std::string(player->GetName());
            me->Say(msg, LANG_UNIVERSAL);
            return true;
        }

        void AddProfessionMenu(Player* player, uint32 skillId,
                               const char* displayName, uint32 action)
        {
            if (player->HasSkill(skillId))
            {
                uint16 cur = player->GetSkillValue(skillId);
                uint32 cap = GetMaxSkillForLevel(player->GetLevel());
                bool maxed = cur >= cap;

                std::string label = std::string(displayName) + " (" +
                    std::to_string(cur) + "/" + std::to_string(cap) + ")" +
                    (maxed ? " - Maxed" : " - Max it");

                AddGossipItemFor(player, GOSSIP_ICON_TRAINER, label,
                                 GOSSIP_SENDER_MAIN,
                                 maxed ? GOSSIP_ACTION_INFO_DEF + 9999 : action);
            }
            else
            {
                AddGossipItemFor(player, GOSSIP_ICON_TRAINER, displayName,
                                 GOSSIP_SENDER_MAIN, action);
            }
        }

        bool OnGossipHello(Player* player) override
        {
            uint32 usedProfs = player->GetPrimaryProfessionCount();
            uint32 maxProfs = player->HasItemCount(461145, 1)
                ? sWorld->getIntConfig(CONFIG_MAX_PRIMARY_TRADE_SKILL2)
                : sWorld->getIntConfig(CONFIG_MAX_PRIMARY_TRADE_SKILL);

            uint32 freeProfs = maxProfs > usedProfs ? maxProfs - usedProfs : 0;
            player->SetFreePrimaryProfessions(freeProfs);

            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2,
                "Main Professions Cost 2 MGA Tokens",
                GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2,
                "Secondary Professions Cost 5 Mini Tokens",
                GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2,
                "--",
                GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2,
                "Main Professions",
                GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);

            if (freeProfs < 1)
            {
                AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2, GOSSIP_HELLO_NOFREE,
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);
            }
            else
            {
                std::string msg = "You can learn " + std::to_string(freeProfs) +
                    " out of " + std::to_string(maxProfs) + " main professions.";
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, msg,
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);
            }

            AddProfessionMenu(player, BlackSmithSkill,     "Blacksmithing",  GOSSIP_ACTION_INFO_DEF + 2001);
            AddProfessionMenu(player, LeatherWorkingSKill, "Leatherworking", GOSSIP_ACTION_INFO_DEF + 2002);
            AddProfessionMenu(player, AlchemySkill,        "Alchemy",        GOSSIP_ACTION_INFO_DEF + 2003);
            AddProfessionMenu(player, HerbalismSkill,      "Herbalism",      GOSSIP_ACTION_INFO_DEF + 2004);
            AddProfessionMenu(player, MiningSKill,         "Mining",         GOSSIP_ACTION_INFO_DEF + 2005);
            AddProfessionMenu(player, TailoringSKill,      "Tailoring",      GOSSIP_ACTION_INFO_DEF + 2006);
            AddProfessionMenu(player, EngSkill,            "Engineering",    GOSSIP_ACTION_INFO_DEF + 2007);
            AddProfessionMenu(player, EnchanterSkill,      "Enchanting",     GOSSIP_ACTION_INFO_DEF + 2008);
            AddProfessionMenu(player, SKinningSkill,       "Skinning",       GOSSIP_ACTION_INFO_DEF + 2009);
            AddProfessionMenu(player, JewelSKill,          "Jewelcrafting",  GOSSIP_ACTION_INFO_DEF + 2010);
            AddProfessionMenu(player, InscriptSKill,       "Inscription",    GOSSIP_ACTION_INFO_DEF + 2011);

            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2, "-",
                             GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);
            AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2, "Secondary Professions",
                             GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 9999);

            if (!player->HasSkill(FirstAidSkill))
                AddGossipItemFor(player, GOSSIP_ICON_TRAINER, "Learn First Aid",
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 1000);
            else
                AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2, "<Unlearn First Aid>",
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 3000);

            if (!player->HasSkill(CookingSkill))
                AddGossipItemFor(player, GOSSIP_ICON_TRAINER, "Learn Cooking",
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 1001);
            else
                AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2, "<Unlearn Cooking>",
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 3001);

            if (!player->HasSkill(FishingSkill))
                AddGossipItemFor(player, GOSSIP_ICON_TRAINER, "Learn Fishing",
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 1002);
            else
                AddGossipItemFor(player, GOSSIP_ICON_INTERACT_2, "<Unlearn Fishing>",
                                 GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 3002);

            AddGossipItemFor(player, GOSSIP_ICON_TALK, GOSSIP_HELLO_BYE,
                             GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + 2000);

            player->TalkedToCreature(me->GetEntry(), me->GetGUID());
            SendGossipMenuFor(player, player->GetGossipTextId(me), me->GetGUID());
            return true;
        }

        bool OnGossipSelect(Player* player, uint32 /*menuId*/, uint32 gossipListId) override
        {
            uint32 const action = player->PlayerTalkClass->GetGossipOptionAction(gossipListId);
            ClearGossipMenuFor(player);

            if (action == GOSSIP_ACTION_INFO_DEF + 1)
            {
                CloseGossipMenuFor(player);
                return false;
            }

            // Secondary
            if (action == GOSSIP_ACTION_INFO_DEF + 1000)
            {
                TryMaxProfession(player, FirstAidSkill, FirstAidSPell,
                                 ITEMCOSTID, SECPROFF, true, "First Aid");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 1001)
            {
                TryMaxProfession(player, CookingSkill, CookingSpell,
                                 ITEMCOSTID, SECPROFF, true, "Cooking");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 1002)
            {
                TryMaxProfession(player, FishingSkill, FishingSpell,
                                 ITEMCOSTID, SECPROFF, true, "Fishing");
                OnGossipHello(player);
                return true;
            }

            // Main
            if (action == GOSSIP_ACTION_INFO_DEF + 2001)
            {
                TryMaxProfession(player, BlackSmithSkill, BlackSmithSPell,
                                 ITEMCOSTID2, MAINPROFF, false, "Blacksmithing");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2002)
            {
                TryMaxProfession(player, LeatherWorkingSKill, LeatherWorkingSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Leatherworking");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2003)
            {
                TryMaxProfession(player, AlchemySkill, AlchemySPell,
                                 ITEMCOSTID2, MAINPROFF, false, "Alchemy");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2004)
            {
                TryMaxProfession(player, HerbalismSkill, HerbalismSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Herbalism");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2005)
            {
                TryMaxProfession(player, MiningSKill, MiningSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Mining");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2006)
            {
                TryMaxProfession(player, TailoringSKill, TailoringSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Tailoring");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2007)
            {
                TryMaxProfession(player, EngSkill, EngSPell,
                                 ITEMCOSTID2, MAINPROFF, false, "Engineering");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2008)
            {
                TryMaxProfession(player, EnchanterSkill, EnchanterSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Enchanting");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2009)
            {
                TryMaxProfession(player, SKinningSkill, SkinningSPell,
                                 ITEMCOSTID2, MAINPROFF, false, "Skinning");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2010)
            {
                TryMaxProfession(player, JewelSKill, JewelSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Jewelcrafting");
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 2011)
            {
                TryMaxProfession(player, InscriptSKill, InscriptSpell,
                                 ITEMCOSTID2, MAINPROFF, false, "Inscription");
                OnGossipHello(player);
                return true;
            }

            // Farewell / unlearn
            if (action == GOSSIP_ACTION_INFO_DEF + 2000)
            {
                me->Say("Farewell " + std::string(player->GetName()), LANG_UNIVERSAL);
                CloseGossipMenuFor(player);
                return false;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 3000)
            {
                player->SetSkill(FirstAidSkill, 0, 0, 0);
                me->Say("First Aid Has Been Removed, " + std::string(player->GetName()), LANG_UNIVERSAL);
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 3001)
            {
                player->SetSkill(CookingSkill, 0, 0, 0);
                me->Say("Cooking Has Been Removed, " + std::string(player->GetName()), LANG_UNIVERSAL);
                OnGossipHello(player);
                return true;
            }
            if (action == GOSSIP_ACTION_INFO_DEF + 3002)
            {
                player->SetSkill(FishingSkill, 0, 0, 0);
                me->Say("Fishing Has Been Removed, " + std::string(player->GetName()), LANG_UNIVERSAL);
                OnGossipHello(player);
                return true;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 9999)
            {
                CloseGossipMenuFor(player);
                return false;
            }

            CloseGossipMenuFor(player);
            return true;
        }
    };

    CreatureAI* GetAI(Creature* creature) const override
    {
        return new npc_proff_masterAI(creature);
    }
};

void AddSC_npc_proff_master()
{
    new npc_proff_master();
}
