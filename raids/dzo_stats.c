/***************************************************
 * FILENAME :    dzo_stats.c
 *
 * DESCRIPTION :
 *      Reports local Raids progression to DZO.
 */

//--------------------------------------------------------------------------
// includes
//--------------------------------------------------------------------------
#include <libdl/game.h>
#include <libdl/player.h>
#include <libdl/string.h>
#include <libdl/utils.h>

#include "config.h"
#include "include/dzo_stats.h"
#include "include/game.h"
#include "include/interop.h"
#include "include/utils.h"
#include "messageid.h"

//--------------------------------------------------------------------------
// defines
//--------------------------------------------------------------------------
#define DZO_RAIDS_LOOT_HISTORY_COUNT (64)

//--------------------------------------------------------------------------
// globals
//--------------------------------------------------------------------------
extern int Initialized;

//--------------------------------------------------------------------------
// locals
//--------------------------------------------------------------------------
DzoRaidsStats_t raidsDzoStats;
u32 raidsDzoStatsLootUids[DZO_RAIDS_LOOT_HISTORY_COUNT];
u32 raidsDzoStatsLootCursor;

//--------------------------------------------------------------------------
void raidsDzoStatsInit(void)
{
  memset(&raidsDzoStats, 0, sizeof(raidsDzoStats));
  memset(raidsDzoStatsLootUids, 0, sizeof(raidsDzoStatsLootUids));
  raidsDzoStatsLootCursor = 0;
}

//--------------------------------------------------------------------------
void raidsDzoStatsKill(int playerId)
{
  Player* local = playerGetFromSlot(0);
  if (local && local->PlayerId == playerId && raidsDzoStats.Kills != (u32)-1)
    ++raidsDzoStats.Kills;
}

//--------------------------------------------------------------------------
void raidsDzoStatsDeath(int playerId)
{
  Player* local = playerGetFromSlot(0);
  if (local && local->PlayerId == playerId && raidsDzoStats.Deaths != (u32)-1)
    ++raidsDzoStats.Deaths;
}

//--------------------------------------------------------------------------
void raidsDzoStatsLoot(RaidsInventoryItem_t* item)
{
  if (!item || !item->Type || !item->Uid || !hasMapConfig() || !mapConfig->BankVTable)
    return;

  // ignore duplicate replies within the recent loot history
  u32 i;
  for (i = 0; i < COUNT_OF(raidsDzoStatsLootUids); ++i) {
    if (raidsDzoStatsLootUids[i] == item->Uid) return;
  }

  int rarity = mapConfig->BankVTable->GetRarityFromQuality(item->Quality);
  if (rarity < 0 || rarity >= RAIDS_ITEM_RARITY_COUNT)
    return;

  raidsDzoStatsLootUids[raidsDzoStatsLootCursor] = item->Uid;
  raidsDzoStatsLootCursor = (raidsDzoStatsLootCursor + 1) % COUNT_OF(raidsDzoStatsLootUids);
  if (raidsDzoStats.Loot[rarity] != (u32)-1)
    ++raidsDzoStats.Loot[rarity];
}

//--------------------------------------------------------------------------
void raidsDzoStatsReward(int kind, u64 amount)
{
  u64* counter;
  switch (kind) {
    case RAIDS_PROGRESSION_HERO_XP:
      counter = &raidsDzoStats.HeroXp;
      break;
    case RAIDS_PROGRESSION_DREAD_POINTS:
      counter = &raidsDzoStats.DreadPoints;
      break;
    case RAIDS_PROGRESSION_BOLTS:
      counter = &raidsDzoStats.Bolts;
      break;
    default:
      return;
  }

  u64 remaining = (u64)-1 - *counter;
  *counter += amount > remaining ? remaining : amount;
}

//--------------------------------------------------------------------------
void raidsDzoStatsContracts(u32 completed)
{
  // the server's lifetime count is monotonic; pages may arrive out of order
  if (!(raidsDzoStats.Flags & DZO_RAIDS_CONTRACTS_AVAILABLE) || completed > raidsDzoStats.Contracts)
    raidsDzoStats.Contracts = completed;
  raidsDzoStats.Flags |= DZO_RAIDS_CONTRACTS_AVAILABLE;
}

//--------------------------------------------------------------------------
void raidsDzoStatsComplete(void)
{
  if (!missionIsBossRaid() || (raidsDzoStats.Flags & DZO_RAIDS_COMPLETED))
    return;
  raidsDzoStats.Difficulty = State.DifficultyStars;
  raidsDzoStats.Flags |= DZO_RAIDS_COMPLETED;
  Player* local = playerGetFromSlot(0);
  if (!raidsDzoStats.Deaths && local && !playerIsDead(local))
    raidsDzoStats.Flags |= DZO_RAIDS_DEATHLESS;
}

//--------------------------------------------------------------------------
void raidsDzoStatsSend(void)
{
  Player* local = playerGetFromSlot(0);
  if (!Initialized || !playerIsValid(local) || !local->IsLocal || !hasMapConfig())
    return;

  DzoInteropFunctions_t* interop = PATCH_DZO_INTEROP_FUNCS;
  if (!interop || !interop->SendCustomCommandToClient)
    return;

  // the patch's InitializedTime spans world hops; these counters reset per map
  raidsDzoStats.RunStart = State.MissionStartTime;
  raidsDzoStats.GameTime = gameGetTime();
  raidsDzoStats.PlayerId = local->PlayerId;
  raidsDzoStats.MissionType = State.MissionType;
  if (!(raidsDzoStats.Flags & DZO_RAIDS_COMPLETED))
    raidsDzoStats.Difficulty = State.DifficultyStars;
  if (mapConfig->BankVTable && mapConfig->BankVTable->GetHasAccount())
    raidsDzoStats.Flags |= DZO_RAIDS_REWARDS_AVAILABLE;
  else
    raidsDzoStats.Flags &= ~DZO_RAIDS_REWARDS_AVAILABLE;

  interop->SendCustomCommandToClient(CUSTOM_DZO_CMD_ID_RAIDS_STATS, sizeof(raidsDzoStats), &raidsDzoStats);
}
