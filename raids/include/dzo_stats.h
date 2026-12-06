/***************************************************
 * FILENAME :    dzo_stats.h
 *
 * DESCRIPTION :
 *      Defines local Raids progression snapshots for DZO.
 */

#ifndef RAIDS_DZO_STATS_H
#define RAIDS_DZO_STATS_H

//--------------------------------------------------------------------------
// includes
//--------------------------------------------------------------------------
#include <stddef.h>
#include <tamtypes.h>

#include "bank.h"

//--------------------------------------------------------------------------
// enums
//--------------------------------------------------------------------------
enum DzoRaidsStatsFlags
{
  DZO_RAIDS_REWARDS_AVAILABLE = (1u << 0),
  DZO_RAIDS_CONTRACTS_AVAILABLE = (1u << 1),
  DZO_RAIDS_COMPLETED = (1u << 2),
  DZO_RAIDS_DEATHLESS = (1u << 3),
  DZO_RAIDS_TITLES_AVAILABLE = (1u << 4),
  DZO_RAIDS_HERO_LEVEL_AVAILABLE = (1u << 5),
};

//--------------------------------------------------------------------------
// structs
//--------------------------------------------------------------------------
// counters are per map except Contracts, TotalOwnedTitles and HeroLevel, which are account values
// earnings, spending and upgrade outcomes count local activity without seeding account totals
// TotalOwnedTitles and HeroLevel are current values; DZO merges each with MAX across accounts
// each current value is valid only when its corresponding AVAILABLE flag is set
// HeroLevel is one-based, matching the displayed hero level
// times use game milliseconds and difficulty uses zero-based stars
typedef struct DzoRaidsStats
{
  u64 HeroXp;
  u64 DreadPoints;
  u64 BoltsEarned;
  u64 BoltsSpent;
  u32 RunStart;
  u32 GameTime;
  u32 PlayerId;
  u32 Flags;
  u32 MissionType;
  u32 Difficulty;
  u32 Kills;
  u32 Deaths;
  u32 Loot[RAIDS_ITEM_RARITY_COUNT];
  u32 Contracts;
  u32 SuccessfulUpgrades;
  u32 FailedUpgrades;
  u32 TotalOwnedTitles;
  u32 HeroLevel;
} DzoRaidsStats_t;

//--------------------------------------------------------------------------
// layout checks
//--------------------------------------------------------------------------
typedef char DzoRaidsStatsSizeCheck[sizeof(DzoRaidsStats_t) == 104 ? 1 : -1];
typedef char DzoRaidsStatsHeroXpOffsetCheck[offsetof(DzoRaidsStats_t, HeroXp) == 0 ? 1 : -1];
typedef char DzoRaidsStatsDreadPointsOffsetCheck[offsetof(DzoRaidsStats_t, DreadPoints) == 8 ? 1 : -1];
typedef char DzoRaidsStatsBoltsEarnedOffsetCheck[offsetof(DzoRaidsStats_t, BoltsEarned) == 16 ? 1 : -1];
typedef char DzoRaidsStatsBoltsSpentOffsetCheck[offsetof(DzoRaidsStats_t, BoltsSpent) == 24 ? 1 : -1];
typedef char DzoRaidsStatsRunStartOffsetCheck[offsetof(DzoRaidsStats_t, RunStart) == 32 ? 1 : -1];
typedef char DzoRaidsStatsGameTimeOffsetCheck[offsetof(DzoRaidsStats_t, GameTime) == 36 ? 1 : -1];
typedef char DzoRaidsStatsPlayerIdOffsetCheck[offsetof(DzoRaidsStats_t, PlayerId) == 40 ? 1 : -1];
typedef char DzoRaidsStatsFlagsOffsetCheck[offsetof(DzoRaidsStats_t, Flags) == 44 ? 1 : -1];
typedef char DzoRaidsStatsMissionTypeOffsetCheck[offsetof(DzoRaidsStats_t, MissionType) == 48 ? 1 : -1];
typedef char DzoRaidsStatsDifficultyOffsetCheck[offsetof(DzoRaidsStats_t, Difficulty) == 52 ? 1 : -1];
typedef char DzoRaidsStatsKillsOffsetCheck[offsetof(DzoRaidsStats_t, Kills) == 56 ? 1 : -1];
typedef char DzoRaidsStatsDeathsOffsetCheck[offsetof(DzoRaidsStats_t, Deaths) == 60 ? 1 : -1];
typedef char DzoRaidsStatsLootOffsetCheck[offsetof(DzoRaidsStats_t, Loot) == 64 ? 1 : -1];
typedef char DzoRaidsStatsContractsOffsetCheck[offsetof(DzoRaidsStats_t, Contracts) == 84 ? 1 : -1];
typedef char DzoRaidsStatsSuccessfulUpgradesOffsetCheck[offsetof(DzoRaidsStats_t, SuccessfulUpgrades) == 88 ? 1 : -1];
typedef char DzoRaidsStatsFailedUpgradesOffsetCheck[offsetof(DzoRaidsStats_t, FailedUpgrades) == 92 ? 1 : -1];
typedef char DzoRaidsStatsTotalOwnedTitlesOffsetCheck[offsetof(DzoRaidsStats_t, TotalOwnedTitles) == 96 ? 1 : -1];
typedef char DzoRaidsStatsHeroLevelOffsetCheck[offsetof(DzoRaidsStats_t, HeroLevel) == 100 ? 1 : -1];

//--------------------------------------------------------------------------
// function declarations
//--------------------------------------------------------------------------
// reset once per map, before registering callbacks that can report rewards
void raidsDzoStatsInit(void);
void raidsDzoStatsKill(int playerId);
void raidsDzoStatsDeath(int playerId);
void raidsDzoStatsLoot(RaidsInventoryItem_t* item);
void raidsDzoStatsReward(int kind, u64 amount);
void raidsDzoStatsContracts(u32 completed);
// latch completion and deathless before the mission callback revives players
void raidsDzoStatsComplete(void);
// also posts total-clears ADDs (map and difficulty) and fastest-clear MIN (milliseconds) once per completed raid
void raidsDzoStatsSend(void);

#endif // RAIDS_DZO_STATS_H
