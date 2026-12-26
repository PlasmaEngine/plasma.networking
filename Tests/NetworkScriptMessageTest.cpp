#include "NetworkTestPCH.h"

#include <Foundation/Reflection/ReflectionUtils.h>
#include <NetworkPlugin/Scripting/ScriptExtensionClass_Networking.h>

#include "NetworkTestHarness.h"

using namespace NetworkTestHarness;

namespace
{
  using Role = NetworkEndpoint::Role;
  using Net = plScriptExtensionClass_Networking;

  constexpr plUInt32 ScriptMessageCall = 1;
  constexpr plUInt32 ReadyCall = 2;

  /// \brief An endpoint with a component that records what a script on its object would receive.
  struct ScriptEndpoint : NetworkEndpoint
  {
    plNetworkMessageProbeComponent* m_pProbe = nullptr;

    ScriptEndpoint()
    {
      PL_LOCK(m_World.GetWriteMarker());
      plGameObjectDesc desc;
      desc.m_sName.Assign("Script");
      desc.m_bDynamic = true;
      plGameObject* pObject = nullptr;
      m_World.CreateObject(desc, pObject);
      m_pProbe = AddComponent<plNetworkMessageProbeComponent>(m_World, pObject);
      m_World.Update();
    }

    plUInt32 GetID() const { return m_pModule->GetLocalClientID(); }
    plUInt32 GetReceived() const { return m_pProbe->m_Messages.GetCount(); }

    bool ToServer(plStringView sName, const plVariant& value)
    {
      PL_LOCK(m_World.GetWriteMarker());
      return Net::SendToServer(&m_World, sName, value);
    }

    bool ToClient(plUInt32 uiClientID, plStringView sName, const plVariant& value)
    {
      PL_LOCK(m_World.GetWriteMarker());
      return Net::SendToClient(&m_World, uiClientID, sName, value);
    }

    bool ToAllClients(plStringView sName, const plVariant& value)
    {
      PL_LOCK(m_World.GetWriteMarker());
      return Net::SendToAllClients(&m_World, sName, value);
    }

    bool Ready(bool bReady)
    {
      PL_LOCK(m_World.GetWriteMarker());
      return Net::SetReady(&m_World, bReady);
    }

    plNetworkDisconnectReason::Enum GetReason()
    {
      PL_LOCK(m_World.GetWriteMarker());
      return Net::GetLastDisconnectReason(&m_World);
    }
  };

  /// \brief The start of a frame that is addressed to the session itself.
  struct SessionFrame
  {
    plUInt8 m_Bytes[1500] = {};
    plNetworkMessage m_Msg{m_Bytes, 0, sizeof(m_Bytes), 0, 0};

    SessionFrame(plUInt32 uiCallID, plUInt8 uiArguments)
    {
      m_Msg.WriteUInt8(plNetworkMessageIDs::ObjectRpc);
      m_Msg.WriteUInt32(uiCallID);
      m_Msg.WriteUInt32(0);
      m_Msg.WriteUInt8(uiArguments);
    }

    SessionFrame& Text(plStringView sText)
    {
      m_Msg.WriteUInt8(plVariantType::String);
      m_Msg.WriteString(plString(sText));
      return *this;
    }

    SessionFrame& Int(plInt32 iValue)
    {
      m_Msg.WriteUInt8(plVariantType::Int32);
      m_Msg.WriteInt32(iValue);
      return *this;
    }

    SessionFrame& Float(float fValue)
    {
      m_Msg.WriteUInt8(plVariantType::Float);
      m_Msg.WriteFloat(fValue);
      return *this;
    }
  };

  plString MakeText(plUInt32 uiLength)
  {
    plStringBuilder sText;
    for (plUInt32 i = 0; i < uiLength; ++i)
      sText.Append("x");
    return sText;
  }

  /// \brief Gives up on a silent connection after a fraction of a second.
  void ShortenTimeout(NetworkEndpoint& client)
  {
    enet_peer_timeout(&plNetworkTestAccess::Host(client.m_pModule->GetPeer())->peers[0], 2, 200, 400);
  }

  bool WaitForEnd(const Pumped& pumped, NetworkEndpoint& client, plTime timeout = plTime::MakeFromSeconds(5))
  {
    return PumpAll(pumped, [&] { return client.m_pModule->GetPeer() == nullptr; }, timeout);
  }
} // namespace

PL_CREATE_SIMPLE_TEST_GROUP(NetworkScript);

PL_CREATE_SIMPLE_TEST(NetworkScript, ScriptMessages)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Every script language finds the functions and properties")
  {
    const plRTTI* pType = plGetStaticRTTI<plScriptExtensionClass_Networking>();
    for (const char* szFunction : {"SendToServer", "SendToClient", "SendToAllClients", "SetScriptMessageLimit", "SetReady", "IsPlayerReady", "AreAllPlayersReady",
           "GetLastDisconnectReason", "RegisterNetworkPrefab", "SpawnNetworkObject", "DespawnNetworkObject", "GetOwnerClientID"})
    {
      bool bFound = false;
      for (const plAbstractFunctionProperty* pFunction : pType->GetFunctions())
        bFound |= plStringUtils::IsEqual(pFunction->GetPropertyName(), szFunction);
      PL_TEST_BOOL_MSG(bFound, "%s is not reflected", szFunction);
    }

    plMsgNetworkPlayerJoined joined;
    joined.m_uiClientID = 7;
    PL_TEST_BOOL(plReflectionUtils::GetMemberPropertyValue(static_cast<const plAbstractMemberProperty*>(joined.GetDynamicRTTI()->FindPropertyByName("ClientID")), &joined) == plVariant(7u));

    plMsgNetworkPlayerLeft left;
    left.m_uiClientID = 8;
    PL_TEST_BOOL(plReflectionUtils::GetMemberPropertyValue(static_cast<const plAbstractMemberProperty*>(left.GetDynamicRTTI()->FindPropertyByName("ClientID")), &left) == plVariant(8u));

    plStringBuilder sReason;
    PL_TEST_BOOL(plReflectionUtils::EnumerationToString(plGetStaticRTTI<plNetworkDisconnectReason>(), plNetworkDisconnectReason::ServerFull, sReason, plReflectionUtils::EnumConversionMode::ValueNameOnly));
    PL_TEST_STRING(sReason, "ServerFull");
  }

  for (Role role : {Role::Host, Role::Server})
  {
    PL_TEST_BLOCK(plTestBlock::Enabled, "A client's values reach the server, with the client's ID and in order")
    {
      ScriptEndpoint server, a, b;
      const Pumped all({&server, &a, &b});
      if (!PL_TEST_BOOL(ConnectAllAs(role, all, server, {&a, &b})))
        return;

      const plVariant values[] = {true, -12, 34u, 1.5f, 2.25, plString("Player \xC3\xA9"), plVec3(1, 2, 3)};
      for (const plVariant& value : values)
        PL_TEST_BOOL(a.ToServer("Value", value));
      PL_TEST_BOOL(b.ToServer("Other", 1));

      NETWORK_TEST_WAIT(PumpAll(all, [&] { return server.GetReceived() == PL_ARRAY_SIZE(values) + 1; }), "The server got %u messages.", server.GetReceived());

      plUInt32 uiNext = 0;
      for (const plMsgNetworkScriptMessage& msg : server.m_pProbe->m_Messages)
      {
        if (msg.m_sName == "Other")
        {
          PL_TEST_INT(msg.m_uiSenderClientID, b.GetID());
          continue;
        }

        PL_TEST_INT(msg.m_uiSenderClientID, a.GetID());
        PL_TEST_BOOL(uiNext < PL_ARRAY_SIZE(values) && msg.m_Value == values[uiNext] && msg.m_Value.GetType() == values[uiNext].GetType());
        ++uiNext;
      }

      // Nobody else sees what a client tells the server.
      PL_TEST_INT(a.GetReceived(), 0);
      PL_TEST_INT(b.GetReceived(), 0);
    }

    PL_TEST_BLOCK(plTestBlock::Enabled, "The server reaches one client or all of them")
    {
      ScriptEndpoint server, a, b;
      const Pumped all({&server, &a, &b});
      if (!PL_TEST_BOOL(ConnectAllAs(role, all, server, {&a, &b})))
        return;

      PL_TEST_BOOL(server.ToClient(a.GetID(), "One", 1));
      PL_TEST_BOOL(server.ToAllClients("All", 2));
      NETWORK_TEST_WAIT(PumpAll(all, [&] { return a.GetReceived() == 2 && b.GetReceived() == 1; }), "A got %u, B got %u messages.", a.GetReceived(), b.GetReceived());
      PumpFor(all, plTime::MakeFromMilliseconds(50));

      PL_TEST_BOOL(a.m_pProbe->m_Messages[0].m_sName == "One" && a.m_pProbe->m_Messages[1].m_sName == "All");
      PL_TEST_BOOL(b.m_pProbe->m_Messages[0].m_sName == "All");
      PL_TEST_INT(b.m_pProbe->m_Messages[0].m_uiSenderClientID, server.m_pModule->GetServerClientID());

      // All clients includes the player of a host, and a dedicated server has none.
      PL_TEST_INT(server.GetReceived(), role == Role::Host ? 1 : 0);
      PL_TEST_BOOL(server.ToClient(server.GetID(), "Self", 3) == (role == Role::Host));
      PL_TEST_BOOL(!server.ToClient(1000, "Nobody", 3));
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A host sends to itself the same way, one update later")
  {
    ScriptEndpoint host;
    const Pumped all({&host});
    if (!PL_TEST_BOOL(host.Start(true)))
      return;

    host.m_pProbe->m_bEcho = true;
    PL_TEST_BOOL(host.ToServer("Self", 5));
    PL_TEST_INT(host.GetReceived(), 0);

    // The echo of a message is one more message in the next update, not a loop in this one.
    host.Pump();
    PL_TEST_INT(host.GetReceived(), 1);
    host.Pump();
    PL_TEST_INT(host.GetReceived(), 2);
    PL_TEST_INT(host.m_pProbe->m_Messages[0].m_uiSenderClientID, host.GetID());

    // Nothing of an ended session is delivered in the next one.
    host.m_pProbe->m_Messages.Clear();
    host.Stop();
    PL_TEST_BOOL(host.Start(true));
    PumpFor(all, plTime::MakeFromMilliseconds(20));
    PL_TEST_INT(host.GetReceived(), 0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "What can't be sent is refused where it is sent")
  {
    ScriptEndpoint host, a;
    const Pumped all({&host, &a});
    PL_TEST_BOOL(!a.ToServer("Early", 1));
    PL_TEST_BOOL(!a.Ready(true));

    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a})))
      return;

    PL_TEST_BOOL(a.ToServer("Longest", MakeText(plNetworkSession::MaxScriptMessageTextLength)));
    PL_TEST_BOOL(a.ToServer(MakeText(plNetworkSession::MaxScriptMessageNameLength), 1));
    PL_TEST_BOOL(!a.ToServer("TooLong", MakeText(plNetworkSession::MaxScriptMessageTextLength + 1)));
    PL_TEST_BOOL(!a.ToServer(MakeText(plNetworkSession::MaxScriptMessageNameLength + 1), 1));
    PL_TEST_BOOL(!a.ToServer("", 1));
    PL_TEST_BOOL(!a.ToServer("Nothing", plVariant()));
    PL_TEST_BOOL(!a.ToServer("Infinite", plMath::Infinity<float>()));
    PL_TEST_BOOL(!a.ToServer("Array", plVariantArray()));

    // Only a server speaks to clients.
    PL_TEST_BOOL(!a.ToClient(a.GetID(), "Client", 1));
    PL_TEST_BOOL(!a.ToAllClients("Client", 1));

    NETWORK_TEST_WAIT(PumpAll(all, [&] { return host.GetReceived() == 2; }), "The host got %u messages.", host.GetReceived());
    PumpFor(all, plTime::MakeFromMilliseconds(50));
    PL_TEST_INT(host.GetReceived(), 2);
    PL_TEST_BOOL(a.m_pModule->IsConnected());
  }
}

PL_CREATE_SIMPLE_TEST(NetworkScript, UntrustedScriptMessages)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Malformed frames are not delivered and end the connection when they repeat")
  {
    const auto send = [&](HostileClient& client, plUInt32 uiCase)
    {
      switch (uiCase)
      {
        case 0: // no name
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text("").Int(1).m_Msg);
        case 1: // name too long
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text(MakeText(plNetworkSession::MaxScriptMessageNameLength + 1)).Int(1).m_Msg);
        case 2: // text too long
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text("Name").Text(MakeText(plNetworkSession::MaxScriptMessageTextLength + 1)).m_Msg);
        case 3: // name is a number
          return client.Send(SessionFrame(ScriptMessageCall, 2).Int(1).Int(1).m_Msg);
        case 4: // value missing
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text("Name").m_Msg);
        case 5: // bytes left over
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text("Name").Int(1).Int(2).m_Msg);
        case 6: // another number of arguments
          return client.Send(SessionFrame(ScriptMessageCall, 3).Text("Name").Int(1).Int(2).m_Msg);
        case 7: // not a finite number
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text("Name").Float(plMath::NaN<float>()).m_Msg);
        case 8: // not UTF-8
          return client.Send(SessionFrame(ScriptMessageCall, 2).Text("Name\xFF\xFE").Int(1).m_Msg);
        default: // ready is not a bool
          return client.Send(SessionFrame(ReadyCall, 1).Int(1).m_Msg);
      }
    };

    for (plUInt32 uiCase = 0; uiCase < 10; ++uiCase)
    {
      ScriptEndpoint host;
      if (!PL_TEST_BOOL(host.Start(true)))
        return;

      HostileClient client(host.GetPort(), 100 + uiCase);
      const Pumped all({&host}, {&client});
      PumpHostile(host, client);
      client.Handshake();
      Settle(all);

      send(client, uiCase);
      Settle(all);
      PL_TEST_BOOL_MSG(host.GetReceived() == 0 && !client.m_bDisconnected, "case %u: %u messages delivered, disconnected %d", uiCase, host.GetReceived(), client.m_bDisconnected);

      for (plUInt32 i = 0; i < 4; ++i)
        send(client, uiCase);
      PL_TEST_BOOL_MSG(PumpAll(all, [&] { return client.m_bDisconnected; }), "case %u: still connected after five malformed messages", uiCase);
      PL_TEST_INT(host.GetReceived(), 0);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Calls the server does not know are dropped and nobody speaks before the handshake")
  {
    ScriptEndpoint host;
    if (!PL_TEST_BOOL(host.Start(true)))
      return;

    HostileClient known(host.GetPort(), 200);
    const Pumped all({&host}, {&known});
    PumpHostile(host, known);
    known.Send(SessionFrame(ScriptMessageCall, 2).Text("Early").Int(1).m_Msg);
    Settle(all);
    PL_TEST_INT(host.GetReceived(), 0);

    known.Handshake();
    Settle(all);
    for (plUInt32 i = 0; i < 10; ++i)
      known.Send(SessionFrame(1000 + i, 1).Int(1).m_Msg);
    known.Send(SessionFrame(ScriptMessageCall, 2).Text("Late").Int(1).m_Msg);
    Settle(all);

    PL_TEST_BOOL(!known.m_bDisconnected);
    if (PL_TEST_INT(host.GetReceived(), 1))
    {
      // The ID is the one the host gave this connection: nothing in the frame could name another.
      PL_TEST_INT(host.m_pProbe->m_Messages[0].m_uiSenderClientID, host.m_pModule->GetClients()[0]->m_uiClientID);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A client can't flood the server, and the others are not affected")
  {
    ScriptEndpoint host, a, b;
    const Pumped all({&host, &a, &b});
    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a, &b})))
      return;

    {
      PL_LOCK(host.m_World.GetWriteMarker());
      Net::SetScriptMessageLimit(&host.m_World, 20);
    }

    const plTime start = plTime::Now();
    for (plUInt32 i = 0; i < 50; ++i)
      PL_TEST_BOOL(a.ToServer("Flood", plInt32(i)));
    for (plUInt32 i = 0; i < 10; ++i)
      PL_TEST_BOOL(b.ToServer("Calm", plInt32(i)));
    PumpFor(all, plTime::MakeFromMilliseconds(200));

    plUInt32 uiFlood = 0, uiCalm = 0;
    for (const plMsgNetworkScriptMessage& msg : host.m_pProbe->m_Messages)
      ++(msg.m_sName == "Flood" ? uiFlood : uiCalm);
    PL_TEST_BOOL_MSG(uiFlood == 20 && uiCalm == 10, "%u flood and %u calm messages arrived in %.2f s", uiFlood, uiCalm, (plTime::Now() - start).GetSeconds());

    // A flood is dropped, not punished, and the client is heard again a second later.
    PL_TEST_BOOL(a.m_pModule->IsConnected());
    PumpFor(all, plTime::MakeFromSeconds(1.1));
    host.m_pProbe->m_Messages.Clear();
    a.ToServer("Again", 1);
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return host.GetReceived() == 1; }), "The client is not heard after a second.");
  }
}

PL_CREATE_SIMPLE_TEST(NetworkScript, ReadyAndPlayers)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Ready reaches the host")
  {
    ScriptEndpoint host, a, b;
    const Pumped all({&host, &a, &b});
    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a, &b})))
      return;

    plNetworkSession* pSession = host.m_pModule->GetSession();
    PL_TEST_BOOL(host.Ready(true) && a.Ready(true));
    PL_TEST_BOOL(a.m_pModule->GetSession()->IsPlayerReady(a.GetID()));
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return pSession->IsPlayerReady(a.GetID()); }), "The host does not know that A is ready.");
    PL_TEST_BOOL(!pSession->IsPlayerReady(b.GetID()) && !pSession->AreAllPlayersReady());
    PL_TEST_INT(host.m_pProbe->m_uiAllReady, 0);

    b.Ready(true);
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return pSession->AreAllPlayersReady(); }), "The host does not know that everyone is ready.");
    PL_TEST_INT(host.m_pProbe->m_uiAllReady, 1);

    a.Ready(false);
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return !pSession->IsPlayerReady(a.GetID()); }), "The host does not know that A is no longer ready.");

    // The one that was not ready leaves, so everyone left is ready.
    a.Stop();
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return pSession->GetPlayerCount() == 2; }), "A is still a player.");
    PL_TEST_BOOL(pSession->AreAllPlayersReady());

    // The next session starts without anyone ready.
    b.Stop();
    PL_TEST_BOOL(!b.m_pModule->GetSession()->IsPlayerReady(b.GetID()));
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A dedicated server knows when its players are ready and is no player itself")
  {
    ScriptEndpoint server, a;
    const Pumped all({&server, &a});
    if (!PL_TEST_BOOL(ConnectAllAs(Role::Server, all, server, {&a})))
      return;

    PL_TEST_BOOL(!server.Ready(true));
    a.Ready(true);
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return server.m_pModule->GetSession()->AreAllPlayersReady(); }), "The server does not know that its player is ready.");
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Joined and left name the player")
  {
    ScriptEndpoint host, a, b;
    const Pumped all({&host, &a, &b});
    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a, &b})))
      return;

    const plUInt32 uiA = a.GetID();
    const plUInt32 uiB = b.GetID();
    PL_TEST_BOOL(PumpAll(all, [&] { return host.m_pProbe->m_Joined.GetCount() == 3; }));
    PL_TEST_BOOL(host.m_pProbe->m_Joined.Contains(host.GetID()) && host.m_pProbe->m_Joined.Contains(uiA) && host.m_pProbe->m_Joined.Contains(uiB));

    a.Stop();
    PL_TEST_BOOL(PumpAll(all, [&] { return host.m_pProbe->m_Left.GetCount() == 1; }));
    PL_TEST_BOOL(host.m_pProbe->m_Left.Contains(uiA));
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A host script spawns an object for a player")
  {
    TestPrefabs prefabs;
    const plHashedString sPawn = prefabs.Add("ScriptPawn", [](plWorld& ref_world, plGameObject* pRoot)
      {
        AddComponent<plNetworkCounterComponent>(ref_world, pRoot);
        AddChild(ref_world, pRoot, "Child");
      });

    ScriptEndpoint host, a, b;
    for (ScriptEndpoint* pEndpoint : {&host, &a, &b})
    {
      PL_LOCK(pEndpoint->m_World.GetWriteMarker());
      Net::RegisterNetworkPrefab(&pEndpoint->m_World, sPawn.GetView());
    }

    const Pumped all({&host, &a, &b});
    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a, &b})))
      return;

    plUInt32 uiObject = 0;
    {
      PL_LOCK(host.m_World.GetWriteMarker());
      uiObject = Net::SpawnNetworkObject(&host.m_World, sPawn.GetView(), plTransform(plVec3(1, 2, 3)), a.GetID());
      PL_TEST_BOOL(uiObject != 0);
      PL_TEST_INT(Net::SpawnNetworkObject(&host.m_World, sPawn.GetView(), plTransform::MakeIdentity(), 1000), 0);
    }
    {
      PL_LOCK(a.m_World.GetWriteMarker());
      PL_TEST_INT(Net::SpawnNetworkObject(&a.m_World, sPawn.GetView(), plTransform::MakeIdentity(), a.GetID()), 0);
      PL_TEST_BOOL(!Net::DespawnNetworkObject(&a.m_World, uiObject));
    }

    NETWORK_TEST_WAIT(PumpAll(all, [&] { return a.FindSpawned(uiObject) != nullptr && b.FindSpawned(uiObject) != nullptr; }), "The object is not everywhere.");
    for (ScriptEndpoint* pEndpoint : {&host, &a, &b})
    {
      plGameObject* pObject = pEndpoint->FindSpawned(uiObject);
      if (!PL_TEST_BOOL(pObject != nullptr))
        continue;

      PL_LOCK(pEndpoint->m_World.GetWriteMarker());
      PL_TEST_INT(Net::GetOwnerClientID(&pEndpoint->m_World, pObject), a.GetID());
      PL_TEST_INT(Net::GetOwnerClientID(&pEndpoint->m_World, pObject->FindChildByName(plTempHashedString("Child"))), a.GetID());
      PL_TEST_INT(Net::GetOwnerClientID(&pEndpoint->m_World, pEndpoint->m_pProbe->GetOwner()), host.GetID());
    }

    {
      PL_LOCK(host.m_World.GetWriteMarker());
      PL_TEST_BOOL(Net::DespawnNetworkObject(&host.m_World, uiObject));
    }
    NETWORK_TEST_WAIT(PumpAll(all, [&] { return a.FindSpawned(uiObject) == nullptr && b.FindSpawned(uiObject) == nullptr; }), "The object is still there.");
  }
}

PL_CREATE_SIMPLE_TEST(NetworkScript, EndReasons)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Left, kicked and host gone")
  {
    ScriptEndpoint host, a, b, c;
    const Pumped all({&host, &a, &b, &c});
    PL_TEST_INT(a.GetReason(), plNetworkDisconnectReason::Unknown);
    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a, &b, &c})))
      return;

    a.Stop();
    PL_TEST_INT(a.GetReason(), plNetworkDisconnectReason::ClientQuit);

    {
      PL_LOCK(host.m_World.GetWriteMarker());
      Net::KickClient(&host.m_World, b.GetID());
    }
    PL_TEST_BOOL(WaitForEnd(all, b));
    PL_TEST_INT(b.GetReason(), plNetworkDisconnectReason::Kicked);

    host.Stop();
    PL_TEST_BOOL(WaitForEnd(all, c));
    PL_TEST_INT(c.GetReason(), plNetworkDisconnectReason::ServerShutdown);
    PL_TEST_INT(host.GetReason(), plNetworkDisconnectReason::ServerShutdown);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A Stop without a session keeps the reason of the last one")
  {
    ScriptEndpoint host, a;
    const Pumped all({&host, &a});
    a.Stop();
    PL_TEST_INT(a.GetReason(), plNetworkDisconnectReason::Unknown);

    if (!PL_TEST_BOOL(ConnectAll(all, host, {&a})))
      return;

    {
      PL_LOCK(host.m_World.GetWriteMarker());
      Net::KickClient(&host.m_World, a.GetID());
    }
    PL_TEST_BOOL(WaitForEnd(all, a));
    a.Stop();
    PL_TEST_INT(a.GetReason(), plNetworkDisconnectReason::Kicked);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Refused: another version, and no place left")
  {
    ScriptEndpoint host, a, b;
    host.m_uiGameVersion = 1;
    a.m_uiGameVersion = 1;
    b.m_uiGameVersion = 2;
    const Pumped all({&host, &a, &b});
    if (!PL_TEST_BOOL(host.Start(true) && b.Start(false, host.GetPort())))
      return;

    PL_TEST_BOOL(WaitForEnd(all, b));
    PL_TEST_INT(b.GetReason(), plNetworkDisconnectReason::VersionMismatch);

    const plUInt16 uiLimitedPort = [&]
    {
      host.Stop();
      PL_LOCK(host.m_World.GetWriteMarker());
      Net::SetServerPort(&host.m_World, 0);
      Net::SetConnectionLimit(&host.m_World, 1);
      return Net::StartHost(&host.m_World) ? host.GetPort() : plUInt16(0);
    }();
    if (!PL_TEST_BOOL(uiLimitedPort != 0 && a.Start(false, uiLimitedPort)))
      return;
    PL_TEST_BOOL(PumpAll(all, [&] { return a.m_pModule->IsConnected(); }));

    b.m_uiGameVersion = 1;
    PL_TEST_BOOL(b.Start(false, uiLimitedPort));
    PL_TEST_BOOL(WaitForEnd(all, b));
    PL_TEST_INT(b.GetReason(), plNetworkDisconnectReason::ServerFull);
    PL_TEST_BOOL(a.m_pModule->IsConnected());

    // The place is free again when the player on it leaves.
    a.Stop();
    PL_TEST_BOOL(PumpAll(all, [&] { return host.m_pModule->GetClients().IsEmpty(); }));
    PL_TEST_BOOL(b.Start(false, uiLimitedPort));
    PL_TEST_BOOL(PumpAll(all, [&] { return b.m_pModule->IsConnected(); }));
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Timed out: the host stops answering, or nobody ever did")
  {
    ScriptEndpoint host, a, b;
    if (!PL_TEST_BOOL(ConnectAll(Pumped({&host, &a}), host, {&a})))
      return;

    ShortenTimeout(a);
    PL_TEST_BOOL(WaitForEnd(Pumped({&a}), a));
    PL_TEST_INT(a.GetReason(), plNetworkDisconnectReason::Timeout);

    const plUInt16 uiPort = host.GetPort();
    host.Stop();
    PL_TEST_BOOL(b.Start(false, uiPort));
    ShortenTimeout(b);
    PL_TEST_BOOL(WaitForEnd(Pumped({&b}), b));
    PL_TEST_INT(b.GetReason(), plNetworkDisconnectReason::Timeout);
  }
}
