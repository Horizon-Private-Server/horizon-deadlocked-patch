"""Exercise the actual patch producer with a small host-side game fixture.

Run: python3 raids/tests/test_dzo_stats.py
The PS2 ABI is also checked by compiling the real translation units with ee-gcc.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


class RaidsDzoStatsTests(unittest.TestCase):
    def test_producer_counts_all_environments_and_keeps_terminal_rewards(self):
        raids = Path(__file__).resolve().parents[1]
        header = (raids / "include/dzo_stats.h").read_text()
        source = (raids / "dzo_stats.c").read_text()
        # Only replace dependencies; compile and execute the production bodies and layout checks.
        header = re.sub(r"^#include .*\n", "", header, flags=re.M)
        source = re.sub(r"^#include .*\n", "", source, flags=re.M)
        fixture = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint64_t u64;
typedef uint32_t u32;
#define RAIDS_ITEM_RARITY_COUNT 5
#define RAIDS_PROGRESSION_HERO_XP 0
#define RAIDS_PROGRESSION_DREAD_POINTS 1
#define RAIDS_PROGRESSION_BOLTS 2
#define CUSTOM_DZO_CMD_ID_RAIDS_STATS 18
typedef struct { int Type; u32 Uid; int Quality; } RaidsInventoryItem_t;
typedef struct { int PlayerId, IsLocal, Dead; } Player;
Player local = { 3, 1, 0 };
int Initialized = 1;
struct { int InitializedTime, MissionType, DifficultyStars; } State;
static int fakeRarity(int quality) { return quality; }
static int fakeHasAccount(void) { return 1; }
struct Bank { int (*GetRarityFromQuality)(int); int (*GetHasAccount)(void); } bank = { fakeRarity, fakeHasAccount };
struct Map { struct Bank* BankVTable; } map = { &bank }, *mapConfig = &map;
Player* playerGetFromSlot(int slot) { (void)slot; return &local; }
int playerIsValid(Player* player) { return player != NULL; }
int playerIsDead(Player* player) { return player->Dead; }
int hasMapConfig(void) { return mapConfig != NULL; }
int missionIsBossRaid(void) { return State.MissionType == 2; }
int gameGetTime(void) { return 1234; }
typedef struct { void (*SendCustomCommandToClient)(int, int, void*); } DzoInteropFunctions_t;
extern DzoInteropFunctions_t fixtureInterop;
#define PATCH_DZO_INTEROP_FUNCS (&fixtureInterop)
'''
        assertions = r'''
DzoRaidsStats_t delivered;
void capture(int id, int size, void* data)
{
  assert(id == 18 && size == 80);
  memcpy(&delivered, data, size);
}
DzoInteropFunctions_t fixtureInterop = { capture };
int main(void)
{
  State.InitializedTime = 7;
  State.DifficultyStars = 4;
  for (int type = 0; type < 4; ++type) {
    State.MissionType = type;
    State.DifficultyStars = 4;
    raidsDzoStatsInit();
    raidsDzoStatsKill(2);
    raidsDzoStatsKill(3);
    raidsDzoStatsReward(RAIDS_PROGRESSION_HERO_XP, 100);
    raidsDzoStatsReward(RAIDS_PROGRESSION_DREAD_POINTS, 200);
    raidsDzoStatsReward(RAIDS_PROGRESSION_BOLTS, 300);
    raidsDzoStatsContracts(10);
    raidsDzoStatsContracts(8);
    for (int rarity = 0; rarity < 5; ++rarity) {
      RaidsInventoryItem_t item = { 1, rarity + 1, rarity };
      raidsDzoStatsLoot(&item);
      raidsDzoStatsLoot(&item);
    }
    raidsDzoStatsComplete();
    assert(!!(raidsDzoStats.Flags & DZO_RAIDS_COMPLETED) == (type == 2));
    assert(!!(raidsDzoStats.Flags & DZO_RAIDS_DEATHLESS) == (type == 2));
    if (type == 2) State.DifficultyStars = 0;
    // Completion must not stop any of these sources.
    raidsDzoStatsKill(3);
    raidsDzoStatsDeath(3);
    raidsDzoStatsReward(RAIDS_PROGRESSION_HERO_XP, 50);
    raidsDzoStatsReward(RAIDS_PROGRESSION_DREAD_POINTS, 50);
    raidsDzoStatsReward(RAIDS_PROGRESSION_BOLTS, 50);
    raidsDzoStatsContracts(11);
    raidsDzoStatsComplete();
    raidsDzoStatsSend();
    assert(delivered.Kills == 2 && delivered.Deaths == 1);
    assert(delivered.HeroXp == 150 && delivered.DreadPoints == 250 && delivered.Bolts == 350);
    assert(delivered.Contracts == 11);
    assert(delivered.RunStart == 7 && delivered.PlayerId == 3 && delivered.GameTime == 1234);
    assert(delivered.MissionType == (u32)type && delivered.Difficulty == 4);
    for (int rarity = 0; rarity < 5; ++rarity) assert(delivered.Loot[rarity] == 1);
    assert(!!(delivered.Flags & DZO_RAIDS_DEATHLESS) == (type == 2));
    Initialized = 0;
    State.MissionType = 0;
    State.DifficultyStars = 0;
    raidsDzoStatsSend();
    assert(delivered.MissionType == (u32)type && delivered.Difficulty == 4);
    Initialized = 1;
  }
  raidsDzoStatsInit();
  State.MissionType = 2;
  raidsDzoStatsDeath(3);
  raidsDzoStatsComplete();
  assert((raidsDzoStats.Flags & DZO_RAIDS_COMPLETED) && !(raidsDzoStats.Flags & DZO_RAIDS_DEATHLESS));
  raidsDzoStatsReward(RAIDS_PROGRESSION_HERO_XP, UINT64_MAX);
  raidsDzoStatsReward(RAIDS_PROGRESSION_HERO_XP, 10);
  assert(raidsDzoStats.HeroXp == UINT64_MAX);
  raidsDzoStatsInit();
  assert(raidsDzoStats.Kills == 0 && raidsDzoStats.HeroXp == 0 && raidsDzoStats.Flags == 0);
  return 0;
}
'''
        with tempfile.TemporaryDirectory() as temporary:
            c = Path(temporary) / "test.c"
            executable = Path(temporary) / "test"
            c.write_text(fixture + header + source + assertions)
            subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
