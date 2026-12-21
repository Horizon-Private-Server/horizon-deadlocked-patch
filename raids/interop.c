#include <float.h>
#include <libdl/random.h>
#include <libdl/guber.h>
#include <libdl/player.h>
#include "include/game.h"
#include "include/interop.h"
#include "include/utils.h"
#include "common.h"
#include "include/hop.h"
#include "include/mob.h"
#include "include/bubble.h"
#include "include/loot.h"
#include "include/dzo_stats.h"

void onMissionComplete(int cuboidIdx);
void onMissionFail(void);

//--------------------------------------------------------------------------
void raidsInteropInit(void)
{
  if (!hasMapConfig())
    return;

  mapConfig->Functions.ModePushDamageBubbleFunc = &bubblePush;
  mapConfig->Functions.ModeGetAmmoRefillCostFunc = &getAmmoRefillCost;
  mapConfig->Functions.ModeBeginWorldHopFunc = &hopBegin;
  mapConfig->Functions.ModePopulateSpawnArgsFunc = &mobPopulateSpawnArgsFromConfig;
  mapConfig->Functions.ModeRegisterNpcFunc = &mobRegisterNpc;
  mapConfig->Functions.ModeOnGetGuberFunc = &getGuber;
  mapConfig->Functions.ModeOnGuberEventFunc = &handleEvent;
  mapConfig->Functions.ModeTryCreateMobFunc = &mobCreate;
  mapConfig->Functions.ModeRequestLootFunc = &lootRequest;
  mapConfig->Functions.ModeOnMissionCompleteFunc = &onMissionComplete;
  mapConfig->Functions.ModeOnMissionFailFunc = &onMissionFail;
  mapConfig->Functions.ModeProcessPlayerDamageFunc = &raidsProcessPlayerDamage;
  mapConfig->Functions.ModeDrawHudFunc = &raidsDrawHud;
  mapConfig->Functions.ModeProgressionRewardFunc = &raidsDzoStatsReward;
  mapConfig->Functions.ModeProgressionContractsFunc = &raidsDzoStatsContracts;
}

//--------------------------------------------------------------------------
void raidsModifyPlayerStats(Player *player, struct RaidsPlayerStats *stats)
{
  if (!hasMapConfig() || !stats)
    return;

  struct RaidsPlayerStats baseline = *stats;
  if (mapConfig->Functions.ModifyPlayerStatsFunc)
    mapConfig->Functions.ModifyPlayerStatsFunc(player, stats);

  if (!(stats->Speed > 0 && stats->Speed <= FLT_MAX))
    stats->Speed = baseline.Speed;
  if (!(stats->MaxHealth > 0 && stats->MaxHealth <= FLT_MAX))
    stats->MaxHealth = baseline.MaxHealth;
}

//--------------------------------------------------------------------------
void raidsOnPlayerUpdate(Player *player)
{
  if (hasMapConfig() && mapConfig->Functions.OnPlayerUpdateFunc)
    mapConfig->Functions.OnPlayerUpdateFunc(player);
}

//--------------------------------------------------------------------------
void raidsOnPlayerDied(Player *player)
{
  if (player) raidsDzoStatsDeath(player->PlayerId);
  if (hasMapConfig() && mapConfig->Functions.OnPlayerDiedFunc)
    mapConfig->Functions.OnPlayerDiedFunc(player);
}

//--------------------------------------------------------------------------
void raidsOnPlayerRevived(Player *player)
{
  if (hasMapConfig() && mapConfig->Functions.OnPlayerRevivedFunc)
    mapConfig->Functions.OnPlayerRevivedFunc(player);
}

//--------------------------------------------------------------------------
void raidsProcessPlayerDamage(Moby *target, Moby *source, float *damage, u32 *damageFlags, struct RaidsDamageFlags *customFlags)
{
  if (!target || !source || !damage || !damageFlags || !customFlags || !hasMapConfig())
    return;
  Player *player = guberMobyGetPlayerDamager(source);
  if (!playerIsValid(player) || !player->IsLocal || player->PlayerId < 0 || player->PlayerId >= GAME_MAX_PLAYERS)
    return;

  enum MobDamageSource sourceId = getDamageSourceFromOClass(source->OClass);
  int weaponId = getWeaponIdFromDamageSource(sourceId);
  RaidsInventoryItem_t *item = NULL;
  if (mapConfig->BankVTable && mapConfig->BankVTable->GetEquippedWeaponFromGadgetBox)
    item = mapConfig->BankVTable->GetEquippedWeaponFromGadgetBox(player->GadgetBox, weaponId);

  // Match mob hits: native damage, Hero level, holoshield quad, then crit/skills.
  float amount = *damage;

  // wrench already has its own hero level damage bonus
  if (weaponId != WEAPON_ID_WRENCH)
    amount *= 1 + PLAYER_LEVEL_DAMAGE_FACTOR * State.PlayerStates[player->PlayerId].State.Level;

  // holoshield damage doesn't natively receive quad damage boost
  if (sourceId == MOB_DAMAGE_SOURCE_HOLOSHIELD)
    amount *= player->DamageMultiplier;

  struct RaidsPlayerDamageContext context = {
    .Attacker = player,
    .Source = source,
    .Target = target,
    .WeaponId = weaponId,
    .DamageSource = sourceId,
    .Damage = amount,
    .CritChance = item ? item->WeaponData.CritChance / 255.0f : 0,
    .CritMultiplier = 3,
    .DamageFlags = *damageFlags,
    .CustomFlags = *customFlags,
  };

  raidsFinalizePlayerDamage(&context);
  *damage = context.Damage;
  *damageFlags = context.DamageFlags;
  *customFlags = context.CustomFlags;
}

//--------------------------------------------------------------------------
void raidsFinalizePlayerDamage(struct RaidsPlayerDamageContext *context)
{
  if (!context || !context->Attacker || !context->Attacker->IsLocal || !hasMapConfig())
    return;

  if (mapConfig->Functions.ModifyPlayerCritChanceFunc)
    mapConfig->Functions.ModifyPlayerCritChanceFunc(context);

  if (!(context->CritChance >= 0 && context->CritChance <= FLT_MAX))
    context->CritChance = 0;
  if (context->CritChance > 1)
    context->CritChance = 1;

  context->CustomFlags.Critical = rollChance(context->CritChance);

  if (mapConfig->Functions.ModifyPlayerCritDamageFunc)
    mapConfig->Functions.ModifyPlayerCritDamageFunc(context);

  if (!(context->CritMultiplier >= 0 && context->CritMultiplier <= FLT_MAX))
    context->CritMultiplier = 3;

  if (context->CustomFlags.Critical)
    context->Damage *= context->CritMultiplier;
  if (mapConfig->Functions.FinalizePlayerDamageFunc)
    mapConfig->Functions.FinalizePlayerDamageFunc(context);

  if (!(context->Damage >= 0 && context->Damage <= FLT_MAX))
    context->Damage = 0;
}

//--------------------------------------------------------------------------
u32 raidsDamageToQuarters(float damage)
{
  if (!(damage > 0 && damage <= FLT_MAX))
    return 0;

  // Use signed conversions: the EE runtime has no double-to-unsigned helper.
  if (damage >= 1073741824.0f)
    return 0xFFFFFFFFU;
  float quarters = damage * 4.0f;
  if (quarters >= 2147483648.0f)
    return 0x80000000U | (u32)(s32)(quarters - 2147483648.0f);
  return (u32)(s32)quarters;
}

//--------------------------------------------------------------------------
void raidsMobAfterDamage(Moby *moby, struct MobDamageEventArgs *args, float appliedDamage)
{
  if (hasMapConfig() && mapConfig->Functions.MobAfterDamageFunc)
    mapConfig->Functions.MobAfterDamageFunc(moby, args, appliedDamage);
}
