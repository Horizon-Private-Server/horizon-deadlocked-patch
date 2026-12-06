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
};

//--------------------------------------------------------------------------
// structs
//--------------------------------------------------------------------------
// counters are per map except Contracts, which is the server's lifetime total
// times use game milliseconds and difficulty uses zero-based stars
typedef struct DzoRaidsStats
{
  u64 HeroXp;
  u64 DreadPoints;
  u64 Bolts;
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
} DzoRaidsStats_t;

//--------------------------------------------------------------------------
// layout checks
//--------------------------------------------------------------------------
typedef char DzoRaidsStatsSizeCheck[sizeof(DzoRaidsStats_t) == 80 ? 1 : -1];
typedef char DzoRaidsStatsHeroXpOffsetCheck[offsetof(DzoRaidsStats_t, HeroXp) == 0 ? 1 : -1];
typedef char DzoRaidsStatsDreadPointsOffsetCheck[offsetof(DzoRaidsStats_t, DreadPoints) == 8 ? 1 : -1];
typedef char DzoRaidsStatsBoltsOffsetCheck[offsetof(DzoRaidsStats_t, Bolts) == 16 ? 1 : -1];
typedef char DzoRaidsStatsRunStartOffsetCheck[offsetof(DzoRaidsStats_t, RunStart) == 24 ? 1 : -1];
typedef char DzoRaidsStatsGameTimeOffsetCheck[offsetof(DzoRaidsStats_t, GameTime) == 28 ? 1 : -1];
typedef char DzoRaidsStatsPlayerIdOffsetCheck[offsetof(DzoRaidsStats_t, PlayerId) == 32 ? 1 : -1];
typedef char DzoRaidsStatsFlagsOffsetCheck[offsetof(DzoRaidsStats_t, Flags) == 36 ? 1 : -1];
typedef char DzoRaidsStatsMissionTypeOffsetCheck[offsetof(DzoRaidsStats_t, MissionType) == 40 ? 1 : -1];
typedef char DzoRaidsStatsDifficultyOffsetCheck[offsetof(DzoRaidsStats_t, Difficulty) == 44 ? 1 : -1];
typedef char DzoRaidsStatsKillsOffsetCheck[offsetof(DzoRaidsStats_t, Kills) == 48 ? 1 : -1];
typedef char DzoRaidsStatsDeathsOffsetCheck[offsetof(DzoRaidsStats_t, Deaths) == 52 ? 1 : -1];
typedef char DzoRaidsStatsLootOffsetCheck[offsetof(DzoRaidsStats_t, Loot) == 56 ? 1 : -1];
typedef char DzoRaidsStatsContractsOffsetCheck[offsetof(DzoRaidsStats_t, Contracts) == 76 ? 1 : -1];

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
