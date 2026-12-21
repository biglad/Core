#include "ScriptMgr.h"
#include "ScriptedCreature.h"
#include "ScriptedGossip.h"
#include "GameEventMgr.h"
#include "Player.h"
#include "Unit.h"
#include "Pet.h"
#include "Chat.h"
#include "Item.h"
#include "Mail.h"
#include "ObjectMgr.h"
#include "DBCStores.h"
#include "WorldDatabase.h"
#include "DatabaseEnv.h"
#include "WorldSession.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "World.h"
#include "AchievementMgr.h"
#include "botmgr.h"
#include "botdatamgr.h"
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

// ---------------------------------------------------------------------------
//  Instant 80 NPC
//
//  Flow (status values match the old script, so existing rows keep working):
//    0 / no row : not started   -> needs voucher, level < 80, account not done
//    1          : pick 1st profession (or skip)
//    2          : pick 2nd profession (or skip)
//    3          : gold
//    4          : honor
//    5          : level 80
//    6          : learn all spells
//    7          : bags
//    8          : gear + bonus  -> finishes the run
//
//  The voucher is consumed when the run STARTS, not at the end, so it can't
//  be traded away part-way through.
//
//  State is cached in memory (guarded by a mutex because map threads can run
//  gossip in parallel) and written through to the DB. This avoids the old
//  "async write, then read on another connection" race.
// ---------------------------------------------------------------------------

namespace
{
    // ---- tunables -------------------------------------------------------
    constexpr uint32 ITEM_VOUCHER       = 461143;   // MGA Instant Level 80 Voucher
    constexpr uint32 ITEM_BAG           = 23162;
    constexpr uint32 BAG_COUNT          = 4;
    constexpr uint32 ITEM_EMBLEM        = 47241;    // Emblem of Triumph
    constexpr uint32 EMBLEM_COUNT       = 50;
    constexpr int64  GOLD_REWARD        = 50000000; // copper (= 5000g)
    constexpr uint32 HONOR_REWARD       = 175000;   // may be clamped by your honor cap config
    constexpr uint8  TARGET_LEVEL       = 80;
    constexpr uint16 PROF_SKILL_VALUE   = 350;      // match your server's profession cap
    constexpr uint32 SKILL_LOCKPICKING  = 633;
    constexpr uint16 LOCKPICKING_VALUE  = 400;
    constexpr uint32 WORLD_TEXT_ID      = 30000;

    char const* const DIVIDER = "---------------------------------------------";

    // ---- stages & actions ----------------------------------------------
    enum Stage : uint8
    {
        STAGE_NONE   = 0,
        STAGE_PROF1  = 1,
        STAGE_PROF2  = 2,
        STAGE_GOLD   = 3,
        STAGE_HONOR  = 4,
        STAGE_LEVEL  = 5,
        STAGE_SPELLS = 6,
        STAGE_BAGS   = 7,
        STAGE_GEAR   = 8
    };

    enum Action : uint32
    {
        ACT_NOTHING      = 1,
        ACT_BYE          = 2,
        ACT_START        = 3,
        ACT_ADVANCE      = 4,   // does whatever the current stage is
        ACT_SKIP_PROF    = 5,
        ACT_HOW_TO_GET   = 6,
        ACT_WEAPON_MASTER = 7,
        ACT_GM_REMOVE    = 8,
        ACT_PROF_BASE    = 100  // + index into Professions[]
    };

    // ---- professions ----------------------------------------------------
    struct ProfInfo
    {
        uint32 skill;
        uint32 spell;
        char const* name;
    };

    constexpr ProfInfo Professions[] =
    {
        { 164, 51298, "Blacksmithing"  },
        { 165, 51301, "Leatherworking" },
        { 171, 65281, "Alchemy"        },
        { 182, 65288, "Herbalism"      },
        { 186, 65289, "Mining"         },
        { 197, 65283, "Tailoring"      },
        { 202, 61464, "Engineering"    },
        { 333, 51312, "Enchanting"     },
        { 393, 50307, "Skinning"       },
        // The old script used 65289 (the Mining spell) here, which is why
        // Mining kept appearing. 25229 is the stock Apprentice Jewelcrafting
        // spell - VERIFY against your DBC/custom spells and swap if needed.
        { 755, 25229, "Jewelcrafting"  },
        { 773, 65287, "Inscription"    },
    };
    constexpr size_t PROF_COUNT = std::size(Professions);

    // ---- gear sets, indexed by class id (1..11) -------------------------
    constexpr uint32 TierSetFurious[12][5] =
    {
        { 0, 0, 0, 0, 0 },                          // 0  unused
        { 40847, 40789, 40807, 40826, 40866 },      // 1  Warrior
        { 40933, 40907, 40927, 40939, 40963 },      // 2  Paladin
        { 41087, 41143, 41157, 41205, 41217 },      // 3  Hunter
        { 41650, 41655, 41672, 41683, 41767 },      // 4  Rogue
        { 41915, 41921, 41927, 41934, 41940 },      // 5  Priest
        { 40787, 40809, 40827, 40848, 40868 },      // 6  Death Knight
        { 41019, 40993, 41007, 41033, 41044 },      // 7  Shaman
        { 41971, 41946, 41953, 41959, 41965 },      // 8  Mage
        { 42017, 41993, 41998, 42005, 42011 },      // 9  Warlock
        { 0, 0, 0, 0, 0 },                          // 10 unused
        { 41281, 41293, 41304, 41316, 41327 },      // 11 Druid
    };

    constexpr uint32 TierSetArmor70[12][5] =
    {
        { 0, 0, 0, 0, 0 },                          // 0  unused
        { 30120, 30118, 30119, 30121, 30122 },      // 1  Warrior
        { 30129, 30130, 30132, 30133, 30131 },      // 2  Paladin
        { 30139, 30140, 30141, 30142, 30143 },      // 3  Hunter
        { 30144, 30145, 30146, 30148, 30149 },      // 4  Rogue
        { 30160, 30161, 30162, 30159, 30163 },      // 5  Priest
        { 40559, 40565, 40563, 40567, 40568 },      // 6  Death Knight
        { 30169, 30170, 30171, 30172, 30173 },      // 7  Shaman
        { 30206, 30205, 30207, 30210, 30196 },      // 8  Mage
        { 30211, 30212, 30213, 30215, 30214 },      // 9  Warlock
        { 0, 0, 0, 0, 0 },                          // 10 unused
        { 30231, 30232, 30233, 30234, 30235 },      // 11 Druid
    };

    // ---- persistent state (cache + write-through) -----------------------
    struct RunState
    {
        uint32 account;
        uint8  stage;
    };

    std::mutex s_lock;
    std::unordered_map<ObjectGuid::LowType, RunState> s_runs;
    std::unordered_map<uint32, bool> s_accountDone;

    uint8 GetStage(Player* player)
    {
        ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
        uint32 const account = player->GetSession()->GetAccountId();

        {
            std::lock_guard<std::mutex> guard(s_lock);
            auto it = s_runs.find(guid);
            if (it != s_runs.end())
                return it->second.stage;
        }

        uint8 stage = STAGE_NONE;
        // CAST makes the result type independent of how the column is declared.
        if (QueryResult result = WorldDatabase.PQuery("SELECT CAST(`status` AS UNSIGNED) FROM `char_Insta80` WHERE `char_id` = {} LIMIT 1", guid))
            stage = uint8((*result)[0].GetUInt64());

        std::lock_guard<std::mutex> guard(s_lock);
        s_runs[guid] = { account, stage };
        return stage;
    }

    void SetStage(Player* player, uint8 stage)
    {
        ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
        {
            std::lock_guard<std::mutex> guard(s_lock);
            s_runs[guid] = { player->GetSession()->GetAccountId(), stage };
        }
        // uint32 cast: fmt would print a uint8 as a character
        WorldDatabase.PExecute("UPDATE `char_Insta80` SET `status` = {} WHERE `char_id` = {}", uint32(stage), guid);
    }

    void StartRun(Player* player)
    {
        ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
        uint32 const account = player->GetSession()->GetAccountId();
        {
            std::lock_guard<std::mutex> guard(s_lock);
            s_runs[guid] = { account, STAGE_PROF1 };
        }
        WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
        trans->PAppend("DELETE FROM `char_Insta80` WHERE `char_id` = {}", guid);
        trans->PAppend("INSERT INTO `char_Insta80` (`char_id`, `acct_id`, `status`) VALUES ({}, {}, {})", guid, account, uint32(STAGE_PROF1));
        WorldDatabase.CommitTransaction(trans);
    }

    bool IsAccountDone(uint32 account)
    {
        {
            std::lock_guard<std::mutex> guard(s_lock);
            auto it = s_accountDone.find(account);
            if (it != s_accountDone.end())
                return it->second;
        }

        bool const done = bool(WorldDatabase.PQuery("SELECT 1 FROM `char_Insta80_done` WHERE `acct_id` = {} LIMIT 1", account));

        std::lock_guard<std::mutex> guard(s_lock);
        s_accountDone[account] = done;
        return done;
    }

    void MarkAccountDone(Player* player)
    {
        ObjectGuid::LowType const guid = player->GetGUID().GetCounter();
        uint32 const account = player->GetSession()->GetAccountId();
        {
            std::lock_guard<std::mutex> guard(s_lock);
            s_accountDone[account] = true;
            for (auto it = s_runs.begin(); it != s_runs.end();)
            {
                if (it->second.account == account)
                    it = s_runs.erase(it);
                else
                    ++it;
            }
        }
        WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
        trans->PAppend("DELETE FROM `char_Insta80` WHERE `acct_id` = {}", account);
        trans->PAppend("INSERT INTO `char_Insta80_done` (`char_id`, `acct_id`) VALUES ({}, {})", guid, account);
        WorldDatabase.CommitTransaction(trans);
    }

    void ClearAccountDone(uint32 account)
    {
        {
            std::lock_guard<std::mutex> guard(s_lock);
            s_accountDone[account] = false;
            for (auto it = s_runs.begin(); it != s_runs.end();)
            {
                if (it->second.account == account)
                    it = s_runs.erase(it);
                else
                    ++it;
            }
        }
        WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
        trans->PAppend("DELETE FROM `char_Insta80` WHERE `acct_id` = {}", account);
        trans->PAppend("DELETE FROM `char_Insta80_done` WHERE `acct_id` = {}", account);
        WorldDatabase.CommitTransaction(trans);
    }

    // ---- item helpers ---------------------------------------------------

    // Sends an item by mail. NOTE: Item::CreateItem's signature differs
    // between core revisions - adjust this one call if it fails to compile.
    void MailItem(Player* player, uint32 itemId, uint32 count)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        MailDraft draft("Instant 80", "These items did not fit in your bags.");
        if (Item* item = Item::CreateItem(itemId, count, player))
        {
            item->SaveToDB(trans);
            draft.AddItem(item);
        }
        draft.SendMailTo(trans, MailReceiver(player, player->GetGUID().GetCounter()),
                         MailSender(MAIL_NORMAL, 0, MAIL_STATIONERY_GM));
        CharacterDatabase.CommitTransaction(trans);
    }

    // Returns true if the item went into the bags, false if it was mailed.
    bool GiveItem(Player* player, uint32 itemId, uint32 count = 1)
    {
        if (!itemId)
            return true;

        ItemPosCountVec dest;
        if (player->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, itemId, count) == EQUIP_ERR_OK)
        {
            if (Item* item = player->StoreNewItem(dest, itemId, true))
            {
                player->SendNewItem(item, count, true, false);
                return true;
            }
        }

        MailItem(player, itemId, count);
        return false;
    }

    // ---- spell / skill helpers -----------------------------------------
    void LearnSkillRecipes(Player* player, uint32 skillId)
    {
        uint32 const classmask = player->GetClassMask();

        std::vector<SkillLineAbilityEntry const*> const* skillLineAbilities = GetSkillLineAbilitiesBySkill(skillId);
        if (!skillLineAbilities)
            return;

        for (SkillLineAbilityEntry const* skillLine : *skillLineAbilities)
        {
            if (skillLine->SupercededBySpell)                                   // not highest rank
                continue;
            if (skillLine->RaceMask != 0)                                       // racial
                continue;
            if (skillLine->ClassMask && (skillLine->ClassMask & classmask) == 0) // wrong class
                continue;

            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(skillLine->Spell);
            if (!spellInfo || !SpellMgr::IsSpellValid(spellInfo, player, false))
                continue;

            player->LearnSpell(skillLine->Spell, false);
        }
    }

    void LearnAllClassSpells(Player* player)
    {
        std::vector<Trainer::Trainer const*> const& trainers = sObjectMgr->GetClassTrainers(player->GetClass());

        // Learning a spell can unlock more; repeat, but never loop forever.
        for (uint32 pass = 0; pass < 20; ++pass)
        {
            bool hadNew = false;
            for (Trainer::Trainer const* trainer : trainers)
            {
                if (!trainer->IsTrainerValidForPlayer(player))
                    continue;

                for (Trainer::Spell const& trainerSpell : trainer->GetSpells())
                {
                    if (!trainer->CanTeachSpell(player, &trainerSpell))
                        continue;

                    if (trainerSpell.IsCastable())
                        player->CastSpell(player, trainerSpell.SpellId, true);
                    else
                        player->LearnSpell(trainerSpell.SpellId, false);

                    hadNew = true;
                }
            }
            if (!hadNew)
                break;
        }
    }
}

class npc_insta_80 : public CreatureScript
{
public:
    npc_insta_80() : CreatureScript("npc_insta_80") { }

    struct npc_insta_80AI : public ScriptedAI
    {
        npc_insta_80AI(Creature* creature) : ScriptedAI(creature) {}

        // ---- small helpers ----------------------------------------------
        void AddItem(Player* player, uint32 icon, std::string const& text, uint32 action)
        {
            AddGossipItemFor(player, icon, text, GOSSIP_SENDER_MAIN, GOSSIP_ACTION_INFO_DEF + action);
        }

        void AddDivider(Player* player)
        {
            AddItem(player, GOSSIP_ICON_INTERACT_2, DIVIDER, ACT_NOTHING);
        }

        bool SendMenu(Player* player)
        {
            player->TalkedToCreature(me->GetEntry(), me->GetGUID());
            SendGossipMenuFor(player, player->GetGossipTextId(me), me->GetGUID());
            return true;
        }

        bool Reply(Player* player, std::string const& text)
        {
            me->Say(text, LANG_UNIVERSAL);
            CloseGossipMenuFor(player);
            return true;
        }

        // ---- menus ------------------------------------------------------
        void BuildProfessionMenu(Player* player, uint8 stage)
        {
            char const* which = (stage == STAGE_PROF1) ? "First" : "Second";

            if (player->GetFreePrimaryProfessionPoints() < 1)
            {
                AddDivider(player);
                AddItem(player, GOSSIP_ICON_DOT, "YOU HAVE TOO MANY PROFESSIONS!!!", ACT_NOTHING);
                AddDivider(player);
                AddItem(player, GOSSIP_ICON_DOT, std::string("Skip ") + which + " Profession", ACT_SKIP_PROF);
                AddDivider(player);
                AddItem(player, GOSSIP_ICON_TALK, "I will finish later.", ACT_BYE);
                return;
            }

            AddItem(player, GOSSIP_ICON_DOT, std::string("Pick ") + which + " Profession", ACT_NOTHING);
            for (size_t i = 0; i < PROF_COUNT; ++i)
                if (!player->HasSkill(Professions[i].skill))
                    AddItem(player, GOSSIP_ICON_TRAINER, Professions[i].name, ACT_PROF_BASE + uint32(i));
            AddItem(player, GOSSIP_ICON_DOT, "I will finish later.", ACT_BYE);
        }

        bool OnGossipHello(Player* player) override
        {
            uint32 const account = player->GetSession()->GetAccountId();
            uint8 const stage = GetStage(player);

            // Account already used its Insta80
            if (IsAccountDone(account))
            {
                AddDivider(player);
                if (player->IsGameMaster())
                    AddItem(player, GOSSIP_ICON_DOT, "REMOVE ME FROM SYSTEM - GM ONLY OPTION", ACT_GM_REMOVE);
                AddItem(player, GOSSIP_ICON_DOT, "You have already made a level 80 on this account.", ACT_NOTHING);
                AddDivider(player);
                AddItem(player, GOSSIP_ICON_TALK, "Bye.", ACT_BYE);
                return SendMenu(player);
            }

            // Not started yet
            if (stage == STAGE_NONE)
            {
                if (player->IsGameMaster())
                {
                    AddItem(player, GOSSIP_ICON_DOT, "IF YOU CAN SEE THIS YOU MUST .GM OFF!!!!", ACT_NOTHING);
                    AddItem(player, GOSSIP_ICON_TALK, "Ok.", ACT_BYE);
                    return SendMenu(player);
                }

                if (player->GetLevel() >= TARGET_LEVEL)
                {
                    AddItem(player, GOSSIP_ICON_DOT, "This character is already level 80.", ACT_NOTHING);
                    AddItem(player, GOSSIP_ICON_TALK, "Bye.", ACT_BYE);
                    return SendMenu(player);
                }

                if (!player->HasItemCount(ITEM_VOUCHER, 1))
                {
                    AddItem(player, GOSSIP_ICON_DOT, "You don't have an instant level voucher!!", ACT_NOTHING);
                    player->PlayDirectSound(11965);
                    AddItem(player, GOSSIP_ICON_TALK, "How do I get one?", ACT_HOW_TO_GET);
                    AddDivider(player);
                    AddItem(player, GOSSIP_ICON_TALK, "Bye.", ACT_BYE);
                    return SendMenu(player);
                }

                AddDivider(player);
                AddItem(player, GOSSIP_ICON_TABARD, ". I want to make > " + player->GetName() + " < a level 80. (uses 1 voucher)", ACT_START);
                AddDivider(player);
                AddItem(player, GOSSIP_ICON_TALK, "Please visit the Weapon Master first!", ACT_WEAPON_MASTER);
                AddDivider(player);
                AddItem(player, GOSSIP_ICON_TALK, "Nevermind, Bye.", ACT_BYE);
                return SendMenu(player);
            }

            // In progress
            switch (stage)
            {
                case STAGE_PROF1:
                case STAGE_PROF2:
                    BuildProfessionMenu(player, stage);
                    break;
                case STAGE_GOLD:
                    AddItem(player, GOSSIP_ICON_MONEY_BAG, "Give me some Gold!", ACT_ADVANCE);
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
                case STAGE_HONOR:
                    AddItem(player, GOSSIP_ICON_BATTLE, "Honor Points", ACT_ADVANCE);
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
                case STAGE_LEVEL:
                    AddItem(player, GOSSIP_ICON_BATTLE, "Level 80", ACT_ADVANCE);
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
                case STAGE_SPELLS:
                    AddItem(player, GOSSIP_ICON_BATTLE, "Learn ALL my spells.", ACT_ADVANCE);
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
                case STAGE_BAGS:
                    AddItem(player, GOSSIP_ICON_BATTLE, "Bags!!", ACT_ADVANCE);
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
                case STAGE_GEAR:
                    AddItem(player, GOSSIP_ICON_BATTLE, "PvE & PvP Gear! + Bonus", ACT_ADVANCE);
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
                default:
                    AddItem(player, GOSSIP_ICON_DOT, "Nevermind.", ACT_BYE);
                    break;
            }
            return SendMenu(player);
        }

        // ---- stage actions ----------------------------------------------
        void DoProfession(Player* player, ProfInfo const& prof, uint8 stage)
        {
            player->CastSpell(player, prof.spell, true);
            player->SetSkill(prof.skill, 1, PROF_SKILL_VALUE, PROF_SKILL_VALUE);
            LearnSkillRecipes(player, prof.skill);

            SetStage(player, stage + 1);
            Reply(player, std::string("Your ") + prof.name + " skill is now at max " + player->GetName() + ", talk to me again to continue.");
        }

        void DoLevel(Player* player)
        {
            player->SetLevel(TARGET_LEVEL);
            player->InitTalentForLevel();
            player->InitStatsForLevel();
            player->InitGlyphsForLevel();
            player->InitTaxiNodesForLevel();
            player->UpdateSkillsForLevel();
            player->UpdateAchievementCriteria(ACHIEVEMENT_CRITERIA_TYPE_REACH_LEVEL);
            if (player->HaveBot())
                player->GetBotMgr()->SetBotsShouldUpdateStats();
            if (Pet* pet = player->GetPet())
                pet->SynchronizeLevelWithOwner();
        }

        void DoBags(Player* player)
        {
            bool mailed = false;
            for (uint32 i = 0; i < BAG_COUNT; ++i)
                mailed |= !GiveItem(player, ITEM_BAG, 1);

            if (mailed)
                ChatHandler(player->GetSession()).SendSysMessage("Some bags did not fit and were sent to your mailbox.");
        }

        void DoGearAndFinish(Player* player)
        {
            player->UpdateWeaponsSkillsToMaxSkillsForLevel();

            bool mailed = false;
            mailed |= !GiveItem(player, ITEM_EMBLEM, EMBLEM_COUNT);

            uint8 const cls = player->GetClass();
            if (cls < 12)
            {
                for (uint32 itemId : TierSetFurious[cls])
                    mailed |= !GiveItem(player, itemId, 1);
                for (uint32 itemId : TierSetArmor70[cls])
                    mailed |= !GiveItem(player, itemId, 1);
            }

            if (cls == CLASS_ROGUE)
                player->SetSkill(SKILL_LOCKPICKING, 1, LOCKPICKING_VALUE, LOCKPICKING_VALUE);

            if (mailed)
                ChatHandler(player->GetSession()).SendSysMessage("Some items did not fit and were sent to your mailbox.");

            MarkAccountDone(player);
            player->SaveToDB();

            me->Yell("All Done! " + player->GetName() + " Welcome to the family", LANG_UNIVERSAL);
            if (!player->IsGameMaster())
                sWorld->SendWorldText(WORLD_TEXT_ID, player->GetTeamId() == TEAM_HORDE ? "Horde" : "Alliance", player->GetName().c_str());

            CloseGossipMenuFor(player);
        }

        void Advance(Player* player, uint8 stage)
        {
            std::string const name = player->GetName();
            switch (stage)
            {
                case STAGE_GOLD:
                    SetStage(player, STAGE_HONOR);
                    player->ModifyMoney(GOLD_REWARD);
                    Reply(player, "Here you go, 5K gold! " + name + ", talk to me again to continue.");
                    break;

                case STAGE_HONOR:
                    SetStage(player, STAGE_LEVEL);
                    player->ModifyHonorPoints(HONOR_REWARD);
                    Reply(player, "Here are your honor points, " + name + ". Talk to me again to continue.");
                    break;

                case STAGE_LEVEL:
                    SetStage(player, STAGE_SPELLS);
                    DoLevel(player);
                    Reply(player, "You are now level 80, " + name + ". Talk to me again to continue.");
                    break;

                case STAGE_SPELLS:
                    SetStage(player, STAGE_BAGS);
                    LearnAllClassSpells(player);
                    Reply(player, "You have learned all spells, " + name + ". Set your talents, and you may need to visit your class trainer. Talk to me again to continue.");
                    break;

                case STAGE_BAGS:
                    SetStage(player, STAGE_GEAR);
                    DoBags(player);
                    Reply(player, "4x Mega Bags! EQUIP YOUR BAGS NOW, " + name + "! Then talk to me again to continue.");
                    break;

                case STAGE_GEAR:
                    DoGearAndFinish(player);
                    break;

                default:
                    CloseGossipMenuFor(player);
                    break;
            }
        }

        bool OnGossipSelect(Player* player, uint32 /*menuId*/, uint32 gossipListId) override
        {
            uint32 const raw = player->PlayerTalkClass->GetGossipOptionAction(gossipListId);
            ClearGossipMenuFor(player);

            if (raw < GOSSIP_ACTION_INFO_DEF)
            {
                CloseGossipMenuFor(player);
                return true;
            }
            uint32 const action = raw - GOSSIP_ACTION_INFO_DEF;

            // ---- always-safe actions ----
            switch (action)
            {
                case ACT_NOTHING:
                    CloseGossipMenuFor(player);
                    return true;
                case ACT_BYE:
                    me->Say("Farewell " + player->GetName(), LANG_UNIVERSAL);
                    CloseGossipMenuFor(player);
                    me->HandleEmoteCommand(EMOTE_ONESHOT_WAVE);
                    return true;
                case ACT_HOW_TO_GET:
                    return Reply(player, player->GetName() + ", via the website vote shop. If you want another online shop: mgawow.online/shop");
                case ACT_WEAPON_MASTER:
                    return Reply(player, "He's stood next to me, " + player->GetName() + ". Go learn all your weapon types for free!");
                default:
                    break;
            }

            uint32 const account = player->GetSession()->GetAccountId();

            // ---- GM-only: reset this account ----
            if (action == ACT_GM_REMOVE)
            {
                if (!player->IsGameMaster())
                {
                    CloseGossipMenuFor(player);
                    return true;
                }
                ClearAccountDone(account);
                GiveItem(player, ITEM_VOUCHER, 1);
                return Reply(player, "REMOVED YOU FROM SYSTEM");
            }

            // Everything below is blocked once the account has finished
            if (IsAccountDone(account))
            {
                CloseGossipMenuFor(player);
                return true;
            }

            uint8 const stage = GetStage(player);

            // ---- start a run ----
            if (action == ACT_START)
            {
                if (stage != STAGE_NONE || player->IsGameMaster() || player->GetLevel() >= TARGET_LEVEL || !player->HasItemCount(ITEM_VOUCHER, 1))
                {
                    CloseGossipMenuFor(player);
                    return true;
                }

                player->DestroyItemCount(ITEM_VOUCHER, 1, true);
                StartRun(player);
                return Reply(player, player->GetName() + ", you have been added to the instant Level 80 system, talk to me again.");
            }

            // ---- professions ----
            if (stage == STAGE_PROF1 || stage == STAGE_PROF2)
            {
                if (action == ACT_SKIP_PROF)
                {
                    SetStage(player, stage + 1);
                    return Reply(player, std::string("Skipped ") + (stage == STAGE_PROF1 ? "first" : "second") + " profession, " + player->GetName());
                }

                if (action >= ACT_PROF_BASE && action < ACT_PROF_BASE + PROF_COUNT)
                {
                    ProfInfo const& prof = Professions[action - ACT_PROF_BASE];
                    if (player->GetFreePrimaryProfessionPoints() < 1 || player->HasSkill(prof.skill))
                    {
                        CloseGossipMenuFor(player);
                        return true;
                    }
                    DoProfession(player, prof, stage);
                    return true;
                }
            }

            // ---- every other stage ----
            if (action == ACT_ADVANCE && stage >= STAGE_GOLD && stage <= STAGE_GEAR)
            {
                Advance(player, stage);
                return true;
            }

            CloseGossipMenuFor(player);
            return true;
        }
    };

    CreatureAI* GetAI(Creature* creature) const override
    {
        return new npc_insta_80AI(creature);
    }
};

void AddSC_npc_insta_80()
{
    new npc_insta_80();
}
