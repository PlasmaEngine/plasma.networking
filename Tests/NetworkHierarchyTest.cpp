#include "NetworkTestPCH.h"

#include <NetworkPlugin/Components/NetworkPredictedComponent.h>

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

PL_CREATE_SIMPLE_TEST(Network, SpawnHierarchy)
{
  TestPrefabs prefabs;
  const auto pawn = prefabs.Add("ParentedPawn", [](plWorld&, plGameObject*) {});
  NetworkEndpoint server, early, late;
  const Pumped all({&server, &early, &late});
  for (auto* endpoint : {&server, &early, &late})
  {
    PL_LOCK(endpoint->m_World.GetWriteMarker());
    endpoint->m_World.GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(plNetworkPredictionManager::GetFixedDeltaTime()));
    endpoint->RegisterPrefab(pawn);
  }
  if (!PL_TEST_BOOL(ConnectAllAs(NetworkEndpoint::Role::Server, all, server, {&early})))
    return;

  const plTransform local(plVec3(1, 2, 3), plQuat::MakeFromAxisAndAngle(plVec3::MakeAxisX(), plAngle::MakeFromDegree(30)), plVec3(1, 2, 1));
  plUInt32 id;
  {
    PL_LOCK(server.m_World.GetWriteMarker());
    plGameObjectDesc desc;
    desc.m_bDynamic = true;
    desc.m_LocalPosition.Set(10, 20, 30);
    desc.m_LocalRotation = plQuat::MakeFromAxisAndAngle(plVec3::MakeAxisZ(), plAngle::MakeFromDegree(90));
    desc.m_LocalUniformScaling = 2;
    plGameObject* pParent = nullptr;
    server.m_World.CreateObject(desc, pParent);
    // The dynamic parent has moved since its last transform update.
    pParent->SetLocalPosition(plVec3(20, 30, 40));
    id = server.m_pModule->GetObjectManager()->SpawnNetworkObject(pawn, local, pParent->GetHandle());
  }
  if (!PL_TEST_BOOL(id != 0 && PumpAll(all, [&] { return early.FindSpawned(id) != nullptr; })))
    return;
  if (!PL_TEST_BOOL(late.Start(false, server.GetPort()) && PumpAll(all, [&] { return late.FindSpawned(id) != nullptr; })))
    return;

  PL_LOCK(server.m_World.GetReadMarker());
  const auto expected = server.FindSpawned(id)->GetGlobalTransform();
  PL_TEST_BOOL(expected.m_vPosition.IsEqual(plVec3(16, 32, 46), 0.001f));
  for (auto* client : {&early, &late})
  {
    PL_LOCK(client->m_World.GetReadMarker());
    PL_TEST_BOOL(client->FindSpawned(id)->GetParent() == nullptr);
    PL_TEST_BOOL(client->FindSpawned(id)->GetGlobalTransform().IsEqual(expected, 0.001f));
  }
}

PL_CREATE_SIMPLE_TEST(Network, PredictionHandoff)
{
  TestPrefabs prefabs;
  const auto pawn = prefabs.Add("PredictedPawn", [](plWorld& world, plGameObject* pRoot)
    {
      AddComponent<plNetworkPredictedComponent>(world, pRoot);
      AddComponent<plNetworkPredictedComponent>(world, AddChild(world, pRoot, "Mover"));
    });
  NetworkEndpoint server, early, late;
  const Pumped all({&server, &early, &late});
  for (auto* endpoint : {&server, &early, &late})
  {
    PL_LOCK(endpoint->m_World.GetWriteMarker());
    endpoint->m_World.GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(plNetworkPredictionManager::GetFixedDeltaTime()));
    endpoint->RegisterPrefab(pawn);
  }
  if (!PL_TEST_BOOL(ConnectAllAs(NetworkEndpoint::Role::Server, all, server, {&early})))
    return;

  // Give the first owner a head start. The next owner has an independent, lower tick counter.
  {
    PL_LOCK(early.m_World.GetWriteMarker());
    for (int i = 0; i < 48; ++i)
      early.m_pModule->GetPredictionManager()->Update(8 * plNetworkPredictionManager::GetFixedDeltaTime());
  }
  // Bound the number of simulated ticks even when a regression prevents an acknowledgement.
  auto waitFor = [&](auto ready)
  {
    for (plUInt32 i = 0; i < 90; ++i)
    {
      PumpOnce(all);
      if (ready())
        return true;
      plThreadUtils::YieldTimeSlice();
    }
    return false;
  };
  const plUInt32 id = server.Spawn(pawn, early.m_pModule->GetLocalClientID());
  auto tick = [&](NetworkEndpoint& endpoint, plStringView child = {}) -> plUInt32
  {
    auto* pComponent = endpoint.FindSpawnedComponent<plNetworkPredictedComponent>(id, child);
    return pComponent ? pComponent->GetLastServerState().m_uiTick : 0;
  };
  if (!PL_TEST_BOOL(id != 0 && waitFor([&] { return tick(early) > 0; })))
    return;
  PL_TEST_BOOL(waitFor([&] { return tick(early, "Mover") > 0; }));
  if (!PL_TEST_BOOL(late.Start(false, server.GetPort()) && waitFor([&] { return late.FindSpawned(id) != nullptr; })))
    return;

  const plUInt32 oldTick = tick(server);
  const plUInt32 newOwner = late.m_pModule->GetLocalClientID();
  {
    PL_LOCK(server.m_World.GetWriteMarker());
    PL_TEST_BOOL(server.m_pModule->GetObjectManager()->TransferOwnership(id, newOwner));
    PL_TEST_INT(tick(server), 0);
    PL_TEST_INT(tick(server, "Mover"), 0);
  }
  if (!PL_TEST_BOOL(waitFor([&] { return early.GetOwnerOf(id) == newOwner && late.GetOwnerOf(id) == newOwner; })))
    return;
  PL_TEST_INT(tick(early), 0);
  PL_TEST_INT(tick(early, "Mover"), 0);
  PL_TEST_BOOL(waitFor([&] { return tick(late) > 0 && tick(late, "Mover") > 0; }));
  PL_TEST_BOOL(tick(late) < oldTick && tick(late, "Mover") < oldTick);
  server.Stop();
  PL_TEST_INT(server.m_pModule->GetPredictionManager()->GetCurrentTick(), 0);
}
