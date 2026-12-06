#include <libdl/string.h>
#include <libdl/stdio.h>
#include <libdl/game.h>
#include <libdl/collision.h>
#include <libdl/stdlib.h>
#include <libdl/color.h>
#include <libdl/moby.h>
#include <libdl/sound.h>
#include <libdl/random.h>
#include <libdl/utils.h>
#include <libdl/net.h>
#include <libdl/ui.h>
#include <libdl/graphics.h>
#include "include/utils.h"
#include "include/hop.h"
#include "include/dzo_stats.h"
#include "include/game.h"
#include "config.h"
#include "common.h"

extern struct RaidsState State;
extern int Initialized;

void pushSnack(char *str, int ticksAlive, int localPlayerIdx);

int hopCost = 0;
int hopMissionType = RAIDS_MISSION_HUB;

//--------------------------------------------------------------------------
void hopLoadMapStats(char *mapFilename, char *mapName)
{
  if (!mapFilename || !mapFilename[0])
    return;

  // update current map stats
  char exDataBuf[RAIDS_MAX_EXDATA_SIZE];
  memset(exDataBuf, 0, sizeof(exDataBuf));
  struct RaidsCustomMapExtraData *exData = (struct RaidsCustomMapExtraData *)exDataBuf;
  PATCH_INTEROP->ReadCustomMapExtraData(mapFilename, exDataBuf, sizeof(exDataBuf), CUSTOM_MODE_RAIDS);
  State.CurrentMapStats.Invalid = 1;
  State.CurrentMapStats.ChallengesCount = exData->ChallengesCount;
  State.CurrentMapStats.CollectiblesCount = exData->CollectiblesCount;
  State.MissionType = exData->MissionType;

  // request map data
  if (hasMapConfig())
    mapConfig->BankVTable->RequestMapStats(mapFilename, mapName, &State.CurrentMapStats, exData->MissionType);
}

//--------------------------------------------------------------------------
void hopCancel(void)
{
  // release the local hold without reporting earnings
  if (hopCost > 0 && hasMapConfig() && mapConfig->BankVTable)
    mapConfig->BankVTable->ReturnReservedBolts(hopCost);

  State.PendingWorldHopAtTime = 0;
  State.PendingWorldHopMapDef = NULL;
  State.PendingWorldHopDifficultyStars = 0;
  hopCost = 0;
  hopMissionType = RAIDS_MISSION_HUB;
}

//--------------------------------------------------------------------------
void hopBroadcastCancel(void)
{
  hopCancel();

  void* connection = netGetDmeServerConnection();
  if (!connection) return;

  struct HopOnBeginMsg msg = {0};
  netBroadcastCustomAppMessage(NET_DELIVERY_CRITICAL, connection, CUSTOM_MSG_BEGIN_WORLD_HOP, sizeof(msg), &msg);
}

//--------------------------------------------------------------------------
int hopPrepare(char *mapFilename, int difficulty, int cost, int loadAtTime, int mapVersion)
{
  // replacing a pending destination releases its hold before making another
  hopCancel();
  if (cost < 0) return 0;

  if (!mapFilename || !mapFilename[0]) return 0;

  // find map
  if (PATCH_INTEROP && PATCH_INTEROP->GetCustomMapDefCount)
  {
    int customMapCount = PATCH_INTEROP->GetCustomMapDefCount();
    int i;
    for (i = 0; i < customMapCount; ++i)
    {
      CustomMapDef_t *def = PATCH_INTEROP->GetCustomMapDef(i);
      if (strncmp(def->Filename, mapFilename, sizeof(def->Filename)) == 0)
      {
        struct RaidsCustomMapExtraData exData = {};
        if ((mapVersion >= 0 && def->Version != mapVersion) || PATCH_INTEROP->ReadCustomMapExtraData(def->Filename, &exData, sizeof(exData), CUSTOM_MODE_RAIDS) != sizeof(exData) || exData.RaidsVersion != CMODE_RAIDS_VERSION)
          break;

        // reserve the host's cost until the destination is ready to load
        if (gameAmIHost() && cost > 0) {
          if (!hasMapConfig() || !mapConfig->BankVTable) return 0;
          if (!mapConfig->BankVTable->ReserveBolts(cost)) return 0;
          hopCost = cost;
        }

        State.PendingWorldHopMapDef = def;
        State.PendingWorldHopAtTime = loadAtTime;
        State.PendingWorldHopDifficultyStars = difficulty;
        hopMissionType = exData.MissionType;
        return 1;
      }
    }
  }

  hopCancel();
  return 0;
}

//--------------------------------------------------------------------------
int hopOnBeginRemote(void *connection, void *data)
{
  struct HopOnBeginMsg msg;
  memcpy(&msg, data, sizeof(msg));

  // check if msg is canceling hop
  if (!msg.MapFilename[0])
  {
    hopCancel();
    return sizeof(msg);
  }

  // try and prepare world hop
  // if unable to, then broadcast that to everyone
  if (!hopPrepare(msg.MapFilename, msg.Difficulty, 0, msg.LoadAtTime, msg.MapVersion))
  {
    int clientId = gameGetMyClientId();
    netBroadcastCustomAppMessage(NET_DELIVERY_CRITICAL, connection, CUSTOM_MSG_WORLD_HOP_MISSING_MAP, sizeof(clientId), &clientId);
  }

  return sizeof(msg);
}

//--------------------------------------------------------------------------
int hopOnClientMissingMapRemote(void *connection, void *data)
{
  char strBuf[64];
  int clientId;
  memcpy(&clientId, data, sizeof(clientId));

  // find player id of source
  GameSettings *gs = gameGetSettings();
  int i;
  int playerId = -1;
  for (i = 0; i < GAME_MAX_PLAYERS; ++i)
  {
    if (gs->PlayerClients[i] == clientId)
    {
      playerId = i;
      break;
    }
  }

  // show snack that client didn't have the map
  if (playerId >= 0)
  {
    snprintf(strBuf, sizeof(strBuf), "%s needs a map update", gs->PlayerNames[playerId]);
    pushSnack(strBuf, 30, 0);
  }

  // cancel
  hopCancel();
  return sizeof(clientId);
}

//--------------------------------------------------------------------------
void hopBegin(char *mapFilename, int difficulty, int cost, int delayMs)
{
  void *connection = netGetDmeServerConnection();
  if (!connection)
    return;

#if DEBUG
  cost = 0;
#endif

  if (hopPrepare(mapFilename, difficulty, cost, gameGetTime() + delayMs, -1))
  {

    GameSettings *gs = gameGetSettings();
    if (gs)
    {
      //gs->GameLoadStartTime = -1;
      //gs->GameStartTime = gameGetTime();
    }

    // broadcast
    struct HopOnBeginMsg msg = { .LoadAtTime = State.PendingWorldHopAtTime, .Difficulty = difficulty, .MapVersion = State.PendingWorldHopMapDef->Version };
    if (State.PendingWorldHopMapDef)
      safe_strcpy(msg.MapFilename, State.PendingWorldHopMapDef->Filename, sizeof(msg.MapFilename));

    netBroadcastCustomAppMessage(NET_DELIVERY_CRITICAL, connection, CUSTOM_MSG_BEGIN_WORLD_HOP, sizeof(msg), &msg);
  }
}

//--------------------------------------------------------------------------
int hopTryCommitCost(void)
{
  if (hopCost <= 0) return 1;
  if (!hasMapConfig() || !mapConfig->BankVTable) return 0;

  struct BankVTable* bank = mapConfig->BankVTable;
  if (!bank->GetHasAccount() || bank->HasPendingAccountRequest()) return 0;

  int cost = hopCost;
  int returned = bank->ReturnReservedBolts(cost);
  hopCost = 0;
  if (!returned || !bank->SpendBolts(cost)) {
    hopBroadcastCancel();
    return 0;
  }

  return 1;
}

//--------------------------------------------------------------------------
void hopDo(void)
{
  if (!State.PendingWorldHopMapDef)
    return;
  if (!PATCH_INTEROP)
    return;
  if (!PATCH_INTEROP->HopToCustomMap)
    return;

  // keep map-owned replies alive until account actions have reconciled
  if (hasMapConfig() && mapConfig->BankVTable && mapConfig->BankVTable->HasPendingAccountAction())
    return;

  if (!hopTryCommitCost()) return;

  // save last equipslots
  int i;
  for (i = 0; i < GAME_MAX_LOCALS; ++i)
  {
    Player *player = playerGetFromSlot(i);
    if (!playerIsValid(player))
      continue;

    int pIdx = player->PlayerId;
    State.PlayerStates[pIdx].LastEquipslots[0] = playerGetLocalEquipslot(i, 0);
    State.PlayerStates[pIdx].LastEquipslots[1] = playerGetLocalEquipslot(i, 1);
    State.PlayerStates[pIdx].LastEquipslots[2] = playerGetLocalEquipslot(i, 2);
  }

  // finalize contract stats before hop
  if (mapConfig && mapConfig->BankVTable && mapConfig->BankVTable->SendContractStatsToServer)
    mapConfig->BankVTable->SendContractStatsToServer();

  // flush map earnings before replacing run identity
  if (hasMapConfig() && mapConfig->Functions.PayoutBoltRewardsForWorldHopFunc)
    mapConfig->Functions.PayoutBoltRewardsForWorldHopFunc();
  raidsDzoStatsSend();

  // reset init
  raidsDzoStatsInit();
  State.MissionStartTime = 0;
  State.MissionPartySize = 0;
  State.MissionStatus = RAIDS_MISSION_ACTIVE;
  State.MissionCompleteTime = 0;
  State.ClientsReady = 0;
  State.DifficultyStars = State.PendingWorldHopDifficultyStars;
  Initialized = 0;
  PATCH_INTEROP->PatchStateContainer->AllClientsReady = 0;

  // save inventory before hop
  if (hasMapConfig())
  {
    struct BankVTable *bankVTable = mapConfig->BankVTable;
    if (bankVTable && bankVTable->GetHasAccount())
      bankVTable->SendAccountToServer();
  }

  //
  GameSettings *gs = gameGetSettings();
  if (gs)
  {
    gs->GameLoadStartTime = State.PendingWorldHopAtTime;
  }

  // hop
  CustomMapDef_t *def = State.PendingWorldHopMapDef;
  State.CurrentMapDef = def;
  State.PendingWorldHopMapDef = NULL;
  State.PendingWorldHopAtTime = 0;
  State.PendingWorldHopDifficultyStars = 0;
  memset(&State.CurrentMapStats, 0, sizeof(State.CurrentMapStats));

  // update current map stats
  hopLoadMapStats(def->Filename, def->Name);

  // hop to
  PATCH_INTEROP->HopToCustomMap(def);
}

//--------------------------------------------------------------------------
void hopTick(void)
{
  if (State.PendingWorldHopAtTime <= 0 || !State.PendingWorldHopMapDef)
    return;

  int delaySeconds = (State.PendingWorldHopAtTime - gameGetTime()) / TIME_SECOND;
  if (delaySeconds <= 0)
  {
    hopDo();
  }
}

//--------------------------------------------------------------------------
void hopDraw(void)
{
  if (State.PendingWorldHopAtTime <= 0 || !State.PendingWorldHopMapDef)
    return;

  int delaySeconds = (State.PendingWorldHopAtTime - gameGetTime()) / TIME_SECOND;
  if (delaySeconds <= 0)
    return;

  float x = SCREEN_WIDTH * 0.5;
  float y = SCREEN_HEIGHT * 0.2;
  float offY = 0;

  if (hopMissionType == RAIDS_MISSION_RAID)
  {
    drawStars(x, y, 0, offY, 16, 4, 0x80008080, TEXT_ALIGN_MIDDLECENTER, State.PendingWorldHopDifficultyStars + 1);
    offY += 20;
  }

  char *missionTypeName = NULL;
  if (hopMissionType == RAIDS_MISSION_OPEN_WORLD)
    missionTypeName = "Planet";
  else if (hopMissionType == RAIDS_MISSION_RAID)
    missionTypeName = "Raid";
  else if (hopMissionType == RAIDS_MISSION_HUB)
    missionTypeName = "Hub";
  else if (hopMissionType == RAIDS_MISSION_MINIGAME)
    missionTypeName = "Minigame";
    
  if (missionTypeName)
  {
    gfxHelperDrawText(x, y, 0, offY, 0.65, 0x80FFFFFF, missionTypeName, -1, TEXT_ALIGN_MIDDLECENTER);
    offY += 14;
  }

  gfxHelperDrawText(x, y, 0, offY, 0.9, 0x80FFFFFF, State.PendingWorldHopMapDef->Name, -1, TEXT_ALIGN_MIDDLECENTER);
  offY += 16;

  char strBuf[64];
  snprintf(strBuf, sizeof(strBuf), "%d", delaySeconds);
  gfxHelperDrawText(x, y, 0, offY, 0.8, 0x80FFFFFF, strBuf, -1, TEXT_ALIGN_MIDDLECENTER);
}

//--------------------------------------------------------------------------
void hopInit(void)
{
  netInstallCustomMsgHandler(CUSTOM_MSG_BEGIN_WORLD_HOP, &hopOnBeginRemote);
  netInstallCustomMsgHandler(CUSTOM_MSG_WORLD_HOP_MISSING_MAP, &hopOnClientMissingMapRemote);
}
