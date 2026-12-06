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
#include <libdl/math.h>
#include <libdl/player.h>
#include <libdl/stdio.h>
#include <libdl/string.h>
#include <libdl/utils.h>

#include "config.h"
#include "common.h"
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
u8 raidsDzoFastestClearSent;
u8 raidsDzoTotalClearsSent;
u8 raidsDzoDifficultyClearsSent;

//--------------------------------------------------------------------------
void raidsDzoStatsInit(void)
{
  memset(&raidsDzoStats, 0, sizeof(raidsDzoStats));
  memset(raidsDzoStatsLootUids, 0, sizeof(raidsDzoStatsLootUids));
  raidsDzoStatsLootCursor = 0;
  raidsDzoFastestClearSent = 0;
  raidsDzoTotalClearsSent = 0;
  raidsDzoDifficultyClearsSent = 0;
}

//--------------------------------------------------------------------------
void raidsDzoStatsKill(int playerId)
{
  Player* local = playerGetFromSlot(0);
  if (local && local->PlayerId == playerId)
    raidsDzoStats.Kills = safeAddU32(raidsDzoStats.Kills, 1);
}

//--------------------------------------------------------------------------
void raidsDzoStatsDeath(int playerId)
{
  Player* local = playerGetFromSlot(0);
  if (local && local->PlayerId == playerId)
    raidsDzoStats.Deaths = safeAddU32(raidsDzoStats.Deaths, 1);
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
  raidsDzoStats.Loot[rarity] = safeAddU32(raidsDzoStats.Loot[rarity], 1);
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
    case RAIDS_PROGRESSION_BOLTS_EARNED:
      counter = &raidsDzoStats.BoltsEarned;
      break;
    case RAIDS_PROGRESSION_BOLTS_SPENT:
      counter = &raidsDzoStats.BoltsSpent;
      break;
    case RAIDS_PROGRESSION_UPGRADE_SUCCESS:
      raidsDzoStats.SuccessfulUpgrades = safeAddU32(raidsDzoStats.SuccessfulUpgrades, amount);
      return;
    case RAIDS_PROGRESSION_UPGRADE_FAILED:
      raidsDzoStats.FailedUpgrades = safeAddU32(raidsDzoStats.FailedUpgrades, amount);
      return;
    default:
      return;
  }

  *counter = safeAddU64(*counter, amount);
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
int raidsDzoStatsSendClearStat(const char* key, const char* displayName, enum DzoCustomStatType type, enum DzoCustomStatKind kind, s64 value)
{
  if (!(raidsDzoStats.Flags & DZO_RAIDS_COMPLETED)) return 0;
  if (!missionIsBossRaid() || isOnHubWorld()) return 0;
  if (!missionIsComplete()) return 0;
  if (!State.CurrentMapDef) return 0;
  if (raidsDzoStats.Difficulty >= RAIDS_DIFFICULTY_COUNT) return 0;

  struct DzoCustomStatDefinition definition = {
    .Scope = "Raids",
    .MapFilename = State.CurrentMapDef->Filename,
    .Key = key,
    .DisplayName = displayName,
    .MapDisplayName = State.CurrentMapDef->Name,
  };

  if (kind == DZO_CUSTOM_STAT_KIND_MILLISECONDS)
    return dzoSendCustomStatMs(&definition, type, value);

  return dzoSendCustomStatInt(&definition, type, value);
}

//--------------------------------------------------------------------------
void raidsDzoStatsSendTotalClears(void)
{
  if (raidsDzoTotalClearsSent) return;

  raidsDzoTotalClearsSent = raidsDzoStatsSendClearStat("total_clears", "Total Clears",
    DZO_CUSTOM_STAT_TYPE_ADD, DZO_CUSTOM_STAT_KIND_INT, 1);
}

//--------------------------------------------------------------------------
void raidsDzoStatsSendDifficultyClears(void)
{
  if (raidsDzoDifficultyClearsSent) return;

  int stars = raidsDzoStats.Difficulty + 1;
  char key[64];
  char displayName[64];
  snprintf(key, sizeof(key), "total_clears_%dstar", stars);
  snprintf(displayName, sizeof(displayName), "Total %d-Star Clears", stars);

  raidsDzoDifficultyClearsSent = raidsDzoStatsSendClearStat(key, displayName,
    DZO_CUSTOM_STAT_TYPE_ADD, DZO_CUSTOM_STAT_KIND_INT, 1);
}

//--------------------------------------------------------------------------
void raidsDzoStatsSendFastestClear(void)
{
  if (raidsDzoFastestClearSent) return;
  if (State.MissionStartTime <= 0) return;

  // use the latched completion time rather than time spent waiting to leave the map
  s64 timeMs = (s64)State.MissionCompleteTime - State.MissionStartTime;
  if (timeMs < 0) return;

  int stars = raidsDzoStats.Difficulty + 1;
  char key[64];
  char displayName[64];
  snprintf(key, sizeof(key), "fastest_clear_%dstar", stars);
  snprintf(displayName, sizeof(displayName), "Fastest %d-Star Clear", stars);

  // slower clears still supply a fresh attempt to cosmetic unlock rules
  raidsDzoFastestClearSent = raidsDzoStatsSendClearStat(key, displayName,
    DZO_CUSTOM_STAT_TYPE_MIN, DZO_CUSTOM_STAT_KIND_MILLISECONDS, timeMs);
}

//--------------------------------------------------------------------------
void raidsDzoStatsUpdateAccountStats(void)
{
  raidsDzoStats.TotalOwnedTitles = 0;
  raidsDzoStats.HeroLevel = 0;
  raidsDzoStats.Flags &= ~(DZO_RAIDS_TITLES_AVAILABLE | DZO_RAIDS_HERO_LEVEL_AVAILABLE);
  if (!hasMapConfig() || !mapConfig->BankVTable) return;

  struct BankVTable* bank = mapConfig->BankVTable;
  if (!bank->GetHasAccount() || bank->HasPendingAccountRequest()) return;
  RaidsPlayerBank_t* localBank = bank->GetLocalBank();
  if (!localBank) return;

  raidsDzoStats.HeroLevel = bank->GetLevel() + 1;

  // exclude the unequipped title and count valid title bits without 128-bit shifts
  u32 words[BANK_TITLE_CAPACITY / 32];
  memcpy(words, &localBank->Account.OwnedTitles, sizeof(words));
  int title;
  for (title = RAIDS_PLAYER_TITLE_NONE + 1; title < RAIDS_PLAYER_TITLE_COUNT; ++title) {
    if (words[title / 32] & (1u << (title % 32)))
      ++raidsDzoStats.TotalOwnedTitles;
  }
  raidsDzoStats.Flags |= DZO_RAIDS_TITLES_AVAILABLE | DZO_RAIDS_HERO_LEVEL_AVAILABLE;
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

  raidsDzoStatsUpdateAccountStats();
  interop->SendCustomCommandToClient(CUSTOM_DZO_CMD_ID_RAIDS_STATS, sizeof(raidsDzoStats), &raidsDzoStats);
  raidsDzoStatsSendTotalClears();
  raidsDzoStatsSendDifficultyClears();
  raidsDzoStatsSendFastestClear();
}
