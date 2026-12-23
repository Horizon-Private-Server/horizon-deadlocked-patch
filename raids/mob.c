#include "include/mob.h"
#include "include/utils.h"
#include "common.h"
#include "include/game.h"
#include "include/xp.h"
#include "include/bubble.h"
#include "config.h"
#include <string.h>
#include <libdl/stdio.h>
#include <libdl/game.h>
#include <libdl/collision.h>
#include <libdl/graphics.h>
#include <libdl/moby.h>
#include <libdl/math.h>
#include <libdl/math3d.h>
#include <libdl/net.h>
#include <libdl/random.h>
#include <libdl/radar.h>
#include <libdl/color.h>
#include <libdl/team.h>
#include "include/loot.h"
#include "include/tracker.h"
#include "include/dzo_stats.h"
#include "include/contract.h"
#include "include/interop.h"

#define MOB_KILL_SHARE_RADIUS (50.0f)
#define MOB_MAX_REWARD (0xFFFFFFFFu)

//--------------------------------------------------------------------------
// locals
//--------------------------------------------------------------------------

static const u16 mobSlagDurationTicks[RAIDS_ITEM_RARITY_COUNT] = {
  [RAIDS_ITEM_RARITY_COMMON] = (TPS * 3),
  [RAIDS_ITEM_RARITY_UNCOMMON] = (TPS * 5),
  [RAIDS_ITEM_RARITY_RARE] = (TPS * 7),
  [RAIDS_ITEM_RARITY_LEGENDARY] = (TPS * 9),
  [RAIDS_ITEM_RARITY_MYTHIC] = (TPS * 12),
};

//--------------------------------------------------------------------------
// globals
//--------------------------------------------------------------------------

int mobInMobMove = 0;
Moby *mobFirstInList = 0;
Moby *mobLastInList = 0;

int mobOrderedSkipOffset = 0;
int mobOrderedDrawUpToIndex = MAX_MOBS_ALIVE;
int mobComplexitySum = 0;

#if FIXEDTARGET
extern Moby *FIXEDTARGETMOBY;
#endif

int MobComplexityValueByOClass[MAX_MOB_SPAWN_PARAMS][2] = {};

Moby *AllMobsSorted[MAX_MOBS_ALIVE] = {};
int AllMobsSortedFreeSpots = MAX_MOBS_ALIVE;

extern struct RaidsState State;

GuberEvent *mobCreateEvent(Moby *moby, u32 eventType);
int spawnGetRandomPoint(VECTOR out, struct MobSpawnParams *mob);
void playerRewardXp(int playerId, int weaponId, int xp);
float mobGetSlagDamage(Moby* moby, float damage, struct RaidsDamageFlags customFlags);

//--------------------------------------------------------------------------
int mobAmIOwner(Moby *moby)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  return gameGetMyClientId() == pvars->MobVars.Owner;
}

//--------------------------------------------------------------------------
void mobStatsOnNewMobCreated(int spawnParamIdx, int spawnFromUID)
{
  State.MobStats.TotalSpawning++;
  if (!mapConfig)
    return;

  if (spawnParamIdx >= 0 && spawnParamIdx < mapConfig->MobSpawnParamsCount)
  {
    State.MobStats.NumAlive[spawnParamIdx]++;
    if (spawnFromUID == -1) {
      State.MobStats.NumSpawnedThisRound[spawnParamIdx]++;
      State.MobStats.TotalSpawned++;
    }
  }
}

//--------------------------------------------------------------------------
void mobStatsOnNewMobSpawned(Moby *moby, int spawnFromUID, int fromThisClient)
{
  if (fromThisClient)
    State.MobStats.TotalSpawning--;
  if (!moby)
    return;
  if (!mapConfig)
    return;
    
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars)
    return;

  // increment stats if we haven't already run mobStatsOnNewMobCreated
  int spIdx = pvars->MobVars.SpawnParamsIdx;
  if (!fromThisClient && spIdx >= 0 && spIdx < mapConfig->MobSpawnParamsCount)
  {
    State.MobStats.NumAlive[spIdx]++;
    if (spawnFromUID == -1) {
      State.MobStats.NumSpawnedThisRound[spIdx]++;
      State.MobStats.TotalSpawned++;
    }
  }
  State.MobStats.TotalAlive++;
}

//--------------------------------------------------------------------------
void mobStatsOnMobDestroyed(Moby *moby)
{
  if (!moby)
    return;
  if (!mapConfig)
    return;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars)
    return;

  int spIdx = pvars->MobVars.SpawnParamsIdx;
  if (spIdx >= 0 && spIdx < mapConfig->MobSpawnParamsCount)
  {
    State.MobStats.NumAlive[spIdx]--;
    State.MobStats.TotalAlive--;
  }
}

//--------------------------------------------------------------------------
void mobSpawnCorn(Moby *moby, int bangle)
{
  if (mapConfig && mapConfig->Functions.MobBlowCornFunc)
    mapConfig->Functions.MobBlowCornFunc(moby, bangle);
}

//--------------------------------------------------------------------------
int mobGetDamageBubbleTeam(struct RaidsDamageFlags customFlags)
{
  if (customFlags.ReducedDamage) return TEAM_GREEN;
  if (customFlags.SuperCritical) return TEAM_RED;
  if (customFlags.Critical) return TEAM_ORANGE;
  return TEAM_YELLOW;
}

//--------------------------------------------------------------------------
int mobGetLostArmorBangle(short armorStart, short armorEnd)
{
  return (u16)armorStart & ~(u16)armorEnd;
}

//--------------------------------------------------------------------------
void mobUpdateArmorAfterDamage(Moby* moby, int armorStart)
{
  struct MobPVar* pvars = moby->PVar;
  if (!pvars->VTable || !pvars->VTable->GetArmor) return;
  u16 armorNew = pvars->VTable->GetArmor(moby);
  int droppedBangles = mobGetLostArmorBangle(armorStart, armorNew);
  if (droppedBangles) mobSpawnCorn(moby, droppedBangles);
  moby->Bangles = armorNew;
}

//--------------------------------------------------------------------------
void mobSendStateUpdate(Moby *moby)
{
  struct MobStateUpdateEventArgs args;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  // create event
  GuberEvent *guberEvent = mobCreateEvent(moby, MOB_EVENT_TARGET_UPDATE);
  if (guberEvent)
  {
    memset(&args, 0, sizeof(args));

    args.Action = pvars->MobVars.Action;
    args.ActionId = pvars->MobVars.ActionId;
    args.Random = pvars->MobVars.DynamicRandom;
    args.ActionElapsedTicks = pvars->MobVars.CurrentActionForTicks;
    
    memcpy(args.Position, moby->Position, 12);
    memcpy(args.TargetPosition, pvars->MobVars.MoveVars.TargetPosition, 12);
    
    args.PathCurrentEdgeIdx = pvars->MobVars.MoveVars.PathEdgeCurrent;
    args.PathEndNodeIdx = pvars->MobVars.MoveVars.PathStartEndNodes[0];
    args.PathStartNodeIdx = pvars->MobVars.MoveVars.PathStartEndNodes[1];
    args.PathHasReachedEnd = pvars->MobVars.MoveVars.PathHasReachedEnd;
    args.PathHasReachedStart = pvars->MobVars.MoveVars.PathHasReachedStart;
    args.TargetUID = guberGetUID(pvars->MobVars.MoveVars.Target);
    
    guberEventWrite(guberEvent, &args, sizeof(struct MobStateUpdateEventArgs));
  }
}

//--------------------------------------------------------------------------
void mobSendStateUpdateUnreliable(Moby *moby)
{
  struct MobUnreliableMsgStateUpdateArgs msg;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  void *connection = netGetDmeServerConnection();
  if (!connection)
    return;

  memset(&msg, 0, sizeof(msg));

  // base msg
  msg.Base.MsgId = MOB_UNRELIABLE_MSG_ID_STATE_UPDATE;
  msg.Base.MobUID = guberGetUID(moby);

  // action update
  msg.StateUpdate.Action = pvars->MobVars.Action;
  msg.StateUpdate.ActionId = pvars->MobVars.ActionId;
  msg.StateUpdate.ActionElapsedTicks = pvars->MobVars.CurrentActionForTicks;
  msg.StateUpdate.Random = pvars->MobVars.DynamicRandom = (u8)rand(256);

  // state update
  memcpy(msg.StateUpdate.Position, moby->Position, 12);
  memcpy(msg.StateUpdate.TargetPosition, pvars->MobVars.MoveVars.TargetPosition, 12);
  msg.StateUpdate.PathCurrentEdgeIdx = pvars->MobVars.MoveVars.PathEdgeCurrent;
  msg.StateUpdate.PathEndNodeIdx = pvars->MobVars.MoveVars.PathStartEndNodes[0];
  msg.StateUpdate.PathStartNodeIdx = pvars->MobVars.MoveVars.PathStartEndNodes[1];
  msg.StateUpdate.PathHasReachedEnd = pvars->MobVars.MoveVars.PathHasReachedEnd;
  msg.StateUpdate.PathHasReachedStart = pvars->MobVars.MoveVars.PathHasReachedStart;
  msg.StateUpdate.TargetUID = guberGetUID(pvars->MobVars.MoveVars.Target);

  // broadcast to players unreliably
  netBroadcastCustomAppMessage(0, connection, CUSTOM_MSG_MOB_UNRELIABLE_MSG, sizeof(msg), &msg);
}

//--------------------------------------------------------------------------
void mobSendOwnerUpdate(Moby *moby, char owner)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  // create event
  GuberEvent *guberEvent = mobCreateEvent(moby, MOB_EVENT_OWNER_UPDATE);
  if (guberEvent)
  {
    guberEventWrite(guberEvent, &owner, sizeof(pvars->MobVars.Owner));
  }
}

//--------------------------------------------------------------------------
void mobSendDamageEvent(Moby *moby, Moby *sourcePlayer, Moby *source, float amount, u32 damageFlags, struct RaidsDamageFlags customFlags)
{
  if (!(amount > 0) && !customFlags.WeakPointHit) return;

  VECTOR delta;
  struct MobDamageEventArgs args;
  memset(&args, 0, sizeof(args));

  // determine knockback
  Player *pDamager = playerGetFromUID(guberGetUID(sourcePlayer));
  // counter-only hits must not run crit, weapon or class damage modifiers
  if (pDamager && amount > 0)
  {
    enum MobDamageSource sourceId = getDamageSourceFromOClass(source->OClass);
    int weaponId = getWeaponIdFromDamageSource(sourceId);
    if (weaponId > 0)
    {
      args.Knockback.Power = (u8)playerGetWeaponAlphaModCount(pDamager->GadgetBox, weaponId, ALPHA_MOD_IMPACT);
      args.Knockback.Ticks = PLAYER_KNOCKBACK_BASE_TICKS;
    }

    if (sourceId == MOB_DAMAGE_SOURCE_HOLOSHIELD)
    {
      amount *= pDamager->DamageMultiplier; // quad doesn't seem to affect holos
    }

    // crit
    if (pDamager->IsLocal)
    {
      float critProbability = 0;
      RaidsInventoryItem_t *item = mapConfig->BankVTable->GetEquippedWeaponFromGadgetBox(pDamager->GadgetBox, weaponId);
      if (item) {
        critProbability = item->WeaponData.CritChance / 255.0;
        if (item->WeaponData.ModType == RAIDS_WEAPON_MOD_SLAG)
          customFlags.Slag = 1;
      }

      struct RaidsPlayerDamageContext context = {
        .Attacker = pDamager,
        .Source = source,
        .Target = moby,
        .WeaponId = weaponId,
        .DamageSource = sourceId,
        .Damage = amount,
        .CritChance = critProbability,
        .CritMultiplier = 3,
        .DamageFlags = damageFlags,
        .CustomFlags = customFlags,
      };
      
      raidsFinalizePlayerDamage(&context);
      amount = context.Damage;
      damageFlags = context.DamageFlags;
      customFlags = context.CustomFlags;
    }
  }

  // determine angle
  vector_subtract(delta, moby->Position, sourcePlayer->Position);
  float len = vector_length(delta);
  float angle = atan2f(delta[1] / len, delta[0] / len);
  args.Knockback.Angle = (short)(angle * 1000);
  args.Knockback.Force = 0;

  // full knockback
  if (customFlags.ForceKnockback)
  {
    args.Knockback.Ticks = 5;
    args.Knockback.Power = 10;
    args.Knockback.Force = 1;
  }

  // create event
  GuberEvent *guberEvent = mobCreateEvent(moby, MOB_EVENT_DAMAGE);
  if (guberEvent)
  {
    args.SourceUID = guberGetUID(sourcePlayer);
    args.SourceOClass = source->OClass;
    args.ActionId = ((struct MobPVar*)moby->PVar)->MobVars.ActionId;
    args.DamageQuarters = raidsDamageToQuarters(mobGetSlagDamage(moby, amount, customFlags));
    args.DamageFlags = damageFlags;
    args.CustomFlags = customFlags;
    guberEventWrite(guberEvent, &args, sizeof(struct MobDamageEventArgs));
  }
}

//--------------------------------------------------------------------------
void mobHandleLocalDamage(Moby* moby, MobyColDamage* collision, float damage, u32 damageFlags, int isOwner)
{
  if (!collision || !collision->Damager) return;
  struct MobPVar* pvars = moby->PVar;
  Player* damager = guberMobyGetPlayerDamager(collision->Damager);

  // wrench already has its own hero level damage bonus
  if (damager && getDamageSourceFromOClass(collision->Damager->OClass) != MOB_DAMAGE_SOURCE_WRENCH)
    damage *= 1 + (PLAYER_LEVEL_DAMAGE_FACTOR * State.PlayerStates[damager->PlayerId].State.Level);

  // let the target validate weak points even when native processing suppressed hp damage
  struct MobLocalDamageEventArgs e = {
    .Damage = maxf(0, damage),
    .DamageFlags = damageFlags,
    .Damager = collision->Damager,
    .PlayerDamager = damager,
    .Collision = collision
  };
  if (pvars->VTable && !pvars->VTable->OnLocalDamage(moby, &e)) return;
  if (!(e.Damage > 0) && !e.CustomFlags.WeakPointHit) return;

  // players register their own hits; the mob owner registers non-player hits
  if (e.PlayerDamager && playerIsLocal(e.PlayerDamager)) {
    mobSendDamageEvent(moby, e.PlayerDamager->PlayerMoby, e.Damager, e.Damage, e.DamageFlags, e.CustomFlags);
  } else if (!e.PlayerDamager && isOwner) {
    mobSendDamageEvent(moby, e.Damager, e.Damager, e.Damage, e.DamageFlags, e.CustomFlags);
  }
}

//--------------------------------------------------------------------------
int getMaxComplexity(void)
{
  int maxComplexity = MAX_MOB_COMPLEXITY_DRAWN;
  int i = 0;
  Player **players = playerGetAll();

  // reduce by lod
  int lod = State.Settings ? State.Settings->MobLod : 2;
  int lodFactor = (int)powf(maxf(0, 2 - lod), 2);
  maxComplexity -= MOB_COMPLEXITY_LOD_FACTOR * lodFactor;

  if (lod == 3)
    maxComplexity += MOB_COMPLEXITY_LOD_FACTOR * 2;

  // dzo bypasses max complexity
  //if (PATCH_INTEROP->Client == CLIENT_TYPE_DZO)
  //  maxComplexity = MAX_MOB_COMPLEXITY_DRAWN_DZO;

  // reduce by map complexity
  maxComplexity -= State.MapBaseComplexity;

  // reduce by number of visible players
  for (i = 0; i < GAME_MAX_PLAYERS; ++i)
  {
    Player *p = players[i];
    if (!p)
      continue;
    if (!p->SkinMoby)
      continue;

    if (p->SkinMoby->Drawn)
    {
      maxComplexity -= MOB_COMPLEXITY_SKIN_FACTOR;
    }
  }

  if (maxComplexity < MAX_MOB_COMPLEXITY_MIN)
    return MAX_MOB_COMPLEXITY_MIN;
  return maxComplexity;
}

//--------------------------------------------------------------------------
int mobyComputeComplexity(Moby *moby)
{
  int complexity = 0;
  int i;

  if (mobyIsMob(moby) && mapConfig)
  {
    struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

    // pull from spawn params
    if (pvars->MobVars.SpawnParamsIdx >= 0 && pvars->MobVars.SpawnParamsIdx < mapConfig->MobSpawnParamsCount)
    {
      return mapConfig->MobSpawnParams[pvars->MobVars.SpawnParamsIdx].RenderCost;
    }
  }

  if (!moby || !moby->PClass)
    return 0;

  void *pclass = moby->PClass;
  int highPacketCnt = *(char *)(pclass + 0x04);
  int lowPacketCnt = *(char *)(pclass + 0x05);
  int metalPacketCnt = *(char *)(pclass + 0x0A);
  //int jointCnt = *(char*)(pclass + 0x08);
  void *packets = *(void **)pclass;

  if (packets)
  {

    int count = highPacketCnt + lowPacketCnt + metalPacketCnt;
    for (i = 0; i < count; ++i)
    {
      // int vertexDataSize = *(char*)(packets + 0x0C);
      int vifListSize = *(short *)(packets + 0x04);
      // int vertexCount = *(u8*)(packets + 0x0f);
      complexity += vifListSize * 0x10;
      packets += 0x10;
    }
  }

  //complexity += jointCnt * 0x40;

  return complexity / 0x10;
}

//--------------------------------------------------------------------------
int mobyGetComplexity(Moby *moby)
{
  if (!moby)
    return 0;

  int i;
  int freeIdx = -1;
  float factor = 1;

  if (playerGetNumLocals() > 1)
    factor *= 2;

  VECTOR dt;
  Player *p0 = playerGetFromSlot(0);
  if (p0)
  {
    vector_subtract(dt, moby->Position, p0->CameraPos);
    if (vector_sqrmag(dt) < (5 * 5))
      factor *= 2;
  }

  // ensure we don't already have
  for (i = 0; i < MAX_MOB_SPAWN_PARAMS; ++i)
  {
    int oclass = MobComplexityValueByOClass[i][0];
    if (oclass == moby->OClass)
      return MobComplexityValueByOClass[i][1] * factor;
    else if (oclass == 0 && freeIdx < 0)
      freeIdx = i;
  }

  if (freeIdx < 0)
    return 0;

  // disable lod low
  /*
  int lowPacketCnt = *(char*)(moby->PClass + 0x05);
  if (lowPacketCnt > 0) {

    int highPacketCnt = *(char*)(moby->PClass + 0x04);
    int copyPacketCnt = lowPacketCnt + *(char*)(moby->PClass + 0x0A);
    void * packets = *(void**)moby->PClass;

    memmove(packets, packets + highPacketCnt*0x10, copyPacketCnt * 0x10);

    *(char*)(moby->PClass + 0x04) = lowPacketCnt;
    *(char*)(moby->PClass + 0x05) = 0;
    *(char*)(moby->PClass + 0x0A) = 0;
    *(char*)(moby->PClass + 0x0E) = -1;
    *(char*)(moby->PClass + 0x06) = 0;
    DPRINTF("%04X -> %08X (%d)\n", moby->OClass, (u32)moby->PClass, mobyComputeComplexity(moby));
  }
  */

  int complexity = mobyComputeComplexity(moby);

#if LOG_STATS2
  DPRINTF("%04X -> %08X (%d) (max %d)\n", moby->OClass, (u32)moby->PClass, complexity, (getMaxComplexity() / complexity) + 1);
#endif

  // compute and save
  MobComplexityValueByOClass[freeIdx][0] = moby->OClass;
  MobComplexityValueByOClass[freeIdx][1] = complexity;
  return complexity * factor;
}

//--------------------------------------------------------------------------
void mobDestroy(Moby *moby, int hitByUID)
{
  char killedByPlayerId = -1;
  char sourceId = -1;

  if (!moby)
    return;

  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars || pvars->MobVars.Destroyed || pvars->MobVars.DestroyPending)
    return;

  // create event
  GuberEvent *guberEvent = mobCreateEvent(moby, MOB_EVENT_DESTROY);
  if (guberEvent)
  {

    // get weapon id from source oclass
    sourceId = getDamageSourceFromOClass(pvars->MobVars.LastHitByOClass);

    // get damager player id
    Player *damager = (Player *)playerGetFromUID(hitByUID);
    if (damager)
      killedByPlayerId = (char)damager->PlayerId;

    if (pvars->MobVars.Destroy == MOB_DESTROY_DESPAWN)
      killedByPlayerId = MOB_DESTROY_PLAYER_ID_DESPAWN;
    else if (pvars->MobVars.Destroy == MOB_DESTROY_REMOVED)
      killedByPlayerId = MOB_DESTROY_PLAYER_ID_REMOVED;

    //
    guberEventWrite(guberEvent, &killedByPlayerId, sizeof(killedByPlayerId));
    guberEventWrite(guberEvent, &sourceId, sizeof(sourceId));
    pvars->MobVars.DestroyPending = 1;
  }
}

//--------------------------------------------------------------------------
void mobSetTarget(Moby *moby, Moby *target)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  if (pvars->MobVars.MoveVars.Target == target)
    return;

  // set target and dirty
  pvars->MobVars.MoveVars.Target = target;
  pvars->MobVars.ScoutCooldownTicks = 60;
  pvars->MobVars.MoveVars.PathNewTicks = 0;
  pvars->MobVars.Dirty = 1;
}

//--------------------------------------------------------------------------
void mobSetAction(Moby *moby, int action)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  // don't set if already action
  if (pvars->MobVars.Action == action)
    return;

  // we send this unreliably now
  // GuberEvent* event = mobCreateEvent(moby, MOB_EVENT_STATE_UPDATE);
  // if (event) {
  // 	args.Action = action;
  // 	args.ActionId = ++pvars->MobVars.ActionId;
  //   args.Random = (char)rand(255);
  // 	guberEventWrite(event, &args, sizeof(struct MobActionUpdateEventArgs));
  // }

  if (mobAmIOwner(moby))
  {

    pvars->MobVars.LastAction = pvars->MobVars.Action;
    pvars->MobVars.LastActionId = pvars->MobVars.ActionId++;
    //pvars->MobVars.DynamicRandom = (char)rand(255);

    // mark dirty if owner and mob wants state update
    if (pvars->VTable && pvars->VTable->ShouldForceStateUpdateOnAction && pvars->VTable->ShouldForceStateUpdateOnAction(moby, action))
      pvars->MobVars.Dirty = 1;
  }

  // pass to mob handler
  if (pvars->VTable && pvars->VTable->ForceLocalAction)
    pvars->VTable->ForceLocalAction(moby, action);
}

//--------------------------------------------------------------------------
void mobUpdatePreferredAction(Moby* moby)
{
  struct MobPVar* pvars = moby->PVar;

  // preserve the selected action through its reaction delay, even if readiness expires
  // forced transitions can still interrupt it by clearing NextAction
  if (pvars->MobVars.NextAction >= 0) return;
  if (!pvars->VTable || !pvars->VTable->GetPreferredAction) return;

  int delayTicks = 0;
  int action = pvars->VTable->GetPreferredAction(moby, &delayTicks);
  if (action < 0 || action == pvars->MobVars.Action) return;

  pvars->MobVars.NextAction = action;
  pvars->MobVars.NextActionDelayTicks = delayTicks;
}

//--------------------------------------------------------------------------
int mobHasVelocity(struct MobPVar *pvars)
{
  VECTOR t;
  vector_projectonhorizontal(t, pvars->MobVars.MoveVars.Velocity);
  return vector_sqrmag(t) >= 0.0001;
}

//--------------------------------------------------------------------------
void mobHandleDraw(Moby *moby)
{
  int i;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  if (mobyIsNpc(moby))
    return;

  // if we aren't in the sorted list, try and find an empty spot
  if (pvars->MobVars.Order < 0 && AllMobsSortedFreeSpots > 0)
  {
    for (i = 0; i < MAX_MOBS_ALIVE; ++i)
    {
      Moby *m = AllMobsSorted[i];
      if (m == NULL)
      {
        AllMobsSorted[i] = moby;
        pvars->MobVars.Order = i;
        --AllMobsSortedFreeSpots;
        //DPRINTF("set %08X to order %d (free %d)\n", (u32)moby, i, AllMobsSortedFreeSpots);
        break;
      }
    }
  }

  int draw = pvars->MobVars.Order < mobOrderedDrawUpToIndex;
  moby->DrawDist = 128;

  // dzo draws all mobs, so keep nearby mobs animated and rotate the rest
  if (PATCH_INTEROP->Client == CLIENT_TYPE_DZO && State.MobStats.TotalAlive > 0)
  {
    int rotateCount = mobOrderedDrawUpToIndex >> 1;
    if (rotateCount < 1)
      rotateCount = 1;
    draw = pvars->MobVars.Order < rotateCount;
    if (!draw)
    {
      int rotatedOrder = (pvars->MobVars.Order + mobOrderedSkipOffset) % State.MobStats.TotalAlive;
      draw = rotatedOrder < rotateCount;
    }
  }

  // use the lod sprite when this mob is outside the current animation group
  if (!draw && pvars->VTable && pvars->VTable->PostDraw)
  {
    gfxRegisterDrawFunction((void **)0x0022251C, (gfxDrawFuncDef *)pvars->VTable->PostDraw, moby);
    moby->DrawDist = 0;
  }
}

//--------------------------------------------------------------------------
void mobUpdate(Moby *moby)
{
  int i;
  int isOwner;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  GameOptions *gameOptions = gameGetOptions();
  GameSettings *gameSettings = gameGetSettings();
  Player **players = playerGetAll();
  if (!pvars || pvars->MobVars.Destroyed || !pvars->VTable)
    return;

  int isNpc = mobyIsNpc(moby);

  //
  if (pvars->VTable->PreUpdate)
    pvars->VTable->PreUpdate(moby);

  if (mapConfig && mapConfig->Functions.OnMobUpdateFunc)
    mapConfig->Functions.OnMobUpdateFunc(moby);

  // handle radar
  if (pvars->MobVars.BlipType >= 0 && gameOptions->GameFlags.MultiplayerGameFlags.RadarBlips > 0)
  {
    if (gameOptions->GameFlags.MultiplayerGameFlags.RadarBlips == 1 || pvars->MobVars.ClosestDistToLocal < (20 * 20))
    {
      int blipId = radarGetBlipIndex(moby);
      if (blipId >= 0)
      {
        RadarBlip *blip = radarGetBlips() + blipId;
        blip->X = moby->Position[0];
        blip->Y = moby->Position[1];
        blip->Life = 0x1F;
        blip->Type = pvars->MobVars.BlipType;
        blip->Team = pvars->MobVars.BlipTeam;
      }
    }
  }

  // keep track of number of mobs drawn on screen to try and reduce the lag
  int gameTime = gameGetTime();
  if (gameTime != State.MobStats.MobsDrawGameTime)
  {
    State.MobStats.MobsDrawGameTime = gameTime;
    State.MobStats.MobsDrawnLast = State.MobStats.MobsDrawnCurrent;
    State.MobStats.MobsDrawnCurrent = 0;
  }
  if (moby->Drawn && !isNpc)
  {
    State.MobStats.MobsDrawnCurrent++;
  }

  // dec timers
  u16 nextCheckActionDelayTicks = decTimerU16(&pvars->MobVars.NextCheckActionDelayTicks);
  u16 nextActionTicks = decTimerU16(&pvars->MobVars.NextActionDelayTicks);
  decTimerU16(&pvars->MobVars.ActionCooldownTicks);
  decTimerU16(&pvars->MobVars.AttackCooldownTicks);
  u16 scoutCooldownTicks = decTimerU16(&pvars->MobVars.ScoutCooldownTicks);
  decTimerU16(&pvars->MobVars.FlinchCooldownTicks);
  u16 autoDirtyCooldownTicks = decTimerU16(&pvars->MobVars.AutoDirtyCooldownTicks);
  if (isNpc)
    decTimerU8(&pvars->MobVars.Knockback.Ticks);
  for (i = 0; i < GAME_MAX_LOCALS; ++i)
    decTimerU16(&pvars->MobVars.LocalPlayerDamageHitInvTimer[i]);
  u16 acidEffectActiveTicks = decTimerU16(&pvars->MobVars.AcidEffectActiveTicks);
  decTimerU16(&pvars->MobVars.FreezeEffectActiveTicks);
  decTimerU16(&pvars->MobVars.SlagEffectActiveTicks);
  pvars->TicksSinceLastStateUpdate += 1;

  // validate owner
  Player *ownerPlayer = NULL;
  for (i = 0; i < GAME_MAX_PLAYERS; ++i)
  {
    Player *p = players[i];
    if (p && playerIsConnected(p) && gameSettings->PlayerClients[i] == pvars->MobVars.Owner)
    {
      ownerPlayer = p;
      break;
    }
  }

  // default owner to host
  if ((!ownerPlayer || pvars->TicksSinceLastStateUpdate > (MOB_AUTO_DIRTY_COOLDOWN_TICKS * 3)) && gameAmIHost())
  {
    pvars->MobVars.Owner = gameGetHostId();
    mobSendOwnerUpdate(moby, pvars->MobVars.Owner);
  }

  // determine if I'm the owner
  isOwner = mobAmIOwner(moby);

  // change owner to target
  if (isOwner && pvars->MobVars.MoveVars.Target)
  {
    Player *targetPlayer = (Player *)guberGetObjectByMoby(pvars->MobVars.MoveVars.Target);
    if (targetPlayer && targetPlayer->PlayerMoby && targetPlayer->pNetPlayer && targetPlayer->Guber.Id.GID.HostId != pvars->MobVars.Owner)
    {
      mobSendOwnerUpdate(moby, targetPlayer->Guber.Id.GID.HostId);
    }
  }

  //
  mobHandleDraw(moby);

  //
  if (1)
  {
    //mobDoAction(moby);
    if (pvars->VTable && pvars->VTable->DoAction)
      pvars->VTable->DoAction(moby);

    // count ticks since last grounded
    if (pvars->MobVars.MoveVars.Grounded)
      pvars->MobVars.TimeLastGroundedTicks = 0;
    else
      pvars->MobVars.TimeLastGroundedTicks++;
  }

  //
  if (pvars->FlashVars.type)
    mobyUpdateFlash(moby, 0);

  // move
  if (pvars->VTable && pvars->VTable->Move)
  {
    // smooth position to remote
    if (!isOwner && pvars->HasRemotePosDelta && pvars->TicksSinceLastStateUpdate < 60)
    {
      VECTOR add;
      vector_scale(add, pvars->LastRemotePosDelta, MATH_DT);
      vector_add(pvars->MobVars.MoveVars.NextPosition, pvars->MobVars.MoveVars.NextPosition, add);
    }
    pvars->VTable->Move(moby);
  }

  //
  if (1)
  {
    // set next state
    if (pvars->MobVars.NextAction >= 0)
    {
      if (nextActionTicks == 0 && (isOwner || (pvars->VTable && pvars->VTable->CanNonOwnerTransitionToAction(moby, pvars->MobVars.NextAction))))
      {
        mobSetAction(moby, pvars->MobVars.NextAction);
        pvars->MobVars.NextAction = -1;
      }
    }

    // reset target
    if (isOwner && pvars->MobVars.MoveVars.Target && pvars->MobVars.Config.OutOfSightDeAggroTickCount > 0 && pvars->MobVars.TimeTargetOutOfSightTicks > pvars->MobVars.Config.OutOfSightDeAggroTickCount)
    {
      mobSetTarget(moby, NULL);
    }

    //
    if (nextCheckActionDelayTicks == 0 && pvars->VTable && pvars->VTable->GetPreferredAction)
    {
      mobUpdatePreferredAction(moby);

      // get new target
      if (isOwner && scoutCooldownTicks == 0 && pvars->VTable->GetNextTarget)
      {
#if FIXEDTARGET
        mobSetTarget(moby, FIXEDTARGETMOBY);
#elif BENCHMARK
        //mobSetTarget(moby, NULL);
        mobSetTarget(moby, pvars->VTable->GetNextTarget(moby));
#else
        mobSetTarget(moby, pvars->VTable->GetNextTarget(moby));
#endif
      }

      pvars->MobVars.NextCheckActionDelayTicks = 2;
    }
  }

  // update armor
  if (pvars->VTable && pvars->VTable->GetArmor)
    moby->Bangles = pvars->VTable->GetArmor(moby);

  // process damage
  int damageIndex = moby->CollDamage;
  u32 damageFlags = 0;
  MobyColDamage *colDamage = NULL;
  float damage = 0.0;

  if (damageIndex >= 0)
  {
    colDamage = mobyGetDamage(moby, 0x80481C40, 0);
    if (colDamage)
    {
      damage = colDamage->DamageHp;
      damageFlags = colDamage->DamageFlags;
    }
  }
  ((void (*)(Moby *, float *, MobyColDamage *))0x005184d0)(moby, &damage, colDamage);

  if (colDamage && colDamage->Damager)
  {
    mobHandleLocalDamage(moby, colDamage, damage, damageFlags, isOwner);

    //
    moby->CollDamage = -1;
  }

  // acid damage
  if (isOwner && acidEffectActiveTicks > 0 && (acidEffectActiveTicks % MOB_POSTFX_ACID_FREQ_TICKS) == 0)
  {
    struct Guber *lastAcidByGuber = guberGetObjectByUID(pvars->MobVars.LastAcidBy);
    Moby *lastAcidByMoby = lastAcidByGuber ? lastAcidByGuber->VTable->GetMoby(lastAcidByGuber) : NULL;
    enum MobDamageSource lastAcidBySourceId = getDamageSourceFromOClass(pvars->MobVars.LastAcidByOClass);
    int lastAcidByWeaponId = getWeaponIdFromDamageSource(lastAcidBySourceId);
    int acidStrength = 0;
    if (lastAcidByWeaponId > 0)
    {
      acidStrength = mapConfig->BankVTable->GetEquippedWeaponModRarity(lastAcidByGuber->Id.GID.HostId, lastAcidByWeaponId, RAIDS_WEAPON_MOD_ACID) + 1;
    }
    struct MobyColDamageIn damageIn = {
      .DamageFlags = 0x00081801,
      .DamageHp = pvars->MobVars.LastAcidByDamage * MOB_POSTFX_ACID_DMG_PERC * acidStrength,
      .DamageStrength = 1,
      .DamageClass = 0,
      .DamageIndex = lastAcidByMoby ? lastAcidByMoby->OClass : 0,
      .Flags = 1,
      .Damager = lastAcidByMoby
    };
    mobyCollDamageDirect(moby, &damageIn);
  }

  // handle death stuff
  if (isOwner)
  {

    // handle falling under map
    if (moby->Position[2] < gameGetDeathHeight())
    {
      pvars->MobVars.Respawn = 1;
    }

    // auto destruct after 15 seconds of falling
    else if (pvars->MobVars.TimeLastGroundedTicks > (TPS * 15))
    {
      pvars->MobVars.Respawn = 1;
    }

    // auto destruct after 15 seconds of being stuck
    else if (pvars->MobVars.MoveVars.StuckCounter > 15)
    {
      pvars->MobVars.Respawn = 1;
    }

    // destroy
    if (pvars->MobVars.Destroy)
    {
      mobDestroy(moby, pvars->MobVars.Destroy == MOB_DESTROY_UNCREDITED ? -1 : pvars->MobVars.LastHitBy);
    }

    // respawn
    else if (pvars->MobVars.Respawn)
    {

      // let spawner handle respawning

      // pass to mob
      // let mob override respawn logic
      // if (!pvars->VTable->OnRespawn || pvars->VTable->OnRespawn(moby)) {
      //   VECTOR p;
      //   struct MobConfig config;
      //   struct MobSpawnParams* spawnParams = &mapConfig->DefaultSpawnParams[pvars->MobVars.SpawnParamsIdx];
      //   if (spawnGetRandomPoint(p, spawnParams)) {
      //     memcpy(&config, &pvars->MobVars.Config, sizeof(struct MobConfig));
      //     mobCreate(pvars->MobVars.SpawnParamsIdx, p, 0, guberGetUID(moby), pvars->MobVars.SpawnFlags, &config);
      //     pvars->MobVars.Destroyed = 2;
      //   }
      // }

      // pvars->MobVars.Respawn = 0;
    }

    // send changes
    else if (pvars->MobVars.Dirty || autoDirtyCooldownTicks == 0)
    {
      mobSendStateUpdateUnreliable(moby);
      pvars->MobVars.Dirty = 0;
      pvars->MobVars.AutoDirtyCooldownTicks = MOB_AUTO_DIRTY_COOLDOWN_TICKS;
      //DPRINTF("%d send unreliable state %d %08X\n", gameGetTime(), pvars->MobVars.Action, (u32)moby);
    }
  }

  //
  if (pvars->VTable->PostUpdate)
    pvars->VTable->PostUpdate(moby);
}

//--------------------------------------------------------------------------
GuberEvent *mobCreateEvent(Moby *moby, u32 eventType)
{
  GuberEvent *event = NULL;

  // create guber object
  Guber *guber = guberGetObjectByMoby(moby);
  if (guber)
    event = guberEventCreateEvent(guber, eventType, 0, 0);

  return event;
}

//--------------------------------------------------------------------------
// share removal accounting between destroy events and replacement spawns
void mobHandleDestroyed(Moby* moby, int killedByPlayerId, enum MobDamageSource source)
{
  struct MobPVar* pvars = moby->PVar;
  if (pvars->MobVars.Destroyed) return;
  pvars->MobVars.Destroyed = 1;

  if (mapConfig && mapConfig->Functions.OnMobDestroyedFunc)
    mapConfig->Functions.OnMobDestroyedFunc(moby);
  if (pvars->VTable && pvars->VTable->OnDestroy)
    pvars->VTable->OnDestroy(moby, killedByPlayerId, source);

  if (pvars->MobVars.Order >= 0) {
    AllMobsSorted[(int)pvars->MobVars.Order] = NULL;
    ++AllMobsSortedFreeSpots;
    pvars->MobVars.Order = -1;
  }
  
  mobStatsOnMobDestroyed(moby);
}

//--------------------------------------------------------------------------
void mobHandleReplacement(Moby* moby, int spawnFromUID)
{
  if (spawnFromUID == -1) return;

  GuberMoby* gm = (GuberMoby*)guberGetObjectByUID(spawnFromUID);
  if (!gm || !gm->Moby || !gm->Moby->PVar || mobyIsDestroyed(gm->Moby) || !mobyIsMob(gm->Moby)) return;

  struct MobPVar* pvars = moby->PVar;
  struct MobPVar* oldPVars = gm->Moby->PVar;
  if (oldPVars->MobVars.Destroyed) return;

  pvars->MobVars.Health = maxf(1, oldPVars->MobVars.Health);
  oldPVars->MobVars.Destroy = MOB_DESTROY_REMOVED;
  mobHandleDestroyed(gm->Moby, -1, -1);
  guberMobyDestroy(gm->Moby);
}

//--------------------------------------------------------------------------
int mobHandleEvent_Spawn(Moby *moby, GuberEvent *event)
{
  VECTOR p;
  char yaw;
  int i;
  int spawnFromUID;
  int parentUID;
  u32 userdata;
  char random;
  char behavior;
  struct MobSpawnEventArgs args;

  //
  int fromThisClient = event->NetEvent.OriginClientIdx == gameGetMyClientId();

  // read event
  guberEventRead(event, p, 12);
  guberEventRead(event, &yaw, 1);
  guberEventRead(event, &spawnFromUID, 4);
  guberEventRead(event, &parentUID, 4);
  guberEventRead(event, &userdata, 4);
  guberEventRead(event, &random, 1);
  guberEventRead(event, &behavior, 1);
  guberEventRead(event, &args, sizeof(struct MobSpawnEventArgs));

  // set position and rotation
  vector_copy(moby->Position, p);
  moby->Rotation[2] = yaw / 32.0;

  // set update
  moby->PUpdate = &mobUpdate;

  //
  Guber *parentGuber = guberGetObjectByUID(parentUID);
  if (parentGuber && parentGuber->VTable && parentGuber->VTable->GetMoby)
  {
    moby->PParent = parentGuber->VTable->GetMoby(parentGuber);
  }

  //
  moby->ModeBits |= MOBY_MODE_BIT_CAN_BE_DAMAGED | MOBY_MODE_BIT_CAN_BE_AUTO_TARGETED | MOBY_MODE_BIT_HAS_SPECIAL_VARS | MOBY_MODE_BIT_HAS_GLOW;
  moby->Opacity = 0x80;
  moby->CollActive = 1;
  moby->UpdateDist = -1;

  // update pvars
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  memset(pvars, 0, sizeof(struct MobPVar));
  pvars->TargetVarsPtr = &pvars->TargetVars;
  pvars->MoveVarsPtr = NULL; // &pvars->MoveVars;
  pvars->FlashVarsPtr = &pvars->FlashVars;
  pvars->ReactVarsPtr = &pvars->ReactVars;
  pvars->AdditionalMobVarsPtr = pvars + 1;
  pvars->MobVars.Userdata = userdata;

  // copy spawn params to config
  pvars->MobVars.SpawnParamsIdx = args.SpawnParamsIdx;
  struct MobSpawnParams *params = &mapConfig->MobSpawnParams[args.SpawnParamsIdx];
  pvars->VTable = params->MobVTable;

  // initialize mob vars
  pvars->MobVars.Config.Bolts = args.Bolts;
  pvars->MobVars.Config.Xp = args.Xp;
  pvars->MobVars.Config.Bangles = params->Config.Bangles;
  pvars->MobVars.Config.Scale = params->Scale;
  pvars->MobVars.Config.Damage = (float)args.Damage;
  pvars->MobVars.Config.Health = (float)args.StartHealth;
  pvars->MobVars.Config.MaxHealth = (float)args.StartHealth;
  pvars->MobVars.Config.DamageCooldownTickCount = params->Config.DamageCooldownTickCount;
  pvars->MobVars.Config.Speed = (float)args.SpeedEighths / 8.0;
  pvars->MobVars.Config.TurnSpeed = params->Config.TurnSpeed[args.DifficultyStars];
  pvars->MobVars.Config.AttackRadius = params->Config.AttackRadius;
  pvars->MobVars.Config.HitRadius = params->Config.HitRadius;
  pvars->MobVars.Config.CollRadius = params->Config.CollRadius;
  pvars->MobVars.Config.OutOfSightDeAggroTickCount = params->Config.OutOfSightDeAggroTickCount;
  pvars->MobVars.Config.ReactionTickCount = params->Config.ReactionTickCount;
  pvars->MobVars.Config.AttackCooldownTickCount = params->Config.AttackCooldownTickCount;
  pvars->MobVars.Config.AutoAggroMaxRange = params->Config.AutoAggroMaxRange;
  pvars->MobVars.Config.VisionRange = params->Config.VisionRange;
  pvars->MobVars.Config.PeripheryRangeTheta = params->Config.PeripheryRangeTheta;
  pvars->MobVars.Health = (float)args.CurrentHealth;
  pvars->MobVars.Order = -1;
  pvars->MobVars.TimeLastGroundedTicks = 0;
  pvars->MobVars.Random = random;
  pvars->MobVars.DynamicRandom = random;
  pvars->MobVars.Behavior = behavior;
  pvars->MobVars.DifficultyStars = args.DifficultyStars;
  pvars->MobVars.BlipType = params->BlipType;
  pvars->MobVars.BlipTeam = params->BlipTeam;
  vector_copy(pvars->MobVars.MoveVars.NextPosition, p);
#if MOB_NO_MOVE
  pvars->MobVars.Config.Speed = 0.001;
#endif
#if MOB_NO_DAMAGE
  pvars->MobVars.Config.Damage = 0;
#endif
#if PAYDAY
  pvars->MobVars.Config.Bolts = 100000;
#endif

  //pvars->MobVars.Config.Health = pvars->MobVars.Health = 1;

  pvars->MobVars.MoveVars.CollRadius = pvars->MobVars.Config.CollRadius;

  // initialize target vars
  pvars->TargetVars.hitPoints = pvars->MobVars.Health;
  pvars->TargetVars.maxHitPoints = pvars->MobVars.Config.MaxHealth;
  pvars->TargetVars.team = 10;
  pvars->TargetVars.targetHeight = 1;
  //pvars->TargetVars.damageTypes = 0x40; // shock

  //
  Guber *guber = guberGetObjectByMoby(moby);
  ((GuberMoby *)guber)->TeamNum = 10;

  // initialize move vars
  mobySetAnimCache(moby, (void *)0x36f980, 0);
  moby->ModeBits &= ~MOBY_MODE_BIT_LOCK_ROTATION;

  // initialize react vars
  pvars->ReactVars.acidDamage = 1.0;
  pvars->ReactVars.shieldDamageReduction = 1.0;

  //
  mobySetState(moby, 0, -1);
  mobStatsOnNewMobSpawned(moby, spawnFromUID, fromThisClient);

  mobHandleReplacement(moby, spawnFromUID);

  // if we aren't in the sorted list, try and find an empty spot
  if (pvars->MobVars.Order < 0 && AllMobsSortedFreeSpots > 0)
  {
    for (i = 0; i < MAX_MOBS_ALIVE; ++i)
    {
      Moby *m = AllMobsSorted[i];
      if (m == NULL)
      {
        AllMobsSorted[i] = moby;
        pvars->MobVars.Order = i;
        --AllMobsSortedFreeSpots;
        //DPRINTF("set %08X to order %d (free %d)\n", (u32)moby, i, AllMobsSortedFreeSpots);
        break;
      }
    }
  }

  // pass to map
  if (mapConfig->Functions.OnMobSpawnedFunc)
    mapConfig->Functions.OnMobSpawnedFunc(moby, spawnFromUID, fromThisClient);

  // pass to mob handler
  if (pvars->VTable && pvars->VTable->OnSpawn)
    pvars->VTable->OnSpawn(moby, p, yaw, spawnFromUID, random, &args);

  // restore action after the mob has initialized its vars
  if (args.StartAction != pvars->MobVars.Action && pvars->VTable && pvars->VTable->ForceLocalAction)
    pvars->VTable->ForceLocalAction(moby, args.StartAction);

#if LOG_STATS2
  DPRINTF("mob created event %08X, %08X, %08X spawnArgsIdx:%d spawnedNum:%d roundTotal:%d)\n", (u32)moby, (u32)event, (u32)moby->GuberMoby, args.SpawnParamsIdx, State.MobStats.TotalAlive, State.MobStats.TotalSpawned);
#endif
  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent_Destroy(Moby *moby, GuberEvent *event)
{
  char killedByPlayerId, sourceId;
  Player **players = playerGetAll();
  Player *localPlayer = playerGetFromSlot(0);
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars || pvars->MobVars.Destroyed)
    return 0;

  //
  guberEventRead(event, &killedByPlayerId, sizeof(killedByPlayerId));
  guberEventRead(event, &sourceId, sizeof(sourceId));

  // let the map distinguish saved despawns from kills when updating its counters
  if (killedByPlayerId == MOB_DESTROY_PLAYER_ID_DESPAWN) {
    pvars->MobVars.Destroy = MOB_DESTROY_DESPAWN;
    killedByPlayerId = -1;
  } else if (killedByPlayerId == MOB_DESTROY_PLAYER_ID_REMOVED) {
    pvars->MobVars.Destroy = MOB_DESTROY_REMOVED;
    killedByPlayerId = -1;
  } else {
    pvars->MobVars.Destroy = killedByPlayerId < 0 ? MOB_DESTROY_UNCREDITED : MOB_DESTROY_KILLED;
  }

  int weaponId = getWeaponIdFromDamageSource(sourceId);

  // measure shared credit from the mob before destroy callbacks
  int canShareKill = localPlayer && !playerIsDead(localPlayer) && vector_sqrdistance(moby->Position, localPlayer->PlayerPosition) <= MOB_KILL_SHARE_RADIUS * MOB_KILL_SHARE_RADIUS;

  mobHandleDestroyed(moby, killedByPlayerId, sourceId);

  u32 bolts = (u32)CLAMP(pvars->MobVars.Config.Bolts * mapConfig->MobBoltsMultiplier, 0.0, (float)MOB_MAX_REWARD);
  float xp = (float)pvars->MobVars.Config.Xp * mapConfig->MobXpMultiplier;

  if (killedByPlayerId >= 0 && killedByPlayerId < GAME_MAX_PLAYERS)
  {

    Player *killedByPlayer = players[(int)killedByPlayerId];
    struct RaidsPlayer *pState = &State.PlayerStates[(int)killedByPlayerId];
    GameData *gameData = gameGetData();
    int killedByLocal = killedByPlayer && killedByPlayer->IsLocal;

    // factor XP mods
    if (killedByLocal)
    {
      int xpModCount = playerGetWeaponAlphaModCount(killedByPlayer->GadgetBox, weaponId, ALPHA_MOD_XP);
      xp += xp * xpModCount * XP_ALPHAMOD_XP_PERC;
    }

    // finalize xp after all multipliers
    xp = ceilf(xp);
    u32 xpReward = CLAMP((u32)xp, 0.0, MOB_MAX_REWARD);

    // receive bolts & xp
    u32 appliedPlayerXp = 0;
    if (localPlayer && (killedByLocal || !playerIsDead(localPlayer)))
    {
      if (killedByLocal) pState->State.Bolts += bolts;
      mapConfig->Functions.SpawnBoltRewardFunc(moby->Position, (u32)bolts, pvars->MobVars.DifficultyStars);

      if (killedByLocal || canShareKill)
      {
        // share half hero xp with nearby living party members
        appliedPlayerXp = killedByLocal ? xpReward : xpReward / 2;
        mapConfig->BankVTable->AddXP(appliedPlayerXp);
      }
    }

    // share half weapon xp with nearby living party members
    if (killedByLocal)
    {
      mapConfig->BankVTable->AddWeaponXP(xpReward);
      if (killedByPlayer == localPlayer)
        raidsXpNotifyKill(xpReward);
    }
    else if (canShareKill)
    {
      mapConfig->BankVTable->AddWeaponXP((double)xpReward / 2);
    }

    // log
    trackerLogKill(killedByPlayerId);
    raidsDzoStatsKill(killedByPlayerId);
    contractHandleKill(pvars->MobVars.SpawnParamsIdx);

    // spawn loot chance
    RaidsPlayerBank_t* lootBank = mapConfig->BankVTable->GetLocalBank();
    float lootChance = GAME_DEFAULT_LOOT_DROP_CHANCE;
    int spawnParamsIdx = pvars->MobVars.SpawnParamsIdx;
    if (mapConfig->MobSpawnParams && spawnParamsIdx >= 0 && spawnParamsIdx < mapConfig->MobSpawnParamsCount)
      lootChance = mapConfig->MobSpawnParams[spawnParamsIdx].LootDropChance;
    if (lootBank && lootBank->Consumables.RemainingMs[RAIDS_CONSUMABLE_SALVAGERS_SIGNAL] > 0) lootChance *= 2;
    if (rollChance(minf(1, lootChance)))
    {
      lootRequestFromMob(moby, killedByLocal ? weaponId : 0);
    }

    // handle weapon jackpot
    if (weaponId > 1 && killedByLocal)
    {
      int jackpotCount = playerGetWeaponAlphaModCount(killedByPlayer->GadgetBox, weaponId, ALPHA_MOD_JACKPOT);
      mapConfig->BankVTable->AddBolts(jackpotCount * JACKPOT_BOLTS);
    }

    // handle weapon nanoleech
    if (weaponId > 1 && killedByLocal && !playerIsDead(killedByPlayer))
    {
      int nanoleechCount = playerGetWeaponAlphaModCount(killedByPlayer->GadgetBox, weaponId, ALPHA_MOD_NANOLEECH);
      if (rollChance(NANOLEECH_CHANCE))
      {
        float nanoleechAmount = NANOLEECH_HEALTH * nanoleechCount;
        float newHealth = clamp(killedByPlayer->Health + nanoleechAmount, 0, killedByPlayer->MaxHealth);
        if (nanoleechCount && newHealth != killedByPlayer->Health)
        {
          playerSetHealth(killedByPlayer, newHealth);
          //mobyPlaySoundByClass(1, 0, killedByPlayer->PlayerMoby, MOBY_ID_HEALTH_BOX_MULT);
        }
      }
    }

    // handle stats
    pState->State.Kills++;
    gameData->PlayerStats.Kills[(int)killedByPlayerId]++;
    int weaponSlotId = weaponIdToSlot(weaponId);
    if (weaponId > 0 && (weaponId != WEAPON_ID_WRENCH || weaponSlotId == WEAPON_SLOT_WRENCH))
    {
      gameData->PlayerStats.WeaponKills[(int)killedByPlayerId][weaponSlotId]++;
    }

    // pass kill to map
    if (mapConfig && mapConfig->Functions.OnMobKilledFunc)
      mapConfig->Functions.OnMobKilledFunc(moby, killedByPlayerId, sourceId);
  }

  guberMobyDestroy(moby);
  moby->ModeBits &= ~0x30;

#if LOG_STATS2
  DPRINTF("mob destroy event %08X, %08X, by client %d, (%d)\n", (u32)moby, (u32)event, killedByPlayerId, State.MobStats.TotalAlive);
#endif
  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent_Damage(Moby *moby, GuberEvent *event)
{
  struct MobDamageEventArgs args;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  if (!pvars)
    return 0;

  // update armor
  int armorStart = 0;
  if (pvars->VTable && pvars->VTable->GetArmor)
    armorStart = pvars->VTable->GetArmor(moby);

  // read event
  guberEventRead(event, &args, sizeof(struct MobDamageEventArgs));
  int weakPointOnly = !args.DamageQuarters && args.CustomFlags.WeakPointHit;
  if (!args.DamageQuarters && !weakPointOnly) return 0;

#if MOB_INVINCIBLE
  if (!weakPointOnly) {
    pvars->MobVars.Config.MaxHealth = (args.DamageQuarters / 4.0) + 1;
    pvars->MobVars.Config.Health = pvars->MobVars.Config.MaxHealth;
    pvars->MobVars.Health = pvars->MobVars.Config.MaxHealth;
  }
#endif

  // pass to mob handler
  if (pvars->VTable && pvars->VTable->OnDamage)
    pvars->VTable->OnDamage(moby, &args);

  // weak point counters can change armor without dealing hp damage or granting combat rewards
  if (weakPointOnly) {
    mobUpdateArmorAfterDamage(moby, armorStart);
    return 0;
  }

  // rejected hits must not trigger map callbacks, effects, or combat rewards
  if (!args.DamageQuarters) return 0;

  // pass damage to map
  if (mapConfig && mapConfig->Functions.OnMobDamagedFunc)
    mapConfig->Functions.OnMobDamagedFunc(moby, &args);

  if (!args.DamageQuarters) return 0;

  // flash
  mobyStartFlash(moby, FT_HIT, 0x800000FF, 0);

  // get damage info
  Player *damager = playerGetFromUID(args.SourceUID);
  enum MobDamageSource hitBySourceId = getDamageSourceFromOClass(args.SourceOClass);
  int hitByWeaponId = getWeaponIdFromDamageSource(hitBySourceId);

  // decrement health
  float damage = args.DamageQuarters / 4.0;
  float appliedDamage = maxf(0, minf(damage, pvars->MobVars.Health));
  float newHp = pvars->MobVars.Health - damage;
#if !MOB_INVINCIBLE
  pvars->MobVars.Health = newHp;
  pvars->TargetVars.hitPoints = newHp;
#endif

  if (args.CustomFlags.Slag && damager && hitByWeaponId > 0) {
    int slagRarity = mapConfig->BankVTable->GetEquippedWeaponModRarity(damager->PlayerId, hitByWeaponId, RAIDS_WEAPON_MOD_SLAG);
    if (slagRarity >= RAIDS_ITEM_RARITY_COMMON && slagRarity < RAIDS_ITEM_RARITY_COUNT) {
      // weaker hits must not shorten an active coating
      pvars->MobVars.SlagEffectActiveTicks = MAX(mobSlagDurationTicks[slagRarity], pvars->MobVars.SlagEffectActiveTicks);
    }
  }

  // handle omega mod
  if ((args.DamageFlags & 0x80))
  {
    // acid
    pvars->MobVars.AcidEffectActiveTicks = MOB_POSTFX_ACID_DUR_TICKS;
    pvars->MobVars.LastAcidBy = args.SourceUID;
    pvars->MobVars.LastAcidByOClass = args.SourceOClass;
    pvars->MobVars.LastAcidByDamage = damage;
  }
  else if ((args.DamageFlags & 0x800000) && damager && hitByWeaponId > 0)
  {
    // freeze
    pvars->MobVars.FreezeEffectActiveTicks = MOB_POSTFX_FREEZE_DUR_TICKS;
    int freezeStrength = mapConfig->BankVTable->GetEquippedWeaponModRarity(damager->PlayerId, hitByWeaponId, RAIDS_WEAPON_MOD_FREEZE) + 1;
    pvars->MobVars.FreezeEffectStrength = (int)maxf(freezeStrength, pvars->MobVars.FreezeEffectStrength);
  }

  // get damager
  if (appliedDamage > 0)
  { // && damager && damager->IsLocal) {

    // save last hit by
    pvars->MobVars.LastHitBy = args.SourceUID;
    pvars->MobVars.LastHitByOClass = args.SourceOClass;
    pvars->MobVars.LastHitByDamage = damage;

    VECTOR mobCenter = { 0, 0, pvars->TargetVars.targetHeight, 0 };
    vector_add(mobCenter, mobCenter, moby->Position);
    int isLocal = 0;
    if (damager)
      isLocal = damager->IsLocal;
    int isCrit = args.CustomFlags.Critical;
    int isSuperCrit = args.CustomFlags.SuperCritical;
    int team = mobGetDamageBubbleTeam(args.CustomFlags);
    float popScale = isSuperCrit ? RAIDS_DAMAGE_BUBBLE_SUPER_CRIT_POP_SCALE
                     : isCrit    ? RAIDS_DAMAGE_BUBBLE_CRIT_POP_SCALE
                                 : 0;
    bubblePush(mobCenter, pvars->MobVars.Config.CollRadius, appliedDamage, isLocal, team,
               popScale, isSuperCrit ? '!' : 0);
  }

  raidsMobAfterDamage(moby, &args, appliedDamage);

  // drop armor bangles
  mobUpdateArmorAfterDamage(moby, armorStart);

  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent_ActionUpdate(Moby *moby, GuberEvent *event)
{
  struct MobActionUpdateEventArgs args;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars)
    return 0;

  // read event
  guberEventRead(event, &args, sizeof(struct MobActionUpdateEventArgs));

  pvars->MobVars.DynamicRandom = args.Random;
  //
  if (SEQ_DIFF_U8(pvars->MobVars.LastActionId, args.ActionId) > 0 && pvars->MobVars.Action != args.Action)
  {
    pvars->MobVars.LastActionId = args.ActionId;
    pvars->MobVars.ActionId = args.ActionId;
    pvars->MobVars.LastAction = pvars->MobVars.Action;

    // pass to mob handler
    if (pvars->VTable && pvars->VTable->ForceLocalAction)
      pvars->VTable->ForceLocalAction(moby, args.Action);
  }

#if LOG_STATS2
  DPRINTF("mob state update event %08X, %08X, %d\n", (u32)moby, (u32)event, args.Action);
#endif
  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent_StateUpdateUnreliable(Moby *moby, struct MobStateUpdateEventArgs *args)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  VECTOR remotePos = { 0, 0, 0, 0 };
  if (!pvars || mobAmIOwner(moby) || !args)
    return 0;

  // older actions must not overwrite a committed destination or aim point
  if (SEQ_DIFF_U8(pvars->MobVars.LastActionId, args->ActionId) < 0)
    return 0;

  //
  pvars->TicksSinceLastStateUpdate = 0;
  pvars->HasRemotePosDelta = 1;

  // teleport position if far away
  memcpy(remotePos, args->Position, 12);
  vector_subtract(pvars->LastRemotePosDelta, remotePos, moby->Position);
  if (vector_sqrmag(pvars->LastRemotePosDelta) > 25)
  {
    vector_copy(moby->Position, remotePos);
    vector_copy(pvars->MobVars.MoveVars.NextPosition, remotePos);
    pvars->HasRemotePosDelta = 0;
  }

  // update target pos (if target moby not used)
  memcpy(pvars->MobVars.MoveVars.TargetPosition, args->TargetPosition, 12);

  //
  if (SEQ_DIFF_U8(pvars->MobVars.LastActionId, args->ActionId) > 0)
  {
    pvars->MobVars.LastActionId = args->ActionId;
    pvars->MobVars.ActionId = args->ActionId;
    pvars->MobVars.DynamicRandom = args->Random;

    // if action has changed
    if (pvars->MobVars.Action != args->Action)
    {
      pvars->MobVars.LastAction = pvars->MobVars.Action;

      // pass to mob handler
      if (pvars->VTable && pvars->VTable->ForceLocalAction)
        pvars->VTable->ForceLocalAction(moby, args->Action);
    }
  }

  //
  Guber *targetGuber = guberGetObjectByUID(args->TargetUID);
  if (targetGuber)
  {
    Moby *targetMoby = targetGuber->VTable->GetMoby(targetGuber);
    pvars->MobVars.MoveVars.Target = targetMoby;
  }
  else
  {
    pvars->MobVars.MoveVars.Target = NULL;
  }

#if FIXEDTARGET
  pvars->MobVars.MoveVars.Target = FIXEDTARGETMOBY;
#endif

  // pass to mob
  if (pvars->VTable && pvars->VTable->OnStateUpdate)
    pvars->VTable->OnStateUpdate(moby, args);

  //DPRINTF("mob target update event %08X, %d:%08X, %08X\n", (u32)moby, args->TargetUID, (u32)target, (u32)pvars->MobVars.MoveVars.Target);
  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent_StateUpdate(Moby *moby, GuberEvent *event)
{
  struct MobStateUpdateEventArgs args;
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars || mobAmIOwner(moby))
    return 0;

  // read event
  guberEventRead(event, &args, sizeof(struct MobStateUpdateEventArgs));

  //DPRINTF("mob target update event %08X, %08X, %d:%08X, %08X\n", (u32)moby, (u32)event, args.TargetUID, (u32)target, (u32)pvars->MobVars.MoveVars.Target);

  // pass to actual handler
  return mobHandleEvent_StateUpdateUnreliable(moby, &args);
}

//--------------------------------------------------------------------------
int mobHandleEvent_OwnerUpdate(Moby *moby, GuberEvent *event)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  char newOwner;
  if (!pvars)
    return 0;

  //
  pvars->TicksSinceLastStateUpdate = 0;

  // read event
  guberEventRead(event, &newOwner, 1);

  //
  pvars->MobVars.Owner = newOwner;

  if (gameGetMyClientId() == newOwner)
  {
    pvars->MobVars.NextAction = -1; // indicate we have no new action since we just became owner
  }

  //DPRINTF("mob owner update event %08X, %08X, %d\n", (u32)moby, (u32)event, newOwner);
  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent_Custom(Moby *moby, GuberEvent *event)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  if (!pvars)
    return 0;

  if (pvars->VTable && pvars->VTable->OnCustomEvent)
    pvars->VTable->OnCustomEvent(moby, event);
  return 0;
}

//--------------------------------------------------------------------------
int mobHandleEvent(Moby *moby, GuberEvent *event)
{
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;

  if (isInGame() && mobyIsMob(moby) && pvars)
  {
    u32 mobEvent = event->NetEvent.EventID;
    int isFromHost = gameIsHost(event->NetEvent.OriginClientIdx);
    // custom handlers validate their own player requests and owner-only updates
    int isCustomEvent = mobEvent == MOB_EVENT_CUSTOM && pvars->VTable && pvars->VTable->OnCustomEvent;
    if (!isFromHost && !isCustomEvent && mobEvent != MOB_EVENT_SPAWN && mobEvent != MOB_EVENT_DAMAGE && mobEvent != MOB_EVENT_DESTROY && pvars->MobVars.Owner != event->NetEvent.OriginClientIdx)
    {
      DPRINTF("ignoring mob event %d from %d (not owner, %d)\n", mobEvent, event->NetEvent.OriginClientIdx, pvars->MobVars.Owner);
      return 0;
    }

    switch (mobEvent)
    {
      case MOB_EVENT_SPAWN:
        mobHandleEvent_Spawn(moby, event);
        return 1;
      case MOB_EVENT_DESTROY:
        mobHandleEvent_Destroy(moby, event);
        return 1;
      case MOB_EVENT_DAMAGE:
        mobHandleEvent_Damage(moby, event);
        return 1;
      case MOB_EVENT_STATE_UPDATE:
        mobHandleEvent_ActionUpdate(moby, event);
        return 1;
      case MOB_EVENT_TARGET_UPDATE:
        mobHandleEvent_StateUpdate(moby, event);
        return 1;
      case MOB_EVENT_OWNER_UPDATE:
        mobHandleEvent_OwnerUpdate(moby, event);
        return 1;
      case MOB_EVENT_CUSTOM:
        mobHandleEvent_Custom(moby, event);
        return 1;
      default:
      {
        DPRINTF("unhandle mob event %d\n", mobEvent);
        break;
      }
    }
  }

  return 0;
}

//--------------------------------------------------------------------------
int mobOnUnreliableMsgRemote(void *connection, void *data)
{
  struct MobUnreliableBaseMsgArgs baseArgs;
  memcpy(&baseArgs, data, sizeof(struct MobUnreliableBaseMsgArgs));

  switch (baseArgs.MsgId)
  {
    case MOB_UNRELIABLE_MSG_ID_STATE_UPDATE:
    {
      struct MobUnreliableMsgStateUpdateArgs args;
      memcpy(&args, data, sizeof(struct MobUnreliableMsgStateUpdateArgs));

      if (isInGame())
      {
        GuberMoby *guber = (GuberMoby *)guberGetObjectByUID(baseArgs.MobUID);
        if (guber)
        {
          Moby *moby = guber->Moby;
          if (moby && mobyIsMob(moby) && !mobyIsDestroyed(moby))
          {
            mobHandleEvent_StateUpdateUnreliable(moby, &args.StateUpdate);
          }
        }
      }

      return sizeof(struct MobUnreliableMsgStateUpdateArgs);
    }
  }

  return sizeof(struct MobUnreliableBaseMsgArgs);
}

//--------------------------------------------------------------------------
void mobRegisterNpc(Moby *moby)
{
  DPRINTF("register npc %08X\n", (u32)moby);

  // set update
  moby->PUpdate = &mobUpdate;
  moby->ModeBits |= MOBY_MODE_BIT_CAN_BE_DAMAGED | MOBY_MODE_BIT_CAN_BE_AUTO_TARGETED | MOBY_MODE_BIT_HAS_SPECIAL_VARS;
  moby->Opacity = 0x80;
  //moby->CollActive = 1;
  moby->UpdateDist = -1;

  // update pvars
  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  pvars->TargetVarsPtr = &pvars->TargetVars;
  pvars->MoveVarsPtr = NULL; // &pvars->MoveVars;
  pvars->FlashVarsPtr = &pvars->FlashVars;
  pvars->ReactVarsPtr = &pvars->ReactVars;
  pvars->AdditionalMobVarsPtr = pvars + 1;
  pvars->MobVars.Userdata = 0;

  // invalidate spawn params
  pvars->MobVars.SpawnParamsIdx = -1;
  pvars->MobVars.DifficultyStars = State.DifficultyStars;

  // initialize mob vars
  pvars->MobVars.Config.MaxHealth = pvars->MobVars.Config.Health;
  pvars->MobVars.Config.DamageCooldownTickCount = 0;
  pvars->MobVars.Health = pvars->MobVars.Config.Health;
  pvars->MobVars.Order = -1;
  pvars->MobVars.TimeLastGroundedTicks = 0;
  pvars->MobVars.RespawnPending = 0;
  pvars->MobVars.DestroyPending = 0;
  vector_copy(pvars->MobVars.MoveVars.NextPosition, moby->Position);
#if MOB_NO_MOVE
  pvars->MobVars.Config.Speed = 0.001;
#endif
#if MOB_NO_DAMAGE
  pvars->MobVars.Config.Damage = 0;
#endif

  pvars->MobVars.MoveVars.CollRadius = pvars->MobVars.Config.CollRadius;

  // initialize target vars
  pvars->TargetVars.hitPoints = pvars->MobVars.Health;
  pvars->TargetVars.maxHitPoints = pvars->MobVars.Health;
  pvars->TargetVars.targetHeight = 1;

  //
  Guber *guber = guberGetObjectByMoby(moby);
  ((GuberMoby *)guber)->TeamNum = pvars->TargetVars.team;

  // initialize move vars
  //mobySetAnimCache(moby, (void*)0x36f980, 0);
  moby->ModeBits &= ~MOBY_MODE_BIT_LOCK_ROTATION;

  // initialize react vars
  pvars->ReactVars.acidDamage = 1.0;
  pvars->ReactVars.shieldDamageReduction = 1.0;
  pvars->ReactVars.minorReactPercentage = 0.1;
  pvars->ReactVars.majorReactPercentage = 0.75;
  pvars->ReactVars.bounceDamp = 0.3;
  pvars->ReactVars.deathType = 6;
  pvars->ReactVars.deathSound = -1;
  pvars->ReactVars.deathSound2 = -1;
  pvars->ReactVars.effectPrimMask = -1;

  // pass to mob handler
  if (pvars->VTable && pvars->VTable->OnSpawn)
    pvars->VTable->OnSpawn(moby, moby->Position, moby->Rotation[2], -1, rand(256), NULL);
}

//--------------------------------------------------------------------------
void mobPopulateSpawnArgsFromConfig(struct MobSpawnEventArgs *output, struct MobCreateArgs *args)
{
  GameSettings *gs = gameGetSettings();
  if (!gs)
    return;

  struct MobConfig *config = args->Config;
  int difficulty = args->DifficultyStars;
  float damage = config->Damage[difficulty] * args->DamageMultiplier;
  float speed = config->Speed[difficulty] * args->SpeedMultiplier;
  float health = config->Health[difficulty] * args->HealthMultiplier;

  output->SpawnParamsIdx = args->SpawnParamsIdx;
  output->DifficultyStars = difficulty;
  output->Bolts = (config->Bolts[difficulty] + randRangeInt(-50, 50)); // * BOLT_TAX[(int)gs->PlayerCount];
  output->Xp = config->Xp[difficulty];
  output->StartHealth = (u32)health;
  output->CurrentHealth = args->StartHealth > 0 ? (u32)args->StartHealth : output->StartHealth;
  output->Damage = (u16)clamp(damage, 0, 0xFFFF);
  output->SpeedEighths = (u16)clamp(speed * 8, 0, 0xFFFF);
  output->StartAction = args->StartAction;
}

//--------------------------------------------------------------------------
int mobCreate(struct MobCreateArgs *args)
{
  if (mapConfig->Functions.OnMobCreateFunc && mapConfig->Functions.OnMobCreateFunc(args)) {
    mobStatsOnNewMobCreated(args->SpawnParamsIdx, args->SpawnFromUID);
    return 1;
  }

  return 0;
}

//--------------------------------------------------------------------------
void mobInitialize(void)
{
  memset(MobComplexityValueByOClass, 0, sizeof(MobComplexityValueByOClass));
  memset(AllMobsSorted, 0, sizeof(AllMobsSorted));
  mobFirstInList = NULL;
  mobLastInList = NULL;
  mobInMobMove = 0;
  mobOrderedSkipOffset = 0;
  AllMobsSortedFreeSpots = MAX_MOBS_ALIVE;
}

//--------------------------------------------------------------------------
void mobNuke(int killedByPlayerId)
{
  Player **players = playerGetAll();
  u32 playerUid = 0;

  // only let host destroy
  if (!gameAmIHost())
    return;

  // get uid of player
  if (killedByPlayerId >= 0 && killedByPlayerId < GAME_MAX_PLAYERS)
  {
    Player *p = players[killedByPlayerId];
    if (p)
    {
      playerUid = p->Guber.Id.UID;
    }
  }

  Moby *m = mobyListGetStart();
  Moby *mEnd = mobyListGetEnd();

  while (m < mEnd)
  {
    if (!mobyIsDestroyed(m) && mobyIsMob(m))
    {
      mobDestroy(m, playerUid);
    }

    ++m;
  }
}

//--------------------------------------------------------------------------
float mobGetSlagDamage(Moby* moby, float damage, struct RaidsDamageFlags customFlags)
{
  struct MobPVar* pvars = (struct MobPVar*)moby->PVar;
  if (!pvars || !pvars->MobVars.SlagEffectActiveTicks) return damage;

  return damage * (customFlags.Slag
    ? MOB_POSTFX_SLAG_DMG_MULT : MOB_POSTFX_SLAG_NON_SLAG_DMG_MULT);
}

//--------------------------------------------------------------------------
void mobReactToExplosionAt(int byPlayerId, VECTOR position, float damage, float radius)
{
  int i;
  VECTOR delta;
  struct MobDamageEventArgs args = {0};
  float sqrRadius = radius * radius;
  Player **players = playerGetAll();
  u32 playerUid = 0;
  if (byPlayerId >= 0 && byPlayerId < GAME_MAX_PLAYERS)
  {
    Player *p = players[byPlayerId];
    if (p)
    {
      playerUid = p->Guber.Id.UID;
    }
  }

  for (i = 0; i < MAX_MOBS_ALIVE; ++i)
  {
    Moby *m = AllMobsSorted[i];
    if (m)
    {

      vector_subtract(delta, m->Position, position);
      if (vector_sqrmag(delta) <= sqrRadius)
      {

        float dist = vector_length(delta);
        float angle = atan2f(delta[1] / dist, delta[0] / dist);

        // create event
        GuberEvent *guberEvent = mobCreateEvent(m, MOB_EVENT_DAMAGE);
        if (guberEvent)
        {
          args.SourceUID = playerUid;
          args.SourceOClass = 0;
          args.DamageQuarters = raidsDamageToQuarters(mobGetSlagDamage(m, damage, args.CustomFlags));
          args.DamageFlags = 0;
          args.Knockback.Angle = (short)(angle * 1000);
          args.Knockback.Ticks = 10;
          args.Knockback.Power = 6;
          args.Knockback.Force = 1;
          guberEventWrite(guberEvent, &args, sizeof(struct MobDamageEventArgs));
        }
      }
    }
  }
}

//--------------------------------------------------------------------------
int mobIsLodBoss(Moby *moby)
{
  if (!moby || !moby->PVar || !mapConfig || !mapConfig->MobSpawnParams)
    return 0;

  struct MobPVar *pvars = (struct MobPVar *)moby->PVar;
  int spawnParamsIdx = pvars->MobVars.SpawnParamsIdx;
  return spawnParamsIdx >= 0 && spawnParamsIdx < mapConfig->MobSpawnParamsCount && mapConfig->MobSpawnParams[spawnParamsIdx].IsBoss;
}

//--------------------------------------------------------------------------
void mobTick(void)
{
  int i, j;
  VECTOR t;
  Player **players = playerGetAll();
  Player *localPlayer = playerGetFromSlot(0);
  float lastLodDistance = 10000000;
  int lastLodIsBoss = 0;

  if (mobFirstInList && (mobyIsDestroyed(mobFirstInList) || !mobyIsMob(mobFirstInList)))
    mobFirstInList = NULL;
  if (mobLastInList && (mobyIsDestroyed(mobLastInList) || !mobyIsMob(mobLastInList)))
    mobLastInList = NULL;

  // reset
  State.MobStats.TotalAlive = 0;
  //memset(State.MobStats.NumAlive, 0, sizeof(State.MobStats.NumAlive));
  mobComplexitySum = 0;
  mobOrderedDrawUpToIndex = MAX_MOBS_ALIVE;
  int maxComplexity = getMaxComplexity();

  // run single pass on sort
  for (i = 0; i < MAX_MOBS_ALIVE; ++i)
  {
    Moby *m = AllMobsSorted[i];

    if (m && (!mobFirstInList || m < mobFirstInList))
      mobFirstInList = m;
    if (m && (!mobLastInList || m > mobLastInList))
      mobLastInList = m;

    // remove invalid moby ref
    if (m && (mobyIsDestroyed(m) || !m->PVar || !mobyIsMob(m)))
    {
      AllMobsSorted[i] = NULL;
      m = NULL;
      ++AllMobsSortedFreeSpots;
    }

    if (m)
    {
      struct MobPVar *pvars = (struct MobPVar *)m->PVar;

      State.MobStats.TotalAlive++;
      //if (mapConfig && pvars->MobVars.SpawnParamsIdx >= 0 && pvars->MobVars.SpawnParamsIdx < mapConfig->MobSpawnParamsCount) {
      //  State.MobStats.NumAlive[pvars->MobVars.SpawnParamsIdx]++;
      //}

      int complexity = mobyGetComplexity(m);
      mobComplexitySum += complexity;
      if (i < mobOrderedDrawUpToIndex && mobComplexitySum > maxComplexity)
      {
        mobOrderedDrawUpToIndex = i - 1;
      }

#if JOINT_TEST

      static int aaa1 = 0;
      char buf[32];
      MATRIX jointMtx;

      if (padGetButtonDown(0, PAD_L1 | PAD_L3) > 0)
      {
        aaa1 += 1;
        DPRINTF("%d\n", aaa1);
      }
      else if (padGetButtonDown(0, PAD_L1 | PAD_R3) > 0)
      {
        aaa1 -= 1;
        DPRINTF("%d\n", aaa1);
      }

      // get position of right hand joint
      mobyGetJointMatrix(m, aaa1, jointMtx);
      //mobyComputeJointWorldMatrix(m, aaa1, jointMtx);

      int x, y;
      if (gfxWorldSpaceToScreenSpace(&jointMtx[12], &x, &y))
      {
        snprintf(buf, sizeof(buf), "%d", aaa1);
        gfxScreenSpaceText(x, y, 1, 1, 0x80FFFFFF, buf, -1, 4);
      }

#endif

      // find closest dist to local
      pvars->MobVars.ClosestDistToLocal = 10000000;
      pvars->MobVars.ClosestDistToPlayer = 10000000;
      for (j = 0; j < GAME_MAX_PLAYERS; ++j)
      {
        Player *p = players[j];
        if (!playerIsValid(p))
          continue;

        vector_subtract(t, m->Position, p->PlayerPosition);
        float dist = vector_sqrmag(t);
        if (p->IsLocal && dist < pvars->MobVars.ClosestDistToLocal)
          pvars->MobVars.ClosestDistToLocal = dist;
        if (dist < pvars->MobVars.ClosestDistToPlayer)
          pvars->MobVars.ClosestDistToPlayer = dist;
      }

      // sort from the camera without changing gameplay distance checks
      float lodDistance = 10000000;
      if (localPlayer)
      {
        vector_subtract(t, m->Position, localPlayer->CameraPos);
        lodDistance = vector_sqrmag(t);
      }
      int isBoss = mobIsLodBoss(m);
      int swap = 0;

      // draw bosses first, then the mobs closest to the camera
      if (i > 0)
      {
        Moby *last = AllMobsSorted[i - 1];

        // swap if previous is empty
        // or if this is closer than previous
        if (!last)
        {
          swap = 1;
        }
        else
        {
          struct MobPVar *lPvars = (struct MobPVar *)last->PVar;
          if (isBoss || (lPvars && lodDistance < lastLodDistance && !lastLodIsBoss))
          {
            swap = 1;
            lPvars->MobVars.Order = i;
          }
        }

        // move current to previous
        if (swap)
        {
          AllMobsSorted[i] = AllMobsSorted[i - 1];
          AllMobsSorted[i - 1] = m;
          pvars->MobVars.Order = i - 1;
        }
      }

      // a swap carries the previous mob and its draw priority to the next slot
      if (!swap)
      {
        lastLodDistance = lodDistance;
        lastLodIsBoss = isBoss;
      }
    }
  }

  // advance the animation group, even when the lod budget is very small
  if (State.MobStats.TotalAlive > 0)
  {
    int rotateCount = mobOrderedDrawUpToIndex >> 1;
    if (rotateCount < 1)
      rotateCount = 1;
    mobOrderedSkipOffset = (mobOrderedSkipOffset + rotateCount) % State.MobStats.TotalAlive;
  }
  else
  {
    mobOrderedSkipOffset = 0;
  }

#if PRINT_MOB_COMPLEXITY
  //DPRINTF("MOB COMPLEXITY %d\n", mobComplexitySum);
  char buf[64];
  snprintf(buf, 64, "%d/%d -> %d", mobComplexitySum, maxComplexity, State.MobStats.MobsDrawnCurrent);
  gfxScreenSpaceText(0, 0, 1, 1, 0x80FFFFFF, buf, -1, 0);
#endif
}
