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
    MAINPROFF = 2,  // token cost MGA TOKEN
    SECPROFF  = 5,  // token cost MINI TOKEN

    ITEMCOSTID  = 1815499,  // MGA Mini Token
    ITEMCOSTID2 = 21140,    // MGA Token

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
    JewelSpell = 25229,   // FIXED: was 65289 (Mining spell). 25229 = Apprentice Jewelcrafting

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
        // not high rank
        if (skillLine->SupercededBySpell)
            continue;

        // skip racial skills
        if (skillLine->RaceMask != 0)
            continue;

        // skip wrong class skills
        if (skillLine->ClassMask && (skillLine->ClassMask & classmask) == 0)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(skillLine->Spell);
        if (!spellInfo || !SpellMgr::IsSpellValid(spellInfo, player, false))
            continue;

        player->LearnSpell(skillLine->Spell, false);
    }
}

// Level-based max skill cap (WotLK 3.3.5 formula).
// Adjust top bracket if your server has a custom max level.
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

        // Unified helper: learns or raises a profession to the player's level cap.
        // Returns true if the profession was successfully set.
        bool TryMaxProfession(Player* player, uint32 skillId, uint32 spellId,
                              uint32 tokenItemId, uint32 tokenCost,
                              bool isSecondary)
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

            uint32 maxSkill = GetMaxSkillForLevel(player->getLevel());
            uint16 curSkill = player->GetSkillValue(skillId);

            // If player doesn't have the profession yet, teach it.
            // If they do, just raise the max cap to their level cap.
            if (!player->HasSkill(skillId))
            {
                player->CastSpell(player, spellId);
                player->SetSkill(skillId, 1, 1, maxSkill);
            }
            else
            {
                // Clamp current value to new cap (in case they were somehow over)
                uint16 newCur = std::min<uint16>(curSkill, static_cast<uint16>(maxSkill));
                player->SetSkill(skillId, 1, newCur, maxSkill);
            }

            player->DestroyItemCount(tokenItemId, tokenCost, true);
            HandleLearnSkillRecipesHelper(player, skillId);

            std::string msg = "Your " + std::string(player->GetSkillName(skillId)) +
                " is now at " + std::to_string(player->GetSkillValue(skillId)) +
                "/" + std::to_string(maxSkill) + ", " +
                std::string(player->GetName());
            me->Say(msg, LANG_UNIVERSAL);
            return true;
        }

        // Helper for building gossip menu entries.
        void AddProfessionMenu(Player* player, uint32 skillId, const char* displayName, uint32 action)
        {
            if (player->HasSkill(skillId))
            {
                uint16 cur = player->GetSkillValue(skillId);
                uint32 cap = GetMaxSkillForLevel(player->getLevel());
                std::string label = std::string(displayName) + " (" +
                    std::to_string(cur) + "/" + std::to_string(cap) + ") - Max it";
                AddGossipItemFor(player, GOSSIP_ICON_TRAINER, label,
                                 GOSSIP_SENDER_MAIN, action);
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

            // --- Header ---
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

            // --- Main professions (always shown; learned ones show current/cap) ---
            AddProfessionMenu(player, BlackSmithSkill,     "Blacksmithing",  GOSSIP_ACTION_INFO_DEF + 2001);
            AddProfessionMenu(player, LeatherWorkingSKill, "Leather Worker", GOSSIP_ACTION_INFO_DEF + 2002);
            AddProfessionMenu(player, AlchemySkill,        "Alchemist",      GOSSIP_ACTION_INFO_DEF + 2003);
            AddProfessionMenu(player, HerbalismSkill,      "Herbalist",      GOSSIP_ACTION_INFO_DEF + 2004);
            AddProfessionMenu(player, MiningSKill,         "Miner",          GOSSIP_ACTION_INFO_DEF + 2005);
            AddProfessionMenu(player, TailoringSKill,      "Tailor",         GOSSIP_ACTION_INFO_DEF + 2006);
            AddProfessionMenu(player, EngSkill,            "Engineer",       GOSSIP_ACTION_INFO_DEF + 2007);
            AddProfessionMenu(player, EnchanterSkill,      "Enchanter",      GOSSIP_ACTION_INFO_DEF + 2008);
            AddProfessionMenu(player, SKinningSkill,       "Skinner",        GOSSIP_ACTION_INFO_DEF + 2009);
            AddProfessionMenu(player, JewelSKill,          "Jeweler",        GOSSIP_ACTION_INFO_DEF + 2010);
            AddProfessionMenu(player, InscriptSKill,       "Inscription",    GOSSIP_ACTION_INFO_DEF + 2011);

            // --- Secondary professions ---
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

            if (action == GOSSIP_ACTION_INFO_DEF + 1) // INFO TEST
            {
                CloseGossipMenuFor(player);
                return false;
            }

            // ================= SECONDARY PROFESSIONS =================

            if (action == GOSSIP_ACTION_INFO_DEF + 1000) // first aid
            {
                TryMaxProfession(player, FirstAidSkill, FirstAidSPell,
                                 ITEMCOSTID, SECPROFF, true);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 1001) // cooking
            {
                TryMaxProfession(player, CookingSkill, CookingSpell,
                                 ITEMCOSTID, SECPROFF, true);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 1002) // fishing
            {
                TryMaxProfession(player, FishingSkill, FishingSpell,
                                 ITEMCOSTID, SECPROFF, true);
                CloseGossipMenuFor(player);
                return false;
            }

            // ================= MAIN PROFESSIONS =================

            if (action == GOSSIP_ACTION_INFO_DEF + 2001) // blacksmith
            {
                TryMaxProfession(player, BlackSmithSkill, BlackSmithSPell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2002) // leather working
            {
                TryMaxProfession(player, LeatherWorkingSKill, LeatherWorkingSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2003) // alchemy
            {
                TryMaxProfession(player, AlchemySkill, AlchemySPell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2004) // herbalism
            {
                TryMaxProfession(player, HerbalismSkill, HerbalismSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2005) // mining
            {
                TryMaxProfession(player, MiningSKill, MiningSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2006) // tailoring
            {
                TryMaxProfession(player, TailoringSKill, TailoringSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2007) // engineering
            {
                TryMaxProfession(player, EngSkill, EngSPell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2008) // enchanting
            {
                TryMaxProfession(player, EnchanterSkill, EnchanterSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2009) // skinning
            {
                TryMaxProfession(player, SKinningSkill, SkinningSPell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2010) // jewelcrafting
            {
                // FIXED: no longer wipes Mining. Uses correct Jewelcrafting spell.
                TryMaxProfession(player, JewelSKill, JewelSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 2011) // inscription
            {
                // FIXED: message now correctly says Inscription (was Jewelcrafting)
                TryMaxProfession(player, InscriptSKill, InscriptSpell,
                                 ITEMCOSTID2, MAINPROFF, false);
                CloseGossipMenuFor(player);
                return false;
            }

            // ================= FAREWELL / UNLEARN =================

            if (action == GOSSIP_ACTION_INFO_DEF + 2000) // bye
            {
                me->Say("Farewell " + std::string(player->GetName()), LANG_UNIVERSAL);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 3000) // remove first aid
            {
                player->SetSkill(FirstAidSkill, 0, 0, 0);
                me->Say("First Aid Has Been Removed, " + std::string(player->GetName()), LANG_UNIVERSAL);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 3001) // remove cooking
            {
                player->SetSkill(CookingSkill, 0, 0, 0);
                me->Say("Cooking Has Been Removed, " + std::string(player->GetName()), LANG_UNIVERSAL);
                CloseGossipMenuFor(player);
                return false;
            }

            if (action == GOSSIP_ACTION_INFO_DEF + 3002) // remove fishing
            {
                player->SetSkill(FishingSkill, 0, 0, 0);
                // FIXED: message now says Fishing (was Cooking)
                me->Say("Fishing Has Been Removed, " + std::string(player->GetName()), LANG_UNIVERSAL);
                CloseGossipMenuFor(player);
                return false;
            }

            // ================= MISC / CLOSE =================

            if (action == GOSSIP_ACTION_INFO_DEF + 9999) // close / divider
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