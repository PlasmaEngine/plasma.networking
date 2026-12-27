#include "NetworkTestPCH.h"

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

class plNetworkJoinStateProbe;
using plNetworkJoinStateProbeManager = plComponentManager<plNetworkJoinStateProbe>;

/// A scene component with an initial-only record. A large record becomes smaller when loading finishes.
class plNetworkJoinStateProbe : public plNetworkComponent
{
  PL_DECLARE_COMPONENT_TYPE(plNetworkJoinStateProbe, plNetworkComponent, plNetworkJoinStateProbeManager);

public:
  plUInt32 m_uiInitialWrites = 0;
  plUInt32 m_uiReceived = 0;
  plString m_sText = "ready";

  void NetworkSerializeForClient(plNetworkMessage& msg, plUInt32, bool bInitialSync) override
  {
    if (bInitialSync)
    {
      ++m_uiInitialWrites;
      msg.WriteString(m_sText);
    }
  }

  void NetworkDeserialize(plNetworkMessage& msg) override
  {
    m_sText = msg.ReadString();
    ++m_uiReceived;
  }
};

PL_BEGIN_COMPONENT_TYPE(plNetworkJoinStateProbe, 1, plComponentMode::Dynamic)
PL_END_COMPONENT_TYPE

PL_CREATE_SIMPLE_TEST(Network, InitialStateRetry)
{
  const plTime previous = plNetworkClock::GetOffset();
  PL_SCOPE_EXIT(plNetworkClock::SetOffset(previous));
  auto advance = [](int milliseconds = 125)
  {
    plNetworkClock::SetOffset(plNetworkClock::GetOffset() + plTime::MakeFromMilliseconds(milliseconds));
  };
  auto add = [](NetworkEndpoint& endpoint)
  {
    PL_LOCK(endpoint.m_World.GetWriteMarker());
    auto* pProbe = AddComponent<plNetworkJoinStateProbe>(endpoint.m_World, endpoint.m_pComponent->GetOwner());
    pProbe->SetNetworkRole(plNetworkRoleEnum::Server);
    endpoint.m_World.Update();
    return pProbe;
  };
  NetworkEndpoint server, first, late;
  auto* pSource = add(server);
  auto* pFirst = add(first);
  auto* pLate = add(late);
  const Pumped all({&server, &first, &late});
  if (!PL_TEST_BOOL(ConnectAllAs(NetworkEndpoint::Role::Server, all, server, {&first}) &&
        PumpAll(all, [&] { return pFirst->m_uiReceived == 1; })))
    return;

  plStringBuilder large;
  for (int i = 0; i < 256; ++i)
    large.Append("loading...");
  pSource->m_sText = large;
  if (!PL_TEST_BOOL(late.Start(false, server.GetPort()) &&
        PumpAll(all, [&] { return late.m_pModule->IsConnected() && pSource->m_uiInitialWrites >= 2; })))
    return;
  PL_TEST_INT(pLate->m_uiReceived, 0);

  // There is no delta or dirty flag for this data. Only the late joiner needs a fresh snapshot.
  pSource->m_sText = "level loaded";
  advance();
  for (int i = 0; i < 20; ++i)
    PumpOnce(all);
  PL_TEST_INT(pFirst->m_uiReceived, 1);
  PL_TEST_INT(pLate->m_uiReceived, 1);
  PL_TEST_STRING(pLate->m_sText, "level loaded");
  PL_TEST_INT(pSource->m_uiInitialWrites, 3);

  // A failed explicit resync must not charge the byte budget or retry indefinitely.
  pSource->m_sText = large;
  auto* pClient = server.FindClient(late);
  if (!PL_TEST_BOOL(pClient != nullptr))
    return;
  const auto before = server.m_pModule->GetBandwidthManager()->GetBytesSentThisSecond();
  {
    PL_LOCK(server.m_World.GetWriteMarker());
    server.m_pModule->SyncComponentStateToClient(pSource, pClient);
  }
  PL_TEST_INT(server.m_pModule->GetBandwidthManager()->GetBytesSentThisSecond(), before);
  for (int wait : {125, 225, 425, 425})
  {
    advance(wait);
    PumpOnce(all);
  }
  PL_TEST_INT(pSource->m_uiInitialWrites, 7);
  PL_TEST_INT(pLate->m_uiReceived, 1);

  // A successful explicit resync supersedes a queued retry.
  const auto queued = server.m_pModule->GetBandwidthManager()->GetBytesSentThisSecond();
  {
    PL_LOCK(server.m_World.GetWriteMarker());
    server.m_pModule->SyncComponentStateToClient(pSource, pClient);
    pSource->m_sText = "second round";
    server.m_pModule->SyncComponentStateToClient(pSource, pClient);
  }
  // One accepted replication header, string length and payload.
  PL_TEST_INT(server.m_pModule->GetBandwidthManager()->GetBytesSentThisSecond() - queued, 9 + 2 + pSource->m_sText.GetElementCount());
  advance();
  for (int i = 0; i < 20; ++i)
    PumpOnce(all);
  PL_TEST_INT(pSource->m_uiInitialWrites, 9);
  PL_TEST_INT(pLate->m_uiReceived, 2);
  PL_TEST_STRING(pLate->m_sText, "second round");

  // The scene can replace a component with another sharing its NetID before the retry becomes due.
  const plUInt32 oldID = pSource->GetNetID();
  {
    PL_LOCK(server.m_World.GetWriteMarker());
    pSource->m_sText = large;
    server.m_pModule->SyncComponentStateToClient(pSource, pClient);
    pSource->GetOwningManager()->DeleteComponent(pSource);
    server.m_World.Update();
  }
  auto* pReplacement = add(server);
  PL_TEST_INT(pReplacement->GetNetID(), oldID);
  advance();
  for (int i = 0; i < 20; ++i)
    PumpOnce(all);
  PL_TEST_INT(pReplacement->m_uiInitialWrites, 0);
  PL_TEST_INT(pLate->m_uiReceived, 2);

  // A departing recipient does not leave the replacement serializing unneeded snapshots.
  const auto lateID = pClient->m_uiClientID;
  {
    PL_LOCK(server.m_World.GetWriteMarker());
    pReplacement->m_sText = large;
    server.m_pModule->SyncComponentStateToClient(pReplacement, pClient);
  }
  late.Stop();
  if (!PL_TEST_BOOL(PumpAll(all, [&] { return server.m_pModule->GetClient(lateID) == nullptr; })))
    return;
  advance();
  PumpOnce(all);
  PL_TEST_INT(pReplacement->m_uiInitialWrites, 1);
}
